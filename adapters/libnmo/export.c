#include "internal.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_file_state.h"
#include "fs.h"
#include "instances.h"
#include "lift.h"
#include "object_snapshot.h"
#include "pulse_snapshot.h"
#include "raw_topology.h"
#include "structure.h"
#include "view.h"
#include "src/build/literal.h"
#include "src/decompile/parameter_names.h"
#include "src/decompile/value_names.h"
#include "constant_pins.h"
#include "type_names.h"
#include "src/language/literal.h"
#include "src/language/block.h"
#include "src/documents/objects.h"
#include "src/language/readable.h"
#include "src/model/ascii.h"
#include "src/model/member_text.h"
#include "src/model/parameter_types.h"
#include "behavior/nmo_behavior_view.h"
#include "behavior/nmo_script_model.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_ref.h"
#include "object/nmo_ref_graph.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "core/nmo_arena.h"
#include "format/nmo_chunk.h"
#include "object/builtin/nmo_attributemanager_schemas.h"
#include "type/nmo_type_query.h"
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *raw_kind(uint32_t c)
{
    switch (c) {
    case NMO_CID_BEHAVIOR:
        return "behavior";
    case NMO_CID_BEHAVIORIO:
        return "io";
    case NMO_CID_BEHAVIORLINK:
        return "link";
    case NMO_CID_PARAMETEROPERATION:
        return "operation";
    case NMO_CID_PARAMETER:
    case NMO_CID_PARAMETERIN:
    case NMO_CID_PARAMETEROUT:
    case NMO_CID_PARAMETERLOCAL:
        return "parameter";
    default:
        return NULL;
    }
}
/* ---- Raw records ------------------------------------------------------- */

/* The records of a decompiled file are values of the syntax tree, built in the
 * arena of the tree that will hold them. A failed allocation or an object
 * that cannot be represented sets `failed`. */
typedef struct records {
    nmf_arena_t *arena;
    const nmo_object_repository_t *repo;
    bool failed;
} records_t;

static nmf_ast_value_t *make(records_t *b, nmf_value_kind_t kind)
{
    nmf_ast_value_t *v = nmf_arena_alloc(b->arena, sizeof(*v));
    if (v)
        v->kind = kind;
    else
        b->failed = true;
    return v;
}
static nmf_ast_value_t *number(records_t *b, uint64_t x)
{
    nmf_ast_value_t *v = make(b, NMF_VALUE_UNSIGNED);
    if (v)
        v->as.unsigned_integer = x;
    return v;
}
/* Written with a sign only when it has one, as the text reads back. */
static nmf_ast_value_t *integer(records_t *b, int64_t x)
{
    if (x >= 0)
        return number(b, (uint64_t)x);
    nmf_ast_value_t *v = make(b, NMF_VALUE_SIGNED);
    if (v)
        v->as.signed_integer = x;
    return v;
}
static nmf_ast_value_t *bytes(records_t *b, const void *p, size_t n)
{
    nmf_ast_value_t *v = make(b, NMF_VALUE_BYTES);
    if (!v)
        return NULL;
    v->as.text = nmf_literal_encode_bytes(b->arena, p, n);
    if (!v->as.text.data)
        b->failed = true;
    return v->as.text.data ? v : NULL;
}
static nmf_ast_value_t *guid(records_t *b, nmo_guid_t g)
{
    nmf_ast_value_t *v = make(b, NMF_VALUE_GUID);
    nmf_buffer_t text = {0};
    nmf_printf(&text, "%08x-%08x", g.d1, g.d2);
    if (v && !text.failed)
        v->as.text = nmf_arena_text(b->arena, text.data, text.size);
    if (!v || text.failed || !v->as.text.data)
        b->failed = true;
    free(text.data);
    return v;
}
/* A record under construction; its fields keep the order they are added in. */
typedef struct record {
    nmf_ast_value_t *value;
    size_t capacity;
} record_t;
static record_t record(records_t *b)
{
    return (record_t){make(b, NMF_VALUE_RECORD), 0};
}
static void put(records_t *b, record_t *r, const char *key, nmf_ast_value_t *value)
{
    if (!r->value || !value) {
        b->failed = true;
        return;
    }
    size_t count = r->value->as.record.count;
    if (count == r->capacity) {
        size_t capacity = r->capacity ? r->capacity * 2 : 16;
        nmf_ast_field_t *fields = nmf_arena_alloc(b->arena, capacity * sizeof(*fields));
        if (!fields) {
            b->failed = true;
            return;
        }
        if (count)
            memcpy(fields, r->value->as.record.fields, count * sizeof(*fields));
        r->value->as.record.fields = fields;
        r->capacity = capacity;
    }
    nmf_text_t name = nmf_arena_text(b->arena, key, strlen(key));
    if (!name.data) {
        b->failed = true;
        return;
    }
    r->value->as.record.fields[count] = (nmf_ast_field_t){name, value};
    r->value->as.record.count = count + 1;
}

static void behavior_fields(records_t *b, record_t *v, const nmo_behavior_state_t *s)
{
    put(b, v, "flags", number(b, s->flags));
    put(b, v, "runtime_flags", number(b, s->runtime_flags));
    put(b, v, "priority", integer(b, s->priority));
    put(b, v, "compatible_class", integer(b, s->compatible_class_id));
}

static nmf_ast_behavior_state_t saved_behavior(records_t *b, const nmo_object_t *object)
{
    if (!object || object->class_id != NMO_CID_BEHAVIOR || !object->state)
        return (nmf_ast_behavior_state_t){0};
    const nmo_behavior_state_t *s = object->state;
    record_t state = record(b);
    behavior_fields(b, &state, s);
    put(b, &state, "version", number(b, s->block_version));
    bool visible = s->runtime_flags || (s->flags & (CKBEHAVIOR_ACTIVE | CKBEHAVIOR_LOCKED)) ||
                   (s->priority && !(s->flags & CKBEHAVIOR_USEFUNCTION));
    return (nmf_ast_behavior_state_t){state.value, visible};
}

static void project_behavior_records(records_t *b, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count && !b->failed; i++) {
        nmf_ast_record_t *record = &records[i];
        if (record->behavior_file_id && !record->data) {
            const nmo_object_t *object = nmo_object_repository_find_by_file_id(b->repo, record->behavior_file_id);
            record->behavior_state = saved_behavior(b, object);
        }
        const nmf_ast_item_t *item = record->item;
        if (item && item->kind == NMF_ITEM_GRAPH)
            project_behavior_records(b, item->as.graph.records, item->as.graph.record_count);
    }
}

static nmf_ast_value_t *list(records_t *b, size_t count)
{
    nmf_ast_value_t *v = make(b, NMF_VALUE_ARRAY);
    if (!v)
        return NULL;
    v->as.array.items = nmf_arena_alloc(b->arena, (count ? count : 1) * sizeof(*v->as.array.items));
    v->as.array.count = count;
    if (!v->as.array.items)
        b->failed = true;
    return v->as.array.items ? v : NULL;
}
static nmf_ast_value_t *word_values(records_t *b, const uint32_t *words, size_t count)
{
    nmf_ast_value_t *v = count && !words ? NULL : list(b, count);
    if (!v) {
        b->failed = true;
        return NULL;
    }
    for (size_t i = 0; i < count; i++)
        v->as.array.items[i] = number(b, words[i]);
    return v;
}
static nmf_ast_value_t *words(records_t *b, const nmo_chunk_array_t *a)
{
    return word_values(b, a->data, a->count);
}
static nmf_ast_value_t *chunk(records_t *b, const nmo_chunk_t *c, unsigned depth)
{
    if (!c)
        return make(b, NMF_VALUE_NONE);
    if (depth > 64 || (c->chunks.count && !c->chunks.data)) {
        b->failed = true;
        return NULL;
    }
    record_t v = record(b);
    put(b, &v, "class_id", number(b, c->class_id));
    put(b, &v, "data_version", number(b, c->data_version));
    put(b, &v, "chunk_version", number(b, c->chunk_version));
    put(b, &v, "chunk_class_id", number(b, c->chunk_class_id));
    put(b, &v, "options",
        number(b, c->chunk_options & ~(NMO_CHUNK_DONTDELETE_PTR | NMO_CHUNK_DONTDELETE_PARSER)));
    put(b, &v, "data", words(b, &c->data));
    put(b, &v, "ids", words(b, &c->ids));
    put(b, &v, "chunk_refs", words(b, &c->chunk_refs));
    put(b, &v, "managers", words(b, &c->managers));
    nmf_ast_value_t *children = list(b, c->chunks.count);
    for (size_t i = 0; children && !b->failed && i < c->chunks.count; i++)
        children->as.array.items[i] = chunk(b, ((nmo_chunk_t **)c->chunks.data)[i], depth + 1);
    put(b, &v, "chunks", children);
    return v.value;
}
static nmf_ast_value_t *reference(records_t *b, const nmo_ref_t *r)
{
    record_t v = record(b);
    put(b, &v, "state", number(b, r->state));
    put(b, &v, "id", number(b, r->state == NMO_REF_RESOLVED ? nmf_file_id(b->repo, r->id) : r->raw_id));
    return v.value;
}
static nmf_ast_value_t *lane(records_t *b, const nmo_array_t *a)
{
    const nmo_behavior_ref_t *r = a->data;
    nmf_ast_value_t *v = a->count && !r ? NULL : list(b, a->count);
    if (!v) {
        b->failed = true;
        return NULL;
    }
    for (size_t i = 0; i < a->count; i++) {
        record_t entry = record(b);
        put(b, &entry, "ref", reference(b, &r[i].ref));
        put(b, &entry, "chunk", chunk(b, r[i].chunk, 0));
        v->as.array.items[i] = entry.value;
    }
    return v;
}
#define PUT_U(key, x) put(b, &v, key, number(b, (uint64_t)(x)))
#define PUT_I(key, x) put(b, &v, key, integer(b, (int64_t)(x)))
#define PUT_V(key, x) put(b, &v, key, (x))
#define PUT_R(key, x) PUT_V(key, reference(b, &(x)))
static nmf_ast_value_t *object_record(records_t *b, nmo_document_t *document, nmo_object_t *o,
                                       size_t ordinal, nmo_arena_t *arena,
                                       const nmo_id_remap_t *remap, nmo_status_t *status)
{
    record_t v = record(b);
    PUT_U("schema", 1);
    PUT_U("file_id", o->file_id);
    PUT_U("class_id", o->class_id);
    PUT_U("file_order", ordinal);
    PUT_U("object_flags", o->flags);
    PUT_U("save_flags", o->save_flags);
    PUT_V("raw_name", o->name ? bytes(b, o->name, strlen(o->name)) : make(b, NMF_VALUE_NONE));
    PUT_V("type_guid", guid(b, o->type_guid));
    PUT_V("original", chunk(b, o->chunk, 0));
    nmo_chunk_t *state_chunk = NULL;
    *status = nmf_state_chunk(document, o, arena, remap, &state_chunk);
    if (*status != NMO_OK)
        return NULL;
    PUT_V("saved_state", chunk(b, state_chunk, 0));
    void *state = o->state;
    if (!state) {
        PUT_U("opaque", 1);
        return v.value;
    }
    switch (o->class_id) {
    case NMO_CID_BEHAVIOR: {
        nmo_behavior_state_t *s = state;
        behavior_fields(b, &v, s);
        PUT_R("owner", s->owner);
        PUT_U("behavior_type", s->behavior_type);
        PUT_U("behavior_save_flags", s->save_flags);
        PUT_U("has_save_flags", s->has_save_flags);
        PUT_U("legacy_identifiers", s->use_legacy_identifiers);
        PUT_V("prototype", guid(b, s->block_guid));
        PUT_U("version", s->block_version);
        PUT_R("target", s->target_parameter);
        PUT_V("children", lane(b, &s->sub_behaviors));
        PUT_V("links", lane(b, &s->sub_behavior_links));
        PUT_V("operations", lane(b, &s->operations));
        PUT_V("in_parameters", lane(b, &s->in_parameters));
        PUT_V("out_parameters", lane(b, &s->out_parameters));
        PUT_V("local_parameters", lane(b, &s->local_parameters));
        PUT_V("inputs", lane(b, &s->inputs));
        PUT_V("outputs", lane(b, &s->outputs));
        PUT_U("single_activity", s->single_activity_flags);
        PUT_U("has_single_activity", s->has_single_activity);
        PUT_U("has_interface", s->has_interface);
        PUT_V("interface_original", chunk(b, s->interface_chunk, 0));
        break;
    }
    case NMO_CID_BEHAVIORIO: {
        nmo_behaviorio_state_t *s = state;
        PUT_U("io_flags", s->old_flags);
        PUT_U("has_flags", s->has_flags);
        break;
    }
    case NMO_CID_BEHAVIORLINK: {
        nmo_behaviorlink_state_t *s = state;
        PUT_I("current_delay", s->activation_delay);
        PUT_I("initial_delay", s->initial_activation_delay);
        PUT_R("source", s->in_io);
        PUT_R("destination", s->out_io);
        break;
    }
    case NMO_CID_PARAMETERIN: {
        nmo_parameterin_state_t *s = state;
        PUT_V("parameter_type", guid(b, s->type_guid));
        PUT_R("owner", s->owner);
        PUT_R("source", s->source);
        PUT_U("is_shared", s->is_shared);
        PUT_U("disabled", s->is_disabled);
        break;
    }
    case NMO_CID_PARAMETEROPERATION: {
        nmo_parameteroperation_state_t *s = state;
        PUT_V("operation", guid(b, s->operation_guid));
        PUT_R("owner", s->owner);
        PUT_R("in1", s->in1.ref);
        PUT_R("in2", s->in2.ref);
        PUT_R("result", s->out.ref);
        break;
    }
    case NMO_CID_PARAMETER:
    case NMO_CID_PARAMETEROUT:
    case NMO_CID_PARAMETERLOCAL: {
        nmo_parameter_state_t *s = state;
        PUT_V("parameter_type", guid(b, s->type_guid));
        PUT_U("storage", s->mode);
        PUT_U("has_state", s->has_state);
        PUT_V("buffer", bytes(b, s->buffer_data.data, s->buffer_data.count));
        PUT_R("object", s->object_ref);
        PUT_V("manager", guid(b, s->manager_guid));
        PUT_U("manager_value", s->manager_value);
        PUT_V("subchunk", chunk(b, s->subchunk, 0));
        if (o->class_id == NMO_CID_PARAMETERLOCAL) {
            nmo_parameterlocal_state_t *local = state;
            PUT_R("owner", local->owner);
            PUT_U("is_setting", local->is_setting);
            PUT_U("is_myself", local->is_myself);
        } else if (o->class_id == NMO_CID_PARAMETEROUT) {
            nmo_parameterout_state_t *output = state;
            PUT_R("owner", output->owner);
            nmf_ast_value_t *destinations =
                output->destination_count && !output->destination_ids
                    ? NULL
                    : list(b, output->destination_count);
            for (uint32_t i = 0; destinations && i < output->destination_count; i++)
                destinations->as.array.items[i] = reference(b, &output->destination_ids[i]);
            PUT_V("destinations", destinations);
            PUT_U("has_destinations", output->has_destinations);
        }
        break;
    }
    }
    return v.value;
}
#undef PUT_U
#undef PUT_I
#undef PUT_V
#undef PUT_R

static nmf_ast_name_t word(records_t *b, const char *text)
{
    nmf_ast_name_t name = {.text = nmf_arena_text(b->arena, text, strlen(text))};
    if (!name.text.data)
        b->failed = true;
    return name;
}
static bool names(nmf_ast_name_t name, const char *text)
{
    return name.text.size == strlen(text) && !memcmp(name.text.data, text, name.text.size);
}
/* The record's name of an object, o_<file id>. */
static nmf_ast_name_t symbol_of(records_t *b, uint32_t file_id)
{
    nmf_buffer_t text = {0};
    nmf_printf(&text, "o_%u", file_id);
    nmf_ast_name_t name = text.failed ? (nmf_ast_name_t){0} : word(b, text.data);
    b->failed |= text.failed;
    free(text.data);
    return name;
}
static bool describe(records_t *b, nmf_ast_record_t *out, const char *kind, nmo_document_t *document,
                     nmo_object_t *o, size_t ordinal, nmo_arena_t *arena,
                     const nmo_id_remap_t *remap, nmo_status_t *status)
{
    out->object = word(b, kind);
    out->symbol = !strcmp(kind, "self") ? word(b, "self") : symbol_of(b, o->file_id);
    out->data = object_record(b, document, o, ordinal, arena, remap, status);
    return !b->failed && out->data;
}
/* The node an instance is written as, `node name: Alias.Block;`. */
static bool instance_record(records_t *b, const nmf_block_instance_t *instance,
                            nmf_ast_record_t *out)
{
    nmf_ast_name_t *segments = nmf_arena_alloc(b->arena, 2 * sizeof(*segments));
    if (!segments)
        return false;
    segments[0] = word(b, instance->alias);
    segments[1] = word(b, instance->block);
    *out = (nmf_ast_record_t){.object = word(b, "node"), .symbol = word(b, instance->name),
                              .behavior_file_id = instance->graph,
                              .type = {segments, 2}};
    return !b->failed;
}
/* `import library as alias;`, unless the tree imports something under that
 * alias already. */
static void add_import(records_t *b, nmf_ast_t *ast, const char *library, const char *alias)
{
    for (size_t i = 0; i < ast->root_count; i++)
        if (ast->roots[i]->kind == NMF_ROOT_IMPORT && names(ast->roots[i]->name, alias))
            return;
    nmf_ast_root_t *root = nmf_arena_alloc(b->arena, sizeof(*root));
    if (!root) {
        b->failed = true;
        return;
    }
    root->kind = NMF_ROOT_IMPORT;
    root->name = word(b, alias);
    root->as.import.path = word(b, library).text;
    root->as.import.library = true;
    ast->roots[ast->root_count++] = root;
}
/* The imports of the libraries the items name, each once: those of the
 * instances' blocks, then those of the operations and their types. */
