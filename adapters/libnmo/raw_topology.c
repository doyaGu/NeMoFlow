#include "raw_topology.h"
#include "anchor_snapshot.h"
#include "pulse_snapshot.h"
#include "type_names.h"
#include "src/decompile/pulse.h"
#include "src/language/literal.h"
#include "src/model/angle.h"
#include "src/model/member_text.h"
#include "src/model/original_values.h"
#include "src/model/parameter_types.h"
#include "behavior/nmo_behavior_view.h"
#include "document/nmo_document.h"
#include "object/builtin/nmo_attributemanager_schemas.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "core/nmo_arena.h"
#include "format/nmo_chunk.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
#include "type/nmo_type_system.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct body {
    nmf_ast_record_t *items;
    size_t count, capacity;
} body_t;

typedef struct scope {
    const nmo_script_node_t *node;
    nmf_ast_root_t *root;
    nmf_ast_item_t *graph;
    body_t body;
    nmf_set_t names, saved_names;
} scope_t;

typedef struct record_entry {
    uint32_t file_id;
    const nmf_ast_record_t *record;
    const scope_t *port_scope;
    nmf_ast_name_t port_name;
    bool moved;
    bool operation_endpoint;
    bool linked_local;
    bool declared_local; /* port_scope declares it as a Local or setting. */
} record_entry_t;

typedef struct behavior_entry {
    nmo_object_id_t id;
    scope_t *parent, *scope;
    nmf_ast_name_t symbol;
    bool native;
} behavior_entry_t;

typedef struct topology {
    const nmo_object_repository_t *repo;
    const nmo_script_model_t *model;
    const nmf_instances_t *instances;
    bool native;
    const nmo_type_registry_t *types;
    nmf_type_names_t type_names;
    nmf_arena_t *arena;
    /* The scope of the flat body, where operations and their links stay. */
    const scope_t *raw_scope;
    /* Every scope, so that script names can be told apart at file level. */
    const scope_t *scopes;
    size_t scope_count;
    nmf_set_t records, behaviors;
    /* The file's message and attribute names, read for the first Local that
     * holds one. */
    nmo_document_t *document;
    nmo_arena_t *manager_arena;
    bool managers_read;
    const char **messages;
    uint32_t message_count;
    nmo_attributemanager_state_t attributes;
} topology_t;

static nmf_ast_name_t word(const char *s)
{
    return (nmf_ast_name_t){.text = {s, strlen(s)}};
}

static nmf_ast_name_t copy_name(nmf_arena_t *arena, const char *name)
{
    return (nmf_ast_name_t){.text = nmf_arena_text(arena, name, strlen(name))};
}

static bool named(const nmf_ast_record_t *record, const char *name)
{
    return nmf_text_is(record->object.text, name);
}

static bool same_record_id(const void *a, const void *b)
{
    return ((const record_entry_t *)a)->file_id == ((const record_entry_t *)b)->file_id;
}

static record_entry_t *record_of(const topology_t *topology, uint32_t file_id)
{
    const record_entry_t key = {.file_id = file_id};
    return (record_entry_t *)nmf_set_find(&topology->records, nmf_hash_u32(file_id), &key);
}

static bool same_behavior_id(const void *a, const void *b)
{
    return ((const behavior_entry_t *)a)->id == ((const behavior_entry_t *)b)->id;
}

static const behavior_entry_t *behavior_of(const topology_t *topology, nmo_object_id_t id)
{
    const behavior_entry_t key = {.id = id};
    return nmf_set_find(&topology->behaviors, nmf_hash_u32(id), &key);
}

static const nmo_object_t *object_of(const topology_t *topology, nmo_object_id_t id)
{
    return nmo_object_repository_find_by_id(topology->repo, id);
}

static uint32_t raw_id(const nmf_ast_record_t *record)
{
    const nmf_ast_value_t *id = nmf_ast_record_field(record->data, "file_id");
    return id && id->kind == NMF_VALUE_UNSIGNED ? (uint32_t)id->as.unsigned_integer : 0;
}

static nmo_status_t index_record(topology_t *topology, uint32_t file_id,
                                   const nmf_ast_record_t *record, scope_t *scope)
{
    if (!file_id)
        return NMO_OK;
    record_entry_t *entry = nmf_arena_alloc(topology->records.arena, sizeof(*entry));
    if (!entry)
        return NMO_ERR_NOMEM;
    *entry = (record_entry_t){.file_id = file_id, .record = record, .port_scope = scope,
                               .port_name = scope ? record->symbol : (nmf_ast_name_t){0}};
    return nmf_set_add(&topology->records, nmf_hash_u32(file_id), entry) ? NMO_OK : NMO_ERR_NOMEM;
}

static nmo_status_t reserve_name(nmf_set_t *names, nmf_text_t symbol)
{
    if (!symbol.data)
        return NMO_OK;
    nmf_text_t *name = nmf_arena_alloc(names->arena, sizeof(*name));
    if (!name)
        return NMO_ERR_NOMEM;
    *name = symbol;
    return nmf_set_add(names, nmf_hash_text(*name), name) ? NMO_OK : NMO_ERR_NOMEM;
}

static nmo_status_t append(topology_t *topology, scope_t *scope, nmf_ast_record_t record)
{
    body_t *body = &scope->body;
    if (body->count == body->capacity) {
        if (body->capacity > SIZE_MAX / sizeof(*body->items) / 2)
            return NMO_ERR_NOMEM;
        const size_t capacity = body->capacity ? body->capacity * 2 : 8;
        nmf_ast_record_t *items = nmf_arena_alloc(topology->arena, capacity * sizeof(*items));
        if (!items)
            return NMO_ERR_NOMEM;
        if (body->count)
            memcpy(items, body->items, body->count * sizeof(*items));
        body->items = items;
        body->capacity = capacity;
    }
    /* The hash entries must survive growth of the record array. */
    NMO_RETURN_IF_ERROR(reserve_name(&scope->names, record.symbol.text));
    body->items[body->count++] = record;
    return NMO_OK;
}

static bool raw_symbol(nmf_text_t name)
{
    return name.size >= 2 && !memcmp(name.data, "o_", 2);
}

static bool usable_saved_name(nmf_text_t name)
{
    /* Raw members may still need these generated symbols in this body. */
    return name.size && nmf_literal_valid_utf8(name) && !nmf_text_is(name, "self") && !raw_symbol(name);
}

static bool available(const scope_t *scope, nmf_text_t name)
{
    return usable_saved_name(name) && !nmf_set_find(&scope->names, nmf_hash_text(name), &name);
}

static bool taken_alias(const scope_t *scope, nmf_text_t candidate)
{
    const uint64_t hash = nmf_hash_text(candidate);
    return nmf_set_find(&scope->names, hash, &candidate) ||
           nmf_set_find(&scope->saved_names, hash, &candidate);
}

/* An Op building block still called "Op" reads as its operation, such as
 * getWorldMatrix for Get World Matrix; false when there is no operation or
 * no identifier to make from it. The saved name is asserted separately. */
