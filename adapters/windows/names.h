/* UTF-8 source paths and Win32 file handles. */
#ifndef NMF_WINDOWS_NAMES_H
#define NMF_WINDOWS_NAMES_H
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>

static wchar_t *wide_of(const char *text)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof(*w)) : NULL;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

static char *utf8_of(const wchar_t *text)
{
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, s, n, NULL, NULL) != n) {
        free(s);
        s = NULL;
    }
    return s;
}

/* The full name of an existing file or directory, links followed and in the
 * case the volume keeps it, without the \\?\ prefix. */
static wchar_t *final_name(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    wchar_t *out = NULL;
    DWORD n = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *w = n ? malloc((size_t)n * sizeof(*w)) : NULL;
    DWORD got = w ? GetFinalPathNameByHandleW(h, w, n, FILE_NAME_NORMALIZED) : 0;
    if (got > 0 && got < n) {
        const wchar_t *start = w;
        if (!wcsncmp(w, L"\\\\?\\UNC\\", 8)) {
            w[6] = L'\\';
            start = w + 6;
        } else if (!wcsncmp(w, L"\\\\?\\", 4)) {
            start = w + 4;
        }
        out = malloc((wcslen(start) + 1) * sizeof(*out));
        if (out)
            wcscpy(out, start);
    }
    free(w);
    CloseHandle(h);
    return out;
}

#endif
