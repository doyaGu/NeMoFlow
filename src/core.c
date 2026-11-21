#include "behavior/model.h"
#include "language/frontend.h"

#include <stdlib.h>
#include <string.h>

typedef struct behavior {
    const char *name;
    flow_behavior_t *model;
    size_t handlers, statements;
} behavior_t;

struct nemoflow_program {
    flow_sources_t sources; /* The elaborated tree borrows from these. */
    flow_ast_t *tree;
    behavior_t *behaviors;
    size_t count, capacity;
};

typedef struct source_set {
    const nemoflow_source_t *sources;
    size_t count;
} source_set_t;

static bool canonical_path(const char *path)
{
    if (!path || !*path || strlen(path) > 4096 || strpbrk(path, "\\:"))
        return false;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        if (*p < 32 || *p == 127)
            return false;

    const char *part = path;
    for (;;) {
        const char *slash = strchr(part, '/');
        size_t len = slash ? (size_t)(slash - part) : strlen(part);
        if (!len || (len == 1 && *part == '.') || (len == 2 && !memcmp(part, "..", 2)))
            return false;
        if (!slash)
            return true;
        part = slash + 1;
    }
}

static nemoflow_status_t read_memory(void *user, const char *path, size_t limit,
                                     flow_buffer_t *bytes, nemoflow_diagnostic_t *diagnostic)
{
    const source_set_t *set = user;
    for (size_t i = 0; i < set->count; ++i) {
        const nemoflow_source_t *source = &set->sources[i];
        if (strcmp(path + 1, source->path))
            continue;
        if (source->size > limit)
            return flow_core_error(diagnostic, NEMOFLOW_INVALID_SOURCE,
                                   "E_FLOW_IMPORT: library source byte limit exceeded: %.150s",
                                   source->path);
        flow_append(bytes, source->text, source->size);
        return bytes->failed ? NEMOFLOW_OUT_OF_MEMORY : NEMOFLOW_OK;
    }
    return flow_core_error(diagnostic, NEMOFLOW_SOURCE_UNAVAILABLE,
                           "E_FLOW_IMPORT: source unavailable: %.180s", path + 1);
}

static nemoflow_status_t load_sources(const nemoflow_source_t *sources, size_t count,
                                      flow_sources_t *parsed, nemoflow_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < count; ++i) {
        if (!canonical_path(sources[i].path) || !sources[i].text)
            return flow_core_error(diagnostic, NEMOFLOW_INVALID_ARGUMENT,
                                   "E_FLOW_SOURCE: expected canonical source paths and text");
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(sources[i].path, sources[j].path))
                return flow_core_error(diagnostic, NEMOFLOW_INVALID_ARGUMENT,
                                       "E_FLOW_SOURCE: duplicate path %.180s", sources[i].path);
    }

    parsed->count = 1;
    flow_source_unit_t *entry = &parsed->units[0];
    entry->tree = flow_core_parse_tree(sources[0].text, sources[0].size, diagnostic);
    if (!entry->tree)
        return diagnostic->status;
    bool imports = false;
    for (size_t i = 0; i < entry->tree->root_count; i++)
        imports |= entry->tree->roots[i]->kind == FLOW_ROOT_IMPORT;
    if (!imports)
        return NEMOFLOW_OK;

    const size_t len = strlen(sources[0].path);
    entry->path = malloc(len + 2);
    if (!entry->path)
        return NEMOFLOW_OUT_OF_MEMORY;
    entry->path[0] = '/';
    memcpy(entry->path + 1, sources[0].path, len + 1);
    source_set_t set = {.sources = sources, .count = count};
    return flow_core_load_imports(parsed, read_memory, &set, diagnostic);
}

/* The statements of a block as a caller is told: the callback of a timer
 * counts where the timer is armed, and a read or write written inside an
 * `if let` counts as a statement of its own. */
