/* A script of its own, from sources to the objects of a host. */
#include "script.h"

#include "contract.h"
#include "contract_operation.h"
#include "contract_type.h"
#include "lower.h"
#include "ports.h"
#include "../documents/objects.h"
#include "../model/set.h"
#include "../model/parameter_types.h"

#include <stdlib.h>
#include <string.h>

/* What elaboration asks of the host's catalog. */
typedef struct asking {
    nmf_prototypes_t prototypes;
    nmf_buffer_t why; /* The last difference found. */
    bool quiet;
    nmf_realization_t realization;
    nmf_set_t agreed; /* Declared types found to be the host's, each asked once. */
} asking_t;

static const void *find_native(void *user, const char *name)
{
    return nmf_prototypes_find(&((asking_t *)user)->prototypes, name);
}
static const void *find_declared(void *user, nmf_guid_t guid, const char *name)
{
    nmf_prototypes_t *p = &((asking_t *)user)->prototypes;
    if (name)
        return nmf_contract_find(p, guid, name);
    const nmf_prototype_t *prototype = nmf_prototypes_lookup(p, guid);
    return prototype && nmf_guid_equal(prototype->guid, guid) ? prototype : NULL;
}

static const void *declared_native(void *user, const nmf_block_t *block, nmf_ast_items_t bound,
                                   const char **why)
{
    asking_t *a = user;
    a->why.size = 0;
    const nmf_prototype_t *found = nmf_contract_prototype(&a->prototypes, block, bound,
                                                        a->quiet ? NULL : &a->why);
    *why = a->why.size && !a->why.failed ? a->why.data : NULL;
    return found;
}

static nmf_status_t native_slots(void *user, const void *prototype, nmf_arena_t *arena,
                                 nmf_ast_items_t *out, nmf_diagnostic_t *d)
{
    return nmf_native_slots(&((asking_t *)user)->prototypes.catalog, prototype, arena, out, d);
}

static bool native_type_guid(void *user, const char *name, nmf_guid_t *guid)
{
    return nmf_type_named(&((asking_t *)user)->prototypes.catalog, name, guid);
}

static bool declared_type(void *user, const nmf_extern_type_t *type, const char **why)
{
    asking_t *a = user;
    uint64_t hash = nmf_hash_pointer(type);
    if (nmf_set_find(&a->agreed, hash, type))
        return true;
    a->why.size = 0;
    bool same = nmf_contract_type(&a->prototypes.catalog, type, a->quiet ? NULL : &a->why);
    *why = a->why.size && !a->why.failed ? a->why.data : NULL;
    /* Not remembering one only means asking again. */
    if (same)
        (void)nmf_set_add(&a->agreed, hash, type);
    return same;
}

/* An operation a graph uses is the host's of its guid, when the host lists
 * its operations; each is asked once. */
static bool declared_operation(void *user, const nmf_extern_operation_t *operation,
                               const char **why)
{
    asking_t *a = user;
    uint64_t hash = nmf_hash_pointer(operation);
    if (!nmf_catalog_lists_operations(&a->prototypes.catalog) ||
        nmf_set_find(&a->agreed, hash, operation))
        return true;
    a->why.size = 0;
    bool same = nmf_contract_operation(&a->prototypes.catalog, operation,
                                       a->quiet ? NULL : &a->why);
    *why = a->why.size && !a->why.failed ? a->why.data : NULL;
    if (same)
        (void)nmf_set_add(&a->agreed, hash, operation);
    return same;
}

static nmf_status_t explicit_bodies(const nmf_catalog_t *catalog, nmf_arena_t *arena,
                                    nmf_ast_items_t items, nmf_diagnostic_t *d)
{
    for (size_t i = 0; i < items.count; i++) {
        nmf_ast_item_t *v = items.data[i];
        nmf_ast_items_t children;
        if (v->kind == NMF_ITEM_NODE && !v->as.node.exact && v->as.node.prototype) {
            nmf_status_t status = v->as.node.with_values
                                      ? NMF_OK
                                      : nmf_native_slots(catalog, v->as.node.prototype, arena,
                                                         &v->as.node.body, d);
            if (status == NMF_OK)
                status = nmf_native_defaults(catalog, v->as.node.prototype, arena, v->as.node.body,
                                             v->as.node.without, d);
            if (status != NMF_OK) {
                if (status != NMF_OUT_OF_MEMORY)
                    nmf_diagnostic_locate(d, v->origin, v->span);
                return status;
            }
            v->as.node.exact = true;
            v->as.node.with_values = false;
        }
        /* The prototype belongs to the cache of this expansion, which goes. */
        if (v->kind == NMF_ITEM_NODE)
            v->as.node.prototype = NULL;
        else if (nmf_ast_item_children(v, &children)) {
            nmf_status_t status = explicit_bodies(catalog, arena, children, d);
            if (status != NMF_OK)
                return status;
        }
    }
    return NMF_OK;
}