static void instance_imports(records_t *b, const nmf_instances_t *instances, nmf_ast_t *ast)
{
    for (size_t i = 0; instances && i < instances->block_count; i++)
        add_import(b, ast, instances->blocks[i].library, instances->blocks[i].alias);
    for (size_t i = 0; instances && i < instances->operation_count; i++) {
        const nmf_operation_instance_t *it = &instances->operations[i];
        add_import(b, ast, it->library, it->alias);
        for (size_t k = 0; k <= it->input_count; k++)
            if (it->types[k].library)
                add_import(b, ast, it->types[k].library, it->types[k].qualifier);
    }
}

static nmf_ast_value_t *operation_signature(records_t *b, const nmf_native_node_t *native)
{
    record_t signature = record(b);
    put(b, &signature, "guid", guid(b, nmf_libnmo_guid(native->operation)));
    nmf_ast_value_t *inputs = list(b, 2);
    if (inputs) {
        inputs->as.array.items[0] = guid(b, nmf_libnmo_guid(native->signature.input1));
        inputs->as.array.items[1] = guid(b, nmf_libnmo_guid(native->signature.input2));
    }
    put(b, &signature, "inputs", inputs);
    put(b, &signature, "result", guid(b, nmf_libnmo_guid(native->signature.result)));
    return signature.value;
}

static void native_metadata_in(records_t *b, nmf_ast_t *ast, const nmf_instances_t *instances,
                                nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count && !b->failed; ++i) {
        nmf_ast_record_t *record = &records[i];
        const nmf_native_node_t *native = record->type.count == 2
            ? nmf_instances_native(instances, record->file_id) : NULL;
        if (native) {
            add_import(b, ast, native->library, native->alias);
            if (native->operation.d1 || native->operation.d2)
                record->operation = operation_signature(b, native);
            if (native->cell_type.d1 || native->cell_type.d2)
                record->cell_type = guid(b, nmf_libnmo_guid(native->cell_type));
        }
        const nmf_ast_item_t *item = record->item;
        if (item && item->kind == NMF_ITEM_GRAPH)
            native_metadata_in(b, ast, instances, item->as.graph.records, item->as.graph.record_count);
    }
}

/* Native catalogs are needed only once a node of theirs actually replaces a
 * raw record. Keep their imports with the original prefix. */
static nmo_status_t add_native_metadata(records_t *b, nmf_ast_t *ast, const nmf_instances_t *instances,
                                        size_t prefix, size_t first_script, nmf_arena_t *scratch)
{
    const size_t end = ast->root_count;
    for (size_t i = first_script; i < end; ++i) {
        const nmf_ast_root_t *root = ast->roots[i];
        native_metadata_in(b, ast, instances, root->as.script.records, root->as.script.record_count);
    }
    if (b->failed)
        return NMO_ERR_NOMEM;
    const size_t added = ast->root_count - end;
    if (!added)
        return NMO_OK;
    nmf_ast_root_t **imports = nmf_arena_alloc(scratch, added * sizeof(*imports));
    if (!imports)
        return NMO_ERR_NOMEM;
    memcpy(imports, ast->roots + end, added * sizeof(*imports));
    memmove(ast->roots + prefix + added, ast->roots + prefix, (end - prefix) * sizeof(*imports));
    memcpy(ast->roots + prefix, imports, added * sizeof(*imports));
    return NMO_OK;
}

/* ---- Operations as items ------------------------------------------------ */

static nmf_ast_type_ref_t written(records_t *b, const nmf_written_type_t *t)
{
    return (nmf_ast_type_ref_t){
        .qualifier = t->qualifier ? word(b, t->qualifier) : (nmf_ast_name_t){0},
        .name = word(b, t->name)};
}

typedef enum retained_operation {
    OPERATION_RAW,
    OPERATION_SELECTED,
    OPERATION_WRITTEN,
} retained_operation_t;

/* What reads or is read, as a connection names it: the record of an object,
 * or a parameter of an operation written in this body. A null selection
 * means the flat script body, where all verified operations are items. */
static nmf_ast_expr_t *endpoint_of(records_t *b, const nmf_instances_t *instances,
                                   const retained_operation_t *operations,
                                   uint32_t file_id, int port)
{
    size_t member = 0;
    const nmf_operation_instance_t *owner =
        port < 0 ? nmf_instances_operation(instances, file_id, &member) : NULL;
    if (owner && member && (!operations || operations[owner - instances->operations] != OPERATION_RAW)) {
        file_id = owner->members[0];
        port = (int)member - 1;
    }
    nmf_ast_expr_t *e = nmf_arena_alloc(b->arena, sizeof(*e));
    nmf_ast_postfix_t *step = port >= 0 ? nmf_arena_alloc(b->arena, sizeof(*step)) : NULL;
    nmf_ast_expr_t *index = port >= 0 ? nmf_arena_alloc(b->arena, sizeof(*index)) : NULL;
    if (!e || (port >= 0 && (!step || !index))) {
        b->failed = true;
        return NULL;
    }
    *e = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH};
    e->as.path.name = symbol_of(b, file_id);
    if (port >= 0) {
        *index = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = number(b, port < 2 ? port : 0)};
        *step = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_PORT};
        step->as.port.lane = word(b, port < 2 ? "pin" : "pout");
        step->as.port.index = index;
        e->as.path.postfix = step;
        e->as.path.count = 1;
    }
    return e;
}
/* An operation's record and the connections that say what each input reads
 * and what its output writes; how many records were written. */
static size_t operation_records(records_t *b, const nmf_instances_t *instances,
                                const retained_operation_t *operations,
                                const nmf_operation_instance_t *it, nmf_ast_record_t *out)
{
    size_t capacity = 3 + it->destination_count;
    nmf_ast_item_t *items = nmf_arena_alloc(b->arena, capacity * sizeof(*items));
    if (!items) {
        b->failed = true;
        return 0;
    }
    memset(items, 0, capacity * sizeof(*items));
    nmf_ast_item_t *o = &items[0];
    o->kind = NMF_ITEM_OPERATION;
    o->as.operation.name = symbol_of(b, it->members[0]);
    o->as.operation.operation = (nmf_ast_type_ref_t){.qualifier = word(b, it->alias), .name = word(b, it->name)};
    o->as.operation.function.result = written(b, &it->types[0]);
    o->as.operation.function.input_count = it->input_count;
    for (size_t k = 0; k < it->input_count; k++)
        o->as.operation.function.inputs[k] = written(b, &it->types[k + 1]);
    out[0] = (nmf_ast_record_t){.object = word(b, "operation"), .symbol = o->as.operation.name,
                                .file_id = it->members[0], .item = o};
    size_t n = 1;
    for (size_t k = 0; k < it->input_count; k++) {
        if (!it->sources[k])
            continue;
        nmf_ast_item_t *link = &items[n];
        link->kind = NMF_ITEM_CONNECT;
        link->as.connect.from = endpoint_of(b, instances, operations, it->sources[k], -1);
        link->as.connect.to = endpoint_of(b, instances, operations, it->members[0], (int)k);
        out[n++] = (nmf_ast_record_t){.object = word(b, "link"), .item = link};
    }
    for (size_t k = 0; k < it->destination_count; k++) {
        nmf_ast_item_t *link = &items[n];
        link->kind = NMF_ITEM_CONNECT;
        link->as.connect.from = endpoint_of(b, instances, operations, it->members[0], 2);
        link->as.connect.to = endpoint_of(b, instances, operations, it->destinations[k], -1);
        out[n++] = (nmf_ast_record_t){.object = word(b, "link"), .item = link};
    }
    return n;
}
typedef struct root_projection {
    nmo_object_t *object;
    nmf_ast_root_t *source;
    nmf_ast_root_t *boundary;
    size_t covered; /* Zero when the root uses raw records. */
    size_t opaque;
} root_projection_t;

typedef struct root_member {
    uint32_t file_id;
    root_projection_t *root;
} root_member_t;

static bool same_member(const void *a, const void *b)
{
    return ((const root_member_t *)a)->file_id == ((const root_member_t *)b)->file_id;
}

static const root_member_t *find_member(const nmf_set_t *members, uint32_t file_id)
{
    const root_member_t key = {.file_id = file_id};
    return nmf_set_find(members, nmf_hash_u32(file_id), &key);
}

static nmo_status_t claim_member(nmf_set_t *members, root_projection_t *root, uint32_t file_id)
{
    const root_member_t *previous = find_member(members, file_id);
    if (previous) {
        if (previous->root != root) {
            previous->root->covered = 0;
            root->covered = 0;
        }
        return NMO_OK;
    }
    root_member_t *member = nmf_arena_alloc(members->arena, sizeof(*member));
    if (!member)
        return NMO_ERR_NOMEM;
    *member = (root_member_t){.file_id = file_id, .root = root};
    return nmf_set_add(members, nmf_hash_u32(file_id), member) ? NMO_OK : NMO_ERR_NOMEM;
}

typedef struct exact_export {
    records_t *output;
    nmo_document_t *document;
    const nmo_script_model_t *model;
    const nmf_instances_t *instances;
    nmo_arena_t *chunks, *references;
    const nmo_id_remap_t *remap;
    nmo_ref_graph_t *ref_graph;
    bool scanned_refs;
} exact_export_t;

static nmo_ref_graph_t *reference_graph(exact_export_t *export)
{
    if (!export->scanned_refs) {
        const nmo_type_registry_t *types =
            nmo_context_get_type_registry(nmo_document_get_context(export->document));
        export->ref_graph = nmo_ref_graph_create(
            (nmo_object_repository_t *)export->output->repo, types, export->references);
        export->scanned_refs = true;
    }
    return export->ref_graph;
}

static nmo_status_t retain_member(const nmo_object_repository_t *repo, nmf_set_t *subtree,
                                   nmo_object_id_t id, bool allow_shared)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
    if (!object || !object->file_id || !raw_kind(object->class_id))
        return NMO_ERR_NOT_SUPPORTED;
    const uint64_t hash = nmf_hash_pointer(object);
    if (nmf_set_find(subtree, hash, object))
        return allow_shared ? NMO_OK : NMO_ERR_NOT_SUPPORTED;
    return nmf_set_add(subtree, hash, object) ? NMO_OK : NMO_ERR_NOMEM;
}

static nmo_status_t retain_subtree(const exact_export_t *export, nmo_object_id_t id,
                                   unsigned depth, nmf_set_t *subtree)
{
    const nmo_script_model_t *model = export->model;
    const nmo_script_node_t *node = nmo_script_model_find_node(model, id);
    if (!node || depth > NMF_GRAPH_DEPTH_MAX)
        return NMO_ERR_NOT_SUPPORTED;
    const nmo_object_repository_t *repo = export->output->repo;
    NMO_RETURN_IF_ERROR(retain_member(repo, subtree, id, false));
    const nmo_script_io_t *ios = nmo_script_model_ios(model, NULL);
    for (size_t i = 0; i < node->input_count + node->output_count; ++i)
        NMO_RETURN_IF_ERROR(retain_member(repo, subtree, ios[node->first_io + i].id, false));
    const nmo_script_param_t *params = nmo_script_model_params(model, NULL);
    for (size_t i = 0; i < node->param_count; ++i) {
        const nmo_script_param_t *param = &params[node->first_param + i];
        /* The exact behavior records retain every ordered lane occurrence.
         * Store the parameter record itself only once in this subtree. */
        const bool shared = param->role == NMO_SCRIPT_PARAM_INPUT || param->role == NMO_SCRIPT_PARAM_OUTPUT;
        NMO_RETURN_IF_ERROR(retain_member(repo, subtree, param->id, shared));
    }
    const nmo_script_operation_t *ops = nmo_script_model_operations(model, NULL);
    for (size_t i = 0; i < node->operation_count; ++i) {
        const nmo_script_operation_t *op = &ops[node->first_operation + i];
        NMO_RETURN_IF_ERROR(retain_member(repo, subtree, op->id, false));
        for (size_t j = 0; j < op->param_count; ++j)
            NMO_RETURN_IF_ERROR(retain_member(repo, subtree, params[op->first_param + j].id, false));
    }
    const nmo_script_link_t *links = nmo_script_model_links(model, NULL);
    for (size_t i = 0; i < node->link_count; ++i)
        NMO_RETURN_IF_ERROR(retain_member(repo, subtree, links[node->first_link + i].id, false));
    const nmo_object_id_t *children = nmo_script_model_children(model, NULL);
    for (size_t i = 0; i < node->child_count; ++i)
        NMO_RETURN_IF_ERROR(retain_subtree(export, children[node->first_child + i], depth + 1, subtree));
    return NMO_OK;
}

static bool same_control_link(const void *a, const void *b)
{
    return ((const nmf_anchor_edge_t *)a)->identity == ((const nmf_anchor_edge_t *)b)->identity;
}

static nmo_status_t index_control_links(nmf_set_t *links, nmf_anchor_edges_t edges)
{
    for (size_t i = 0; i < edges.count; ++i) {
        const nmf_anchor_edge_t *link = &edges.items[i];
        if (!link->identity || !link->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        const void *found = nmf_set_add(links, nmf_hash_u32(link->identity), link);
        if (found != link)
            return found ? NMO_ERR_NOT_SUPPORTED : NMO_ERR_NOMEM;
    }
    return NMO_OK;
}

/* The parent projection will also resolve each end to a visible pulse port
 * with the required direction. It never sees the child's private endpoints. */
static bool parent_control_ref(const nmf_set_t *links, const nmo_ref_edge_t *edge, const nmo_object_t *port)
{
    if (port->class_id != NMO_CID_BEHAVIORIO || edge->to != port->id || !edge->field_path)
        return false;
    const nmf_anchor_edge_t key = {.identity = edge->from};
    const nmf_anchor_edge_t *link = nmf_set_find(links, nmf_hash_u32(key.identity), &key);
    return link && ((link->source == port->id && !strcmp(edge->field_path, "in_io")) ||
                    (link->target == port->id && !strcmp(edge->field_path, "out_io")));
}

static bool parent_data_ref(const nmo_ref_edge_t *edge, const nmo_object_t *member,
                            const nmo_object_t *peer, nmf_data_link_snapshot_t *link)
{
    if (!peer || !edge->field_path ||
        (member->class_id != NMO_CID_PARAMETERIN && member->class_id != NMO_CID_PARAMETEROUT))
        return false;
    const nmo_object_t *holder = edge->from == member->id ? member : peer;
    const nmo_object_t *value = edge->to == member->id ? member : peer;
    const bool output_or_local = value->class_id == NMO_CID_PARAMETEROUT ||
                                 value->class_id == NMO_CID_PARAMETERLOCAL;
    if (holder->class_id == NMO_CID_PARAMETERIN && !strcmp(edge->field_path, "source") &&
        (value->class_id == NMO_CID_PARAMETERIN || output_or_local)) {
        *link = (nmf_data_link_snapshot_t){.source = value->id, .target = holder->id};
        return true;
    }
    if (holder->class_id == NMO_CID_PARAMETEROUT && output_or_local &&
        !strcmp(edge->field_path, "destination_ids")) {
        *link = (nmf_data_link_snapshot_t){.source = holder->id, .target = value->id};
        return true;
    }
    return false;
}

typedef struct projected_graph {
    nmo_object_id_t owner;
    const nmf_pulse_graph_snapshot_t *graph;
    const struct projected_graph *parent;
} projected_graph_t;

static bool ancestor_exposes(const projected_graph_t *ancestor, nmo_object_id_t child,
                             const nmo_ref_edge_t *edge, const nmo_object_t *param)
{
    if (edge->to != param->id || !edge->field_path)
        return false;
    nmf_port_kind_t lane;
    if (param->class_id == NMO_CID_PARAMETERIN && !strcmp(edge->field_path, "in_parameters"))
        lane = NMF_PORT_IN;
    else if (param->class_id == NMO_CID_PARAMETEROUT && !strcmp(edge->field_path, "out_parameters"))
        lane = NMF_PORT_OUT;
    else
        return false;
    for (; ancestor; child = ancestor->owner, ancestor = ancestor->parent) {
        if (ancestor->owner != edge->from)
            continue;
        const nmf_pulse_graph_snapshot_t *graph = ancestor->graph;
        const nmf_data_slots_snapshot_t slots = graph->data[lane];
        if (edge->index >= slots.count)
            return false;
        const nmf_data_slot_snapshot_t *slot = &slots.items[edge->index];
        return slot->object.identity == param->id && slot->exposed_child &&
               slot->exposed_child <= graph->node_count &&
               graph->nodes[slot->exposed_child - 1].object.identity == child;
    }
    return false;
}

/* Keep structural ownership and the links the parent can assert. */
static nmo_status_t retained_boundary(exact_export_t *export, const nmf_set_t *subtree,
                                       nmo_object_id_t child, const projected_graph_t *parent,
                                       const nmf_set_t *parent_links, nmf_retained_graph_t *retained,
                                       bool *crosses_control, bool *exposes_parameter)
{
    nmo_ref_graph_t *graph = reference_graph(export);
    if (!graph)
        return NMO_ERR_NOT_SUPPORTED;
    const nmo_ref_direction_t directions[] = {NMO_REF_DIR_INCOMING, NMO_REF_DIR_OUTGOING};
    for (size_t i = 0; i < subtree->capacity; ++i) {
        const nmo_object_t *object = subtree->keys[i];
        if (!object)
            continue;
        for (size_t d = 0; d < sizeof(directions) / sizeof(*directions); ++d) {
            nmo_ref_edge_t *edges = NULL;
            size_t count = 0;
            NMO_RETURN_IF_ERROR(nmo_ref_graph_get_object_edges(graph, object->id, directions[d], &edges, &count));
            for (size_t j = 0; j < count; ++j) {
                const nmo_ref_edge_t *edge = &edges[j];
                const nmo_object_id_t other = directions[d] == NMO_REF_DIR_INCOMING ? edge->from : edge->to;
                const nmo_object_t *peer = nmo_object_repository_find_by_id(export->output->repo, other);
                if (peer && nmf_set_find(subtree, nmf_hash_pointer(peer), peer))
                    continue;
                if (object->id == child && other == parent->owner && edge->field_path &&
                    ((edge->from == parent->owner && !strcmp(edge->field_path, "sub_behaviors")) ||
                     (edge->from == child && !strcmp(edge->field_path, "owner_id"))))
                    continue;
                if (ancestor_exposes(parent, child, edge, object)) {
                    *exposes_parameter = true;
                    continue;
                }
                if (parent_control_ref(parent_links, edge, object)) {
                    *crosses_control = true;
                    continue;
                }
                nmf_data_link_snapshot_t link;
                if (!parent_data_ref(edge, object, peer, &link))
                    return NMO_ERR_NOT_SUPPORTED;
                nmf_data_link_snapshot_t *expected = nmf_arena_alloc(subtree->arena, sizeof(*expected));
                if (!expected)
                    return NMO_ERR_NOMEM;
                link.next = retained->boundary_links;
                *expected = link;
                retained->boundary_links = expected;
            }
        }
    }
    return NMO_OK;
}

static bool in_subtree(const nmf_set_t *subtree, const nmo_object_t *object)
{
    return object && nmf_set_find(subtree, nmf_hash_pointer(object), object);
}

static bool operation_in_subtree(const nmf_operation_instance_t *op, const nmo_object_repository_t *repo,
                                 const nmf_set_t *subtree)
{
    for (size_t i = 1; i < sizeof(op->members) / sizeof(*op->members); ++i)
        if (!in_subtree(subtree, nmo_object_repository_find_by_file_id(repo, op->members[i])))
            return false;
    for (size_t i = 0; i < op->input_count; ++i)
        if (op->sources[i] &&
            !in_subtree(subtree, nmo_object_repository_find_by_file_id(repo, op->sources[i])))
            return false;
    for (size_t i = 0; i < op->destination_count; ++i)
        if (!in_subtree(subtree, nmo_object_repository_find_by_file_id(repo, op->destinations[i])))
            return false;
    return true;
}

static nmo_status_t retained_operations(const exact_export_t *export, const nmf_set_t *subtree,
                                        const nmf_pulse_node_snapshot_t *node, bool connected,
                                        retained_operation_t **out, size_t *record_capacity)
{
    const nmf_instances_t *instances = export->instances;
    if (!instances || !instances->operation_count)
        return NMO_OK;
    const nmo_object_repository_t *repo = export->output->repo;
    retained_operation_t *operations =
        nmf_arena_alloc(subtree->arena, instances->operation_count * sizeof(*operations));
    if (!operations)
        return NMO_ERR_NOMEM;
    *out = operations;
    for (size_t i = 0; i < instances->operation_count; ++i) {
        const nmf_operation_instance_t *op = &instances->operations[i];
        const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, op->members[0]);
        if (!in_subtree(subtree, object))
            continue;
        const nmo_script_operation_t *model = nmo_script_model_find_operation(export->model, object->id);
        if (!model || model->graph_id != node->object.identity || !operation_in_subtree(op, repo, subtree)) {
            if (connected)
                return NMO_ERR_NOT_SUPPORTED;
            continue;
        }
        operations[i] = OPERATION_SELECTED;
        /* The four members cover the declaration and up to two input links. */
        if (op->destination_count > SIZE_MAX - *record_capacity)
            return NMO_ERR_NOMEM;
        *record_capacity += op->destination_count;
    }
    return NMO_OK;
}

