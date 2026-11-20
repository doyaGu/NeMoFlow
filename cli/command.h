#ifndef NEMOFLOW_CLI_COMMAND_H
#define NEMOFLOW_CLI_COMMAND_H

#include "nemoflow/libnmo.h"

typedef enum nemoflow_cli_action {
    NEMOFLOW_CLI_DECOMPILE,
    NEMOFLOW_CLI_COMPILE,
    NEMOFLOW_CLI_CHECK,
    NEMOFLOW_CLI_COMPARE,
    NEMOFLOW_CLI_RECOVER,
    NEMOFLOW_CLI_APPLY
} nemoflow_cli_action_t;

enum { NEMOFLOW_CLI_OK = 0, NEMOFLOW_CLI_USAGE = 1, NEMOFLOW_CLI_IO = 2,
       NEMOFLOW_CLI_INTERNAL = 5 };

typedef struct nemoflow_cli_request {
    nemoflow_cli_action_t action;
    const char *input, *base, *output;
    nmo_flow_compile_options_t options;
    bool json, create_new;
} nemoflow_cli_request_t;

int nemoflow_cli_execute(nmo_context_t *ctx, const nemoflow_cli_request_t *request);

#endif
