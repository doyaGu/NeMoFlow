#include "fingerprint.h"
#include "nmf/block_ids.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

static void init_report(nmf_plan_t *plan)
{
    plan->region = (nmf_region_report_t){
        .owner_file_id = plan->root_file_id,
        .consumed_link_file_id = plan->link_file_id,
        .source_io_file_id = plan->source_file_id,
        .target_io_file_id = plan->target_file_id,
    };
}

static void word(nmf_buffer_t *bytes, uint32_t value)
{
    const unsigned char le[4] = {(unsigned char)value, (unsigned char)(value >> 8),
                                 (unsigned char)(value >> 16), (unsigned char)(value >> 24)};
    nmf_append(bytes, le, sizeof(le));
}

static void text_field(nmf_buffer_t *bytes, const char *text)
{
    const size_t size = text ? strlen(text) : 0;
    word(bytes, (uint32_t)size);
    if (size)
        nmf_append(bytes, text, size);
}

void nmf_region_keep_fingerprint(nmf_plan_t *plan)
{
    init_report(plan);
    nmf_sha256("no_edit", sizeof("no_edit") - 1, plan->region.before_sha256);
    memcpy(plan->region.after_sha256, plan->region.before_sha256, sizeof(plan->region.after_sha256));
}

nmf_status_t nmf_region_value_fingerprint(nmf_plan_t *plan)
{
    if (!plan->value_count || !plan->values)
        return NMF_INVALID_ARGUMENT;
    init_report(plan);
    plan->region.owner_file_id = plan->values[0].owner_file_id;
    if (plan->value_count == 1)
        plan->region.parameter_file_id = plan->values[0].file_id;

    /* Concatenate the records in file ID order: a value's type says how
     * long its bytes are. An edit of four bytes retains the original
     * fingerprint format. */
    nmf_buffer_t before = {0}, after = {0};
    for (size_t i = 0; i < plan->value_count; ++i) {
        const nmf_value_edit_t *v = &plan->values[i];
        if (plan->region.owner_file_id != v->owner_file_id)
            plan->region.owner_file_id = 0;
        nmf_buffer_t *buffers[] = {&before, &after};
        for (size_t side = 0; side < 2; ++side) {
            word(buffers[side], v->file_id);
            word(buffers[side], v->type.d1);
            word(buffers[side], v->type.d2);
            word(buffers[side], v->mode);
            if (v->store == NMF_STORED_BYTES || v->store == NMF_STORED_CHUNK)
                nmf_append(buffers[side], side ? (const char *)v->after : (const char *)v->before,
                           side ? v->after_size : v->before_size);
            else
                word(buffers[side], side ? v->after_entry : v->before_entry);
        }
    }
    const nmf_status_t status = before.failed || after.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    if (status == NMF_OK) {
        nmf_sha256(before.data, before.size, plan->region.before_sha256);
        nmf_sha256(after.data, after.size, plan->region.after_sha256);
    }
    free(before.data);
    free(after.data);
    return status;
}

nmf_status_t nmf_region_bridge_fingerprint(const nmf_bridge_fingerprint_snapshot_t *snapshot,
                                         nmf_plan_t *plan)
{
    init_report(plan);
    nmf_buffer_t bytes = {0};
    word(&bytes, plan->root_file_id);
    word(&bytes, plan->link_file_id);
    word(&bytes, plan->source_file_id);
    word(&bytes, plan->target_file_id);
    word(&bytes, snapshot->flags);
    word(&bytes, (uint32_t)snapshot->priority);
    word(&bytes, snapshot->save_flags);
    word(&bytes, (uint32_t)snapshot->child_count);
    for (size_t i = 0; i < snapshot->child_count; ++i) {
        const nmf_fingerprint_child_t child = snapshot->child_at(snapshot->data, i);
        word(&bytes, child.file_id);
        word(&bytes, child.class_id);
        if (child.has_behavior) {
            word(&bytes, child.flags);
            word(&bytes, child.runtime_flags);
            word(&bytes, (uint32_t)child.priority);
            word(&bytes, child.prototype.d1);
            word(&bytes, child.prototype.d2);
            word(&bytes, child.version);
        }
    }
    word(&bytes, (uint32_t)snapshot->edge_count);
    for (size_t i = 0; i < snapshot->edge_count; ++i) {
        const nmf_fingerprint_edge_t edge = snapshot->edge_at(snapshot->data, i);
        word(&bytes, edge.file_id);
        word(&bytes, edge.class_id);
        if (edge.has_link) {
            word(&bytes, edge.source_file_id);
            word(&bytes, edge.target_file_id);
            word(&bytes, (uint32_t)(int32_t)edge.current_delay);
            word(&bytes, (uint32_t)(int32_t)edge.initial_delay);
        }
    }

    if (plan->layout_file_id)
        word(&bytes, plan->layout_file_id);
    const size_t before_size = bytes.size;
    text_field(&bytes, "bridge.roles.v1");
    text_field(&bytes, plan->graph_name);
    text_field(&bytes, plan->node_name);
    text_field(&bytes, plan->graph_in);
    text_field(&bytes, plan->graph_out);
    text_field(&bytes, plan->node_in);
    text_field(&bytes, plan->node_out);
    const nmf_guid_t nop = NMF_BLOCK_NOP;
    word(&bytes, nop.d1);
    word(&bytes, nop.d2);
    word(&bytes, NMF_BLOCK_NOP_VERSION);
    word(&bytes, plan->routed_layout);

    if (!bytes.failed) {
        nmf_sha256(bytes.data, before_size, plan->region.before_sha256);
        nmf_sha256(bytes.data, bytes.size, plan->region.after_sha256);
    }
    free(bytes.data);
    return bytes.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}
