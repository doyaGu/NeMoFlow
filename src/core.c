#include "behavior/model.h"
#include "language/frontend.h"

#include <stdlib.h>
#include <string.h>

typedef struct behavior {
    const char *name;
    nmf_behavior_t *model;
    size_t handlers, statements;
} behavior_t;

struct nmf_program {
    nmf_sources_t sources; /* The elaborated tree borrows from these. */
    nmf_ast_t *tree;
    behavior_t *behaviors;
    size_t count, capacity;
};

typedef struct source_set {
    const nmf_source_t *sources;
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

static nmf_status_t read_memory(void *user, const char *path, size_t limit,
                                     nmf_buffer_t *bytes, nmf_diagnostic_t *diagnostic)
{
    const source_set_t *set = user;
    for (size_t i = 0; i < set->count; ++i) {
        const nmf_source_t *source = &set->sources[i];
        if (strcmp(path + 1, source->path))
            continue;
        if (source->size > limit)
            return nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                   "E_FLOW_IMPORT: library source byte limit exceeded: %.150s",
                                   source->path);
        nmf_append(bytes, source->text, source->size);
        return bytes->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    }
    return nmf_core_error(diagnostic, NMF_SOURCE_UNAVAILABLE,
                           "E_FLOW_IMPORT: source unavailable: %.180s", path + 1);
}

static nmf_status_t load_sources(const nmf_source_t *sources, size_t count,
                                      nmf_sources_t *parsed, nmf_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < count; ++i) {
        if (!canonical_path(sources[i].path) || !sources[i].text)
            return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                   "E_FLOW_SOURCE: expected canonical source paths and text");
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(sources[i].path, sources[j].path))
                return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                       "E_FLOW_SOURCE: duplicate path %.180s", sources[i].path);
    }

    parsed->count = 1;
    nmf_source_unit_t *entry = &parsed->units[0];
    entry->tree = nmf_core_parse_tree(sources[0].text, sources[0].size, diagnostic);
    if (!entry->tree)
        return diagnostic->status;
    bool imports = false;
    for (size_t i = 0; i < entry->tree->root_count; i++)
        imports |= entry->tree->roots[i]->kind == NMF_ROOT_IMPORT;
    if (!imports)
        return NMF_OK;

    const size_t len = strlen(sources[0].path);
    entry->path = malloc(len + 2);
    if (!entry->path)
        return NMF_OUT_OF_MEMORY;
    entry->path[0] = '/';
    memcpy(entry->path + 1, sources[0].path, len + 1);
    source_set_t set = {.sources = sources, .count = count};
    return nmf_core_load_imports(parsed, read_memory, &set, diagnostic);
}

/* The statements of a block as a caller is told: the callback of a timer
 * counts where the timer is armed, and a read or write written inside an
 * `if let` counts as a statement of its own. */
static size_t statements(const nmf_behavior_t *b, nmf_actions_t actions)
{
    size_t count = actions.count;
    for (size_t i = 0; i < actions.count; i++) {
        const nmf_action_t *a = actions.items[i];
        switch (a->kind) {
        case NMF_ACTION_IF:
            count += statements(b, a->as.branch.then) + statements(b, a->as.branch.otherwise);
            break;
        case NMF_ACTION_UPDATE:
            count += statements(b, a->as.update);
            break;
        case NMF_ACTION_CASE:
            for (size_t j = 0; j < a->as.select.arm_count; j++)
                count += statements(b, a->as.select.arms[j].body);
            count += statements(b, a->as.select.fallback);
            break;
        case NMF_ACTION_FOR:
            count += statements(b, a->as.loop.body);
            break;
        case NMF_ACTION_MATCH:
            count += (a->as.match.action != NULL) + statements(b, a->as.match.then) +
                     statements(b, a->as.match.otherwise);
            break;
        case NMF_ACTION_ARM:
            count += statements(b, b->timers[a->as.arm.timer].body);
            break;
        default:
            break;
        }
    }
    return count;
}

static nmf_status_t check_behavior(nmf_program_t *program, const char *name,
                                        nmf_ast_items_t items, const nmf_source_t *source,
                                        nmf_diagnostic_t *diagnostic)
{
    if (program->count == program->capacity) {
        size_t capacity = program->capacity ? program->capacity * 2 : 4;
        behavior_t *next = realloc(program->behaviors, capacity * sizeof(*next));
        if (!next)
            return NMF_OUT_OF_MEMORY;
        program->behaviors = next;
        program->capacity = capacity;
    }
    nmf_diagnostics_t diagnostics = {0};
    nmf_behavior_t *model = nmf_behavior_check(items, source, &diagnostics);
    if (!model) {
        nmf_status_t status = nmf_diagnostics_report(
            &diagnostics, &program->sources.units[0].tree->source, diagnostic);
        nmf_diagnostics_release(&diagnostics);
        return status;
    }
    nmf_status_t status = NMF_OK;
    if (!nmf_behavior_check_conflicts(model, source, &diagnostics))
        status = nmf_diagnostics_report(&diagnostics, &program->sources.units[0].tree->source,
                                         diagnostic);
    nmf_diagnostics_release(&diagnostics);
    if (status != NMF_OK) {
        nmf_behavior_destroy(model);
        return status;
    }
    behavior_t *behavior = &program->behaviors[program->count++];
    *behavior = (behavior_t){.name = name, .model = model};
    for (size_t i = 0; i < model->reaction_count; i++)
        behavior->statements += statements(model, model->reactions[i].body);
    for (size_t i = 0; i < model->reaction_count; i++)
        behavior->handlers += model->reactions[i].trigger != NMF_TRIGGER_ENTER &&
                              model->reactions[i].trigger != NMF_TRIGGER_EXIT;
    return NMF_OK;
}

