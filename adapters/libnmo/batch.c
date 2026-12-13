/* One Tier-1 transaction builds the complete merged catalog from its immutable
 * preimage. Identity allocation is independent of current active membership. */
#include "structure.h"
#include "file_stage.h"
#include "../../src/regions/ledger.h"
#include "../../src/verification/managed.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_save_options.h"
#include "object/nmo_class_ids.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static nmo_object_t *file(const nmo_object_repository_t *r, uint32_t id)
{
    return nmo_object_repository_find_by_file_id(r, id);
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmf_report_t *r, const char *s)
{
    return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_REGION: %s", s);
}
void nmf_ledger_dispose(nmf_ledger_t *c)
{
    for (size_t i = 0; i < c->count; ++i) {
        free(c->items[i].source);
        free(c->items[i].seed_source);
        nmf_structure_destroy(c->items[i].structure);
        nmf_plan_dispose(&c->items[i].plan);
    }
    memset(c, 0, sizeof(*c));
}
static nmo_status_t legacy_ids(const nmo_object_repository_t *repo, const nmf_plan_t *p,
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
nmo_status_t nmf_ledger_prepare(nmo_document_t *w, const char *sha, nmf_ledger_t *c,
                                  nmf_report_t *r)
{
    if (c->protocol >= 3)
        return nmf_structure_prepare(w, sha, c, r);
    const nmo_object_repository_t *repo = nmo_document_get_repository(w);
    uint32_t highest = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        uint32_t id = nmo_object_repository_get_by_index(repo, i)->file_id;
        if (id > highest)
            highest = id;
    }
    for (size_t i = 0; i < c->count; ++i) {
        nmf_region_item_t *item = &c->items[i];
        nmf_plan_dispose(&item->plan);
        nmf_ast_t *ast = NULL;
        NMO_RETURN_IF_ERROR(nmf_region_parse(item->source, &ast, r));
        char *canonical = NULL;
        size_t canonical_size = 0;
        nmo_status_t status = nmf_source_print(ast, &canonical, &canonical_size);
        if (status == NMO_OK && strcmp(canonical, item->source))
            status = fail(r, "region declaration is not canonical");
        free(canonical);
        nmf_report_t one = {0};
        if (status == NMO_OK)
            status = nmf_plan_structure(w, sha, ast, &item->plan, &one, false);
        const char *overlay = ast->root_count ? ast->roots[0]->name.text.data : NULL;
        if (status == NMO_OK && item->plan.kind == NMF_BRIDGE && overlay) {
            char actual[65];
            if (!nmf_region_key(nmf_plan_script_file_id(&item->plan), overlay, item->plan.graph_name, actual))
                status = NMO_ERR_NOMEM;
            else if (item->key[0] && strcmp(item->key, actual))
                status = fail(r, "region key disagrees with its declaration");
            else
                memcpy(item->key, actual, sizeof(item->key));
        } else if (status == NMO_OK)
            status = fail(r, "catalog declarations must be bridge units");
        nmf_ast_destroy(ast);
        if (status != NMO_OK)
            nmf_report_forward(r, &one);
        nmf_report_release(&one);
        if (status != NMO_OK)
            return status;
        uint32_t allocated[10] = {0};
        if (item->legacy) {
            if (i)
                return fail(r, "legacy allocation can only seed the first ledger entry");
            NMO_RETURN_IF_ERROR(legacy_ids(repo, &item->plan, allocated));
            for (size_t j = 0; j < 10; ++j)
                if (allocated[j] > highest)
                    highest = allocated[j];
        } else if (!nmf_region_bridge_ids(&highest, item->plan.link_file_id, allocated))
            return fail(r, "persistent role identity space exhausted");
        if (item->ids[0] && memcmp(item->ids, allocated, sizeof(allocated)))
            return fail(r, "role identities disagree with the append-only birth ledger");
        memcpy(item->ids, allocated, sizeof(allocated));
        memcpy(item->plan.region.created_file_ids, item->ids, sizeof(item->ids));
        item->plan.region.identities_planned = true;
        for (size_t j = 0; j < i; ++j) {
            nmf_region_item_t *other = &c->items[j];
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
static bool active_consumes(const nmf_ledger_t *c, uint32_t id, size_t *index)
{
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].active && c->items[i].plan.link_file_id == id) {
            if (index)
                *index = i;
            return true;
        }
    return false;
}
static bool root_changed(const nmf_ledger_t *c, uint32_t id)
{
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].active && (c->items[i].plan.root_file_id == id || c->items[i].plan.layout_file_id == id))
            return true;
    return false;
}
typedef struct batch_state {
    nmf_ledger_t *catalog;
    nmo_document_t *origin, *before;
    const char *sha;
    nmo_save_options_t save;
    nmo_arena_t *arena;
    nmo_object_id_t *order, *changed;
    size_t order_count, changed_count;
    nmf_libnmo_snapshot_t *expected;
    nmf_report_t *report;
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
    nmf_libnmo_snapshot_destroy(s->expected);
    s->expected = NULL;
}
typedef struct batch_candidate {
    batch_state_t *batch;
    nmo_document_t *document;
    size_t original, active;
    nmo_save_id_remap_plan_t *remap;
    nmo_id_remap_t *fixed;
    nmf_libnmo_snapshot_t *snapshots[2];
} batch_candidate_t;

