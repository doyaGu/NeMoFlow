#include "dependency_graph.h"
#include "../model/set.h"

#include <stdlib.h>
#include <string.h>

bool nmf_dependency_graph_add(nmf_dependency_graph_t *g, size_t from, size_t to, nmf_build_site_t site)
{
    if (g->count == g->capacity) {
        if (g->capacity > SIZE_MAX / 2 / sizeof(*g->edges))
            return false;
        size_t capacity = g->capacity ? g->capacity * 2 : 32;
        nmf_dependency_edge_t *edges = realloc(g->edges, capacity * sizeof(*edges));
        if (!edges)
            return false;
        g->edges = edges;
        g->capacity = capacity;
    }
    g->edges[g->count++] = (nmf_dependency_edge_t){from, to, site};
    return true;
}

void nmf_dependency_graph_release(nmf_dependency_graph_t *g)
{
    free(g->edges);
    *g = (nmf_dependency_graph_t){0};
}

typedef struct edge_ids {
    uint32_t from, to;
} edge_ids_t;

static bool same_ids(const void *a, const void *b)
{
    const edge_ids_t *x = a, *y = b;
    return x->from == y->from && x->to == y->to;
}

static uint64_t edge_hash(edge_ids_t key)
{
    return nmf_hash_done(nmf_hash_bytes(nmf_hash_u32(key.from), &key.to, sizeof(key.to)));
}

nmf_status_t nmf_dependency_graph_cycle_delta(const nmf_dependency_graph_t *before, const void *old_vertices,
                                              const nmf_dependency_graph_t *after, const void *new_vertices,
                                              nmf_dependency_id_fn id, nmf_dependency_component_fn prove,
                                              nmf_dependency_cycle_fn visit, void *user)
{
    if (!after->count)
        return NMF_OK;
    nmf_set_t old = {.same = same_ids};
    edge_ids_t *keys = before->count ? calloc(before->count, sizeof(*keys)) : NULL;
    bool *added = calloc(after->count, sizeof(*added));
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if ((before->count && !keys) || !added)
        goto done;
    for (size_t i = 0; i < before->count; i++) {
        const nmf_dependency_edge_t *edge = &before->edges[i];
        keys[i] = (edge_ids_t){id(old_vertices, edge->from), id(old_vertices, edge->to)};
        if (!nmf_set_add(&old, edge_hash(keys[i]), &keys[i]))
            goto done;
    }
    for (size_t i = 0; i < after->count; i++) {
        const nmf_dependency_edge_t *edge = &after->edges[i];
        const edge_ids_t key = {id(new_vertices, edge->from), id(new_vertices, edge->to)};
        added[i] = !nmf_set_find(&old, edge_hash(key), &key);
    }
    status = nmf_dependency_graph_new_cycle(after, added, prove, visit, user);
done:
    nmf_set_release(&old);
    free(added);
    free(keys);
    return status;
}

typedef struct data_vertex {
    size_t next, on_path;
    enum { UNVISITED, ACTIVE, DONE } mark;
} data_vertex_t;

/* One-based adjacency indexes leave zero as the end of a list. */
static void adjacency(const nmf_dependency_graph_t *g, bool reverse, size_t *head, size_t *next)
{
    for (size_t i = 0; i < g->count; i++) {
        const nmf_dependency_edge_t *edge = &g->edges[i];
        size_t vertex = reverse ? edge->to : edge->from;
        next[i] = head[vertex];
        head[vertex] = i + 1;
    }
}

