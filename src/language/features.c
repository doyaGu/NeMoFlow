/* Walking a syntax tree, and what a source uses before it is elaborated. */
#include "ast.h"

#include <string.h>

const nmf_ast_expr_t *nmf_ast_header_match(const nmf_ast_expr_t *e)
{
    if (e->value_expr && e->value_expr->subject)
        return e;
    const nmf_ast_expr_t *parts[3] = {0};
    switch (e->kind) {
    case NMF_EXPR_UNARY:
        parts[0] = e->as.unary.operand;
        break;
    case NMF_EXPR_BINARY:
        parts[0] = e->as.binary.left;
        parts[1] = e->as.binary.right;
        break;
    case NMF_EXPR_CONDITIONAL:
        parts[0] = e->as.conditional.condition;
        parts[1] = e->as.conditional.then;
        parts[2] = e->as.conditional.otherwise;
        break;
    default:
        return NULL; /* Calls, lists and indices supply their own delimiters. */
    }
    for (size_t i = 0; i < 3; i++)
        if (parts[i] && !parts[i]->grouping) {
            const nmf_ast_expr_t *found = nmf_ast_header_match(parts[i]);
            if (found)
                return found;
        }
    return NULL;
}

const char *nmf_position_role(const nmf_ast_item_t *x)
{
    if (x->kind == NMF_ITEM_WIRE)
        return "wire";
    if (x->kind == NMF_ITEM_EXPOSE)
        return "expose";
    if (x->kind != NMF_ITEM_PORT || x->as.port.pulse)
        return NULL;
    switch (x->as.port.lane) {
    case NMF_PORT_IN: return "pin";
    case NMF_PORT_OUT: return "pout";
    case NMF_PORT_LOCAL: return "local";
    case NMF_PORT_SETTING: return "setting";
    case NMF_PORT_TARGET: return "target";
    default: return NULL;
    }
}

bool nmf_component_lane(const nmf_ast_item_t *v, nmf_port_kind_t *lane)
{
    if (v->kind == NMF_ITEM_EXPOSE) {
        *lane = v->as.expose.output ? NMF_PORT_OUT : NMF_PORT_IN;
        return true;
    }
    if (v->kind != NMF_ITEM_PORT || v->as.port.pulse || v->as.port.disabled || v->as.port.absent)
        return false;
    *lane = v->as.port.lane;
    return *lane == NMF_PORT_IN || *lane == NMF_PORT_OUT || *lane == NMF_PORT_TARGET;
}

size_t nmf_component_port(nmf_ast_items_t slots, const nmf_ast_expr_t *key, size_t *index)
{
    nmf_text_t name = {0}, direction = {0};
    uint64_t number = UINT64_MAX;
    if (!key)
        return 0;
    if (key->kind == NMF_EXPR_PATH && !key->as.path.count)
        name = key->as.path.name.text;
    else {
        if (key->kind == NMF_EXPR_PATH && key->as.path.count == 1 &&
            key->as.path.postfix->kind == NMF_POSTFIX_INDEX) {
            direction = key->as.path.name.text;
            key = key->as.path.postfix->as.index;
        }
        if (!key || key->kind != NMF_EXPR_VALUE)
            return 0;
        if (key->as.value->kind == NMF_VALUE_STRING)
            name = key->as.value->as.text;
        else if (direction.size && key->as.value->kind == NMF_VALUE_UNSIGNED)
            number = key->as.value->as.unsigned_integer;
        else
            return 0;
    }
    size_t count = 0, ordinal = 0;
    for (size_t i = 0; i < slots.count; ++i) {
        const nmf_ast_item_t *slot = slots.data[i];
        nmf_port_kind_t lane;
        if (!nmf_component_lane(slot, &lane))
            continue;
        if (direction.size && !nmf_text_is(direction, lane == NMF_PORT_IN ? "pin" :
                                          lane == NMF_PORT_OUT ? "pout" : "target"))
            continue;
        if (name.data ? nmf_text_equal(name, nmf_ast_item_name(slot)->text) : number == ordinal) {
            *index = i;
            ++count;
        }
        ++ordinal;
    }
    return count;
}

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

bool nmf_ast_endpoint_name(const nmf_ast_expr_t *e, nmf_text_t *out)
{
    if (e && e->kind == NMF_EXPR_PATH && !e->as.path.base && !e->as.path.count) {
        *out = e->as.path.name.text;
        return true;
    }
    if (e && e->kind == NMF_EXPR_VALUE && e->as.value && e->as.value->kind == NMF_VALUE_STRING) {
        *out = e->as.value->as.text;
        return true;
    }
    return false;
}

