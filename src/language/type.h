#ifndef NMF_LANGUAGE_TYPE_H
#define NMF_LANGUAGE_TYPE_H

#include "nmf/block.h"
#include "scope.h"

/* The types a program declares with `extern type` (§3.10.13), and the rules
 * a declaration follows without a host. Each says what the original's
 * parameter type of its guid is, the way a host's catalog describes a type
 * (nmf/host.h); a host's type of that guid has to be the same where the
 * type is used. Where types are and what their names mean is scope.h. */

struct nmf_extern_type {
    const nmf_scope_type_t *declaration;
    const char *name;
    const char *path;  /* The source that declares it, by its canonical path. */
    const char *place; /* Where a type declared in place is; NULL at a file's top level. */
    nmf_guid_t guid;
    nmf_type_body_t body;
    /* As a host describes a type. A type with a body is kept as the original
     * keeps every enum, flags or structure. */
    nmf_type_info_t info;
    size_t derives;             /* The declaration it derives from; NMF_NO_TYPE for none. */
    nmf_type_member_t *members; /* info.members of them */
    size_t *holds;              /* STRUCT: the declaration of each member's type. */
};

typedef struct nmf_extern_types {
    nmf_extern_type_t *items; /* Numbered like the declarations of the scopes. */
    size_t count;
} nmf_extern_types_t;

/* Check the type declarations the scopes list. What is allocated goes into
 * the evaluation's arena. False after a diagnostic. */
bool nmf_extern_types_declare(nmf_static_t *, const nmf_sources_t *, const nmf_scopes_t *,
                              nmf_extern_types_t *out);

/* The type a name means from `scope` (nmf_scopes_resolve_type); NULL when
 * the name is the host's. */
const nmf_extern_type_t *nmf_extern_types_resolve(const nmf_extern_types_t *,
                                                  const nmf_scopes_t *, size_t scope,
                                                  nmf_text_t name);

#endif
