#include "../verification/snapshot.h"

int nmf_workflow_verify_document(const nmf_document_port_t *port, bool dry_run)
{
    if (!port || !port->stage || (!dry_run && (!port->observe || !port->mismatch)))
        return NMF_INVALID_ARGUMENT;
    const nmf_snapshot_t *expected = NULL, *observed = NULL;
    int status = port->stage(port->user, dry_run, &expected);
    if (status || dry_run)
        return status;
    status = port->observe(port->user, &observed);
    if (status)
        return status;
    if (!expected || !observed)
        return NMF_INVALID_SOURCE;
    if (nmf_compare_snapshots(expected, observed).count) {
        status = port->mismatch(port->user, expected, observed);
        return status ? status : NMF_INVALID_SOURCE;
    }
    return 0;
}
