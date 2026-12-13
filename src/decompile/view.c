/* Behavior graphs as text for reading (view.h). */
#include "view.h"

#include <stdlib.h>
#include <string.h>

typedef struct printer {
    const nmf_view_t *view;
    nmf_buffer_t *out;
    bool *shown;    /* Per node: already written in its graph's flow. */
    size_t *starts; /* Per node: where its links begin in `leaving`. */
    size_t *leaving; /* Link indices grouped by the node they leave, in saved order. */
} printer_t;

static void indent(printer_t *p, unsigned depth)
{
    for (unsigned i = 0; i < depth; ++i)
        nmf_append(p->out, "  ", 2);
}

static const char *named(const char *name)
{
    return name && *name ? name : "(unnamed)";
}

static const char *port(const char *const *names, size_t count, uint32_t index)
{
    return index < count ? named(names[index]) : "?";
}

static void slots(printer_t *p, const nmf_view_slot_t *list, size_t count, bool single)
{
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        if (!list[i].value)
            continue;
        if (!first)
            nmf_append(p->out, ", ", 2);
        first = false;
        if (single)
            nmf_printf(p->out, "%s", list[i].value);
        else
            nmf_printf(p->out, "%s: %s", named(list[i].name), list[i].value);
    }
}

static size_t written(const nmf_view_slot_t *list, size_t count)
{
    size_t n = 0;
    for (size_t i = 0; i < count; ++i)
        n += list[i].value != NULL;
    return n;
}

/* `name(reads) => writes`, or `name: block(...)` when the block is another
 * name; `on input` when the node has inputs to tell apart. */
static void node_line(printer_t *p, size_t index, uint32_t input, bool entered)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    const char *name = named(n->name);
    size_t length = strlen(name);
    bool own_block = n->block && strcmp(n->block, name) &&
                     !(!strncmp(n->block, name, length) && n->block[length] == '[');
    if (!n->block)
        nmf_printf(p->out, "graph %s", name);
    else if (own_block)
        nmf_printf(p->out, "%s: %s", name, n->block);
    else
        nmf_printf(p->out, "%s", n->block && strncmp(n->block, name, length) ? name : n->block);
    if (entered && n->input_count > 1)
        nmf_printf(p->out, " on %s", port(n->inputs, n->input_count, input));
    nmf_append(p->out, "(", 1);
    slots(p, n->reads, n->read_count, false);
    nmf_append(p->out, ")", 1);
    size_t writes = written(n->writes, n->write_count);
    if (writes) {
        nmf_append(p->out, " => ", 4);
        slots(p, n->writes, n->write_count, n->write_count == 1);
    }
    nmf_append(p->out, "\n", 1);
}

/* The links that leave `from` in graph `graph`, from its output `output`
 * (any output when `output` is UINT32_MAX). */
static size_t count_leaving(const printer_t *p, size_t graph, size_t from, uint32_t output)
{
    size_t n = 0;
    for (size_t k = p->starts[from]; k < p->starts[from + 1]; ++k) {
        const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
        n += l->graph == graph && (output == UINT32_MAX || l->output == output);
    }
    return n;
}

static void activate(printer_t *p, size_t graph, const nmf_view_link_t *link, unsigned depth);

/* What a node written at `depth` activates. A node with one link out to a
 * node not written yet goes on at the same depth; branches go below. */
static void follow(printer_t *p, size_t graph, size_t index, unsigned depth)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    size_t total = count_leaving(p, graph, index, UINT32_MAX);
    if (!total)
        return;
    if (total == 1 && n->output_count <= 1) {
        for (size_t k = p->starts[index]; k < p->starts[index + 1]; ++k)
            if (p->view->links[p->leaving[k]].graph == graph)
                activate(p, graph, &p->view->links[p->leaving[k]], depth);
        return;
    }
    for (uint32_t o = 0; o < n->output_count || (!n->output_count && o == 0); ++o) {
        if (!count_leaving(p, graph, index, n->output_count ? o : UINT32_MAX))
            continue;
        unsigned at = depth + 1;
        if (n->output_count > 1) {
            indent(p, depth + 1);
            nmf_printf(p->out, "%s:\n", port(n->outputs, n->output_count, o));
            ++at;
        }
        for (size_t k = p->starts[index]; k < p->starts[index + 1]; ++k) {
            const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
            if (l->graph == graph && (!n->output_count || l->output == o))
                activate(p, graph, l, at);
        }
    }
}

