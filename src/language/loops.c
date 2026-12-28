/* `loops` says that an emit or a link closes a loop on purpose. Whether the
 * loop ends is the builder's to prove; that there is one shows in the source:
 * following the links and handlers of the graph, from what the marked one
 * starts, has to lead back to it. A child may start any of its outputs from
 * any of its inputs, and a behavior may do so in a later frame. */
#include "static.h"
#include "../model/set.h"

typedef struct point point_t;
typedef struct arc {
    point_t *to;
    struct arc *next;
} arc_t;

/* A child, a pulse of the graph itself, or a handler. */
struct point {
    nmf_text_t name; /* First: the set compares points by it. */
    arc_t *arcs;
    point_t *waiting;
    size_t seen; /* The search that last reached it. */
};

typedef struct mark {
    point_t *from, *to;
    const nmf_source_t *source;
    nmf_span_t span;
    struct mark *next;
} mark_t;

typedef struct {
    nmf_static_t *st;
    nmf_set_t points, pulses;
    point_t *behavior; /* The handlers that keep state between them. */
    mark_t *marks, **last;
    size_t searches;
} flow_t;

static point_t *point(flow_t *f, nmf_text_t name)
{
    point_t *p = (point_t *)nmf_set_find(&f->points, nmf_hash_text(name), &name);
    if (p || !(p = nmf_static_alloc(f->st, sizeof(*p))))
        return p;
    p->name = name;
    if (!nmf_set_add(&f->points, nmf_hash_text(name), p))
        nmf_static_out_of_memory(f->st);
    return p;
}

static void join(flow_t *f, point_t *from, point_t *to)
{
    arc_t *arc = from && to ? nmf_static_alloc(f->st, sizeof(*arc)) : NULL;
    if (arc) {
        *arc = (arc_t){to, from->arcs};
        from->arcs = arc;
    }
}

static void marked(flow_t *f, point_t *from, point_t *to, nmf_span_t span)
{
    mark_t *m = from && to ? nmf_static_alloc(f->st, sizeof(*m)) : NULL;
    if (m) {
        *m = (mark_t){from, to, f->st->source, span, NULL};
        *f->last = m;
        f->last = &m->next;
    }
}

/* Whether what `from` starts leads to `to`. */
static bool leads(flow_t *f, point_t *from, const point_t *to)
{
    const size_t search = ++f->searches;
    point_t *waiting = from;
    from->waiting = NULL;
    while (waiting) {
        point_t *p = waiting;
        waiting = p->waiting;
        for (const arc_t *arc = p->arcs; arc; arc = arc->next) {
            if (arc->to == to)
                return true;
            if (arc->to->seen != search) {
                arc->to->seen = search;
                arc->to->waiting = waiting;
                waiting = arc->to;
            }
        }
    }
    return false;
}

static bool named(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_PATH && !e->as.path.base;
}

static bool bare_string(const nmf_ast_expr_t *e, nmf_text_t *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_STRING ||
        !e->as.value->as.text.size)
        return false;
    *out = e->as.value->as.text;
    return true;
}

/* The lane `child.lane[...]` selects; empty for a plain name. */
static nmf_text_t lane(const nmf_ast_expr_t *e)
{
    return e->as.path.count && e->as.path.postfix[0].kind == NMF_POSTFIX_PORT
               ? e->as.path.postfix[0].as.port.lane.text : (nmf_text_t){0};
}

/* The child or pulse one end of a link names; NULL for a parameter. */
static point_t *pulse(flow_t *f, const nmf_ast_expr_t *e)
{
    nmf_text_t name;
    if (bare_string(e, &name))
        return nmf_set_find(&f->pulses, nmf_hash_text(name), &name) ? point(f, name) : NULL;
    if (!named(e))
        return NULL;
    name = e->as.path.name.text;
    const nmf_text_t side = lane(e);
    if (nmf_text_is(side, "in") || nmf_text_is(side, "out") ||
        (!e->as.path.count && nmf_set_find(&f->pulses, nmf_hash_text(name), &name)))
        return point(f, name);
    return NULL;
}

/* An event starts `to`: `x.out[0]`, `Start` or any(...) and all(...) of such. */
static void event(flow_t *f, const nmf_ast_expr_t *e, point_t *to)
{
    if (named(e) && e->as.path.count == 1 && e->as.path.postfix[0].kind == NMF_POSTFIX_CALL) {
        /* Only pulse combinators have pulse arguments. A message name or
         * an edge sample cannot create a return path through this graph. */
        if (!nmf_text_is(e->as.path.name.text, "any") && !nmf_text_is(e->as.path.name.text, "all"))
            return;
        const nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
        for (size_t i = 0; i < args.count; i++)
            event(f, args.items[i].value, to);
    } else
        join(f, pulse(f, e), to);
}

/* The native node whose pins an expression shows, which the statement
 * starts: `test.pin[0] < test.pin[1]`. */
