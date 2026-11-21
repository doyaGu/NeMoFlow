/* Regression corpus for the language front end.
 *
 *   corpus_test check LIST    compare every source in LIST with its .golden
 *   corpus_test update LIST   rewrite the .golden files
 *   corpus_test dump SOURCE   print the full observations for one source
 *
 * LIST holds one source path per line. A golden stores digests of the parsed
 * tree, the canonical text and the expanded program, the analysis outcome,
 * a digest of what each behavior does under a fixed series of accesses, and
 * a digest of the diagnostics produced by damaged copies of the source. */
#include "nemoflow/core.h"

#include "../src/behavior/interpret.h"
#include "../src/synthesis/native.h"
#include "behaviors.h"
#include "tree_dump.h"

enum { DAMAGE_POINTS = 256 };

static bool read_file(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    flow_buffer_t b = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        flow_append(&b, chunk, n);
    bool ok = !ferror(f) && !b.failed;
    fclose(f);
    if (ok)
        flow_append(&b, "", 1);
    if (!ok || b.failed) {
        free(b.data);
        return false;
    }
    *data = b.data;
    *size = b.size - 1;
    return true;
}

static void digest(flow_buffer_t *out, const char *label, const char *data, size_t size)
{
    char hex[65];
    flow_sha256(data, size, hex);
    flow_printf(out, "%s sha256=%s size=%zu\n", label, hex, size);
}

static void outcome(flow_buffer_t *out, nemoflow_status_t status, const nemoflow_diagnostic_t *d)
{
    if (status == NEMOFLOW_OK)
        flow_printf(out, "status=0\n");
    else
        flow_printf(out, "status=%d line=%zu column=%zu detail=%s\n", (int)status, d->line,
                    d->column, d->detail);
}

/* Run a behavior through the same accesses every time: start, each input
 * alone, all inputs together, quiet frames for its timers, a repeated access
 * within a frame, stop, and a restart that arrives with inputs. Messages it
 * waits for are delivered twice. With `steps` the bodies run from that form. */
static void exercise(const flow_behavior_t *b, const flow_steps_t *steps, flow_buffer_t *log,
                     unsigned *visits, unsigned *faults, unsigned *pulses)
{
    flow_world_t *world = flow_world_create(b);
    flow_interpreter_t *in = !world ? NULL
                             : steps ? flow_interpreter_create_steps(steps, world)
                                    : flow_interpreter_create(b, world);
    if (!in) {
        flow_world_destroy(world);
        log->failed = true;
        return;
    }
    const float origin[3] = {0};
    for (size_t i = 0; i < b->column_count; i++)
        flow_world_array_rows(world, b->columns[i].array.data, 2);
    for (size_t i = 0; i < b->entity_count; i++)
        flow_world_entity(world, b->entities[i].name.data, true, origin);
    uint32_t start = b->start >= 0 ? UINT32_C(1) << b->start : 0;
    uint32_t stop = b->stop >= 0 ? UINT32_C(1) << b->stop : 0;
    uint32_t every = b->input_count >= 32 ? UINT32_MAX : (UINT32_C(1) << b->input_count) - 1;
    uint32_t others = every & ~(start | stop);
    uint64_t frame = 1, wall = 0;
#define VISIT(inputs)                                                                              \
    do {                                                                                           \
        wall += 16000000;                                                                          \
        flow_world_wall_clock(world, true, wall);                                                  \
        flow_printf(log, "# frame %llu inputs %x\n", (unsigned long long)frame,                    \
                    (unsigned)(inputs));                                                           \
        flow_visit_result_t r_ = flow_interpreter_visit(in, (inputs), frame, 16, log);             \
        *visits += 1;                                                                              \
        *faults += r_.fault;                                                                       \
        *pulses += r_.pulses;                                                                      \
    } while (0)
#define DELIVER()                                                                                  \
    for (size_t i = 0; i < b->reaction_count; i++)                                                 \
        if (b->reactions[i].trigger == FLOW_TRIGGER_MESSAGE) {                                     \
            const flow_reaction_t *r = &b->reactions[i];                                           \
            flow_interpreter_deliver(in, r->message.data,                                          \
                                     r->entity >= 0   ? b->entities[r->entity].object.data         \
                                     : r->target.size ? r->target.data                             \
                                                      : NULL);                                     \
        }
    VISIT(start);
    for (size_t i = 0; i < b->input_count; i++)
        if (others >> i & 1u) {
            frame++;
            VISIT(UINT32_C(1) << i);
        }
    frame++;
    VISIT(others);
    DELIVER();
    for (int i = 0; i < 3; i++) {
        frame++;
        VISIT(0);
    }
    VISIT(others);
    frame++;
    VISIT(stop | others);
    VISIT(start | others);
    DELIVER();
    for (int i = 0; i < 2; i++) {
        frame++;
        VISIT(0);
    }
#undef VISIT
#undef DELIVER
    flow_interpreter_destroy(in);
    flow_world_destroy(world);
}

