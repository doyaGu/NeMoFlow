/* Facts available before a host has selected its native prototypes. The
 * builder still checks actual slot identities, producers and value ranges. */
#include "static.h"
#include "facts.h"
#include "expression.h"
#include "../model/set.h"
#include "../model/parameter_types.h"
#include "type.h"
#include "selector.h"

#include <stdlib.h>

typedef enum {
    INVALID, SEND, RECEIVE, RELAY, PIN, POUT, LOCAL, SETTING, TARGET, WIRE
} endpoint_kind_t;

typedef struct {
    nmf_type_t type; /* INVALID when only the host knows the type. */
    nmf_interval_t value;
} scalar_t;

typedef struct graph graph_t;
typedef struct binding binding_t;
typedef struct dependency {
    binding_t *slot;
    const nmf_ast_item_t *site;
    struct dependency *next;
    const char *chain;
    bool skipped; /* Type-checked dependency unreachable at execution. */
} dependency_t;
typedef struct {
    endpoint_kind_t kind;
    nmf_guid_t guid; /* Zero until a catalog or a saved graph supplies it. */
    binding_t *slot;
} endpoint_t;

/* A binding belongs to one instance, even when its slot declaration is
 * shared by every use of an extern block. Exposures borrow this identity. */
struct binding {
    nmf_text_t name;
    const nmf_ast_item_t *item;
    nmf_static_fact_t *fact;
    graph_t *child;
    endpoint_t alias;
    const nmf_ast_item_t *incoming;
    graph_t *producer_scope;
    graph_t *scope;
    dependency_t *forward; /* All direct pout to pout publications. */
    dependency_t *reads, *cursor;
    binding_t *parent;
    dependency_t *publishes, *fires;
    /* Indexed by resolved port, never by selector spelling. */
    binding_t *delivery;
    size_t epoch;
    binding_t *work;
    const char *work_chain;
    const struct shared_slot *shared;
    bool complete[2];
    binding_t *ports;
    const nmf_ast_expr_t *selector;
    graph_t *exposed_by;
    unsigned mark;
    scalar_t result;
};

struct graph {
    nmf_static_t *st;
    graph_t *around; /* The graph this graph's body is nested in. */
    nmf_set_t declarations, unique_links;
    binding_t *bindings, *active_wire;
    dependency_t *external; /* Other scripts' slots, shared by this dispatch domain. */
    size_t count;
    size_t owner;
    size_t positions[NMF_FACT_TARGET - NMF_FACT_INPUT + 1];
    bool overlay, native, partial, closed;
};

static nmf_guid_t builtin(nmf_ast_type_ref_t type)
{
    const nmf_word_t *word = !type.qualifier.text.data && type.name.text.data
                                 ? nmf_word_of_name(type.name.text.data) : NULL;
    return word ? word->guid : (nmf_guid_t){0};
}

static bool known(nmf_guid_t guid)
{
    return guid.d1 || guid.d2;
}

/* A parameter takes its value from one of its own type or of a type derived
 * from it, or one its type derives from, as CK connects them. */
static bool related(const nmf_static_t *st, nmf_guid_t a, nmf_guid_t b)
{
    const nmf_catalog_t *n = st->native_catalog;
    return nmf_guid_equal(a, b) || (n && n->compatible && n->compatible(n->user, a, b));
}

static endpoint_t endpoint(endpoint_kind_t kind)
{
    return (endpoint_t){.kind = kind};
}

static endpoint_t port(const nmf_ast_item_t *item, bool child)
{
    if (item->kind == NMF_ITEM_EXPOSE)
        return endpoint(item->as.expose.output ? POUT : PIN);
    if (item->as.port.pulse)
        return endpoint((item->as.port.lane == NMF_PORT_IN) != child ? SEND : RECEIVE);
    static const endpoint_kind_t kinds[] = {PIN, POUT, LOCAL, SETTING, TARGET};
    endpoint_t out = endpoint(kinds[item->as.port.lane]);
    out.guid = item->as.port.declared ? item->as.port.declared->guid : item->as.port.host_type;
    if (!known(out.guid))
        out.guid = builtin(item->as.port.type);
    return out;
}

#include "connection_facts.inc"

static endpoint_kind_t lane_kind(nmf_text_t lane)
{
    if (nmf_text_is(lane, "in")) return RECEIVE;
    if (nmf_text_is(lane, "out")) return SEND;
    if (nmf_text_is(lane, "pin")) return PIN;
    if (nmf_text_is(lane, "pout")) return POUT;
    if (nmf_text_is(lane, "target")) return TARGET;
    if (nmf_text_is(lane, "local")) return LOCAL;
    return INVALID;
}

static binding_t *lookup(const graph_t *g, const nmf_ast_expr_t *e)
{
    if (e->kind != NMF_EXPR_PATH)
        return NULL;
    nmf_text_t key = e->as.path.name.text;
    return (binding_t *)nmf_set_find(&g->declarations, nmf_hash_text(key), &key);
}

static endpoint_t bound(binding_t *b, bool child)
{
    if (b->item->kind == NMF_ITEM_EXPOSE)
        return b->alias;
    endpoint_t slot = port(b->item, child);
    slot.slot = b;
    return slot;
}

/* A native signature may be absent. Repeated identical selectors still
 * denote the same slot. A name and an ordinal cannot be equated yet. */