static bool realize_registered(void *user, const nmf_block_t *block)
{
    (void)block;
    return ((const asking_t *)user)->realization == NMF_REALIZE_REGISTERED;
}

static bool native_has_guid(void *user, const void *prototype, nmf_guid_t guid)
{
    (void)user;
    return prototype && nmf_guid_equal(((const nmf_prototype_t *)prototype)->guid, guid);
}

static nmf_guid_t native_guid(void *user, const void *prototype)
{
    (void)user;
    return prototype ? ((const nmf_prototype_t *)prototype)->guid : (nmf_guid_t){0};
}

static uint32_t native_version(void *user, const void *prototype)
{
    (void)user;
    return prototype ? ((const nmf_prototype_t *)prototype)->version : 0;
}

static uint32_t native_flags(void *user, const void *prototype)
{
    (void)user;
    return prototype ? ((const nmf_prototype_t *)prototype)->flags : 0;
}

static nmf_status_t expand(const nmf_catalog_t *host, const nmf_sources_t *sources, bool facts,
                                 nmf_realization_t realization, nmf_ast_t **out,
                                 nmf_diagnostic_t *d)
{
    /* A node keeps the prototype it names until its ports are written out below. */
    asking_t asking = {.quiet = !d,
                       .realization = realization,
                       .agreed = {.same = nmf_set_same_pointer}};
    nmf_prototypes_init(&asking.prototypes, host, NULL);
    const nmf_frontend_catalog_t catalog = {.native_catalog = host,
                                            .collect_facts = facts,
                                            .user = &asking,
                                            .find = find_native,
                                            .find_declared = find_declared,
                                            .declared = declared_native,
                                            .slots = native_slots,
                                            .type_guid = native_type_guid,
                                            .declared_type = declared_type,
                                            .declared_operation = declared_operation,
                                            .realize_registered = realize_registered,
                                            .prototype_has_guid = native_has_guid,
                                            .prototype_guid = native_guid,
                                            .prototype_version = native_version,
                                            .prototype_flags = native_flags};
    nmf_diagnostics_t diagnostics = {.quiet = !d};
    nmf_status_t status = NMF_OK;
    *out = nmf_elaborate(&catalog, nmf_behavior_check_items, &nmf_document_hooks, sources, NULL, &diagnostics);
    if (!*out)
        status = nmf_diagnostics_report(&diagnostics, &sources->units[0].tree->source, d);
    nmf_diagnostics_release(&diagnostics);
    nmf_ast_items_t items;
    for (size_t i = 0; status == NMF_OK && i < (*out)->root_count; i++)
        if (nmf_ast_root_children((*out)->roots[i], &items))
            status = explicit_bodies(host, &(*out)->arena, items, d);
    nmf_prototypes_release(&asking.prototypes);
    nmf_set_release(&asking.agreed);
    free(asking.why.data);
    if (status != NMF_OK) {
        nmf_ast_destroy(*out);
        *out = NULL;
    }
    return status;
}

nmf_status_t nmf_build_expand_ex(const nmf_catalog_t *host, const nmf_sources_t *sources,
                                 nmf_realization_t realization, nmf_ast_t **out,
                                 nmf_diagnostic_t *d)
{
    return expand(host, sources, false, realization, out, d);
}

nmf_status_t nmf_build_expand_facts(const nmf_catalog_t *host, const nmf_sources_t *sources,
                                    nmf_ast_t **out, nmf_diagnostic_t *d)
{
    return expand(host, sources, true, NMF_REALIZE_INLINE, out, d);
}

nmf_status_t nmf_build_expand(const nmf_catalog_t *host, const nmf_sources_t *sources,
                              nmf_ast_t **out, nmf_diagnostic_t *d)
{
    return nmf_build_expand_ex(host, sources, NMF_REALIZE_INLINE, out, d);
}

