#include "pulse.h"
#include "../language/literal.h"
#include "../model/parameter_types.h"
#include "../model/set.h"

#include <math.h>
#include <stdio.h>

typedef struct endpoint {
    uint32_t identity;
    nmf_ast_name_t name;
    size_t ordinal;
    bool child, source;
} endpoint_t;

typedef struct name_scope {
    nmf_set_t occupied, repeated;
} name_scope_t;

typedef struct data_endpoint {
    uint32_t id;
    const nmf_data_slot_snapshot_t *slot;
    const nmf_pulse_node_snapshot_t *child;
    nmf_ast_name_t name;
    nmf_port_kind_t lane;
    size_t ordinal;
    bool qualified;
} data_endpoint_t;

typedef struct data_write {
    uint32_t target, source;
    unsigned visit;
} data_write_t;

typedef struct data_links {
    nmf_set_t writes;
    size_t expected, emitted;
} data_links_t;

static nmf_ast_name_t word(const char *text)
{
    return (nmf_ast_name_t){.text = {text, strlen(text)}};
}

static bool copy_name(nmf_arena_t *arena, const char *text, nmf_ast_name_t *out)
{
    if (!text || !*text)
        return false;
    const nmf_text_t name = word(text).text;
    if (!nmf_literal_valid_utf8(name))
        return false;
    out->text = nmf_arena_text(arena, name.data, name.size);
    return out->text.data != NULL;
}

/* Reserve the original names before generating any symbol. A generated ID
 * should never take a spelling away from another saved declaration. */
static bool reserve_name(name_scope_t *scope, const char *raw)
{
    if (!raw || !*raw)
        return true;
    nmf_text_t *name = nmf_arena_alloc(scope->occupied.arena, sizeof(*name));
    if (!name)
        return false;
    *name = word(raw).text;
    const uint64_t hash = nmf_hash_text(*name);
    const void *first = nmf_set_add(&scope->occupied, hash, name);
    return first && (first == name || nmf_set_add(&scope->repeated, hash, first));
}

static bool reserve_names(name_scope_t *scope, const nmf_pulse_graph_snapshot_t *snapshot)
{
    const nmf_anchor_objects_t lanes[] = {snapshot->inputs, snapshot->outputs};
    for (size_t lane = 0; lane < sizeof(lanes) / sizeof(*lanes); ++lane)
        for (size_t i = 0; i < lanes[lane].count; ++i)
            if (!reserve_name(scope, lanes[lane].items[i].name))
                return false;
    for (size_t lane = NMF_PORT_IN; lane <= NMF_PORT_TARGET; ++lane)
        for (size_t i = 0; i < snapshot->data[lane].count; ++i)
            if (!reserve_name(scope, snapshot->data[lane].items[i].object.name))
                return false;
    for (size_t i = 0; i < snapshot->node_count; ++i) {
        const nmf_pulse_node_snapshot_t *node = &snapshot->nodes[i];
        if (!reserve_name(scope, node->object.name))
            return false;
        if (!node->retained_native)
            continue;
        const nmf_retained_graph_t *native = node->graph->retained;
        for (size_t j = 1; j < native->count; ++j)
            if (!reserve_name(scope, native->records[j].symbol.text.data))
                return false;
    }
    return true;
}

static bool unique_symbol(nmf_arena_t *arena, nmf_set_t *occupied, const char *prefix,
                          uint32_t file_id, nmf_ast_name_t *symbol)
{
    char name[48];
    snprintf(name, sizeof(name), "%s_%u", prefix, file_id);
    nmf_text_t key = word(name).text;
    for (size_t suffix = 1; occupied && nmf_set_find(occupied, nmf_hash_text(key), &key); ++suffix) {
        snprintf(name, sizeof(name), "%s_%u_%zu", prefix, file_id, suffix);
        key = word(name).text;
    }
    symbol->text = nmf_arena_text(arena, key.data, key.size);
    return symbol->text.data &&
           (!occupied || nmf_set_add(occupied, nmf_hash_text(key), &symbol->text) == &symbol->text);
}

static nmf_status_t saved_name(nmf_arena_t *arena, name_scope_t *scope, const char *prefix,
                               uint32_t file_id, const char *raw,
                               nmf_ast_name_t *symbol, nmf_ast_value_t **assertion)
{
    const nmf_text_t name = raw ? word(raw).text : (nmf_text_t){0};
    const bool utf8 = nmf_literal_valid_utf8(name);
    if (name.size && utf8 &&
        (!scope || !nmf_set_find(&scope->repeated, nmf_hash_text(name), &name))) {
        symbol->text = nmf_arena_text(arena, name.data, name.size);
        return symbol->text.data ? NMF_OK : NMF_OUT_OF_MEMORY;
    }
    if (!unique_symbol(arena, scope ? &scope->occupied : NULL, prefix, file_id, symbol))
        return NMF_OUT_OF_MEMORY;
    if (!assertion)
        return NMF_OK;
    nmf_ast_value_t *value = nmf_arena_alloc(arena, sizeof(*value));
    if (!value)
        return NMF_OUT_OF_MEMORY;
    if (!raw)
        value->kind = NMF_VALUE_NONE;
    else {
        value->kind = utf8 ? NMF_VALUE_STRING : NMF_VALUE_BYTES;
        value->as.text = utf8 ? nmf_arena_text(arena, name.data, name.size)
                              : nmf_literal_encode_bytes(arena, name.data, name.size);
        if (!value->as.text.data)
            return NMF_OUT_OF_MEMORY;
    }
    *assertion = value;
    return NMF_OK;
}