/* Parse a copy of the source with bytes [at, at + removed) taken out. */
static void damaged(flow_buffer_t *log, const char *source, size_t size, size_t at, size_t removed,
                    char *scratch)
{
    memcpy(scratch, source, at);
    memcpy(scratch + at, source + at + removed, size - at - removed);
    size_t n = size - removed;
    nemoflow_diagnostic_t d = {0};
    flow_ast_t *tree = flow_core_parse_tree(scratch, n, &d);
    yyjson_mut_doc *doc = tree ? tree_dump(tree) : NULL;
    flow_ast_destroy(tree);
    flow_printf(log, "%zu-%zu ", at, removed);
    if (doc) {
        char *json = yyjson_mut_write(doc, 0, NULL);
        char hex[65];
        flow_sha256(json ? json : "", json ? strlen(json) : 0, hex);
        flow_printf(log, "ok %s\n", hex);
        free(json);
        yyjson_mut_doc_free(doc);
    } else
        outcome(log, d.status, &d);
}

static bool observe(const char *path, flow_buffer_t *out, bool full)
{
    char *source = NULL;
    size_t size = 0;
    if (!read_file(path, &source, &size))
        return false;

    flow_printf(out, "[parse]\n");
    nemoflow_diagnostic_t d = {0};
    flow_ast_t *tree = flow_core_parse_tree(source, size, &d);
    yyjson_mut_doc *doc = tree ? tree_dump(tree) : NULL;
    flow_ast_destroy(tree);
    if (tree && !doc)
        out->failed = true;
    outcome(out, tree ? NEMOFLOW_OK : d.status, &d);
    char *written = NULL; /* The tree of the source as it was written. */
    if (doc) {
        written = yyjson_mut_write(doc, 0, NULL);
        digest(out, "tree", written ? written : "", written ? strlen(written) : 0);
        if (full && written)
            flow_printf(out, "%s\n", written);
        yyjson_mut_doc_free(doc);
    }

    flow_printf(out, "[format]\n");
    char *text = NULL;
    size_t text_size = 0;
    memset(&d, 0, sizeof(d));
    nemoflow_status_t status = nemoflow_format(source, size, &text, &text_size, &d);
    outcome(out, status, &d);
    if (status == NEMOFLOW_OK) {
        digest(out, "text", text, text_size);
        if (full)
            flow_append(out, text, text_size);
        /* Canonical text is a fixed point of the formatter. */
        char *again = NULL;
        size_t again_size = 0;
        nemoflow_status_t second = nemoflow_format(text, text_size, &again, &again_size, NULL);
        flow_printf(out, "stable=%d\n", second == NEMOFLOW_OK && again_size == text_size &&
                                             !memcmp(again, text, text_size));
        nemoflow_text_free(again);
        /* Canonical text says what the source said. */
        flow_ast_t *reread = flow_core_parse_tree(text, text_size, NULL);
        yyjson_mut_doc *redone = reread ? tree_dump(reread) : NULL;
        char *read_back = redone ? yyjson_mut_write(redone, 0, NULL) : NULL;
        flow_printf(out, "faithful=%d\n", written && read_back && !strcmp(written, read_back));
        free(read_back);
        yyjson_mut_doc_free(redone);
        flow_ast_destroy(reread);
    }
    nemoflow_text_free(text);
    free(written);

    flow_printf(out, "[analyze]\n");
    const nemoflow_source_t sources[] = {{"main.nmf", source, size}};
    nemoflow_program_t *program = NULL;
    memset(&d, 0, sizeof(d));
    status = nemoflow_analyze(sources, 1, &program, &d);
    outcome(out, status, &d);
    if (status == NEMOFLOW_OK) {
        nemoflow_behavior_info_t info;
        for (size_t i = 0; nemoflow_program_behavior(program, i, &info); i++)
            flow_printf(out, "behavior %s inputs=%zu outputs=%zu registers=%zu handlers=%zu "
                             "statements=%zu\n",
                        info.name, info.inputs, info.outputs, info.registers, info.handlers,
                        info.statements);
        char *expanded = NULL;
        size_t expanded_size = 0;
        if (nemoflow_program_print(program, &expanded, &expanded_size) == NEMOFLOW_OK) {
            digest(out, "expanded", expanded, expanded_size);
            if (full)
                flow_append(out, expanded, expanded_size);
        } else
            flow_printf(out, "expanded unavailable\n");
        nemoflow_text_free(expanded);
        nemoflow_program_destroy(program);
        /* A source with imports has no behaviors to open from one text. */
        behavior_set_t set;
        if (behaviors_open(&set, source, size)) {
            flow_printf(out, "[run]\n");
            for (size_t i = 0; i < set.count; i++) {
                flow_buffer_t log = {0}, lowered = {0};
                unsigned visits = 0, faults = 0, pulses = 0, unused[3] = {0};
                flow_steps_t *steps = flow_steps_build(set.items[i].model);
                exercise(set.items[i].model, NULL, &log, &visits, &faults, &pulses);
                if (steps)
                    exercise(set.items[i].model, steps, &lowered, &unused[0], &unused[1],
                             &unused[2]);
                /* The step form of every body has to mean what the body means. */
                if (!steps || lowered.failed || lowered.size != log.size ||
                    (log.size && memcmp(lowered.data, log.data, log.size))) {
                    flow_printf(out, "behavior %s runs differently from its step form\n",
                                set.items[i].name);
                    if (full && lowered.data)
                        flow_append(out, lowered.data, lowered.size);
                }
                if (full && steps)
                    flow_steps_print(steps, out);
                /* And folding must not change what the step form does. */
                flow_buffer_t simplified = {0};
                if (steps && flow_steps_fold(steps))
                    exercise(set.items[i].model, steps, &simplified, &unused[0], &unused[1],
                             &unused[2]);
                if (steps && (simplified.failed || simplified.size != log.size ||
                              (log.size && memcmp(simplified.data, log.data, log.size))))
                    flow_printf(out, "behavior %s runs differently from its simplified step form\n",
                                set.items[i].name);
                flow_steps_destroy(steps);
                free(lowered.data);
                free(simplified.data);
                flow_printf(out, "behavior %s visits=%u faults=%u pulses=%u ", set.items[i].name,
                            visits, faults, pulses);
                digest(out, "trace", log.data ? log.data : "", log.size);
                if (full && log.data)
                    flow_append(out, log.data, log.size);
                if (log.failed)
                    out->failed = true;
                free(log.data);
            }
            /* The native graph of each behavior that has one. */
            flow_printf(out, "[lower]\n");
            for (size_t i = 0; i < set.count; i++) {
                const flow_behavior_t *b = set.items[i].model;
                flow_native_needs_t needs;
                if (!flow_native_scalar_needs(b, &needs))
                    out->failed = true;
                if (!needs.supported) {
                    flow_printf(out, "behavior %s has no native graph\n", set.items[i].name);
                    continue;
                }
                uint32_t *targets = calloc(b->state_count + 1, sizeof(*targets));
                yyjson_mut_doc *graph = yyjson_mut_doc_new(NULL);
                flow_arena_t arena = {0};
                flow_ast_items_t declarations;
                yyjson_mut_val *items =
                    targets && graph && flow_native_scalar_graph(b, targets, &arena, &declarations)
                        ? tree_dump_items(graph, declarations)
                        : NULL;
                char *json = items ? yyjson_mut_val_write(items, 0, NULL) : NULL;
                flow_arena_release(&arena);
                flow_printf(out, "behavior %s ", set.items[i].name);
                if (json) {
                    digest(out, "graph", json, strlen(json));
                    if (full)
                        flow_printf(out, "%s\n", json);
                } else
                    out->failed = true;
                free(json);
                yyjson_mut_doc_free(graph);
                free(targets);
            }
            behaviors_close(&set);
        }
    }

    /* Truncations and one-byte deletions reach most diagnostics. */
    flow_printf(out, "[damage]\n");
    flow_buffer_t log = {0};
    char *scratch = malloc(size + 1);
    size_t stride = size / DAMAGE_POINTS + 1, count = 0;
    for (size_t at = 0; scratch && at < size; at += stride, count += 2) {
        damaged(&log, source, size, at, size - at, scratch);
        damaged(&log, source, size, at, 1, scratch);
    }
    free(scratch);
    flow_printf(out, "cases=%zu ", count);
    digest(out, "diagnostics", log.data ? log.data : "", log.size);
    if (full && log.data)
        flow_append(out, log.data, log.size);
    bool ok = scratch && !log.failed && !out->failed;
    free(log.data);
    free(source);
    return ok;
}

