/* General static pulse graphs. The role ledger is independent of live membership
 * and native runtime IDs; every declaration path keeps its file identity. */
#include "structure.h"
#include "../../src/regions/ledger.h"
#include "../../src/build/ports.h"
#include "../../src/build/region_source.h"
#include "../../src/build/script.h"
#include "storage.h"
#include "../../src/artifacts/manifest.h"
#include "behavior/nmo_script_model.h"
#include "type/nmo_object_guids.h"
#include "type/nmo_param_guids.h"
#include "type/nmo_type_system.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/builtin/nmo_sound_schemas.h"
#include "type/nmo_type_guids.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "runtime/nmo_workspace.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "format/nmo_interface_edit.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmf_report_t *r, const char *s)
{
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_STRUCTURE: %s", s);
}

static nmo_object_t *object(nmo_object_repository_t *r, uint32_t id)
{
    return nmo_object_repository_find_by_id(r, id);
}
static nmo_object_t *file(nmo_object_repository_t *r, uint32_t id)
{
    return nmo_object_repository_find_by_file_id(r, id);
}
nmf_structure_t *nmf_structure_create(void)
{
    nmf_libnmo_structure_t *bound = calloc(1, sizeof(*bound));
    return bound ? &bound->build : NULL;
}
void nmf_structure_destroy(nmf_structure_t *s)
{
    if (!s)
        return;
    nmf_libnmo_structure_t *bound = nmf_libnmo_structure(s);
    nmf_structure_release(s);
    free(bound->resource_effects);
    nmo_arena_destroy(bound->value_arena);
    free(bound);
}
/* Give a structure the context it is checked against and the libraries its
 * behaviors are built from; its prototypes come from that context's
 * catalog. */
static void attach(nmf_structure_t *s, nmo_context_t *ctx, const nmf_libraries_t *libraries)
{
    nmf_libnmo_structure_t *bound = nmf_libnmo_structure(s);
    if (bound->ctx != ctx || bound->libraries != libraries) {
        nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
        nmf_prototypes_release(&s->prototypes);
        nmf_prototypes_init(&s->prototypes, &catalog, libraries);
    }
    bound->ctx = ctx;
    bound->libraries = libraries;
}
size_t nmf_structure_count(const nmf_region_item_t *v)
{
    if (!v->structure)
        return 10;
    size_t n = 0;
    for (size_t i = 0; i < v->structure->count; ++i)
        n += v->structure->roles[i].present;
    return n;
}
nmo_status_t nmf_structure_upgrade(nmf_ledger_t *c, nmf_report_t *r)
{
    if (c->protocol >= 3)
        return NMO_OK;
    for (size_t i = 0; i < c->count; ++i) {
        c->items[i].seed_source = strdup(c->items[i].source);
        if (!c->items[i].seed_source)
            return NMO_ERR_NOMEM;
    }
    c->protocol = 3;
    (void)r;
    return NMO_OK;
}

static size_t region_role_limit(unsigned protocol)
{
    /* Stateful lowering includes the full native BB, parameter and link records. */
    return protocol >= NMF_NATIVE_TIME_LEDGER ? 2048u : NMF_ROLE_LIMIT;
}

static bool behavior_kind(nmf_role_kind_t k)
{
    return k <= NMF_ROLE_NOP || k == NMF_ROLE_NATIVE;
}
static bool native_kind(nmf_role_kind_t k)
{
    return k == NMF_ROLE_NOP || k == NMF_ROLE_NATIVE;
}
/* The present roles under one parent whose kind is in `kinds`, a bit per
 * nmf_role_kind_t, by their order and then by their position. */
typedef struct role_member {
    size_t order;
    int index;
} role_member_t;
static int member_order(const void *a, const void *b)
{
    const role_member_t *x = a, *y = b;
    return x->order != y->order ? (x->order < y->order ? -1 : 1) : x->index - y->index;
}
static bool members(const nmf_structure_t *s, int parent, unsigned kinds, role_member_t **out,
                    size_t *count)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *v = &s->roles[i];
        n += v->present && v->parent == parent && (kinds >> v->kind & 1u) && v->order < s->count;
    }
    role_member_t *list = malloc((n + 1) * sizeof(*list));
    if (!list)
        return false;
    n = 0;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *v = &s->roles[i];
        if (v->present && v->parent == parent && (kinds >> v->kind & 1u) && v->order < s->count)
            list[n++] = (role_member_t){v->order, (int)i};
    }
    qsort(list, n, sizeof(*list), member_order);
    *out = list;
    *count = n;
    return true;
}
/* What a region or a script of this level may grow to. */
static void limit(nmf_structure_t *s)
{
    s->limits.roles = region_role_limit(s->protocol);
    s->limits.wires = NMF_STRUCT_TOTAL_LIMIT;
    s->limits.storage = 16u * 1024u * 1024u;
}
/* Make the structure from a region. Messages may be addressed to the saved
 * objects of `origin`; NULL for none. */
static nmo_status_t build(nmf_structure_t *s, const nmo_object_repository_t *origin,
                          const nmf_ast_t *ast, nmf_report_t *r)
{
    const nmf_libnmo_origin_t saved = {nmf_libnmo_structure(s)->ctx, origin};
    const nmf_objects_t objects = nmf_libnmo_objects(&saved);
    nmf_diagnostic_t d = {0};
    limit(s);
    nmf_status_t status = nmf_region_source_declare(s, &objects, ast, r ? &d : NULL);
    return nmf_core_status(r, status, &d);
}
/* Build from the text of a region. */
static nmo_status_t build_source(nmf_structure_t *s, const char *source, nmf_report_t *r)
{
    nmf_ast_t *tree = NULL;
    NMO_RETURN_IF_ERROR(nmf_region_parse(source, &tree, r));
    nmo_status_t status = build(s, NULL, tree, r);
    nmf_ast_destroy(tree);
    return status;
}
/* A synthetic ONE-Nop body reuses the established anchor/reference gate only.
 * The actual instantiated topology has its own independent role oracle. */
