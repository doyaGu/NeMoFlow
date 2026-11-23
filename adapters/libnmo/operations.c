/* The parameter operations of a document that a Level 0 export writes as
 * items (instances.h, §3.10.18). */
#include "instances.h"
#include "structure.h"
#include "../../src/language/block.h"
#include "../../src/model/parameter_types.h"
#include "../../src/model/set.h"
#include "../../src/verification/snapshot.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_id_remap.h"
#include "object/nmo_class_ids.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "core/nmo_arena.h"
#include "runtime/nmo_workspace.h"
#include <stdlib.h>
#include <string.h>

/* ---- What the imports declare ------------------------------------------- */

/* An operation an import declares at its top level, and the import's alias. */
typedef struct named_operation {
    nmf_guid_t guid;
    const nmf_extern_operation_t *declaration;
    const nmf_library_import_t *import;
    const char *name;
} named_operation_t;

/* A declared type, and how a source that makes these imports writes it: as
 * a word of the language, or after the alias of an import that declares it
 * at its top level; `name` is NULL when it cannot. */
typedef struct named_type {
    nmf_guid_t guid;
    const nmf_extern_type_t *declaration;
    const nmf_library_import_t *import; /* NULL for a word of the language. */
    const char *name;
} named_type_t;

typedef struct declared {
    named_operation_t *operations;
    named_type_t *types;
    nmf_set_t operations_by_guid, types_by_guid;
} declared_t;

static bool same_operation(const void *a, const void *b)
{
    return nmf_guid_equal(((const named_operation_t *)a)->guid,
                          ((const named_operation_t *)b)->guid);
}
static bool same_type(const void *a, const void *b)
{
    return nmf_guid_equal(((const named_type_t *)a)->guid, ((const named_type_t *)b)->guid);
}

/* The import a declaration at a library's top level is in; NULL for one
 * elsewhere. */
static const nmf_library_import_t *import_of(const char *path, const char *place,
                                             const nmf_library_import_t *imports,
                                             size_t import_count)
{
    for (size_t i = 0; !place && path && i < import_count; i++)
        if (!strcmp(path, imports[i].name))
            return &imports[i];
    return NULL;
}

static nmo_status_t declare(const nmf_program_t *program, const nmf_library_import_t *imports,
                            size_t import_count, declared_t *d)
{
    size_t operations = nmf_program_operation_count(program),
           types = nmf_program_type_count(program);
    d->operations_by_guid.same = same_operation;
    d->types_by_guid.same = same_type;
    d->operations = calloc(operations + 1, sizeof(*d->operations));
    d->types = calloc(types + 1, sizeof(*d->types));
    if (!d->operations || !d->types)
        return NMO_ERR_NOMEM;
    for (size_t i = 0, n = 0; i < operations; i++) {
        nmf_extern_operation_info_t info;
        const nmf_extern_operation_t *o = nmf_program_operation(program, i);
        nmf_extern_operation_describe(o, &info);
        const nmf_library_import_t *import = import_of(info.path, info.place, imports, import_count);
        if (!import)
            continue;
        d->operations[n] = (named_operation_t){info.guid, o, import, info.name};
        const void *there =
            nmf_set_add(&d->operations_by_guid, nmf_hash_guid(info.guid), &d->operations[n]);
        if (!there)
            return NMO_ERR_NOMEM;
        n += there == &d->operations[n];
    }
    for (size_t i = 0, n = 0; i < types; i++) {
        nmf_extern_type_info_t info;
        const nmf_extern_type_t *t = nmf_program_type(program, i);
        nmf_extern_type_describe(t, &info);
        const nmf_word_t *word = nmf_word_of_guid(info.guid);
        const nmf_library_import_t *import = import_of(info.path, info.place, imports, import_count);
        d->types[n] = (named_type_t){info.guid, t, word ? NULL : import,
                                     word ? word->word : import ? info.name : NULL};
        named_type_t *there =
            (named_type_t *)nmf_set_add(&d->types_by_guid, nmf_hash_guid(info.guid), &d->types[n]);
        if (!there)
            return NMO_ERR_NOMEM;
        if (there == &d->types[n])
            n++;
        else if (!there->name && d->types[n].name) {
            there->import = d->types[n].import;
            there->name = d->types[n].name;
        }
    }
    return NMO_OK;
}

