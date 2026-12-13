/* Deliberately independent of the script model, exporter and source AST.
 * Capture native schema state even when saving can reuse an old raw chunk. */
#include "internal.h"
#include "object/nmo_context.h"
#include "extension/nmo_behavior_registry.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_data.h"
#include "format/nmo_header1.h"
#include "object/nmo_class_ids.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "core/nmo_arena.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/verification/snapshot.h"

struct nmf_libnmo_snapshot {
    nmf_snapshot_t *snapshot;
    nmo_object_id_t *runtime_ids;
};

const nmf_snapshot_t *nmf_snapshot_view(const nmf_libnmo_snapshot_t *snapshot)
{
    return snapshot ? snapshot->snapshot : NULL;
}

nmo_status_t nmf_snapshot_verify_save_layout(const nmf_libnmo_snapshot_t *expected,
                                              const nmo_save_object_layout_t *objects,
                                              size_t object_count, nmf_report_t *report)
{
    if (!expected)
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                          "E_FLOW_SAVE_LAYOUT: missing expected snapshot");
    size_t expected_count = nmf_snapshot_record_count(expected->snapshot) - 1;
    if (object_count != expected_count)
        return nmf_error(report, NMO_ERR_VALIDATION_FAILED,
                          "E_FLOW_SAVE_LAYOUT: expected %zu objects, prepared %zu",
                          expected_count, object_count);
    for (size_t i = 0; i < object_count; ++i) {
        const nmo_save_object_layout_t *object = &objects[i];
        nmo_object_id_t runtime_id = expected->runtime_ids[i];
        nmo_object_id_t file_id = nmf_snapshot_file_id_at(expected->snapshot, i + 1);
        if (object->file_object_index != i || object->runtime_id != runtime_id ||
            object->file_id != file_id) {
            if (report)
                report->file_id = file_id;
            return nmf_error(
                report, NMO_ERR_VALIDATION_FAILED,
                "E_FLOW_SAVE_LAYOUT: expected index=%zu runtime_id=%u file_id=%u, "
                "prepared index=%u runtime_id=%u file_id=%u",
                i, runtime_id, file_id, object->file_object_index, object->runtime_id, object->file_id);
        }
    }
    return NMO_OK;
}

/* Full bytes and tracking tables, without constructing exporter JSON or
   retaining an entire document's raw payloads just to compare one object. */