static bool operation_symbol(const topology_t *topology, const nmo_object_t *object, nmf_buffer_t *out)
{
    if (!object->name || strcmp(object->name, "Op"))
        return false;
    const nmo_script_node_t *node = nmo_script_model_find_node(topology->model, object->id);
    const char *operation = node ? node->operation_name : NULL;
    if (!operation)
        return false;
    bool start = true;
    for (const char *c = operation; *c; ++c) {
        const unsigned char ch = (unsigned char)*c;
        const bool letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
        if (!letter && !(ch >= '0' && ch <= '9')) {
            start = true;
            continue;
        }
        if (!out->size && !letter)
            nmf_append(out, "op", 2);
        char written = (char)ch;
        if (letter && !out->size)
            written = (char)(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
        else if (letter && start)
            written = (char)(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch);
        nmf_append(out, &written, 1);
        start = false;
    }
    return out->size && !out->failed && !raw_symbol((nmf_text_t){out->data, out->size}) &&
           !nmf_reserved_word(out->data, out->size);
}

static nmo_status_t use_saved_name(topology_t *topology, const scope_t *scope,
                                  const nmo_object_t *object, bool aliases, nmf_ast_name_t *symbol)
{
    if (aliases && topology->native) {
        nmf_buffer_t named = {0};
        if (operation_symbol(topology, object, &named)) {
            const size_t stem = named.size;
            for (size_t suffix = 2; !named.failed && taken_alias(scope, (nmf_text_t){named.data, named.size});
                 ++suffix) {
                named.size = stem;
                nmf_printf(&named, "_%zu", suffix);
            }
            if (!named.failed)
                *symbol = copy_name(topology->arena, named.data);
            free(named.data);
            return named.failed || !symbol->text.data ? NMO_ERR_NOMEM : NMO_OK;
        }
        free(named.data);
    }
    const char *saved = object->name;
    const nmf_text_t name = {saved, saved ? strlen(saved) : 0};
    if (!usable_saved_name(name))
        return NMO_OK;
    if (!nmf_set_find(&scope->names, nmf_hash_text(name), &name)) {
        *symbol = copy_name(topology->arena, saved);
        return symbol->text.data ? NMO_OK : NMO_ERR_NOMEM;
    }
    if (!aliases || !topology->native)
        return NMO_OK;

    /* Later objects of a name take the next free number after it, in the
     * order the scope declares them. */
    nmf_buffer_t alias = {0};
    nmf_append(&alias, saved, name.size);
    for (size_t i = 0; !alias.failed && i < name.size; ++i)
        if (alias.data[i] == ' ' || alias.data[i] == '-')
            alias.data[i] = '_';
    const size_t stem = alias.size;
    for (size_t suffix = 2; !alias.failed; ++suffix) {
        alias.size = stem;
        nmf_printf(&alias, "_%zu", suffix);
        /* A normalized name can land in the reserved raw-symbol namespace. */
        if (!alias.failed && !taken_alias(scope, (nmf_text_t){alias.data, alias.size}) &&
            !raw_symbol((nmf_text_t){alias.data, alias.size}))
            break;
    }
    if (!alias.failed)
        *symbol = copy_name(topology->arena, alias.data);
    free(alias.data);
    return alias.failed || !symbol->text.data ? NMO_ERR_NOMEM : NMO_OK;
}

size_t nmf_raw_body_index(const nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_record_t *record = &records[i];
        if (named(record, "self"))
            return i;
        if (!record->item || record->item->kind != NMF_ITEM_PORT || !record->item->as.port.pulse)
            break;
    }
    return count;
}

static size_t boundary_count(const nmf_ast_root_t *root)
{
    return nmf_raw_body_index(root->as.script.records, root->as.script.record_count);
}

static nmo_status_t index_root(topology_t *topology, scope_t *scope)
{
    const size_t boundary = boundary_count(scope->root);
    const nmf_ast_record_t *records = scope->root->as.script.records;
    for (size_t i = 0; i < boundary; ++i) {
        NMO_RETURN_IF_ERROR(index_record(topology, records[i].file_id, &records[i], scope));
        NMO_RETURN_IF_ERROR(append(topology, scope, records[i]));
    }
    return append(topology, scope, records[boundary]);
}

static nmo_status_t assert_saved_name(nmf_arena_t *arena, nmf_text_t name, nmf_ast_record_t *record)
{
    if (!nmf_text_equal(name, record->symbol.text)) {
        nmf_ast_value_t *saved = nmf_arena_alloc(arena, sizeof(*saved));
        if (!saved)
            return NMO_ERR_NOMEM;
        if (!name.data)
            saved->kind = NMF_VALUE_NONE;
        else if (nmf_literal_valid_utf8(name)) {
            saved->kind = NMF_VALUE_STRING;
            saved->as.text = nmf_arena_text(arena, name.data, name.size);
        } else {
            saved->kind = NMF_VALUE_BYTES;
            saved->as.text = nmf_literal_encode_bytes(arena, name.data, name.size);
        }
        record->raw_name = saved;
    }
    return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
}

static nmo_status_t native_record(nmf_arena_t *arena, const nmf_native_node_t *native,
                                   nmf_text_t name, int32_t priority, nmf_ast_record_t *record)
{
    nmf_ast_name_t *type = nmf_arena_alloc(arena, 2 * sizeof(*type));
    if (!type)
        return NMO_ERR_NOMEM;
    type[0] = copy_name(arena, native->alias);
    type[1] = copy_name(arena, native->block);
    NMO_RETURN_IF_ERROR(assert_saved_name(arena, name, record));
    record->object = word("node");
    record->file_id = native->file_id;
    if (priority)
        record->priority = (nmf_ast_priority_t){.present = true, .value = priority};
    record->data = NULL;
    record->type = (nmf_ast_type_name_t){type, 2};
    return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
}

static nmo_status_t child_behavior(topology_t *topology, behavior_entry_t *entry, scope_t *parent,
                                    scope_t *body, record_entry_t *original)
{
    nmf_ast_record_t record = *original->record;
    const nmo_object_t *object = object_of(topology, body->node->id);
    const char *saved = object->name;
    const nmf_text_t name = {saved, saved ? strlen(saved) : 0};
    const nmf_native_node_t *native = nmf_instances_native(topology->instances, original->file_id);
    NMO_RETURN_IF_ERROR(use_saved_name(topology, parent, object, native != NULL, &record.symbol));
    entry->parent = parent;
    entry->symbol = record.symbol;
    if (native) {
        NMO_RETURN_IF_ERROR(native_record(topology->arena, native, name, body->node->priority, &record));
        entry->native = true;
    } else if (!(body->node->flags & CKBEHAVIOR_USEFUNCTION) && body->node->depth <= NMF_GRAPH_DEPTH_MAX) {
        nmf_ast_item_t *graph = nmf_arena_alloc(topology->arena, sizeof(*graph));
        if (!graph)
            return NMO_ERR_NOMEM;
        graph->kind = NMF_ITEM_GRAPH;
        graph->as.graph.name = record.symbol;
        body->graph = graph;
        nmf_ast_record_t self = {.object = word("self"), .symbol = word("self"), .data = record.data};
        NMO_RETURN_IF_ERROR(append(topology, body, self));
        record.object = word("graph");
        record.file_id = original->file_id;
        record.data = NULL;
        record.item = graph;
        entry->scope = body;
    }
    if (native || record.item)
        record.behavior_file_id = original->file_id;
    NMO_RETURN_IF_ERROR(append(topology, parent, record));
    original->moved = true;
    return NMO_OK;
}

static const nmo_behaviorio_state_t *saved_io(const topology_t *topology, const nmo_script_io_t *io)
{
    const nmo_object_t *object = object_of(topology, io->id);
    const nmo_behaviorio_state_t *saved =
        object && object->class_id == NMO_CID_BEHAVIORIO ? object->state : NULL;
    const uint32_t mask = NMO_BEHAVIORIO_OLD_IN | NMO_BEHAVIORIO_OLD_OUT;
    const uint32_t direction = io->is_output ? NMO_BEHAVIORIO_OLD_OUT : NMO_BEHAVIORIO_OLD_IN;
    return saved && (saved->old_flags & mask) == direction ? saved : NULL;
}

static record_entry_t *io_record(const topology_t *topology, nmo_object_id_t id)
{
    const nmo_object_t *object = object_of(topology, id);
    return object ? record_of(topology, object->file_id) : NULL;
}

