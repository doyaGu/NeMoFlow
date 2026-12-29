/* The graph of blocks: which block's body instantiates which, and what each
 * block's text uses from outside it (§3.16.2). The items of every scope
 * inside a block body are read once, with the bodies around them; the graph
 * is then cut into strongly connected components, which decide recursion and
 * what a block without identity would bring into one with identity. */
#include "block_graph.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* What would let a body see a document: a declaration, a call that names
 * saved data, or one of its file's externs. */
typedef struct offence {
    enum { CLEAN, DECLARES, CALLS, USES } what;
    const char *word; /* DECLARES: the declaration; USES: the extern's kind. */
    nmf_text_t name;  /* CALLS: the call; USES: the extern. */
    nmf_span_t span;
} offence_t;

/* The declarations that belong to a document, by what a diagnostic calls
 * them; the externs among them are also what a body may not use. */
static const struct {
    nmf_item_kind_t kind;
    const char *word;
} foreign_items[] = {
    {NMF_ITEM_EXTERN_OBJECT, "an extern object"},
    {NMF_ITEM_EXTERN_ARRAY, "an extern array"},
    {NMF_ITEM_GENERATED, "a generated region"},
    {NMF_ITEM_CLOCK_WAVE, "a clock wave"},
};

static const char *foreign_word(nmf_item_kind_t kind)
{
    for (size_t i = 0; i < sizeof(foreign_items) / sizeof(*foreign_items); i++)
        if (foreign_items[i].kind == kind)
            return foreign_items[i].word;
    return NULL;
}

static void offence_text(nmf_buffer_t *b, const offence_t *o)
{
    if (o->what == DECLARES)
        nmf_printf(b, "declare %s", o->word);
    else if (o->what == CALLS)
        nmf_printf(b, "name a saved object with %s(...)", o->name.data);
    else
        nmf_printf(b, "use '%s', %s of its file", o->name.data, o->word);
}

/* A compile-time value a block's text uses from outside its body: the
 * outermost one, which tells whether any of them is outside another body. */
typedef struct free_value {
    size_t scope; /* NMF_NO_SCOPE for none. */
    nmf_text_t name;
    nmf_span_t span;
    size_t block; /* The block whose text uses it. */
} free_value_t;

/* A block in the graph of blocks; nodes are numbered like the blocks. */
typedef struct node {
    size_t *edges; /* The blocks with a body its own items instantiate. */
    size_t edge_count, edge_capacity;
    offence_t offence; /* The first in its text, blocks in place included. */
    free_value_t own;  /* From its text. */
    free_value_t free; /* From its text or what it instantiates. */
    size_t culprit;    /* The block whose offence it would bring in; NMF_NO_BLOCK for none. */
    size_t index, low; /* Tarjan's numbers; index zero is not yet visited. */
    bool on_stack;
} node_t;

typedef struct graph {
    nmf_static_t *st;
    const nmf_sources_t *sources;
    const nmf_blocks_t *blocks;
    const nmf_scopes_t *scopes;
    node_t *nodes;
    bool failed; /* Memory ran out. */

    /* Reading. */
    const nmf_ast_search_t *search;
    size_t scope;      /* Whose items are read. */
    bool flow_handler;
    bool runtime;      /* The item read runs: its names mean what behavior code sees. */
    nmf_set_t skipped; /* References that are none: argument keys, ends of connections. */
    nmf_text_t *locals; /* Names statements brought in, innermost last. */
    size_t local_count, local_capacity;
    size_t *opened; /* Where each open block of statements starts in `locals`. */
    size_t open_count, open_capacity;

    /* Cutting into components. */
    size_t *stack;
    size_t depth, counter;
} graph_t;