static char *golden_path(const char *source)
{
    size_t n = strlen(source);
    const char *dot = strrchr(source, '.');
    size_t stem = dot ? (size_t)(dot - source) : n;
    char *path = malloc(stem + sizeof(".golden"));
    if (path) {
        memcpy(path, source, stem);
        memcpy(path + stem, ".golden", sizeof(".golden"));
    }
    return path;
}

static int run_list(const char *list_path, bool update)
{
    char *list = NULL;
    size_t list_size = 0;
    if (!read_file(list_path, &list, &list_size)) {
        fprintf(stderr, "cannot read %s\n", list_path);
        return EXIT_FAILURE;
    }
    size_t total = 0, failed = 0;
    for (char *line = strtok(list, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        flow_buffer_t actual = {0};
        char *golden = golden_path(line), *expected = NULL;
        size_t expected_size = 0;
        total++;
        if (!golden || !observe(line, &actual, false)) {
            fprintf(stderr, "%s: cannot observe\n", line);
            failed++;
        } else if (update) {
            FILE *f = fopen(golden, "wb");
            if (!f || fwrite(actual.data, 1, actual.size, f) != actual.size) {
                fprintf(stderr, "%s: cannot write\n", golden);
                failed++;
            }
            if (f)
                fclose(f);
        } else if (!read_file(golden, &expected, &expected_size)) {
            fprintf(stderr, "%s: missing golden\n", line);
            failed++;
        } else if (expected_size != actual.size || memcmp(expected, actual.data, actual.size)) {
            fprintf(stderr, "%s: differs from golden\n--- expected\n%s--- actual\n%.*s", line,
                    expected, (int)actual.size, actual.data);
            failed++;
        }
        free(expected);
        free(golden);
        free(actual.data);
    }
    free(list);
    printf("%zu sources, %zu failed\n", total, failed);
    return total && !failed ? EXIT_SUCCESS : EXIT_FAILURE;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "dump")) {
        flow_buffer_t out = {0};
        if (!observe(argv[2], &out, true))
            return EXIT_FAILURE;
        fwrite(out.data, 1, out.size, stdout);
        free(out.data);
        return EXIT_SUCCESS;
    }
    if (argc == 3 && (!strcmp(argv[1], "check") || !strcmp(argv[1], "update")))
        return run_list(argv[2], argv[1][0] == 'u');
    fprintf(stderr, "usage: corpus_test check|update LIST | dump SOURCE\n");
    return EXIT_FAILURE;
}
