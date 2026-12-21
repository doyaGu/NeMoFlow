/* Behavior graphs as text for reading (view.h). */
#include "view.h"

#include <stdlib.h>
#include <string.h>

typedef struct printer {
    const nmf_view_t *view;
    nmf_buffer_t *out;
    bool *shown;     /* Per node: written in its graph's flow, so a goto can name it. */
    bool *reached;   /* Per node: passed through on the way, written or not. */
    uint32_t *written_on; /* Per node: the input it was first written entered on;
                           * NMF_VIEW_NONE when not written, or not entered. */
    bool *visiting;  /* Per node: a pass or select being followed. */
    bool *joining;   /* Per node: where the branches being written meet, written after them. */
    size_t *arriving; /* Per node: the ways into it, but for a loop's way back. */
    size_t *starts;  /* Per node: where its links begin in `leaving`. */
    size_t *leaving; /* Link indices grouped by the node they leave, in saved order. */
    size_t *entry_starts, *entering; /* The same, by the node they enter. */
    size_t loop;     /* The loop whose body is being written; NMF_VIEW_NONE outside one. */
    size_t steps;    /* The steps being written; NMF_VIEW_NONE outside them. */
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
 * name; `on input` when the node has inputs to tell apart. No line end. */
static void call(printer_t *p, size_t index, uint32_t input, bool entered)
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
}

/* The end of a statement's first line: its node's name when a goto may
 * name it and the statement does not. */
static void line_end(printer_t *p, size_t index)
{
    if (p->arriving[index] > 1)
        nmf_printf(p->out, "  // %s", named(p->view->nodes[index].name));
    nmf_append(p->out, "\n", 1);
}

/* The ways into node `index`, to tell whether a goto may name it: one per
 * link, but a link from a pass or select once for each way into that node,
 * which it runs on for. A loop's own way back is not one. */
static size_t ways_into(printer_t *p, size_t index)
{
    if (p->arriving[index] != SIZE_MAX)
        return p->arriving[index];
    if (p->visiting[index])
        return 2; /* A cycle of passes: entered more than once. */
    p->visiting[index] = true;
    const nmf_view_node_t *n = &p->view->nodes[index];
    size_t ways = 0;
    for (size_t k = p->entry_starts[index]; k < p->entry_starts[index + 1]; ++k) {
        const nmf_view_link_t *l = &p->view->links[p->entering[k]];
        const nmf_view_node_t *from = &p->view->nodes[l->from];
        if (l->to == l->graph || (n->form == NMF_VIEW_LOOP && l->input == n->again))
            continue;
        bool through = l->from != l->graph && (from->form == NMF_VIEW_PASS || from->form == NMF_VIEW_SELECT);
        ways += through ? ways_into(p, l->from) : 1;
    }
    p->visiting[index] = false;
    p->arriving[index] = ways;
    return ways;
}

