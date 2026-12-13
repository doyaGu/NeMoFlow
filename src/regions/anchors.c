#include "anchors.h"

#include <string.h>

static bool same_name(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

nmf_bound_anchor_t nmf_anchor_find_object(nmf_anchor_objects_t lane, const char *name, uint32_t file_id)
{
    const nmf_anchor_object_t *found = NULL;
    for (size_t i = 0; i < lane.count; ++i) {
        const nmf_anchor_object_t *object = &lane.items[i];
        if (object->identity && (file_id ? object->file_id == file_id : same_name(object->name, name))) {
            if (found)
                return (nmf_bound_anchor_t){0};
            found = object;
        }
    }
    return found && found->selectable ? (nmf_bound_anchor_t){found->identity, found->file_id}
                                      : (nmf_bound_anchor_t){0};
}

bool nmf_anchor_has_name(nmf_anchor_objects_t lane, const char *name)
{
    for (size_t i = 0; i < lane.count; ++i)
        if (lane.items[i].identity && same_name(lane.items[i].name, name))
            return true;
    return false;
}

nmf_bound_anchor_t nmf_anchor_find_occurrence(nmf_anchor_objects_t lane, const char *name,
                                             uint64_t occurrence)
{
    for (size_t i = 0; i < lane.count; i++) {
        const nmf_anchor_object_t *object = &lane.items[i];
        if (!object->identity || !same_name(object->name, name))
            continue;
        if (!occurrence)
            return object->selectable ? (nmf_bound_anchor_t){object->identity, object->file_id}
                                      : (nmf_bound_anchor_t){0};
        occurrence--;
    }
    return (nmf_bound_anchor_t){0};
}

nmf_bound_anchor_t nmf_anchor_find_port(nmf_anchor_objects_t lane, const char *label, bool numbered,
                                       uint64_t index)
{
    nmf_bound_anchor_t found = {0};
    for (size_t i = 0; i < lane.count; ++i) {
        const nmf_anchor_object_t *port = &lane.items[i];
        if (port->identity && ((numbered && index == i) || same_name(port->name, label))) {
            if (found.identity)
                return (nmf_bound_anchor_t){0};
            found = (nmf_bound_anchor_t){port->identity, port->file_id};
        }
    }
    return found;
}

nmf_anchor_match_t nmf_anchor_find_edge(nmf_anchor_edges_t lane, uint32_t source, uint32_t target,
                                       int16_t initial_delay, int16_t current_delay, nmf_bound_anchor_t *out)
{
    *out = (nmf_bound_anchor_t){0};
    nmf_bound_anchor_t found = {0};
    for (size_t i = 0; i < lane.count; ++i) {
        const nmf_anchor_edge_t *edge = &lane.items[i];
        if (edge->identity && edge->source == source && edge->target == target &&
            edge->initial_delay == initial_delay && edge->current_delay == current_delay) {
            if (found.identity)
                return NMF_ANCHOR_AMBIGUOUS;
            found = (nmf_bound_anchor_t){edge->identity, edge->file_id};
        }
    }
    *out = found;
    return found.identity ? NMF_ANCHOR_UNIQUE : NMF_ANCHOR_MISSING;
}
