/* Regression corpus for the language front end.
 *
 *   corpus_test check LIST    compare every source in LIST with its .golden
 *   corpus_test update LIST   rewrite the .golden files
 *   corpus_test dump SOURCE   print the full observations for one source
 *
 * LIST holds one source path per line. A golden stores digests of the parsed
 * tree, the canonical text and the expanded program, the analysis outcome,
 * a digest of what each behavior does under a fixed series of accesses, of
 * its native graph and of what a host is asked to build for it, and a
 * digest of the diagnostics produced by damaged copies of the source. */
#include "nmf/core.h"

#include "../src/behavior/interpret.h"
#include "../src/build/lower.h"
#include "../src/build/ports.h"
#include "../src/build/script.h"
#include "../src/synthesis/native.h"
#include "../src/synthesis/stamp.h"
#include "behaviors.h"
#include "fake_host.h"
#include "tree_dump.h"
#include "grammar_cases.h"

enum { DAMAGE_POINTS = 256 };

static bool read_file(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    nmf_buffer_t b = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        nmf_append(&b, chunk, n);
    bool ok = !ferror(f) && !b.failed;
    fclose(f);
    if (ok)
        nmf_append(&b, "", 1);
    if (!ok || b.failed) {
        free(b.data);
        return false;
    }
    *data = b.data;
    *size = b.size - 1;
    return true;
}

static void digest(nmf_buffer_t *out, const char *label, const char *data, size_t size)
{
    char hex[65];
    nmf_sha256(data, size, hex);
    nmf_printf(out, "%s sha256=%s size=%zu\n", label, hex, size);
}

static void outcome(nmf_buffer_t *out, nmf_status_t status, const nmf_diagnostic_t *d)
{
    if (status == NMF_OK)
        nmf_printf(out, "status=0\n");
    else
        nmf_printf(out, "status=%d line=%zu column=%zu detail=%s\n", (int)status, d->line,
                    d->column, d->detail ? d->detail : "");
}

/* Run a behavior through the same accesses every time: start, each input
 * alone, all inputs together, quiet frames for its timers, a repeated access
 * within a frame, stop, and a restart that arrives with inputs. Messages it
 * waits for are delivered twice. With `steps` the bodies run from that form. */
