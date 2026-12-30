/* Rename the records of an anchored tree, and every reference to the name
 * of what it named, so that it asserts the same base: to the names an edited
 * source gave the same saved objects, or to names a caller proposes. */
#include "ast.h"
#include "literal.h"

#include <stdlib.h>
#include <string.h>

/* A saved object's name in the edited source. */
typedef struct named {
    uint32_t identity;
    nmf_text_t name;
} named_t;

typedef struct scope scope_t;
/* Which of two records given one name keeps it: a name the caller gives
 * over the tree's own, and the tree's own over one the caller proposes. */
typedef enum rank { RANK_PROPOSED, RANK_OWN, RANK_GIVEN } rank_t;

typedef struct binding {
    nmf_text_t name;          /* As written in the tree, then as renamed. */
    nmf_ast_record_t *record; /* NULL for a root. */
    const scope_t *inner;
    bool twice;
    bool global; /* A reference no scope declares it for names it. */
    rank_t rank;
} binding_t;
struct scope {
    const scope_t *parent;
    binding_t *bindings;
    size_t count;
};

/* One name of a reference that names a binding: the path's own name, a
 * member after it, or a link end written as a quoted name. */
typedef struct use {
    nmf_text_t *text;
    const binding_t *binding;
    nmf_ast_expr_t *quoted; /* A link end written as a string, else NULL. */
} use_t;

typedef struct renaming {
    scope_t **scopes;
    size_t scope_count;
    const binding_t **all; /* Every binding, by name. */
    size_t all_count;
    use_t *uses;
    size_t use_count, use_capacity;
    bool failed;
} renaming_t;

static bool same_text(nmf_text_t a, nmf_text_t b)
{
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}

/* The saved object a record is: its anchor, a named link's file ID or a raw
 * record's saved file ID. Zero for one the check matches by place alone, and
 * for a graph's own raw record, which repeats the graph's file ID. */
static uint32_t identity_of(const nmf_ast_record_t *record)
{
    static const char self[] = "self";
    if (same_text(record->object.text, (nmf_text_t){self, sizeof self - 1}))
        return 0;
    if (record->file_id)
        return record->file_id;
    const nmf_ast_item_t *item = record->item;
    if (item && item->kind == NMF_ITEM_CONNECT && item->as.connect.name.text.size)
        return item->as.connect.file_id;
    if (record->data) {
        const nmf_ast_value_t *id = nmf_ast_record_field(record->data, "file_id");
        if (id && id->kind == NMF_VALUE_UNSIGNED && id->as.unsigned_integer <= UINT32_MAX)
            return (uint32_t)id->as.unsigned_integer;
    }
    return 0;
}

static const nmf_ast_record_t *root_records(const nmf_ast_root_t *root, size_t *count)
{
    if (root->kind == NMF_ROOT_EXACT_SCRIPT) {
        *count = root->as.script.record_count;
        return root->as.script.records;
    }
    if (root->kind == NMF_ROOT_EXACT_DOCUMENT) {
        *count = root->as.document.record_count;
        return root->as.document.records;
    }
    *count = 0;
    return NULL;
}

static nmf_ast_record_t *graph_records(const nmf_ast_record_t *record, size_t *count)
{
    const nmf_ast_item_t *item = record->item;
    if (!item || item->kind != NMF_ITEM_GRAPH) {
        *count = 0;
        return NULL;
    }
    *count = item->as.graph.record_count;
    return item->as.graph.records;
}

static int named_order(const void *a, const void *b)
{
    const uint32_t x = ((const named_t *)a)->identity, y = ((const named_t *)b)->identity;
    return (x > y) - (x < y);
}

