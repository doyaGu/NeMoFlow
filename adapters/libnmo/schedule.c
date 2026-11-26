/* Offline control model. It never constructs an engine or calls a block.
 * The scope/entry contract is public in nmo_flow.h; unsupported semantics
 * produce unknown rather than a weaker preservation certificate. */
#include "structure.h"
#include "../../src/regions/control.h"
#include "../../src/regions/fingerprint.h"
#include "nmf/native.h"
#include "runtime/nmo_workspace.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_data.h"
#include "format/nmo_chunk_api.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/nmo_manager_guids.h"
#include "core/nmo_arena.h"
#include <string.h>

typedef struct control_document {
    const nmo_object_repository_t *repo;
    const nmo_id_remap_t *file_ids;
} control_document_t;

static uint32_t control_identity_for_file(const void *data, uint32_t file_id)
{
    const control_document_t *document = data;
    const nmo_object_t *object = nmo_object_repository_find_by_file_id(document->repo, file_id);
    return object ? object->id : 0;
}

static uint32_t control_file_id(const control_document_t *document, const nmo_object_t *object)
{
    uint32_t remapped = 0;
    return document->file_ids &&
                   nmo_id_remap_lookup_id(document->file_ids, object->id, &remapped) == NMO_OK
               ? remapped : object->file_id;
}

static nmf_control_behavior_record_t control_behavior(const void *data, uint32_t identity)
{
    const control_document_t *document = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(document->repo, identity);
    nmf_control_behavior_record_t record = {.raw_file_id = object ? object->file_id : 0};
    if (!object || object->class_id != NMO_CID_BEHAVIOR || !object->state)
        return record;
    const nmo_behavior_state_t *state = object->state;
    record.lanes = state;
    record.identity = object->id;
    record.file_id = control_file_id(document, object);
    record.priority = state->priority;
    record.function = (state->flags & CKBEHAVIOR_USEFUNCTION) != 0;
    record.prototype = (nmf_guid_t){state->block_guid.d1, state->block_guid.d2};
    record.version = state->block_version;

    const uint32_t root_flags = CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST;
    const uint32_t common = CKBEHAVIOR_PRIORITY | CKBEHAVIOR_COMPATIBLECLASSID | CKBEHAVIOR_LOCKED;
    const uint32_t block = CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION |
                           CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEOUTPUTS;
    record.unsupported_flags = (state->flags & ~(common | (record.function ? block : root_flags))) != 0;
    record.root_only_flags = !record.function && (state->flags & root_flags);
    record.state_or_data = state->runtime_flags || state->operations.count || state->in_parameters.count ||
                           state->out_parameters.count || state->local_parameters.count ||
                           nmo_behavior_target_parameter_id(state);
    record.input_count = state->inputs.count;
    record.output_count = state->outputs.count;
    record.child_count = state->sub_behaviors.count;
    record.edge_count = state->sub_behavior_links.count;
    if (record.input_count == 1)
        record.input = nmo_behavior_ref_array_get_id(&state->inputs, 0);
    if (record.output_count == 1)
        record.output = nmo_behavior_ref_array_get_id(&state->outputs, 0);
    return record;
}

static nmf_control_port_record_t control_port(const void *data, uint32_t identity)
{
    const control_document_t *document = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(document->repo, identity);
    if (!object || object->class_id != NMO_CID_BEHAVIORIO || !object->state)
        return (nmf_control_port_record_t){0};
    const nmo_behaviorio_state_t *state = object->state;
    return (nmf_control_port_record_t){
        .file_id = control_file_id(document, object),
        .active = (state->old_flags & NMO_BEHAVIORIO_OLD_ACTIVE) != 0,
    };
}

static uint32_t control_child_at(const void *lanes, size_t index)
{
    const nmo_behavior_state_t *state = lanes;
    return nmo_behavior_ref_array_get_id(&state->sub_behaviors, index);
}

