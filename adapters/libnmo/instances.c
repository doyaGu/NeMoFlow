/* Inline instances of blocks with identity in a document (instances.h). */
#include "instances.h"
#include "structure.h"
#include "../../src/build/lower.h"
#include "../../src/build/script.h"
#include "../../src/language/block.h"
#include "../../src/language/literal.h"
#include "../../src/verification/snapshot.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_id_remap.h"
#include "object/nmo_class_ids.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "core/nmo_arena.h"
#include "document/nmo_document_load.h"
#include "runtime/nmo_workspace.h"
#include <stdlib.h>
#include <string.h>

static nmo_object_t *object(nmo_object_repository_t *repo, nmo_object_id_t id)
{
    return nmo_object_repository_find_by_id(repo, id);
}
static nmo_behavior_state_t *behavior(nmo_object_repository_t *repo, nmo_object_id_t id)
{
    nmo_object_t *o = object(repo, id);
    return o && o->class_id == NMO_CID_BEHAVIOR ? o->state : NULL;
}
static nmo_object_id_t lane_id(const nmo_array_t *lane, size_t i)
{
    const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)lane->data + i;
    return ref->ref.state == NMO_REF_RESOLVED ? ref->ref.id : NMO_OBJECT_ID_NONE;
}

/* The identity a graph keeps, when it is a graph that keeps one. */
static bool identity_of(nmo_object_repository_t *repo, const nmo_behavior_state_t *b,
                        nmf_guid_t *guid, uint32_t *version)
{
    if (b->flags & (CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION))
        return false;
    for (size_t i = 0; i < b->local_parameters.count; i++) {
        nmo_object_t *o = object(repo, lane_id(&b->local_parameters, i));
        const nmo_parameterlocal_state_t *local =
            o && o->class_id == NMO_CID_PARAMETERLOCAL ? o->state : NULL;
        if (!local || !o->name || strcmp(o->name, NMF_BLOCK_IDENTITY_LOCAL))
            continue;
        const nmo_parameter_state_t *p = &local->base;
        const char *text = p->buffer_data.data;
        size_t size = p->buffer_data.count;
        return p->type_guid.d1 == 0x6bd010e2u && p->type_guid.d2 == 0x115617eau &&
               p->mode == CKPARAM_MODE_BUFFER && size && text[size - 1] == '\0' &&
               nmf_block_identity_read(text, guid, version);
    }
    return false;
}

/* ---- Pairing a fresh instance with the document's graph ----------------- */

typedef struct pairs {
    nmo_object_id_t *fresh, *base;
    size_t count, capacity;
    nmo_object_repository_t *repo;
    bool failed; /* memory ran out */
} pairs_t;

static bool pair(pairs_t *p, nmo_object_id_t fresh, nmo_object_id_t base)
{
    if (!fresh || !base)
        return false;
    if (p->count == p->capacity) {
        size_t capacity = p->capacity ? p->capacity * 2 : 64;
        nmo_object_id_t *f = realloc(p->fresh, capacity * sizeof(*f));
        if (f)
            p->fresh = f;
        nmo_object_id_t *b = f ? realloc(p->base, capacity * sizeof(*b)) : NULL;
        if (!f || !b) {
            p->failed = true;
            return false;
        }
        p->base = b;
        p->capacity = capacity;
    }
    p->fresh[p->count] = fresh;
    p->base[p->count++] = base;
    return true;
}
static bool pair_lane(pairs_t *p, const nmo_array_t *fresh, const nmo_array_t *base)
{
    if (fresh->count != base->count)
        return false;
    for (size_t i = 0; i < fresh->count; i++)
        if (!pair(p, lane_id(fresh, i), lane_id(base, i)))
            return false;
    return true;
}
static bool pair_operation(pairs_t *p, nmo_object_id_t fresh, nmo_object_id_t base)
{
    nmo_object_t *f = object(p->repo, fresh), *b = object(p->repo, base);
    if (!f || !b || f->class_id != NMO_CID_PARAMETEROPERATION ||
        b->class_id != NMO_CID_PARAMETEROPERATION || !f->state || !b->state)
        return false;
    const nmo_parameteroperation_state_t *x = f->state, *y = b->state;
    const nmo_parameteroperation_ref_t *xs[] = {&x->in1, &x->in2, &x->out},
                                       *ys[] = {&y->in1, &y->in2, &y->out};
    for (size_t i = 0; i < 3; i++) {
        bool a = xs[i]->ref.state == NMO_REF_RESOLVED, c = ys[i]->ref.state == NMO_REF_RESOLVED;
        if (a != c || (a && !pair(p, xs[i]->ref.id, ys[i]->ref.id)))
            return false;
    }
    return true;
}
/* Pair a behavior and everything in it, lane by lane: what a fresh instance
 * made with what the document has, in the same places. False when they are
 * not laid out alike. */