static point_t *shown(flow_t *f, const nmf_ast_expr_t *e)
{
    if (!e)
        return NULL;
    if (e->kind == NMF_EXPR_UNARY)
        return shown(f, e->as.unary.operand);
    if (e->kind == NMF_EXPR_BINARY) {
        point_t *left = shown(f, e->as.binary.left);
        return left ? left : shown(f, e->as.binary.right);
    }
    if (!named(e))
        return NULL;
    if (nmf_text_is(lane(e), "pin"))
        return point(f, e->as.path.name.text);
    const nmf_ast_postfix_t *call = e->as.path.count ? &e->as.path.postfix[e->as.path.count - 1] : NULL;
    if (call && call->kind == NMF_POSTFIX_CALL)
        for (size_t i = 0; i < call->as.call.count; i++) {
            point_t *p = shown(f, call->as.call.items[i].value);
            if (p)
                return p;
        }
    return NULL;
}

/* The node a statement's value runs on, which goes on from there; the
 * statement itself where the behavior computes the value. */
static point_t *computed(flow_t *f, point_t *from, const nmf_ast_expr_t *value, const nmf_ast_expr_t *via)
{
    point_t *node = named(via) ? point(f, via->as.path.name.text) : shown(f, value);
    if (!node)
        return from;
    join(f, from, node);
    return node;
}

static void body(flow_t *f, point_t *from, nmf_ast_block_t block)
{
    for (size_t i = 0; i < block.count && !f->st->failed; i++) {
        const nmf_ast_stmt_t *s = block.items[i];
        point_t *after = from;
        switch (s->kind) {
        case NMF_STMT_EMIT: {
            nmf_text_t target;
            if (named(s->as.emit))
                target = s->as.emit->as.path.name.text;
            else if (!bare_string(s->as.emit, &target))
                break;
            after = point(f, target);
            join(f, from, after);
            if (s->loops)
                marked(f, from, after, s->span);
            break;
        }
        case NMF_STMT_ASSIGN:
            after = computed(f, from, s->as.assign.value, s->as.assign.via);
            break;
        case NMF_STMT_IF:
            after = computed(f, from, s->as.branch.condition, s->as.branch.via);
            body(f, after, s->as.branch.then);
            body(f, after, s->as.branch.otherwise);
            break;
        case NMF_STMT_CASE:
            after = computed(f, from, s->as.select.value, s->as.select.via);
            for (size_t k = 0; k < s->as.select.arm_count; k++)
                body(f, after, s->as.select.arms[k].body);
            body(f, after, s->as.select.fallback);
            break;
        case NMF_STMT_IF_LET:
            body(f, from, s->as.if_let.then);
            body(f, from, s->as.if_let.otherwise);
            break;
        case NMF_STMT_UPDATE:
            body(f, from, s->as.update);
            break;
        case NMF_STMT_FOR:
            body(f, from, s->as.loop.body);
            break;
        default:
            break;
        }
        for (size_t k = 0; k < s->then_count; k++)
            body(f, after, s->thens[k].body);
    }
}

static void lifecycle_pulse(flow_t *f, nmf_ast_name_t name)
{
    if (name.text.size)
        join(f, point(f, name.text), f->behavior);
}

/* Bound documents check marks before ordinary flow lowering. Include
 * bare child names and every segment, including choice branches. */
static point_t *flow_point(flow_t *f, const nmf_ast_expr_t *e)
{
    return named(e) ? point(f, e->as.path.name.text) : pulse(f, e);
}

static void forward(flow_t *f, const nmf_ast_item_t *v)
{
    const nmf_ast_route_t *path;
    for (size_t r = 0; (path = nmf_ast_flow_route(v, r)); ++r) {
        const nmf_ast_expr_t *src = v->as.flow.source;
        for (size_t k = 0; k < path->count; ++k) {
            const nmf_ast_expr_t *dst = path->steps[k];
            bool many = src->kind == NMF_EXPR_LIST, list = dst->kind == NMF_EXPR_LIST;
            for (size_t i = 0; i < (many ? src->as.list.count : 1); ++i) {
                point_t *from = flow_point(f, many ? src->as.list.items[i] : src);
                for (size_t j = 0; j < (list ? dst->as.list.count : 1); ++j) {
                    point_t *to = flow_point(f, list ? dst->as.list.items[j] : dst);
                    join(f, from, to);
                    if (v->as.flow.loops)
                        marked(f, from, to, v->span);
                }
            }
            src = dst;
        }
    }
}

static void flows(flow_t *f, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count && !f->st->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->origin)
            f->st->source = v->origin;
        switch (v->kind) {
        case NMF_ITEM_FLOW:
            forward(f, v);
            break;
        case NMF_ITEM_CONNECT: {
            point_t *from = pulse(f, v->as.connect.from), *to = pulse(f, v->as.connect.to);
            join(f, from, to);
            if (v->as.connect.loops ||
                (v->as.connect.delays && nmf_ast_record_field(v->as.connect.delays, "loops")))
                marked(f, from, to, v->span);
            break;
        }
        case NMF_ITEM_HANDLER:
            event(f, v->as.handler.event, f->behavior);
            body(f, f->behavior, v->as.handler.body);
            break;
        case NMF_ITEM_LIFECYCLE:
            lifecycle_pulse(f, v->as.lifecycle.start);
            lifecycle_pulse(f, v->as.lifecycle.stop);
            break;
        case NMF_ITEM_TIMER:
            body(f, f->behavior, v->as.timer.body);
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            body(f, f->behavior, v->as.body);
            break;
        case NMF_ITEM_FSM:
            flows(f, v->as.fsm.items);
            break;
        case NMF_ITEM_STATE:
            flows(f, v->as.graph.items);
            break;
        default:
            break;
        }
    }
}

