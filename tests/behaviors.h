/* For tests: every checked behavior of one source text. */
#ifndef NMF_TEST_BEHAVIORS_H
#define NMF_TEST_BEHAVIORS_H

#include "../src/behavior/model.h"
#include "../src/language/frontend.h"
#include "../src/documents/objects.h"
#include "libraries.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct behavior_set {
    nmf_sources_t sources;
    nmf_ast_t *tree;
    struct {
        const char *name;
        nmf_ast_items_t declarations; /* What the model was checked from. */
        nmf_behavior_t *model;
    } *items;
    size_t count, capacity;
    char error[300];
} behavior_set_t;

static void behaviors_close(behavior_set_t *set)
{
    for (size_t i = 0; i < set->count; i++)
        nmf_behavior_destroy(set->items[i].model);
    free(set->items);
    nmf_ast_destroy(set->tree);
    nmf_sources_dispose(&set->sources);
    memset(set, 0, sizeof(*set));
}

static bool behaviors_collect(behavior_set_t *set, nmf_ast_items_t items, const char *name,
                              const nmf_source_t *source, nmf_diagnostics_t *diagnostics)
{
    if (!nmf_ast_behavior_items(items)) {
        for (size_t i = 0; i < items.count; i++) {
            const nmf_ast_item_t *item = items.data[i];
            if (item->kind == NMF_ITEM_GRAPH &&
                !behaviors_collect(set, item->as.graph.items, item->as.graph.name.text.data,
                                   item->origin ? item->origin : source, diagnostics))
                return false;
        }
        return true;
    }
    if (set->count == set->capacity) {
        size_t capacity = set->capacity ? set->capacity * 2 : 4;
        void *grown = realloc(set->items, capacity * sizeof(*set->items));
        if (!grown)
            return false;
        set->items = grown;
        set->capacity = capacity;
    }
    nmf_behavior_t *model = nmf_behavior_check(items, nmf_ast_items_origin(items, source), diagnostics);
    if (!model)
        return false;
    set->items[set->count].name = name;
    set->items[set->count].declarations = items;
    set->items[set->count++].model = model;
    return true;
}

/* Engine probes also resolve library imports. The isolated model corpus
 * deliberately keeps its original single-text contract. */
static bool behaviors_open_source(behavior_set_t *set, const char *text, size_t size,
                                  bool libraries)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_diagnostics_t diagnostics = {0};
    memset(set, 0, sizeof(*set));
    nmf_source_t source = {libraries ? "main.nmf" : NULL, text, size};
    bool ok = (libraries ? nmf_sources_load(&source, 1, test_libraries(), &set->sources, &diagnostic)
                         : nmf_core_parse_entry(&set->sources, source, test_libraries(), &diagnostic)) == NMF_OK;
    const nmf_source_t *entry = ok ? &set->sources.units[0].tree->source : NULL;
    if (ok)
        ok = (set->tree = nmf_elaborate(NULL, nmf_behavior_check_items, &nmf_document_hooks, &set->sources, NULL, &diagnostics)) != NULL;
    for (size_t i = 0; ok && i < set->tree->root_count; i++) {
        const nmf_ast_root_t *root = set->tree->roots[i];
        const nmf_source_t *source = root->origin ? root->origin : entry;
        if (root->kind == NMF_ROOT_SCRIPT)
            ok = behaviors_collect(set, root->as.script.items, root->name.text.data, source,
                                   &diagnostics);
        else if (root->kind == NMF_ROOT_OVERLAY)
            ok = behaviors_collect(set, root->as.overlay.items, root->name.text.data, source,
                                   &diagnostics);
    }
    if (!ok) {
        if (diagnostics.count)
            nmf_diagnostics_report(&diagnostics, entry, &diagnostic);
        behaviors_close(set);
        snprintf(set->error, sizeof(set->error), "%s",
                 diagnostic.detail ? diagnostic.detail : "diagnostic unavailable");
    }
    nmf_diagnostic_release(&diagnostic);
    nmf_diagnostics_release(&diagnostics);
    return ok;
}

static inline bool behaviors_open(behavior_set_t *set, const char *text, size_t size)
{
    return behaviors_open_source(set, text, size, false);
}

#endif
