/* Walking a syntax tree, and what a source uses before it is elaborated. */
#include "ast.h"
#include "../behavior/model.h"
#include "../build/sdk.h"

#include <string.h>

const nmf_ast_name_t *nmf_ast_item_name(const nmf_ast_item_t *item)
{
    switch (item->kind) {
    case NMF_ITEM_PORT:
        return &item->as.port.name;
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST:
        return &item->as.variable.name;
    case NMF_ITEM_NODE:
        return &item->as.node.name;
    case NMF_ITEM_OPERATION:
        return &item->as.operation.name;
    case NMF_ITEM_EXPOSE:
        return &item->as.expose.name;
    case NMF_ITEM_PULSE:
        return &item->as.pulse;
    case NMF_ITEM_WIRE:
        return &item->as.wire.name;
    case NMF_ITEM_GRAPH:
    case NMF_ITEM_STATE:
        return &item->as.graph.name;
    case NMF_ITEM_REF:
        return &item->as.ref.name;
    case NMF_ITEM_REPLACE:
        return &item->as.replace.name;
    case NMF_ITEM_GENERATE:
        return &item->as.generate.name;
    case NMF_ITEM_HANDLER:
        return &item->as.handler.name;
    case NMF_ITEM_TIMER:
        return &item->as.timer.name;
    case NMF_ITEM_FSM:
        return &item->as.fsm.name;
    case NMF_ITEM_EXTERN_OBJECT:
        return &item->as.extern_object.name;
    case NMF_ITEM_EXTERN_ARRAY:
        return &item->as.extern_array.name;
    default:
        return NULL;
    }
}

nmf_text_t nmf_ast_callee(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count &&
                   e->as.path.postfix[0].kind == NMF_POSTFIX_CALL
               ? e->as.path.name.text
               : (nmf_text_t){0};
}

bool nmf_ast_names_saved(const nmf_ast_expr_t *e)
{
    nmf_text_t name = nmf_ast_callee(e);
    return nmf_text_is(name, "object") || nmf_text_is(name, "saved_value") ||
           nmf_text_is(name, "file_id") || nmf_text_is(name, "path");
}

const nmf_ast_attribute_t *nmf_ast_attribute(const nmf_ast_root_t *root, const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (!strcmp(root->attributes[i].name.text.data, name))
            return &root->attributes[i];
    return NULL;
}

const char *nmf_layout_field_name(nmf_layout_field_t field)
{
    static const char *const names[] = {
        [NMF_LAYOUT_X] = "x", [NMF_LAYOUT_Y] = "y",
        [NMF_LAYOUT_WIDTH] = "width", [NMF_LAYOUT_HEIGHT] = "height",
        [NMF_LAYOUT_EXPANDED_WIDTH] = "expanded_width", [NMF_LAYOUT_EXPANDED_HEIGHT] = "expanded_height",
    };
    return names[field];
}

static bool hex_word(const char *text, uint32_t *out)
{
    uint32_t value = 0;
    for (size_t i = 0; i < 8; i++) {
        char c = text[i];
        int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0)
            return false;
        value = value << 4 | (uint32_t)digit;
    }
    *out = value;
    return true;
}

bool nmf_ast_guid(const nmf_ast_value_t *v, nmf_guid_t *out)
{
    return v && v->kind == NMF_VALUE_GUID && v->as.text.size == 17 &&
           hex_word(v->as.text.data, &out->d1) && hex_word(v->as.text.data + 9, &out->d2);
}

bool nmf_ast_item_children(const nmf_ast_item_t *item, nmf_ast_items_t *out)
{
    switch (item->kind) {
    case NMF_ITEM_GRAPH:
    case NMF_ITEM_STATE:
        *out = item->as.graph.items;
        return true;
    case NMF_ITEM_FSM:
        *out = item->as.fsm.items;
        return true;
    case NMF_ITEM_GENERATE:
        *out = item->as.generate.items;
        return true;
    case NMF_ITEM_NODE:
        *out = item->as.node.body;
        return item->as.node.exact || item->as.node.with_values;
    default:
        return false;
    }
}

bool nmf_ast_root_children(const nmf_ast_root_t *root, nmf_ast_items_t *out)
{
    switch (root->kind) {
    case NMF_ROOT_OVERLAY:
        *out = root->as.overlay.items;
        return true;
    case NMF_ROOT_SCRIPT:
        *out = root->as.script.items;
        return true;
    case NMF_ROOT_BLOCK:
        *out = root->as.block.items;
        return true;
    default:
        return false;
    }
}