static void exercise(const nmf_behavior_t *b, const nmf_steps_t *steps, nmf_buffer_t *log,
                     unsigned *visits, unsigned *faults, unsigned *pulses)
{
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    if (nmf_world_create(b, &world) == NMF_OK) {
        if (steps)
            nmf_interpreter_create_steps(steps, world, &in);
        else
            nmf_interpreter_create(b, world, &in);
    }
    if (!in) {
        nmf_world_destroy(world);
        log->failed = true;
        return;
    }
    const float origin[3] = {0};
    for (size_t i = 0; i < b->column_count; i++)
        nmf_world_array_rows(world, b->columns[i].array.data, 2);
    for (size_t i = 0; i < b->entity_count; i++)
        nmf_world_entity(world, b->entities[i].name.data, true, origin);
    uint32_t start = b->start >= 0 ? UINT32_C(1) << b->start : 0;
    uint32_t stop = b->stop >= 0 ? UINT32_C(1) << b->stop : 0;
    uint32_t every = b->input_count >= 32 ? UINT32_MAX : (UINT32_C(1) << b->input_count) - 1;
    uint32_t others = every & ~(start | stop);
    uint64_t frame = 1, wall = 0;
#define VISIT(inputs)                                                                              \
    do {                                                                                           \
        wall += 16000000;                                                                          \
        nmf_world_wall_clock(world, true, wall);                                                  \
        nmf_printf(log, "# frame %llu inputs %x\n", (unsigned long long)frame,                    \
                    (unsigned)(inputs));                                                           \
        nmf_visit_result_t r_;                                                                     \
        size_t size_;                                                                              \
        if (nmf_interpreter_visit(in, (inputs), frame, 16, &r_) != NMF_OK)                         \
            log->failed = true;                                                                    \
        const char *trace_ = nmf_interpreter_trace(in, &size_);                                    \
        nmf_append(log, trace_, size_);                                                            \
        nmf_interpreter_clear_trace(in);                                                           \
        *visits += 1;                                                                              \
        *faults += r_.fault;                                                                       \
        *pulses += r_.pulses;                                                                      \
    } while (0)
#define DELIVER()                                                                                  \
    for (size_t i = 0; i < b->reaction_count; i++)                                                 \
        if (b->reactions[i].trigger == NMF_TRIGGER_MESSAGE) {                                     \
            const nmf_reaction_t *r = &b->reactions[i];                                           \
            nmf_interpreter_deliver(in, r->message.data,                                          \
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
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
}

/* Parse a copy of the source with bytes [at, at + removed) taken out. */
static void damaged(nmf_buffer_t *log, const char *source, size_t size, size_t at, size_t removed,
                    char *scratch)
{
    memcpy(scratch, source, at);
    memcpy(scratch + at, source + at + removed, size - at - removed);
    size_t n = size - removed;
    nmf_diagnostic_t d = {0};
    nmf_ast_t *tree = NULL;
    nmf_ast_parse(scratch, n, &tree, &d);
    yyjson_mut_doc *doc = tree ? tree_dump(tree) : NULL;
    nmf_ast_destroy(tree);
    nmf_printf(log, "%zu-%zu ", at, removed);
    if (doc) {
        char *json = yyjson_mut_write(doc, 0, NULL);
        char hex[65];
        nmf_sha256(json ? json : "", json ? strlen(json) : 0, hex);
        nmf_printf(log, "ok %s\n", hex);
        free(json);
        yyjson_mut_doc_free(doc);
    } else
        outcome(log, d.status, &d);
    nmf_diagnostic_release(&d);
}

/* The nodes of a source with the ports of their prototypes, as a build from
 * sources writes them out (nmf_build_expand): what the structure beside a
 * behavior needs. Nodes that are written out already, and the nodes a
 * behavior calls, stay as they are. */
static nmf_ast_items_t with_ports(nmf_prototypes_t *prototypes, const nmf_catalog_t *catalog,
                                  nmf_arena_t *arena, nmf_ast_items_t items, bool behavior)
{
    nmf_ast_item_t **copy = nmf_arena_alloc(arena, (items.count + 1) * sizeof(*copy));
    for (size_t i = 0; copy && i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
        if (!item)
            return (nmf_ast_items_t){0};
        *item = *v;
        copy[i] = item;
        nmf_ast_type_name_t type = v->as.node.type;
        const nmf_prototype_t *found =
            v->kind == NMF_ITEM_NODE && !v->as.node.exact && type.count &&
                    !(behavior && nmf_ast_behavior_calls(items, v->as.node.name.text))
                ? nmf_prototypes_find(prototypes, type.segments[type.count - 1].text.data)
                : NULL;
        if (found && nmf_native_slots(catalog, found, arena, &item->as.node.body, NULL) == NMF_OK &&
            nmf_native_defaults(catalog, found, arena, item->as.node.body, item->as.node.without, NULL) == NMF_OK)
            item->as.node.exact = true;
        else if (v->kind == NMF_ITEM_GRAPH)
            item->as.graph.items = with_ports(prototypes, catalog, arena, v->as.graph.items,
                                              nmf_ast_behavior_items(v->as.graph.items));
    }
    return copy ? (nmf_ast_items_t){copy, items.count} : (nmf_ast_items_t){0};
}

/* A behavior as a script of its own, handed to a host that writes down what
 * it is asked: the roles it becomes and every call of the builder. */
static void built(const char *name, nmf_ast_items_t declarations,
                  nmf_buffer_t *out, bool full)
{
    fake_host_t host = {0};
    const nmf_catalog_t catalog = fake_catalog(&host);
    const nmf_builder_t builder = fake_builder(&host);
    const nmf_objects_t objects = fake_objects(&host);
    nmf_prototypes_t prototypes;
    nmf_arena_t arena = {0};
    nmf_prototypes_init(&prototypes, &catalog, test_libraries());
    const nmf_ast_root_t script = {
        .kind = NMF_ROOT_SCRIPT,
        .name = {.text = {name, strlen(name)}},
        .as.script.items = with_ports(&prototypes, &catalog, &arena, declarations, true),
    };
    nmf_structure_t s;
    nmf_diagnostic_t d = {0};
    nmf_emitted_t made = {0};
    nmf_structure_init(&s, &catalog, test_libraries());
    nmf_status_t status = nmf_structure_make_script(&s, &script, &builder, &objects, &made, &d);
    nmf_printf(out, "behavior %s ", name);
    if (status == NMF_OK) {
        nmf_printf(out, "roles=%zu wires=%zu objects=%zu ", s.count, s.wire_count, made.created);
        digest(out, "calls", host.log.data ? host.log.data : "", host.log.size);
        if (full && host.log.data)
            nmf_append(out, host.log.data, host.log.size);
    } else
        nmf_printf(out, "is not built: status=%d detail=%s\n", (int)status, d.detail ? d.detail : "");
    nmf_diagnostic_release(&d);
    if (host.log.failed || status == NMF_OUT_OF_MEMORY || arena.failed)
        out->failed = true;
    nmf_structure_release(&s);
    nmf_prototypes_release(&prototypes);
    nmf_arena_release(&arena);
    fake_host_release(&host);
}

static bool observe(const char *path, nmf_buffer_t *out, bool full)
{
    char *source = NULL;
    size_t size = 0;
    if (!read_file(path, &source, &size))
        return false;

    nmf_printf(out, "[parse]\n");
    nmf_diagnostic_t d = {0};
    nmf_ast_t *tree = NULL;
    nmf_ast_parse(source, size, &tree, &d);
    char *original = detailed_tree(tree);
    yyjson_mut_doc *doc = tree ? tree_dump(tree) : NULL;
    nmf_ast_destroy(tree);
    if (tree && !doc)
        out->failed = true;
    outcome(out, tree ? NMF_OK : d.status, &d);
    char *written = NULL; /* The tree of the source as it was written. */
    if (doc) {
        written = yyjson_mut_write(doc, 0, NULL);
        digest(out, "tree", written ? written : "", written ? strlen(written) : 0);
        if (full && written)
            nmf_printf(out, "%s\n", written);
        yyjson_mut_doc_free(doc);
    }

    nmf_printf(out, "[format]\n");
    char *text = NULL;
    size_t text_size = 0;
    nmf_status_t status = nmf_ast_format(source, size, &text, &text_size, &d);
    outcome(out, status, &d);
    if (status == NMF_OK) {
        digest(out, "text", text, text_size);
        if (full)
            nmf_append(out, text, text_size);
        /* Canonical text is a fixed point of the formatter. */
        char *again = NULL;
        size_t again_size = 0;
        nmf_status_t second = nmf_ast_format(text, text_size, &again, &again_size, NULL);
        nmf_printf(out, "stable=%d\n", second == NMF_OK && again_size == text_size &&
                                             !memcmp(again, text, text_size));
        nmf_free(again);
        /* Canonical text says what the source said. */
        nmf_ast_t *reread = NULL;
        nmf_ast_parse(text, text_size, &reread, NULL);
        char *canonical = detailed_tree(reread);
        if (!original || !canonical || strcmp(original, canonical)) {
            fprintf(stderr, "%s: detailed syntax tree changed after formatting\n", path);
            out->failed = true;
        }
        free(canonical);
        yyjson_mut_doc *redone = reread ? tree_dump(reread) : NULL;
        char *read_back = redone ? yyjson_mut_write(redone, 0, NULL) : NULL;
        nmf_printf(out, "faithful=%d\n", written && read_back && !strcmp(written, read_back));
        free(read_back);
        yyjson_mut_doc_free(redone);
        nmf_ast_destroy(reread);
    }
    nmf_free(text);
    free(original);
    free(written);

    nmf_printf(out, "[analyze]\n");
    const nmf_source_t sources[] = {{"main.nmf", source, size}};
    nmf_program_t *program = NULL;
    status = nmf_program_analyze(sources, 1, test_libraries(), &program, &d);
    outcome(out, status, &d);
    if (status == NMF_OK) {
        nmf_behavior_info_t info;
        for (size_t i = 0; i < nmf_program_behavior_count(program); i++) {
            nmf_behavior_describe(nmf_program_behavior(program, i), &info);
            nmf_printf(out, "behavior %s inputs=%zu outputs=%zu registers=%zu handlers=%zu "
                            "statements=%zu\n",
                       info.name, info.members[NMF_MEMBER_INPUT], info.members[NMF_MEMBER_OUTPUT],
                       info.members[NMF_MEMBER_REGISTER], info.handlers, info.statements);
        }
        char *expanded = NULL;
        size_t expanded_size = 0;
        if (nmf_ast_print(nmf_program_ast(program), &expanded, &expanded_size) == NMF_OK) {
            digest(out, "expanded", expanded, expanded_size);
            if (full)
                nmf_append(out, expanded, expanded_size);
        } else
            nmf_printf(out, "expanded unavailable\n");
        nmf_free(expanded);
        nmf_program_destroy(program);
        /* A source with imports has no behaviors to open from one text. */
        behavior_set_t set;
        if (behaviors_open(&set, source, size)) {
            nmf_printf(out, "[run]\n");
            for (size_t i = 0; i < set.count; i++) {
                nmf_buffer_t log = {0}, lowered = {0};
                unsigned visits = 0, faults = 0, pulses = 0, unused[3] = {0};
                nmf_steps_t *steps = NULL;
                nmf_steps_build(set.items[i].model, &steps);
                exercise(set.items[i].model, NULL, &log, &visits, &faults, &pulses);
                if (steps)
                    exercise(set.items[i].model, steps, &lowered, &unused[0], &unused[1],
                             &unused[2]);
                /* The step form of every body has to mean what the body means. */
                if (!steps || lowered.failed || lowered.size != log.size ||
                    (log.size && memcmp(lowered.data, log.data, log.size))) {
                    nmf_printf(out, "behavior %s runs differently from its step form\n",
                                set.items[i].name);
                    if (full && lowered.data)
                        nmf_append(out, lowered.data, lowered.size);
                }
                if (full && steps)
                    nmf_steps_write(steps, out);
                /* And folding must not change what the step form does. */
                nmf_buffer_t simplified = {0};
                if (steps && nmf_steps_fold(steps) == NMF_OK)
                    exercise(set.items[i].model, steps, &simplified, &unused[0], &unused[1],
                             &unused[2]);
                if (steps && (simplified.failed || simplified.size != log.size ||
                              (log.size && memcmp(simplified.data, log.data, log.size))))
                    nmf_printf(out, "behavior %s runs differently from its simplified step form\n",
                                set.items[i].name);
                nmf_steps_destroy(steps);
                free(lowered.data);
                free(simplified.data);
                nmf_printf(out, "behavior %s visits=%u faults=%u pulses=%u ", set.items[i].name,
                            visits, faults, pulses);
                digest(out, "trace", log.data ? log.data : "", log.size);
                if (full && log.data)
                    nmf_append(out, log.data, log.size);
                if (log.failed)
                    out->failed = true;
                free(log.data);
            }
            /* The native graph of each behavior that has one. */
            nmf_printf(out, "[lower]\n");
            nmf_program_t *native = NULL;
            nmf_templates_t *templates =
                nmf_templates_program(test_libraries(), &native, NULL) == NMF_OK
                    ? nmf_templates_create(nmf_program_ast(native), NULL)
                    : NULL;
            if (!templates)
                out->failed = true;
            for (size_t i = 0; i < set.count; i++) {
                const nmf_behavior_t *b = set.items[i].model;
                nmf_native_needs_t needs;
                if (nmf_native_assess(b, &needs) != NMF_OK)
                    out->failed = true;
                if (!needs.supported) {
                    nmf_printf(out, "behavior %s has no native graph\n", set.items[i].name);
                    continue;
                }
                uint32_t *targets = calloc(b->dispatch.subscription_count + 1, sizeof(*targets));
                yyjson_mut_doc *graph = yyjson_mut_doc_new(NULL);
                nmf_arena_t arena = {0};
                nmf_ast_items_t declarations;
                yyjson_mut_val *items =
                    targets && graph && templates &&
                            nmf_native_scalar_graph(b, targets, NULL, templates, &arena, &declarations)
                        ? tree_dump_items(graph, declarations)
                        : NULL;
                char *json = items ? yyjson_mut_val_write(items, 0, NULL) : NULL;
                nmf_arena_release(&arena);
                nmf_printf(out, "behavior %s ", set.items[i].name);
                if (json) {
                    digest(out, "graph", json, strlen(json));
                    if (full)
                        nmf_printf(out, "%s\n", json);
                } else
                    out->failed = true;
                free(json);
                yyjson_mut_doc_free(graph);
                free(targets);
            }
            nmf_templates_destroy(templates);
            nmf_program_destroy(native);
            /* What a host is asked to build for each behavior, at the level
             * the source asks for. */
            nmf_printf(out, "[build]\n");
            for (size_t i = 0; i < set.count; i++)
                built(set.items[i].name, set.items[i].declarations, out, full);
            behaviors_close(&set);
        }
    }

    /* Truncations and one-byte deletions reach most diagnostics. */
    nmf_printf(out, "[damage]\n");
    nmf_buffer_t log = {0};
    char *scratch = malloc(size + 1);
    size_t stride = size / DAMAGE_POINTS + 1, count = 0;
    for (size_t at = 0; scratch && at < size; at += stride, count += 2) {
        damaged(&log, source, size, at, size - at, scratch);
        damaged(&log, source, size, at, 1, scratch);
    }
    free(scratch);
    nmf_printf(out, "cases=%zu ", count);
    digest(out, "diagnostics", log.data ? log.data : "", log.size);
    if (full && log.data)
        nmf_append(out, log.data, log.size);
    bool ok = scratch && !log.failed && !out->failed;
    free(log.data);
    free(source);
    nmf_diagnostic_release(&d);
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
        nmf_buffer_t actual = {0};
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
            /* A digest says only that it differs; the first file that does
             * shows in full what it is, so a log from another platform does. */
            nmf_buffer_t full = {0};
            if (!failed && observe(line, &full, true))
                fprintf(stderr, "--- actual in full\n%.*s--- end\n", (int)full.size, full.data);
            free(full.data);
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
    if (argc == 3 && !strcmp(argv[1], "grammar"))
        return grammar_cases(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "dump")) {
        nmf_buffer_t out = {0};
        if (!observe(argv[2], &out, true))
            return EXIT_FAILURE;
        fwrite(out.data, 1, out.size, stdout);
        free(out.data);
        return EXIT_SUCCESS;
    }
    /* "declared": the host's catalog is the program that declares its blocks. */
    fake_declared = argc == 4 && !strcmp(argv[3], "declared");
    if ((argc == 3 || fake_declared) && (!strcmp(argv[1], "check") || !strcmp(argv[1], "update")))
        return run_list(argv[2], argv[1][0] == 'u');
    fprintf(stderr, "usage: corpus_test check|update LIST [declared] | dump SOURCE | grammar SUITE\n");
    return EXIT_FAILURE;
}
