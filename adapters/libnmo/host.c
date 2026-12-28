/* The host interface on libnmo. The catalog reads the context's behavior and
 * type registries, objects are those of a document's repository, and every
 * callback of the builder is one step of a script edit transaction. */
#include "storage.h"
#include "src/model/common.h"
#include "src/model/original_values.h"
#include "src/build/wire_operators.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_data.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_manager_guids.h"
#include "object/nmo_object_edit.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_dataarray_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "document/nmo_document_edit.h"
#include "type/nmo_type_query.h"
#include "type/nmo_operations.h"
#include "type/nmo_type_system.h"
#include "behavior/nmo_behavior_view.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static nmo_guid_t guid(nmf_guid_t g)
{
    return NMO_GUID(g.d1, g.d2);
}

/* ---- The catalog ------------------------------------------------------- */

typedef struct lookup {
    const char *name;
    const nmo_behavior_proto_t *found;
    unsigned count;
} lookup_t;
static int visit(const nmo_behavior_proto_t *p, void *user)
{
    lookup_t *v = user;
    if (p->name && !strcmp(p->name, v->name)) {
        v->found = p;
        v->count++;
    }
    return 0;
}
/* An entry is the registry's own prototype, which lives as long as the context. */
static nmf_entry_t find(void *user, const char *name)
{
    lookup_t v = {.name = name};
    nmo_behavior_registry_foreach(nmo_context_get_bb_registry(user), visit, &v);
    return v.count == 1 ? (nmf_entry_t)(uintptr_t)v.found : 0;
}
static nmf_entry_t lookup(void *user, nmf_guid_t g)
{
    return (nmf_entry_t)(uintptr_t)nmo_behavior_registry_find(nmo_context_get_bb_registry(user),
                                                              guid(g));
}
static const nmo_behavior_proto_t *prototype(nmf_entry_t entry)
{
    return (const nmo_behavior_proto_t *)(uintptr_t)entry;
}
static int describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    const nmo_behavior_proto_t *p = prototype(entry);
    (void)user;
    *out = (nmf_prototype_info_t){
        .guid = {p->guid.d1, p->guid.d2},
        .name = p->name,
        .version = p->version,
        .flags = p->behavior_flags,
        .compatible_class = p->compatible_class_id,
        .slots = {[NMF_SLOT_PULSE_IN] = p->input_count,
                  [NMF_SLOT_PULSE_OUT] = p->output_count,
                  [NMF_SLOT_IN] = p->input_param_count,
                  [NMF_SLOT_OUT] = p->output_param_count,
                  [NMF_SLOT_LOCAL] = p->local_param_count + p->setting_count},
    };
    return NMO_OK;
}
static nmf_slot_info_t described(const nmo_behavior_param_desc_t *d, bool setting)
{
    return (nmf_slot_info_t){.name = d->name ? d->name : "",
                             .type = {d->type_guid.d1, d->type_guid.d2},
                             .value = d->default_value,
                             .setting = setting};
}
static int slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                nmf_slot_info_t *out)
{
    const nmo_behavior_proto_t *p = prototype(entry);
    (void)user;
    switch (kind) {
    case NMF_SLOT_PULSE_IN:
    case NMF_SLOT_PULSE_OUT: {
        bool in = kind == NMF_SLOT_PULSE_IN;
        if (index >= (in ? p->input_count : p->output_count))
            return NMO_ERR_INVALID_ARGUMENT;
        const char *name = (in ? p->inputs : p->outputs)[index];
        *out = (nmf_slot_info_t){.name = name ? name : ""};
        return NMO_OK;
    }
    case NMF_SLOT_IN:
        if (index >= p->input_param_count)
            return NMO_ERR_INVALID_ARGUMENT;
        *out = described(&p->input_params[index], false);
        return NMO_OK;
    case NMF_SLOT_OUT:
        if (index >= p->output_param_count)
            return NMO_ERR_INVALID_ARGUMENT;
        *out = described(&p->output_params[index], false);
        return NMO_OK;
    case NMF_SLOT_LOCAL: {
        /* libnmo keeps locals and settings apart, with the order they were
         * declared in beside them; without it, the locals come first. */
        size_t total = (size_t)p->local_param_count + p->setting_count, settings = 0;
        bool ordered = p->local_order && p->local_order_count == total;
        if (index >= total)
            return NMO_ERR_INVALID_ARGUMENT;
        for (size_t i = 0; ordered && i < index; i++)
            settings += p->local_order[i] != 0;
        bool setting = ordered ? p->local_order[index] != 0 : index >= p->local_param_count;
        if (!ordered && setting)
            settings = index - p->local_param_count;
        *out = setting ? described(&p->settings[settings], true)
                       : described(&p->local_params[index - (ordered ? settings : 0)], false);
        return NMO_OK;
    }
    default:
        return NMO_ERR_INVALID_ARGUMENT;
    }
}
/* A type by its name, or one of several sharing a name by the name and its
 * guid, "Set 5EA45694-71FA6627", as the libraries declare it. */
