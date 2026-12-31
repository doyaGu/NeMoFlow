/* Audit activation statements and dead `pout` initial snapshot literals on
 * the elaborated behavior graphs. Included by connections.c after pulse_effects.inc. */

static void audit_pair_conflict(access_t *left, access_t *right, unsigned *best_prec,
                                const char **best_left, const char **best_right,
                                const char **best_res)
{
    for (access_t *a = left; a; a = a->next) {
        for (access_t *b = right; b; b = b->next) {
            if (!overlap(a->slot, b->slot) || a->action == b->action || (!a->write && !b->write))
                continue;
            if (a->action->scope == b->action->scope &&
                a->action->item->kind != NMF_ITEM_NODE && b->action->item->kind != NMF_ITEM_NODE)
                continue;
            unsigned prec = 4;
            const char *res = NULL;
            if (a->slot->shared) {
                if (a->slot->shared->kind == NMF_DOMAIN_UNKNOWN ||
                    b->slot->shared->kind == NMF_DOMAIN_UNKNOWN) {
                    prec = 1;
                    res = "unknown host resource";
                } else {
                    prec = 2;
                    nmf_effect_domain_t kind = a->slot->shared->kind;
                    const nmf_ast_expr_t *x = target_hint(a->action, kind);
                    const nmf_ast_expr_t *y = target_hint(b->action, kind);
                    if ((x && y && nmf_ast_expr_equal(x, y)) || shared_input(a->action, b->action))
                        prec = 3;
                    res = (a->slot->shared->object.data && b->slot->shared->object.data)
                              ? slot_name(a->slot)
                              : nmf_effect_domain_label(kind);
                }
            } else {
                res = slot_name(a->slot);
            }
            if (prec > *best_prec) {
                *best_prec = prec;
                *best_left = slot_name(a->action);
                *best_right = slot_name(b->action);
                *best_res = res;
            }
        }
    }
}

static const char *activation_subject(nmf_unit_audit_t *audit, const nmf_source_t *origin,
                                      nmf_span_t act_span, const char *fallback)
{
    if (!origin || !origin->text || act_span.begin >= act_span.end || act_span.end > origin->size)
        return fallback;
    const char *p = origin->text + act_span.begin;
    const char *end = origin->text + act_span.end;
    if ((size_t)(end - p) > 10 && !memcmp(p, "activation", 10))
        p += 10;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    const char *colon = memchr(p, ':', (size_t)(end - p));
    if (!colon)
        return fallback;
    while (colon > p && (colon[-1] == ' ' || colon[-1] == '\t' || colon[-1] == '\r' || colon[-1] == '\n'))
        colon--;
    return colon > p ? nmf_audit_copy_text(audit, (nmf_text_t){p, (size_t)(colon - p)}) : fallback;
}