static void line_start(printer_t *p, unsigned depth, int32_t delay)
{
    indent(p, depth);
    if (delay)
        nmf_printf(p->out, "after %d frame%s: ", (int)delay, delay == 1 ? "" : "s");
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

static void activate(printer_t *p, size_t graph, const nmf_view_link_t *link, unsigned depth, int32_t carried);
static void statement(printer_t *p, size_t graph, size_t index, uint32_t input, bool entered, unsigned depth,
                      int32_t delay);

/* What output `output` of `from` activates (any output when UINT32_MAX),
 * each at `depth`; under `together:` when its links are several, since
 * they all start at once. */
static void branch(printer_t *p, size_t graph, size_t from, uint32_t output, unsigned depth, int32_t carried)
{
    if (count_leaving(p, graph, from, output) > 1) {
        indent(p, depth);
        nmf_append(p->out, "together:\n", 10);
        ++depth;
    }
    for (size_t k = p->starts[from]; k < p->starts[from + 1]; ++k) {
        const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
        if (l->graph == graph && (output == UINT32_MAX || l->output == output))
            activate(p, graph, l, depth, carried);
    }
}

enum { JOIN_ARMS = 64, JOIN_STEPS = 2048 };

typedef struct {
    printer_t *p;
    size_t graph, from, join;
    uint32_t input;
    bool *on_path;
    size_t steps;
} meet_t;

static bool reaches_join(meet_t *m, const nmf_view_link_t *l);

/* Whether every way on from `at` reaches the join: one link per output,
 * without a delay, an exit, a node written already or a way back. */
static bool all_reach(meet_t *m, size_t at)
{
    printer_t *p = m->p;
    const nmf_view_node_t *n = &p->view->nodes[at];
    if (at == m->from || p->shown[at] || p->visiting[at] || p->joining[at] || m->on_path[at] ||
        ++m->steps > JOIN_STEPS || !count_leaving(p, m->graph, at, UINT32_MAX))
        return false;
    m->on_path[at] = true;
    bool ok = true;
    for (uint32_t o = 0; ok && o < n->output_count; ++o) {
        if (n->form == NMF_VIEW_LOOP && o == n->body)
            continue; /* The body comes back to the loop; what follows it goes on. */
        const size_t count = count_leaving(p, m->graph, at, o);
        if (!count)
            continue;
        if (count > 1) {
            ok = false; /* Links that start together would reach it more than once. */
            break;
        }
        for (size_t k = p->starts[at]; ok && k < p->starts[at + 1]; ++k) {
            const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
            if (l->graph == m->graph && l->output == o)
                ok = reaches_join(m, l);
        }
    }
    m->on_path[at] = false;
    return ok;
}

static bool reaches_join(meet_t *m, const nmf_view_link_t *l)
{
    if (l->delay || l->to == m->graph)
        return false;
    if (l->to == m->join)
        return l->input == m->input;
    return all_reach(m, l->to);
}

/* Where the outputs `outputs` of `from` meet: a node that every way on from
 * each of them reaches, on one input, one link at a time,
 * and nothing else first; the nearest such node, as each output's first
 * links reach them. NMF_VIEW_NONE when there is none, or when one of the
 * outputs runs nothing. */
static size_t join_of(printer_t *p, size_t graph, size_t from, const uint32_t *outputs, size_t count,
                      uint32_t *input)
{
    if (count < 2 || count > JOIN_ARMS)
        return NMF_VIEW_NONE;
    for (size_t b = 0; b < count; ++b)
        if (count_leaving(p, graph, from, outputs[b]) != 1)
            return NMF_VIEW_NONE;
    /* Candidates: the nodes the first output runs into, nearest first. */
    const size_t nodes = p->view->node_count;
    size_t *queue = malloc((nodes + 1) * sizeof(*queue));
    uint32_t *inputs = malloc((nodes + 1) * sizeof(*inputs));
    bool *seen = calloc(nodes + 1, sizeof(*seen)), *on_path = calloc(nodes + 1, sizeof(*on_path));
    size_t found = NMF_VIEW_NONE, head = 0, tail = 0;
    if (!queue || !inputs || !seen || !on_path) {
        p->out->failed = true;
        goto done;
    }
    for (size_t k = p->starts[from]; k < p->starts[from + 1]; ++k) {
        const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
        if (l->graph == graph && l->output == outputs[0] && !l->delay && l->to != graph && !seen[l->to]) {
            seen[l->to] = true;
            inputs[tail] = l->input;
            queue[tail++] = l->to;
        }
    }
    while (head < tail && found == NMF_VIEW_NONE && head < JOIN_STEPS) {
        const size_t j = queue[head];
        const uint32_t in = inputs[head++];
        meet_t m = {.p = p, .graph = graph, .from = from, .join = j, .input = in, .on_path = on_path};
        /* One written already is gone to once, after the statement. */
        bool everywhere = j != from && !p->visiting[j] && !p->joining[j];
        for (size_t b = 0; everywhere && b < count; ++b)
            for (size_t k = p->starts[from]; everywhere && k < p->starts[from + 1]; ++k) {
                const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
                if (l->graph == graph && l->output == outputs[b])
                    everywhere = reaches_join(&m, l);
            }
        if (everywhere) {
            found = j;
            *input = in;
            break;
        }
        const nmf_view_node_t *n = &p->view->nodes[j];
        for (size_t k = p->starts[j]; k < p->starts[j + 1]; ++k) {
            const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
            if (l->graph == graph && !l->delay && l->to != graph && !seen[l->to] &&
                !(n->form == NMF_VIEW_LOOP && l->output == n->body)) {
                seen[l->to] = true;
                inputs[tail] = l->input;
                queue[tail++] = l->to;
            }
        }
    }
done:
    free(queue);
    free(inputs);
    free(seen);
    free(on_path);
    return found;
}

/* Whether output `output` of `from` goes straight to where its
 * statement's branches meet, so it has nothing of its own to write. */
static bool to_join(const printer_t *p, size_t graph, size_t from, uint32_t output, size_t join)
{
    if (join == NMF_VIEW_NONE || count_leaving(p, graph, from, output) != 1)
        return false;
    for (size_t k = p->starts[from]; k < p->starts[from + 1]; ++k) {
        const nmf_view_link_t *l = &p->view->links[p->leaving[k]];
        if (l->graph == graph && l->output == output)
            return l->to == join && !l->delay;
    }
    return false;
}

/* After the branches of a statement: where they meet, at its depth. */
static void joined(printer_t *p, size_t graph, size_t join, uint32_t input, unsigned depth)
{
    if (join == NMF_VIEW_NONE)
        return;
    p->joining[join] = false;
    /* As a link to it would: written here, or a goto when it was before. */
    const nmf_view_link_t link = {.graph = graph, .from = graph, .to = join, .input = input};
    activate(p, graph, &link, depth, 0);
}

/* What a node written at `depth` activates. A node with one output goes on
 * at the same depth; the outputs of the others go below, under their names. */
static void follow(printer_t *p, size_t graph, size_t index, unsigned depth)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    if (n->output_count <= 1) {
        branch(p, graph, index, UINT32_MAX, depth, 0);
        return;
    }
    /* Every output must reach where they meet. */
    uint32_t arms[JOIN_ARMS], input = 0;
    const size_t count = n->output_count;
    for (uint32_t o = 0; o < n->output_count && o < JOIN_ARMS; ++o)
        arms[o] = o;
    const size_t join = join_of(p, graph, index, arms, count, &input);
    if (join != NMF_VIEW_NONE)
        p->joining[join] = true;
    for (uint32_t o = 0; o < n->output_count; ++o) {
        if (!count_leaving(p, graph, index, o) || to_join(p, graph, index, o, join))
            continue;
        indent(p, depth + 1);
        nmf_printf(p->out, "%s:\n", port(n->outputs, n->output_count, o));
        branch(p, graph, index, o, depth + 2, 0);
    }
    joined(p, graph, join, input, depth);
}