static nmf_ast_t *anchor_ast(const nmf_ast_t *ast, nmf_report_t *r)
{
    static const char unit[] =
        "overlay Probe on script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:link="
        "edge(src.out[0],dst.in[0],delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate;out Done;node relay:Nop {in Activate;out Done;}link "
        "Activate -> relay.in[0];link relay.out[0] -> Done;}link src.out[0] -> "
        "bridge.in[0];link bridge.out[0] -> dst.in[0];}";
    const nmf_ast_root_t *root = ast->root_count ? ast->roots[0] : NULL;
    if (!root || root->kind != NMF_ROOT_OVERLAY || root->as.overlay.items.count < 7 ||
        root->as.overlay.items.data[4]->kind != NMF_ITEM_GRAPH ||
        root->as.overlay.items.data[5]->kind != NMF_ITEM_CONNECT ||
        root->as.overlay.items.data[6]->kind != NMF_ITEM_CONNECT)
        return NULL;
    nmf_ast_t *d = NULL;
    if (nmf_source_parse((nmf_source_t){NULL, unit, sizeof(unit) - 1}, &d, r) != NMO_OK)
        return NULL;
    /* The probe borrows the region's own declarations, which outlive it. */
    nmf_ast_root_t *probe = d->roots[0];
    nmf_ast_item_t **orig = root->as.overlay.items.data, **list = probe->as.overlay.items.data;
    probe->name = root->name;
    probe->as.overlay.selector = root->as.overlay.selector;
    probe->attributes = root->attributes;
    probe->attribute_count = root->attribute_count;
    for (size_t i = 0; i < 4; ++i)
        list[i] = orig[i];
    list[4]->as.graph.name = orig[4]->as.graph.name;
    /* The boundary may name its port by label; the probe's has only one. */
    nmf_ast_expr_t *first = list[5]->as.connect.to->as.path.postfix[0].as.port.index;
    for (size_t i = 5; i < 7; ++i) {
        const nmf_ast_expr_t *written = i == 5 ? orig[i]->as.connect.to : orig[i]->as.connect.from;
        nmf_ast_item_t *edge = nmf_arena_alloc(&d->arena, sizeof(*edge));
        nmf_ast_expr_t *end = nmf_arena_alloc(&d->arena, sizeof(*end));
        size_t steps = written->kind == NMF_EXPR_PATH ? written->as.path.count : 0;
        nmf_ast_postfix_t *postfix =
            nmf_arena_alloc(&d->arena, (steps ? steps : 1) * sizeof(*postfix));
        if (!edge || !end || !postfix) {
            nmf_ast_destroy(d);
            return NULL;
        }
        *edge = *orig[i];
        *end = *written;
        if (steps) {
            memcpy(postfix, written->as.path.postfix, steps * sizeof(*postfix));
            if (postfix[steps - 1].kind == NMF_POSTFIX_PORT)
                postfix[steps - 1].as.port.index = first;
            end->as.path.postfix = postfix;
        }
        if (i == 5)
            edge->as.connect.to = end;
        else
            edge->as.connect.from = end;
        list[i] = edge;
    }
    return d;
}
static uint32_t fixed_array_target(nmo_object_repository_t *repo, nmo_object_id_t id)
{
    for (unsigned depth = 0; id && depth < 32; ++depth) {
        const nmo_object_t *o = object(repo, id);
        if (!o || !o->state)
            break;
        if (o->class_id == NMO_CID_PARAMETERIN) {
            id = nmo_parameterin_source_id(o->state);
            continue;
        }
        if (o->class_id == NMO_CID_PARAMETERLOCAL || o->class_id == NMO_CID_PARAMETER) {
            const nmo_parameter_state_t *p = o->state;
            if (nmo_guid_equals(p->type_guid, CKPGUID_DATAARRAY))
                return nmf_file_id(repo, nmo_parameter_object_id(p));
        }
        break;
    }
    return 0; /* No statically known target. */
}
static bool native_peer_conflict(const nmo_script_model_t *model, nmo_object_repository_t *repo,
                                 const nmo_script_node_t *node,
                                 const nmf_libnmo_structure_t *s, unsigned depth)
{
    if (!node || depth > 32)
        return true;
    if ((node->flags & CKBEHAVIOR_USEFUNCTION) && node->compatible_class_id == NMO_CID_DATAARRAY) {
        const nmo_object_t *o = object(repo, node->id);
        uint32_t target = o && o->state
                              ? fixed_array_target(repo, nmo_behavior_target_parameter_id(o->state))
                              : 0;
        bool reads_only = nmo_guid_equals(node->prototype_guid, NMO_GUID(0x33b99f51u, 0x07d95c45u));
        for (size_t i = 0; i < s->resource_effect_count; ++i)
            if (s->resource_effects[i].column >= 0 &&
                (!target || target == s->resource_effects[i].file_id) &&
                (!reads_only || s->resource_effects[i].write))
                return true;
    }
    size_t count;
    const nmo_object_id_t *children = nmo_script_model_children(model, &count);
    for (size_t i = 0; i < node->child_count; ++i)
        if (native_peer_conflict(model, repo,
                                 nmo_script_model_find_node(model, children[node->first_child + i]),
                                 s, depth + 1))
            return true;
    return false;
}
static nmo_status_t check_native_array_peers(nmo_workspace_t *w, const nmf_plan_t *plan,
                                             const nmf_libnmo_structure_t *s, nmf_report_t *r)
{
    if (!s->resource_effect_count)
        return NMO_OK;
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    const nmo_object_t *source = file(repo, plan->source_file_id);
    if (!source)
        return NMO_ERR_VALIDATION_FAILED;
    nmo_script_model_t *model = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_model_build(w, &model));
    size_t count;
    const nmo_script_link_t *const *links =
        nmo_script_model_links_from_io(model, source->id, &count);
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < count; ++i) {
        const nmo_script_link_t *link = links[i];
        if (nmf_file_id(repo, link->id) == plan->link_file_id)
            continue;
        const nmo_script_node_t *peer = nmo_script_model_find_node(model, link->target_node_id);
        if (native_peer_conflict(model, repo, peer, s, 0)) {
            status =
                nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                           "E_FLOW_RTL_ARRAY: unordered native array effect on a sibling branch");
            break;
        }
    }
    nmo_script_model_destroy(model);
    return status;
}
static const nmf_resource_effect_t *conflicting_regions(const nmf_libnmo_structure_t *a,
                                                        const nmf_libnmo_structure_t *b)
{
    for (size_t i = 0; i < a->resource_effect_count; ++i)
        for (size_t j = 0; j < b->resource_effect_count; ++j) {
            const nmf_resource_effect_t *x = &a->resource_effects[i], *y = &b->resource_effects[j];
            if (x->file_id == y->file_id && x->column == y->column && (x->write || y->write))
                return x;
        }
    return NULL;
}
static nmo_status_t plan(nmo_workspace_t *w, const char *sha, nmf_region_item_t *v,
                         const nmf_libraries_t *libraries, nmf_report_t *r)
{
    nmf_plan_dispose(&v->plan);
    nmf_ast_t *ast = NULL;
    NMO_RETURN_IF_ERROR(nmf_region_parse(v->source, &ast, r));
    char *canonical = NULL;
    size_t canonical_size = 0;
    nmo_status_t printed = nmf_source_print(ast, &canonical, &canonical_size);
    bool exact = printed == NMO_OK && canonical && !strcmp(canonical, v->source);
    free(canonical);
    if (!exact) {
        nmf_ast_destroy(ast);
        return printed == NMO_OK ? fail(r, "noncanonical structural region declaration") : printed;
    }
    if (!v->structure) {
        v->structure = nmf_structure_create();
        if (!v->structure) {
            nmf_ast_destroy(ast);
            return NMO_ERR_NOMEM;
        }
    }
    attach(v->structure, nmo_document_get_context(nmo_workspace_get_document(w)), libraries);
    nmf_libnmo_structure(v->structure)->resource_effect_count = 0;
    nmo_status_t status = build(
        v->structure, nmo_document_get_repository(nmo_workspace_get_document(w)), ast, r);
    nmf_ast_t *probe = status == NMO_OK ? anchor_ast(ast, r) : NULL;
    nmf_report_t bound = {0};
    if (status == NMO_OK)
        status =
            probe ? nmf_plan_structure(w, sha, probe, &v->plan, &bound) : NMO_ERR_INVALID_ARGUMENT;
    if (status != NMO_OK)
        nmf_report_forward(r, &bound);
    nmf_report_release(&bound);
    if (status == NMO_OK && v->active)
        status = check_native_array_peers(w, &v->plan, nmf_libnmo_structure(v->structure), r);
    if (status == NMO_OK)
        status = nmf_storage_bind(w, v->structure, v->plan.link_file_id, r);
    if (status == NMO_OK) {
        nmf_structure_t *s = v->structure;
        free(v->plan.graph_in);
        v->plan.graph_in = strdup(s->roles[s->in].name);
        free(v->plan.graph_out);
        v->plan.graph_out = strdup(s->roles[s->out].name);
        v->plan.structure = s;
        nmf_buffer_t key = {0};
        const char *overlay = ast->roots[0]->name.text.data, *name = v->plan.graph_name;
        nmf_printf(&key, "script:%u/overlay:%zu:%s/graph:%zu:%s", v->plan.root_file_id,
                    strlen(overlay), overlay, strlen(name), name);
        char actual[65];
        nmf_sha256(key.data, key.size, actual);
        free(key.data);
        if (v->key[0] && strcmp(v->key, actual))
            status = fail(r, "region identity disagrees with its instantiated path");
        else
            memcpy(v->key, actual, 65);
        nmf_sha256(v->source, strlen(v->source), v->plan.region.after_sha256);
    }
    nmf_ast_destroy(probe);
    nmf_ast_destroy(ast);
    return status;
}
static nmo_status_t seed_roles(nmo_context_t *ctx, nmf_region_item_t *item,
                               const nmf_libraries_t *libraries, nmf_report_t *r)
{
    nmf_structure_t *expected = nmf_structure_create();
    if (!expected)
        return NMO_ERR_NOMEM;
    attach(expected, ctx, libraries);
    nmo_status_t status = build_source(expected, item->seed_source, r);
    if (status == NMO_OK && expected->count != 10)
        status = fail(r, "v2 seed does not describe ten bridge roles");
    if (status == NMO_OK && !item->structure) {
        item->structure = expected;
        expected = NULL;
    }
    if (status == NMO_OK) {
        nmf_structure_t *s = item->structure;
        if (s->count < 10)
            status = fail(r, "incomplete legacy role seed");
        for (size_t i = 0; i < 10 && status == NMO_OK; ++i) {
            if (expected && (!eq(s->roles[i].key, expected->roles[i].key) ||
                             s->roles[i].kind != expected->roles[i].kind))
                status = fail(r, "legacy role path differs from its original seed");
            if (s->roles[i].file_id && s->roles[i].file_id != item->ids[i])
                status = fail(r, "legacy role ID differs from its original allocation");
            s->roles[i].file_id = item->ids[i];
        }
        s->seeded = true;
    }
    nmf_structure_destroy(expected);
    return status;
}
nmo_status_t nmf_structure_prepare(nmo_workspace_t *w, const char *sha, nmf_ledger_t *c,
                                    nmf_report_t *r)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    uint64_t highest = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        uint32_t id = nmo_object_repository_get_by_index(repo, i)->file_id;
        if (id > highest)
            highest = id;
    }
    nmf_ledger_t *seeds = calloc(1, sizeof(*seeds));
    if (!seeds)
        return NMO_ERR_NOMEM;
    seeds->libraries = c->libraries;
    bool ended = false;
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < c->count; ++i) {
        nmf_region_item_t *v = &c->items[i];
        if (!v->seed_source) {
            ended = true;
            continue;
        }
        if (ended) {
            status = fail(r, "legacy seeds must form the original ledger prefix");
            break;
        }
        nmf_region_item_t *s = &seeds->items[seeds->count++];
        s->source = v->seed_source;
        s->legacy = v->legacy;
        memcpy(s->ids, v->ids, sizeof(s->ids));
    }
    if (status == NMO_OK)
        status = nmf_ledger_prepare(w, sha, seeds, r);
    for (size_t i = 0; i < seeds->count && status == NMO_OK; ++i) {
        nmf_region_item_t *v = &c->items[i];
        memcpy(v->ids, seeds->items[i].ids, sizeof(v->ids));
        for (size_t j = 0; j < 10; ++j)
            if (v->ids[j] > highest)
                highest = v->ids[j];
        status = seed_roles(nmo_document_get_context(nmo_workspace_get_document(w)), v,
                            c->libraries, r);
    }
    nmf_role_pool_t pool;
    size_t total = 0, storage_total = 0;
    if (c->count && !nmf_region_role_pool(&pool, highest, NMF_REGION_LIMIT,
                                          NMF_ROLE_LIMIT, region_role_limit(c->protocol)))
        status = fail(r, "persistent structure role identity space exhausted");
    for (size_t i = 0; i < c->count && status == NMO_OK; ++i) {
        nmf_region_item_t *v = &c->items[i];
        if (c->protocol == 3) {
            nmf_ast_t *source = NULL;
            status = nmf_region_parse(v->source, &source, r);
            if (status != NMO_OK)
                break;
            bool native = nmf_source_uses_native(source);
            nmf_ast_destroy(source);
            if (native) {
                status = fail(r, "v3 profile does not authorize native parameter structure");
                break;
            }
            if (v->structure)
                for (size_t j = 0; j < v->structure->count; j++)
                    if (v->structure->roles[j].kind > NMF_ROLE_LINK) {
                        status = fail(r, "v3 profile does not authorize native role kinds");
                        break;
                    }
            if (status != NMO_OK)
                break;
        }
        if (!v->structure) {
            v->structure = nmf_structure_create();
            if (!v->structure) {
                status = NMO_ERR_NOMEM;
                break;
            }
        }
        v->structure->protocol = c->protocol;
        nmf_libnmo_structure_t *bound = nmf_libnmo_structure(v->structure);
        if (!bound->value_arena)
            bound->value_arena = nmo_arena_create(NULL, 4096);
        if (!bound->value_arena) {
            status = NMO_ERR_NOMEM;
            break;
        }
        nmo_arena_reset(bound->value_arena);
        status = plan(w, sha, v, c->libraries, r);
        if (status != NMO_OK)
            break;
        storage_total += nmf_storage_size(v->structure);
        if (storage_total > 64u * 1024u * 1024u) {
            status = fail(r, "catalog storage exceeds 64 MiB");
            break;
        }
        if (v->seed_source &&
            !eq(v->plan.region.before_sha256, seeds->items[i].plan.region.before_sha256)) {
            status = fail(r, "instantiated region retargeted its legacy consumed anchor");
            break;
        }
        nmf_structure_t *s = v->structure;
        total += s->count;
        if (total > NMF_STRUCT_TOTAL_LIMIT) {
            status = fail(r, "total cumulative role limit exceeded");
            break;
        }
        for (size_t j = 0; j < s->count && status == NMO_OK; ++j) {
            nmf_role_t *p = &s->roles[j];
            /* Allocate additional entries after every legacy region stride. */
            uint32_t expected = v->seed_source && j < 10 ? v->ids[j]
                                : eq(p->key, "link.incoming")
                                    ? v->plan.link_file_id
                                    : nmf_region_role_id(&pool, i, j);
            if (p->file_id && p->file_id != expected)
                status = fail(r, "role ID disagrees with its reserved region birth slot");
            p->file_id = expected;
        }
        memset(v->plan.region.created_file_ids, 0, sizeof(v->plan.region.created_file_ids));
        for (size_t j = 0; j < s->count && j < 10; ++j)
            v->plan.region.created_file_ids[j] = s->roles[j].file_id;
        v->plan.region.identities_planned = true;
        for (size_t j = 0; j < i && status == NMO_OK; ++j) {
            nmf_region_item_t *other = &c->items[j];
            if (eq(other->key, v->key))
                status = fail(r, "duplicate region key");
            if (v->active && other->active && v->plan.root_file_id == other->plan.root_file_id &&
                (v->plan.link_file_id == other->plan.link_file_id ||
                 eq(v->plan.graph_name, other->plan.graph_name)))
                status = fail(r, "overlapping active regions");
            const nmf_resource_effect_t *conflict =
                v->active && other->active
                    ? conflicting_regions(bound, nmf_libnmo_structure(other->structure))
                    : NULL;
            if (conflict)
                status = nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                    conflict->column < 0
                        ? "E_FLOW_RTL_CONFLICT: active regions share entity file_id=%u"
                        : "E_FLOW_RTL_ARRAY: conflicting accesses in active regions (file_id=%u)",
                    conflict->file_id);
            if (v->active && other->active)
                for (size_t a = 0; a < s->count; ++a)
                    if (s->roles[a].present)
                        for (size_t b = 0; b < other->structure->count; ++b)
                            if (other->structure->roles[b].present &&
                                s->roles[a].file_id == other->structure->roles[b].file_id)
                                status = fail(r, "overlapping live role identities");
        }
    }
    for (size_t i = 0; i < seeds->count; ++i)
        seeds->items[i].source = NULL;
    nmf_ledger_dispose(seeds);
    free(seeds);
    return status;
}
static const char *kinds[] = {"graph", "nop",     "input",           "output",
                              "link",  "native",  "parameter_input", "parameter_output",
                              "local", "setting", "target", "clock_wave", "operation"};