static void audit_graph_activations(propagation_t *p, graph_t *g, const nmf_sources_t *sources,
                                    nmf_unit_audit_t *audit)
{
    for (size_t i = 0; i < g->count; i++) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        if (v->kind == NMF_ITEM_GRAPH && b->child) {
            audit_graph_activations(p, b->child, sources, audit);
            continue;
        }
        if (v->kind != NMF_ITEM_CONNECT || v->as.connect.delivery != NMF_DISPATCH ||
            !v->as.connect.contract)
            continue;
        const nmf_ast_item_t *act = v->as.connect.contract;
        if (!act->origin || nmf_audit_is_library_origin(sources, act->origin))
            continue;
        binding_t *src = resolve(g, v->as.connect.from).slot;
        if (!src)
            continue;
        size_t arm_count = 0;
        for (size_t j = 0; j < g->count; j++) {
            const nmf_ast_item_t *c = g->bindings[j].item;
            if (c->kind == NMF_ITEM_CONNECT && c->as.connect.delivery != NMF_LINK && !delayed(c) &&
                resolve(g, c->as.connect.from).slot == src)
                arm_count++;
        }
        access_t **arms = nmf_static_alloc(g->st, (arm_count ? arm_count : 1) * sizeof(*arms));
        if (!arms)
            return;
        size_t idx = 0;
        for (size_t j = 0; j < g->count; j++) {
            const nmf_ast_item_t *c = g->bindings[j].item;
            if (c->kind != NMF_ITEM_CONNECT || c->as.connect.delivery == NMF_LINK || delayed(c) ||
                resolve(g, c->as.connect.from).slot != src)
                continue;
            binding_t *target = activation(g, c->as.connect.to);
            arms[idx++] = target ? reachable(p, target) : NULL;
        }
        unsigned best_prec = 0;
        const char *left = NULL, *right = NULL, *res = NULL;
        for (size_t m = 0; m < idx; m++)
            for (size_t n = m + 1; n < idx; n++)
                audit_pair_conflict(arms[m], arms[n], &best_prec, &left, &right, &res);
        const char *subject = activation_subject(audit, act->origin, act->span, slot_name(src));
        if (best_prec >= 2) {
            const char *detail = nmf_audit_printf(audit, "'%s' and '%s' access '%s'", left, right, res);
            nmf_audit_record(audit, NMF_AUDIT_ACTIVATION, 3, false, sources, act->origin, act->span,
                             "REQUIRED", subject, detail);
        } else if (best_prec == 1) {
            const char *detail = nmf_audit_printf(audit, "'%s' and '%s' access '%s'", left, right, res);
            nmf_audit_record(audit, NMF_AUDIT_ACTIVATION, 2, false, sources, act->origin, act->span,
                             "OPAQUE", subject, detail);
        } else {
            const char *detail = nmf_audit_printf(audit, "%zu branches commute", idx);
            nmf_audit_record(audit, NMF_AUDIT_ACTIVATION, 1, false, sources, act->origin, act->span,
                             "COMMUTATIVE", subject, detail);
        }
    }
}

static bool node_saved_active(const nmf_ast_item_t *v)
{
    const struct nmf_ast_item_attributes *ann = v->annotations;
    for (size_t i = 0; ann && i < ann->count; i++) {
        if (nmf_text_is(ann->items[i].name.text, "behavior_state") &&
            ann->items[i].value && ann->items[i].value->kind == NMF_VALUE_RECORD) {
            const nmf_ast_value_t *flags = nmf_ast_record_field(ann->items[i].value, "flags");
            if (flags && flags->kind == NMF_VALUE_UNSIGNED && (flags->as.unsigned_integer & 1u))
                return true;
        }
    }
    return false;
}

static nmf_guid_t resolved_node_guid(const nmf_ast_item_t *v)
{
    if (known(v->as.node.guid))
        return v->as.node.guid;
    if (v->as.node.declared_block && known(v->as.node.declared_block->info.guid))
        return v->as.node.declared_block->info.guid;
    const nmf_block_effect_spec_t *spec = fallback_effect_spec(v);
    return spec ? spec->guid : (nmf_guid_t){0};
}

static bool is_always_stateful_pout_bb(nmf_guid_t g)
{
    static const nmf_guid_t stateful[] = {
        {0x42530844u, 0x257b6053u}, /* Sequencer */
        {0x325d722du, 0x3d9e16e9u}, /* TT_Chrono */
        {0xf5f22514u, 0x123fffeeu}, /* IBCQ */
        {0x71570e39u, 0x5b37428au}, /* Bezier Interpolator */
        {0x56864d6du, 0x159b5d1eu}, /* Create Blended Animation 2 */
        {0x56204f09u, 0x611101e8u}, /* Multi Collision Detection */
        {0x014d010bu, 0x015d010bu}, /* Mouse Waiter */
        {0x22c71529u, 0x6bb265d2u}, /* Create Group From Array */
        {0x200123d8u, 0x65f802b6u}, /* Save State */
        {0x67fc7084u, 0x141154f7u}, /* Texture Render */
    };
    for (size_t i = 0; i < sizeof(stateful) / sizeof(*stateful); i++)
        if (nmf_guid_equal(g, stateful[i]))
            return true;
    return false;
}