static void if_statement(printer_t *p, size_t graph, size_t index, unsigned depth)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    size_t then = count_leaving(p, graph, index, 0), otherwise = count_leaving(p, graph, index, 1);
    if (!then && !otherwise) {
        nmf_printf(p->out, "%s", n->expression);
        line_end(p, index);
        return;
    }
    const uint32_t both[2] = {0, 1};
    uint32_t input = 0;
    const size_t join = then && otherwise ? join_of(p, graph, index, both, 2, &input) : NMF_VIEW_NONE;
    if (to_join(p, graph, index, 0, join))
        then = 0;
    if (to_join(p, graph, index, 1, join))
        otherwise = 0;
    nmf_printf(p->out, then || !otherwise ? "if %s:" : "if not (%s):", n->expression);
    line_end(p, index);
    if (join != NMF_VIEW_NONE)
        p->joining[join] = true;
    if (then)
        branch(p, graph, index, 0, depth + 1, 0);
    if (then && otherwise) {
        indent(p, depth);
        nmf_append(p->out, "else:\n", 6);
    }
    if (otherwise)
        branch(p, graph, index, 1, depth + 1, 0);
    joined(p, graph, join, input, depth);
}

static void switch_statement(printer_t *p, size_t graph, size_t index, unsigned depth)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    nmf_printf(p->out, "switch %s:", n->expression);
    line_end(p, index);
    /* Every output the form runs must reach where they meet. */
    uint32_t arms[JOIN_ARMS], input = 0;
    size_t count = 0;
    for (uint32_t o = 0; o < n->output_count && count <= JOIN_ARMS; ++o)
        if (!(n->quiet && o == n->quiet - 1) && count++ < JOIN_ARMS)
            arms[count - 1] = o;
    const size_t join = join_of(p, graph, index, arms, count, &input);
    if (join != NMF_VIEW_NONE)
        p->joining[join] = true;
    /* The cases, then what none of them matches. */
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t o = 0; o < n->output_count; ++o) {
            const char *label = n->labels ? n->labels[o] : NULL;
            if ((n->quiet && o == n->quiet - 1) || (pass == 0) != (label != NULL) ||
                !count_leaving(p, graph, index, o) || to_join(p, graph, index, o, join))
                continue;
            indent(p, depth + 1);
            if (label)
                nmf_printf(p->out, "case %s:\n", label);
            else
                nmf_append(p->out, "default:\n", 9);
            branch(p, graph, index, o, depth + 2, 0);
        }
    joined(p, graph, join, input, depth);
}