static const nmf_scope_t *scope_at(const graph_t *g, size_t scope)
{
    return &g->scopes->items[scope];
}
static const nmf_block_t *block_at(const graph_t *g, size_t block)
{
    return &g->blocks->items[block];
}
/* The nearest block body from `scope` outward; NMF_NO_SCOPE for none. */
static size_t body_around(const graph_t *g, size_t scope)
{
    while (scope != NMF_NO_SCOPE && scope_at(g, scope)->block == NMF_NO_BLOCK)
        scope = scope_at(g, scope)->parent;
    return scope;
}
/* The next block body out from a body. */
static size_t body_outside(const graph_t *g, size_t body)
{
    return body_around(g, scope_at(g, body)->parent);
}

static bool reserve(graph_t *g, void **items, size_t count, size_t *capacity, size_t size)
{
    if (count < *capacity)
        return true;
    size_t next = *capacity ? *capacity * 2 : 8;
    void *grown = realloc(*items, next * size);
    if (!grown) {
        g->failed = true;
        return false;
    }
    *items = grown;
    *capacity = next;
    return true;
}

/* ---- Reading ----------------------------------------------------------- */

static void add_edge(graph_t *g, size_t from, size_t to)
{
    node_t *n = &g->nodes[from];
    if (reserve(g, (void **)&n->edges, n->edge_count, &n->edge_capacity, sizeof(*n->edges)))
        n->edges[n->edge_count++] = to;
}

/* Every block whose body holds what is read sees this in its text. */
static void note(graph_t *g, offence_t o)
{
    for (size_t body = body_around(g, g->scope); body != NMF_NO_SCOPE;
         body = body_outside(g, body)) {
        node_t *n = &g->nodes[scope_at(g, body)->block];
        if (n->offence.what == CLEAN)
            n->offence = o;
    }
}
static void keep_outermost(const graph_t *g, free_value_t *kept, free_value_t found)
{
    if (kept->scope == NMF_NO_SCOPE ||
        scope_at(g, found.scope)->depth < scope_at(g, kept->scope)->depth)
        *kept = found;
}

/* Keys of named arguments name parameters, not anything around. */
static void skip(graph_t *g, const nmf_ast_expr_t *e)
{
    if (e && !nmf_set_add(&g->skipped, nmf_hash_pointer(e), e))
        g->failed = true;
}
static void skip_keys(graph_t *g, nmf_ast_arguments_t arguments)
{
    for (size_t i = 0; i < arguments.count; i++)
        skip(g, arguments.items[i].key);
}

static void open_statements(bool open, void *user)
{
    graph_t *g = user;
    if (!open)
        g->local_count = g->opened[--g->open_count];
    else if (reserve(g, (void **)&g->opened, g->open_count, &g->open_capacity, sizeof(*g->opened)))
        g->opened[g->open_count++] = g->local_count;
}
static void bring_in(const nmf_ast_name_t *name, void *user)
{
    graph_t *g = user;
    if (reserve(g, (void **)&g->locals, g->local_count, &g->local_capacity, sizeof(*g->locals)))
        g->locals[g->local_count++] = name->text;
}
static bool brought_in(const graph_t *g, nmf_text_t name)
{
    for (size_t i = g->local_count; i; i--)
        if (nmf_text_equal(g->locals[i - 1], name))
            return true;
    return false;
}

/* Pulse names are structural, independent of the arguments that will
 * instantiate a block. Check them in the definition, even if unused.
 * The behavior checker resolves sibling port indices at the use site. */
static const nmf_dependency_t *pulse_formal(graph_t *g, nmf_text_t name)
{
    size_t body = body_around(g, g->scope);
    if (body == NMF_NO_SCOPE)
        return NULL;
    const nmf_ast_root_t *r = block_at(g, scope_at(g, body)->block)->declaration->root;
    for (size_t i = 0; r->flat && i < r->as.block.parameter_count; ++i) {
        const nmf_dependency_t *d = r->as.block.parameters[i].dependency;
        if (d && (d->kind == NMF_DEP_SOURCE || d->kind == NMF_DEP_SINK) &&
            nmf_text_equal(name, d->name.text))
            return d;
    }
    return NULL;
}

