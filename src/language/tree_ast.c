/* The items of a behavior from the JSON tree back to the syntax tree, for
 * the file adapter, which still hands behaviors over in JSON. Text is
 * borrowed from the JSON document and nodes carry no source positions. This
 * file goes away with the JSON tree. */
#include "behavior.h"


#include <string.h>

typedef yyjson_mut_val json_t;

typedef struct reader {
    flow_arena_t *arena;
} reader_t;

static json_t *get(json_t *v, const char *key)
{
    return yyjson_mut_obj_get(v, key);
}
static bool is(json_t *v, const char *kind)
{
    const char *k = yyjson_mut_get_str(get(v, "kind"));
    return k && !strcmp(k, kind);
}
static flow_text_t text(json_t *v)
{
    const char *s = yyjson_mut_get_str(v);
    return s ? (flow_text_t){s, yyjson_mut_get_len(v)} : (flow_text_t){"", 0};
}
static flow_ast_name_t name(json_t *v)
{
    return (flow_ast_name_t){.text = text(v)};
}
/* An optional name keeps a null text when absent. */
static flow_ast_name_t optional(json_t *v)
{
    return yyjson_mut_is_str(v) ? name(v) : (flow_ast_name_t){0};
}
static void *allocate(reader_t *r, size_t count, size_t size)
{
    return flow_arena_alloc(r->arena, (count ? count : 1) * size);
}

static flow_ast_expr_t *expression(reader_t *r, json_t *v);

static flow_ast_expr_t *new_expr(reader_t *r, flow_expr_kind_t kind)
{
    flow_ast_expr_t *e = allocate(r, 1, sizeof(*e));
    if (e)
        e->kind = kind;
    return e;
}
static flow_ast_expr_t *literal(reader_t *r, json_t *v)
{
    flow_ast_expr_t *e = new_expr(r, FLOW_EXPR_VALUE);
    flow_ast_value_t *value = e ? allocate(r, 1, sizeof(*value)) : NULL;
    if (!value)
        return NULL;
    e->as.value = value;
    json_t *time = get(v, "$time"), *bytes = get(v, "$bytes"), *guid = get(v, "$guid");
    if (yyjson_mut_is_bool(v)) {
        value->kind = FLOW_VALUE_BOOL;
        value->as.boolean = yyjson_mut_get_bool(v);
    } else if (yyjson_mut_is_uint(v)) {
        value->kind = FLOW_VALUE_UNSIGNED;
        value->as.unsigned_integer = yyjson_mut_get_uint(v);
    } else if (yyjson_mut_is_sint(v)) {
        value->kind = FLOW_VALUE_SIGNED;
        value->as.signed_integer = yyjson_mut_get_sint(v);
    } else if (yyjson_mut_is_real(v)) {
        value->kind = FLOW_VALUE_REAL;
        value->as.real = yyjson_mut_get_real(v);
    } else if (yyjson_mut_is_str(v)) {
        value->kind = FLOW_VALUE_STRING;
        value->as.text = text(v);
    } else if (yyjson_mut_obj_size(v) == 1 && yyjson_mut_is_real(time)) {
        value->kind = FLOW_VALUE_TIME;
        value->as.real = yyjson_mut_get_real(time);
    } else if (bytes || guid) {
        value->kind = bytes ? FLOW_VALUE_BYTES : FLOW_VALUE_GUID;
        value->as.text = text(bytes ? bytes : guid);
    } else
        value->kind = yyjson_mut_is_null(v) ? FLOW_VALUE_NONE : FLOW_VALUE_RECORD;
    return e;
}
static flow_ast_arguments_t arguments(reader_t *r, json_t *args)
{
    size_t count = yyjson_mut_arr_size(args), i, n;
    flow_ast_argument_t *items = allocate(r, count, sizeof(*items));
    json_t *arg;
    if (!items)
        return (flow_ast_arguments_t){0};
    yyjson_mut_arr_foreach(args, i, n, arg)
    {
        json_t *key = get(arg, "key");
        if (key && yyjson_mut_obj_size(arg) == 2 && get(arg, "value")) {
            items[i].key = expression(r, key);
            items[i].value = expression(r, get(arg, "value"));
        } else
            items[i].value = expression(r, arg);
    }
    return (flow_ast_arguments_t){items, count};
}
static flow_ast_expr_t *expression(reader_t *r, json_t *v)
{
    if (!v)
        return NULL;
    const char *form = yyjson_mut_get_str(get(v, "expr"));
    flow_ast_expr_t *e;
    if (form && !strcmp(form, "binary")) {
        if ((e = new_expr(r, FLOW_EXPR_BINARY))) {
            const char *op = yyjson_mut_get_str(get(v, "op"));
            e->as.binary.op = op ? op : "";
            e->as.binary.left = expression(r, get(v, "left"));
            e->as.binary.right = expression(r, get(v, "right"));
        }
        return e;
    }
    if (form && !strcmp(form, "unary")) {
        if ((e = new_expr(r, FLOW_EXPR_UNARY))) {
            const char *op = yyjson_mut_get_str(get(v, "op"));
            e->as.unary.op = op ? op[0] : 0;
            e->as.unary.operand = expression(r, get(v, "value"));
        }
        return e;
    }
    if (form) {
        if ((e = new_expr(r, FLOW_EXPR_CONDITIONAL))) {
            e->as.conditional.condition = expression(r, get(v, "condition"));
            e->as.conditional.then = expression(r, get(v, "then"));
            e->as.conditional.otherwise = expression(r, get(v, "else"));
        }
        return e;
    }
    if (yyjson_mut_is_arr(v)) {
        size_t count = yyjson_mut_arr_size(v), i, n;
        json_t *item;
        if (!(e = new_expr(r, FLOW_EXPR_LIST)) ||
            !(e->as.list.items = allocate(r, count, sizeof(*e->as.list.items))))
            return NULL;
        yyjson_mut_arr_foreach(v, i, n, item) e->as.list.items[i] = expression(r, item);
        e->as.list.count = count;
        return e;
    }
    if (!yyjson_mut_is_str(get(v, "name")))
        return literal(r, v);
    json_t *args = get(v, "args"), *access = get(v, "access"), *port = get(v, "port"), *step;
    size_t count = (args != NULL) + yyjson_mut_arr_size(access) + (port != NULL), at = 0, i, n;
    flow_ast_postfix_t *chain = allocate(r, count, sizeof(*chain));
    if (!chain || !(e = new_expr(r, FLOW_EXPR_PATH)))
        return NULL;
    e->as.path.name = name(get(v, "name"));
    if (args) {
        chain[at].kind = FLOW_POSTFIX_CALL;
        chain[at++].as.call = arguments(r, args);
    }
    yyjson_mut_arr_foreach(access, i, n, step)
    {
        if (get(step, "member")) {
            chain[at].kind = FLOW_POSTFIX_MEMBER;
            chain[at++].as.member = name(get(step, "member"));
        } else {
            chain[at].kind = FLOW_POSTFIX_INDEX;
            chain[at++].as.index = expression(r, get(step, "index"));
        }
    }
    if (port) {
        chain[at].kind = FLOW_POSTFIX_PORT;
        chain[at].as.port.lane = name(port);
        chain[at++].as.port.index = expression(r, get(v, "index"));
    }
    e->as.path.postfix = chain;
    e->as.path.count = count;
    return e;
}

