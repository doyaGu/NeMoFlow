#ifndef NEMOFLOW_ARTIFACTS_PUBLICATION_H
#define NEMOFLOW_ARTIFACTS_PUBLICATION_H

#include <stdbool.h>

typedef struct flow_publication {
    void *user;
    int (*freeze_generation)(void *);
    int (*validate_commit)(void *);
    int (*replace_manifest)(void *);
    int (*export_committed)(void *);
} flow_publication_t;

/* The manifest is the commit point. A failed manifest replacement may have
 * become visible before a directory sync failed. The adapter reports that
 * state and recovery repairs exports from the committed generation. */
int flow_publish_transaction(const flow_publication_t *);
int flow_repair_exports(void *user, bool dry_run, int (*validate)(void *),
                        int (*repair)(void *));

#endif
