#include "internal.h"
#include "core/nmo_arena.h"
#include "core/nmo_error.h"
#include "object/nmo_object_system.h"
#include "object/nmo_context.h"
#include "object/nmo_serialize_context.h"
#include "type/nmo_type_query.h"
#include "type/nmo_type_system.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "type/nmo_object_guids.h"
#include "object/nmo_class_ids.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_id_remap.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const nmf_capability_t *nmf_capability(const char *key)
{
    static const nmf_capability_t capabilities[] = {
        {"behavior.native-sync.v1", NMF_CAPABILITY_VERIFIED,
         "Synchronous int/bool graphs with native copies, branches and pulse routing; "
         "closed checked numeric expressions and atomic update captures",
         "test_flow_native_sync independent reference and reloaded graph traces"},
        {"behavior.native-zero-frame.v1", NMF_CAPABILITY_VERIFIED,
         "Queued frames(0) callbacks, exact batch invalidation and cancel; "
         "ordinary native trigger, scalar and Keep Active blocks",
         "test_flow_native_sync independent reference and reloaded graph traces"},
        {"behavior.native-frame.v1", NMF_CAPABILITY_VERIFIED,
         "Native 32-bit active-frame samples, exact integer comparison, and named frame "
         "delays through Counter v2; fewer than 2^32 frame advances between observations",
         "test_flow_native_sync; test_flow_frame_runtime; historical CK2 saved graph replay"},
        {"behavior.native-activity-time.v1", NMF_CAPABILITY_VERIFIED,
         "Native active-time timers with exact accumulation on a 2^-28 ms grid "
         "for durations up to 262144 ms and ordinary scheduled frame visits",
         "test_flow_native_sync; test_flow_frame_runtime; historical CK2 saved graph replay"},
        {"behavior.native-wall.v1", NMF_CAPABILITY_UNSUPPORTED,
         "Requires a graph-readable native monotonic time source that advances during pause",
         "original CK2 Logics pause probe; wall_reference_contract and wall_capability_preflight"},
        {"behavior.native-message.v1", NMF_CAPABILITY_VERIFIED,
         "One-shot waits per scope, type and receiver with lifecycle cleanup. Concurrent "
         "delivery keys use explicit event order or the libnmo-message-v1 inbox.",
         "nmf_file_registered, nmf_file_targets and nmf_file_managed_messages"},
        {"behavior.native-all.v1", NMF_CAPABILITY_VERIFIED,
         "Independent lifecycle-scoped pulse joins with clear-before-dispatch semantics",
         "test_flow_native_sync; test_flow_reception_runtime; historical CK2 saved graph replay"},
        {"behavior.native-any.v1", NMF_CAPABILITY_VERIFIED,
         "One dispatch per visit with any listed input pulse; module and state scope with "
         "stop and transition invalidation",
         "test_flow_native_sync, test_flow_reception_runtime, test_cli_flow_patch, "
         "historical CK2 saved graph replay"},
        {"behavior.native-fsm.v1", NMF_CAPABILITY_VERIFIED,
         "Native state transitions, scoped enter and exit, and exact invalidation of state "
         "events and timers, including same-state reentry",
         "test_flow_native_sync, test_flow_reception_runtime, test_cli_flow_patch, "
         "historical CK2 saved graph replay"},
        {"behavior.native-edge.v1", NMF_CAPABILITY_VERIFIED,
         "Frame-sampled bool rise/fall and bool, int or time change; activation-scoped "
         "baselines and capture before callback dispatch",
         "test_flow_native_sync, test_flow_edge_runtime, test_cli_flow_patch, "
         "historical CK2 saved graph replay"},
        {"behavior.nmo-ext.sync.v3", NMF_CAPABILITY_VERIFIED,
         "Checked saved int DataArray cell effects and private synchronous Nop and Check Int "
         "calls with named scalar snapshots on libnmo",
         "nmf_core_scenarios and nmf_file_engine including reloaded graph traces"},
        {"behavior.nmo-ext.wall.v1", NMF_CAPABILITY_VERIFIED,
         "Native wall timers using libnmo's monotonic clock with nanosecond deadlines "
         "and one sample per access after ordinary handlers",
         "nmf_file_engine pause, reloaded graph traces and reference comparison; nmf_file_regions patch replay"},
        {"behavior.nmo-ext.entity.v1", NMF_CAPABILITY_VERIFIED,
         "Saved Entity3D bindings, weak identity checks, world-space Translate and Set Position, "
         "vec3 storage and timer captures, and directed waits on libnmo",
         "nmf_file_engine reloaded entity, timer and message traces"},
        {"structure.raw.v1", NMF_CAPABILITY_VERIFIED,
         "Exact schema-1 base assertions; original file IDs and object membership",
         "test_flow; test_cli_flow"},
        {"structure.oracle.v1", NMF_CAPABILITY_VERIFIED,
         "Native built-in schema state plus exact original chunks, ordered file identities",
         "test_flow.independent_native_oracle_detects_mutations; test_cli_flow"},
        {"structure.overlay", NMF_CAPABILITY_UNSUPPORTED,
         "General overlays/replay unavailable; use the bounded bridge.v1 subset", NULL},
        {"structure.overlay.bridge.v1", NMF_CAPABILITY_VERIFIED,
         "One zero-delay edge replaced by one graph/one native Nop; exact catalog, base and "
         "outside-region audit; unique root-body routes use structure.layout.bridge.v1; finite "
         "schedule certificates use schedule.finite-nop-entry.v1",
         "test_flow; test_cli_flow"},
        {"structure.layout.bridge.v1", NMF_CAPABILITY_VERIFIED,
         "One unique root-body control route; preserve endpoints/highlight/bend bits and order; "
         "split at median bend (straight routes use node-origin midpoint); append explicit "
         "graph/Nop layout; all other layout is asserted unchanged",
         "test_flow_layout; test_cli_flow"},
        {"structure.value.int-bool.v1", NMF_CAPABILITY_VERIFIED,
         "One four-byte int/bool Local buffer; no settings/Myself/residue or type/storage edits; "
         "other fields assert the base",
         "test_flow; test_cli_flow"},
        {"schedule.finite-nop-entry.v1", NMF_CAPABILITY_VERIFIED,
         "Offline scheduler rules only: fresh Source entry, direct-child pending states, idle "
         "descendants; acyclic zero-delay one-in/one-out native Nops/graphs without data effects; "
         "up to six direct children exhaustive, larger closures unknown; saved per-graph budget "
         "with no runtime override; no Player/CK2 compatibility claim",
         "test_flow_schedule (independent engine traces); test_cli_flow"},
        {"syntax.type-name.v1", NMF_CAPABILITY_VERIFIED,
         "Ordinary qualified prototype names with a quoted catalog leaf; bare names and "
         "virtools-qualified native types bind in this profile; other namespaces fail at binding",
         "test_flow.overlay_format_and_edit_delta_save_guards; test_cli_flow_managed"},
        {"schedule.finite-nop-set.v2", NMF_CAPABILITY_VERIFIED,
         "Actual merged before/after documents; common direct children enumerate three pending "
         "states with any affected source input active; private children and descendants idle; "
         "at most six common direct children exhaustive; merged budget checked before publish",
         "test_flow_schedule; test_cli_flow_regions"},
        {"structure.module.static.v1", NMF_CAPABILITY_VERIFIED,
         "Managed original-anchor pulse graphs: named int32/bool/str template parameters, "
         "defaults, lexical constants/arrays, independent nested module instances and exact Nop "
         "objects; no recursive instantiation, runtime storage or new script roots",
         "test_cli_flow_templates; test_flow_schedule template entry/independent engine"},
        {"structure.import.local.v1", NMF_CAPABILITY_VERIFIED,
         "Managed overlays can instantiate modules from local library files through explicit "
         "aliases. File lexical scopes and bounded dependencies resolve before edit. Committed "
         "generations replay expanded regions without library files",
         "test_cli_flow_imports"},
        {"structure.generate.static.v1", NMF_CAPABILITY_VERIFIED,
         "Finite signed int32 half-open/closed ranges with nonzero static step; hygienic indexed "
         "paths, zero runtime steps; selected generator shrink restores original boundaries, "
         "omission retains regions and returning indices reuse their reserved roles",
         "test_cli_flow_templates"},
        {"structure.region.graph.v49", NMF_CAPABILITY_VERIFIED,
         "Up to 64 regions and 8192 cumulative roles, with stable file identities and "
         "positions. Deletion restores the original delays and route. Verification checks "
         "the full saved document and the exterior of edited regions.",
         "nmf_file_regions; nmf_file_managed_scenarios"},
        {"structure.native.parameters.v4", NMF_CAPABILITY_VERIFIED,
         "Frozen non-targetable native catalog signatures, typed input/output parameters, "
         "buffer/null-object locals and settings; exact direct/shared/output destinations; "
         "no manager creation, load callbacks or runtime behavior equivalence claim",
         "test_cli_flow_native; saved native afterimage and exterior oracle"},
        {"structure.storage.v5", NMF_CAPABILITY_VERIFIED,
         "Targetable catalog slots, typed origin object references, immutable Message/Attribute "
         "bindings, dynamic buffers, reference-free SubChunk literals and deep origin value "
         "copies; "
         "stable roles, exact exterior/layout and saved native afterimage; behavior remains "
         "unverified",
         "test_cli_flow_storage; test_flow_artifacts native storage probes"},
        {"artifacts.manifest.v2", NMF_CAPABILITY_VERIFIED,
         "POSIX directory fsync/atomic rename; locked graph/map/origin generation with one "
         "commit pointer and an optional patch. Recovery refuses unknown user edits",
         "test_flow_artifacts; test_cli_flow_managed publication error/process-crash matrix"},
        {"structure.patch.v2", NMF_CAPABILITY_VERIFIED,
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
static void reset_diagnostic(nmf_report_t *r)
{
    r->detail = r->path = NULL;
    r->line = r->column = r->end_line = r->end_column = 0;
}

void nmf_report_clear_diagnostic(nmf_report_t *r)
{
    if (!r)
        return;
    nmf_free(r->detail);
    nmf_free(r->path);
    reset_diagnostic(r);
}

void nmf_report_clear_data_cycles(nmf_report_t *r)
{
    for (size_t i = 0; i < r->data_cycle_count; i++)
        free(r->data_cycles[i].file_ids);
    free(r->data_cycles);
    r->data_cycles = NULL;
    r->data_cycle_count = 0;
}

void nmf_report_clear_control_cycles(nmf_report_t *r)
{
    for (size_t i = 0; i < r->control_cycle_count; i++)
        free(r->control_cycles[i].file_ids);
    free(r->control_cycles);
    r->control_cycles = NULL;
    r->control_cycle_count = 0;
}

void nmf_report_release(nmf_report_t *r)
{
    if (r) {
        nmf_report_clear_diagnostic(r);
        nmf_report_clear_data_cycles(r);
        nmf_report_clear_control_cycles(r);
        *r = (nmf_report_t){0};
    }
}

bool nmf_report_has_diagnostic(const nmf_report_t *r)
{
    return r && (r->detail || r->path || r->line);
}

void nmf_report_forward(nmf_report_t *to, nmf_report_t *from)
{
    if (!to || !nmf_report_has_diagnostic(from))
        return;
    nmf_report_clear_diagnostic(to);
    to->detail = from->detail;
    to->path = from->path;
    to->line = from->line;
    to->column = from->column;
    to->end_line = from->end_line;
    to->end_column = from->end_column;
    reset_diagnostic(from);
}

void nmf_report_take(nmf_report_t *to, nmf_report_t *from)
{
    nmf_report_release(to);
    *to = *from;
    reset_diagnostic(from);
    from->data_cycles = NULL;
    from->data_cycle_count = 0;
    from->control_cycles = NULL;
    from->control_cycle_count = 0;
}

nmo_status_t nmf_error(nmf_report_t *r, nmo_status_t code, const char *fmt, ...)
{
    const char *message = nmo_error_string(code);
    if (r) {
        va_list ap;
        va_start(ap, fmt);
        char *detail = nmf_vformat(fmt, ap, NULL);
        va_end(ap);
        nmf_report_clear_diagnostic(r);
        r->detail = detail;
        if (detail)
            message = detail;
    }
    nmo_last_error_setf((nmo_error_code_t)code, NMO_SEVERITY_ERROR, __FILE__, __LINE__, "%s",
                        message);
    return code;
}
uint32_t nmf_file_id(const nmo_object_repository_t *repo, nmo_object_id_t id)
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
/* A Collection read from a file keeps the chunk CK2 saves, whose sequence
 * holds the places of its objects in the file's object table and records
 * none of its own; `out` becomes the chunk libnmo makes of the same objects
 * for a new parameter. A place is read in the repository's order: a loaded
 * document keeps its file's order there, and libnmo saves the kept chunk
 * unchanged with the objects in that same order, so this is the object a
 * reload of the saved document reads. */
static nmo_status_t runtime_collection(const nmo_object_repository_t *repo, const nmo_chunk_t *saved,
                                       nmo_arena_t *arena, nmo_chunk_t **out)
{
    *out = NULL;
    nmo_chunk_t *c = nmo_chunk_clone(saved, arena);
    if (!c)
        return NMO_ERR_NOMEM;
    nmo_status_t status = nmo_chunk_start_read(c);
    if (status == NMO_OK)
        status = nmo_chunk_seek_identifier(c, CK_PARAM_OBJARRAY_ID);
    uint32_t count = 0;
    if (status == NMO_OK)
        status = nmo_chunk_read_dword(c, &count);
    if (status == NMO_OK && count > nmo_chunk_identifier_remaining_dwords(c))
        status = NMO_ERR_CORRUPT;
    size_t objects = nmo_object_repository_get_count(repo);
    nmo_object_id_t *ids =
        status == NMO_OK ? nmo_arena_alloc(arena, (count ? count : 1) * sizeof(*ids),
                                           _Alignof(nmo_object_id_t))
                         : NULL;
    if (status == NMO_OK && !ids)
        status = NMO_ERR_NOMEM;
    for (uint32_t i = 0; status == NMO_OK && i < count; i++) {
        uint32_t place = 0;
        status = nmo_chunk_read_dword(c, &place);
        nmo_object_t *item = status == NMO_OK && place < objects
                                 ? nmo_object_repository_get_by_index(repo, place)
                                 : NULL;
        if (status == NMO_OK && place != UINT32_MAX && !item)
            status = NMO_ERR_NOT_SUPPORTED;
        if (status == NMO_OK)
            ids[i] = item ? item->id : NMO_OBJECT_ID_NONE;
    }
    nmo_parameter_state_t made = {0};
    if (status == NMO_OK)
        status = nmo_parameter_set_object_array(&made, arena, ids, count);
    if (status == NMO_OK)
        *out = made.subchunk;
    return status;
}
nmo_status_t nmf_state_chunk(nmo_document_t *document, nmo_object_t *o, nmo_arena_t *arena,
                              const nmo_id_remap_t *remap, nmo_chunk_t **out)
{
    nmo_context_t *ctx = nmo_document_get_context(document);
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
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
    *file = (nmo_chunk_file_context_t){
        .runtime_to_file = remap,
        .ref_tokens = nmo_object_repository_ref_tokens((nmo_object_repository_t *)repo)};
    nmo_chunk_set_file_context(c, file);
    nmo_status_t status = nmo_chunk_start_write(c);
    if (status != NMO_OK)
        return status;
    nmo_serialize_context_t ser =
        nmo_serialize_context_create(arena, (void *)repo, NMO_SERIALIZE_FLAG_FILE_MODE, 0);
    ser.type_registry = types;
    /* A loaded Collection is compared as a new one of the same objects: its
     * chunk stands in for the saved one while the state is written. */
    nmo_parameter_state_t *p = nmo_parameter_get_mutable_state(o);
    nmo_chunk_t *saved = p && p->mode == CKPARAM_MODE_SUBCHUNK && p->subchunk &&
                                 nmo_guid_equals(p->type_guid, CKPGUID_OBJECTARRAY) &&
                                 (p->subchunk->chunk_options & NMO_CHUNK_OPTION_FILE)
                             ? p->subchunk
                             : NULL;
    if (saved) {
        status = runtime_collection(repo, saved, arena, &p->subchunk);
        if (status != NMO_OK) {
            p->subchunk = saved;
            return status;
        }
    }
    status = type->vtable->serialize(o->state, c, type, &ser);
    if (saved)
        p->subchunk = saved;
    if (status == NMO_OK)
        nmo_chunk_close(c);
    return status;
}
nmo_status_t nmf_file_remap(nmo_document_t *document, nmo_arena_t *arena, nmo_id_remap_t **out)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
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
nmo_status_t nmf_prepare_interfaces(const nmo_object_repository_t *repo)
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
    nmo_status_t status = nmo_behavior_parse_all_interfaces((nmo_object_repository_t *)repo, NULL);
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