uint32_t nmf_ast_file_selector(const nmf_ast_expr_t *e)
{
    if (!nmf_text_is(nmf_ast_callee(e), "file_id") || e->as.path.base || e->as.path.count != 1)
        return 0;
    const nmf_ast_arguments_t call = e->as.path.postfix[0].as.call;
    if (call.count != 1 || call.items[0].key || !call.items[0].value ||
        call.items[0].value->kind != NMF_EXPR_VALUE)
        return 0;
    const nmf_ast_value_t *v = call.items[0].value->as.value;
    return v && v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= UINT32_MAX
               ? (uint32_t)v->as.unsigned_integer
               : 0;
}

nmf_ast_expr_t *nmf_ast_new_file_selector(nmf_arena_t *arena, uint32_t file_id)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    nmf_ast_postfix_t *call = nmf_arena_alloc(arena, sizeof(*call));
    nmf_ast_argument_t *arg = nmf_arena_alloc(arena, sizeof(*arg));
    nmf_ast_expr_t *literal = nmf_arena_alloc(arena, sizeof(*literal));
    nmf_ast_value_t *value = nmf_arena_alloc(arena, sizeof(*value));
    if (!expr || !call || !arg || !literal || !value)
        return NULL;
    *value = (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = file_id};
    *literal = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = value};
    *arg = (nmf_ast_argument_t){.value = literal};
    *call = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {arg, 1}};
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH,
                             .as.path = {.name = {.text = {"file_id", sizeof("file_id") - 1}},
                                         .postfix = call, .count = 1}};
    return expr;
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
    } else if (v->kind == NMF_VALUE_RECORD) {
        if (nmf_ast_search_expr(s, v->record_base))
            return true;
        for (size_t i = 0; i < v->as.record.count; i++)
            if (search_value(s, v->as.record.fields[i].value))
                return true;
    }
    return false;
}

