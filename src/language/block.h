#ifndef NMF_LANGUAGE_BLOCK_H
#define NMF_LANGUAGE_BLOCK_H

#include "nmf/block.h"
#include "block_effects.h"
#include "operation.h"

/* The blocks a program declares (§3.10, §3.16), at a file's top level or in
 * place, and the rules a declaration follows without a host: its identity,
 * its compile-time parameters, its slots and the properties it may write,
 * one prototype per guid. Where blocks are and what their names mean is
 * scope.h; closedness and recursion are block_graph.h. */

typedef struct nmf_block_cond_slot {
    nmf_port_kind_t lane;
    const char *name;
    const char *type;
    const nmf_extern_type_t *declared;
    const char *when;
    uint64_t when_at_least;
    const nmf_ast_expr_t *default_value;
} nmf_block_cond_slot_t;

struct nmf_block {
    const nmf_scope_block_t *declaration; /* Its root, its source, where it is, its body. */
    bool behavior; /* Its body declares registers, handlers or state machines. */
    nmf_block_info_t info;
    nmf_block_slot_t *slots[NMF_SLOT_KINDS];
    /* Each slot's default as a static value, NULL for none or for a block
     * without identity: contracts compare these. */
    const nmf_ast_expr_t **defaults[NMF_SLOT_KINDS];
    nmf_block_cond_slot_t *conditionals;
    size_t conditional_count;
    bool has_host_effects;
    nmf_host_effect_t *host_effects;
    size_t host_effect_count;
    const char **cancel_inputs;
    size_t cancel_input_count;
};

typedef struct nmf_blocks {
    nmf_block_t *items; /* Numbered like the declarations of `scopes`. */
    size_t count;
    nmf_scopes_t scopes;
    nmf_extern_types_t types; /* The types the scopes declare, which slots may name. */
    nmf_extern_operations_t operations;
    nmf_source_operations_t source_operations;
} nmf_blocks_t;

/* Find the scopes of every source, check the types and operations they
 * declare, then declare and check its blocks.
 * Constants are already declared in `globals`, one scope per source, and
 * what is allocated goes into the evaluation's arena. False after a
 * diagnostic. */
bool nmf_blocks_declare(nmf_static_t *, nmf_static_scope_t *globals, const nmf_sources_t *,
                        nmf_blocks_t *out);

/* An inline instance of a block with identity is a graph that keeps the
 * identity in a local of its own (§3.10.6): a string, the guid and the
 * version, "4E4D4601-00000001 1". */
#define NMF_BLOCK_IDENTITY_LOCAL "$flow.block"
void nmf_block_identity_write(nmf_buffer_t *, nmf_guid_t guid, uint32_t version);
bool nmf_block_identity_read(const char *text, nmf_guid_t *guid, uint32_t *version);

/* The block a node's type names from `scope` (nmf_scopes_resolve); NULL for
 * none. */
const nmf_block_t *nmf_blocks_resolve(const nmf_blocks_t *, size_t scope, nmf_ast_type_name_t type);
/* Whether a block is a defined identity block whose body is a pure behavior
 * (no child nodes, graphs, connections, operations, or targets),
 * eligible for registered realization via nmf::runtime (§3.10.6). */
bool nmf_block_is_pure_behavior(const nmf_block_t *block);

#endif
