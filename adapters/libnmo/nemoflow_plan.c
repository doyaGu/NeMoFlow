#include "nemoflow_internal.h"
#include "nemoflow_import.h"
#include "nemoflow_rtl.h"
#include "behavior/nmo_script_model.h"
#include "runtime/nmo_workspace.h"
#include "object/nmo_context.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_manager_guids.h"
#include "object/nmo_deserialize_context.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_messagemanager_schemas.h"
#include "extension/nmo_behavior_registry.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_data.h"
#include "format/nmo_interface_edit.h"
#include "document/nmo_document_file_state.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>

static const nmo_guid_t nop = NMO_GUID_INIT(0x302561C4, 0x0D282980);
static yyjson_mut_val *get(yyjson_mut_val *v, const char *key)
{
    return yyjson_mut_obj_get(v, key);
}
static const char *str(yyjson_mut_val *v, const char *key)
{
    return yyjson_mut_get_str(get(v, key));
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static bool is(yyjson_mut_val *v, const char *key, const char *s)
{
    return eq(str(v, key), s);
}
static yyjson_mut_val *at(yyjson_mut_val *v, size_t i)
{
    return yyjson_mut_arr_get(v, i);
}
static yyjson_mut_val *args(yyjson_mut_val *v, const char *name, size_t n)
{
    yyjson_mut_val *a = get(v, "args");
    return is(v, "name", name) && yyjson_mut_arr_size(a) == n ? a : NULL;
}
static nmo_object_t *by_file(nmo_object_repository_t *repo, uint32_t id)
{
    nmo_object_t *o = nmo_object_repository_find_by_file_id(repo, id);
    return o && o->file_id == id ? o : NULL;
}
static bool endpoint(yyjson_mut_val *v, const char *name, const char *port, const char *label)
{
    if (!is(v, "name", name))
        return false;
    if (!port)
        return yyjson_mut_obj_size(v) == 1;
    if (!is(v, "port", port) || yyjson_mut_obj_size(v) != 3)
        return false;
    yyjson_mut_val *index = get(v, "index");
    return label ? eq(yyjson_mut_get_str(index), label)
                 : yyjson_mut_is_uint(index) && yyjson_mut_get_uint(index) == 0;
}
static bool connection(yyjson_mut_val *v, const char *from, const char *fp, const char *fl,
                       const char *to, const char *tp, const char *tl)
{
    return is(v, "kind", "connect") && endpoint(get(v, "from"), from, fp, fl) &&
           endpoint(get(v, "to"), to, tp, tl);
}
static nmo_object_t *bind_path(nmo_object_repository_t *repo, const nmo_behavior_state_t *root,
                               yyjson_mut_val *v, const char *sha, yyjson_mut_val *attrs)
{
    yyjson_mut_val *a = args(v, "path", 1);
    const char *name = yyjson_mut_get_str(at(a, 0));
    yyjson_mut_val *f = args(v, "file_id", 1);
    uint32_t id = f ? (uint32_t)yyjson_mut_get_uint(at(f, 0)) : 0;
    /* A file identity is meaningful only with a matching base digest. */
    if (f && (!yyjson_mut_is_uint(at(f, 0)) || !is(attrs, "base_sha256", sha)))
        return NULL;
    nmo_object_t *found = NULL;
    for (size_t i = 0; i < root->sub_behaviors.count; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(&root->sub_behaviors, i));
        if (o && ((name && eq(o->name, name)) || (f && id && o->file_id == id))) {
            if (found)
                return NULL;
            found = o;
        }
    }
    return found;
}
nmo_status_t flow_validate_read_ref(nmo_workspace_t *w, uint32_t owner, const char *sha,
                                    yyjson_mut_val *attrs, yyjson_mut_val *v, nmo_flow_report_t *r)
{
    const char *q = str(v, "qualifier");
    if (q && !eq(q, "virtools"))
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_TYPE_NAMESPACE: namespace '%s' is not available in this profile",
                          q);
    nmo_document_t *doc = nmo_workspace_get_document(w);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = by_file(repo, owner);
    nmo_object_t *o =
        root && root->state ? bind_path(repo, root->state, get(v, "value"), sha, attrs) : NULL;
    if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state)
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_BINDING: unique direct-child ref required");
    nmo_behavior_state_t *state = o->state;
    if (is(v, "type", "graph") && !(state->flags & CKBEHAVIOR_BUILDINGBLOCK))
        return NMO_OK;
    const nmo_behavior_proto_t *p = nmo_behavior_registry_find(
        nmo_context_get_bb_registry(nmo_document_get_context(doc)), state->block_guid);
    if (is(v, "type", "node") && (state->flags & CKBEHAVIOR_BUILDINGBLOCK) && p &&
        eq(p->name, str(v, "prototype")) && p->version == state->block_version)
        return NMO_OK;
    return flow_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_CAPABILITY: ref type/catalog mismatch");
}
static nmo_object_t *bind_port(nmo_object_repository_t *repo, nmo_object_t *node, bool out,
                               yyjson_mut_val *ep)
{
    if (!node || node->class_id != NMO_CID_BEHAVIOR || !node->state || !get(ep, "port"))
        return NULL;
    nmo_behavior_state_t *s = node->state;
    nmo_array_t *lane = out ? &s->outputs : &s->inputs;
    yyjson_mut_val *index = get(ep, "index");
    if (!is(ep, "port", out ? "out" : "in"))
        return NULL;
    nmo_object_t *found = NULL;
    for (size_t i = 0; i < lane->count; ++i) {
        nmo_object_t *o =
            nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, i));
        if (o && ((yyjson_mut_is_uint(index) && yyjson_mut_get_uint(index) == i) ||
                  eq(o->name, yyjson_mut_get_str(index)))) {
            if (found)
                return NULL;
            found = o;
        }
    }
    return found;
}
static bool opaque_may_reference(const nmo_chunk_t *c, uint32_t id, uint32_t index, unsigned depth)
{
    if (!c)
        return false;
    if (depth > 64 || (c->data.count && !c->data.data) || (c->chunks.count && !c->chunks.data))
        return true;
    const uint32_t *words = c->data.data;
    for (size_t i = 0; i < c->data.count; ++i)
        if (words[i] == id || words[i] == index)
            return true;
    for (size_t i = 0; i < c->chunks.count; ++i)
        if (opaque_may_reference(((nmo_chunk_t **)c->chunks.data)[i], id, index, depth + 1))
            return true;
    return false;
}
static bool complete_message_table(const nmo_manager_data_t *manager, nmo_arena_t *arena)
{
    const nmo_chunk_t *source = manager->chunk;
    if (!nmo_guid_equals(manager->guid, NMO_MANAGER_GUID_MESSAGE) || !source ||
        !source->data.data || source->data.count < 3 || source->ids.count ||
        source->managers.count || source->chunks.count || source->chunk_refs.count)
        return false;

    /* The sole CKMessageManager section contains a count and strings only. */
    const uint32_t message_section = 0x53;
    size_t words;
    nmo_chunk_t *chunk = nmo_chunk_clone(source, arena);
    if (!chunk || nmo_chunk_start_read(chunk) != NMO_OK ||
        nmo_chunk_seek_identifier_with_size(chunk, message_section, &words) != NMO_OK ||
        nmo_chunk_get_position(chunk) != 2 || words != source->data.count - 2 ||
        nmo_chunk_start_read(chunk) != NMO_OK)
        return false;
    nmo_messagemanager_state_t state = {0};
    nmo_deserialize_context_t input =
        nmo_deserialize_context_create(arena, NULL, NULL, NMO_DESER_FLAG_FILE_MODE);
    return nmo_messagemanager_deserialize(&state, chunk, NULL, &input) == NMO_OK;
}
static nmo_status_t no_external_link_refs(nmo_document_t *doc, nmo_object_t *root,
                                          nmo_object_t *old, bool routed, nmo_flow_report_t *r)
{
    /* Probe every tracked native reference, including nested chunks. Raw
       residue cannot silently supply a reference to the consumed object. */
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_behavior_state_t *parent = root->state;
    const nmo_array_t *lanes[] = {&parent->sub_behaviors,  &parent->sub_behavior_links,
                                  &parent->operations,     &parent->inputs,
                                  &parent->outputs,        &parent->in_parameters,
                                  &parent->out_parameters, &parent->local_parameters};
    for (size_t i = 0; i < sizeof(lanes) / sizeof(*lanes); ++i)
        for (size_t j = 0; j < lanes[i]->count; ++j) {
            const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)lanes[i]->data + j;
            if (ref->ref.state != NMO_REF_RESOLVED || ref->chunk ||
                !nmo_object_repository_find_by_id(repo, ref->ref.id))
                return flow_error(
                    r, NMO_ERR_NOT_SUPPORTED,
                    "E_FLOW_REFERENCE: edited parent requires fully resolved file references");
        }
    if ((parent->owner.state != NMO_REF_NONE && parent->owner.state != NMO_REF_RESOLVED) ||
        (parent->target_parameter.state != NMO_REF_NONE &&
         parent->target_parameter.state != NMO_REF_RESOLVED))
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_REFERENCE: edited parent has an unresolved owner/target");
    nmo_arena_t *arena = nmo_arena_create(NULL, 65536);
    nmo_arena_t *scratch = nmo_arena_create(NULL, 65536);
    if (!arena || !scratch) {
        nmo_arena_destroy(arena);
        nmo_arena_destroy(scratch);
        return NMO_ERR_NOMEM;
    }
    nmo_id_remap_t *file = NULL;
    nmo_status_t status = flow_file_remap(doc, arena, &file);
    nmo_id_remap_t *probe = nmo_id_remap_create(arena);
    if (status == NMO_OK)
        status = probe ? nmo_id_remap_add(probe, old->file_id, UINT32_MAX - 1) : NMO_ERR_NOMEM;
    for (size_t i = 0; status == NMO_OK && i < nmo_object_repository_get_count(repo); ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o == old)
            continue;
        if (o != root && o->class_id == NMO_CID_BEHAVIOR && o->state &&
            ((nmo_behavior_state_t *)o->state)->interface_data) {
            nmo_interface_data_t *layout = NULL;
            status = flow_layout_copy_runtime(doc, o->state, scratch, &layout);
            if (status != NMO_OK || flow_layout_names_id(layout, old->id)) {
                status = flow_error(r, NMO_ERR_NOT_SUPPORTED,
                                    "E_FLOW_REFERENCE: another object's layout may reference the "
                                    "consumed link (file_id=%u)",
                                    o->file_id);
                break;
            }
        }
        /* Original file chunks use loaded file indices. A conservative raw
           word check also catches unresolved/class-mismatched and untracked
           references, which a native resolved-reference walk cannot prove.
           Ambiguous scalar coincidences are refused, never guessed away. */
        if (o != root &&
            opaque_may_reference(o->chunk, old->fidelity_load_index, old->fidelity_load_index, 0)) {
            status = flow_error(
                r, NMO_ERR_NOT_SUPPORTED,
                "E_FLOW_REFERENCE: original data may reference the consumed file slot (file_id=%u)",
                o->file_id);
            break;
        }
        nmo_object_t root_copy;
        nmo_behavior_state_t root_state;
        nmo_object_t *capture = o;
        if (o == root) {
            /* Remove exactly the authorized owning-lane reference from a
               shallow copy. Any other parent/layout reference must still
               be detected by the probe. Never mutate the loaded preimage. */
            root_copy = *root;
            root_state = *(nmo_behavior_state_t *)root->state;
            nmo_behavior_ref_t *kept =
                nmo_arena_alloc(scratch, root_state.sub_behavior_links.count * sizeof(*kept),
                                _Alignof(nmo_behavior_ref_t));
            if (!kept) {
                status = NMO_ERR_NOMEM;
                break;
            }
            size_t n = 0;
            for (size_t j = 0; j < root_state.sub_behavior_links.count; ++j) {
                nmo_behavior_ref_t entry =
                    ((nmo_behavior_ref_t *)root_state.sub_behavior_links.data)[j];
                if (nmo_behavior_ref_runtime_id(&entry) != old->id)
                    kept[n++] = entry;
            }
            root_state.sub_behavior_links.data = kept;
            root_state.sub_behavior_links.count = n;
            if (routed) {
                status = flow_layout_without_link(
                    &root_state, root_state.interface_ids_are_runtime ? old->id : old->file_id,
                    scratch, &root_state.interface_data);
                if (status != NMO_OK)
                    break;
            }
            root_copy.state = &root_state;
            capture = &root_copy;
        }
        nmo_chunk_t *c = NULL;
        status = flow_state_chunk(doc, capture, scratch, file, &c);
        nmo_chunk_t *copy = c ? nmo_chunk_clone(c, scratch) : NULL;
        if (status == NMO_OK && c)
            status = copy ? nmo_chunk_remap_object_ids(copy, probe) : NMO_ERR_NOMEM;
        bool changed = !flow_chunks_equal(c, copy, 0);
        if (status != NMO_OK || changed) {
            status = flow_error(r, NMO_ERR_NOT_SUPPORTED,
                                "E_FLOW_REFERENCE: cannot prove consumed link has no external "
                                "reference (file_id=%u)",
                                o->file_id);
            break;
        }
        bool opaque_layout = o->class_id == NMO_CID_BEHAVIOR && o->state &&
                             ((nmo_behavior_state_t *)o->state)->interface_chunk &&
                             !((nmo_behavior_state_t *)o->state)->interface_data;
        if ((!o->state || o->fidelity_canonical || opaque_layout ||
             o->class_id == NMO_CID_PARAMETERLOCAL || o->class_id == NMO_CID_PARAMETEROUT) &&
            opaque_may_reference(o->chunk, old->file_id, old->fidelity_load_index, 0))
            status =
                flow_error(r, NMO_ERR_NOT_SUPPORTED,
                           "E_FLOW_REFERENCE: opaque data may refer to consumed link (file_id=%u)",
                           o->file_id);
        nmo_arena_reset(scratch);
    }
    const nmo_file_state_t *f = nmo_document_get_file_state(doc);
    for (uint32_t i = 0; status == NMO_OK && f && i < f->manager_data_count; ++i) {
        const nmo_manager_data_t *manager = &f->manager_data[i];
        if (opaque_may_reference(manager->chunk, old->file_id, old->fidelity_load_index, 0) &&
            !complete_message_table(manager, scratch))
            status = flow_error(r, NMO_ERR_NOT_SUPPORTED,
                                "E_FLOW_REFERENCE: manager data may reference the consumed link");
        nmo_arena_reset(scratch);
    }
    uint32_t included_count = 0;
    nmo_included_file_t *included = nmo_document_get_included_files(doc, &included_count);
    for (uint32_t i = 0; status == NMO_OK && i < included_count; ++i)
        for (size_t j = 0; j < included[i].owner_ids.count; ++j)
            if (((nmo_object_id_t *)included[i].owner_ids.data)[j] == old->id)
                status =
                    flow_error(r, NMO_ERR_NOT_SUPPORTED,
                               "E_FLOW_REFERENCE: included payload is owned by the consumed link");
    nmo_arena_destroy(arena);
    nmo_arena_destroy(scratch);
    return status;
}
static nmo_status_t check_type_names(yyjson_mut_val *items, nmo_flow_report_t *r)
{
    size_t i, n;
    yyjson_mut_val *item;
    yyjson_mut_arr_foreach(items, i, n, item)
    {
        const char *q = str(item, "qualifier");
        if (get(item, "prototype") && q && !eq(q, "virtools"))
            return flow_error(
                r, NMO_ERR_NOT_SUPPORTED,
                "E_FLOW_TYPE_NAMESPACE: namespace '%s' is not available in this profile", q);
        if (get(item, "items"))
            NMO_RETURN_IF_ERROR(check_type_names(get(item, "items"), r));
    }
    return NMO_OK;
}
static nmo_status_t plan_build(nmo_workspace_t *workspace, const char *sha, yyjson_mut_doc *ast,
                               flow_plan_t *plan, nmo_flow_report_t *r, bool analyze)
{
    yyjson_mut_val *roots = yyjson_mut_doc_get_root(ast), *overlay = at(roots, 0);
    if (!get(overlay, "kind")) {
        NMO_RETURN_IF_ERROR(flow_complete_plan(workspace, sha, ast, plan, r));
        return analyze ? flow_schedule_analyze(workspace, plan, r)
                       : flow_region_fingerprint(workspace, plan);
    }
    NMO_RETURN_IF_ERROR(check_type_names(get(overlay, "items"), r));
    if (yyjson_mut_arr_size(roots) != 1)
        goto shape;
    yyjson_mut_val *attrs = get(overlay, "attrs"), *hash = get(attrs, "base_sha256");
    if ((hash && !is(attrs, "base_sha256", sha)) || get(attrs, "file_id"))
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_PRECONDITION: overlay base digest/root attributes mismatch");
    yyjson_mut_val *sel = args(get(overlay, "selector"), "script", 1);
    const char *script = yyjson_mut_get_str(at(sel, 0));
    if (!script)
        goto shape;
    nmo_script_model_t *model = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_model_build(workspace, &model));
    size_t count = 0;
    const nmo_object_id_t *root_ids = nmo_script_model_roots(model, &count);
    nmo_document_t *doc = nmo_workspace_get_document(workspace);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    NMO_RETURN_IF_ERROR(flow_prepare_interfaces(repo));
    nmo_object_t *root = NULL;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(repo, root_ids[i]);
        if (eq(o->name, script)) {
            if (root) {
                root = NULL;
                break;
            }
            root = o;
        }
    }
    nmo_script_model_destroy(model);
    if (!root || !root->state)
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_BINDING: script selector must match exactly one root");
    nmo_behavior_state_t *rs = root->state;
    yyjson_mut_val *items = get(overlay, "items");
    yyjson_mut_val *sr = at(items, 0), *tr = at(items, 1), *lr = at(items, 2), *del = at(items, 3),
                   *graph = at(items, 4);
    const char *sn = str(sr, "name"), *tn = str(tr, "name"), *ln = str(lr, "name"),
               *gn = str(graph, "name");
    if (yyjson_mut_arr_size(items) != 7 || !is(sr, "kind", "ref") || !is(sr, "type", "node") ||
        !str(sr, "prototype") || !is(tr, "kind", "ref") || !is(tr, "type", "graph") ||
        get(tr, "prototype") || !is(lr, "kind", "ref") || !is(lr, "type", "link") ||
        get(lr, "prototype") || !is(del, "kind", "delete") || !is(del, "name", ln) ||
        !is(graph, "kind", "graph") || !sn || !tn || !ln || !gn || eq(sn, tn) || eq(sn, ln) ||
        eq(sn, gn) || eq(tn, ln) || eq(tn, gn) || eq(ln, gn))
        goto shape;
    yyjson_mut_val *gi = get(graph, "items"), *ni = get(at(gi, 2), "items");
    const char *gin = str(at(gi, 0), "name"), *gout = str(at(gi, 1), "name"),
               *nn = str(at(gi, 2), "name");
    const char *nin = str(at(ni, 0), "name"), *nout = str(at(ni, 1), "name");
    if (yyjson_mut_arr_size(gi) != 5 || yyjson_mut_arr_size(ni) != 2 ||
        !is(at(gi, 0), "kind", "in") || !is(at(gi, 1), "kind", "out") ||
        !is(at(gi, 2), "kind", "node") || !is(at(gi, 2), "prototype", "Nop") ||
        !is(at(ni, 0), "kind", "in") || !is(at(ni, 1), "kind", "out") || !gin || !gout || !nn ||
        !nin || !nout || eq(gin, gout) || eq(gin, nn) || eq(gout, nn) || eq(nin, nout) ||
        !connection(at(gi, 3), gin, NULL, NULL, nn, "in", NULL) ||
        !connection(at(gi, 4), nn, "out", NULL, gout, NULL, NULL))
        goto shape;
    yyjson_mut_val *edge = args(get(lr, "value"), "edge", 4);
    yyjson_mut_val *se = at(edge, 0), *te = at(edge, 1);
    if (!edge || !is(se, "name", sn) || !is(te, "name", tn) ||
        !is(get(at(edge, 2), "key"), "name", "delay") ||
        !yyjson_mut_is_uint(get(at(edge, 2), "value")) ||
        yyjson_mut_get_uint(get(at(edge, 2), "value")) ||
        !is(get(at(edge, 3), "key"), "name", "current_delay") ||
        !yyjson_mut_is_uint(get(at(edge, 3), "value")) ||
        yyjson_mut_get_uint(get(at(edge, 3), "value")) || !is(at(items, 5), "kind", "connect") ||
        !yyjson_mut_equals(get(at(items, 5), "from"), se) ||
        !endpoint(get(at(items, 5), "to"), gn, "in", NULL) ||
        !is(at(items, 6), "kind", "connect") ||
        !endpoint(get(at(items, 6), "from"), gn, "out", NULL) ||
        !yyjson_mut_equals(get(at(items, 6), "to"), te))
        goto shape;
    nmo_object_t *source = bind_path(repo, rs, get(sr, "value"), sha, attrs),
                 *target = bind_path(repo, rs, get(tr, "value"), sha, attrs);
    if (!source || !target || source == target || !source->state || !target->state ||
        source->class_id != NMO_CID_BEHAVIOR || target->class_id != NMO_CID_BEHAVIOR)
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_BINDING: unique direct-child ref required");
    nmo_behavior_state_t *ss = source->state, *ts = target->state;
    const nmo_behavior_registry_t *registry =
        nmo_context_get_bb_registry(nmo_document_get_context(doc));
    const nmo_behavior_proto_t *sp = nmo_behavior_registry_find(registry, ss->block_guid),
                               *np = nmo_behavior_registry_find(registry, nop);
    if (!sp || !eq(sp->name, str(sr, "prototype")) || ss->block_version != sp->version ||
        !(ss->flags & CKBEHAVIOR_BUILDINGBLOCK) || (ts->flags & CKBEHAVIOR_BUILDINGBLOCK) || !np ||
        np->version != 65536 || np->compatible_class_id != 19 || np->behavior_flags != 384 ||
        np->input_count != 1 || np->output_count != 1 || np->input_param_count ||
        np->output_param_count || np->local_param_count || np->setting_count)
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: prototype/version/port catalog mismatch");
    nmo_object_t *from = bind_port(repo, source, true, se),
                 *to = bind_port(repo, target, false, te), *old = NULL;
    if (!from || !to)
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_BINDING: control port selector must be unique");
    for (size_t i = 0; i < rs->sub_behaviors.count; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(&rs->sub_behaviors, i));
        if (o && eq(o->name, gn))
            return flow_error(
                r, NMO_ERR_INVALID_STATE,
                "E_FLOW_PRECONDITION: graph name already exists; Phase 1C replay is unavailable");
    }
    for (size_t i = 0; i < rs->sub_behavior_links.count; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(&rs->sub_behavior_links, i));
        if (!o || o->class_id != NMO_CID_BEHAVIORLINK || !o->state)
            continue;
        nmo_behaviorlink_state_t *l = o->state;
        if (nmo_behaviorlink_in_io_id(l) == from->id && nmo_behaviorlink_out_io_id(l) == to->id &&
            !l->activation_delay && !l->initial_activation_delay) {
            if (old)
                return flow_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: ambiguous edge");
            old = o;
        }
    }
    if (!old)
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_PRECONDITION: exact zero-delay edge is missing");
    if (root->fidelity_canonical || root->fidelity_unserializable || rs->use_legacy_identifiers ||
        (rs->interface_chunk && !rs->interface_data))
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: edited parent has unmodeled/legacy state or layout "
                          "(residue=%d, unserializable=%d, legacy=%d, interface=%d/%d)",
                          root->fidelity_canonical != NULL, root->fidelity_unserializable,
                          rs->use_legacy_identifiers, rs->has_interface,
                          rs->interface_data != NULL);
    NMO_RETURN_IF_ERROR(flow_layout_preflight(doc, root, old, from, to, &plan->routed_layout, r));
    NMO_RETURN_IF_ERROR(no_external_link_refs(doc, root, old, plan->routed_layout, r));
    plan->kind = FLOW_BRIDGE;
    plan->root_file_id = root->file_id;
    plan->link_file_id = old->file_id;
    plan->source_file_id = from->file_id;
    plan->target_file_id = to->file_id;
    plan->graph_name = strdup(gn);
    plan->node_name = strdup(nn);
    plan->graph_in = strdup(gin);
    plan->graph_out = strdup(gout);
    plan->node_in = strdup(nin);
    plan->node_out = strdup(nout);
    if (!plan->graph_name || !plan->node_name || !plan->graph_in || !plan->graph_out ||
        !plan->node_in || !plan->node_out)
        return NMO_ERR_NOMEM;
    if (r) {
        r->roots = 1;
        r->objects = nmo_object_repository_get_count(repo);
        r->changed_objects = 1;
        r->created_objects = 10;
        r->deleted_objects = 1;
        r->schedule_warnings = 1;
        r->schedule_preserved = false;
        r->schedule_budget_unknown = true;
        r->replaced_layout_routes = plan->routed_layout ? 1 : 0;
        for (size_t i = 0; i < rs->sub_behaviors.count; ++i) {
            nmo_object_t *o = nmo_object_repository_find_by_id(
                repo, nmo_behavior_ref_array_get_id(&rs->sub_behaviors, i));
            if (o && o->state && ((nmo_behavior_state_t *)o->state)->priority != 0)
                r->schedule_priority_peers++;
        }
        for (size_t i = 0; i < rs->sub_behavior_links.count; ++i) {
            nmo_object_t *o = nmo_object_repository_find_by_id(
                repo, nmo_behavior_ref_array_get_id(&rs->sub_behavior_links, i));
            if (!o || !o->state || o == old)
                continue;
            nmo_behaviorlink_state_t *l = o->state;
            if (nmo_behaviorlink_in_io_id(l) == from->id)
                r->schedule_source_branches++;
            if (nmo_behaviorlink_out_io_id(l) == to->id)
                r->schedule_shared_successors++;
        }
        r->schedule_warnings += !!r->schedule_source_branches + !!r->schedule_priority_peers +
                                !!r->schedule_shared_successors;
    }
    return analyze ? flow_schedule_analyze(workspace, plan, r)
                   : flow_region_fingerprint(workspace, plan);
