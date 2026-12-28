#ifndef NMF_LANGUAGE_FACTS_H
#define NMF_LANGUAGE_FACTS_H

#include "static.h"
#include "nmf/semantics.h"

typedef struct nmf_fact_list {
    nmf_static_fact_t *last;
    nmf_ast_t *tree;
    size_t owner;
} nmf_fact_list_t;

nmf_static_fact_t *nmf_fact(nmf_static_t *, size_t owner, nmf_fact_kind_t,
                            const char *name, const nmf_source_t *, nmf_span_t);
const char *nmf_fact_expression(nmf_static_t *, const nmf_ast_expr_t *);
void nmf_fact_opaque(nmf_static_t *, size_t owner, const nmf_ast_record_t *, size_t);
void nmf_fact_arguments(nmf_static_t *, size_t owner, const nmf_static_scope_t *);
void nmf_fact_object(nmf_static_t *, const nmf_ast_root_t *, unsigned format);
void nmf_fact_root(nmf_static_t *, const nmf_ast_root_t *);

#endif