static bool same_endpoint(const void *a, const void *b)
{
    return ((const endpoint_t *)a)->identity == ((const endpoint_t *)b)->identity;
}

static bool same_edge(const void *a, const void *b)
{
    const nmf_anchor_edge_t *left = a, *right = b;
    return left->source == right->source && left->target == right->target;
}

static nmf_status_t add_port_lane(nmf_set_t *ports, nmf_anchor_objects_t lane,
                                  nmf_ast_name_t owner, bool source)
{
    for (size_t i = 0; i < lane.count; ++i) {
        const nmf_anchor_object_t *port = &lane.items[i];
        if (!port->identity || !port->file_id || !port->selectable)
            return NMF_UNSUPPORTED;
        endpoint_t *endpoint = nmf_arena_alloc(ports->arena, sizeof(*endpoint));
        if (!endpoint)
            return NMF_OUT_OF_MEMORY;
        *endpoint = (endpoint_t){port->identity, owner, i, true, source};
        const void *found = nmf_set_add(ports, nmf_hash_u32(port->identity), endpoint);
        if (found != endpoint)
            return found ? NMF_UNSUPPORTED : NMF_OUT_OF_MEMORY;
    }
    return NMF_OK;
}

static nmf_status_t graph_ports(nmf_arena_t *arena, name_scope_t *names, nmf_set_t *ports,
                                nmf_anchor_objects_t lane, bool input, bool anchored,
                                nmf_ast_record_t *records)
{
    for (size_t i = 0; i < lane.count; ++i) {
        const nmf_anchor_object_t *port = &lane.items[i];
        if (!port->identity || !port->file_id || !port->selectable)
            return NMF_UNSUPPORTED;
        nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
        endpoint_t *endpoint = nmf_arena_alloc(ports->arena, sizeof(*endpoint));
        if (!item || !endpoint)
            return NMF_OUT_OF_MEMORY;
        item->kind = NMF_ITEM_PORT;
        item->as.port.pulse = true;
        item->as.port.lane = input ? NMF_PORT_IN : NMF_PORT_OUT;
        const char *kind = input ? "in" : "out";
        nmf_ast_record_t *record = &records[i];
        nmf_status_t status = saved_name(arena, names, kind, port->file_id, port->name,
                                         &record->symbol, &record->raw_name);
        if (status != NMF_OK)
            return status;
        record->saved_active = port->saved_active;
        record->file_id = anchored || record->raw_name || record->saved_active ? port->file_id : 0;
        record->object = word(kind);
        record->item = item;
        item->as.port.name = record->symbol;
        *endpoint = (endpoint_t){.identity = port->identity, .name = item->as.port.name, .source = input};
        const void *found = nmf_set_add(ports, nmf_hash_u32(port->identity), endpoint);
        if (found != endpoint)
            return found ? NMF_UNSUPPORTED : NMF_OUT_OF_MEMORY;
    }
    return NMF_OK;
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

static nmf_status_t vector_value(nmf_arena_t *arena, const nmf_data_slot_snapshot_t *slot,
                                  nmf_ast_expr_t **out)
{
    float parts[3];
    if (slot->size != sizeof(parts))
        return NMF_UNSUPPORTED;
    memcpy(parts, slot->bytes, sizeof(parts));
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    nmf_ast_postfix_t *call = nmf_arena_alloc(arena, sizeof(*call));
    nmf_ast_argument_t *args = nmf_arena_alloc(arena, 3 * sizeof(*args));
    if (!expr || !call || !args)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < 3; ++i) {
        if (!isfinite(parts[i]))
            return NMF_UNSUPPORTED;
        args[i].value = value_expr(arena, (nmf_ast_value_t){.kind = NMF_VALUE_REAL, .as.real = parts[i]});
        if (!args[i].value)
            return NMF_OUT_OF_MEMORY;
    }
    *call = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {.items = args, .count = 3}};
    expr->kind = NMF_EXPR_PATH;
    expr->as.path.name = word("vec3");
    expr->as.path.postfix = call;
    expr->as.path.count = 1;
    *out = expr;
    return NMF_OK;
}

/* Decode the exact saved buffer, using only source literals that preserve it. */
nmf_status_t nmf_decompile_slot_value(nmf_arena_t *arena, const nmf_data_slot_snapshot_t *slot,
                                nmf_ast_expr_t **out)
{
    const nmf_guid_t type = slot->type;
    if (nmf_guid_equal(type, NMF_GUID_VECTOR))
        return vector_value(arena, slot, out);
    nmf_ast_value_t value = {0};
    if (nmf_guid_equal(type, NMF_GUID_STRING)) {
        if (!slot->size || slot->size > NMF_PLAIN_VALUE_LIMIT)
            return NMF_UNSUPPORTED;
        const char *bytes = slot->bytes;
        const size_t size = slot->size - 1;
        if (bytes[size] || memchr(bytes, 0, size) || !nmf_literal_valid_utf8((nmf_text_t){bytes, size}))
            return NMF_UNSUPPORTED;
        value.kind = NMF_VALUE_STRING;
        value.as.text = nmf_arena_text(arena, bytes, size);
        if (!value.as.text.data)
            return NMF_OUT_OF_MEMORY;
    } else {
        if (slot->size != 4)
            return NMF_UNSUPPORTED;
        if (nmf_guid_equal(type, NMF_GUID_INT)) {
            int32_t number;
            memcpy(&number, slot->bytes, sizeof(number));
            if (number < 0)
                value = (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = number};
            else
                value = (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = (uint32_t)number};
        } else if (nmf_guid_equal(type, NMF_GUID_BOOL)) {
            uint32_t number;
            memcpy(&number, slot->bytes, sizeof(number));
            if (number > 1)
                return NMF_UNSUPPORTED;
            value = (nmf_ast_value_t){.kind = NMF_VALUE_BOOL, .as.boolean = number != 0};
        } else {
            float number;
            memcpy(&number, slot->bytes, sizeof(number));
            if (!isfinite(number))
                return NMF_UNSUPPORTED;
            value = (nmf_ast_value_t){.kind = nmf_guid_equal(type, NMF_GUID_TIME) ? NMF_VALUE_TIME
                                                                               : NMF_VALUE_REAL,
                                      .as.real = number};
        }
    }
    *out = value_expr(arena, value);
    return *out ? NMF_OK : NMF_OUT_OF_MEMORY;
}