bool nmf_chunks_equal(const nmo_chunk_t *a, const nmo_chunk_t *b, unsigned depth)
{
    if (!a || !b)
        return a == b;
    if (depth > 64 || a->class_id != b->class_id || a->data_version != b->data_version ||
        a->chunk_version != b->chunk_version || a->chunk_class_id != b->chunk_class_id ||
        ((a->chunk_options ^ b->chunk_options) &
         ~(NMO_CHUNK_DONTDELETE_PTR | NMO_CHUNK_DONTDELETE_PARSER)))
        return false;
    const nmo_chunk_array_t *x[] = {&a->data, &a->ids, &a->chunk_refs, &a->managers};
    const nmo_chunk_array_t *y[] = {&b->data, &b->ids, &b->chunk_refs, &b->managers};
    for (size_t i = 0; i < 4; ++i) {
        size_t n = x[i]->count;
        if (n != y[i]->count || n > SIZE_MAX / sizeof(uint32_t) ||
            (n &&
             (!x[i]->data || !y[i]->data || memcmp(x[i]->data, y[i]->data, n * sizeof(uint32_t)))))
            return false;
    }
    if (a->chunks.count != b->chunks.count ||
        (a->chunks.count && (!a->chunks.data || !b->chunks.data)))
        return false;
    for (size_t i = 0; i < a->chunks.count; ++i)
        if (!nmf_chunks_equal(((nmo_chunk_t **)a->chunks.data)[i],
                               ((nmo_chunk_t **)b->chunks.data)[i], depth + 1))
            return false;
    return true;
}
static void u32(nmf_buffer_t *b, uint32_t x)
{
    unsigned char bytes[4] = {(unsigned char)x, (unsigned char)(x >> 8), (unsigned char)(x >> 16),
                              (unsigned char)(x >> 24)};
    nmf_append(b, bytes, 4);
}
static void blob(nmf_buffer_t *b, const void *p, size_t n)
{
    if (n > UINT32_MAX || (n && !p)) {
        b->failed = true;
        return;
    }
    u32(b, (uint32_t)n);
    nmf_append(b, p, n);
}
static void guid(nmf_buffer_t *b, nmo_guid_t g)
{
    u32(b, g.d1);
    u32(b, g.d2);
}
static void chunk(nmf_buffer_t *b, const nmo_chunk_t *c, unsigned depth, bool level_scene)
{
    u32(b, c != NULL);
    if (!c)
        return;
    if (depth > 64) {
        b->failed = true;
        return;
    }
    u32(b, c->class_id);
    u32(b, c->data_version);
    u32(b, c->chunk_version);
    u32(b, c->chunk_class_id);
    u32(b, c->chunk_options & ~(NMO_CHUNK_DONTDELETE_PTR | NMO_CHUNK_DONTDELETE_PARSER));
    const nmo_chunk_array_t *arrays[] = {&c->data, &c->ids, &c->chunk_refs, &c->managers};
    for (size_t j = 0; j < 4; j++) {
        const nmo_chunk_array_t *a = arrays[j];
        if (a->count > UINT32_MAX || (a->count && !a->data)) {
            b->failed = true;
            return;
        }
        u32(b, (uint32_t)a->count);
        for (size_t i = 0; i < a->count; i++)
            u32(b, ((const uint32_t *)a->data)[i]);
    }
    /* A Level's embedded scene writes the full initial states inline. Editing
       populates the scene's child cache, whereas loading leaves it lazy. Its
       serialized words and every relocation have already been compared. */
    if (level_scene && depth == 1 && c->class_id == NMO_CID_SCENE)
        return;
    if (c->chunks.count > UINT32_MAX || (c->chunks.count && !c->chunks.data)) {
        b->failed = true;
        return;
    }
    u32(b, (uint32_t)c->chunks.count);
    for (size_t i = 0; i < c->chunks.count; i++)
        chunk(b, ((nmo_chunk_t **)c->chunks.data)[i], depth + 1, level_scene);
}
static uint32_t mapped_id(const nmo_object_repository_t *repo, const nmo_id_remap_t *map, uint32_t id)
{
    uint32_t file = 0;
    return map && nmo_id_remap_lookup_id(map, id, &file) == NMO_OK ? file : nmf_file_id(repo, id);
}
static void ref(nmf_buffer_t *b, const nmo_object_repository_t *repo, const nmo_id_remap_t *map,
                const nmo_ref_t *r)
{
    u32(b, r->state);
    u32(b, r->state == NMO_REF_RESOLVED ? mapped_id(repo, map, r->id) : r->raw_id);
}
static void supplemental(nmf_buffer_t *b, const nmo_object_repository_t *repo, const nmo_id_remap_t *map,
                         const nmo_object_t *o, bool native)
{
    if (!o->state)
        return;
    switch (o->class_id) {
    case NMO_CID_BEHAVIOR: {
        const nmo_behavior_state_t *s = o->state;
        /* Tier-1 initializes a transient owner for new behaviors. Modern
           CKBehavior stores containment in the parent's ordered lane, not
           this legacy field. Its persisted value is explicitly null. Loaded
           objects still compare the original legacy field without a waiver. */
        nmo_ref_t owner =
            native && !o->file_id && !s->use_legacy_identifiers ? (nmo_ref_t){0} : s->owner;
        ref(b, repo, map, &owner);
        u32(b, s->flags);
        u32(b, s->runtime_flags);
        u32(b, (uint32_t)s->priority);
        u32(b, s->has_interface);
        u32(b, s->has_single_activity);
        u32(b, s->single_activity_flags);
        if (!native)
            chunk(b, s->interface_chunk, 0, false);
        break;
    }
    case NMO_CID_PARAMETERIN: {
        const nmo_parameterin_state_t *s = o->state;
        guid(b, s->type_guid);
        guid(b, native && !o->file_id && !s->has_file_type_guid ? s->type_guid : s->file_type_guid);
        u32(b, s->has_file_type_guid);
        nmo_ref_t owner = native && !o->file_id ? (nmo_ref_t){0} : s->owner;
        ref(b, repo, map, &owner);
        /* File-mode null source tokens use the invalid-slot sentinel. Only
           predict this for newly created inputs; loaded originals stay exact. */
        nmo_ref_t source = s->source;
        if (native && !o->file_id && source.state == NMO_REF_NONE)
            source.raw_id = NMO_OBJECT_ID_INVALID;
        ref(b, repo, map, &source);
        u32(b, s->is_shared);
        u32(b, s->is_disabled);
        break;
    }
    case NMO_CID_PARAMETEROUT: {
        const nmo_parameterout_state_t *s = o->state;
        guid(b, s->base.type_guid);
        nmo_ref_t owner = native && !o->file_id ? (nmo_ref_t){0} : s->owner;
        ref(b, repo, map, &owner);
        u32(b, native && !o->file_id ? s->destination_count != 0 : s->has_destinations);
        u32(b, s->destination_count);
        if (s->destination_count && !s->destination_ids) {
            b->failed = true;
            break;
        }
        for (uint32_t i = 0; i < s->destination_count; i++)
            ref(b, repo, map, &s->destination_ids[i]);
        break;
    }
    case NMO_CID_PARAMETERLOCAL: {
        const nmo_parameterlocal_state_t *s = o->state;
        guid(b, s->base.type_guid);
        nmo_ref_t owner = native && !o->file_id ? (nmo_ref_t){0} : s->owner;
        ref(b, repo, map, &owner);
        u32(b, s->is_setting);
        u32(b, s->is_myself);
        break;
    }
    case NMO_CID_PARAMETEROPERATION: {
        const nmo_parameteroperation_state_t *s = o->state;
        guid(b, s->operation_guid);
        /* Loading keeps the guid read from the file, as for a new input's
         * type above. */
        guid(b, native && !o->file_id && !s->has_file_operation_guid ? s->operation_guid
                                                                      : s->file_operation_guid);
        u32(b, s->has_file_operation_guid);
        nmo_ref_t owner = native && !o->file_id ? (nmo_ref_t){0} : s->owner;
        ref(b, repo, map, &owner);
        ref(b, repo, map, &s->in1.ref);
        ref(b, repo, map, &s->in2.ref);
        ref(b, repo, map, &s->out.ref);
        break;
    }
    default:
        break;
    }
}
static void file_state(nmf_buffer_t *b, nmo_document_t *document, bool derive, bool projection,
                       const nmo_object_id_t *order, size_t count)
{
    const nmo_file_state_t *f = nmo_document_get_file_state(document);
    u32(b, f != NULL);
    if (!f)
        return;
    /* Compression, checksum, section layout and file byte size are not
       structural properties. Chunk metadata/payloads remain exact below. */
    u32(b, f->info.ck_version);
    u32(b, f->info.product_version);
    u32(b, f->info.product_build);
    u32(b, f->manager_data_count);
    for (uint32_t i = 0; i < f->manager_data_count; i++) {
        const nmo_manager_data_t *manager = &f->manager_data[i];
        const nmo_chunk_t *payload = manager->chunk;
        guid(b, manager->guid);
        nmo_chunk_t saved;
        if (payload && (manager->flags & NMO_MANAGER_DATA_FLAG_ORIGINAL_NO_FILE)) {
            saved = *payload;
            saved.chunk_options &= ~NMO_CHUNK_OPTION_FILE;
            payload = &saved;
        }
        chunk(b, payload, 0, false);
    }
    /* The exterior projection excludes the dependency envelope. Full afterimage
       comparison independently derives and checks its exact ordered contents. */
    if (projection)
        u32(b, 0);
    else if (!derive) {
        u32(b, f->plugin_dep_count);
        for (uint32_t i = 0; i < f->plugin_dep_count; i++) {
            guid(b, f->plugin_deps[i].guid);
            u32(b, f->plugin_deps[i].category);
            u32(b, f->plugin_deps[i].version);
        }
    } else {
        const nmo_object_repository_t *repo = nmo_document_get_repository(document);
        const nmo_behavior_registry_t *registry =
            nmo_context_get_bb_registry(nmo_document_get_context(document));
        size_t cap = f->plugin_dep_count + 2 * count;
        nmo_guid_t *protos = calloc(count ? count : 1, sizeof(*protos)),
                   *plugins = calloc(count ? count : 1, sizeof(*plugins));
        nmo_plugin_dep_t *all = calloc(cap ? cap : 1, sizeof(*all));
        if (!protos || !plugins || !all) {
            free(protos);
            free(plugins);
            free(all);
            b->failed = true;
            return;
        }
        size_t np = 0, nd = 0, n = 0;
        for (size_t i = 0; i < count; i++) {
            nmo_object_t *o = nmo_object_repository_find_by_id(repo, order[i]);
            if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state)
                continue;
            const nmo_behavior_state_t *v = o->state;
            if (!(v->flags & CKBEHAVIOR_BUILDINGBLOCK) || nmo_guid_is_null(v->block_guid))
                continue;
            bool seen = false;
            for (size_t j = 0; j < np; j++)
                seen |= nmo_guid_equals(protos[j], v->block_guid);
            if (!seen)
                protos[np++] = v->block_guid;
            const nmo_behavior_proto_t *p = nmo_behavior_registry_find(registry, v->block_guid);
            if (!p || nmo_guid_is_null(p->plugin_guid))
                continue;
            seen = false;
            for (size_t j = 0; j < nd; j++)
                seen |= nmo_guid_equals(plugins[j], p->plugin_guid);
            if (!seen)
                plugins[nd++] = p->plugin_guid;
        }
        for (uint32_t i = 0; i < f->plugin_dep_count; i++) {
            nmo_plugin_dep_t v = f->plugin_deps[i];
            bool keep = true;
            if (v.category == NMO_PLUGIN_BEHAVIOR_DLL &&
                nmo_behavior_registry_find(registry, v.guid)) {
                keep = false;
                for (size_t j = 0; j < np; j++)
                    keep |= nmo_guid_equals(protos[j], v.guid);
            }
            if (keep)
                all[n++] = v;
        }
        for (size_t lane = 0; lane < 2; lane++)
            for (size_t i = 0; i < (lane ? np : nd); i++) {
                nmo_guid_t g = lane ? protos[i] : plugins[i];
                bool seen = false;
                for (size_t j = 0; j < n; j++)
                    seen |= all[j].category == NMO_PLUGIN_BEHAVIOR_DLL &&
                            nmo_guid_equals(all[j].guid, g);
                if (!seen)
                    all[n++] = (nmo_plugin_dep_t){g, NMO_PLUGIN_BEHAVIOR_DLL, 0};
            }
        u32(b, (uint32_t)n);
        /* Header 1 groups dependencies by first category occurrence. A
         * newly needed prototype goes in its category, ahead of later
         * categories even though it was discovered last. */
        for (size_t i = 0; i < n; i++) {
            size_t first = 0;
            while (first < i && all[first].category != all[i].category)
                first++;
            if (first != i)
                continue;
            for (size_t j = i; j < n; j++) {
                if (all[j].category != all[i].category)
                    continue;
                guid(b, all[j].guid);
                u32(b, all[j].category);
                u32(b, all[j].version);
            }
        }
        free(protos);
        free(plugins);
        free(all);
    }
    uint32_t included_count = 0;
    nmo_included_file_t *files = nmo_document_get_included_files(document, &included_count);
    u32(b, included_count);
    for (uint32_t i = 0; i < included_count; i++) {
        blob(b, files[i].name, files[i].name ? strlen(files[i].name) : 0);
        blob(b, files[i].data, files[i].size);
        u32(b, (uint32_t)files[i].owner_ids.count);
        for (size_t j = 0; j < files[i].owner_ids.count; j++)
            u32(b, nmf_file_id(nmo_document_get_repository(document),
                                ((nmo_object_id_t *)files[i].owner_ids.data)[j]));
    }
}
static nmo_status_t capture(nmo_document_t *document, const nmo_id_remap_t *map,
                            const nmo_object_id_t *order, size_t count, bool native,
                            bool projection, const char *const *slot_names, nmf_libnmo_snapshot_t **out)
{
    if (!document || !out)
        return NMO_ERR_INVALID_ARGUMENT;
    *out = NULL;
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    NMO_RETURN_IF_ERROR(nmf_prepare_interfaces(repo));
    nmf_libnmo_snapshot_t *s = calloc(1, sizeof(*s));
    nmo_arena_t *arena = nmo_arena_create(NULL, 65536), *map_arena = nmo_arena_create(NULL, 65536);
    nmo_status_t status = NMO_ERR_NOMEM;
    nmo_id_remap_t *remap = NULL;
    nmf_buffer_t record = {0};
    if (!s || !arena || !map_arena)
        goto done;
    size_t object_count = order ? count : nmo_object_repository_get_count(repo);
    s->snapshot = nmf_snapshot_reserve(object_count + 1);
    if (object_count)
        s->runtime_ids = calloc(object_count, sizeof(*s->runtime_ids));
    if (!s->snapshot || (object_count && !s->runtime_ids))
        goto done;
    if (!map && native && order) {
        remap = nmo_id_remap_create(map_arena);
        status = remap ? NMO_OK : NMO_ERR_NOMEM;
        for (size_t i = 0; status == NMO_OK && i < count; ++i) {
            nmo_object_t *o = nmo_object_repository_find_by_id(repo, order[i]);
            status = o && o->file_id ? nmo_id_remap_add(remap, o->id, o->file_id)
                                     : NMO_ERR_INVALID_STATE;
        }
    } else if (!map)
        status = nmf_file_remap(document, map_arena, &remap);
    else {
        remap = (nmo_id_remap_t *)map;
        status = NMO_OK;
    }
    if (status != NMO_OK)
        goto done;
    file_state(&record, document, native && map && order, projection, order, count);
    if (!nmf_snapshot_take_record(s->snapshot, 0, &record)) {
        status = NMO_ERR_INVALID_STATE;
        goto done;
    }
    for (size_t i = 0; i < object_count; i++) {
        nmo_object_t *o = order ? nmo_object_repository_find_by_id(repo, order[i])
                                : nmo_object_repository_get_by_index(repo, i);
        if (!o) {
            status = NMO_ERR_INVALID_STATE;
            goto done;
        }
        s->runtime_ids[i] = o->id;
        const uint32_t file_id = mapped_id(repo, remap, o->id);
        u32(&record, file_id);
        u32(&record, o->class_id);
        u32(&record, o->flags);
        u32(&record, o->save_flags);
        guid(&record, o->type_guid);
        const char *name = native && !o->file_id && o->name && !o->name[0] ? NULL : o->name;
        if (slot_names && slot_names[i])
            name = slot_names[i];
        u32(&record, name != NULL);
        blob(&record, name, name ? strlen(name) : 0);
        if (!native)
            chunk(&record, o->chunk, 0, false);
        u32(&record, o->state != NULL);
        nmo_chunk_t *current = NULL;
        status = nmf_state_chunk(document, o, arena, remap, &current);
        if (status != NMO_OK) {
            nmf_error(NULL, status,
                       "E_FLOW_ORACLE: file_id=%u class=%u cannot capture native state (status %d)",
                       o->file_id, o->class_id, status);
            goto done;
        }
        if (native && current) {
            current->class_id = o->class_id;
            current->chunk_class_id = 0;
            current->chunk_version = 0;
            current->data_version = 0;
        }

        chunk(&record, current, 0, native && o->class_id == NMO_CID_LEVEL);
        supplemental(&record, repo, remap, o, native);
        if (!nmf_snapshot_take_record(s->snapshot, file_id, &record)) {
            status = NMO_ERR_INVALID_STATE;
            goto done;
        }
        nmo_arena_reset(arena);
    }
    *out = s;
    s = NULL;
    status = NMO_OK;
done:
    free(record.data);
    nmo_arena_destroy(arena);
    nmo_arena_destroy(map_arena);
    nmf_libnmo_snapshot_destroy(s);
    return status;
}
nmo_status_t nmf_libnmo_snapshot_capture(nmo_document_t *document, nmf_libnmo_snapshot_t **out)
{
    return capture(document, NULL, NULL, 0, false, false, NULL, out);
}
nmo_status_t nmf_snapshot_native(nmo_document_t *document, const nmo_id_remap_t *map,
                                  const nmo_object_id_t *order, size_t count,
                                  nmf_libnmo_snapshot_t **out)
{
    return capture(document, map, order, count, true, false, NULL, out);
}
nmo_status_t nmf_snapshot_lift(nmo_document_t *document, const nmo_id_remap_t *map,
                               const nmo_object_id_t *order, size_t count,
                               const char *const *slot_names, nmf_libnmo_snapshot_t **out)
{
    return capture(document, map, order, count, true, false, slot_names, out);
}
nmo_status_t nmf_snapshot_projection(nmo_document_t *document, const nmo_id_remap_t *map,
                                      const nmo_object_id_t *order, size_t count,
                                      nmf_libnmo_snapshot_t **out)
{
    return capture(document, map, order, count, true, true, NULL, out);
}
nmo_status_t nmf_snapshot_compare(const nmf_libnmo_snapshot_t *a, const nmf_libnmo_snapshot_t *b,
                                  nmf_report_t *r)
{
    if (!a || !b)
        return NMO_ERR_INVALID_ARGUMENT;
    const nmf_snapshot_difference_t diff = nmf_compare_snapshots(a->snapshot, b->snapshot);
    return nmf_report_snapshot_difference(&diff, r);
}

