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
                    (!nmf_text_is(p->as.port.type.name.text, "int") &&
                     !nmf_text_is(p->as.port.type.name.text, "bool")))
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

/* A local shape match is not enough. Verify the Cartesian product of
 * script entries as complete printable programs, including save order. */
typedef struct template_candidate {
    nmf_ast_root_t *instance, *library;
    struct template_candidate *next;
} template_candidate_t;

typedef struct {
    template_candidate_t *first;
    size_t count;
} template_choices_t;

static size_t assemble_entries(template_choices_t *choices, size_t count, size_t index,
                               nmf_ast_root_t **roots)
{
    size_t imports = 0;
    for (size_t i = 0; i < count; i++) {
        template_candidate_t *candidate = choices[i].first;
        size_t pick = index % choices[i].count;
        index /= choices[i].count;
        while (pick--)
            candidate = candidate->next;
        size_t j = 0;
        while (j < imports && roots[j] != candidate->library)
            ++j;
        if (j == imports)
            roots[imports++] = candidate->library;
        roots[count + i] = candidate->instance;
    }
    memmove(roots + imports, roots + count, count * sizeof(*roots));
    return imports + count;
}

nmo_status_t nmf_lift_template(nmo_document_t *doc, const char *sha, const nmf_libraries_t *libraries,
                               const char *const *imports, size_t count, nmf_ast_t *tree,
                               nmf_report_t *report)
{
    enum { MAX_PROGRAMS = 256 };
    size_t n = tree->root_count;
    if (!libraries || !libraries->read || !count || !n)
        return NMO_OK;
    for (size_t k = 0; k < n; ++k) {
        const nmf_ast_root_t *script = tree->roots[k];
        if (script->kind != NMF_ROOT_EXACT_SCRIPT ||
            (script->as.script.owner && script->as.script.owner->as.unsigned_integer))
            return NMO_OK;
    }
    nmf_arena_t *a = &tree->arena;
    template_choices_t *choices = nmf_arena_alloc(a, n * sizeof(*choices));
    const char *why = NULL;
    bool found = false;
    for (size_t i = 0; !why && i < count && !a->failed; i++) {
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
        nmf_ast_root_t *import = nmf_arena_alloc(a, sizeof(*import));
        if (import) {
            import->kind = NMF_ROOT_IMPORT;
            import->name = event_name(a, imports[i]);
            import->as.import.path = import->name.text;
            import->as.import.library = true;
        }
        for (size_t j = 0; !why && j < unit->root_count && !a->failed; j++) {
            const nmf_ast_root_t *r = unit->roots[j];
            if (r->kind != NMF_ROOT_BLOCK || !r->parameters.count)
                continue;
            for (size_t k = 0; k < n && !a->failed; k++) {
                if (!template_shape(tree->roots[k], r))
                    continue;
                found = true;
                template_choices_t *set = choices + k;
                if (set->count == MAX_PROGRAMS) {
                    why = "generic binding search limit exceeded";
                    break;
                }
                template_candidate_t *item = nmf_arena_alloc(a, sizeof(*item));
                nmf_ast_root_t *instance = nmf_arena_alloc(a, sizeof(*instance));
                if (!item || !instance)
                    break;
                why = invert_slots(tree, tree->roots[k], r, import->name, instance);
                if (why)
                    break;
                *item = (template_candidate_t){instance, import, set->first};
                set->first = item;
                set->count++;
            }
        }
        nmf_ast_destroy(unit);
    }
    if (a->failed)
        return NMO_ERR_NOMEM;
    if (!found && !why)
        return NMO_OK;
    size_t total = 1, winner = SIZE_MAX;
    for (size_t k = 0; !why && k < n; ++k) {
        if (!choices[k].count)
            why = "no compatible generic entry for every script";
        else if (total > MAX_PROGRAMS / choices[k].count)
            why = "generic binding search limit exceeded";
        else
            total *= choices[k].count;
    }
    nmf_ast_root_t **roots = nmf_arena_alloc(a, 2 * n * sizeof(*roots));
    if (!roots)
        return NMO_ERR_NOMEM;
    for (size_t index = 0; !why && index < total; ++index) {
        nmf_ast_t program = {.roots = roots, .root_count = assemble_entries(choices, n, index, roots)};
        nmf_buffer_t text = {0}, rebuilt = {0};
        char digest[65];
        nmf_report_t trial = {0};
        nmo_status_t status = nmf_source_print(&program, &text.data, &text.size);
        if (status == NMO_OK)
            status = nmf_compile_projection(doc, libraries, &text, &rebuilt, &trial);
        if (status == NMO_OK)
            nmf_sha256(rebuilt.data, rebuilt.size, digest);
        free(rebuilt.data);
        free(text.data);
        nmf_report_release(&trial);
        if (status == NMO_ERR_NOMEM)
            return status;
        if (status != NMO_OK)
            why = "generic candidate rebuild is unverified";
        else if (strcmp(digest, sha))
            continue;
        else if (winner != SIZE_MAX)
            why = "multiple generic bindings reproduce the same graph";
        else
            winner = index;
    }
    if (!why && winner == SIZE_MAX)
        why = "no generic candidate reproduced the complete document";
    if (!why) {
        tree->root_count = assemble_entries(choices, n, winner, roots);
        tree->roots = roots;
        return NMO_OK;
    }
    nmf_source_t location = {"lift.nmf", "", 0};
    nmf_ast_warning_t w = {.source = &location, .text = why};
    nmf_ast_t warnings = {.warnings = &w};
    return nmf_report_source_warnings(report, &warnings);
}