/* ---- Search ------------------------------------------------------------ */

static bool search_value(const nmf_ast_search_t *s, const nmf_ast_value_t *v)
{
    if (!v)
        return false;
    if (s->value && s->value(v, s->user))
        return true;
    if (v->kind == NMF_VALUE_EXPRESSION)
        return nmf_ast_search_expr(s, v->as.expression);
    if (v->kind == NMF_VALUE_ARRAY) {
        for (size_t i = 0; i < v->as.array.count; i++)
            if (search_value(s, v->as.array.items[i]))
                return true;
    } else if (v->kind == NMF_VALUE_RECORD)
        for (size_t i = 0; i < v->as.record.count; i++)
            if (search_value(s, v->as.record.fields[i].value))
                return true;
    return false;
}

static bool search_arguments(const nmf_ast_search_t *s, nmf_ast_arguments_t list)
{
    for (size_t i = 0; i < list.count; i++)
        if (nmf_ast_search_expr(s, list.items[i].key) ||
            nmf_ast_search_expr(s, list.items[i].value))
            return true;
    return false;
}

bool nmf_ast_search_expr(const nmf_ast_search_t *s, const nmf_ast_expr_t *e)
{
    if (!e)
        return false;
    if (s->expression && s->expression(e, s->user))
        return true;
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        return search_value(s, e->as.value);
    case NMF_EXPR_LIST:
        for (size_t i = 0; i < e->as.list.count; i++)
            if (nmf_ast_search_expr(s, e->as.list.items[i]))
                return true;
        return false;
    case NMF_EXPR_PATH:
        if (nmf_ast_search_expr(s, e->as.path.base))
            return true;
        for (size_t i = 0; i < e->as.path.count; i++) {
            const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            if ((step->kind == NMF_POSTFIX_CALL && search_arguments(s, step->as.call)) ||
                (step->kind == NMF_POSTFIX_INDEX && nmf_ast_search_expr(s, step->as.index)) ||
                (step->kind == NMF_POSTFIX_PORT && nmf_ast_search_expr(s, step->as.port.index)))
                return true;
        }
        return false;
    case NMF_EXPR_UNARY:
        return nmf_ast_search_expr(s, e->as.unary.operand);
    case NMF_EXPR_BINARY:
        return nmf_ast_search_expr(s, e->as.binary.left) ||
               nmf_ast_search_expr(s, e->as.binary.right);
    case NMF_EXPR_CONDITIONAL:
        return nmf_ast_search_expr(s, e->as.conditional.condition) ||
               nmf_ast_search_expr(s, e->as.conditional.then) ||
               nmf_ast_search_expr(s, e->as.conditional.otherwise);
    }
    return false;
}

static bool search_range(const nmf_ast_search_t *s, nmf_ast_range_t r)
{
    return nmf_ast_search_expr(s, r.start) || nmf_ast_search_expr(s, r.end) ||
           nmf_ast_search_expr(s, r.step);
}

static bool search_statements(const nmf_ast_search_t *s, nmf_ast_block_t body);

/* A block of statements as a scope; `local`, when given, is seen in all of
 * it. */
static bool search_scope(const nmf_ast_search_t *s, nmf_ast_block_t body,
                         const nmf_ast_name_t *local)
{
    if (s->scope)
        s->scope(true, s->user);
    if (local && s->local)
        s->local(local, s->user);
    bool found = search_statements(s, body);
    if (s->scope)
        s->scope(false, s->user);
    return found;
}

bool nmf_ast_search_block(const nmf_ast_search_t *s, nmf_ast_block_t body)
{
    return search_scope(s, body, NULL);
}