static void declared_release(declared_t *d)
{
    nmf_set_release(&d->operations_by_guid);
    nmf_set_release(&d->types_by_guid);
    free(d->operations);
    free(d->types);
}

static nmf_guid_t ours(nmo_guid_t g)
{
    return (nmf_guid_t){g.d1, g.d2};
}
/* The declared type of a guid the source can name; NULL for none. */
static const named_type_t *type_of(const declared_t *d, nmo_guid_t guid)
{
    named_type_t key = {.guid = ours(guid)};
    const named_type_t *t = nmf_set_find(&d->types_by_guid, nmf_hash_guid(key.guid), &key);
    return t && t->name ? t : NULL;
}

/* ---- Candidates ---------------------------------------------------------- */

/* An operation of the document the source could write, and what building
 * it afresh made. */
typedef struct candidate {
    nmo_object_t *objects[4]; /* The operation, its inputs and its output. */
    nmo_object_t *graph;      /* The graph whose operations it is among. */
    const named_operation_t *operation;
    const named_type_t *types[3]; /* The result's, then each input's taken. */
    size_t input_count;
    nmo_object_t *sources[2]; /* What each input reads; NULL for nothing. */
    nmo_object_t **destinations; /* What its output writes, in its order. */
    size_t destination_count;
    nmo_object_id_t fresh[4];
    bool same;
} candidate_t;

/* An operation and the graph it is in, from the graphs' lanes. */
typedef struct placed {
    nmo_object_id_t operation;
    nmo_object_t *graph;
} placed_t;
static int by_operation(const void *a, const void *b)
{
    nmo_object_id_t x = ((const placed_t *)a)->operation, y = ((const placed_t *)b)->operation;
    return (x > y) - (x < y);
}

static nmo_object_t *referenced(nmo_object_repository_t *repo, const nmo_ref_t *ref)
{
    return ref->state == NMO_REF_RESOLVED ? nmo_object_repository_find_by_id(repo, ref->id) : NULL;
}
static nmo_object_t *of_class(nmo_object_t *o, uint32_t class_id)
{
    return o && o->class_id == class_id && o->state && o->file_id ? o : NULL;
}

/* Whether an object a parameter reads has a record the source can name: a
 * parameter that is no member of an instance of a block, which has a raw
 * record of its own or is a parameter of an operation. */
static bool nameable(const nmf_instances_t *instances, const nmo_object_t *o)
{
    switch (o->class_id) {
    case NMO_CID_PARAMETER:
    case NMO_CID_PARAMETERIN:
    case NMO_CID_PARAMETEROUT:
    case NMO_CID_PARAMETERLOCAL:
        return o->file_id && o->state && !nmf_instances_owner(instances, o->file_id);
    default:
        return false;
    }
}

/* What the source would write for an operation of the document; false for
 * one it cannot write: of an operation no import declares, of types it
 * cannot name or the operation has no function for, or whose parameters
 * read or write what has no record. */
