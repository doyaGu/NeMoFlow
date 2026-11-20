#include "publication.h"

int flow_publish_transaction(const flow_publication_t *tx)
{
    int status = tx->freeze_generation(tx->user);
    if (!status)
        status = tx->validate_commit(tx->user);
    if (!status)
        status = tx->replace_manifest(tx->user);
    if (!status)
        status = tx->export_committed(tx->user);
    return status;
}

int flow_repair_exports(void *user, bool dry_run, int (*validate)(void *), int (*repair)(void *))
{
    int status = validate(user);
    return status || dry_run ? status : repair(user);
}
