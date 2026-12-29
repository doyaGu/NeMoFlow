#include "../../src/model/unit_path.h"
#include "names.h"
#include <stdio.h>
#include <string.h>

bool nmf_path_exact_child(const char *parent, const char *name)
{
    char path[NMF_PATH_CAPACITY];
    if (snprintf(path, sizeof path, "%s/%s", parent, name) >= (int)sizeof path)
        return false;
    wchar_t *file = wide_of(path), *leaf = wide_of(name);
    WIN32_FIND_DATAW data;
    HANDLE h = file ? FindFirstFileW(file, &data) : INVALID_HANDLE_VALUE;
    bool ok = h != INVALID_HANDLE_VALUE && leaf && !wcscmp(leaf, data.cFileName);
    if (h != INVALID_HANDLE_VALUE)
        FindClose(h);
    free(file);
    free(leaf);
    return ok;
}

bool nmf_path_canonical(const char *path, char result[NMF_PATH_CAPACITY])
{
    wchar_t *input = wide_of(path);
    wchar_t *resolved = input ? final_name(input) : NULL;
    char *actual = resolved ? utf8_of(resolved) : NULL;
    bool ok = actual && strlen(actual) < NMF_PATH_CAPACITY;
    if (ok) {
        strcpy(result, actual);
        for (char *p = result; *p; ++p)
            if (*p == '\\')
                *p = '/';
    }
    free(actual);
    free(resolved);
    free(input);
    return ok;
}

bool nmf_path_identity(const char *path, bool directory, nmf_physical_file_t *identity)
{
    wchar_t *file = wide_of(path);
    if (!file)
        return false;
    HANDLE h = CreateFileW(file, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(file);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION info;
    bool ok = GetFileInformationByHandle(h, &info) && GetFileType(h) == FILE_TYPE_DISK &&
              !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
    if (ok)
        *identity = (nmf_physical_file_t){info.dwVolumeSerialNumber,
            ((uintmax_t)info.nFileIndexHigh << 32) | info.nFileIndexLow};
    CloseHandle(h);
    return ok;
}
