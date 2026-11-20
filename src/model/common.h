#ifndef NEMOFLOW_MODEL_COMMON_H
#define NEMOFLOW_MODEL_COMMON_H

#include "../../include/nemoflow/core.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct flow_buffer {
    char *data;
    size_t size, capacity;
    bool failed;
} flow_buffer_t;

void flow_append(flow_buffer_t *, const void *, size_t);
void flow_printf(flow_buffer_t *, const char *, ...);
void flow_sha256(const void *, size_t, char hex[65]);
nemoflow_status_t flow_core_error(nemoflow_diagnostic_t *, nemoflow_status_t, const char *, ...);

#endif