yyjson_mut_val *nmf_structure_roles_write(yyjson_mut_doc *doc, const nmf_region_item_t *v)
{
    yyjson_mut_val *roles = yyjson_mut_arr(doc);
    nmf_structure_t *s = v->structure;
    for (size_t i = 0; i < s->count; ++i) {
        const nmf_role_t *p = &s->roles[i];
        yyjson_mut_val *o = yyjson_mut_obj(doc);
        bool ok = yyjson_mut_obj_add_strcpy(doc, o, "role", p->key) &&
                  yyjson_mut_obj_add_str(doc, o, "kind", kinds[p->kind]) &&
                  yyjson_mut_obj_add_uint(doc, o, "file_id", p->file_id) &&
                  yyjson_mut_obj_add_bool(doc, o, "present", p->present) &&
                  yyjson_mut_arr_append(roles, o);
        if (!ok)
            return NULL;
    }
    return roles;
}
nmo_status_t nmf_structure_roles_read(yyjson_val *value, nmf_region_item_t *v, unsigned protocol,
                                       nmf_report_t *r)
{
    if (protocol < 3 || !yyjson_is_arr(value) || !yyjson_arr_size(value) ||
        yyjson_arr_size(value) > region_role_limit(protocol))
        return fail(r, "invalid persistent structure role ledger");
    v->structure = nmf_structure_create();
    if (!v->structure)
        return NMO_ERR_NOMEM;
    nmf_structure_t *s = v->structure;
    size_t count = yyjson_arr_size(value);
    for (size_t i = 0; i < count; ++i) {
        yyjson_val *o = yyjson_arr_get(value, i);
        const char *key = yyjson_get_str(yyjson_obj_get(o, "role")),
                   *kind = yyjson_get_str(yyjson_obj_get(o, "kind"));
        uint64_t id = yyjson_get_uint(yyjson_obj_get(o, "file_id"));
        if (!key || !key[0] || !id || id >= UINT32_MAX ||
            !yyjson_is_uint(yyjson_obj_get(o, "file_id")) ||
            !yyjson_is_bool(yyjson_obj_get(o, "present")))
            return fail(r, "malformed role record");
        size_t k = 0;
        for (; k < sizeof(kinds) / sizeof(*kinds); ++k)
            if (eq(kind, kinds[k]))
                break;
        if (k == sizeof(kinds) / sizeof(*kinds) ||
            (k == NMF_ROLE_CLOCK_WAVE && protocol < NMF_NATIVE_FRAME_LEDGER))
            return fail(r, "unknown role kind");
        if (!nmf_structure_record(s, key, (nmf_role_kind_t)k, (uint32_t)id))
            return nmf_structure_find(s, key) >= 0 ? fail(r, "duplicate persistent role key")
                                                   : NMO_ERR_NOMEM;
    }
    return NMO_OK;
}
/* Ask the host for every role of the plan's structure. */
/* What became of handing roles to the host, as a status of libnmo. */
static nmo_status_t emitted(nmf_plan_t *p, nmf_status_t status, const nmf_emitted_t *made,
                            nmf_diagnostic_t *d, nmf_report_t *r)
{
    p->created_count += made->created;
    if (status != NMF_HOST_FAILED)
        return nmf_core_status(r, status, d);
    /* The host's own status goes on unchanged. */
    return nmf_report_core_error(r, (nmo_status_t)made->host_status, d);
}

