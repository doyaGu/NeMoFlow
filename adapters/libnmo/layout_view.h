#ifndef NMF_LIBNMO_LAYOUT_VIEW_H
#define NMF_LIBNMO_LAYOUT_VIEW_H

#include "../../src/regions/layout.h"
#include "format/nmo_interface_chunk.h"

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