static endpoint_t opaque_port(binding_t *owner, const nmf_ast_expr_t *e, endpoint_kind_t kind)
{
    for (binding_t *p = owner->ports; p; p = p->ports)
        if (nmf_ast_expr_equal(e, p->selector))
            return (endpoint_t){.kind = kind, .slot = p};
    binding_t *p = nmf_static_alloc(owner->scope->st, sizeof(*p));
    if (p) {
        p->item = owner->item;
        p->scope = owner->scope;
        p->selector = e;
        if (owner->fact) {
            p->fact = nmf_fact(p->scope->st, owner->fact->id, NMF_FACT_UNRESOLVED, NULL,
                               owner->item->origin, e->span);
            if (p->fact) {
                p->fact->selector = nmf_fact_expression(p->scope->st, e);
                p->fact->needs = NMF_NEEDS_SELECTOR | NMF_NEEDS_TYPE;
                p->fact->storage = p->fact->id;
            }
        }
        p->ports = owner->ports;
        owner->ports = p;
    }
    return (endpoint_t){.kind = kind, .slot = p};
}

static void depends(nmf_static_t *st, binding_t *reader, binding_t *source,
                    const nmf_ast_item_t *site)
{
    if (!source || !reader)
        return;
    dependency_t *edge = nmf_static_alloc(st, sizeof(*edge));
    if (edge) {
        *edge = (dependency_t){.slot = source, .site = site, .next = reader->reads};
        reader->reads = edge;
    }
}

static endpoint_t resolve(const graph_t *g, const nmf_ast_expr_t *e)
{
    binding_t *b = lookup(g, e);
    if (!b)
        return endpoint(INVALID);
    const nmf_ast_item_t *v = b->item;
    if (!e->as.path.count) {
        if (v->kind == NMF_ITEM_WIRE)
            return (endpoint_t){WIRE, builtin(v->as.wire.type), b};
        if (v->kind == NMF_ITEM_REG) {
            nmf_ast_type_ref_t type = {.name = v->as.variable.type};
            return (endpoint_t){LOCAL, builtin(type), b};
        }
        if (v->kind == NMF_ITEM_PULSE)
            return (endpoint_t){.kind = RELAY, .slot = b};
        /* An operation read by its name is its result. */
        if (v->kind == NMF_ITEM_OPERATION && b->child)
            return (endpoint_t){POUT, v->as.operation.types.result, &b->child->bindings[2]};
        if (v->kind == NMF_ITEM_PORT || v->kind == NMF_ITEM_EXPOSE)
            return bound(b, false);
        return endpoint(INVALID);
    }
    const nmf_ast_postfix_t *step = e->as.path.postfix;
    if (step->kind != NMF_POSTFIX_PORT || e->as.path.count != 1)
        return endpoint(INVALID);
    endpoint_kind_t kind = lane_kind(step->as.port.lane.text);
    const nmf_ast_expr_t *index = step->as.port.index;
    int64_t at = 0;
    nmf_text_t name;
    bool named = nmf_static_string(index, &name);
    if (kind == INVALID || (!named && (!nmf_static_int(index, &at) || at < 0)))
        return endpoint(INVALID);
    if (v->kind == NMF_ITEM_REF) {
        nmf_text_t ref = v->as.ref.object.text;
        return nmf_text_is(ref, "graph") || nmf_text_is(ref, "node")
                   ? opaque_port(b, e, kind) : endpoint(INVALID);
    }
    if (v->kind == NMF_ITEM_NODE && !b->child)
        return opaque_port(b, e, kind);
    if (v->kind == NMF_ITEM_OPERATION) {
        const nmf_ast_function_t *fn = &v->as.operation.function;
        const nmf_operation_function_t *types = &v->as.operation.types;
        if (named) {
            if (kind == PIN && nmf_text_is(name, "Pin 1"))
                at = 1;
            else if (!(kind == PIN && nmf_text_is(name, "Pin 0")) &&
                     !(kind == POUT && nmf_text_is(name, "Pout 0")))
                return endpoint(INVALID);
        }
        if (kind == PIN && (size_t)at < fn->input_count)
            return (endpoint_t){PIN, at ? types->input2 : types->input1, &b->child->bindings[at]};
        if (kind == POUT && !at)
            return (endpoint_t){POUT, types->result, &b->child->bindings[2]};
        return endpoint(INVALID);
    }
    if (!b->child)
        return endpoint(INVALID);
    /* A graph's saved local ordinals also count the backing locals of
     * defaulted pins. The builder assigns these after resolving links. */
    if (kind == LOCAL && !named && v->kind == NMF_ITEM_GRAPH)
        return endpoint(LOCAL);
    endpoint_t found = endpoint(INVALID);
    for (size_t i = 0; i < b->child->count; ++i) {
        binding_t *member = &b->child->bindings[i];
        const nmf_ast_item_t *item = member->item;
        if (item->kind != NMF_ITEM_PORT && item->kind != NMF_ITEM_EXPOSE)
            continue;
        endpoint_t slot = bound(member, true);
        if (slot.kind != kind)
            continue;
        if (named) {
            if (!nmf_text_equal(name, nmf_ast_item_name(item)->text))
                continue;
            if (found.kind != INVALID)
                return endpoint(INVALID);
            found = slot;
        } else if (!at--)
            return slot;
    }
    return found;
}