static bool search_statements(const nmf_ast_search_t *s, nmf_ast_block_t body)
{
    for (size_t i = 0; i < body.count; i++) {
        const nmf_ast_stmt_t *v = body.items[i];
        if (s->statement && s->statement(v, s->user))
            return true;
        bool found = false;
        switch (v->kind) {
        case NMF_STMT_LET:
            found = nmf_ast_search_expr(s, v->as.let.value);
            if (!found && s->local)
                s->local(&v->as.let.name, s->user);
            break;
        case NMF_STMT_ASSIGN:
            found = nmf_ast_search_expr(s, v->as.assign.value);
            break;
        case NMF_STMT_IF:
            found = nmf_ast_search_expr(s, v->as.branch.condition) ||
                    nmf_ast_search_block(s, v->as.branch.then) ||
                    nmf_ast_search_block(s, v->as.branch.otherwise);
            break;
        case NMF_STMT_IF_LET:
            found = nmf_ast_search_expr(s, v->as.if_let.value) ||
                    search_scope(s, v->as.if_let.then, &v->as.if_let.name) ||
                    nmf_ast_search_block(s, v->as.if_let.otherwise);
            break;
        case NMF_STMT_UPDATE:
            found = nmf_ast_search_block(s, v->as.update);
            break;
        case NMF_STMT_CASE:
            found = nmf_ast_search_expr(s, v->as.select.value);
            for (size_t j = 0; !found && j < v->as.select.arm_count; j++) {
                const nmf_ast_case_arm_t *arm = &v->as.select.arms[j];
                for (size_t k = 0; !found && k < arm->label_count; k++)
                    found = nmf_ast_search_expr(s, arm->labels[k]);
                found = found || nmf_ast_search_block(s, arm->body);
            }
            found = found || nmf_ast_search_block(s, v->as.select.fallback);
            break;
        case NMF_STMT_FOR:
            found = search_range(s, v->as.loop.range) ||
                    search_scope(s, v->as.loop.body, &v->as.loop.name);
            break;
        case NMF_STMT_EMIT:
            found = nmf_ast_search_expr(s, v->as.emit);
            break;
        case NMF_STMT_CALL:
            found = nmf_ast_search_expr(s, v->as.call);
            break;
        case NMF_STMT_AFTER:
            found = search_arguments(s, v->as.after.arguments);
            break;
        case NMF_STMT_CANCEL:
        case NMF_STMT_GOTO:
        case NMF_STMT_RETURN:
            break;
        }
        if (found)
            return true;
    }
    return false;
}

bool nmf_ast_search_items(const nmf_ast_search_t *s, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (s->item && s->item(v, s->user))
            return true;
        bool found = false;
        nmf_ast_items_t children;
        switch (v->kind) {
        case NMF_ITEM_PORT:
            found = nmf_ast_search_expr(s, v->as.port.override_index) ||
                    nmf_ast_search_expr(s, v->as.port.value);
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
            found = nmf_ast_search_expr(s, v->as.variable.value);
            break;
        case NMF_ITEM_NODE:
            found = v->as.node.has_arguments && search_arguments(s, v->as.node.arguments);
            break;
        case NMF_ITEM_CONNECT:
            found = nmf_ast_search_expr(s, v->as.connect.from) ||
                    nmf_ast_search_expr(s, v->as.connect.to);
            break;
        case NMF_ITEM_EXPOSE:
            found = nmf_ast_search_expr(s, v->as.expose.parameter);
            break;
        case NMF_ITEM_WIRE:
            found = nmf_ast_search_expr(s, v->as.wire.value);
            break;
        case NMF_ITEM_REF:
            found = nmf_ast_search_expr(s, v->as.ref.selector);
            break;
        case NMF_ITEM_REPLACE:
            found = nmf_ast_search_block(s, v->as.replace.body);
            break;
        case NMF_ITEM_GENERATE:
            found = search_range(s, v->as.generate.range);
            break;
        case NMF_ITEM_HANDLER:
            found = nmf_ast_search_expr(s, v->as.handler.event) ||
                    nmf_ast_search_block(s, v->as.handler.body);
            break;
        case NMF_ITEM_TIMER:
            if (s->scope)
                s->scope(true, s->user);
            if (s->local)
                for (size_t k = 0; k < v->as.timer.parameter_count; k++)
                    s->local(&v->as.timer.parameters[k].name, s->user);
            found = search_statements(s, v->as.timer.body);
            if (s->scope)
                s->scope(false, s->user);
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            found = nmf_ast_search_block(s, v->as.body);
            break;
        case NMF_ITEM_EXTERN_OBJECT:
            found = nmf_ast_search_expr(s, v->as.extern_object.value);
            break;
        default:
            break;
        }
        if (found || (!s->shallow && nmf_ast_item_children(v, &children) &&
                      nmf_ast_search_items(s, children)))
            return true;
    }
    return false;
}

/* ---- Features ---------------------------------------------------------- */

bool nmf_ast_has_imports(const nmf_ast_t *ast)
{
    for (size_t i = 0; i < ast->root_count; i++)
        if (ast->roots[i]->kind == NMF_ROOT_IMPORT)
            return true;
    return false;
}

static bool behavior_within(nmf_ast_items_t items)
{
    if (nmf_behavior_items(items))
        return true;
    nmf_ast_items_t children;
    for (size_t i = 0; i < items.count; i++)
        if (nmf_ast_item_children(items.data[i], &children) && behavior_within(children))
            return true;
    return false;
}