static bool type(void *user, const char *name, nmf_guid_t *out)
{
    nmo_type_registry_t *types = nmo_context_get_type_registry(user);
    nmo_guid_t g;
    if (nmo_type_registry_name_to_guid(types, name, &g) == NMO_OK) {
        *out = (nmf_guid_t){g.d1, g.d2};
        return true;
    }
    size_t n = strlen(name);
    if (n < 18 || name[n - 18] != ' ' || name[n - 9] != '-')
        return false;
    uint32_t d[2] = {0, 0};
    for (size_t i = n - 17, k = 0; i < n; i++) {
        char c = name[i];
        if (i == n - 9) {
            k = 1;
            continue;
        }
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0)
            return false;
        d[k] = d[k] << 4 | (uint32_t)v;
    }
    const char *own = nmo_type_registry_guid_to_name(types, NMO_GUID(d[0], d[1]));
    if (!own || strlen(own) != n - 18 || strncmp(own, name, n - 18))
        return false;
    *out = (nmf_guid_t){d[0], d[1]};
    return true;
}
static const char *type_name(void *user, nmf_guid_t t)
{
    return nmo_type_registry_guid_to_name(nmo_context_get_type_registry(user), NMO_GUID(t.d1, t.d2));
}
/* The type of a class as the original gives it: one that has none of its
 * own takes another class's (Grid 3D Entity's), where libnmo keeps a type
 * of its own making for the class's objects. */
static bool class_type(void *user, int class_id, nmf_guid_t *out)
{
    if (nmf_original_class_parameter(class_id, out))
        return true;
    nmo_guid_t g;
    if (nmo_type_registry_class_id_to_guid(nmo_context_get_type_registry(user),
                                           (uint32_t)class_id, &g) != NMO_OK)
        return false;
    *out = (nmf_guid_t){g.d1, g.d2};
    return true;
}

static const nmo_type_descriptor_t *descriptor(void *user, nmf_guid_t type)
{
    return nmo_type_registry_find_by_guid(nmo_context_get_type_registry(user),
                                          NMO_GUID(type.d1, type.d2));
}

/* A type as the engine's table records it. A type libnmo has that the table
 * does not list is described by what libnmo keeps of it, with no flags. */
static bool type_info(void *user, nmf_guid_t type, nmf_type_info_t *out)
{
    const nmo_type_descriptor_t *t = descriptor(user, type);
    if (!t)
        return false;
    const nmo_type_engine_desc_t *e = &t->engine;
    *out = (nmf_type_info_t){
        .size = e->known ? e->default_size : t->size,
        .flags = e->known ? e->parameter_flags : 0,
        .object_class = (int)t->object_class_id,
        .derived_from = e->known ? (nmf_guid_t){e->derived_from.d1, e->derived_from.d2}
                                 : (nmf_guid_t){t->base_type.d1, t->base_type.d2},
        .saved_by = {e->saver_manager.d1, e->saver_manager.d2},
        .members = e->member_count,
    };
    return true;
}
static bool member(void *user, nmf_guid_t type, size_t index, nmf_type_member_t *out)
{
    const nmo_type_descriptor_t *t = descriptor(user, type);
    if (!t || index >= t->engine.member_count)
        return false;
    const nmo_type_engine_member_t *m = &t->engine.members[index];
    *out = (nmf_type_member_t){m->name, m->value, {m->type.d1, m->type.d2}};
    return true;
}