static bool search_arguments(const nmf_ast_search_t *s, nmf_ast_arguments_t list)
{
    for (size_t i = 0; i < list.count; i++)
        if ((!s->values_only && nmf_ast_search_expr(s, list.items[i].key)) ||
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
        if (e->value_expr && e->value_expr->subject) {
            const nmf_value_expr_t *v = e->value_expr;
            if (nmf_ast_search_expr(s, v->subject))
                return true;
            for (size_t i = 0; i < v->count; ++i) {
                const nmf_match_arm_t *arm = &v->arms[i];
                if (s->scope)
                    s->scope(true, s->user);
                for (size_t j = 0; s->local && j < arm->count; ++j)
                    if (!nmf_text_is(arm->bindings[j].text, "_"))
                        s->local(&arm->bindings[j], s->user);
                bool found = nmf_ast_search_expr(s, arm->value);
                if (s->scope)
                    s->scope(false, s->user);
                if (found)
                    return true;
            }
        }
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
        if (nmf_ast_search_expr(s, v->payload) || (v->guard && nmf_ast_search_block(s, *v->guard)))
            return true;
        switch (v->kind) {
        case NMF_STMT_LET:
            found = nmf_ast_search_expr(s, v->as.let.value);
            if (!found && s->local)
                s->local(&v->as.let.name, s->user);
            break;
        case NMF_STMT_ASSIGN:
            found = nmf_ast_search_expr(s, v->as.assign.place) ||
                    nmf_ast_search_expr(s, v->as.assign.value) ||
                    (v->as.assign.via && nmf_ast_search_expr(s, v->as.assign.via));
            break;
        case NMF_STMT_IF:
            found = nmf_ast_search_expr(s, v->as.branch.condition) ||
                    (v->as.branch.via && nmf_ast_search_expr(s, v->as.branch.via)) ||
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
            found = nmf_ast_search_expr(s, v->as.select.value) ||
                    (v->as.select.via && nmf_ast_search_expr(s, v->as.select.via));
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
        case NMF_STMT_REJECT:
            break;
        case NMF_STMT_MATCH:
            found = nmf_ast_search_expr(s, v->as.match.subject);
            for (size_t j = 0; !found && j < v->as.match.count; ++j)
                found = nmf_ast_search_block(s, *v->as.match.arms[j].body);
            break;
        case NMF_STMT_WRITE:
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
        for (size_t j = 0; !found && j < v->then_count; j++)
            found = (v->thens[j].port && nmf_ast_search_expr(s, v->thens[j].port)) ||
                    nmf_ast_search_block(s, v->thens[j].body);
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
                    nmf_ast_search_expr(s, v->as.port.added_name) ||
                    nmf_ast_search_expr(s, v->as.port.value) ||
                    nmf_ast_search_expr(s, v->as.port.destination);
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
            found = nmf_ast_search_expr(s, v->as.variable.value);
            break;
        case NMF_ITEM_GRAPH:
            found = search_arguments(s, v->as.graph.arguments);
            break;
        case NMF_ITEM_NODE:
            found = search_arguments(s, v->as.node.arguments) ||
                    nmf_ast_search_expr(s, v->as.node.destination);
            break;
        case NMF_ITEM_ACTIVATION:
        case NMF_ITEM_FLOW: {
            found = nmf_ast_search_expr(s, v->as.flow.source);
            const nmf_ast_route_t *path;
            for (size_t j = 0; !found && (path = nmf_ast_flow_route(v, j)); ++j)
                for (size_t k = 0; !found && k < path->count; ++k)
                    found = nmf_ast_search_expr(s, path->steps[k]);
            break;
        }
        case NMF_ITEM_CONNECT:
            found = nmf_ast_search_expr(s, v->as.connect.from) ||
                    nmf_ast_search_expr(s, v->as.connect.to);
            break;
        case NMF_ITEM_EXPOSE:
            found = nmf_ast_search_expr(s, v->as.expose.parameter) ||
                    nmf_ast_search_expr(s, v->as.expose.binding);
            break;
        case NMF_ITEM_OPERATION:
            found = nmf_ast_search_items(s, v->as.operation.bindings);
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
        case NMF_ITEM_HANDLER: {
            found = nmf_ast_search_expr(s, v->as.handler.event);
            if (found)
                break;
            if (s->scope)
                s->scope(true, s->user);
            if (s->local) {
                const nmf_unpack_t *u = v->as.handler.unpack;
                for (size_t j = 0; j < (u ? u->count : 1); j++) {
                    const nmf_ast_name_t *name = &v->as.handler.payload;
                    if (u)
                        name = u->fields[j].binding.text.size ? &u->fields[j].binding : &u->fields[j].label;
                    if (name->text.size && !nmf_text_is(name->text, "_"))
                        s->local(name, s->user);
                }
            }
            found = search_statements(s, v->as.handler.body);
            if (s->scope)
                s->scope(false, s->user);
            break;
        }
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
    if (nmf_ast_behavior_items(items))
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

static bool calls_named(const nmf_ast_stmt_t *s, void *user)
{
    return s->kind == NMF_STMT_CALL && nmf_text_equal(nmf_ast_callee(s->as.call), *(nmf_text_t *)user);
}
bool nmf_ast_behavior_calls(nmf_ast_items_t items, nmf_text_t name)
{
    /* The handlers of the graph and of its states, not those of graphs
     * nested in it. */
    const nmf_ast_search_t search = {.statement = calls_named, .user = &name, .shallow = true};
    if (nmf_ast_search_items(&search, items))
        return true;
    for (size_t i = 0; i < items.count; i++) {
        nmf_ast_items_t states;
        if ((items.data[i]->kind == NMF_ITEM_FSM || items.data[i]->kind == NMF_ITEM_STATE) &&
            nmf_ast_item_children(items.data[i], &states) && nmf_ast_behavior_calls(states, name))
            return true;
    }
    return false;
}

bool nmf_ast_behavior_beside(nmf_ast_items_t items, const nmf_ast_item_t *v)
{
    switch (v->kind) {
    case NMF_ITEM_NODE:
        return !nmf_ast_behavior_calls(items, v->as.node.name.text);
    case NMF_ITEM_GRAPH:
    case NMF_ITEM_GENERATE:
    case NMF_ITEM_CONNECT:
    case NMF_ITEM_ACTIVATION:
    case NMF_ITEM_FLOW:
    case NMF_ITEM_OPERATION:
    case NMF_ITEM_EXPOSE:
    case NMF_ITEM_PULSE:
    case NMF_ITEM_WIRE:
        return true;
    default:
        return false;
    }
}

bool nmf_ast_behavior_items(nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++)
        switch (items.data[i]->kind) {
        case NMF_ITEM_HANDLER:
        case NMF_ITEM_REG:
        case NMF_ITEM_LIFECYCLE:
        case NMF_ITEM_ORDER:
        case NMF_ITEM_TIMER:
        case NMF_ITEM_FSM:
            return true;
        default:
            break;
        }
    return false;
}