static size_t statements(const flow_behavior_t *b, flow_actions_t actions)
{
    size_t count = actions.count;
    for (size_t i = 0; i < actions.count; i++) {
        const flow_action_t *a = actions.items[i];
        switch (a->kind) {
        case FLOW_ACTION_IF:
            count += statements(b, a->as.branch.then) + statements(b, a->as.branch.otherwise);
            break;
        case FLOW_ACTION_UPDATE:
            count += statements(b, a->as.update);
            break;
        case FLOW_ACTION_CASE:
            for (size_t j = 0; j < a->as.select.arm_count; j++)
                count += statements(b, a->as.select.arms[j].body);
            count += statements(b, a->as.select.fallback);
            break;
        case FLOW_ACTION_FOR:
            count += statements(b, a->as.loop.body);
            break;
        case FLOW_ACTION_MATCH:
            count += (a->as.match.action != NULL) + statements(b, a->as.match.then) +
                     statements(b, a->as.match.otherwise);
            break;
        case FLOW_ACTION_ARM:
            count += statements(b, b->timers[a->as.arm.timer].body);
            break;
        default:
            break;
        }
    }
    return count;
}

static nemoflow_status_t check_behavior(nemoflow_program_t *program, const char *name,
                                        flow_ast_items_t items, const flow_source_t *source,
                                        nemoflow_diagnostic_t *diagnostic)
{
    if (program->count == program->capacity) {
        size_t capacity = program->capacity ? program->capacity * 2 : 4;
        behavior_t *next = realloc(program->behaviors, capacity * sizeof(*next));
        if (!next)
            return NEMOFLOW_OUT_OF_MEMORY;
        program->behaviors = next;
        program->capacity = capacity;
    }
    flow_diagnostics_t diagnostics = {0};
    flow_behavior_t *model = flow_behavior_check(items, source, &diagnostics);
    if (!model) {
        nemoflow_status_t status = flow_diagnostics_report(
            &diagnostics, &program->sources.units[0].tree->source, diagnostic);
        flow_diagnostics_release(&diagnostics);
        return status;
    }
    nemoflow_status_t status = NEMOFLOW_OK;
    if (!flow_behavior_check_conflicts(model, source, &diagnostics))
        status = flow_diagnostics_report(&diagnostics, &program->sources.units[0].tree->source,
                                         diagnostic);
    flow_diagnostics_release(&diagnostics);
    if (status != NEMOFLOW_OK) {
        flow_behavior_destroy(model);
        return status;
    }
    behavior_t *behavior = &program->behaviors[program->count++];
    *behavior = (behavior_t){.name = name, .model = model};
    for (size_t i = 0; i < model->reaction_count; i++)
        behavior->statements += statements(model, model->reactions[i].body);
    for (size_t i = 0; i < model->reaction_count; i++)
        behavior->handlers += model->reactions[i].trigger != FLOW_TRIGGER_ENTER &&
                              model->reactions[i].trigger != FLOW_TRIGGER_EXIT;
    return NEMOFLOW_OK;
}

/* Check every behavior among the graphs of `items`. */
static nemoflow_status_t check_items(nemoflow_program_t *program, flow_ast_items_t items,
                                     const flow_source_t *source, nemoflow_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *item = items.data[i];
        if (item->kind != FLOW_ITEM_GRAPH)
            continue;
        const flow_source_t *written = item->origin ? item->origin : source;
        flow_ast_items_t body = item->as.graph.items;
        nemoflow_status_t status =
            flow_behavior_items(body)
                ? check_behavior(program, item->as.graph.name.text.data, body, written, diagnostic)
                : check_items(program, body, written, diagnostic);
        if (status != NEMOFLOW_OK)
            return status;
    }
    return NEMOFLOW_OK;
}