/* A parameter operation: libnmo registers one as a descriptor of its own
 * category, whose engine record lists the functions its plug-ins register. */
static const nmo_type_descriptor_t *operation_of(void *user, nmf_guid_t guid)
{
    const nmo_type_descriptor_t *t = descriptor(user, guid);
    return t && (t->category & NMO_TYPE_CATEGORY_OPERATION) ? t : NULL;
}

static const nmo_operation_family_t *wire_operation_family(nmo_context_t *ctx, nmf_guid_t operation)
{
    nmo_guid_t key = guid(operation);
    if (!nmf_guid_equal(operation, NMF_WIRE_CHOICES) && !nmf_guid_equal(operation, NMF_WIRE_SELECT))
        return NULL;
    return nmo_operation_registry_get_family(nmo_context_get_operation_registry(ctx), &key);
}

nmo_context_t *nmf_libnmo_create_wire_context(const char *data_dir)
{
#ifdef NMO_OP_GUID_LAZY_SELECT
    return nmo_context_create_with_lazy_selection(&(nmo_context_desc_t){.data_dir = data_dir});
#else
    (void)data_dir;
    return NULL;
#endif
}

/* The compiler and the independent reload probe must install exactly the
 * same extension set, including the settings and wire callbacks. */
typedef enum profile {
    PROFILE_BASE, PROFILE_SYNC, PROFILE_WALL, PROFILE_ENTITY, PROFILE_WIRE, PROFILE_MESSAGE, PROFILE_INVALID
} profile_t;

static profile_t profile_id(const char *name)
{
    if (!name) return PROFILE_BASE;
    if (!strcmp(name, "libnmo-sync-v3")) return PROFILE_SYNC;
    if (!strcmp(name, "libnmo-wall-v1")) return PROFILE_WALL;
    if (!strcmp(name, "libnmo-entity-v1")) return PROFILE_ENTITY;
    if (!strcmp(name, "libnmo-wire-v1")) return PROFILE_WIRE;
    if (!strcmp(name, "libnmo-message-v1")) return PROFILE_MESSAGE;
    return PROFILE_INVALID;
}

bool nmf_libnmo_profile_supported(const char *name)
{
    return profile_id(name) != PROFILE_INVALID;
}

nmo_context_t *nmf_libnmo_create_profile_context(const char *dir, const char *name)
{
    profile_t id = profile_id(name);
    if (id == PROFILE_INVALID)
        return NULL;
    nmo_context_t *ctx = id >= PROFILE_WIRE ? nmf_libnmo_create_wire_context(dir)
                                            : nmo_context_create(&(nmo_context_desc_t){.data_dir = dir});
    if (ctx && id >= PROFILE_SYNC &&
        ((id >= PROFILE_MESSAGE && nmf_libnmo_register_message_inbox(ctx) != NMO_OK) ||
         nmf_libnmo_register_array_cells(ctx) != NMO_OK ||
         nmf_libnmo_register_sync_calls(ctx) != NMO_OK ||
         (id >= PROFILE_WALL && nmf_libnmo_register_wall_timers(ctx) != NMO_OK) ||
         (id >= PROFILE_ENTITY && nmf_libnmo_register_entities(ctx) != NMO_OK))) {
        nmo_context_release(ctx);
        return NULL;
    }
    return ctx;
}

typedef struct operation_signature {
    size_t index, count;
    nmf_operation_function_t *out;
} operation_signature_t;

static nmo_status_t read_operation_signature(const nmo_operation_tree_cell_t *cell, void *data)
{
    operation_signature_t *query = data;
    if (query->count++ == query->index && query->out) {
        const nmo_operation_desc_t *d = &cell->desc;
        *query->out = (nmf_operation_function_t){
            {d->result_type_guid.d1, d->result_type_guid.d2},
            {d->p1_type_guid.d1, d->p1_type_guid.d2},
            {d->p2_type_guid.d1, d->p2_type_guid.d2},
        };
    }
    return NMO_OK;
}

