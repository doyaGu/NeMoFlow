/* Basic file I/O and hashing helpers over nmf_fs_t. */
#include "artifact.h"

#include <stdlib.h>
#include <string.h>

nmf_status_t nmf_fs_read(const nmf_fs_t *fs, const char *path, size_t limit, char **out_data,
                         size_t *out_size)
{
    if (out_data)
        *out_data = NULL;
    if (out_size)
        *out_size = 0;
    if (!fs || !fs->read_file || !path || !out_data || !out_size)
        return NMF_INVALID_ARGUMENT;
    return fs->read_file(fs->user, path, limit, out_data, out_size);
}

nmf_status_t nmf_file_read_buffer(const nmf_fs_t *fs, const char *path, size_t limit,
                                  nmf_buffer_t *out)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    char *data = NULL;
    size_t size = 0;
    nmf_status_t status = nmf_fs_read(fs, path, limit, &data, &size);
    if (status != NMF_OK) {
        free(data);
        return status;
    }
    if (size)
        nmf_append(out, data, size);
    else if (!out->data)
        nmf_append(out, "", 0);
    free(data);
    return out->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

nmf_status_t nmf_fs_write(const nmf_fs_t *fs, const char *path, const void *data, size_t size)
{
    if (!fs || !fs->write_file || !path || (size && !data))
        return NMF_INVALID_ARGUMENT;
    return fs->write_file(fs->user, path, data, size);
}

nmf_status_t nmf_fs_sha256(const nmf_fs_t *fs, const char *path, char out_hex[65])
{
    if (!fs || !path || !out_hex)
        return NMF_INVALID_ARGUMENT;
    nmf_buffer_t bytes = {0};
    nmf_status_t status = nmf_file_read_buffer(fs, path, SIZE_MAX, &bytes);
    if (status == NMF_OK)
        nmf_sha256(bytes.data, bytes.size, out_hex);
    free(bytes.data);
    return status;
}
