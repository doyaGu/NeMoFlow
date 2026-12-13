/* A folded-away local or expression can leave holes in the compiler's
 * private numbering. Match slot identities by object order, accepting only
 * an increasing injection with gaps. A reference to a slot must use the
 * same mapping everywhere. The serial suffix, class, and all native data
 * (including every object reference) still have to match exactly. */
static bool private_number(const char *name, const char *prefix, unsigned *number, const char **suffix)
{
    size_t n = strlen(prefix);
    if (!name || strncmp(name, prefix, n) || !nmf_ascii_digit((unsigned char)name[n]))
        return false;
    char *end;
    unsigned long index = strtoul(name + n, &end, 10);
    if (index >= EVENT_OBJECTS || *end != '.' || (name[n] == '0' && end != name + n + 1))
        return false;
    *number = (unsigned)index;
    *suffix = end;
    return true;
}

typedef struct {
    unsigned cell, count, saved;
    unsigned lower; /* One past the preceding surviving slot, or zero. */
} slot_gap_t;

typedef struct {
    slot_gap_t gaps[NMF_SLOT_GAPS_MAX];
    size_t count;
} slot_plan_t;

static bool folded_slots(const nmo_object_repository_t *repo, nmo_object_t **fresh,
                         size_t count, const char **names, slot_plan_t *plan)
{
    unsigned slots[EVENT_OBJECTS] = {0};
    for (size_t pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < count; ++i) {
            const nmo_object_t *node = fresh[i];
            if (!node || node->class_id != (pass ? NMO_CID_BEHAVIOR : NMO_CID_PARAMETERLOCAL))
                continue;
            const char *prefix = !pass ? "$flow.cell." :
                role_name(node, "$flow.capture.") ? "$flow.capture." : "$flow.value.";
            unsigned from, to;
            const char *a, *b;
            if (!private_number(node->name, prefix, &from, &a))
                continue;
            const nmo_object_t *original = nmo_object_repository_get_by_index(repo, i);
            if (!original || !private_number(original->name, prefix, &to, &b) || strcmp(a, b))
                return false;
            if (!pass && !slots[from])
                slots[from] = to + 1;
            if (slots[from] != to + 1)
                return false;
            if (names && from != to)
                names[i] = original->name;
        }
    }
    unsigned gap = 0, lower = 0;
    for (unsigned i = 0; i < EVENT_OBJECTS; ++i) {
        if (!slots[i])
            continue;
        if (slots[i] <= i + gap)
            return false;
        unsigned offset = slots[i] - i - 1;
        if (plan && offset > gap) {
            if (plan->count == NMF_SLOT_GAPS_MAX)
                return false;
            plan->gaps[plan->count++] = (slot_gap_t){i, offset - gap, slots[i] - 1, lower};
        }
        gap = offset;
        lower = i + 1;
    }
    return true;
}

static nmf_ast_value_t *slot_array(nmf_arena_t *a, size_t count)
{
    nmf_ast_value_t *list = nmf_arena_alloc(a, sizeof(*list));
    if (!list)
        return NULL;
    list->kind = NMF_VALUE_ARRAY;
    list->as.array.items = nmf_arena_alloc(a, count * sizeof(*list->as.array.items));
    list->as.array.count = count;
    return list->as.array.items ? list : NULL;
}

static bool set_slot_layout(nmf_arena_t *a, nmf_ast_root_t *script, const slot_plan_t *plan)
{
    nmf_ast_attribute_t *attr = nmf_arena_alloc(a, sizeof(*attr));
    nmf_ast_value_t *list = slot_array(a, plan->count);
    if (!attr || !list)
        return false;
    for (size_t i = 0; i < plan->count; ++i) {
        nmf_ast_value_t *pair = slot_array(a, 2);
        if (!pair)
            return false;
        list->as.array.items[i] = pair;
        const unsigned values[] = {plan->gaps[i].cell, plan->gaps[i].count};
        for (size_t j = 0; j < 2; ++j) {
            nmf_ast_value_t *v = nmf_arena_alloc(a, sizeof(*v));
            if (!v)
                return false;
            *v = (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = values[j]};
            pair->as.array.items[j] = v;
        }
    }
    *attr = (nmf_ast_attribute_t){.name = event_name(a, "slot_gaps"), .value = list};
    script->attributes = attr;
    script->attribute_count = 1;
    return !a->failed;
}

/* Locals are allocated in source order before lowering. Temporaries
 * follow in handler order, but statements within a body lower backwards.
 * Use the compiler's own pre-fold step spans to locate each gap, including
 * slots inside an update, without duplicating its allocation rules. */
static bool locate_slot(nmf_ast_items_t printed, const nmf_steps_t *steps, unsigned cell,
                        size_t *item, size_t *statement)
{
    for (size_t i = 0; i < steps->count; ++i) {
        const nmf_step_t *s = &steps->items[i];
        if (s->op != NMF_STEP_CAPTURE || s->as.capture.dst != cell || s->span.begin >= s->span.end)
            continue;
        for (size_t j = 0; j < printed.count; ++j) {
            const nmf_ast_item_t *v = printed.data[j];
            if (v->kind != NMF_ITEM_HANDLER)
                continue;
            nmf_ast_block_t body = v->as.handler.body;
            for (size_t k = 0; k < body.count; ++k) {
                nmf_span_t span = body.items[k]->span;
                if (span.begin <= s->span.begin && s->span.end <= span.end) {
                    *item = j;
                    *statement = k;
                    return true;
                }
            }
        }
    }
    return false;
}

typedef struct {
    size_t owner, at;
    bool local;
} slot_site_t;

static bool slot_sites(nmf_ast_items_t input, nmf_ast_items_t printed, const slot_plan_t *plan,
                       slot_site_t *sites)
{
    if (input.count != printed.count)
        return false;
    nmf_diagnostics_t diagnostics = {.quiet = true};
    nmf_behavior_t *b = nmf_behavior_check(printed, NULL, &diagnostics);
    nmf_diagnostics_release(&diagnostics);
    nmf_steps_t *steps = NULL;
    bool ok = b && nmf_steps_build_native(b, &steps) == NMF_OK;
    for (size_t i = 0; ok && i < plan->count; ++i) {
        slot_site_t *s = sites + i;
        ok = locate_slot(printed, steps, plan->gaps[i].cell, &s->owner, &s->at);
        if (!ok)
            break;
        const nmf_ast_item_t *v = input.data[s->owner], *ref = printed.data[s->owner];
        ok = v->kind == NMF_ITEM_HANDLER && nmf_text_equal(v->as.handler.name.text, ref->as.handler.name.text) &&
             v->as.handler.body.count == ref->as.handler.body.count;
        /* A gap before the first live temporary can be the last lexical
         * binding. Temporary allocations run backwards within each body. */
        s->local = plan->gaps[i].lower <= b->local_slots;
        if (!s->local)
            ++s->at;
    }
    nmf_steps_destroy(steps);
    nmf_behavior_destroy(b);
    return ok;
}