static const char *operation(void *user, nmf_guid_t guid, size_t *functions)
{
    const nmo_operation_family_t *extension = wire_operation_family(user, guid);
    if (extension) {
        operation_signature_t query = {0};
        (void)nmo_operation_family_enumerate(extension, read_operation_signature, &query);
        *functions = query.count;
        return nmf_guid_equal(guid, NMF_WIRE_SELECT) ? "Lazy Select" : "Lazy Choices";
    }
    const nmo_type_descriptor_t *t = operation_of(user, guid);
    *functions = t ? t->engine.function_count : 0;
    return t ? (t->name ? t->name : "") : NULL;
}
static bool operation_function(void *user, nmf_guid_t guid, size_t index,
                               nmf_operation_function_t *out)
{
    const nmo_operation_family_t *extension = wire_operation_family(user, guid);
    if (extension) {
        operation_signature_t query = {.index = index, .out = out};
        return nmo_operation_family_enumerate(extension, read_operation_signature, &query) == NMO_OK &&
               index < query.count;
    }
    const nmo_type_descriptor_t *t = operation_of(user, guid);
    if (!t || index >= t->engine.function_count)
        return false;
    const nmo_type_engine_function_t *f = &t->engine.functions[index];
    *out = (nmf_operation_function_t){{f->result.d1, f->result.d2},
                                      {f->input1.d1, f->input1.d2},
                                      {f->input2.d1, f->input2.d2}};
    return true;
}

static bool operation_named(void *user, const char *name, nmf_guid_t *out)
{
    const nmo_type_descriptor_t *t = nmo_type_registry_find_by_name(nmo_context_get_type_registry(user), name);
    if (!t || !(t->category & NMO_TYPE_CATEGORY_OPERATION))
        return false;
    *out = (nmf_guid_t){t->guid.d1, t->guid.d2};
    return true;
}

static bool compatible(void *user, nmf_guid_t a, nmf_guid_t b)
{
    return nmo_type_guids_compatible(nmo_context_get_type_registry(user), NMO_GUID(a.d1, a.d2),
                                     NMO_GUID(b.d1, b.d2));
}

static bool class_derives(void *user, int child, int parent)
{
    return nmo_type_query_class_is_derived_from(nmo_context_get_type_registry(user),
                                               (nmo_class_id_t)child, (nmo_class_id_t)parent);
}

static uint32_t key(void *user, const char *name)
{
    (void)user;
    return nmo_behavior_keyboard_key_from_name(name);
}

static const char *key_name(void *user, uint32_t code)
{
    (void)user;
    return nmo_behavior_keyboard_key_name(code);
}

nmf_catalog_t nmf_libnmo_catalog(nmo_context_t *ctx)
{
    return (nmf_catalog_t){.size = sizeof(nmf_catalog_t),
                           .user = ctx,
                           .find = find,
                           .describe = describe,
                           .slot = slot,
                           .type = type,
                           .type_name = type_name,
                           .class_type = class_type,
                           .type_info = type_info,
                           .compatible = compatible,
                           .class_derives = class_derives,
                           .lookup = lookup,
                           .member = member,
                           .operation = operation,
                           .operation_function = operation_function,
                           .key = key,
                           .operation_named = operation_named,
                           .key_name = key_name};
}

/* ---- Objects ----------------------------------------------------------- */

static size_t named(void *user, const char *name, int class_id, uint32_t *saved)
{
    const nmf_libnmo_origin_t *origin = user;
    size_t matches = 0;
    for (size_t i = 0;
         origin->repository && i < nmo_object_repository_get_count(origin->repository); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(origin->repository, i);
        if (o->name && !strcmp(o->name, name) && o->file_id &&
            nmo_type_query_class_is_derived_from(nmo_context_get_type_registry(origin->ctx),
                                                 o->class_id, (nmo_class_id_t)class_id)) {
            ++matches;
            *saved = o->file_id;
        }
    }
    return matches;
}
static nmf_object_t saved(void *user, uint32_t file_id)
{
    const nmf_libnmo_origin_t *origin = user;
    const nmo_object_t *o = origin->repository
                                ? nmo_object_repository_find_by_file_id(origin->repository, file_id)
                                : NULL;
    return o ? o->id : 0;
}

