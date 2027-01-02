#ifndef NMF_SYNTHESIS_STAMP_H
#define NMF_SYNTHESIS_STAMP_H

#include "blocks.h"

#include "nmf/behavior.h"

/* The shapes of a native graph as the native library declares them.
 *
 * The library is the entry of a program of its own. Beside its templates it
 * holds one script per shape that expands a template among stand-ins named
 * after the template's parameters: a local for a data position, an input for
 * a `source`, an output for a `sink`. Expanded, such a script is the shape
 * with its parameters left open. Stamping puts one into a graph under
 * construction: it names and numbers the nodes the way the graph does and
 * connects what the caller gives in place of the stand-ins. */

#define NMF_LIBRARY_NATIVE "native" /* Its name among the libraries. */

typedef enum nmf_template {
    NMF_TEMPLATE_COPY,   /* from, to, go, next */
    NMF_TEMPLATE_BRANCH, /* condition, go, yes, no */
    NMF_TEMPLATE_FORK,   /* go, next, also */
    NMF_TEMPLATE_RELAY,  /* go */
    NMF_TEMPLATE_MATCH,  /* value, key, go, yes, no */
    NMF_TEMPLATE_TIME_MATH, /* a, b, result, go, next */
    NMF_TEMPLATE_TIME_TEST, /* a, b, go, yes, no */
    NMF_TEMPLATE_COUNTER,   /* count */
    NMF_TEMPLATE_INVOKE,       /* instance, go, next, fail */
    NMF_TEMPLATE_INVOKE_CHECK, /* instance, actual, expected, go, next, fail */
    /* entity, identity, low, high, instance, vector, go, next, fail */
    NMF_TEMPLATE_TRANSLATE,
    NMF_TEMPLATE_SET_POSITION,
    NMF_TEMPLATE_COUNT
} nmf_template_t;

typedef struct nmf_templates nmf_templates_t;
typedef struct nmf_open_body nmf_open_body_t;

/* The native library, read from `libraries` and analyzed as a program. */
nmf_status_t nmf_templates_program(const nmf_libraries_t *libraries, nmf_program_t **out,
                                   nmf_diagnostic_t *diagnostic);

/* The shapes of an expanded native library (nmf_program_ast), each checked
 * once against what stamping expects of it. They borrow from `expanded`,
 * which has to outlive them. NULL when a shape is missing or is not as
 * expected, with the reason in `why`, which may be NULL, or when memory
 * runs out. */
nmf_templates_t *nmf_templates_create(const nmf_ast_t *expanded, nmf_buffer_t *why);
void nmf_templates_destroy(nmf_templates_t *);

/* The shape of a template for its static argument: the nmf_type_t a copy is
 * made of, the operator of a block on times as its enum numbers it. A
 * template that takes none ignores it. NULL when the library has no shape
 * for the argument. */
const nmf_open_body_t *nmf_templates_body(const nmf_templates_t *, nmf_template_t, int argument);
/* How many nodes a shape has, and how many of its parameters are a `source`. */
size_t nmf_open_body_nodes(const nmf_open_body_t *);
size_t nmf_open_body_entries(const nmf_open_body_t *);

/* The name of one node: one the caller has already, or one made of a kind
 * and a slot (nmf_graph_name) when the node is stamped. */
typedef struct nmf_stamp_name {
    const char *given;
    const char *kind;
    unsigned slot;
} nmf_stamp_name_t;

typedef struct nmf_stamp {
    const nmf_open_body_t *body;
    /* One per parameter, in the order the template declares them: the
     * storage or pin a data position stands for, the pin that follows a
     * `sink`, which may be the end of a path. A `source` has none; its
     * place is not read. */
    const nmf_pin_t *actuals;
    /* NULL, or one per parameter: for a data position the shape reads, the
     * value it reads in place of a position, or NULL where it reads one.
     * Where a value is given the parameter's place in `actuals` is not
     * read. */
    const nmf_ast_expr_t *const *values;
    /* NULL, or what says a parameter's place in `actuals`, which is then
     * not read: asked once per parameter, when the first link that uses it
     * is about to be added. It is for a caller whose finding of a place
     * adds to the graph itself: what it adds then comes after the shape's
     * nodes and the links before that one. */
    nmf_pin_t (*actual)(void *user, size_t parameter);
    void *user;
    const nmf_stamp_name_t *names; /* One per node, in the order declared. */
    bool first;                    /* Its nodes run before the others (NMF_NODE_FIRST). */
} nmf_stamp_t;

/* Add the shape to the graph. Its nodes are declared in the template's
 * order, each named and then numbered; a whole number the template writes
 * for an input, an output or a setting is the slot's value. An input the
 * shape feeds from a parameter that is given a value holds that value and
 * has no link; only a parameter the shape reads may be given one. Their
 * other links follow, node
 * by node: data inputs, data outputs, pulse outputs, each in slot order,
 * and the links of one slot first to the shape's own nodes, then to its
 * parameters in the order declared. A caller that says its places one by
 * one (`actual`) is asked for each as the first link that uses it is
 * added. `entries` receives the pin each
 * `source` parameter leads to, in the order declared, and may be NULL for a
 * shape that has none. */
void nmf_graph_stamp(nmf_graph_t *, const nmf_stamp_t *, nmf_pin_t *entries);

#endif
