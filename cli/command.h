#ifndef NMF_CLI_COMMAND_H
#define NMF_CLI_COMMAND_H

#include "nmf/libnmo.h"

typedef enum nmf_cli_action {
    NMF_CLI_DECOMPILE,
    NMF_CLI_COMPILE,
    NMF_CLI_CHECK,
    NMF_CLI_COMPARE,
    NMF_CLI_RECOVER,
    NMF_CLI_APPLY
} nmf_cli_action_t;

enum { NMF_CLI_OK = 0, NMF_CLI_USAGE = 1, NMF_CLI_IO = 2,
       NMF_CLI_INTERNAL = 5 };

typedef struct nmf_cli_request {
    nmf_cli_action_t action;
    const char *input, *base, *output;
    nmf_compile_options_t options;
    /* The libraries a decompile writes the instances of their blocks with
     * identity from, as nodes. */
    const char *const *imports;
    size_t import_count;
    /* The imports are the bundled libraries, chosen for want of any named:
     * if importing them fails, decompile without. */
    bool bundled_imports;
    bool json, create_new, inline_raw, lift, objects, records, compact, bindings, view;
    const char *encoding; /* Of the text in a view that is not UTF-8; NULL: Windows-1252. */
    const char *restore_source;
    const char *names_from; /* decompile: a source whose names the new one keeps. */
    const char *geometry; /* decompile --objects: folder for mesh geometry files. */
} nmf_cli_request_t;

int nmf_cli_execute(nmo_context_t *ctx, const nmf_cli_request_t *request);
/* `nemoflow library ...`: argv[0] is "library". */
int nmf_cli_library(int argc, char **argv);

#endif
