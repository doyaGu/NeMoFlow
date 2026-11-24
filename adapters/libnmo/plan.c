#include "internal.h"
#include "anchor_snapshot.h"
#include "import.h"
#include "../../src/build/literal.h"
#include "../../src/build/lower.h"
#include "../../src/language/selector.h"
#include "instances.h"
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
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_object_t *by_file(nmo_object_repository_t *repo, uint32_t id)
{
    nmo_object_t *o = nmo_object_repository_find_by_file_id(repo, id);
    return o && o->file_id == id ? o : NULL;
}
/* `name` alone, or its first port of a lane: name.in[0] or name.in["label"]. */
static bool endpoint(const nmf_ast_expr_t *e, const char *name, const char *port,
                     const char *label)
{
    if (!e || e->kind != NMF_EXPR_PATH || !nmf_name_is(e->as.path.name, name))
        return false;
    if (!port)
        return !e->as.path.count;
    const nmf_ast_postfix_t *step = e->as.path.postfix;
    uint64_t index;
    if (e->as.path.count != 1 || step->kind != NMF_POSTFIX_PORT ||
        !nmf_name_is(step->as.port.lane, port))
        return false;
    return label ? eq(nmf_literal_text(step->as.port.index, NMF_VALUE_STRING), label)
                 : nmf_literal_unsigned(step->as.port.index, &index) && !index;
}
static bool connection(const nmf_ast_item_t *v, const char *from, const char *fp, const char *fl,
                       const char *to, const char *tp, const char *tl)
{
    return v->kind == NMF_ITEM_CONNECT && endpoint(v->as.connect.from, from, fp, fl) &&
           endpoint(v->as.connect.to, to, tp, tl);
}
nmo_status_t nmf_overlay_check_file_id(const nmf_ast_root_t *overlay, const char *sha,
                                        nmf_report_t *r)
{
    const nmf_ast_value_t *hash = nmf_root_attribute(overlay, "base_sha256");
    return sha && hash && hash->kind == NMF_VALUE_STRING && nmf_text_is(hash->as.text, sha)
               ? NMO_OK
               : nmf_error(r, NMO_ERR_INVALID_STATE,
                           "E_FLOW_PRECONDITION: a file ID selector requires the origin base_sha256");
}

nmo_status_t nmf_bind_script_root(nmo_workspace_t *w, const nmf_ast_root_t *overlay,
                                  const char *sha, nmo_object_t **out, nmf_report_t *r)
{
    *out = NULL;
    const nmf_ast_argument_t *arg = nmf_selector_argument(overlay->as.overlay.selector, "script");
    const char *name = nmf_selector_name(arg);
    uint32_t id = nmf_selector_file_id(arg);
    if (!name && !id)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: expected a script selector");
    if (id)
        NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(overlay, sha, r));
    nmf_arena_t arena = {0};
    nmf_anchor_objects_t roots;
    nmo_status_t status = nmf_snapshot_anchor_roots(w, &arena, &roots);
    uint32_t identity = status == NMO_OK ? nmf_anchor_find_object(roots, name, id) : 0;
    nmf_arena_release(&arena);
    NMO_RETURN_IF_ERROR(status);
    if (!identity)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                         "E_FLOW_BINDING: script selector must match exactly one root");
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    *out = nmo_object_repository_find_by_id(repo, identity);
    return NMO_OK;
}

