#include "internal.h"
#include "anchor_snapshot.h"
#include "scene_overlay.h"
#include "src/build/literal.h"
#include "src/language/selector.h"
#include "src/documents/objects.h"
#include "instances.h"
#include "src/model/parameter_types.h"
#include "structure.h"
#include "document/nmo_document_edit.h"
#include "object/nmo_context.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "type/nmo_type_system.h"
#include "type/nmo_type_query.h"
#include "extension/nmo_behavior_registry.h"
#include <stdlib.h>
#include <string.h>

static const nmo_guid_t nop = NMO_GUID_INIT(0x302561C4, 0x0D282980);
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_object_t *by_file(const nmo_object_repository_t *repo, uint32_t id)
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
/* Bridge edits can arrive as authored arrows or resolved unit edges.
 * A chain, fan-out or choice is never one boundary of a bridge. */
static bool single_arrow(const nmf_ast_item_t *item, nmf_ast_item_t *edge)
{
    if (item->kind == NMF_ITEM_CONNECT) {
        *edge = *item;
        return true;
    }
    if (item->kind != NMF_ITEM_FLOW || item->as.flow.count || item->as.flow.path.count != 1 ||
        item->as.flow.source->kind == NMF_EXPR_LIST ||
        item->as.flow.path.steps[0]->kind == NMF_EXPR_LIST)
        return false;
    /* Name the union's member. Otherwise only its first one is initialized,
     * and MSVC leaves the padding there, which connect reads, unset. */
    *edge = (nmf_ast_item_t){.kind = NMF_ITEM_CONNECT, .span = item->span, .as.connect = {
        .from = item->as.flow.source, .to = item->as.flow.path.steps[0], .name = item->as.flow.name,
        .visits = item->as.flow.visits ? (int16_t)item->as.flow.visits->as.unsigned_integer : 0,
        .loops = item->as.flow.loops}};
    return true;
}
static bool connection(const nmf_ast_item_t *v, const char *from, const char *fp, const char *fl,
                       const char *to, const char *tp, const char *tl)
{
    nmf_ast_item_t edge;
    return single_arrow(v, &edge) && !edge.as.connect.delays && !edge.as.connect.visits &&
           !edge.as.connect.loops && !edge.as.connect.delivery && !edge.as.connect.name.text.size &&
           endpoint(edge.as.connect.from, from, fp, fl) &&
           endpoint(edge.as.connect.to, to, tp, tl);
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

nmo_status_t nmf_bind_script_root(nmo_document_t *w, const nmf_ast_root_t *overlay,
                                  const char *sha, nmf_bound_anchor_t *out, nmf_report_t *r)
{
    *out = (nmf_bound_anchor_t){0};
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
    if (status == NMO_OK)
        *out = nmf_anchor_find_object(roots, name, id);
    nmf_arena_release(&arena);
    NMO_RETURN_IF_ERROR(status);
    if (!out->identity)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                         "E_FLOW_BINDING: script selector must match exactly one root");
    return NMO_OK;
}

typedef struct path_ancestors {
    nmo_object_t *items[NMF_GRAPH_DEPTH_MAX];
    size_t count;
} path_ancestors_t;