static flow_ast_block_t block(reader_t *r, json_t *body);

static flow_ast_stmt_t *statement(reader_t *r, json_t *v)
{
    flow_ast_stmt_t *s = allocate(r, 1, sizeof(*s));
    if (!s)
        return NULL;
    json_t *value = get(v, "value");
    if (is(v, "if")) {
        s->kind = FLOW_STMT_IF;
        s->as.branch.condition = expression(r, value);
        s->as.branch.then = block(r, get(v, "body"));
        s->as.branch.has_else = get(v, "else") != NULL;
        s->as.branch.otherwise = block(r, get(v, "else"));
    } else if (is(v, "if_let")) {
        const char *pattern = yyjson_mut_get_str(get(v, "pattern"));
        s->kind = FLOW_STMT_IF_LET;
        s->as.if_let.err = pattern && !strcmp(pattern, "Err");
        s->as.if_let.name = name(get(v, "name"));
        s->as.if_let.value = expression(r, value);
        s->as.if_let.then = block(r, get(v, "body"));
        s->as.if_let.has_else = get(v, "else") != NULL;
        s->as.if_let.otherwise = block(r, get(v, "else"));
    } else if (is(v, "update")) {
        s->kind = FLOW_STMT_UPDATE;
        s->as.update = block(r, get(v, "body"));
    } else if (is(v, "case")) {
        json_t *arms = get(v, "arms"), *arm, *label;
        size_t count = yyjson_mut_arr_size(arms), i, n, j, m;
        flow_ast_case_arm_t *out = allocate(r, count, sizeof(*out));
        s->kind = FLOW_STMT_CASE;
        s->as.select.value = expression(r, value);
        if (!out)
            return NULL;
        yyjson_mut_arr_foreach(arms, i, n, arm)
        {
            json_t *labels = get(arm, "labels");
            out[i].labels = allocate(r, yyjson_mut_arr_size(labels), sizeof(*out[i].labels));
            if (!out[i].labels)
                return NULL;
            yyjson_mut_arr_foreach(labels, j, m, label) out[i].labels[j] = expression(r, label);
            out[i].label_count = yyjson_mut_arr_size(labels);
            out[i].body = block(r, get(arm, "body"));
        }
        s->as.select.arms = out;
        s->as.select.arm_count = count;
        s->as.select.has_default = get(v, "else") != NULL;
        s->as.select.fallback = block(r, get(v, "else"));
    } else if (is(v, "for")) {
        s->kind = FLOW_STMT_FOR;
        s->as.loop.name = name(get(v, "name"));
        s->as.loop.range.start = expression(r, get(v, "start"));
        s->as.loop.range.end = expression(r, get(v, "end"));
        s->as.loop.range.step = expression(r, get(v, "step"));
        s->as.loop.range.inclusive = yyjson_mut_get_bool(get(v, "inclusive"));
        s->as.loop.body = block(r, get(v, "body"));
    } else if (is(v, "emit")) {
        s->kind = FLOW_STMT_EMIT;
        if (get(v, "target"))
            s->as.emit = expression(r, get(v, "target"));
        else if ((s->as.emit = allocate(r, 1, sizeof(*s->as.emit)))) {
            s->as.emit->kind = FLOW_EXPR_PATH;
            s->as.emit->as.path.name = name(get(v, "name"));
        }
    } else if (is(v, "call")) {
        s->kind = FLOW_STMT_CALL;
        s->as.call = expression(r, value);
    } else if (is(v, "after")) {
        s->kind = FLOW_STMT_AFTER;
        s->as.after.name = name(get(v, "name"));
        s->as.after.duration = expression(r, value);
        s->as.after.body = block(r, get(v, "body"));
    } else if (is(v, "goto") || is(v, "cancel")) {
        s->kind = is(v, "goto") ? FLOW_STMT_GOTO : FLOW_STMT_CANCEL;
        s->as.target = name(get(v, "name"));
    } else if (is(v, "let")) {
        s->kind = FLOW_STMT_LET;
        s->as.let.name = name(get(v, "name"));
        s->as.let.type = optional(get(v, "type"));
        s->as.let.value = expression(r, value);
    } else if (is(v, "assign")) {
        const char *compound = yyjson_mut_get_str(get(v, "compound"));
        s->kind = FLOW_STMT_ASSIGN;
        s->as.assign.name = name(get(v, "name"));
        s->as.assign.compound = compound ? compound[0] : 0;
        s->as.assign.value = expression(r, value);
    } else
        s->kind = FLOW_STMT_RETURN;
    return s;
}
static flow_ast_block_t block(reader_t *r, json_t *body)
{
    size_t count = yyjson_mut_arr_size(body), i, n;
    flow_ast_stmt_t **items = allocate(r, count, sizeof(*items));
    json_t *v;
    if (!items)
        return (flow_ast_block_t){0};
    yyjson_mut_arr_foreach(body, i, n, v) items[i] = statement(r, v);
    return (flow_ast_block_t){items, count};
}