static bool is_loop_accumulator_bb(nmf_guid_t g)
{
    static const nmf_guid_t loops[] = {
        {0xa2a5a63au, 0xe4e7e8e5u}, /* Timer */
        {0x998f000fu, 0xf000f899u}, /* Counter */
        {0xfff45680u, 0xaa512a39u}, /* Linear Progression */
        {0x6bb8699au, 0x29fb6a4bu}, /* Bezier Progression */
        {0x5e2f1788u, 0x4f965a44u}, /* Chrono */
        {0x5f4a214bu, 0x6817452cu}, /* Hierarchy Parser */
        {0x9424ff80u, 0x9751bc39u}, /* Noise Progression */
        {0x198f0af9u, 0x0268249fu}, /* Iterator */
        {0x6bec4be6u, 0x12d64c7cu}, /* Iterator If */
        {0x6050252fu, 0x3aa82d40u}, /* Group Iterator */
        {0x78041c90u, 0x16de3cdeu}, /* TT ChildrenIterator */
    };
    for (size_t i = 0; i < sizeof(loops) / sizeof(*loops); i++)
        if (nmf_guid_equal(g, loops[i]))
            return true;
    return false;
}

static bool loop_input_only_from_self(graph_t *sub, binding_t *owner)
{
    if (!owner->child)
        return false;
    binding_t *loop_in = NULL;
    size_t seen_in = 0;
    for (size_t i = 0; i < owner->child->count; i++) {
        binding_t *slot = &owner->child->bindings[i];
        const nmf_ast_item_t *p = slot->item;
        if (p->kind == NMF_ITEM_PORT && p->as.port.pulse && p->as.port.lane == NMF_PORT_IN) {
            if (p->as.port.saved_active)
                return false;
            if (seen_in == 1)
                loop_in = slot;
            seen_in++;
        }
    }
    if (!loop_in)
        return true;
    for (size_t i = 0; i < sub->count; i++) {
        const nmf_ast_item_t *v = sub->bindings[i].item;
        if (v->kind != NMF_ITEM_CONNECT)
            continue;
        endpoint_t z = resolve(sub, v->as.connect.to);
        if (z.slot != loop_in)
            continue;
        if (lookup(sub, v->as.connect.from) != owner)
            return false;
        if (v->as.connect.delays) {
            int init = delay_value(v->as.connect.delays, "initial_delay");
            int cur = delay_value(v->as.connect.delays, "current_delay");
            if (cur != init)
                return false;
        }
    }
    return true;
}

static bool action_reads_slot(propagation_t *p, binding_t *action, binding_t *target_slot)
{
    binding_t *work = NULL;
    ++p->epoch;
    for (dependency_t *d = action->reads; d; d = d->next)
        if (d->slot)
            enqueue(&work, d->slot, p->epoch);
    while (work) {
        binding_t *s = work;
        work = s->work;
        if (s == target_slot)
            return true;
        for (dependency_t *d = s->reads; d; d = d->next)
            if (!d->skipped && d->slot)
                enqueue(&work, d->slot, p->epoch);
    }
    return false;
}

static void collect_actions_reading(propagation_t *p, graph_t *g, binding_t *target_slot,
                                    dependency_t **readers)
{
    for (size_t i = 0; i < g->count; i++) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        if (v->kind == NMF_ITEM_GRAPH && b->child) {
            collect_actions_reading(p, b->child, target_slot, readers);
            continue;
        }
        if (v->kind == NMF_ITEM_NODE || v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_TIMER ||
            v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT) {
            if (action_reads_slot(p, b, target_slot))
                arc(readers, b, v);
        } else if (v->kind == NMF_ITEM_FSM || v->kind == NMF_ITEM_STATE) {
            nmf_ast_items_t sub = v->kind == NMF_ITEM_FSM ? v->as.fsm.items : v->as.graph.items;
            for (size_t j = 0; j < sub.count; j++) {
                const nmf_ast_item_t *sv = sub.data[j];
                if (sv->kind == NMF_ITEM_HANDLER || sv->kind == NMF_ITEM_TIMER ||
                    sv->kind == NMF_ITEM_ENTER || sv->kind == NMF_ITEM_EXIT) {
                    binding_t tmp = {.item = sv, .scope = g};
                    access_t *pending = NULL;
                    scan_body(p, &tmp,
                              sv->kind == NMF_ITEM_HANDLER ? sv->as.handler.body
                              : sv->kind == NMF_ITEM_TIMER ? sv->as.timer.body
                                                           : sv->as.body,
                              &pending);
                    if (action_reads_slot(p, &tmp, target_slot))
                        arc(readers, b, sv);
                }
            }
        }
    }
}