/* Each segment is resolved against the saved lane of the selected parent. */
static nmo_status_t bind_path(const nmo_object_repository_t *repo, nmo_object_t *parent,
                               const nmf_ast_expr_t *v, const char *sha,
                               const nmf_ast_root_t *overlay, nmo_object_t **out, nmo_object_t **owner,
                               path_ancestors_t *ancestors, nmf_report_t *r)
{
    *out = NULL;
    nmf_path_selector_t path;
    if (!nmf_selector_path(nmf_selector_argument(v, "path"), &path))
        return nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                         "E_FLOW_BINDING: malformed path selector; expected name/raw_name segments or file_id");
    if (path.file_id)
        NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(overlay, sha, r));
    const size_t depth = path.file_id ? 1 : path.count;
    for (size_t i = 0; i < depth; i++) {
        const nmo_behavior_state_t *state = parent && parent->class_id == NMO_CID_BEHAVIOR ? parent->state : NULL;
        if (!state || (state->flags & CKBEHAVIOR_BUILDINGBLOCK))
            return nmf_error(r, NMO_ERR_INVALID_STATE,
                             "E_FLOW_BINDING: path segment %zu requires a parent graph", i + 1);
        nmf_arena_t arena = {0};
        nmf_anchor_objects_t children;
        nmo_status_t status = nmf_snapshot_anchor_lane(repo, state, NMF_ANCHOR_CHILDREN, &arena, &children);
        nmf_bound_anchor_t anchor = {0};
        if (status == NMO_OK) {
            if (path.file_id) {
                anchor = nmf_anchor_find_object(children, NULL, path.file_id);
            } else {
                const nmf_path_segment_t *segment = &path.segments[i];
                const char *name = nmf_selector_segment_name(&arena, segment);
                if (name)
                    anchor = segment->indexed ? nmf_anchor_find_occurrence(children, name, segment->occurrence)
                                              : nmf_anchor_find_object(children, name, 0);
                else
                    status = NMO_ERR_NOMEM;
            }
        }
        nmf_arena_release(&arena);
        NMO_RETURN_IF_ERROR(status);
        if (!anchor.identity)
            return depth == 1 && !path.segments[0].indexed
                ? nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: unique direct-child ref required")
                : nmf_error(r, NMO_ERR_INVALID_STATE,
                             "E_FLOW_BINDING: path segment %zu does not select one saved child", i + 1);
        *out = nmo_object_repository_find_by_id(repo, anchor.identity);
        if (owner)
            *owner = parent;
        if (ancestors)
            ancestors->items[ancestors->count++] = parent;
        parent = *out;
    }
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

static bool matches_prototype(const nmf_ast_item_t *ref, const nmo_behavior_state_t *state,
                              const nmo_behavior_proto_t *prototype)
{
    if (!(state->flags & CKBEHAVIOR_BUILDINGBLOCK) || !prototype ||
        prototype->version != state->block_version)
        return false;
    if (ref->as.ref.prototype_guid) {
        nmf_guid_t guid;
        return nmf_ast_guid(ref->as.ref.prototype_guid, &guid) &&
               nmo_guid_equals(state->block_guid, nmf_libnmo_guid(guid));
    }
    return eq(prototype->name, nmf_type_leaf(ref->as.ref.type));
}

static bool matches_behavior_ref(const nmf_ast_item_t *ref, const nmo_behavior_state_t *state,
                                 const nmo_behavior_registry_t *registry)
{
    if (nmf_name_is(ref->as.ref.object, "graph"))
        return !(state->flags & CKBEHAVIOR_BUILDINGBLOCK);
    return nmf_name_is(ref->as.ref.object, "node") && matches_prototype(
        ref, state, nmo_behavior_registry_find(registry, state->block_guid));
}

static bool graph_has_parameter(const nmo_object_repository_t *repo, const nmo_object_t *node,
                                nmo_object_id_t parameter, bool local, unsigned depth, size_t *remaining)
{
    const nmo_behavior_state_t *state = node && node->class_id == NMO_CID_BEHAVIOR ? node->state : NULL;
    if (!state || depth > NMF_GRAPH_DEPTH_MAX || !*remaining)
        return false;
    --*remaining;
    if (nmo_behavior_ref_array_find(local ? &state->local_parameters : &state->out_parameters,
                                    parameter, NULL))
        return true;
    for (size_t i = 0; i < state->sub_behaviors.count && *remaining; i++) {
        nmo_object_id_t id = nmo_behavior_ref_array_get_id(&state->sub_behaviors, i);
        if (graph_has_parameter(repo, nmo_object_repository_find_by_id(repo, id), parameter, local,
                                depth + 1, remaining))
            return true;
    }
    return false;
}