static flow_ast_items_t items(reader_t *r, json_t *list);

static flow_ast_item_t *item(reader_t *r, json_t *v)
{
    static const char *const lanes[] = {"in", "out", "local", "setting", "target"};
    flow_ast_item_t *out = allocate(r, 1, sizeof(*out));
    if (!out)
        return NULL;
    for (size_t i = 0; i < sizeof(lanes) / sizeof(*lanes); i++)
        if (is(v, lanes[i])) {
            out->kind = FLOW_ITEM_PORT;
            out->as.port.lane = (flow_port_kind_t)i;
            out->as.port.name = name(get(v, "name"));
            out->as.port.pulse = !get(v, "type");
            out->as.port.type = optional(get(v, "type"));
            out->as.port.value = expression(r, get(v, "value"));
            return out;
        }
    if (is(v, "reg") || is(v, "const")) {
        out->kind = is(v, "reg") ? FLOW_ITEM_REG : FLOW_ITEM_CONST;
        out->as.variable.name = name(get(v, "name"));
        out->as.variable.type = optional(get(v, "type"));
        out->as.variable.value = expression(r, get(v, "value"));
    } else if (is(v, "node")) {
        json_t *qualifier = get(v, "qualifier");
        size_t count = qualifier ? 2 : 1;
        flow_ast_name_t *segments = allocate(r, count, sizeof(*segments));
        if (!segments)
            return NULL;
        if (qualifier)
            segments[0] = name(qualifier);
        segments[count - 1] = name(get(v, "prototype"));
        out->kind = FLOW_ITEM_NODE;
        out->as.node.name = name(get(v, "name"));
        out->as.node.type = (flow_ast_type_name_t){segments, count};
        out->as.node.has_arguments = get(v, "arguments") != NULL;
        out->as.node.arguments = arguments(r, get(v, "arguments"));
        out->as.node.exact = get(v, "items") != NULL;
        out->as.node.body = items(r, get(v, "items"));
    } else if (is(v, "extern_object")) {
        out->kind = FLOW_ITEM_EXTERN_OBJECT;
        out->as.extern_object.name = name(get(v, "name"));
        out->as.extern_object.type = name(get(v, "type"));
        out->as.extern_object.value = expression(r, get(v, "value"));
    } else if (is(v, "extern_array")) {
        json_t *columns = get(v, "columns"), *column;
        size_t count = yyjson_mut_arr_size(columns), i, n;
        out->kind = FLOW_ITEM_EXTERN_ARRAY;
        out->as.extern_array.name = name(get(v, "name"));
        out->as.extern_array.columns = allocate(r, count, sizeof(*out->as.extern_array.columns));
        if (!out->as.extern_array.columns)
            return NULL;
        yyjson_mut_arr_foreach(columns, i, n, column)
        {
            out->as.extern_array.columns[i].name = name(get(column, "name"));
            out->as.extern_array.columns[i].type = name(get(column, "type"));
        }
        out->as.extern_array.column_count = count;
    } else if (is(v, "lifecycle")) {
        out->kind = FLOW_ITEM_LIFECYCLE;
        out->as.lifecycle.start = name(get(v, "start"));
        out->as.lifecycle.stop = name(get(v, "stop"));
    } else if (is(v, "on")) {
        out->kind = FLOW_ITEM_HANDLER;
        out->as.handler.name = name(get(v, "name"));
        out->as.handler.event = expression(r, get(v, "event"));
        out->as.handler.body = block(r, get(v, "body"));
    } else if (is(v, "fsm")) {
        out->kind = FLOW_ITEM_FSM;
        out->as.fsm.name = name(get(v, "name"));
        out->as.fsm.initial = name(get(v, "initial"));
        out->as.fsm.items = items(r, get(v, "items"));
    } else if (is(v, "state") || is(v, "graph")) {
        out->kind = is(v, "state") ? FLOW_ITEM_STATE : FLOW_ITEM_GRAPH;
        out->as.graph.name = name(get(v, "name"));
        out->as.graph.items = items(r, get(v, "items"));
    } else if (is(v, "enter") || is(v, "exit")) {
        out->kind = is(v, "enter") ? FLOW_ITEM_ENTER : FLOW_ITEM_EXIT;
        out->as.body = block(r, get(v, "body"));
    } else
        out->kind = FLOW_ITEM_CONNECT; /* Structural; a behavior rejects it. */
    return out;
}
static flow_ast_items_t items(reader_t *r, json_t *list)
{
    size_t count = yyjson_mut_arr_size(list), i, n;
    flow_ast_item_t **data = allocate(r, count, sizeof(*data));
    json_t *v;
    if (!data)
        return (flow_ast_items_t){0};
    yyjson_mut_arr_foreach(list, i, n, v) data[i] = item(r, v);
    return (flow_ast_items_t){data, count};
}

