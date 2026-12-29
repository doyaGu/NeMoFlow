/* Indexed edits append the synthesized protocol after the retained objects.
 * Drop that suffix in a private AST only. The original view remains available
 * unless lowering the handler recreates every byte, including IDs and order. */
static bool private_name(const value_t *v)
{
    const value_t *name = field(v, "name");
    return name && name->kind == NMF_VALUE_STRING && name->as.text.size >= 6 &&
           !memcmp(name->as.text.data, "$flow.", 6);
}

static value_t *binding_field(value_t *v, const char *key)
{
    if (v && v->kind == NMF_VALUE_RECORD)
        for (size_t i = 0; i < v->as.record.count; ++i)
            if (nmf_text_is(v->as.record.fields[i].key, key))
                return v->as.record.fields[i].value;
    return NULL;
}

static void omit_field(value_t *v, const char *key)
{
    if (!v || v->kind != NMF_VALUE_RECORD)
        return;
    for (size_t i = 0; i < v->as.record.count; i++) {
        nmf_ast_field_t *p = &v->as.record.fields[i];
        if (nmf_text_is(p->key, key)) {
            v->as.record.count--;
            memmove(p, p + 1, (v->as.record.count - i) * sizeof(*p));
            return;
        }
    }
}

static bool lift_bound(nmo_document_t *doc, const nmf_libraries_t *libraries, nmf_ast_t *view,
                       bool identified, nmf_buffer_t *out)
{
    const nmf_ast_root_t *script = NULL;
    nmf_ast_root_t *document = NULL;
    for (size_t i = 0; i < view->root_count; i++) {
        nmf_ast_root_t *r = view->roots[i];
        if (r->kind == NMF_ROOT_SCRIPT && !script)
            script = r;
        else if (r->kind == NMF_ROOT_DOCUMENT)
            document = r;
        else if (r->kind != NMF_ROOT_OBJECT)
            return false;
    }
    if (!script || !document || (!script->as.script.owner_symbol.text.size && !script->as.script.host_identity))
        return false;
    value_t *fields = document->as.object.fields;
    value_t *bindings = binding_field(fields, "script_bindings");
    if (!bindings || bindings->kind != NMF_VALUE_ARRAY || !bindings->as.array.count)
        return false;
    value_t *parent = at(bindings, 0);
    const value_t *root = field(parent, "instance");
    if (!root || root->kind != NMF_VALUE_REF || !nmf_text_equal(root->as.text, script->name.text))
        return false;
    omit_field(parent, "routes");
    omit_field(binding_field(parent, "settings"), "locals");
    size_t n = 0;
    each(i, bindings)
        if (!private_name(at(bindings, i)))
            at(bindings, n++) = at(bindings, i);
    if (!identified && n == bindings->as.array.count)
        return false;
    bindings->as.array.count = n;
    omit_field(fields, "object_order");
    if (identified)
        omit_field(fields, "script_bindings");
    if (nmf_graph_source(doc, libraries, &view->arena, script, identified, out) != NMO_OK)
        return false;
    bool generated = false;
    for (size_t i = 0; i < view->root_count; i++) {
        const nmf_ast_root_t *r = view->roots[i];
        if (r->kind != NMF_ROOT_OBJECT)
            continue;
        generated |= private_name(r->as.object.fields);
        nmf_text_t type = r->as.object.type.name.text;
        if (!generated || !(nmf_text_is(type, "ParameterLocal") || nmf_text_is(type, "ParameterIn") ||
                            nmf_text_is(type, "ParameterOut")))
            nmf_ast_write_root(out, r);
    }
    nmf_ast_write_root(out, document);
    return !out->failed;
}