nmo_status_t nmf_validate_read_ref(nmo_document_t *w, uint32_t owner, const char *sha,
                                    const nmf_ast_root_t *declaration, const nmf_ast_item_t *v,
                                    nmf_report_t *r)
{
    const bool parameter = nmf_name_is(v->as.ref.object, "parameter");
    const bool document_object = nmf_name_is(v->as.ref.object, "object");
    if (parameter || document_object) {
        NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(declaration, sha, r));
        const char *kind = parameter ? "parameter" : "object";
        const nmo_object_repository_t *repo = nmo_document_get_repository(w);
        uint32_t id = nmf_selector_stored_id(nmf_selector_argument(v->as.ref.selector, kind));
        nmo_object_t *o = id ? by_file(repo, id) : NULL;
        const nmo_guid_t guid = {v->as.ref.value_type.d1, v->as.ref.value_type.d2};
        if (!o || !o->state)
            return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: no saved %s for file_id %u", kind, id);
        if (document_object) {
            const nmo_type_registry_t *types = nmo_context_get_type_registry(nmo_document_get_context(w));
            const nmo_type_descriptor_t *type = nmo_type_registry_find_by_guid(types, guid);
            if (type && (type->category & NMO_TYPE_CATEGORY_OBJECT_REF) && type->object_class_id &&
                nmo_type_query_class_is_derived_from(types, o->class_id, type->object_class_id))
                return NMO_OK;
            return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_BINDING: saved object class mismatch");
        }
        bool local = o->class_id == NMO_CID_PARAMETERLOCAL;
        bool output = o->class_id == NMO_CID_PARAMETEROUT;
        nmo_parameter_state_t *value = local || output ? nmo_parameter_get_mutable_state(o) : NULL;
        if (!value || !value->has_state || !nmo_guid_equals(value->type_guid, guid))
            return nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                             "E_FLOW_BINDING: ref parameter requires a saved Local or Output of the exact type");
        size_t remaining = nmo_object_repository_get_count(repo);
        if (graph_has_parameter(repo, by_file(repo, owner), o->id, local, 0, &remaining))
            return NMO_OK;
        return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_BINDING: parameter is outside the selected script");
    }
    NMO_RETURN_IF_ERROR(check_namespace(v->as.ref.type, r));
    nmo_document_t *doc = w;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = by_file(repo, owner);
    nmo_object_t *o = NULL;
    NMO_RETURN_IF_ERROR(bind_path(repo, root, v->as.ref.selector, sha, declaration, &o, NULL, NULL, r));
    if (matches_behavior_ref(v, o->state,
                             nmo_context_get_bb_registry(nmo_document_get_context(doc))))
        return NMO_OK;
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_CAPABILITY: ref type/catalog mismatch");
}
/* The control port an endpoint such as node.out[0] names on a bound node. */
static nmo_status_t bind_port(const nmo_object_repository_t *repo, const nmo_object_t *node, bool output,
                               const nmf_ast_expr_t *ep, nmf_bound_anchor_t *out)
{
    *out = (nmf_bound_anchor_t){0};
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
    if (status == NMO_OK)
        *out = nmf_anchor_find_port(ports, label, numbered, index);
    nmf_arena_release(&arena);
    return status;
}