static nmf_control_edge_record_t control_edge_at(const void *data, const void *lanes, size_t index)
{
    const control_document_t *document = data;
    const nmo_behavior_state_t *state = lanes;
    const nmo_object_t *object = nmo_object_repository_find_by_id(
        document->repo, nmo_behavior_ref_array_get_id(&state->sub_behavior_links, index));
    if (!object || object->class_id != NMO_CID_BEHAVIORLINK || !object->state)
        return (nmf_control_edge_record_t){0};
    const nmo_behaviorlink_state_t *link = object->state;
    return (nmf_control_edge_record_t){
        .valid = true, .file_id = object->file_id,
        .source = nmo_behaviorlink_in_io_id(link), .target = nmo_behaviorlink_out_io_id(link),
        .current_delay = link->activation_delay, .initial_delay = link->initial_activation_delay,
    };
}

static nmf_status_t read_control_model(nmo_workspace_t *workspace, const nmf_plan_t *plan,
                                       bool virtual_bridge, const nmo_id_remap_t *file_ids,
                                       nmf_control_model_t *model)
{
    const control_document_t document = {
        nmo_document_get_repository(nmo_workspace_get_document(workspace)), file_ids,
    };
    const nmf_control_input_t input = {
        .data = &document, .identity_for_file = control_identity_for_file,
        .behavior = control_behavior, .port = control_port,
        .child_at = control_child_at, .edge_at = control_edge_at,
    };
    return nmf_region_control_build(&input, plan, virtual_bridge, model);
}

static bool control_file_hidden(const void *data, uint32_t file_id)
{
    uint32_t ignored = 0;
    return nmo_id_remap_lookup_id(data, file_id, &ignored) == NMO_OK;
}

static nmf_status_t run_control_model(const nmf_control_model_t *model, const nmo_id_remap_t *hidden,
                                      const uint8_t *pending, size_t count, uint64_t allowance,
                                      bool force_source, nmf_schedule_trace_t *out)
{
    const nmf_control_snapshot_t snapshot = {
        .nodes = model->nodes, .edges = model->edges, .first_outgoing = model->first_outgoing,
        .node_count = model->node_count, .root_children = model->root_children, .source = model->source,
        .hidden = hidden, .is_hidden = hidden ? control_file_hidden : NULL,
    };
    return nmf_region_control_run(&snapshot, pending, count, allowance, force_source, out);
}

typedef struct budget_document {
    const nmo_file_state_t *file;
    nmo_arena_t *arena;
} budget_document_t;

static nmf_schedule_budget_record_t budget_record_at(const void *data, size_t index)
{
    const budget_document_t *document = data;
    const nmo_manager_data_t *entry = &document->file->manager_data[index];
    const nmo_guid_t behavior_manager = NMO_MANAGER_GUID_BEHAVIOR;
    if (!nmo_guid_equals(entry->guid, behavior_manager))
        return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_UNRELATED};
    if (!entry->chunk)
        return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_EMPTY};

    nmo_chunk_t *chunk = nmo_chunk_clone(entry->chunk, document->arena);
    int32_t value;
    if (!chunk || nmo_chunk_start_read(chunk) != NMO_OK ||
        nmo_chunk_seek_identifier(chunk, behavior_manager.d1) != NMO_OK ||
        nmo_chunk_read_int(chunk, &value) != NMO_OK)
        return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_UNREADABLE};
    return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_VALUE, .value = value};
}

