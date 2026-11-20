/* One Tier-1 transaction builds the complete merged catalog from its immutable
 * preimage. Identity allocation is independent of current active membership. */
#include "nemoflow_structure.h"
#include "file_stage.h"
#include "../../src/regions/ledger.h"
#include "document/nmo_document_load.h"
#include "runtime/nmo_workspace.h"
#include "session/nmo_serializer.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static nmo_object_t *file(nmo_object_repository_t *r, uint32_t id)
{
    return nmo_object_repository_find_by_file_id(r, id);
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmo_flow_report_t *r, const char *s)
{
    return flow_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_REGION: %s", s);
}
void flow_catalog_dispose(flow_catalog_t *c)
{
    for (size_t i = 0; i < c->count; ++i) {
        free(c->items[i].source);
        free(c->items[i].seed_source);
        flow_structure_destroy(c->items[i].structure);
        flow_plan_dispose(&c->items[i].plan);
    }
    memset(c, 0, sizeof(*c));
}
static nmo_status_t legacy_ids(nmo_object_repository_t *repo, const flow_plan_t *p,
                               uint32_t out[10])
{
    size_t count = nmo_object_repository_get_count(repo);
    uint32_t max = 0;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->id > max)
            max = o->id;
    }
    if (max > UINT32_MAX - 11)
        return NMO_ERR_NOT_SUPPORTED;
    nmo_object_t dummy[10] = {0};
    for (size_t i = 0; i < 10; ++i)
        dummy[i].id = max + 1 + (uint32_t)i;
    nmo_object_t **objects = calloc(count + 9, sizeof(*objects));
    if (!objects)
        return NMO_ERR_NOMEM;
    size_t k = 0;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        objects[k++] = o->file_id == p->link_file_id ? &dummy[8] : o;
    }
    for (size_t i = 0; i < 10; ++i)
        if (i != 8)
            objects[k++] = &dummy[i];
    nmo_save_id_remap_plan_t *map = nmo_save_id_remap_plan_create(repo, objects, count + 9);
    nmo_status_t status = map ? NMO_OK : NMO_ERR_NOMEM;
    for (size_t i = 0; i < 10 && status == NMO_OK; ++i)
        status =
            nmo_id_remap_lookup_id(nmo_save_id_remap_plan_get_table(map), dummy[i].id, &out[i]);
    nmo_save_id_remap_plan_destroy(map);
    free(objects);
    return status;
}
nmo_status_t flow_catalog_prepare(nmo_workspace_t *w, const char *sha, flow_catalog_t *c,
                                  nmo_flow_report_t *r)
{
    if (c->protocol >= 3)
        return flow_structure_prepare(w, sha, c, r);
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    uint32_t highest = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        uint32_t id = nmo_object_repository_get_by_index(repo, i)->file_id;
        if (id > highest)
            highest = id;
    }
    for (size_t i = 0; i < c->count; ++i) {
        flow_region_item_t *item = &c->items[i];
        flow_plan_dispose(&item->plan);
        yyjson_mut_doc *ast = flow_source_parse(item->source, strlen(item->source), r);
        if (!ast)
            return NMO_ERR_INVALID_ARGUMENT;
        char *canonical = NULL;
        size_t canonical_size = 0;
        nmo_status_t status = flow_source_print(ast, &canonical, &canonical_size);
        if (status == NMO_OK && strcmp(canonical, item->source))
            status = fail(r, "region declaration is not canonical");
        free(canonical);
        nmo_flow_report_t one = {0};
        if (status == NMO_OK)
            status = flow_plan_structure(w, sha, ast, &item->plan, &one);
        yyjson_mut_val *root = yyjson_mut_arr_get(yyjson_mut_doc_get_root(ast), 0);
        const char *overlay = yyjson_mut_get_str(yyjson_mut_obj_get(root, "name"));
        if (status == NMO_OK && item->plan.kind == FLOW_BRIDGE && overlay) {
            char actual[65];
            if (!flow_region_key(item->plan.root_file_id, overlay, item->plan.graph_name, actual))
                status = NMO_ERR_NOMEM;
            else if (item->key[0] && strcmp(item->key, actual))
                status = fail(r, "region key disagrees with its declaration");
            else
                memcpy(item->key, actual, sizeof(item->key));
        } else if (status == NMO_OK)
            status = fail(r, "catalog declarations must be bridge units");
        yyjson_mut_doc_free(ast);
        if (status != NMO_OK) {
            if (one.detail[0])
                flow_error(r, status, "%s", one.detail);
            return status;
        }
        uint32_t allocated[10] = {0};
        if (item->legacy) {
            if (i)
                return fail(r, "legacy allocation can only seed the first ledger entry");
            NMO_RETURN_IF_ERROR(legacy_ids(repo, &item->plan, allocated));
            for (size_t j = 0; j < 10; ++j)
                if (allocated[j] > highest)
                    highest = allocated[j];
        } else if (!flow_region_bridge_ids(&highest, item->plan.link_file_id, allocated))
            return fail(r, "persistent role identity space exhausted");
        if (item->ids[0] && memcmp(item->ids, allocated, sizeof(allocated)))
            return fail(r, "role identities disagree with the append-only birth ledger");
        memcpy(item->ids, allocated, sizeof(allocated));
        memcpy(item->plan.region.created_file_ids, item->ids, sizeof(item->ids));
        item->plan.region.identities_planned = true;
        for (size_t j = 0; j < i; ++j) {
            flow_region_item_t *other = &c->items[j];
            if (!strcmp(other->key, item->key))
                return fail(r, "duplicate region key");
            if (item->active && other->active) {
                if (item->plan.root_file_id == other->plan.root_file_id &&
                    (eq(item->plan.graph_name, other->plan.graph_name) ||
                     item->plan.link_file_id == other->plan.link_file_id))
                    return fail(r, "overlapping active regions or duplicate graph name");
                for (size_t a = 0; a < 10; ++a)
                    for (size_t b = 0; b < 10; ++b)
                        if (item->ids[a] == other->ids[b])
                            return fail(r, "overlapping active role identities");
            }
        }
    }
    return NMO_OK;
}
static bool active_consumes(const flow_catalog_t *c, uint32_t id, size_t *index)
{
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].active && c->items[i].plan.link_file_id == id) {
            if (index)
                *index = i;
            return true;
        }
    return false;
}
static bool root_changed(const flow_catalog_t *c, uint32_t id)
{
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].active && c->items[i].plan.root_file_id == id)
            return true;
    return false;
}
static bool exact(const nmo_array_t *a, size_t i, uint32_t id)
{
    if (i >= a->count)
        return false;
    const nmo_behavior_ref_t *v = (const nmo_behavior_ref_t *)a->data + i;
    return v->ref.state == NMO_REF_RESOLVED && v->ref.id == id && !v->chunk;
}
static nmo_status_t map_lane(nmo_object_repository_t *base, nmo_object_repository_t *edited,
                             const nmo_array_t *a, nmo_arena_t *arena, nmo_array_t *out)
{
    *out = *a;
    out->data = nmo_arena_alloc(arena, (a->count ? a->count : 1) * sizeof(nmo_behavior_ref_t),
                                _Alignof(nmo_behavior_ref_t));
    if (!out->data)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < a->count; ++i) {
        nmo_behavior_ref_t *v = (nmo_behavior_ref_t *)out->data + i;
        *v = ((nmo_behavior_ref_t *)a->data)[i];
        if (v->ref.state == NMO_REF_RESOLVED) {
            nmo_object_t *o = file(edited, flow_file_id(base, v->ref.id));
            if (!o)
                return NMO_ERR_INVALID_STATE;
            v->ref = nmo_ref_from_id(o->id);
        }
    }
    return NMO_OK;
}
static nmo_status_t audit_origin(nmo_document_t *origin, nmo_document_t *edited,
                                 const flow_catalog_t *c, nmo_flow_report_t *r)
{
    nmo_object_repository_t *br = nmo_document_get_repository(origin),
                            *er = nmo_document_get_repository(edited);
    size_t n = nmo_object_repository_get_count(br), active = 0, added = 0;
    const flow_plan_t *plans[FLOW_REGION_LIMIT];
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].active) {
            plans[active++] = &c->items[i].plan;
            added += flow_structure_count(&c->items[i]);
            if (!(c->items[i].structure ? flow_structure_valid(er, &c->items[i].plan)
                                        : flow_new_bridge_valid(er, &c->items[i].plan)))
                return fail(r, "new bridge differs from its role manifest");
        }
    if (nmo_object_repository_get_count(er) != n + added)
        return fail(r, "unexpected batch object membership");
    flow_plan_t raw = {0};
    NMO_RETURN_IF_ERROR(flow_plan_preserved_chunks(origin, edited, &raw, r));
    nmo_arena_t *arena = nmo_arena_create(NULL, 32768);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_object_id_t *order = calloc(n, sizeof(*order));
    nmo_behavior_state_t *parents[FLOW_REGION_LIMIT] = {0}, saved[FLOW_REGION_LIMIT];
    size_t parent_count = 0;
    nmo_status_t status = order ? NMO_OK : NMO_ERR_NOMEM;
    for (size_t i = 0; i < n && status == NMO_OK; ++i) {
        nmo_object_t *old = nmo_object_repository_get_by_index(br, i), *o = file(er, old->file_id);
        if (!o) {
            status = fail(r, "missing original object");
            break;
        }
        order[i] = o->id;
        if (!root_changed(c, old->file_id))
            continue;
        nmo_behavior_state_t *a = old->state, *b = o->state;
        nmo_array_t children = {0}, links = {0};
        status = map_lane(br, er, &a->sub_behaviors, arena, &children);
        if (status == NMO_OK)
            status = map_lane(br, er, &a->sub_behavior_links, arena, &links);
        if (status != NMO_OK)
            break;
        size_t owned = 0;
        for (size_t j = 0; j < active; ++j)
            if (plans[j]->root_file_id == old->file_id)
                owned++;
        if (b->sub_behaviors.count != children.count + owned ||
            b->sub_behavior_links.count != links.count + owned || !b->has_save_flags ||
            b->save_flags !=
                (a->save_flags | CK_STATESAVE_BEHAVIORSUBBEHAV | CK_STATESAVE_BEHAVIORSUBLINKS)) {
            status = fail(r, "unexpected parent array/save flags");
            break;
        }
        for (size_t j = 0; j < children.count; ++j)
            if (!exact(&b->sub_behaviors, j, nmo_behavior_ref_array_get_id(&children, j)))
                status = fail(r, "outside child order changed");
        size_t child = children.count, link = 0;
        for (size_t j = 0; j < links.count; ++j) {
            uint32_t id = nmo_behavior_ref_array_get_id(&links, j);
            if (active_consumes(c, flow_file_id(er, id), NULL))
                continue;
            if (!exact(&b->sub_behavior_links, link++, id))
                status = fail(r, "outside link order changed");
        }
        for (size_t j = 0; j < active; ++j)
            if (plans[j]->root_file_id == old->file_id) {
                if (!exact(&b->sub_behaviors, child++, plans[j]->created[0]) ||
                    !exact(&b->sub_behavior_links, link++, plans[j]->created[8]) ||
                    !exact(&b->sub_behavior_links, link++, plans[j]->created[9]))
                    status = fail(r, "new parent roles out of order");
            }
        if (status != NMO_OK)
            break;
        nmo_interface_data_t *layout = NULL;
        status =
            flow_layout_audit_many(origin, edited, plans, active, old->file_id, arena, &layout, r);
        if (status != NMO_OK)
            break;
        parents[parent_count] = b;
        saved[parent_count++] = *b;
        b->sub_behaviors = children;
        b->sub_behavior_links = links;
        b->save_flags = a->save_flags;
        b->has_save_flags = a->has_save_flags;
        if (layout) {
            b->interface_data = layout;
            b->interface_chunk = NULL;
            b->interface_ids_are_runtime = true;
        }
    }
    nmo_flow_snapshot_t *before = NULL, *after = NULL;
    if (status == NMO_OK)
        status = flow_snapshot_projection(origin, NULL, NULL, 0, &before);
    if (status == NMO_OK)
        status = flow_snapshot_projection(edited, NULL, order, n, &after);
    if (status == NMO_OK)
        status = nmo_flow_snapshot_compare(before, after, r);
    for (size_t i = 0; i < parent_count; ++i)
        *parents[i] = saved[i];
    nmo_flow_snapshot_destroy(before);
    nmo_flow_snapshot_destroy(after);
    nmo_arena_destroy(arena);
    free(order);
    return status;
}
typedef struct batch_state {
    flow_catalog_t *catalog;
    nmo_document_t *origin, *before;
    nmo_workspace_t *before_workspace;
    const char *sha;
    nmo_save_options_t save;
    nmo_arena_t *arena;
    nmo_object_id_t *order, *changed;
    size_t order_count, changed_count;
    nmo_flow_snapshot_t *expected;
    nmo_flow_report_t *report;
    bool strict, compare_exterior;
} batch_state_t;
static int id_order(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static void batch_clear(batch_state_t *s)
{
    free(s->order);
    free(s->changed);
    s->order = s->changed = NULL;
    s->order_count = s->changed_count = 0;
    nmo_arena_destroy(s->arena);
    s->arena = NULL;
    nmo_flow_snapshot_destroy(s->expected);
    s->expected = NULL;
}
static nmo_status_t batch_action(nmo_behavior_execution_t *e, void *data)
{
    batch_state_t *s = data;
    batch_clear(s);
    nmo_workspace_t *w = nmo_behavior_execution_workspace(e);
    nmo_document_t *doc = nmo_workspace_get_document(w);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    NMO_RETURN_IF_ERROR(flow_catalog_prepare(w, s->sha, s->catalog, s->report));
    size_t original = nmo_object_repository_get_count(repo), active = 0;
    for (size_t i = 0; i < s->catalog->count; ++i)
        if (s->catalog->items[i].active) {
            NMO_RETURN_IF_ERROR(s->catalog->items[i].structure
                                    ? flow_structure_apply(e, &s->catalog->items[i].plan, s->report)
                                    : flow_plan_apply(e, &s->catalog->items[i].plan, NULL));
            active++;
        }
    NMO_RETURN_IF_ERROR(audit_origin(s->origin, doc, s->catalog, s->report));
    s->arena = nmo_arena_create(NULL, 32768);
    if (!s->arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *fixed = nmo_id_remap_create(s->arena);
    if (!fixed)
        return NMO_ERR_NOMEM;
    size_t total = 0;
    for (size_t i = 0; i < s->catalog->count; ++i)
        if (s->catalog->items[i].active)
            total += flow_structure_count(&s->catalog->items[i]);
    s->order_count = original + total - active;
    s->order = calloc(s->order_count, sizeof(*s->order));
    s->changed = calloc(total + active + 1, sizeof(*s->changed));
    nmo_object_t **objects = calloc(s->order_count, sizeof(*objects));
    if (!s->order || !s->changed || !objects) {
        free(objects);
        return NMO_ERR_NOMEM;
    }
    size_t k = 0;
    for (size_t i = 0; i < original; ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        size_t region = 0;
        s->order[k++] = active_consumes(s->catalog, o->file_id, &region)
                            ? s->catalog->items[region].plan.created[8]
                            : o->id;
    }
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < s->catalog->count && status == NMO_OK; ++i)
        if (s->catalog->items[i].active) {
            flow_region_item_t *item = &s->catalog->items[i];
            flow_plan_t *p = &item->plan;
            s->changed[s->changed_count++] = file(repo, p->root_file_id)->id;
            if (item->structure) {
                flow_structure_t *net = item->structure;
                for (size_t j = 0; j < net->count && status == NMO_OK; ++j)
                    if (net->roles[j].present) {
                        flow_role_t *role = &net->roles[j];
                        if ((int)j != net->incoming)
                            s->order[k++] = role->id;
                        s->changed[s->changed_count++] = role->id;
                        status = nmo_id_remap_add(fixed, role->id, role->file_id);
                    }
                continue;
            }
            for (size_t j = 0; j < 10; ++j) {
                if (j != 8)
                    s->order[k++] = p->created[j];
                s->changed[s->changed_count++] = p->created[j];
                status = nmo_id_remap_add(fixed, p->created[j], item->ids[j]);
                if (status != NMO_OK)
                    break;
            }
        }
    for (size_t i = 0; i < s->order_count; ++i)
        objects[i] = nmo_object_repository_find_by_id(repo, s->order[i]);
    nmo_save_id_remap_plan_t *map =
        status == NMO_OK ? nmo_save_id_remap_plan_create_fixed(repo, objects, s->order_count, fixed)
                         : NULL;
    free(objects);
    if (!map)
        return status == NMO_OK ? NMO_ERR_INVALID_STATE : status;
    nmo_id_remap_t *table = nmo_save_id_remap_plan_get_table(map);
    if (s->compare_exterior)
        status = flow_catalog_outside(s->before, doc, table, s->order, s->order_count, s->catalog,
                                      s->report);
    unsigned actions[FLOW_REGION_LIMIT];
    if (!s->compare_exterior)
        for (size_t i = 0; i < s->catalog->count; ++i) {
            actions[i] = s->catalog->items[i].action;
            s->catalog->items[i].action = s->catalog->items[i].active ? 1 : 0;
        }
    bool identical = false;
    if (status == NMO_OK && s->compare_exterior) {
        nmo_flow_snapshot_t *left = NULL, *right = NULL;
        nmo_flow_report_t comparison = {0};
        status = flow_snapshot_native(s->before, NULL, NULL, 0, &left);
        if (status == NMO_OK)
            status = flow_snapshot_native(doc, table, s->order, s->order_count, &right);
        if (status == NMO_OK)
            identical = nmo_flow_snapshot_compare(left, right, &comparison) == NMO_OK;
        if (status == NMO_OK && s->catalog->protocol >= 3)
            status = flow_snapshot_delta(left, right, s->report);
        nmo_flow_snapshot_destroy(left);
        nmo_flow_snapshot_destroy(right);
    }
    if (status == NMO_OK && identical) {
        s->report->schedule = (nmo_flow_schedule_report_t){.status = NMO_FLOW_SCHEDULE_PRESERVED,
                                                           .reason = NMO_FLOW_SCHEDULE_NO_EDIT,
                                                           .exhaustive = true};
        s->report->schedule_preserved = true;
        s->report->schedule_warnings = 0;
        s->report->schedule_budget_unknown = false;
    } else if (status == NMO_OK)
        status = flow_schedule_documents(s->before_workspace, w, table, s->catalog, s->report);
    if (!s->compare_exterior)
        for (size_t i = 0; i < s->catalog->count; ++i)
            s->catalog->items[i].action = actions[i];
    if (status == NMO_OK && s->strict && !s->report->schedule_preserved)
        status = flow_error(s->report, NMO_ERR_VALIDATION_FAILED,
                            "E_SCHEDULE_INTERFERENCE: merged region schedule is %s (%s)",
                            nmo_flow_schedule_status_name(s->report->schedule.status),
                            nmo_flow_schedule_reason_name(s->report->schedule.reason));
    if (status == NMO_OK) {
        status = flow_snapshot_native(doc, table, s->order, s->order_count, &s->expected);
        if (status != NMO_OK)
            flow_error(s->report, status, "E_FLOW_NATIVE: cannot capture afterimage");
    }
    nmo_save_id_remap_plan_destroy(map);
    if (status != NMO_OK)
        return status;
    qsort(s->changed, s->changed_count, sizeof(*s->changed), id_order);
    size_t unique = 0;
    for (size_t i = 0; i < s->changed_count; ++i)
        if (!unique || s->changed[i] != s->changed[unique - 1])
            s->changed[unique++] = s->changed[i];
    s->changed_count = unique;
    if (!active) {
        s->save.flags = NMO_SAVE_CHANGED_OBJECTS_ONLY;
        s->save.include_ids = NULL;
        s->save.include_count = 0;
        s->save.new_object_file_ids = NULL;
    } else {
        s->save.flags = NMO_SAVE_EDIT_DELTA;
        s->save.include_ids = s->order;
        s->save.include_count = s->order_count;
        s->save.new_object_file_ids = fixed;
    }
    s->save.changed_object_ids = s->changed;
    s->save.changed_object_count = s->changed_count;
    return NMO_OK;
}
nmo_status_t flow_catalog_produce(nmo_context_t *ctx, const char *origin, const char *before,
                                  flow_catalog_t *catalog, const char *output, bool dry,
                                  bool strict, nmo_flow_report_t *r,
                                  nmo_flow_snapshot_t **out_expected)
{
    NMO_RETURN_IF_ERROR(flow_require_isolated_context(ctx, r));
    char sha[65];
    NMO_RETURN_IF_ERROR(nmo_flow_file_sha256(origin, sha));
    batch_state_t state = {.catalog = catalog,
                           .sha = sha,
                           .report = r,
                           .strict = strict,
                           .compare_exterior = before != NULL,
                           .save = nmo_save_options_default()};
    nmo_status_t status = nmo_document_load_file(ctx, origin, NULL, &state.origin);
    if (status == NMO_OK)
        status = nmo_document_load_file(ctx, before ? before : origin, NULL, &state.before);
    if (status == NMO_OK)
        status = nmo_workspace_create(ctx, state.before, &state.before_workspace);
    nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
    opts.dry_run = dry;
    opts.save_options = &state.save;
    flow_file_stage_t stage = {
        .context = ctx, .base = origin, .path = output, .options = opts,
        .action = batch_action, .user = &state, .report = r, .expected = &state.expected,
    };
    if (status == NMO_OK)
        status = flow_file_stage_verify(&stage);
    if (status == NMO_OK && !dry) {
        nmo_object_repository_t *a = nmo_document_get_repository(state.origin),
                                *b = nmo_document_get_repository(stage.observed_document);
        for (size_t i = 0; i < nmo_object_repository_get_count(a); ++i) {
            nmo_object_t *o = nmo_object_repository_get_by_index(a, i);
            if (active_consumes(catalog, o->file_id, NULL) || root_changed(catalog, o->file_id))
                continue;
            nmo_object_t *p = file(b, o->file_id);
            if (!p || p->fidelity_load_index != o->fidelity_load_index ||
                !flow_chunks_equal(o->chunk, p->chunk, 0)) {
                status = fail(r, "original exterior raw chunk/file index changed");
                break;
            }
        }
    }
    if (status == NMO_OK && out_expected) {
        *out_expected = state.expected;
        state.expected = NULL;
    }
    flow_file_stage_dispose(&stage);
    batch_clear(&state);
    nmo_workspace_destroy(state.before_workspace);
    nmo_document_destroy(state.before);
    nmo_document_destroy(state.origin);
    return status;
}
