#ifndef NMF_LANGUAGE_SCOPE_H
#define NMF_LANGUAGE_SCOPE_H

#include "frontend.h"
#include "static.h"
#include "../model/set.h"

/* The lexical scopes of a program's sources and what each declares by name
 * (§3.16.2). A scope is a source's top level, or the items of one script,
 * overlay, graph, state, state machine, generator or block body; scopes 0 to
 * count-1 are the sources' top levels, in the order of the sources.
 *
 * A block name written alone means the nearest declaration of it, and a
 * compile-time value (a constant, a block's parameter, a generator's
 * variable) is bound by the nearest scope that declares it; neither kind of
 * compile-time name hides one of its kind declared around it. A structural
 * name (a node, port, register, graph and the like) is seen within its
 * graph: from the scope that declares it inward, up to the next scope that
 * starts a graph. */

#define NMF_NO_SCOPE ((size_t)-1)
#define NMF_NO_BLOCK ((size_t)-1)

typedef struct nmf_scope {
    size_t parent;         /* NMF_NO_SCOPE for a top level. */
    size_t unit;           /* The source. */
    size_t depth;          /* 0 for a top level. */
    const char *path;      /* Its place, such as "Demo.inner"; NULL for a top level. */
    nmf_ast_items_t items; /* Empty for a top level, whose declarations are roots. */
    size_t block;          /* The block whose body it is; NMF_NO_BLOCK for none. */
    bool graph;            /* A top level, or the body of a script, overlay, graph or block. */
} nmf_scope_t;

/* A block declaration. Declarations are numbered by their place in
 * nmf_scopes_t.blocks. */
typedef struct nmf_scope_block {
    const nmf_ast_root_t *root;
    size_t unit;  /* The source that declares it. */
    size_t scope; /* The scope it is declared in. */
    size_t body;  /* The scope of its own items. */
} nmf_scope_block_t;

typedef struct nmf_scopes {
    nmf_scope_t *items;
    size_t count, capacity;
    /* Every block declaration: a source's in source order, outer before
     * inner, the sources in their order. */
    nmf_scope_block_t *blocks;
    size_t block_count, block_capacity;
    nmf_set_t names, numbers; /* The indexes behind the calls below. */
} nmf_scopes_t;

/* Find the scopes of the sources and what each declares. A block declared
 * twice in one scope, and a compile-time name that hides one of its kind
 * declared around it, are reported. What is allocated goes into the
 * evaluation's arena. False after a diagnostic. */
bool nmf_scopes_build(nmf_scopes_t *, nmf_static_t *, const nmf_sources_t *);

/* The scope of a source's top level. */
static inline size_t nmf_scopes_top_of(size_t unit)
{
    return unit;
}
/* Whether a scope is a source's top level. */
bool nmf_scopes_is_top(const nmf_scopes_t *, size_t scope);
/* The scope of a source's list of items, by where the list is; NMF_NO_SCOPE
 * for none. */
size_t nmf_scopes_locate(const nmf_scopes_t *, nmf_ast_items_t items);
/* The block a node's type names from `scope`: written alone, the nearest of
 * that name; `file.Name`, one at the top level of the scope's source;
 * `Alias.Name`, one at the top level of the source imported under that
 * alias. NMF_NO_BLOCK for none. */
size_t nmf_scopes_resolve(const nmf_scopes_t *, size_t scope, nmf_ast_type_name_t type);
/* The number of a block declaration. */
size_t nmf_scopes_find_block(const nmf_scopes_t *, const nmf_ast_root_t *root);
/* The scope that binds the compile-time value a name means from `scope`;
 * NMF_NO_SCOPE for none. */
size_t nmf_scopes_find_value(const nmf_scopes_t *, size_t scope, nmf_text_t name);
/* The extern of the scope's source that has the name; NULL for none. */
const nmf_ast_item_t *nmf_scopes_find_extern(const nmf_scopes_t *, size_t scope, nmf_text_t name);
/* Whether a structural declaration of that name is seen from `scope`. */
bool nmf_scopes_declares(const nmf_scopes_t *, size_t scope, nmf_text_t name);
/* Whether `scope` is `outer` or nested in it. */
bool nmf_scopes_contains(const nmf_scopes_t *, size_t outer, size_t scope);

#endif