static int audit_origin(void *user)
{
    const batch_candidate_t *candidate = user;
    const batch_state_t *s = candidate->batch;
    return nmf_ledger_audit_origin(s->origin, candidate->document, s->catalog, s->report);
}

static int plan_save(void *user)
{
    batch_candidate_t *candidate = user;
    batch_state_t *s = candidate->batch;
    const nmo_object_repository_t *repo = nmo_document_get_repository(candidate->document);
    s->arena = nmo_arena_create(NULL, 32768);
    if (!s->arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *fixed = candidate->fixed = nmo_id_remap_create(s->arena);
    if (!fixed)
        return NMO_ERR_NOMEM;
    size_t total = 0;
    for (size_t i = 0; i < s->catalog->count; ++i)
        if (s->catalog->items[i].active)
            total += nmf_structure_count(&s->catalog->items[i]);
    s->order_count = candidate->original + total - candidate->active;
    s->order = calloc(s->order_count, sizeof(*s->order));
    s->changed = calloc(total + 2 * candidate->active + 1, sizeof(*s->changed));
    nmo_object_t **objects = calloc(s->order_count, sizeof(*objects));
    if (!s->order || !s->changed || !objects) {
        free(objects);
        return NMO_ERR_NOMEM;
    }
    size_t k = 0;
    for (size_t i = 0; i < candidate->original; ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        size_t region = 0;
        s->order[k++] = active_consumes(s->catalog, o->file_id, &region)
                            ? s->catalog->items[region].plan.created[8]
                            : o->id;
    }
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < s->catalog->count && status == NMO_OK; ++i)
        if (s->catalog->items[i].active) {
            nmf_region_item_t *item = &s->catalog->items[i];
            nmf_plan_t *p = &item->plan;
            s->changed[s->changed_count++] = file(repo, p->root_file_id)->id;
            if (p->layout_file_id)
                s->changed[s->changed_count++] = file(repo, p->layout_file_id)->id;
            if (item->structure) {
                nmf_structure_t *net = item->structure;
                for (size_t j = 0; j < net->count && status == NMO_OK; ++j)
                    if (net->roles[j].present) {
                        nmf_role_t *role = &net->roles[j];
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
    if (status == NMO_OK)
        candidate->remap = nmo_save_id_remap_plan_create_fixed(repo, objects, s->order_count, fixed);
    free(objects);
    if (status != NMO_OK)
        return status;
    if (!candidate->remap)
        return NMO_ERR_INVALID_STATE;
    const nmf_structure_t *structures[NMF_REGION_LIMIT];
    size_t count = 0;
    for (size_t i = 0; i < s->catalog->count; i++) {
        const nmf_region_item_t *item = &s->catalog->items[i];
        if (item->active && item->structure)
            structures[count++] = item->structure;
    }
    const nmo_id_remap_t *ids = nmo_save_id_remap_plan_get_table(candidate->remap);
    NMO_RETURN_IF_ERROR(nmf_document_check_data_cycle_delta(s->before, candidate->document, ids,
                                                           structures, count, s->report));
    return nmf_document_check_control_cycle_delta(s->before, candidate->document, ids,
                                                  structures, count, s->report);
}

static int audit_exterior(void *user)
{
    const batch_candidate_t *candidate = user;
    const batch_state_t *s = candidate->batch;
    return nmf_ledger_outside(s->before, candidate->document,
                             nmo_save_id_remap_plan_get_table(candidate->remap),
                             s->order, s->order_count, s->catalog, s->report);
}

static int read_candidate(void *user, bool observed, const nmf_snapshot_t **out)
{
    batch_candidate_t *candidate = user;
    const batch_state_t *s = candidate->batch;
    nmf_libnmo_snapshot_t **snapshot = &candidate->snapshots[observed];
    nmo_status_t status = observed
        ? nmf_snapshot_native(candidate->document, nmo_save_id_remap_plan_get_table(candidate->remap),
                              s->order, s->order_count, snapshot)
        : nmf_snapshot_native(s->before, NULL, NULL, 0, snapshot);
    if (status == NMO_OK)
        *out = nmf_snapshot_view(*snapshot);
    return status;
}

static void release_candidates(void *user)
{
    batch_candidate_t *candidate = user;
    nmf_libnmo_snapshot_destroy(candidate->snapshots[0]);
    nmf_libnmo_snapshot_destroy(candidate->snapshots[1]);
}

static int audit_schedule(void *user, bool replay_origin, nmf_schedule_report_t *schedule,
                          bool *available)
{
    const batch_candidate_t *candidate = user;
    const batch_state_t *s = candidate->batch;
    return nmf_schedule_documents(s->before, candidate->document,
                                  nmo_save_id_remap_plan_get_table(candidate->remap),
                                  s->catalog, replay_origin, schedule, available, s->report);
}

static nmo_status_t report_verification(nmf_report_t *report, nmf_status_t status,
                                        const nmf_managed_verification_t *result)
{
    if (result->has_delta) {
        report->changed_objects = result->delta.changed;
        report->created_objects = result->delta.created;
        report->deleted_objects = result->delta.deleted;
    }
    const nmf_schedule_report_t *schedule = &result->schedule;
    if (result->has_schedule) {
        report->schedule = *schedule;
        report->schedule_preserved = result->schedule_preserved;
        report->schedule_warnings = result->schedule_warnings;
        report->schedule_budget_unknown = result->budget_unknown;
    }
    if (status == NMF_HOST_FAILED)
        return (nmo_status_t)result->host_status;
    if (result->rejection == NMF_MANAGED_BUDGET_EXCEEDED)
        return nmf_error(report, NMO_ERR_VALIDATION_FAILED,
                         "E_FLOW_BUDGET: merged region graph exceeds budget %d (allows %llu); graph file_id=%u",
                         schedule->budget, (unsigned long long)schedule->allowed_dequeues,
                         schedule->budget_graph_file_id);
    if (result->rejection == NMF_MANAGED_SCHEDULE_INTERFERENCE)
        return nmf_error(report, NMO_ERR_VALIDATION_FAILED,
                         "E_SCHEDULE_INTERFERENCE: merged region schedule is %s (%s)",
                         nmf_schedule_status_name(schedule->status),
                         nmf_schedule_reason_name(schedule->reason));
    return nmf_core_status(NULL, status, NULL);
}

static nmo_status_t batch_action(nmo_behavior_execution_t *e, void *data)
{
    batch_state_t *s = data;
    batch_clear(s);
    nmo_document_t *doc = nmo_behavior_execution_document(e);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    NMO_RETURN_IF_ERROR(nmf_ledger_prepare(doc, s->sha, s->catalog, s->report));
    batch_candidate_t candidate = {.batch = s, .document = doc,
                                   .original = nmo_object_repository_get_count(repo)};
    for (size_t i = 0; i < s->catalog->count; ++i)
        if (s->catalog->items[i].active) {
            NMO_RETURN_IF_ERROR(s->catalog->items[i].structure
                                    ? nmf_structure_apply(e, &s->catalog->items[i].plan, s->report)
                                    : nmf_plan_apply(e, &s->catalog->items[i].plan, NULL));
            candidate.active++;
        }
    const nmf_managed_verify_port_t port = {
        .user = &candidate, .audit_origin = audit_origin, .plan_save = plan_save,
        .audit_exterior = audit_exterior, .read_snapshot = read_candidate,
        .release_snapshots = release_candidates, .schedule = audit_schedule,
    };
    const nmf_managed_verify_options_t options = {
        .compare_exterior = s->compare_exterior, .count_delta = s->catalog->protocol >= 3,
        .strict = s->strict,
    };
    nmf_managed_verification_t result;
    const nmf_status_t verified = nmf_verify_managed(&port, options, &result);
    nmo_status_t status = report_verification(s->report, verified, &result);
    if (status == NMO_OK) {
        status = nmf_snapshot_native(doc, nmo_save_id_remap_plan_get_table(candidate.remap),
                                     s->order, s->order_count, &s->expected);
        if (status != NMO_OK)
            nmf_error(s->report, status, "E_FLOW_NATIVE: cannot capture afterimage");
    }
    nmo_save_id_remap_plan_destroy(candidate.remap);
    if (status != NMO_OK)
        return status;
    qsort(s->changed, s->changed_count, sizeof(*s->changed), id_order);
    size_t unique = 0;
    for (size_t i = 0; i < s->changed_count; ++i)
        if (!unique || s->changed[i] != s->changed[unique - 1])
            s->changed[unique++] = s->changed[i];
    s->changed_count = unique;
    if (!candidate.active) {
        s->save.flags = NMO_SAVE_CHANGED_OBJECTS_ONLY;
        s->save.include_ids = NULL;
        s->save.include_count = 0;
        s->save.new_object_file_ids = NULL;
    } else {
        s->save.flags = NMO_SAVE_EDIT_DELTA;
        s->save.include_ids = s->order;
        s->save.include_count = s->order_count;
        s->save.new_object_file_ids = candidate.fixed;
    }
    s->save.changed_object_ids = s->changed;
    s->save.changed_object_count = s->changed_count;
    return NMO_OK;
}
nmo_status_t nmf_ledger_produce(nmo_context_t *ctx, const char *origin, const char *before,
                                  nmf_ledger_t *catalog, const char *output, bool dry,
                                  bool strict, nmf_report_t *r,
                                  nmf_libnmo_snapshot_t **out_expected)
{
    NMO_RETURN_IF_ERROR(nmf_require_isolated_context(ctx, r));
    char sha[65];
    NMO_RETURN_IF_ERROR(nmf_file_sha256(origin, sha));
    batch_state_t state = {.catalog = catalog,
                           .sha = sha,
                           .report = r,
                           .strict = strict,
                           .compare_exterior = before != NULL,
                           .save = nmo_save_options_default()};
    nmo_status_t status = nmo_document_load_file(ctx, origin, NULL, &state.origin);
    if (status == NMO_OK)
        status = nmo_document_load_file(ctx, before ? before : origin, NULL, &state.before);
    nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
    opts.dry_run = dry;
    nmf_file_stage_t stage = {
        .context = ctx, .base = origin, .path = output, .options = opts, .save = &state.save,
        .action = batch_action, .user = &state, .report = r, .expected = &state.expected,
    };
    if (status == NMO_OK)
        status = nmf_file_stage_verify(&stage);
    if (status == NMO_OK && !dry) {
        const nmo_object_repository_t *a = nmo_document_get_repository(state.origin),
                                      *b = nmo_document_get_repository(stage.observed_document);
        for (size_t i = 0; i < nmo_object_repository_get_count(a); ++i) {
            nmo_object_t *o = nmo_object_repository_get_by_index(a, i);
            if (active_consumes(catalog, o->file_id, NULL) || root_changed(catalog, o->file_id))
                continue;
            nmo_object_t *p = file(b, o->file_id);
            if (!p || p->fidelity_load_index != o->fidelity_load_index ||
                !nmf_chunks_equal(o->chunk, p->chunk, 0)) {
                status = fail(r, "original exterior raw chunk/file index changed");
                break;
            }
        }
    }
    if (status == NMO_OK && out_expected) {
        *out_expected = state.expected;
        state.expected = NULL;
    }
    nmf_file_stage_dispose(&stage);
    batch_clear(&state);
    nmo_document_release(state.before);
    nmo_document_release(state.origin);
    return status;
}