typedef struct retained_node {
    const nmo_object_t *object;
    nmf_text_t name;
    bool written;
} retained_node_t;

static bool instance_in_subtree(const nmf_block_instance_t *instance, const nmo_object_repository_t *repo,
                                const nmf_set_t *subtree, nmo_object_id_t child)
{
    for (size_t i = 0; i < instance->member_count; ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, instance->members[i]);
        if (!in_subtree(subtree, object) || object->id == child)
            return false;
    }
    return true;
}

static nmo_status_t retained_nodes(const exact_export_t *export, const nmf_set_t *subtree,
                                   const nmf_pulse_node_snapshot_t *node, bool connected,
                                   retained_node_t **out, nmf_set_t *repeated)
{
    const nmf_instances_t *instances = export->instances;
    if (!instances || !instances->block_count)
        return NMO_OK;
    const nmo_object_repository_t *repo = export->output->repo;
    nmf_set_t names_seen = {.arena = subtree->arena, .same = nmf_set_same_text};
    retained_node_t *nodes = nmf_arena_alloc(subtree->arena, instances->block_count * sizeof(*nodes));
    if (!nodes)
        return NMO_ERR_NOMEM;
    *out = nodes;
    for (size_t i = 0; i < instances->block_count; ++i) {
        const nmf_block_instance_t *instance = &instances->blocks[i];
        const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, instance->graph);
        if (!in_subtree(subtree, object))
            continue;
        const nmo_script_node_t *model_node = nmo_script_model_find_node(export->model, object->id);
        const nmf_text_t name = {object->name, object->name ? strlen(object->name) : 0};
        if (!model_node || model_node->parent_id != node->object.identity ||
            !instance_in_subtree(instance, repo, subtree, node->object.identity)) {
            if (connected && name.size && nmf_literal_valid_utf8(name))
                return NMO_ERR_NOT_SUPPORTED;
            continue;
        }
        nodes[i] = (retained_node_t){.object = object, .name = name};
        const uint64_t hash = nmf_hash_text(name);
        const void *found = nmf_set_add(&names_seen, hash, &nodes[i].name);
        if (!found || (found != &nodes[i].name && !nmf_set_add(repeated, hash, found)))
            return NMO_ERR_NOMEM;
    }
    return NMO_OK;
}

static bool reserved_raw_symbol(const char *name)
{
    /* Raw member records reserve self and o_<file ID> in this body. */
    return !strcmp(name, "self") ||
           (!strncmp(name, "o_", 2) && name[2] >= '1' && name[2] <= '9' &&
            !name[2 + strspn(name + 2, "0123456789")]);
}

static bool retained_node_record(records_t *b, const nmf_block_instance_t *instance,
                                 const retained_node_t *node, const nmf_set_t *repeated,
                                 nmf_ast_record_t *out)
{
    if (!instance_record(b, instance, out))
        return false;
    const nmf_text_t name = node->name;
    const bool utf8 = nmf_literal_valid_utf8(name);
    if (name.size && utf8 && !reserved_raw_symbol(name.data) &&
        !nmf_set_find(repeated, nmf_hash_text(name), &name))
        return true;
    if (!name.data)
        out->raw_name = make(b, NMF_VALUE_NONE);
    else if (utf8) {
        out->raw_name = make(b, NMF_VALUE_STRING);
        if (out->raw_name)
            out->raw_name->as.text = out->symbol.text;
    } else
        out->raw_name = bytes(b, name.data, name.size);
    out->file_id = instance->graph;
    out->symbol = symbol_of(b, out->file_id);
    return !b->failed;
}

static nmo_status_t retained_graph(exact_export_t *export, const nmf_pulse_node_snapshot_t *node,
                                   const projected_graph_t *parent, const nmf_set_t *parent_links,
                                   nmf_set_t *covered, size_t *opaque)
{
    const nmo_object_id_t child = node->object.identity;
    nmf_set_t subtree = {.arena = covered->arena, .same = nmf_set_same_pointer};
    NMO_RETURN_IF_ERROR(retain_subtree(export, child, 0, &subtree));
    nmf_retained_graph_t *retained = node->graph->retained;
    bool crosses_control = false, exposes_parameter = false;
    NMO_RETURN_IF_ERROR(retained_boundary(export, &subtree, child, parent, parent_links, retained,
                                          &crosses_control, &exposes_parameter));
    const bool connected = crosses_control || retained->boundary_links || exposes_parameter;
    size_t record_capacity = subtree.count;
    retained_operation_t *operations = NULL;
    retained_node_t *nodes = NULL;
    nmf_set_t repeated = {.arena = subtree.arena, .same = nmf_set_same_text};
    if (!node->retained_native) {
        NMO_RETURN_IF_ERROR(retained_operations(export, &subtree, node, connected, &operations,
                                                 &record_capacity));
        NMO_RETURN_IF_ERROR(retained_nodes(export, &subtree, node, connected, &nodes, &repeated));
    }
    if (retained->boundary_links || exposes_parameter) {
        const nmo_object_t *object = nmo_object_repository_find_by_id(export->output->repo, child);
        const nmo_type_registry_t *types =
            nmo_context_get_type_registry(nmo_document_get_context(export->document));
        NMO_RETURN_IF_ERROR(nmf_libnmo_retained_data(export->output->repo, types, object, &subtree, retained));
    }
    for (size_t i = 0; i < subtree.capacity; ++i) {
        const nmo_object_t *object = subtree.keys[i];
        if (!object)
            continue;
        const uint64_t hash = nmf_hash_u32(object->file_id);
        if (nmf_set_find(covered, hash, &object->file_id))
            return NMO_ERR_NOT_SUPPORTED;
        if (!nmf_set_add(covered, hash, &object->file_id))
            return NMO_ERR_NOMEM;
    }
    records_t *b = export->output;
    if (record_capacity > SIZE_MAX / sizeof(nmf_ast_record_t))
        return NMO_ERR_NOMEM;
    nmf_ast_record_t *records = nmf_arena_alloc(b->arena, record_capacity * sizeof(*records));
    if (!records)
        return NMO_ERR_NOMEM;
    const size_t count = nmo_object_repository_get_count(b->repo);
    size_t next = 1;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *object = nmo_object_repository_get_by_index(b->repo, i);
        if (!in_subtree(&subtree, object))
            continue;
        const bool self = object->id == child;
        const nmf_operation_instance_t *op =
            operations && !self ? nmf_instances_operation(export->instances, object->file_id, NULL) : NULL;
        if (op) {
            retained_operation_t *state = &operations[op - export->instances->operations];
            if (*state == OPERATION_SELECTED) {
                next += operation_records(b, export->instances, operations, op, &records[next]);
                if (b->failed)
                    return NMO_ERR_NOMEM;
                *state = OPERATION_WRITTEN;
            }
            if (*state == OPERATION_WRITTEN)
                continue;
        }
        const nmf_block_instance_t *instance =
            nodes && !self ? nmf_instances_owner(export->instances, object->file_id) : NULL;
        if (instance) {
            retained_node_t *nested = &nodes[instance - export->instances->blocks];
            if (nested->object) {
                if (!nested->written && !retained_node_record(b, instance, nested, &repeated, &records[next++]))
                    return NMO_ERR_NOMEM;
                nested->written = true;
                continue;
            }
        }
        nmo_status_t status = NMO_OK;
        const char *kind = self && !node->retained_native ? "self" : raw_kind(object->class_id);
        if (!describe(b, &records[self ? 0 : next++], kind,
                      export->document, object, i, export->chunks, export->remap, &status))
            return status == NMO_OK ? NMO_ERR_NOMEM : status;
        *opaque += !object->state;
        nmo_arena_reset(export->chunks);
    }
    retained->records = records;
    retained->count = next;
    return NMO_OK;
}

static nmo_status_t retained_graphs(exact_export_t *export, const nmf_pulse_graph_snapshot_t *graph,
                                    nmo_object_id_t owner, const projected_graph_t *parent,
                                    nmf_set_t *covered, size_t *opaque)
{
    const projected_graph_t scope = {.owner = owner, .graph = graph, .parent = parent};
    nmf_set_t parent_links = {.arena = covered->arena, .same = same_control_link};
    for (size_t i = 0; i < graph->node_count; ++i) {
        const nmf_pulse_node_snapshot_t *node = &graph->nodes[i];
        if (!node->graph)
            continue;
        if (node->graph->retained) {
            if (!parent_links.capacity)
                NMO_RETURN_IF_ERROR(index_control_links(&parent_links, graph->edges));
            NMO_RETURN_IF_ERROR(retained_graph(export, node, &scope, &parent_links, covered, opaque));
        } else
            NMO_RETURN_IF_ERROR(retained_graphs(export, node->graph, node->object.identity, &scope,
                                                covered, opaque));
    }
    return NMO_OK;
}

static nmo_status_t pulse_root(exact_export_t *export, root_projection_t *root,
                               size_t expected_count, nmf_set_t *members)
{
    nmf_arena_t arena = {0};
    records_t *b = export->output;
    nmf_pulse_snapshot_t snapshot = {0};
    nmf_set_t covered = {0};
    const nmo_context_t *context = nmo_document_get_context(export->document);
    nmo_status_t status = nmf_libnmo_pulse_snapshot(b->repo, root->object,
                                                  nmo_context_get_type_registry(context), export->instances,
                                                  &arena, &snapshot, &covered);
    if (status == NMO_OK)
        status = retained_graphs(export, &snapshot.graph, root->object->id, NULL, &covered, &root->opaque);
    if (status == NMO_OK && expected_count && covered.count != expected_count)
        status = NMO_ERR_NOT_SUPPORTED;
    if (status == NMO_OK)
        status = nmf_core_status(NULL, nmf_decompile_pulse(&snapshot, b->arena, root->source), NULL);
    if (status == NMO_OK) {
        root->covered = covered.count;
        for (size_t i = 0; status == NMO_OK && i < covered.capacity; ++i)
            if (covered.keys[i])
                status = claim_member(members, root, *(const uint32_t *)covered.keys[i]);
    }
    nmf_arena_release(&arena);
    return status;
}

/* A projected root must be closed over references between exported objects.
 * Other objects, such as a script's scene owner, remain in the anchored base. */
static bool close_projections(exact_export_t *export, const nmf_set_t *members)
{
    const nmo_object_repository_t *repo = export->output->repo;
    nmo_ref_graph_t *graph = reference_graph(export);
    nmo_ref_edge_t *edges = NULL;
    size_t count = 0;
    if (!graph || nmo_ref_graph_get_edges(graph, &edges, &count) != NMO_OK)
        return false;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *from = nmo_object_repository_find_by_id(repo, edges[i].from);
        const nmo_object_t *to = nmo_object_repository_find_by_id(repo, edges[i].to);
        if (!from || !to || !raw_kind(from->class_id) || !raw_kind(to->class_id))
            continue;
        const root_member_t *a = find_member(members, from->file_id);
        const root_member_t *b = find_member(members, to->file_id);
        if (a && (!b || a->root != b->root))
            a->root->covered = 0;
        if (b && (!a || a->root != b->root))
            b->root->covered = 0;
    }
    return true;
}

static uint32_t raw_port_id(const nmf_ast_record_t *record)
{
    if (!names(record->object, "io"))
        return 0;
    const nmf_ast_value_t *id = nmf_ast_record_field(record->data, "file_id");
    return id ? (uint32_t)id->as.unsigned_integer : 0;
}

typedef struct raw_port {
    uint32_t id;
    bool projected;
} raw_port_t;

static bool same_raw_port(const void *a, const void *b)
{
    return ((const raw_port_t *)a)->id == ((const raw_port_t *)b)->id;
}

static const raw_port_t *find_raw_port(const nmf_set_t *ports, uint32_t id)
{
    const raw_port_t key = {.id = id};
    return nmf_set_find(ports, nmf_hash_u32(id), &key);
}

static nmo_status_t bind_raw_boundary(nmf_set_t *ports, const nmf_ast_root_t *boundary,
                                      const nmf_ast_root_t *body)
{
    nmf_set_t names = {.arena = ports->arena, .same = nmf_set_same_text};
    for (size_t j = 0; j < body->as.script.record_count; ++j) {
        const nmf_text_t *symbol = &body->as.script.records[j].symbol.text;
        if (symbol->data && !nmf_set_add(&names, nmf_hash_text(*symbol), symbol))
            return NMO_ERR_NOMEM;
    }
    const size_t count = boundary->as.script.record_count;
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_record_t *record = &boundary->as.script.records[i];
        const raw_port_t *port = find_raw_port(ports, record->file_id);
        const nmf_text_t symbol = record->symbol.text;
        if (!port || port->projected || nmf_set_find(&names, nmf_hash_text(symbol), &symbol))
            return NMO_ERR_NOT_SUPPORTED;
    }
    for (size_t i = 0; i < count; ++i) {
        const uint32_t id = boundary->as.script.records[i].file_id;
        raw_port_t *port = (raw_port_t *)find_raw_port(ports, id);
        port->projected = true;
    }
    return NMO_OK;
}

/* The raw carrier holds all remaining I/O records, regardless of their
 * owner. Move each asserted boundary port out of the carrier just once. */
