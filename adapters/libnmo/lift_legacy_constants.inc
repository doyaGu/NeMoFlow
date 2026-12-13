/* Strict comparison of existing events.v13 assertions only. The historical
 * spelling is part of the assertion, even for two equivalent expressions.
 * Never use this projection when decompiling a file. */
/* Two folded results of one local can be expressed as a magnitude and a
 * sign test. Choose the signed literal from both saved values. This is an
 * equivalent expression, not evidence of the original arithmetic. */
static bool bind_signed_value(nmf_arena_t *a, const char *text, nmf_ast_items_t input,
                              slot_site_t number, slot_site_t flag, nmf_ast_items_t *out)
{
    if (number.owner != flag.owner || number.at >= flag.at)
        return false;
    nmf_ast_block_t body = input.data[number.owner]->as.handler.body;
    if (flag.at >= body.count || body.items[flag.at]->kind != NMF_STMT_UPDATE)
        return false;
    nmf_ast_stmt_t *s = body.items[number.at];
    int32_t magnitude;
    if (s->kind != NMF_STMT_ASSIGN || !range_constant(s->as.assign.value, &magnitude) || magnitude <= 0)
        return false;
    nmf_ast_block_t stores = body.items[flag.at]->as.update;
    for (size_t i = 0; i < stores.count; ++i) {
        const nmf_ast_stmt_t *v = stores.items[i];
        if (v->kind != NMF_STMT_ASSIGN || v->as.assign.value->kind != NMF_EXPR_VALUE ||
            v->as.assign.value->as.value->kind != NMF_VALUE_BOOL)
            continue;
        nmf_ast_block_t *block = copy_handler(a, input, number.owner, number.at, 1, out);
        nmf_ast_stmt_t *amount = copy_part(a, s, sizeof(*amount));
        nmf_ast_stmt_t *update = copy_part(a, body.items[flag.at], sizeof(*update));
        nmf_ast_stmt_t *sign = copy_part(a, v, sizeof(*sign));
        nmf_ast_stmt_t **list = copy_part(a, stores.items, stores.count * sizeof(*list));
        nmf_ast_expr_t *direction = nmf_arena_alloc(a, sizeof(*direction));
        if (!block || !amount || !update || !sign || !list || !direction)
            return false;
        int32_t value = v->as.assign.value->as.value->as.boolean ? -magnitude : magnitude;
        nmf_ast_expr_t *ref = bind_literal(a, text, "signed_value", range_number(a, value),
                                           &block->items[number.at]);
        nmf_ast_expr_t *negative = combine(a, "<", ref, range_number(a, 0));
        *direction = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
            .as.conditional = {.condition = negative, .then = range_number(a, -1), .otherwise = range_number(a, 1)}};
        amount->as.assign.value = combine(a, "*", ref, direction);
        sign->as.assign.value = negative;
        list[i] = sign;
        update->as.update.items = list;
        block->items[number.at + 1] = amount;
        block->items[flag.at + 1] = update;
        return !a->failed;
    }
    return false;
}

/* Candidate arithmetic must come from writes to the same destination,
 * including those nested under a case or a guard. Never borrow a read
 * from another path. Keep the operands as literals. */
typedef struct {
    const nmf_ast_stmt_t *target;
    int32_t values[EVENT_PORTS];
    size_t count;
} store_constants_t;

static bool collect_store_constant(const nmf_ast_stmt_t *s, void *user)
{
    store_constants_t *set = user;
    int32_t value;
    if (s == set->target || s->kind != NMF_STMT_ASSIGN || s->as.assign.compound ||
        !nmf_text_equal(s->as.assign.name.text, set->target->as.assign.name.text) ||
        !range_constant(s->as.assign.value, &value))
        return false;
    for (size_t i = 0; i < set->count; ++i)
        if (set->values[i] == value)
            return false;
    set->values[set->count++] = value;
    return set->count == EVENT_PORTS;
}

/* A difference and the integer midpoint of two bounds are common
 * one- and two-operation expressions. Check both the value and every
 * intermediate in a wider type before offering a checked int expression. */
static nmf_ast_expr_t *folded_integer(nmf_arena_t *a, nmf_ast_block_t body,
                                      const nmf_ast_stmt_t *store, unsigned operations)
{
    int32_t value;
    if (store->kind != NMF_STMT_ASSIGN || store->as.assign.compound ||
        !range_constant(store->as.assign.value, &value))
        return NULL;
    store_constants_t set = {.target = store};
    nmf_ast_search_t search = {.statement = collect_store_constant, .user = &set};
    nmf_ast_search_block(&search, body);
    for (size_t i = 0; i < set.count; ++i) {
        int32_t x = set.values[i];
        if (operations == 1) {
            for (size_t j = 0; j < set.count; ++j) {
                int32_t y = set.values[j];
                if (i != j && y && (int64_t)x - y == value)
                    return combine(a, "-", range_number(a, x), range_number(a, y));
            }
        } else if (operations == 2) {
            int64_t sum = (int64_t)x + value;
            if (x == value || sum / 2 != value)
                continue;
            nmf_ast_expr_t *left = range_number(a, x), *right = range_number(a, value);
            if (sum >= INT32_MIN && sum <= INT32_MAX)
                return combine(a, "/", combine(a, "+", left, right), range_number(a, 2));
            /* Adjacent endpoints round toward zero. Select their minimum
             * on the positive side and maximum on the negative side when
             * forming the sum would fault in the source language. */
            nmf_ast_expr_t *choice = nmf_arena_alloc(a, sizeof(*choice));
            if (!choice)
                return NULL;
            *choice = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
                .as.conditional = {.condition = combine(a, sum > 0 ? "<" : ">", left, right),
                                   .then = left, .otherwise = right}};
            return choice;
        }
    }
    return NULL;
}