nmf_status_t nmf_build_check_new(const nmf_ast_t *ast, bool multiple, nmf_diagnostic_t *d)
{
    size_t scripts = 0;
    for (size_t i = 0; i < ast->root_count; i++) {
        const nmf_ast_root_t *root = ast->roots[i];
        /* Declarations bind nothing of a document. */
        if (root->kind == NMF_ROOT_CONST || root->kind == NMF_ROOT_IMPORT || root->kind == NMF_ROOT_CLASS ||
            root->kind == NMF_ROOT_BLOCK || root->kind == NMF_ROOT_BUNDLE || root->kind == NMF_ROOT_TYPE ||
            root->kind == NMF_ROOT_SCHEMA || root->kind == NMF_ROOT_RECORD || root->kind == NMF_ROOT_ACTION || root->kind == NMF_ROOT_INTERFACE ||
            root->kind == NMF_ROOT_OPERATION || root->kind == NMF_ROOT_OPERATION_DEFINITION)
            continue;
        size_t allowed = (nmf_ast_attribute(root, "behavior_state") != NULL) +
                         (root->site && nmf_ast_attribute(root, "name"));
        const char *reason = NULL;
        if (root->kind != NMF_ROOT_SCRIPT && root->kind != NMF_ROOT_INSTANCE)
            reason = "--new requires a script without base bindings";
        else if (root->as.script.owner->as.unsigned_integer || root->as.script.owner_symbol.text.size ||
                 root->attribute_count > allowed)
            reason = "use an unannotated script without a host";
        if (reason) {
            nmf_core_error(d, NMF_UNSUPPORTED, "E_FLOW_NEW: %s", reason);
            nmf_diagnostic_locate(d, root->origin, root->span);
            return NMF_UNSUPPORTED;
        }
        ++scripts;
    }
    if (multiple && !scripts)
        return nmf_core_error(d, NMF_UNSUPPORTED, "E_FLOW_NEW: expected at least one script");
    if (!multiple && scripts != 1)
        return nmf_core_error(d, NMF_UNSUPPORTED, "E_FLOW_NEW: expected exactly one script");
    return NMF_OK;
}

nmf_status_t nmf_structure_seed_messages(nmf_structure_t *s, const nmf_builder_t *b,
                                         nmf_emitted_t *made, nmf_diagnostic_t *d)
{
    for (size_t i = 0; i < s->count; ++i) {
        nmf_role_t *role = &s->roles[i];
        /* A Local, a native node's setting or an output may hold one. */
        bool held = role->kind == NMF_ROLE_LOCAL || role->kind == NMF_ROLE_SETTING ||
                    role->kind == NMF_ROLE_POUT;
        if (role->present && held && role->symbol && nmf_guid_equal(role->type, NMF_GUID_ATTRIBUTE)) {
            /* An attribute goes by the index of its type in the document. */
            if (!b->attribute || b->attribute(b->user, role->symbol, &role->manager_index)) {
                nmf_core_error(d, NMF_UNSUPPORTED,
                               "E_FLOW_NATIVE: the document declares no attribute type '%s'", role->symbol);
                nmf_structure_locate(s, d, role->site);
                return NMF_UNSUPPORTED;
            }
            continue;
        }
        if (!role->present || !held || !role->symbol)
            continue;
        if (!nmf_guid_equal(role->type, NMF_GUID_MESSAGE)) {
            nmf_core_error(d, NMF_UNSUPPORTED,
                           "E_FLOW_NATIVE: manager name '%s' is only supported for Message and Attribute",
                           role->symbol);
            nmf_structure_locate(s, d, role->site);
            return NMF_UNSUPPORTED;
        }
        if (!b->message) {
            nmf_core_error(d, NMF_UNSUPPORTED, "E_FLOW_CAPABILITY: the host cannot add message types");
            nmf_structure_locate(s, d, role->site);
            return NMF_UNSUPPORTED;
        }
        int status = b->message(b->user, role->symbol, &role->manager_index);
        if (status) {
            made->host_status = status;
            nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot add message type '%s'", role->symbol);
            nmf_structure_locate(s, d, role->site);
            return NMF_HOST_FAILED;
        }
    }
    return NMF_OK;
}

nmf_status_t nmf_structure_make_script(nmf_structure_t *s, const nmf_ast_root_t *script,
                                       const nmf_builder_t *b, const nmf_objects_t *objects,
                                       nmf_emitted_t *made, nmf_diagnostic_t *d)
{
    *made = (nmf_emitted_t){0};
    nmf_status_t status = nmf_structure_declare_script(s, script, objects, d);
    return status == NMF_OK ? nmf_structure_finish_script(s,b,objects,made,d) : status;
}