static nmo_status_t project_raw_boundaries(records_t *b, root_projection_t *roots, size_t count,
                                            size_t carrier,
                                            nmf_arena_t *scratch)
{
    const nmf_ast_root_t *raw = roots[carrier].source;
    nmf_set_t ports = {.arena = scratch, .same = same_raw_port};
    for (size_t i = 0; i < raw->as.script.record_count; ++i) {
        const uint32_t id = raw_port_id(&raw->as.script.records[i]);
        if (!id)
            continue;
        raw_port_t *port = nmf_arena_alloc(scratch, sizeof(*port));
        if (!port)
            return NMO_ERR_NOMEM;
        port->id = id;
        if (!nmf_set_add(&ports, nmf_hash_u32(id), port))
            return NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < count; ++i) {
        root_projection_t *root = &roots[i];
        if (root->covered)
            continue;
        nmf_pulse_snapshot_t snapshot = {0};
        nmo_status_t status = nmf_libnmo_pulse_boundary(b->repo, root->object, scratch, &snapshot);
        nmf_ast_root_t boundary = *root->source;
        if (status == NMO_OK)
            status = nmf_core_status(NULL, nmf_decompile_pulse(&snapshot, b->arena, &boundary), NULL);
        if (status == NMO_OK)
            status = bind_raw_boundary(&ports, &boundary, root->source);
        if (status == NMO_ERR_NOT_SUPPORTED)
            continue;
        if (status != NMO_OK)
            return status;
        root->boundary = nmf_arena_alloc(scratch, sizeof(*root->boundary));
        if (!root->boundary)
            return NMO_ERR_NOMEM;
        *root->boundary = boundary;
    }
    for (size_t i = 0; i < count; ++i) {
        nmf_ast_root_t *root = roots[i].source;
        const nmf_ast_root_t *boundary = roots[i].boundary;
        if (!boundary && i != carrier)
            continue;
        const size_t prefix = boundary ? boundary->as.script.record_count : 0;
        nmf_ast_record_t *records = root->as.script.records;
        if (boundary) {
            const size_t length = root->as.script.record_count;
            records = prefix <= SIZE_MAX / sizeof(*records) - length
                ? nmf_arena_alloc(b->arena, (prefix + length) * sizeof(*records)) : NULL;
            if (!records)
                return NMO_ERR_NOMEM;
            memcpy(records, boundary->as.script.records, prefix * sizeof(*records));
        }
        size_t written = prefix;
        for (size_t j = 0; j < root->as.script.record_count; ++j) {
            const nmf_ast_record_t *record = &root->as.script.records[j];
            const raw_port_t *port = find_raw_port(&ports, raw_port_id(record));
            if (!port || !port->projected)
                records[written++] = *record;
        }
        if (boundary)
            *root = *boundary;
        root->as.script.records = records;
        root->as.script.record_count = written;
    }
    return NMO_OK;
}

static nmf_ast_value_t *saved_object_ref(records_t *b, nmf_object_ref_snapshot_t ref)
{
    switch (ref.state) {
    case NMO_REF_NONE:
        return make(b, NMF_VALUE_NONE);
    case NMO_REF_RESOLVED:
        return number(b, ref.id);
    default: {
        record_t raw = record(b);
        put(b, &raw, "raw_id", number(b, ref.id));
        put(b, &raw, "state", number(b, ref.state));
        return raw.value;
    }
    }
}

static nmf_ast_value_t *saved_object_refs(records_t *b, const nmf_object_ref_snapshot_t *refs,
                                         size_t count)
{
    nmf_ast_value_t *values = list(b, count);
    for (size_t i = 0; values && !b->failed && i < count; ++i)
        values->as.array.items[i] = saved_object_ref(b, refs[i]);
    return values;
}

static nmf_ast_value_t *matrix_row(records_t *b, const uint32_t *words, size_t size)
{
    nmf_ast_value_t *row = list(b, size);
    for (size_t i = 0; row && !b->failed && i < size; ++i) {
        float component;
        memcpy(&component, &words[i], sizeof(component));
        nmf_ast_value_t *v = make(b, NMF_VALUE_REAL);
        if (!v)
            break;
        v->as.real = component; /* Every finite binary32 is exact as binary64. */
        row->as.array.items[i] = v;
    }
    return row;
}

static void transform_fields(records_t *b, record_t *fields, const uint32_t *matrix)
{
    bool translation = true;
    for (size_t i = 0; i < NMF_ENTITY_MATRIX_ELEMENTS; ++i) {
        if ((matrix[i] & 0x7f800000u) == 0x7f800000u) {
            put(b, fields, "world_matrix_bits", word_values(b, matrix, NMF_ENTITY_MATRIX_ELEMENTS));
            return;
        }
        /* A translation has bitwise identity outside the three position components. */
        if ((i < 12 || i == 15) && matrix[i] != (i % 5 ? 0u : 0x3f800000u))
            translation = false;
    }
    if (translation) {
        put(b, fields, "world_position", matrix_row(b, matrix + 12, 3));
        return;
    }
    nmf_ast_value_t *rows = list(b, 4);
    for (size_t i = 0; rows && !b->failed && i < 4; ++i)
        rows->as.array.items[i] = matrix_row(b, matrix + i * 4, 4);
    put(b, fields, "world_matrix", rows);
}

static nmo_status_t object_roots(records_t *b, const nmf_object_snapshots_t *objects,
                                nmf_ast_t *ast, const char *sha, nmf_report_t *report)
{
    for (size_t i = 0; i < objects->count; ++i) {
        const nmf_object_snapshot_t *object = &objects->items[i];
        nmf_ast_root_t *root = nmf_arena_alloc(b->arena, sizeof(*root));
        nmf_ast_attribute_t *attrs = nmf_arena_alloc(b->arena, 3 * sizeof(*attrs));
        if (!root || !attrs)
            return NMO_ERR_NOMEM;
        nmf_ast_value_t *digest = make(b, NMF_VALUE_STRING);
        if (!digest)
            return NMO_ERR_NOMEM;
        digest->as.text = word(b, sha).text;
        attrs[0] = (nmf_ast_attribute_t){word(b, "file_id"), number(b, object->file_id)};
        attrs[1] = (nmf_ast_attribute_t){word(b, "base_sha256"), digest};
        root->kind = NMF_ROOT_EXACT_OBJECT;
        root->attributes = attrs;
        root->attribute_count = 2;
        if (object->name.size && nmf_literal_valid_utf8(object->name))
            root->name = word(b, object->name.data);
        else {
            root->name = symbol_of(b, object->file_id);
            nmf_ast_value_t *name = object->name.data
                ? bytes(b, object->name.data, object->name.size) : make(b, NMF_VALUE_NONE);
            attrs[root->attribute_count++] = (nmf_ast_attribute_t){word(b, "raw_name"), name};
        }
        root->as.object.type.name = word(b, object->type);
        record_t fields = record(b);
        if (object->has_parent)
            put(b, &fields, "parent", saved_object_ref(b, object->parent));
        if (object->world_matrix)
            transform_fields(b, &fields, object->world_matrix);
        if (object->meshes) {
            const nmf_mesh_binding_snapshot_t *binding = object->meshes;
            put(b, &fields, "current_mesh", saved_object_ref(b, binding->current));
            put(b, &fields, "meshes", saved_object_refs(b, binding->slots, binding->count));
        }
        if (object->materials.present)
            put(b, &fields, "materials",
                saved_object_refs(b, object->materials.items, object->materials.count));
        if (object->channel_materials.present)
            put(b, &fields, "channel_materials",
                saved_object_refs(b, object->channel_materials.items, object->channel_materials.count));
        if (object->members) {
            nmf_ast_value_t *members = list(b, object->member_count);
            if (!members)
                return NMO_ERR_NOMEM;
            for (size_t j = 0; j < object->member_count; ++j) {
                const nmf_scene_member_snapshot_t *member = &object->members[j];
                record_t scene_desc = record(b);
                put(b, &scene_desc, "file_id", number(b, member->file_id));
                put(b, &scene_desc, "flags", number(b, member->flags));
                put(b, &scene_desc, "initial_condition", chunk(b, member->initial_condition, 0));
                put(b, &scene_desc, "reserved", chunk(b, member->reserved, 0));
                members->as.array.items[j] = scene_desc.value;
            }
            put(b, &fields, "members", members);
        }
        if (object->textures)
            put(b, &fields, "textures", saved_object_refs(b, object->textures, NMF_MATERIAL_TEXTURE_SLOTS));
        if (object->level) {
            const nmf_level_snapshot_t *level = object->level;
            nmf_ast_value_t *embedded = make(b, NMF_VALUE_BOOL);
            if (!embedded)
                return NMO_ERR_NOMEM;
            embedded->as.boolean = level->has_embedded_scene;
            put(b, &fields, "default_scene", saved_object_ref(b, level->default_scene));
            put(b, &fields, "current_scene", saved_object_ref(b, level->current_scene));
            put(b, &fields, "scenes", saved_object_refs(b, level->scenes, level->scene_count));
            put(b, &fields, "has_embedded_scene", embedded);
        }
        root->as.object.fields = fields.value;
        if (b->failed)
            return NMO_ERR_NOMEM;
        ast->roots[ast->root_count++] = root;
        if (report)
            report->objects++;
    }
    return NMO_OK;
}

/* Assert records that have no typed projection. */
static nmo_status_t document_root(records_t *b, nmo_document_t *document, const char *sha,
                                  const nmf_object_snapshots_t *objects, nmo_arena_t *arena,
                                  const nmo_id_remap_t *remap, nmf_ast_t *ast, nmf_report_t *report)
{
    const size_t count = nmo_object_repository_get_count(b->repo);
    const size_t unprojected = count - objects->count;
    nmf_ast_root_t *root = nmf_arena_alloc(b->arena, sizeof(*root));
    nmf_ast_attribute_t *attribute = nmf_arena_alloc(b->arena, sizeof(*attribute));
    nmf_ast_value_t *digest = make(b, NMF_VALUE_STRING);
    nmf_ast_record_t *records = unprojected <= SIZE_MAX / sizeof(*records)
        ? nmf_arena_alloc(b->arena, unprojected * sizeof(*records)) : NULL;
    if (!root || !attribute || !digest || !records)
        return NMO_ERR_NOMEM;
    digest->as.text = word(b, sha).text;
    *attribute = (nmf_ast_attribute_t){word(b, "base_sha256"), digest};
    root->kind = NMF_ROOT_EXACT_DOCUMENT;
    root->attributes = attribute;
    root->attribute_count = 1;
    root->as.document.records = records;
    ast->roots[ast->root_count++] = root;

    /* Object projections preserve repository order. Keep the other saved
       objects in that same order, including parameters without a script. */
    size_t projected = 0;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *object = nmo_object_repository_get_by_index(b->repo, i);
        if (!object || !object->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        if (projected < objects->count && objects->items[projected].file_id == object->file_id) {
            ++projected;
            continue;
        }
        nmo_status_t status = NMO_OK;
        if (!describe(b, &records[root->as.document.record_count++], "object", document, object,
                      i, arena, remap, &status))
            return status == NMO_OK ? NMO_ERR_NOMEM : status;
        if (report) {
            report->objects++;
            report->retained += object->state == NULL;
        }
        nmo_arena_reset(arena);
    }
    return b->failed ? NMO_ERR_NOMEM : NMO_OK;
}

/* Ledger-private operation names restart in every region. Qualify only
 * resolved calls in the export copy, never a port or a local of that name. */
typedef struct {
    nmf_ast_t *source;
    nmf_ast_name_t *names;
} region_names_t;

static bool qualify_call(const nmf_ast_expr_t *expr, void *user)
{
    region_names_t *map = user;
    if (expr->kind == NMF_EXPR_PATH && expr->as.path.count == 1 &&
        expr->as.path.postfix[0].kind == NMF_POSTFIX_CALL)
        for (size_t i = 1; i < map->source->root_count; ++i)
            if (nmf_text_equal(expr->as.path.name.text, map->source->roots[i]->name.text)) {
                ((nmf_ast_expr_t *)expr)->as.path.name = map->names[i];
                break;
            }
    return false;
}

static void export_operations(nmf_ast_t *tree, nmf_ast_t *source, nmf_ast_items_t body, uint32_t graph)
{
    if (source->root_count <= 1)
        return;
    nmf_ast_name_t *names = nmf_arena_alloc(&tree->arena, source->root_count * sizeof(*names));
    size_t count = tree->root_count + source->root_count - 1;
    nmf_ast_root_t **roots = nmf_arena_alloc(&tree->arena, count * sizeof(*roots));
    if (!names || !roots)
        return;
    memcpy(roots, tree->roots, tree->root_count * sizeof(*roots));
    region_names_t map = {source, names};
    nmf_ast_search_t search = {.expression = qualify_call, .user = &map};
    for (size_t i = 1; i < source->root_count; ++i) {
        char label[64];
        snprintf(label, sizeof(label), "Region%uOperation%zu", graph, i);
        names[i].text = nmf_arena_text(&tree->arena, label, strlen(label));
    }
    nmf_ast_search_items(&search, body);
    for (size_t i = 1; i < source->root_count; ++i)
        nmf_ast_search_expr(&search, source->roots[i]->as.operation_definition.overloads[0].body);
    for (size_t i = 1; i < source->root_count; ++i) {
        source->roots[i]->name = names[i];
        roots[tree->root_count++] = source->roots[i];
    }
    tree->roots = roots;
}

/* Preserve every raw record and external link. Only the body of a verified
 * managed graph with a region_lift anchor is projected. */
static void project_regions(nmf_ast_t *tree, const char *sha, const nmf_ast_t *input,
                            const nmf_region_views_t *views)
{
    if (!views || !views->count || !sha || strcmp(views->sha, sha))
        return;
    for (size_t i = 0; i < tree->root_count; ++i) {
        nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        const nmf_ast_attribute_t *owner = nmf_ast_attribute(root, "file_id");
        if (!owner || owner->value->kind != NMF_VALUE_UNSIGNED)
            continue;
        for (size_t j = 0; j < root->as.script.record_count; ++j) {
            nmf_ast_record_t *record = &root->as.script.records[j];
            uint32_t id = record->file_id ? record->file_id : record->behavior_file_id;
            if (!record->item || record->item->kind != NMF_ITEM_GRAPH || !id)
                continue;
            if (input && (i >= input->root_count || input->roots[i]->kind != NMF_ROOT_EXACT_SCRIPT ||
                j >= input->roots[i]->as.script.record_count ||
                !input->roots[i]->as.script.records[j].region_lift))
                continue;
            for (size_t k = 0; k < views->count; ++k) {
                const nmf_ast_item_t *graph = views->entries[k].body;
                if (views->entries[k].owner == owner->value->as.unsigned_integer &&
                    views->entries[k].graph == id &&
                    (record->file_id || views->entries[k].source->root_count > 1) &&
                    nmf_text_equal(record->symbol.text, graph->as.graph.name.text)) {
                    record->item->as.graph.items = graph->as.graph.items;
                    record->item->as.graph.records = NULL;
                    record->item->as.graph.record_count = 0;
                    record->file_id = id;
                    record->region_lift = true;
                    if (!input)
                        export_operations(tree, views->entries[k].source, graph->as.graph.items, record->file_id);
                    break;
                }
            }
        }
    }
}

