#include "language/behavior.h"

#include <stdlib.h>
#include <string.h>

typedef struct behavior {
    const char *name;
    flow_rtl_t ir;
} behavior_t;

struct nemoflow_program {
    yyjson_mut_doc *expanded;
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
    entry->ast = flow_core_parse(sources[0].text, sources[0].size, diagnostic);
    if (!entry->ast)
        return diagnostic->status;
    nemoflow_status_t status = flow_core_names_valid(entry->ast, diagnostic);
    if (status != NEMOFLOW_OK || !flow_source_has_imports(entry->ast))
        return status;

    const size_t len = strlen(sources[0].path);
    entry->path = malloc(len + 2);
    if (!entry->path)
        return NEMOFLOW_OUT_OF_MEMORY;
    entry->path[0] = '/';
    memcpy(entry->path + 1, sources[0].path, len + 1);
    source_set_t set = {.sources = sources, .count = count};
    return flow_core_load_imports(parsed, read_memory, &set, diagnostic);
}

static nemoflow_status_t check_behavior(nemoflow_program_t *program, yyjson_mut_val *node,
                                        yyjson_mut_val *items, nemoflow_diagnostic_t *diagnostic)
{
    if (program->count == program->capacity) {
        size_t capacity = program->capacity ? program->capacity * 2 : 4;
        behavior_t *next = realloc(program->behaviors, capacity * sizeof(*next));
        if (!next)
            return NEMOFLOW_OUT_OF_MEMORY;
        program->behaviors = next;
        program->capacity = capacity;
    }
    behavior_t *behavior = &program->behaviors[program->count];
    behavior->name = yyjson_mut_get_str(yyjson_mut_obj_get(node, "name"));
    nemoflow_status_t status = flow_core_check_rtl(items, &behavior->ir, FLOW_LANGUAGE_ALL,
                                                  diagnostic);
    if (status == NEMOFLOW_OK)
        program->count++;
    return status;
}

static nemoflow_status_t check_items(nemoflow_program_t *program, yyjson_mut_val *items,
                                     nemoflow_diagnostic_t *diagnostic)
{
    size_t i, n;
    yyjson_mut_val *node;
    yyjson_mut_arr_foreach(items, i, n, node)
    {
        yyjson_mut_val *body = yyjson_mut_obj_get(node, "items");
        nemoflow_status_t status = flow_rtl_items(body)
            ? check_behavior(program, node, body, diagnostic)
            : check_items(program, body, diagnostic);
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
    flow_sources_t parsed = {0};
    nemoflow_status_t status = load_sources(sources, count, &parsed, diagnostic);
    if (status == NEMOFLOW_OK)
        status = flow_core_expand(NULL, &parsed, &program->expanded, diagnostic);
    flow_sources_dispose(&parsed);
    if (status == NEMOFLOW_OK)
        status = check_items(program, yyjson_mut_doc_get_root(program->expanded), diagnostic);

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
    return flow_core_print(program->expanded, out, out_size);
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
    const flow_rtl_t *ir = &behavior->ir;
    size_t handlers = ir->event_count;
    for (size_t i = 0; i <= FLOW_IR_FRAME_ENTRY; ++i)
        handlers += ir->entries[i] >= 0;
    *out = (nemoflow_behavior_info_t){
        .name = behavior->name,
        .inputs = ir->input_count, .outputs = ir->output_count, .registers = ir->reg_count,
        .handlers = handlers, .statements = ir->stmt_count,
    };
    return true;
}

void nemoflow_program_destroy(nemoflow_program_t *program)
{
    if (!program)
        return;
    yyjson_mut_doc_free(program->expanded);
    free(program->behaviors);
    free(program);
}

void nemoflow_text_free(char *text)
{
    free(text);
}