static bool pair_behavior(pairs_t *p, nmo_object_id_t fresh, nmo_object_id_t base,
                          unsigned depth)
{
    const nmo_behavior_state_t *f = behavior(p->repo, fresh), *b = behavior(p->repo, base);
    if (!f || !b || depth > 64 || !pair(p, fresh, base))
        return false;
    const nmo_array_t *fl[] = {&f->inputs,         &f->outputs,          &f->in_parameters,
                               &f->out_parameters, &f->local_parameters, &f->sub_behavior_links},
                      *bl[] = {&b->inputs,         &b->outputs,          &b->in_parameters,
                               &b->out_parameters, &b->local_parameters, &b->sub_behavior_links};
    for (size_t i = 0; i < sizeof(fl) / sizeof(*fl); i++)
        if (!pair_lane(p, fl[i], bl[i]))
            return false;
    bool ft = f->target_parameter.state == NMO_REF_RESOLVED,
         bt = b->target_parameter.state == NMO_REF_RESOLVED;
    if (ft != bt || (ft && !pair(p, f->target_parameter.id, b->target_parameter.id)))
        return false;
    if (f->operations.count != b->operations.count ||
        f->sub_behaviors.count != b->sub_behaviors.count)
        return false;
    for (size_t i = 0; i < f->operations.count; i++)
        if (!pair(p, lane_id(&f->operations, i), lane_id(&b->operations, i)) ||
            !pair_operation(p, lane_id(&f->operations, i), lane_id(&b->operations, i)))
            return false;
    for (size_t i = 0; i < f->sub_behaviors.count; i++)
        if (!pair_behavior(p, lane_id(&f->sub_behaviors, i), lane_id(&b->sub_behaviors, i),
                           depth + 1))
            return false;
    return true;
}

/* ---- Checking one candidate --------------------------------------------- */

typedef struct block_entry {
    nmf_guid_t guid;
    uint32_t version;
    const char *name;
    const nmf_library_import_t *import;
} block_entry_t;

/* The probe that makes one instance afresh: a script of its own with a node
 * of the block named as the graph is, inside graphs named as its owners
 * below the script are, since the names of some objects spell the path to
 * them. The expanded tree names things in the texts it was made from, so
 * they live as long as it does. */
typedef struct probe {
    nmf_buffer_t text;
    nmf_sources_t loaded;
    nmf_ast_t *elaborated;
} probe_t;

static void probe_dispose(probe_t *p)
{
    nmf_ast_destroy(p->elaborated);
    nmf_sources_dispose(&p->loaded);
    free(p->text.data);
}

static const nmf_ast_root_t *probe(nmo_context_t *ctx, const nmf_libraries_t *libraries,
                                   const block_entry_t *block, nmo_object_t *const *path,
                                   size_t depth, probe_t *p, nmf_report_t *r)
{
    nmf_printf(&p->text, "import %s as %s;\nscript probe on none {", block->import->name,
               block->import->alias);
    for (size_t i = 1; i < depth; i++) {
        nmf_printf(&p->text, " graph ");
        nmf_literal_write_name(&p->text, (nmf_text_t){path[i]->name, strlen(path[i]->name)});
        nmf_printf(&p->text, " {");
    }
    nmf_printf(&p->text, " node ");
    nmf_literal_write_name(&p->text, (nmf_text_t){path[depth]->name, strlen(path[depth]->name)});
    nmf_printf(&p->text, ": %s.", block->import->alias);
    nmf_literal_write_name(&p->text, (nmf_text_t){block->name, strlen(block->name)});
    nmf_printf(&p->text, ";");
    for (size_t i = 0; i < depth; i++)
        nmf_printf(&p->text, " }");
    nmf_printf(&p->text, "\n");
    if (p->text.failed)
        return NULL;
    const nmf_source_t source = {"probe.nmf", p->text.data, p->text.size};
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_sources_load(&source, 1, libraries, &p->loaded, &d);
    const nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    if (status == NMF_OK)
        status = nmf_build_expand(&catalog, &p->loaded, &p->elaborated, &d);
    if (status != NMF_OK) {
        nmf_core_status(r, status, &d);
        return NULL;
    }
    for (size_t i = 0; i < p->elaborated->root_count; i++)
        if (p->elaborated->roots[i]->kind == NMF_ROOT_SCRIPT)
            return p->elaborated->roots[i];
    return NULL;
}

