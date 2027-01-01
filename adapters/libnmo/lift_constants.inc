/* Recover folded bindings only from values that still occur in a handler.
 * Work on a copy: another projection may reproduce the graph more directly. */
static void *copy_part(nmf_arena_t *a, const void *src, size_t size)
{
    void *copy = nmf_arena_alloc(a, size);
    return copy ? memcpy(copy, src, size) : NULL;
}

static nmf_ast_block_t *copy_handler(nmf_arena_t *a, nmf_ast_items_t input, size_t owner,
                                     size_t at, size_t extra, nmf_ast_items_t *out)
{
    nmf_ast_item_t **items = copy_part(a, input.data, input.count * sizeof(*items));
    nmf_ast_item_t *item = copy_part(a, input.data[owner], sizeof(*item));
    if (!items || !item)
        return NULL;
    nmf_ast_block_t body = item->as.handler.body;
    nmf_ast_stmt_t **list = nmf_arena_alloc(a, (body.count + extra) * sizeof(*list));
    if (!list)
        return NULL;
    memcpy(list, body.items, at * sizeof(*list));
    memcpy(list + at + extra, body.items + at, (body.count - at) * sizeof(*list));
    item->as.handler.body = (nmf_ast_block_t){.items = list, .count = body.count + extra};
    items[owner] = item;
    *out = (nmf_ast_items_t){.data = items, .count = input.count};
    return &item->as.handler.body;
}

/* Avoid shadowing even names used only later in the handler. */
static nmf_ast_expr_t *bind_literal(nmf_arena_t *a, const char *source, const char *base,
                                    nmf_ast_expr_t *value, nmf_ast_stmt_t **decl)
{
    char name[64];
    snprintf(name, sizeof(name), "%s", base);
    for (unsigned i = 1; strstr(source, name); ++i)
        snprintf(name, sizeof(name), "%s_%u", base, i);
    nmf_ast_expr_t *ref = event_path(a, name);
    *decl = nmf_arena_alloc(a, sizeof(**decl));
    if (!ref || !*decl)
        return NULL;
    **decl = (nmf_ast_stmt_t){.kind = NMF_STMT_LET, .as.let = {.name = ref->as.path.name, .value = value}};
    return ref;
}

/* The next remaining loop bound fixes the end of the interval in which
 * constant bounds can have disappeared. Prefer the loop at the gap, whose
 * index is the first slot after it, then the nearest preceding loop. */
static bool bind_range(nmf_arena_t *a, const char *text, nmf_ast_items_t input, slot_site_t site,
                       unsigned count, nmf_ast_items_t *out)
{
    if (count > 3)
        return false;
    for (size_t i = site.owner + 1; i-- > 0;) {
        const nmf_ast_item_t *item = input.data[i];
        if (item->kind != NMF_ITEM_HANDLER)
            continue;
        nmf_ast_block_t body = item->as.handler.body;
        for (size_t j = i == site.owner ? site.at + 1 : body.count; j-- > 0;) {
            nmf_ast_stmt_t *s = body.items[j];
            if (s->kind == NMF_STMT_LET)
                return false;
            if (s->kind != NMF_STMT_FOR)
                continue;
            nmf_ast_stmt_t *loop = copy_part(a, s, sizeof(*s));
            nmf_ast_block_t *block = copy_handler(a, input, i, j, count, out);
            if (!loop || !block)
                return false;
            block->items[j + count] = loop;
            nmf_ast_range_t *range = &loop->as.loop.range;
            nmf_ast_expr_t **fields[] = {&range->step, &range->start, &range->end};
            const char *names[] = {"stride", "first_index", "limit"};
            unsigned n = 0;
            for (size_t k = 0; k < 3 && n < count; ++k) {
                int32_t literal;
                if (!range_constant(*fields[k], &literal))
                    continue;
                *fields[k] = bind_literal(a, text, names[k], *fields[k], &block->items[j + count - 1 - n]);
                ++n;
            }
            return n == count && !a->failed;
        }
    }
    return false;
}