static nmo_status_t graph_ports(topology_t *topology, scope_t *scope)
{
    const nmo_script_node_t *graph = scope->node;
    const nmo_script_io_t *ios = nmo_script_model_ios(topology->model, NULL);
    for (size_t i = 0; i < graph->input_count + graph->output_count; ++i) {
        const nmo_script_io_t *io = &ios[graph->first_io + i];
        record_entry_t *entry = io_record(topology, io->id);
        if (!entry || entry->moved || entry->port_scope || !named(entry->record, "io"))
            continue;
        nmf_ast_record_t record = *entry->record;
        const nmo_behaviorio_state_t *saved = saved_io(topology, io);
        const uint32_t direction = io->is_output ? NMO_BEHAVIORIO_OLD_OUT : NMO_BEHAVIORIO_OLD_IN;
        const nmf_text_t name = {io->name, strlen(io->name)};
        if (saved && saved->has_flags && (saved->old_flags & ~NMO_BEHAVIORIO_OLD_ACTIVE) == direction &&
            available(scope, name)) {
            nmf_ast_item_t *port = nmf_arena_alloc(topology->arena, sizeof(*port));
            if (!port)
                return NMO_ERR_NOMEM;
            record.symbol.text = nmf_arena_text(topology->arena, name.data, name.size);
            if (!record.symbol.text.data)
                return NMO_ERR_NOMEM;
            port->kind = NMF_ITEM_PORT;
            port->as.port.pulse = true;
            port->as.port.lane = io->is_output ? NMF_PORT_OUT : NMF_PORT_IN;
            port->as.port.name = record.symbol;
            record.object = word(io->is_output ? "out" : "in");
            record.data = NULL;
            record.item = port;
            record.file_id = entry->file_id;
            record.saved_active = (saved->old_flags & NMO_BEHAVIORIO_OLD_ACTIVE) != 0;
        }
        NMO_RETURN_IF_ERROR(append(topology, scope, record));
        entry->moved = true;
        entry->port_scope = scope;
        entry->port_name = record.symbol;
    }
    return NMO_OK;
}

static nmf_control_endpoint_t endpoint(const topology_t *topology, const scope_t *scope,
                                         nmo_object_id_t io_id, bool source)
{
    const nmo_script_io_t *io = nmo_script_model_find_io(topology->model, io_id);
    if (!io || !saved_io(topology, io))
        return (nmf_control_endpoint_t){0};
    if (io->node_id == scope->node->id && io->is_output != source) {
        const record_entry_t *entry = io_record(topology, io_id);
        if (entry && entry->port_scope == scope)
            return (nmf_control_endpoint_t){.name = entry->port_name};
    } else if (io->is_output == source) {
        const behavior_entry_t *child = behavior_of(topology, io->node_id);
        if (child && child->parent == scope)
            return (nmf_control_endpoint_t){.name = child->symbol, .child = true, .ordinal = io->index};
    }
    return (nmf_control_endpoint_t){0};
}

static nmo_status_t graph_links(topology_t *topology, scope_t *scope)
{
    const nmo_object_t *graph = object_of(topology, scope->node->id);
    nmf_arena_t *scratch = scope->names.arena;
    nmf_anchor_edges_t edges;
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_edges(topology->repo, graph->state, scratch, &edges));
    bool *named_edges = nmf_arena_alloc(scratch, edges.count * sizeof(*named_edges));
    if (!named_edges || nmf_decompile_name_control_edges(scratch, edges, named_edges) != NMF_OK)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < edges.count; ++i) {
        const nmf_anchor_edge_t *edge = &edges.items[i];
        record_entry_t *entry = record_of(topology, edge->file_id);
        if (!entry || entry->moved || !named(entry->record, "link"))
            continue;
        nmf_ast_record_t record = *entry->record;
        const nmf_control_endpoint_t from = endpoint(topology, scope, edge->source, true);
        const nmf_control_endpoint_t to = endpoint(topology, scope, edge->target, false);
        if (from.name.text.data && to.name.text.data) {
            nmf_ast_record_t *projected = nmf_arena_alloc(scratch, sizeof(*projected));
            if (!projected)
                return NMO_ERR_NOMEM;
            const nmf_status_t status = nmf_decompile_control_link(topology->arena, &scope->names, edge,
                                                                  named_edges[i], from, to, projected);
            if (status != NMF_OK)
                return NMO_ERR_NOMEM;
            record = *projected;
        }
        NMO_RETURN_IF_ERROR(append(topology, scope, record));
        entry->moved = true;
    }
    return NMO_OK;
}

static const behavior_entry_t *native_child(const topology_t *topology, const scope_t *scope,
                                               nmo_object_id_t id)
{
    const behavior_entry_t *entry = behavior_of(topology, id);
    return entry && entry->native && entry->parent == scope ? entry : NULL;
}

static const nmo_object_t *parameter_object(const topology_t *topology, nmo_object_id_t id)
{
    const nmo_object_t *object = object_of(topology, id);
    if (!object || !object->file_id || !object->state)
        return NULL;
    switch (object->class_id) {
    case NMO_CID_PARAMETER:
    case NMO_CID_PARAMETERIN:
    case NMO_CID_PARAMETEROUT:
    case NMO_CID_PARAMETERLOCAL:
        return object;
    default:
        return NULL;
    }
}

static nmo_guid_t parameter_type(const nmo_object_t *object)
{
    if (object->class_id == NMO_CID_PARAMETERIN)
        return ((const nmo_parameterin_state_t *)object->state)->type_guid;
    const nmo_parameter_state_t *state = nmo_parameter_get_state(object);
    return state ? state->type_guid : NMO_GUID_NULL;
}

/* The graph that holds this one; NULL for a script. */
static const scope_t *enclosing(const topology_t *topology, const scope_t *scope)
{
    const behavior_entry_t *entry = behavior_of(topology, scope->node->id);
    return entry ? entry->parent : NULL;
}

/* Whether a name declared in `owner` reads as itself in `scope`: owner is
 * scope or holds it, and no graph from scope up to owner declares the same
 * name. */
static bool reaches(const topology_t *topology, const scope_t *scope, const scope_t *owner, nmf_text_t name)
{
#ifdef NMF_UNIT_FRONTEND
    /* A saved endpoint in another graph must start at the document root,
     * including when the owner is a visible ancestor. */
    if (scope != owner)
        return false;
#endif
    for (const scope_t *s = scope; s; s = enclosing(topology, s)) {
        if (s == owner)
            return true;
        if (nmf_set_find(&s->names, nmf_hash_text(name), &name))
            return false;
    }
    return false;
}

static nmo_status_t qualified(const topology_t *, const scope_t *, const record_entry_t *, nmf_ast_expr_t **);
static nmo_status_t path_to(const topology_t *, const scope_t *, const scope_t *, nmf_ast_name_t,
                            const nmf_ast_postfix_t *, nmf_ast_expr_t **);

/* A port of a node or graph: by the node's name where that reads as it,
 * as Lives.pin[0], else by a path, as Gameplay.Lives.pin[0]. NULL when
 * neither does. */
static nmo_status_t outer_port(const topology_t *topology, const scope_t *scope, const behavior_entry_t *owner,
                               const char *lane, size_t index, nmf_ast_expr_t **out)
{
    *out = NULL;
    if (!owner || !owner->parent || !owner->symbol.text.size)
        return NMO_OK;
    nmf_ast_expr_t *port = nmf_decompile_selector(topology->arena, owner->symbol, lane, index);
    if (!port || port->kind != NMF_EXPR_PATH || port->as.path.count != 1)
        return port ? NMO_OK : NMO_ERR_NOMEM;
    if (owner->parent == scope || reaches(topology, scope, owner->parent, owner->symbol.text)) {
        *out = port;
        return NMO_OK;
    }
    return path_to(topology, scope, owner->parent, owner->symbol, port->as.path.postfix, out);
}

