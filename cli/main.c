#include "command.h"
#include "nmf/library.h"
#include "nmf/syntax.h"
#include "object/nmo_context.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const actions[] = {"decompile", "compile", "check", "compare", "recover", "apply-patch"};

/* The libraries NeMoFlow comes with, comma-separated. */
static const char bundled_libraries[] = NMF_BUNDLED_LIBRARIES;

/* The bundled libraries' names, pointing into *names; none if there are
 * none. False if out of memory. */
static bool split_bundled(const char ***out, char **names, size_t *count)
{
    *out = NULL;
    *names = NULL;
    size_t length = strlen(bundled_libraries), n = 1;
    if (!length)
        return true;
    for (size_t i = 0; i < length; ++i)
        n += bundled_libraries[i] == ',';
    const char **list = malloc(n * sizeof(*list));
    char *text = malloc(length + 1);
    if (!list || !text) {
        free(list);
        free(text);
        return false;
    }
    memcpy(text, bundled_libraries, length + 1);
    n = 0;
    for (char *name = text; name;) {
        char *comma = strchr(name, ',');
        if (comma)
            *comma = '\0';
        list[n++] = name;
        name = comma ? comma + 1 : NULL;
    }
    *out = list;
    *names = text;
    *count = n;
    return true;
}

static void usage(FILE *out)
{
    fputs("Usage: nemoflow [--language core|generics|values] [--format text|json] [--data-dir DIR] [--library DIR]... COMMAND\n"
          "\n"
          "  compile SOURCE.nmf BASE -o OUTPUT [--managed] [--emit-patch PATCH]\n"
          "  compile --new SOURCE.nmf -o OUTPUT.nms\n"
          "  check SOURCE.nmf BASE [--managed]\n"
          "  decompile GRAPH [-o SOURCE.nmf] [--import LIBRARY... | --no-import] [--inline-raw] [--lift] [--objects [--compact | --bindings] [--geometry DIR] | --records]\n"
          "            [--names-from EDITED.nmf | --lift --restore-source ORIGINAL.nmf]\n"
          "  decompile GRAPH --view [--encoding NAME] [-o VIEW.txt]\n"
          "  compare EXPECTED ACTUAL\n"
          "  apply-patch PATCH BASE -o OUTPUT\n"
          "  recover GRAPH\n"
          "  library generate --from EXPORT_DIR -o|--output DIR\n"
          "\n"
          "compile, apply-patch and recover accept --dry-run.\n"
          "compile and apply-patch accept --require-schedule-preserved.\n"
          "Use --target nmo-ext --profile libnmo-sync-v3 for checked arrays and synchronous calls.\n"
          "Use --target nmo-ext --profile libnmo-entity-v1 for saved Entity3D operations.\n"
          "Use --target nmo-ext --profile libnmo-wall-v1 for monotonic wall timers.\n"
          "Use --target nmo-ext --profile libnmo-wire-v1 for lazy wire conditionals.\n"
          "Use --target nmo-ext --profile libnmo-message-v1 for message arrival ordering.\n"
          "decompile imports the libraries NeMoFlow comes with unless --import or --no-import\n"
          "is given, or --objects or --records.\n"
          "decompile -o keeps raw records and their anchors in a companion file.\n"
          "decompile --names-from EDITED.nmf gives the saved objects the names EDITED, a source\n"
          "checked against an earlier decompile of the same file, gives them. With --objects\n"
          "--lift, EDITED is an earlier such source of the file, and names follow file IDs.\n"
          "decompile --view writes the behavior graphs for reading, followed along their links;\n"
          "it is not NMF source and does not compile. Text in it that is not UTF-8 is read as\n"
          "Windows-1252, or as --encoding NAME says, such as GBK or Shift_JIS.\n"
          "decompile --objects --geometry DIR keeps each mesh's faces and vertices in DIR/NAME.bin\n"
          "beside the source, which reads them with bytes_file(\"DIR/NAME.bin\").\n"
          "Use decompile --objects --lift -o DIR.nmfp for a sealed document package.\n"
          "Use check DIR.nmfp or compile DIR.nmfp -o OUT to verify the complete rebuild.\n"
          "Use --inline-raw to include the exact records and anchors in the source.\n"
          "Explicit --library roots replace the bundled library. Each library ID\n"
          "must occur in exactly one root.\n", out);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--revision")) {
        puts(NMF_LANGUAGE_REVISION);
        return 0;
    }
    nmf_cli_request_t request = {0};
    const char *language = "values";
    const char *data_dir = NULL, *format = NULL, *target = NULL, *profile = NULL;
    struct { const char *name, *short_name; const char **value; } strings[] = {
        {"--language", NULL, &language},
        {"--output", "-o", &request.output},
        {"--format", "-f", &format},
        {"--data-dir", NULL, &data_dir},
        {"--target", NULL, &target},
        {"--profile", NULL, &profile},
        {"--map-in", NULL, &request.options.map_input_path},
        {"--map-out", NULL, &request.options.map_output_path},
        {"--emit-patch", NULL, &request.options.emit_patch_path},
        {"--encoding", NULL, &request.encoding},
        {"--restore-source", NULL, &request.restore_source},
        {"--names-from", NULL, &request.names_from},
        {"--geometry", NULL, &request.geometry},
    };
    bool all = false, no_import = false;
    struct { const char *name; bool *value; } flags[] = {
        {"--dry-run", &request.options.dry_run},
        {"--managed", &request.options.managed},
        {"--require-schedule-preserved", &request.options.require_schedule_preserved},
        {"--new", &request.create_new},
        {"--all", &all},
        {"--inline-raw", &request.inline_raw},
        {"--lift", &request.lift},
        {"--objects", &request.objects},
        {"--compact", &request.compact},
        {"--bindings", &request.bindings},
        {"--records", &request.records},
        {"--no-import", &no_import},
        {"--view", &request.view},
    };
    const char *pos[3];
    size_t count = 0;
    const char **directories = malloc(((size_t)argc + 2) * sizeof(*directories));
    size_t directory_count = 0;
    const char **imports = malloc((size_t)argc * sizeof(*imports));
    size_t import_count = 0;
    if (!directories || !imports) {
        fprintf(stderr, "Error: out of memory\n");
        free(directories);
        free(imports);
        return NMF_CLI_INTERNAL;
    }
    bool positional_only = false;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (positional_only || arg[0] != '-') {
            /* `library` has words of its own after it. */
            if (!count && !strcmp(arg, "library")) {
                free(directories);
                free(imports);
                return nmf_cli_library(argc - i, argv + i);
            }
            if (count == sizeof(pos) / sizeof(*pos))
                goto invalid;
            pos[count++] = arg;
        } else if (!strcmp(arg, "--")) {
            positional_only = true;
        } else if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            usage(stdout);
            free(directories);
            free(imports);
            return NMF_CLI_OK;
        } else if (!strcmp(arg, "--library")) {
            if (++i == argc)
                goto invalid;
            directories[directory_count++] = argv[i];
        } else if (!strncmp(arg, "--library=", 10)) {
            directories[directory_count++] = arg + 10;
        } else if (!strcmp(arg, "--import")) {
            if (++i == argc)
                goto invalid;
            imports[import_count++] = argv[i];
        } else if (!strncmp(arg, "--import=", 9)) {
            imports[import_count++] = arg + 9;
        } else {
            bool matched = false;
            for (size_t j = 0; j < sizeof(strings) / sizeof(*strings); ++j) {
                size_t len = strlen(strings[j].name);
                if (!strcmp(arg, strings[j].name) ||
                    (strings[j].short_name && !strcmp(arg, strings[j].short_name))) {
                    if (++i == argc)
                        goto invalid;
                    *strings[j].value = argv[i];
                    matched = true;
                    break;
                }
                if (!strncmp(arg, strings[j].name, len) && arg[len] == '=') {
                    *strings[j].value = arg + len + 1;
                    matched = true;
                    break;
                }
            }
            for (size_t j = 0; !matched && j < sizeof(flags) / sizeof(*flags); ++j)
                if (!strcmp(arg, flags[j].name)) {
                    *flags[j].value = true;
                    matched = true;
                }
            if (!matched)
                goto invalid;
        }
    }

    if (!strcmp(language, "core"))
        nmf_language_select(NMF_LANGUAGE_CORE);
    else if (!strcmp(language, "generics"))
        nmf_language_select(NMF_LANGUAGE_GENERICS);
    else if (strcmp(language, "values"))
        goto invalid;
    if (!count)
        goto invalid;
    size_t command;
    for (command = 0; command < sizeof(actions) / sizeof(*actions); ++command)
        if (!strcmp(pos[0], actions[command]))
            break;
    if (command == sizeof(actions) / sizeof(*actions))
        goto invalid;
    if (format && strcmp(format, "text") && strcmp(format, "json") && strcmp(format, "json-pretty"))
        goto invalid;
    bool extension = target && profile && !strcmp(target, "nmo-ext");
    if ((target || profile) && (!extension || !nmf_libnmo_profile_supported(profile)))
        goto invalid;
    request.action = (nmf_cli_action_t)command;
    request.json = format && strcmp(format, "text");
    bool writes = command == NMF_CLI_COMPILE || command == NMF_CLI_APPLY;
    bool decompile = command == NMF_CLI_DECOMPILE;
    bool recover = command == NMF_CLI_RECOVER;
    bool package = count == 2 && nmf_package_path(pos[1]) &&
                   (command == NMF_CLI_COMPILE || command == NMF_CLI_CHECK);
    bool pack = decompile && nmf_package_path(request.output);
    if ((pack && (!request.objects || !request.lift || request.names_from || request.restore_source ||
                  request.geometry || request.bindings || request.compact || request.inline_raw || import_count)) ||
        ((package || pack) && (request.json || request.options.managed ||
         request.options.map_input_path || request.options.map_output_path || request.options.emit_patch_path ||
         request.options.require_schedule_preserved || request.options.registered)))
        goto invalid;
    bool one_input = decompile || recover || request.create_new || package;
    if (count != (one_input ? 2 : 3) ||
        (writes && !request.options.dry_run && !request.output) ||
        (request.output && !writes && !decompile) ||
        (request.options.dry_run && !writes && !recover) ||
        (request.create_new && command != NMF_CLI_COMPILE) || (all && !decompile) ||
        (request.compact && !request.objects) ||
        (request.bindings && (!request.objects || !request.lift || request.compact || request.restore_source)) ||
        (request.geometry && (!request.objects || !request.output)) ||
        (request.records && (!decompile || request.objects || request.lift || request.inline_raw || import_count)) ||
        (no_import && (!decompile || import_count)) ||
        (request.encoding && !request.view) ||
        (request.restore_source && (!decompile || !request.lift || request.names_from ||
                                    request.compact || request.geometry || import_count)) ||
        (request.names_from && (!decompile || request.view || request.records || (request.objects && !request.lift))) ||
        (request.view && (!decompile || import_count || no_import || request.inline_raw || request.lift ||
                          request.objects || request.records || request.compact)) ||
        ((import_count || request.inline_raw || request.lift || request.objects) && !decompile) ||
        (request.json && decompile && !request.output) ||
        (request.options.managed && command != NMF_CLI_COMPILE && command != NMF_CLI_CHECK) ||
        (!writes && (request.options.map_input_path || request.options.map_output_path ||
                     request.options.emit_patch_path || request.options.require_schedule_preserved)))
        goto invalid;
    request.input = pos[1];
    request.base = one_input ? NULL : pos[2];

    if (!data_dir) {
        data_dir = getenv("NMO_DATA_DIR");
        if (!data_dir || !*data_dir)
            data_dir = NMF_DEFAULT_DATA_DIR;
    }
    if (!directory_count) {
        const char *root = getenv("NMF_LIBRARY_DIR");
        if (!root || !*root) {
            FILE *installed = fopen(NMF_DEFAULT_LIBRARY_DIR "/standard.nmf", "rb");
            root = installed ? NMF_DEFAULT_LIBRARY_DIR : NMF_SOURCE_LIBRARY_DIR;
            if (installed)
                fclose(installed);
        }
        directories[directory_count++] = root;
    }
    nmf_library_path_t *path = NULL;
    nmf_diagnostic_t made = {0};
    nmf_status_t status = nmf_library_path_create(directories, directory_count, &path, &made);
    if (status != NMF_OK) {
        fprintf(stderr, "Error: %s\n", made.detail ? made.detail : nmf_status_name(status));
        nmf_diagnostic_release(&made);
        free(directories);
        free(imports);
        return NMF_CLI_INTERNAL;
    }
    request.options.libraries = nmf_library_path_libraries(path);
    if (pack || package) {
        nmo_context_t *host = pack ? nmf_libnmo_create_profile_context(data_dir, profile) : NULL;
        if (pack && !host)
            status = NMF_HOST_FAILED;
        else if (pack)
            status = nmf_package_export(host, request.input, request.output, data_dir, profile, directories,
                                        directory_count, request.options.libraries, &made);
        else
            status = nmf_package_build(request.input, data_dir, profile, directories, directory_count,
                                       request.options.dry_run ? NULL : request.output, &made);
        if (host)
            nmo_context_release(host);
        if (status != NMF_OK)
            fprintf(stderr, "Error: %s\n", made.detail ? made.detail : nmf_status_name(status));
        nmf_diagnostic_release(&made);
        nmf_library_path_destroy(path);
        free(directories);
        free(imports);
        return status == NMF_OK ? NMF_CLI_OK : NMF_CLI_IO;
    }
    free(directories);
    request.imports = imports;
    request.import_count = import_count;
    /* Told of no library, decompile imports those NeMoFlow comes with, so
     * that the blocks they declare read as nodes. */
    const char **bundled = NULL;
    char *bundled_names = NULL;
    if (decompile && !request.restore_source && !import_count && !no_import && !request.objects && !request.records && !request.view) {
        if (!split_bundled(&bundled, &bundled_names, &request.import_count)) {
            fprintf(stderr, "Error: out of memory\n");
            nmf_library_path_destroy(path);
            free(imports);
            return NMF_CLI_INTERNAL;
        }
        if (bundled) {
            request.imports = bundled;
            request.bundled_imports = true;
        }
    }
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(data_dir, profile);
    if (!ctx) {
        fprintf(stderr, "Error: could not initialize %s\n", extension ? profile : "libnmo");
        nmf_library_path_destroy(path);
        free(bundled);
        free(bundled_names);
        free(imports);
        return NMF_CLI_INTERNAL;
    }
    int result = nmf_cli_execute(ctx, &request);
    nmo_context_release(ctx);
    nmf_library_path_destroy(path);
    free(bundled);
    free(bundled_names);
    free(imports);
    return result;

invalid:
    free(directories);
    free(imports);
    usage(stderr);
    return NMF_CLI_USAGE;
}