static nmf_status_t data_slot(nmf_arena_t *arena, name_scope_t *names, const nmf_data_slot_snapshot_t *slot,
                               nmf_port_kind_t lane, nmf_ast_record_t *record)
{
    static const char *const kinds[] = {"pin", "pout", "local", "setting", "target"};
    const nmf_word_t *type = nmf_word_of_guid(slot->type);
    const bool input = lane == NMF_PORT_IN || lane == NMF_PORT_TARGET;
    if (!slot->object.file_id || (!type && !slot->type_name) || (slot->setting && lane != NMF_PORT_LOCAL) ||
        (!slot->bytes && (slot->size || (!input && !slot->null_object))) ||
        (slot->null_object && (input || slot->bytes || !slot->type_name)))
        return NMF_UNSUPPORTED;
    if (slot->source_is_shared && (!input || !slot->source || slot->bytes))
        return NMF_UNSUPPORTED;
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return NMF_OUT_OF_MEMORY;
    const nmf_port_kind_t port = slot->setting ? NMF_PORT_SETTING : lane;
    const char *kind = kinds[port];
    nmf_status_t status = saved_name(arena, names, kind, slot->object.file_id, slot->object.name,
                                     &record->symbol, &record->raw_name);
    if (status != NMF_OK)
        return status;
    record->file_id = record->raw_name ? slot->object.file_id : 0;
    record->object = word(kind);
    record->item = item;
    record->saved_disabled = slot->disabled;
    item->kind = NMF_ITEM_PORT;
    item->as.port.lane = port;
    item->as.port.name = record->symbol;
    if (type)
        item->as.port.type.name = word(type->word);
    else {
        item->as.port.type.name.text = nmf_arena_text(arena, slot->type_name, strlen(slot->type_name));
        if (!item->as.port.type.name.text.data)
            return NMF_OUT_OF_MEMORY;
    }
    if (slot->null_object) {
        item->as.port.value = value_expr(arena, (nmf_ast_value_t){.kind = NMF_VALUE_NONE});
        return item->as.port.value ? NMF_OK : NMF_OUT_OF_MEMORY;
    }
    return slot->bytes ? nmf_decompile_slot_value(arena, slot, &item->as.port.value) : NMF_OK;
}

static nmf_status_t expose_slot(nmf_arena_t *arena, name_scope_t *names, const nmf_data_slot_snapshot_t *slot,
                                 nmf_port_kind_t lane, nmf_ast_name_t child, nmf_ast_record_t *record)
{
    const bool output = lane == NMF_PORT_OUT;
    const char *kind = output ? "pout" : "pin";
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = saved_name(arena, names, kind, slot->object.file_id, slot->object.name,
                                     &record->symbol, NULL);
    if (status != NMF_OK)
        return status;
    item->kind = NMF_ITEM_EXPOSE;
    item->as.expose.output = output;
    item->as.expose.name = record->symbol;
    item->as.expose.parameter = nmf_decompile_selector(arena, child, kind, slot->exposed_ordinal);
    if (!item->as.expose.parameter)
        return NMF_OUT_OF_MEMORY;
    record->object = word("expose");
    record->item = item;
    return NMF_OK;
}

static const nmf_data_slots_snapshot_t *data_lanes(const nmf_pulse_graph_snapshot_t *graph)
{
    return graph->retained ? graph->retained->data : graph->data;
}

/* The alias supplies its spelling and immediate child selector. Reads and
 * writes belong to the same saved parameter, possibly in a retained body. */
static const nmf_data_slot_snapshot_t *exposure_origin(const nmf_pulse_graph_snapshot_t *graph,
                                                       const nmf_data_slot_snapshot_t *slot,
                                                       nmf_port_kind_t lane)
{
    for (unsigned depth = 0; slot->exposed_child; ++depth) {
        if (depth >= NMF_GRAPH_DEPTH_MAX || slot->exposed_child > graph->node_count ||
            (lane != NMF_PORT_IN && lane != NMF_PORT_OUT))
            return NULL;
        graph = graph->nodes[slot->exposed_child - 1].graph;
        if (!graph)
            return NULL;
        const nmf_data_slots_snapshot_t slots = data_lanes(graph)[lane];
        if (slot->exposed_ordinal >= slots.count)
            return NULL;
        const nmf_data_slot_snapshot_t *child = &slots.items[slot->exposed_ordinal];
        if (!child->object.identity || child->object.identity != slot->object.identity ||
            child->object.file_id != slot->object.file_id)
            return NULL;
        slot = child;
    }
    return slot;
}

