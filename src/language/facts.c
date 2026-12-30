#include "facts.h"
#include "selector.h"

#include <stdlib.h>

const nmf_static_fact_t *nmf_program_facts(const nmf_program_t *program)
{
    const nmf_ast_t *tree = nmf_program_ast(program);
    return tree ? tree->facts : NULL;
}

nmf_static_fact_t *nmf_fact(nmf_static_t *st, size_t owner, nmf_fact_kind_t kind,
                            const char *name, const nmf_source_t *source, nmf_span_t span)
{
    nmf_fact_list_t *list = st->facts;
    if (!list || st->failed)
        return NULL;
    nmf_static_fact_t *f = nmf_static_alloc(st, sizeof(*f));
    if (!f)
        return NULL;
    const nmf_source_t *origin = source ? source : &list->tree->source;
    *f = (nmf_static_fact_t){.id = list->last ? list->last->id + 1 : 1,
                             .owner = owner, .kind = kind, .name = name, .path = origin->path,
                             .begin = span.begin, .end = span.end};
    if (list->last)
        list->last->next = f;
    else
        list->tree->facts = f;
    list->last = f;
    return f;
}

const char *nmf_fact_expression(nmf_static_t *st, const nmf_ast_expr_t *expr)
{
    if (!expr)
        return NULL;
    nmf_buffer_t buf = {0};
    nmf_ast_write_expr(&buf, expr);
    nmf_text_t text = buf.failed ? (nmf_text_t){0} : nmf_arena_text(st->arena, buf.data, buf.size);
    free(buf.data);
    if (!text.data)
        nmf_static_out_of_memory(st);
    return text.data;
}

void nmf_fact_opaque(nmf_static_t *st, size_t owner, const nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_record_t *r = &records[i];
        if (r->item || r->type.count)
            continue;
        nmf_static_fact_t *f = nmf_fact(st, owner, NMF_FACT_OPAQUE, r->symbol.text.data,
                                        NULL, r->symbol.span);
        if (!f)
            return;
        f->file_id = r->file_id;
        f->needs = NMF_NEEDS_PREIMAGE;
    }
}

void nmf_fact_arguments(nmf_static_t *st, size_t owner, const nmf_static_scope_t *instance)
{
    for (size_t i = 0; i < instance->count; ++i) {
        const nmf_static_binding_t *b = &instance->bindings[i];
        if (b->is_bank)
            continue;
        nmf_static_fact_t *f = nmf_fact(st, owner, NMF_FACT_ARGUMENT, b->name.data, b->source, b->span);
        if (!f)
            return;
        f->slot = i;
        f->argument_value = nmf_fact_expression(st, b->value);
    }
}

void nmf_fact_object(nmf_static_t *st, const nmf_ast_root_t *r, unsigned format)
{
    bool object = r->kind == NMF_ROOT_OBJECT;
    nmf_static_fact_t *root = nmf_fact(st, 0, object ? NMF_FACT_OBJECT : NMF_FACT_DOCUMENT,
                                       r->name.text.data, r->origin, r->span);
    if (!root)
        return;
    root->needs = NMF_NEEDS_LAYOUT | NMF_NEEDS_RELOCATION;
    root->class_id = object ? r->as.object.class_id : 0;
    root->format = format;
    const nmf_ast_value_t *fields = r->as.object.fields;
    if (!fields || fields->kind != NMF_VALUE_RECORD)
        return;
    for (size_t i = 0; i < fields->as.record.count; ++i) {
        const nmf_ast_field_t *field = &fields->as.record.fields[i];
        const nmf_ast_value_t *value = field->value;
        if (object && nmf_text_is(field->key, "id") && value->kind == NMF_VALUE_UNSIGNED)
            root->file_id = (uint32_t)value->as.unsigned_integer;
        nmf_static_fact_t *f = nmf_fact(st, root->id, NMF_FACT_FIELD, field->key.data,
                                        r->origin, value->span);
        if (!f)
            return;
        f->slot = i;
        if (value->kind == NMF_VALUE_REF)
            f->needs = NMF_NEEDS_RELOCATION;
    }
}

void nmf_fact_root(nmf_static_t *st, const nmf_ast_root_t *r)
{
    if (!st->facts)
        return;
    nmf_fact_kind_t kind;
    unsigned needs = 0;
    const nmf_ast_expr_t *selector = NULL;
    switch (r->kind) {
    case NMF_ROOT_OVERLAY:
        kind = NMF_FACT_REGION;
        needs = NMF_NEEDS_PREIMAGE | NMF_NEEDS_SELECTOR;
        selector = r->as.overlay.selector;
        break;
    case NMF_ROOT_OBJECT_OVERLAY:
        kind = NMF_FACT_EDIT;
        selector = r->as.object_overlay.selector;
        needs = NMF_NEEDS_PREIMAGE | NMF_NEEDS_SELECTOR;
        if (nmf_text_is(selector->as.path.name.text, "manager"))
            needs |= NMF_NEEDS_MANAGER | NMF_NEEDS_LAYOUT;
        break;
    case NMF_ROOT_EXACT_DOCUMENT:
    case NMF_ROOT_EXACT_OBJECT:
    case NMF_ROOT_EXACT_SCRIPT:
        kind = NMF_FACT_SAVED;
        needs = NMF_NEEDS_PREIMAGE;
        break;
    case NMF_ROOT_SCRIPT:
    case NMF_ROOT_INSTANCE:
        kind = NMF_FACT_SCRIPT;
        if (r->kind == NMF_ROOT_SCRIPT && r->as.script.native_binding)
            needs = NMF_NEEDS_LAYOUT | NMF_NEEDS_RELOCATION;
        break;
    default:
        return;
    }
    nmf_static_fact_t *root = nmf_fact(st, 0, kind, r->name.text.data, r->origin, r->span);
    if (!root)
        return;
    st->facts->owner = root->id;
    root->needs = needs;
    root->bound = r->kind == NMF_ROOT_SCRIPT && r->as.script.native_binding;
    root->selector = nmf_fact_expression(st, selector);
    const nmf_ast_attribute_t *digest = nmf_ast_attribute(r, "base_sha256");
    if (digest)
        root->base_sha256 = digest->value->as.text.data;
    const nmf_ast_attribute_t *anchor = nmf_ast_attribute(r, "file_id");
    if (anchor)
        root->file_id = (uint32_t)anchor->value->as.unsigned_integer;
    if (kind != NMF_FACT_EDIT)
        return;
    root->file_id = nmf_selector_stored_id(nmf_selector_argument(selector, "object"));
    const nmf_ast_arguments_t updates = r->as.object_overlay.updates;
    for (size_t i = 0; i < updates.count || (i == 0 && r->as.object_overlay.remove); i++) {
        const nmf_ast_expr_t *key = r->as.object_overlay.remove ? NULL : updates.items[i].key;
        nmf_static_fact_t *f = nmf_fact(st, root->id, key ? NMF_FACT_SET : NMF_FACT_DELETE,
                                        key ? key->as.path.name.text.data : NULL, r->origin,
                                        key ? key->span : r->span);
        if (!f)
            return;
        f->selector = nmf_fact_expression(st, key);
        f->needs = NMF_NEEDS_PREIMAGE | (key ? NMF_NEEDS_LAYOUT : NMF_NEEDS_RELOCATION);
        f->file_id = root->file_id;
    }
}