static scalar_t error(graph_t *g, nmf_span_t at, const char *why)
{
    nmf_static_fail(g->st, at, "%s", why);
    return (scalar_t){.type = NMF_TYPE_INVALID};
}

static bool mismatch(nmf_type_t a, nmf_type_t b)
{
    return a != NMF_TYPE_INVALID && b != NMF_TYPE_INVALID && a != b;
}

static scalar_t evaluate(graph_t *, const nmf_ast_expr_t *, unsigned);

static scalar_t wire(graph_t *g, binding_t *b, unsigned depth)
{
    const nmf_ast_item_t *v = b->item;
    if (b->mark == 2)
        return b->result;
    if (b->mark)
        return error(g, v->span, "cyclic wire dependency");
    nmf_type_t type = nmf_expression_type(builtin(v->as.wire.type));
    if (type != NMF_TYPE_BOOL && type != NMF_TYPE_INT)
        return error(g, v->span, "wire type must be int or bool");
    b->mark = 1;
    const nmf_source_t *saved = g->st->source;
    g->st->source = v->origin;
    binding_t *outer = g->active_wire;
    g->active_wire = b;
    b->result = evaluate(g, v->as.wire.value, depth);
    g->active_wire = outer;
    if (mismatch(b->result.type, type))
        error(g, v->span, "wire result does not match its declared type");
    g->st->source = saved;
    b->result.type = type;
    b->mark = 2;
    return b->result;
}

/* Retain structural dependencies (including cycle checks) in dead arms,
 * but do not charge their reads to a pulse that cannot demand them. */
static scalar_t guarded(graph_t *g, const nmf_ast_expr_t *e, unsigned depth, bool skipped)
{
    dependency_t *before = g->active_wire ? g->active_wire->reads : NULL;
    scalar_t result = evaluate(g, e, depth);
    if (skipped && g->active_wire)
        for (dependency_t *d = g->active_wire->reads; d != before; d = d->next)
            d->skipped = true;
    return result;
}

static binding_t *qualified_data(graph_t *, const nmf_ast_expr_t *);

/* Inspect both branches, even for constant conditions. Never substitute
 * a mutable parameter's initial value for a compile-time constant. */
static scalar_t evaluate(graph_t *g, const nmf_ast_expr_t *e, unsigned depth)
{
    if (g->st->failed)
        return (scalar_t){.type = NMF_TYPE_INVALID};
    if (depth > 128)
        return error(g, e->span, "wire expression or alias chain is nested too deeply");
    if (e->kind == NMF_EXPR_PATH) {
        endpoint_t x;
        if (e->as.path.bound_slot) {
            x = port(e->as.path.bound_slot, false);
            x.slot = qualified_data(g, e);
        } else
            x = resolve(g, e);
        if (g->active_wire) {
            binding_t *reader = g->active_wire;
            depends(g->st, reader, x.slot, reader->item);
            if (x.slot && reader->reads)
                reader->reads->chain = e->as.path.binding_chain;
            if (reader->fact) {
                nmf_static_fact_t *read = nmf_fact(g->st, reader->fact->id, NMF_FACT_READ,
                                                  NULL, reader->item->origin, e->span);
                if (read) {
                    read->from = storage(x.slot);
                    read->to = storage(reader);
                    read->type = x.guid;
                    if (!read->from || !known(x.guid))
                        read->needs = NMF_NEEDS_SELECTOR | NMF_NEEDS_TYPE;
                }
            }
        }
        if (x.kind == WIRE)
            return wire(g, x.slot, depth + 1);
        nmf_type_t type = nmf_expression_type(x.guid);
        if ((x.kind != PIN && x.kind != POUT && x.kind != LOCAL && x.kind != SETTING) ||
            (known(x.guid) && type != NMF_TYPE_INT && type != NMF_TYPE_BOOL))
            return error(g, e->span, "wire needs an unambiguous int or bool data endpoint");
        if (x.kind == PIN && x.slot) {
            binding_t *input = x.slot;
            if (input->incoming) {
                if (input->mark == 1)
                    return error(g, e->span, "cyclic wire dependency");
                if (!input->mark) {
                    input->mark = 1;
                    const nmf_source_t *saved = g->st->source;
                    g->st->source = input->incoming->origin;
                    input->result = evaluate(input->producer_scope, input->incoming->as.connect.from,
                                             depth + 1);
                    g->st->source = saved;
                    if (input->result.type == NMF_TYPE_INVALID)
                        input->result.type = type;
                    input->mark = 2;
                }
                return input->result;
            }
        }
        return (scalar_t){.type = type};
    }
    if (e->kind == NMF_EXPR_VALUE) {
        int32_t word;
        nmf_type_t type = nmf_scalar_literal(e, &word);
        if (type == NMF_TYPE_INT || type == NMF_TYPE_BOOL)
            return (scalar_t){type, {word, word, true}};
        return error(g, e->span, "wire expressions use scalar values, comparisons, boolean logic and "
                                 "int arithmetic (+, -, *, /, %)");
    }
    if (e->kind == NMF_EXPR_CONDITIONAL) {
        scalar_t test = evaluate(g, e->as.conditional.condition, depth + 1);
        if (mismatch(test.type, NMF_TYPE_BOOL))
            return error(g, e->span, "wire conditional selection requires a bool condition");
        scalar_t yes = guarded(g, e->as.conditional.then, depth + 1, test.value.constant && !test.value.low);
        scalar_t no = guarded(g, e->as.conditional.otherwise, depth + 1, test.value.constant && test.value.low);
        if (mismatch(yes.type, no.type))
            return error(g, e->span, "wire conditional alternatives must have the same scalar type");
        scalar_t out = {.type = yes.type == NMF_TYPE_INVALID ? no.type : yes.type};
        if (test.value.constant)
            out.value = test.value.low ? yes.value : no.value;
        return out;
    }
    bool unary = e->kind == NMF_EXPR_UNARY;
    if (!unary && e->kind != NMF_EXPR_BINARY)
        return error(g, e->span, "wire needs an int or bool expression");
    nmf_operator_t op = unary ? nmf_unary_operator(e->as.unary.op)
                              : nmf_binary_operator(e->as.binary.op);
    scalar_t a = evaluate(g, unary ? e->as.unary.operand : e->as.binary.left, depth + 1);
    bool skip = a.value.constant && ((op == NMF_OP_AND && !a.value.low) || (op == NMF_OP_OR && a.value.low));
    scalar_t b = unary ? a : guarded(g, e->as.binary.right, depth + 1, skip);
    if (mismatch(a.type, b.type))
        return error(g, e->span, "wire operands must have the same scalar type");
    bool logic = op == NMF_OP_NOT || op == NMF_OP_AND || op == NMF_OP_OR;
    nmf_type_t operand = a.type != NMF_TYPE_INVALID ? a.type : b.type;
    if (operand == NMF_TYPE_INVALID)
        operand = logic ? NMF_TYPE_BOOL : NMF_TYPE_INT;
    nmf_type_t result = unary ? nmf_unary_result(op, operand) : nmf_binary_result(op, operand, operand);
    if (result == NMF_TYPE_INVALID)
        return error(g, e->span, logic ? "wire logical operators take bool operands"
                               : op == NMF_OP_POSITIVE ? "wire unary '+' takes an int operand"
                               : "wire arithmetic and ordering take int operands");
    if (op == NMF_OP_POSITIVE)
        return a;
    if ((op == NMF_OP_MOD || op == NMF_OP_DIV) && b.value.constant && !b.value.low)
        return error(g, e->span, op == NMF_OP_MOD ? "wire remainder divisor can be zero"
                                                  : "wire division can divide by zero");
    if (result != NMF_TYPE_INT || !a.value.constant || !b.value.constant)
        return (scalar_t){.type = result};
    int64_t low, high;
    if (op == NMF_OP_MOD) {
        if (a.value.low == INT32_MIN && b.value.low == -1)
            return error(g, e->span, "wire remainder quotient can overflow int32");
        low = high = a.value.low % b.value.low;
    } else if (!nmf_integer_bounds(op, a.value, b.value, &low, &high) ||
               low < INT32_MIN || high > INT32_MAX)
        return error(g, e->span, "wire arithmetic can overflow int32");
    return (scalar_t){result, {(int32_t)low, (int32_t)high, true}};
}

