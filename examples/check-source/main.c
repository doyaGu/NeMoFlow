/* Check a source with the core alone: parse and check it, then for each
 * behavior build its step form, run it for reference and synthesize its
 * native graph. Only the public header is used. The libraries, the
 * standard declaration among them, are read from a directory. */
#include <nmf/core.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static char *read_source(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;

    char *text = NULL;
    if (fseek(file, 0, SEEK_END) == 0) {
        long end = ftell(file);
        if (end >= 0 && (uintmax_t)end < SIZE_MAX && fseek(file, 0, SEEK_SET) == 0) {
            *size = (size_t)end;
            text = malloc(*size + 1);
            if (text && fread(text, 1, *size, file) != *size) {
                free(text);
                text = NULL;
            }
            if (text)
                text[*size] = '\0';
        }
    }
    fclose(file);
    return text;
}

/* Start the behavior, then send it each other input in a frame of its own. */
static nmf_status_t run(const nmf_behavior_t *behavior, const nmf_steps_t *steps)
{
    nmf_behavior_info_t info;
    nmf_behavior_describe(behavior, &info);
    nmf_world_t *world = NULL;
    nmf_interpreter_t *interpreter = NULL;
    nmf_status_t status = nmf_world_create(behavior, &world);
    if (status == NMF_OK)
        status = steps ? nmf_interpreter_create_steps(steps, world, &interpreter)
                       : nmf_interpreter_create(behavior, world, &interpreter);
    uint64_t frame = 1;
    for (int input = -1; status == NMF_OK && input < (int)info.members[NMF_MEMBER_INPUT];
         input++) {
        if (input >= 0 && (input == info.start || input == info.stop))
            continue;
        uint32_t pulses = input < 0 ? (info.start >= 0 ? UINT32_C(1) << info.start : 0)
                                    : UINT32_C(1) << input;
        nmf_visit_result_t result;
        status = nmf_interpreter_visit(interpreter, pulses, frame++, 16, &result);
        size_t size;
        const char *trace = nmf_interpreter_trace(interpreter, &size);
        if (!steps)
            fwrite(trace, 1, size, stdout);
        nmf_interpreter_clear_trace(interpreter);
    }
    nmf_interpreter_destroy(interpreter);
    nmf_world_destroy(world);
    return status;
}

static nmf_status_t inspect(const nmf_behavior_t *behavior, const nmf_libraries_t *libraries)
{
    nmf_behavior_info_t info;
    nmf_behavior_describe(behavior, &info);
    printf("behavior %s: %zu inputs, %zu outputs, %zu registers, %zu handlers\n", info.name,
           info.members[NMF_MEMBER_INPUT], info.members[NMF_MEMBER_OUTPUT],
           info.members[NMF_MEMBER_REGISTER], info.handlers);

    nmf_status_t status = run(behavior, NULL);
    nmf_steps_t *steps = NULL;
    if (status == NMF_OK)
        status = nmf_steps_build(behavior, &steps);
    if (status == NMF_OK) {
        size_t before = nmf_steps_count(steps);
        status = nmf_steps_fold(steps);
        if (status == NMF_OK)
            printf("  steps: %zu, %zu after folding\n", before, nmf_steps_count(steps));
    }
    /* The step form runs to the same observations. */
    if (status == NMF_OK)
        status = run(behavior, steps);
    nmf_steps_destroy(steps);

    nmf_native_needs_t needs;
    if (status == NMF_OK)
        status = nmf_native_assess(behavior, &needs);
    if (status == NMF_OK && needs.supported) {
        char *graph = NULL;
        size_t size = 0;
        /* Its blocks have the shapes the library named "native" gives them. */
        status = nmf_native_graph(behavior, NULL, libraries, &graph, &size, NULL);
        if (status == NMF_OK)
            printf("  native graph, %zu bytes of source\n", size);
        nmf_free(graph);
    } else if (status == NMF_OK)
        printf("  no native graph\n");
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s SOURCE.nmf LIBRARY_DIR\n", argv[0]);
        return EXIT_FAILURE;
    }
    nmf_library_path_t *libraries = NULL;
    const char *directory = argv[2];
    if (nmf_library_path_create(&directory, 1, &libraries, NULL) != NMF_OK) {
        fprintf(stderr, "Out of memory\n");
        return EXIT_FAILURE;
    }

    size_t size = 0;
    char *text = read_source(argv[1], &size);
    if (!text) {
        fprintf(stderr, "Could not read %s\n", argv[1]);
        nmf_library_path_destroy(libraries);
        return EXIT_FAILURE;
    }

    /* The core resolves paths relative to a virtual source root. */
    const nmf_source_t source = {.path = "main.nmf", .text = text, .size = size};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_program_analyze(
        &source, 1, nmf_library_path_libraries(libraries), &program, &diagnostic);
    free(text);
    if (status != NMF_OK) {
        fprintf(stderr, "%s: %s\n", diagnostic.path ? diagnostic.path : argv[1],
                diagnostic.detail ? diagnostic.detail : nmf_status_name(status));
        nmf_diagnostic_release(&diagnostic);
        nmf_library_path_destroy(libraries);
        return EXIT_FAILURE;
    }

    printf("%s: checked behaviors: %zu\n", argv[1], nmf_program_behavior_count(program));
    for (size_t i = 0; status == NMF_OK && i < nmf_program_behavior_count(program); i++)
        status = inspect(nmf_program_behavior(program, i), nmf_library_path_libraries(libraries));
    nmf_program_destroy(program);
    nmf_library_path_destroy(libraries);
    if (status != NMF_OK)
        fprintf(stderr, "%s: %s\n", argv[1], nmf_status_name(status));
    return status == NMF_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}