static bool missing_pulse(graph_t *g, const nmf_ast_expr_t *e, bool event, bool input)
{
    nmf_text_t name;
    if (e->kind == NMF_EXPR_VALUE)
        name = e->as.value->as.text;
    else {
        name = e->as.path.name.text;
        if (event && (nmf_text_is(name, "any") || nmf_text_is(name, "all")) &&
            nmf_ast_callee(e).data) {
            nmf_ast_arguments_t args = e->as.path.postfix->as.call;
            for (size_t i = 0; i < args.count; ++i)
                if (missing_pulse(g, args.items[i].value, false, true))
                    return true;
            return false;
        }
        if (event && (nmf_ast_callee(e).data ||
                      (!e->as.path.count && nmf_text_is(name, "frame")) ||
                      (e->as.path.count == 1 && nmf_text_is(name, "lifecycle") &&
                       e->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER)))
            return false;
    }
    const nmf_ast_item_t *item = nmf_scopes_declaration(g->scopes, g->scope, name);
    bool path = e->kind == NMF_EXPR_PATH && e->as.path.count;
    const nmf_dependency_t *pulse = pulse_formal(g, name);
    if (!path && pulse && pulse->kind == (input ? NMF_DEP_SOURCE : NMF_DEP_SINK))
        return false;
    /* A native flow action may use a child's unique pulse by its
     * instance name. Resolve the actual lane and arity at expansion. */
    if (item && !path && g->flow_handler && (item->kind == NMF_ITEM_NODE || item->kind == NMF_ITEM_GRAPH))
        return false;
    if (item && (path ? (item->kind == NMF_ITEM_NODE || item->kind == NMF_ITEM_GRAPH ||
                         item->kind == NMF_ITEM_GENERATE)
                      : (item->kind == NMF_ITEM_PULSE ||
                         (item->kind == NMF_ITEM_PORT && item->as.port.pulse &&
                          item->as.port.lane == (input ? NMF_PORT_IN : NMF_PORT_OUT)))))
        return false;
    g->st->source = nmf_sources_text(g->sources, scope_at(g, g->scope)->unit);
    nmf_static_fail(g->st, e->span, "Unknown pulse or child '%s' in block", name.data);
    return true;
}

/* The head of a structural endpoint is lexical even when a later
 * subscript depends on an instance argument. Do not instantiate a template
 * or enter a possibly empty generator just to look up that declaration. */
static bool scan_endpoint(graph_t *g, const nmf_ast_expr_t *e, bool source, bool terminal)
{
    if (e->kind == NMF_EXPR_LIST) {
        for (size_t i = 0; i < e->as.list.count; ++i)
            if (scan_endpoint(g, e->as.list.items[i], source, terminal))
                return true;
        return false;
    }
    skip(g, e);
    nmf_text_t name;
    if (e->kind == NMF_EXPR_PATH && !e->as.path.base)
        name = e->as.path.name.text;
    else if (!nmf_static_string(e, &name))
        return false; /* Expression shape is diagnosed by expansion. */
    const nmf_dependency_t *d = pulse_formal(g, name);
    if (d) {
        if (terminal && d->kind == (source ? NMF_DEP_SOURCE : NMF_DEP_SINK) &&
            e->kind == NMF_EXPR_PATH && !e->as.path.count)
            return false;
        nmf_static_fail(g->st, e->span, "Invalid pulse direction or selector for '%s'", name.data);
        return true;
    }
    if (nmf_scopes_declares(g->scopes, g->scope, name))
        return false;
    g->st->source = nmf_sources_text(g->sources, scope_at(g, g->scope)->unit);
    nmf_static_fail(g->st, e->span, "'%s' is not declared in this graph", name.data);
    return true;
}

