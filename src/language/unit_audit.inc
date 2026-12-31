/* Audit over-broad `inout` formals on blocks, actions and nested graphs.
 * Included by unit_link.c after unit_effects.inc. */

static bool has_inout_dependencies(nmf_dependencies_t deps)
{
    for (size_t i = 0; i < deps.count; i++)
        if (deps.items[i].kind == NMF_DEP_INOUT)
            return true;
    return false;
}

static bool has_inout_parameters(const nmf_ast_parameter_t *params, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (params[i].dependency && params[i].dependency->kind == NMF_DEP_INOUT)
            return true;
    return false;
}

static void record_inout_verdicts(summary_t *s, const nmf_effects_t *local,
                                  const nmf_dependency_t *const *formals, size_t count,
                                  const char *owner_label, const nmf_source_t *origin,
                                  nmf_unit_audit_t *audit)
{
    bool unknown_sync_call = false;
    for (size_t j = 0; j < local->count; j++) {
        const nmf_unit_effect_t *row = &local->data[j];
        if (!strcmp(row->access, "unknown") &&
            (!strcmp(row->role, "sync") || !strcmp(row->member, "call"))) {
            unknown_sync_call = true;
            break;
        }
    }
    if (unknown_sync_call)
        return;
    for (size_t i = 0; i < count; i++) {
        const nmf_dependency_t *d = formals[i];
        if (!d || d->kind != NMF_DEP_INOUT)
            continue;
        const char *key = effect_name(s, d->name.text);
        bool seen_read = false, seen_write = false;
        for (size_t j = 0; j < local->count; j++) {
            const nmf_unit_effect_t *row = &local->data[j];
            if (strcmp(row->role, "inout") || strcmp(row->target, key))
                continue;
            if (!strcmp(row->access, "read") || !strcmp(row->access, "borrow"))
                seen_read = true;
            else if (!strcmp(row->access, "publish") || !strcmp(row->access, "assign") ||
                     !strcmp(row->access, "stage"))
                seen_write = true;
        }
        const char *verdict = NULL, *detail = NULL;
        if (seen_write && !seen_read) {
            verdict = "NARROW_WRITE";
            detail = "write-only inout formal; narrow to write";
        } else if (seen_read && !seen_write) {
            verdict = "NARROW_READ";
            detail = "read-only inout formal; narrow to read";
        } else if (!seen_read && !seen_write) {
            verdict = "UNUSED";
            detail = "unused inout formal";
        }
        if (verdict) {
            const char *subject = nmf_audit_printf(audit, "%s.%s", owner_label, d->name.text.data);
            nmf_audit_record(audit, NMF_AUDIT_INOUT, 1, false, s->link->files, origin, d->name.span,
                             verdict, subject, detail);
        }
    }
}

static void audit_root_definition(linker_t *l, size_t u, const root_t *r, const char *prefix,
                                  nmf_unit_audit_t *audit);

static void audit_nested_items(linker_t *l, size_t u, nmf_ast_items_t items, const char *owner_label,
                               nmf_unit_audit_t *audit)
{
    const nmf_source_t *origin = &l->files->units[u].tree->source;
    for (size_t i = 0; i < items.count && !l->status; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_DECLARATION && v->as.definition) {
            audit_root_definition(l, u, v->as.definition, owner_label, audit);
            continue;
        }
        if (v->kind == NMF_ITEM_GRAPH) {
            const char *child_label = nmf_audit_printf(
                audit, "%s.%s", owner_label, v->as.graph.name.text.data ? v->as.graph.name.text.data : "graph");
            if (has_inout_dependencies(v->as.graph.bindings)) {
                nmf_effects_t local = {0};
                summary_t s = {.link = l,
                               .out = &local,
                               .module = l->files->units[u].path,
                               .definition = child_label,
                               .limit = NMF_STATIC_WORK + origin->size,
                               .synchronous = true};
                effect_scope_t f = {.unit = u,
                                    .summary = &s,
                                    .parent = NULL,
                                    .items = v->as.graph.items,
                                    .inputs = v->as.graph.bindings,
                                    .path = child_label};
                effect_walk(&f, 0);
                if (!l->status) {
                    const nmf_dependency_t **ptrs =
                        nmf_arena_alloc(l->arena, v->as.graph.bindings.count * sizeof(*ptrs));
                    if (!ptrs) {
                        l->status = NMF_OUT_OF_MEMORY;
                    } else {
                        for (size_t k = 0; k < v->as.graph.bindings.count; k++)
                            ptrs[k] = &v->as.graph.bindings.items[k];
                        record_inout_verdicts(&s, &local, ptrs, v->as.graph.bindings.count,
                                              child_label, origin, audit);
                    }
                }
                free(local.data);
            }
            audit_nested_items(l, u, v->as.graph.items, child_label, audit);
            continue;
        }
        nmf_ast_items_t body;
        if (nmf_ast_item_children(v, &body))
            audit_nested_items(l, u, body, owner_label, audit);
    }
}