nmf_status_t nmf_dependency_graph_cycles(const nmf_dependency_graph_t *g, nmf_dependency_cycle_fn visit, void *user)
{
    if (!g->count)
        return NMF_OK;
    data_vertex_t *vertices = calloc(g->vertices, sizeof(*vertices));
    size_t *next = calloc(g->count, sizeof(*next));
    size_t *path = calloc(g->vertices, sizeof(*path));
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if (!vertices || !next || !path)
        goto done;

    for (size_t i = 0; i < g->count; i++) {
        data_vertex_t *v = &vertices[g->edges[i].from];
        next[i] = v->next;
        v->next = i + 1;
    }
    status = NMF_OK;
    for (size_t i = 0; i < g->vertices && status == NMF_OK; i++) {
        if (!vertices[i].next || vertices[i].mark != UNVISITED)
            continue;
        vertices[i].mark = ACTIVE;
        path[0] = i;
        size_t depth = 1;
        while (depth) {
            data_vertex_t *v = &vertices[path[depth - 1]];
            if (!v->next) {
                v->mark = DONE;
                depth--;
                continue;
            }
            const size_t index = v->next - 1;
            v->next = next[index];
            const nmf_dependency_edge_t *edge = &g->edges[index];
            data_vertex_t *to = &vertices[edge->to];
            if (to->mark == ACTIVE) {
                status = visit(user, path + to->on_path, depth - to->on_path, edge);
                if (status != NMF_OK)
                    break;
            }
            if (to->mark == UNVISITED) {
                to->mark = ACTIVE;
                to->on_path = depth;
                path[depth++] = edge->to;
            }
        }
    }
done:
    free(path);
    free(next);
    free(vertices);
    return status;
}

/* Iterative depth-first finish order for the first pass of Kosaraju's algorithm. */
static void finish_order(const nmf_dependency_graph_t *g, size_t *cursor, const size_t *next,
                          size_t *order, size_t *stack, size_t *seen)
{
    size_t finished = 0;
    for (size_t root = 0; root < g->vertices; root++) {
        if (seen[root])
            continue;
        size_t depth = 1;
        stack[0] = root;
        seen[root] = 1;
        while (depth) {
            size_t at = stack[depth - 1];
            size_t link = cursor[at];
            if (!link) {
                order[finished++] = at;
                depth--;
                continue;
            }
            cursor[at] = next[link - 1];
            size_t to = g->edges[link - 1].to;
            if (!seen[to]) {
                seen[to] = 1;
                stack[depth++] = to;
            }
        }
    }
}

static void assign_components(const nmf_dependency_graph_t *g, const size_t *reverse_head,
                               const size_t *reverse_next, const size_t *order, size_t *stack,
                               size_t *component)
{
    memset(component, 0, g->vertices * sizeof(*component));
    for (size_t i = g->vertices; i > 0; i--) {
        size_t root = order[i - 1];
        if (component[root])
            continue;
        size_t depth = 1;
        stack[0] = root;
        component[root] = i;
        while (depth) {
            size_t at = stack[--depth];
            for (size_t link = reverse_head[at]; link; link = reverse_next[link - 1]) {
                size_t from = g->edges[link - 1].from;
                if (!component[from]) {
                    component[from] = i;
                    stack[depth++] = from;
                }
            }
        }
    }
}

static void strong_components(const nmf_dependency_graph_t *g, size_t *head, size_t *next,
                              size_t *cursor, size_t *reverse_next, size_t *order,
                              size_t *stack, size_t *component)
{
    adjacency(g, false, head, next);
    memcpy(cursor, head, g->vertices * sizeof(*cursor));
    finish_order(g, cursor, next, order, stack, component);
    /* The first traversal exhausted every cursor. Reuse it as reverse heads. */
    adjacency(g, true, cursor, reverse_next);
    assign_components(g, cursor, reverse_next, order, stack, component);
}

nmf_status_t nmf_dependency_graph_ranks(const nmf_dependency_graph_t *g, size_t *ranks)
{
    size_t n = g->vertices;
    if (n)
        memset(ranks, 0, n * sizeof(*ranks));
    if (!g->count)
        return NMF_OK;

    size_t *head = calloc(n, sizeof(*head));
    size_t *next = calloc(g->count, sizeof(*next));
    size_t *cursor = calloc(n, sizeof(*cursor));
    size_t *reverse_next = calloc(g->count, sizeof(*reverse_next));
    size_t *order = calloc(n, sizeof(*order));
    size_t *stack = calloc(n, sizeof(*stack));
    size_t *component = calloc(n, sizeof(*component));
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if (!head || !next || !cursor || !reverse_next || !order || !stack || !component)
        goto done;

    strong_components(g, head, next, cursor, reverse_next, order, stack, component);
    /* The DFS workspace can now hold the component's members and rank. */
    memset(cursor, 0, n * sizeof(*cursor));
    memset(order, 0, n * sizeof(*order));
    for (size_t v = 0; v < n; v++) {
        size_t c = component[v] - 1;
        stack[v] = cursor[c];
        cursor[c] = v + 1;
    }
    /* Components are numbered by descending finish time, so edges between
     * components point from higher component IDs to lower ones. */
    for (size_t i = n; i > 0; i--) {
        size_t c = i - 1, child_rank = order[c] + 1;
        for (size_t member = cursor[c]; member; member = stack[member - 1]) {
            size_t v = member - 1;
            ranks[v] = order[c];
            for (size_t link = head[v]; link; link = next[link - 1]) {
                size_t to = component[g->edges[link - 1].to] - 1;
                if (to != c && order[to] < child_rank)
                    order[to] = child_rank;
            }
        }
    }
    status = NMF_OK;
done:
    free(component);
    free(stack);
    free(order);
    free(reverse_next);
    free(cursor);
    free(next);
    free(head);
    return status;
}

