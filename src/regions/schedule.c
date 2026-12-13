#include "schedule.h"
#include "../build/structure.h"
#include "../model/set.h"
#include "nmf/native.h"

#include <stdlib.h>
#include <string.h>

const char *nmf_schedule_status_name(nmf_schedule_status_t s)
{
    static const char *names[] = {"unknown", "proven_preserved", "changed"};
    return (unsigned)s < 3 ? names[s] : "unknown";
}

const char *nmf_schedule_reason_name(nmf_schedule_reason_t s)
{
    static const char *names[] = {"no_edit",          "finite_nop_entry_v1",  "parameter_effect",
                                  "unknown_block",    "state_or_data_effect", "delay",
                                  "zero_delay_cycle", "analysis_limit",       "invalid_budget",
                                  "invalid_structure", "scene_lifecycle", "finite_counter", "finite_delay",
                                  "finite_pulse", "finite_hold", "timed_bound", "timing_dependent",
                                  "nested_context"};
    return (unsigned)s < sizeof(names) / sizeof(*names) ? names[s] : "invalid_structure";
}

void nmf_schedule_trace_dispose(nmf_schedule_trace_t *trace)
{
    free(trace->events);
    memset(trace, 0, sizeof(*trace));
}

nmf_status_t nmf_schedule_trace_hash(const nmf_schedule_trace_t *trace, char hash[65])
{
    nmf_buffer_t bytes = {0};
    for (size_t i = 0; i < trace->count; ++i) {
        uint32_t kind = (uint32_t)(trace->events[i] >> 32), file_id = (uint32_t)trace->events[i];
        unsigned char token[8] = {
            (unsigned char)kind, (unsigned char)(kind >> 8), (unsigned char)(kind >> 16),
            (unsigned char)(kind >> 24), (unsigned char)file_id, (unsigned char)(file_id >> 8),
            (unsigned char)(file_id >> 16), (unsigned char)(file_id >> 24),
        };
        nmf_append(&bytes, token, sizeof(token));
    }
    if (!bytes.failed)
        nmf_sha256(bytes.data, bytes.size, hash);
    free(bytes.data);
    return bytes.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

void nmf_region_schedule_read_budget(const nmf_schedule_budget_snapshot_t *snapshot,
                                     nmf_schedule_report_t *report)
{
    const int32_t default_budget = 8000;
    report->budget = default_budget;
    report->budget_known = snapshot != NULL;
    report->budget_from_file = false;
    report->allowed_dequeues = 0;
    if (!snapshot)
        return;

    for (size_t i = 0; i < snapshot->count; ++i) {
        const nmf_schedule_budget_record_t record = snapshot->at(snapshot->data, i);
        if (record.kind == NMF_SCHEDULE_BUDGET_UNRELATED)
            continue;
        report->budget_from_file = true;
        report->budget = record.kind == NMF_SCHEDULE_BUDGET_VALUE ? record.value : default_budget;
        if (record.kind == NMF_SCHEDULE_BUDGET_UNREADABLE) {
            report->budget_known = false;
            break;
        }
    }
    report->allowed_dequeues = report->budget >= 0 ? (uint64_t)report->budget + 1 : 0;
}

typedef struct common_child {
    size_t before, after;
    bool source;
} common_child_t;

static bool same_entry(const void *a, const void *b)
{
    const nmf_schedule_entry_t *x = a, *y = b;
    return x->root_file_id == y->root_file_id && x->source_file_id == y->source_file_id;
}

static uint64_t hash_entry(const nmf_schedule_entry_t *entry)
{
    uint64_t hash = nmf_hash_bytes(NMF_HASH_SEED, &entry->root_file_id, sizeof(entry->root_file_id));
    return nmf_hash_done(nmf_hash_bytes(hash, &entry->source_file_id, sizeof(entry->source_file_id)));
}

static bool same_id(const void *a, const void *b)
{
    return *(const uint32_t *)a == *(const uint32_t *)b;
}

static bool same_child(const void *a, const void *b)
{
    return ((const nmf_schedule_child_t *)a)->file_id == ((const nmf_schedule_child_t *)b)->file_id;
}

static bool pair_children(const nmf_schedule_root_pair_t *root, uint32_t root_id,
                          const nmf_set_t *sources, nmf_arena_t *arena,
                          common_child_t *common, size_t *count)
{
    nmf_set_t by_id = {.arena = arena, .same = same_child};
    for (size_t i = 0; i < root->after_count; ++i)
        if (!nmf_set_add(&by_id, nmf_hash_u32(root->after[i].file_id), &root->after[i]))
            return false;
    for (size_t i = 0; i < root->before_count; ++i) {
        const nmf_schedule_child_t *child = &root->before[i];
        const nmf_schedule_child_t *other = nmf_set_find(&by_id, nmf_hash_u32(child->file_id), child);
        if (other) {
            const nmf_schedule_entry_t entry = {root_id, child->output_file_id};
            bool source = nmf_set_find(sources, hash_entry(&entry), &entry) != NULL;
            common[(*count)++] = (common_child_t){i, (size_t)(other - root->after), source};
        }
    }
    return true;
}

static void mark_unknown(nmf_schedule_report_t *result, nmf_schedule_reason_t reason)
{
    result->model_supported = false;
    result->reason = reason;
    result->exhaustive = false;
}

static size_t maximum(size_t a, size_t b)
{
    return a > b ? a : b;
}

static void record_visit_costs(nmf_schedule_report_t *result, const nmf_schedule_trace_t *a,
                               const nmf_schedule_trace_t *b)
{
    result->scenarios++;
    result->old_root_dequeues = maximum(result->old_root_dequeues, a->root_dequeues);
    result->new_root_dequeues = maximum(result->new_root_dequeues, b->root_dequeues);
    result->old_nested_dequeues = maximum(result->old_nested_dequeues, a->nested_dequeues);
    result->new_nested_dequeues = maximum(result->new_nested_dequeues, b->nested_dequeues);
    result->old_pending_merges = maximum(result->old_pending_merges, a->pending_merges);
    result->new_pending_merges = maximum(result->new_pending_merges, b->pending_merges);
    result->old_coalesced_inputs = maximum(result->old_coalesced_inputs, a->coalesced_inputs);
    result->new_coalesced_inputs = maximum(result->new_coalesced_inputs, b->coalesced_inputs);
    result->baseline_budget_fault |= a->budget_fault;
}

static bool traces_differ(const nmf_schedule_trace_t *a, const nmf_schedule_trace_t *b)
{
    return a->count != b->count ||
           (a->count && memcmp(a->events, b->events, a->count * sizeof(*a->events)));
}

static nmf_status_t record_visit_hashes(nmf_schedule_report_t *result, const nmf_schedule_trace_t *a,
                                       const nmf_schedule_trace_t *b, bool different)
{
    if (result->scenarios != 1 && (!different || result->witness_valid))
        return NMF_OK;
    nmf_status_t status = nmf_schedule_trace_hash(a, result->old_trace_sha256);
    return status == NMF_OK ? nmf_schedule_trace_hash(b, result->new_trace_sha256) : status;
}

static void record_visit_outcome(nmf_schedule_report_t *result, size_t scenario,
                                 const nmf_schedule_trace_t *a, const nmf_schedule_trace_t *b,
                                 bool different)
{
    if (different)
        result->changed_scenarios++;
    if (different && !result->witness_valid) {
        result->witness_valid = true;
        result->first_changed_scenario = scenario;
        size_t i = 0;
        while (i < a->count && i < b->count && a->events[i] == b->events[i])
            i++;
        if (i < a->count) {
            result->old_witness_kind = (uint32_t)(a->events[i] >> 32);
            result->old_witness_file_id = (uint32_t)a->events[i];
        }
        if (i < b->count) {
            result->new_witness_kind = (uint32_t)(b->events[i] >> 32);
            result->new_witness_file_id = (uint32_t)b->events[i];
        }
    }
    result->coalescence_changed |=
        a->pending_merges != b->pending_merges || a->coalesced_inputs != b->coalesced_inputs;
    if (!a->budget_fault && b->budget_fault) {
        result->new_budget_fault = true;
        result->budget_graph_file_id = b->budget_graph_file_id;
    }
}

static nmf_status_t record_visit(nmf_schedule_report_t *result, size_t scenario,
                                 const nmf_schedule_trace_t *a, const nmf_schedule_trace_t *b)
{
    record_visit_costs(result, a, b);
    bool different = traces_differ(a, b);
    nmf_status_t status = record_visit_hashes(result, a, b, different);
    record_visit_outcome(result, scenario, a, b, different);
    if (result->new_budget_fault)
        result->exhaustive = false;
    return status;
}

static nmf_status_t compare_bridge(const nmf_bridge_schedule_model_t *before,
                                   const nmf_bridge_schedule_reader_t *reader,
                                   nmf_schedule_report_t *result)
{
    result->model_supported = true;
    result->exhaustive = before->child_count <= 6;
    result->reason = result->exhaustive ? NMF_SCHEDULE_FINITE_NOP : NMF_SCHEDULE_LIMIT;
    if (!result->budget_known) {
        result->reason = NMF_SCHEDULE_INVALID_BUDGET;
        return NMF_OK;
    }

    size_t cases = 1;
    if (result->exhaustive)
        for (size_t i = 1; i < before->child_count; ++i)
            cases *= 3;
    uint8_t *pending = calloc(before->child_count, sizeof(*pending));
    if (!pending)
        return NMF_OUT_OF_MEMORY;

    nmf_status_t status = NMF_OK;
    for (size_t c = 0; c < cases && status == NMF_OK; ++c) {
        size_t digits = c;
        for (size_t i = 0; i < before->child_count; ++i) {
            if (i == before->source_ordinal)
                pending[i] = 2;
            else {
                pending[i] = (uint8_t)(digits % 3);
                digits /= 3;
            }
        }
        nmf_schedule_trace_t a = {0}, b = {0};
        status = reader->visit(reader->user, false, pending, before->child_count,
                               result->allowed_dequeues, &a);
        if (status == NMF_OK)
            status = reader->visit(reader->user, true, pending, before->child_count,
                                   result->allowed_dequeues, &b);
        if (status == NMF_OK) {
            record_visit_costs(result, &a, &b);
            bool different = traces_differ(&a, &b);
            status = record_visit_hashes(result, &a, &b, different);
            if (status == NMF_OK)
                record_visit_outcome(result, c, &a, &b, different);
        }
        nmf_schedule_trace_dispose(&a);
        nmf_schedule_trace_dispose(&b);
        if (status == NMF_UNSUPPORTED) {
            result->exhaustive = false;
            result->reason = NMF_SCHEDULE_LIMIT;
            status = NMF_OK;
            break;
        }
        if (result->new_budget_fault) {
            if (c + 1 < cases)
                result->exhaustive = false;
            break;
        }
    }
    free(pending);
    if (status == NMF_OK && result->exhaustive && !result->baseline_budget_fault &&
        !result->new_budget_fault && result->reason == NMF_SCHEDULE_FINITE_NOP)
        result->status = result->changed_scenarios ? NMF_SCHEDULE_CHANGED : NMF_SCHEDULE_PRESERVED;
    return status;
}

nmf_status_t nmf_region_schedule_plan(nmf_edit_kind_t kind, const nmf_bridge_schedule_reader_t *reader,
                                      nmf_schedule_report_t *result)
{
    result->status = NMF_SCHEDULE_UNKNOWN;
    result->reason = NMF_SCHEDULE_PARAMETER_EFFECT;
    if (kind == NMF_KEEP) {
        result->status = NMF_SCHEDULE_PRESERVED;
        result->reason = NMF_SCHEDULE_NO_EDIT;
        result->exhaustive = true;
        return NMF_OK;
    }
    if (kind == NMF_VALUE)
        return NMF_OK;
    if (kind == NMF_OBJECT_FIELD) {
        result->reason = NMF_SCHEDULE_SCENE_LIFECYCLE;
        return NMF_OK;
    }

    nmf_bridge_schedule_model_t before = {0}, edited = {0};
    nmf_bridge_schedule_model_t *model = &before;
    nmf_status_t status = reader->read(reader->user, false, model);
    if (status == NMF_OK) {
        model = &edited;
        status = reader->read(reader->user, true, model);
    }
    if (status == NMF_UNSUPPORTED) {
        result->reason = model->reason;
        result->unknown_file_id = model->unknown_file_id;
        status = NMF_OK;
    } else if (status == NMF_OK)
        status = compare_bridge(&before, reader, result);
    reader->release(reader->user);
    return status;
}

bool nmf_region_schedule_native_budget(const nmf_structure_t *structure,
                                       nmf_schedule_report_t *budget,
                                       nmf_native_budget_violation_t *violation)
{
    const nmf_role_t *roles = structure->roles;
    const bool reception = structure->protocol >= NMF_NATIVE_RECEPTION_LEDGER;
    for (size_t g = 0; g < structure->count; ++g) {
        const nmf_role_t *graph = &roles[g];
        if (!graph->present || !graph->native_rtl)
            continue;
        budget->private_budget_checked = true;

        /* Ordinary nodes run at most once per batch. Operations are pulled
         * by consumers. A pump may fire and receive Reset, and a message
         * wait can receive Stop followed by In on restart. */
        size_t dequeues = 0;
        for (int i = graph->first_child; i >= 0; i = roles[i].next_sibling) {
            const nmf_role_t *child = &roles[i];
            if (child->kind != NMF_ROLE_NATIVE && child->kind != NMF_ROLE_NOP)
                continue;
            ++dequeues;
            if (child->prototype &&
                (nmf_guid_equal(child->prototype->guid, NMF_BLOCK_KEEP_ACTIVE) ||
                 (reception && nmf_guid_equal(child->prototype->guid, NMF_BLOCK_WAIT_MESSAGE))))
                ++dequeues;
        }
        /* A shared transition chain may execute again before dispatch ends. */
        dequeues *= 1 + graph->transition_limit;
        if (!budget->budget_known || dequeues > budget->allowed_dequeues) {
            *violation = (nmf_native_budget_violation_t){graph->name, dequeues, g};
            return false;
        }
        budget->private_budget_proven = true;
        if (dequeues > budget->private_max_dequeues)
            budget->private_max_dequeues = dequeues;
    }
    return true;
}

static nmf_status_t compare_root(const nmf_schedule_root_pair_t *root, uint32_t root_id,
                                 const nmf_set_t *sources, const nmf_schedule_reader_t *reader,
                                 nmf_schedule_report_t *result)
{
    nmf_arena_t arena = {0};
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    common_child_t *common = root->before_count <= SIZE_MAX / sizeof(*common)
        ? nmf_arena_alloc(&arena, root->before_count * sizeof(*common)) : NULL;
    uint8_t *before = nmf_arena_alloc(&arena, root->before_count),
            *after = nmf_arena_alloc(&arena, root->after_count);
    size_t count = 0;
    if (!common || !before || !after || !pair_children(root, root_id, sources, &arena, common, &count))
        goto done;

    bool exhaustive = count <= 6;
    size_t cases = 1;
    if (exhaustive)
        for (size_t i = 0; i < count; ++i)
            cases *= 3;
    else {
        result->exhaustive = false;
        result->reason = NMF_SCHEDULE_LIMIT;
    }
    status = NMF_OK;
    for (size_t c = 0; c < cases && status == NMF_OK && !result->new_budget_fault; ++c) {
        memset(before, 0, root->before_count);
        memset(after, 0, root->after_count);
        size_t digits = c;
        bool entry = false;
        for (size_t i = 0; i < count; ++i) {
            uint8_t state = exhaustive ? (uint8_t)(digits % 3) : (common[i].source ? 2 : 0);
            digits /= 3;
            before[common[i].before] = after[common[i].after] = state;
            entry |= common[i].source && state == 2;
        }
        if (!entry)
            continue;

        nmf_schedule_trace_t a = {0}, b = {0};
        status = reader->visit(reader->user, false, before, root->before_count,
                               result->allowed_dequeues, &a);
        if (status == NMF_OK)
            status = reader->visit(reader->user, true, after, root->after_count,
                                   result->allowed_dequeues, &b);
        if (status == NMF_OK)
            status = record_visit(result, c, &a, &b);
        nmf_schedule_trace_dispose(&a);
        nmf_schedule_trace_dispose(&b);
        if (status == NMF_UNSUPPORTED) {
            mark_unknown(result, NMF_SCHEDULE_LIMIT);
            status = NMF_OK;
            break;
        }
    }
done:
    nmf_arena_release(&arena);
    return status;
}

nmf_status_t nmf_region_schedule_compare(const nmf_schedule_entry_t *entries, size_t count,
                                         const nmf_schedule_reader_t *reader,
                                         nmf_schedule_report_t *result)
{
    result->status = NMF_SCHEDULE_UNKNOWN;
    result->reason = NMF_SCHEDULE_FINITE_NOP;
    result->model_supported = true;
    result->exhaustive = true;
    if (!count) {
        result->status = NMF_SCHEDULE_PRESERVED;
        result->reason = NMF_SCHEDULE_NO_EDIT;
        return NMF_OK;
    }

    nmf_arena_t arena = {0};
    nmf_set_t sources = {.arena = &arena, .same = same_entry};
    nmf_set_t roots = {.arena = &arena, .same = same_id};
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < count && status == NMF_OK; ++i)
        if (!nmf_set_add(&sources, hash_entry(&entries[i]), &entries[i]))
            status = NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < count && status == NMF_OK && !result->new_budget_fault; ++i) {
        const uint32_t *id = &entries[i].root_file_id;
        const void *seen = nmf_set_add(&roots, nmf_hash_u32(*id), id);
        if (!seen) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        if (seen != id)
            continue;

        nmf_schedule_root_pair_t root = {0};
        status = reader->read(reader->user, i, &root);
        if (status == NMF_UNSUPPORTED) {
            result->unknown_file_id = root.unknown_file_id;
            mark_unknown(result, root.reason);
            status = NMF_OK;
        } else if (status == NMF_OK) {
            if (result->budget_known)
                status = compare_root(&root, *id, &sources, reader, result);
            else
                mark_unknown(result, NMF_SCHEDULE_INVALID_BUDGET);
        }
        reader->release(reader->user);
    }
    nmf_arena_release(&arena);
    if (result->model_supported && result->exhaustive && result->budget_known &&
        !result->baseline_budget_fault && !result->new_budget_fault)
        result->status = result->changed_scenarios ? NMF_SCHEDULE_CHANGED : NMF_SCHEDULE_PRESERVED;
    return status;
}
