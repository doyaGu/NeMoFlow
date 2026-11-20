#ifndef NEMOFLOW_WORKFLOW_H
#define NEMOFLOW_WORKFLOW_H

#include "core.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nemoflow_snapshot nemoflow_snapshot_t;

typedef struct nemoflow_snapshot_record {
    uint32_t file_id;
    const void *data;
    size_t size;
} nemoflow_snapshot_record_t;

/* Create an owned, ordered snapshot. The first record has file ID zero and
 * contains document metadata. The adapter defines its canonical record
 * encoding and uses that encoding for both expected and observed snapshots. */
nemoflow_status_t nemoflow_snapshot_create(const nemoflow_snapshot_record_t *, size_t count,
                                           nemoflow_snapshot_t **out);
void nemoflow_snapshot_destroy(nemoflow_snapshot_t *);

/* The file adapter owns the snapshots for the lifetime of this call. Its
 * nonzero status codes are returned unchanged. Mismatch reports and returns
 * an error. A dry run only executes preflight. */
typedef struct nemoflow_document_port {
    void *user;
    int (*stage)(void *, bool dry_run, const nemoflow_snapshot_t **expected);
    int (*observe)(void *, const nemoflow_snapshot_t **observed);
    int (*mismatch)(void *, const nemoflow_snapshot_t *, const nemoflow_snapshot_t *);
} nemoflow_document_port_t;

int nemoflow_workflow_verify_document(const nemoflow_document_port_t *, bool dry_run);

#ifdef __cplusplus
}
#endif
#endif