static void read_budget(nmo_document_t *doc, nmf_schedule_report_t *report)
{
    const budget_document_t document = {nmo_document_get_file_state(doc), nmo_arena_create(NULL, 4096)};
    const nmf_schedule_budget_snapshot_t snapshot = {
        .data = &document, .count = document.file ? document.file->manager_data_count : 0,
        .at = budget_record_at,
    };
    nmf_region_schedule_read_budget(document.arena ? &snapshot : NULL, report);
    nmo_arena_destroy(document.arena);
}
nmo_status_t nmf_schedule_case(nmo_workspace_t *w, const nmf_plan_t *p, bool after,
                                const uint8_t *pending, size_t count, nmf_schedule_trace_t *out)
{
    memset(out, 0, sizeof(*out));
    nmf_control_model_t model = {0};
    nmf_status_t status = read_control_model(w, p, after, NULL, &model);
    nmf_schedule_report_t s = {0};
    read_budget(nmo_workspace_get_document(w), &s);
    if (status == NMF_OK && s.budget_known)
        status = run_control_model(&model, NULL, pending, count, s.allowed_dequeues, true, out);
    else if (status == NMF_OK)
        status = NMF_UNSUPPORTED;
    nmf_region_control_dispose(&model);
    return nmf_core_status(NULL, status, NULL);
}

typedef struct bridge_fingerprint_document {
    const nmo_object_repository_t *repo;
    const nmo_behavior_state_t *root;
} bridge_fingerprint_document_t;

static nmf_fingerprint_child_t fingerprint_child(const void *data, size_t index)
{
    const bridge_fingerprint_document_t *doc = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(
        doc->repo, nmo_behavior_ref_array_get_id(&doc->root->sub_behaviors, index));
    nmf_fingerprint_child_t record = {0};
    if (object) {
        record.file_id = object->file_id;
        record.class_id = object->class_id;
        if (object->class_id == NMO_CID_BEHAVIOR && object->state) {
            const nmo_behavior_state_t *state = object->state;
            record.has_behavior = true;
            record.flags = state->flags;
            record.runtime_flags = state->runtime_flags;
            record.priority = state->priority;
            record.prototype = (nmf_guid_t){state->block_guid.d1, state->block_guid.d2};
            record.version = state->block_version;
        }
    }
    return record;
}

static nmf_fingerprint_edge_t fingerprint_edge(const void *data, size_t index)
{
    const bridge_fingerprint_document_t *doc = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(
        doc->repo, nmo_behavior_ref_array_get_id(&doc->root->sub_behavior_links, index));
    nmf_fingerprint_edge_t record = {0};
    if (object) {
        record.file_id = object->file_id;
        record.class_id = object->class_id;
        if (object->class_id == NMO_CID_BEHAVIORLINK && object->state) {
            const nmo_behaviorlink_state_t *state = object->state;
            record.has_link = true;
            record.source_file_id = nmf_file_id(doc->repo, nmo_behaviorlink_in_io_id(state));
            record.target_file_id = nmf_file_id(doc->repo, nmo_behaviorlink_out_io_id(state));
            record.current_delay = state->activation_delay;
            record.initial_delay = state->initial_activation_delay;
        }
    }
    return record;
}

static nmo_status_t fingerprint_bridge(const nmo_object_repository_t *repo, nmf_plan_t *plan)
{
    const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, plan->root_file_id);
    const nmo_behavior_state_t *root = object->state;
    const bridge_fingerprint_document_t doc = {repo, root};
    const nmf_bridge_fingerprint_snapshot_t snapshot = {
        .data = &doc, .flags = root->flags, .save_flags = root->save_flags, .priority = root->priority,
        .child_count = root->sub_behaviors.count, .edge_count = root->sub_behavior_links.count,
        .child_at = fingerprint_child, .edge_at = fingerprint_edge,
    };
    return nmf_core_status(NULL, nmf_region_bridge_fingerprint(&snapshot, plan), NULL);
}
nmo_status_t nmf_region_fingerprint(nmo_workspace_t *w, nmf_plan_t *p)
{
    if (p->kind == NMF_KEEP) {
        nmf_region_keep_fingerprint(p);
        return NMO_OK;
    }
    if (p->kind == NMF_SCENE_STARTUP)
        return NMO_OK;
    const nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    if (p->kind != NMF_VALUE)
        return fingerprint_bridge(repo, p);

    const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, p->value_file_id);
    const nmo_parameterlocal_state_t *state = object->state;
    nmf_value_fingerprint_snapshot_t snapshot = {
        .file_id = object->file_id,
        .owner_file_id = nmf_file_id(repo, nmo_ref_runtime_id(&state->owner)),
        .type = {state->base.type_guid.d1, state->base.type_guid.d2},
        .mode = state->base.mode,
    };
    memcpy(snapshot.bytes, state->base.buffer_data.data, sizeof(snapshot.bytes));
    return nmf_core_status(NULL, nmf_region_value_fingerprint(&snapshot, p), NULL);
}
typedef struct bridge_schedule {
    nmo_workspace_t *workspace;
    const nmf_plan_t *plan;
    nmf_control_model_t models[2];
} bridge_schedule_t;