static nmo_status_t source_build(nmo_document_t *workspace, const char *sha,
                                  const nmf_instances_t *instances, const nmf_ast_t *input, bool lift,
                                  nmf_ast_t **out,
                                  nmf_report_t *report)
{
    *out = NULL;
    if (!workspace || !sha || strlen(sha) != 64)
        return nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "Invalid base SHA-256");
    for (size_t i = 0; i < 64; i++)
        if (!nmf_ascii_hex(sha[i]))
            return nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "Invalid base SHA-256");
    nmo_document_t *document = workspace;
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    /* Match the edit transaction's materialized layout view. Failed layouts
       remain raw and are still represented exactly. */
    NMO_RETURN_IF_ERROR(nmf_prepare_interfaces(repo));
    nmo_script_model_t *model = NULL;
    nmo_status_t status = nmo_script_model_build(workspace, NULL, &model);
    if (status != NMO_OK)
        return status;
    size_t root_count = 0;
    const nmo_object_id_t *root_ids = nmo_script_model_roots(model, &root_count);
    nmf_arena_t tree = {0};
    nmf_arena_t projection_arena = {0};
    nmf_set_t members = {.arena = &projection_arena, .same = same_member};
    records_t b = {.arena = &tree, .repo = repo};
    nmf_ast_t *ast = nmf_arena_alloc(&tree, sizeof(*ast));
    nmo_arena_t *arena = nmo_arena_create(NULL, 65536);
    nmo_arena_t *map_arena = nmo_arena_create(NULL, 65536);
    nmo_id_remap_t *remap = NULL;
    bool *written = NULL; /* Per instance: its node is in the records already. */
    if (!ast || !arena || !map_arena) {
        status = NMO_ERR_NOMEM;
        goto fail;
    }
    status = nmf_file_remap(document, map_arena, &remap);
    if (status != NMO_OK)
        goto fail;

    size_t input_first_script = 0;
    while (input && input_first_script < input->root_count &&
           input->roots[input_first_script]->kind != NMF_ROOT_EXACT_SCRIPT)
        ++input_first_script;
    const nmf_ast_root_t *assertion = input && input_first_script < input->root_count
        ? input->roots[input_first_script] : NULL;
    const nmf_ast_attribute_t *saved_control = assertion ? nmf_ast_attribute(assertion, "control_lift") : NULL;
    nmf_event_projection_t event = {0};
    if ((!input && lift) || (saved_control && nmf_text_is(saved_control->value->as.text, NMF_EVENTS_LIFT))) {
        status = nmf_lift_events(document, model, instances ? instances->libraries : NULL, NULL, &tree, &event);
        if (status != NMO_OK)
            goto fail;
    }
    for (size_t i = 0; i < event.count; i++) {
        const char *name = event.records[i].symbol.text.data;
        if (name && reserved_raw_symbol(name))
            event = (nmf_event_projection_t){0};
    }
    /* The event proof covers the whole standalone graph. Keep its operations
     * and their operands in the raw sidecar with the other native objects. */
    if (event.count)
        instances = NULL;

    exact_export_t exact = {.output = &b, .document = document, .model = model, .instances = instances,
                            .chunks = arena, .references = map_arena, .remap = remap};
    size_t count = nmo_object_repository_get_count(repo);
    size_t relevant = 0;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        if (object && raw_kind(object->class_id))
            relevant++;
    }
    size_t instance_count = instances ? instances->block_count : 0;
    size_t operation_count = instances ? instances->operation_count : 0;
    size_t native_count = instances ? instances->native_count : 0;
    nmf_object_snapshots_t objects = {0};
    status = nmf_libnmo_object_snapshots(repo, &projection_arena, map_arena, &objects);
    if (status != NMO_OK)
        goto fail;
    const bool retain_document = !root_count && (!objects.count || relevant || count > objects.count);
    /* At most one import per node and four per operation. */
    ast->roots = nmf_arena_alloc(&tree,
        (objects.count + root_count + retain_document + instance_count + native_count +
         4 * operation_count + event.operation_count) * sizeof(*ast->roots));
    written = calloc(instance_count + operation_count + 1, sizeof(*written));
    root_projection_t *roots = nmf_arena_alloc(&projection_arena, root_count * sizeof(*roots));
    if (!ast->roots || !written || !roots || (instance_imports(&b, instances, ast), b.failed)) {
        status = NMO_ERR_NOMEM;
        goto fail;
    }
    const size_t import_prefix = ast->root_count;
    status = object_roots(&b, &objects, ast, sha, report);
    if (status != NMO_OK)
        goto fail;
    if (retain_document) {
        status = document_root(&b, document, sha, &objects, arena, remap, ast, report);
        if (status != NMO_OK)
            goto fail;
    }
    const size_t first_script = ast->root_count;
    for (size_t r = 0; r < root_count; r++) {
        nmo_object_t *o = nmo_object_repository_find_by_id(repo, root_ids[r]);
        const nmo_script_node_t *root_node = nmo_script_model_find_node(model, root_ids[r]);
        if (!o || !o->file_id || !o->state || find_member(&members, o->file_id)) {
            status = NMO_ERR_NOT_SUPPORTED;
            goto fail;
        }
        nmf_ast_root_t *root = nmf_arena_alloc(&tree, sizeof(*root));
        nmf_ast_attribute_t *attributes = nmf_arena_alloc(&tree, (event.count ? 3 : 2) * sizeof(*attributes));
        nmf_ast_value_t *digest = make(&b, NMF_VALUE_STRING);
        if (!root || !attributes || !digest) {
            status = NMO_ERR_NOMEM;
            goto fail;
        }
        digest->as.text = nmf_arena_text(&tree, sha, 64);
        attributes[0] = (nmf_ast_attribute_t){word(&b, "file_id"), number(&b, o->file_id)};
        attributes[1] = (nmf_ast_attribute_t){word(&b, "base_sha256"), digest};
        root->kind = NMF_ROOT_EXACT_SCRIPT;
        root->attributes = attributes;
        root->attribute_count = 2;
        root->as.script.owner =
            number(&b, nmf_file_id(repo, root_node ? root_node->owner_object_id : 0));
        ast->roots[ast->root_count++] = root;
        if (b.failed || !digest->as.text.data) {
            status = NMO_ERR_NOMEM;
            goto fail;
        }
        roots[r] = (root_projection_t){.object = o, .source = root};
        status = claim_member(&members, &roots[r], o->file_id);
        if (status != NMO_OK)
            goto fail;
    }
    bool projected = false;
    for (size_t r = 0; !event.count && r < root_count; r++) {
        status = pulse_root(&exact, &roots[r], root_count == 1 ? relevant : 0, &members);
        if (status == NMO_OK)
            projected = true;
        else if (status != NMO_ERR_NOT_SUPPORTED)
            goto fail;
    }
    status = NMO_OK;
    if (projected && root_count > 1) {
        if (!close_projections(&exact, &members))
            for (size_t r = 0; r < root_count; ++r)
                roots[r].covered = 0;
        nmo_arena_reset(arena);
    }
    size_t raw_root = root_count, covered = 0;
    for (size_t r = 0; r < root_count; ++r) {
        covered += roots[r].covered;
        if (!roots[r].covered && raw_root == root_count)
            raw_root = r;
    }
    /* An orphan record still needs a raw script to carry it. */
    if (root_count && raw_root == root_count && covered != relevant) {
        raw_root = 0;
        roots[0].covered = 0;
    }
    for (size_t r = 0; r < root_count; r++) {
        nmo_object_t *o = roots[r].object;
        nmf_ast_root_t *root = roots[r].source;
        if (roots[r].covered) {
            if (report) {
                report->roots++;
                report->objects += roots[r].covered;
                report->retained += roots[r].opaque;
            }
            continue;
        }

        /* Remaining objects are listed once under the first raw root, in
         * file order. Their records carry their original ownership. */
        size_t writes = 0;
        for (size_t i = 0; r == raw_root && i < operation_count; i++)
            writes += instances->operations[i].destination_count;
        nmf_ast_record_t *records =
            nmf_arena_alloc(&tree, (r == raw_root ? count + 1 + writes + event.count : 1) * sizeof(*records));
        nmf_buffer_t name = {0};
        nmf_printf(&name, "script_%u", o->file_id);
        if (!records || name.failed) {
            free(name.data);
            status = NMO_ERR_NOMEM;
            goto fail;
        }
        root->name = word(&b, name.data);
        free(name.data);
        root->attribute_count = 2;
        root->as.script.records = records;
        root->as.script.record_count = 0;
        size_t ordinal = 0;
        while (ordinal < count && nmo_object_repository_get_by_index(repo, ordinal) != o)
            ordinal++;
        if (!describe(&b, &records[root->as.script.record_count++], "self", document, o, ordinal,
                      arena, remap, &status))
            goto fail;
        if (report) {
            report->roots++;
            report->objects++;
        }
        nmo_arena_reset(arena);
        if (r != raw_root)
            continue;
        for (size_t i = 0; i < count; i++) {
            nmo_object_t *item = nmo_object_repository_get_by_index(repo, i);
            const char *kind = item ? raw_kind(item->class_id) : NULL;
            if (!kind)
                continue;
            const root_member_t *member = find_member(&members, item->file_id);
            if (member && (member->root->object == item || member->root->covered))
                continue;
            /* An operation is its record where its first object is, with
             * the connections of its inputs. */
            const nmf_operation_instance_t *operation =
                nmf_instances_operation(instances, item->file_id, NULL);
            if (operation) {
                size_t k = instance_count + (size_t)(operation - instances->operations);
                if (!written[k]) {
                    root->as.script.record_count += operation_records(
                        &b, instances, NULL, operation, &records[root->as.script.record_count]);
                    if (b.failed) {
                        status = NMO_ERR_NOMEM;
                        goto fail;
                    }
                }
                written[k] = true;
                if (report)
                    report->objects++;
                continue;
            }
            /* An instance is one node where its first object is. */
            const nmf_block_instance_t *instance =
                nmf_instances_owner(instances, item->file_id);
            if (instance && *instance->name &&
                nmf_literal_valid_utf8((nmf_text_t){instance->name, strlen(instance->name)})) {
                size_t k = (size_t)(instance - instances->blocks);
                if (!written[k] &&
                    !instance_record(&b, instance, &records[root->as.script.record_count++])) {
                    status = NMO_ERR_NOMEM;
                    goto fail;
                }
                written[k] = true;
                if (report)
                    report->objects++;
                continue;
            }
            if (!describe(&b, &records[root->as.script.record_count++], kind, document, item, i,
                          arena, remap, &status))
                goto fail;
            if (report) {
                report->objects++;
                if (!item->state)
                    report->retained++;
            }
            nmo_arena_reset(arena);
        }
    }
    if (event.count) {
        nmf_ast_root_t *root = roots[0].source;
        nmf_ast_value_t *format = make(&b, NMF_VALUE_STRING);
        if (!format) {
            status = NMO_ERR_NOMEM;
            goto fail;
        }
        format->as.text = nmf_arena_text(&tree, NMF_EVENTS_LIFT, sizeof(NMF_EVENTS_LIFT) - 1);
        root->attributes[root->attribute_count++] = (nmf_ast_attribute_t){word(&b, "control_lift"), format};
        if (b.failed || !format->as.text.data) {
            status = NMO_ERR_NOMEM;
            goto fail;
        }
        root->name = event.name;
        memcpy(root->as.script.records + root->as.script.record_count, event.records,
               event.count * sizeof(*event.records));
        root->as.script.record_count += event.count;
        for (size_t i = 0; i < event.operation_count; ++i)
            ast->roots[ast->root_count++] = event.operations[i];
    } else if (raw_root < root_count) {
        status = project_raw_boundaries(&b, roots, root_count, raw_root, &projection_arena);
        if (status != NMO_OK)
            goto fail;
        status = nmf_libnmo_raw_topology(model, document, instances, native_count != 0,
                                         ast->roots + first_script, root_count, raw_root, &tree);
        if (status != NMO_OK)
            goto fail;
        if (native_count) {
            status = add_native_metadata(&b, ast, instances, import_prefix, first_script, &projection_arena);
            if (status != NMO_OK)
                goto fail;
        }
    }
    if (lift) {
        status = nmf_lift_wires(ast, repo, model, reference_graph(&exact), instances, &tree);
        if (status != NMO_OK)
            goto fail;
    }
    for (size_t i = 0; !event.count && i < root_count; i++) {
        const size_t previous = input_first_script + i;
        const nmf_ast_root_t *other = input && previous < input->root_count ? input->roots[previous] : NULL;
        const nmf_ast_attribute_t *control = other && other->kind == NMF_ROOT_EXACT_SCRIPT
            ? nmf_ast_attribute(other, "control_lift") : NULL;
        if (input ? !control : !lift)
            continue;
        if (control && nmf_text_is(control->value->as.text, NMF_EVENTS_LIFT))
            continue;
        status = nmf_lift_control(roots[i].source, repo, model, reference_graph(&exact), &tree);
        if (status != NMO_OK)
            goto fail;
    }
    status = nmf_project_editor_rectangles(repo, model, ast->roots, ast->root_count,
                                           &projection_arena);
    if (status != NMO_OK)
        goto fail;
    for (size_t i = 0; i < root_count && !b.failed; i++) {
        nmf_ast_root_t *root = roots[i].source;
        root->as.script.behavior_state = saved_behavior(&b, roots[i].object);
        project_behavior_records(&b, root->as.script.records, root->as.script.record_count);
    }
    if (b.failed)
        goto fail;
    free(written);
    nmf_arena_release(&projection_arena);
    nmo_arena_destroy(arena);
    nmo_arena_destroy(map_arena);
    nmo_script_model_destroy(model);
    ast->arena = tree;
    *out = ast;
    return NMO_OK;
fail:
    if (status == NMO_OK)
        status = NMO_ERR_NOMEM;
    nmf_error(report, status, "E_FLOW_STRUCTURE: cannot export complete Level 0 (status %d)",
               status);
    free(written);
    nmf_arena_release(&projection_arena);
    nmf_arena_release(&tree);
    nmo_arena_destroy(arena);
    nmo_arena_destroy(map_arena);
    nmo_script_model_destroy(model);
    return status;
}
static nmo_status_t decompile_tree(nmo_document_t *workspace, const char *sha,
                                   const nmf_libraries_t *libraries, const char *const *imports,
                                   size_t import_count, bool lift, nmf_ast_t **tree, nmf_report_t *report)
{
    /* The libraries named here, each imported under its name. */
    nmf_library_import_t *named = calloc(import_count + 1, sizeof(*named));
    if (!named)
        return NMO_ERR_NOMEM;
    bool has_operations = false;
    for (size_t i = 0; i < import_count; i++) {
        named[i] = (nmf_library_import_t){imports[i], imports[i]};
        has_operations |= !strcmp(imports[i], "operations");
    }
    if (lift && !has_operations)
        named[import_count++] = (nmf_library_import_t){"operations", "operations"};
    nmf_instances_t instances = {0};
    nmo_status_t found =
        nmf_instances_find(workspace, libraries, named, import_count, &instances, report);
    free(named);
    if (found != NMO_OK)
        return found;
    nmo_status_t status = source_build(workspace, sha, &instances, NULL,
                                       lift, tree, report);
    nmf_instances_dispose(&instances);
    return status;
}

typedef struct saved_parameters {
    const nmo_object_repository_t *repo;
    nmf_type_names_t *types;
} saved_parameters_t;

static const char *saved_parameter_name(void *user, uint32_t file_id)
{
    const saved_parameters_t *saved = user;
    const nmo_object_t *object = nmo_object_repository_find_by_file_id(saved->repo, file_id);
    return object ? object->name : NULL;
}

/* The type of the parameter with this file ID, as the engine reads it. */
static bool saved_parameter_guid(const nmo_object_repository_t *repo, uint32_t file_id, nmo_guid_t *guid)
{
    const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, file_id);
    if (!object || !object->state)
        return false;
    if (object->class_id == NMO_CID_PARAMETERLOCAL)
        *guid = nmo_parameter_effective_type_guid(&((const nmo_parameterlocal_state_t *)object->state)->base);
    else if (object->class_id == NMO_CID_PARAMETEROUT)
        *guid = nmo_parameter_effective_type_guid(&((const nmo_parameterout_state_t *)object->state)->base);
    else if (object->class_id == NMO_CID_PARAMETERIN)
        *guid = ((const nmo_parameterin_state_t *)object->state)->type_guid;
    else
        return false;
    return true;
}

static const char *saved_parameter_type(void *user, uint32_t file_id)
{
    const saved_parameters_t *saved = user;
    nmo_guid_t guid;
    return saved_parameter_guid(saved->repo, file_id, &guid) ? nmf_type_name(saved->types, guid) : NULL;
}

/* Each typed ref in the source must name its parameter's saved type, in
 * any spelling that leads to that type's GUID. */
static nmo_status_t check_ref_types(nmo_document_t *workspace, const nmf_ast_t *input,
                                    const nmf_libraries_t *libraries, nmf_report_t *report)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(workspace);
    nmf_type_names_t types;
    nmf_type_names_open(&types, libraries,
                        nmo_context_get_type_registry(nmo_document_get_context(workspace)));
    nmo_status_t status = NMO_OK;
    for (size_t r = 0; r < input->root_count && status == NMO_OK; r++) {
        const nmf_ast_root_t *root = input->roots[r];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        for (size_t i = 0; i < root->as.script.parameter_name_count; i++) {
            const nmf_ast_parameter_name_t *named = &root->as.script.parameter_names[i];
            nmo_guid_t saved, written;
            if (!named->type.text.size ||
                (saved_parameter_guid(repo, named->file_id, &saved) &&
                 nmf_type_guid(&types, named->type.text, &written) && nmo_guid_equals(saved, written)))
                continue;
            const char *type = saved_parameter_guid(repo, named->file_id, &saved) ? nmf_type_name(&types, saved)
                                                                                 : NULL;
            status = nmf_error(report, NMO_ERR_INVALID_STATE,
                               "E_FLOW_PRECONDITION: ref %.*s gives parameter %u the type %.*s, but %s%s",
                               (int)named->name.text.size, named->name.text.data, named->file_id,
                               (int)named->type.text.size, named->type.text.data,
                               type ? "it is saved as " : "its saved type has no name", type ? type : "");
            break;
        }
    }
    nmf_type_names_close(&types);
    return status;
}

/* The tree as decompile writes it: regions projected, and saved
 * parameters its links reach by file ID named. */
static nmo_status_t written_tree(nmo_document_t *workspace, const char *sha, nmf_ast_t *tree,
                                 const nmf_libraries_t *libraries, const nmf_region_views_t *views,
                                 nmf_report_t *report)
{
    project_regions(tree, sha, NULL, views);
    if (tree->arena.failed)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmf_libnmo_fold_constants(tree, nmo_document_get_repository(workspace), NULL, 0));
    nmf_type_names_t types;
    nmf_type_names_open(&types, libraries, nmo_context_get_type_registry(nmo_document_get_context(workspace)));
    saved_parameters_t saved = {nmo_document_get_repository(workspace), &types};
    const nmo_status_t status = nmf_core_status(
        report, nmf_decompile_parameter_names(tree, saved_parameter_name, saved_parameter_type, &saved), NULL);
    nmf_type_names_close(&types);
    return status;
}

/* A source checked against an earlier decompile of the same file, whose
 * names a new decompile takes for the same saved objects. */
typedef struct edited_names {
    nmf_buffer_t text;
    nmf_ast_t *tree;
} edited_names_t;

static void edited_names_release(edited_names_t *edited)
{
    nmf_ast_destroy(edited->tree);
    free(edited->text.data);
    *edited = (edited_names_t){0};
}

/* Names for the decompile's own: those an edited source (`path`, optional)
 * gives, then names after what nodes are given or read. */
static nmo_status_t rename_from(nmf_ast_t *tree, const char *path, edited_names_t *edited, nmf_report_t *report)
{
    nmo_status_t status = NMO_OK;
    if (path) {
        status = nmf_read_source(path, NULL, &edited->text, report);
        if (status == NMO_OK)
            status = nmf_source_parse((nmf_source_t){path, edited->text.data, edited->text.size}, &edited->tree, report);
        if (status != NMO_OK)
            return status;
    }
    nmf_buffer_t problems = {0};
    const nmf_status_t renamed = nmf_decompile_names(tree, path ? edited->tree : NULL, &problems);
    if (renamed == NMF_OUT_OF_MEMORY || problems.failed)
        status = NMO_ERR_NOMEM;
    else if (renamed != NMF_OK)
        status = nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_NAMES: %s keeps the decompile's names: %.*s",
                           path, (int)(problems.size && problems.data[problems.size - 1] == '\n' ? problems.size - 1
                                                                                               : problems.size),
                           problems.data ? problems.data : "");
    free(problems.data);
    return status;
}

static nmo_status_t decompile_text(nmo_document_t *workspace, const char *sha,
                                  const nmf_libraries_t *libraries, const char *const *imports,
                                  size_t import_count, bool lift, char **out, size_t *size,
                                  nmf_report_t *report, const nmf_region_views_t *views, const char *names_from)
{
    nmf_report_release(report);
    if (!out)
        return NMO_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (size)
        *size = 0;
    nmf_ast_t *tree = NULL;
    nmo_status_t status = decompile_tree(workspace, sha, libraries, imports, import_count, lift, &tree, report);
    edited_names_t edited = {0};
    if (status == NMO_OK)
        status = written_tree(workspace, sha, tree, libraries, views, report);
    if (status == NMO_OK)
        status = rename_from(tree, names_from, &edited, report);
    if (status == NMO_OK && lift && !names_from && (!views || !views->count))
        status = nmf_lift_template(workspace, sha, libraries, imports, import_count, tree, report);
    if (status == NMO_OK)
        status = nmf_source_print(tree, out, size);
    nmf_ast_destroy(tree);
    edited_names_release(&edited);
    return status;
}