static nmf_ast_expr_t *data_selector(const topology_t *topology, const scope_t *scope,
                                       const nmo_object_t *object)
{
    const record_entry_t *entry = record_of(topology, object->file_id);
    if (entry && entry->port_scope && reaches(topology, scope, entry->port_scope, entry->port_name.text))
        return nmf_decompile_selector(topology->arena, entry->port_name, NULL, 0);
    if (entry && entry->port_scope) {
        nmf_ast_expr_t *path = NULL;
        if (qualified(topology, scope, entry, &path) != NMO_OK)
            return NULL;
        if (path)
            return path;
    }
    const nmo_script_param_t *slot = nmo_script_model_find_param(topology->model, object->id);
    const char *lane = !slot                                    ? NULL
                       : slot->role == NMO_SCRIPT_PARAM_INPUT  ? "pin"
                       : slot->role == NMO_SCRIPT_PARAM_OUTPUT ? "pout"
                       : slot->role == NMO_SCRIPT_PARAM_TARGET ? "target"
                                                               : NULL;
    const size_t index = slot && slot->role != NMO_SCRIPT_PARAM_TARGET ? slot->index : 0;
    const behavior_entry_t *owner = lane ? native_child(topology, scope, slot->owner_id) : NULL;
    if (owner)
        return nmf_decompile_selector(topology->arena, owner->symbol, lane, index);
    if (lane) {
        nmf_ast_expr_t *path = NULL;
        if (outer_port(topology, scope, behavior_of(topology, slot->owner_id), lane, index, &path) != NMO_OK)
            return NULL;
        if (path)
            return path;
    }
    /* A parameter operation's port, by the o_<file ID> its record has in the
     * flat body, which no other record shares. */
    if (slot && (slot->role == NMO_SCRIPT_PARAM_OPERATION_INPUT || slot->role == NMO_SCRIPT_PARAM_OPERATION_OUTPUT)) {
        const nmo_object_t *operation = object_of(topology, slot->owner_id);
        if (operation && operation->class_id == NMO_CID_PARAMETEROPERATION && operation->file_id) {
            nmf_buffer_t symbol = {0};
            nmf_printf(&symbol, "o_%u", operation->file_id);
            const nmf_text_t text = symbol.failed ? (nmf_text_t){0}
                                                  : nmf_arena_text(topology->arena, symbol.data, symbol.size);
            free(symbol.data);
            if (!text.data)
                return NULL;
            const bool input = slot->role == NMO_SCRIPT_PARAM_OPERATION_INPUT;
            return nmf_decompile_selector(topology->arena, (nmf_ast_name_t){.text = text}, input ? "pin" : "pout",
                                          input ? slot->index : 0);
        }
    }
    return nmf_ast_new_file_selector(topology->arena, object->file_id);
}

static bool native_data_edge(const topology_t *topology, const scope_t *scope,
                             const nmo_script_data_edge_t *edge,
                             const nmo_object_t **source, const nmo_object_t **target)
{
    if (!native_child(topology, scope, edge->source_owner_id) &&
        !native_child(topology, scope, edge->target_owner_id))
        return false;
    *source = parameter_object(topology, edge->source_id);
    *target = parameter_object(topology, edge->target_id);
    if (!*source || !*target)
        return false;
    const nmo_guid_t from = parameter_type(*source), to = parameter_type(*target);
    return !nmo_guid_is_null(from) && !nmo_guid_is_null(to) &&
           nmo_type_guids_compatible(topology->types, from, to);
}

/* A Local a data link reads or writes is declared in the graph that owns
 * it, wherever the link is. */
static void mark_linked_local(const topology_t *topology, const nmo_object_t *object)
{
    if (object->class_id != NMO_CID_PARAMETERLOCAL)
        return;
    record_entry_t *entry = record_of(topology, object->file_id);
    if (entry)
        entry->linked_local = true;
}

/* The name a scope is declared by: a graph's symbol in the graph that holds
 * it, a script's saved name at file level; empty for neither. */
static nmf_ast_name_t scope_symbol(const topology_t *topology, const scope_t *scope)
{
    if (scope->root) {
        const char *saved = scope->node->name;
        const nmf_text_t name = {saved, saved ? strlen(saved) : 0};
        return name.size && nmf_literal_valid_utf8(name) ? (nmf_ast_name_t){.text = name} : (nmf_ast_name_t){0};
    }
    const behavior_entry_t *entry = behavior_of(topology, scope->node->id);
    return entry && entry->scope == scope ? entry->symbol : (nmf_ast_name_t){0};
}

static bool one_script_named(const topology_t *topology, nmf_text_t name)
{
    size_t found = 0;
    for (size_t i = 0; i < topology->scope_count; ++i) {
        const scope_t *scope = &topology->scopes[i];
        if (scope->root && scope->node && nmf_text_equal(scope_symbol(topology, scope).text, name))
            ++found;
    }
    return found == 1;
}

/* Whether `scope`'s name read in `reader` names scope: the graph that holds
 * scope is reader or holds it and nothing between declares that name, or
 * scope is a script, no graph from reader up declares its name and no other
 * script has it. */
static bool names_scope(const topology_t *topology, const scope_t *reader, const scope_t *scope, nmf_text_t name)
{
#ifdef NMF_UNIT_FRONTEND
    return scope->root && one_script_named(topology, name);
#endif
    const scope_t *holder = scope->root ? NULL : enclosing(topology, scope);
    for (const scope_t *s = reader; s; s = enclosing(topology, s)) {
        if (s == holder)
            return true;
        if (nmf_set_find(&s->names, nmf_hash_text(name), &name))
            return false;
    }
    return !holder && one_script_named(topology, name);
}

/* A Local declared where reader cannot name it, by the shortest path that
 * names it there: a graph or script that holds its owner, then each graph
 * down to the owner, then the Local, as Balls_Init."Misc Sound". NULL when
 * no path does, or when the Local keeps its record's o_<file ID>. */
static nmo_status_t qualified(const topology_t *topology, const scope_t *reader, const record_entry_t *entry,
                              nmf_ast_expr_t **out)
{
    return path_to(topology, reader, entry->port_scope, entry->port_name, NULL, out);
}

/* `member` of `holder` by the shortest path that names it in reader, with
 * `port` after it when given. */
static nmo_status_t path_to(const topology_t *topology, const scope_t *reader, const scope_t *holder,
                            nmf_ast_name_t member, const nmf_ast_postfix_t *port, nmf_ast_expr_t **out)
{
    *out = NULL;
    if (!member.text.size || raw_symbol(member.text))
        return NMO_OK;
    size_t steps = port ? 2 : 1;
    for (const scope_t *from = holder; from; from = enclosing(topology, from), ++steps) {
        const nmf_ast_name_t head = scope_symbol(topology, from);
        if (!head.text.size)
            return NMO_OK;
        if (!names_scope(topology, reader, from, head.text))
            continue;
        nmf_ast_expr_t *e = nmf_arena_alloc(topology->arena, sizeof(*e));
        nmf_ast_postfix_t *chain = nmf_arena_alloc(topology->arena, steps * sizeof(*chain));
        if (!e || !chain)
            return NMO_ERR_NOMEM;
        size_t at = steps;
        if (port)
            chain[--at] = *port;
        chain[--at] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_MEMBER, .as.member = member};
        for (const scope_t *s = holder; s != from; s = enclosing(topology, s))
            chain[--at] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_MEMBER, .as.member = scope_symbol(topology, s)};
        const nmf_text_t text = nmf_arena_text(topology->arena, head.text.data, head.text.size);
        if (!text.data)
            return NMO_ERR_NOMEM;
        *e = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH};
#ifdef NMF_UNIT_FRONTEND
        e->saved_anchor = holder != reader;
#endif
        e->as.path.name.text = text;
        e->as.path.postfix = chain;
        e->as.path.count = steps;
        *out = e;
        return NMO_OK;
    }
    return NMO_OK;
}

/* Operation assertions stay in the flat body. A Local they read or write is
 * declared there when that body's graph owns it, and their links read it by
 * name. One a nested graph owns is declared there only when that graph's
 * links read it too, and the flat body reaches it by file ID; any other keeps
 * its raw record, which they address as o_<file ID>. */