static bool any_slot_directly_references(graph_t *g, binding_t *target_slot)
{
    for (size_t i = 0; i < g->count; i++) {
        binding_t *b = &g->bindings[i];
        for (dependency_t *d = b->reads; d; d = d->next)
            if (d->slot == target_slot)
                return true;
        if (b->child) {
            if (b->item->kind == NMF_ITEM_OPERATION) {
                for (size_t k = 0; k < 3; k++)
                    for (dependency_t *d = b->child->bindings[k].reads; d; d = d->next)
                        if (d->slot == target_slot)
                            return true;
            } else if (any_slot_directly_references(b->child, target_slot)) {
                return true;
            }
        }
    }
    return false;
}

static void enqueue_entry_roots(graph_t *root_graph, propagation_t *p, binding_t *blocked_owner,
                                binding_t **work, size_t epoch)
{
    for (size_t i = 0; i < root_graph->count; i++) {
        binding_t *b = &root_graph->bindings[i];
        if (b->item->kind == NMF_ITEM_PORT && b->item->as.port.pulse &&
            b->item->as.port.lane == NMF_PORT_IN)
            enqueue(work, b, epoch);
    }
    for (dependency_t *d = p->callbacks; d; d = d->next)
        if (d->slot != blocked_owner)
            enqueue(work, d->slot, epoch);
    for (dependency_t *d = p->waiting; d; d = d->next) {
        const nmf_ast_item_t *site = d->site;
        if (blocked_owner && site && site->kind == NMF_ITEM_CONNECT && !site->as.connect.delays &&
            lookup(blocked_owner->scope, site->as.connect.from) == blocked_owner)
            continue;
        if (d->slot != blocked_owner)
            enqueue(work, d->slot, epoch);
    }
}

static bool owner_strictly_dominates_readers(propagation_t *p, graph_t *root_graph,
                                             binding_t *owner, dependency_t *readers)
{
    for (dependency_t *r = readers; r; r = r->next)
        if (r->slot == owner || r->slot->item->kind == NMF_ITEM_FSM ||
            r->slot->item->kind == NMF_ITEM_STATE)
            return false;
    /* First verify owner itself is reachable from at least one entry root. */
    size_t full_epoch = ++p->epoch;
    binding_t *work = NULL;
    enqueue_entry_roots(root_graph, p, NULL, &work, full_epoch);
    while (work) {
        binding_t *b = work;
        work = b->work;
        for (dependency_t *d = b->fires; d; d = d->next)
            enqueue(&work, d->slot, full_epoch);
    }
    if (owner->epoch != full_epoch)
        return false;
    /* Now block owner and verify no reachable reader survives without owner. */
    size_t cut_epoch = ++p->epoch;
    owner->epoch = cut_epoch;
    work = NULL;
    enqueue_entry_roots(root_graph, p, owner, &work, cut_epoch);
    while (work) {
        binding_t *b = work;
        work = b->work;
        for (dependency_t *d = b->fires; d; d = d->next)
            enqueue(&work, d->slot, cut_epoch);
    }
    for (dependency_t *r = readers; r; r = r->next)
        if (r->slot->epoch == cut_epoch)
            return false;
    return true;
}

