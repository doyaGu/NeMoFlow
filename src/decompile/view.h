#ifndef NMF_DECOMPILE_VIEW_H
#define NMF_DECOMPILE_VIEW_H

#include "../model/common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Behavior graphs as a reader follows them: from each input of a graph
 * along its links, every node with the values it reads and the parameters
 * it writes. An adapter makes one from a document; the text it prints is
 * for reading only and is not NMF source. Text is UTF-8 and stays the
 * maker's. */

#define NMF_VIEW_NONE SIZE_MAX

/* A parameter of a node: for one it reads, the value as text; for one it
 * writes, where it writes. NULL when it reads or writes nothing. */
typedef struct nmf_view_slot {
    const char *name;
    const char *value;
} nmf_view_slot_t;

/* How a node reads: as a call, or in the shape of the statement it acts as. */
typedef enum nmf_view_form {
    NMF_VIEW_CALL,   /* `name(reads) => writes` */
    NMF_VIEW_PASS,   /* Nothing to read; it goes on to what it activates. */
    NMF_VIEW_ASSIGN, /* `target = expression`, or the expression alone with no target. */
    NMF_VIEW_SELECT, /* `target = labels[the input it is entered on]` */
    NMF_VIEW_IF,     /* `if expression:` output 0, `else:` output 1; the expression alone
                      * when neither runs anything. */
    NMF_VIEW_SWITCH, /* `switch expression:` a `case labels[o]:` per output; `default:` where NULL */
    NMF_VIEW_WAIT,   /* `wait expression` */
    NMF_VIEW_LOOP,   /* `for expression:` what output `body` runs, back on input `again`; then
                      * what its other outputs run. With no expression, `loop` and the call. */
} nmf_view_form_t;

typedef struct nmf_view_node {
    const char *name;  /* Unique among the nodes of its graph. */
    const char *block; /* What a building block runs; NULL for a graph or script. */
    const char *owner; /* What a script belongs to; NULL when nothing or not a script. */
    size_t parent;     /* The graph holding it; NMF_VIEW_NONE for a script. */
    const char *const *inputs;
    size_t input_count;
    const char *const *outputs;
    size_t output_count;
    const nmf_view_slot_t *reads; /* Its target, if any, then its inputs. */
    size_t read_count;
    const nmf_view_slot_t *writes;
    size_t write_count;
    /* Its form, and what the form reads; unused parts are NULL or 0. */
    nmf_view_form_t form;
    const char *target;
    const char *expression;
    const char *const *labels; /* SWITCH: per output; SELECT: per input. */
    uint32_t body, again;      /* LOOP */
    uint32_t on; /* The input an ASSIGN, IF, SWITCH or WAIT form stands for; entered on
                  * another, the node reads as a call. */
    uint32_t quiet; /* SWITCH: 1 + an output that entering on `on` never runs, such
                     * as a Sequencer's Exit Reset; 0 for none. */
    bool steps;       /* SWITCH: `on` runs its next labeled output in turn, so a link into
                       * `on` of one written already reads as `next step`. */
    uint32_t restart; /* SWITCH with `steps`: 1 + the input that starts its labeled outputs
                       * over from the first, through `quiet` straight into `on`; entered on
                       * it, they read as `steps:`. 0 for none. */
    uint32_t clear;   /* SWITCH with `steps`: 1 + the input that only takes it back before
                       * its first labeled output, running nothing; 0 for none. */
    /* A graph's Locals that nothing writes and several inputs read: each
     * written once with its value, then read by its name. */
    const nmf_view_slot_t *constants;
    size_t constant_count;
} nmf_view_node_t;

/* An activation from an output of a node, or an input of the graph itself,
 * to an input of a node, or an output of the graph itself. */
typedef struct nmf_view_link {
    size_t graph;    /* The node whose link it is. */
    size_t from, to; /* Nodes; `graph` for the graph's own input or output. */
    uint32_t output; /* Of `from`: an output of a node, an input of the graph. */
    uint32_t input;  /* Of `to`: an input of a node, an output of the graph. */
    int32_t delay;   /* In frames. */
} nmf_view_link_t;

typedef struct nmf_view {
    const char *title;
    const nmf_view_node_t *nodes; /* In saved order. */
    size_t node_count;
    const nmf_view_link_t *links; /* In saved order. */
    size_t link_count;
} nmf_view_t;

/* The text of the view. False if out of memory or a link names no node. */
bool nmf_view_print(const nmf_view_t *view, nmf_buffer_t *out);

#endif