static void protect_operation_endpoints(const topology_t *topology)
{
    if (!topology->instances)
        return;
    for (size_t i = 0; i < topology->instances->operation_count; ++i) {
        const nmf_operation_instance_t *op = &topology->instances->operations[i];
        for (size_t j = 0; j < op->input_count; ++j) {
            record_entry_t *entry = record_of(topology, op->sources[j]);
            if (entry)
                entry->operation_endpoint = true;
        }
        for (size_t j = 0; j < op->destination_count; ++j) {
            record_entry_t *entry = record_of(topology, op->destinations[j]);
            if (entry)
                entry->operation_endpoint = true;
        }
    }
}

static nmf_ast_expr_t *value_expr(nmf_arena_t *arena, nmf_ast_value_t value)
{
    nmf_ast_value_t *literal = nmf_arena_alloc(arena, sizeof(*literal));
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (!literal || !expr)
        return NULL;
    *literal = value;
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = literal};
    return expr;
}

/* object("Name") for a name no other object in the file has, otherwise
 * object(file_id: N). */
static nmf_ast_expr_t *object_selector(topology_t *topology, const nmo_object_t *target)
{
    const char *name = target->name;
    bool unique = name && *name && nmf_literal_valid_utf8((nmf_text_t){name, strlen(name)});
    for (size_t i = 0; unique && i < nmo_object_repository_get_count(topology->repo); ++i) {
        const nmo_object_t *other = nmo_object_repository_get_by_index(topology->repo, i);
        unique = other == target || !other->name || strcmp(other->name, name);
    }
    nmf_ast_expr_t *expr = nmf_arena_alloc(topology->arena, sizeof(*expr));
    nmf_ast_postfix_t *call = nmf_arena_alloc(topology->arena, sizeof(*call));
    nmf_ast_argument_t *arg = nmf_arena_alloc(topology->arena, sizeof(*arg));
    if (!expr || !call || !arg)
        return NULL;
    if (unique) {
        nmf_text_t text = nmf_arena_text(topology->arena, name, strlen(name));
        arg->value = text.data ? value_expr(topology->arena, (nmf_ast_value_t){.kind = NMF_VALUE_STRING,
                                                                               .as.text = text})
                               : NULL;
    } else {
        nmf_ast_expr_t *key = nmf_arena_alloc(topology->arena, sizeof(*key));
        if (!key)
            return NULL;
        *key = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path = {.name = word("file_id")}};
        arg->key = key;
        arg->value = value_expr(topology->arena, (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED,
                                                                   .as.unsigned_integer = target->file_id});
    }
    if (!arg->value)
        return NULL;
    *call = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {arg, 1}};
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path = {.name = word("object"), .postfix = call, .count = 1}};
    return expr;
}

/* The value of a Local of an object type: none, or the object it holds when
 * that object is saved in the file. NULL with NMO_OK when the Local holds
 * anything else. */
static nmo_status_t object_value(topology_t *topology, const nmo_parameter_state_t *value, nmf_ast_expr_t **out)
{
    *out = NULL;
    const nmo_type_descriptor_t *type = topology->types
                                            ? nmo_type_registry_find_by_guid(topology->types, value->type_guid)
                                            : NULL;
    if (!type || !type->object_class_id || !value->has_state || value->buffer_data.count || value->subchunk ||
        !nmo_guid_is_null(value->manager_guid) || value->manager_value)
        return NMO_OK;
    const nmo_ref_t ref = value->object_ref;
    if (ref.state == NMO_REF_NONE && (!ref.id || ref.id == NMO_OBJECT_ID_INVALID) &&
        (!ref.raw_id || ref.raw_id == NMO_OBJECT_ID_INVALID)) {
        *out = value_expr(topology->arena, (nmf_ast_value_t){.kind = NMF_VALUE_NONE});
        return *out ? NMO_OK : NMO_ERR_NOMEM;
    }
    const nmo_object_t *target = nmo_object_repository_find_by_id(topology->repo, nmo_ref_runtime_id(&ref));
    if (!target || !target->file_id)
        return NMO_OK;
    *out = object_selector(topology, target);
    return *out ? NMO_OK : NMO_ERR_NOMEM;
}

/* name(values...). */
static nmf_ast_expr_t *call_of(nmf_arena_t *arena, nmf_ast_name_t name, nmf_ast_expr_t *const *values,
                               size_t count)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    nmf_ast_postfix_t *call = nmf_arena_alloc(arena, sizeof(*call));
    nmf_ast_argument_t *args = nmf_arena_alloc(arena, count * sizeof(*args));
    if (!expr || !call || !args || !name.text.data)
        return NULL;
    for (size_t i = 0; i < count; ++i) {
        if (!values[i])
            return NULL;
        args[i] = (nmf_ast_argument_t){.value = values[i]};
    }
    *call = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {args, count}};
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path = {.name = name, .postfix = call, .count = 1}};
    return expr;
}

static nmf_ast_expr_t *string_expr(nmf_arena_t *arena, const char *text, size_t length)
{
    nmf_text_t copy = nmf_arena_text(arena, text, length);
    return copy.data ? value_expr(arena, (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = copy}) : NULL;
}

static nmf_ast_expr_t *integer_expr(nmf_arena_t *arena, int32_t n)
{
    return value_expr(arena, n < 0 ? (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = n}
                                   : (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED,
                                                       .as.unsigned_integer = (uint64_t)n});
}

/* The name a message or attribute of the file has when no other one has
 * it; NULL otherwise. */
static const char *manager_name(topology_t *topology, bool message, uint32_t index)
{
    if (!topology->managers_read) {
        topology->managers_read = true;
        topology->manager_arena = nmo_arena_create(NULL, 0);
        if (topology->manager_arena &&
            nmo_document_message_names(topology->document, topology->manager_arena, &topology->messages,
                                       &topology->message_count) != NMO_OK)
            topology->messages = NULL, topology->message_count = 0;
        if (topology->manager_arena &&
            nmo_document_attribute_types(topology->document, topology->manager_arena, &topology->attributes) !=
                NMO_OK)
            topology->attributes = (nmo_attributemanager_state_t){0};
    }
    const uint32_t count = message ? topology->message_count : topology->attributes.attribute_count;
    if (index >= count)
        return NULL;
#define NAME_AT(i) (message ? topology->messages[i] : topology->attributes.attributes[i].name)
    const char *name = NAME_AT(index);
    if (!name || !*name || !nmf_literal_valid_utf8((nmf_text_t){name, strlen(name)}))
        return NULL;
    for (uint32_t i = 0; i < count; ++i)
        if (i != index && NAME_AT(i) && !strcmp(NAME_AT(i), name))
            return NULL;
#undef NAME_AT
    return name;
}

/* Bytes as source writes them, bytes"0a1b...". */
static nmf_ast_expr_t *bytes_expr(nmf_arena_t *arena, const uint8_t *bytes, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    char *hex = nmf_arena_alloc(arena, 2 * size + 1);
    if (!hex)
        return NULL;
    for (size_t i = 0; i < size; ++i) {
        hex[2 * i] = digits[bytes[i] >> 4];
        hex[2 * i + 1] = digits[bytes[i] & 15];
    }
    hex[2 * size] = 0;
    return value_expr(arena, (nmf_ast_value_t){.kind = NMF_VALUE_BYTES, .as.text = {hex, 2 * size}});
}

/* A value kept as a chunk of its own (dependency options, a 2D curve ...),
 * as subchunk(bytes"...") of the chunk's saved bytes. */