static scope_t *open_scope(renaming_t *r, const scope_t *parent, size_t capacity)
{
    scope_t **scopes = realloc(r->scopes, (r->scope_count + 1) * sizeof(*scopes));
    scope_t *scope = calloc(1, sizeof(*scope));
    binding_t *bindings = capacity ? calloc(capacity, sizeof(*bindings)) : NULL;
    if (scopes)
        r->scopes = scopes;
    if (!scopes || !scope || (capacity && !bindings)) {
        free(scope);
        free(bindings);
        r->failed = true;
        return NULL;
    }
    *scope = (scope_t){parent, bindings, 0};
    r->scopes[r->scope_count++] = scope;
    return scope;
}

static binding_t *bind(scope_t *scope, nmf_text_t name, nmf_ast_record_t *record)
{
    if (!scope || !name.size)
        return NULL;
    for (size_t i = 0; i < scope->count; i++)
        if (same_text(scope->bindings[i].name, name)) {
            scope->bindings[i].twice = true;
            return NULL;
        }
    binding_t *binding = &scope->bindings[scope->count++];
    *binding = (binding_t){.name = name, .record = record};
    return binding;
}

static void open_records(renaming_t *r, const scope_t *parent, nmf_ast_record_t *records, size_t count,
                         const scope_t **out)
{
    scope_t *scope = open_scope(r, parent, count);
    *out = scope;
    if (!scope)
        return;
    for (size_t i = 0; i < count; i++) {
        binding_t *binding = bind(scope, records[i].symbol.text, &records[i]);
        size_t inner = 0;
        nmf_ast_record_t *nested = graph_records(&records[i], &inner);
        if (!nested)
            continue;
        const scope_t *opened = NULL;
        open_records(r, scope, nested, inner, &opened);
        if (binding)
            binding->inner = opened;
    }
}

static const binding_t *find(const scope_t *scope, nmf_text_t name, bool outward)
{
    for (; scope; scope = outward ? scope->parent : NULL)
        for (size_t i = 0; i < scope->count; i++)
            if (same_text(scope->bindings[i].name, name))
                return &scope->bindings[i];
    return NULL;
}

static int binding_order(const void *a, const void *b)
{
    const nmf_text_t x = (*(const binding_t *const *)a)->name, y = (*(const binding_t *const *)b)->name;
    const int c = memcmp(x.data, y.data, x.size < y.size ? x.size : y.size);
    return c ? c : (x.size > y.size) - (x.size < y.size);
}

static void index_bindings(renaming_t *r)
{
    free(r->all);
    size_t count = 0;
    for (size_t i = 0; i < r->scope_count; i++)
        count += r->scopes[i]->count;
    r->all = count ? malloc(count * sizeof(*r->all)) : NULL;
    r->all_count = 0;
    if (count && !r->all) {
        r->failed = true;
        return;
    }
    for (size_t i = 0; i < r->scope_count; i++)
        for (size_t k = 0; k < r->scopes[i]->count; k++)
            r->all[r->all_count++] = &r->scopes[i]->bindings[k];
    if (r->all_count > 1)
        qsort(r->all, r->all_count, sizeof(*r->all), binding_order);
}

/* As the check reads a name no scope out from it declares: the one binding
 * of it anywhere. */
static const binding_t *declared_once(const renaming_t *r, nmf_text_t name)
{
    size_t low = 0, high = r->all_count;
    const binding_t key = {.name = name}, *probe = &key;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        if (binding_order(&r->all[mid], &probe) < 0)
            low = mid + 1;
        else
            high = mid;
    }
    if (low == r->all_count || !same_text(r->all[low]->name, name))
        return NULL;
    if (low + 1 < r->all_count && same_text(r->all[low + 1]->name, name))
        return NULL;
    return r->all[low];
}

static void add_use(renaming_t *r, nmf_text_t *text, const binding_t *binding, nmf_ast_expr_t *quoted)
{
    if (r->use_count == r->use_capacity) {
        size_t grown = r->use_capacity ? 2 * r->use_capacity : 256;
        use_t *uses = realloc(r->uses, grown * sizeof(*uses));
        if (!uses) {
            r->failed = true;
            return;
        }
        r->uses = uses;
        r->use_capacity = grown;
    }
    r->uses[r->use_count++] = (use_t){text, binding, quoted};
}