static bool describe(nmo_object_repository_t *repo, const declared_t *d,
                     const nmf_instances_t *instances, nmo_object_t *o, nmo_object_t *graph,
                     candidate_t *c)
{
    const nmo_parameteroperation_state_t *q = o->state;
    named_operation_t key = {.guid = ours(q->operation_guid)};
    *c = (candidate_t){
        .objects = {o, of_class(referenced(repo, &q->in1.ref), NMO_CID_PARAMETERIN),
                    of_class(referenced(repo, &q->in2.ref), NMO_CID_PARAMETERIN),
                    of_class(referenced(repo, &q->out.ref), NMO_CID_PARAMETEROUT)},
        .graph = graph,
        .operation = nmf_set_find(&d->operations_by_guid, nmf_hash_guid(key.guid), &key)};
    if (!graph || !c->operation || !c->objects[1] || !c->objects[2] || !c->objects[3])
        return false;
    const nmo_parameterin_state_t *inputs[2] = {c->objects[1]->state, c->objects[2]->state};
    const nmo_parameterout_state_t *output = c->objects[3]->state;
    /* Inputs it does not take are None's, and come last. */
    bool taken[2] = {!nmf_guid_equal(ours(inputs[0]->type_guid), NMF_GUID_NONE),
                     !nmf_guid_equal(ours(inputs[1]->type_guid), NMF_GUID_NONE)};
    if (taken[1] && !taken[0])
        return false;
    c->input_count = (size_t)taken[0] + taken[1];
    if (!(c->types[0] = type_of(d, output->base.type_guid)))
        return false;
    for (size_t k = 0; k < 2; k++) {
        nmo_object_t *source = referenced(repo, &inputs[k]->source);
        if (k < c->input_count && !(c->types[k + 1] = type_of(d, inputs[k]->type_guid)))
            return false;
        if (source && (k >= c->input_count || !nameable(instances, source)))
            return false;
        c->sources[k] = source;
    }
    const nmf_extern_type_t *in1 = c->input_count > 0 ? c->types[1]->declaration : NULL,
                            *in2 = c->input_count > 1 ? c->types[2]->declaration : NULL;
    if (nmf_extern_operation_finds(c->operation->declaration, c->types[0]->declaration, in1,
                                   in2) != 1 ||
        (output->destination_count && !output->destination_ids))
        return false;
    for (uint32_t k = 0; k < output->destination_count; k++) {
        nmo_object_t *to = referenced(repo, &output->destination_ids[k]);
        if (!to || !nameable(instances, to))
            return false;
    }
    if (!output->destination_count)
        return true;
    /* Kept from here on, so that it is freed with the candidates. */
    if (!(c->destinations = calloc(output->destination_count, sizeof(*c->destinations))))
        return false;
    for (uint32_t k = 0; k < output->destination_count; k++)
        c->destinations[c->destination_count++] = referenced(repo, &output->destination_ids[k]);
    return true;
}

/* ---- Building them afresh ------------------------------------------------ */

/* Each candidate made again in its graph through the binding's builder and
 * linked to what it reads; one the host refuses is not the same. */
static void build(nmo_script_edit_tx_t *tx, candidate_t *candidates, size_t count)
{
    const nmf_builder_t b = nmf_libnmo_builder(tx);
    for (size_t i = 0; i < count; i++) {
        candidate_t *c = &candidates[i];
        nmf_operation_function_t f = {c->types[0]->guid, NMF_GUID_NONE, NMF_GUID_NONE};
        if (c->input_count > 0)
            f.input1 = c->types[1]->guid;
        if (c->input_count > 1)
            f.input2 = c->types[2]->guid;
        nmf_object_t made = 0, parameters[3] = {0, 0, 0};
        c->same = !b.operation(b.user, c->graph->id, c->operation->guid, &f, &made, parameters);
        for (size_t k = 0; c->same && k < 2; k++)
            c->same = !c->sources[k] ||
                      !b.connect(b.user, c->sources[k]->id, parameters[k]);
        for (size_t k = 0; c->same && k < c->destination_count; k++)
            c->same = !b.connect(b.user, parameters[2], c->destinations[k]->id);
        c->fresh[0] = (nmo_object_id_t)made;
        for (size_t k = 0; k < 3; k++)
            c->fresh[k + 1] = (nmo_object_id_t)parameters[k];
    }
}

/* Whether what was built for each candidate says what the document's
 * objects do, object by object, both named by the document's file ids: the
 * members, the graphs they are in and what their inputs read. */
