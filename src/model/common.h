#ifndef NMF_MODEL_COMMON_H
#define NMF_MODEL_COMMON_H

#include "../../include/nmf/common.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct nmf_buffer {
    char *data;
    size_t size, capacity;
    bool failed;
} nmf_buffer_t;

static inline bool nmf_guid_equal(nmf_guid_t a, nmf_guid_t b)
{
    return a.d1 == b.d1 && a.d2 == b.d2;
}

void nmf_append(nmf_buffer_t *, const void *, size_t);
void nmf_printf(nmf_buffer_t *, const char *, ...);
void nmf_sha256(const void *, size_t, char hex[65]);
nmf_status_t nmf_core_error(nmf_diagnostic_t *, nmf_status_t, const char *, ...);

#endif