static nemoflow_status_t check_program(nemoflow_program_t *program, nemoflow_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < program->tree->root_count; i++) {
        const flow_ast_root_t *root = program->tree->roots[i];
        if (root->kind != FLOW_ROOT_OVERLAY && root->kind != FLOW_ROOT_SCRIPT)
            continue;
        const flow_source_t *written = root->origin ? root->origin : &program->tree->source;
        flow_ast_items_t body = root->kind == FLOW_ROOT_OVERLAY ? root->as.overlay.items
                                                                : root->as.script.items;
        nemoflow_status_t status =
            flow_behavior_items(body)
                ? check_behavior(program, root->name.text.data, body, written, diagnostic)
                : check_items(program, body, written, diagnostic);
        if (status != NEMOFLOW_OK)
            return status;
    }
    return NEMOFLOW_OK;
}

nemoflow_status_t nemoflow_analyze(const nemoflow_source_t *sources, size_t count,
                                   nemoflow_program_t **out, nemoflow_diagnostic_t *diagnostic)
{
    nemoflow_diagnostic_t local = {0};
    if (!diagnostic)
        diagnostic = &local;
    *diagnostic = (nemoflow_diagnostic_t){0};
    if (out)
        *out = NULL;
    if (!sources || count == 0 || count > FLOW_SOURCE_LIMIT || !out)
        return flow_core_error(diagnostic, NEMOFLOW_INVALID_ARGUMENT,
                               "E_FLOW_SOURCE: expected a bounded source set and program output");

    nemoflow_program_t *program = calloc(1, sizeof(*program));
    if (!program)
        return flow_core_error(diagnostic, NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_SOURCE: allocation failed");
    nemoflow_status_t status = load_sources(sources, count, &program->sources, diagnostic);
    if (status == NEMOFLOW_OK) {
        flow_diagnostics_t diagnostics = {0};
        program->tree = flow_elaborate(NULL, &program->sources, &diagnostics);
        if (!program->tree)
            status = flow_diagnostics_report(&diagnostics, &program->sources.units[0].tree->source,
                                             diagnostic);
        flow_diagnostics_release(&diagnostics);
    }
    if (status == NEMOFLOW_OK)
        status = check_program(program, diagnostic);

    if (status != NEMOFLOW_OK) {
        nemoflow_program_destroy(program);
        if (status == NEMOFLOW_OUT_OF_MEMORY && !diagnostic->detail[0])
            flow_core_error(diagnostic, status, "E_FLOW_SOURCE: allocation failed");
        diagnostic->status = status;
        return status;
    }
    *out = program;
    return NEMOFLOW_OK;
}

nemoflow_status_t nemoflow_program_print(const nemoflow_program_t *program,
                                         char **out, size_t *out_size)
{
    if (!out)
        return NEMOFLOW_INVALID_ARGUMENT;
    *out = NULL;
    if (out_size)
        *out_size = 0;
    if (!program)
        return NEMOFLOW_INVALID_ARGUMENT;
    return flow_ast_print(program->tree, out, out_size);
}

size_t nemoflow_program_behavior_count(const nemoflow_program_t *program)
{
    return program ? program->count : 0;
}

bool nemoflow_program_behavior(const nemoflow_program_t *program, size_t index,
                                nemoflow_behavior_info_t *out)
{
    if (!program || index >= program->count || !out)
        return false;
    const behavior_t *behavior = &program->behaviors[index];
    const flow_behavior_t *model = behavior->model;
    *out = (nemoflow_behavior_info_t){
        .name = behavior->name,
        .inputs = model->input_count, .outputs = model->output_count,
        .registers = model->register_count,
        .handlers = behavior->handlers, .statements = behavior->statements,
    };
    return true;
}

void nemoflow_program_destroy(nemoflow_program_t *program)
{
    if (!program)
        return;
    for (size_t i = 0; i < program->count; i++)
        flow_behavior_destroy(program->behaviors[i].model);
    flow_ast_destroy(program->tree);
    flow_sources_dispose(&program->sources);
    free(program->behaviors);
    free(program);
}

void nemoflow_text_free(char *text)
{
    free(text);
}
