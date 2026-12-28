#ifndef NMF_SEMANTICS_H
#define NMF_SEMANTICS_H

#include "behavior.h"
#include "host.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The checked program owns this immutable list. IDs are one-based expansion
 * ordinals within that analysis, never persisted native object numbers.
 * Zero means unresolved or inapplicable. A source span is half open. */
typedef enum nmf_fact_kind {
    NMF_FACT_SCRIPT, NMF_FACT_REGION, NMF_FACT_SAVED, NMF_FACT_OBJECT, NMF_FACT_DOCUMENT,
    NMF_FACT_EDIT, NMF_FACT_SET, NMF_FACT_DELETE, NMF_FACT_REFERENCE, NMF_FACT_FIELD,
    NMF_FACT_GRAPH, NMF_FACT_NODE, NMF_FACT_OPERATION, NMF_FACT_HANDLER,
    NMF_FACT_FSM, NMF_FACT_STATE, NMF_FACT_TIMER, NMF_FACT_ARGUMENT,
    NMF_FACT_INPUT, NMF_FACT_OUTPUT, NMF_FACT_PULSE, NMF_FACT_PIN, NMF_FACT_POUT,
    NMF_FACT_LOCAL, NMF_FACT_SETTING, NMF_FACT_TARGET, NMF_FACT_REGISTER, NMF_FACT_WIRE,
    NMF_FACT_EXPOSE, NMF_FACT_DIRECT, NMF_FACT_SHARED, NMF_FACT_PUBLISH, NMF_FACT_FORWARD,
    NMF_FACT_UNRESOLVED, NMF_FACT_READ, NMF_FACT_OPAQUE
} nmf_fact_kind_t;

/* Residual obligations. A symbolic selector, known type or saved identity
 * alone does not authorize a write, dereference or native execution. */
enum {
    NMF_NEEDS_TYPE = 1, NMF_NEEDS_PROTOTYPE = 2, NMF_NEEDS_SELECTOR = 4,
    NMF_NEEDS_PREIMAGE = 8, NMF_NEEDS_LAYOUT = 16, NMF_NEEDS_RELOCATION = 32,
    NMF_NEEDS_OPERATION = 64, NMF_NEEDS_MANAGER = 128
};

typedef struct nmf_static_fact {
    const struct nmf_static_fact *next;
    size_t id, owner;
    nmf_fact_kind_t kind;
    const char *name, *path;
    size_t begin, end;
    unsigned needs;
    uint32_t file_id;
    unsigned class_id, format; /* Authored object class and document schema version. */
    nmf_guid_t type;
    /* Port position in this owner's lane. Settings and locals share a lane.
     * EXPOSE has its own position but borrows storage from the child.
     * Handler rights are local to the declaring graph. */
    size_t slot, storage;
    const char *source_name, *raw_name;
    bool raw_bytes; /* raw_name is hexadecimal for a saved byte string. */
    bool readable, writable, has_default, overridden, added;
    /* Relationships point at the resolved endpoints, in declaration order.
     * Publication does not change the destination's storage identity. */
    size_t from, to;
    int16_t current_delay, initial_delay;
    /* Canonical selector, field path or other pending lookup, when relevant. */
    const char *selector, *base_sha256;
    const char *argument_value; /* Evaluated block argument, including defaults. */
    bool bound; /* Indexed script with explicit native identities. */
    /* Selected registration, separate from physical inputs. */
    nmf_guid_t operation;
    nmf_operation_function_t requested, selected;
    const char *catalog_sha256;
    bool swapped;
} nmf_static_fact_t;

const nmf_static_fact_t *nmf_program_facts(const nmf_program_t *);

#ifdef __cplusplus
}
#endif
#endif
