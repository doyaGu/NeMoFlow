/* Walking a syntax tree, and what a source uses before it is elaborated. */
#include "ast.h"
#include "../behavior/model.h"

#include <string.h>

bool flow_ast_item_children(const flow_ast_item_t *item, flow_ast_items_t *out)
{
    switch (item->kind) {
    case FLOW_ITEM_GRAPH:
    case FLOW_ITEM_STATE:
        *out = item->as.graph.items;
        return true;
    case FLOW_ITEM_FSM:
        *out = item->as.fsm.items;
        return true;
    case FLOW_ITEM_GENERATE:
        *out = item->as.generate.items;
        return true;
    case FLOW_ITEM_NODE:
        *out = item->as.node.body;
        return item->as.node.exact;
    default:
        return false;
    }
}

bool flow_ast_root_children(const flow_ast_root_t *root, flow_ast_items_t *out)
{
    switch (root->kind) {
    case FLOW_ROOT_MODULE:
        *out = root->as.module.items;
        return true;
    case FLOW_ROOT_OVERLAY:
        *out = root->as.overlay.items;
        return true;
    case FLOW_ROOT_SCRIPT:
        *out = root->as.script.items;
        return true;
    default:
        return false;
    }
}

/* ---- Search ------------------------------------------------------------ */

static bool search_value(const flow_ast_search_t *s, const flow_ast_value_t *v)
{
    if (!v)
        return false;
    if (s->value && s->value(v, s->user))
        return true;
    if (v->kind == FLOW_VALUE_ARRAY) {
        for (size_t i = 0; i < v->as.array.count; i++)
            if (search_value(s, v->as.array.items[i]))
                return true;
    } else if (v->kind == FLOW_VALUE_RECORD)
        for (size_t i = 0; i < v->as.record.count; i++)
            if (search_value(s, v->as.record.fields[i].value))
                return true;
    return false;
}

static bool search_arguments(const flow_ast_search_t *s, flow_ast_arguments_t list)
{
    for (size_t i = 0; i < list.count; i++)
        if (flow_ast_search_expr(s, list.items[i].key) ||
            flow_ast_search_expr(s, list.items[i].value))
            return true;
    return false;
}

bool flow_ast_search_expr(const flow_ast_search_t *s, const flow_ast_expr_t *e)
{
    if (!e)
        return false;
    if (s->expression && s->expression(e, s->user))
        return true;
    switch (e->kind) {
    case FLOW_EXPR_VALUE:
        return search_value(s, e->as.value);
    case FLOW_EXPR_LIST:
        for (size_t i = 0; i < e->as.list.count; i++)
            if (flow_ast_search_expr(s, e->as.list.items[i]))
                return true;
        return false;
    case FLOW_EXPR_PATH:
        for (size_t i = 0; i < e->as.path.count; i++) {
            const flow_ast_postfix_t *step = &e->as.path.postfix[i];
            if ((step->kind == FLOW_POSTFIX_CALL && search_arguments(s, step->as.call)) ||
                (step->kind == FLOW_POSTFIX_INDEX && flow_ast_search_expr(s, step->as.index)) ||
                (step->kind == FLOW_POSTFIX_PORT && flow_ast_search_expr(s, step->as.port.index)))
                return true;
        }
        return false;
    case FLOW_EXPR_UNARY:
        return flow_ast_search_expr(s, e->as.unary.operand);
    case FLOW_EXPR_BINARY:
        return flow_ast_search_expr(s, e->as.binary.left) ||
               flow_ast_search_expr(s, e->as.binary.right);
    case FLOW_EXPR_CONDITIONAL:
        return flow_ast_search_expr(s, e->as.conditional.condition) ||
               flow_ast_search_expr(s, e->as.conditional.then) ||
               flow_ast_search_expr(s, e->as.conditional.otherwise);
    }
    return false;
}

static bool search_range(const flow_ast_search_t *s, flow_ast_range_t r)
{
    return flow_ast_search_expr(s, r.start) || flow_ast_search_expr(s, r.end) ||
           flow_ast_search_expr(s, r.step);
}

