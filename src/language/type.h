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
    /* How many binary32 numbers a value is, written `Type(...)`; zero when
     * values are not written so. */
    size_t components;
    nmf_type_member_t *members; /* info.members of them */
    size_t *holds;              /* STRUCT: the declaration of each member's type. */
    /* The same as declarations, once every declaration is checked: what it
     * derives from (NULL for none) and, for a structure, each member's. */
    const struct nmf_extern_type *base;
    const struct nmf_extern_type **parts;
};

/* How a value of a declared type is written: with the type's name and its
 * components or members, `Type(...)`; as an int (an enum or flags too), a
 * bool, a number, a string; `none`, for a reference to an object; by a
 * type's name, for a parameter type (nmf_original_names_types); or not at
 * all in a declaration. */
typedef enum nmf_written {
    NMF_WRITTEN_TYPE,
    NMF_WRITTEN_CONSTRUCTED,
    NMF_WRITTEN_INT,
    NMF_WRITTEN_BOOL,
    NMF_WRITTEN_NUMBER,
    NMF_WRITTEN_STRING,
    NMF_WRITTEN_NONE,
    NMF_WRITTEN_NOT
} nmf_written_t;
nmf_written_t nmf_extern_type_form(const struct nmf_extern_type *);

typedef struct nmf_extern_types {
    nmf_extern_type_t *items; /* Numbered like the declarations of the scopes. */
    size_t count;
} nmf_extern_types_t;

/* A guid attribute's value, written and not zero; false after a diagnostic. */
bool nmf_attribute_guid(nmf_static_t *, const nmf_ast_attribute_t *, nmf_guid_t *out);

/* Check the type declarations the scopes list. What is allocated goes into
 * the evaluation's arena. False after a diagnostic. */
bool nmf_extern_types_declare(nmf_static_t *, const nmf_sources_t *, const nmf_scopes_t *,
                              nmf_extern_types_t *out);

/* The type a name means from `scope` (nmf_scopes_require_type); NULL for
 * none: the host's, for a name written alone. False after a diagnostic: a
 * qualified name that names nothing. */
bool nmf_extern_types_require(nmf_static_t *, const nmf_extern_types_t *, const nmf_scopes_t *,
                              size_t scope, nmf_ast_type_ref_t type,
                              const nmf_extern_type_t **out);
/* Whether a value of a type is written `Type(...)`: one with components, or
 * a structure. */
bool nmf_extern_type_constructed(const struct nmf_extern_type *);
/* The declared type a value written `Type(...)` or `Alias.Type(...)` names
 * from `scope`; NULL when the name names no type, which is then a function
 * or a constant, or after a diagnostic for an alias without that type. */
const nmf_extern_type_t *nmf_extern_types_constructed(nmf_static_t *, const nmf_extern_types_t *,
                                                      const nmf_scopes_t *, size_t scope,
                                                      nmf_ast_type_ref_t type);
/* A storage diagnostic for a resolved port, or NULL when valid or unknown. */
const char *nmf_invalid_port_literal(const nmf_ast_item_t *);

/* The value of a declared enum or flags type a text of its members' names
 * is; false for a type of neither kind or a name no member has. */
bool nmf_extern_type_named_value(const nmf_extern_type_t *, nmf_text_t names, int32_t *out);
/* What a number for a slot of type `type` lacks: a time and an angle are
 * written with their unit. NULL when `value` lacks nothing. */
const char *nmf_missing_unit(nmf_guid_t type, const nmf_ast_expr_t *value);
/* Whether a value can be one of a slot of type `slot` (named `written`; a
 * declared type, or NULL for the host's): a value written `Type(...)` has
 * to be of the slot's type, and a slot of a type with components holds
 * such a value or the exact bytes of one. False after a diagnostic. */
bool nmf_extern_types_hold(nmf_static_t *, const char *written, const nmf_extern_type_t *slot,
                           const nmf_ast_expr_t *value, nmf_span_t);
/* Whether two uses of a type mean one: one declaration's guid, however it
 * is written, or, both naming the host's, one name. */
bool nmf_extern_types_same(const char *a, const nmf_extern_type_t *x, const char *b,
                           const nmf_extern_type_t *y);

#endif
