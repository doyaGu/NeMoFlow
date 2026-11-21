/* For tests: every checked behavior of one source text. */
#ifndef NEMOFLOW_TEST_BEHAVIORS_H
#define NEMOFLOW_TEST_BEHAVIORS_H

#include "../src/behavior/model.h"
#include "../src/language/frontend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct behavior_set {
    flow_sources_t sources;
    flow_ast_t *tree;
    struct {
        const char *name;
        flow_ast_items_t declarations; /* What the model was checked from. */
        flow_behavior_t *model;
    } *items;
    size_t count, capacity;
    char error[300];
} behavior_set_t;

static void behaviors_close(behavior_set_t *set)
{
    for (size_t i = 0; i < set->count; i++)
        flow_behavior_destroy(set->items[i].model);
    free(set->items);
    flow_ast_destroy(set->tree);
    flow_sources_dispose(&set->sources);
    memset(set, 0, sizeof(*set));
}

static bool behaviors_collect(behavior_set_t *set, flow_ast_items_t items, const char *name,
                              const flow_source_t *source, flow_diagnostics_t *diagnostics)
{
    if (!flow_behavior_items(items)) {
        for (size_t i = 0; i < items.count; i++) {
            const flow_ast_item_t *item = items.data[i];
            if (item->kind == FLOW_ITEM_GRAPH &&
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
    flow_behavior_t *model = flow_behavior_check(items, source, diagnostics);
    if (!model)
        return false;
    set->items[set->count].name = name;
    set->items[set->count].declarations = items;
    set->items[set->count++].model = model;
    return true;
}

/* Parse, elaborate and check a source that imports nothing. On failure
 * `error` says why and the set is empty. */
static bool behaviors_open(behavior_set_t *set, const char *text, size_t size)
{
    nemoflow_diagnostic_t diagnostic = {0};
    flow_diagnostics_t diagnostics = {0};
    memset(set, 0, sizeof(*set));
    set->sources.count = 1;
    set->sources.units[0].tree = flow_core_parse_tree(text, size, &diagnostic);
    bool ok = set->sources.units[0].tree != NULL;
    const flow_source_t *entry = ok ? &set->sources.units[0].tree->source : NULL;
    if (ok)
        ok = (set->tree = flow_elaborate(NULL, &set->sources, &diagnostics)) != NULL;
    for (size_t i = 0; ok && i < set->tree->root_count; i++) {
        const flow_ast_root_t *root = set->tree->roots[i];
        const flow_source_t *source = root->origin ? root->origin : entry;
        if (root->kind == FLOW_ROOT_SCRIPT)
            ok = behaviors_collect(set, root->as.script.items, root->name.text.data, source,
                                   &diagnostics);
        else if (root->kind == FLOW_ROOT_OVERLAY)
            ok = behaviors_collect(set, root->as.overlay.items, root->name.text.data, source,
                                   &diagnostics);
    }
    if (!ok) {
        if (diagnostics.count)
            flow_diagnostics_report(&diagnostics, entry, &diagnostic);
        char detail[sizeof(diagnostic.detail)];
        memcpy(detail, diagnostic.detail, sizeof(detail));
        behaviors_close(set);
        snprintf(set->error, sizeof(set->error), "%s", detail[0] ? detail : "out of memory");
    }
    flow_diagnostics_release(&diagnostics);
    return ok;
}

#endif
