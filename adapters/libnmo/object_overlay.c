/* Batch edits operate on the verified detached object projection. Bind all
 * selectors to the original repository before changing any field values. */
#include "internal.h"
#include "scene_overlay.h"
#include "../../src/language/literal.h"
#include "../../src/language/objects.h"
#include "../../src/language/selector.h"
#include "../../src/verification/snapshot.h"
#include "document/nmo_document_load.h"
#include "object/nmo_object_enum_defs.h"
#include <stdlib.h>
#include <string.h>

typedef nmf_ast_value_t value_t;
typedef nmf_ast_root_t root_t;
typedef nmf_ast_expr_t expr_t;

typedef struct {
    value_t *slot;
    root_t *script;
    value_t value;
} change_t;

typedef struct {
    nmf_ast_t *tree;
    value_t *table;
    const nmo_object_repository_t *repo;
    const root_t *overlay;
    const char *sha;
    nmf_report_t *report;
    change_t *changes;
    size_t count;
} batch_t;

static nmo_status_t invalid(batch_t *b, const char *message)
{
    return nmf_error(b->report, NMO_ERR_INVALID_ARGUMENT, "E_FLOW_OBJECT: %s", message);
}

bool nmf_object_batch(nmo_document_t *base, const char *sha, const nmf_ast_t *a)
{
    if (!a || !a->root_count)
        return false;
    size_t contracts = 0;
    for (size_t i = 0; i < a->root_count; ++i) {
        const root_t *r = a->roots[i];
        if (r->kind == NMF_ROOT_CLASS && nmf_ast_attribute(r,"section")) ++contracts;
        else if (r->kind != NMF_ROOT_OBJECT_OVERLAY) return false;
    }
    if (contracts) return contracts < a->root_count;
    for (size_t i = 0; i < a->root_count; ++i) {
        const root_t *r = a->roots[i];
        if (r->as.object_overlay.remove ||
            nmf_text_is(r->as.object_overlay.selector->as.path.name.text, "manager"))
            return true;
    }
    /* Select one writer for the whole transaction. A missing retained lane
     * may still be constructible by the lossless object projection. Binding
     * and validation errors must be reported by the native plan itself. */
    nmf_plan_t probe = {0};
    nmo_status_t status = nmf_scene_overlay_plan(base, sha, a, &probe, NULL);
    nmf_plan_dispose(&probe);
    return status == NMO_ERR_NOT_SUPPORTED;
}

static nmo_status_t resolve(batch_t *b, const expr_t *expr, const char *kind, root_t **out)
{
    nmo_object_t *object = NULL;
    NMO_RETURN_IF_ERROR(nmf_stored_object(b->repo, b->overlay, b->sha, expr, kind, &object, b->report));
    uint32_t id = object->file_id;
    /* Indexed documents declare IDs explicitly. Native creation declarations
     * follow repository order, skipping the records owned by a script.
     * No display name or generated symbol is used as a stored ID. */
    size_t cursor = 0;
    for (size_t i = 0; i < b->tree->root_count; ++i) {
        root_t *r = b->tree->roots[i];
        if (r->kind != NMF_ROOT_OBJECT && r->kind != NMF_ROOT_SCRIPT)
            continue;
        const value_t *key =
            r->kind == NMF_ROOT_OBJECT ? nmf_ast_record_field(r->as.object.fields, "id") : NULL;
        uint32_t stored = 0;
        if (key) {
            stored = (uint32_t)key->as.unsigned_integer;
        } else {
            while (cursor < nmo_object_repository_get_count(b->repo)) {
                const nmo_object_t *o = nmo_object_repository_get_by_index(b->repo, cursor++);
                if (o->class_id == NMF_DOC_SCRIPT) {
                    const nmo_behavior_state_t *state = o->state;
                    if (!state || !(state->flags & CKBEHAVIOR_SCRIPT))
                        continue;
                } else if (!nmf_doc_class_name(o->class_id) && !nmf_plugin_class(o->class_id))
                    continue;
                if ((o->class_id == NMF_DOC_SCRIPT) != (r->kind == NMF_ROOT_SCRIPT))
                    return invalid(b, "inconsistent document order");
                stored = o->file_id;
                break;
            }
        }
        if (stored == id) {
            *out = r;
            return NMO_OK;
        }
    }
    return nmf_error(b->report, NMO_ERR_NOT_SUPPORTED, "E_FLOW_CAPABILITY: file_id=%u is owned by a script",
                     id);
}