static nmo_status_t bind_edge(const nmo_object_repository_t *repo, const nmo_behavior_state_t *root,
                               uint32_t source, uint32_t target, nmf_anchor_assertions_t query,
                               nmf_anchor_edge_t *out, nmf_report_t *r)
{
    nmf_arena_t arena = {0};
    nmf_anchor_edges_t edges;
    nmo_status_t status = nmf_snapshot_anchor_edges(repo, root, &arena, &edges);
    nmf_anchor_match_t match = status == NMO_OK
        ? nmf_anchor_find_edge(edges, source, target, query, out) : NMF_ANCHOR_MISSING;
    nmf_arena_release(&arena);
    NMO_RETURN_IF_ERROR(status);
    if (match == NMF_ANCHOR_AMBIGUOUS)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: ambiguous edge");
    if (match == NMF_ANCHOR_MISSING)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: no edge matches the endpoints, file ID and delay assertions");
    return NMO_OK;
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
static bool behavior_ref(const nmf_ast_item_t *v)
{
    if (ref_of(v, "node"))
        return v->as.ref.type.count || v->as.ref.prototype_guid;
    return ref_of(v, "graph") && !v->as.ref.type.count && !v->as.ref.prototype_guid;
}
static bool read_only_overlay(nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++)
        if (!ref_of(items.data[i], "node") && !ref_of(items.data[i], "graph"))
            return false;
    return true;
}
static bool port_of(const nmf_ast_item_t *v, nmf_port_kind_t lane)
{
    return v->kind == NMF_ITEM_PORT && v->as.port.lane == lane;
}
static bool bridge_body(const nmf_ast_item_t *graph, nmf_bridge_labels_t *labels)
{
    if (graph->kind != NMF_ITEM_GRAPH || graph->annotations)
        return false;
    nmf_ast_items_t gi = graph->as.graph.items;
    if (gi.count != 5 || !port_of(gi.data[0], NMF_PORT_IN) || !port_of(gi.data[1], NMF_PORT_OUT) ||
        gi.data[2]->kind != NMF_ITEM_NODE || !gi.data[2]->as.node.exact ||
        gi.data[2]->as.node.priority.present || gi.data[2]->annotations ||
        !(gi.data[2]->as.node.prototype_guid ? nmo_guid_equals(nmf_libnmo_guid(gi.data[2]->as.node.guid), nop)
                                           : eq(nmf_type_leaf(gi.data[2]->as.node.type), "Nop")))
        return false;
    nmf_ast_items_t ni = gi.data[2]->as.node.body;
    if (ni.count != 2 || !port_of(ni.data[0], NMF_PORT_IN) || !port_of(ni.data[1], NMF_PORT_OUT))
        return false;
    const char *gin = gi.data[0]->as.port.name.text.data, *gout = gi.data[1]->as.port.name.text.data,
               *nn = gi.data[2]->as.node.name.text.data;
    const char *nin = ni.data[0]->as.port.name.text.data, *nout = ni.data[1]->as.port.name.text.data;
    if (!gin || !gout || !nn || !nin || !nout || eq(gin, gout) || eq(gin, nn) || eq(gout, nn) ||
        eq(nin, nout) || !connection(gi.data[3], gin, NULL, NULL, nn, "in", NULL) ||
        !connection(gi.data[4], nn, "out", NULL, gout, NULL, NULL))
        return false;
    if (labels)
        *labels = (nmf_bridge_labels_t){.graph_name = graph->as.graph.name.text.data, .node_name = nn,
                                       .graph_in = gin, .graph_out = gout, .node_in = nin, .node_out = nout};
    return true;
}

static bool edge_assertions(const nmf_ast_arguments_t *edge, nmf_anchor_assertions_t *q)
{
    if (!edge || edge->count < 2 || edge->count > 5 || edge->items[0].key || edge->items[1].key)
        return false;
    for (size_t i = 2; i < edge->count; i++) {
        const nmf_ast_argument_t *arg = &edge->items[i];
        if (!arg->key || arg->key->kind != NMF_EXPR_PATH || arg->key->as.path.count)
            return false;
        const char *name = arg->key->as.path.name.text.data;
        int64_t n;
        if (eq(name, "file_id") && !q->file_id) {
            uint64_t id;
            if (!nmf_literal_unsigned(arg->value, &id) || !id || id > UINT32_MAX)
                return false;
            q->file_id = (uint32_t)id;
        } else if (!nmf_static_int(arg->value, &n) || n < INT16_MIN || n > INT16_MAX) {
            return false;
        } else if (eq(name, "initial_delay") && !q->has_initial) {
            q->initial = (int16_t)n;
            q->has_initial = true;
        } else if (eq(name, "current_delay") && !q->has_current) {
            q->current = (int16_t)n;
            q->has_current = true;
        } else
            return false;
    }
    return true;
}
/* Whether a source is anchored: exact objects, documents or scripts, after the libraries it
 * imports by name for the instances it writes as nodes. */