static bool array_int_column(void *user, uint32_t file_id, const char *name, int32_t *ordinal)
{
    const nmf_libnmo_origin_t *origin = user;
    const nmo_object_t *object = origin->repository
        ? nmo_object_repository_find_by_file_id(origin->repository, file_id) : NULL;
    if (!object || object->class_id != NMO_CID_DATAARRAY || !object->state)
        return false;
    const nmo_dataarray_state_t *array = object->state;
    if (!array->column_formats || array->column_count > INT32_MAX)
        return false;
    int32_t found = -1;
    for (uint32_t i = 0; i < array->column_count; i++) {
        const nmo_dataarray_column_format_t *column = &array->column_formats[i];
        if (!column->name || strcmp(column->name, name))
            continue;
        if (found >= 0 || column->type != CKARRAYTYPE_INT)
            return false;
        found = (int32_t)i;
    }
    if (found < 0)
        return false;
    *ordinal = found;
    return true;
}

nmf_objects_t nmf_libnmo_objects(const nmf_libnmo_origin_t *origin)
{
    return (nmf_objects_t){
        .size = sizeof(nmf_objects_t), .user = (void *)origin, .named = named, .saved = saved,
        .array_int_column = array_int_column};
}

/* ---- The builder ------------------------------------------------------- */

static int graph(void *user, nmf_object_t parent, const char *name, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_graph(tx, (uint32_t)parent, name, &id);
    *out = id;
    return status;
}

static int node(void *user, nmf_object_t parent, nmf_guid_t prototype, const char *name,
                int priority, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_script_edit_add_node_options_t options = {.exact_structure = true};
    uint32_t id = 0;
    nmo_status_t status =
        nmo_script_edit_add_node_ex(tx, (uint32_t)parent, guid(prototype), name, &options, &id);
    *out = id;
    if (status != NMO_OK || !priority)
        return status;
    nmo_script_edit_attributes_t attributes;
    status = nmo_script_edit_get_attributes(nmo_script_edit_document(tx), id, &attributes);
    if (status != NMO_OK)
        return status;
    attributes.priority = priority;
    return nmo_script_edit_set_attributes(tx, id, &attributes);
}

static int saved_state(void *user, nmf_object_t object, const nmf_saved_state_t *state)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_script_edit_attributes_t a;
    nmo_status_t status = nmo_script_edit_get_attributes(nmo_script_edit_document(tx), (uint32_t)object, &a);
    if (status != NMO_OK)
        return status;
    unsigned p = state->present;
    if (p & NMF_SAVED_FLAGS)
        a.flags = state->flags;
    if (p & NMF_SAVED_PRIORITY)
        a.priority = state->priority;
    if (p & NMF_SAVED_CLASS)
        a.compatible_class_id = state->compatible_class;
    if (p & NMF_SAVED_VERSION)
        a.block_version = state->version;
    if (p & NMF_SAVED_RUNTIME_FLAGS)
        a.runtime_flags = state->runtime_flags;
    if (p & NMF_SAVED_ACTIVITY) {
        a.single_activity_flags = state->activity;
        a.has_single_activity = true;
    }
    if (p & NMF_SAVED_ACTIVE)
        a.active = true;
    if (p & NMF_SAVED_DISABLED)
        a.disabled = true;
    return nmo_script_edit_set_attributes(tx, (uint32_t)object, &a);
}

static int pulse(void *user, nmf_object_t owner, bool output, const char *name, nmf_object_t *out)
{
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_io(
        user, (uint32_t)owner, output ? NMO_SCRIPT_EDIT_IO_OUTPUT : NMO_SCRIPT_EDIT_IO_INPUT,
        *name ? name : (output ? "Out" : "In"), &id);
    /* add_io needs a nonempty creation name. The saved native label can
     * be empty. Keep both changes in the same document transaction. */
    if (status == NMO_OK && !*name)
        status = nmo_object_edit_rename(nmo_script_edit_document_edit(user), id, name);
    *out = id;
    return status;
}