/* Whether the snapshots of two lists of objects say the same, object by
 * object. */
static bool same_objects(const nmf_libnmo_snapshot_t *a, const nmf_libnmo_snapshot_t *b)
{
    const nmf_snapshot_t *x = nmf_snapshot_view(a), *y = nmf_snapshot_view(b);
    if (x->count != y->count)
        return false;
    for (size_t i = 1; i < x->count; i++)
        if (x->entries[i].file_id != y->entries[i].file_id ||
            x->entries[i].bytes.size != y->entries[i].bytes.size ||
            memcmp(x->entries[i].bytes.data, y->entries[i].bytes.data, x->entries[i].bytes.size))
            return false;
    return true;
}

static size_t repository_index(nmo_object_repository_t *repo, nmo_object_id_t id)
{
    size_t count = nmo_object_repository_get_count(repo);
    for (size_t i = 0; i < count; i++)
        if (nmo_object_repository_get_by_index(repo, i)->id == id)
            return i;
    return count;
}

typedef struct ordered {
    size_t index;
    nmo_object_id_t fresh, base;
} ordered_t;
static int by_index(const void *a, const void *b)
{
    const ordered_t *x = a, *y = b;
    return (x->index > y->index) - (x->index < y->index);
}

/* Name a fresh object and the document's one it stands for alike, by the
 * latter's file id. */
static bool stand_for(nmo_id_remap_t *fixed, nmo_id_remap_t *own, nmo_object_id_t fresh,
                      const nmo_object_t *base, nmo_status_t *status)
{
    if (nmo_id_remap_add(fixed, fresh, base->file_id) == NMO_OK &&
        nmo_id_remap_add(own, base->id, base->file_id) == NMO_OK)
        return true;
    *status = NMO_ERR_NOMEM;
    return false;
}

/* Build the block afresh beside the document's graph and compare. `path`
 * runs from the script down to the graph, which is path[depth]. True with
 * the graph's objects in `members` when they are the same; false when they
 * are not, or on an error, which goes to `status`. */
