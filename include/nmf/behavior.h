#ifndef NMF_BEHAVIOR_H
#define NMF_BEHAVIOR_H

#include "syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Programs and the behaviors in them. A program is a set of sources after
 * they are expanded and every behavior in them is checked. A behavior is one
 * graph that declares registers, handlers or state machines, with every name
 * resolved and every expression typed: the meaning of what was written,
 * independent of how a target builds it. */
typedef struct nmf_program nmf_program_t;
typedef struct nmf_behavior nmf_behavior_t;

/* Parse, expand and check sources: sources[0] is the entry and the others
 * are what it imports, found by canonical path. Imports are relative to the
 * file that writes them and stay inside the entry's directory. The standard
 * declaration and the libraries the sources import by name are read from
 * `libraries`. Names of native prototypes stay symbolic. */
nmf_status_t nmf_program_analyze(const nmf_source_t *sources, size_t count,
                                 const nmf_libraries_t *libraries, nmf_program_t **out,
                                 nmf_diagnostic_t *diagnostic);

/* The expanded tree: templates instantiated, imports resolved and generated
 * declarations written out. */
const nmf_ast_t *nmf_program_ast(const nmf_program_t *program);

/* The program's behaviors in source order; NULL past the last. */
size_t nmf_program_behavior_count(const nmf_program_t *program);
const nmf_behavior_t *nmf_program_behavior(const nmf_program_t *program, size_t index);

void nmf_program_destroy(nmf_program_t *program);

/* The values of the language. */
typedef enum nmf_type {
    NMF_TYPE_INT,
    NMF_TYPE_BOOL,
    NMF_TYPE_TIME,         /* binary32 milliseconds */
    NMF_TYPE_VEC3,
    NMF_TYPE_ARRAY_ERROR,
    NMF_TYPE_READ_RESULT,  /* Result<int, ArrayError> */
    NMF_TYPE_WRITE_RESULT, /* Result<None, ArrayError> */
    NMF_TYPE_OBJECT,       /* Opaque identity within the current world. */
    NMF_TYPE_INVALID
} nmf_type_t;

/* What starts a reaction. */
typedef enum nmf_trigger {
    NMF_TRIGGER_PULSE,   /* one input pulse */
    NMF_TRIGGER_START,   /* lifecycle.start */
    NMF_TRIGGER_STOP,    /* lifecycle.stop */
    NMF_TRIGGER_FRAME,   /* once per active frame */
    NMF_TRIGGER_MESSAGE,
    NMF_TRIGGER_ALL,     /* every listed input has arrived */
    NMF_TRIGGER_ANY,     /* at least one listed input arrived */
    NMF_TRIGGER_RISE,
    NMF_TRIGGER_FALL,
    NMF_TRIGGER_CHANGE,
    NMF_TRIGGER_ENTER,   /* a state becomes current */
    NMF_TRIGGER_EXIT
} nmf_trigger_t;

/* What a behavior declares, each kind a list in source order. */
typedef enum nmf_member_kind {
    /* The pulses an access receives, bit i of an access being input i: the
     * graph's input pulses, then the output pulses of the nodes beside the
     * behavior that its handlers wait on, written "n.out[0]". */
    NMF_MEMBER_INPUT,
    /* The pulses it sends: the graph's output pulses, then the input pulses
     * of the nodes beside it that it emits to, written "n.in[0]". */
    NMF_MEMBER_OUTPUT,
    NMF_MEMBER_REGISTER,
    NMF_MEMBER_COLUMN,     /* array columns it reads or writes */
    NMF_MEMBER_ENTITY,
    NMF_MEMBER_TIMER,
    NMF_MEMBER_STATE,
    NMF_MEMBER_REACTION,   /* handlers, and the enter and exit blocks of states */
    NMF_MEMBER_KINDS
} nmf_member_kind_t;

typedef struct nmf_member {
    const char *name;
    /* What it belongs to: a column's array, a state's machine, the state of a
     * reaction or a timer (NULL for the module). */
    const char *owner;
    /* An entity's object, or the object a message reaction listens to (NULL
     * for the behavior's owner), by its exact name. */
    const char *object;
    const char *message;   /* What a message reaction waits for. */
    nmf_type_t type;       /* Of a register; NMF_TYPE_INVALID otherwise. */
    nmf_trigger_t trigger; /* Of a reaction. */
} nmf_member_t;

typedef struct nmf_behavior_info {
    const char *name; /* The graph it was declared as; NULL when not known. */
    size_t members[NMF_MEMBER_KINDS];
    size_t handlers;   /* Reactions other than enter and exit blocks. */
    size_t statements; /* In the reactions, counting a timer's callback where it is armed. */
    int start, stop;   /* The lifecycle's inputs, or -1. */
    /* The graph's interface, described like a block's (nmf_behavior_slot in
     * nmf/block.h): its pulse ports and the data slots its handlers use. */
    size_t slots[NMF_SLOT_KINDS];
} nmf_behavior_info_t;

/* A bit-only host adapter cannot implement this protocol. */
bool nmf_behavior_has_events(const nmf_behavior_t *);
void nmf_behavior_describe(const nmf_behavior_t *behavior, nmf_behavior_info_t *out);
/* False past the last member of that kind. */
bool nmf_behavior_member(const nmf_behavior_t *behavior, nmf_member_kind_t kind, size_t index,
                         nmf_member_t *out);

#ifdef __cplusplus
}
#endif
#endif