static nmo_status_t bind_references(batch_t *b, value_t *v)
{
    if (v->kind == NMF_VALUE_EXPRESSION) {
        root_t *object = NULL;
        NMO_RETURN_IF_ERROR(resolve(b, v->as.expression, "object", &object));
        v->kind = NMF_VALUE_REF;
        v->as.text = object->name.text;
    } else if (v->kind == NMF_VALUE_RECORD) {
        for (size_t i = 0; i < v->as.record.count; ++i)
            NMO_RETURN_IF_ERROR(bind_references(b, v->as.record.fields[i].value));
    } else if (v->kind == NMF_VALUE_ARRAY) {
        for (size_t i = 0; i < v->as.array.count; ++i)
            NMO_RETURN_IF_ERROR(bind_references(b, v->as.array.items[i]));
    }
    return NMO_OK;
}

static bool alternative(nmf_text_t a, nmf_text_t b)
{
    static const char *const pairs[][2] = {{"texture", "textures"}, {"local_position", "world_matrix"},
                                           {"primitive", "obj"},    {"initial_position", "initial_condition"},
                                           {"data", "value"},       {"data", "reference"},
                                           {"reference", "value"},  {"chunk", "sections"}};
    for (size_t i = 0; i < sizeof(pairs) / sizeof(*pairs); ++i)
        if ((nmf_text_is(a, pairs[i][0]) && nmf_text_is(b, pairs[i][1])) ||
            (nmf_text_is(b, pairs[i][0]) && nmf_text_is(a, pairs[i][1])))
            return true;
    return false;
}

static value_t *field(batch_t *b, value_t *record, nmf_text_t key, bool create, bool aliases)
{
    if (!record || record->kind != NMF_VALUE_RECORD || !key.size)
        return NULL;
    size_t n = record->as.record.count;
    nmf_ast_field_t *fields = record->as.record.fields;
    for (size_t i = 0; i < n; ++i)
        if (nmf_text_equal(fields[i].key, key))
            return fields[i].value;
    if (!create)
        return NULL;
    for (size_t i = 0; aliases && i < n; ++i)
        if (alternative(fields[i].key, key)) {
            fields[i].key = key;
            return fields[i].value;
        }
    nmf_ast_field_t *next = nmf_arena_alloc(&b->tree->arena, (n + 1) * sizeof(*next));
    value_t *slot = nmf_arena_alloc(&b->tree->arena, sizeof(*slot));
    if (!next || !slot)
        return NULL;
    if (n)
        memcpy(next, fields, n * sizeof(*next));
    next[n] = (nmf_ast_field_t){key, slot};
    record->as.record.fields = next;
    record->as.record.count = n + 1;
    return slot;
}

static bool contains(const value_t *v, const value_t *slot)
{
    if (v == slot)
        return true;
    if (v->kind == NMF_VALUE_ARRAY)
        for (size_t i = 0; i < v->as.array.count; ++i)
            if (contains(v->as.array.items[i], slot))
                return true;
    if (v->kind == NMF_VALUE_RECORD)
        for (size_t i = 0; i < v->as.record.count; ++i)
            if (contains(v->as.record.fields[i].value, slot))
                return true;
    return false;
}