/* A Sequencer entered where its steps start over: each output it runs in
 * turn, under its number. */
static void steps_statement(printer_t *p, size_t graph, size_t index, unsigned depth)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    nmf_append(p->out, "steps:", 6);
    line_end(p, index);
    const size_t outer = p->steps;
    p->steps = index;
    for (uint32_t o = 0; o < n->output_count; ++o) {
        if ((n->quiet && o == n->quiet - 1) || !count_leaving(p, graph, index, o))
            continue;
        indent(p, depth + 1);
        if (n->labels && n->labels[o])
            nmf_printf(p->out, "step %s:\n", n->labels[o]);
        else
            nmf_printf(p->out, "%s:\n", port(n->outputs, n->output_count, o));
        branch(p, graph, index, o, depth + 2, 0);
    }
    p->steps = outer;
}

static void loop_statement(printer_t *p, size_t graph, size_t index, uint32_t input, bool entered, unsigned depth)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    if (n->expression)
        nmf_printf(p->out, "for %s:", n->expression);
    else {
        nmf_append(p->out, "loop ", 5);
        call(p, index, input, entered && input != n->again);
        nmf_append(p->out, ":", 1);
    }
    line_end(p, index);
    size_t outer = p->loop;
    p->loop = index;
    branch(p, graph, index, n->body, depth + 1, 0);
    p->loop = outer;
    /* Then what it runs when the loop is done. */
    uint32_t after = 0, only = 0;
    for (uint32_t o = 0; o < n->output_count; ++o)
        if (o != n->body && count_leaving(p, graph, index, o)) {
            ++after;
            only = o;
        }
    if (after == 1) {
        branch(p, graph, index, only, depth, 0);
        return;
    }
    for (uint32_t o = 0; o < n->output_count; ++o) {
        if (o == n->body || !count_leaving(p, graph, index, o))
            continue;
        indent(p, depth);
        nmf_printf(p->out, "%s:\n", port(n->outputs, n->output_count, o));
        branch(p, graph, index, o, depth + 1, 0);
    }
}

/* Node `index` written at `depth` in the shape of its form, entered on
 * `input` (when `entered`), and what it activates. */