static nmf_status_t data_slots(nmf_arena_t *arena, name_scope_t *names,
                                const nmf_pulse_graph_snapshot_t *graph, const nmf_ast_record_t *children,
                                nmf_ast_record_t *record)
{
    const nmf_data_slots_snapshot_t locals = graph->data[NMF_PORT_LOCAL];
    size_t local = 0;
    for (nmf_port_kind_t lane = NMF_PORT_IN; lane <= NMF_PORT_TARGET; ++lane) {
        const nmf_data_slots_snapshot_t slots = graph->data[lane];
        for (size_t i = lane == NMF_PORT_LOCAL ? local : 0; i < slots.count; ++i) {
            const nmf_data_slot_snapshot_t *slot = &slots.items[i];
            if (slot->exposed_child) {
                const nmf_data_slot_snapshot_t *origin = exposure_origin(graph, slot, lane);
                if (!origin)
                    return NMF_UNSUPPORTED;
                nmf_status_t status = expose_slot(arena, names, slot, lane,
                                                  children[slot->exposed_child - 1].symbol, record);
                if (status != NMF_OK)
                    return status;
                record->saved_disabled = origin->disabled;
                ++record;
                continue;
            }
            /* A pin declaration with a default also occupies a local slot.
             * Emit the locals that preceded that holder before the pin. */
            while (lane == NMF_PORT_IN && slot->bytes && local < locals.count &&
                   locals.items[local].local_index < slot->local_index) {
                nmf_status_t status = data_slot(arena, names, &locals.items[local++], NMF_PORT_LOCAL, record++);
                if (status != NMF_OK)
                    return status;
            }
            nmf_status_t status = data_slot(arena, names, slot, lane, record++);
            if (status != NMF_OK)
                return status;
        }
    }
    return NMF_OK;
}

nmf_ast_expr_t *nmf_decompile_selector(nmf_arena_t *arena, nmf_ast_name_t label, const char *lane,
                                        size_t ordinal)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (!expr)
        return NULL;
    if (!lane && !nmf_literal_plain_name(label.text)) {
        nmf_ast_value_t *name = nmf_arena_alloc(arena, sizeof(*name));
        if (!name)
            return NULL;
        name->kind = NMF_VALUE_STRING;
        name->as.text = label.text;
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = name};
        return expr;
    }
    expr->kind = NMF_EXPR_PATH;
    expr->as.path.name = label;
    if (!lane)
        return expr;
    nmf_ast_postfix_t *step = nmf_arena_alloc(arena, sizeof(*step));
    nmf_ast_expr_t *index = nmf_arena_alloc(arena, sizeof(*index));
    nmf_ast_value_t *number = nmf_arena_alloc(arena, sizeof(*number));
    if (!step || !index || !number)
        return NULL;
    number->kind = NMF_VALUE_UNSIGNED;
    number->as.unsigned_integer = ordinal;
    *index = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = number};
    step->kind = NMF_POSTFIX_PORT;
    step->as.port.lane = word(lane);
    step->as.port.index = index;
    expr->as.path.postfix = step;
    expr->as.path.count = 1;
    return expr;
}

static const endpoint_t *find_endpoint(const nmf_set_t *ports, uint32_t identity)
{
    const endpoint_t key = {.identity = identity};
    return nmf_set_find(ports, nmf_hash_u32(identity), &key);
}

/* Every member of a repeated endpoint pair needs its own file ID. The
 * first edge of the pair must be marked even when its own delays are zero. */
nmf_status_t nmf_decompile_name_control_edges(nmf_arena_t *scratch, nmf_anchor_edges_t edges, bool *named)
{
    nmf_set_t pairs = {.arena = scratch, .same = same_edge};
    for (size_t i = 0; i < edges.count; ++i) {
        const nmf_anchor_edge_t *edge = &edges.items[i];
        if (!edge->identity || !edge->file_id) {
            named[i] = false;
            continue;
        }
        const uint64_t hash = nmf_hash_done(nmf_hash_bytes(nmf_hash_u32(edge->source),
                                                           &edge->target, sizeof(edge->target)));
        const nmf_anchor_edge_t *first = nmf_set_add(&pairs, hash, edge);
        if (!first)
            return NMF_OUT_OF_MEMORY;
        named[i] = first != edge || edge->initial_delay || edge->current_delay;
        if (first != edge)
            named[first - edges.items] = true;
    }
    return NMF_OK;
}

static nmf_ast_value_t delay_value(int16_t ticks)
{
    if (ticks < 0)
        return (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = ticks};
    return (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = (uint16_t)ticks};
}

nmf_ast_value_t *nmf_pulse_delays(nmf_arena_t *arena, int16_t current, int16_t initial)
{
    nmf_ast_value_t *values = nmf_arena_alloc(arena, 3 * sizeof(*values));
    nmf_ast_field_t *fields = nmf_arena_alloc(arena, 2 * sizeof(*fields));
    if (!values || !fields)
        return NULL;
    values[0] = (nmf_ast_value_t){.kind = NMF_VALUE_RECORD, .as.record = {fields, 2}};
    values[1] = delay_value(current);
    values[2] = delay_value(initial);
    fields[0] = (nmf_ast_field_t){word("current_delay").text, &values[1]};
    fields[1] = (nmf_ast_field_t){word("initial_delay").text, &values[2]};
    return values;
}

static nmf_status_t named_link(nmf_arena_t *arena, nmf_set_t *names,
                               const nmf_anchor_edge_t *edge, nmf_ast_record_t *record)
{
    if (!unique_symbol(arena, names, "edge", edge->file_id, &record->symbol))
        return NMF_OUT_OF_MEMORY;
    nmf_ast_value_t *values = nmf_pulse_delays(arena, edge->current_delay, edge->initial_delay);
    if (!values)
        return NMF_OUT_OF_MEMORY;
    record->item->as.connect.name = record->symbol;
    record->item->as.connect.file_id = edge->file_id;
    record->item->as.connect.delays = values;
    return NMF_OK;
}