nmo_status_t nmf_libnmo_decompile(nmo_document_t *workspace, const char *sha,
                                  const nmf_libraries_t *libraries, const char *const *imports,
                                  size_t import_count, char **out, size_t *size, nmf_report_t *report)
{
    return decompile_text(workspace, sha, libraries, imports, import_count, false, out, size, report, NULL, NULL);
}

static nmo_status_t decompile_file(nmo_document_t *workspace, const char *base, const char *path,
                                   const nmf_libraries_t *libraries, const char *const *imports,
                                   size_t import_count, bool lift, nmf_report_t *report,
                                   const nmf_region_views_t *views, const char *names_from)
{
    nmf_report_release(report);
    if (!base || !path)
        return NMO_ERR_INVALID_ARGUMENT;
    char sha[65];
    NMO_RETURN_IF_ERROR(nmf_file_sha256(base, sha));
    nmf_ast_t *tree = NULL;
    nmo_status_t status = decompile_tree(workspace, sha, libraries, imports, import_count, lift, &tree, report);
    char *source = NULL;
    size_t size = 0;
    nmf_buffer_t raw = {0};
    edited_names_t edited = {0};
    if (status == NMO_OK)
        status = written_tree(workspace, sha, tree, libraries, views, report);
    if (status == NMO_OK)
        status = rename_from(tree, names_from, &edited, report);
    if (status == NMO_OK && lift && !names_from && (!views || !views->count))
        status = nmf_lift_template(workspace, sha, libraries, imports, import_count, tree, report);
    if (status == NMO_OK)
        status = nmf_core_status(report, nmf_ast_print_detached_raw(tree, &source, &size, &raw), NULL);
    if (status == NMO_OK)
        status = nmf_write_source(path, base, source, size, &raw, report);
    if (status == NMO_OK && report)
        report->artifact_written = true;
    free(source);
    free(raw.data);
    nmf_ast_destroy(tree);
    edited_names_release(&edited);
    return status;
}

nmo_status_t nmf_libnmo_decompile_file(nmo_document_t *workspace, const char *base, const char *path,
                                       const nmf_libraries_t *libraries, const char *const *imports,
                                       size_t import_count, nmf_report_t *report)
{
    return decompile_file(workspace, base, path, libraries, imports, import_count, false, report, NULL, NULL);
}

/* Importing a plugin contract is explicit. Embed the matched declaration
 * and prove the named source independently, with no dependency on its file. */
static nmo_status_t project_private(nmo_document_t *doc, const nmf_libraries_t *libraries,
                                    const char *const *imports, size_t count, const char *sha,
                                    char **source, size_t *size, nmf_report_t *report)
{
    nmf_ast_t **schemas = calloc(count,sizeof(*schemas)), *tree = NULL;
    if (!schemas) return NMO_ERR_NOMEM;
    nmo_status_t st = NMO_OK;
    bool changed = false;
    for (size_t i = 0; st == NMO_OK && i < count; ++i) {
        const char *input = NULL;
        size_t length = 0;
        if (!libraries || !libraries->read ||
            libraries->read(libraries->user,imports[i],&input,&length) != NMF_OK) {
            st = nmf_error(report,NMO_ERR_NOT_FOUND,"E_FLOW_OBJECT: missing library '%s'",imports[i]);
            break;
        }
        st = nmf_source_parse((nmf_source_t){imports[i],input,length},schemas+i,report);
        for (size_t j = 0; st == NMO_OK && j < schemas[i]->root_count; ++j) {
            nmf_ast_root_t *r = schemas[i]->roots[j];
            if (r->kind != NMF_ROOT_CLASS || !nmf_ast_attribute(r,"section")) continue;
            if (!tree)
                st = nmf_source_parse((nmf_source_t){"objects.nmf",*source,*size},&tree,report);
            if (st == NMO_OK && !nmf_plugin_lift_class(tree,r,&changed))
                st = nmf_error(report,NMO_ERR_INVALID_FORMAT,"E_FLOW_OBJECT: incompatible plugin contract '%s'",
                               r->name.text.data);
        }
    }
    if (st == NMO_OK && changed) {
        nmf_buffer_t named = {0};
        for (size_t i = 0; i < tree->root_count; ++i) {
            const nmf_ast_root_t *root = tree->roots[i];
            /* Private field projection rewrites class and object records only.
             * Preserve the pulse order and layout of already lifted scripts. */
            if (root->kind == NMF_ROOT_SCRIPT) {
                nmf_append(&named, *source + root->span.begin, root->span.end - root->span.begin);
                nmf_append(&named, "\n", 1);
            } else
                nmf_ast_write_root(&named, root);
        }
        st = named.failed ? NMO_ERR_NOMEM : nmf_prove_objects(doc,libraries,&named,sha,report);
        if (st == NMO_OK) {
            nmf_free(*source);
            *source = named.data;
            *size = named.size;
        } else free(named.data);
    }
    nmf_ast_destroy(tree);
    for (size_t i = 0; i < count; ++i) nmf_ast_destroy(schemas[i]);
    free(schemas);
    return st;
}

#include "detached_script.inc"

nmo_status_t nmf_libnmo_decompile_path(nmo_context_t *ctx, const char *graph_path,
                                       const char *output_path,
                                       const nmf_decompile_options_t *options, char **out_source,
                                       size_t *out_size, nmf_report_t *report)
{
    nmf_report_release(report);
    if (out_source)
        *out_source = NULL;
    if (out_size)
        *out_size = 0;
    if (!ctx || !graph_path || (!output_path && !out_source))
        return NMO_ERR_INVALID_ARGUMENT;
    const nmf_fs_t *fs = nmf_libnmo_fs();
    if (output_path &&
        (!strcmp(output_path, graph_path) || fs->same_file(fs->user, output_path, graph_path)))
        return nmf_error(report, NMO_ERR_INVALID_ARGUMENT,
                         "decompile output must not overwrite base");
    if (options && options->bindings &&
        (!options->objects || !options->lift || options->compact || options->restore_source))
        return NMO_ERR_INVALID_ARGUMENT;
    if (options && options->restore_source) {
        if (!options->lift || options->names_from || options->geometry || options->compact ||
            options->view || options->records || options->import_count)
            return NMO_ERR_INVALID_ARGUMENT;
        NMO_RETURN_IF_ERROR(nmf_verify_region_views(ctx, graph_path, options->libraries, report, NULL));
        return nmf_restore_source(ctx, graph_path, output_path, options, out_source, out_size, report);
    }
    const nmf_libraries_t *libraries = options ? options->libraries : NULL;
    const char *const *imports = options ? options->imports : NULL;
    size_t import_count = options ? options->import_count : 0;
    bool inline_raw = options && options->inline_raw;
    bool lift = options && options->lift;
    nmo_document_t *document = NULL;
    nmf_region_views_t views = {0};
    nmo_status_t status = nmf_verify_region_views(ctx, graph_path, libraries, report, lift ? &views : NULL);
    if (status == NMO_OK) {
        nmf_report_release(report);
        status = nmo_document_load_file(ctx, graph_path, NULL, &document);
    }
    if (status == NMO_OK) {
        if (output_path && !inline_raw && !(options && (options->objects || options->records || options->view))) {
            status = decompile_file(document, graph_path, output_path, libraries,
                                     imports, import_count, lift, report, &views,
                                     options ? options->names_from : NULL);
        } else {
            char sha[65];
            char *source = NULL;
            size_t size = 0;
            /* Names an earlier object source gave, kept by file ID. */
            bool standalone = false;
            edited_names_t edited = {0};
            nmf_readable_kept_t kept_names = {0};
            const nmf_readable_kept_t *kept = NULL;
            status = nmf_file_sha256(graph_path, sha);
            if (status == NMO_OK && options && options->objects && options->names_from) {
                status = nmf_read_source(options->names_from, NULL, &edited.text, report);
                if (status == NMO_OK)
                    status = nmf_source_parse((nmf_source_t){options->names_from, edited.text.data, edited.text.size},
                                              &edited.tree, report);
                nmf_catalog_t catalog = nmf_libnmo_catalog(nmo_document_get_context(document));
                if (status == NMO_OK && !nmf_document_names(edited.tree, &catalog, &kept_names))
                    status = NMO_ERR_NOMEM;
                kept = &kept_names;
            }
            if (status == NMO_OK && options && options->view) {
                const char *slash = strrchr(graph_path, '/');
                const char *backslash = strrchr(graph_path, '\\');
                if (backslash && (!slash || backslash > slash))
                    slash = backslash;
                status = nmf_libnmo_view(document, libraries, options->encoding, slash ? slash + 1 : graph_path, &source,
                                         &size, report);
            } else if (status == NMO_OK && options && options->records)
                status = nmf_records_export(graph_path, &source, &size, report);
            else if (status == NMO_OK && options && options->objects &&
                     nmo_document_get_file_state(document) &&
                     nmo_document_get_file_state(document)->info.file_version == 8)
                status = nmf_indexed_export(document, graph_path, libraries, sha, options,
                                            kept, &source, &size, report);
            else if (status == NMO_OK && options && options->objects) {
                nmf_ast_t *tree = NULL;
                status = decompile_tree(document, sha, libraries, imports, import_count, lift, &tree, report);
                if (status == NMO_OK && lift && !options->compact && !kept && !options->geometry) {
                    nmf_report_t trial = {0};
                    status = detached_script(document, tree, libraries, sha, &source, &size, &trial);
                    standalone = status == NMO_OK;
                    nmf_report_release(&trial);
                    if (detachable_failure(status))
                        status = NMO_OK;
                }
                if (status == NMO_OK && !standalone)
                    status = nmf_export_objects(document, tree, libraries, sha, lift, &source, &size, report);
                /* Prefer the editable creation view for ordinary v9 files.
                 * Preserved file IDs and legacy section layouts may require
                 * the indexed view. Both paths must prove byte identity. */
                if (detachable_failure(status) &&
                    nmo_document_get_file_state(document) &&
                    nmo_document_get_file_state(document)->info.file_version == 9) {
                    nmf_report_t trial = {0};
                    nmo_status_t projected = nmf_indexed_export(document, graph_path, libraries, sha, options,
                                                           kept, &source, &size, &trial);
                    /* Keep the final reconstruction diagnostic. The first
                     * view may only have reported a non-projectable class. */
                    if (projected == NMO_OK || trial.detail) {
                        status = projected;
                        if (report) {
                            nmf_report_release(report);
                            *report = trial;
                            trial = (nmf_report_t){0};
                        }
                    }
                    nmf_report_release(&trial);
                    /* A freshly created scene may have a membership layout
                     * outside the indexed codec. Try the byte-checked
                     * creation view with its script connections detached. */
                    if (tree && !lift && !kept && !options->geometry &&
                        detachable_failure(status)) {
                        nmo_status_t created = nmf_export_objects(document, tree, libraries, sha, true,
                                                                  &source, &size, &trial);
                        if (created == NMO_OK) {
                            status = created;
                            if (report) {
                                nmf_report_release(report);
                                *report = trial;
                                trial = (nmf_report_t){0};
                            }
                        }
                        nmf_report_release(&trial);
                    }
                }
                nmf_ast_destroy(tree);
            } else if (status == NMO_OK)
                status = decompile_text(document, sha, libraries, imports, import_count,
                                        lift, &source, &size, report, &views, options ? options->names_from : NULL);
            if (status == NMO_OK && options && options->objects && import_count)
                status = project_private(document,libraries,imports,import_count,sha,&source,&size,report);
            if (status == NMO_OK && options && options->objects && !options->compact && !standalone) {
                nmf_ast_t *tree = NULL;
                nmf_buffer_t pretty = {0};
                status = nmf_source_parse((nmf_source_t){"objects.nmf", source, size}, &tree, report);
                for (size_t i = 0; status == NMO_OK && i < tree->root_count; ++i)
                    if (tree->roots[i]->kind == NMF_ROOT_DOCUMENT &&
                        nmf_ast_record_field(tree->roots[i]->as.object.fields, "script_bindings"))
                        standalone = true; /* Already printed and independently verified. */
                if (status == NMO_OK && !standalone)
                    status = nmf_render_verified_document(document, libraries, sha, tree, kept, lift, false,
                                                          &pretty, report);
                nmf_ast_destroy(tree);
                if (standalone) {
                    pretty.data = source;
                    pretty.size = size;
                    source = NULL;
                }
                if (status == NMO_OK && lift && !options->bindings && !options->geometry && pretty.data &&
                    strstr(pretty.data, "script_bindings:")) {
                    nmf_ast_t *view = NULL;
                    nmf_report_t trial = {0};
                    nmf_buffer_t candidate = {0};
                    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
                    size_t count = nmo_object_repository_get_count(repo);
                    if (nmf_source_parse((nmf_source_t){"scene.nmf", pretty.data, pretty.size}, &view, &trial) == NMO_OK) {
                        uint32_t *ids = nmf_arena_alloc(&view->arena, count * sizeof(*ids));
                        for (size_t j = 0; ids && j < count; ++j)
                            ids[j] = nmo_object_repository_get_by_index(repo, j)->file_id;
                        nmf_catalog_t catalog = nmf_libnmo_catalog(nmo_document_get_context(document));
                        if (ids && nmf_persistent_source(view, &catalog, ids, count, &candidate) &&
                            nmf_prove_objects(document, libraries, &candidate, sha, &trial) == NMO_OK) {
                            free(pretty.data);
                            pretty = candidate;
                            candidate.data = NULL;
                        }
                    }
                    free(candidate.data);
                    nmf_report_release(&trial);
                    nmf_ast_destroy(view);
                }
                if (status == NMO_OK) {
                    nmf_free(source);
                    source = pretty.data;
                    size = pretty.size;
                } else
                    free(pretty.data);
            }
            if (status == NMO_OK && output_path && options && options->geometry) {
                nmf_buffer_t split = {0};
                status = nmf_split_geometry(output_path, options->geometry, source, size, &split, report);
                nmf_free(source);
                source = split.data;
                size = split.size;
            }
            if (status == NMO_OK && output_path) {
                status = nmf_write(output_path, source, size);
                if (report)
                    report->artifact_written = status == NMO_OK;
                nmf_free(source);
            } else if (status == NMO_OK) {
                *out_source = source;
                if (out_size)
                    *out_size = size;
            } else {
                nmf_free(source);
            }
            edited_names_release(&edited);
        }
    }
    nmf_region_views_dispose(&views);
    nmo_document_release(document);
    return status;
}

nmo_status_t nmf_libnmo_compare_files(nmo_context_t *ctx, const char *expected_path,
                                      const char *actual_path, const nmf_libraries_t *libraries,
                                      nmf_report_t *report)
{
    nmf_report_release(report);
    if (!ctx || !expected_path || !actual_path)
        return NMO_ERR_INVALID_ARGUMENT;
    nmo_document_t *first = NULL, *second = NULL;
    nmf_libnmo_snapshot_t *before = NULL, *after = NULL;
    nmo_status_t status = nmf_libnmo_verify_artifacts(ctx, expected_path, libraries, report);
    if (status == NMO_OK) {
        nmf_report_release(report);
        status = nmo_document_load_file(ctx, expected_path, NULL, &first);
    }
    if (status == NMO_OK)
        status = nmf_libnmo_snapshot_capture(first, &before);
    if (status == NMO_OK)
        status = nmf_libnmo_verify_artifacts(ctx, actual_path, libraries, report);
    if (status == NMO_OK) {
        nmf_report_release(report);
        status = nmo_document_load_file(ctx, actual_path, NULL, &second);
    }
    if (status == NMO_OK)
        status = nmf_libnmo_snapshot_capture(second, &after);
    if (status == NMO_OK)
        status = nmf_libnmo_snapshot_compare(before, after, report);
    nmf_libnmo_snapshot_destroy(before);
    nmf_libnmo_snapshot_destroy(after);
    nmo_document_release(second);
    nmo_document_release(first);
    return status;
}

static bool operation_local_in(const nmf_ast_record_t *records, size_t count,
                                 const nmf_instances_t *instances, uint32_t id)
{
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_record_t *record = &records[i];
        const nmf_native_node_t *node = record->operation ? nmf_instances_native(instances, record->file_id) : NULL;
        if (node && (id == node->operation_locals[0] || id == node->operation_locals[1]))
            return true;
        const nmf_ast_item_t *item = record->item;
        if (item && item->kind == NMF_ITEM_GRAPH &&
            operation_local_in(item->as.graph.records, item->as.graph.record_count, instances, id))
            return true;
    }
    return false;
}

static bool asserted_operation_local(const nmf_ast_t *source, const nmf_instances_t *instances, uint32_t id)
{
    for (size_t i = 0; id && i < source->root_count; ++i) {
        const nmf_ast_root_t *root = source->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT &&
            operation_local_in(root->as.script.records, root->as.script.record_count, instances, id))
            return true;
    }
    return false;
}

typedef enum {
    LOCAL_OTHER, LOCAL_INT, LOCAL_BOOL, LOCAL_FLOAT, LOCAL_TIME, LOCAL_ANGLE, LOCAL_KEY, LOCAL_ENUM
} local_kind_t;