static nmo_status_t boundary_link(const nmf_builder_t *b, nmf_structure_t *s, nmf_object_t root,
                                  nmf_object_t from, nmf_object_t to, int at, nmf_report_t *r)
{
    nmf_role_t *link = &s->roles[at];
    nmo_status_t status = (nmo_status_t)b->link(b->user, root, from, to, &link->id);
    if (status != NMO_OK && r) {
        nmf_diagnostic_t d = {0};
        nmf_core_error(&d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot build pulse link %s", link->key);
        nmf_structure_locate(s, &d, link->site);
        return nmf_report_core_error(r, status, &d);
    }
    return status;
}

static nmo_status_t apply_roles(const nmf_builder_t *b, const nmf_objects_t *objects,
                                nmf_object_t root_id, nmf_plan_t *p, nmf_report_t *r)
{
    nmf_diagnostic_t d = {0};
    nmf_emitted_t made;
    nmf_status_t status = nmf_structure_emit(p->structure, b, objects, root_id, &made,
                                             r ? &d : NULL);
    return emitted(p, status, &made, &d, r);
}
nmo_status_t nmf_structure_apply(nmo_behavior_execution_t *e, nmf_plan_t *p, nmf_report_t *r)
{
    nmf_structure_t *s = p->structure;
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    const nmf_libnmo_origin_t origin = {nmo_document_get_context(doc),
                                        nmo_document_get_repository(doc)};
    nmf_builder_t b = nmf_libnmo_builder(nmo_behavior_execution_transaction(e));
    nmf_objects_t objects = nmf_libnmo_objects(&origin);
    nmf_object_t root = objects.saved(objects.user, p->root_file_id),
                 old = objects.saved(objects.user, p->link_file_id),
                 from = objects.saved(objects.user, p->source_file_id),
                 to = objects.saved(objects.user, p->target_file_id);
    if (!root || !old || !from || !to)
        return fail(r, "original anchor disappeared");
    memset(p->created, 0, sizeof(p->created));
    p->created_count = 0;
    p->removed = (uint32_t)old;
    NMO_RETURN_IF_ERROR(apply_roles(&b, &objects, root, p, r));
    /* The region takes the place of the link it was anchored to. */
    NMO_RETURN_IF_ERROR((nmo_status_t)b.unlink(b.user, root, old));
    NMO_RETURN_IF_ERROR(boundary_link(&b, s, root, from, s->roles[s->in].id, s->incoming, r));
    p->created_count++;
    NMO_RETURN_IF_ERROR(boundary_link(&b, s, root, s->roles[s->out].id, to, s->outgoing, r));
    p->created_count++;
    p->created[0] = (uint32_t)s->roles[s->root].id;
    p->created[1] = (uint32_t)s->roles[s->in].id;
    p->created[2] = (uint32_t)s->roles[s->out].id;
    p->created[8] = (uint32_t)s->roles[s->incoming].id;
    p->created[9] = (uint32_t)s->roles[s->outgoing].id;
    return nmf_structure_layout_apply(e, p, r);
}
static bool lane_manifest(const nmo_array_t *a, const nmf_structure_t *s, int parent, int kind)
{
    static const unsigned kinds[] = {
        1u << NMF_ROLE_GRAPH | 1u << NMF_ROLE_NOP | 1u << NMF_ROLE_NATIVE,
        1u << NMF_ROLE_IN,
        1u << NMF_ROLE_OUT,
        1u << NMF_ROLE_LINK,
        1u << NMF_ROLE_PIN,
        1u << NMF_ROLE_POUT,
        1u << NMF_ROLE_LOCAL | 1u << NMF_ROLE_SETTING,
        1u << NMF_ROLE_OPERATION,
    };
    role_member_t *list;
    size_t count;
    if (!members(s, parent, kinds[kind], &list, &count))
        return false;
    bool same = count == a->count;
    for (size_t n = 0; same && n < count; n++) {
        const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)a->data + n;
        same = ref->ref.state == NMO_REF_RESOLVED && ref->ref.id == s->roles[list[n].index].id &&
               !ref->chunk;
    }
    free(list);
    return same;
}
/* An operation the host made: of its guid, in its graph, with the
 * parameters of its roles. The editor names it after its declaration, so
 * its name is not the role's. */
static bool operation_valid(const nmf_structure_t *s, int at, const nmo_object_t *o)
{
    const nmf_role_t *v = &s->roles[at];
    const nmo_parameteroperation_state_t *q = o->state;
    if (o->class_id != NMO_CID_PARAMETEROPERATION || !q || o->file_id || o->flags ||
        o->save_flags || o->chunk || o->type_guid.d1 || o->type_guid.d2 ||
        ((nmo_object_state_t *)o->state)->visibility_flags != NMO_CKOBJECT_VISIBLE ||
        !nmo_guid_equals(q->operation_guid, nmf_libnmo_guid(v->operation)) ||
        nmo_parameteroperation_owner_id(q) != s->roles[v->parent].id)
        return false;
    const nmo_object_id_t ids[3] = {nmo_parameteroperation_in1_id(q),
                                    nmo_parameteroperation_in2_id(q),
                                    nmo_parameteroperation_out_id(q)};
    size_t n = 0;
    for (int i = v->first_child; i >= 0; i = s->roles[i].next_sibling)
        if (n == 3 || s->roles[i].id != ids[n++] ||
            (s->roles[i].kind == NMF_ROLE_POUT) != (n == 3))
            return false;
    return n == 3;
}

