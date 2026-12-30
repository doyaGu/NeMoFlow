#ifndef NMF_EFFECTS_H
#define NMF_EFFECTS_H

#include "interpreter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Events are in evaluation order. Indices refer to the checked behavior,
 * not native file IDs or temporary cells introduced by lowering. For
 * CALL_ARGUMENT the index is the actual pin, in source evaluation order. */
typedef enum nmf_effect_kind {
    NMF_FX_VISIT, NMF_FX_HANDLER, NMF_FX_CALLBACK,
    NMF_FX_PARAMETER, NMF_FX_REGISTER, NMF_FX_LET, NMF_FX_ARGUMENT,
    NMF_FX_TIMER_ARGUMENT, NMF_FX_PENDING_REGISTER, NMF_FX_PENDING_PARAMETER,
    NMF_FX_STORE, NMF_FX_WRITE, NMF_FX_PUBLISH, NMF_FX_EMIT,
    NMF_FX_CELL_READ, NMF_FX_CELL_WRITE, NMF_FX_POSITION, NMF_FX_CALL,
    NMF_FX_ARM, NMF_FX_CANCEL, NMF_FX_FAULT, NMF_FX_END,
    NMF_FX_PULL, NMF_FX_NATIVE, NMF_FX_FORWARD, NMF_FX_UNKNOWN, NMF_FX_CALL_ARGUMENT,
    NMF_FX_COUNT
} nmf_effect_kind_t;

typedef enum nmf_failure {
    NMF_FAILURE_NONE, NMF_FAILURE_READ, NMF_FAILURE_COPY, NMF_FAILURE_ARITHMETIC,
    NMF_FAILURE_RESOURCE, NMF_FAILURE_NOT_FOUND, NMF_FAILURE_CALL, NMF_FAILURE_CLOCK,
    NMF_FAILURE_BUDGET, NMF_FAILURE_COUNT
} nmf_failure_t;

typedef struct nmf_effect {
    uint64_t frame;
    nmf_effect_kind_t kind;
    unsigned index;
    int32_t detail; /* Source pout for PUBLISH, row for CELL, input mask for VISIT. */
    nmf_type_t type;
    int32_t words[3]; /* The value at this instant, never a borrowed host pointer. */
    nmf_failure_t failure;
    /* Arithmetic fault provenance. Operation is the source spelling
     * ('+', '-', '*', '/', '%'), '~' for unary negation, or zero when
     * the failure is not an arithmetic expression. Operands are raw words. */
    char arithmetic;
    int32_t operands[2];
} nmf_effect_t;

typedef struct nmf_observer {
    void *user;
    /* Borrowed only for the duration of the callback. Do not reenter. */
    void (*record)(void *, const nmf_effect_t *);
    /* Optional host admission for a read or an owned capture. Returning
     * false faults this handler before the value is made available. */
    bool (*accept)(void *, const nmf_effect_t *);
} nmf_observer_t;

/* The observer is copied. Passing NULL detaches it. */
void nmf_interpreter_observe(nmf_interpreter_t *, const nmf_observer_t *);

typedef struct nmf_effect_bounds {
    uint64_t effects, failures; /* Bit i is the corresponding enum value. */
} nmf_effect_bounds_t;
nmf_effect_bounds_t nmf_behavior_effect_bounds(const nmf_behavior_t *);
/* Includes structural facts. UNKNOWN bars elision, merging and speculative
 * execution until the actual native contract has been established. */
nmf_effect_bounds_t nmf_program_effect_bounds(const nmf_program_t *);
/* Check containment and exact agreement independently. A lost, reordered
 * or additional observation fails even if both traces have equal effects. */
nmf_status_t nmf_effects_verify(nmf_effect_bounds_t, const nmf_effect_t *reference, size_t expected,
                                const nmf_effect_t *observed, size_t count, nmf_diagnostic_t *);

#ifdef __cplusplus
}
#endif
#endif
