/* Called on a fresh lift, before readable aliases are applied. Declaration
 * tokens still carry the exact object keys assigned by the projection. */
static bool project_positions(writer *w, nmf_ast_items_t body, nmf_text_t path, bool emit, size_t *count)
{
    for (size_t j = 0; j < body.count; ++j) {
        const nmf_ast_item_t *x = body.data[j];
        if (x->kind == NMF_ITEM_GRAPH) {
            nmf_text_t child = nmf_ref_join(w->aliases.arena, path, x->as.graph.name.text);
            if (!child.data || !project_positions(w, x->as.graph.items, child, emit, count))
                return false;
            continue;
        }
        if (x->kind == NMF_ITEM_NODE) {
            nmf_ast_items_t lines = x->as.node.body;
            for (size_t k = 0; !emit && k < lines.count; ++k) {
                const nmf_ast_item_t *line = lines.data[k];
                if (line->kind != NMF_ITEM_PORT)
                    continue;
                nmf_text_t key = line->as.port.alias.text;
                rename_entry *e = key.size ? (rename_entry *)nmf_set_find(&w->aliases, nmf_hash_text(key), &key) : NULL;
                if (e)
                    e->position = true;
            }
            continue;
        }
        const char *role = nmf_position_role(x);
        if (!role)
            continue;
        nmf_text_t key = nmf_ast_item_name(x)->text;
        rename_entry *e = (rename_entry *)nmf_set_find(&w->aliases, nmf_hash_text(key), &key);
        if (!e)
            return false;
        e->position = true;
        if (emit) {
            nmf_text_t at = nmf_ref_join(w->aliases.arena, path, script_alias(w, key));
            if (!at.data)
                return false;
            nmf_printf(w->out, "%s\n        {%s: &", (*count)++ ? "," : "\n    storage: [", role);
            nmf_literal_write_ref(w->out, at, NULL, false);
            nmf_printf(w->out, ", parameter: &");
            nmf_literal_write_name(w->out, e->alias);
            nmf_printf(w->out, "}");
        }
    }
    return true;
}

static bool project_slots(writer *w, nmf_ast_t *tree, bool emit)
{
    size_t count = 0;
    for (size_t i = 0; w->lifted && i < tree->root_count; ++i) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (r->kind == NMF_ROOT_SCRIPT &&
            !project_positions(w, r->as.script.items, r->name.text, emit, &count))
            return false;
        if (emit || r->kind != NMF_ROOT_DOCUMENT)
            continue;
        const nmf_ast_value_t *list = nmf_ast_record_field(r->as.object.fields, "script_bindings");
        for (size_t j = 0; list && j < list->as.array.count; ++j) {
            const nmf_ast_value_t *b = list->as.array.items[j];
            if (nmf_ast_record_field(b, "index"))
                continue;
            const nmf_ast_value_t *settings = nmf_ast_record_field(b, "settings");
            static const char *const keys[] = {"pins", "pouts", "locals"};
            for (size_t k = 0; k < 3; ++k) {
                const nmf_ast_value_t *slots = nmf_ast_record_field(settings, keys[k]);
                for (size_t n = 0; slots && n < slots->as.array.count; ++n) {
                    const nmf_ast_value_t *v = slots->as.array.items[n];
                    if (v->kind != NMF_VALUE_REF)
                        continue;
                    const rename_entry *e = nmf_set_find(&w->aliases, nmf_hash_text(v->as.text), &v->as.text);
                    if (e && e->implied && !nmf_set_add(&w->packed, nmf_hash_pointer(v), v))
                        return false;
                }
            }
        }
    }
    if (count)
        nmf_printf(w->out, "\n    ];");
    return !w->out->failed;
}
