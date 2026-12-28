/* Invert direct slot equations at a script entry only. A node body can
 * override those defaults and therefore never establishes this inverse. */
static bool template_shape(const nmf_ast_root_t *script, const nmf_ast_root_t *block)
{
    for (size_t i = 0; i < block->as.block.items.count; ++i) {
        const nmf_ast_item_t *slot = block->as.block.items.data[i];
        if (slot->kind != NMF_ITEM_PORT)
            continue;
        bool found = false;
        for (size_t j = 0; j < script->as.script.record_count; ++j) {
            const nmf_ast_item_t *p = script->as.script.records[j].item;
            if (p && p->kind == NMF_ITEM_PORT && p->as.port.lane == slot->as.port.lane &&
                p->as.port.pulse == slot->as.port.pulse &&
                nmf_text_equal(slot->as.port.name.text, p->as.port.name.text)) {
                found = true;
                break;
            }
        }
        if (!found)
            return false;
    }
    return true;
}

static const char *invert_slots(nmf_ast_t *tree, const nmf_ast_root_t *script, const nmf_ast_root_t *block,
                                nmf_ast_name_t library, nmf_ast_root_t *instance)
{
    nmf_arena_t *a = &tree->arena;
    size_t types = block->parameters.count, params = block->as.block.parameter_count;
    nmf_type_args_t *args = nmf_arena_alloc(a, sizeof(*args));
    nmf_ast_type_ref_t *values = nmf_arena_alloc(a, types * sizeof(*values));
    nmf_ast_argument_t *actual = nmf_arena_alloc(a, params * sizeof(*actual));
    nmf_ast_name_t *segments = nmf_arena_alloc(a, 2 * sizeof(*segments));
    if (!values || !args || !segments || (params && !actual))
        return "allocation";
    for (size_t i = 0; i < block->as.block.items.count; i++) {
        const nmf_ast_item_t *slot = block->as.block.items.data[i];
        if (slot->kind != NMF_ITEM_PORT || slot->as.port.pulse)
            continue;
        for (size_t j = 0; j < script->as.script.record_count; j++) {
            const nmf_ast_item_t *p = script->as.script.records[j].item;
            if (!p || p->kind != NMF_ITEM_PORT || p->as.port.pulse || slot->as.port.lane != p->as.port.lane ||
                !nmf_text_equal(slot->as.port.name.text, p->as.port.name.text))
                continue;
            if (p->as.port.type.qualifier.text.size)
                return "qualified slot identity is unknown";
            nmf_ast_type_ref_t ref = slot->as.port.type;
            for (size_t k = 0; !ref.name.quoted && !ref.qualifier.text.size && k < types; k++)
                if (nmf_text_equal(ref.name.text, block->parameters.items[k].text)) {
                    if (values[k].name.text.size &&
                        !nmf_text_equal(values[k].name.text, p->as.port.type.name.text))
                        return "conflicting slot types";
                    values[k] = p->as.port.type;
                }
            const nmf_ast_expr_t *x = slot->as.port.value;
            if (!x || x->kind != NMF_EXPR_PATH || x->as.path.count || x->as.path.base || !p->as.port.value ||
                p->as.port.value->kind != NMF_EXPR_VALUE)
                continue;
            for (size_t k = 0; k < params; k++) {
                const nmf_ast_parameter_t *formal = &block->as.block.parameters[k];
                if (!nmf_text_equal(formal->name.text, x->as.path.name.text))
                    continue;
                if (!nmf_text_equal(formal->type.text, ref.name.text) ||
                    (!nmf_text_is(formal->type.text, "int") && !nmf_text_is(formal->type.text, "bool")))
                    return "static conversion is not known to be injective";
                if (actual[k].value && !nmf_ast_expr_equal(actual[k].value, p->as.port.value))
                    return "conflicting static parameter evidence";
                actual[k].key = event_path(a, formal->name.text.data);
                actual[k].value = p->as.port.value;
            }
        }
    }
    for (size_t k = 0; k < types; k++)
        if (!values[k].name.text.size)
            return "type parameter has no observable slot";
    for (size_t k = 0; k < params; k++)
        if (!actual[k].value)
            return "static parameter is unused or has no unique inverse";
    segments[0] = library;
    segments[1] = event_name(a, block->name.text.data);
    segments[1].quoted = block->name.quoted;
    *args = (nmf_type_args_t){.items = values, .count = types};
    *instance = (nmf_ast_root_t){.kind = NMF_ROOT_INSTANCE, .name = script->name, .type_args = args};
    instance->as.script.owner = nmf_arena_alloc(a, sizeof(nmf_ast_value_t));
    instance->as.script.type = (nmf_ast_type_name_t){segments, 2};
    instance->as.script.arguments = (nmf_ast_arguments_t){actual, params};
    return NULL;
}