/* An item, before what is written in it. */
static bool scan_item(const nmf_ast_item_t *v, void *user)
{
    graph_t *g = user;
    g->flow_handler = v->kind == NMF_ITEM_HANDLER && v->as.handler.native_flow;
    if (v->kind == NMF_ITEM_HANDLER && missing_pulse(g, v->as.handler.event, true, true))
        return true;
    const char *word = foreign_word(v->kind);
    if (word)
        note(g, (offence_t){.what = DECLARES, .word = word, .span = v->span});
    g->runtime = v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_ENTER ||
                 v->kind == NMF_ITEM_EXIT || v->kind == NMF_ITEM_REG ||
                 v->kind == NMF_ITEM_TIMER;
    if (v->kind == NMF_ITEM_CONNECT) {
        if (scan_endpoint(g, v->as.connect.from, true, true) || scan_endpoint(g, v->as.connect.to, false, true))
            return true;
    } else if (v->kind == NMF_ITEM_FLOW) {
        if (scan_endpoint(g, v->as.flow.source, true, true))
            return true;
        const nmf_ast_route_t *path;
        for (size_t i = 0; (path = nmf_ast_flow_route(v, i)); ++i)
            for (size_t j = 0; j < path->count; ++j)
                if (scan_endpoint(g, path->steps[j], false, j + 1 == path->count))
                    return true;
    } else if (v->kind == NMF_ITEM_EXPOSE) {
        if (scan_endpoint(g, v->as.expose.parameter, true, false))
            return true;
    } else if (v->kind == NMF_ITEM_NODE) {
        size_t target = nmf_scopes_resolve(g->scopes, g->scope, v->as.node.type);
        if (target != NMF_NO_BLOCK && !block_at(g, target)->info.external)
            add_edge(g, scope_at(g, body_around(g, g->scope))->block, target);
        skip_keys(g, v->as.node.arguments);
        if (v->as.node.exact || v->as.node.with_values)
            nmf_ast_search_items(g->search, v->as.node.body); /* Its slots' values. */
    }
    return false;
}

static bool scan_statement(const nmf_ast_stmt_t *s, void *user)
{
    if (s->kind == NMF_STMT_EMIT)
        return missing_pulse(user, s->as.emit, false, false);
    if (s->kind == NMF_STMT_AFTER)
        skip_keys(user, s->as.after.arguments);
    return false;
}

/* A name: a local of behavior code, a declaration of the graph, a
 * compile-time value, or an extern of the file. Compile-time expressions see
 * only the last two. */
static bool scan_expression(const nmf_ast_expr_t *e, void *user)
{
    graph_t *g = user;
    if (e->kind != NMF_EXPR_PATH)
        return false;
    if (nmf_ast_names_saved(e))
        note(g, (offence_t){.what = CALLS, .name = nmf_ast_callee(e), .span = e->span});
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == NMF_POSTFIX_CALL)
            skip_keys(g, e->as.path.postfix[i].as.call);
    /* The word before a call names a function, never a value. */
    nmf_text_t head = e->as.path.name.text;
    if (nmf_ast_callee(e).data || nmf_set_find(&g->skipped, nmf_hash_pointer(e), e) ||
        (g->runtime && (brought_in(g, head) || nmf_scopes_declares(g->scopes, g->scope, head))))
        return false;
    size_t binding = nmf_scopes_find_value(g->scopes, g->scope, head);
    if (binding == NMF_NO_SCOPE) {
        const nmf_ast_item_t *external = nmf_scopes_find_extern(g->scopes, g->scope, head);
        if (external)
            note(g, (offence_t){.what = USES,
                                .word = foreign_word(external->kind),
                                .name = head,
                                .span = e->span});
        return false;
    }
    if (nmf_scopes_is_top(g->scopes, binding))
        return false; /* A constant of the file. */
    for (size_t body = body_around(g, g->scope); body != NMF_NO_SCOPE;
         body = body_outside(g, body)) {
        size_t block = scope_at(g, body)->block;
        if (!nmf_scopes_contains(g->scopes, body, binding))
            keep_outermost(g, &g->nodes[block].own, (free_value_t){binding, head, e->span, block});
    }
    return false;
}