/* A range that makes no trip takes a slot for its index and leaves nothing
 * else. Put one per missing slot next to the statement at the gap: after it
 * when the gap lies before the temporaries, so after every live local, and
 * before it when the statement declares the first slot after the gap. */
static bool bind_spare_ranges(nmf_arena_t *a, const char *text, nmf_ast_items_t input, slot_site_t site,
                              unsigned count, nmf_ast_items_t *out)
{
    site.at += site.temporary;
    nmf_ast_block_t *block = copy_handler(a, input, site.owner, site.at, count, out);
    nmf_ast_expr_t *zero = scalar_value(a, (event_scalar_t){NMF_TYPE_INT, 0});
    if (!block || !zero)
        return false;
    unsigned serial = 0;
    for (unsigned n = 0; n < count; ++n) {
        nmf_buffer_t name = {0};
        do {
            name.size = 0;
            nmf_printf(&name, "unused_%u", ++serial);
        } while (!name.failed && strstr(text, name.data));
        nmf_ast_stmt_t *loop = nmf_arena_alloc(a, sizeof(*loop));
        if (loop && !name.failed)
            *loop = (nmf_ast_stmt_t){.kind = NMF_STMT_FOR, .as.loop = {.name = event_name(a, name.data),
                .range = {.start = zero, .end = zero}}};
        const bool failed = name.failed;
        free(name.data);
        if (!loop || failed)
            return false;
        block->items[site.at + n] = loop;
    }
    return !a->failed;
}

/* A range that makes no trip leaves only what samples its bounds. Read as a
 * binding nothing uses, the sample takes the slot of the range's index. */
static bool bind_empty_range(nmf_arena_t *a, const char *text, nmf_ast_items_t input, slot_site_t site,
                             nmf_ast_items_t *out)
{
    nmf_ast_stmt_t *s = input.data[site.owner]->as.handler.body.items[site.at];
    const nmf_text_t name = s->as.let.name.text;
    size_t uses = 0;
    for (const char *at = text; (at = strstr(at, name.data)); at += name.size)
        uses += (at == text || (at[-1] != '_' && !nmf_ascii_alnum((unsigned char)at[-1]))) &&
                at[name.size] != '_' && !nmf_ascii_alnum((unsigned char)at[name.size]);
    nmf_ast_stmt_t *loop = uses == 1 ? nmf_arena_alloc(a, sizeof(*loop)) : NULL;
    nmf_ast_block_t *block = loop ? copy_handler(a, input, site.owner, site.at, 0, out) : NULL;
    if (!block)
        return false;
    nmf_ast_expr_t *zero = scalar_value(a, (event_scalar_t){NMF_TYPE_INT, 0});
    *loop = (nmf_ast_stmt_t){.kind = NMF_STMT_FOR, .as.loop = {.name = s->as.let.name,
        .range = {.start = zero, .end = zero, .step = s->as.let.value}}};
    block->items[site.at] = loop;
    return zero && !a->failed;
}

/* The call keeps every argument capture, including unused arguments. Name
 * the literal in the caller before the first surviving capture, leaving
 * the actual operation and the order of the other arguments intact. */