bool nmf_structure_valid(nmo_object_repository_t *repo, const nmf_plan_t *p)
{
    const nmf_structure_t *s = p->structure;
    nmo_object_t *owner = NULL, *from = NULL, *to = NULL;
    if (!s->standalone) {
        owner = file(repo, p->root_file_id);
        from = file(repo, p->source_file_id);
        to = file(repo, p->target_file_id);
    }
    if (!s->standalone && (!owner || !from || !to))
        return false;
    size_t actual = 0;
    for (size_t i = 0; i < s->count; ++i) {
        const nmf_role_t *v = &s->roles[i];
        if (!v->present)
            continue;
        actual++;
        nmo_object_t *o = object(repo, v->id);
        if (v->kind == NMF_ROLE_OPERATION) {
            if (!o || !operation_valid(s, (int)i, o))
                return false;
            continue;
        }
        uint32_t cid = behavior_kind(v->kind)      ? NMO_CID_BEHAVIOR
                       : v->kind <= NMF_ROLE_OUT  ? NMO_CID_BEHAVIORIO
                       : v->kind == NMF_ROLE_LINK ? NMO_CID_BEHAVIORLINK
                       : (v->kind == NMF_ROLE_PIN || v->kind == NMF_ROLE_TARGET)
                           ? NMO_CID_PARAMETERIN
                       : v->kind == NMF_ROLE_POUT ? NMO_CID_PARAMETEROUT
                       : v->kind == NMF_ROLE_CLOCK_WAVE ? NMO_CID_WAVESOUND
                                                   : NMO_CID_PARAMETERLOCAL;
        if (!o || o->class_id != cid || !o->state || o->file_id || o->flags || o->save_flags ||
            o->chunk || o->type_guid.d1 || o->type_guid.d2 ||
            ((nmo_object_state_t *)o->state)->visibility_flags != NMO_CKOBJECT_VISIBLE ||
            (v->name ? !eq(o->name, v->name) : o->name != NULL))
            return false;
        if (behavior_kind(v->kind)) {
            const nmo_behavior_state_t *b = o->state;
            bool nop = native_kind(v->kind);
            bool root = s->standalone && (int)i == s->root;
            int32_t compatible =
                v->parent < 0
                    ? (root ? NMO_CID_BEOBJECT
                            : ((nmo_behavior_state_t *)owner->state)->compatible_class_id)
                    : ((nmo_behavior_state_t *)object(repo, s->roles[v->parent].id)->state)
                          ->compatible_class_id;
            if (b->runtime_flags || b->priority != v->priority || b->behavior_type || b->use_legacy_identifiers ||
                !lane_manifest(&b->operations, s, (int)i, 7) || b->has_interface || b->interface_chunk ||
                b->interface_data || b->has_single_activity || b->single_activity_flags)
                return false;
            if (b->flags != (nop ? (CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION |
                                    v->prototype->flags)
                                 : root ? CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST : 0) ||
                b->block_guid.d1 != (nop ? v->prototype->guid.d1 : 0) ||
                b->block_guid.d2 != (nop ? v->prototype->guid.d2 : 0) ||
                b->block_version !=
                    (nop ? (v->prototype->version ? v->prototype->version : 65536u) : 0) ||
                b->compatible_class_id != (nop ? v->prototype->compatible_class : compatible) ||
                nmo_behavior_owner_id(b) !=
                    (v->parent < 0 ? (root ? 0 : owner->id) : s->roles[v->parent].id) ||
                !b->has_save_flags)
                return false;
            int target = -1;
            for (size_t j = 0; j < s->count; j++)
                if (s->roles[j].present && s->roles[j].parent == (int)i &&
                    s->roles[j].kind == NMF_ROLE_TARGET)
                    target = (int)j;
            if (nmo_behavior_target_parameter_id(b) != (target < 0 ? 0 : s->roles[target].id))
                return false;
            uint32_t flags = 0;
            if (target >= 0)
                flags |= CK_STATESAVE_BEHAVIORTARGET;
            if (b->inputs.count)
                flags |= CK_STATESAVE_BEHAVIORINPUTS;
            if (b->outputs.count)
                flags |= CK_STATESAVE_BEHAVIOROUTPUTS;
            if (b->sub_behaviors.count)
                flags |= CK_STATESAVE_BEHAVIORSUBBEHAV;
            if (b->sub_behavior_links.count)
                flags |= CK_STATESAVE_BEHAVIORSUBLINKS;
            if (b->in_parameters.count)
                flags |= CK_STATESAVE_BEHAVIORINPARAMS;
            if (b->out_parameters.count)
                flags |= CK_STATESAVE_BEHAVIOROUTPARAMS;
            if (b->local_parameters.count)
                flags |= CK_STATESAVE_BEHAVIORLOCALPARAMS;
            if (b->operations.count)
                flags |= CK_STATESAVE_BEHAVIOROPERATIONS;
            if (!lane_manifest(&b->in_parameters, s, (int)i, 4) ||
                !lane_manifest(&b->out_parameters, s, (int)i, 5) ||
                !lane_manifest(&b->local_parameters, s, (int)i, 6))
                return false;
            if (b->save_flags != flags || !lane_manifest(&b->inputs, s, (int)i, 1) ||
                !lane_manifest(&b->outputs, s, (int)i, 2) ||
                !lane_manifest(&b->sub_behaviors, s, (int)i, 0) ||
                !lane_manifest(&b->sub_behavior_links, s, (int)i, 3))
                return false;
        } else if (v->kind <= NMF_ROLE_OUT) {
            const nmo_behaviorio_state_t *io = o->state;
            if (!io->has_flags ||
                io->old_flags !=
                    (v->kind == NMF_ROLE_IN ? NMO_BEHAVIORIO_OLD_IN : NMO_BEHAVIORIO_OLD_OUT))
                return false;
        } else if (v->kind == NMF_ROLE_CLOCK_WAVE) {
            const nmo_wavesound_state_t *wave = o->state;
            if (wave->base.file_name || wave->has_wave_file_name || wave->has_duration ||
                wave->has_data2 || nmo_ref_runtime_id(&wave->attached_object))
                return false;
        } else if (v->kind >= NMF_ROLE_PIN) {
            uint32_t parent = s->roles[v->parent].id;
            if (v->kind == NMF_ROLE_PIN || v->kind == NMF_ROLE_TARGET) {
                const nmo_parameterin_state_t *a = o->state;
                int source = -1;
                for (size_t j = 0; j < s->wire_count; j++)
                    if (s->wires[j].to == (int)i)
                        source = s->wires[j].from;
                if (!nmo_guid_equals(a->type_guid, nmf_libnmo_guid(v->type)) ||
                    nmo_parameterin_owner_id(a) != parent ||
                    nmo_parameterin_source_id(a) != (source < 0 ? 0 : s->roles[source].id) ||
                    a->is_shared != (source >= 0 && s->roles[source].kind == NMF_ROLE_PIN) ||
                    a->is_disabled || a->has_legacy_layout || !a->has_data ||
                    a->has_file_type_guid || !a->has_owner || !a->has_source)
                    return false;
            } else {
                const nmo_parameter_state_t *a;
                if (v->kind == NMF_ROLE_POUT) {
                    const nmo_parameterout_state_t *q = o->state;
                    a = &q->base;
                    if (nmo_parameterout_owner_id(q) != parent)
                        return false;
                    size_t n = 0;
                    for (size_t j = 0; j < s->wire_count; j++)
                        if (s->wires[j].from == (int)i &&
                            s->roles[s->wires[j].to].kind != NMF_ROLE_PIN &&
                            s->roles[s->wires[j].to].kind != NMF_ROLE_TARGET) {
                            if (n >= q->destination_count ||
                                nmo_parameterout_destination_id(q, (uint32_t)n) !=
                                    s->roles[s->wires[j].to].id)
                                return false;
                            n++;
                        }
                    if (n != q->destination_count || q->has_destinations != 0)
                        return false;
                } else {
                    const nmo_parameterlocal_state_t *q = o->state;
                    a = &q->base;
                    if (nmo_parameterlocal_owner_id(q) != parent || q->is_myself ||
                        q->is_setting != (v->kind == NMF_ROLE_SETTING))
                        return false;
                }
                /* The host gives an operation's output the value it starts with. */
                if (v->owned) {
                    if (!nmo_guid_equals(a->type_guid, nmf_libnmo_guid(v->type)))
                        return false;
                    continue;
                }
                if (v->members) {
                    if (!nmf_storage_members_valid(&s->prototypes.catalog, v, a))
                        return false;
                    continue;
                }
                if (v->extended) {
                    if (!nmf_storage_valid(repo, v, a))
                        return false;
                    continue;
                }
                if (!nmo_guid_equals(a->type_guid, nmf_libnmo_guid(v->type)) || !a->has_state ||
                    a->manager_guid.d1 || a->manager_guid.d2 || a->manager_value || a->subchunk ||
                    nmo_parameter_object_id(a) != (v->from < 0 ? 0 : s->roles[v->from].id))
                    return false;
                if (v->object_value) {
                    if (a->mode != CKPARAM_MODE_OBJECT || a->buffer_data.count)
                        return false;
                } else if (a->mode != CKPARAM_MODE_BUFFER ||
                           a->buffer_data.count != v->byte_count ||
                           (v->byte_count && memcmp(a->buffer_data.data, v->bytes, v->byte_count)))
                    return false;
            }
        } else {
            const nmo_behaviorlink_state_t *l = o->state;
            if ((v->from < 0 && !from) || (v->to < 0 && !to))
                return false;
            uint32_t a = v->from < 0 ? from->id : s->roles[v->from].id,
                     b = v->to < 0 ? to->id : s->roles[v->to].id;
            if (nmo_behaviorlink_in_io_id(l) != a || nmo_behaviorlink_out_io_id(l) != b ||
                l->activation_delay || l->initial_activation_delay || !l->has_format ||
                !l->use_new_format || l->has_legacy_curdelay || l->has_legacy_ios ||
                l->has_legacy_delay)
                return false;
        }
    }
    return actual == p->created_count;
}
size_t nmf_structure_layout_count(const nmf_plan_t *p)
{
    if (!p->structure)
        return 2;
    size_t count = 0;
    for (size_t i = 0; i < p->structure->count; ++i)
        if (p->structure->roles[i].present && behavior_kind(p->structure->roles[i].kind))
            count++;
    return count;
}
static size_t port_count(const nmf_structure_t *s, int owner, bool out)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].parent == owner &&
            s->roles[i].kind == (out ? NMF_ROLE_OUT : NMF_ROLE_IN))
            n++;
    return n;
}
static nmo_interface_endpoint_t layout_endpoint(const nmf_structure_t *s, int at)
{
    const nmf_role_t *p = &s->roles[at];
    int32_t ordinal = 0;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].parent == p->parent && s->roles[i].kind == p->kind &&
            s->roles[i].order < p->order)
            ordinal++;
    if (p->kind >= NMF_ROLE_PIN)
        return (nmo_interface_endpoint_t){
            p->id, ordinal,
            p->kind == NMF_ROLE_TARGET ? NMO_INTERFACE_ENDPOINT_TARGET_PIN
            : p->kind == NMF_ROLE_PIN  ? NMO_INTERFACE_ENDPOINT_PIN
            : p->kind == NMF_ROLE_POUT ? NMO_INTERFACE_ENDPOINT_POUT
                                        : NMO_INTERFACE_ENDPOINT_PLOCAL};
    return (nmo_interface_endpoint_t){s->roles[p->parent].id, ordinal,
                                      p->kind == NMF_ROLE_IN ? NMO_INTERFACE_ENDPOINT_BIN
                                                              : NMO_INTERFACE_ENDPOINT_BOUT};
}
static unsigned nesting(const nmf_structure_t *s, int at)
{
    unsigned depth = 1;
    while (s->roles[at].parent >= 0) {
        depth++;
        at = s->roles[at].parent;
    }
    return depth;
}
static void *allocated(nmo_arena_t *a, size_t count, size_t size, size_t alignment)
{
    void *p = nmo_arena_alloc(a, (count ? count : 1) * size, alignment);
    if (p)
        memset(p, 0, (count ? count : 1) * size);
    return p;
}
static nmo_status_t graph_body(nmo_arena_t *arena, const nmf_structure_t *s, int owner,
                               nmo_interface_body_t *b)
{
    *b = (nmo_interface_body_t){.has_body = true,
                                .has_params = true,
                                .has_links_section = true,
                                .has_graph_io = true,
                                .has_graph_inputs_section = true,
                                .has_graph_outputs_section = true};
    size_t inputs = port_count(s, owner, false), outputs = port_count(s, owner, true);
    nmo_interface_graph_io_t *io =
        allocated(arena, 1, sizeof(*io), _Alignof(nmo_interface_graph_io_t));
    int32_t *in = allocated(arena, inputs, sizeof(*in), _Alignof(int32_t)),
            *out = allocated(arena, outputs, sizeof(*out), _Alignof(int32_t));
    if (!io || !in || !out)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < inputs; ++i)
        in[i] = (int32_t)i;
    for (size_t i = 0; i < outputs; ++i)
        out[i] = (int32_t)i;
    io->inward_inputs = io->outward_inputs = in;
    io->inward_outputs = io->outward_outputs = out;
    io->inward_input_count = io->outward_input_count = inputs;
    io->inward_output_count = io->outward_output_count = outputs;
    b->graph_io = io;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].kind == NMF_ROLE_LINK &&
            s->roles[i].parent == owner)
            b->link_count++;
    for (size_t i = 0; i < s->wire_count; i++)
        if (s->wires[i].owner == owner)
            b->link_count++;
    for (size_t i = 0; i < s->count; i++)
        if (s->roles[i].present && s->roles[i].parent == owner &&
            (s->roles[i].kind == NMF_ROLE_LOCAL || s->roles[i].kind == NMF_ROLE_SETTING))
            b->params.local_count++;
    b->has_local_params_section = b->params.local_count != 0;
    b->params.locals = allocated(arena, b->params.local_count, sizeof(*b->params.locals),
                                 _Alignof(nmo_interface_param_t));
    if (!b->params.locals)
        return NMO_ERR_NOMEM;
    size_t local = 0;
    for (size_t order = 0; order < s->count; order++)
        for (size_t i = 0; i < s->count; i++)
            if (s->roles[i].present && s->roles[i].parent == owner && s->roles[i].order == order &&
                (s->roles[i].kind == NMF_ROLE_LOCAL || s->roles[i].kind == NMF_ROLE_SETTING))
                b->params.locals[local++] =
                    (nmo_interface_param_t){.h_pos = (int32_t)(i % 8),
                                            .v_pos = (int32_t)(i / 8),
                                            .style = NMO_INTERFACE_PARAM_STYLE_NAMEVALUE};
    b->links = allocated(arena, b->link_count, sizeof(*b->links), _Alignof(nmo_interface_link_t));
    if (!b->links)
        return NMO_ERR_NOMEM;
    size_t n = 0;
    for (size_t order = 0; order < s->count; ++order)
        for (size_t i = 0; i < s->count; ++i) {
            const nmf_role_t *p = &s->roles[i];
            if (!p->present || p->kind != NMF_ROLE_LINK || p->parent != owner || p->order != order)
                continue;
            b->links[n++] = (nmo_interface_link_t){.type = NMO_INTERFACE_LINK_BEHAVIOR,
                                                   .link_id = p->id,
                                                   .start = layout_endpoint(s, p->from),
                                                   .end = layout_endpoint(s, p->to)};
        }
    for (size_t i = 0; i < s->wire_count; i++)
        if (s->wires[i].owner == owner) {
            nmf_wire_t w = s->wires[i];
            b->links[n++] = (nmo_interface_link_t){.type = NMO_INTERFACE_LINK_PARAMETER,
                                                   .start = layout_endpoint(s, w.from),
                                                   .end = layout_endpoint(s, w.to)};
        }
    return NMO_OK;
}
nmo_status_t nmf_structure_create_script(nmo_script_edit_tx_t *tx, const nmf_ast_root_t *decl,
                                          unsigned protocol, const nmf_libraries_t *libraries,
                                          nmf_plan_t *p, nmf_report_t *r)
{
    nmo_document_t *doc = nmo_workspace_get_document(nmo_script_edit_workspace(tx));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmf_structure_t *s = nmf_structure_create();
    if (!s)
        return NMO_ERR_NOMEM;
    nmf_libnmo_structure_t *bound = nmf_libnmo_structure(s);
    p->structure = s;
    s->protocol = protocol;
    attach(s, nmo_document_get_context(doc), libraries);
    bound->value_arena = nmo_arena_create(NULL, 4096);
    if (!bound->value_arena)
        return NMO_ERR_NOMEM;
    limit(s);
    const nmf_libnmo_origin_t origin = {bound->ctx, repo};
    nmf_builder_t builder = nmf_libnmo_builder(tx);
    nmf_objects_t objects = nmf_libnmo_objects(&origin);
    nmf_diagnostic_t declared = {0};
    nmf_emitted_t made;
    nmf_status_t made_status =
        nmf_structure_make_script(s, decl, &builder, &objects, &made, r ? &declared : NULL);
    NMO_RETURN_IF_ERROR(emitted(p, made_status, &made, &declared, r));
    if (!nmf_structure_valid(repo, p))
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_ORACLE: new script violates role manifest");

    nmo_object_t *root = object(repo, s->roles[s->root].id);
    nmo_behavior_state_t *b = root->state;
    nmo_arena_t *arena = nmo_object_get_storage_arena(root);
    nmo_interface_data_t *d = allocated(arena, 1, sizeof(*d), _Alignof(nmo_interface_data_t));
    if (!d)
        return NMO_ERR_NOMEM;
    d->version = 0x16;
    d->format_flags = NMO_INTERFACE_FORMAT_SECTIONED | NMO_INTERFACE_FORMAT_SECTION_PRESENCE;
    d->script.behavior_id = root->id;
    d->script.v_size = 40;
    NMO_RETURN_IF_ERROR(graph_body(arena, s, s->root, &d->script.body));
    size_t count = nmf_structure_layout_count(p) - 1;
    d->subs = allocated(arena, count, sizeof(*d->subs), _Alignof(nmo_interface_behavior_t));
    if (!d->subs)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < s->count; ++i) {
        const nmf_role_t *v = &s->roles[i];
        if ((int)i == s->root || !v->present || !behavior_kind(v->kind))
            continue;
        bool native = native_kind(v->kind);
        nmo_interface_behavior_t *sub = &d->subs[d->sub_count++];
        *sub = (nmo_interface_behavior_t){.behavior_id = v->id,
                                          .depth = (int32_t)(nesting(s, (int)i) - 1),
                                          .flags = native ? NMO_INTERFACE_FLAG_HEADER_ONLY : 0,
                                          .h_pos = 80.f + 160.f * (float)(i % 8),
                                          .v_pos = 40.f + 96.f * (float)(i / 8),
                                          .h_size = 60,
                                          .v_size = native ? 32 : 40,
                                          .h_expand_size = native ? 60 : 240,
                                          .v_expand_size = native ? 32 : 120};
        if (!native)
            NMO_RETURN_IF_ERROR(graph_body(arena, s, (int)i, &sub->body));
    }
    b->has_interface = true;
    b->interface_data = d;
    b->interface_ids_are_runtime = true;
    return nmo_script_edit_interface_changed(tx, root->id);
}
nmo_status_t nmf_structure_layout_apply(nmo_behavior_execution_t *e, nmf_plan_t *p,
                                         nmf_report_t *r)
{
    if (!p->routed_layout)
        return NMO_OK;
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = file(repo, p->root_file_id);
    nmo_behavior_state_t *b = root->state;
    nmo_arena_t *arena = nmo_object_get_storage_arena(root);
    nmo_interface_data_t *d = NULL;
    nmo_status_t copied = nmf_layout_copy_runtime(doc, b, arena, &d);
    if (copied != NMO_OK)
        return nmf_error(r, copied, "E_FLOW_NATIVE: cannot copy routed interface");
    if (!d)
        return fail(r, "original routed interface is missing");
    size_t index = 0;
    while (index < d->script.body.link_count && d->script.body.links[index].link_id != p->removed)
        index++;
    if (index == d->script.body.link_count)
        return fail(r, "consumed route disappeared");
    nmo_interface_link_t old = d->script.body.links[index];
    size_t middle = old.point_count / 2;
    nmo_interface_behavior_t *from = nmo_interface_find_sub(d, old.start.id),
                             *to = nmo_interface_find_sub(d, old.end.id);
    if (!from || !to)
        return fail(r, "route endpoint layout disappeared");
    float x = old.point_count ? old.points[middle * 2] : from->h_pos / 2 + to->h_pos / 2;
    float y = old.point_count ? old.points[middle * 2 + 1] : from->v_pos / 2 + to->v_pos / 2;
    nmo_interface_link_t *links = allocated(arena, d->script.body.link_count + 1, sizeof(*links),
                                            _Alignof(nmo_interface_link_t));
    size_t count = nmf_structure_layout_count(p);
    nmo_interface_behavior_t *subs =
        allocated(arena, d->sub_count + count, sizeof(*subs), _Alignof(nmo_interface_behavior_t));
    if (!links || !subs)
        return NMO_ERR_NOMEM;
    memcpy(links, d->script.body.links, index * sizeof(*links));
    links[index] = links[index + 1] = old;
    links[index].link_id = p->created[8];
    links[index].end = (nmo_interface_endpoint_t){p->created[0], 0, NMO_INTERFACE_ENDPOINT_BIN};
    links[index].point_count = old.point_count ? middle + 1 : 0;
    links[index + 1].link_id = p->created[9];
    links[index + 1].start =
        (nmo_interface_endpoint_t){p->created[0], 0, NMO_INTERFACE_ENDPOINT_BOUT};
    links[index + 1].point_count = old.point_count ? old.point_count - middle : 0;
    links[index + 1].points = old.point_count ? old.points + middle * 2 : NULL;
    memcpy(links + index + 2, d->script.body.links + index + 1,
           (d->script.body.link_count - index - 1) * sizeof(*links));
    memcpy(subs, d->subs, d->sub_count * sizeof(*subs));
    nmf_structure_t *s = p->structure;
    size_t out = d->sub_count;
    for (size_t order = 0; order < s->count; ++order)
        for (size_t i = 0; i < s->count; ++i) {
            const nmf_role_t *v = &s->roles[i];
            if (!v->present || v->order != order || !behavior_kind(v->kind))
                continue;
            bool top = (int)i == s->root, nop = native_kind(v->kind);
            nmo_interface_behavior_t *sub = &subs[out++];
            *sub = (nmo_interface_behavior_t){
                .behavior_id = v->id,
                .depth = (int32_t)nesting(s, (int)i),
                .flags = nop ? NMO_INTERFACE_FLAG_HEADER_ONLY : 0,
                .h_pos = top ? x : (s->seeded && i == 3 ? 80.f : 80.f + 160.f * (float)(i % 8)),
                .v_pos = top ? y : (s->seeded && i == 3 ? 40.f : 40.f + 96.f * (float)(i / 8)),
                .h_size = 60,
                .v_size = nop ? 32 : 40,
                .h_expand_size = nop ? 60 : 240,
                .v_expand_size = nop ? 32 : 120};
            if (!nop)
                NMO_RETURN_IF_ERROR(graph_body(arena, s, (int)i, &sub->body));
        }
    d->script.body.links = links;
    d->script.body.link_count++;
    d->subs = subs;
    d->sub_count += count;
    b->interface_data = d;
    b->interface_chunk = NULL;
    b->interface_ids_are_runtime = true;
    return nmo_script_edit_interface_changed(nmo_behavior_execution_transaction(e), root->id);
}
/* Independent rule manifest: this never calls graph_body or the mutator. */
nmo_status_t nmf_structure_layout_audit(nmo_arena_t *arena, const nmo_interface_data_t *original,
                                         const nmo_interface_behavior_t *actual, size_t count,
                                         const nmf_plan_t *p, float x, float y)
{
    const nmf_structure_t *s = p->structure;
    nmo_interface_behavior_t *expected =
        allocated(arena, count, sizeof(*expected), _Alignof(nmo_interface_behavior_t));
    if (!expected)
        return NMO_ERR_NOMEM;
    size_t next = 0;
    for (size_t order = 0; order < s->count; ++order)
        for (size_t i = 0; i < s->count; ++i) {
            const nmf_role_t *v = &s->roles[i];
            if (!v->present || v->order != order || !behavior_kind(v->kind))
                continue;
            if (next == count)
                return NMO_ERR_INVALID_STATE;
            bool top = (int)i == s->root, nop = native_kind(v->kind);
            unsigned depth = 1;
            for (int parent = v->parent; parent >= 0; parent = s->roles[parent].parent)
                depth++;
            nmo_interface_behavior_t *b = expected + next++;
            *b = (nmo_interface_behavior_t){
                .behavior_id = v->id,
                .depth = (int32_t)depth,
                .flags = nop ? 0x8000 : 0,
                .h_pos = top ? x : (s->seeded && i == 3 ? 80.f : 80.f + 160.f * (float)(i % 8)),
                .v_pos = top ? y : (s->seeded && i == 3 ? 40.f : 40.f + 96.f * (float)(i / 8)),
                .h_size = 60,
                .v_size = nop ? 32 : 40,
                .h_expand_size = nop ? 60 : 240,
                .v_expand_size = nop ? 32 : 120};
            if (nop)
                continue;
            b->body = (nmo_interface_body_t){.has_body = true,
                                             .has_params = true,
                                             .has_links_section = true,
                                             .has_graph_io = true,
                                             .has_graph_inputs_section = true,
                                             .has_graph_outputs_section = true};
            nmo_interface_graph_io_t *io =
                allocated(arena, 1, sizeof(*io), _Alignof(nmo_interface_graph_io_t));
            if (!io)
                return NMO_ERR_NOMEM;
            b->body.graph_io = io;
            size_t ins = 0, outs = 0, links = 0;
            for (size_t j = 0; j < s->count; ++j)
                if (s->roles[j].present && s->roles[j].parent == (int)i) {
                    ins += s->roles[j].kind == NMF_ROLE_IN;
                    outs += s->roles[j].kind == NMF_ROLE_OUT;
                    links += s->roles[j].kind == NMF_ROLE_LINK;
                }
            int32_t *a = allocated(arena, ins, sizeof(*a), _Alignof(int32_t)),
                    *z = allocated(arena, outs, sizeof(*z), _Alignof(int32_t));
            if (!a || !z)
                return NMO_ERR_NOMEM;
            for (size_t j = 0; j < ins; ++j)
                a[j] = (int32_t)j;
            for (size_t j = 0; j < outs; ++j)
                z[j] = (int32_t)j;
            io->inward_inputs = io->outward_inputs = a;
            io->inward_outputs = io->outward_outputs = z;
            io->inward_input_count = io->outward_input_count = ins;
            io->inward_output_count = io->outward_output_count = outs;
            size_t local_count = 0;
            for (size_t j = 0; j < s->count; j++)
                if (s->roles[j].present && s->roles[j].parent == (int)i &&
                    (s->roles[j].kind == NMF_ROLE_LOCAL || s->roles[j].kind == NMF_ROLE_SETTING))
                    local_count++;
            b->body.has_local_params_section = local_count > 0;
            b->body.params.local_count = local_count;
            b->body.params.locals = allocated(arena, local_count, sizeof(nmo_interface_param_t),
                                              _Alignof(nmo_interface_param_t));
            if (!b->body.params.locals)
                return NMO_ERR_NOMEM;
            size_t local = 0;
            for (size_t ordinal = 0; ordinal < s->count; ordinal++)
                for (size_t j = 0; j < s->count; j++)
                    if (s->roles[j].present && s->roles[j].parent == (int)i &&
                        s->roles[j].order == ordinal &&
                        (s->roles[j].kind == NMF_ROLE_LOCAL ||
                         s->roles[j].kind == NMF_ROLE_SETTING))
                        b->body.params.locals[local++] = (nmo_interface_param_t){
                            .h_pos = (int32_t)(j % 8), .v_pos = (int32_t)(j / 8), .style = 0x1000};
            for (size_t j = 0; j < s->wire_count; j++)
                if (s->wires[j].owner == (int)i)
                    links++;
            b->body.links = allocated(arena, links, sizeof(nmo_interface_link_t),
                                      _Alignof(nmo_interface_link_t));
            if (!b->body.links)
                return NMO_ERR_NOMEM;
            b->body.link_count = links;
            size_t k = 0;
            for (size_t ordinal = 0; ordinal < s->count; ++ordinal)
                for (size_t j = 0; j < s->count; ++j) {
                    const nmf_role_t *l = &s->roles[j];
                    if (!l->present || l->kind != NMF_ROLE_LINK || l->parent != (int)i ||
                        l->order != ordinal)
                        continue;
                    nmo_interface_link_t *q = &b->body.links[k++];
                    q->type = 1;
                    q->link_id = l->id;
                    int ends[] = {l->from, l->to};
                    nmo_interface_endpoint_t *target[] = {&q->start, &q->end};
                    for (size_t end = 0; end < 2; ++end) {
                        const nmf_role_t *io_role = &s->roles[ends[end]];
                        int32_t index = 0;
                        for (size_t m = 0; m < s->count; ++m)
                            if (s->roles[m].present && s->roles[m].parent == io_role->parent &&
                                s->roles[m].kind == io_role->kind &&
                                s->roles[m].order < io_role->order)
                                index++;
                        *target[end] =
                            (nmo_interface_endpoint_t){s->roles[io_role->parent].id, index,
                                                       io_role->kind == NMF_ROLE_IN ? 12 : 13};
                    }
                }
            for (size_t j = 0; j < s->wire_count; j++) {
                const nmf_wire_t *w = &s->wires[j];
                if (w->owner != (int)i)
                    continue;
                nmo_interface_link_t *q = &b->body.links[k++];
                q->type = 2;
                int ends[] = {w->from, w->to};
                nmo_interface_endpoint_t *targets[] = {&q->start, &q->end};
                for (size_t end = 0; end < 2; end++) {
                    const nmf_role_t *param = &s->roles[ends[end]];
                    int32_t slot = 0;
                    for (size_t m = 0; m < s->count; m++)
                        if (s->roles[m].present && s->roles[m].parent == param->parent &&
                            s->roles[m].kind == param->kind && s->roles[m].order < param->order)
                            slot++;
                    *targets[end] =
                        (nmo_interface_endpoint_t){param->id, slot,
                                                   param->kind == NMF_ROLE_TARGET ? 10u
                                                   : param->kind == NMF_ROLE_PIN  ? 7u
                                                   : param->kind == NMF_ROLE_POUT ? 8u
                                                                                   : 9u};
                }
            }
        }
    if (next != count)
        return NMO_ERR_INVALID_STATE;
    nmo_interface_data_t a = {.version = original->version,
                              .format_flags = original->format_flags,
                              .script = {.behavior_id = original->script.behavior_id,
                                         .flags = NMO_INTERFACE_FLAG_HEADER_ONLY,
                                         .graph_root = original->script.graph_root},
                              .subs = expected,
                              .sub_count = count};
    nmo_interface_data_t b = a;
    b.subs = (nmo_interface_behavior_t *)actual;
    nmo_chunk_t *left = nmo_chunk_create(arena), *right = nmo_chunk_create(arena);
    if (!left || !right)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmo_interface_chunk_write(left, &a, NULL));
    NMO_RETURN_IF_ERROR(nmo_interface_chunk_write(right, &b, NULL));
    return nmf_chunks_equal(left, right, 0) ? NMO_OK : NMO_ERR_INVALID_STATE;
}
