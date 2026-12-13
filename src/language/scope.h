#ifndef NMF_LANGUAGE_SCOPE_H
#define NMF_LANGUAGE_SCOPE_H

#include "frontend.h"
#include "static.h"
#include "../model/set.h"

/* The lexical scopes of a program's sources and what each declares by name
 * (§3.16.2). A scope is a source's top level, or the items of one script,
 * overlay, graph, state, state machine, generator or block body; scopes 0 to
 * count-1 are the top levels of the sources and the libraries they import,
 * in the order of the units, and the scope around them all is the standard
 * declaration's.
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
#define NMF_NO_TYPE ((size_t)-1)
#define NMF_NO_OPERATION ((size_t)-1)

typedef struct nmf_scope {
    size_t parent;         /* NMF_NO_SCOPE for the standard declaration's. */
    size_t unit;           /* The source. */
    size_t depth;          /* 0 for the standard declaration, 1 for a top level. */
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

/* A type declaration (extern type, §3.10.13). Declarations are numbered by
 * their place in nmf_scopes_t.types. */
typedef struct nmf_scope_type {
    const nmf_ast_root_t *root;
    size_t unit;  /* The source that declares it. */
    size_t scope; /* The scope it is declared in. */
} nmf_scope_type_t;

/* An extern or source operation declaration (§3.10.18). Both forms share
 * the same namespace but have separate signature tables. */
typedef struct nmf_scope_operation {
    const nmf_ast_root_t *root;
    size_t unit;  /* The source that declares it. */
    size_t scope; /* The scope it is declared in. */
    size_t index; /* In the signature table for the declaration's kind. */
} nmf_scope_operation_t;

typedef struct nmf_scopes {
    nmf_scope_t *items;
    size_t count, capacity;
    /* Every block declaration: a source's in source order, outer before
     * inner, the sources in their order. */
    nmf_scope_block_t *blocks;
    size_t block_count, block_capacity;
    /* Every type declaration, in the same order as the blocks. */
    nmf_scope_type_t *types;
    size_t type_count, type_capacity;
    /* Every operation declaration, in the same order. */
    nmf_scope_operation_t *operations;
    size_t operation_count, operation_capacity;
    size_t extern_operation_count, source_operation_count;
    nmf_set_t names, numbers; /* The indexes behind the calls below. */
    size_t standard; /* The scope of the standard declaration, around every top level. */
} nmf_scopes_t;

/* Find the scopes of the sources and what each declares. A block, a type
 * or an operation declared twice in one scope, and a compile-time name that hides one of its
 * kind declared around it, are reported. What is allocated goes into the
 * evaluation's arena. False after a diagnostic. */
bool nmf_scopes_build(nmf_scopes_t *, nmf_static_t *, const nmf_sources_t *);

/* The scope of a unit's top level: a source's, a library's or the standard
 * declaration's. */
size_t nmf_scopes_top_of(const nmf_scopes_t *, size_t unit);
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
/* The type a name written in a type's place means from `scope`: written
 * alone, the nearest declaration of it; `file.Name`, one at the top level of
 * the scope's source; `Alias.Name`, one at the top level of the unit
 * imported under that alias. NMF_NO_TYPE for none: a name alone is then the
 * host's, and a qualified one names nothing. */
size_t nmf_scopes_resolve_type(const nmf_scopes_t *, size_t scope, nmf_ast_type_ref_t type);
/* Whether a qualifier names a top level from `scope`: an import's alias, or
 * `file`. */
bool nmf_scopes_qualifies(const nmf_scopes_t *, size_t scope, nmf_text_t qualifier);
/* The same, reporting through `st` a qualified name that names nothing; the
 * caller says which source `st` reports in. */
size_t nmf_scopes_require_type(nmf_static_t *, const nmf_scopes_t *, size_t scope,
                               nmf_ast_type_ref_t type);
/* The number of a type declaration. */
size_t nmf_scopes_find_type(const nmf_scopes_t *, const nmf_ast_root_t *root);
/* The operation a name means from `scope`, as for a type; NMF_NO_OPERATION
 * for none. */
size_t nmf_scopes_resolve_operation(const nmf_scopes_t *, size_t scope, nmf_ast_type_ref_t name);
/* The number of an operation declaration. */
size_t nmf_scopes_find_operation(const nmf_scopes_t *, const nmf_ast_root_t *root);
/* The scope that binds the compile-time value a name means from `scope`;
 * NMF_NO_SCOPE for none. */
size_t nmf_scopes_find_value(const nmf_scopes_t *, size_t scope, nmf_text_t name);
/* The extern of the scope's source that has the name; NULL for none. */
const nmf_ast_item_t *nmf_scopes_find_extern(const nmf_scopes_t *, size_t scope, nmf_text_t name);
const nmf_ast_item_t *nmf_scopes_declaration(const nmf_scopes_t *, size_t, nmf_text_t);
/* Whether a structural declaration of that name is seen from `scope`. */
bool nmf_scopes_declares(const nmf_scopes_t *, size_t scope, nmf_text_t name);
/* Whether `scope` is `outer` or nested in it. */
bool nmf_scopes_contains(const nmf_scopes_t *, size_t outer, size_t scope);

#endif