static const nmo_parameterlocal_state_t *plain_local(const nmo_object_repository_t *repo,
                                                     const nmo_type_registry_t *types, uint32_t id,
                                                     local_kind_t *kind)
{
    const nmo_object_t *obj = nmo_object_repository_find_by_file_id(repo, id);
    const nmo_parameterlocal_state_t *s =
        obj && obj->class_id == NMO_CID_PARAMETERLOCAL && !obj->fidelity_canonical ? obj->state : NULL;
    const nmf_guid_t type = s ? (nmf_guid_t){s->base.type_guid.d1, s->base.type_guid.d2} : (nmf_guid_t){0};
    *kind = !s                                     ? LOCAL_OTHER
            : nmf_guid_equal(type, NMF_GUID_INT)   ? LOCAL_INT
            : nmf_guid_equal(type, NMF_GUID_BOOL)  ? LOCAL_BOOL
            : nmf_guid_equal(type, NMF_GUID_FLOAT) ? LOCAL_FLOAT
            : nmf_guid_equal(type, NMF_GUID_TIME)  ? LOCAL_TIME
            : nmf_guid_equal(type, NMF_GUID_ANGLE) ? LOCAL_ANGLE
            : nmf_guid_equal(type, NMF_GUID_KEYBOARD_KEY) ? LOCAL_KEY
            /* Saved as the GUID of the type it holds, not the members' index. */
            : nmf_guid_equal(type, NMF_GUID_REGISTERED_PARAMETER) ? LOCAL_OTHER
            : nmf_named_values(types, s->base.type_guid)          ? LOCAL_ENUM
                                                                  : LOCAL_OTHER;
    return s;
}

static uint8_t *copy_bytes(const void *bytes, size_t size)
{
    uint8_t *copy = malloc(size ? size : 1);
    if (copy && size)
        memcpy(copy, bytes, size);
    return copy;
}

/* The value a Local holds now, in the form of `want`'s store; false when the
 * Local does not keep its value there. */
static bool current_value(const nmo_parameter_state_t *value, nmf_value_edit_t *now)
{
    if (!value->has_state)
        return false;
    switch (now->store) {
    case NMF_STORED_BYTES:
        if (value->mode != CKPARAM_MODE_BUFFER || !value->buffer_data.data || !value->buffer_data.count ||
            value->subchunk || value->object_ref.state != NMO_REF_NONE)
            return false;
        now->before = (uint8_t *)value->buffer_data.data;
        now->before_size = value->buffer_data.count;
        return true;
    case NMF_STORED_CHUNK:
        return value->mode == CKPARAM_MODE_SUBCHUNK && value->subchunk;
    case NMF_STORED_OBJECT:
        return value->mode == CKPARAM_MODE_OBJECT && !value->buffer_data.count && !value->subchunk;
    case NMF_STORED_MANAGER:
        now->before_entry = value->manager_value;
        return value->mode == CKPARAM_MODE_MANAGER && !value->buffer_data.count &&
               value->manager_guid.d1 == now->manager.d1 && value->manager_guid.d2 == now->manager.d2;
    }
    return false;
}

/* The edit a source makes to a Local's value, if it is one the plan can
 * carry: `want` gives the store and the value afterwards, or is NULL for any
 * other. A value the Local already holds needs no edit. */
static nmo_status_t local_edit(const nmo_object_repository_t *repo, const nmo_type_registry_t *types, uint32_t id,
                                const nmf_value_edit_t *want, const nmf_ast_t *expected,
                                const nmf_instances_t *instances, nmf_plan_t *plan, nmf_report_t *report)
{
    if (asserted_operation_local(expected, instances, id))
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: Local %u stores an asserted Op operation GUID", id);
    local_kind_t kind;
    const nmo_parameterlocal_state_t *s = plain_local(repo, types, id, &kind);
    nmf_value_edit_t now = want ? *want : (nmf_value_edit_t){0};
    if ((plan->kind != NMF_KEEP && plan->kind != NMF_VALUE) || !s || !want || s->is_setting || s->is_myself ||
        !current_value(&s->base, &now))
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: Local %u requires an edit of the value it keeps in the form "
                          "decompile writes; all other fields assert the base", id);
    const nmf_guid_t type = {s->base.type_guid.d1, s->base.type_guid.d2};
    if (now.store == NMF_STORED_BYTES) {
        /* A string ends at its only zero byte; any other value keeps its width. */
        const bool string = nmf_guid_equal(type, NMF_GUID_STRING);
        if (string ? memchr(now.after, 0, now.after_size) != now.after + now.after_size - 1 || !now.after_size
                   : now.after_size != now.before_size)
            return nmf_error(report, NMO_ERR_INVALID_ARGUMENT, string
                                 ? "E_FLOW_VALUE: Local %u takes a string, or bytes ending at their only zero byte"
                                 : "E_FLOW_VALUE: Local %u takes a value of its type's width", id);
        if (kind == LOCAL_BOOL && (now.after[0] > 1 || now.after[1] || now.after[2] || now.after[3]))
            return nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "E_FLOW_VALUE: Boolean must be 0 or 1 (Local %u)", id);
        if (now.after_size == now.before_size && !memcmp(now.before, now.after, now.after_size))
            return NMO_OK;
    }
    void *serialized = NULL;
    nmo_arena_t *scratch = NULL;
    if (now.store == NMF_STORED_CHUNK) {
        scratch = nmo_arena_create(NULL, 4096);
        if (!scratch || nmo_chunk_serialize_version1(s->base.subchunk, &serialized, &now.before_size, scratch) != NMO_OK) {
            nmo_arena_destroy(scratch);
            return NMO_ERR_NOMEM;
        }
        now.before = serialized;
        if (now.after_size == now.before_size && !memcmp(now.before, now.after, now.after_size)) {
            nmo_arena_destroy(scratch);
            return NMO_OK;
        }
    }
    if (now.store == NMF_STORED_OBJECT) {
        const nmo_ref_t ref = s->base.object_ref;
        const nmo_object_t *held = ref.state == NMO_REF_NONE
            ? NULL : nmo_object_repository_find_by_id(repo, nmo_ref_runtime_id(&ref));
        now.before_entry = held ? held->file_id : 0;
    }
    if ((now.store == NMF_STORED_OBJECT || now.store == NMF_STORED_MANAGER) && now.before_entry == now.after_entry)
        return NMO_OK;
    nmo_status_t status = NMO_OK;
    if (plan->value_count == plan->value_capacity) {
        size_t cap = plan->value_capacity ? plan->value_capacity * 2 : 4;
        nmf_value_edit_t *values = cap > plan->value_count && cap <= SIZE_MAX / sizeof(*values)
            ? realloc(plan->values, cap * sizeof(*values)) : NULL;
        if (!values)
            status = NMO_ERR_NOMEM;
        else {
            plan->values = values;
            plan->value_capacity = cap;
        }
    }
    if (status == NMO_OK) {
        now.file_id = id;
        now.owner_file_id = nmf_file_id(repo, nmo_ref_runtime_id(&s->owner));
        now.type = type;
        now.mode = s->base.mode;
        if (now.store == NMF_STORED_BYTES || now.store == NMF_STORED_CHUNK) {
            now.before = copy_bytes(now.before, now.before_size);
            now.after = copy_bytes(now.after, now.after_size);
            if (!now.before || !now.after) {
                free(now.before);
                free(now.after);
                status = NMO_ERR_NOMEM;
            }
        } else
            now.before = now.after = NULL;
    }
    if (status == NMO_OK) {
        plan->values[plan->value_count++] = now;
        plan->kind = NMF_VALUE;
    }
    nmo_arena_destroy(scratch);
    return status;
}

/* The bytes of a bytes literal's digits; NULL when they are not whole bytes. */
static uint8_t *literal_bytes(const char *hex, size_t *size)
{
    const size_t digits = hex ? strlen(hex) : 0;
    if (!hex || digits % 2)
        return NULL;
    uint8_t *bytes = malloc(digits / 2 ? digits / 2 : 1);
    for (size_t i = 0; bytes && i < digits / 2; ++i) {
        unsigned x;
        if (sscanf(hex + 2 * i, "%2x", &x) != 1) {
            free(bytes);
            return NULL;
        }
        bytes[i] = (uint8_t)x;
    }
    *size = digits / 2;
    return bytes;
}

/* The edit a source makes to one raw record's stored buffer. */
static nmo_status_t buffer_edit(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                                 const nmf_ast_value_t *original,
                                 const nmf_ast_value_t *edited, const nmf_ast_t *expected,
                                 const nmf_instances_t *instances, nmf_plan_t *plan, nmf_report_t *report)
{
    const nmf_ast_value_t *file_id = nmf_ast_record_field(original, "file_id");
    uint32_t id = file_id && file_id->kind == NMF_VALUE_UNSIGNED
                      ? (uint32_t)file_id->as.unsigned_integer
                      : 0;
    nmf_value_edit_t want = {.store = NMF_STORED_BYTES};
    want.after = edited->kind == NMF_VALUE_BYTES ? literal_bytes(edited->as.text.data, &want.after_size) : NULL;
    nmo_status_t status = local_edit(repo, types, id, want.after ? &want : NULL, expected, instances, plan, report);
    free(want.after);
    return status;
}

/* The file ID of the object a source names: object("Name") for a name only
 * that object has, object(file_id: N) or none (0). */
static bool named_object(const nmo_object_repository_t *repo, const nmf_ast_expr_t *edited, uint32_t *file_id)
{
    *file_id = 0;
    if (nmf_literal_is(edited, NMF_VALUE_NONE))
        return true;
    const nmf_ast_arguments_t *args = nmf_literal_called(edited, "object", 1);
    if (!args)
        return false;
    const nmf_ast_argument_t *arg = &args->items[0];
    uint64_t number = 0;
    if (arg->key) {
        if (arg->key->kind != NMF_EXPR_PATH || !nmf_name_is(arg->key->as.path.name, "file_id") ||
            !nmf_literal_unsigned(arg->value, &number) || !number || number > UINT32_MAX)
            return false;
        const nmo_object_t *o = nmo_object_repository_find_by_file_id(repo, (uint32_t)number);
        *file_id = o && o->file_id == number ? o->file_id : 0;
        return *file_id != 0;
    }
    const char *name = nmf_literal_text(arg->value, NMF_VALUE_STRING);
    const nmo_object_t *found = NULL;
    for (size_t i = 0; name && *name && i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->name && !strcmp(o->name, name)) {
            if (found)
                return false;
            found = o;
        }
    }
    *file_id = found && found->file_id ? found->file_id : 0;
    return *file_id != 0;
}

/* The entry of a message or attribute a source names: message("Name") or
 * attribute("Name") for a name only that entry has, or by number. */
static bool named_entry(const nmo_document_t *doc, bool message, const nmf_ast_expr_t *edited, uint32_t *entry)
{
    const nmf_ast_arguments_t *args = nmf_literal_called(edited, message ? "message" : "attribute", 1);
    if (!args || args->items[0].key)
        return false;
    uint64_t number = 0;
    bool numbered = nmf_literal_unsigned(args->items[0].value, &number);
    if (numbered && number > INT32_MAX)
        return false;
    const char *name = nmf_literal_text(args->items[0].value, NMF_VALUE_STRING);
    nmo_arena_t *arena = numbered || (name && *name) ? nmo_arena_create(NULL, 0) : NULL;
    const char **messages = NULL;
    uint32_t count = 0;
    nmo_attributemanager_state_t attributes = {0};
    bool found = false, unique = true;
    if (arena && (message ? nmo_document_message_names(doc, arena, &messages, &count)
                          : nmo_document_attribute_types(doc, arena, &attributes)) == NMO_OK) {
        if (!message)
            count = attributes.attribute_count;
        if (numbered) {
            *entry = (uint32_t)number;
            found = number < count && (message ? messages[number] != NULL
                                                : attributes.attributes[number].present);
        }
        for (uint32_t i = 0; !numbered && i < count; ++i) {
            const char *at = message ? messages[i] : attributes.attributes[i].name;
            if (at && !strcmp(at, name)) {
                unique = !found;
                found = true;
                *entry = i;
            }
        }
    }
    nmo_arena_destroy(arena);
    return found && unique;
}

/* The edit a source makes to a structured value: an int literal for an int
 * Local, true or false for a bool one, a number for a float one, a duration
 * for a time one, a member name for an enum, key("Name") for a key, a string
 * or its bytes for a str, Type(x, y, ...) or bytes for a value of several
 * numbers, bytes for another fixed value, subchunk(bytes"...") for a value
 * kept as a chunk, none or object(...) for an object, and message(...),
 * attribute(...) or a number for a manager's entry. A float is the value
 * rounded to 32 bits. */
static nmo_status_t value_edit(const nmo_document_t *doc, const nmo_object_repository_t *repo,
                                const nmo_type_registry_t *types, uint32_t id, const nmf_ast_expr_t *edited,
                                const nmf_ast_t *expected, const nmf_instances_t *instances, nmf_plan_t *plan,
                                nmf_report_t *report)
{
    const nmf_ast_value_t *v = edited && edited->kind == NMF_EXPR_VALUE ? edited->as.value : NULL;
    local_kind_t kind;
    const nmo_parameterlocal_state_t *s = plain_local(repo, types, id, &kind);
    if (!s)
        return local_edit(repo, types, id, NULL, expected, instances, plan, report);
    const nmf_guid_t type = {s->base.type_guid.d1, s->base.type_guid.d2};
    nmf_value_edit_t want = {.store = NMF_STORED_BYTES};
    const char *takes = NULL;
    uint8_t four[4];
    if (s->base.mode == CKPARAM_MODE_OBJECT) {
        want.store = NMF_STORED_OBJECT;
        const nmo_type_descriptor_t *described = nmo_type_registry_find_by_guid(types, s->base.type_guid);
        const nmo_object_t *target = NULL;
        bool named = named_object(repo, edited, &want.after_entry);
        if (named && want.after_entry)
            target = nmo_object_repository_find_by_file_id(repo, want.after_entry);
        if (named && !want.after_entry && s->base.object_ref.state != NMO_REF_NONE)
            /* libnmo sets an object reference but cannot clear one. */
            return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                             "E_FLOW_CAPABILITY: Local %u holds an object, which an edit may change to "
                             "another object but not to none", id);
        if (!named || (target && (!described || !described->object_class_id ||
                                  !nmo_type_query_class_is_derived_from(types, target->class_id,
                                                                        described->object_class_id))))
            takes = "object(\"Name\") or object(file_id: N) of an object of its class";
    } else if (s->base.mode == CKPARAM_MODE_MANAGER) {
        want.store = NMF_STORED_MANAGER;
        want.manager = (nmf_guid_t){s->base.manager_guid.d1, s->base.manager_guid.d2};
        const bool message = nmf_guid_equal(type, NMF_GUID_MESSAGE);
        uint64_t number = 0;
        if (message || nmf_guid_equal(type, NMF_GUID_ATTRIBUTE)) {
            if (!named_entry(doc, message, edited, &want.after_entry))
                takes = message ? "message(\"Name\") of a message only it has, or message(N)"
                                : "attribute(\"Name\") of an attribute only it has, or attribute(N)";
        } else if (nmf_literal_unsigned(edited, &number) && number <= INT32_MAX) {
            if (number != s->base.manager_value)
                return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                                 "E_FLOW_CAPABILITY: Local %u uses a manager whose entry domain is unknown; "
                                 "its saved entry may be preserved, but a new number needs a host contract", id);
            want.after_entry = (uint32_t)number;
        } else
            takes = "the number of an entry of its manager";
    } else if (s->base.mode == CKPARAM_MODE_SUBCHUNK) {
        want.store = NMF_STORED_CHUNK;
        const nmf_ast_arguments_t *args = nmf_literal_called(edited, "subchunk", 1);
        want.after = args && !args->items[0].key
            ? literal_bytes(nmf_literal_text(args->items[0].value, NMF_VALUE_BYTES), &want.after_size) : NULL;
        if (!want.after)
            takes = "subchunk(bytes\"...\")";
    } else if (nmf_guid_equal(type, NMF_GUID_STRING)) {
        const char *text = nmf_literal_text(edited, NMF_VALUE_STRING);
        if (text) {
            want.after_size = strlen(text) + 1;
            want.after = copy_bytes(text, want.after_size);
        } else
            want.after = literal_bytes(nmf_literal_text(edited, NMF_VALUE_BYTES), &want.after_size);
        if (!want.after)
            takes = "a string, or bytes ending at their only zero byte";
    } else if (nmf_guid_equal(type, NMF_GUID_REGISTERED_PARAMETER)) {
        /* The type it holds, by its word, or the bytes of that type's GUID. */
        want.after = literal_bytes(nmf_literal_text(edited, NMF_VALUE_BYTES), &want.after_size);
        for (size_t i = 0; !want.after && edited && edited->kind == NMF_EXPR_PATH && !edited->as.path.base &&
                           !edited->as.path.count && i < NMF_WORD_COUNT;
             ++i) {
            if (!nmf_text_is(edited->as.path.name.text, nmf_words[i].word))
                continue;
            const uint32_t d[2] = {nmf_words[i].guid.d1, nmf_words[i].guid.d2};
            if (!(want.after = malloc(8)))
                return NMO_ERR_NOMEM;
            for (size_t k = 0; k < 8; ++k)
                want.after[k] = (uint8_t)(d[k / 4] >> 8 * (k % 4));
            want.after_size = 8;
        }
        if (!want.after)
            takes = "a type word such as bool, or the bytes of the type's GUID";
    } else if (kind == LOCAL_OTHER) {
        /* A value of several numbers, or the bytes of another fixed one. */
        const size_t components = nmf_original_components(type);
        const nmf_ast_arguments_t *args = NULL;
        want.after = literal_bytes(nmf_literal_text(edited, NMF_VALUE_BYTES), &want.after_size);
        if (!want.after && components && nmf_literal_call(edited, &args) && args && args->count == components) {
            want.after_size = 4 * components;
            want.after = malloc(want.after_size);
            for (size_t i = 0; want.after && i < components; ++i) {
                double number = NAN;
                const float rounded = nmf_literal_component(type, args->items[i].value, &number) ? (float)number : 0.0f;
                if (args->items[i].key || !isfinite(number) || fabs(number) > FLT_MAX ||
                    (number != 0.0 && rounded == 0.0f)) {
                    free(want.after);
                    want.after = NULL;
                    break;
                }
                memcpy(want.after + 4 * i, &rounded, 4);
            }
        }
        if (!want.after)
            takes = components ? "its type's numbers, as decompile writes them, or bytes of its width"
                               : "bytes of its width";
    } else {
        const bool integral = kind == LOCAL_INT || kind == LOCAL_ENUM || kind == LOCAL_KEY;
        const nmf_ast_arguments_t *key = kind == LOCAL_KEY ? nmf_literal_called(edited, "key", 1) : NULL;
        uint32_t bits = 0;
        bool fits = false;
        if (v && kind == LOCAL_BOOL && v->kind == NMF_VALUE_BOOL) {
            bits = v->as.boolean;
            fits = true;
        } else if (v && integral && v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT32_MAX) {
            bits = (uint32_t)v->as.unsigned_integer;
            fits = true;
        } else if (v && integral && v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT32_MIN &&
                   v->as.signed_integer <= INT32_MAX) {
            bits = (uint32_t)(int32_t)v->as.signed_integer;
            fits = true;
        } else if (v && kind == LOCAL_ENUM && v->kind == NMF_VALUE_STRING) {
            const nmo_type_descriptor_t *named = nmf_named_values(types, s->base.type_guid);
            int32_t member = 0;
            fits = nmf_member_text_read(v->as.text.data, v->as.text.size, nmf_named_values_flags(named),
                                        nmf_named_value_member, (void *)named, &member);
            bits = (uint32_t)member;
        } else if (key && !key->items[0].key) {
            const char *name = nmf_literal_text(key->items[0].value, NMF_VALUE_STRING);
            bits = name ? nmo_behavior_keyboard_key_from_name(name) : 0;
            fits = bits && bits <= INT32_MAX;
        } else if (v && kind == LOCAL_ANGLE && v->kind == NMF_VALUE_ANGLE) {
            const float radians = nmf_angle_radians(v->as.real);
            fits = isfinite(radians);
            memcpy(&bits, &radians, sizeof(bits));
        } else if (v && (kind == LOCAL_FLOAT || kind == LOCAL_TIME)) {
            double number = NAN;
            if (kind == LOCAL_TIME && v->kind == NMF_VALUE_TIME)
                number = v->as.real;
            else if (kind == LOCAL_FLOAT)
                nmf_static_number(edited, &number);
            const float rounded = (float)number;
            /* Refuse what no float names: overflow, and a nonzero that would
             * round to zero. */
            fits = isfinite(number) && fabs(number) <= FLT_MAX && (number == 0.0 || rounded != 0.0f);
            if (fits)
                memcpy(&bits, &rounded, sizeof(bits));
        }
        if (fits) {
            for (size_t k = 0; k < 4; ++k)
                four[k] = (uint8_t)(bits >> (8 * k));
            want.after = four;
            want.after_size = 4;
        } else
            takes = kind == LOCAL_BOOL    ? "true or false"
                    : kind == LOCAL_INT   ? "a 32-bit integer literal"
                    : kind == LOCAL_ENUM  ? "a member name of its type or a 32-bit integer literal"
                    : kind == LOCAL_KEY   ? "key(\"Name\") of a known key or a 32-bit integer literal"
                    : kind == LOCAL_FLOAT ? "a finite number a float can hold"
                    : kind == LOCAL_ANGLE ? "an angle, such as 90deg"
                                          : "a finite duration a float can hold";
    }
    nmo_status_t status = takes ? nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "E_FLOW_VALUE: Local %u takes %s", id, takes)
                                : local_edit(repo, types, id, &want, expected, instances, plan, report);
    if (want.after != four)
        free(want.after);
    return status;
}