bool nmf_detach_pulse(nmf_ast_item_t *out, const nmf_ast_item_t *in)
{
    if (in->kind != NMF_ITEM_CONNECT || !in->as.connect.pulse)
        return false;
    *out = *in;
    const nmf_ast_value_t *delays = in->as.connect.delays;
    if (delays) {
        const nmf_ast_value_t *period = nmf_ast_record_field(delays, "initial_delay");
        const nmf_ast_value_t *remaining = nmf_ast_record_field(delays, "current_delay");
        if (!period || period->kind != NMF_VALUE_UNSIGNED || period->as.unsigned_integer > INT16_MAX ||
            !remaining || !nmf_ast_value_equal(period, remaining))
            return false;
        out->as.connect.visits = (int16_t)period->as.unsigned_integer;
        out->as.connect.loops |= nmf_ast_record_field(delays, "loops") != NULL;
        out->as.connect.delays = NULL;
    }
    out->as.connect.file_id = 0;
    out->as.connect.written = out;
    return true;
}

nmf_status_t nmf_decompile_control_link(nmf_arena_t *arena, nmf_set_t *names,
                                       const nmf_anchor_edge_t *edge, bool named,
                                       nmf_control_endpoint_t source, nmf_control_endpoint_t target,
                                       nmf_ast_record_t *out)
{
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return NMF_OUT_OF_MEMORY;
    item->kind = NMF_ITEM_CONNECT;
    item->as.connect.pulse = true;
    item->as.connect.from = nmf_decompile_selector(arena, source.name, source.child ? "out" : NULL, source.ordinal);
    item->as.connect.to = nmf_decompile_selector(arena, target.name, target.child ? "in" : NULL, target.ordinal);
    if (!item->as.connect.from || !item->as.connect.to)
        return NMF_OUT_OF_MEMORY;
    *out = (nmf_ast_record_t){.object = word("link"), .item = item};
    return named ? named_link(arena, names, edge, out) : NMF_OK;
}

