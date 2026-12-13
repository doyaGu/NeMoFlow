#ifndef NMF_SELECTOR_H
#define NMF_SELECTOR_H

#include "ast.h"

#include <string.h>

/* A stored identity selector is a single call, not an arbitrary path. */
static inline const nmf_ast_argument_t *nmf_selector_argument(const nmf_ast_expr_t *e,
                                                              const char *constructor)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.count != 1 ||
        !nmf_text_is(e->as.path.name.text, constructor))
        return NULL;
    const nmf_ast_postfix_t *call = e->as.path.postfix;
    return call->kind == NMF_POSTFIX_CALL && call->as.call.count == 1 ? call->as.call.items : NULL;
}

static inline bool nmf_selector_file_id_key(const nmf_ast_expr_t *key)
{
    return key && key->kind == NMF_EXPR_PATH && !key->as.path.count &&
           nmf_text_is(key->as.path.name.text, "file_id");
}

static inline uint32_t nmf_selector_file_id(const nmf_ast_argument_t *arg)
{
    const nmf_ast_expr_t *e = arg ? arg->value : NULL;
    if (!arg || !nmf_selector_file_id_key(arg->key) || !e || e->kind != NMF_EXPR_VALUE ||
        e->as.value->kind != NMF_VALUE_UNSIGNED || e->as.value->as.unsigned_integer > UINT32_MAX)
        return 0;
    return (uint32_t)e->as.value->as.unsigned_integer;
}

/* The stored-value profile reserves UINT32_MAX as well as zero. */
static inline uint32_t nmf_selector_stored_id(const nmf_ast_argument_t *arg)
{
    uint32_t id = nmf_selector_file_id(arg);
    return id == UINT32_MAX ? 0 : id;
}

/* Names are passed to the host as C strings. Never accept a truncated name. */
static inline const char *nmf_selector_name(const nmf_ast_argument_t *arg)
{
    const nmf_ast_expr_t *e = arg && !arg->key ? arg->value : NULL;
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_STRING)
        return NULL;
    nmf_text_t name = e->as.value->as.text;
    return name.size && !memchr(name.data, '\0', name.size) ? name.data : NULL;
}

typedef struct nmf_path_segment {
    const nmf_ast_value_t *name;
    bool indexed;
    uint64_t occurrence;
} nmf_path_segment_t;

typedef struct nmf_path_selector {
    uint32_t file_id;
    nmf_path_segment_t segments[NMF_GRAPH_DEPTH_MAX];
    size_t count;
} nmf_path_selector_t;

/* Accept a file ID, a single segment or a list. Values must already have
 * been resolved by the source elaborator when they contain static names. */
bool nmf_selector_path(const nmf_ast_argument_t *, nmf_path_selector_t *);
const char *nmf_selector_segment_name(nmf_arena_t *, const nmf_path_segment_t *);
#endif