/* Both name and ID lookup are restricted to this parent's direct children. */
static nmo_status_t bind_path(nmo_object_repository_t *repo, nmf_anchor_objects_t children,
                               const nmf_ast_expr_t *v, const char *sha,
                               const nmf_ast_root_t *overlay, nmo_object_t **out, nmf_report_t *r)
{
    *out = NULL;
    const nmf_ast_argument_t *arg = nmf_selector_argument(v, "path");
    const char *name = nmf_selector_name(arg);
    uint32_t id = nmf_selector_file_id(arg);
    if (!name && !id)
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_CAPABILITY: direct-child refs require path(\"name\") or path(file_id: N);"
                         " path segments and occurrence are not supported");
    if (id)
        NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(overlay, sha, r));
    uint32_t identity = nmf_anchor_find_object(children, name, id);
    if (!identity)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: unique direct-child ref required");
    *out = nmo_object_repository_find_by_id(repo, identity);
    return NMO_OK;
}
/* Only the virtools namespace qualifies a catalog name in this profile. */
static nmo_status_t check_namespace(nmf_ast_type_name_t type, nmf_report_t *r)
{
    if (type.count < 2 || (type.count == 2 && nmf_name_is(type.segments[0], "virtools")))
        return NMO_OK;
    nmf_buffer_t qualifier = {0};
    for (size_t i = 0; i + 1 < type.count; i++)
        nmf_printf(&qualifier, "%s%s", i ? "." : "", type.segments[i].text.data);
    nmo_status_t status =
        qualifier.failed
            ? NMO_ERR_NOMEM
            : nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_TYPE_NAMESPACE: namespace '%s' is not available in this profile",
                         qualifier.data);
    free(qualifier.data);
    return status;
}
nmo_status_t nmf_validate_read_ref(nmo_workspace_t *w, uint32_t owner, const char *sha,
                                    const nmf_ast_root_t *declaration, const nmf_ast_item_t *v,
                                    nmf_report_t *r)
{
    NMO_RETURN_IF_ERROR(check_namespace(v->as.ref.type, r));
    nmo_document_t *doc = nmo_workspace_get_document(w);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = by_file(repo, owner);
    nmo_object_t *o = NULL;
    nmf_arena_t arena = {0};
    nmf_anchor_objects_t children;
    nmo_status_t status = nmf_snapshot_anchor_lane(repo, root ? root->state : NULL,
                                                   NMF_ANCHOR_CHILDREN, &arena, &children);
    if (status == NMO_OK)
        status = bind_path(repo, children, v->as.ref.selector, sha, declaration, &o, r);
    nmf_arena_release(&arena);
    NMO_RETURN_IF_ERROR(status);
    nmo_behavior_state_t *state = o->state;
    if (nmf_name_is(v->as.ref.object, "graph") && !(state->flags & CKBEHAVIOR_BUILDINGBLOCK))
        return NMO_OK;
    const nmo_behavior_proto_t *p = nmo_behavior_registry_find(
        nmo_context_get_bb_registry(nmo_document_get_context(doc)), state->block_guid);
    if (nmf_name_is(v->as.ref.object, "node") && (state->flags & CKBEHAVIOR_BUILDINGBLOCK) && p &&
        eq(p->name, nmf_type_leaf(v->as.ref.type)) && p->version == state->block_version)
        return NMO_OK;
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_CAPABILITY: ref type/catalog mismatch");
}
/* The control port an endpoint such as node.out[0] names on a bound node. */
static nmo_status_t bind_port(nmo_object_repository_t *repo, const nmo_object_t *node, bool output,
                               const nmf_ast_expr_t *ep, nmo_object_t **out)
{
    *out = NULL;
    const nmf_ast_postfix_t *step =
        ep->kind == NMF_EXPR_PATH && ep->as.path.count
            ? &ep->as.path.postfix[ep->as.path.count - 1]
            : NULL;
    if (!node || node->class_id != NMO_CID_BEHAVIOR || !node->state || !step ||
        step->kind != NMF_POSTFIX_PORT || !nmf_name_is(step->as.port.lane, output ? "out" : "in"))
        return NMO_OK;
    const char *label = nmf_literal_text(step->as.port.index, NMF_VALUE_STRING);
    uint64_t index = 0;
    bool numbered = nmf_literal_unsigned(step->as.port.index, &index);
    nmf_arena_t arena = {0};
    nmf_anchor_objects_t ports;
    nmo_status_t status = nmf_snapshot_anchor_lane(repo, node->state,
                                                   output ? NMF_ANCHOR_OUTPUTS : NMF_ANCHOR_INPUTS,
                                                   &arena, &ports);
    if (status == NMO_OK) {
        uint32_t identity = nmf_anchor_find_port(ports, label, numbered, index);
        if (identity)
            *out = nmo_object_repository_find_by_id(repo, identity);
    }
    nmf_arena_release(&arena);
    return status;
}