/* Each leading name of a reference that names a binding, as compare.c
 * resolves them, as a use. */
static void resolve(renaming_t *r, const scope_t *scope, nmf_text_t *name, nmf_ast_postfix_t *postfix,
                    size_t count, nmf_ast_expr_t *quoted)
{
    const binding_t *binding = find(scope, *name, true);
    if (!binding) {
        binding = declared_once(r, *name);
        if (binding)
            ((binding_t *)binding)->global = true;
    }
    if (!binding || binding->twice)
        return;
    add_use(r, name, binding, quoted);
    for (size_t i = 0; i < count && binding->inner; i++) {
        if (postfix[i].kind != NMF_POSTFIX_MEMBER)
            break;
        const binding_t *member = find(binding->inner, postfix[i].as.member.text, false);
        if (!member || member->twice)
            break;
        binding = member;
        add_use(r, &postfix[i].as.member.text, binding, NULL);
    }
}

static void walk_expr(renaming_t *r, const scope_t *scope, nmf_ast_expr_t *e, bool endpoint);

static void walk_arguments(renaming_t *r, const scope_t *scope, nmf_ast_arguments_t *arguments)
{
    for (size_t i = 0; i < arguments->count; i++) {
        walk_expr(r, scope, arguments->items[i].key, false);
        walk_expr(r, scope, arguments->items[i].value, false);
    }
}

static void walk_expr(renaming_t *r, const scope_t *scope, nmf_ast_expr_t *e, bool endpoint)
{
    if (!e)
        return;
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        if (endpoint && e->as.value && e->as.value->kind == NMF_VALUE_STRING)
            resolve(r, scope, &e->as.value->as.text, NULL, 0, e);
        return;
    case NMF_EXPR_LIST:
        for (size_t i = 0; i < e->as.list.count; i++)
            walk_expr(r, scope, e->as.list.items[i], endpoint);
        return;
    case NMF_EXPR_UNARY:
        walk_expr(r, scope, e->as.unary.operand, false);
        return;
    case NMF_EXPR_BINARY:
        walk_expr(r, scope, e->as.binary.left, false);
        walk_expr(r, scope, e->as.binary.right, false);
        return;
    case NMF_EXPR_CONDITIONAL:
        walk_expr(r, scope, e->as.conditional.condition, false);
        walk_expr(r, scope, e->as.conditional.then, false);
        walk_expr(r, scope, e->as.conditional.otherwise, false);
        return;
    case NMF_EXPR_PATH:
        if (e->as.path.base)
            walk_expr(r, scope, e->as.path.base, false);
        else {
            const scope_t *start = scope;
            if (e->saved_anchor)
                while (start && start->parent)
                    start = start->parent;
            resolve(r, start, &e->as.path.name.text, e->as.path.postfix, e->as.path.count, NULL);
        }
        for (size_t i = 0; i < e->as.path.count; i++) {
            nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            if (step->kind == NMF_POSTFIX_CALL)
                walk_arguments(r, scope, &step->as.call);
            else if (step->kind == NMF_POSTFIX_INDEX)
                walk_expr(r, scope, step->as.index, false);
            else if (step->kind == NMF_POSTFIX_PORT)
                walk_expr(r, scope, step->as.port.index, false);
        }
        return;
    }
}

static void walk_item(renaming_t *r, const scope_t *scope, nmf_ast_item_t *item);