nmo_status_t nmf_lift_template(nmo_document_t *doc, const nmf_libraries_t *libraries,
                               const char *const *imports, size_t count, nmf_ast_t *tree,
                               nmf_report_t *report)
{
    if (!libraries || !libraries->read || !count || tree->root_count != 1 ||
        tree->roots[0]->kind != NMF_ROOT_EXACT_SCRIPT)
        return NMO_OK;
    nmf_ast_root_t *script = tree->roots[0];
    if (script->as.script.owner && script->as.script.owner->as.unsigned_integer)
        return NMO_OK;
    nmf_arena_t *a = &tree->arena;
    nmf_libnmo_snapshot_t *original = NULL;
    size_t matches = 0;
    const char *why = NULL;
    nmf_ast_root_t *winner = NULL, *library = NULL;
    for (size_t i = 0; i < count && !a->failed; i++) {
        bool duplicate = false;
        for (size_t j = 0; j < i; j++)
            duplicate |= !strcmp(imports[i], imports[j]);
        if (duplicate)
            continue;
        const char *text = NULL;
        size_t size = 0;
        nmf_ast_t *unit = NULL;
        if (libraries->read(libraries->user, imports[i], &text, &size) != NMF_OK ||
            nmf_ast_parse(text, size, &unit, NULL) != NMF_OK) {
            why = "library source is unavailable";
            break;
        }
        for (size_t j = 0; j < unit->root_count && !a->failed; j++) {
            const nmf_ast_root_t *r = unit->roots[j];
            if (r->kind != NMF_ROOT_BLOCK || !r->parameters.count || !template_shape(script, r))
                continue;
            nmf_ast_root_t *candidate = nmf_arena_alloc(a, sizeof(*candidate));
            nmf_ast_root_t *import = nmf_arena_alloc(a, sizeof(*import));
            if (!candidate || !import)
                break;
            import->kind = NMF_ROOT_IMPORT;
            import->name = event_name(a, imports[i]);
            import->as.import.path = import->name.text;
            import->as.import.library = true;
            const char *reason = invert_slots(tree, script, r, import->name, candidate);
            if (reason || a->failed) {
                why = reason;
                continue;
            }
            nmf_libnmo_snapshot_t *fresh = NULL;
            if ((!original && nmf_snapshot_native(doc, NULL, NULL, 0, &original) != NMO_OK) ||
                !build_candidate(doc, candidate, import, libraries, NULL, NULL, &fresh)) {
                why = "candidate rebuild is unverified";
                nmf_libnmo_snapshot_destroy(fresh);
                continue;
            }
            if (records_match(original, fresh,
                              nmo_object_repository_get_count(nmo_document_get_repository(doc)))) {
                matches++;
                winner = candidate;
                library = import;
            }
        }
        nmf_ast_destroy(unit);
    }
    nmf_libnmo_snapshot_destroy(original);
    if (a->failed)
        return NMO_ERR_NOMEM;
    if (!why && matches == 1) {
        nmf_ast_root_t **roots = nmf_arena_alloc(a, 2 * sizeof(*roots));
        if (!roots)
            return NMO_ERR_NOMEM;
        roots[0] = library;
        roots[1] = winner;
        tree->roots = roots;
        tree->root_count = 2;
    } else if (why || matches > 1) {
        nmf_source_t location = {"lift.nmf", "", 0};
        nmf_ast_warning_t w = {.source = &location,
                               .text = why ? why : "multiple generic bindings reproduce the same graph"};
        nmf_ast_t warnings = {.warnings = &w};
        return nmf_report_source_warnings(report, &warnings);
    }
    return NMO_OK;
}
