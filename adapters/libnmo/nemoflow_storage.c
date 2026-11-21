/* Saved parameter storage: parse pure constructors, bind immutable origin,
 * then use Tier 1 writes. Manager tables are read-only dependencies. */
#include "nemoflow_storage.h"
#include "nemoflow_native.h"
#include "object/nmo_context.h"
#include "runtime/nmo_workspace.h"
#include "document/nmo_document_load.h"
#include "format/nmo_data.h"
#include "format/nmo_chunk_api.h"
#include "type/nmo_type_system.h"
#include "type/nmo_type_query.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_manager_guids.h"
#include "object/nmo_deserialize_context.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "object/builtin/nmo_messagemanager_schemas.h"
#include "object/builtin/nmo_attributemanager_schemas.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#define STORAGE_LIMIT (1024u * 1024u)
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmo_flow_report_t *r, const char *s)
{
    return flow_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_STORAGE: %s", s);
}
static nmo_status_t bytes(flow_role_t *v, const flow_ast_expr_t *value, nmo_flow_report_t *r)
{
    const char *hex = flow_literal_text(value, FLOW_VALUE_BYTES);
    if (!hex || strlen(hex) % 2 || strlen(hex) / 2 > STORAGE_LIMIT)
        return fail(r, "storage requires a bytes literal within the 1 MiB limit");
    v->byte_count = strlen(hex) / 2;
    v->bytes = malloc(v->byte_count ? v->byte_count : 1);
    if (!v->bytes)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < v->byte_count; i++) {
        unsigned n;
        if (sscanf(hex + 2 * i, "%2x", &n) != 1)
            return fail(r, "invalid storage bytes");
        v->bytes[i] = (uint8_t)n;
    }
    return NMO_OK;
}
nmo_status_t flow_storage_parse(nmo_context_t *ctx, flow_role_t *v, const flow_ast_expr_t *value,
                                const char *def, bool *handled, nmo_flow_report_t *r)
{
    *handled = true;
    const nmo_type_descriptor_t *t =
        nmo_type_registry_find_by_guid(nmo_context_get_type_registry(ctx), v->type);
    const flow_ast_arguments_t *args;
    const char *call = flow_literal_call(value, &args);
    uint64_t number = 0;
    if (call && args) {
        if (args->count != 1)
            return fail(r, "storage constructors require one argument");
        /* A named argument is not a value of any kind. */
        const flow_ast_expr_t *arg = args->items[0].key ? NULL : args->items[0].value;
        if (eq(call, "saved_value") || eq(call, "object")) {
            if (!flow_literal_unsigned(arg, &number) || !number || number >= UINT32_MAX)
                return fail(r, "storage reference requires a nonzero origin file ID");
            if (eq(call, "object") && !(t->category & NMO_TYPE_CATEGORY_OBJECT_REF))
                return fail(r, "object() requires an object reference type");
            v->extended = true;
            v->object_value = eq(call, "object");
            v->storage_mode = v->object_value ? CKPARAM_MODE_OBJECT : CKPARAM_MODE_NONE;
            if (v->object_value)
                v->reference_file_id = (uint32_t)number;
            else
                v->copy_file_id = (uint32_t)number;
            return NMO_OK;
        }
        if (eq(call, "subchunk")) {
            if (t->category & NMO_TYPE_CATEGORY_OBJECT_REF ||
                nmo_guid_equals(v->type, CKPGUID_MESSAGE) ||
                nmo_guid_equals(v->type, CKPGUID_ATTRIBUTE))
                return fail(r, "subchunk() requires a non-object, non-manager value type");
            v->extended = true;
            v->storage_mode = CKPARAM_MODE_SUBCHUNK;
            return bytes(v, arg, r);
        }
        if (eq(call, "message") || eq(call, "attribute")) {
            if (!nmo_guid_equals(v->type,
                                 eq(call, "message") ? CKPGUID_MESSAGE : CKPGUID_ATTRIBUTE))
                return fail(r, "manager constructor does not match the parameter type");
            /* The constructor's argument stands for the value from here on. */
            value = arg;
            if (args->items[0].key)
                return fail(r, "manager value requires an exact name or an explicit "
                               "message(index)/attribute(index)");
        } else
            return fail(r, "unknown storage constructor");
    }
    if (nmo_guid_equals(v->type, CKPGUID_MESSAGE) || nmo_guid_equals(v->type, CKPGUID_ATTRIBUTE)) {
        v->extended = true;
        v->storage_mode = CKPARAM_MODE_MANAGER;
        v->manager_guid = nmo_guid_equals(v->type, CKPGUID_MESSAGE) ? NMO_MANAGER_GUID_MESSAGE
                                                                    : NMO_MANAGER_GUID_ATTRIBUTE;
        if (flow_literal_is(value, FLOW_VALUE_STRING)) {
            v->symbol = strdup(flow_literal_text(value, FLOW_VALUE_STRING));
            if (!v->symbol)
                return NMO_ERR_NOMEM;
            if (!v->symbol[0])
                return fail(r, "empty manager names are unused slots");
        } else if (call && flow_literal_unsigned(value, &number) && number <= INT32_MAX)
            v->manager_index = (uint32_t)number;
        else if (!value) {
            if (def && def[0]) {
                v->symbol = strdup(def);
                if (!v->symbol)
                    return NMO_ERR_NOMEM;
            } else
                v->manager_index = 0;
        } else
            return fail(r, "manager value requires an exact name or an explicit "
                           "message(index)/attribute(index)");
        return NMO_OK;
    }
    if (!(t->category & NMO_TYPE_CATEGORY_OBJECT_REF) &&
        !nmo_guid_equals(v->type, CKPGUID_STRING) &&
        (!t->size || (t->category & (NMO_TYPE_CATEGORY_POINTER | NMO_TYPE_CATEGORY_ARRAY)))) {
        v->extended = true;
        v->storage_mode = CKPARAM_MODE_BUFFER;
        if (value)
            return bytes(v, value, r);
        if (def && def[0])
            return fail(r, "dynamic catalog default needs explicit bytes or saved_value()");
        return NMO_OK;
    }
    *handled = false;
    return NMO_OK;
}
/* Decode exactly one saved manager. Holes and ambiguous names are not bindings. */
static nmo_status_t manager(nmo_document_t *doc, nmo_arena_t *arena, flow_role_t *v,
                            nmo_flow_report_t *r)
{
    if (!((nmo_guid_equals(v->type, CKPGUID_MESSAGE) &&
           nmo_guid_equals(v->manager_guid, NMO_MANAGER_GUID_MESSAGE)) ||
          (nmo_guid_equals(v->type, CKPGUID_ATTRIBUTE) &&
           nmo_guid_equals(v->manager_guid, NMO_MANAGER_GUID_ATTRIBUTE))))
        return fail(r, "manager GUID does not match the declared type");
    const nmo_file_state_t *f = nmo_document_get_file_state(doc);
    nmo_chunk_t *chunk = NULL;
    unsigned found = 0;
    for (uint32_t i = 0; f && i < f->manager_data_count; i++)
        if (nmo_guid_equals(f->manager_data[i].guid, v->manager_guid)) {
            found++;
            chunk = f->manager_data[i].chunk;
        }
    if (found != 1 || !chunk)
        return fail(r, "manager binding requires one existing origin manager");
    chunk = nmo_chunk_clone(chunk, arena);
    if (!chunk)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmo_chunk_start_read(chunk));
    nmo_deserialize_context_t d =
        nmo_deserialize_context_create(arena, NULL, NULL, NMO_DESER_FLAG_FILE_MODE);
    nmo_messagemanager_state_t messages = {0};
    nmo_attributemanager_state_t attributes = {0};
    bool message = nmo_guid_equals(v->manager_guid, NMO_MANAGER_GUID_MESSAGE);
    nmo_status_t rc = message ? nmo_messagemanager_deserialize(&messages, chunk, NULL, &d)
                              : nmo_attributemanager_deserialize(&attributes, chunk, NULL, &d);
    if (rc != NMO_OK)
        return fail(r, "malformed origin manager table");
    uint32_t count = message ? messages.message_type_count : attributes.attribute_count,
             matches = 0, index = 0;
    const char *selected = NULL;
    for (uint32_t i = 0; i < count; i++) {
        const char *name = message                            ? messages.message_type_names[i]
                           : attributes.attributes[i].present ? attributes.attributes[i].name
                                                              : NULL;
        if (!name || !name[0])
            continue;
        if (v->symbol ? eq(name, v->symbol) : i == v->manager_index) {
            matches++;
            index = i;
            selected = name;
        }
    }
    if (matches != 1)
        return fail(r, "manager entry is missing, unused, out of range or ambiguous");
    v->manager_index = index;
    free(v->symbol);
    v->symbol = strdup(selected);
    return v->symbol ? NMO_OK : NMO_ERR_NOMEM;
}
static bool no_refs(const nmo_chunk_t *c, unsigned depth)
{
    if (!c || depth > 32 || c->ids.count || c->managers.count)
        return false;
    for (size_t i = 0; i < c->chunks.count; i++)
        if (!no_refs(((nmo_chunk_t **)c->chunks.data)[i], depth + 1))
            return false;
    return true;
}
static void literal_flags(nmo_chunk_t *c, bool root)
{
    c->chunk_options |= NMO_CHUNK_OPTION_FILE_KEPT;
    if (root)
        c->chunk_options |= NMO_CHUNK_OPTION_FILE;
    for (size_t i = 0; i < c->chunks.count; i++)
        literal_flags(((nmo_chunk_t **)c->chunks.data)[i], false);
}
size_t flow_storage_size(const flow_structure_t *s)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; i++)
        if (s->roles[i].present)
            n += s->roles[i].byte_count;
    return n;
}
nmo_status_t flow_storage_bind(nmo_workspace_t *w, flow_structure_t *s, uint32_t consumed,
                               nmo_flow_report_t *r)
{
    nmo_document_t *doc = nmo_workspace_get_document(w);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (size_t i = 0; i < s->count; i++) {
        flow_role_t *v = &s->roles[i];
        if (!v->present || !v->extended)
            continue;
        if (v->copy_file_id) {
            nmo_object_t *source = nmo_object_repository_find_by_file_id(repo, v->copy_file_id);
            const nmo_parameter_state_t *p =
                source && (source->class_id == NMO_CID_PARAMETERLOCAL ||
                           source->class_id == NMO_CID_PARAMETEROUT ||
                           source->class_id == NMO_CID_PARAMETER)
                    ? nmo_parameter_get_mutable_state(source)
                    : NULL;
            if (!p || !p->has_state || !nmo_guid_equals(p->type_guid, v->type))
                return fail(r,
                            "saved_value() requires an origin value parameter of the exact type");
            v->storage_mode = p->mode;
            if (p->mode == CKPARAM_MODE_BUFFER) {
                if (p->buffer_data.count > STORAGE_LIMIT)
                    return fail(r, "saved buffer exceeds the 1 MiB limit");
                v->byte_count = p->buffer_data.count;
                v->bytes = malloc(v->byte_count ? v->byte_count : 1);
                if (!v->bytes)
                    return NMO_ERR_NOMEM;
                if (v->byte_count)
                    memcpy(v->bytes, p->buffer_data.data, v->byte_count);
            } else if (p->mode == CKPARAM_MODE_OBJECT) {
                v->object_value = true;
                uint32_t id = nmo_parameter_object_id(p);
                if (id) {
                    v->reference_file_id = flow_file_id(repo, id);
                    if (!v->reference_file_id)
                        return fail(r, "saved object reference is not origin-bound");
                } else if (p->object_ref.raw_id)
                    return fail(r, "saved object reference is unresolved");
            } else if (p->mode == CKPARAM_MODE_MANAGER) {
                v->manager_guid = p->manager_guid;
                v->manager_index = p->manager_value;

            } else if (p->mode == CKPARAM_MODE_SUBCHUNK && p->subchunk) {
                /* This is an origin subchunk: its serialized reference tokens are
                   cloned with their file context, as Tier 1 copies them. */
                v->value_chunk = nmo_chunk_clone(p->subchunk, s->value_arena);
                if (!v->value_chunk)
                    return NMO_ERR_NOMEM;
                void *encoded = NULL;
                size_t length = 0;
                NMO_RETURN_IF_ERROR(
                    nmo_chunk_serialize_version1(p->subchunk, &encoded, &length, s->value_arena));
                v->byte_count = length;
                if (length > STORAGE_LIMIT)
                    return fail(r, "saved subchunk exceeds the 1 MiB limit");
            } else
                return fail(r, "saved value has no supported persisted storage mode");
        }
        if (v->storage_mode == CKPARAM_MODE_MANAGER) {
            if (!v->copy_file_id || nmo_guid_equals(v->type, CKPGUID_MESSAGE) ||
                nmo_guid_equals(v->type, CKPGUID_ATTRIBUTE))
                NMO_RETURN_IF_ERROR(manager(doc, s->value_arena, v, r));
            else {
                const nmo_file_state_t *f = nmo_document_get_file_state(doc);
                size_t matches = 0;
                bool payload = false;
                for (uint32_t j = 0; f && j < f->manager_data_count; j++)
                    if (nmo_guid_equals(f->manager_data[j].guid, v->manager_guid)) {
                        matches++;
                        payload = f->manager_data[j].chunk != NULL;
                    }
                if (nmo_guid_is_null(v->manager_guid) || matches != 1 || !payload)
                    return fail(
                        r, "saved manager value requires one immutable origin manager payload");
            }
        }
        if (v->storage_mode == CKPARAM_MODE_OBJECT && v->reference_file_id) {
            nmo_object_t *target =
                nmo_object_repository_find_by_file_id(repo, v->reference_file_id);
            const nmo_type_descriptor_t *t =
                nmo_type_registry_find_by_guid(nmo_context_get_type_registry(s->ctx), v->type);
            if (!target || target->file_id == consumed || !t ||
                !(t->category & NMO_TYPE_CATEGORY_OBJECT_REF) || !t->object_class_id ||
                !nmo_type_query_class_is_derived_from(nmo_context_get_type_registry(s->ctx),
                                                      target->class_id, t->object_class_id))
                return fail(r, "object() reference is missing, consumed or incompatible with its "
                               "declared object class");
        }
        if (v->storage_mode == CKPARAM_MODE_SUBCHUNK && !v->copy_file_id) {
            nmo_status_t rc =
                nmo_chunk_deserialize(v->bytes, v->byte_count, s->value_arena, &v->value_chunk);
            if (rc != NMO_OK || !no_refs(v->value_chunk, 0))
                return fail(r, "subchunk literal must be valid, reference-free and bounded; use "
                               "saved_value() for origin references");
            literal_flags(v->value_chunk, true);
            void *encoded = NULL;
            size_t size = 0;
            NMO_RETURN_IF_ERROR(
                nmo_chunk_serialize_version1(v->value_chunk, &encoded, &size, s->value_arena));
            if (size > STORAGE_LIMIT)
                return fail(r, "canonical subchunk exceeds the 1 MiB limit");
            uint8_t *buffer = malloc(size ? size : 1);
            if (!buffer)
                return NMO_ERR_NOMEM;
            memcpy(buffer, encoded, size);
            free(v->bytes);
            v->bytes = buffer;
            v->byte_count = size;
        }
        if (flow_storage_size(s) > 16u * 1024u * 1024u)
            return fail(r, "region storage exceeds 16 MiB");
        if (s->protocol < 5)
            return fail(r, "this saved storage contract requires the v5 profile");
    }
    return NMO_OK;
}
nmo_status_t flow_storage_apply(nmo_script_edit_tx_t *tx, nmo_object_repository_t *repo,
                                const flow_role_t *v)
{
    if (v->copy_file_id) {
        nmo_object_t *source = nmo_object_repository_find_by_file_id(repo, v->copy_file_id);
        return source ? nmo_script_edit_copy_parameter_value(tx, v->id, source->id)
                      : NMO_ERR_NOT_FOUND;
    }
    if (v->storage_mode == CKPARAM_MODE_MANAGER) {
        char value[64];
        snprintf(value, sizeof(value), "manager{%08x-%08x}:%u", v->manager_guid.d1,
                 v->manager_guid.d2, v->manager_index);
        return nmo_script_edit_set_parameter_value(tx, v->id, value);
    }
    if (v->storage_mode == CKPARAM_MODE_OBJECT) {
        nmo_object_t *target = nmo_object_repository_find_by_file_id(repo, v->reference_file_id);
        return target ? nmo_script_edit_set_parameter_object(tx, v->id, target->id)
                      : NMO_ERR_NOT_FOUND;
    }
    if (v->storage_mode == CKPARAM_MODE_SUBCHUNK)
        return nmo_script_edit_set_parameter_subchunk(tx, v->id, v->bytes, v->byte_count);
    nmo_parameter_write_options_t options = {.resize = true,
                                             .manager_entry = nmo_manager_entry_options_default()};
    NMO_RETURN_IF_ERROR(nmo_object_edit_set_parameter_bytes_ex(
        nmo_script_edit_workspace_edit(tx), v->id, v->bytes, v->byte_count, &options));
    nmo_script_edit_mark(tx, NMO_WORKSPACE_EDIT_OBJECT_STATE | NMO_WORKSPACE_EDIT_REFERENCES);
    return NMO_OK;
}

