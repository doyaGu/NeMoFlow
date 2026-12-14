#ifndef NMF_BUILD_PROTOTYPES_H
#define NMF_BUILD_PROTOTYPES_H

#include "../language/ast.h"
#include "../model/arena.h"
#include "nmf/block_ids.h"
#include "../model/common.h"

/* The prototypes of a host's catalog as NeMoFlow holds them. A prototype is
 * read from the host once, through the catalog of the host interface, and
 * kept in a cache whose entries stay where they are until it is released. */

typedef struct nmf_slot {
    const char *name;
    nmf_guid_t type;
    /* The default: in the catalog's own form, or written as a NeMoFlow
     * literal. At most one of them; neither for none. */
    const char *value;
    const nmf_ast_expr_t *literal;
} nmf_slot_t;

typedef struct nmf_prototype {
    nmf_guid_t guid;
    const char *name;
    uint32_t version, flags;
    int compatible_class;
    const char *const *inputs, *const *outputs; /* Pulse ports. */
    size_t input_count, output_count;
    const nmf_slot_t *input_parameters, *output_parameters, *locals, *settings;
    size_t input_parameter_count, output_parameter_count, local_count, setting_count;
    /* Per local or setting, in the order the prototype declares them: whether
     * it is a setting. A node made from the prototype keeps this order. */
    const bool *setting_order;
} nmf_prototype_t;

typedef struct nmf_prototypes {
    nmf_catalog_t catalog;
    nmf_arena_t arena;
    struct nmf_prototype_entry *first;
    bool failed; /* Memory ran out, or the host failed to describe a prototype. */
    /* Where the libraries synthesis builds from are, borrowed; NULL for
     * none. What they are and what of them the host has is library.h's,
     * read on first use. */
    const nmf_libraries_t *libraries;
    struct nmf_build_library *library;
} nmf_prototypes_t;

/* A cache of the catalog's prototypes. `libraries` has to outlive its use. */
void nmf_prototypes_init(nmf_prototypes_t *, const nmf_catalog_t *, const nmf_libraries_t *);
void nmf_prototypes_release(nmf_prototypes_t *);
/* The prototype of this name, read on first use; NULL when the catalog has
 * none or more than one, or when reading it failed. */
const nmf_prototype_t *nmf_prototypes_find(nmf_prototypes_t *, const char *name);
/* Whether the catalog can name a prototype by its guid. */
bool nmf_prototypes_can_lookup(const nmf_prototypes_t *);
/* The prototype of this guid, read on first use; NULL when the catalog has
 * none or cannot say, or when reading it failed. */
const nmf_prototype_t *nmf_prototypes_lookup(nmf_prototypes_t *, nmf_guid_t guid);

/* A member of an enum, flags or structure (nmf_catalog_t.member); false past
 * the last, or when the catalog cannot say. */
bool nmf_type_member(const nmf_catalog_t *, nmf_guid_t type, size_t index, nmf_type_member_t *out);
/* The scan code of the key `name` names; 0 for none or a catalog without key
 * names. With a NULL name, whether the catalog has key names. */
uint32_t nmf_catalog_key(const nmf_catalog_t *, const char *name);
/* The operation of a guid in a catalog: its name, and in `functions` how
 * many functions it has; NULL for none, or for a host without the calls. */
const char *nmf_catalog_operation(const nmf_catalog_t *, nmf_guid_t guid, size_t *functions);
/* Whether a catalog lists its operations: one built against a header that
 * has the two calls, and gives both. */
bool nmf_catalog_lists_operations(const nmf_catalog_t *);
/* A function of an operation, in the host's order; false past the last. */
bool nmf_catalog_operation_function(const nmf_catalog_t *, nmf_guid_t guid, size_t index,
                                    nmf_operation_function_t *out);

/* The parameter type a name of the language or of the catalog stands for. */
bool nmf_type_named(const nmf_catalog_t *, const char *name, nmf_guid_t *out);

#endif