static bool anchored(const nmf_ast_t *ast)
{
    size_t i = 0;
    while (i < ast->root_count && ast->roots[i]->kind == NMF_ROOT_IMPORT &&
           ast->roots[i]->as.import.library)
        i++;
    return i == ast->root_count || ast->roots[i]->kind == NMF_ROOT_EXACT_OBJECT ||
           ast->roots[i]->kind == NMF_ROOT_EXACT_DOCUMENT ||
           ast->roots[i]->kind == NMF_ROOT_EXACT_SCRIPT;
}
static nmo_status_t plan_build(nmo_document_t *workspace, const char *sha, const nmf_ast_t *ast,
                               const nmf_instances_t *instances, nmf_plan_t *plan,
                               nmf_report_t *r, bool analyze, bool structural)
{
    if (nmf_doc_authored(ast))
        return nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                         "E_FLOW_PRECONDITION: An anchored document needs a 64-digit base_sha256. "
                         "Use compile --new for object creation and symbolic script owners");
    if (anchored(ast)) {
        NMO_RETURN_IF_ERROR(nmf_complete_plan(workspace, sha, ast, instances, plan, r));
        return analyze ? nmf_schedule_analyze(workspace, plan, r)
                       : nmf_region_fingerprint(workspace, plan);
    }
    const nmf_ast_root_t *overlay = ast->roots[0];
    if (overlay->kind == NMF_ROOT_OBJECT_OVERLAY) {
        NMO_RETURN_IF_ERROR(nmf_scene_overlay_plan(workspace, sha, ast, plan, r));
        return analyze ? nmf_schedule_analyze(workspace, plan, r) : NMO_OK;
    }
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
    nmf_bound_anchor_t script = {0};
    NMO_RETURN_IF_ERROR(nmf_bind_script_root(workspace, overlay, sha, &script, r));
    nmo_document_t *doc = workspace;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = nmo_object_repository_find_by_id(repo, script.identity);
    if (read_only_overlay(items)) {
        for (size_t i = 0; i < items.count; i++) {
            const nmf_ast_item_t *ref = items.data[i];
            for (size_t j = 0; j < i; j++)
                if (nmf_text_equal(ref->as.ref.name.text, items.data[j]->as.ref.name.text))
                    return nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                                     "E_FLOW_BINDING: duplicate declaration name in overlay");
            NMO_RETURN_IF_ERROR(nmf_validate_read_ref(doc, script.file_id, sha, overlay, ref, r));
        }
        plan->kind = NMF_KEEP;
        if (r) {
            r->roots = 1;
            r->objects = nmo_object_repository_get_count(repo);
        }
        return analyze ? nmf_schedule_analyze(workspace, plan, r)
                       : nmf_region_fingerprint(workspace, plan);
    }
    NMO_RETURN_IF_ERROR(nmf_prepare_interfaces(repo));
    /* Two bound endpoints, the edge between them, its removal, the graph that
     * takes its place and the two connections through that graph. */
    if (items.count != 7)
        goto shape;
    const nmf_ast_item_t *sr = items.data[0], *tr = items.data[1], *lr = items.data[2],
                          *del = items.data[3], *graph = items.data[4];
    if (!behavior_ref(sr) || !behavior_ref(tr) ||
        (!structural && (!ref_of(sr, "node") || !ref_of(tr, "graph"))) ||
        !ref_of(lr, "edge") || lr->as.ref.type.count ||
        del->kind != NMF_ITEM_DELETE)
        goto shape;
    nmf_bridge_labels_t labels;
    if (!bridge_body(graph, &labels))
        goto shape;
    const char *sn = sr->as.ref.name.text.data, *tn = tr->as.ref.name.text.data,
               *ln = lr->as.ref.name.text.data, *gn = labels.graph_name;
    if (!nmf_name_is(del->as.remove, ln) || !sn || !tn || !ln || !gn || eq(sn, tn) || eq(sn, ln) ||
        eq(sn, gn) || eq(tn, ln) || eq(tn, gn) || eq(ln, gn))
        goto shape;
    const nmf_ast_arguments_t *edge = NULL;
    nmf_anchor_assertions_t query = {0};
    const char *selector = nmf_literal_call(lr->as.ref.selector, &edge);
    if (!selector || !eq(selector, "edge") || !edge_assertions(edge, &query))
        return nmf_error(r, NMO_ERR_INVALID_ARGUMENT, "E_FLOW_BINDING: invalid saved edge assertions");
    const nmf_ast_expr_t *se = edge->items[0].value, *te = edge->items[1].value;
    nmf_ast_item_t in_edge, out_edge;
    if (!single_arrow(items.data[5], &in_edge) || !single_arrow(items.data[6], &out_edge))
        goto shape;
    const nmf_ast_item_t *enter = &in_edge, *leave = &out_edge;
    if (se->kind != NMF_EXPR_PATH || !nmf_name_is(se->as.path.name, sn) ||
        te->kind != NMF_EXPR_PATH || !nmf_name_is(te->as.path.name, tn) ||
        !nmf_ast_expr_equal(enter->as.connect.from, se) ||
        !endpoint(enter->as.connect.to, gn, "in", NULL) ||
        !endpoint(leave->as.connect.from, gn, "out", NULL) ||
        !nmf_ast_expr_equal(leave->as.connect.to, te))
        goto shape;
    /* The entry inherits the consumed edge's saved countdown. Neither
     * boundary is an independent path declared inside the replacement. */
    const nmf_ast_item_t *boundary[] = {enter, leave};
    for (size_t i = 0; i < 2; ++i) {
        const nmf_ast_item_t *v = boundary[i];
        if (v->as.connect.visits || v->as.connect.delays || v->as.connect.name.text.size ||
            v->as.connect.loops || v->as.connect.delivery)
            return nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                             "E_FLOW_BINDING: region boundaries inherit the saved edge; "
                             "declare additional paths inside the region");
    }
    nmf_arena_t anchor_arena = {0};
    nmf_anchor_objects_t children;
    nmo_object_t *source = NULL, *target = NULL, *from_graph = NULL, *to_graph = NULL;
    path_ancestors_t ancestors = {0};
    NMO_RETURN_IF_ERROR(bind_path(repo, root, sr->as.ref.selector, sha, overlay, &source, &from_graph, &ancestors, r));
    NMO_RETURN_IF_ERROR(bind_path(repo, root, tr->as.ref.selector, sha, overlay, &target, &to_graph, NULL, r));
    if (from_graph != to_graph || !from_graph || !from_graph->file_id)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                         "E_FLOW_BINDING: region endpoints must belong to the same saved parent graph");
    root = from_graph;
    nmo_behavior_state_t *rs = root->state;
    nmf_bridge_anchors_t anchors = {.root = {root->id, root->file_id}};
    nmo_status_t status = nmf_snapshot_anchor_lane(repo, rs, NMF_ANCHOR_CHILDREN, &anchor_arena,
                                                   &children);
    bool graph_exists = status == NMO_OK && nmf_anchor_has_name(children, gn);
    nmf_arena_release(&anchor_arena);
    NMO_RETURN_IF_ERROR(status);
    if (source == target)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: distinct direct-child refs required");
    nmo_behavior_state_t *ss = source->state, *ts = target->state;
    const nmo_behavior_registry_t *registry =
        nmo_context_get_bb_registry(nmo_document_get_context(doc));
    const nmo_behavior_proto_t *np = nmo_behavior_registry_find(registry, nop);
    if (!matches_behavior_ref(sr, ss, registry) || !matches_behavior_ref(tr, ts, registry) || !np ||
        np->version != 65536 || np->compatible_class_id != 19 || np->behavior_flags != 384 ||
        np->input_count != 1 || np->output_count != 1 || np->input_param_count ||
        np->output_param_count || np->local_param_count || np->setting_count)
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: prototype/version/port catalog mismatch");
    NMO_RETURN_IF_ERROR(bind_port(repo, source, true, se, &anchors.source));
    NMO_RETURN_IF_ERROR(bind_port(repo, target, false, te, &anchors.target));
    if (!anchors.source.identity || !anchors.target.identity)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_BINDING: control port selector must be unique");
    if (graph_exists)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: graph name already exists; Phase 1C replay is unavailable");
    nmf_anchor_edge_t selected;
    NMO_RETURN_IF_ERROR(bind_edge(repo, rs, anchors.source.identity, anchors.target.identity, query, &selected, r));
    anchors.consumed = (nmf_bound_anchor_t){selected.identity, selected.file_id};
    int16_t initial = selected.initial_delay, current = selected.current_delay;
    if (!structural && (initial || current))
        goto shape;
    if (root->fidelity_canonical || root->fidelity_unserializable || rs->use_legacy_identifiers ||
        (rs->interface_chunk && !rs->interface_data))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: edited parent has unmodeled/legacy state or layout "
                          "(residue=%d, unserializable=%d, legacy=%d, interface=%d/%d)",
                          root->fidelity_canonical != NULL, root->fidelity_unserializable,
                          rs->use_legacy_identifiers, rs->has_interface,
                          rs->interface_data != NULL);
    nmo_object_t *old = nmo_object_repository_find_by_id(repo, anchors.consumed.identity);
    nmo_object_t *from = nmo_object_repository_find_by_id(repo, anchors.source.identity);
    nmo_object_t *to = nmo_object_repository_find_by_id(repo, anchors.target.identity);
    const nmo_object_t *layout = NULL;
    for (size_t i = ancestors.count; i && !layout; i--) {
        const nmo_object_t *holder = ancestors.items[i - 1];
        bool routed;
        NMO_RETURN_IF_ERROR(nmf_layout_preflight(doc, holder, root, old, from, to, &routed, r));
        if (routed)
            layout = holder;
    }
    NMO_RETURN_IF_ERROR(nmf_check_external_link_refs(doc, root, old, layout, r));
    NMO_RETURN_IF_ERROR(nmf_core_status(NULL, nmf_region_plan_bridge(&anchors, &labels, layout != NULL, plan), NULL));
    plan->anchor_initial_delay = initial;
    plan->anchor_current_delay = current;
    if (script.file_id != root->file_id)
        plan->script_file_id = script.file_id;
    if (layout && layout != root)
        plan->layout_file_id = layout->file_id;
    if (r) {
        r->roots = 1;
        r->objects = nmo_object_repository_get_count(repo);
        r->changed_objects = 1 + (plan->layout_file_id != 0);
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

nmo_status_t nmf_plan_build(nmo_document_t *w, const char *sha, const nmf_ast_t *ast,
                            const nmf_instances_t *instances, nmf_plan_t *p, nmf_report_t *r)
{
    if (nmf_ast_has_behavior(ast))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: RTL needs a managed region or a complete new script");
    /* An anchored source imports the libraries of the nodes it writes. */
    if (nmf_ast_has_imports(ast) && !anchored(ast))
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: imports require managed file compilation");
    return plan_build(w, sha, ast, instances, p, r, true, false);
}
nmo_status_t nmf_plan_structure(nmo_document_t *w, const char *sha, const nmf_ast_t *ast,
                                 nmf_plan_t *p, nmf_report_t *r, bool structural)
{
    return plan_build(w, sha, ast, NULL, p, r, false, structural);
}

typedef struct bridge_transaction {
    nmo_script_edit_tx_t *tx;
    const nmo_object_repository_t *repo;
} bridge_transaction_t;

static int add_bridge_relay(void *user, nmf_object_t graph, const char *name,
                             nmf_object_t *input, nmf_object_t *output)
{
    const bridge_transaction_t *bridge = user;
    nmo_object_id_t node = 0;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node(bridge->tx, (uint32_t)graph, nop, name, &node));
    const nmo_object_t *relay = nmo_object_repository_find_by_id(bridge->repo, node);
    const nmo_behavior_state_t *state = relay ? relay->state : NULL;
    if (!state)
        return NMO_ERR_INVALID_STATE;
    *input = nmo_behavior_ref_array_get_id(&state->inputs, 0);
    *output = nmo_behavior_ref_array_get_id(&state->outputs, 0);
    return NMO_OK;
}