static nmo_status_t subchunk_value(topology_t *topology, const nmo_parameter_state_t *value, nmf_ast_expr_t **out)
{
    nmo_arena_t *scratch = nmo_arena_create(NULL, 4096);
    if (!scratch)
        return NMO_ERR_NOMEM;
    void *bytes = NULL;
    size_t size = 0;
    nmo_status_t status = nmo_chunk_serialize_version1(value->subchunk, &bytes, &size, scratch);
    if (status == NMO_OK) {
        nmf_ast_expr_t *arg = bytes_expr(topology->arena, bytes, size);
        *out = arg ? call_of(topology->arena, word("subchunk"), &arg, 1) : NULL;
        status = *out ? NMO_OK : NMO_ERR_NOMEM;
    }
    nmo_arena_destroy(scratch);
    return status;
}

/* The value of a Local of a type without a word of its own, as source
 * writes it: message("Name") or attribute("Name") (by number when the name
 * is not the file's only one), another manager's entry by its number,
 * key("Name"), an enum's member names, Type(x, y, ...) for numbers that are
 * all finite, subchunk(bytes"...") for a value kept as a chunk, the word of
 * the type a Registered Parameter holds and the stored bytes for any other
 * value of a fixed size. NULL with NMO_OK for any other value. */
static nmo_status_t other_value(topology_t *topology, const nmo_parameter_state_t *value, const char *type_name,
                                nmf_ast_expr_t **out)
{
    *out = NULL;
    nmf_arena_t *arena = topology->arena;
    const nmf_guid_t type = {value->type_guid.d1, value->type_guid.d2};
    if (!value->has_state || value->object_ref.state != NMO_REF_NONE)
        return NMO_OK;
    if (value->subchunk)
        return value->mode == CKPARAM_MODE_SUBCHUNK && !value->buffer_data.count &&
                       nmo_guid_is_null(value->manager_guid) && !value->manager_value
                   ? subchunk_value(topology, value, out)
                   : NMO_OK;
    if (value->mode == CKPARAM_MODE_MANAGER) {
        const bool message = nmf_guid_equal(type, NMF_GUID_MESSAGE);
        if (value->buffer_data.count || value->manager_value > INT32_MAX)
            return NMO_OK;
        if (!message && !nmf_guid_equal(type, NMF_GUID_ATTRIBUTE)) {
            *out = integer_expr(arena, (int32_t)value->manager_value);
            return *out ? NMO_OK : NMO_ERR_NOMEM;
        }
        const char *name = manager_name(topology, message, value->manager_value);
        nmf_ast_expr_t *arg = name ? string_expr(arena, name, strlen(name))
                                   : integer_expr(arena, (int32_t)value->manager_value);
        *out = call_of(arena, word(message ? "message" : "attribute"), &arg, 1);
        return *out ? NMO_OK : NMO_ERR_NOMEM;
    }
    const uint8_t *bytes = value->buffer_data.data;
    const size_t size = value->buffer_data.count;
    /* A Registered Parameter holds a type: its word when it has one, else
     * the type's stored GUID. */
    if (nmf_guid_equal(type, NMF_GUID_REGISTERED_PARAMETER) && value->mode == CKPARAM_MODE_BUFFER && bytes &&
        size == 8 && nmo_guid_is_null(value->manager_guid)) {
        uint32_t d[2];
        for (size_t i = 0; i < 2; ++i)
            d[i] = (uint32_t)bytes[4 * i] | (uint32_t)bytes[4 * i + 1] << 8 | (uint32_t)bytes[4 * i + 2] << 16 |
                   (uint32_t)bytes[4 * i + 3] << 24;
        const nmf_word_t *held = nmf_word_of_guid((nmf_guid_t){d[0], d[1]});
        if (held && (*out = nmf_arena_alloc(arena, sizeof(**out))))
            **out = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path = {.name = word(held->word)}};
        else if (!held)
            *out = bytes_expr(arena, bytes, size);
        return *out ? NMO_OK : NMO_ERR_NOMEM;
    }
    const nmo_type_descriptor_t *described =
        topology->types ? nmo_type_registry_find_by_guid(topology->types, value->type_guid) : NULL;
    if (value->mode != CKPARAM_MODE_BUFFER || !bytes || !size || !described || !described->engine.known ||
        described->object_class_id || (described->engine.parameter_flags & CKPARAMETERTYPE_VARIABLESIZE) ||
        described->engine.default_size != size || !nmo_guid_is_null(value->manager_guid))
        return NMO_OK;
    int32_t number = 0;
    if (size == 4)
        number = (int32_t)((uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
                           (uint32_t)bytes[3] << 24);
    const nmo_type_descriptor_t *named = nmf_named_values(topology->types, value->type_guid);
    const size_t components = nmf_original_components(type);
    if (size == 4 && nmf_guid_equal(type, NMF_GUID_KEYBOARD_KEY)) {
        const char *name = number > 0 ? nmo_behavior_keyboard_key_name((uint32_t)number) : NULL;
        if (name && nmo_behavior_keyboard_key_from_name(name) == (uint32_t)number) {
            nmf_ast_expr_t *arg = string_expr(arena, name, strlen(name));
            *out = call_of(arena, word("key"), &arg, 1);
        } else
            *out = integer_expr(arena, number);
    } else if (size == 4 && nmf_guid_equal(type, NMF_GUID_ANGLE)) {
        float radians;
        memcpy(&radians, bytes, sizeof(radians));
        if (isfinite(radians))
            *out = value_expr(arena, (nmf_ast_value_t){.kind = NMF_VALUE_ANGLE, .as.real = nmf_angle_degrees(radians)});
    } else if (named) {
        nmf_buffer_t text = {0};
        *out = nmf_member_text_write(&text, number, nmf_named_values_flags(named), nmf_named_value_member,
                                     (void *)named)
                   ? string_expr(arena, text.data, text.size)
                   : text.failed ? NULL
                                 : integer_expr(arena, number);
        free(text.data);
    } else if (components && size == 4 * components) {
        nmf_ast_expr_t **parts = nmf_arena_alloc(arena, components * sizeof(*parts));
        bool finite = parts != NULL;
        for (size_t i = 0; finite && i < components; ++i) {
            float f;
            memcpy(&f, bytes + 4 * i, sizeof(f));
            finite = isfinite(f);
            parts[i] = value_expr(arena, nmf_guid_equal(type, NMF_GUID_EULER_ANGLES)
                ? (nmf_ast_value_t){.kind = NMF_VALUE_ANGLE, .as.real = finite ? nmf_angle_degrees(f) : 0}
                : (nmf_ast_value_t){.kind = NMF_VALUE_REAL, .as.real = f, .single = true});
        }
        if (finite && type_name)
            *out = call_of(arena, copy_name(arena, type_name), parts, components);
        /* A name that is no word is called as the parser reads "Name"(...):
         * a string before the call. */
        if (*out && !nmf_literal_word((nmf_text_t){type_name, strlen(type_name)})) {
            (*out)->as.path.base = string_expr(arena, type_name, strlen(type_name));
            (*out)->as.path.name = (nmf_ast_name_t){.text = {"", 0}};
            if (!(*out)->as.path.base)
                *out = NULL;
        }
    }
    if (!*out && !arena->failed)
        *out = bytes_expr(arena, bytes, size);
    return *out ? NMO_OK : NMO_ERR_NOMEM;
}