static int parameter(void *user, nmf_object_t owner, nmf_parameter_kind_t kind, nmf_guid_t type,
                     const char *name, nmf_object_t *out)
{
    static const nmo_script_edit_parameter_kind_t kinds[] = {
        [NMF_PARAMETER_IN] = NMO_SCRIPT_EDIT_PARAM_IN,
        [NMF_PARAMETER_OUT] = NMO_SCRIPT_EDIT_PARAM_OUT,
        [NMF_PARAMETER_LOCAL] = NMO_SCRIPT_EDIT_PARAM_LOCAL,
        [NMF_PARAMETER_SETTING] = NMO_SCRIPT_EDIT_PARAM_SETTING,
        [NMF_PARAMETER_TARGET] = NMO_SCRIPT_EDIT_PARAM_TARGET,
        [NMF_PARAMETER_THIS] = NMO_SCRIPT_EDIT_PARAM_THIS,
    };
    uint32_t id = 0;
    if (kind == NMF_PARAMETER_TARGET) {
        nmo_script_edit_attributes_t attributes;
        NMO_RETURN_IF_ERROR(nmo_script_edit_get_attributes(nmo_script_edit_document(user),
                                                           (uint32_t)owner, &attributes));
        if (!(attributes.flags & CKBEHAVIOR_TARGETABLE)) {
            attributes.flags |= CKBEHAVIOR_TARGETABLE;
            NMO_RETURN_IF_ERROR(nmo_script_edit_set_attributes(user, (uint32_t)owner, &attributes));
        }
    }
    nmo_status_t status =
        nmo_script_edit_add_parameter(user, (uint32_t)owner, kinds[kind], guid(type), name, &id);
    *out = id;
    return status;
}

/* Bytes whose size the parameter takes on. */
static nmo_status_t sized(nmo_script_edit_tx_t *tx, uint32_t id, const void *bytes, size_t size)
{
    nmo_parameter_write_options_t options = {.resize = true,
                                             .manager_entry = nmo_manager_entry_options_default()};
    NMO_RETURN_IF_ERROR(nmo_object_edit_set_parameter_bytes_ex(nmo_script_edit_document_edit(tx),
                                                               id, bytes, size, &options));
    nmo_script_edit_mark(tx, NMO_DOCUMENT_EDIT_OBJECT_STATE | NMO_DOCUMENT_EDIT_REFERENCES);
    return NMO_OK;
}