static nmo_status_t compare(nmo_document_t *doc, candidate_t *candidates, size_t count)
{
    size_t n = 0;
    for (size_t i = 0; i < count; i++)
        n += candidates[i].same;
    if (!n)
        return NMO_OK;
    nmo_object_id_t *base = calloc(4 * n, sizeof(*base)), *fresh = calloc(4 * n, sizeof(*fresh));
    size_t *which = calloc(n, sizeof(*which));
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    nmo_id_remap_t *own = arena ? nmo_id_remap_create(arena) : NULL,
                   *fixed = arena ? nmo_id_remap_create(arena) : NULL;
    nmf_libnmo_snapshot_t *left = NULL, *right = NULL;
    nmo_status_t status = base && fresh && which && own && fixed ? NMO_OK : NMO_ERR_NOMEM;
    for (size_t i = 0, at = 0; status == NMO_OK && i < count; i++) {
        candidate_t *c = &candidates[i];
        if (!c->same)
            continue;
        which[at / 4] = i;
        size_t context = 3 + c->destination_count;
        for (size_t k = 0; status == NMO_OK && k < context; k++) {
            const nmo_object_t *o = k == 0 ? c->graph
                                    : k < 3 ? c->sources[k - 1]
                                            : c->destinations[k - 3];
            if (o && (status = nmo_id_remap_add(own, o->id, o->file_id)) == NMO_OK)
                status = nmo_id_remap_add(fixed, o->id, o->file_id);
        }
        for (size_t m = 0; status == NMO_OK && m < 4; m++, at++) {
            base[at] = c->objects[m]->id;
            fresh[at] = c->fresh[m];
            if ((status = nmo_id_remap_add(own, base[at], c->objects[m]->file_id)) == NMO_OK)
                status = nmo_id_remap_add(fixed, fresh[at], c->objects[m]->file_id);
        }
    }
    if (status == NMO_OK)
        status = nmf_snapshot_native(doc, own, base, 4 * n, &left);
    if (status == NMO_OK)
        status = nmf_snapshot_native(doc, fixed, fresh, 4 * n, &right);
    if (status == NMO_OK) {
        const nmf_snapshot_t *x = nmf_snapshot_view(left), *y = nmf_snapshot_view(right);
        for (size_t j = 0; j < n; j++) {
            candidate_t *c = &candidates[which[j]];
            for (size_t m = 1 + 4 * j; c->same && m < 1 + 4 * (j + 1); m++)
                c->same = x->entries[m].file_id == y->entries[m].file_id &&
                          x->entries[m].bytes.size == y->entries[m].bytes.size &&
                          !memcmp(x->entries[m].bytes.data, y->entries[m].bytes.data,
                                  x->entries[m].bytes.size);
        }
    } else if (status == NMO_ERR_NOT_FOUND) {
        /* Something refers to an object outside those named: none is
         * written as an item. */
        for (size_t i = 0; i < count; i++)
            candidates[i].same = false;
        status = NMO_OK;
    }
    nmf_libnmo_snapshot_destroy(left);
    nmf_libnmo_snapshot_destroy(right);
    nmo_arena_destroy(arena);
    free(base);
    free(fresh);
    free(which);
    return status;
}

/* ---- Keeping them -------------------------------------------------------- */

static char *copy(const char *text)
{
    size_t size = text ? strlen(text) + 1 : 0;
    char *out = size ? malloc(size) : NULL;
    if (out)
        memcpy(out, text, size);
    return out;
}

static bool keep(const candidate_t *c, nmf_operation_instance_t *out)
{
    *out = (nmf_operation_instance_t){.library = copy(c->operation->import->name),
                                      .alias = copy(c->operation->import->alias),
                                      .name = copy(c->operation->name),
                                      .input_count = c->input_count};
    bool ok = out->library && out->alias && out->name;
    for (size_t m = 0; m < 4; m++)
        out->members[m] = c->objects[m]->file_id;
    for (size_t k = 0; ok && k <= c->input_count; k++) {
        const nmf_library_import_t *import = c->types[k]->import;
        nmf_written_type_t *t = &out->types[k];
        t->name = copy(c->types[k]->name);
        t->library = import ? copy(import->name) : NULL;
        t->qualifier = import ? copy(import->alias) : NULL;
        ok = t->name && (!import || (t->library && t->qualifier));
    }
    for (size_t k = 0; k < c->input_count; k++)
        out->sources[k] = c->sources[k] ? c->sources[k]->file_id : 0;
    if (ok && c->destination_count &&
        !(out->destinations = calloc(c->destination_count, sizeof(*out->destinations))))
        ok = false;
    for (size_t k = 0; ok && k < c->destination_count; k++)
        out->destinations[out->destination_count++] = c->destinations[k]->file_id;
    return ok;
}

void nmf_operation_instance_dispose(nmf_operation_instance_t *it)
{
    free(it->destinations);
    free(it->library);
    free(it->alias);
    free(it->name);
    for (size_t k = 0; k < 3; k++) {
        free(it->types[k].library);
        free(it->types[k].qualifier);
        free(it->types[k].name);
    }
}

static int by_member(const void *a, const void *b)
{
    uint32_t x = ((const struct nmf_operation_member *)a)->file_id,
             y = ((const struct nmf_operation_member *)b)->file_id;
    return (x > y) - (x < y);
}