static nmo_status_t graph_locals(topology_t *topology, scope_t *scope)
{
    const nmo_script_node_t *graph = scope->node;
    const nmo_script_param_t *params = nmo_script_model_params(topology->model, NULL);
    for (size_t i = 0; i < graph->param_count; ++i) {
        const nmo_script_param_t *param = &params[graph->first_param + i];
        if (param->role != NMO_SCRIPT_PARAM_LOCAL)
            continue;
        const nmo_object_t *object = object_of(topology, param->id);
        if (!object || object->class_id != NMO_CID_PARAMETERLOCAL || !object->state)
            continue;
        record_entry_t *entry = record_of(topology, object->file_id);
        const nmo_parameterlocal_state_t *local = object->state;
        const bool by_operation = entry && entry->operation_endpoint && scope == topology->raw_scope;
        if (!entry || !(entry->linked_local || by_operation) || entry->moved ||
            local->is_myself || local->is_setting > 1 ||
            (local->owner.state != NMO_REF_NONE && nmo_ref_runtime_id(&local->owner) != graph->id) ||
            (object->name && !strncmp(object->name, "$flow.", sizeof("$flow.") - 1)))
            continue;
        const nmf_guid_t type = {local->base.type_guid.d1, local->base.type_guid.d2};
        nmf_ast_expr_t *value = NULL;
        const char *type_name = NULL;
        if (local->base.mode == CKPARAM_MODE_OBJECT) {
            NMO_RETURN_IF_ERROR(object_value(topology, &local->base, &value));
            type_name = value ? nmf_type_name(&topology->type_names, local->base.type_guid) : NULL;
            if (!type_name)
                continue;
        } else if (!nmf_guid_equal(type, NMF_GUID_INT) && !nmf_guid_equal(type, NMF_GUID_BOOL) &&
                   !nmf_guid_equal(type, NMF_GUID_STRING) && !nmf_guid_equal(type, NMF_GUID_FLOAT) &&
                   !nmf_guid_equal(type, NMF_GUID_TIME)) {
            type_name = nmf_type_name(&topology->type_names, local->base.type_guid);
            if (!type_name)
                continue;
            NMO_RETURN_IF_ERROR(other_value(topology, &local->base, type_name, &value));
            if (!value)
                continue;
        } else {
            nmf_data_slot_snapshot_t slot = {0};
            nmo_status_t status = nmf_libnmo_slot_buffer(topology->arena, &local->base, &slot);
            if (status == NMO_ERR_NOT_SUPPORTED)
                continue;
            NMO_RETURN_IF_ERROR(status);
            nmf_status_t decoded = nmf_decompile_slot_value(topology->arena, &slot, &value);
            /* A string saved in another encoding is written as its bytes. */
            if (decoded == NMF_UNSUPPORTED && nmf_guid_equal(type, NMF_GUID_STRING) &&
                memchr(slot.bytes, 0, slot.size) == (const uint8_t *)slot.bytes + slot.size - 1) {
                value = bytes_expr(topology->arena, slot.bytes, slot.size);
                decoded = value ? NMF_OK : NMF_OUT_OF_MEMORY;
            }
            if (decoded == NMF_UNSUPPORTED)
                continue;
            NMO_RETURN_IF_ERROR(nmf_core_status(NULL, decoded, NULL));
            if (value->kind == NMF_EXPR_VALUE &&
                (value->as.value->kind == NMF_VALUE_REAL || value->as.value->kind == NMF_VALUE_TIME))
                value->as.value->single = true;
            type_name = nmf_word_of_guid(type)->word;
        }

        nmf_ast_item_t *item = nmf_arena_alloc(topology->arena, sizeof(*item));
        if (!item)
            return NMO_ERR_NOMEM;
        const char *kind = local->is_setting ? "setting" : "local";
        nmf_ast_record_t record = {.object = word(kind), .file_id = object->file_id,
                                   .symbol = entry->record->symbol, .item = item};
        const nmf_text_t name = {object->name, object->name ? strlen(object->name) : 0};
        NMO_RETURN_IF_ERROR(use_saved_name(topology, scope, object, true, &record.symbol));
        NMO_RETURN_IF_ERROR(assert_saved_name(topology->arena, name, &record));
        item->kind = NMF_ITEM_PORT;
        item->as.port.lane = local->is_setting ? NMF_PORT_SETTING : NMF_PORT_LOCAL;
        item->as.port.name = record.symbol;
        item->as.port.type.name = copy_name(topology->arena, type_name);
        if (!item->as.port.type.name.text.data)
            return NMO_ERR_NOMEM;
        item->as.port.value = value;
        NMO_RETURN_IF_ERROR(append(topology, scope, record));
        entry->moved = true;
        entry->port_scope = scope;
        entry->port_name = record.symbol;
        entry->declared_local = true;
    }
    return NMO_OK;
}

/* Mark the Locals this graph's data links read or write, whether they
 * belong to this graph or to one that holds it. Every graph is marked
 * before any declares its Locals. */
static void mark_data(const topology_t *topology, const scope_t *scope)
{
    const nmo_script_data_edge_t *edges = nmo_script_model_data_edges(topology->model, NULL);
    const size_t count = scope->node->data_edge_count;
    const size_t first = scope->node->first_data_edge;
    for (size_t i = 0; i < count; ++i) {
        const nmo_script_data_edge_t *edge = &edges[first + i];
        const nmo_object_t *source, *target;
        if (!native_data_edge(topology, scope, edge, &source, &target))
            continue;
        mark_linked_local(topology, source);
        mark_linked_local(topology, target);
    }
}

static nmo_status_t graph_data(topology_t *topology, scope_t *scope)
{
    const nmo_script_data_edge_t *edges = nmo_script_model_data_edges(topology->model, NULL);
    const size_t count = scope->node->data_edge_count;
    const size_t first = scope->node->first_data_edge;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *source, *target;
        if (!native_data_edge(topology, scope, &edges[first + i], &source, &target))
            continue;
        nmf_ast_item_t *item = nmf_arena_alloc(topology->arena, sizeof(*item));
        if (!item)
            return NMO_ERR_NOMEM;
        item->kind = NMF_ITEM_CONNECT;
        item->as.connect.from = data_selector(topology, scope, source);
        item->as.connect.to = data_selector(topology, scope, target);
        if (!item->as.connect.from || !item->as.connect.to)
            return NMO_ERR_NOMEM;
        NMO_RETURN_IF_ERROR(append(topology, scope, (nmf_ast_record_t){.object = word("link"), .item = item}));
    }
    return NMO_OK;
}

/* A flat-body link's end that names the raw record of a Local or port now
 * declared elsewhere: by its name where this body reaches it, by a path to a
 * Local, by file ID otherwise; e itself for a record that stays. */
static nmf_ast_expr_t *declared_end(const topology_t *topology, const scope_t *scope, nmf_ast_expr_t *e)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count)
        return e;
    const nmf_text_t name = e->as.path.name.text;
    if (!raw_symbol(name) || name.size < 3 || name.size > 12)
        return e;
    uint64_t file_id = 0;
    for (size_t i = 2; i < name.size; ++i) {
        if (name.data[i] < '0' || name.data[i] > '9' || (i == 2 && name.data[i] == '0'))
            return e;
        file_id = file_id * 10 + (uint64_t)(name.data[i] - '0');
    }
    if (file_id > UINT32_MAX)
        return e;
    const record_entry_t *entry = record_of(topology, (uint32_t)file_id);
    if (!entry || !entry->moved || !entry->port_scope)
        return e;
    if (reaches(topology, scope, entry->port_scope, entry->port_name.text))
        return nmf_decompile_selector(topology->arena, entry->port_name, NULL, 0);
    nmf_ast_expr_t *path = NULL;
    if (qualified(topology, scope, entry, &path) != NMO_OK)
        return NULL;
    return path ? path : nmf_ast_new_file_selector(topology->arena, (uint32_t)file_id);
}

static nmo_status_t keep_flat_record(topology_t *topology, scope_t *scope, const nmf_ast_record_t *record)
{
    nmf_ast_record_t kept = *record;
    const nmf_ast_item_t *item = record->item;
    if (item && item->kind == NMF_ITEM_CONNECT) {
        nmf_ast_expr_t *from = declared_end(topology, scope, item->as.connect.from);
        nmf_ast_expr_t *to = declared_end(topology, scope, item->as.connect.to);
        if (!from || !to)
            return NMO_ERR_NOMEM;
        if (from != item->as.connect.from || to != item->as.connect.to) {
            nmf_ast_item_t *named = nmf_arena_alloc(topology->arena, sizeof(*named));
            if (!named)
                return NMO_ERR_NOMEM;
            *named = *item;
            named->as.connect.from = from;
            named->as.connect.to = to;
            kept.item = named;
        }
    }
    return append(topology, scope, kept);
}