static nmo_status_t prepare(batch_t *b, root_t *r, const nmf_ast_argument_t *update)
{
    const expr_t *t = update->key, *rhs = update->value;
    if (t->kind != NMF_EXPR_PATH || t->as.path.base || t->as.path.name.quoted || !t->as.path.name.text.size)
        return invalid(b, "expected an object field path");
    nmf_text_t key = t->as.path.name.text;
    if (nmf_text_is(key, "id"))
        return invalid(b, "file identity is immutable");
    if (r->kind == NMF_ROOT_SCRIPT) {
        if (!nmf_text_is(key, "owner") || t->as.path.count || rhs->kind != NMF_EXPR_VALUE)
            return invalid(b, "expected a script owner assignment");
        for (size_t i = 0; i < b->count; ++i)
            if (b->changes[i].script == r)
                return invalid(b, "overlapping script owner assignments");
        change_t *change = &b->changes[b->count++];
        change->script = r;
        change->value = *rhs->as.value;
        NMO_RETURN_IF_ERROR(bind_references(b, &change->value));
        if (change->value.kind != NMF_VALUE_REF && change->value.kind != NMF_VALUE_NONE)
            return invalid(b, "expected object selector or none for script owner");
        return NMO_OK;
    }
    value_t *body = r->as.object.fields;
    bool native = r->kind == NMF_ROOT_OBJECT && !nmf_ast_record_field(body, "id");
    if (r->kind == NMF_ROOT_DOCUMENT && !nmf_text_is(key, "files") && !nmf_text_is(key, "plugins") &&
        !nmf_text_is(key, "managers"))
        return invalid(b, "only files, plugins and managers are writable document fields");
    size_t start = 0, n = t->as.path.count;
    value_t *v = NULL;
    if (nmf_text_is(key, "member") && n >= 2) {
        expr_t call = *t;
        call.as.path.count = 1;
        root_t *member = NULL;
        NMO_RETURN_IF_ERROR(resolve(b, &call, "member", &member));
        const value_t *members = nmf_ast_record_field(body, "members");
        if (members && members->kind == NMF_VALUE_ARRAY)
            for (size_t i = 0; i < members->as.array.count; ++i) {
                value_t *item = members->as.array.items[i];
                const value_t *ref = nmf_ast_record_field(item, "object");
                if (ref && ref->kind == NMF_VALUE_REF && nmf_text_equal(ref->as.text, member->name.text)) {
                    if (v)
                        return invalid(b, "duplicate scene member");
                    v = item;
                }
            }
        if (!v)
            return nmf_error(b->report, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: scene member not found");
        start = 1;
    } else {
        v = field(b, body, key, !n, native);
    }
    for (size_t i = start; v && i < n; ++i) {
        const nmf_ast_postfix_t *p = t->as.path.postfix + i;
        if (p->kind == NMF_POSTFIX_MEMBER) {
            v = field(b, v, p->as.member.text, i + 1 == n, native);
        } else if (p->kind == NMF_POSTFIX_INDEX && v->kind == NMF_VALUE_ARRAY) {
            const expr_t *index = p->as.index;
            if (index->kind != NMF_EXPR_VALUE || index->as.value->kind != NMF_VALUE_UNSIGNED ||
                index->as.value->as.unsigned_integer >= v->as.array.count)
                return invalid(b, "array index outside the original document");
            v = v->as.array.items[index->as.value->as.unsigned_integer];
        } else
            return invalid(b, "expected a record field or an array index");
    }
    if (!v)
        return invalid(b, "unknown field path");
    for (size_t i = 0; i < b->count; ++i) {
        const value_t *other = b->changes[i].slot;
        if (!other)
            continue;
        if (contains(v, other) || contains(other, v))
            return invalid(b, "overlapping field assignments");
    }
    change_t *change = &b->changes[b->count++];
    change->slot = v;
    if (rhs->kind == NMF_EXPR_VALUE) {
        change->value = *rhs->as.value;
        return bind_references(b, &change->value);
    }
    if (rhs->kind == NMF_EXPR_PATH && !rhs->as.path.base && !rhs->as.path.count) {
        change->value.kind = NMF_VALUE_TYPE;
        change->value.as.type.name = rhs->as.path.name;
        return NMO_OK;
    }
    return invalid(b, "expected a literal, enum or object selector");
}

/* Names, attachments and plugin dependencies live outside object chunks.
 * If some classes have no lossless projection, allow only those table edits.
 * Reuse path binding and collision detection without exposing raw records
 * or compressed payloads as writable fields. */
static bool table_edits(const nmf_ast_t *edits)
{
    for (size_t i = 0; i < edits->root_count; ++i)
        if (edits->roots[i]->kind == NMF_ROOT_CLASS) return false;
    for (size_t i = 0; i < edits->root_count; ++i) {
        const root_t *r = edits->roots[i];
        nmf_text_t selector = r->as.object_overlay.selector->as.path.name.text;
        if (r->as.object_overlay.remove ||
            (!nmf_text_is(selector, "object") && !nmf_text_is(selector, "document")))
            return false;
        const nmf_ast_arguments_t *updates = &r->as.object_overlay.updates;
        for (size_t j = 0; j < updates->count; ++j) {
            const expr_t *key = updates->items[j].key;
            if (key->kind != NMF_EXPR_PATH || key->as.path.base)
                return false;
            nmf_text_t name = key->as.path.name.text;
            if (nmf_text_is(selector, "document")) {
                if (!nmf_text_is(name, "files") && !nmf_text_is(name, "plugins"))
                    return false;
            } else if (key->as.path.count || !nmf_text_is(name, "name"))
                return false;
        }
    }
    return true;
}

static nmo_status_t table_object(batch_t *b, const expr_t *selector, root_t *r)
{
    nmo_object_t *o = NULL;
    NMO_RETURN_IF_ERROR(nmf_stored_object(b->repo, b->overlay, b->sha, selector, "object", &o, b->report));
    const value_t *records = nmf_ast_record_field(b->table, "records");
    for (size_t i = 0; i < records->as.array.count; ++i) {
        value_t *row = records->as.array.items[i];
        if (nmf_doc_number(nmf_ast_record_field(row, "id")) == o->file_id &&
            nmf_doc_number(nmf_ast_record_field(row, "class")) == o->class_id) {
            r->kind = NMF_ROOT_OBJECT;
            r->as.object.fields = row;
            return NMO_OK;
        }
    }
    return invalid(b, "object does not match the stored table");
}

static nmo_status_t encode_name(batch_t *b, value_t *record)
{
    value_t *v = field(b, record, (nmf_text_t){"name", 4}, false, false);
    if (!v)
        return invalid(b, "missing stored name");
    if (v->kind == NMF_VALUE_BYTES)
        return NMO_OK;
    if (v->kind != NMF_VALUE_STRING || memchr(v->as.text.data, 0, v->as.text.size))
        return invalid(b, "invalid stored name");
    v->as.text = nmf_literal_encode_bytes(&b->tree->arena, v->as.text.data, v->as.text.size);
    v->kind = NMF_VALUE_BYTES;
    return v->as.text.data ? NMO_OK : NMO_ERR_NOMEM;
}

static nmo_status_t validate_table(batch_t *b)
{
    const value_t *records = nmf_ast_record_field(b->table, "records");
    const value_t *files = nmf_ast_record_field(b->table, "files");
    if (!files || files->kind != NMF_VALUE_ARRAY)
        return invalid(b, "expected a list of attachments");
    for (size_t i = 0; i < records->as.array.count; ++i)
        NMO_RETURN_IF_ERROR(encode_name(b, records->as.array.items[i]));
    for (size_t i = 0; i < files->as.array.count; ++i) {
        value_t *file = files->as.array.items[i];
        NMO_RETURN_IF_ERROR(encode_name(b, file));
        nmf_text_t name = nmf_ast_record_field(file, "name")->as.text;
        if (!name.size)
            return invalid(b, "empty attachment name");
        for (size_t j = 0; j < i; ++j)
            if (nmf_text_equal(name, nmf_ast_record_field(files->as.array.items[j], "name")->as.text))
                return invalid(b, "duplicate attachment name");
    }
    return nmf_records_valid(b->table) ? NMO_OK : invalid(b, "invalid document table");
}

static nmo_status_t apply(batch_t *b, const nmf_ast_t *edits, nmf_buffer_t *source)
{
    for (size_t i = 0; i < edits->root_count; ++i) {
        const root_t *r = b->overlay = edits->roots[i];
        if (r->kind == NMF_ROOT_CLASS) continue;
        if (r->attribute_count > 1)
            return invalid(b, "only base_sha256 may qualify an object edit");
        if (r->attribute_count)
            NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(r, b->sha, b->report));
        root_t row = {0}, *object = NULL;
        const expr_t *subject = r->as.object_overlay.selector;
        if (nmf_text_is(subject->as.path.name.text, "document")) {
            NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(r, b->sha, b->report));
            if (subject->as.path.count != 1 || subject->as.path.postfix->kind != NMF_POSTFIX_CALL ||
                subject->as.path.postfix->as.call.count)
                return invalid(b, "expected document()");
            for (size_t k = 0; k < b->tree->root_count; ++k)
                if (b->tree->roots[k]->kind == NMF_ROOT_DOCUMENT)
                    object = b->tree->roots[k];
            if (!object)
                return invalid(b, "missing document");
        } else if (b->table) {
            object = &row;
            NMO_RETURN_IF_ERROR(table_object(b, subject, object));
        } else {
            NMO_RETURN_IF_ERROR(resolve(b, subject, "object", &object));
        }
        const nmf_ast_arguments_t *updates = &r->as.object_overlay.updates;
        for (size_t j = 0; j < updates->count; ++j)
            NMO_RETURN_IF_ERROR(prepare(b, object, updates->items + j));
    }
    for (size_t i = 0; i < b->count; ++i) {
        const change_t *change = b->changes + i;
        if (change->script) {
            change->script->as.script.owner_symbol.text =
                change->value.kind == NMF_VALUE_NONE ? (nmf_text_t){0} : change->value.as.text;
        } else {
            *change->slot = change->value;
        }
    }
    if (b->table)
        return validate_table(b);
    for (size_t i = 0; i < b->tree->root_count; ++i)
        nmf_ast_write_root(source, b->tree->roots[i]);
    return source->failed ? NMO_ERR_NOMEM : NMO_OK;
}