static int rename_bridge_pulse(void *user, nmf_object_t port, const char *name)
{
    const bridge_transaction_t *bridge = user;
    return nmo_script_edit_rename_io(bridge->tx, (uint32_t)port, name);
}

static size_t bridge_object_count(void *user)
{
    const bridge_transaction_t *bridge = user;
    return nmo_object_repository_get_count(bridge->repo);
}

static uint32_t bridge_object_at(void *user, size_t index)
{
    const bridge_transaction_t *bridge = user;
    return nmo_object_repository_get_by_index(bridge->repo, index)->id;
}

/* Give Local `id` the value an edit says it has afterwards. */
static nmo_status_t set_value(nmo_script_edit_tx_t *tx, const nmo_object_repository_t *repo, nmo_object_id_t id,
                              const nmf_value_edit_t *edit)
{
    switch (edit->store) {
    case NMF_STORED_BYTES:
        /* A string may change its length: libnmo resizes it when set as text. */
        if (nmf_guid_equal(edit->type, NMF_GUID_STRING))
            return nmo_script_edit_set_parameter_value(tx, id, (const char *)edit->after);
        return nmo_script_edit_set_parameter_bytes(tx, id, edit->after, edit->after_size);
    case NMF_STORED_CHUNK:
        return nmo_script_edit_set_parameter_subchunk(tx, id, edit->after, edit->after_size);
    case NMF_STORED_OBJECT: {
        const nmo_object_t *target = edit->after_entry ? by_file(repo, edit->after_entry) : NULL;
        if (edit->after_entry && !target)
            return NMO_ERR_NOT_FOUND;
        return nmo_script_edit_set_parameter_object(tx, id, target ? target->id : 0);
    }
    case NMF_STORED_MANAGER: {
        /* libnmo takes a manager entry as text. */
        nmf_buffer_t text = {0};
        nmf_printf(&text, "manager{%08x-%08x}:%u", edit->manager.d1, edit->manager.d2, edit->after_entry);
        nmf_append(&text, "", 1);
        nmo_status_t status = text.failed ? NMO_ERR_NOMEM : nmo_script_edit_set_parameter_value(tx, id, text.data);
        free(text.data);
        return status;
    }
    }
    return NMO_ERR_INVALID_ARGUMENT;
}

