#ifndef NMF_REGIONS_ANCHORS_H
#define NMF_REGIONS_ANCHORS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Identities are local to the captured document and zero marks a missing
 * reference. File IDs are the persistent names used by anchored selectors. */
typedef struct nmf_anchor_object {
    uint32_t identity, file_id;
    const char *name;
    bool selectable, saved_active;
} nmf_anchor_object_t;

typedef struct nmf_anchor_objects {
    const nmf_anchor_object_t *items;
    size_t count;
} nmf_anchor_objects_t;

typedef struct nmf_anchor_edge {
    uint32_t identity, source, target;
    int16_t initial_delay, current_delay;
    uint32_t file_id;
} nmf_anchor_edge_t;

typedef struct nmf_anchor_edges {
    const nmf_anchor_edge_t *items;
    size_t count;
} nmf_anchor_edges_t;

typedef enum nmf_anchor_match {
    NMF_ANCHOR_MISSING,
    NMF_ANCHOR_UNIQUE,
    NMF_ANCHOR_AMBIGUOUS,
} nmf_anchor_match_t;

/* A successful binding keeps both identities after the snapshot is released. */
typedef struct nmf_bound_anchor {
    uint32_t identity, file_id;
} nmf_bound_anchor_t;

/* The snapshot preserves raw lane order, holes and duplicate references. */
nmf_bound_anchor_t nmf_anchor_find_object(nmf_anchor_objects_t, const char *name, uint32_t file_id);
nmf_bound_anchor_t nmf_anchor_find_occurrence(nmf_anchor_objects_t, const char *name, uint64_t occurrence);
bool nmf_anchor_has_name(nmf_anchor_objects_t, const char *name);
nmf_bound_anchor_t nmf_anchor_find_port(nmf_anchor_objects_t, const char *label, bool numbered,
                                       uint64_t index);
/* An omitted delay is a wildcard, never a request for zero. */
typedef struct nmf_anchor_assertions {
    uint32_t file_id;
    bool has_initial, has_current;
    int16_t initial, current;
} nmf_anchor_assertions_t;

nmf_anchor_match_t nmf_anchor_find_edge(nmf_anchor_edges_t, uint32_t source, uint32_t target,
                                       nmf_anchor_assertions_t, nmf_anchor_edge_t *);

#endif
