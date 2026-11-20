#include "command.h"
#include "object/nmo_context.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const actions[] = {"decompile", "compile", "check", "compare", "recover", "apply-patch"};

static void usage(FILE *out)
{
    fputs("Usage: nemoflow [--format text|json] [--data-dir DIR] COMMAND\n"
          "\n"
          "  compile SOURCE.nmf BASE -o OUTPUT [--managed] [--emit-patch PATCH]\n"
          "  compile --new SOURCE.nmf -o OUTPUT.nms\n"
          "  check SOURCE.nmf BASE [--managed]\n"
          "  decompile GRAPH [-o SOURCE.nmf]\n"
          "  compare EXPECTED ACTUAL\n"
          "  apply-patch PATCH BASE -o OUTPUT\n"
          "  recover GRAPH\n"
          "\n"
          "compile, apply-patch and recover accept --dry-run.\n"
          "compile and apply-patch accept --require-schedule-preserved.\n", out);
}

int main(int argc, char **argv)
{
    nemoflow_cli_request_t request = {0};
    const char *data_dir = NULL, *format = NULL;
    struct { const char *name, *short_name; const char **value; } strings[] = {
        {"--output", "-o", &request.output},
        {"--format", "-f", &format},
        {"--data-dir", NULL, &data_dir},
        {"--map-in", NULL, &request.options.map_input_path},
        {"--map-out", NULL, &request.options.map_output_path},
        {"--emit-patch", NULL, &request.options.emit_patch_path},
    };
    bool all = false;
    struct { const char *name; bool *value; } flags[] = {
        {"--dry-run", &request.options.dry_run},
        {"--managed", &request.options.managed},
        {"--require-schedule-preserved", &request.options.require_schedule_preserved},
        {"--new", &request.create_new},
        {"--all", &all},
    };
    const char *pos[3];
    size_t count = 0;
    bool positional_only = false;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (positional_only || arg[0] != '-') {
            if (count == sizeof(pos) / sizeof(*pos))
                goto invalid;
            pos[count++] = arg;
        } else if (!strcmp(arg, "--")) {
            positional_only = true;
        } else if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            usage(stdout);
            return NEMOFLOW_CLI_OK;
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
    request.action = (nemoflow_cli_action_t)command;
    request.json = format && strcmp(format, "text");
    bool writes = command == NEMOFLOW_CLI_COMPILE || command == NEMOFLOW_CLI_APPLY;
    bool decompile = command == NEMOFLOW_CLI_DECOMPILE;
    bool recover = command == NEMOFLOW_CLI_RECOVER;
    bool one_input = decompile || recover || request.create_new;
    if (count != (one_input ? 2 : 3) ||
        (writes && !request.options.dry_run && !request.output) ||
        (request.output && !writes && !decompile) ||
        (request.options.dry_run && !writes && !recover) ||
        (request.create_new && command != NEMOFLOW_CLI_COMPILE) || (all && !decompile) ||
        (request.json && decompile && !request.output) ||
        (request.options.managed && command != NEMOFLOW_CLI_COMPILE && command != NEMOFLOW_CLI_CHECK) ||
        (!writes && (request.options.map_input_path || request.options.map_output_path ||
                     request.options.emit_patch_path || request.options.require_schedule_preserved)))
        goto invalid;
    request.input = pos[1];
    request.base = one_input ? NULL : pos[2];

    if (!data_dir) {
        data_dir = getenv("NMO_DATA_DIR");
        if (!data_dir || !*data_dir)
            data_dir = NEMOFLOW_DEFAULT_DATA_DIR;
    }
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = data_dir});
    if (!ctx) {
        fprintf(stderr, "Error: could not initialize libnmo\n");
        return NEMOFLOW_CLI_INTERNAL;
    }
    int result = nemoflow_cli_execute(ctx, &request);
    nmo_context_release(ctx);
    return result;

invalid:
    usage(stderr);
    return NEMOFLOW_CLI_USAGE;
}