static nmo_status_t verify_identity(nmo_document_t *doc, nmo_document_t *built, nmf_report_t *report)
{
    const nmo_object_repository_t *before = nmo_document_get_repository(doc);
    const nmo_object_repository_t *after = nmo_document_get_repository(built);
    size_t n = nmo_object_repository_get_count(before);
    if (n != nmo_object_repository_get_count(after))
        return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_OBJECT: object count changed");
    for (size_t i = 0; i < n; ++i) {
        const nmo_object_t *a = nmo_object_repository_get_by_index(before, i);
        const nmo_object_t *b = nmo_object_repository_get_by_index(after, i);
        if (a->file_id != b->file_id || a->class_id != b->class_id)
            return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_OBJECT: file identity or class changed");
    }
    NMO_RETURN_IF_ERROR(nmf_document_check_data_cycle_delta(doc, built, NULL, NULL, 0, report));
    nmf_libnmo_snapshot_t *x = NULL, *y = NULL;
    nmo_status_t status = nmf_snapshot_native(doc, NULL, NULL, 0, &x);
    if (status == NMO_OK)
        status = nmf_snapshot_native(built, NULL, NULL, 0, &y);
    if (status == NMO_OK && report) {
        const nmf_snapshot_t *a = nmf_snapshot_view(x), *b = nmf_snapshot_view(y);
        report->objects = n;
        for (size_t i = 1; i < nmf_snapshot_record_count(a); ++i) {
            const nmo_object_t *old = nmo_object_repository_get_by_index(before, i - 1);
            const nmo_object_t *next = nmo_object_repository_get_by_index(after, i - 1);
            /* Native state snapshots do not include opaque plugin payloads. */
            report->changed_objects += !nmf_snapshot_records_equal(a, b, i, 1) ||
                (nmf_plugin_class(old->class_id) && !nmf_chunks_equal(old->chunk, next->chunk, 0));
        }
        report->schedule.status = NMF_SCHEDULE_UNKNOWN;
        report->schedule.reason = NMF_SCHEDULE_STATE_OR_DATA;
    }
    nmf_libnmo_snapshot_destroy(x);
    nmf_libnmo_snapshot_destroy(y);
    return status;
}