typedef struct {
    const binding_t *from, *to;
    nmf_span_t span;
    int16_t visits;
    bool named;
    const nmf_source_t *origin;
} slot_pair_t;

static bool same_link(const void *left, const void *right)
{
    const slot_pair_t *a = left, *b = right;
    return a->from == b->from && a->to == b->to && a->visits == b->visits;
}

/* Compare resolved identities, including aliases and exposed parameters. */
static const char *unique_link(graph_t *g, const binding_t *from, const binding_t *to,
                               nmf_span_t span, const nmf_ast_item_t *path, const char *duplicate)
{
    slot_pair_t *key = nmf_static_alloc(g->st, sizeof(*key));
    if (!key)
        return NULL;
    *key = (slot_pair_t){from, to, span, path ? path->as.connect.visits : 0,
                         path && path->as.connect.name.text.size, g->st->source};
    uint64_t hash = nmf_hash_done(nmf_hash_bytes(nmf_hash_pointer(from), &key->to, sizeof(key->to)));
    const slot_pair_t *added = nmf_set_add(&g->unique_links, hash, key);
    if (!added)
        nmf_static_out_of_memory(g->st);
    else if (added != key && !(added->named && key->named)) {
        error(g, span, duplicate);
        nmf_diagnostics_add(g->st->diagnostics, NMF_DIAGNOSTIC_STATIC, added->origin, added->span,
                            "first connection of this pair");
        return NULL;
    }
    return NULL;
}

/* The parser represents bare quoted endpoints as strings. Ordinary
 * expansion normalizes them already. Saved records retain their syntax. */
static nmf_ast_expr_t *endpoint_path(graph_t *g, nmf_ast_expr_t *e)
{
    nmf_text_t text;
    if (!nmf_static_string(e, &text))
        return e;
    nmf_ast_expr_t *path = nmf_static_alloc(g->st, sizeof(*path));
    if (path) {
        path->kind = NMF_EXPR_PATH;
        path->span = e->span;
        path->as.path.name = (nmf_ast_name_t){.text = text, .quoted = true, .span = e->span};
    }
    return path;
}

/* A saved counter alone never changes the delivery protocol. */
static bool delayed(const nmf_ast_item_t *v)
{
    return v->as.connect.visits || delay_value(v->as.connect.delays, "initial_delay") != 0;
}

/* Enqueue and dispatch form one explicit, serial activation program per
 * source. Other programs may interleave in the file. A plain link is never
 * implicitly included, even if its selector is an alias of the source. */