static nmf_status_t read_bridge_schedule(void *user, bool edited, nmf_bridge_schedule_model_t *out)
{
    bridge_schedule_t *bridge = user;
    nmf_control_model_t *model = &bridge->models[edited];
    nmf_status_t status = read_control_model(bridge->workspace, bridge->plan, edited, NULL, model);
    *out = (nmf_bridge_schedule_model_t){
        .child_count = model->root_children, .source_ordinal = model->source_ordinal,
        .reason = model->reason, .unknown_file_id = model->unknown_file_id,
    };
    return status;
}

static nmf_status_t visit_bridge_schedule(void *user, bool edited, const uint8_t *pending,
                                          size_t count, uint64_t allowance,
                                          nmf_schedule_trace_t *trace)
{
    bridge_schedule_t *bridge = user;
    return run_control_model(&bridge->models[edited], NULL, pending, count, allowance, true, trace);
}

static void release_bridge_schedule(void *user)
{
    bridge_schedule_t *bridge = user;
    nmf_region_control_dispose(&bridge->models[0]);
    nmf_region_control_dispose(&bridge->models[1]);
}

nmo_status_t nmf_schedule_analyze(nmo_workspace_t *w, nmf_plan_t *p, nmf_report_t *report)
{
    NMO_RETURN_IF_ERROR(nmf_region_fingerprint(w, p));
    nmf_schedule_report_t *s = &p->schedule;
    *s = (nmf_schedule_report_t){0};
    read_budget(nmo_workspace_get_document(w), s);
    bridge_schedule_t bridge = {.workspace = w, .plan = p};
    const nmf_bridge_schedule_reader_t reader = {
        &bridge, read_bridge_schedule, visit_bridge_schedule, release_bridge_schedule,
    };
    nmo_status_t status = nmf_core_status(NULL, nmf_region_schedule_plan(p->kind, &reader, s), NULL);
    if (report) {
        report->schedule = *s;
        report->region = p->region;
        report->schedule_preserved = s->status == NMF_SCHEDULE_PRESERVED;
        report->schedule_budget_unknown =
            p->kind != NMF_KEEP && (!s->model_supported || !s->exhaustive || !s->budget_known);
        if (p->kind != NMF_KEEP)
            report->schedule_warnings =
                report->schedule_preserved ? 0 : report->schedule_warnings + 1;
    }
    if (status != NMO_OK)
        return status;
    if (s->new_budget_fault)
        return nmf_error(report, NMO_ERR_VALIDATION_FAILED,
                          "E_FLOW_BUDGET: new finite path exceeds graph budget %d (allows %llu "
                          "dequeues); graph file_id=%u",
                          s->budget, (unsigned long long)s->allowed_dequeues,
                          s->budget_graph_file_id);
    return NMO_OK;
}

static nmo_status_t check_native_budget(const nmf_structure_t *structure,
                                        nmf_schedule_report_t *budget, nmf_report_t *r)
{
    nmf_native_budget_violation_t violation;
    if (nmf_region_schedule_native_budget(structure, budget, &violation))
        return NMO_OK;
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                      "E_FLOW_BUDGET: native graph %s needs a saved allowance of at least %zu dequeues",
                      violation.graph_name, violation.required_dequeues);
}
typedef struct document_schedule {
    nmo_workspace_t *before, *after;
    const nmo_id_remap_t *file_ids, *hidden;
    const nmf_plan_t *plans[NMF_REGION_LIMIT];
    nmf_control_model_t models[2];
} document_schedule_t;