static void walk_block(renaming_t *r, const scope_t *scope, nmf_ast_block_t *block)
{
    for (size_t i = 0; i < block->count; i++) {
        nmf_ast_stmt_t *s = block->items[i];
        if (!s)
            continue;
        switch (s->kind) {
        case NMF_STMT_LET:
            walk_expr(r, scope, s->as.let.value, false);
            break;
        case NMF_STMT_ASSIGN:
            walk_expr(r, scope, s->as.assign.place, false);
            walk_expr(r, scope, s->as.assign.value, false);
            walk_expr(r, scope, s->as.assign.via, false);
            break;
        case NMF_STMT_IF:
            walk_expr(r, scope, s->as.branch.condition, false);
            walk_expr(r, scope, s->as.branch.via, false);
            walk_block(r, scope, &s->as.branch.then);
            walk_block(r, scope, &s->as.branch.otherwise);
            break;
        case NMF_STMT_IF_LET:
            walk_expr(r, scope, s->as.if_let.value, false);
            walk_block(r, scope, &s->as.if_let.then);
            walk_block(r, scope, &s->as.if_let.otherwise);
            break;
        case NMF_STMT_UPDATE:
            walk_block(r, scope, &s->as.update);
            break;
        case NMF_STMT_CASE:
            walk_expr(r, scope, s->as.select.value, false);
            walk_expr(r, scope, s->as.select.via, false);
            for (size_t j = 0; j < s->as.select.arm_count; j++) {
                for (size_t k = 0; k < s->as.select.arms[j].label_count; k++)
                    walk_expr(r, scope, s->as.select.arms[j].labels[k], false);
                walk_block(r, scope, &s->as.select.arms[j].body);
            }
            walk_block(r, scope, &s->as.select.fallback);
            break;
        case NMF_STMT_FOR:
            walk_expr(r, scope, s->as.loop.range.start, false);
            walk_expr(r, scope, s->as.loop.range.end, false);
            walk_expr(r, scope, s->as.loop.range.step, false);
            walk_block(r, scope, &s->as.loop.body);
            break;
        case NMF_STMT_EMIT:
            walk_expr(r, scope, s->as.emit, true);
            break;
        case NMF_STMT_CALL:
            walk_expr(r, scope, s->as.call, false);
            break;
        case NMF_STMT_AFTER:
            walk_arguments(r, scope, &s->as.after.arguments);
            break;
        default:
            break;
        }
        for (size_t j = 0; j < s->then_count; j++) {
            walk_expr(r, scope, s->thens[j].port, false);
            walk_block(r, scope, &s->thens[j].body);
        }
    }
}

static void walk_item(renaming_t *r, const scope_t *scope, nmf_ast_item_t *item)
{
    if (!item)
        return;
    switch (item->kind) {
    case NMF_ITEM_CONNECT:
        walk_expr(r, scope, item->as.connect.from, true);
        walk_expr(r, scope, item->as.connect.to, true);
        return;
    case NMF_ITEM_PORT:
        walk_expr(r, scope, item->as.port.value, false);
        walk_expr(r, scope, item->as.port.destination, false);
        walk_expr(r, scope, item->as.port.override_index, false);
        return;
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST:
        walk_expr(r, scope, item->as.variable.value, false);
        return;
    case NMF_ITEM_WIRE:
        walk_expr(r, scope, item->as.wire.value, false);
        return;
    case NMF_ITEM_EXPOSE:
        walk_expr(r, scope, item->as.expose.parameter, false);
        walk_expr(r, scope, item->as.expose.binding, false);
        return;
    case NMF_ITEM_GRAPH:
        walk_arguments(r, scope, &item->as.graph.arguments);
        return;
    case NMF_ITEM_OPERATION:
        for (size_t i = 0; i < item->as.operation.bindings.count; ++i)
            walk_item(r, scope, item->as.operation.bindings.data[i]);
        return;
    case NMF_ITEM_NODE:
        walk_arguments(r, scope, &item->as.node.arguments);
        walk_expr(r, scope, item->as.node.destination, false);
        for (size_t i = 0; i < item->as.node.body.count; i++)
            walk_item(r, scope, item->as.node.body.data[i]);
        return;
    case NMF_ITEM_ACTIVATION:
    case NMF_ITEM_FLOW: {
        walk_expr(r, scope, item->as.flow.source, true);
        const nmf_ast_route_t *path;
        for (size_t i = 0; (path = nmf_ast_flow_route(item, i)); ++i)
            for (size_t j = 0; j < path->count; ++j)
                walk_expr(r, scope, path->steps[j], true);
        return;
    }
    case NMF_ITEM_HANDLER:
        walk_expr(r, scope, item->as.handler.event, true);
        walk_block(r, scope, &item->as.handler.body);
        return;
    case NMF_ITEM_TIMER:
        walk_block(r, scope, &item->as.timer.body);
        return;
    case NMF_ITEM_ENTER:
    case NMF_ITEM_EXIT:
        walk_block(r, scope, &item->as.body);
        return;
    case NMF_ITEM_FSM:
        for (size_t i = 0; i < item->as.fsm.items.count; i++)
            walk_item(r, scope, item->as.fsm.items.data[i]);
        return;
    case NMF_ITEM_STATE:
        for (size_t i = 0; i < item->as.graph.items.count; i++)
            walk_item(r, scope, item->as.graph.items.data[i]);
        return;
    default:
        return;
    }
}