static bool recover_integer_stores(nmf_arena_t *a, nmf_ast_items_t input, const slot_plan_t *plan,
                                   const slot_site_t *sites, nmf_ast_items_t *out)
{
    /* Always inspect the unmodified stores, even when several constants
     * in the same handler depend on the same pair of saved values. */
    size_t owner = sites[0].owner;
    nmf_ast_block_t body = input.data[owner]->as.handler.body;
    nmf_ast_block_t *block = copy_handler(a, input, owner, 0, 0, out);
    if (!block)
        return false;
    for (size_t i = 0; i < plan->count; ++i) {
        size_t at = sites[i].at;
        if (sites[i].local || sites[i].owner != owner || at >= body.count || block->items[at] != body.items[at])
            return false;
        const nmf_ast_stmt_t *s = body.items[at];
        nmf_ast_expr_t *rhs = folded_integer(a, body, s, plan->gaps[i].count);
        if (!rhs)
            return false;
        block->items[at] = copy_part(a, s, sizeof(*s));
        if (!block->items[at])
            return false;
        block->items[at]->as.assign.value = rhs;
    }
    return !a->failed;
}

/* A short-circuit gate followed by inversion of the tested bit can
 * express the gate enable and toggle count as ordinary local inputs.
 * One toggle is the canonical odd count. Both arms of the selection
 * read the same bit, and only the selected arm is evaluated. */
static bool recover_toggle(nmf_arena_t *a, const char *text, nmf_ast_items_t input,
                           slot_site_t local, slot_site_t temporary, nmf_ast_items_t *out)
{
    if (temporary.local || local.owner != temporary.owner || local.at != temporary.at || !local.at)
        return false;
    nmf_ast_block_t body = input.data[local.owner]->as.handler.body;
    const nmf_ast_stmt_t *gate = body.items[local.at - 1], *flip = body.items[local.at];
    if (gate->kind != NMF_STMT_IF || flip->kind != NMF_STMT_ASSIGN || flip->as.assign.compound)
        return false;
    nmf_ast_expr_t *test = gate->as.branch.condition, *rhs = flip->as.assign.value;
    if (test->kind != NMF_EXPR_BINARY || (strcmp(test->as.binary.op, "&&") && strcmp(test->as.binary.op, "||")) ||
        test->as.binary.left->kind != NMF_EXPR_VALUE || test->as.binary.left->as.value->kind != NMF_VALUE_BOOL ||
        rhs->kind != NMF_EXPR_UNARY || rhs->as.unary.op != '!')
        return false;
    nmf_ast_expr_t *bit = rhs->as.unary.operand;
    if (bit->kind != NMF_EXPR_PATH || bit->as.path.count || bit->as.path.base ||
        !nmf_text_equal(bit->as.path.name.text, flip->as.assign.name.text) ||
        !nmf_ast_expr_equal(bit, test->as.binary.right))
        return false;

    size_t at = local.at - 1;
    nmf_ast_block_t *block = copy_handler(a, input, local.owner, at, 2, out);
    nmf_ast_stmt_t *branch = copy_part(a, gate, sizeof(*gate));
    nmf_ast_stmt_t *store = copy_part(a, flip, sizeof(*flip));
    nmf_ast_expr_t *choice = nmf_arena_alloc(a, sizeof(*choice));
    if (!block || !branch || !store || !choice)
        return false;
    nmf_ast_expr_t *enable = bind_literal(a, text, "enabled", test->as.binary.left, &block->items[at]);
    nmf_ast_expr_t *count = bind_literal(a, text, "toggles", range_number(a, 1), &block->items[at + 2]);
    branch->as.branch.condition = combine(a, test->as.binary.op, enable, test->as.binary.right);
    nmf_ast_expr_t *odd = combine(a, "!=", combine(a, "%", count, range_number(a, 2)), range_number(a, 0));
    *choice = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
        .as.conditional = {.condition = odd, .then = rhs, .otherwise = bit}};
    store->as.assign.value = choice;
    block->items[at + 1] = branch;
    block->items[at + 3] = store;
    return !a->failed;
}

static bool legacy_constants(nmf_arena_t *a, const char *text, nmf_ast_items_t input, nmf_ast_items_t printed,
                              const slot_plan_t *plan, nmf_ast_items_t *out)
{
    slot_site_t sites[NMF_SLOT_GAPS_MAX];
    if (!plan->count || !slot_sites(input, printed, plan, sites))
        return false;
    if (!sites[0].local)
        return recover_integer_stores(a, input, plan, sites, out);
    if (plan->count == 2 && plan->gaps[0].count == 2)
        return recover_toggle(a, text, input, sites[0], sites[1], out);
    if (plan->count == 3)
        return !sites[1].local && !sites[2].local && plan->gaps[0].count == 1 &&
               bind_signed_value(a, text, input, sites[2], sites[1], out);
    if (plan->count != 1)
        return false;
    unsigned n = plan->gaps[0].count;
    return (n == 1 && bind_argument(a, text, input, sites[0], out)) ||
           bind_range(a, text, input, sites[0], n, out);
}