static const char *delivery(binding_t *edge, binding_t *source)
{
    const nmf_ast_item_t *v = edge->item;
    if (!source)
        return v->as.connect.delivery ? "Native dispatch needs a resolved source" : NULL;
    if (delayed(v))
        return NULL;
    const nmf_ast_item_t *last = source->delivery ? source->delivery->item : NULL;
    if (last && !!last->as.connect.delivery != !!v->as.connect.delivery)
        return "Native dispatch cannot mix with ordinary immediate routes from the same pulse";
    if (last && last->as.connect.delivery == NMF_DISPATCH)
        return "Native dispatch already closed this pulse queue";
    if (v->as.connect.delivery == NMF_DISPATCH && !last)
        return "A dispatch needs a preceding enqueue from the same pulse";
    source->delivery = edge;
    return NULL;
}

static void connection(graph_t *g, binding_t *edge)
{
    const nmf_ast_item_t *v = edge->item;
    nmf_static_fact_t *fact = edge->fact;
    if (v->as.connect.from->kind != NMF_EXPR_PATH || v->as.connect.to->kind != NMF_EXPR_PATH) {
        nmf_ast_item_t *copy = nmf_static_alloc(g->st, sizeof(*copy));
        if (!copy)
            return;
        *copy = *v;
        copy->as.connect.from = endpoint_path(g, v->as.connect.from);
        copy->as.connect.to = endpoint_path(g, v->as.connect.to);
        if (g->st->failed)
            return;
        v = copy;
    }
    /* The builder resolves a qualified path to another graph's slot: a
     * Local, setting or pin there, of the type it declares. */
    bool remote = v->as.connect.remote_from || v->as.connect.remote_to;
    endpoint_t a = v->as.connect.remote_from ? endpoint(LOCAL) : resolve(g, v->as.connect.from);
    endpoint_t b = v->as.connect.remote_to ? endpoint(LOCAL) : resolve(g, v->as.connect.to);
    if (remote && (v->as.connect.remote_from ? b.kind != PIN && b.kind != TARGET : a.kind != POUT)) {
        error(g, v->span, v->as.connect.remote_from ? "a qualified path can only feed a data input"
                                                    : "only an output writes a qualified path");
        return;
    }
    if (v->as.connect.delivery && (a.kind != SEND || b.kind != RECEIVE ||
                                   !a.slot || !b.slot || a.slot->selector || b.slot->selector)) {
        error(g, v->span, "An activation requires real graph or child ports, not relays or unresolved endpoints");
        return;
    }
    relation(g, fact, v, a, b);
    /* A raw record can supply an endpoint absent from the projection. */
    if (g->partial && (a.kind == INVALID || b.kind == INVALID))
        return;
    if (g->overlay && ((a.kind == SEND && b.kind == INVALID) ||
                       (a.kind == INVALID && b.kind == RECEIVE))) {
        const nmf_ast_expr_t *bad = a.kind == INVALID ? v->as.connect.from : v->as.connect.to;
        error(g, bad->span, a.kind == INVALID
                               ? "region pulse output is missing, ambiguous or out of range"
                               : "region pulse input is missing, ambiguous or out of range");
        return;
    }
    const char *why = NULL;
    if (b.kind == WIRE)
        why = "a wire is read-only";
    else if (a.kind == WIRE && (v->as.connect.delays || b.kind != PIN))
        why = "a wire can only feed a data input";
    else if (v->as.connect.delays || a.kind < PIN || b.kind < PIN) {
        if ((a.kind != SEND && a.kind != RELAY) || (b.kind != RECEIVE && b.kind != RELAY))
            why = v->as.connect.delays ? "control endpoint is unbound, ambiguous or has the wrong direction"
                                       : "unbound/ambiguous data endpoint or wrong pulse direction";
        else if ((a.slot && a.slot->item->event) || (b.slot && b.slot->item->event)) {
            if (!a.slot || !b.slot || !a.slot->item->event || !b.slot->item->event ||
                a.slot->item->event->identity != b.slot->item->event->identity)
                why = "Event endpoints require identical nominal payload types";
            else if (v->as.connect.delivery || v->as.connect.delays || v->as.connect.loops)
                why = "Native activation and loops cannot carry a value";
            else
                why = unique_link(g, a.slot, b.slot, v->span, v,
                                  "Parallel event paths must have distinct names");
        }
        else if (!(why = delivery(edge, a.slot)) && !v->as.connect.delays) {
            why = unique_link(g, a.slot, b.slot, v->span, v,
                              "Parallel paths with the same delay must each have a distinct name");
        }
    } else if (!remote && ((a.slot && a.slot == b.slot) || nmf_ast_expr_equal(v->as.connect.from, v->as.connect.to)))
        why = "unbound/ambiguous data endpoint or self-reference";
    else if ((b.kind == TARGET && nmf_word_of_guid(a.guid)) ||
             (b.kind != TARGET && known(a.guid) && known(b.guid) && !related(g->st, a.guid, b.guid)))
        why = "data connection requires a parameter of the same type or of a type derived from it";
    else if (!((b.kind == PIN || b.kind == TARGET) && a.kind != TARGET) &&
             !(a.kind == POUT && (b.kind == LOCAL || b.kind == POUT)))
        why = "unsupported data source/destination direction";
    else if (b.slot) {
        binding_t *dst = b.slot;
        const nmf_ast_item_t *p = dst->item;
        bool locked = p->kind == NMF_ITEM_PORT && p->as.port.value &&
                      (b.kind == TARGET || (b.kind == PIN && p->as.port.given));
        if (a.kind == POUT && b.kind == POUT && dst->scope->native)
            why = "only the native node writes its own output";
        else if (locked && p->as.port.overridden && !g->overlay)
            why = "a slot overridden by 'with' cannot have an explicit data source";
        else if (locked && g->overlay && !dst->scope->native)
            why = "a pin with an explicit instance value cannot have a data source";
        /* Outputs write a Local or a graph's output as their nodes run, as
         * many as do so; a pin reads one parameter. */
        else if ((dst->incoming && !((b.kind == LOCAL || b.kind == POUT) && a.kind == POUT)) || locked)
            why = "parameter has multiple producers or a value plus an explicit source";
        if (!why && a.slot && a.kind == POUT && (b.kind == LOCAL || b.kind == POUT))
            why = unique_link(g, a.slot, dst, v->as.connect.to->span, NULL, "duplicate publication destination");
        dst->incoming = v;
        dst->producer_scope = g;
        /* Locals store snapshots. Only shared pins and published outputs
         * form chains. A publication is not a dependency of an input read. */
        if (b.kind == PIN || b.kind == TARGET)
            depends(g->st, dst, a.slot, v);
        if (b.kind == POUT && a.kind == POUT && a.slot && !why) {
            dependency_t *edge = nmf_static_alloc(g->st, sizeof(*edge));
            if (edge) {
                *edge = (dependency_t){.slot = dst, .site = v, .next = a.slot->forward};
                a.slot->forward = edge;
            }
        }
    }
    if (why)
        error(g, v->span, why);
}