bool flow_ast_search_block(const flow_ast_search_t *s, flow_ast_block_t body)
{
    for (size_t i = 0; i < body.count; i++) {
        const flow_ast_stmt_t *v = body.items[i];
        if (s->statement && s->statement(v, s->user))
            return true;
        bool found = false;
        switch (v->kind) {
        case FLOW_STMT_LET:
            found = flow_ast_search_expr(s, v->as.let.value);
            break;
        case FLOW_STMT_ASSIGN:
            found = flow_ast_search_expr(s, v->as.assign.value);
            break;
        case FLOW_STMT_IF:
            found = flow_ast_search_expr(s, v->as.branch.condition) ||
                    flow_ast_search_block(s, v->as.branch.then) ||
                    flow_ast_search_block(s, v->as.branch.otherwise);
            break;
        case FLOW_STMT_IF_LET:
            found = flow_ast_search_expr(s, v->as.if_let.value) ||
                    flow_ast_search_block(s, v->as.if_let.then) ||
                    flow_ast_search_block(s, v->as.if_let.otherwise);
            break;
        case FLOW_STMT_UPDATE:
            found = flow_ast_search_block(s, v->as.update);
            break;
        case FLOW_STMT_CASE:
            found = flow_ast_search_expr(s, v->as.select.value);
            for (size_t j = 0; !found && j < v->as.select.arm_count; j++) {
                const flow_ast_case_arm_t *arm = &v->as.select.arms[j];
                for (size_t k = 0; !found && k < arm->label_count; k++)
                    found = flow_ast_search_expr(s, arm->labels[k]);
                found = found || flow_ast_search_block(s, arm->body);
            }
            found = found || flow_ast_search_block(s, v->as.select.fallback);
            break;
        case FLOW_STMT_FOR:
            found = search_range(s, v->as.loop.range) || flow_ast_search_block(s, v->as.loop.body);
            break;
        case FLOW_STMT_EMIT:
            found = flow_ast_search_expr(s, v->as.emit);
            break;
        case FLOW_STMT_CALL:
            found = flow_ast_search_expr(s, v->as.call);
            break;
        case FLOW_STMT_AFTER:
            found = flow_ast_search_expr(s, v->as.after.duration) ||
                    flow_ast_search_block(s, v->as.after.body);
            break;
        case FLOW_STMT_CANCEL:
        case FLOW_STMT_GOTO:
        case FLOW_STMT_RETURN:
            break;
        }
        if (found)
            return true;
    }
    return false;
}

bool flow_ast_search_items(const flow_ast_search_t *s, flow_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        if (s->item && s->item(v, s->user))
            return true;
        bool found = false;
        flow_ast_items_t children;
        switch (v->kind) {
        case FLOW_ITEM_PORT:
            found = flow_ast_search_expr(s, v->as.port.value);
            break;
        case FLOW_ITEM_REG:
        case FLOW_ITEM_CONST:
            found = flow_ast_search_expr(s, v->as.variable.value);
            break;
        case FLOW_ITEM_NODE:
            found = v->as.node.has_arguments && search_arguments(s, v->as.node.arguments);
            break;
        case FLOW_ITEM_CONNECT:
            found = flow_ast_search_expr(s, v->as.connect.from) ||
                    flow_ast_search_expr(s, v->as.connect.to);
            break;
        case FLOW_ITEM_REF:
            found = flow_ast_search_expr(s, v->as.ref.selector);
            break;
        case FLOW_ITEM_REPLACE:
            found = flow_ast_search_block(s, v->as.replace.body);
            break;
        case FLOW_ITEM_GENERATE:
            found = search_range(s, v->as.generate.range);
            break;
        case FLOW_ITEM_HANDLER:
            found = flow_ast_search_expr(s, v->as.handler.event) ||
                    flow_ast_search_block(s, v->as.handler.body);
            break;
        case FLOW_ITEM_ENTER:
        case FLOW_ITEM_EXIT:
            found = flow_ast_search_block(s, v->as.body);
            break;
        case FLOW_ITEM_EXTERN_OBJECT:
            found = flow_ast_search_expr(s, v->as.extern_object.value);
            break;
        default:
            break;
        }
        if (found || (flow_ast_item_children(v, &children) && flow_ast_search_items(s, children)))
            return true;
    }
    return false;
}

