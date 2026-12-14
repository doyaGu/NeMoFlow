/* Allowed-delta audit uses native state, not source records or exporter IR. */
#include "internal.h"
#include "scene_overlay.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_save_options.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "core/nmo_arena.h"
#include "format/nmo_chunk.h"
#include <stdlib.h>
#include <string.h>

static nmo_object_t *file(const nmo_object_repository_t *repo, uint32_t id)
{
    nmo_object_t *o = nmo_object_repository_find_by_file_id(repo, id);
    return o && o->file_id == id ? o : NULL;
}
static nmo_object_t *object(const nmo_object_repository_t *repo, uint32_t id, uint32_t cid,
                            const char *name)
{
    nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
    return o && o->class_id == cid && o->state && (!name || (o->name && !strcmp(o->name, name)))
               ? o
               : NULL;
}
/* Whether the saved Local holds the value the edit gave it. */
static nmo_status_t edited_value(const nmo_object_repository_t *repo, const nmo_parameter_state_t *value,
                                 const nmf_value_edit_t *v)
{
    if (!value->has_state || value->mode != v->mode)
        return NMO_ERR_INVALID_STATE;
    bool same = false;
    switch (v->store) {
    case NMF_STORED_BYTES:
        same = value->buffer_data.count == v->after_size && value->buffer_data.data &&
               !memcmp(value->buffer_data.data, v->after, v->after_size);
        break;
    case NMF_STORED_CHUNK: {
        nmo_arena_t *arena = value->subchunk ? nmo_arena_create(NULL, 4096) : NULL;
        void *bytes = NULL;
        size_t size = 0;
        same = arena && nmo_chunk_serialize_version1(value->subchunk, &bytes, &size, arena) == NMO_OK &&
               size == v->after_size && !memcmp(bytes, v->after, size);
        nmo_arena_destroy(arena);
        break;
    }
    case NMF_STORED_OBJECT: {
        const nmo_object_t *target = value->object_ref.state == NMO_REF_NONE
            ? NULL : nmo_object_repository_find_by_id(repo, nmo_ref_runtime_id(&value->object_ref));
        same = v->after_entry ? target && target->file_id == v->after_entry
                              : value->object_ref.state == NMO_REF_NONE || !nmo_ref_runtime_id(&value->object_ref);
        break;
    }
    case NMF_STORED_MANAGER:
        same = value->manager_value == v->after_entry &&
               value->manager_guid.d1 == v->manager.d1 && value->manager_guid.d2 == v->manager.d2;
        break;
    }
    return same ? NMO_OK : NMO_ERR_INVALID_STATE;
}

