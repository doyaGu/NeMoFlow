#include "fingerprint.h"
#include "../build/sdk.h"

#include <stdlib.h>
#include <string.h>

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

nmf_status_t nmf_region_bridge_fingerprint(const nmf_bridge_fingerprint_snapshot_t *snapshot,
                                         nmf_plan_t *plan)
{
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