static void audit_graph_pouts(propagation_t *p, graph_t *root_graph, graph_t *sub,
                              const nmf_sources_t *sources, nmf_unit_audit_t *audit)
{
    for (size_t i = 0; i < sub->count; i++) {
        binding_t *owner = &sub->bindings[i];
        const nmf_ast_item_t *v = owner->item;
        if (v->kind == NMF_ITEM_GRAPH && owner->child) {
            audit_graph_pouts(p, root_graph, owner->child, sources, audit);
            continue;
        }
        if (v->kind != NMF_ITEM_NODE || !owner->child)
            continue;
        nmf_guid_t guid = resolved_node_guid(v);
        bool stateful = node_saved_active(v) || !known(guid) || is_always_stateful_pout_bb(guid) ||
                        (is_loop_accumulator_bb(guid) && !loop_input_only_from_self(sub, owner));
        for (size_t j = 0; j < owner->child->count; j++) {
            binding_t *slot = &owner->child->bindings[j];
            const nmf_ast_item_t *port_item = slot->item;
            if (port_item->kind != NMF_ITEM_PORT || port_item->as.port.pulse ||
                port_item->as.port.lane != NMF_PORT_OUT || !port_item->as.port.given ||
                !port_item->as.port.value)
                continue;
            if (!port_item->origin || nmf_audit_is_library_origin(sources, port_item->origin))
                continue;
            const char *node_label = v->as.node.name.text.data ? v->as.node.name.text.data : "node";
            const char *port_label =
                port_item->as.port.name.text.data ? port_item->as.port.name.text.data : "pout";
            const char *subject = nmf_audit_printf(audit, "%s.%s", node_label, port_label);
            bool raw_bytes = port_item->as.port.value->kind == NMF_EXPR_VALUE &&
                             port_item->as.port.value->as.value->kind == NMF_VALUE_BYTES;
            if (stateful || slot->forward || slot->exposed_by) {
                nmf_audit_record(audit, NMF_AUDIT_POUT, 3, true, sources, port_item->origin,
                                 port_item->span, "LIVE", subject, "");
                continue;
            }
            dependency_t *readers = NULL;
            collect_actions_reading(p, root_graph, slot, &readers);
            if (!readers && !any_slot_directly_references(root_graph, slot)) {
                const char *detail =
                    raw_bytes ? "unreferenced pout buffer snapshot (raw bytes)"
                              : "unreferenced pout buffer snapshot";
                nmf_audit_record(audit, NMF_AUDIT_POUT, 1, false, sources, port_item->origin,
                                 port_item->span, "UNREFERENCED", subject, detail);
            } else if (readers && owner_strictly_dominates_readers(p, root_graph, owner, readers)) {
                const char *detail = nmf_audit_printf(
                    audit, "dominated by '%s'%s", node_label, raw_bytes ? " (raw bytes)" : "");
                nmf_audit_record(audit, NMF_AUDIT_POUT, 2, false, sources, port_item->origin,
                                 port_item->span, "DOMINATED", subject, detail);
            } else {
                nmf_audit_record(audit, NMF_AUDIT_POUT, 3, true, sources, port_item->origin,
                                 port_item->span, "LIVE", subject, "");
            }
        }
    }
}

nmf_status_t nmf_audit_elaborated_tree(const nmf_sources_t *sources, const nmf_ast_t *elaborated,
                                       const struct nmf_catalog *native_catalog,
                                       nmf_unit_audit_t *audit)
{
    if (!sources || !elaborated || !audit)
        return NMF_INVALID_ARGUMENT;
    for (size_t i = 0; i < elaborated->root_count; i++) {
        const nmf_ast_root_t *root = elaborated->roots[i];
        bool overlay = root->kind == NMF_ROOT_OVERLAY;
        if (root->kind != NMF_ROOT_SCRIPT && !overlay)
            continue;
        nmf_ast_items_t items = overlay ? root->as.overlay.items : root->as.script.items;
        nmf_arena_t arena = {0};
        nmf_diagnostics_t diags = {.quiet = true};
        nmf_static_t st = {
            .arena = &arena,
            .diagnostics = &diags,
            .native_catalog = native_catalog,
        };
        graph_t *g = index_graph(&st, items, false, overlay, false, 0);
        if (!st.failed)
            connections(g, !overlay && structural_script(g));
        if (!st.failed)
            check_wires(g);
        if (!st.failed) {
            propagation_t p = {0};
            propagation(&p, g);
            dispatches(&p, g, g->bindings, g->count);
            attach_graph_node_effects(g);
            audit_graph_activations(&p, g, sources, audit);
            audit_graph_pouts(&p, g, g, sources, audit);
        }
        nmf_diagnostics_release(&diags);
        nmf_arena_release(&arena);
        if (arena.failed || nmf_audit_failed(audit))
            return NMF_OUT_OF_MEMORY;
    }
    return NMF_OK;
}