static void statement(printer_t *p, size_t graph, size_t index, uint32_t input, bool entered, unsigned depth,
                      int32_t delay)
{
    const nmf_view_node_t *n = &p->view->nodes[index];
    nmf_view_form_t form = n->form;
    const bool stepping = form == NMF_VIEW_SWITCH && n->restart && entered && input == n->restart - 1;
    if ((entered && input != n->on && !stepping && (form == NMF_VIEW_ASSIGN || form == NMF_VIEW_IF ||
                                       form == NMF_VIEW_SWITCH || form == NMF_VIEW_WAIT)) ||
        (form == NMF_VIEW_SELECT && (!entered || !n->labels || input >= n->input_count)) ||
        (form == NMF_VIEW_PASS && !entered) || (form != NMF_VIEW_CALL && form != NMF_VIEW_PASS &&
                                                form != NMF_VIEW_SELECT && form != NMF_VIEW_LOOP &&
                                                !stepping && !n->expression))
        form = NMF_VIEW_CALL;
    p->reached[index] = true;
    if (!p->shown[index] || p->written_on[index] == (uint32_t)NMF_VIEW_NONE)
        p->written_on[index] = entered ? input : (uint32_t)NMF_VIEW_NONE;
    if (form == NMF_VIEW_PASS) {
        p->visiting[index] = true;
        branch(p, graph, index, UINT32_MAX, depth, delay);
        p->visiting[index] = false;
        return;
    }
    line_start(p, depth, delay);
    switch (form) {
    case NMF_VIEW_ASSIGN:
        if (n->target)
            nmf_printf(p->out, "%s = ", n->target);
        nmf_printf(p->out, "%s", n->expression);
        line_end(p, index);
        break;
    case NMF_VIEW_SELECT:
        nmf_printf(p->out, "%s = %s", n->target ? n->target : named(n->name),
                   n->labels[input] ? n->labels[input] : "_");
        nmf_append(p->out, "\n", 1);
        p->visiting[index] = true;
        follow(p, graph, index, depth);
        p->visiting[index] = false;
        return;
    case NMF_VIEW_WAIT:
        nmf_printf(p->out, "wait %s", n->expression);
        line_end(p, index);
        break;
    case NMF_VIEW_IF:
        if (n->output_count == 2) {
            if_statement(p, graph, index, depth);
            return;
        }
        call(p, index, input, entered);
        nmf_append(p->out, "\n", 1);
        break;
    case NMF_VIEW_SWITCH:
        if (stepping)
            steps_statement(p, graph, index, depth);
        else
            switch_statement(p, graph, index, depth);
        return;
    case NMF_VIEW_LOOP:
        if (n->body < n->output_count) {
            loop_statement(p, graph, index, input, entered, depth);
            return;
        }
        /* fall through */
    default:
        call(p, index, input, entered);
        nmf_append(p->out, "\n", 1);
        break;
    }
    follow(p, graph, index, depth);
}