static graph_t *index_graph(nmf_static_t *st, nmf_ast_items_t items, bool native, bool overlay,
                            bool partial, size_t owner)
{
    graph_t *g = nmf_static_alloc(st, sizeof(*g));
    if (!g)
        return NULL;
    g->st = st;
    g->owner = owner;
    g->overlay = overlay;
    g->native = native;
    g->partial = partial;
    g->declarations = (nmf_set_t){.same = nmf_set_same_text, .arena = st->arena};
    g->unique_links = (nmf_set_t){.same = same_link, .arena = st->arena};
    g->count = items.count;
    if (!items.count)
        return g;
    g->bindings = nmf_static_alloc(st, items.count * sizeof(*g->bindings));
    nmf_set_t paths = {.same = nmf_set_same_text, .arena = st->arena};
    bool target = false, behavior = !native && nmf_ast_behavior_items(items);
    for (size_t i = 0; i < items.count && !st->failed; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        st->source = v->origin;
        binding_t *b = &g->bindings[i];
        b->item = v;
        b->scope = g;
        const nmf_ast_name_t *name = nmf_ast_item_name(v);
        if (v->kind == NMF_ITEM_CONNECT && v->as.connect.name.text.data) {
            name = &v->as.connect.name;
            if (v->as.connect.pulse) {
                const void *key = nmf_set_add(&paths, nmf_hash_text(name->text), &name->text);
                if (!key)
                    nmf_static_out_of_memory(st);
                else if (key != &name->text)
                    nmf_static_fail(st, name->span, "Duplicate pulse path name '%s'", name->text.data);
            }
        }
        /* Timer slots belong to their dispatch owner, not the graph's
         * connection namespace. */
        if (!native && v->kind != NMF_ITEM_TIMER && name && name->text.size &&
            !(v->kind == NMF_ITEM_CONNECT && v->as.connect.pulse)) {
            b->name = name->text;
            const void *added = nmf_set_add(&g->declarations, nmf_hash_text(b->name), b);
            if (!added)
                nmf_static_out_of_memory(st);
            else if (added != b)
                nmf_static_fail(st, name->span, "duplicate role path: '%s' is declared twice in this graph", name->text.data);
        }
        b->fact = declaration(g, v, name);
        size_t child_owner = b->fact ? b->fact->id : 0;
        if (v->kind == NMF_ITEM_GRAPH) {
            b->child = index_graph(st, v->as.graph.items, false, overlay, partial, child_owner);
            if (b->child)
                b->child->around = g;
        }
        if (v->kind == NMF_ITEM_NODE) {
            const nmf_ast_items_t *slots = v->as.node.exact || v->as.node.with_values
                                               ? &v->as.node.body : v->as.node.declared_ports;
            if (slots)
                b->child = index_graph(st, *slots, true, overlay, partial, child_owner);
        }
        if (v->kind == NMF_ITEM_OPERATION) {
            b->child = nmf_static_alloc(st, sizeof(*b->child));
            if (b->child)
                b->child->bindings = nmf_static_alloc(st, 3 * sizeof(binding_t));
            for (size_t k = 0; k < 3 && !st->failed; ++k) {
                binding_t *slot = &b->child->bindings[k];
                slot->item = v;
                slot->scope = g;
                if (b->fact && (k == 2 || k < v->as.operation.function.input_count)) {
                    slot->fact = nmf_fact(st, child_owner, k == 2 ? NMF_FACT_POUT : NMF_FACT_PIN,
                                          NULL, v->origin, v->span);
                    if (!slot->fact)
                        break;
                    slot->fact->slot = k == 2 ? 0 : k;
                    slot->fact->storage = slot->fact->id;
                    nmf_operation_function_t types = v->as.operation.types;
                    slot->fact->type = k == 2 ? types.result : k ? types.input2 : types.input1;
                }
                if (k < v->as.operation.function.input_count)
                    depends(st, &b->child->bindings[2], slot, v);
            }
        }
        if (v->kind == NMF_ITEM_PORT && v->as.port.value &&
            (!behavior || nmf_ast_behavior_beside(items, v))) {
            const char *why = nmf_invalid_port_literal(v);
            if (why)
                nmf_static_fail(st, v->as.port.value->span, "%s for '%s'", why,
                                v->as.port.name.text.data);
        }
        if (v->kind == NMF_ITEM_PORT && v->as.port.lane == NMF_PORT_TARGET) {
            const nmf_extern_type_t *declared = v->as.port.declared;
            if (target)
                nmf_static_fail(st, v->span, "a graph can declare only one target");
            else if (declared ? !declared->info.object_class : known(builtin(v->as.port.type)))
                nmf_static_fail(st, v->span, "a graph target requires an object reference type");
            target = true;
        }
    }
    for (size_t i = 0; i < items.count && !st->failed; ++i) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        if (v->kind != NMF_ITEM_EXPOSE)
            continue;
        st->source = v->origin;
        const nmf_ast_expr_t *e = v->as.expose.parameter;
        binding_t *child = lookup(g, e);
        b->alias = resolve(g, e);
        if (b->fact) {
            b->fact->storage = storage(b->alias.slot);
            b->fact->type = b->alias.guid;
            b->fact->from = child && child->fact ? child->fact->id : 0;
            b->fact->selector = nmf_fact_expression(st, e);
            if (!b->fact->storage || !known(b->alias.guid))
                b->fact->needs |= NMF_NEEDS_SELECTOR | NMF_NEEDS_TYPE;
        }
        if (partial && b->alias.kind == INVALID)
            continue;
        if (!child || (child->item->kind != NMF_ITEM_NODE && child->item->kind != NMF_ITEM_GRAPH))
            error(g, e->span, "expose needs a direct child node or graph");
        else if (b->alias.kind == INVALID)
            error(g, e->span, "exposed parameter is missing or ambiguous");
        else if (b->alias.kind != (v->as.expose.output ? POUT : PIN))
            error(g, e->span, "expose needs a child slot of the same lane (pin or pout)");
        else if (b->alias.slot && b->alias.slot->exposed_by == g)
            error(g, e->span, "a graph can expose a parameter only once");
        else if (b->alias.slot)
            b->alias.slot->exposed_by = g;
    }
    return g;
}