static bool verify(nmo_workspace_t *w, const nmf_libraries_t *libraries,
                   const block_entry_t *block, nmo_object_t *const *path, size_t depth,
                   nmf_block_instance_t *found, nmo_status_t *status, nmf_report_t *r)
{
    nmo_document_t *doc = nmo_workspace_get_document(w);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_context_t *ctx = nmo_document_get_context(doc);
    probe_t made = {0};
    const nmf_ast_root_t *root = probe(ctx, libraries, block, path, depth, &made, r);
    if (!root) {
        *status = made.text.failed ? NMO_ERR_NOMEM : NMO_ERR_INVALID_STATE;
        probe_dispose(&made);
        return false;
    }
    unsigned protocol = NMF_NATIVE_RTL_LEDGER;
    if (nmf_ast_has_behavior(made.elaborated))
        protocol = nmf_native_rtl_demand(made.elaborated).protocol;
    nmo_script_edit_tx_t *tx = NULL;
    nmf_plan_t plan = {0};
    pairs_t pairs = {.repo = repo};
    ordered_t *order = NULL;
    nmo_object_id_t *fresh_order = NULL, *base_order = NULL;
    nmf_libnmo_snapshot_t *left = NULL, *right = NULL;
    nmo_arena_t *arena = NULL;
    bool same = false;
    nmf_report_t built = {0};
    *status = nmo_script_edit_begin(w, "nemoflow-instance", &tx);
    if (*status == NMO_OK && nmf_structure_create_script(tx, root, protocol, libraries, &plan,
                                                         &built) == NMO_OK) {
        nmf_structure_t *s = plan.structure;
        /* The fresh graphs on the way down, each standing where the
         * document's does. */
        int *fresh_path = calloc(depth + 1, sizeof(*fresh_path));
        same = fresh_path != NULL;
        if (same)
            fresh_path[0] = s->root;
        for (size_t i = 1; same && i <= depth; i++)
            same = (fresh_path[i] = nmf_structure_named(s, fresh_path[i - 1], path[i]->name)) >= 0;
        same = same && pair_behavior(&pairs, s->roles[fresh_path[depth]].id, path[depth]->id, 0);
        *status = pairs.failed || !fresh_path ? NMO_ERR_NOMEM : NMO_OK;
        /* In the order of the document's objects, each with its fresh one. */
        order = same ? calloc(pairs.count, sizeof(*order)) : NULL;
        fresh_order = same ? calloc(pairs.count, sizeof(*fresh_order)) : NULL;
        base_order = same ? calloc(pairs.count, sizeof(*base_order)) : NULL;
        /* Both sides name objects by the document's file ids: the instance's
         * own and its owners'. */
        arena = same ? nmo_arena_create(NULL, 4096) : NULL;
        nmo_id_remap_t *fixed = arena ? nmo_id_remap_create(arena) : NULL;
        nmo_id_remap_t *own = arena ? nmo_id_remap_create(arena) : NULL;
        if (same && (!order || !fresh_order || !base_order || !fixed || !own)) {
            *status = NMO_ERR_NOMEM;
            same = false;
        }
        for (size_t i = 0; same && i < pairs.count; i++) {
            nmo_object_t *b = object(repo, pairs.base[i]);
            same = b && b->file_id && stand_for(fixed, own, pairs.fresh[i], b, status);
            if (same)
                order[i] = (ordered_t){repository_index(repo, b->id), pairs.fresh[i], b->id};
        }
        for (size_t i = 0; same && i < depth; i++)
            same = path[i]->file_id &&
                   stand_for(fixed, own, s->roles[fresh_path[i]].id, path[i], status);
        free(fresh_path);
        if (same) {
            qsort(order, pairs.count, sizeof(*order), by_index);
            for (size_t i = 0; i < pairs.count; i++) {
                fresh_order[i] = order[i].fresh;
                base_order[i] = order[i].base;
            }
            *status = nmf_snapshot_native(doc, own, base_order, pairs.count, &left);
            if (*status == NMO_OK)
                *status = nmf_snapshot_native(doc, fixed, fresh_order, pairs.count, &right);
            /* An object that refers to one outside the instance and its
             * owners, such as a pin wired from beside it, is more than a
             * node says. */
            if (*status == NMO_ERR_NOT_FOUND)
                *status = NMO_OK;
            else
                same = *status == NMO_OK && same_objects(left, right);
            same = same && left && right;
        }
    }
    if (tx)
        nmo_script_edit_rollback(tx);
    if (same && !(found->members = calloc(pairs.count, sizeof(*found->members)))) {
        *status = NMO_ERR_NOMEM;
        same = false;
    }
    if (same) {
        for (size_t i = 0; i < pairs.count; i++)
            found->members[i] = object(repo, pairs.base[i])->file_id;
        found->member_count = pairs.count;
    }
    nmf_libnmo_snapshot_destroy(left);
    nmf_libnmo_snapshot_destroy(right);
    nmo_arena_destroy(arena);
    free(order);
    free(fresh_order);
    free(base_order);
    free(pairs.fresh);
    free(pairs.base);
    nmf_structure_destroy(plan.structure);
    nmf_plan_dispose(&plan);
    probe_dispose(&made);
    return same;
}

/* ---- Finding them -------------------------------------------------------- */

