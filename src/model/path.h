#ifndef NMF_MODEL_PATH_H
#define NMF_MODEL_PATH_H

#include "arena.h"
#include <stdint.h>
#include <string.h>

/* Dotted graph paths, such as "script.graph.node", as lifted documents name
 * a behavior or a graph's parameter. */

/* Object symbols may contain dots. A reference key therefore uses NUL
 * between segments (forbidden in names), and always carries its length.
 * Only synthesized local parameter symbols use a literal dot. */
static inline nmf_text_t nmf_path_join_with(nmf_arena_t *arena, nmf_text_t outer, nmf_text_t inner, char sep)
{
    if (!outer.size)
        return inner;
    if (outer.size > SIZE_MAX - 2 || inner.size > SIZE_MAX - 2 - outer.size)
        return (nmf_text_t){0};
    char *t = nmf_arena_alloc(arena, outer.size + inner.size + 2);
    if (!t)
        return (nmf_text_t){0};
    memcpy(t, outer.data, outer.size);
    t[outer.size] = sep;
    if (inner.size)
        memcpy(t + outer.size + 1, inner.data, inner.size);
    t[outer.size + 1 + inner.size] = 0;
    return (nmf_text_t){t, outer.size + 1 + inner.size};
}
static inline nmf_text_t nmf_path_join(nmf_arena_t *arena, nmf_text_t outer, nmf_text_t inner)
{
    return nmf_path_join_with(arena, outer, inner, '.');
}
static inline nmf_text_t nmf_ref_join(nmf_arena_t *arena, nmf_text_t outer, nmf_text_t inner)
{
    return nmf_path_join_with(arena, outer, inner, 0);
}
/* The path without its last name; empty for a single name. */
static inline nmf_text_t nmf_path_parent_of(nmf_text_t path, char sep)
{
    size_t n = path.size;
    while (n && path.data[n - 1] != sep)
        n--;
    return (nmf_text_t){path.data, n ? n - 1 : 0};
}
static inline nmf_text_t nmf_path_parent(nmf_text_t path)
{
    return nmf_path_parent_of(path, '.');
}
static inline nmf_text_t nmf_ref_parent(nmf_text_t path)
{
    return nmf_path_parent_of(path, 0);
}
/* How many names the path has. */
static inline size_t nmf_path_depth(nmf_text_t path)
{
    size_t d = path.size ? 1 : 0;
    for (size_t i = 0; i < path.size; i++)
        d += path.data[i] == '.';
    return d;
}

#endif
