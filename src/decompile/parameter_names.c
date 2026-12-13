#include "parameter_names.h"
#include "../language/literal.h"
#include "../model/set.h"
#include <stdlib.h>
#include <string.h>

typedef struct naming {
    nmf_arena_t *arena;
    nmf_set_t taken;
    struct {
        nmf_ast_parameter_name_t *items;
        size_t count, capacity;
    } names;
    nmf_set_t ids;
} naming_t;

static bool take(naming_t *n, nmf_text_t text)
{
    nmf_text_t *key = nmf_arena_alloc(n->taken.arena, sizeof(*key));
    if (!key)
        return false;
    *key = text;
    return nmf_set_add(&n->taken, nmf_hash_text(text), key) != NULL;
}

static bool taken(const naming_t *n, nmf_text_t text)
{
    return nmf_set_find(&n->taken, nmf_hash_text(text), &text) != NULL;
}

/* Every declaration of the script, and every name a link of it writes
 * alone, so that no ref takes the place of one. */
static bool declarations(naming_t *n, const nmf_ast_record_t *list, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (list[i].symbol.text.data && !take(n, list[i].symbol.text))
            return false;
        const nmf_ast_item_t *v = list[i].item;
        nmf_text_t name;
        if (v && v->kind == NMF_ITEM_GRAPH && !declarations(n, v->as.graph.records, v->as.graph.record_count))
            return false;
        if (v && v->kind == NMF_ITEM_CONNECT &&
            ((nmf_ast_endpoint_name(v->as.connect.from, &name) && !take(n, name)) ||
             (nmf_ast_endpoint_name(v->as.connect.to, &name) && !take(n, name))))
            return false;
    }
    return true;
}

/* A name the reader can use: written as an identifier or a quoted name,
 * and no raw spelling the anchored body reserves. */
static bool usable(nmf_text_t name)
{
    return name.size && nmf_literal_valid_utf8(name) && !memchr(name.data, '\0', name.size) &&
           !nmf_text_is(name, "self") && !(name.size >= 2 && !memcmp(name.data, "o_", 2));
}

static bool same_id(const void *a, const void *b)
{
    return *(const uint32_t *)a == *(const uint32_t *)b;
}

static nmf_status_t name_one(naming_t *n, uint32_t id, nmf_saved_name_fn saved_name, nmf_saved_name_fn saved_type,
                             void *user)
{
    const uint32_t *seen = nmf_set_find(&n->ids, nmf_hash_u32(id), &id);
    if (seen)
        return NMF_OK;
    uint32_t *key = nmf_arena_alloc(n->ids.arena, sizeof(*key));
    if (!key)
        return NMF_OUT_OF_MEMORY;
    *key = id;
    if (!nmf_set_add(&n->ids, nmf_hash_u32(id), key))
        return NMF_OUT_OF_MEMORY;

    const char *saved = saved_name(user, id);
    nmf_text_t base = {saved, saved ? strlen(saved) : 0};
    if (!usable(base))
        base = (nmf_text_t){"parameter", sizeof("parameter") - 1};
    nmf_buffer_t candidate = {0};
    nmf_append(&candidate, base.data, base.size);
    if (taken(n, (nmf_text_t){candidate.data, candidate.size}))
        nmf_printf(&candidate, "_%u", id);
    const size_t stem = candidate.size;
    for (unsigned k = 2; !candidate.failed && taken(n, (nmf_text_t){candidate.data, candidate.size}); k++) {
        candidate.size = stem;
        nmf_printf(&candidate, "_%u", k);
    }
    if (candidate.failed) {
        free(candidate.data);
        return NMF_OUT_OF_MEMORY;
    }
    nmf_text_t text = nmf_arena_text(n->arena, candidate.data, candidate.size);
    free(candidate.data);
    if (!text.data || !take(n, text))
        return NMF_OUT_OF_MEMORY;
    if (n->names.count == n->names.capacity) {
        const size_t capacity = n->names.capacity ? n->names.capacity * 2 : 16;
        nmf_ast_parameter_name_t *grown = nmf_arena_alloc(n->arena, capacity * sizeof(*grown));
        if (!grown)
            return NMF_OUT_OF_MEMORY;
        if (n->names.count)
            memcpy(grown, n->names.items, n->names.count * sizeof(*grown));
        n->names.items = grown;
        n->names.capacity = capacity;
    }
    const char *type = saved_type(user, id);
    nmf_text_t type_text = {0};
    if (type) {
        type_text = nmf_arena_text(n->arena, type, strlen(type));
        if (!type_text.data)
            return NMF_OUT_OF_MEMORY;
    }
    n->names.items[n->names.count++] =
        (nmf_ast_parameter_name_t){.name = {.text = text}, .type = {.text = type_text}, .file_id = id};
    return NMF_OK;
}

static nmf_status_t uses(naming_t *n, const nmf_ast_record_t *list, size_t count, nmf_saved_name_fn saved_name,
                         nmf_saved_name_fn saved_type, void *user)
{
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_item_t *v = list[i].item;
        nmf_status_t status = NMF_OK;
        if (v && v->kind == NMF_ITEM_GRAPH)
            status = uses(n, v->as.graph.records, v->as.graph.record_count, saved_name, saved_type, user);
        else if (v && v->kind == NMF_ITEM_CONNECT) {
            const uint32_t from = nmf_ast_file_selector(v->as.connect.from);
            const uint32_t to = nmf_ast_file_selector(v->as.connect.to);
            if (from)
                status = name_one(n, from, saved_name, saved_type, user);
            if (status == NMF_OK && to)
                status = name_one(n, to, saved_name, saved_type, user);
        }
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

nmf_status_t nmf_decompile_parameter_names(nmf_ast_t *tree, nmf_saved_name_fn saved_name,
                                           nmf_saved_name_fn saved_type, void *user)
{
    nmf_status_t status = NMF_OK;
    for (size_t r = 0; r < tree->root_count && status == NMF_OK; r++) {
        nmf_ast_root_t *root = tree->roots[r];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        nmf_arena_t scratch = {0};
        naming_t n = {.arena = &tree->arena,
                      .taken = {.arena = &scratch, .same = nmf_set_same_text},
                      .ids = {.arena = &scratch, .same = same_id}};
        if (!declarations(&n, root->as.script.records, root->as.script.record_count))
            status = NMF_OUT_OF_MEMORY;
        if (status == NMF_OK)
            status = uses(&n, root->as.script.records, root->as.script.record_count, saved_name, saved_type, user);
        if (status == NMF_OK) {
            root->as.script.parameter_names = n.names.items;
            root->as.script.parameter_name_count = n.names.count;
        }
        nmf_arena_release(&scratch);
    }
    return status;
}