static nmo_status_t bind_edge(nmo_object_repository_t *repo, const nmo_behavior_state_t *root,
                               uint32_t source, uint32_t target, nmo_object_t **out, nmf_report_t *r)
{
    *out = NULL;
    nmf_arena_t arena = {0};
    nmf_anchor_edges_t edges;
    nmo_status_t status = nmf_snapshot_anchor_edges(repo, root, &arena, &edges);
    uint32_t identity = 0;
    nmf_anchor_match_t match = status == NMO_OK
        ? nmf_anchor_find_edge(edges, source, target, 0, 0, &identity) : NMF_ANCHOR_MISSING;
    nmf_arena_release(&arena);
    NMO_RETURN_IF_ERROR(status);
    if (match == NMF_ANCHOR_AMBIGUOUS)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: ambiguous edge");
    if (match == NMF_ANCHOR_MISSING)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_PRECONDITION: exact zero-delay edge is missing");
    *out = nmo_object_repository_find_by_id(repo, identity);
    return NMO_OK;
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
                                          nmo_object_t *old, bool routed, nmf_report_t *r)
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
                return nmf_error(
                    r, NMO_ERR_NOT_SUPPORTED,
                    "E_FLOW_REFERENCE: edited parent requires fully resolved file references");
        }
    if ((parent->owner.state != NMO_REF_NONE && parent->owner.state != NMO_REF_RESOLVED) ||
        (parent->target_parameter.state != NMO_REF_NONE &&
         parent->target_parameter.state != NMO_REF_RESOLVED))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_REFERENCE: edited parent has an unresolved owner/target");
    nmo_arena_t *arena = nmo_arena_create(NULL, 65536);
    nmo_arena_t *scratch = nmo_arena_create(NULL, 65536);
    if (!arena || !scratch) {
        nmo_arena_destroy(arena);
        nmo_arena_destroy(scratch);
        return NMO_ERR_NOMEM;
    }
    nmo_id_remap_t *file = NULL;
    nmo_status_t status = nmf_file_remap(doc, arena, &file);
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
            status = nmf_layout_copy_runtime(doc, o->state, scratch, &layout);
            if (status != NMO_OK || nmf_layout_names_id(layout, old->id)) {
                status = nmf_error(r, NMO_ERR_NOT_SUPPORTED,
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
            status = nmf_error(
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
                status = nmf_layout_without_link(
                    &root_state, root_state.interface_ids_are_runtime ? old->id : old->file_id,
                    scratch, &root_state.interface_data);
                if (status != NMO_OK)
                    break;
            }
            root_copy.state = &root_state;
            capture = &root_copy;
        }
        nmo_chunk_t *c = NULL;
        status = nmf_state_chunk(doc, capture, scratch, file, &c);
        nmo_chunk_t *copy = c ? nmo_chunk_clone(c, scratch) : NULL;
        if (status == NMO_OK && c)
            status = copy ? nmo_chunk_remap_object_ids(copy, probe) : NMO_ERR_NOMEM;
        bool changed = !nmf_chunks_equal(c, copy, 0);
        if (status != NMO_OK || changed) {
            status = nmf_error(r, NMO_ERR_NOT_SUPPORTED,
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
                nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                           "E_FLOW_REFERENCE: opaque data may refer to consumed link (file_id=%u)",
                           o->file_id);
        nmo_arena_reset(scratch);
    }
    const nmo_file_state_t *f = nmo_document_get_file_state(doc);
    for (uint32_t i = 0; status == NMO_OK && f && i < f->manager_data_count; ++i) {
        const nmo_manager_data_t *manager = &f->manager_data[i];
        if (opaque_may_reference(manager->chunk, old->file_id, old->fidelity_load_index, 0) &&
            !complete_message_table(manager, scratch))
            status = nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                                "E_FLOW_REFERENCE: manager data may reference the consumed link");
        nmo_arena_reset(scratch);
    }
    uint32_t included_count = 0;
    nmo_included_file_t *included = nmo_document_get_included_files(doc, &included_count);
    for (uint32_t i = 0; status == NMO_OK && i < included_count; ++i)
        for (size_t j = 0; j < included[i].owner_ids.count; ++j)
            if (((nmo_object_id_t *)included[i].owner_ids.data)[j] == old->id)
                status =
                    nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                               "E_FLOW_REFERENCE: included payload is owned by the consumed link");
    nmo_arena_destroy(arena);
    nmo_arena_destroy(scratch);
    return status;
}
static nmo_status_t check_type_names(nmf_ast_items_t items, nmf_report_t *r)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *item = items.data[i];
        nmf_ast_items_t children;
        if (item->kind == NMF_ITEM_NODE)
            NMO_RETURN_IF_ERROR(check_namespace(item->as.node.type, r));
        if (item->kind == NMF_ITEM_REF)
            NMO_RETURN_IF_ERROR(check_namespace(item->as.ref.type, r));
        if (nmf_ast_item_children(item, &children))
            NMO_RETURN_IF_ERROR(check_type_names(children, r));
    }
    return NMO_OK;
}
static bool ref_of(const nmf_ast_item_t *v, const char *object)
{
    return v->kind == NMF_ITEM_REF && nmf_name_is(v->as.ref.object, object);
}
static bool port_of(const nmf_ast_item_t *v, nmf_port_kind_t lane)
{
    return v->kind == NMF_ITEM_PORT && v->as.port.lane == lane;
}
/* delay: 0 */
static bool zero(const nmf_ast_argument_t *argument, const char *key)
{
    uint64_t value;
    return argument->key && argument->key->kind == NMF_EXPR_PATH &&
           nmf_name_is(argument->key->as.path.name, key) &&
           nmf_literal_unsigned(argument->value, &value) && !value;
}
/* Whether a source is anchored: exact scripts, after the libraries it
 * imports by name for the instances it writes as nodes. */
