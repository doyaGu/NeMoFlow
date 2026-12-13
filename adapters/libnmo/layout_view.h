#ifndef NMF_LIBNMO_LAYOUT_VIEW_H
#define NMF_LIBNMO_LAYOUT_VIEW_H

#include "../../src/regions/layout.h"
#include "format/nmo_interface_chunk.h"

typedef struct nmf_layout_scope {
    nmo_interface_body_t *body;
    size_t first, end; /* Half-open range of descendants in the stored preorder. */
    uint32_t depth;
} nmf_layout_scope_t;

bool nmf_layout_scope(nmo_interface_data_t *, uint32_t graph, nmf_layout_scope_t *);

struct nmf_structure;
/* Defaults for the visible behavior roles in each graph, indexed by role. */
nmo_status_t nmf_layout_positions(const struct nmf_structure *, nmf_layout_position_t *);
/* In legacy mode, preserve the old positional defaults before an edit. */
nmo_status_t nmf_layout_remember_positions(struct nmf_structure *, bool legacy);
nmf_layout_position_t nmf_layout_region_position(const struct nmf_structure *, size_t);

static inline nmf_layout_route_t nmf_layout_route_at(const void *links, size_t index)
{
    const nmo_interface_link_t *link = (const nmo_interface_link_t *)links + index;
    return (nmf_layout_route_t){
        .id = link->link_id,
        .type = link->type,
        .highlight = link->highlight,
        .start = {link->start.id, link->start.index, link->start.type},
        .end = {link->end.id, link->end.index, link->end.type},
        .points = link->points,
        .point_count = link->point_count,
    };
}

#endif