static int store(void *user, nmf_object_t parameter, const nmf_store_t *value)
{
    nmo_script_edit_tx_t *tx = user;
    uint32_t id = (uint32_t)parameter;
    switch (value->form) {
    case NMF_STORE_BYTES:
        /* The bytes the type saves, whatever size the host's own type has:
         * a Pointer is four bytes in the file and a native pointer here. */
        return sized(tx, id, value->bytes, value->size);
    case NMF_STORE_TEXT:
        return nmo_script_edit_set_parameter_value(tx, id, value->bytes);
    case NMF_STORE_CHUNK: {
        nmo_status_t status = nmo_script_edit_set_parameter_subchunk(tx, id, value->bytes, value->size);
        if (status != NMO_OK)
            return status;
        /* A chunk the bytes say has no file is saved so, which the bytes
         * alone cannot say. */
        nmo_object_t *o = nmo_object_repository_find_by_id(
            nmo_document_get_repository(nmo_script_edit_document(tx)), id);
        nmo_parameter_state_t *p = o ? nmo_parameter_get_mutable_state(o) : NULL;
        if (!p || !p->subchunk)
            return NMO_ERR_INVALID_STATE;
        if (!(p->subchunk->chunk_options & NMO_CHUNK_OPTION_FILE))
            p->subchunk->chunk_options |= NMO_CHUNK_OPTION_FILE_KEPT;
        return NMO_OK;
    }
    case NMF_STORE_OBJECT:
        return value->object ? nmo_script_edit_set_parameter_object(tx, id, (uint32_t)value->object)
                             : NMO_ERR_NOT_FOUND;
    case NMF_STORE_COPY:
        return value->object ? nmo_script_edit_copy_parameter_value(tx, id, (uint32_t)value->object)
                             : NMO_ERR_NOT_FOUND;
    case NMF_STORE_OBJECTS: {
        /* libnmo takes the IDs of an object array as text. The compiler keeps
         * each in 1..0xFFFFFFFE, the IDs a file can save. */
        if (!value->object_count || !value->objects)
            return NMO_ERR_INVALID_ARGUMENT;
        nmf_buffer_t text = {0};
        for (size_t i = 0; i < value->object_count; i++) {
            if (!value->objects[i] || value->objects[i] >= UINT32_MAX) {
                free(text.data);
                return NMO_ERR_NOT_FOUND;
            }
            nmf_printf(&text, "%s%u", i ? "," : "", (unsigned)value->objects[i]);
        }
        nmo_status_t status = text.failed ? NMO_ERR_NOMEM
                                          : nmo_script_edit_set_parameter_value(tx, id, text.data);
        free(text.data);
        return status;
    }
    case NMF_STORE_MANAGER: {
        /* libnmo takes a manager entry as text. */
        char text[64];
        snprintf(text, sizeof(text), "manager{%08x-%08x}:%u", value->manager.d1, value->manager.d2,
                 value->index);
        return nmo_script_edit_set_parameter_value(tx, id, text);
    }
    case NMF_STORE_SIZED:
        return sized(tx, id, value->bytes, value->size);
    case NMF_STORE_TYPE: {
        /* libnmo keeps a parameter type as the guid a file saves. */
        nmo_guid_t type = guid(value->type);
        return sized(tx, id, &type, sizeof(type));
    }
    case NMF_STORE_MEMBERS: {
        /* The parameter keeps the chunk of its members as its value. */
        nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
        if (!arena)
            return NMO_ERR_NOMEM;
        nmo_chunk_t *chunk = NULL;
        void *bytes = NULL;
        size_t size = 0;
        nmo_status_t status =
            nmf_storage_members(arena, value->members, value->member_count, &chunk);
        if (status == NMO_OK)
            status = nmo_chunk_serialize_version1(chunk, &bytes, &size, arena);
        if (status == NMO_OK)
            status = nmo_script_edit_set_parameter_subchunk(tx, id, bytes, size);
        nmo_arena_destroy(arena);
        if (status != NMO_OK)
            return status;
        /* CKStructSaver makes the chunk with no file, and it is saved so;
         * the bytes above cannot say that. */
        nmo_object_t *o = nmo_object_repository_find_by_id(
            nmo_document_get_repository(nmo_script_edit_document(tx)),
            id);
        nmo_parameter_state_t *p = o ? nmo_parameter_get_mutable_state(o) : NULL;
        if (!p || !p->subchunk)
            return NMO_ERR_INVALID_STATE;
        p->subchunk->chunk_options =
            (p->subchunk->chunk_options & ~NMO_CHUNK_OPTION_FILE) | NMO_CHUNK_OPTION_FILE_KEPT;
        return NMO_OK;
    }
    }
    return NMO_ERR_INVALID_ARGUMENT;
}

static int link_delayed(void *user, nmf_object_t owner, nmf_object_t from, nmf_object_t to,
                        int16_t current, int16_t initial, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_behavior_link(tx, (uint32_t)owner, (uint32_t)from,
                                                            (uint32_t)to, 0, &id);
    *out = id;
    if (status != NMO_OK || (!current && !initial))
        return status;
    /* The script transaction already owns and marks this new link. Its
     * delay setter sets both fields to the same value. */
    const nmo_object_repository_t *repo =
        nmo_document_get_repository(nmo_script_edit_document(tx));
    nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
    nmo_behaviorlink_state_t *state = o && o->class_id == NMO_CID_BEHAVIORLINK ? o->state : NULL;
    if (!state)
        return NMO_ERR_INVALID_STATE;
    state->activation_delay = current;
    state->initial_activation_delay = initial;
    return NMO_OK;
}