static bool lane(const nmo_array_t *a, const uint32_t *ids, size_t n)
{
    if (a->count != n)
        return false;
    for (size_t i = 0; i < n; ++i) {
        const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)a->data + i;
        if (ref->ref.state != NMO_REF_RESOLVED || ref->ref.id != ids[i] || ref->chunk)
            return false;
    }
    return true;
}
static bool empty_graph_fields(const nmo_behavior_state_t *s)
{
    return !s->runtime_flags && !s->priority && !s->behavior_type && !s->use_legacy_identifiers &&
           s->target_parameter.state == NMO_REF_NONE && !s->target_parameter.id &&
           !s->target_parameter.raw_id && !s->operations.count && !s->in_parameters.count &&
           !s->out_parameters.count && !s->local_parameters.count && !s->has_interface &&
           !s->interface_chunk && !s->interface_data && !s->has_single_activity &&
           !s->single_activity_flags;
}
static bool exact_ref(const nmo_array_t *a, size_t index, uint32_t id)
{
    if (index >= a->count || !a->data)
        return false;
    const nmo_behavior_ref_t *r = (const nmo_behavior_ref_t *)a->data + index;
    return r->ref.state == NMO_REF_RESOLVED && r->ref.id == id && !r->chunk;
}
bool nmf_new_bridge_valid(const nmo_object_repository_t *repo, const nmf_plan_t *p)
{
    if (p->created_count != 10)
        return false;
    const uint32_t *id = p->created;
    for (size_t i = 0; i < 10; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(repo, id[i]);
        if (!o || !o->state || o->file_id || o->flags || o->save_flags || o->type_guid.d1 ||
            o->type_guid.d2 || o->chunk ||
            ((nmo_object_state_t *)o->state)->visibility_flags != NMO_CKOBJECT_VISIBLE)
            return false;
    }
    nmo_object_t *go = object(repo, id[0], NMO_CID_BEHAVIOR, p->graph_name),
                 *no = object(repo, id[3], NMO_CID_BEHAVIOR, p->node_name);
    if (!go || !no)
        return false;
    nmo_behavior_state_t *g = go->state, *n = no->state;
    nmo_object_t *root = file(repo, p->root_file_id);
    nmo_behavior_state_t *rs = root ? root->state : NULL;
    if (!rs || !empty_graph_fields(g) || !empty_graph_fields(n) || g->flags || g->block_guid.d1 ||
        g->block_guid.d2 || g->block_version || g->compatible_class_id != rs->compatible_class_id ||
        nmo_behavior_owner_id(g) != root->id ||
        n->flags != (CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION | 384u) ||
        n->block_guid.d1 != 0x302561C4 || n->block_guid.d2 != 0x0D282980 ||
        n->block_version != 65536 || n->compatible_class_id != 19 ||
        nmo_behavior_owner_id(n) != id[0] || !g->has_save_flags ||
        g->save_flags != (CK_STATESAVE_BEHAVIORSUBBEHAV | CK_STATESAVE_BEHAVIORSUBLINKS |
                          CK_STATESAVE_BEHAVIORINPUTS | CK_STATESAVE_BEHAVIOROUTPUTS) ||
        !n->has_save_flags ||
        n->save_flags != (CK_STATESAVE_BEHAVIORINPUTS | CK_STATESAVE_BEHAVIOROUTPUTS) ||
        !lane(&g->inputs, id + 1, 1) || !lane(&g->outputs, id + 2, 1) ||
        !lane(&g->sub_behaviors, id + 3, 1) || !lane(&g->sub_behavior_links, id + 6, 2) ||
        !lane(&n->inputs, id + 4, 1) || !lane(&n->outputs, id + 5, 1) || n->sub_behaviors.count ||
        n->sub_behavior_links.count)
        return false;
    const size_t slots[] = {1, 2, 4, 5};
    const char *names[] = {p->graph_in, p->graph_out, p->node_in, p->node_out};
    for (size_t i = 0; i < 4; ++i) {
        nmo_object_t *o = object(repo, id[slots[i]], NMO_CID_BEHAVIORIO, names[i]);
        if (!o)
            return false;
        nmo_behaviorio_state_t *s = o->state;
        if (!s->has_flags ||
            s->old_flags != (i % 2 ? NMO_BEHAVIORIO_OLD_OUT : NMO_BEHAVIORIO_OLD_IN))
            return false;
    }
    nmo_object_t *from = file(repo, p->source_file_id), *to = file(repo, p->target_file_id);
    if (!from || !to)
        return false;
    uint32_t sources[] = {id[1], id[5], from->id, id[2]}, targets[] = {id[4], id[2], id[1], to->id};
    for (size_t i = 0; i < 4; ++i) {
        nmo_object_t *o = object(repo, id[6 + i], NMO_CID_BEHAVIORLINK, NULL);
        if (!o)
            return false;
        nmo_behaviorlink_state_t *s = o->state;
        if (o->name || nmo_behaviorlink_in_io_id(s) != sources[i] ||
            nmo_behaviorlink_out_io_id(s) != targets[i] || s->activation_delay ||
            s->initial_activation_delay || !s->has_format || !s->use_new_format ||
            s->has_legacy_curdelay || s->has_legacy_ios || s->has_legacy_delay)
            return false;
    }
    return true;
}
static bool same_ref(const nmo_array_t *a, size_t ai, const nmo_array_t *b, size_t bi)
{
    const nmo_behavior_ref_t *x = (nmo_behavior_ref_t *)a->data + ai,
                             *y = (nmo_behavior_ref_t *)b->data + bi;
    if (x->ref.state != y->ref.state ||
        (x->ref.state == NMO_REF_RESOLVED ? x->ref.id != y->ref.id
                                          : x->ref.raw_id != y->ref.raw_id))
        return false;
    return nmf_chunks_equal(x->chunk, y->chunk, 0);
}
static nmo_status_t mapped_lane(const nmo_object_repository_t *base, const nmo_object_repository_t *edited,
                                const nmo_array_t *src, nmo_array_t *out)
{
    *out = *src;
    out->data = calloc(src->count ? src->count : 1, sizeof(nmo_behavior_ref_t));
    if (!out->data)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < src->count; ++i) {
        nmo_behavior_ref_t *r = (nmo_behavior_ref_t *)out->data + i;
        *r = ((nmo_behavior_ref_t *)src->data)[i];
        if (r->ref.state == NMO_REF_RESOLVED) {
            nmo_object_t *o = file(edited, nmf_file_id(base, r->ref.id));
            if (!o) {
                free(out->data);
                out->data = NULL;
                return NMO_ERR_INVALID_STATE;
            }
            r->ref = nmo_ref_from_id(o->id);
        }
    }
    return NMO_OK;
}
nmo_status_t nmf_plan_audit(nmo_document_t *base_doc, nmo_document_t *edited_doc,
                             const nmf_plan_t *p, nmf_report_t *r)
{
    if (p->kind == NMF_KEEP)
        return NMO_OK;
    if (p->kind == NMF_OBJECT_FIELD)
        return nmf_scene_overlay_audit(base_doc, edited_doc, p, r);
    const nmf_plan_t unchanged_raw = {0};
    NMO_RETURN_IF_ERROR(nmf_plan_preserved_chunks(base_doc, edited_doc, &unchanged_raw, r));
    const nmo_object_repository_t *base = nmo_document_get_repository(base_doc),
                            *edited = nmo_document_get_repository(edited_doc);
    size_t count = nmo_object_repository_get_count(base);
    if (nmo_object_repository_get_count(edited) != count + p->created_count ||
        (p->kind == NMF_BRIDGE && !nmf_new_bridge_valid(edited, p)))
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_DELTA: unexpected object membership/bridge topology");
    nmo_object_id_t *order = calloc(count, sizeof(*order));
    if (!order)
        return NMO_ERR_NOMEM;
    nmo_status_t status = NMO_OK;
    nmo_arena_t *layout_arena = nmo_arena_create(NULL, 16384);
    if (!layout_arena) {
        free(order);
        return NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(base, i),
                     *other = file(edited, o->file_id);
        if (!other) {
            status = NMO_ERR_INVALID_STATE;
            goto done;
        }
        order[i] = other->id;
    }
    nmo_array_t old_children = {0}, old_links = {0}, children = {0}, links = {0};
    uint32_t save_flags = 0;
    bool has_save_flags = false, masked = false;
    struct masked_local {
        nmo_parameterlocal_state_t *state;
        nmo_parameter_state_t saved;
    } *locals = NULL;
    size_t local_count = 0;
    nmo_behavior_state_t *parent = NULL;
    nmo_behavior_state_t *layout_owner = NULL;
    nmo_interface_data_t *old_layout = NULL;
    bool old_runtime_ids = false;
    if (p->kind == NMF_VALUE) {
        locals = calloc(p->value_count, sizeof(*locals));
        if (!locals) {
            status = NMO_ERR_NOMEM;
            goto done;
        }
        for (size_t i = 0; i < p->value_count; ++i) {
            const nmf_value_edit_t *v = &p->values[i];
            nmo_object_t *a = file(base, v->file_id), *b = file(edited, v->file_id);
            if (!a || !b || a->class_id != NMO_CID_PARAMETERLOCAL || b->class_id != a->class_id ||
                !a->state || !b->state) {
                status = NMO_ERR_INVALID_STATE;
                goto restore;
            }
            nmo_parameterlocal_state_t *value = b->state;
            status = edited_value(edited, &value->base, v);
            if (status != NMO_OK)
                goto restore;
            /* Everything else the Local keeps must be as it was. */
            locals[local_count++] = (struct masked_local){value, value->base};
            value->base = ((nmo_parameterlocal_state_t *)a->state)->base;
        }
    } else {
        nmo_object_t *a = file(base, p->root_file_id), *b = file(edited, p->root_file_id);
        nmo_behavior_state_t *pre = a->state;
        parent = b->state;
        status = mapped_lane(base, edited, &pre->sub_behaviors, &children);
        if (status == NMO_OK)
            status = mapped_lane(base, edited, &pre->sub_behavior_links, &links);
        if (status != NMO_OK)
            goto restore;
        /* Independently check ordered children and links, including duplicates. */
        if (parent->sub_behaviors.count != children.count + 1 ||
            parent->sub_behavior_links.count != links.count + 1 || !parent->has_save_flags ||
            parent->save_flags !=
                (pre->save_flags | CK_STATESAVE_BEHAVIORSUBBEHAV | CK_STATESAVE_BEHAVIORSUBLINKS)) {
            status = NMO_ERR_INVALID_STATE;
            goto restore;
        }
        for (size_t i = 0; i < children.count; ++i)
            if (!same_ref(&parent->sub_behaviors, i, &children, i)) {
                status = NMO_ERR_INVALID_STATE;
                goto restore;
            }
        if (!exact_ref(&parent->sub_behaviors, children.count, p->created[0])) {
            status = NMO_ERR_INVALID_STATE;
            goto restore;
        }
        size_t k = 0, removed = 0;
        for (size_t i = 0; i < links.count; ++i) {
            uint32_t id = nmo_behavior_ref_array_get_id(&links, i);
            if (id == p->removed) {
                removed++;
                continue;
            }
            if (!same_ref(&parent->sub_behavior_links, k++, &links, i)) {
                status = NMO_ERR_INVALID_STATE;
                goto restore;
            }
        }
        if (removed != 1 || !exact_ref(&parent->sub_behavior_links, k, p->created[8]) ||
            !exact_ref(&parent->sub_behavior_links, k + 1, p->created[9])) {
            status = NMO_ERR_INVALID_STATE;
            goto restore;
        }
        if (p->routed_layout) {
            nmo_interface_data_t *restored = NULL;
            status = nmf_layout_audit(base_doc, edited_doc, p, layout_arena, &restored, r);
            if (status != NMO_OK)
                goto restore;
            layout_owner = file(edited, nmf_plan_layout_file_id(p))->state;
            old_layout = layout_owner->interface_data;
            old_runtime_ids = layout_owner->interface_ids_are_runtime;
            layout_owner->interface_data = restored;
            layout_owner->interface_ids_are_runtime = true;
        }
        old_children = parent->sub_behaviors;
        old_links = parent->sub_behavior_links;
        save_flags = parent->save_flags;
        has_save_flags = parent->has_save_flags;
        parent->sub_behaviors = children;
        parent->sub_behavior_links = links;
        parent->save_flags = pre->save_flags;
        parent->has_save_flags = pre->has_save_flags;
        masked = true;
    }
    nmf_libnmo_snapshot_t *a = NULL, *b = NULL;
    status = nmf_snapshot_native(base_doc, NULL, NULL, 0, &a);
    if (status == NMO_OK)
        status = nmf_snapshot_native(edited_doc, NULL, order, count, &b);
    if (status == NMO_OK)
        status = nmf_snapshot_compare(a, b, r);
    nmf_libnmo_snapshot_destroy(a);
    nmf_libnmo_snapshot_destroy(b);
restore:
    if (layout_owner) {
        layout_owner->interface_data = old_layout;
        layout_owner->interface_ids_are_runtime = old_runtime_ids;
    }
    for (size_t i = 0; i < local_count; ++i)
        locals[i].state->base = locals[i].saved;
    free(locals);
    if (masked && parent) {
        parent->sub_behaviors = old_children;
        parent->sub_behavior_links = old_links;
        parent->save_flags = save_flags;
        parent->has_save_flags = has_save_flags;
    }
    free(children.data);
    free(links.data);
done:
    nmo_arena_destroy(layout_arena);
    free(order);
    if (status != NMO_OK && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_DELTA: native state differs outside the allowed fields");
    return status;
}
nmo_status_t nmf_plan_expected(nmo_document_t *base, nmo_document_t *doc, nmf_plan_t *p,
                                nmf_libnmo_snapshot_t **out, nmf_report_t *r)
{
    if (p->kind != NMF_KEEP && p->kind != NMF_BRIDGE)
        NMO_RETURN_IF_ERROR(nmf_document_check_data_cycle_delta(base, doc, NULL, NULL, 0, r));
    if (nmf_plan_uses_retained_chunks(p->kind))
        return nmf_libnmo_snapshot_capture(doc, out);
    if (p->kind == NMF_VALUE)
        return nmf_snapshot_native(doc, NULL, NULL, 0, out);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t **objects = calloc(p->order_count, sizeof(*objects));
    if (!objects)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < p->order_count; ++i)
        objects[i] = nmo_object_repository_find_by_id(repo, p->order[i]);
    nmo_save_id_remap_plan_t *map = nmo_save_id_remap_plan_create(repo, objects, p->order_count);
    nmo_status_t status = map ? NMO_OK : NMO_ERR_NOMEM;
    for (size_t i = 0; status == NMO_OK && i < p->created_count; ++i)
        status = nmo_id_remap_lookup_id(nmo_save_id_remap_plan_get_table(map), p->created[i],
                                        &p->region.created_file_ids[i]);
    if (status == NMO_OK)
        status = nmf_document_check_data_cycle_delta(base, doc, nmo_save_id_remap_plan_get_table(map),
                                                    NULL, 0, r);
    if (status == NMO_OK)
        status = nmf_document_check_control_cycle_delta(base, doc, nmo_save_id_remap_plan_get_table(map),
                                                       NULL, 0, r);
    if (status == NMO_OK) {
        p->region.identities_planned = true;
        status = nmf_snapshot_native(doc, nmo_save_id_remap_plan_get_table(map), p->order,
                                      p->order_count, out);
    }
    nmo_save_id_remap_plan_destroy(map);
    free(objects);
    return status;
}
nmo_status_t nmf_plan_preserved_chunks(nmo_document_t *base_doc, nmo_document_t *saved_doc,
                                        const nmf_plan_t *p, nmf_report_t *r)
{
    const nmo_object_repository_t *base = nmo_document_get_repository(base_doc),
                            *saved = nmo_document_get_repository(saved_doc);
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < nmo_object_repository_get_count(base); ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(base, i);
        const nmf_value_edit_t key = {.file_id = o->file_id};
        if ((p->kind == NMF_VALUE && bsearch(&key, p->values, p->value_count, sizeof(key), nmf_value_edit_compare)) ||
            (p->kind == NMF_OBJECT_FIELD && nmf_scene_overlay_changed(p, o->file_id)) ||
            (p->kind == NMF_BRIDGE &&
             (o->file_id == p->root_file_id || o->file_id == p->link_file_id ||
              o->file_id == p->layout_file_id)))
            continue;
        nmo_object_t *other = file(saved, o->file_id);
        if (!other || other->fidelity_load_index != o->fidelity_load_index ||
            !nmf_chunks_equal(o->chunk, other->chunk, 0)) {
            status = nmf_error(
                r, NMO_ERR_INVALID_STATE,
                "E_FLOW_ORACLE: unchanged raw chunk/file index differs (file_id=%u)", o->file_id);
            break;
        }
    }
    return status;
}