/* A newly created script owns its saved Message table. Managed overlays
 * instead resolve the same parameter against their immutable preimage. */
nmo_status_t flow_storage_seed_script_messages(nmo_script_edit_tx_t *tx, flow_structure_t *s)
{
    bool seeded = false;
    for (size_t i = 0; i < s->count; ++i) {
        flow_role_t *role = &s->roles[i];
        if (role->kind != FLOW_ROLE_LOCAL || role->parent < 0 || !role->symbol ||
            !s->roles[role->parent].native_rtl || !nmo_guid_equals(role->type, CKPGUID_MESSAGE))
            continue;
        NMO_RETURN_IF_ERROR(nmo_object_edit_ensure_message_manager_entry(
            nmo_script_edit_workspace_edit(tx), role->symbol, &role->manager_index));
        seeded = true;
    }
    if (seeded) {
        nmo_document_t *doc = nmo_workspace_get_document(nmo_script_edit_workspace(tx));
        const nmo_file_state_t *f = nmo_document_get_file_state(doc);
        /* Capture the newly authored chunk with the FILE bit used by the
         * serializer. The full reload oracle still compares the payload. */
        for (uint32_t i = 0; i < f->manager_data_count; ++i)
            if (nmo_guid_equals(f->manager_data[i].guid, NMO_MANAGER_GUID_MESSAGE))
                f->manager_data[i].chunk->chunk_options |= NMO_CHUNK_OPTION_FILE;
    }
    return NMO_OK;
}
bool flow_storage_valid(nmo_object_repository_t *repo, const flow_role_t *v,
                        const nmo_parameter_state_t *p)
{
    if (!nmo_guid_equals(p->type_guid, v->type) || (int)p->mode != v->storage_mode || !p->has_state)
        return false;
    if (p->mode == CKPARAM_MODE_BUFFER)
        return !p->subchunk && !nmo_parameter_object_id(p) && nmo_guid_is_null(p->manager_guid) &&
               !p->manager_value && p->buffer_data.count == v->byte_count &&
               (!v->byte_count || !memcmp(p->buffer_data.data, v->bytes, v->byte_count));
    if (p->mode == CKPARAM_MODE_MANAGER)
        return !p->subchunk && !nmo_parameter_object_id(p) &&
               nmo_guid_equals(p->manager_guid, v->manager_guid) &&
               p->manager_value == v->manager_index;
    if (p->mode == CKPARAM_MODE_OBJECT) {
        nmo_object_t *target =
            v->reference_file_id ? nmo_object_repository_find_by_file_id(repo, v->reference_file_id)
                                 : NULL;
        return !p->subchunk && nmo_guid_is_null(p->manager_guid) && !p->manager_value &&
               nmo_parameter_object_id(p) == (target ? target->id : 0);
    }
    return p->mode == CKPARAM_MODE_SUBCHUNK && nmo_guid_is_null(p->manager_guid) &&
           !p->manager_value && !nmo_parameter_object_id(p) &&
           flow_chunks_equal(p->subchunk, v->value_chunk, 0);
}
/* Values and types that are stored as more than a fixed buffer. */
static bool stored_port(nmo_context_t *ctx, const flow_ast_item_t *v)
{
    if (v->as.port.lane == FLOW_PORT_TARGET)
        return true;
    nmo_guid_t g;
    if (v->as.port.pulse || flow_native_type(ctx, v->as.port.type.text.data, &g, NULL) != NMO_OK)
        return false;
    const nmo_type_descriptor_t *t =
        nmo_type_registry_find_by_guid(nmo_context_get_type_registry(ctx), g);
    return t && (nmo_guid_equals(g, CKPGUID_MESSAGE) || nmo_guid_equals(g, CKPGUID_ATTRIBUTE) ||
                 ((!t->size || t->category & (NMO_TYPE_CATEGORY_POINTER | NMO_TYPE_CATEGORY_ARRAY)) &&
                  !(t->category & NMO_TYPE_CATEGORY_OBJECT_REF) &&
                  !nmo_guid_equals(g, CKPGUID_STRING)));
}
static bool stored_value(const flow_ast_expr_t *value)
{
    static const char *const constructors[] = {"object", "saved_value", "subchunk", "message",
                                               "attribute"};
    const flow_ast_arguments_t *arguments;
    const char *name = flow_literal_call(value, &arguments);
    if (!name || !arguments)
        return false;
    for (size_t i = 0; i < sizeof(constructors) / sizeof(*constructors); i++)
        if (!strcmp(name, constructors[i]))
            return true;
    return false;
}
static bool stored(nmo_context_t *ctx, flow_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        flow_ast_items_t children;
        bool found = false;
        switch (v->kind) {
        case FLOW_ITEM_PORT:
            found = stored_port(ctx, v) || stored_value(v->as.port.value);
            break;
        case FLOW_ITEM_REG:
        case FLOW_ITEM_CONST:
            found = stored_value(v->as.variable.value);
            break;
        case FLOW_ITEM_REF:
            found = stored_value(v->as.ref.selector);
            break;
        case FLOW_ITEM_EXTERN_OBJECT:
            found = stored_value(v->as.extern_object.value);
            break;
        default:
            break;
        }
        if (found || (flow_ast_item_children(v, &children) && stored(ctx, children)))
            return true;
    }
    return false;
}
bool flow_source_uses_storage(nmo_context_t *ctx, const flow_ast_t *tree)
{
    flow_ast_items_t items;
    for (size_t i = 0; i < tree->root_count; i++) {
        const flow_ast_root_t *root = tree->roots[i];
        if ((root->kind == FLOW_ROOT_CONST && stored_value(root->as.constant.value)) ||
            (root->kind == FLOW_ROOT_EXTERN && root->as.item->kind == FLOW_ITEM_EXTERN_OBJECT &&
             stored_value(root->as.item->as.extern_object.value)) ||
            (flow_ast_root_children(root, &items) && stored(ctx, items)))
            return true;
    }
    return false;
}