static void walk_records(renaming_t *r, const scope_t *scope, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        nmf_ast_record_t *record = &records[i];
        for (size_t k = 0; k < record->pin_value_count; k++)
            walk_expr(r, scope, record->pin_values[k].value, false);
        if (record->item && record->item->kind == NMF_ITEM_GRAPH) {
            const scope_t *inner = NULL;
            for (size_t k = 0; k < scope->count && !inner; k++)
                if (scope->bindings[k].record == record)
                    inner = scope->bindings[k].inner;
            if (inner) {
                size_t nested_count = 0;
                nmf_ast_record_t *nested = graph_records(record, &nested_count);
                walk_records(r, inner, nested, nested_count);
            }
            continue;
        }
        walk_item(r, scope, record->item);
    }
}

/* The name a record's item declares, which the record's symbol repeats. */
static nmf_ast_name_t *declared_name(nmf_ast_item_t *item)
{
    if (!item)
        return NULL;
    switch (item->kind) {
    case NMF_ITEM_PORT: return &item->as.port.name;
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST: return &item->as.variable.name;
    case NMF_ITEM_WIRE: return &item->as.wire.name;
    case NMF_ITEM_NODE: return &item->as.node.name;
    case NMF_ITEM_GRAPH: return &item->as.graph.name;
    case NMF_ITEM_CONNECT: return &item->as.connect.name;
    case NMF_ITEM_EXPOSE: return &item->as.expose.name;
    case NMF_ITEM_OPERATION: return &item->as.operation.name;
    case NMF_ITEM_PULSE: return &item->as.pulse;
    case NMF_ITEM_HANDLER: return &item->as.handler.name;
    case NMF_ITEM_TIMER: return &item->as.timer.name;
    case NMF_ITEM_FSM: return &item->as.fsm.name;
    case NMF_ITEM_STATE: return &item->as.graph.name;
    default: return NULL;
    }
}

/* `name` with the lowest number from 2 after it that no binding of `scope`
 * and no other binding of the file has. */
static bool encloses(const scope_t *outer, const scope_t *inner)
{
    for (; inner; inner = inner->parent)
        if (inner == outer)
            return true;
    return false;
}

/* Whether a name is one a record of `scope` may take: no record of the
 * scope, of one around it or of one inside it has it, and no reference
 * another script makes by the bare name names it. So copies of one graph
 * number their names alike. A record another script names by its bare
 * name (`global`) needs a name no other record of the file has. */
static bool name_taken(const renaming_t *r, const scope_t *scope, nmf_text_t candidate, bool global)
{
    if (find(scope, candidate, true))
        return true;
    for (size_t i = 0; global && i < r->all_count; i++)
        if (same_text(r->all[i]->name, candidate))
            return true;
    for (size_t i = 0; i < r->scope_count; i++)
        if (r->scopes[i] != scope && encloses(scope, r->scopes[i]) && find(r->scopes[i], candidate, false))
            return true;
    for (size_t i = 0; i < r->all_count; i++)
        if (r->all[i]->global && same_text(r->all[i]->name, candidate))
            return true;
    return false;
}