static int by_file_id(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* The program a source that only imports these libraries is. */
static nmo_status_t imports_program(const nmf_libraries_t *libraries,
                                    const nmf_library_import_t *imports, size_t import_count,
                                    nmf_program_t **program, nmf_report_t *r)
{
    nmf_buffer_t text = {0};
    for (size_t i = 0; i < import_count; i++)
        nmf_printf(&text, "import %s as %s;\n", imports[i].name, imports[i].alias);
    if (text.failed)
        return NMO_ERR_NOMEM;
    const nmf_source_t source = {"imports.nmf", text.data ? text.data : "", text.size};
    nmf_diagnostic_t d = {0};
    nmf_status_t analyzed = nmf_program_analyze(&source, 1, libraries, program, &d);
    free(text.data);
    return analyzed == NMF_OK ? NMO_OK : nmf_core_status(r, analyzed, &d);
}

/* The blocks with identity the imports declare. */
static nmo_status_t library_blocks(const nmf_program_t *program,
                                   const nmf_library_import_t *imports, size_t import_count,
                                   block_entry_t **out, size_t *count)
{
    size_t n = nmf_program_block_count(program);
    *out = calloc(n + 1, sizeof(**out));
    if (!*out)
        return NMO_ERR_NOMEM;
    *count = 0;
    for (size_t i = 0; i < n; i++) {
        nmf_block_info_t info;
        nmf_block_describe(nmf_program_block(program, i), &info);
        for (size_t j = 0; info.identity && !info.external && j < import_count; j++)
            if (info.path && !strcmp(info.path, imports[j].name))
                (*out)[(*count)++] =
                    (block_entry_t){info.guid, info.version, info.name, &imports[j]};
    }
    return NMO_OK;
}

static void instance_dispose(nmf_block_instance_t *it)
{
    free(it->members);
    free(it->name);
    free(it->library);
    free(it->alias);
    free(it->block);
}

static char *copy(const char *text)
{
    size_t size = strlen(text) + 1;
    char *out = malloc(size);
    if (out)
        memcpy(out, text, size);
    return out;
}

/* The objects from the script down to the graph at `index`; its depth, or
 * zero when it has no owner or memory runs out. */
static size_t owners(nmo_object_repository_t *repo, const nmo_object_id_t *ids,
                     const nmo_object_id_t *parent, size_t count, size_t index,
                     nmo_object_t ***out)
{
    size_t depth = 0;
    for (size_t at = index; parent[at] && depth <= 64; depth++) {
        size_t next = 0;
        while (next < count && ids[next] != parent[at])
            next++;
        if (next == count)
            return 0;
        at = next;
    }
    if (!depth || depth > 64 || !(*out = calloc(depth + 1, sizeof(**out))))
        return 0;
    for (size_t at = index, i = depth + 1; i-- > 0;) {
        (*out)[i] = object(repo, ids[at]);
        if (i) {
            size_t next = 0;
            while (ids[next] != parent[at])
                next++;
            at = next;
        }
    }
    return depth;
}

nmo_status_t nmf_instances_find(nmo_workspace_t *w, const nmf_libraries_t *libraries,
                                const nmf_library_import_t *imports, size_t import_count,
                                nmf_instances_t *out, nmf_report_t *r)
{
    *out = (nmf_instances_t){0};
    if (!import_count)
        return NMO_OK;
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    size_t count = nmo_object_repository_get_count(repo);
    /* Each graph's owner, from the lanes that hold graphs. */
    nmo_object_id_t *parent = calloc(count + 1, sizeof(*parent));
    nmo_object_id_t *ids = calloc(count + 1, sizeof(*ids));
    if (!parent || !ids) {
        free(parent);
        free(ids);
        return NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < count; i++)
        ids[i] = nmo_object_repository_get_by_index(repo, i)->id;
    size_t candidates = 0;
    for (size_t i = 0; i < count; i++) {
        const nmo_behavior_state_t *b = behavior(repo, ids[i]);
        nmf_guid_t guid;
        uint32_t version;
        candidates += b && identity_of(repo, b, &guid, &version);
        for (size_t j = 0; b && j < b->sub_behaviors.count; j++) {
            nmo_object_id_t child = lane_id(&b->sub_behaviors, j);
            for (size_t k = 0; k < count; k++)
                if (ids[k] == child)
                    parent[k] = ids[i];
        }
    }
    nmf_program_t *program = NULL;
    block_entry_t *blocks = NULL;
    size_t block_count = 0;
    nmo_status_t status = imports_program(libraries, imports, import_count, &program, r);
    if (status == NMO_OK && candidates)
        status = library_blocks(program, imports, import_count, &blocks, &block_count);
    out->blocks = candidates && status == NMO_OK ? calloc(candidates, sizeof(*out->blocks)) : NULL;
    if (candidates && status == NMO_OK && !out->blocks)
        status = NMO_ERR_NOMEM;
    for (size_t i = 0; candidates && status == NMO_OK && i < count; i++) {
        nmo_object_t *graph = object(repo, ids[i]);
        const nmo_behavior_state_t *b = behavior(repo, ids[i]);
        nmf_guid_t guid;
        uint32_t version;
        if (!b || !parent[i] || !graph->name || !identity_of(repo, b, &guid, &version))
            continue;
        const block_entry_t *block = NULL;
        for (size_t j = 0; !block && j < block_count; j++)
            if (nmf_guid_equal(blocks[j].guid, guid) && blocks[j].version == version)
                block = &blocks[j];
        nmo_object_t **path = NULL;
        size_t depth = block ? owners(repo, ids, parent, count, i, &path) : 0;
        bool names = depth > 0;
        for (size_t j = 1; names && j < depth; j++)
            names = path[j]->name != NULL;
        nmf_block_instance_t found = {0};
        bool same = names && verify(w, libraries, block, path, depth, &found, &status, r);
        free(path);
        if (!same)
            continue;
        qsort(found.members, found.member_count, sizeof(*found.members), by_file_id);
        found.graph = graph->file_id;
        found.name = copy(graph->name);
        found.library = copy(block->import->name);
        found.alias = copy(block->import->alias);
        found.block = copy(block->name);
        out->blocks[out->block_count++] = found;
        if (!found.name || !found.library || !found.alias || !found.block)
            status = NMO_ERR_NOMEM;
    }
    free(blocks);
    free(parent);
    free(ids);
    if (status != NMO_OK) {
        nmf_program_destroy(program);
        nmf_instances_dispose(out);
        return status;
    }
    /* An instance inside another is written by the outer one's node. */
    bool *inside = calloc(out->block_count + 1, sizeof(*inside));
    if (!inside) {
        nmf_instances_dispose(out);
        return NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < out->block_count; i++)
        for (size_t j = 0; !inside[i] && j < out->block_count; j++)
            inside[i] = j != i && bsearch(&out->blocks[i].graph, out->blocks[j].members,
                                          out->blocks[j].member_count, sizeof(uint32_t),
                                          by_file_id);
    size_t kept = 0;
    for (size_t i = 0; i < out->block_count; i++) {
        if (inside[i])
            instance_dispose(&out->blocks[i]);
        else
            out->blocks[kept++] = out->blocks[i];
    }
    out->block_count = kept;
    free(inside);
    /* The operations, whose inputs may read what the instances hold. */
    status = nmf_operation_instances_find(w, program, imports, import_count, out);
    nmf_program_destroy(program);
    if (status != NMO_OK)
        nmf_instances_dispose(out);
    return status;
}

nmo_status_t nmf_instances_of_source(nmo_workspace_t *w, const nmf_libraries_t *libraries,
                                     const nmf_ast_t *source, nmf_instances_t *out,
                                     nmf_report_t *r)
{
    *out = (nmf_instances_t){0};
    size_t count = 0;
    for (size_t i = 0; source && i < source->root_count; i++)
        count += source->roots[i]->kind == NMF_ROOT_IMPORT && source->roots[i]->as.import.library;
    if (!count)
        return NMO_OK;
    nmf_library_import_t *imports = calloc(count, sizeof(*imports));
    if (!imports)
        return NMO_ERR_NOMEM;
    count = 0;
    for (size_t i = 0; i < source->root_count; i++) {
        const nmf_ast_root_t *root = source->roots[i];
        if (root->kind == NMF_ROOT_IMPORT && root->as.import.library)
            imports[count++] = (nmf_library_import_t){root->as.import.path.data,
                                                      root->name.text.data};
    }
    nmo_status_t status = nmf_instances_find(w, libraries, imports, count, out, r);
    free(imports);
    return status;
}

nmo_status_t nmf_instances_of_file(nmo_context_t *ctx, const char *path,
                                   const nmf_libraries_t *libraries, const nmf_ast_t *source,
                                   nmf_instances_t *out, nmf_report_t *r)
{
    *out = (nmf_instances_t){0};
    bool imports = false;
    for (size_t i = 0; source && i < source->root_count; i++)
        imports |= source->roots[i]->kind == NMF_ROOT_IMPORT && source->roots[i]->as.import.library;
    if (!imports)
        return NMO_OK;
    nmo_document_t *doc = NULL;
    nmo_workspace_t *w = NULL;
    nmo_status_t status = nmo_document_load_file(ctx, path, NULL, &doc);
    if (status == NMO_OK)
        status = nmo_workspace_create(ctx, doc, &w);
    if (status == NMO_OK)
        status = nmf_instances_of_source(w, libraries, source, out, r);
    nmo_workspace_destroy(w);
    nmo_document_destroy(doc);
    return status;
}

const nmf_block_instance_t *nmf_instances_owner(const nmf_instances_t *instances,
                                                uint32_t file_id)
{
    for (size_t i = 0; instances && i < instances->block_count; i++) {
        const nmf_block_instance_t *it = &instances->blocks[i];
        if (bsearch(&file_id, it->members, it->member_count, sizeof(*it->members), by_file_id))
            return it;
    }
    return NULL;
}

void nmf_instances_dispose(nmf_instances_t *instances)
{
    for (size_t i = 0; i < instances->block_count; i++)
        instance_dispose(&instances->blocks[i]);
    for (size_t i = 0; i < instances->operation_count; i++)
        nmf_operation_instance_dispose(&instances->operations[i]);
    free(instances->blocks);
    free(instances->operations);
    free(instances->members);
    *instances = (nmf_instances_t){0};
}