/* ---- Features ---------------------------------------------------------- */

bool flow_ast_has_imports(const flow_ast_t *ast)
{
    for (size_t i = 0; i < ast->root_count; i++)
        if (ast->roots[i]->kind == FLOW_ROOT_IMPORT)
            return true;
    return false;
}

static bool behavior_within(flow_ast_items_t items)
{
    if (flow_behavior_items(items))
        return true;
    flow_ast_items_t children;
    for (size_t i = 0; i < items.count; i++)
        if (flow_ast_item_children(items.data[i], &children) && behavior_within(children))
            return true;
    return false;
}

bool flow_ast_has_behavior(const flow_ast_t *ast)
{
    flow_ast_items_t items;
    for (size_t i = 0; i < ast->root_count; i++)
        if (flow_ast_root_children(ast->roots[i], &items) && behavior_within(items))
            return true;
    return false;
}

static bool named(flow_ast_name_t name, const char *text)
{
    size_t size = strlen(text);
    return name.text.size == size && !memcmp(name.text.data, text, size);
}

/* Anything in a selector or value that has to be computed. */
static bool computed(const flow_ast_expr_t *e, void *user)
{
    (void)user;
    if (e->kind == FLOW_EXPR_UNARY || e->kind == FLOW_EXPR_BINARY ||
        e->kind == FLOW_EXPR_CONDITIONAL)
        return true;
    if (e->kind != FLOW_EXPR_PATH)
        return false;
    if (named(e->as.path.name, "str"))
        return true;
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == FLOW_POSTFIX_INDEX ||
            e->as.path.postfix[i].kind == FLOW_POSTFIX_MEMBER)
            return true;
    return false;
}

/* A declaration that is not one of the plain structural forms. */
static bool elaborated(const flow_ast_item_t *v, void *user)
{
    (void)user;
    switch (v->kind) {
    case FLOW_ITEM_GENERATE:
    case FLOW_ITEM_CONST:
    case FLOW_ITEM_REPLACE:
    case FLOW_ITEM_EXTERN_ARRAY:
        return true;
    case FLOW_ITEM_PORT:
        /* Only pulse inputs and outputs are plain. */
        return !v->as.port.pulse ||
               (v->as.port.lane != FLOW_PORT_IN && v->as.port.lane != FLOW_PORT_OUT);
    case FLOW_ITEM_NODE: {
        flow_ast_type_name_t type = v->as.node.type;
        return !v->as.node.exact || v->as.node.has_arguments || !type.count ||
               !named(type.segments[type.count - 1], "Nop");
    }
    default:
        return false;
    }
}

bool flow_ast_needs_elaboration(const flow_ast_t *ast)
{
    if (flow_ast_has_behavior(ast))
        return true;
    /* Statements are written only inside behaviors and replacements, so the
     * search below never needs to look at one. */
    const flow_ast_search_t search = {.item = elaborated, .expression = computed};
    for (size_t i = 0; i < ast->root_count; i++) {
        const flow_ast_root_t *root = ast->roots[i];
        flow_ast_items_t items;
        switch (root->kind) {
        case FLOW_ROOT_IMPORT:
        case FLOW_ROOT_CONST:
        case FLOW_ROOT_MODULE:
            return true;
        case FLOW_ROOT_EXTERN:
            if (root->as.item->kind == FLOW_ITEM_EXTERN_ARRAY ||
                flow_ast_search_expr(&search, root->as.item->as.extern_object.value))
                return true;
            break;
        case FLOW_ROOT_OVERLAY:
            if (flow_ast_search_expr(&search, root->as.overlay.selector))
                return true;
            break;
        default:
            break;
        }
        if (flow_ast_root_children(root, &items) && flow_ast_search_items(&search, items))
            return true;
    }
    return false;
}
