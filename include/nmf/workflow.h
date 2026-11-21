#ifndef NMF_WORKFLOW_H
#define NMF_WORKFLOW_H

#include "core.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nmf_snapshot nmf_snapshot_t;

typedef struct nmf_snapshot_record {
    uint32_t file_id;
    const void *data;
    size_t size;
} nmf_snapshot_record_t;

/* Create an owned, ordered snapshot. The first record has file ID zero and
 * contains document metadata. The adapter defines its canonical record
 * encoding and uses that encoding for both expected and observed snapshots. */
nmf_status_t nmf_snapshot_create(const nmf_snapshot_record_t *, size_t count,
                                           nmf_snapshot_t **out);
void nmf_snapshot_destroy(nmf_snapshot_t *);

/* The file adapter owns the snapshots for the lifetime of this call. Its
 * nonzero status codes are returned unchanged. Mismatch reports and returns
 * an error. A dry run only executes preflight. */
typedef struct nmf_document_port {
    void *user;
    int (*stage)(void *, bool dry_run, const nmf_snapshot_t **expected);
    int (*observe)(void *, const nmf_snapshot_t **observed);
    int (*mismatch)(void *, const nmf_snapshot_t *, const nmf_snapshot_t *);
} nmf_document_port_t;

int nmf_workflow_verify_document(const nmf_document_port_t *, bool dry_run);

#ifdef __cplusplus
}
#endif
#endif