static bool anchored(const nmf_ast_t *ast)
{
    size_t i = 0;
    while (i < ast->root_count && ast->roots[i]->kind == NMF_ROOT_IMPORT &&
           ast->roots[i]->as.import.library)
        i++;
    return i == ast->root_count || ast->roots[i]->kind == NMF_ROOT_EXACT_SCRIPT;
}
static nmo_status_t plan_build(nmo_workspace_t *workspace, const char *sha, const nmf_ast_t *ast,
                               const nmf_instances_t *instances, nmf_plan_t *plan,
                               nmf_report_t *r, bool analyze)
{
    if (anchored(ast)) {
        NMO_RETURN_IF_ERROR(nmf_complete_plan(workspace, sha, ast, instances, plan, r));
        return analyze ? nmf_schedule_analyze(workspace, plan, r)
                       : nmf_region_fingerprint(workspace, plan);
    }
    const nmf_ast_root_t *overlay = ast->roots[0];
    nmf_ast_items_t items = {0};
    if (nmf_ast_root_children(overlay, &items))
        NMO_RETURN_IF_ERROR(check_type_names(items, r));
    if (ast->root_count != 1 || overlay->kind != NMF_ROOT_OVERLAY)
        goto shape;
    const nmf_ast_value_t *hash = nmf_root_attribute(overlay, "base_sha256");
    if ((hash && !eq(nmf_root_attribute_text(overlay, "base_sha256"), sha)) ||
        nmf_root_attribute(overlay, "file_id"))
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_PRECONDITION: overlay base digest/root attributes mismatch");
    nmo_object_t *root = NULL;
    NMO_RETURN_IF_ERROR(nmf_bind_script_root(workspace, overlay, sha, &root, r));
    nmo_document_t *doc = nmo_workspace_get_document(workspace);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    NMO_RETURN_IF_ERROR(nmf_prepare_interfaces(repo));
    nmo_behavior_state_t *rs = root->state;
    /* Two bound endpoints, the edge between them, its removal, the graph that
     * takes its place and the two connections through that graph. */
    if (items.count != 7)
        goto shape;
    const nmf_ast_item_t *sr = items.data[0], *tr = items.data[1], *lr = items.data[2],
                          *del = items.data[3], *graph = items.data[4];
    if (!ref_of(sr, "node") || !sr->as.ref.type.count || !ref_of(tr, "graph") ||
        tr->as.ref.type.count || !ref_of(lr, "link") || lr->as.ref.type.count ||
        del->kind != NMF_ITEM_DELETE || graph->kind != NMF_ITEM_GRAPH)
        goto shape;
    const char *sn = sr->as.ref.name.text.data, *tn = tr->as.ref.name.text.data,
               *ln = lr->as.ref.name.text.data, *gn = graph->as.graph.name.text.data;
    if (!nmf_name_is(del->as.remove, ln) || !sn || !tn || !ln || !gn || eq(sn, tn) || eq(sn, ln) ||
        eq(sn, gn) || eq(tn, ln) || eq(tn, gn) || eq(ln, gn))
        goto shape;
    nmf_ast_items_t gi = graph->as.graph.items;
    if (gi.count != 5 || !port_of(gi.data[0], NMF_PORT_IN) || !port_of(gi.data[1], NMF_PORT_OUT) ||
        gi.data[2]->kind != NMF_ITEM_NODE || !gi.data[2]->as.node.exact ||
        !eq(nmf_type_leaf(gi.data[2]->as.node.type), "Nop"))
        goto shape;
    nmf_ast_items_t ni = gi.data[2]->as.node.body;
    if (ni.count != 2 || !port_of(ni.data[0], NMF_PORT_IN) || !port_of(ni.data[1], NMF_PORT_OUT))
        goto shape;
    const char *gin = gi.data[0]->as.port.name.text.data, *gout = gi.data[1]->as.port.name.text.data,
               *nn = gi.data[2]->as.node.name.text.data;
    const char *nin = ni.data[0]->as.port.name.text.data, *nout = ni.data[1]->as.port.name.text.data;
    if (!gin || !gout || !nn || !nin || !nout || eq(gin, gout) || eq(gin, nn) || eq(gout, nn) ||
        eq(nin, nout) || !connection(gi.data[3], gin, NULL, NULL, nn, "in", NULL) ||
        !connection(gi.data[4], nn, "out", NULL, gout, NULL, NULL))
        goto shape;
    const nmf_ast_arguments_t *edge = nmf_literal_called(lr->as.ref.selector, "edge", 4);
    if (!edge || edge->items[0].key || edge->items[1].key)
        goto shape;
    const nmf_ast_expr_t *se = edge->items[0].value, *te = edge->items[1].value;
    const nmf_ast_item_t *enter = items.data[5], *leave = items.data[6];
    if (se->kind != NMF_EXPR_PATH || !nmf_name_is(se->as.path.name, sn) ||
        te->kind != NMF_EXPR_PATH || !nmf_name_is(te->as.path.name, tn) ||
        !zero(&edge->items[2], "delay") || !zero(&edge->items[3], "current_delay") ||
        enter->kind != NMF_ITEM_CONNECT || !nmf_ast_expr_equal(enter->as.connect.from, se) ||
        !endpoint(enter->as.connect.to, gn, "in", NULL) || leave->kind != NMF_ITEM_CONNECT ||
        !endpoint(leave->as.connect.from, gn, "out", NULL) ||
        !nmf_ast_expr_equal(leave->as.connect.to, te))
        goto shape;
    nmf_arena_t anchor_arena = {0};
    nmf_anchor_objects_t children;
    nmo_status_t status = nmf_snapshot_anchor_lane(repo, rs, NMF_ANCHOR_CHILDREN, &anchor_arena,
                                                   &children);
    nmo_object_t *source = NULL, *target = NULL;
    if (status == NMO_OK)
        status = bind_path(repo, children, sr->as.ref.selector, sha, overlay, &source, r);
    if (status == NMO_OK)
        status = bind_path(repo, children, tr->as.ref.selector, sha, overlay, &target, r);
    bool graph_exists = status == NMO_OK && nmf_anchor_has_name(children, gn);
    nmf_arena_release(&anchor_arena);
    NMO_RETURN_IF_ERROR(status);
    if (source == target)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: distinct direct-child refs required");
    nmo_behavior_state_t *ss = source->state, *ts = target->state;
    const nmo_behavior_registry_t *registry =
        nmo_context_get_bb_registry(nmo_document_get_context(doc));
    const nmo_behavior_proto_t *sp = nmo_behavior_registry_find(registry, ss->block_guid),
                               *np = nmo_behavior_registry_find(registry, nop);
    if (!sp || !eq(sp->name, nmf_type_leaf(sr->as.ref.type)) || ss->block_version != sp->version ||
        !(ss->flags & CKBEHAVIOR_BUILDINGBLOCK) || (ts->flags & CKBEHAVIOR_BUILDINGBLOCK) || !np ||
        np->version != 65536 || np->compatible_class_id != 19 || np->behavior_flags != 384 ||
        np->input_count != 1 || np->output_count != 1 || np->input_param_count ||
        np->output_param_count || np->local_param_count || np->setting_count)
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: prototype/version/port catalog mismatch");
    nmo_object_t *from = NULL, *to = NULL, *old = NULL;
    NMO_RETURN_IF_ERROR(bind_port(repo, source, true, se, &from));
    NMO_RETURN_IF_ERROR(bind_port(repo, target, false, te, &to));
    if (!from || !to)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_BINDING: control port selector must be unique");
    if (graph_exists)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: graph name already exists; Phase 1C replay is unavailable");
    NMO_RETURN_IF_ERROR(bind_edge(repo, rs, from->id, to->id, &old, r));
    if (root->fidelity_canonical || root->fidelity_unserializable || rs->use_legacy_identifiers ||
        (rs->interface_chunk && !rs->interface_data))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: edited parent has unmodeled/legacy state or layout "
                          "(residue=%d, unserializable=%d, legacy=%d, interface=%d/%d)",
                          root->fidelity_canonical != NULL, root->fidelity_unserializable,
                          rs->use_legacy_identifiers, rs->has_interface,
                          rs->interface_data != NULL);
    NMO_RETURN_IF_ERROR(nmf_layout_preflight(doc, root, old, from, to, &plan->routed_layout, r));
    NMO_RETURN_IF_ERROR(no_external_link_refs(doc, root, old, plan->routed_layout, r));
    plan->kind = NMF_BRIDGE;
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
    return analyze ? nmf_schedule_analyze(workspace, plan, r)
                   : nmf_region_fingerprint(workspace, plan);