static nmo_status_t check_instance(const nmf_ast_record_t *node, const nmf_instances_t *instances,
                                    const nmf_buffer_t *path, nmf_report_t *report)
{
    const nmf_native_node_t *native = node->type.count == 2 && node->file_id
        ? nmf_instances_native(instances, node->file_id) : NULL;
    if (native) {
        if (names(node->type.segments[0], native->alias) && names(node->type.segments[1], native->block))
            return NMO_OK;
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: node %.*s at %.*s does not match the saved native prototype",
                         (int)node->symbol.text.size, node->symbol.text.data, (int)path->size, path->data);
    }
    for (size_t i = 0; node->type.count == 2 && instances && i < instances->block_count; ++i) {
        const nmf_block_instance_t *it = &instances->blocks[i];
        if ((node->file_id ? node->file_id == it->graph : names(node->symbol, it->name)) &&
            names(node->type.segments[0], it->alias) && names(node->type.segments[1], it->block))
            return NMO_OK;
    }
    const nmf_ast_name_t *alias = node->type.count == 2 ? &node->type.segments[0] : NULL;
    const nmf_ast_name_t *block = &node->type.segments[node->type.count - 1];
    return nmf_error(report, NMO_ERR_INVALID_STATE,
                     "E_FLOW_PRECONDITION: node %.*s at %.*s is not "
                     "an instance of %.*s%s%.*s in the base: the block built afresh "
                     "does not make the base's objects",
                     (int)node->symbol.text.size, node->symbol.text.data,
                     (int)path->size, path->data,
                     alias ? (int)alias->text.size : 0, alias ? alias->text.data : "",
                     alias ? "." : "", (int)block->text.size, block->text.data);
}

/* An operation item asserts the identity of a verified operation in the
 * base: the one its anchor names, or else the o_<file ID> its name is. */
static nmo_status_t check_operation(const nmf_ast_record_t *record, const nmf_instances_t *instances,
                                     const nmf_buffer_t *path, nmf_report_t *report)
{
    const nmf_ast_name_t *name = &record->item->as.operation.name;
    unsigned long file_id = record->file_id;
    int used = (int)name->text.size;
    if (file_id || (sscanf(name->text.data, "o_%lu%n", &file_id, &used) == 1 &&
                    (size_t)used == name->text.size && file_id <= UINT32_MAX)) {
        size_t member = 0;
        if (nmf_instances_operation(instances, (uint32_t)file_id, &member) && !member)
            return NMO_OK;
    }
    return nmf_error(report, NMO_ERR_INVALID_STATE,
                     "E_FLOW_PRECONDITION: operation %.*s at %.*s "
                     "is not one the base has: building it afresh, linked as the "
                     "base's object is, does not make the base's objects",
                     (int)name->text.size, name->text.data, (int)path->size, path->data);
}

static nmo_status_t check_instances(const nmf_ast_record_t *records, size_t count,
                                     const nmf_instances_t *instances, nmf_buffer_t *path,
                                     nmf_report_t *report)
{
    const bool raw = nmf_raw_body_index(records, count) < count;
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_record_t *record = &records[i];
        const size_t mark = path->size;
        if (record->item && record->item->kind == NMF_ITEM_GRAPH) {
            nmf_printf(path, ".records[%zu].item", i);
            NMO_RETURN_IF_ERROR(check_instances(record->item->as.graph.records,
                                                 record->item->as.graph.record_count, instances, path, report));
        } else if (record->item && record->item->kind == NMF_ITEM_OPERATION) {
            nmf_printf(path, ".records[%zu]", i);
            if (path->failed)
                return NMO_ERR_NOMEM;
            NMO_RETURN_IF_ERROR(check_operation(record, instances, path, report));
        } else if (record->type.count) {
            /* Ordinary graphs verify Nop by GUID, version and port lanes. */
            if (!raw && record->type.count == 1 && names(record->type.segments[0], "Nop"))
                continue;
            nmf_printf(path, ".records[%zu]", i);
            if (path->failed)
                return NMO_ERR_NOMEM;
            NMO_RETURN_IF_ERROR(check_instance(record, instances, path, report));
        }
        path->size = mark;
    }
    return path->failed ? NMO_ERR_NOMEM : NMO_OK;
}

/* Node and operation assertions only name verified instances of the base. */
static nmo_status_t missing_instance(const nmf_ast_t *input, const nmf_instances_t *instances,
                                     nmf_report_t *report)
{
    nmf_buffer_t path = {0};
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; status == NMO_OK && i < input->root_count; ++i) {
        const nmf_ast_root_t *root = input->roots[i];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        path.size = 0;
        nmf_printf(&path, "source[%zu]", i);
        status = check_instances(root->as.script.records, root->as.script.record_count, instances, &path, report);
    }
    free(path.data);
    return status;
}

/* Whether a source value stores what the base's does: a number the base
 * keeps as a float, alone or in Type(...), as the same 32 bits. */
static bool same_stored(const nmf_ast_expr_t *base, const nmf_ast_expr_t *source)
{
    if (nmf_ast_expr_equal(base, source))
        return true;
    if (!base || !source || base->kind != source->kind)
        return false;
    if (base->kind == NMF_EXPR_VALUE) {
        const nmf_ast_value_t *a = base->as.value;
        if (a->kind != NMF_VALUE_REAL || !a->single)
            return false;
        double x;
        if (!nmf_static_number(source, &x))
            return false;
        const float was = (float)a->as.real, now = (float)x;
        return isfinite(x) && fabs(x) <= FLT_MAX && !memcmp(&was, &now, sizeof(was));
    }
    if (base->kind != NMF_EXPR_PATH || base->as.path.count != 1 || source->as.path.count != 1 ||
        base->as.path.postfix[0].kind != NMF_POSTFIX_CALL || source->as.path.postfix[0].kind != NMF_POSTFIX_CALL ||
        !nmf_text_equal(base->as.path.name.text, source->as.path.name.text) ||
        !base->as.path.base != !source->as.path.base ||
        (base->as.path.base && !nmf_ast_expr_equal(base->as.path.base, source->as.path.base)))
        return false;
    const nmf_ast_arguments_t *a = &base->as.path.postfix[0].as.call, *b = &source->as.path.postfix[0].as.call;
    if (a->count != b->count)
        return false;
    for (size_t i = 0; i < a->count; ++i)
        if (a->items[i].key || b->items[i].key || !same_stored(a->items[i].value, b->items[i].value))
            return false;
    return true;
}

/* Follow the same record hierarchy as same_records. A shape mismatch is
 * diagnosed there, including its source path. Only adjust the private
 * projection, leaving every other assertion and both documents intact. */
static nmo_status_t collect_buffers(const nmo_document_t *doc, const nmo_object_repository_t *repo,
                                    const nmo_type_registry_t *types,
                                    const nmf_ast_t *expected,
                                    const nmf_instances_t *instances, nmf_plan_t *plan, nmf_report_t *report,
                                    const nmf_ast_record_t *records, size_t count,
                                    const nmf_ast_record_t *actual, size_t actual_count)
{
    for (size_t i = 0; i < count && i < actual_count; ++i) {
        const nmf_ast_item_t *a = records[i].item, *b = actual[i].item;
        if (a && b && a->kind == NMF_ITEM_GRAPH && b->kind == NMF_ITEM_GRAPH) {
            NMO_RETURN_IF_ERROR(collect_buffers(doc, repo, types, expected, instances, plan, report,
                                                a->as.graph.records, a->as.graph.record_count,
                                                b->as.graph.records, b->as.graph.record_count));
            continue;
        }
        /* A with value or a structured local the source changed. */
        if (records[i].pin_value_count && records[i].pin_value_count == actual[i].pin_value_count)
            for (size_t k = 0; k < records[i].pin_value_count; ++k) {
                nmf_ast_pin_value_t *was = &records[i].pin_values[k];
                const nmf_ast_pin_value_t *now = &actual[i].pin_values[k];
                if (was->file_id != now->file_id || nmf_ast_expr_equal(was->value, now->value))
                    continue;
                if (!same_stored(was->value, now->value))
                    NMO_RETURN_IF_ERROR(
                        value_edit(doc, repo, types, was->file_id, now->value, expected, instances, plan, report));
                was->value = now->value;
            }
        if (a && b && a->kind == NMF_ITEM_PORT && b->kind == NMF_ITEM_PORT && !a->as.port.pulse &&
            a->as.port.lane == NMF_PORT_LOCAL && b->as.port.lane == NMF_PORT_LOCAL && records[i].file_id &&
            records[i].file_id == actual[i].file_id && a->as.port.value && b->as.port.value &&
            !nmf_ast_expr_equal(a->as.port.value, b->as.port.value)) {
            if (!same_stored(a->as.port.value, b->as.port.value))
                NMO_RETURN_IF_ERROR(value_edit(doc, repo, types, records[i].file_id, b->as.port.value, expected, instances,
                                               plan, report));
            ((nmf_ast_item_t *)a)->as.port.value = b->as.port.value;
        }
        const nmf_ast_value_t *original = records[i].data;
        if (!original || original->kind != NMF_VALUE_RECORD || !actual[i].data)
            continue;
        /* Records of different objects in one place are a structural
         * mismatch for the comparison to report, not an edit. */
        const nmf_ast_value_t *was = nmf_ast_record_field(original, "file_id");
        const nmf_ast_value_t *now = nmf_ast_record_field(actual[i].data, "file_id");
        if (!was || !now || !nmf_ast_value_equal(was, now))
            continue;
        const nmf_ast_value_t *edited = nmf_ast_record_field(actual[i].data, "buffer");
        if (!edited)
            continue;
        for (size_t k = 0; k < original->as.record.count; ++k) {
            const nmf_ast_field_t *field = &original->as.record.fields[k];
            if (!nmf_text_is(field->key, "buffer") || nmf_ast_value_equal(field->value, edited))
                continue;
            NMO_RETURN_IF_ERROR(buffer_edit(repo, types, original, edited, expected, instances, plan, report));
            *field->value = *edited;
        }
    }
    return NMO_OK;
}

nmo_status_t nmf_complete_plan(nmo_document_t *workspace, const char *sha,
                               const nmf_ast_t *input, const nmf_instances_t *instances,
                               nmf_plan_t *plan, nmf_report_t *report)
{
    NMO_RETURN_IF_ERROR(missing_instance(input, instances, report));
    NMO_RETURN_IF_ERROR(check_ref_types(workspace, input, instances ? instances->libraries : NULL, report));
    nmf_ast_t *expected = NULL;
    NMO_RETURN_IF_ERROR(source_build(workspace, sha, instances, input, nmf_source_wire_lift(input),
                                     &expected, report));
    project_regions(expected, sha, input, instances ? instances->regions : NULL);
    const nmo_object_repository_t *repo =
        nmo_document_get_repository(workspace);
    const nmo_type_registry_t *types = nmo_context_get_type_registry(nmo_document_get_context(workspace));
    /* Constant locals the source writes in a node's with are compared the
     * way the base writes them there; the rest as the base's records. */
    uint32_t *folded = NULL;
    size_t folded_count = 0;
    nmo_status_t status = nmf_libnmo_folded_locals(input, &folded, &folded_count);
    if (status == NMO_OK && folded_count)
        status = nmf_libnmo_fold_constants(expected, nmo_document_get_repository(workspace), folded,
                                           folded_count);
    free(folded);
    /* A changed buffer is the declared delta; it is settled before anything
     * else is compared. */
    for (size_t i = 0; i < expected->root_count && status == NMO_OK; i++) {
        const nmf_ast_root_t *root = expected->roots[i];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        const nmf_ast_root_t *other =
            i < input->root_count && input->roots[i]->kind == NMF_ROOT_EXACT_SCRIPT
                ? input->roots[i]
                : NULL;
        if (other)
            status = collect_buffers(workspace, repo, types, expected, instances, plan, report,
                                     root->as.script.records, root->as.script.record_count,
                                     other->as.script.records, other->as.script.record_count);
    }
    if (status == NMO_OK && plan->value_count > 1) {
        qsort(plan->values, plan->value_count, sizeof(*plan->values), nmf_value_edit_compare);
        for (size_t i = 1; i < plan->value_count; ++i)
            if (plan->values[i].file_id == plan->values[i - 1].file_id) {
                status = nmf_error(report, NMO_ERR_INVALID_STATE,
                                   "E_FLOW_VALUE: duplicate Local edit for file_id %u", plan->values[i].file_id);
                break;
            }
    }
    if (status != NMO_OK) {
        nmf_ast_destroy(expected);
        return status;
    }
    /* A complete source asserts the base: it must say what the base
     * decompiles to, except for the Local buffers validated above. */
    nmf_buffer_t path = {0}, where = {0};
    bool matches = nmf_ast_asserts(expected, input, &path, &where);
    nmf_ast_destroy(expected);
    if (!matches)
        status = path.failed || where.failed
                     ? NMO_ERR_NOMEM
                     : nmf_error(report, NMO_ERR_INVALID_STATE,
                                  "E_FLOW_PRECONDITION: mismatch at %.*s [%.*s]; fields outside the "
                                  "declared delta are base assertions (a source from an older "
                                  "decompile must be decompiled again)",
                                  (int)(where.size < 400 ? where.size : 400), where.data ? where.data : "",
                                  (int)(path.size < 159 ? path.size : 159), path.data);
    free(path.data);
    free(where.data);
    if (status != NMO_OK)
        return status;
    if (report && plan->kind == NMF_VALUE) {
        report->changed_objects = plan->value_count;
        report->schedule_preserved = false;
        report->schedule_warnings = 1;
        report->schedule_budget_unknown = true;
    }
    return NMO_OK;
}
nmo_status_t nmf_libnmo_check(nmo_document_t *workspace, const char *sha, const char *source,
                              size_t size, const nmf_libraries_t *libraries,
                              nmf_report_t *report)
{
    nmf_report_release(report);
    nmf_ast_t *input = NULL;
    NMO_RETURN_IF_ERROR(nmf_source_parse(((nmf_source_t){NULL, source, size}), &input, report));
    nmf_plan_t plan = {0};
    nmf_instances_t instances = {0};
    nmo_status_t status =
        nmf_instances_of_source(workspace, libraries, input, &instances, report);
    if (status == NMO_OK)
        status = nmf_plan_build(workspace, sha, input, &instances, &plan, report);
    nmf_instances_dispose(&instances);
    nmf_plan_dispose(&plan);
    nmf_ast_destroy(input);
    return status;
}