static nmf_text_t free_name(renaming_t *r, nmf_ast_t *tree, const scope_t *scope, nmf_text_t name, bool global)
{
    for (unsigned n = 2;; n++) {
        nmf_buffer_t spelled = {0};
        nmf_printf(&spelled, "%.*s_%u", (int)name.size, name.data, n);
        if (spelled.failed) {
            free(spelled.data);
            r->failed = true;
            return name;
        }
        const nmf_text_t candidate = {spelled.data, spelled.size};
        if (!name_taken(r, scope, candidate, global)) {
            const nmf_text_t kept = nmf_arena_text(&tree->arena, spelled.data, spelled.size);
            free(spelled.data);
            if (!kept.data)
                r->failed = true;
            return kept.data ? kept : name;
        }
        free(spelled.data);
    }
}

static void release(renaming_t *r)
{
    for (size_t i = 0; i < r->scope_count; i++) {
        free(r->scopes[i]->bindings);
        free(r->scopes[i]);
    }
    free(r->scopes);
    free(r->all);
    free(r->uses);
}

nmf_status_t nmf_ast_rename(nmf_ast_t *tree, nmf_ast_propose_name_fn propose, void *context, size_t *renamed,
                           nmf_buffer_t *problems)
{
    renaming_t r = {0};
    if (renamed)
        *renamed = 0;

    /* The tree's scopes, as compare.c opens the base's. */
    scope_t *file = open_scope(&r, NULL, tree->root_count);
    const scope_t **roots = tree->root_count ? calloc(tree->root_count, sizeof(*roots)) : NULL;
    if (tree->root_count && !roots)
        r.failed = true;
    for (size_t i = 0; file && roots && i < tree->root_count; i++) {
        binding_t *binding = bind(file, tree->roots[i]->name.text, NULL);
        size_t count = 0;
        nmf_ast_record_t *records = (nmf_ast_record_t *)root_records(tree->roots[i], &count);
        if (!records)
            continue;
        open_records(&r, file, records, count, &roots[i]);
        if (binding)
            binding->inner = roots[i];
    }
    index_bindings(&r);

    /* Every name of every reference, read before anything is renamed. */
    for (size_t i = 0; !r.failed && i < tree->root_count; i++) {
        size_t count = 0;
        nmf_ast_record_t *records = (nmf_ast_record_t *)root_records(tree->roots[i], &count);
        if (records && roots[i])
            walk_records(&r, roots[i], records, count);
    }

    /* The names the caller gives or proposes. */
    for (size_t i = 0; !r.failed && i < r.scope_count; i++)
        for (size_t k = 0; k < r.scopes[i]->count; k++) {
            binding_t *binding = &r.scopes[i]->bindings[k];
            binding->rank = RANK_OWN;
            if (!binding->record || binding->twice)
                continue;
            bool given = false;
            const nmf_text_t name = propose(binding->record, identity_of(binding->record), context, &given);
            if (!name.size || same_text(name, binding->name))
                continue;
            if (nmf_literal_word(name) && nmf_reserved_word(name.data, name.size))
                continue;
            binding->name = name;
            binding->rank = given ? RANK_GIVEN : RANK_PROPOSED;
        }
    index_bindings(&r);
    /* Of two records of one scope given one name, the one that ranks lower,
     * or the later of two that rank the same, takes the next free number
     * after it. A proposed name must also avoid shadowing enclosing or inner
     * scopes, and any global binding must stay unique in the file. */
    for (size_t i = 0; !r.failed && i < r.scope_count; i++)
        for (size_t k = 0; k < r.scopes[i]->count; k++) {
            binding_t *moved = &r.scopes[i]->bindings[k];
            if (!moved->record)
                continue;
            bool clash = false;
            for (size_t j = 0; j < r.scopes[i]->count && !clash; j++) {
                const binding_t *other = &r.scopes[i]->bindings[j];
                clash = j != k && same_text(other->name, moved->name) &&
                        (other->rank > moved->rank || (other->rank == moved->rank && j < k));
            }
            for (size_t j = 0; !clash && j < r.all_count; j++) {
                const binding_t *other = r.all[j];
                if (other == moved || !(other->global || moved->global) || !same_text(other->name, moved->name))
                    continue;
                clash = moved->rank == RANK_PROPOSED || other->rank > moved->rank ||
                        (other->rank == moved->rank && other < moved);
            }
            if (!clash && moved->rank == RANK_PROPOSED) {
                if (find(r.scopes[i]->parent, moved->name, true))
                    clash = true;
                for (size_t s = 0; !clash && s < r.scope_count; s++)
                    if (r.scopes[s] != r.scopes[i] && encloses(r.scopes[i], r.scopes[s]) &&
                        find(r.scopes[s], moved->name, false))
                        clash = true;
            }
            if (!clash)
                continue;
            const nmf_text_t before = moved->name;
            moved->name = free_name(&r, tree, r.scopes[i], before, moved->global);
            if (problems && moved->rank != RANK_PROPOSED)
                nmf_printf(problems, "%.*s is now %.*s\n", (int)before.size, before.data, (int)moved->name.size,
                           moved->name.data);
        }
    index_bindings(&r);
    size_t changed = 0;
    for (size_t i = 0; i < r.scope_count; i++)
        for (size_t k = 0; k < r.scopes[i]->count; k++) {
            const binding_t *binding = &r.scopes[i]->bindings[k];
            changed += binding->record && !same_text(binding->name, binding->record->symbol.text);
        }

    /* Every reference must still name what it named, under the new names. */
    use_t *before = r.uses;
    const size_t before_count = r.use_count;
    nmf_text_t *names = before_count ? malloc(before_count * sizeof(*names)) : NULL;
    if (before_count && !names)
        r.failed = true;
    size_t saved_count = 0;
    for (size_t i = 0; !r.failed && i < before_count; i++) {
        names[i] = *before[i].text;
        *before[i].text = before[i].binding->name;
        saved_count++;
    }
    r.uses = NULL;
    r.use_count = r.use_capacity = 0;
    for (size_t i = 0; !r.failed && i < tree->root_count; i++) {
        size_t count = 0;
        nmf_ast_record_t *records = (nmf_ast_record_t *)root_records(tree->roots[i], &count);
        if (records && roots[i])
            walk_records(&r, roots[i], records, count);
    }
    bool same = !r.failed && r.use_count == before_count;
    size_t differing = 0;
    for (size_t i = 0; same && i < before_count; i++) {
        same = r.uses[i].binding == before[i].binding;
        differing = i;
    }
    if (!same) {
        /* Put the references back and keep the tree's own names. */
        for (size_t i = 0; names && i < saved_count; i++)
            *before[i].text = names[i];
        if (problems && !r.failed && r.use_count == before_count)
            nmf_printf(problems, "the new names would make a reference to %.*s name %.*s\n",
                       (int)before[differing].binding->name.size, before[differing].binding->name.data,
                       r.uses[differing].binding ? (int)r.uses[differing].binding->name.size : 7,
                       r.uses[differing].binding ? r.uses[differing].binding->name.data : "nothing");
        else if (problems && !r.failed)
            nmf_printf(problems, "the new names would make a reference name something else\n");
    } else {
        if (renamed)
            *renamed = changed;
        /* A link end written as a string reads as a name where it can. */
        for (size_t i = 0; i < before_count; i++) {
            nmf_ast_expr_t *end = before[i].quoted;
            const nmf_text_t name = *before[i].text;
            if (!end || same_text(name, names[i]) || !nmf_literal_plain_name(name))
                continue;
            end->kind = NMF_EXPR_PATH;
            memset(&end->as.path, 0, sizeof end->as.path);
            end->as.path.name.text = name;
        }
        for (size_t i = 0; i < r.scope_count; i++)
            for (size_t k = 0; k < r.scopes[i]->count; k++) {
                binding_t *binding = &r.scopes[i]->bindings[k];
                if (!binding->record || same_text(binding->name, binding->record->symbol.text))
                    continue;
                binding->record->symbol.text = binding->name;
                binding->record->symbol.quoted = false;
                nmf_ast_name_t *declared = declared_name(binding->record->item);
                if (declared) {
                    declared->text = binding->name;
                    declared->quoted = false;
                }
            }
    }
    free(names);
    free(before);
    free(roots);
    const bool failed = r.failed;
    release(&r);
    return failed ? NMF_OUT_OF_MEMORY : same ? NMF_OK : NMF_INVALID_SOURCE;
}

