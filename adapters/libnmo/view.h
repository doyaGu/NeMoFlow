#ifndef NMF_LIBNMO_VIEW_H
#define NMF_LIBNMO_VIEW_H

#include "internal.h"

/* The behavior graphs of a document as text for reading (src/decompile/view.h),
 * titled `title`: owned text to free with nmf_free(). Integers of the enums
 * and flags the `types` library of `libraries` declares read as their names;
 * text that is not UTF-8 reads as `encoding` (text_encoding.h; NULL:
 * Windows-1252). */
nmo_status_t nmf_libnmo_view(nmo_document_t *document, const nmf_libraries_t *libraries, const char *encoding,
                             const char *title, char **out, size_t *size, nmf_report_t *report);

#endif