static nmf_status_t links(nmf_arena_t *arena, nmf_set_t *names, const nmf_set_t *ports,
                          nmf_anchor_edges_t edges, nmf_ast_record_t *records)
{
    bool *named = nmf_arena_alloc(ports->arena, edges.count * sizeof(*named));
    if (!named)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = nmf_decompile_name_control_edges(ports->arena, edges, named);
    if (status != NMF_OK)
        return status;
    for (size_t i = 0; i < edges.count; ++i) {
        const nmf_anchor_edge_t *edge = &edges.items[i];
        const endpoint_t *from = find_endpoint(ports, edge->source), *to = find_endpoint(ports, edge->target);
        if (!edge->identity || !edge->file_id || !from || !from->source || !to || to->source)
            return NMF_UNSUPPORTED;
        const nmf_control_endpoint_t source = {from->name, from->child, from->ordinal};
        const nmf_control_endpoint_t target = {to->name, to->child, to->ordinal};
        status = nmf_decompile_control_link(arena, names, edge, named[i], source, target, &records[i]);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

static size_t data_slot_count(const nmf_pulse_graph_snapshot_t *graph)
{
    const nmf_data_slots_snapshot_t *lanes = data_lanes(graph);
    return lanes[NMF_PORT_IN].count + lanes[NMF_PORT_OUT].count + lanes[NMF_PORT_LOCAL].count +
           lanes[NMF_PORT_TARGET].count;
}

static size_t data_reference_count(const nmf_pulse_graph_snapshot_t *graph, bool include_exposed)
{
    size_t count = 0;
    const nmf_data_slots_snapshot_t *lanes = data_lanes(graph);
    for (size_t lane = NMF_PORT_IN; lane <= NMF_PORT_TARGET; ++lane)
        for (size_t i = 0; i < lanes[lane].count; ++i) {
            const nmf_data_slot_snapshot_t *slot = &lanes[lane].items[i];
            if (slot->exposed_child)
                slot = include_exposed ? exposure_origin(graph, slot, (nmf_port_kind_t)lane) : NULL;
            if (slot)
                count += (slot->source != 0) + slot->destination_count;
        }
    return count;
}

static bool same_data_endpoint(const void *a, const void *b)
{
    return ((const data_endpoint_t *)a)->id == ((const data_endpoint_t *)b)->id;
}

static bool same_data_write(const void *a, const void *b)
{
    return ((const data_write_t *)a)->target == ((const data_write_t *)b)->target;
}

static data_write_t *find_data_write(const nmf_set_t *writes, uint32_t target)
{
    const data_write_t key = {.target = target};
    return (data_write_t *)nmf_set_find(writes, nmf_hash_u32(target), &key);
}

static const data_endpoint_t *find_data_endpoint(const nmf_set_t *names, uint32_t id)
{
    const data_endpoint_t key = {.id = id};
    return nmf_set_find(names, nmf_hash_u32(id), &key);
}

static nmf_status_t data_endpoint(nmf_set_t *seen, data_endpoint_t *out,
                                   const nmf_data_slot_snapshot_t *slot,
                                   const nmf_pulse_node_snapshot_t *child, nmf_ast_name_t name,
                                   nmf_port_kind_t lane, size_t ordinal, bool qualified)
{
    if (!slot->object.identity)
        return NMF_UNSUPPORTED;
    *out = (data_endpoint_t){.id = slot->object.identity, .slot = slot, .child = child, .name = name,
                             .lane = lane, .ordinal = ordinal, .qualified = qualified};
    const void *found = nmf_set_add(seen, nmf_hash_u32(out->id), out);
    return found == out ? NMF_OK : found ? NMF_UNSUPPORTED : NMF_OUT_OF_MEMORY;
}

/* When both slots belong to the same child, its own body expresses the link. */
static bool in_data_scope(const data_endpoint_t *from, const data_endpoint_t *to)
{
    return from && to && (!from->child || from->child != to->child);
}

static nmf_status_t write_data_link(nmf_arena_t *arena, data_links_t *links, const data_endpoint_t *from,
                                     const data_endpoint_t *to, nmf_ast_record_t *record)
{
    static const char *const lane[] = {
        [NMF_PORT_IN] = "pin", [NMF_PORT_OUT] = "pout", [NMF_PORT_LOCAL] = "local",
        [NMF_PORT_TARGET] = "target",
    };
    if (from->id == to->id ||
        (to->lane != NMF_PORT_TARGET && !nmf_guid_equal(from->slot->type, to->slot->type)))
        return NMF_UNSUPPORTED;
    data_write_t *write = nmf_arena_alloc(links->writes.arena, sizeof(*write));
    if (!write)
        return NMF_OUT_OF_MEMORY;
    *write = (data_write_t){.target = to->id, .source = from->id};
    const void *found = nmf_set_add(&links->writes, nmf_hash_u32(to->id), write);
    if (found != write)
        return found ? NMF_UNSUPPORTED : NMF_OUT_OF_MEMORY;
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return NMF_OUT_OF_MEMORY;
    item->kind = NMF_ITEM_CONNECT;
    item->as.connect.from = nmf_decompile_selector(arena, from->name, from->qualified ? lane[from->lane] : NULL,
                                                   from->ordinal);
    item->as.connect.to = nmf_decompile_selector(arena, to->name, to->qualified ? lane[to->lane] : NULL,
                                                 to->ordinal);
    if (!item->as.connect.from || !item->as.connect.to)
        return NMF_OUT_OF_MEMORY;
    /* A qualified input in a retained body has no readable pin declaration. */
    *record = (nmf_ast_record_t){.object = word("link"), .item = item,
                                .saved_disabled = to->slot->disabled && to->qualified &&
                                                  to->child->graph->retained};
    ++links->emitted;
    return NMF_OK;
}

static nmf_status_t data_connections(nmf_arena_t *arena, nmf_arena_t *scratch,
                                       const nmf_pulse_graph_snapshot_t *graph,
                                       const nmf_ast_record_t *slots, const nmf_ast_record_t *children,
                                       data_links_t *links, nmf_ast_record_t *out)
{
    const size_t own = data_slot_count(graph);
    size_t capacity = own;
    for (size_t i = 0; i < graph->node_count; ++i)
        if (graph->nodes[i].graph)
            capacity += data_slot_count(graph->nodes[i].graph);
    data_endpoint_t *ends = capacity <= SIZE_MAX / sizeof(*ends)
                                ? nmf_arena_alloc(scratch, capacity * sizeof(*ends)) : NULL;
    if (!ends)
        return NMF_OUT_OF_MEMORY;
    nmf_set_t seen = {.arena = scratch, .same = same_data_endpoint};
    size_t count = 0;
    size_t ordinal[NMF_PORT_TARGET + 1] = {0};
    for (size_t i = 0; i < own; ++i) {
        const nmf_ast_item_t *item = slots[i].item;
        const nmf_port_kind_t port = item->kind == NMF_ITEM_EXPOSE
            ? (item->as.expose.output ? NMF_PORT_OUT : NMF_PORT_IN) : item->as.port.lane;
        const nmf_port_kind_t lane = port == NMF_PORT_SETTING ? NMF_PORT_LOCAL : port;
        const size_t at = ordinal[lane]++;
        const nmf_data_slot_snapshot_t *slot = &graph->data[lane].items[at];
        const nmf_data_slot_snapshot_t *origin = exposure_origin(graph, slot, lane);
        if (!origin)
            return NMF_UNSUPPORTED;
        const nmf_pulse_node_snapshot_t *child = slot->exposed_child
            ? &graph->nodes[slot->exposed_child - 1] : NULL;
        nmf_status_t status = data_endpoint(&seen, &ends[count++], origin, child, slots[i].symbol, lane, at, false);
        if (status != NMF_OK)
            return status;
    }
    for (size_t i = 0; i < graph->node_count; ++i) {
        const nmf_pulse_node_snapshot_t *child = &graph->nodes[i];
        if (!child->graph)
            continue;
        const nmf_data_slots_snapshot_t *lanes = data_lanes(child->graph);
        size_t settings = 0;
        for (nmf_port_kind_t lane = NMF_PORT_IN; lane <= NMF_PORT_TARGET; ++lane)
            for (size_t j = 0; j < lanes[lane].count; ++j) {
                const nmf_data_slot_snapshot_t *slot = &lanes[lane].items[j];
                if (child->graph->retained && !slot->object.identity)
                    continue;
                /* A child's .local selector includes hidden pin holders but excludes settings. */
                if (slot->setting) {
                    ++settings;
                    continue;
                }
                /* An exposure is a second spelling for the same object. Keep
                 * the local alias but use the child for scope in both cases. */
                const data_endpoint_t *alias = find_data_endpoint(&seen, slot->object.identity);
                if (alias && !alias->qualified && alias->child == child)
                    continue;
                const size_t index = lane == NMF_PORT_LOCAL ? slot->local_index - settings : j;
                const nmf_data_slot_snapshot_t *origin = exposure_origin(child->graph, slot, lane);
                if (!origin)
                    return NMF_UNSUPPORTED;
                nmf_status_t status = data_endpoint(&seen, &ends[count++], origin,
                                                     child, children[i].symbol, lane, index, true);
                if (status != NMF_OK)
                    return status;
            }
    }

    for (size_t i = 0; i < count; ++i) {
        const data_endpoint_t *endpoint = &ends[i];
        const nmf_data_slot_snapshot_t *slot = endpoint->slot;
        if ((endpoint->lane == NMF_PORT_IN || endpoint->lane == NMF_PORT_TARGET) && slot->source) {
            const data_endpoint_t *source = find_data_endpoint(&seen, slot->source);
            if (in_data_scope(source, endpoint)) {
                if (source->lane == NMF_PORT_TARGET || (source->lane == NMF_PORT_IN) != slot->source_is_shared)
                    return NMF_UNSUPPORTED;
                nmf_status_t status = write_data_link(arena, links, source, endpoint, out++);
                if (status != NMF_OK)
                    return status;
            }
        }
        if (endpoint->lane != NMF_PORT_OUT)
            continue;
        for (size_t j = 0; j < slot->destination_count; ++j) {
            const data_endpoint_t *target = find_data_endpoint(&seen, slot->destinations[j]);
            if (!in_data_scope(endpoint, target))
                continue;
            if (target->lane == NMF_PORT_IN || target->lane == NMF_PORT_TARGET || target->slot->setting)
                return NMF_UNSUPPORTED;
            /* Nested declarations and the builder both visit children before
             * the parent's links. Every earlier target must already be written. */
            if (j) {
                const data_write_t *previous = find_data_write(&links->writes, slot->destinations[j - 1]);
                if (!previous || previous->source != endpoint->id)
                    return NMF_UNSUPPORTED;
            }
            nmf_status_t status = write_data_link(arena, links, endpoint, target, out++);
            if (status != NMF_OK)
                return status;
        }
    }
    return NMF_OK;
}

static bool acyclic_data(const nmf_set_t *writes)
{
    enum { VISITING = 1, VISITED };
    for (size_t i = 0; i < writes->capacity; ++i) {
        data_write_t *first = (data_write_t *)writes->keys[i];
        data_write_t *link = first;
        for (; link && !link->visit; link = find_data_write(writes, link->source))
            link->visit = VISITING;
        if (link && link->visit == VISITING)
            return false;
        for (link = first; link && link->visit == VISITING; link = find_data_write(writes, link->source))
            link->visit = VISITED;
    }
    return true;
}

static bool retained_links_match(const nmf_pulse_graph_snapshot_t *graph, const nmf_set_t *writes)
{
    if (graph->retained) {
        for (const nmf_data_link_snapshot_t *link = graph->retained->boundary_links; link; link = link->next) {
            const data_write_t *write = find_data_write(writes, link->target);
            if (!write || write->source != link->source)
                return false;
        }
        return true;
    }
    for (size_t i = 0; i < graph->node_count; ++i)
        if (graph->nodes[i].graph && !retained_links_match(graph->nodes[i].graph, writes))
            return false;
    return true;
}

static nmf_status_t graph_records(nmf_arena_t *arena, data_links_t *data, const nmf_pulse_graph_snapshot_t *graph,
                                   unsigned depth, bool anchored, nmf_ast_record_t **out, size_t *record_count);

static nmf_status_t prototype_record(nmf_arena_t *arena, const nmf_pulse_node_snapshot_t *node,
                                     nmf_ast_record_t *record)
{
    const size_t count = node->qualifier ? 2 : 1;
    nmf_ast_name_t *type = nmf_arena_alloc(arena, count * sizeof(*type));
    if (!type)
        return NMF_OUT_OF_MEMORY;
    if ((node->qualifier && !copy_name(arena, node->qualifier, &type[0])) ||
        !copy_name(arena, node->prototype, &type[count - 1]))
        return arena->failed ? NMF_OUT_OF_MEMORY : NMF_UNSUPPORTED;
    record->type = (nmf_ast_type_name_t){type, count};
    if (node->priority)
        record->priority = (nmf_ast_priority_t){.present = true, .value = node->priority};
    return NMF_OK;
}

static nmf_status_t children(nmf_arena_t *arena, data_links_t *data, name_scope_t *names, nmf_set_t *ports,
                             const nmf_pulse_graph_snapshot_t *snapshot, unsigned depth,
                             nmf_ast_record_t *records, nmf_ast_record_t *native_members)
{
    for (size_t i = 0; i < snapshot->node_count; ++i) {
        const nmf_pulse_node_snapshot_t *node = &snapshot->nodes[i];
        nmf_ast_record_t *record = &records[i];
        const nmf_pulse_graph_snapshot_t *graph = node->graph;
        const char *kind = graph && !node->retained_native ? "graph" : "node";
        nmf_status_t status = saved_name(arena, names, kind, node->object.file_id, node->object.name,
                                         &record->symbol, node->retained_native ? NULL : &record->raw_name);
        if (status != NMF_OK)
            return status;
        record->file_id = record->raw_name ? node->object.file_id : 0;
        record->behavior_file_id = node->object.file_id;
        record->object = word(kind);
        if (node->retained_native) {
            const nmf_retained_graph_t *native = graph->retained;
            const nmf_ast_name_t symbol = record->symbol;
            *record = native->records[0];
            record->symbol = symbol;
            const size_t extras = native->count - 1;
            memcpy(native_members, native->records + 1, extras * sizeof(*native_members));
            native_members += extras;
        } else if (graph) {
            nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
            if (!item)
                return NMF_OUT_OF_MEMORY;
            item->kind = NMF_ITEM_GRAPH;
            item->as.graph.name = record->symbol;
            record->item = item;
            if (graph->retained) {
                if (!graph->retained->count || !graph->retained->records)
                    return NMF_UNSUPPORTED;
                item->as.graph.records = graph->retained->records;
                item->as.graph.record_count = graph->retained->count;
            } else
                status = graph_records(arena, data, graph, depth + 1, false, &item->as.graph.records,
                                       &item->as.graph.record_count);
        } else
            status = prototype_record(arena, node, record);
        if (status != NMF_OK)
            return status;
        status = add_port_lane(ports, graph ? graph->inputs : node->inputs, record->symbol, false);
        if (status == NMF_OK)
            status = add_port_lane(ports, graph ? graph->outputs : node->outputs, record->symbol, true);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

static nmf_status_t graph_records(nmf_arena_t *arena, data_links_t *data, const nmf_pulse_graph_snapshot_t *graph,
                                   unsigned depth, bool anchored, nmf_ast_record_t **out, size_t *record_count)
{
    if (depth > NMF_GRAPH_DEPTH_MAX)
        return NMF_UNSUPPORTED;
    const size_t inputs = graph->inputs.count, outputs = graph->outputs.count;
    const size_t slots = data_slot_count(graph);
    const size_t children_at = inputs + outputs + slots;
    const size_t native_at = children_at + graph->node_count;
    size_t links_at = native_at;
    data->expected += data_reference_count(graph, false);
    size_t potential = data_reference_count(graph, true);
    for (size_t i = 0; i < graph->node_count; ++i) {
        const nmf_pulse_node_snapshot_t *node = &graph->nodes[i];
        const nmf_pulse_graph_snapshot_t *child = node->graph;
        if (node->retained_native) {
            const nmf_retained_graph_t *native = child ? child->retained : NULL;
            if (!native || !native->count || !native->records)
                return NMF_UNSUPPORTED;
            if (native->count - 1 > SIZE_MAX - links_at)
                return NMF_OUT_OF_MEMORY;
            links_at += native->count - 1;
        }
        if (!child)
            continue;
        const size_t references = data_reference_count(child, true);
        potential += references;
        if (child->retained)
            data->expected += references;
    }
    if (graph->edges.count > SIZE_MAX - links_at)
        return NMF_OUT_OF_MEMORY;
    const size_t count = links_at + graph->edges.count;
    nmf_ast_record_t *records = potential <= SIZE_MAX - count && count + potential <= SIZE_MAX / sizeof(*records)
                                    ? nmf_arena_alloc(arena, (count + potential) * sizeof(*records)) : NULL;
    if (!records)
        return NMF_OUT_OF_MEMORY;
    nmf_arena_t scratch = {0};
    name_scope_t names = {
        .occupied = {.arena = &scratch, .same = nmf_set_same_text},
        .repeated = {.arena = &scratch, .same = nmf_set_same_text},
    };
    nmf_set_t ports = {.arena = &scratch, .same = same_endpoint};
    nmf_status_t status = reserve_names(&names, graph)
                              ? graph_ports(arena, &names, &ports, graph->inputs, true, anchored, records)
                              : NMF_OUT_OF_MEMORY;
    if (status == NMF_OK)
        status = graph_ports(arena, &names, &ports, graph->outputs, false, anchored, records + inputs);
    if (status == NMF_OK)
        status = children(arena, data, &names, &ports, graph, depth,
                          records + children_at, records + native_at);
    if (status == NMF_OK)
        status = data_slots(arena, &names, graph, records + children_at, records + inputs + outputs);
    if (status == NMF_OK)
        status = links(arena, &names.occupied, &ports, graph->edges, records + links_at);
    const size_t before = data->emitted;
    if (status == NMF_OK && potential)
        status = data_connections(arena, &scratch, graph, records + inputs + outputs,
                                  records + children_at, data, records + count);
    nmf_arena_release(&scratch);
    if (status == NMF_OK) {
        *out = records;
        *record_count = count + data->emitted - before;
    }
    return status;
}

nmf_status_t nmf_decompile_pulse(const nmf_pulse_snapshot_t *snapshot, nmf_arena_t *arena,
                                nmf_ast_root_t *root)
{
    nmf_ast_name_t name = {0};
    nmf_ast_value_t *raw_name = NULL;
    nmf_ast_record_t *records = NULL;
    size_t record_count = 0;
    nmf_status_t status = saved_name(arena, NULL, "script", snapshot->file_id, snapshot->name,
                                     &name, &raw_name);
    if (status == NMF_OK) {
        nmf_arena_t scratch = {0};
        data_links_t data = {.writes = {.arena = &scratch, .same = same_data_write}};
        status = graph_records(arena, &data, &snapshot->graph, 0, snapshot->anchor_boundary,
                               &records, &record_count);
        if (status == NMF_OK && (data.expected != data.emitted ||
                                 !retained_links_match(&snapshot->graph, &data.writes) ||
                                 !acyclic_data(&data.writes)))
            status = NMF_UNSUPPORTED;
        nmf_arena_release(&scratch);
    }
    if (status != NMF_OK)
        return status;
    if (raw_name) {
        const size_t attr_count = root->attribute_count;
        nmf_ast_attribute_t *attributes = nmf_arena_alloc(arena, (attr_count + 1) * sizeof(*attributes));
        if (!attributes)
            return NMF_OUT_OF_MEMORY;
        if (attr_count)
            memcpy(attributes, root->attributes, attr_count * sizeof(*attributes));
        attributes[attr_count] = (nmf_ast_attribute_t){word("raw_name"), raw_name};
        root->attributes = attributes;
        root->attribute_count++;
    }
    root->name = name;
    root->as.script.records = records;
    root->as.script.record_count = record_count;
    return NMF_OK;
}