/* The names an edited source gives saved objects, by identity, sorted. */
typedef struct edited_names {
    named_t *names;
    size_t count, capacity;
    bool failed;
} edited_names_t;

static void add_name(edited_names_t *e, uint32_t identity, nmf_text_t name)
{
    if (!identity || !name.size)
        return;
    if (e->count == e->capacity) {
        size_t grown = e->capacity ? 2 * e->capacity : 64;
        named_t *names = realloc(e->names, grown * sizeof(*names));
        if (!names) {
            e->failed = true;
            return;
        }
        e->names = names;
        e->capacity = grown;
    }
    e->names[e->count++] = (named_t){identity, name};
}

static void collect_names(edited_names_t *e, const nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        add_name(e, identity_of(&records[i]), records[i].symbol.text);
        size_t inner = 0;
        const nmf_ast_record_t *nested = graph_records(&records[i], &inner);
        collect_names(e, nested, inner);
    }
}

/* A name without the number a decompile puts after a name it has given
 * already. */
static nmf_text_t without_number(nmf_text_t name)
{
    size_t end = name.size;
    while (end && name.data[end - 1] >= '0' && name.data[end - 1] <= '9')
        end--;
    if (end < name.size && end > 1 && name.data[end - 1] == '_')
        name.size = end - 1;
    return name;
}