static nmf_status_t read_schedule(void *user, size_t entry, nmf_schedule_root_pair_t *pair)
{
    document_schedule_t *documents = user;
    nmf_control_model_t *before = &documents->models[0], *after = &documents->models[1];
    const nmf_plan_t *plan = documents->plans[entry];
    nmf_status_t status = read_control_model(documents->before, plan, false, NULL, before);
    if (status == NMF_OK)
        status = read_control_model(documents->after, plan, false, documents->file_ids, after);
    if (status != NMF_OK) {
        pair->reason = after->reason ? after->reason : before->reason;
        pair->unknown_file_id = after->unknown_file_id ? after->unknown_file_id : before->unknown_file_id;
        return status;
    }
    pair->before = nmf_region_control_children(before);
    pair->after = nmf_region_control_children(after);
    if (!pair->before || !pair->after)
        return NMF_OUT_OF_MEMORY;
    pair->before_count = before->root_children;
    pair->after_count = after->root_children;
    return NMF_OK;
}

static nmf_status_t visit_schedule(void *user, bool observed, const uint8_t *pending, size_t count,
                                   uint64_t allowance, nmf_schedule_trace_t *trace)
{
    document_schedule_t *documents = user;
    return run_control_model(&documents->models[observed], documents->hidden, pending, count, allowance, false, trace);
}

static void release_schedule(void *user)
{
    document_schedule_t *documents = user;
    nmf_region_control_dispose(&documents->models[0]);
    nmf_region_control_dispose(&documents->models[1]);
}

/* Supply the two actual merged control graphs and the saved budget. */
nmo_status_t nmf_schedule_documents(nmo_workspace_t *before, nmo_workspace_t *after,
                                     const nmo_id_remap_t *map, const nmf_ledger_t *catalog,
                                     bool replay_origin, nmf_schedule_report_t *out,
                                     bool *available, nmf_report_t *r)
{
    *available = false;
    nmf_schedule_report_t result = {0};
    read_budget(nmo_workspace_get_document(after), &result);
    nmo_arena_t *arena = nmo_arena_create(NULL, 8192);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *hidden = nmo_id_remap_create(arena);
    nmo_status_t status = hidden ? NMO_OK : NMO_ERR_NOMEM;
    document_schedule_t documents = {.before = before, .after = after, .file_ids = map, .hidden = hidden};
    nmf_schedule_entry_t entries[NMF_REGION_LIMIT];
    size_t count = 0;
    for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i) {
        const nmf_region_item_t *item = &catalog->items[i];
        if (!(replay_origin ? item->active : item->action != 0))
            continue;
        documents.plans[count] = &item->plan;
        entries[count++] = (nmf_schedule_entry_t){item->plan.root_file_id, item->plan.source_file_id};
        if (item->structure) {
            for (size_t j = 0; j < item->structure->count && status == NMO_OK; ++j)
                status = nmo_id_remap_add(hidden, item->structure->roles[j].file_id, 1);
        } else {
            for (size_t j = 0; j < 10; ++j)
                status = nmo_id_remap_add(hidden, item->ids[j], 1);
        }
    }
    if (catalog->protocol >= NMF_NATIVE_RTL_LEDGER)
        for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i)
            if ((replay_origin || catalog->items[i].action) && catalog->items[i].active &&
                catalog->items[i].structure)
                status = check_native_budget(catalog->items[i].structure, &result, r);

    const nmf_schedule_reader_t reader = {&documents, read_schedule, visit_schedule, release_schedule};
    const nmf_status_t compared =
        nmf_region_schedule_compare(entries, status == NMO_OK ? count : 0, &reader, &result);
    if (status == NMO_OK)
        status = nmf_core_status(NULL, compared, NULL);
    nmo_arena_destroy(arena);

    *out = result;
    *available = true;
    return status;
}