const nmf_operation_instance_t *nmf_instances_operation(const nmf_instances_t *instances,
                                                        uint32_t file_id, size_t *member)
{
    if (!instances || !instances->operation_count)
        return NULL;
    const struct nmf_operation_member key = {.file_id = file_id};
    const struct nmf_operation_member *found = bsearch(
        &key, instances->members, 4 * instances->operation_count, sizeof(key), by_member);
    if (!found)
        return NULL;
    if (member)
        *member = found->member;
    return &instances->operations[found->operation];
}

/* ---- Finding them -------------------------------------------------------- */

/* Each operation of the document and the graph it is in, by the operation. */
static placed_t *placements(nmo_object_repository_t *repo, size_t *count)
{
    size_t objects = nmo_object_repository_get_count(repo), n = 0;
    for (size_t i = 0; i < objects; i++) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        const nmo_behavior_state_t *b = o->class_id == NMO_CID_BEHAVIOR ? o->state : NULL;
        n += b ? b->operations.count : 0;
    }
    placed_t *out = calloc(n + 1, sizeof(*out));
    if (!out)
        return NULL;
    *count = 0;
    for (size_t i = 0; i < objects; i++) {
        nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        const nmo_behavior_state_t *b = o->class_id == NMO_CID_BEHAVIOR ? o->state : NULL;
        for (size_t j = 0; b && j < b->operations.count; j++) {
            const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)b->operations.data + j;
            if (ref->ref.state == NMO_REF_RESOLVED)
                out[(*count)++] = (placed_t){ref->ref.id, o};
        }
    }
    qsort(out, *count, sizeof(*out), by_operation);
    return out;
}

nmo_status_t nmf_operation_instances_find(nmo_workspace_t *w, const nmf_program_t *program,
                                          const nmf_library_import_t *imports, size_t import_count,
                                          nmf_instances_t *out)
{
    if (!program || !import_count || !nmf_program_operation_count(program))
        return NMO_OK;
    nmo_document_t *doc = nmo_workspace_get_document(w);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    size_t objects = nmo_object_repository_get_count(repo), placed_count = 0, count = 0;
    declared_t d = {0};
    placed_t *placed = placements(repo, &placed_count);
    candidate_t *candidates = placed ? calloc(placed_count + 1, sizeof(*candidates)) : NULL;
    nmo_status_t status = candidates ? declare(program, imports, import_count, &d) : NMO_ERR_NOMEM;
    for (size_t i = 0; status == NMO_OK && i < objects; i++) {
        nmo_object_t *o = of_class(nmo_object_repository_get_by_index(repo, i),
                                   NMO_CID_PARAMETEROPERATION);
        const placed_t key = {.operation = o ? o->id : 0};
        const placed_t *in =
            o ? bsearch(&key, placed, placed_count, sizeof(key), by_operation) : NULL;
        if (in && count < placed_count &&
            describe(repo, &d, out, o, in->graph, &candidates[count]))
            count++;
    }
    nmo_script_edit_tx_t *tx = NULL;
    if (status == NMO_OK && count)
        status = nmo_script_edit_begin(w, "nemoflow-operation", &tx);
    if (status == NMO_OK && count) {
        build(tx, candidates, count);
        status = compare(doc, candidates, count);
    }
    if (tx)
        nmo_script_edit_rollback(tx);
    size_t same = 0;
    for (size_t i = 0; status == NMO_OK && i < count; i++)
        same += candidates[i].same;
    if (status == NMO_OK && same) {
        out->operations = calloc(same, sizeof(*out->operations));
        out->members = calloc(4 * same, sizeof(*out->members));
        if (!out->operations || !out->members)
            status = NMO_ERR_NOMEM;
    }
    for (size_t i = 0; status == NMO_OK && same && i < count; i++) {
        if (!candidates[i].same)
            continue;
        size_t at = out->operation_count++;
        if (!keep(&candidates[i], &out->operations[at]))
            status = NMO_ERR_NOMEM;
        for (uint32_t m = 0; m < 4; m++)
            out->members[4 * at + m] = (struct nmf_operation_member){
                out->operations[at].members[m], (uint32_t)at, m};
    }
    if (status == NMO_OK && out->operation_count)
        qsort(out->members, 4 * out->operation_count, sizeof(*out->members), by_member);
    declared_release(&d);
    for (size_t i = 0; candidates && i < count; i++)
        free(candidates[i].destinations);
    free(candidates);
    free(placed);
    return status;
}