/* Whether a name is one a decompile gives by itself: o_N, or the name it
 * gives the record now with another number after it. */
static bool generated(const nmf_ast_record_t *record, nmf_text_t name)
{
    if (name.size > 2 && name.data[0] == 'o' && name.data[1] == '_') {
        size_t i = 2;
        while (i < name.size && name.data[i] >= '0' && name.data[i] <= '9')
            i++;
        if (i == name.size)
            return true;
    }
    return same_text(without_number(name), without_number(record->symbol.text));
}

/* The name the edited source gives a saved object; an empty text when it
 * names it nowhere, in two ways, or only as a decompile would. */
static nmf_text_t name_for(const nmf_ast_record_t *record, uint32_t identity, void *context, bool *given)
{
    const edited_names_t *e = context;
    *given = true;
    size_t low = 0, high = e->count;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        if (e->names[mid].identity < identity)
            low = mid + 1;
        else
            high = mid;
    }
    if (!identity || low == e->count || e->names[low].identity != identity)
        return (nmf_text_t){0};
    for (size_t i = low + 1; i < e->count && e->names[i].identity == identity; i++)
        if (!same_text(e->names[i].name, e->names[low].name))
            return (nmf_text_t){0};
    if (generated(record, e->names[low].name))
        return (nmf_text_t){0};
    return e->names[low].name;
}

nmf_status_t nmf_ast_rename_from(nmf_ast_t *tree, const nmf_ast_t *edited, size_t *renamed, nmf_buffer_t *problems)
{
    edited_names_t e = {0};
    for (size_t i = 0; i < edited->root_count; i++) {
        size_t count = 0;
        const nmf_ast_record_t *records = root_records(edited->roots[i], &count);
        collect_names(&e, records, count);
    }
    if (e.count > 1)
        qsort(e.names, e.count, sizeof(*e.names), named_order);
    const nmf_status_t status =
        e.failed ? NMF_OUT_OF_MEMORY : nmf_ast_rename(tree, name_for, &e, renamed, problems);
    free(e.names);
    return status;
}