/* Whether a graph holds a mark, in itself or in a graph inside it. */
static bool has_mark(nmf_ast_items_t items);

static bool block_mark(nmf_ast_block_t block)
{
    for (size_t i = 0; i < block.count; i++) {
        const nmf_ast_stmt_t *s = block.items[i];
        bool found = s->loops;
        switch (s->kind) {
        case NMF_STMT_IF:
            found = found || block_mark(s->as.branch.then) || block_mark(s->as.branch.otherwise);
            break;
        case NMF_STMT_CASE:
            for (size_t k = 0; !found && k < s->as.select.arm_count; k++)
                found = block_mark(s->as.select.arms[k].body);
            found = found || block_mark(s->as.select.fallback);
            break;
        case NMF_STMT_IF_LET:
            found = found || block_mark(s->as.if_let.then) || block_mark(s->as.if_let.otherwise);
            break;
        case NMF_STMT_UPDATE:
            found = found || block_mark(s->as.update);
            break;
        case NMF_STMT_FOR:
            found = found || block_mark(s->as.loop.body);
            break;
        default:
            break;
        }
        for (size_t k = 0; !found && k < s->then_count; k++)
            found = block_mark(s->thens[k].body);
        if (found)
            return true;
    }
    return false;
}

static bool has_mark(nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        switch (v->kind) {
        case NMF_ITEM_FLOW:
            if (v->as.flow.loops)
                return true;
            break;
        case NMF_ITEM_CONNECT:
            if (v->as.connect.loops ||
                (v->as.connect.delays && nmf_ast_record_field(v->as.connect.delays, "loops")))
                return true;
            break;
        case NMF_ITEM_HANDLER:
            if (block_mark(v->as.handler.body))
                return true;
            break;
        case NMF_ITEM_TIMER:
            if (block_mark(v->as.timer.body))
                return true;
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            if (block_mark(v->as.body))
                return true;
            break;
        case NMF_ITEM_FSM:
            if (has_mark(v->as.fsm.items))
                return true;
            break;
        case NMF_ITEM_STATE:
        case NMF_ITEM_GRAPH:
            if (has_mark(v->as.graph.items))
                return true;
            break;
        default:
            break;
        }
    }
    return false;
}

void nmf_static_loops(nmf_static_t *st, nmf_ast_items_t items, bool returns)
{
    if (st->failed || !has_mark(items))
        return;
    const nmf_source_t *original = st->source;
    flow_t f = {.st = st,
                .points = {.arena = st->arena, .same = nmf_set_same_text},
                .pulses = {.arena = st->arena, .same = nmf_set_same_text}};
    f.last = &f.marks;
    f.behavior = nmf_static_alloc(st, sizeof(*f.behavior));
    point_t *around = nmf_static_alloc(st, sizeof(*around));
    if (!f.behavior || !around)
        return;
    for (size_t i = 0; i < items.count && !st->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        const bool port = v->kind == NMF_ITEM_PORT && v->as.port.pulse;
        const nmf_ast_name_t *name = nmf_ast_item_name(v);
        if (!name || !name->text.size || (!port && v->kind != NMF_ITEM_PULSE && v->kind != NMF_ITEM_REF))
            continue;
        if (v->kind != NMF_ITEM_REF && !nmf_set_add(&f.pulses, nmf_hash_text(name->text), &name->text))
            nmf_static_out_of_memory(st);
        /* What is around the graph may lead from its outputs back to its
         * inputs, and a saved document from any part of it to any other. */
        if (v->kind == NMF_ITEM_REF || (port && returns && v->as.port.lane == NMF_PORT_OUT))
            join(&f, point(&f, name->text), around);
        if (v->kind == NMF_ITEM_REF || (port && returns && v->as.port.lane == NMF_PORT_IN))
            join(&f, around, point(&f, name->text));
    }
    flows(&f, items);
    for (const mark_t *m = f.marks; m && !st->failed; m = m->next)
        if (m->to != m->from && !leads(&f, m->to, m->from)) {
            st->source = m->source;
            nmf_static_fail(st, m->span, "loops marks a loop, but nothing '%s' starts leads back here",
                            m->to->name.data);
        }
    for (size_t i = 0; i < items.count && !st->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_GRAPH || !has_mark(v->as.graph.items))
            continue;
        point_t *child = point(&f, v->as.graph.name.text);
        nmf_static_loops(st, v->as.graph.items, child && leads(&f, child, child));
    }
    st->source = original;
}