static void activate(printer_t *p, size_t graph, const nmf_view_link_t *link, unsigned depth, int32_t carried)
{
    const nmf_view_node_t *g = &p->view->nodes[graph];
    int32_t delay = link->delay + carried;
    if (link->to == graph) {
        line_start(p, depth, delay);
        nmf_printf(p->out, "emit %s\n", port(g->outputs, g->output_count, link->input));
        return;
    }
    const nmf_view_node_t *to = &p->view->nodes[link->to];
    /* A branch that reaches where its statement's branches meet ends there. */
    if (p->joining[link->to] && !delay)
        return;
    bool again = to->form == NMF_VIEW_LOOP && link->input == to->again && p->shown[link->to];
    bool passes = (to->form == NMF_VIEW_PASS || to->form == NMF_VIEW_SELECT) && !p->visiting[link->to];
    if (again) {
        line_start(p, depth, delay);
        nmf_printf(p->out, link->to == p->loop ? "next\n" : "next %s\n", named(to->name));
        return;
    }
    /* Into a Sequencer: back before its first step, when that runs nothing. */
    if (to->form == NMF_VIEW_SWITCH && to->steps && to->clear && link->input == to->clear - 1) {
        if (!count_leaving(p, graph, link->to, UINT32_MAX))
            p->reached[link->to] = true;
        line_start(p, depth, delay);
        nmf_printf(p->out, "reset %s\n", named(to->name));
        return;
    }
    /* Into a Sequencer written already: on to its next step, or its steps
     * over from the first. */
    if (to->form == NMF_VIEW_SWITCH && to->steps && p->shown[link->to] &&
        (link->input == to->on || (to->restart && link->input == to->restart - 1))) {
        line_start(p, depth, delay);
        const bool next = link->input == to->on;
        if (link->to == p->steps)
            nmf_append(p->out, next ? "next step\n" : "restart\n", next ? 10 : 8);
        else
            nmf_printf(p->out, next ? "next step of %s\n" : "restart %s\n", named(to->name));
        return;
    }
    /* Entered again on another input: what that input does, as a call; what
     * its outputs start is written where it was first. */
    if (p->shown[link->to] && !passes && !p->visiting[link->to] && to->input_count > 1 &&
        p->written_on[link->to] != link->input) {
        line_start(p, depth, delay);
        call(p, link->to, link->input, true);
        if (count_leaving(p, graph, link->to, UINT32_MAX))
            nmf_append(p->out, "  // outputs as above", 21);
        nmf_append(p->out, "\n", 1);
        return;
    }
    if (p->visiting[link->to] || (p->shown[link->to] && !passes)) {
        line_start(p, depth, delay);
        nmf_printf(p->out, "goto %s", named(to->name));
        if (to->input_count > 1)
            nmf_printf(p->out, " on %s", port(to->inputs, to->input_count, link->input));
        nmf_append(p->out, "\n", 1);
        return;
    }
    if (!passes)
        p->shown[link->to] = true;
    statement(p, graph, link->to, link->input, true, depth, delay);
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
    for (size_t i = 0; i < g->constant_count; ++i) {
        indent(p, depth + 1);
        nmf_printf(p->out, "const %s = %s\n", named(g->constants[i].name), g->constants[i].value);
    }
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
        branch(p, graph, graph, in, depth + 2, 0);
    }
    /* What no input of the graph reaches: started some other way. */
    bool header = false;
    for (size_t i = 0; i < v->node_count; ++i) {
        if (v->nodes[i].parent != graph || p->reached[i])
            continue;
        if (!header) {
            indent(p, depth + 1);
            nmf_append(p->out, "not reached from an input:\n", 27);
            header = true;
        }
        p->shown[i] = true;
        statement(p, graph, i, 0, false, depth + 2, 0);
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
    printer_t p = {.view = view, .out = out, .loop = NMF_VIEW_NONE, .steps = NMF_VIEW_NONE};
    p.shown = calloc(view->node_count + 1, sizeof(*p.shown));
    p.reached = calloc(view->node_count + 1, sizeof(*p.reached));
    p.written_on = malloc((view->node_count + 1) * sizeof(*p.written_on));
    p.visiting = calloc(view->node_count + 1, sizeof(*p.visiting));
    p.joining = calloc(view->node_count + 1, sizeof(*p.joining));
    p.arriving = calloc(view->node_count + 1, sizeof(*p.arriving));
    p.starts = calloc(view->node_count + 1, sizeof(*p.starts));
    p.leaving = malloc((view->link_count + 1) * sizeof(*p.leaving));
    p.entry_starts = calloc(view->node_count + 1, sizeof(*p.entry_starts));
    p.entering = malloc((view->link_count + 1) * sizeof(*p.entering));
    size_t *fill = calloc(view->node_count + 1, sizeof(*fill));
    bool ok = p.shown && p.reached && p.written_on && p.visiting && p.joining && p.arriving && p.starts && p.leaving && p.entry_starts &&
              p.entering && fill;
    if (ok) {
        for (size_t i = 0; i < view->link_count; ++i) {
            ++p.starts[view->links[i].from + 1];
            ++p.entry_starts[view->links[i].to + 1];
        }
        for (size_t i = 0; i < view->node_count; ++i)
            p.entry_starts[i + 1] += p.entry_starts[i];
        for (size_t i = 0; i < view->link_count; ++i) {
            size_t to = view->links[i].to;
            p.entering[p.entry_starts[to] + fill[to]++] = i;
        }
        for (size_t i = 0; i < view->node_count; ++i) {
            fill[i] = 0;
            p.arriving[i] = SIZE_MAX;
            p.written_on[i] = (uint32_t)NMF_VIEW_NONE;
        }
        for (size_t i = 0; i < view->node_count; ++i)
            ways_into(&p, i);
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
    free(p.reached);
    free(p.written_on);
    free(p.visiting);
    free(p.joining);
    free(p.arriving);
    free(p.starts);
    free(p.leaving);
    free(p.entry_starts);
    free(p.entering);
    free(fill);
    return ok;
}