/* ---- Components -------------------------------------------------------- */

static void report_recursion(graph_t *g, const size_t *members, size_t count)
{
    size_t first = SIZE_MAX, second = SIZE_MAX;
    for (size_t i = 0; i < count; i++) {
        if (members[i] < first) {
            second = first;
            first = members[i];
        } else if (members[i] < second)
            second = members[i];
    }
    const nmf_block_t *a = block_at(g, first);
    g->st->source = nmf_sources_text(g->sources, a->declaration->unit);
    if (second != SIZE_MAX)
        nmf_static_fail(g->st, a->declaration->root->name.span,
                        "Block '%s' instantiates itself through '%s'", a->info.name,
                        block_at(g, second)->info.name);
    else
        nmf_static_fail(g->st, a->declaration->root->name.span, "Block '%s' instantiates itself",
                        a->info.name);
}

/* Tarjan's strongly connected components. A component is complete only
 * after every component it reaches, so a block learns here what the blocks
 * without identity it instantiates would bring in. */
static void component(graph_t *g, size_t v)
{
    node_t *nodes = g->nodes;
    nodes[v].index = nodes[v].low = ++g->counter;
    g->stack[g->depth++] = v;
    nodes[v].on_stack = true;
    bool self = false;
    for (size_t i = 0; i < nodes[v].edge_count && !g->st->failed; i++) {
        size_t t = nodes[v].edges[i];
        self |= t == v;
        if (!nodes[t].index) {
            component(g, t);
            if (nodes[t].low < nodes[v].low)
                nodes[v].low = nodes[t].low;
        } else if (nodes[t].on_stack && nodes[t].index < nodes[v].low)
            nodes[v].low = nodes[t].index;
    }
    if (g->st->failed || nodes[v].low != nodes[v].index)
        return;
    size_t bottom = g->depth;
    do
        nodes[g->stack[--bottom]].on_stack = false;
    while (g->stack[bottom] != v);
    size_t count = g->depth - bottom;
    if (count > 1 || self) {
        report_recursion(g, &g->stack[bottom], count);
        return;
    }
    /* A component that is no cycle is one block. */
    node_t *n = &nodes[v];
    size_t body = block_at(g, v)->declaration->body;
    n->free = n->own;
    n->culprit = n->offence.what != CLEAN ? v : NMF_NO_BLOCK;
    for (size_t i = 0; i < n->edge_count; i++) {
        size_t t = n->edges[i];
        if (block_at(g, t)->info.identity)
            continue; /* Closed by itself. */
        if (n->culprit == NMF_NO_BLOCK)
            n->culprit = nodes[t].culprit;
        /* What it uses from around it, unless that is inside this body. */
        free_value_t f = nodes[t].free;
        if (f.scope != NMF_NO_SCOPE && !nmf_scopes_contains(g->scopes, body, f.scope))
            keep_outermost(g, &n->free, f);
    }
    g->depth = bottom;
}

/* ---- Reports ----------------------------------------------------------- */

static void report_closed(graph_t *g, const nmf_block_t *block, const nmf_block_t *culprit,
                          const offence_t *offence)
{
    nmf_buffer_t text = {0};
    offence_text(&text, offence);
    const char *what = text.data ? text.data : "see a document";
    g->st->source = nmf_sources_text(g->sources, block->declaration->unit);
    if (culprit != block)
        nmf_static_fail(g->st, block->declaration->root->name.span,
                        "Block '%s' is not closed: block '%s', which it instantiates, would %s "
                        "inside it",
                        block->info.name, culprit->info.name, what);
    else
        nmf_static_fail(g->st, offence->span, "A block with identity is closed: it cannot %s",
                        what);
    free(text.data);
}