shape:
    return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                      "E_FLOW_CAPABILITY: supported overlay is one exact zero-delay edge replaced "
                      "by one graph containing one Nop (§4.5)");
}

nmo_status_t flow_plan_build(nmo_workspace_t *w, const char *sha, yyjson_mut_doc *ast,
                             flow_plan_t *p, nmo_flow_report_t *r)
{
    if (flow_rtl_source(ast))
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: RTL needs a managed region or a complete new script");
    if (flow_source_has_imports(ast))
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: imports require managed file compilation");
    return plan_build(w, sha, ast, p, r, true);
}
nmo_status_t flow_plan_structure(nmo_workspace_t *w, const char *sha, yyjson_mut_doc *ast,
                                 flow_plan_t *p, nmo_flow_report_t *r)
{
    return plan_build(w, sha, ast, p, r, false);
}

static int id_compare(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
nmo_status_t flow_plan_apply(nmo_behavior_execution_t *e, flow_plan_t *p, nmo_flow_report_t *r)
{
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    if (p->kind == FLOW_KEEP)
        return NMO_OK;
    if (p->kind == FLOW_VALUE) {
        nmo_object_t *o = by_file(repo, p->value_file_id);
        if (!o)
            return NMO_ERR_NOT_FOUND;
        p->changed[0] = o->id;
        p->changed_count = 1;
        return nmo_script_edit_set_parameter_bytes(tx, o->id, p->value, 4);
    }
    nmo_object_t *root = by_file(repo, p->root_file_id), *old = by_file(repo, p->link_file_id);
    nmo_object_t *from = by_file(repo, p->source_file_id), *to = by_file(repo, p->target_file_id);
    if (!root || !old || !from || !to)
        return NMO_ERR_NOT_FOUND;
    size_t before = nmo_object_repository_get_count(repo);
    nmo_object_id_t graph = 0, node = 0, gin = 0, gout = 0, link = 0;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_graph(tx, root->id, p->graph_name, &graph));
    NMO_RETURN_IF_ERROR(
        nmo_script_edit_add_io(tx, graph, NMO_SCRIPT_EDIT_IO_INPUT, p->graph_in, &gin));
    NMO_RETURN_IF_ERROR(
        nmo_script_edit_add_io(tx, graph, NMO_SCRIPT_EDIT_IO_OUTPUT, p->graph_out, &gout));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node(tx, graph, nop, p->node_name, &node));
    nmo_behavior_state_t *ns = nmo_object_repository_find_by_id(repo, node)->state;
    nmo_object_id_t nin = nmo_behavior_ref_array_get_id(&ns->inputs, 0),
                    nout = nmo_behavior_ref_array_get_id(&ns->outputs, 0);
    NMO_RETURN_IF_ERROR(nmo_script_edit_rename_io(tx, nin, p->node_in));
    NMO_RETURN_IF_ERROR(nmo_script_edit_rename_io(tx, nout, p->node_out));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, graph, gin, nin, 0, NULL));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, graph, nout, gout, 0, NULL));
    NMO_RETURN_IF_ERROR(nmo_script_edit_remove_behavior_link(tx, root->id, old->id));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, root->id, from->id, gin, 0, &link));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, root->id, gout, to->id, 0, NULL));
    size_t after = nmo_object_repository_get_count(repo);
    if (after != before + 10)
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_DELTA: bridge must create exactly ten objects");
    for (size_t i = before; i < after; ++i)
        p->created[p->created_count++] = nmo_object_repository_get_by_index(repo, i)->id;
    p->removed = old->id;
    p->changed[p->changed_count++] = root->id;
    for (size_t i = 0; i < p->created_count; ++i)
        p->changed[p->changed_count++] = p->created[i];
    qsort(p->changed, p->changed_count, sizeof(*p->changed), id_compare);
    p->order_count = after - 1;
    p->order = calloc(p->order_count, sizeof(*p->order));
    if (!p->order)
        return NMO_ERR_NOMEM;
    size_t k = 0;
    for (size_t i = 0; i < before; ++i) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        p->order[k++] = o == old ? link : o->id;
    }
    for (size_t i = 0; i < p->created_count; ++i)
        if (p->created[i] != link)
            p->order[k++] = p->created[i];
    return flow_layout_apply(e, p, r);
}
void flow_plan_dispose(flow_plan_t *p)
{
    free(p->graph_name);
    free(p->node_name);
    free(p->graph_in);
    free(p->graph_out);
    free(p->node_in);
    free(p->node_out);
    free(p->order);
    memset(p, 0, sizeof(*p));
}
