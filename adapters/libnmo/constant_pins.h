#ifndef NMF_LIBNMO_CONSTANT_PINS_H
#define NMF_LIBNMO_CONSTANT_PINS_H

#include "internal.h"

/* Write the constant locals of anchored scripts as the `with` values of the
 * native nodes that read them (nmf_ast_pin_value_t). A local is folded when
 * it is a local of its graph, its one reference there is a link to a pin of
 * a native node, it has the pin's type and name, nothing in the file writes
 * it and no other input reads it: then the record, the link and the value
 * say nothing the `with` value and the saved objects do not. With `only`, a
 * sorted list of `count` file IDs, folds just those locals; without, every
 * one that qualifies. */
nmo_status_t nmf_libnmo_fold_constants(nmf_ast_t *tree, const nmo_object_repository_t *repo,
                                       const uint32_t *only, size_t count);

/* The file IDs of the locals a source writes as `with` values, sorted, in
 * an array the caller frees. */
nmo_status_t nmf_libnmo_folded_locals(const nmf_ast_t *source, uint32_t **ids, size_t *count);

#endif
