#include "internal.h"
#include <stdlib.h>

nmo_status_t nmf_file_sha256(const char *path, char out[65])
{
    if (!path || !out)
        return NMO_ERR_INVALID_ARGUMENT;
    nmf_buffer_t b = {0};
    nmo_status_t s = nmf_read(path, &b);
    if (s == NMO_OK)
        nmf_sha256(b.data, b.size, out);
    free(b.data);
    return s;
}