static void audit_root_definition(linker_t *l, size_t u, const root_t *r, const char *prefix,
                                  nmf_unit_audit_t *audit)
{
    const char *raw_name = r->site && r->site->spelling.data ? r->site->spelling.data
                                                             : (r->name.text.data ? r->name.text.data : "");
    const char *label = prefix ? nmf_audit_printf(audit, "%s.%s", prefix, raw_name) : raw_name;
    const nmf_source_t *origin = &l->files->units[u].tree->source;
    if ((r->kind == NMF_ROOT_BLOCK && !r->as.block.external && !r->as.block.implements.name.text.size) ||
        (r->kind == NMF_ROOT_ACTION && !r->as.block.external)) {
        if (has_inout_parameters(r->as.block.parameters, r->as.block.parameter_count)) {
            nmf_effects_t local = {0};
            summary_t s = {.link = l,
                           .out = &local,
                           .module = l->files->units[u].path,
                           .definition = label,
                           .limit = NMF_STATIC_WORK + origin->size,
                           .synchronous = true};
            effect_scope_t f = {.unit = u,
                                .summary = &s,
                                .parent = NULL,
                                .block = r,
                                .items = r->as.block.items,
                                .path = label};
            if (r->kind == NMF_ROOT_ACTION)
                sync_entry((effect_use_t){&f, f.path, NULL, NULL}, f.path, r->name.span,
                           r->as.block.body, NULL);
            else
                effect_walk(&f, 0);
            if (!l->status) {
                const nmf_dependency_t **ptrs =
                    nmf_arena_alloc(l->arena, r->as.block.parameter_count * sizeof(*ptrs));
                if (!ptrs) {
                    l->status = NMF_OUT_OF_MEMORY;
                } else {
                    for (size_t k = 0; k < r->as.block.parameter_count; k++)
                        ptrs[k] = r->as.block.parameters[k].dependency;
                    record_inout_verdicts(&s, &local, ptrs, r->as.block.parameter_count, label,
                                          origin, audit);
                }
            }
            free(local.data);
        }
        if (r->kind == NMF_ROOT_BLOCK)
            audit_nested_items(l, u, r->as.block.items, label, audit);
    } else if (r->kind == NMF_ROOT_SCRIPT) {
        audit_nested_items(l, u, r->as.script.items, label, audit);
    }
}

nmf_status_t nmf_audit_linked_formals(const nmf_sources_t *sources, nmf_unit_audit_t *audit)
{
    if (!sources || !audit)
        return NMF_INVALID_ARGUMENT;
    nmf_arena_t arena = {0};
    linker_t l = {.files = (nmf_sources_t *)sources, .arena = &arena};
    for (size_t u = 0; u < sources->count && !l.status; u++) {
        const nmf_ast_t *tree = sources->units[u].tree;
        l.names[u].paths = l.names[u].identities = l.names[u].saved =
            (nmf_set_t){.arena = &arena, .same = nmf_set_same_text};
        for (size_t i = 0; i < tree->root_count && !l.status; i++) {
            const root_t *r = tree->roots[i];
            nmf_text_t n = r->site && r->site->spelling.size ? r->site->spelling : declared(r).text;
            if (r->kind == NMF_ROOT_IMPORT || !n.size)
                continue;
            declaration_t *d = nmf_arena_alloc(&arena, sizeof(*d));
            if (!d) {
                l.status = NMF_OUT_OF_MEMORY;
                break;
            }
            *d = (declaration_t){n, r};
            if (instance(r))
                (void)nmf_set_add(&l.names[u].identities, nmf_hash_text(d->name), d);
            if (r->kind != NMF_ROOT_OBJECT && r->kind != NMF_ROOT_SAVED)
                (void)nmf_set_add(&l.names[u].paths, nmf_hash_text(d->name), d);
        }
    }
    for (size_t u = 0; u < sources->count && !l.status; u++) {
        if (sources->units[u].library)
            continue;
        const nmf_ast_t *tree = sources->units[u].tree;
        for (size_t i = 0; i < tree->root_count && !l.status; i++)
            audit_root_definition(&l, u, tree->roots[i], NULL, audit);
    }
    nmf_arena_release(&arena);
    return l.status ? l.status : (nmf_audit_failed(audit) ? NMF_OUT_OF_MEMORY : NMF_OK);
}
