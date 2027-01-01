#ifndef NMF_SYNTHESIS_BLOCKS_H
#define NMF_SYNTHESIS_BLOCKS_H

#include "../behavior/model.h"

/* A graph body under construction, and the catalog blocks a native graph is
 * made of. The body is a list of declarations: ports, locals, nodes of
 * catalog prototypes written with their exact ports, and connections.
 *
 * Control is built backwards: a block is given the pins that follow it and
 * returns the pin that starts it. A pin with no name is the end of a path;
 * linking to it adds nothing. */

typedef struct nmf_pin {
    const char *name; /* A node, a local, or a port of the graph itself. */
    const char *lane; /* in, out, pin, pout, local or target; NULL for a name alone. */
    unsigned slot;
} nmf_pin_t;

typedef struct nmf_graph {
    const nmf_behavior_t *behavior; /* Source of borrowed parameter operands. */
    const struct nmf_templates *templates; /* The shapes its blocks are stamped from (stamp.h). */
    nmf_arena_t *arena;    /* Owns the declarations. */
    nmf_ast_items_t items; /* The declarations of the graph, in order. */
    nmf_ast_item_t spare;  /* Written to in place of a declaration that could not be allocated. */
    const nmf_source_t *origin; /* The source of the current construct, if any. */
    nmf_span_t span;
    const char *no, *yes;   /* The two bool literals every graph shares. */
    unsigned serial;        /* The last number given to a name or a node. */
    bool failed;            /* Memory ran out; the declarations are incomplete. */
} nmf_graph_t;

/* A node this far above the others runs before any of them that is ready at
 * the same moment: a latch before the dispatcher it feeds, a wait before the
 * step that follows the pulse which armed it. */
enum { NMF_NODE_FIRST = 1 << 20 };

/* ---- Names, storage and connections ------------------------------------ */

nmf_pin_t nmf_pin(const char *node, const char *lane, unsigned slot);
nmf_pin_t nmf_named(const char *name);

/* "$flow.<kind>.<slot>.<serial>", unique in the graph. */
const char *nmf_graph_name(nmf_graph_t *, const char *kind, unsigned slot);
/* "<prefix><length of scope>:<scope>.<member>": the scope is length-prefixed
 * so that names with punctuation stay distinct. */
const char *nmf_graph_qualified(nmf_graph_t *, const char *prefix, const char *scope,
                                 const char *member);
/* A port of the graph itself. */
void nmf_graph_port(nmf_graph_t *, nmf_port_kind_t lane, const char *name);
/* A local parameter with its initial value; returns `name`. A bool is true
 * for any nonzero `initial`, a time takes the bits of a binary32. */
const char *nmf_graph_local(nmf_graph_t *, const char *name, nmf_type_t, int32_t initial);
const char *nmf_graph_vector(nmf_graph_t *, const char *name, const int32_t words[3]);
const char *nmf_graph_time(nmf_graph_t *, const char *name, float initial);
/* A local that holds a literal and is never written. */
const char *nmf_graph_literal(nmf_graph_t *, nmf_type_t, int32_t value);
/* A wave sound of the graph's own and a local that holds it; returns `name`. */
const char *nmf_graph_wave(nmf_graph_t *, const char *resource, const char *name);
void nmf_graph_borrow(nmf_graph_t *, const nmf_ast_expr_t *, nmf_pin_t);
void nmf_graph_link(nmf_graph_t *, nmf_pin_t from, nmf_pin_t to);
/* The back edge of a loop, taken at most `trips` times per entry to it. The
 * cycle check leaves it out; the dequeue bound multiplies what it encloses. */
void nmf_graph_loop_link(nmf_graph_t *, nmf_pin_t from, nmf_pin_t to, unsigned trips);
/* A lazy operation. For a unary signature, pass None for input2 and an
 * empty right pin. Its result is pulled through the returned pin. */