static void activate(printer_t *p, size_t graph, const nmf_view_link_t *link, unsigned depth)
{
    const nmf_view_node_t *g = &p->view->nodes[graph];
    indent(p, depth);
    if (link->delay)
        nmf_printf(p->out, "after %d frame%s: ", (int)link->delay, link->delay == 1 ? "" : "s");
    if (link->to == graph) {
        nmf_printf(p->out, "emit %s\n", port(g->outputs, g->output_count, link->input));
        return;
    }
    const nmf_view_node_t *to = &p->view->nodes[link->to];
    if (p->shown[link->to]) {
        nmf_printf(p->out, "goto %s", named(to->name));
        if (to->input_count > 1)
            nmf_printf(p->out, " on %s", port(to->inputs, to->input_count, link->input));
        nmf_append(p->out, "\n", 1);
        return;
    }
    p->shown[link->to] = true;
    node_line(p, link->to, link->input, true);
    follow(p, graph, link->to, depth);
}

static void ports(printer_t *p, const char *word, const char *const *names, size_t count, bool *first)
{
    if (!count)
        return;
    nmf_printf(p->out, "%s%s ", *first ? " (" : "; ", word);
    for (size_t i = 0; i < count; ++i)
        nmf_printf(p->out, "%s%s", i ? ", " : "", named(names[i]));
    *first = false;
}

static void graph_body(printer_t *p, size_t graph, unsigned depth)
{
    const nmf_view_t *v = p->view;
    const nmf_view_node_t *g = &v->nodes[graph];
    indent(p, depth);
    nmf_printf(p->out, "%s %s", g->parent == NMF_VIEW_NONE ? "script" : "graph", named(g->name));
    if (g->owner)
        nmf_printf(p->out, " on %s", g->owner);
    bool first = true;
    ports(p, "in", g->inputs, g->input_count, &first);
    ports(p, "out", g->outputs, g->output_count, &first);
    nmf_printf(p->out, "%s\n", first ? "" : ")");
    /* Its locals and what its own inputs read, as a node's would be. */
    if (written(g->reads, g->read_count)) {
        indent(p, depth + 1);
        nmf_append(p->out, "reads ", 6);
        slots(p, g->reads, g->read_count, false);
        nmf_append(p->out, "\n", 1);
    }
    for (uint32_t in = 0; in < g->input_count; ++in) {
        if (!count_leaving(p, graph, graph, in))
            continue;
        indent(p, depth + 1);
        nmf_printf(p->out, "on %s:\n", port(g->inputs, g->input_count, in));
        for (size_t k = p->starts[graph]; k < p->starts[graph + 1]; ++k) {
            const nmf_view_link_t *l = &v->links[p->leaving[k]];
            if (l->graph == graph && l->output == in)
                activate(p, graph, l, depth + 2);
        }
    }
    /* What no input of the graph reaches: started some other way. */
    bool header = false;
    for (size_t i = 0; i < v->node_count; ++i) {
        if (v->nodes[i].parent != graph || p->shown[i])
            continue;
        if (!header) {
            indent(p, depth + 1);
            nmf_append(p->out, "not reached from an input:\n", 27);
            header = true;
        }
        p->shown[i] = true;
        indent(p, depth + 2);
        node_line(p, i, 0, false);
        follow(p, graph, i, depth + 2);
    }
    /* The graphs it holds, after the flow that runs them. */
    for (size_t i = 0; i < v->node_count; ++i)
        if (v->nodes[i].parent == graph && !v->nodes[i].block)
            graph_body(p, i, depth + 1);
}

bool nmf_view_print(const nmf_view_t *view, nmf_buffer_t *out)
{
    for (size_t i = 0; i < view->link_count; ++i) {
        const nmf_view_link_t *l = &view->links[i];
        if (l->graph >= view->node_count || l->from >= view->node_count || l->to >= view->node_count)
            return false;
    }
    printer_t p = {.view = view, .out = out};
    p.shown = calloc(view->node_count + 1, sizeof(*p.shown));
    p.starts = calloc(view->node_count + 1, sizeof(*p.starts));
    p.leaving = malloc((view->link_count + 1) * sizeof(*p.leaving));
    size_t *fill = calloc(view->node_count + 1, sizeof(*fill));
    bool ok = p.shown && p.starts && p.leaving && fill;
    if (ok) {
        for (size_t i = 0; i < view->link_count; ++i)
            ++p.starts[view->links[i].from + 1];
        for (size_t i = 0; i < view->node_count; ++i)
            p.starts[i + 1] += p.starts[i];
        for (size_t i = 0; i < view->link_count; ++i) {
            size_t from = view->links[i].from;
            p.leaving[p.starts[from] + fill[from]++] = i;
        }
        nmf_printf(out, "// %s, for reading: this is not NMF source and does not compile.\n",
                   view->title ? view->title : "Behavior graphs");
        for (size_t i = 0; i < view->node_count; ++i)
            if (view->nodes[i].parent == NMF_VIEW_NONE) {
                nmf_append(out, "\n", 1);
                graph_body(&p, i, 0);
            }
        ok = !out->failed;
    }
    free(p.shown);
    free(p.starts);
    free(p.leaving);
    free(fill);
    return ok;
}