static int link(void *user, nmf_object_t owner, nmf_object_t from, nmf_object_t to,
                nmf_object_t *out)
{
    return link_delayed(user, owner, from, to, 0, 0, out);
}

static int expose_parameter(void *user, nmf_object_t graph, nmf_object_t parameter)
{
    return nmo_script_edit_list_parameter(user, (uint32_t)graph, (uint32_t)parameter);
}

static int unlink_(void *user, nmf_object_t owner, nmf_object_t link)
{
    return nmo_script_edit_remove_behavior_link(user, (uint32_t)owner, (uint32_t)link);
}

static int connect(void *user, nmf_object_t from, nmf_object_t to)
{
    return nmo_script_edit_connect_parameter(user, (uint32_t)from, (uint32_t)to);
}

static int object(void *user, int class_id, const char *name, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_object_create_desc_t desc = {.class_id = (nmo_class_id_t)class_id, .name = name};
    uint32_t id = 0;
    nmo_status_t status = nmo_object_edit_create(nmo_script_edit_document_edit(tx), &desc, &id);
    *out = id;
    if (status == NMO_OK)
        nmo_script_edit_mark(tx, NMO_DOCUMENT_EDIT_OBJECT_STATE | NMO_DOCUMENT_EDIT_REFERENCES);
    return status;
}

static int message(void *user, const char *name, uint32_t *index)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_status_t status =
        nmo_object_edit_ensure_message_manager_entry(nmo_script_edit_document_edit(tx), name, index);
    if (status != NMO_OK)
        return status;
    /* Capture the newly authored chunk with the FILE bit used by the
     * serializer. The full reload oracle still compares the payload. */
    nmo_document_t *doc = nmo_script_edit_document(tx);
    const nmo_file_state_t *f = nmo_document_get_file_state(doc);
    for (uint32_t i = 0; i < f->manager_data_count; ++i)
        if (nmo_guid_equals(f->manager_data[i].guid, NMO_MANAGER_GUID_MESSAGE))
            f->manager_data[i].chunk->chunk_options |= NMO_CHUNK_OPTION_FILE;
    return NMO_OK;
}

/* The index of an attribute type the document declares by that name. */
static int attribute(void *user, const char *name, uint32_t *index)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    return nmo_object_edit_ensure_attribute_manager_entry(edit, name, NULL, index);
}

/* An operation the editor makes with its three parameters, of the types
 * given, as CKBehavior::CreateParameterOperation does. */
static int make_operation(void *user, nmf_object_t graph, nmf_guid_t operation,
                          const nmf_operation_function_t *f, nmf_object_t *out,
                          nmf_object_t parameters[3])
{
    nmo_script_edit_tx_t *tx = user;
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_operation_ex(
        tx, (uint32_t)graph, guid(operation), guid(f->result), guid(f->input1), guid(f->input2), 0,
        0, 0, &id);
    *out = id;
    if (status != NMO_OK)
        return status;
    const nmo_object_repository_t *repo =
        nmo_document_get_repository(nmo_script_edit_document(tx));
    nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
    const nmo_parameteroperation_state_t *state =
        o && o->class_id == NMO_CID_PARAMETEROPERATION ? o->state : NULL;
    if (!state)
        return NMO_ERR_INVALID_STATE;
    parameters[0] = nmo_parameteroperation_in1_id(state);
    parameters[1] = nmo_parameteroperation_in2_id(state);
    parameters[2] = nmo_parameteroperation_out_id(state);
    return NMO_OK;
}

nmf_builder_t nmf_libnmo_builder(nmo_script_edit_tx_t *tx)
{
    return (nmf_builder_t){.size = sizeof(nmf_builder_t),
                           .user = tx,
                           .graph = graph,
                           .node = node,
                           .pulse = pulse,
                           .parameter = parameter,
                           .store = store,
                           .link = link,
                           .unlink = unlink_,
                           .connect = connect,
                           .object = object,
                           .message = message,
                           .operation = make_operation,
                           .link_delayed = link_delayed,
                           .expose_parameter = expose_parameter,
                           .saved = saved_state,
                           .attribute = attribute};
}