nmf_pin_t nmf_graph_operation(nmf_graph_t *, const char *operation, nmf_guid_t,
                               nmf_operation_function_t, nmf_pin_t left, nmf_pin_t right);

/* ---- Nodes ------------------------------------------------------------- */

/* A node of a catalog prototype with its first input; returns the list its
 * remaining ports are added to, in catalog order. */
nmf_ast_items_t *nmf_graph_node(nmf_graph_t *, const char *name, const char *prototype,
                                  const char *input, bool first);
/* A pulse port of a node. */
void nmf_node_pulse(nmf_graph_t *, nmf_ast_items_t *ports, nmf_port_kind_t lane,
                     const char *name);
/* A parameter, setting or local of a node, with the type's catalog name. */
nmf_ast_item_t *nmf_node_field(nmf_graph_t *, nmf_ast_items_t *ports, nmf_port_kind_t lane,
                                 const char *name, const char *type);
void nmf_node_integer(nmf_graph_t *, nmf_ast_items_t *ports, nmf_port_kind_t lane,
                       const char *name, const char *type, int32_t value);
nmf_ast_expr_t *nmf_graph_value(nmf_graph_t *, nmf_ast_value_t value);
nmf_ast_expr_t *nmf_graph_vector_value(nmf_graph_t *, const int32_t words[3]);
/* object(file id): a saved object. */
nmf_ast_expr_t *nmf_graph_object(nmf_graph_t *, uint32_t file_id);

/* ---- Blocks ------------------------------------------------------------ */

/* Identity: copy `from` to `to`, then go on. */
nmf_pin_t nmf_block_copy(nmf_graph_t *, nmf_type_t, nmf_pin_t from, nmf_pin_t to,
                           const char *kind, unsigned slot, nmf_pin_t next, bool first);
/* Binary Switch on a bool local. */
nmf_pin_t nmf_block_branch(nmf_graph_t *, const char *node, const char *condition,
                             nmf_pin_t yes, nmf_pin_t no, bool first);
nmf_pin_t nmf_block_branch_pin(nmf_graph_t *, const char *node, nmf_pin_t condition,
                                nmf_pin_t yes, nmf_pin_t no, bool first);
/* Nop: go on to `next` and, at the same time, to `also`. */
nmf_pin_t nmf_block_fork(nmf_graph_t *, const char *kind, unsigned slot, nmf_pin_t next,
                           nmf_pin_t also);
/* A Nop with a name of its own, for paths that are joined before what
 * follows them is built; the caller links its output. */
nmf_pin_t nmf_block_relay(nmf_graph_t *, const char *node);
/* Switch On Parameter: whether two ints are equal. */
nmf_pin_t nmf_block_match(nmf_graph_t *, nmf_pin_t value, const char *key, nmf_pin_t yes,
                            nmf_pin_t no);

/* Counter v2, from one to count inclusive; the caller links its pulses. */
void nmf_block_counter(nmf_graph_t *g, const char *counter, const char *count);

typedef enum nmf_time_math { NMF_TIME_ADD = 1, NMF_TIME_SUBTRACT = 2, NMF_TIME_MULTIPLY = 3 } nmf_time_math_t;
typedef enum nmf_time_test {
    NMF_TIME_EQUAL = 1,
    NMF_TIME_NOT_EQUAL = 2,
    NMF_TIME_LESS = 3,
    NMF_TIME_AT_MOST = 4,
    NMF_TIME_GREATER = 5,
    NMF_TIME_AT_LEAST = 6
} nmf_time_test_t;
/* Mini Calculator on binary32 Time parameters. */
nmf_pin_t nmf_block_time_math(nmf_graph_t *, nmf_time_math_t, const char *a, const char *b,
                                const char *result, nmf_pin_t next);
/* Test: compare two times. */
nmf_pin_t nmf_block_time_test(nmf_graph_t *, nmf_time_test_t, const char *a, const char *b,
                                nmf_pin_t yes, nmf_pin_t no);

#endif