bool nmf_ast_has_behavior(const nmf_ast_t *ast)
{
    nmf_ast_items_t items;
    for (size_t i = 0; i < ast->root_count; i++)
        if (nmf_ast_root_children(ast->roots[i], &items) && behavior_within(items))
            return true;
    return false;
}

static bool named(nmf_ast_name_t name, const char *text)
{
    size_t size = strlen(text);
    return name.text.size == size && !memcmp(name.text.data, text, size);
}

/* Anything in a selector or value that has to be computed. */
static bool computed(const nmf_ast_expr_t *e, void *user)
{
    (void)user;
    if (e->kind == NMF_EXPR_UNARY || e->kind == NMF_EXPR_BINARY ||
        e->kind == NMF_EXPR_CONDITIONAL)
        return true;
    if (e->kind != NMF_EXPR_PATH)
        return false;
    if (named(e->as.path.name, "str"))
        return true;
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == NMF_POSTFIX_INDEX ||
            e->as.path.postfix[i].kind == NMF_POSTFIX_MEMBER)
            return true;
    return false;
}

/* A declaration that is not one of the plain structural forms. */
static bool elaborated(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    if (v->annotations)
        return true;
    switch (v->kind) {
    case NMF_ITEM_GENERATE:
    case NMF_ITEM_CONST:
    case NMF_ITEM_REPLACE:
    case NMF_ITEM_EXTERN_ARRAY:
    case NMF_ITEM_DECLARATION:
    case NMF_ITEM_OPERATION: /* It names its declaration. */
    case NMF_ITEM_EXPOSE:
    case NMF_ITEM_PULSE:
    case NMF_ITEM_WIRE:
        return true;
    case NMF_ITEM_REF:
        return named(v->as.ref.object, "parameter") || named(v->as.ref.object, "object");
    case NMF_ITEM_CONNECT:
        return v->as.connect.delays != NULL;
    case NMF_ITEM_PORT:
        /* Only pulse inputs and outputs are plain. */
        return !v->as.port.pulse ||
               (v->as.port.lane != NMF_PORT_IN && v->as.port.lane != NMF_PORT_OUT);
    case NMF_ITEM_NODE: {
        nmf_ast_type_name_t type = v->as.node.type;
        bool nop = v->as.node.prototype_guid
            ? nmf_guid_equal(v->as.node.guid, NMF_BLOCK_NOP)
            : type.count && named(type.segments[type.count - 1], "Nop");
        return v->as.node.priority.present || !v->as.node.exact || v->as.node.has_arguments || !nop;
    }
    default:
        return false;
    }
}

bool nmf_ast_needs_elaboration(const nmf_ast_t *ast)
{
    if (nmf_ast_has_behavior(ast))
        return true;
    /* Statements are written only inside behaviors and replacements, so the
     * search below never needs to look at one. */
    const nmf_ast_search_t search = {.item = elaborated, .expression = computed};
    for (size_t i = 0; i < ast->root_count; i++) {
        const nmf_ast_root_t *root = ast->roots[i];
        nmf_ast_items_t items;
        switch (root->kind) {
        case NMF_ROOT_IMPORT:
        case NMF_ROOT_CONST:
        case NMF_ROOT_BLOCK:
        case NMF_ROOT_TYPE:
        case NMF_ROOT_OPERATION:
        case NMF_ROOT_OPERATION_DEFINITION:
            return true;
        case NMF_ROOT_EXTERN:
            if (root->as.item->kind == NMF_ITEM_EXTERN_ARRAY ||
                nmf_ast_search_expr(&search, root->as.item->as.extern_object.value))
                return true;
            break;
        case NMF_ROOT_OVERLAY:
            if (nmf_ast_search_expr(&search, root->as.overlay.selector))
                return true;
            /* A name written like the scope of a generated region is refused
             * by elaboration. */
            for (size_t j = 0; j < root->as.overlay.items.count; j++) {
                const nmf_ast_item_t *v = root->as.overlay.items.data[j];
                const nmf_ast_name_t *name = v->kind == NMF_ITEM_GRAPH     ? &v->as.graph.name
                                             : v->kind == NMF_ITEM_REF     ? &v->as.ref.name
                                             : v->kind == NMF_ITEM_REPLACE ? &v->as.replace.name
                                                                           : NULL;
                if (name && name->text.data && strpbrk(name->text.data, ".[]"))
                    return true;
            }
            break;
        default:
            break;
        }
        if (nmf_ast_root_children(root, &items) && nmf_ast_search_items(&search, items))
            return true;
    }
    return false;
}
