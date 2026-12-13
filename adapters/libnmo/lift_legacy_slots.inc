/* Compatibility for checking old anchored sources only. */
/* Only an events.v14 assertion includes these generated identifiers.
 * Reconstruct its spelling from the graph. Never read a number from source. */
static const char *legacy_result_name(nmf_arena_t *a, const slot_gap_t *gap)
{
    char name[32];
    snprintf(name, sizeof(name), "flow_cell_%u", gap->saved);
    return nmf_arena_text(a, name, strlen(name)).data;
}

/* Accept only the exact statements emitted by the old writer, at the
 * old positions. The second build still has to match every saved record. */
static bool legacy_reservation(const nmf_ast_stmt_t *s, bool local, unsigned *remaining)
{
    if (local) {
        if (s->kind != NMF_STMT_LET || s->as.let.type.text.size || !nmf_text_is(s->as.let.name.text, "_"))
            return false;
        const nmf_ast_expr_t *v = s->as.let.value;
        --*remaining;
        return v->kind == NMF_EXPR_VALUE && v->as.value->kind == NMF_VALUE_UNSIGNED &&
               !v->as.value->as.unsigned_integer;
    }
    if (s->kind != NMF_STMT_IF || s->as.branch.has_else || s->as.branch.then.count)
        return false;
    unsigned n = *remaining > 8 ? 8 : *remaining;
    const nmf_ast_expr_t *v = s->as.branch.condition;
    for (unsigned i = 0; i < n; ++i) {
        if (v->kind != NMF_EXPR_UNARY || v->as.unary.op != '!')
            return false;
        v = v->as.unary.operand;
    }
    *remaining -= n;
    return v->kind == NMF_EXPR_VALUE && v->as.value->kind == NMF_VALUE_BOOL &&
           v->as.value->as.boolean == (n % 2);
}

static bool legacy_slot_statements(nmf_arena_t *a, const nmf_ast_root_t *assertion, nmf_ast_items_t input,
                                   nmf_ast_items_t printed, const slot_plan_t *plan, nmf_ast_items_t *out)
{
    slot_site_t sites[NMF_SLOT_GAPS_MAX];
    if (!assertion || !slot_sites(input, printed, plan, sites))
        return false;
    nmf_ast_item_t **data = nmf_arena_alloc(a, input.count * sizeof(*data));
    if (!data)
        return false;
    memcpy(data, input.data, input.count * sizeof(*data));
    for (size_t i = 0; i < input.count; ++i) {
        size_t extra = 0;
        for (size_t k = 0; k < plan->count; ++k)
            if (sites[k].owner == i)
                extra += plan->gaps[k].count;
        if (!extra)
            continue;
        const nmf_ast_item_t *v = input.data[i];
        nmf_ast_block_t legacy = {0};
        for (size_t j = 0; j < assertion->as.script.record_count; ++j) {
            const nmf_ast_item_t *item = assertion->as.script.records[j].item;
            if (item && item->kind == NMF_ITEM_HANDLER &&
                nmf_text_equal(item->as.handler.name.text, v->as.handler.name.text)) {
                legacy = item->as.handler.body;
                break;
            }
        }
        nmf_ast_block_t old = v->as.handler.body;
        nmf_ast_stmt_t **items = nmf_arena_alloc(a, (old.count + extra) * sizeof(*items));
        data[i] = nmf_arena_alloc(a, sizeof(*v));
        if (!items || !data[i])
            return false;
        size_t count = 0;
        for (size_t j = 0; j <= old.count; ++j) {
            for (size_t k = 0; k < plan->count; ++k) {
                if (sites[k].owner != i || sites[k].at != j)
                    continue;
                unsigned remaining = plan->gaps[k].count;
                while (remaining) {
                    if (count >= legacy.count ||
                        !legacy_reservation(legacy.items[count], sites[k].local, &remaining))
                        return false;
                    items[count] = legacy.items[count];
                    ++count;
                }
            }
            if (j < old.count)
                items[count++] = old.items[j];
        }
        *data[i] = *v;
        data[i]->as.handler.body = (nmf_ast_block_t){.items = items, .count = count};
    }
    *out = (nmf_ast_items_t){.data = data, .count = input.count};
    return true;
}