nmo_status_t nmf_plan_apply(nmo_behavior_execution_t *e, nmf_plan_t *p, nmf_report_t *r)
{
    nmo_document_t *doc = nmo_behavior_execution_document(e);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    if (p->kind == NMF_KEEP)
        return NMO_OK;
    if (p->kind == NMF_OBJECT_FIELD)
        return nmf_scene_overlay_apply(repo, tx, p, r);
    if (p->kind == NMF_VALUE) {
        p->value_ids = calloc(p->value_count, sizeof(*p->value_ids));
        if (!p->value_ids)
            return NMO_ERR_NOMEM;
        for (size_t i = 0; i < p->value_count; ++i) {
            const nmf_value_edit_t *edit = &p->values[i];
            nmo_object_t *o = by_file(repo, edit->file_id);
            if (!o)
                return NMO_ERR_NOT_FOUND;
            NMO_RETURN_IF_ERROR(set_value(tx, repo, o->id, edit));
            p->value_ids[i] = o->id;
        }
        /* The serializer requires increasing runtime IDs. Loaded IDs
         * need not follow the file ID order used by the fingerprint. */
        qsort(p->value_ids, p->value_count, sizeof(*p->value_ids), nmf_plan_compare_ids);
        p->changed_count = p->value_count;
        return NMO_OK;
    }
    nmo_object_t *root = by_file(repo, p->root_file_id), *old = by_file(repo, p->link_file_id);
    nmo_object_t *from = by_file(repo, p->source_file_id), *to = by_file(repo, p->target_file_id);
    if (!root || !old || !from || !to)
        return NMO_ERR_NOT_FOUND;
    const nmf_bridge_runtime_t ids = {.root = root->id, .consumed = old->id,
                                      .source = from->id, .target = to->id};
    const nmf_builder_t builder = nmf_libnmo_builder(tx);
    bridge_transaction_t bridge = {tx, repo};
    const nmf_bridge_edit_port_t port = {
        .builder = &builder, .user = &bridge, .relay = add_bridge_relay,
        .rename_pulse = rename_bridge_pulse, .object_count = bridge_object_count, .object_at = bridge_object_at,
    };
    int host_status = 0;
    nmf_status_t status = nmf_region_apply_bridge(&port, ids, p, &host_status);
    if (status == NMF_HOST_FAILED)
        return (nmo_status_t)host_status;
    if (status == NMF_INVALID_SOURCE)
        return nmf_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_DELTA: bridge must create exactly ten objects");
    NMO_RETURN_IF_ERROR(nmf_core_status(NULL, status, NULL));
    if (p->layout_file_id) {
        const nmo_object_t *layout = by_file(repo, p->layout_file_id);
        if (!layout)
            return NMO_ERR_NOT_FOUND;
        size_t i = p->changed_count++;
        while (i && p->changed[i - 1] > layout->id) {
            p->changed[i] = p->changed[i - 1];
            i--;
        }
        p->changed[i] = layout->id;
    }
    return nmf_layout_apply(e, p, r);
}