nmo_status_t nmf_edit_projection(nmo_document_t *doc, const char *path, const char *sha,
                                 const nmf_ast_t *edits, const nmf_libraries_t *libraries, nmf_buffer_t *out,
                                 nmf_report_t *report)
{
    nmo_context_t *ctx = nmo_document_get_context(doc);
    nmf_decompile_options_t options = {.objects = true, .compact = true, .libraries = libraries};
    nmf_report_t trial = {0};
    char *text = NULL;
    size_t size = 0, count = 0;
    for (size_t i = 0; i < edits->root_count; ++i)
        if (edits->roots[i]->kind == NMF_ROOT_OBJECT_OVERLAY)
            count += edits->roots[i]->as.object_overlay.updates.count;
    batch_t b = {.repo = nmo_document_get_repository(doc), .sha = sha, .report = report};
    b.changes = calloc(count ? count : 1, sizeof(*b.changes));
    if (!b.changes)
        return NMO_ERR_NOMEM;
    nmf_buffer_t source = {0};
    nmo_status_t st = nmf_libnmo_decompile_path(ctx, path, NULL, &options, &text, &size, &trial);
    if ((st == NMO_ERR_NOT_SUPPORTED || st == NMO_ERR_INVALID_FORMAT) && table_edits(edits)) {
        nmf_free(text);
        options.objects = false;
        options.records = true;
        st = nmf_libnmo_decompile_path(ctx, path, NULL, &options, &text, &size, &trial);
    }
    if (st != NMO_OK)
        nmf_error(report, st, "E_FLOW_CAPABILITY: object edits require a lossless projection: %s",
                  trial.detail ? trial.detail : "unsupported document");
    if (st == NMO_OK)
        st = nmf_source_parse((nmf_source_t){"objects.nmf", text, size}, &b.tree, report);
    if (st == NMO_OK && options.records)
        b.table = b.tree->roots[0]->as.object.fields;
    for (size_t i = 0; st == NMO_OK && i < edits->root_count; ++i) {
        root_t *schema = edits->roots[i];
        if (schema->kind != NMF_ROOT_CLASS) continue;
        bool matched = false;
        if (!nmf_plugin_lift_class(b.tree,schema,&matched) || !matched)
            st = invalid(&b,"unmatched or incompatible plugin contract");
    }
    if (st == NMO_OK)
        st = apply(&b, edits, &source);
    if (st == NMO_OK)
        st = b.table ? nmf_records_build(ctx, b.table, out, NULL)
                     : nmf_compile_projection(doc, libraries, &source, out, report);
    nmo_document_t *built = NULL;
    if (st == NMO_OK)
        st = nmo_document_load_memory(ctx, out->data, out->size, NULL, &built);
    if (st == NMO_OK)
        st = verify_identity(doc, built, report);
    nmo_document_release(built);
    nmf_ast_destroy(b.tree);
    nmf_report_release(&trial);
    nmf_free(text);
    free(source.data);
    free(b.changes);
    return st;
}