static binding_t *named(graph_t *g, nmf_text_t name)
{
    return (binding_t *)nmf_set_find(&g->declarations, nmf_hash_text(name), &name);
}

static void edge_assertion(graph_t *g, const nmf_ast_expr_t *edge)
{
    const nmf_ast_arguments_t args = edge->as.path.postfix[0].as.call;
    bool initial = false, current = false;
    for (size_t i = 2; i < args.count; ++i) {
        const nmf_ast_expr_t *key = args.items[i].key;
        int64_t delay;
        if (!key || key->kind != NMF_EXPR_PATH || key->as.path.count ||
            !nmf_static_int(args.items[i].value, &delay) ||
            delay < INT16_MIN || delay > INT16_MAX)
            break;
        initial |= nmf_text_is(key->as.path.name.text, "initial_delay");
        current |= nmf_text_is(key->as.path.name.text, "current_delay");
    }
    if (args.count != 4 || !initial || !current) {
        error(g, edge->span, "edge requires initial_delay and current_delay as signed 16-bit integers");
        return;
    }
    nmf_path_selector_t ends[2];
    for (size_t i = 0; i < 2; ++i) {
        const nmf_ast_expr_t *e = args.items[i].value;
        binding_t *b = lookup(g, e);
        if (!b || b->item->kind != NMF_ITEM_REF || resolve(g, e).kind != (i ? RECEIVE : SEND)) {
            error(g, e->span, "edge requires a saved child output followed by a saved child input");
            return;
        }
        if (!nmf_selector_path(nmf_selector_argument(b->item->as.ref.selector, "path"), &ends[i]))
            return;
    }
    /* A file_id selects a direct child. A textual and a raw segment
     * may denote the same name, which only the base can establish. */
    size_t left = ends[0].count ? ends[0].count - 1 : 0;
    size_t right = ends[1].count ? ends[1].count - 1 : 0;
    bool different = left != right;
    for (size_t i = 0; !different && i < left; ++i) {
        const nmf_path_segment_t *a = &ends[0].segments[i], *b = &ends[1].segments[i];
        different = a->name->kind == b->name->kind &&
                    (!nmf_ast_value_equal(a->name, b->name) ||
                     (a->indexed && b->indexed && a->occurrence != b->occurrence));
    }
    if (different)
        error(g, edge->span, "edge endpoints must belong to the same parent graph");
}

static bool structural_script(const graph_t *g)
{
    for (size_t i = 0; i < g->count; ++i) {
        const binding_t *b = &g->bindings[i];
        switch (b->item->kind) {
        case NMF_ITEM_GRAPH:
            if (!structural_script(b->child))
                return false;
            break;
        case NMF_ITEM_HANDLER: case NMF_ITEM_TIMER: case NMF_ITEM_FSM:
        case NMF_ITEM_PULSE: case NMF_ITEM_REG: case NMF_ITEM_REF:
            return false;
        default:
            break;
        }
    }
    return true;
}

