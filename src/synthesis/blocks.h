#ifndef NEMOFLOW_SYNTHESIS_BLOCKS_H
#define NEMOFLOW_SYNTHESIS_BLOCKS_H

#include "../behavior/model.h"

/* A graph body under construction, and the catalog blocks a native graph is
 * made of. The body is a list of declarations: ports, locals, nodes of
 * catalog prototypes written with their exact ports, and connections.
 *
 * Control is built backwards: a block is given the pins that follow it and
 * returns the pin that starts it. A pin with no name is the end of a path;
 * linking to it adds nothing. */

typedef struct flow_pin {
    const char *name; /* A node, a local, or a port of the graph itself. */
    const char *lane; /* in, out, pin, pout, local or target; NULL for a name alone. */
    unsigned slot;
} flow_pin_t;

typedef struct flow_graph {
    flow_arena_t *arena;    /* Owns the declarations. */
    flow_ast_items_t items; /* The declarations of the graph, in order. */
    flow_ast_item_t spare;  /* Written to in place of a declaration that could not be allocated. */
    const char *no, *yes;   /* The two bool literals every graph shares. */
    unsigned serial;        /* The last number given to a name or a node. */
    bool failed;            /* Memory ran out; the declarations are incomplete. */
} flow_graph_t;

/* A node this far above the others runs before any of them that is ready at
 * the same moment: a latch before the dispatcher it feeds, a wait before the
 * step that follows the pulse which armed it. */
enum { FLOW_NODE_FIRST = 1 << 20 };

/* ---- Names, storage and connections ------------------------------------ */

flow_pin_t flow_pin(const char *node, const char *lane, unsigned slot);
flow_pin_t flow_named(const char *name);

/* "$flow.<kind>.<slot>.<serial>", unique in the graph. */
const char *flow_graph_name(flow_graph_t *, const char *kind, unsigned slot);
/* "<prefix><length of scope>:<scope>.<member>": the scope is length-prefixed
 * so that names with punctuation stay distinct. */
const char *flow_graph_qualified(flow_graph_t *, const char *prefix, const char *scope,
                                 const char *member);
/* A port of the graph itself. */
void flow_graph_port(flow_graph_t *, flow_port_kind_t lane, const char *name);
/* A local parameter with its initial value; returns `name`. A bool is true
 * for any nonzero `initial`, a time takes the bits of a binary32. */
const char *flow_graph_local(flow_graph_t *, const char *name, flow_type_t, int32_t initial);
const char *flow_graph_time(flow_graph_t *, const char *name, float initial);
/* A local that holds a literal and is never written. */
const char *flow_graph_literal(flow_graph_t *, flow_type_t, int32_t value);
/* A wave sound of the graph's own and a local that holds it; returns `name`. */
const char *flow_graph_wave(flow_graph_t *, const char *resource, const char *name);
void flow_graph_link(flow_graph_t *, flow_pin_t from, flow_pin_t to);

/* ---- Nodes ------------------------------------------------------------- */

/* A node of a catalog prototype with its first input; returns the list its
 * remaining ports are added to, in catalog order. */
flow_ast_items_t *flow_graph_node(flow_graph_t *, const char *name, const char *prototype,
                                  const char *input, bool first);
/* A pulse port of a node. */
void flow_node_pulse(flow_graph_t *, flow_ast_items_t *ports, flow_port_kind_t lane,
                     const char *name);
/* A parameter, setting or local of a node, with the type's catalog name. */
flow_ast_item_t *flow_node_field(flow_graph_t *, flow_ast_items_t *ports, flow_port_kind_t lane,
                                 const char *name, const char *type);
void flow_node_integer(flow_graph_t *, flow_ast_items_t *ports, flow_port_kind_t lane,
                       const char *name, const char *type, int32_t value);
flow_ast_expr_t *flow_graph_value(flow_graph_t *, flow_ast_value_t value);
/* object(file id): a saved object. */
flow_ast_expr_t *flow_graph_object(flow_graph_t *, uint32_t file_id);

/* ---- Blocks ------------------------------------------------------------ */

/* Identity: copy `from` to `to`, then go on. */
flow_pin_t flow_block_copy(flow_graph_t *, flow_type_t, flow_pin_t from, flow_pin_t to,
                           const char *kind, unsigned slot, flow_pin_t next, bool first);
/* Binary Switch on a bool local. */
flow_pin_t flow_block_branch(flow_graph_t *, const char *node, const char *condition,
                             flow_pin_t yes, flow_pin_t no, bool first);
/* Nop: go on to `next` and, at the same time, to `also`. */
flow_pin_t flow_block_fork(flow_graph_t *, const char *kind, unsigned slot, flow_pin_t next,
                           flow_pin_t also);
/* A Nop with a name of its own, for paths that are joined before what
 * follows them is built; the caller links its output. */
flow_pin_t flow_block_relay(flow_graph_t *, const char *node);
/* Switch On Parameter: whether two ints are equal. */
flow_pin_t flow_block_match(flow_graph_t *, flow_pin_t value, const char *key, flow_pin_t yes,
                            flow_pin_t no);

typedef enum flow_time_math { FLOW_TIME_ADD = 1, FLOW_TIME_SUBTRACT = 2 } flow_time_math_t;
typedef enum flow_time_test {
    FLOW_TIME_EQUAL = 1,
    FLOW_TIME_NOT_EQUAL = 2,
    FLOW_TIME_LESS = 3,
    FLOW_TIME_AT_MOST = 4,
    FLOW_TIME_GREATER = 5,
    FLOW_TIME_AT_LEAST = 6
} flow_time_test_t;
/* Mini Calculator: result = a (+|-) b on times. */
flow_pin_t flow_block_time_math(flow_graph_t *, flow_time_math_t, const char *a, const char *b,
                                const char *result, flow_pin_t next);
/* Test: compare two times. */
flow_pin_t flow_block_time_test(flow_graph_t *, flow_time_test_t, const char *a, const char *b,
                                flow_pin_t yes, flow_pin_t no);

#endif
