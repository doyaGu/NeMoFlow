#ifndef NMF_STEPS_H
#define NMF_STEPS_H

#include "behavior.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The step form of a behavior: its bodies as flat steps of nine operations
 * with explicit successors. It is what a target is built from, one
 * operation at a time, and it runs to the same observations as the behavior
 * it was made from. It refers to the behavior, which has to outlive it. */
typedef struct nmf_steps nmf_steps_t;

nmf_status_t nmf_steps_build(const nmf_behavior_t *behavior, nmf_steps_t **out);

/* Simplify in place without changing what any routine does: computations on
 * literals are done now, a cell that only ever holds one literal is
 * replaced by it, a test that can go only one way is skipped and so is a
 * computation nothing reads. When memory runs out the form stays valid. */
nmf_status_t nmf_steps_fold(nmf_steps_t *steps);

size_t nmf_steps_count(const nmf_steps_t *steps);

/* The form as text, one routine after another. A folded form cannot be
 * printed: NMF_UNSUPPORTED. Release the text with nmf_free. */
nmf_status_t nmf_steps_print(const nmf_steps_t *steps, char **out, size_t *size);

void nmf_steps_destroy(nmf_steps_t *steps);

#ifdef __cplusplus
}
#endif
#endif