nmf_status_t nmf_structure_finish_script(nmf_structure_t *s, const nmf_builder_t *b,
                                         const nmf_objects_t *objects, nmf_emitted_t *made,
                                         nmf_diagnostic_t *d)
{
    nmf_status_t status = NMF_OK;
    if (b->iteration_budget) {
        int32_t budget;
        made->host_status = b->iteration_budget(b->user, &budget);
        if (made->host_status) {
            status = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot read the iteration budget");
            nmf_structure_locate(s, d, s->roles[s->root].site);
        } else {
            status = nmf_structure_check_control_budget(s, objects, budget, d);
        }
    }
    if (status == NMF_OK) {
        status = nmf_structure_check_builder(s, b, d);
        if (status == NMF_OK)
            status = nmf_structure_seed_messages(s, b, made, d);
    }
    if (status == NMF_OK)
        status = nmf_structure_emit(s, b, objects, 0, made, d);
    return status;
}

/* ---- The public entry --------------------------------------------------- */

nmf_status_t nmf_build_script_ex(const nmf_source_t *sources, size_t count,
                                 const nmf_libraries_t *libraries, const nmf_host_t *host,
                                 const nmf_build_options_t *options, nmf_script_t *out,
                                 nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if (out)
        *out = (nmf_script_t){0};
    if (!out || !host || host->size != sizeof(*host) ||
        !host->catalog || host->catalog->size != sizeof(*host->catalog) ||
        !host->builder || host->builder->size != sizeof(*host->builder) ||
        (host->objects && host->objects->size != sizeof(*host->objects)))
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_HOST: expected current host, catalog and builder tables");
    if (options && options->size != sizeof(*options))
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_BUILD: invalid build options table size");
    const nmf_build_options_t opt = options ? *options :
        (nmf_build_options_t){.size = sizeof(opt), .realization = NMF_REALIZE_INLINE};
    if (opt.realization != NMF_REALIZE_INLINE && opt.realization != NMF_REALIZE_REGISTERED)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_BUILD: unknown block realization mode");

    nmf_sources_t loaded = {0};
    nmf_ast_t *elaborated = NULL;
    nmf_structure_t s;
    nmf_structure_init(&s, host->catalog, libraries);
    nmf_status_t status = nmf_sources_load(sources, count, libraries, &loaded, d);
    if (status == NMF_OK)
        status = nmf_build_check_new(loaded.units[0].tree, false, d);
    if (status == NMF_OK)
        status = nmf_build_expand_ex(host->catalog, &loaded, opt.realization, &elaborated, d);
    if (status == NMF_OK && !elaborated->root_count)
        status = nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_NEW: expected exactly one script");
    if (status == NMF_OK) {
        if (opt.limits) {
            s.limits.roles = opt.limits->roles;
            s.limits.wires = opt.limits->wires;
            s.limits.storage = opt.limits->storage;
        }
        nmf_emitted_t made = {0};
        status = nmf_structure_make_script(&s, elaborated->roots[0], host->builder,
                                           host->objects, &made, d);
        out->features = s.features;
        out->timed = (s.features & (NMF_NATIVE_TIMERS | NMF_NATIVE_FRAME)) != 0;
        out->objects = made.created;
        out->host_status = made.host_status;
        if (status == NMF_OK)
            out->graph = s.roles[s.root].id;
    }
    nmf_structure_release(&s);
    nmf_ast_destroy(elaborated);
    nmf_sources_dispose(&loaded);
    if (d) {
        if (status == NMF_OUT_OF_MEMORY && d->status == NMF_OK)
            nmf_core_error(d, status, "E_FLOW_NEW: allocation failed");
        d->status = status;
    }
    return status;
}

nmf_status_t nmf_build_script(const nmf_source_t *sources, size_t count,
                              const nmf_libraries_t *libraries, const nmf_host_t *host,
                              const nmf_build_limits_t *limits, nmf_script_t *out,
                              nmf_diagnostic_t *d)
{
    const nmf_build_options_t options = {
        .size = sizeof(options),
        .realization = NMF_REALIZE_INLINE,
        .limits = limits,
    };
    return nmf_build_script_ex(sources, count, libraries, host, &options, out, d);
}
