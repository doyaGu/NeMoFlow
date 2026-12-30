#ifndef NMF_COMMON_H
#define NMF_COMMON_H

#define NMF_LANGUAGE_REVISION "0.4"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What every part of NeMoFlow shares. The conventions of all its headers:
 *
 * - A call that can fail returns nmf_status_t. Where there is more to say,
 *   it writes the detail into an optional diagnostic. Pass NULL to omit it.
 * - A call that makes something takes `out` last before the diagnostic and
 *   sets it to NULL when it fails. What it makes is released with the
 *   matching *_destroy, which accepts NULL.
 * - What is handed in is borrowed for the duration of the call unless a
 *   header says it has to outlive a handle.
 * - A const pointer handed out belongs to the handle it came from and stays
 *   valid until that handle is destroyed or changed as documented.
 * - Text and other memory handed out to keep is released with nmf_free. */

typedef enum nmf_status {
    NMF_OK,
    NMF_INVALID_ARGUMENT,
    NMF_OUT_OF_MEMORY,
    NMF_INVALID_SOURCE,
    NMF_UNSUPPORTED,
    NMF_SOURCE_UNAVAILABLE,
    NMF_HOST_FAILED /* A callback of the host failed; its own status is given alongside. */
} nmf_status_t;

/* Zero-initialize before first use. Each call replaces the previous result;
 * success leaves an empty diagnostic. The diagnostic owns its strings: do
 * not shallow-copy it or free its fields separately. Failure to allocate
 * detail or path leaves that field NULL without changing the error status. */
typedef struct nmf_diagnostic {
    nmf_status_t status; /* The status returned by the call. */
    /* Half-open range: one-based line and byte column, or all zero if unknown. */
    size_t line, column, end_line, end_column;
    char *detail; /* Optional NUL-terminated message. */
    char *path;   /* Optional NUL-terminated source path or library name. */
} nmf_diagnostic_t;

/* Free the strings and clear the diagnostic. Accepts NULL and a zero value. */
void nmf_diagnostic_release(nmf_diagnostic_t *diagnostic);

/* One source text. A set of them is an entry, sources[0], and the files it
 * imports, found by their canonical path relative to a virtual root. */
typedef struct nmf_source {
    const char *path; /* Canonical and relative; optional for a lone source. */
    const char *text;
    size_t size;
} nmf_source_t;

/* Where libraries are found: libraries of declarations a source sees by
 * name rather than by path (nmf/library.h). The standard declaration, which
 * every source sees, is the library named "standard"; a source imports any
 * other by its name, `import Logics as L;`. `read` gives the text of the
 * library of `name`, and NMF_SOURCE_UNAVAILABLE when there is none of that
 * name. The text stays the resolver's; it has to stay valid until `read` is
 * called again or the call that was given the resolver returns. */
typedef struct nmf_libraries {
    void *user;
    nmf_status_t (*read)(void *user, const char *name, const char **text, size_t *size);
} nmf_libraries_t;

/* An identifier the Virtools SDK defines: a prototype, a parameter type or a
 * manager. */
typedef struct nmf_guid {
    uint32_t d1, d2;
} nmf_guid_t;

/* The GUID with words d1 and d2, which every GUID constant names. It is a
 * compound literal, which standard C (and MSVC) takes in no static
 * initializer, so a static table of GUID constants defines NMF_GUID_C as
 * the braced words around itself, between push_macro and pop_macro. */
#define NMF_GUID_C(d1, d2) ((nmf_guid_t){(d1), (d2)})

/* What a prototype declares, each kind a list in the order declared. A
 * host's catalog and a program's blocks describe a prototype in these. */
typedef enum nmf_slot_kind {
    NMF_SLOT_PULSE_IN,
    NMF_SLOT_PULSE_OUT,
    NMF_SLOT_IN,    /* input parameters */
    NMF_SLOT_OUT,   /* output parameters */
    NMF_SLOT_LOCAL, /* locals and settings, as one list */
    NMF_SLOT_KINDS
} nmf_slot_kind_t;

/* A short English name of a status, such as "invalid source". */
const char *nmf_status_name(nmf_status_t status);

void nmf_free(void *memory);

#ifdef __cplusplus
}
#endif
#endif