/* The endpoints share a component, so following its edges reaches the
 * source of the added edge. Use a shortest path for the diagnostic. */
static size_t cycle_path(const nmf_dependency_graph_t *g, const nmf_dependency_edge_t *closing,
                         const size_t *head, const size_t *next, const size_t *component,
                         size_t *queue, size_t *previous, size_t *path)
{
    memset(previous, 0, g->vertices * sizeof(*previous));
    previous[closing->to] = closing->to + 1;
    queue[0] = closing->to;
    size_t count = 1;
    for (size_t i = 0; i < count && !previous[closing->from]; i++) {
        size_t at = queue[i];
        for (size_t link = head[at]; link; link = next[link - 1]) {
            size_t to = g->edges[link - 1].to;
            if (!previous[to] && component[to] == component[at]) {
                previous[to] = at + 1;
                queue[count++] = to;
            }
        }
    }
    size_t start = g->vertices;
    for (size_t at = closing->from;; at = previous[at] - 1) {
        path[--start] = at;
        if (at == closing->to)
            return start;
    }
}

nmf_status_t nmf_dependency_graph_new_cycle(const nmf_dependency_graph_t *g, const bool *added,
                                       nmf_dependency_component_fn prove, nmf_dependency_cycle_fn visit,
                                       void *user)
{
    size_t first = 0;
    while (first < g->count && !added[first])
        first++;
    if (first == g->count)
        return NMF_OK;

    size_t *head = calloc(g->vertices, sizeof(*head));
    size_t *next = calloc(g->count, sizeof(*next));
    size_t *cursor = calloc(g->vertices, sizeof(*cursor));
    size_t *reverse_next = calloc(g->count, sizeof(*reverse_next));
    size_t *order = calloc(g->vertices, sizeof(*order));
    size_t *stack = calloc(g->vertices, sizeof(*stack));
    size_t *component = calloc(g->vertices, sizeof(*component));
    size_t *members = prove ? calloc(g->vertices, sizeof(*members)) : NULL;
    size_t *next_member = prove ? calloc(g->vertices, sizeof(*next_member)) : NULL;
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if (!head || !next || !cursor || !reverse_next || !order || !stack || !component ||
        (prove && (!members || !next_member)))
        goto done;

    strong_components(g, head, next, cursor, reverse_next, order, stack, component);
    if (prove) {
        for (size_t i = 0; i < g->vertices; i++) {
            size_t *first_member = &members[component[i] - 1];
            next_member[i] = *first_member;
            *first_member = i + 1;
        }
    }

    status = NMF_OK;
    for (size_t i = first; i < g->count; i++) {
        const nmf_dependency_edge_t *edge = &g->edges[i];
        if (added[i] && component[edge->from] == component[edge->to]) {
            if (prove) {
                size_t *first_member = &members[component[edge->from] - 1];
                if (!*first_member)
                    continue;
                size_t count = 0;
                for (size_t member = *first_member; member; member = next_member[member - 1])
                    stack[count++] = member - 1;
                bool proved = false;
                status = prove(user, stack, count, &proved);
                if (status != NMF_OK)
                    break;
                if (proved) {
                    *first_member = 0;
                    continue;
                }
            }
            size_t start = cycle_path(g, edge, head, next, component, stack, cursor, order);
            status = visit(user, order + start, g->vertices - start, edge);
            break;
        }
    }
done:
    free(next_member);
    free(members);
    free(component);
    free(stack);
    free(order);
    free(reverse_next);
    free(cursor);
    free(next);
    free(head);
    return status;
}