/* Check every behavior among the graphs of `items`. */
static nmf_status_t check_items(nmf_program_t *program, nmf_ast_items_t items,
                                     const nmf_source_t *source, nmf_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *item = items.data[i];
        if (item->kind != NMF_ITEM_GRAPH)
            continue;
        const nmf_source_t *written = item->origin ? item->origin : source;
        nmf_ast_items_t body = item->as.graph.items;
        nmf_status_t status =
            nmf_behavior_items(body)
                ? check_behavior(program, item->as.graph.name.text.data, body, written, diagnostic)
                : check_items(program, body, written, diagnostic);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

static nmf_status_t check_program(nmf_program_t *program, nmf_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < program->tree->root_count; i++) {
        const nmf_ast_root_t *root = program->tree->roots[i];
        if (root->kind != NMF_ROOT_OVERLAY && root->kind != NMF_ROOT_SCRIPT)
            continue;
        const nmf_source_t *written = root->origin ? root->origin : &program->tree->source;
        nmf_ast_items_t body = root->kind == NMF_ROOT_OVERLAY ? root->as.overlay.items
                                                                : root->as.script.items;
        nmf_status_t status =
            nmf_behavior_items(body)
                ? check_behavior(program, root->name.text.data, body, written, diagnostic)
                : check_items(program, body, written, diagnostic);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

nmf_status_t nmf_analyze(const nmf_source_t *sources, size_t count,
                                   nmf_program_t **out, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_t local = {0};
    if (!diagnostic)
        diagnostic = &local;
    *diagnostic = (nmf_diagnostic_t){0};
    if (out)
        *out = NULL;
    if (!sources || count == 0 || count > NMF_SOURCE_LIMIT || !out)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                               "E_FLOW_SOURCE: expected a bounded source set and program output");

    nmf_program_t *program = calloc(1, sizeof(*program));
    if (!program)
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_SOURCE: allocation failed");
    nmf_status_t status = load_sources(sources, count, &program->sources, diagnostic);
    if (status == NMF_OK) {
        nmf_diagnostics_t diagnostics = {0};
        program->tree = nmf_elaborate(NULL, &program->sources, &diagnostics);
        if (!program->tree)
            status = nmf_diagnostics_report(&diagnostics, &program->sources.units[0].tree->source,
                                             diagnostic);
        nmf_diagnostics_release(&diagnostics);
    }
    if (status == NMF_OK)
        status = check_program(program, diagnostic);

    if (status != NMF_OK) {
        nmf_program_destroy(program);
        if (status == NMF_OUT_OF_MEMORY && !diagnostic->detail[0])
            nmf_core_error(diagnostic, status, "E_FLOW_SOURCE: allocation failed");
        diagnostic->status = status;
        return status;
    }
    *out = program;
    return NMF_OK;
}

nmf_status_t nmf_program_print(const nmf_program_t *program,
                                         char **out, size_t *out_size)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (out_size)
        *out_size = 0;
    if (!program)
        return NMF_INVALID_ARGUMENT;
    return nmf_ast_print(program->tree, out, out_size);
}

size_t nmf_program_behavior_count(const nmf_program_t *program)
{
    return program ? program->count : 0;
}

bool nmf_program_behavior(const nmf_program_t *program, size_t index,
                                nmf_behavior_info_t *out)
{
    if (!program || index >= program->count || !out)
        return false;
    const behavior_t *behavior = &program->behaviors[index];
    const nmf_behavior_t *model = behavior->model;
    *out = (nmf_behavior_info_t){
        .name = behavior->name,
        .inputs = model->input_count, .outputs = model->output_count,
        .registers = model->register_count,
        .handlers = behavior->handlers, .statements = behavior->statements,
    };
    return true;
}

void nmf_program_destroy(nmf_program_t *program)
{
    if (!program)
        return;
    for (size_t i = 0; i < program->count; i++)
        nmf_behavior_destroy(program->behaviors[i].model);
    nmf_ast_destroy(program->tree);
    nmf_sources_dispose(&program->sources);
    free(program->behaviors);
    free(program);
}

void nmf_text_free(char *text)
{
    free(text);
}