/* Leave an original spelling available even when its declaration is visited
 * after a duplicate with the same would-be alias. */
static nmo_status_t reserve_saved_names(const topology_t *topology, scope_t *scope)
{
    scope->saved_names = (nmf_set_t){.arena = scope->names.arena, .same = nmf_set_same_text};
    const nmo_script_node_t *node = scope->node;
    const nmo_object_id_t *children = nmo_script_model_children(topology->model, NULL);
    for (size_t i = 0; i < node->child_count; ++i) {
        const nmo_object_t *child = object_of(topology, children[node->first_child + i]);
        if (child && child->name)
            NMO_RETURN_IF_ERROR(reserve_name(&scope->saved_names, word(child->name).text));
    }
    const nmo_script_param_t *params = nmo_script_model_params(topology->model, NULL);
    for (size_t i = 0; i < node->param_count; ++i) {
        const nmo_script_param_t *param = &params[node->first_param + i];
        if (param->role == NMO_SCRIPT_PARAM_LOCAL && param->name)
            NMO_RETURN_IF_ERROR(reserve_name(&scope->saved_names, word(param->name).text));
    }
    return NMO_OK;
}

static nmo_status_t arrange(topology_t *topology, nmf_ast_root_t *const roots[], size_t count,
                              size_t carrier)
{
    const nmf_ast_root_t *raw = roots[carrier];
    const size_t first = boundary_count(raw) + 1;
    for (size_t i = first; i < raw->as.script.record_count; ++i) {
        const nmf_ast_record_t *record = &raw->as.script.records[i];
        if (named(record, "behavior") || named(record, "io") || named(record, "link") ||
            (topology->native && named(record, "parameter")))
            NMO_RETURN_IF_ERROR(index_record(topology, raw_id(record), record, NULL));
    }
    if (topology->native)
        protect_operation_endpoints(topology);
    size_t node_count = 0;
    const nmo_script_node_t *nodes = nmo_script_model_nodes(topology->model, &node_count);
    nmf_arena_t *scratch = topology->records.arena;
    if (node_count > SIZE_MAX / sizeof(scope_t) || node_count > SIZE_MAX / sizeof(behavior_entry_t))
        return NMO_ERR_NOMEM;
    scope_t *scopes = nmf_arena_alloc(scratch, node_count * sizeof(*scopes));
    behavior_entry_t *entries = nmf_arena_alloc(scratch, node_count * sizeof(*entries));
    if (!scopes || !entries)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        nmf_ast_root_t *root = roots[i];
        const size_t body = boundary_count(root);
        if (body == root->as.script.record_count)
            continue;
        const uint32_t file_id = raw_id(&root->as.script.records[body]);
        const nmo_object_t *object = nmo_object_repository_find_by_file_id(topology->repo, file_id);
        const nmo_script_node_t *node = object ? nmo_script_model_find_node(topology->model, object->id) : NULL;
        if (node && !node->parent_id)
            scopes[node - nodes].root = root;
    }
    scope_t *raw_scope = NULL;
    bool structured = false;
    /* Model nodes are listed parent first, then in saved child order. */
    for (size_t i = 0; i < node_count; ++i) {
        const nmo_script_node_t *node = &nodes[i];
        const nmo_object_t *object = object_of(topology, node->id);
        if (!object || !object->file_id)
            continue;
        behavior_entry_t *entry = &entries[i];
        scope_t *scope = &scopes[i];
        scope->node = node;
        scope->names = (nmf_set_t){.arena = scratch, .same = nmf_set_same_text};
        entry->id = node->id;
        const behavior_entry_t *parent = behavior_of(topology, node->parent_id);
        if (scope->root) {
            NMO_RETURN_IF_ERROR(index_root(topology, scope));
            entry->scope = scope;
            if (scope->root == raw) {
                raw_scope = scope;
                for (size_t j = first; j < raw->as.script.record_count; ++j)
                    if (!raw->as.script.records[j].data)
                        NMO_RETURN_IF_ERROR(reserve_name(&scope->names, raw->as.script.records[j].symbol.text));
            }
        } else if (parent && parent->scope) {
            record_entry_t *original = record_of(topology, object->file_id);
            if (!original || original->moved || !named(original->record, "behavior"))
                continue;
            NMO_RETURN_IF_ERROR(child_behavior(topology, entry, parent->scope, scope, original));
            structured |= scope->graph || entry->native;
        } else
            continue;
        if (!nmf_set_add(&topology->behaviors, nmf_hash_u32(entry->id), entry))
            return NMO_ERR_NOMEM;
        if (entry->scope) {
            if (topology->native)
                NMO_RETURN_IF_ERROR(reserve_saved_names(topology, scope));
            NMO_RETURN_IF_ERROR(graph_ports(topology, scope));
        }
    }
    if (!structured || !raw_scope)
        return NMO_OK;
    topology->raw_scope = raw_scope;
    topology->scopes = scopes;
    topology->scope_count = node_count;
    /* Every graph declares its Locals before any link names one, so that a
     * link can name a Local of a graph visited after its own. */
    if (topology->native)
        for (size_t i = 0; i < node_count; ++i)
            if (entries[i].scope)
                mark_data(topology, &scopes[i]);
    for (size_t i = 0; i < node_count; ++i)
        if (entries[i].scope) {
            NMO_RETURN_IF_ERROR(graph_links(topology, &scopes[i]));
            if (topology->native)
                NMO_RETURN_IF_ERROR(graph_locals(topology, &scopes[i]));
        }
    if (topology->native)
        for (size_t i = 0; i < node_count; ++i)
            if (entries[i].scope)
                NMO_RETURN_IF_ERROR(graph_data(topology, &scopes[i]));
    for (size_t i = first; i < raw->as.script.record_count; ++i) {
        const nmf_ast_record_t *record = &raw->as.script.records[i];
        const record_entry_t *entry = record_of(topology, raw_id(record));
        if (!entry || !entry->moved)
            NMO_RETURN_IF_ERROR(keep_flat_record(topology, raw_scope, record));
    }
    for (size_t i = 0; i < node_count; ++i) {
        scope_t *scope = &scopes[i];
        if (scope->root) {
            const char *saved = scope->node->name;
            nmf_text_t name = {saved, strlen(saved)};
            if (name.size && nmf_literal_valid_utf8(name)) {
                scope->root->name.text = nmf_arena_text(topology->arena, name.data, name.size);
                if (!scope->root->name.text.data)
                    return NMO_ERR_NOMEM;
            }
            scope->root->as.script.records = scope->body.items;
            scope->root->as.script.record_count = scope->body.count;
        } else if (scope->graph) {
            scope->graph->as.graph.records = scope->body.items;
            scope->graph->as.graph.record_count = scope->body.count;
        }
    }
    return NMO_OK;
}

nmo_status_t nmf_libnmo_raw_topology(const nmo_script_model_t *model, nmo_document_t *document,
                                     const nmf_instances_t *instances, bool native,
                                     nmf_ast_root_t *const roots[], size_t count, size_t carrier,
                                     nmf_arena_t *arena)
{
    nmf_arena_t scratch = {0};
    topology_t topology = {.repo = nmo_document_get_repository(document), .model = model, .instances = instances,
                           .native = native,
                           .types = nmo_context_get_type_registry(nmo_document_get_context(document)), .arena = arena,
                           .records = {.arena = &scratch, .same = same_record_id},
                           .behaviors = {.arena = &scratch, .same = same_behavior_id},
                           .document = document};
    nmf_type_names_open(&topology.type_names, instances ? instances->libraries : NULL, topology.types);
    const nmo_status_t status = arrange(&topology, roots, count, carrier);
    nmf_type_names_close(&topology.type_names);
    if (topology.manager_arena)
        nmo_arena_destroy(topology.manager_arena);
    nmf_arena_release(&scratch);
    return status;
}
