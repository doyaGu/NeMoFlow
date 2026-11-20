#include "nemoflow_internal.h"
#include "core/nmo_arena.h"
#include "core/nmo_error.h"
#include "io/nmo_io_file.h"
#include "io/nmo_txn.h"
#include "object/nmo_object_system.h"
#include "object/nmo_context.h"
#include "object/nmo_serialize_context.h"
#include "type/nmo_type_query.h"
#include "type/nmo_type_system.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/nmo_class_ids.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_id_remap.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void nmo_flow_free(void *p)
{
    free(p);
}
const nmo_flow_capability_t *nmo_flow_capability(const char *key)
{
    static const nmo_flow_capability_t capabilities[] = {
        {"behavior.native-sync.v1", NMO_FLOW_VERIFIED,
         "Synchronous int/bool graphs with native copies, branches and pulse routing; "
         "closed checked numeric expressions and atomic update captures",
         "test_flow_native_sync independent reference and reloaded graph traces"},
        {"behavior.native-zero-frame.v1", NMO_FLOW_VERIFIED,
         "Queued frames(0) callbacks, exact batch invalidation and cancel; "
         "ordinary native trigger, scalar and Keep Active blocks",
         "test_flow_native_sync independent reference and reloaded graph traces"},
        {"behavior.native-frame.v1", NMO_FLOW_VERIFIED,
         "Native 32-bit active-frame samples, exact integer comparison, and named frame "
         "delays through Counter v2; fewer than 2^32 frame advances between observations",
         "test_flow_native_sync; test_flow_frame_runtime; historical CK2 saved graph replay"},
        {"behavior.native-activity-time.v1", NMO_FLOW_VERIFIED,
         "Native active-time timers with exact accumulation on a 2^-28 ms grid "
         "for durations up to 262144 ms and ordinary scheduled frame visits",
         "test_flow_native_sync; test_flow_frame_runtime; historical CK2 saved graph replay"},
        {"behavior.native-wall.v1", NMO_FLOW_UNSUPPORTED,
         "Requires a graph-readable native monotonic time source that advances during pause",
         "original CK2 Logics pause probe; wall_reference_contract and wall_capability_preflight"},
        {"behavior.native-message.v1", NMO_FLOW_VERIFIED,
         "One saved message type and target per module with one-shot native Wait Message "
         "and lifecycle cleanup. Handlers for that subscription run in declaration order",
         "test_flow_native_sync; test_flow_reception_runtime; historical CK2 saved graph replay"},
        {"behavior.native-all.v1", NMO_FLOW_VERIFIED,
         "Independent lifecycle-scoped pulse joins with clear-before-dispatch semantics",
         "test_flow_native_sync; test_flow_reception_runtime; historical CK2 saved graph replay"},
        {"behavior.native-any.v1", NMO_FLOW_VERIFIED,
         "One dispatch per visit with any listed input pulse; module and state scope with "
         "stop and transition invalidation",
         "test_flow_native_sync, test_flow_reception_runtime, test_cli_flow_patch, "
         "historical CK2 saved graph replay"},
        {"behavior.native-fsm.v1", NMO_FLOW_VERIFIED,
         "Native state transitions, scoped enter and exit, and exact invalidation of state "
         "events and timers, including same-state reentry",
         "test_flow_native_sync, test_flow_reception_runtime, test_cli_flow_patch, "
         "historical CK2 saved graph replay"},
        {"behavior.native-edge.v1", NMO_FLOW_VERIFIED,
         "Frame-sampled bool rise/fall and bool, int or time change; activation-scoped "
         "baselines and capture before callback dispatch",
         "test_flow_native_sync, test_flow_edge_runtime, test_cli_flow_patch, "
         "historical CK2 saved graph replay"},
        {"structure.raw.v1", NMO_FLOW_VERIFIED,
         "Exact schema-1 base assertions; original file IDs and object membership",
         "test_flow; test_cli_flow"},
        {"structure.oracle.v1", NMO_FLOW_VERIFIED,
         "Native built-in schema state plus exact original chunks, ordered file identities",
         "test_flow.independent_native_oracle_detects_mutations; test_cli_flow"},
        {"structure.overlay", NMO_FLOW_UNSUPPORTED,
         "General overlays/replay unavailable; use the bounded bridge.v1 subset", NULL},
        {"structure.overlay.bridge.v1", NMO_FLOW_VERIFIED,
         "One zero-delay edge replaced by one graph/one native Nop; exact catalog, base and "
         "outside-region audit; unique root-body routes use structure.layout.bridge.v1; finite "
         "schedule certificates use schedule.finite-nop-entry.v1",
         "test_flow; test_cli_flow"},
        {"structure.layout.bridge.v1", NMO_FLOW_VERIFIED,
         "One unique root-body control route; preserve endpoints/highlight/bend bits and order; "
         "split at median bend (straight routes use node-origin midpoint); append explicit "
         "graph/Nop layout; all other layout is asserted unchanged",
         "test_flow_layout; test_cli_flow"},
        {"structure.value.int-bool.v1", NMO_FLOW_VERIFIED,
         "One four-byte int/bool Local buffer; no settings/Myself/residue or type/storage edits; "
         "other fields assert the base",
         "test_flow; test_cli_flow"},
        {"schedule.finite-nop-entry.v1", NMO_FLOW_VERIFIED,
         "Offline scheduler rules only: fresh Source entry, direct-child pending states, idle "
         "descendants; acyclic zero-delay one-in/one-out native Nops/graphs without data effects; "
         "up to six direct children exhaustive, larger closures unknown; saved per-graph budget "
         "with no runtime override; no Player/CK2 compatibility claim",
         "test_flow_schedule (independent engine traces); test_cli_flow"},
        {"syntax.type-name.v1", NMO_FLOW_VERIFIED,
         "Ordinary qualified prototype names with a quoted catalog leaf; bare names and "
         "virtools-qualified native types bind in this profile; other namespaces fail at binding",
         "test_flow.overlay_format_and_edit_delta_save_guards; test_cli_flow_managed"},
        {"structure.region.bridge.v1", NMO_FLOW_VERIFIED,
         "One managed Nop bridge: original-preimage/native-afterimage proof, consumed-anchor "
         "record, saved role file IDs, repeat/omission and label-only updates; no region deletion",
         "test_cli_flow_managed"},
        {"structure.region.set.v2", NMO_FLOW_VERIFIED,
         "Up to 64 original-anchor Nop bridge records across roots; merged create/update/inverse "
         "delete; tombstones reserve stable role IDs; omitted regions and exterior native state/"
         "layout are independently asserted; POSIX managed artifact protocol required",
         "test_cli_flow_regions; test_flow.persistent_role_id_planning"},
        {"schedule.finite-nop-set.v2", NMO_FLOW_VERIFIED,
         "Actual merged before/after documents; common direct children enumerate three pending "
         "states with any affected source input active; private children and descendants idle; "
         "at most six common direct children exhaustive; merged budget checked before publish",
         "test_flow_schedule; test_cli_flow_regions"},
        {"structure.module.static.v1", NMO_FLOW_VERIFIED,
         "Managed original-anchor pulse graphs: named int32/bool/str template parameters, "
         "defaults, lexical constants/arrays, independent nested module instances and exact Nop "
         "objects; no recursive instantiation, runtime storage or new script roots",
         "test_cli_flow_templates; test_flow_schedule template entry/independent engine"},
        {"structure.import.local.v1", NMO_FLOW_VERIFIED,
         "Managed overlays can instantiate modules from local library files through explicit "
         "aliases. File lexical scopes and bounded dependencies resolve before edit. Committed "
         "generations replay expanded regions without library files",
         "test_cli_flow_imports"},
        {"structure.generate.static.v1", NMO_FLOW_VERIFIED,
         "Finite signed int32 half-open/closed ranges with nonzero static step; hygienic indexed "
         "paths, zero runtime steps; selected generator shrink restores original boundaries, "
         "omission retains regions and returning indices reuse their reserved roles",
         "test_cli_flow_templates"},
        {"structure.region.graph.v3", NMO_FLOW_VERIFIED,
         "Dynamic role tombstones and reserved per-region identity slots; legacy seed proof, "
         "native role manifests, saved afterimage and CURRENT-to-target exterior/layout oracle; "
         "1024 cumulative roles per region, 8192 total, 64 region records, POSIX artifacts",
         "test_cli_flow_templates; test_flow_artifacts outside probes"},
        {"structure.native.parameters.v4", NMO_FLOW_VERIFIED,
         "Frozen non-targetable native catalog signatures, typed input/output parameters, "
         "buffer/null-object locals and settings; exact direct/shared/output destinations; "
         "no manager creation, load callbacks or runtime behavior equivalence claim",
         "test_cli_flow_native; saved native afterimage and exterior oracle"},
        {"structure.storage.v5", NMO_FLOW_VERIFIED,
         "Targetable catalog slots, typed origin object references, immutable Message/Attribute "
         "bindings, dynamic buffers, reference-free SubChunk literals and deep origin value "
         "copies; "
         "stable roles, exact exterior/layout and saved native afterimage; behavior remains "
         "unverified",
         "test_cli_flow_storage; test_flow_artifacts native storage probes"},
        {"artifacts.manifest.v1", NMO_FLOW_VERIFIED,
         "POSIX directory fsync/atomic rename; locked graph/map/origin generation with one "
         "commit pointer; default exports only; recovery refuses unknown user edits",
         "test_flow_artifacts; test_cli_flow_managed publication error/process-crash matrix"},
        {"structure.patch.v2", NMO_FLOW_VERIFIED,
         "Resolved region operations bound to exact input graph/map and target graph/ledger; "
         "replay shares the native transaction and oracle; optional patch is a required member "
         "of its committed generation with a recoverable sibling export",
         "test_cli_flow_patch"},
    };
    if (!key)
        return NULL;
    for (size_t i = 0; i < sizeof(capabilities) / sizeof(capabilities[0]); i++)
        if (!strcmp(key, capabilities[i].key))
            return &capabilities[i];
    return NULL;
}
nmo_status_t flow_error(nmo_flow_report_t *r, nmo_status_t code, const char *fmt, ...)
{
    char message[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    if (r)
        snprintf(r->detail, sizeof(r->detail), "%s", message);
    nmo_last_error_setf((nmo_error_code_t)code, NMO_SEVERITY_ERROR, __FILE__, __LINE__, "%s",
                        message);
    return code;
}
nmo_status_t flow_read_limited(const char *path, flow_buffer_t *b, size_t limit)
{
    nmo_io_interface_t *io = nmo_file_io_open(path, NMO_IO_READ);
    if (!io)
        return NMO_ERR_CANT_READ_FILE;
    char block[16384];
    nmo_status_t status = NMO_OK;
    for (;;) {
        size_t n = 0;
        status = nmo_io_read(io, block, sizeof(block), &n);
        if (b->size > limit || n > limit - b->size) {
            status = NMO_ERR_VALIDATION_FAILED;
            break;
        }
        if (n)
            flow_append(b, block, n);
        if (b->failed) {
            status = NMO_ERR_NOMEM;
            break;
        }
        if (status == NMO_ERR_EOF)
            status = NMO_OK;
        if (status != NMO_OK || n == 0)
            break;
    }
    nmo_io_close(io);
    if (status == NMO_OK && !b->data)
        flow_append(b, "", 0);
    return status;
}
nmo_status_t flow_read(const char *path, flow_buffer_t *b)
{
    return flow_read_limited(path, b, SIZE_MAX);
}
nmo_status_t flow_write(const char *path, const void *p, size_t n)
{
    nmo_txn_desc_t desc = {.path = path, .durability = NMO_TXN_FSYNC};
    nmo_txn_handle_t *tx = nmo_txn_open(&desc);
    if (!tx)
        return NMO_ERR_CANT_WRITE_FILE;
    nmo_status_t s = nmo_txn_write(tx, p, n);
    if (s == NMO_OK)
        s = nmo_txn_commit(tx);
    if (s != NMO_OK)
        (void)nmo_txn_rollback(tx);
    nmo_txn_close(tx);
    return s;
}
uint32_t flow_file_id(const nmo_object_repository_t *repo, nmo_object_id_t id)
{
    if (!id || id == NMO_OBJECT_ID_INVALID)
        return id;
    nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
    if (o)
        return o->file_id;
    uint32_t raw = id;
    (void)nmo_object_repository_get_unresolved_ref_raw(repo, id, &raw);
    return raw;
}
yyjson_mut_val *flow_bytes(yyjson_mut_doc *d, const void *p, size_t n)
{
    if (n > (SIZE_MAX - 1) / 2 || (n && !p))
        return NULL;
    char *hex = malloc(n * 2 + 1);
    if (!hex)
        return NULL;
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        unsigned byte = ((const unsigned char *)p)[i];
        hex[i * 2] = digits[byte >> 4];
        hex[i * 2 + 1] = digits[byte & 15];
    }
    hex[n * 2] = 0;
    yyjson_mut_val *v = yyjson_mut_obj(d);
    bool ok = v && yyjson_mut_obj_add_strcpy(d, v, "$bytes", hex);
    free(hex);
    return ok ? v : NULL;
}
yyjson_mut_val *flow_guid(yyjson_mut_doc *d, nmo_guid_t g)
{
    char s[18];
    snprintf(s, sizeof(s), "%08x-%08x", g.d1, g.d2);
    yyjson_mut_val *v = yyjson_mut_obj(d);
    return v && yyjson_mut_obj_add_strcpy(d, v, "$guid", s) ? v : NULL;
}
static yyjson_mut_val *words(yyjson_mut_doc *d, const nmo_chunk_array_t *a)
{
    yyjson_mut_val *v = yyjson_mut_arr(d);
    if (!v || (a->count && !a->data))
        return NULL;
    const uint32_t *p = a->data;
    for (size_t i = 0; i < a->count; i++)
        if (!yyjson_mut_arr_add_uint(d, v, p[i]))
            return NULL;
    return v;
}
yyjson_mut_val *flow_chunk(yyjson_mut_doc *d, const nmo_chunk_t *c, unsigned depth)
{
    if (!c)
        return yyjson_mut_null(d);
    if (depth > 64 || (c->chunks.count && !c->chunks.data))
        return NULL;
    yyjson_mut_val *v = yyjson_mut_obj(d), *children = yyjson_mut_arr(d);
    if (!v || !children)
        return NULL;
    bool ok = yyjson_mut_obj_add_uint(d, v, "class_id", c->class_id) &&
              yyjson_mut_obj_add_uint(d, v, "data_version", c->data_version) &&
              yyjson_mut_obj_add_uint(d, v, "chunk_version", c->chunk_version) &&
              yyjson_mut_obj_add_uint(d, v, "chunk_class_id", c->chunk_class_id) &&
              yyjson_mut_obj_add_uint(
                  d, v, "options",
                  c->chunk_options & ~(NMO_CHUNK_DONTDELETE_PTR | NMO_CHUNK_DONTDELETE_PARSER)) &&
              yyjson_mut_obj_add_val(d, v, "data", words(d, &c->data)) &&
              yyjson_mut_obj_add_val(d, v, "ids", words(d, &c->ids)) &&
              yyjson_mut_obj_add_val(d, v, "chunk_refs", words(d, &c->chunk_refs)) &&
              yyjson_mut_obj_add_val(d, v, "managers", words(d, &c->managers));
    for (size_t i = 0; ok && i < c->chunks.count; i++)
        ok = yyjson_mut_arr_append(children,
                                   flow_chunk(d, ((nmo_chunk_t **)c->chunks.data)[i], depth + 1));
    ok = ok && yyjson_mut_obj_add_val(d, v, "chunks", children);
    return ok ? v : NULL;
}
nmo_status_t flow_state_chunk(nmo_document_t *document, nmo_object_t *o, nmo_arena_t *arena,
                              const nmo_id_remap_t *remap, nmo_chunk_t **out)
{
    nmo_context_t *ctx = nmo_document_get_context(document);
    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    *out = NULL;
    if (!o->state)
        return NMO_OK;
    const nmo_type_registry_t *types = nmo_context_get_type_registry(ctx);
    const nmo_type_descriptor_t *type = nmo_type_query_find_for_object(types, o);
    if (!type || !type->vtable || !type->vtable->serialize)
        return NMO_ERR_NOT_SUPPORTED;
    *out = nmo_chunk_create(arena);
    if (!*out)
        return NMO_ERR_NOMEM;
    nmo_chunk_t *c = *out;
    if (o->chunk) {
        c->class_id = o->chunk->class_id;
        c->chunk_class_id = o->chunk->chunk_class_id;
        c->chunk_version = o->chunk->chunk_version;
        c->data_version = o->chunk->data_version;
    } else {
        c->class_id = o->class_id;
        c->chunk_version = NMO_CHUNK_VERSION4;
        c->data_version = NMO_CHUNK_DATA_VERSION_CURRENT;
    }
    c->chunk_options |= NMO_CHUNK_OPTION_FILE;
    /* Normalize while writing. A post-hoc remap can confuse preserved inline
       subchunks (their encoded layout is deliberately different). */
    nmo_chunk_file_context_t *file =
        nmo_arena_alloc(arena, sizeof(*file), _Alignof(nmo_chunk_file_context_t));
    if (!file)
        return NMO_ERR_NOMEM;
    *file = (nmo_chunk_file_context_t){.runtime_to_file = remap,
                                       .ref_tokens = nmo_object_repository_ref_tokens(repo)};
    nmo_chunk_set_file_context(c, file);
    nmo_status_t status = nmo_chunk_start_write(c);
    if (status != NMO_OK)
        return status;
    nmo_serialize_context_t ser =
        nmo_serialize_context_create(arena, repo, NMO_SERIALIZE_FLAG_FILE_MODE, 0);
    ser.type_registry = types;
    status = type->vtable->serialize(o->state, c, type, &ser);
    if (status == NMO_OK)
        nmo_chunk_close(c);
    return status;
}
nmo_status_t flow_file_remap(nmo_document_t *document, nmo_arena_t *arena, nmo_id_remap_t **out)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_id_remap_t *remap = nmo_id_remap_create(arena);
    if (!remap)
        return NMO_ERR_NOMEM;
    size_t count = nmo_object_repository_get_count(repo);
    for (size_t i = 0; i < count; i++) {
        nmo_object_t *item = nmo_object_repository_get_by_index(repo, i);
        if (!item || !item->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        nmo_status_t status = nmo_id_remap_add(remap, item->id, item->file_id);
        if (status != NMO_OK)
            return status;
    }
    *out = remap;
    return NMO_OK;
}
nmo_status_t flow_prepare_interfaces(nmo_object_repository_t *repo)
{
    size_t count = nmo_object_repository_get_count(repo);
    nmo_chunk_t **kept = calloc(count ? count : 1, sizeof(*kept));
    if (!kept)
        return NMO_ERR_NOMEM;
    /* The public batch parser also reparses cached layouts. Hide those
       inputs briefly so inspecting a document never discards edited layout
       state. The caller owns/synchronizes the document for this operation. */
    for (size_t i = 0; i < count; i++) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state)
            continue;
        nmo_behavior_state_t *s = o->state;
        if (s->interface_data) {
            kept[i] = s->interface_chunk;
            s->interface_chunk = NULL;
        }
    }
    nmo_status_t status = nmo_behavior_parse_all_interfaces(repo, NULL);
    for (size_t i = 0; i < count; i++)
        if (kept[i]) {
            nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
            ((nmo_behavior_state_t *)o->state)->interface_chunk = kept[i];
        }
    free(kept);
    /* Unparseable payloads remain exact raw records. Allocation failures
       are not evidence that a layout is opaque. */
    return status == NMO_ERR_NOMEM || status == NMO_ERR_INTERNAL ? status : NMO_OK;
}