shape:
    return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                      "E_FLOW_CAPABILITY: supported overlay is one exact zero-delay edge replaced "
                      "by one graph containing one Nop (§4.5)");
}

nmo_status_t nmf_plan_build(nmo_workspace_t *w, const char *sha, const nmf_ast_t *ast,
                            const nmf_instances_t *instances, nmf_plan_t *p, nmf_report_t *r)
{
    if (nmf_ast_has_behavior(ast))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: RTL needs a managed region or a complete new script");
    /* An anchored source imports the libraries of the nodes it writes. */
    if (nmf_ast_has_imports(ast) && !anchored(ast))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: imports require managed file compilation");
    return plan_build(w, sha, ast, instances, p, r, true);
}
nmo_status_t nmf_plan_structure(nmo_workspace_t *w, const char *sha, const nmf_ast_t *ast,
                                 nmf_plan_t *p, nmf_report_t *r)
{
    return plan_build(w, sha, ast, NULL, p, r, false);
}

static int id_compare(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
nmo_status_t nmf_plan_apply(nmo_behavior_execution_t *e, nmf_plan_t *p, nmf_report_t *r)
{
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    if (p->kind == NMF_KEEP)
        return NMO_OK;
    if (p->kind == NMF_VALUE) {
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
        return nmf_error(r, NMO_ERR_INVALID_STATE,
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
    return nmf_layout_apply(e, p, r);
}
void nmf_plan_dispose(nmf_plan_t *p)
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