static void connections(graph_t *g, bool closed)
{
    g->closed = closed;
    for (size_t i = 0; i < g->count && !g->st->failed; ++i) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        g->st->source = v->origin;
        if (v->kind == NMF_ITEM_GRAPH)
            connections(b->child, closed);
        else if (v->kind == NMF_ITEM_CONNECT)
            connection(g, b);
        else if (v->kind == NMF_ITEM_REF && nmf_text_is(v->as.ref.object.text, "link"))
            edge_assertion(g, v->as.ref.selector);
        else if (v->kind == NMF_ITEM_DELETE) {
            binding_t *ref = named(g, v->as.remove.text);
            if (!ref || ref->item->kind != NMF_ITEM_REF)
                error(g, v->span, "delete requires a saved reference");
            else if (ref->incoming)
                error(g, v->span, "a saved reference cannot be deleted twice");
            else
                ref->incoming = v;
        }
    }
    for (size_t i = 0; i < g->count && !g->st->failed; ++i) {
        const nmf_ast_item_t *v = g->bindings[i].item;
        if (v->kind != NMF_ITEM_CONNECT || v->as.connect.delivery != NMF_ENQUEUE)
            continue;
        binding_t *source = resolve(g, v->as.connect.from).slot;
        if (!source || !source->delivery || source->delivery->item->as.connect.delivery != NMF_DISPATCH) {
            g->st->source = v->origin;
            error(g, v->span, "Unfinished enqueue needs a final dispatch from the same pulse");
        }
    }
}

/* Follow lazy reads separately from publication. An operation reads each
 * input to compute its output. Reading an ordinary stored output stops.
 * Keep the traversal stack on bindings, not the C stack. */
static void check_chain(nmf_static_t *st, binding_t *b, bool publication)
{
    if (b->complete[publication] || st->failed)
        return;
    b->parent = NULL;
    b->cursor = publication ? b->forward : b->reads;
    while (b) {
        dependency_t *edge = b->cursor;
        if (!edge) {
            b->complete[publication] = true;
            b = b->parent;
        } else if (edge->slot->complete[publication]) {
            b->cursor = edge->next;
        } else if (edge->slot->cursor) {
            nmf_buffer_t path = {0};
            const nmf_ast_item_t *site = edge->site;
            for (binding_t *at = b;; at = at->parent) {
                const nmf_ast_item_t *v = at->cursor->site;
                nmf_text_t name = v->kind == NMF_ITEM_CONNECT
                                      ? v->as.connect.to->as.path.name.text
                                      : nmf_ast_item_name(v)->text;
                nmf_printf(&path, "%s%s", path.size ? " -> " : "", name.data);
                if (v->kind == NMF_ITEM_CONNECT && (!publication || v->span.begin > site->span.begin))
                    site = v;
                if (at == edge->slot)
                    break;
            }
            st->source = site->origin;
            nmf_static_fail(st, site->span, "cyclic parameter %s: %s",
                            publication ? "output propagation" : "reference", path.data ? path.data : "");
            free(path.data);
            return;
        } else {
            edge->slot->parent = b;
            b = edge->slot;
            b->cursor = publication ? b->forward : b->reads;
        }
    }
}

static void check_cycles(graph_t *g)
{
    for (size_t i = 0; i < g->count && !g->st->failed; ++i) {
        binding_t *b = &g->bindings[i];
        if (b->item->kind == NMF_ITEM_OPERATION)
            check_chain(g->st, &b->child->bindings[2], false);
        else if (b->child)
            check_cycles(b->child);
        for (; b && !g->st->failed; b = b->ports) {
            if (b->forward)
                check_chain(g->st, b, true);
            if (b->reads)
                check_chain(g->st, b, false);
        }
    }
}

static void check_wires(graph_t *g)
{
    for (size_t i = 0; i < g->count && !g->st->failed; ++i) {
        binding_t *b = &g->bindings[i];
        g->st->source = b->item->origin;
        if (b->item->kind == NMF_ITEM_WIRE)
            wire(g, b, 0);
        else if (b->child && b->item->kind != NMF_ITEM_OPERATION)
            check_wires(b->child);
    }
}

#include "pulse_effects.inc"

static void check_graph(nmf_static_t *st, nmf_ast_items_t items, bool overlay, bool saved,
                        bool partial)
{
    const nmf_source_t *original = st->source;
    graph_t *g = index_graph(st, items, false, overlay, partial, st->facts ? st->facts->owner : 0);
    if (!st->failed)
        connections(g, !overlay && !saved && structural_script(g));
    if (!st->failed && !partial)
        check_wires(g);
    if (!st->failed && !saved)
        check_cycles(g);
    if (!st->failed && !partial && !saved)
        check_pulse_effects(g);
    st->source = original;
}

void nmf_static_connections(nmf_static_t *st, nmf_ast_items_t items, bool overlay)
{
    check_graph(st, items, overlay, false, false);
}

void nmf_static_assertions(nmf_static_t *st, nmf_ast_items_t items, bool partial)
{
    /* A pre-existing parameter loop may be asserted, but not introduced. */
    check_graph(st, items, false, true, partial);
}