nmo_status_t nmf_report_snapshot_difference(const nmf_snapshot_difference_t *diff, nmf_report_t *r)
{
    if (r) {
        nmf_report_clear_diagnostic(r);
        r->differences = diff->count;
        r->file_id = diff->file_id;
    }
    if (diff->expected_records != diff->observed_records)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_ORACLE: object count %zu != %zu",
                          diff->expected_records - 1, diff->observed_records - 1);
    if (!diff->count)
        return NMO_OK;
    return nmf_error(
        r, NMO_ERR_INVALID_STATE,
        "E_FLOW_ORACLE: %zu differing records; file_id=%u, ordinal=%zu, byte=%zu (%u/%u, size "
        "%zu/%zu)",
        diff->count, diff->file_id, diff->ordinal, diff->offset, diff->expected_byte,
        diff->observed_byte, diff->expected_size, diff->observed_size);
}

nmo_status_t nmf_libnmo_snapshot_compare(const nmf_libnmo_snapshot_t *a, const nmf_libnmo_snapshot_t *b,
                                       nmf_report_t *r)
{
    nmf_report_release(r);
    return nmf_snapshot_compare(a, b, r);
}

void nmf_libnmo_snapshot_destroy(nmf_libnmo_snapshot_t *s)
{
    if (!s)
        return;
    nmf_snapshot_destroy(s->snapshot);
    free(s->runtime_ids);
    free(s);
}