static bool bind_argument(nmf_arena_t *a, const char *text, nmf_ast_items_t input, slot_site_t site,
                          nmf_ast_items_t *out)
{
    nmf_ast_block_t body = input.data[site.owner]->as.handler.body;
    size_t i = site.at;
    while (i < body.count && body.items[i]->kind == NMF_STMT_LET)
        ++i;
    if (i == body.count || body.items[i]->kind != NMF_STMT_ASSIGN)
        return false;
    const nmf_ast_expr_t *rhs = body.items[i]->as.assign.value;
    if (rhs->kind != NMF_EXPR_PATH || rhs->as.path.count != 1 || rhs->as.path.postfix->kind != NMF_POSTFIX_CALL)
        return false;
    nmf_ast_arguments_t args = rhs->as.path.postfix->as.call;
    for (size_t k = 0; k < args.count; ++k) {
        int32_t literal;
        if (!range_constant(args.items[k].value, &literal))
            continue;
        nmf_ast_block_t *block = copy_handler(a, input, site.owner, site.at, 1, out);
        nmf_ast_stmt_t *store = copy_part(a, body.items[i], sizeof(*store));
        nmf_ast_argument_t *actual = copy_part(a, args.items, args.count * sizeof(*actual));
        if (!block || !store || !actual)
            return false;
        actual[k].value = bind_literal(a, text, "argument", args.items[k].value, &block->items[site.at]);
        store->as.assign.value = protocol_call(a, rhs->as.path.name.text.data, actual, args.count);
        block->items[i + 1] = store;
        return !a->failed;
    }
    return false;
}

/* Bind the existing expression, at its original evaluation point. Never
 * lift a subexpression out of a conditional branch or a short circuit. */
static nmf_ast_expr_t **result_field(nmf_ast_stmt_t *s)
{
    if (s->kind == NMF_STMT_IF)
        return &s->as.branch.condition;
    if (s->kind == NMF_STMT_ASSIGN && !s->as.assign.compound)
        return &s->as.assign.value;
    if (s->kind == NMF_STMT_LET)
        return &s->as.let.value;
    return NULL;
}

static bool bind_result(nmf_arena_t *a, const char *text, nmf_ast_items_t *items,
                        size_t owner, nmf_ast_stmt_t *original)
{
    nmf_ast_block_t body = items->data[owner]->as.handler.body;
    size_t at = 0;
    while (at < body.count && body.items[at] != original)
        ++at;
    if (at == body.count || original->kind == NMF_STMT_LET)
        return false;
    nmf_ast_stmt_t *s = copy_part(a, original, sizeof(*s));
    nmf_ast_expr_t **field = s ? result_field(s) : NULL;
    if (!field || ((*field)->kind != NMF_EXPR_BINARY && (*field)->kind != NMF_EXPR_UNARY &&
                   (*field)->kind != NMF_EXPR_CONDITIONAL))
        return false;
    const char *name = "combined";
    if ((*field)->kind == NMF_EXPR_UNARY && (*field)->as.unary.op == '!')
        name = "inverted";
    else if (s->kind == NMF_STMT_IF)
        name = (*field)->kind == NMF_EXPR_BINARY && !strcmp((*field)->as.binary.op, "||")
            ? "any_match" : "condition";
    nmf_ast_block_t *block = copy_handler(a, *items, owner, at, 1, items);
    if (!block)
        return false;
    *field = bind_literal(a, text, name, *field, &block->items[at]);
    block->items[at + 1] = s;
    return !a->failed;
}

/* A constant shared between a short-circuit input and an update can
 * be represented once. Require both uses of exactly the same literal. */