static void report_free(graph_t *g, const nmf_block_t *block, const free_value_t *f)
{
    const nmf_block_t *user = block_at(g, f->block);
    g->st->source = nmf_sources_text(g->sources, block->declaration->unit);
    if (user == block)
        nmf_static_fail(g->st, f->span,
                        "A block with identity cannot use '%s', a compile-time value of the place "
                        "it is defined in",
                        f->name.data);
    else
        nmf_static_fail(g->st, block->declaration->root->name.span,
                        "Block '%s' depends on where it is defined: block '%s', which it "
                        "instantiates, uses '%s', a compile-time value around it",
                        block->info.name, user->info.name, f->name.data);
}

/* A block with identity: its own text first, then recursion, then what the
 * blocks without identity it instantiates would bring in. */
static void judge(graph_t *g)
{
    const nmf_blocks_t *b = g->blocks;
    for (size_t i = 0; i < b->count && !g->st->failed; i++) {
        const nmf_block_t *block = block_at(g, i);
        if (!block->info.identity || block->info.external)
            continue;
        if (g->nodes[i].offence.what != CLEAN)
            report_closed(g, block, block, &g->nodes[i].offence);
        else if (g->nodes[i].own.scope != NMF_NO_SCOPE)
            report_free(g, block, &g->nodes[i].own);
    }
    for (size_t i = 0; i < b->count && !g->st->failed; i++)
        if (!block_at(g, i)->info.external && !g->nodes[i].index)
            component(g, i);
    for (size_t i = 0; i < b->count && !g->st->failed; i++) {
        const nmf_block_t *block = block_at(g, i);
        const node_t *n = &g->nodes[i];
        if (!block->info.identity || block->info.external)
            continue;
        size_t culprit = NMF_NO_BLOCK;
        for (size_t j = 0; j < n->edge_count && culprit == NMF_NO_BLOCK; j++)
            if (!block_at(g, n->edges[j])->info.identity)
                culprit = g->nodes[n->edges[j]].culprit;
        if (culprit != NMF_NO_BLOCK)
            report_closed(g, block, block_at(g, culprit), &g->nodes[culprit].offence);
        else if (n->free.scope != NMF_NO_SCOPE)
            report_free(g, block, &n->free);
    }
}

bool nmf_block_graph_check(nmf_static_t *st, const nmf_sources_t *sources,
                           const nmf_blocks_t *blocks)
{
    if (!blocks->count)
        return true;
    nmf_ast_search_t search = {.item = scan_item,
                               .statement = scan_statement,
                               .expression = scan_expression,
                               .scope = open_statements,
                               .local = bring_in,
                               .shallow = true};
    graph_t g = {.st = st,
                 .sources = sources,
                 .blocks = blocks,
                 .scopes = &blocks->scopes,
                 .search = &search,
                 .skipped = {.same = nmf_set_same_pointer}};
    search.user = &g;
    g.nodes = calloc(blocks->count, sizeof(*g.nodes));
    g.stack = calloc(blocks->count, sizeof(*g.stack));
    g.failed = !g.nodes || !g.stack;
    for (size_t i = 0; i < blocks->count && !g.failed; i++)
        g.nodes[i] = (node_t){.own = {.scope = NMF_NO_SCOPE},
                              .free = {.scope = NMF_NO_SCOPE},
                              .culprit = NMF_NO_BLOCK};
    /* Every scope inside a block body once. */
    for (size_t scope = 0; scope < g.scopes->count && !g.failed && !st->failed; scope++) {
        const nmf_scope_t *s = scope_at(&g, scope);
        if (!s->items.count || body_around(&g, scope) == NMF_NO_SCOPE)
            continue;
        g.scope = scope;
        nmf_ast_search_items(&search, s->items);
    }
    if (!g.failed && !st->failed)
        judge(&g);
    for (size_t i = 0; g.nodes && i < blocks->count; i++)
        free(g.nodes[i].edges);
    free(g.nodes);
    free(g.stack);
    free(g.locals);
    free(g.opened);
    nmf_set_release(&g.skipped);
    if (g.failed)
        nmf_static_out_of_memory(st);
    return !st->failed;
}