struct flow_checked_items {
    flow_arena_t arena; /* The syntax tree the behavior was checked from. */
    flow_behavior_t *behavior;
};

nemoflow_status_t flow_core_check_items(yyjson_mut_val *list, flow_checked_items_t **out,
                                        nemoflow_diagnostic_t *r)
{
    flow_checked_items_t *checked = calloc(1, sizeof(*checked));
    *out = NULL;
    if (!checked)
        return flow_core_error(r, NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_MEMORY: allocation failed");
    reader_t reader = {&checked->arena};
    flow_ast_items_t tree = items(&reader, list);
    if (checked->arena.failed) {
        flow_checked_items_destroy(checked);
        return flow_core_error(r, NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_MEMORY: allocation failed");
    }
    const flow_source_t unlocated = {0};
    flow_diagnostics_t diagnostics = {0};
    nemoflow_status_t status = NEMOFLOW_OK;
    checked->behavior = flow_behavior_check(tree, &unlocated, &diagnostics);
    if (!checked->behavior ||
        !flow_behavior_check_conflicts(checked->behavior, &unlocated, &diagnostics))
        status = flow_diagnostics_report(&diagnostics, &unlocated, r);
    flow_diagnostics_release(&diagnostics);
    if (status != NEMOFLOW_OK) {
        flow_checked_items_destroy(checked);
        return status;
    }
    *out = checked;
    return NEMOFLOW_OK;
}

const flow_behavior_t *flow_checked_items_behavior(const flow_checked_items_t *checked)
{
    return checked->behavior;
}

void flow_checked_items_destroy(flow_checked_items_t *checked)
{
    if (!checked)
        return;
    flow_behavior_destroy(checked->behavior);
    flow_arena_release(&checked->arena);
    free(checked);
}