static bool share_flag(nmf_arena_t *a, const char *text, nmf_ast_items_t *items, size_t owner)
{
    nmf_ast_block_t body = items->data[owner]->as.handler.body;
    for (size_t j = 0; j < body.count; ++j) {
        if (body.items[j]->kind != NMF_STMT_UPDATE)
            continue;
        nmf_ast_block_t stores = body.items[j]->as.update;
        for (size_t k = 0; k < stores.count; ++k) {
            nmf_ast_stmt_t *store = stores.items[k];
            if (store->kind != NMF_STMT_ASSIGN || store->as.assign.compound)
                continue;
            nmf_ast_expr_t *literal = store->as.assign.value;
            if (literal->kind != NMF_EXPR_VALUE || literal->as.value->kind != NMF_VALUE_BOOL)
                continue;
            for (size_t i = 0; i < j; ++i) {
                nmf_ast_expr_t **field = result_field(body.items[i]);
                if (!field || (*field)->kind != NMF_EXPR_BINARY ||
                    (strcmp((*field)->as.binary.op, "&&") && strcmp((*field)->as.binary.op, "||")) ||
                    !nmf_ast_expr_equal((*field)->as.binary.left, literal))
                    continue;
                nmf_ast_block_t *block = copy_handler(a, *items, owner, i, 1, items);
                nmf_ast_stmt_t *gate = copy_part(a, body.items[i], sizeof(*gate));
                nmf_ast_expr_t *expr = copy_part(a, *field, sizeof(*expr));
                nmf_ast_stmt_t *update = copy_part(a, body.items[j], sizeof(*update));
                nmf_ast_stmt_t **list = copy_part(a, stores.items, stores.count * sizeof(*list));
                nmf_ast_stmt_t *write = copy_part(a, store, sizeof(*write));
                if (!block || !gate || !expr || !update || !list || !write)
                    return false;
                write->as.assign.value = bind_literal(a, text, "flag", literal, &block->items[i]);
                expr->as.binary.left = write->as.assign.value;
                *result_field(gate) = expr;
                list[k] = write;
                update->as.update.items = list;
                block->items[i + 1] = gate;
                block->items[j + 1] = update;
                return !a->failed;
            }
        }
    }
    return false;
}

static bool recover_bindings(nmf_arena_t *a, const char *text, nmf_ast_items_t input, nmf_ast_items_t printed,
                             const slot_plan_t *plan, bool spare_ranges, nmf_ast_items_t *out)
{
    slot_site_t sites[MAX_FOLDED_BINDINGS];
    size_t order[MAX_FOLDED_BINDINGS];
    if (!plan->count || !slot_sites(input, printed, plan, sites))
        return false;
    /* Every binding is inserted before the statement at its gap. Work from
     * the last statement back so earlier positions stay valid, and inside a
     * statement before in front of it. */
    for (size_t i = 0; i < plan->count; ++i) {
        size_t k = i;
        for (; k; --k) {
            const slot_site_t *x = &sites[order[k - 1]], *y = &sites[i];
            if (x->owner > y->owner || (x->owner == y->owner && x->at > y->at) ||
                (x->owner == y->owner && x->at == y->at && x->temporary >= y->temporary))
                break;
            order[k] = order[k - 1];
        }
        order[k] = i;
    }
    nmf_ast_items_t items = input;
    bool shared = false;
    for (size_t k = 0; k < plan->count; ++k) {
        const size_t i = order[k];
        const slot_site_t site = sites[i];
        const unsigned n = plan->gaps[i].count;
        nmf_ast_stmt_t *s = items.data[site.owner]->as.handler.body.items[site.at];
        const bool range = site.local && s->kind == NMF_STMT_FOR;
        if (range && site.temporary) {
            if (!bind_spare_ranges(a, text, items, site, n, &items))
                return false;
        } else if (range && bind_range(a, text, items, site, n, &items)) {
        } else if (site.local && n == 1 && s->kind == NMF_STMT_LET &&
                   bind_empty_range(a, text, items, site, &items)) {
        } else if (spare_ranges) {
            if (!site.local || !bind_spare_ranges(a, text, items, site, n, &items))
                return false;
        } else if (plan->count == 1 && site.local &&
                   ((n == 1 && bind_argument(a, text, items, site, &items)) ||
                    bind_range(a, text, items, site, n, &items))) {
        } else if (i == 0 && site.local && n == 1 && s->kind == NMF_STMT_UPDATE) {
            shared = true;
        } else if (!bind_result(a, text, &items, site.owner, s)) {
            return false;
        }
    }
    if (shared) {
        size_t i = 0;
        while (i < items.count && (items.data[i]->kind != NMF_ITEM_HANDLER || !share_flag(a, text, &items, i)))
            ++i;
        if (i == items.count)
            return false;
    }
    *out = items;
    return !a->failed;
}
