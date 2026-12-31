#ifndef NMF_TESTS_TREE_DUMP_H
#define NMF_TESTS_TREE_DUMP_H

/* A syntax tree written out as JSON, so that a test can record all of it in
 * one digest. Member names and their order are what the goldens were taken
 * with; changing either changes every digest. */
#include "../src/language/ast.h"
#include "../src/model/common.h"
#include "../src/model/json.h"

#include <stdlib.h>
#include <string.h>

typedef struct tree {
    yyjson_mut_doc *doc;
    bool failed;
    bool detailed; /* Preserve the older corpus digest format unless requested. */
} tree_t;

typedef yyjson_mut_val json_t;

static json_t *checked(tree_t *t, json_t *v)
{
    if (!v)
        t->failed = true;
    return v;
}
static json_t *object(tree_t *t)
{
    return checked(t, yyjson_mut_obj(t->doc));
}
static json_t *array(tree_t *t)
{
    return checked(t, yyjson_mut_arr(t->doc));
}
static json_t *string(tree_t *t, nmf_text_t s)
{
    return checked(t, yyjson_mut_strncpy(t->doc, s.data, s.size));
}
static void put(tree_t *t, json_t *o, const char *key, json_t *v)
{
    if (!v || !yyjson_mut_obj_add_val(t->doc, o, key, v))
        t->failed = true;
}
static void put_name(tree_t *t, json_t *o, const char *key, nmf_ast_name_t name)
{
    put(t, o, key, string(t, name.text));
}
/* A type where a declared type may be named, with its qualifier when it
 * has one. */
static void type_args(tree_t *t, json_t *o, const nmf_type_args_t *args);
static void put_type_ref(tree_t *t, json_t *o, nmf_ast_type_ref_t type)
{
    if (type.qualifier.text.data)
        put_name(t, o, "type_qualifier", type.qualifier);
    put_name(t, o, "type", type.name);
    type_args(t, o, type.args);
}
static void put_kind(tree_t *t, json_t *o, const char *kind)
{
    put(t, o, "kind", checked(t, yyjson_mut_str(t->doc, kind)));
}
static void append(tree_t *t, json_t *a, json_t *v)
{
    if (!v || !yyjson_mut_arr_append(a, v))
        t->failed = true;
}

static void type_args(tree_t *t, json_t *o, const nmf_type_args_t *args)
{
    if (!args)
        return;
    json_t *types = array(t);
    for (size_t i = 0; i < args->count; ++i) {
        json_t *type = object(t);
        put_type_ref(t, type, args->items[i]);
        append(t, types, type);
    }
    put(t, o, "type_arguments", types);
}

static json_t *expression(tree_t *t, const nmf_ast_expr_t *e);

static json_t *value(tree_t *t, const nmf_ast_value_t *v)
{
    json_t *o;
    if (v->resource) {
        o = object(t);
        put_name(t, o, "bytes_file", v->resource->path);
        return o;
    }
    switch (v->kind) {
    case NMF_VALUE_NONE:
        return checked(t, yyjson_mut_null(t->doc));
    case NMF_VALUE_BOOL:
        return checked(t, yyjson_mut_bool(t->doc, v->as.boolean));
    case NMF_VALUE_UNSIGNED:
        return checked(t, yyjson_mut_uint(t->doc, v->as.unsigned_integer));
    case NMF_VALUE_SIGNED:
        return checked(t, yyjson_mut_sint(t->doc, v->as.signed_integer));
    case NMF_VALUE_WIDE:
        o = object(t);
        put(t, o, v->negative_magnitude ? "$negative" : "$positive",
            checked(t, yyjson_mut_uint(t->doc, v->as.unsigned_integer)));
        return o;
    case NMF_VALUE_REAL:
        return checked(t, yyjson_mut_real(t->doc, v->as.real));
    case NMF_VALUE_REF:
        o = object(t);
        if (memchr(v->as.text.data, 0, v->as.text.size)) {
            json_t *path = array(t);
            for (size_t start = 0, i = 0; i <= v->as.text.size; ++i)
                if (i == v->as.text.size || !v->as.text.data[i]) {
                    append(t, path, string(t, (nmf_text_t){v->as.text.data + start, i - start}));
                    start = i + 1;
                }
            put(t, o, "$path", path);
        } else
            put(t, o, "$object", string(t, v->as.text));
        if (v->port)
            put(t, o, v->port->output ? "$out" : "$in", string(t, v->port->name));
        return o;
    case NMF_VALUE_STRING:
        return string(t, v->as.text);
    case NMF_VALUE_TIME:
        o = object(t);
        put(t, o, "$time", checked(t, yyjson_mut_real(t->doc, v->as.real)));
        return o;
    case NMF_VALUE_ANGLE:
        o = object(t);
        put(t, o, "$angle", checked(t, yyjson_mut_real(t->doc, v->as.real)));
        return o;
    case NMF_VALUE_BYTES:
    case NMF_VALUE_GUID:
        o = object(t);
        put(t, o, v->kind == NMF_VALUE_BYTES ? "$bytes" : "$guid", string(t, v->as.text));
        return o;
    case NMF_VALUE_ARRAY:
        o = array(t);
        for (size_t i = 0; i < v->as.array.count; i++)
            append(t, o, value(t, v->as.array.items[i]));
        return o;
    case NMF_VALUE_RECORD:
        o = object(t);
        for (size_t i = 0; i < v->as.record.count; i++) {
            json_t *key = string(t, v->as.record.fields[i].key);
            json_t *item = value(t, v->as.record.fields[i].value);
            if (!key || !item || !yyjson_mut_obj_add(o, key, item))
                t->failed = true;
        }
        return o;
    case NMF_VALUE_EXPRESSION:
        return expression(t, v->as.expression);
    case NMF_VALUE_TYPE:
        o = object(t);
        if (v->as.type.qualifier.text.data)
            put(t, o, "qualifier", string(t, v->as.type.qualifier.text));
        put(t, o, "$type", string(t, v->as.type.name.text));
        return o;
    }
    return NULL;
}


static json_t *arguments(tree_t *t, nmf_ast_arguments_t list)
{
    json_t *a = array(t);
    for (size_t i = 0; i < list.count; i++) {
        json_t *argument = expression(t, list.items[i].value);
        if (list.items[i].key) {
            json_t *pair = object(t);
            put(t, pair, "key", expression(t, list.items[i].key));
            put(t, pair, "value", argument);
            argument = pair;
        }
        append(t, a, argument);
    }
    return a;
}

static json_t *unpack_fields(tree_t *t, const nmf_unpack_t *unpack)
{
    json_t *fields = array(t);
    for (size_t i = 0; i < unpack->count; ++i) {
        json_t *f = object(t);
        put_name(t, f, "label", unpack->fields[i].label);
        if (unpack->fields[i].binding.text.data)
            put_name(t, f, "binding", unpack->fields[i].binding);
        append(t, fields, f);
    }
    return fields;
}

static json_t *pattern_bindings(tree_t *t, const nmf_match_arm_t *arm)
{
    json_t *bindings = array(t);
    for (size_t j = 0; j < arm->count; ++j)
        append(t, bindings, arm->unpacks && arm->unpacks[j] ? unpack_fields(t, arm->unpacks[j])
                                                            : string(t, arm->bindings[j].text));
    return bindings;
}

static json_t *expression(tree_t *t, const nmf_ast_expr_t *e)
{
    if (e->mode) {
        nmf_ast_expr_t value = *e;
        value.mode = NMF_ARG_VALUE;
        json_t *wrapped = object(t);
        put(t, wrapped, nmf_arg_prefix(e->mode), expression(t, &value));
        return wrapped;
    }
    json_t *o;
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        return value(t, e->as.value);
    case NMF_EXPR_LIST:
        o = array(t);
        for (size_t i = 0; i < e->as.list.count; i++)
            append(t, o, expression(t, e->as.list.items[i]));
        return o;
    case NMF_EXPR_UNARY: {
        char op[2] = {e->as.unary.op, 0};
        o = object(t);
        put(t, o, "expr", checked(t, yyjson_mut_str(t->doc, "unary")));
        put(t, o, "op", checked(t, yyjson_mut_strcpy(t->doc, op)));
        put(t, o, "value", expression(t, e->as.unary.operand));
        return o;
    }
    case NMF_EXPR_BINARY:
        o = object(t);
        put(t, o, "expr", checked(t, yyjson_mut_str(t->doc, "binary")));
        put(t, o, "op", checked(t, yyjson_mut_str(t->doc, e->as.binary.op)));
        put(t, o, "left", expression(t, e->as.binary.left));
        put(t, o, "right", expression(t, e->as.binary.right));
        return o;
    case NMF_EXPR_CONDITIONAL:
        o = object(t);
        put(t, o, "expr", checked(t, yyjson_mut_str(t->doc, "conditional")));
        put(t, o, "condition", expression(t, e->as.conditional.condition));
        put(t, o, "then", expression(t, e->as.conditional.then));
        put(t, o, "else", expression(t, e->as.conditional.otherwise));
        return o;
    case NMF_EXPR_PATH: {
        /* The historical digest stores calls and ports outside the chain. */
        json_t *access = array(t);
        o = object(t);
        if (e->saved_anchor)
            put_kind(t, o, "saved_anchor");
        type_args(t, o, e->type_args);
        const nmf_value_expr_t *v = e->value_expr;
        if (v && v->subject) {
            put(t, o, "match", expression(t, v->subject));
            json_t *arms = array(t);
            for (size_t i = 0; i < v->count; ++i) {
                const nmf_match_arm_t *arm = v->arms + i;
                json_t *entry = object(t);
                put_name(t, entry, "constructor", arm->name);
                put(t, entry, "bindings", pattern_bindings(t, arm));
                put(t, entry, "result", expression(t, arm->value));
                append(t, arms, entry);
            }
            put(t, o, "arms", arms);
            return o;
        }
        if (v) {
            json_t *made = object(t);
            put_type_ref(t, made, v->make);
            put(t, o, v->record ? "record" : "make", made);
        }
        if (e->as.path.base)
            put(t, o, "base", expression(t, e->as.path.base));
        else
            put_name(t, o, "name", e->as.path.name);
        for (size_t i = 0; i < e->as.path.count; i++) {
            const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            json_t *link;
            switch (step->kind) {
            case NMF_POSTFIX_CALL:
                if (t->detailed) {
                    link = object(t);
                    put(t, link, "call", arguments(t, step->as.call));
                    append(t, access, link);
                    break;
                }
                put(t, o, "args", arguments(t, step->as.call));
                break;
            case NMF_POSTFIX_INDEX:
                link = object(t);
                put(t, link, "index", expression(t, step->as.index));
                if (step->column.text.data)
                    put_name(t, link, "column", step->column);
                append(t, access, link);
                break;
            case NMF_POSTFIX_MEMBER:
                link = object(t);
                put_name(t, link, "member", step->as.member);
                append(t, access, link);
                break;
            case NMF_POSTFIX_PORT:
                if (t->detailed) {
                    link = object(t);
                    put_name(t, link, "port", step->as.port.lane);
                    put(t, link, "index", expression(t, step->as.port.index));
                    append(t, access, link);
                    break;
                }
                put_name(t, o, "port", step->as.port.lane);
                put(t, o, "index", expression(t, step->as.port.index));
                break;
            }
        }
        if (access && yyjson_mut_arr_size(access))
            put(t, o, "access", access);
        return o;
    }
    }
    return NULL;
}

/* "prototype" is the last segment; "qualifier" joins the ones before it. */
static void put_type(tree_t *t, json_t *o, nmf_ast_type_name_t type)
{
    if (!type.count)
        return;
    put_name(t, o, "prototype", type.segments[type.count - 1]);
    if (type.count == 1)
        return;
    nmf_buffer_t qualifier = {0};
    for (size_t i = 0; i + 1 < type.count; i++) {
        if (i)
            nmf_append(&qualifier, ".", 1);
        nmf_append(&qualifier, type.segments[i].text.data, type.segments[i].text.size);
    }
    if (qualifier.failed)
        t->failed = true;
    else
        put(t, o, "qualifier",
            checked(t, yyjson_mut_strncpy(t->doc, qualifier.data, qualifier.size)));
    free(qualifier.data);
}

static void put_range(tree_t *t, json_t *o, nmf_ast_range_t r)
{
    put(t, o, "start", expression(t, r.start));
    put(t, o, "inclusive", checked(t, yyjson_mut_bool(t->doc, r.inclusive)));
    put(t, o, "end", expression(t, r.end));
    if (r.step)
        put(t, o, "step", expression(t, r.step));
}

static json_t *block(tree_t *t, nmf_ast_block_t body);

static json_t *statement(tree_t *t, const nmf_ast_stmt_t *s)
{
    json_t *o = object(t);
    if (s->action_call)
        put(t, o, "action", checked(t, yyjson_mut_bool(t->doc, true)));
    if (s->guard)
        put(t, o, "guard", block(t, *s->guard));
    if (s->payload)
        put(t, o, "payload", expression(t, s->payload));
    switch (s->kind) {
    case NMF_STMT_IF:
        put(t, o, "value", expression(t, s->as.branch.condition));
        put(t, o, "body", block(t, s->as.branch.then));
        if (s->as.branch.has_else)
            put(t, o, "else", block(t, s->as.branch.otherwise));
        put_kind(t, o, "if");
        break;
    case NMF_STMT_IF_LET:
        put(t, o, "pattern", checked(t, yyjson_mut_str(t->doc, s->as.if_let.err ? "Err" : "Ok")));
        put_name(t, o, "name", s->as.if_let.name);
        put(t, o, "value", expression(t, s->as.if_let.value));
        put(t, o, "body", block(t, s->as.if_let.then));
        if (s->as.if_let.has_else)
            put(t, o, "else", block(t, s->as.if_let.otherwise));
        put_kind(t, o, "if_let");
        break;
    case NMF_STMT_UPDATE:
        put(t, o, "body", block(t, s->as.update));
        put_kind(t, o, "update");
        break;
    case NMF_STMT_CASE: {
        json_t *arms = array(t);
        put(t, o, "value", expression(t, s->as.select.value));
        put(t, o, "arms", arms);
        for (size_t i = 0; i < s->as.select.arm_count; i++) {
            const nmf_ast_case_arm_t *arm = &s->as.select.arms[i];
            json_t *entry = object(t), *labels = array(t);
            for (size_t j = 0; j < arm->label_count; j++)
                append(t, labels, expression(t, arm->labels[j]));
            put(t, entry, "labels", labels);
            put(t, entry, "body", block(t, arm->body));
            append(t, arms, entry);
        }
        if (s->as.select.has_default)
            put(t, o, "else", block(t, s->as.select.fallback));
        put_kind(t, o, "case");
        break;
    }
    case NMF_STMT_FOR:
        put_name(t, o, "name", s->as.loop.name);
        put_range(t, o, s->as.loop.range);
        put(t, o, "body", block(t, s->as.loop.body));
        put_kind(t, o, "for");
        break;
    case NMF_STMT_EMIT:
        if (s->as.emit->kind == NMF_EXPR_PATH && !s->as.emit->as.path.count)
            put_name(t, o, "name", s->as.emit->as.path.name);
        else
            put(t, o, "target", expression(t, s->as.emit));
        if (s->loops)
            put(t, o, "loops", checked(t, yyjson_mut_bool(t->doc, true)));
        if (s->then_count) {
            json_t *successors = array(t);
            for (size_t i = 0; i < s->then_count; ++i) {
                json_t *next = object(t);
                put(t, next, "out", expression(t, s->thens[i].port));
                put(t, next, "body", block(t, s->thens[i].body));
                append(t, successors, next);
            }
            put(t, o, "then", successors);
        }
        put_kind(t, o, "emit");
        break;
    case NMF_STMT_CALL:
        put(t, o, "value", expression(t, s->as.call));
        put_kind(t, o, "call");
        break;
    case NMF_STMT_AFTER:
        put_name(t, o, "name", s->as.after.name);
        put(t, o, "arguments", arguments(t, s->as.after.arguments));
        put_kind(t, o, "after");
        break;
    case NMF_STMT_GOTO:
    case NMF_STMT_CANCEL:
        put_name(t, o, "name", s->as.target);
        put_kind(t, o, s->kind == NMF_STMT_GOTO ? "goto" : "cancel");
        break;
    case NMF_STMT_MATCH: {
        put_kind(t, o, "match");
        put(t, o, "subject", expression(t, s->as.match.subject));
        json_t *arms = array(t);
        for (size_t i = 0; i < s->as.match.count; ++i) {
            const nmf_match_arm_t *arm = s->as.match.arms + i;
            json_t *entry = object(t);
            put_name(t, entry, "name", arm->name);
            put(t, entry, "bindings", pattern_bindings(t, arm));
            put(t, entry, "body", block(t, *arm->body));
            append(t, arms, entry);
        }
        put(t, o, "arms", arms);
        break;
    }
    case NMF_STMT_REJECT:
        put_kind(t, o, "reject");
        break;
    case NMF_STMT_WRITE:
        put_kind(t, o, "write");
        put(t, o, "value", expression(t, s->as.call));
        break;
    case NMF_STMT_RETURN:
        put_kind(t, o, "return");
        break;
    case NMF_STMT_LET:
        if (s->unpack)
            put(t, o, "unpack", unpack_fields(t, s->unpack));
        else
            put_name(t, o, "name", s->as.let.name);
        if (s->as.let.annotation.args || s->as.let.annotation.qualifier.text.data)
            put_type_ref(t, o, s->as.let.annotation);
        else if (s->as.let.type.text.data)
            put_name(t, o, "type", s->as.let.type);
        put(t, o, "value", expression(t, s->as.let.value));
        put_kind(t, o, "let");
        break;
    case NMF_STMT_ASSIGN:
        put_name(t, o, "name", s->as.assign.name);
        if (s->as.assign.compound) {
            char op[2] = {s->as.assign.compound, 0};
            put(t, o, "compound", checked(t, yyjson_mut_strcpy(t->doc, op)));
        }
        if (s->as.assign.declares)
            put(t, o, "let", checked(t, yyjson_mut_bool(t->doc, true)));
        put(t, o, "value", expression(t, s->as.assign.value));
        put_kind(t, o, "assign");
        break;
    }
    return o;
}

static json_t *block(tree_t *t, nmf_ast_block_t body)
{
    json_t *a = array(t);
    for (size_t i = 0; i < body.count; i++)
        append(t, a, statement(t, body.items[i]));
    return a;
}

static json_t *items(tree_t *t, nmf_ast_items_t list);
static json_t *records(tree_t *t, const nmf_ast_record_t *list, size_t count);

static json_t *root(tree_t *t, const nmf_ast_root_t *r);

/* A function of an operation: its inputs' types and its result's. */
static json_t *function(tree_t *t, const nmf_ast_function_t *f)
{
    json_t *entry = object(t), *inputs = array(t), *result = object(t);
    for (size_t j = 0; j < f->input_count; j++) {
        json_t *input = object(t);
        put_type_ref(t, input, f->inputs[j]);
        append(t, inputs, input);
    }
    put_type_ref(t, result, f->result);
    put(t, entry, "inputs", inputs);
    put(t, entry, "result", result);
    return entry;
}

static json_t *dependency(tree_t *t, const nmf_dependency_t *d)
{
    json_t *o = object(t);
    if (d->kind)
        put_kind(t, o, nmf_dep_word(d->kind));
    put_name(t, o, "name", d->name);
    if (d->type.name.text.data)
        put_type_ref(t, o, d->type);
    if (d->argument)
        put(t, o, "argument", expression(t, d->argument));
    return o;
}

static json_t *dependencies(tree_t *t, nmf_dependencies_t list)
{
    json_t *result = array(t);
    for (size_t i = 0; i < list.count; ++i)
        append(t, result, dependency(t, list.items + i));
    return result;
}

static json_t *item(tree_t *t, const nmf_ast_item_t *v)
{
    static const char *const lanes[] = {"in", "out", "local", "setting", "target"};
    json_t *o = object(t);
    if (t->detailed && v->annotations) {
        json_t *attrs = object(t);
        for (size_t i = 0; i < v->annotations->count; ++i) {
            const nmf_ast_attribute_t *a = v->annotations->items + i;
            put(t, attrs, a->name.text.data, value(t, a->value));
        }
        put(t, o, "annotations", attrs);
    }
    if (v->exported)
        put(t, o, "export", checked(t, yyjson_mut_str(t->doc, v->writable ? "inout" : "yes")));
    if (v->flat)
        put(t, o, "inline", checked(t, yyjson_mut_bool(t->doc, true)));
    switch (v->kind) {
    case NMF_ITEM_VIEW:
    case NMF_ITEM_BINDING:
        if (v->kind == NMF_ITEM_VIEW)
            put_kind(t, o, "view");
        put(t, o, "binding", dependency(t, &v->as.binding.declaration));
        put(t, o, "fields", dependencies(t, v->as.binding.fields));
        break;
    case NMF_ITEM_FSM:
        put_name(t, o, "name", v->as.fsm.name);
        put_name(t, o, "initial", v->as.fsm.initial);
        put(t, o, "items", items(t, v->as.fsm.items));
        put_kind(t, o, "fsm");
        break;
    case NMF_ITEM_STATE:
    case NMF_ITEM_GRAPH:
        if (v->as.graph.arguments.count)
            put(t, o, "arguments", arguments(t, v->as.graph.arguments));
        if (v->as.graph.bindings.count)
            put(t, o, "bindings", dependencies(t, v->as.graph.bindings));
        put_name(t, o, "name", v->as.graph.name);
        if (v->as.graph.records)
            put(t, o, "records", records(t, v->as.graph.records, v->as.graph.record_count));
        else
            put(t, o, "items", items(t, v->as.graph.items));
        put_kind(t, o, v->kind == NMF_ITEM_STATE ? "state" : "graph");
        break;
    case NMF_ITEM_ENTER:
    case NMF_ITEM_EXIT:
        put(t, o, "body", block(t, v->as.body));
        put_kind(t, o, v->kind == NMF_ITEM_ENTER ? "enter" : "exit");
        break;
    case NMF_ITEM_EXTERN_OBJECT:
        put_name(t, o, "name", v->as.extern_object.name);
        put_name(t, o, "type", v->as.extern_object.type);
        put(t, o, "value", expression(t, v->as.extern_object.value));
        put_kind(t, o, "extern_object");
        break;
    case NMF_ITEM_DECLARATION:
        put_kind(t, o, "declared_in_place");
        put(t, o, "definition", root(t, v->as.definition));
        break;
    case NMF_ITEM_EXTERN_ARRAY: {
        json_t *columns = array(t);
        put_name(t, o, "name", v->as.extern_array.name);
        put(t, o, "object", expression(t, v->as.extern_array.object));
        put(t, o, "columns", columns);
        for (size_t i = 0; i < v->as.extern_array.column_count; i++) {
            json_t *column = object(t);
            put_name(t, column, "name", v->as.extern_array.columns[i].name);
            put_name(t, column, "type", v->as.extern_array.columns[i].type);
            append(t, columns, column);
        }
        put_kind(t, o, "extern_array");
        break;
    }
    case NMF_ITEM_REPLACE:
        put_name(t, o, "old", v->as.replace.old);
        put_name(t, o, "name", v->as.replace.name);
        put(t, o, "body", block(t, v->as.replace.body));
        put_kind(t, o, "replace");
        break;
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST:
        put_name(t, o, "name", v->as.variable.name);
        if (v->as.variable.type.text.data)
            put_name(t, o, "type", v->as.variable.type);
        if (v->as.variable.value)
            put(t, o, "value", expression(t, v->as.variable.value));
        put_kind(t, o, v->kind == NMF_ITEM_REG ? "reg" : "const");
        break;
    case NMF_ITEM_LIFECYCLE:
        put_name(t, o, "start", v->as.lifecycle.start);
        put_name(t, o, "stop", v->as.lifecycle.stop);
        put_kind(t, o, "lifecycle");
        break;
    case NMF_ITEM_TIMER: {
        put_kind(t, o, "timer");
        put_name(t, o, "name", v->as.timer.name);
        put_name(t, o, "clock", v->as.timer.clock);
        json_t *parameters = array(t);
        for (size_t i = 0; i < v->as.timer.parameter_count; i++) {
            json_t *parameter = object(t);
            put_name(t, parameter, "name", v->as.timer.parameters[i].name);
            put_name(t, parameter, "type", v->as.timer.parameters[i].type);
            append(t, parameters, parameter);
        }
        put(t, o, "parameters", parameters);
        put(t, o, "body", block(t, v->as.timer.body));
        break;
    }
    case NMF_ITEM_ORDER: {
        nmf_ast_qualified_name_t paths[] = {v->as.order.before, v->as.order.after};
        for (size_t i = 0; i < 2; i++) {
            json_t *path = array(t);
            for (size_t j = 0; j < paths[i].count; j++)
                append(t, path, string(t, paths[i].segments[j].text));
            put(t, o, i ? "after" : "before", path);
        }
        put_kind(t, o, "order");
        break;
    }
    case NMF_ITEM_ACTIVATION:
    case NMF_ITEM_FLOW: {
        put_kind(t, o, v->kind == NMF_ITEM_FLOW ? "route" : "activation");
        if (v->as.flow.name.text.data)
            put_name(t, o, "name", v->as.flow.name);
        if (v->as.flow.visits)
            put(t, o, "visits", value(t, v->as.flow.visits));
        put(t, o, "source", expression(t, v->as.flow.source));
        if (v->as.flow.loops)
            put(t, o, "loops", checked(t, yyjson_mut_bool(t->doc, true)));
        json_t *routes = array(t);
        const nmf_ast_route_t *path;
        for (size_t i = 0; (path = nmf_ast_flow_route(v, i)); ++i) {
            json_t *arm = object(t), *steps = array(t);
            if (v->as.flow.count && !v->as.flow.choices[i].otherwise)
                put(t, arm, "case", checked(t, yyjson_mut_sint(t->doc, v->as.flow.choices[i].label)));
            for (size_t j = 0; j < path->count; ++j)
                append(t, steps, expression(t, path->steps[j]));
            put(t, arm, "steps", steps);
            append(t, routes, arm);
        }
        put(t, o, v->as.flow.count ? "choices" : "routes", routes);
        break;
    }
    case NMF_ITEM_HANDLER:
        if (v->as.handler.unpack)
            put(t, o, "payload", unpack_fields(t, v->as.handler.unpack));
        else if (v->as.handler.payload.text.data)
            put_name(t, o, "payload", v->as.handler.payload);
        if (v->as.handler.name.text.data)
            put_name(t, o, "name", v->as.handler.name);
        put(t, o, "event", expression(t, v->as.handler.event));
        put(t, o, "body", block(t, v->as.handler.body));
        put_kind(t, o, "on");
        break;
    case NMF_ITEM_GENERATE:
        put_name(t, o, "name", v->as.generate.name);
        put_name(t, o, "variable", v->as.generate.variable);
        put_range(t, o, v->as.generate.range);
        put(t, o, "items", items(t, v->as.generate.items));
        put_kind(t, o, "generate");
        break;
    case NMF_ITEM_REF:
        put_name(t, o, "type", v->as.ref.object);
        if (v->as.ref.prototype_guid)
            put(t, o, "prototype_guid", value(t, v->as.ref.prototype_guid));
        else
            put_type(t, o, v->as.ref.type);
        put_name(t, o, "name", v->as.ref.name);
        put(t, o, "value", expression(t, v->as.ref.selector));
        put_kind(t, o, "ref");
        break;
    case NMF_ITEM_DELETE:
    case NMF_ITEM_DELETE_REGION:
        put_name(t, o, "name", v->as.remove);
        put_kind(t, o, v->kind == NMF_ITEM_DELETE ? "delete" : "delete_region");
        break;
    case NMF_ITEM_PULSE:
        if (v->payload_type.name.text.data)
            put_type_ref(t, o, v->payload_type);
        put_name(t, o, "name", v->as.pulse);
        put_kind(t, o, "pulse");
        break;
    case NMF_ITEM_WIRE:
        put_name(t, o, "name", v->as.wire.name);
        put_type_ref(t, o, v->as.wire.type);
        put(t, o, "value", expression(t, v->as.wire.value));
        put_kind(t, o, "wire");
        break;
    case NMF_ITEM_EXPOSE:
        if (v->as.expose.binding)
            put(t, o, v->as.expose.output ? "writes" : "from", expression(t, v->as.expose.binding));
        put_name(t, o, "name", v->as.expose.name);
        put(t, o, "parameter", expression(t, v->as.expose.parameter));
        put_kind(t, o, v->as.expose.output ? "expose_pout" : "expose_pin");
        break;
    case NMF_ITEM_CONNECT:
        put(t, o, "from", expression(t, v->as.connect.from));
        put(t, o, "to", expression(t, v->as.connect.to));
        if (v->as.connect.file_id || (t->detailed && v->as.connect.delays)) {
            put_name(t, o, "name", v->as.connect.name);
            put(t, o, "file_id", checked(t, yyjson_mut_uint(t->doc, v->as.connect.file_id)));
            put(t, o, "delays", value(t, v->as.connect.delays));
        }
        put_kind(t, o, "connect");
        break;
    case NMF_ITEM_NODE:
        put_name(t, o, "name", v->as.node.name);
        if (v->as.node.prototype_guid)
            put(t, o, "prototype_guid", value(t, v->as.node.prototype_guid));
        else
            put_type(t, o, v->as.node.type);
        if (v->as.node.suffix && (!v->as.node.operation.text.data || !v->as.node.type.count ||
            !nmf_text_is(v->as.node.type.segments[v->as.node.type.count-1].text, "Op")))
            type_args(t, o, v->as.node.suffix);
        else if (v->as.node.operation.text.data)
            put_name(t, o, "operation", v->as.node.operation);
        if (v->as.node.positional)
            put(t, o, "positional", checked(t, yyjson_mut_bool(t->doc, true)));
        if (v->as.node.has_arguments)
            put(t, o, "arguments", arguments(t, v->as.node.arguments));
        if (v->as.node.alias.text.data)
            put_name(t, o, "alias", v->as.node.alias);
        if (v->as.node.destination)
            put(t, o, "writes", expression(t, v->as.node.destination));
        if (v->as.node.exact)
            put(t, o, "items", items(t, v->as.node.body));
        if (t->detailed && v->as.node.with_values)
            put(t, o, "with", items(t, v->as.node.body));
        if (v->as.node.priority.present)
            put(t, o, "native_priority", checked(t, yyjson_mut_sint(t->doc, v->as.node.priority.value)));
        put_kind(t, o, "node");
        break;
    case NMF_ITEM_OPERATION: {
        if (v->as.operation.bindings.count)
            put(t, o, "bindings", items(t, v->as.operation.bindings));
        json_t *operation = object(t);
        put_name(t, o, "name", v->as.operation.name);
        put_type_ref(t, operation, v->as.operation.operation);
        put(t, o, "operation", operation);
        put(t, o, "function", function(t, &v->as.operation.function));
        put_kind(t, o, "operation");
        break;
    }
    case NMF_ITEM_GENERATED:
        put_name(t, o, "name", v->as.generated);
        put_kind(t, o, "generate_scope");
        break;
    case NMF_ITEM_CLOCK_WAVE:
        put_name(t, o, "name", v->as.resource);
        put_kind(t, o, "clock_wave");
        break;
    case NMF_ITEM_PORT:
        if (v->as.port.override_index)
            put(t, o, "index", expression(t, v->as.port.override_index));
        else if (v->as.port.name.text.data)
            put_name(t, o, "name", v->as.port.name);
        if (t->detailed) {
            put(t, o, "pulse", checked(t, yyjson_mut_bool(t->doc, v->as.port.pulse)));
            if (v->as.port.absent)
                put(t, o, "without", checked(t, yyjson_mut_bool(t->doc, true)));
            if (v->as.port.added)
                put(t, o, "added", checked(t, yyjson_mut_bool(t->doc, true)));
            if (v->as.port.disabled)
                put(t, o, "disabled", checked(t, yyjson_mut_bool(t->doc, true)));
            if (v->as.port.saved_active)
                put(t, o, "saved_active", checked(t, yyjson_mut_bool(t->doc, true)));
            if (v->as.port.label.text.data)
                put_name(t, o, "raw_name", v->as.port.label);
        }
        if (v->as.port.type.name.text.data)
            put_type_ref(t, o, v->as.port.type);
        if (v->as.port.value)
            put(t, o, "value", expression(t, v->as.port.value));
        if (v->as.port.pulse && v->as.port.source_name.text.data)
            put_name(t, o, "pulse_alias", v->as.port.source_name);
        if (v->as.port.alias.text.data)
            put_name(t, o, "alias", v->as.port.alias);
        if (v->as.port.destination)
            put(t, o, "writes", expression(t, v->as.port.destination));
        if (v->as.port.role.text.data)
            put_name(t, o, "object_role", v->as.port.role);
        put_kind(t, o, lanes[v->as.port.lane]);
        break;
    }
    return o;
}

static json_t *items(tree_t *t, nmf_ast_items_t list)
{
    json_t *a = array(t);
    for (size_t i = 0; i < list.count; i++)
        append(t, a, item(t, list.data[i]));
    return a;
}

static json_t *records(tree_t *t, const nmf_ast_record_t *list, size_t count)
{
    json_t *body = array(t);
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_record_t *record = &list[i];
        json_t *entry = object(t);
        put_name(t, entry, "kind", record->object);
        if (record->symbol.text.data)
            put_name(t, entry, "symbol", record->symbol);
        if (record->raw_name) {
            put(t, entry, "file_id", checked(t, yyjson_mut_uint(t->doc, record->file_id)));
            put(t, entry, "raw_name", value(t, record->raw_name));
        }
        if (record->priority.present)
            put(t, entry, "priority", checked(t, yyjson_mut_sint(t->doc, record->priority.value)));
        if (t->detailed) {
            if (!record->raw_name && record->file_id)
                put(t, entry, "file_id", checked(t, yyjson_mut_uint(t->doc, record->file_id)));
            if (record->operation)
                put(t, entry, "operation", value(t, record->operation));
            if (record->cell_type)
                put(t, entry, "cell_type", value(t, record->cell_type));
            if (record->layout_literal)
                put(t, entry, "layout", value(t, record->layout_literal));
            if (record->behavior_state.fields)
                put(t, entry, "state", value(t, record->behavior_state.fields));
            if (record->region_lift)
                put(t, entry, "region", checked(t, yyjson_mut_true(t->doc)));
            if (record->saved_disabled)
                put(t, entry, "disabled", checked(t, yyjson_mut_true(t->doc)));
            if (record->saved_active)
                put(t, entry, "active", checked(t, yyjson_mut_true(t->doc)));
        }
        if (record->item)
            put(t, entry, "item", item(t, record->item));
        else if (record->data)
            put(t, entry, "data", value(t, record->data));
        else
            put_type(t, entry, record->type);
        append(t, body, entry);
    }
    return body;
}

static json_t *attributes(tree_t *t, const nmf_ast_root_t *r)
{
    json_t *o = object(t);
    for (size_t i = 0; i < r->attribute_count; i++) {
        json_t *key = string(t, r->attributes[i].name.text);
        json_t *v = value(t, r->attributes[i].value);
        if (!key || !v || !yyjson_mut_obj_add(o, key, v))
            t->failed = true;
    }
    return o;
}

static json_t *root(tree_t *t, const nmf_ast_root_t *r)
{
    if (r->kind == NMF_ROOT_EXTERN)
        return item(t, r->as.item);
    json_t *o = object(t);
    if (r->exported)
        put(t, o, "export", checked(t, yyjson_mut_bool(t->doc, true)));
    if (r->flat)
        put(t, o, "inline", checked(t, yyjson_mut_bool(t->doc, true)));
    type_args(t, o, r->type_args);
    if (r->parameters.count) {
        json_t *names = array(t), *bounds = array(t);
        for (size_t i = 0; i < r->parameters.count; ++i)
            append(t, names, string(t, r->parameters.items[i].text));
        for (size_t i = 0; i < r->parameters.bound_count; ++i) {
            json_t *entry = object(t);
            put_name(t, entry, "constraint", r->parameters.bounds[i].name);
            put_name(t, entry, "parameter", r->parameters.bounds[i].variable);
            append(t, bounds, entry);
        }
        put(t, o, "type_parameters", names);
        put(t, o, "constraints", bounds);
    }
    if (r->value_decl) {
        const nmf_value_decl_t *v = r->value_decl;
        put_name(t, o, "name", r->name);
        put_kind(t, o, v->refinement ? "refine" : "variant");
        if (v->refinement) {
            put(t, o, "low", checked(t, yyjson_mut_sint(t->doc, v->low)));
            put(t, o, "high", checked(t, yyjson_mut_sint(t->doc, v->high)));
        } else {
            json_t *constructors = array(t);
            for (size_t i = 0; i < v->count; ++i) {
                json_t *entry = object(t);
                put_name(t, entry, "name", v->constructors[i].name);
                type_args(t, entry, &v->constructors[i].fields);
                append(t, constructors, entry);
            }
            put(t, o, "constructors", constructors);
        }
        return o;
    }
    switch (r->kind) {
    case NMF_ROOT_BUNDLE:
        put_kind(t, o, "bundle");
        put_name(t, o, "name", r->name);
        put(t, o, "fields", dependencies(t, r->as.bundle));
        break;
    case NMF_ROOT_SAVED:
        put_kind(t, o, "saved");
        put_name(t, o, "name", r->name);
        put_name(t, o, "role", r->as.saved_kind);
        break;
    case NMF_ROOT_IMPORT:
        put_kind(t, o, r->as.import.mount ? "mount" : "import");
        put(t, o, r->as.import.library ? "library" : "path", string(t, r->as.import.path));
        put_name(t, o, "name", r->name);
        break;
    case NMF_ROOT_CONST:
        put_kind(t, o, "const");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        if (r->as.constant.type.text.data)
            put_name(t, o, "type", r->as.constant.type);
        put(t, o, "value", expression(t, r->as.constant.value));
        break;
    case NMF_ROOT_OVERLAY:
        put_kind(t, o, "overlay");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "selector", expression(t, r->as.overlay.selector));
        put(t, o, "items", items(t, r->as.overlay.items));
        break;
    case NMF_ROOT_SCRIPT:
    case NMF_ROOT_INSTANCE:
        put_kind(t, o, "complete");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        if (r->as.script.host_identity)
            put(t, o, "owner", value(t, r->as.script.host_identity));
        else if (r->as.script.owner_symbol.text.size)
            put_name(t, o, "owner", r->as.script.owner_symbol);
        else
            put(t, o, "owner", value(t, r->as.script.owner));
        if (r->kind == NMF_ROOT_INSTANCE) {
            put_type(t, o, r->as.script.type);
            put(t, o, "arguments", arguments(t, r->as.script.arguments));
        } else
            put(t, o, "items", items(t, r->as.script.items));
        break;
    case NMF_ROOT_EXACT_SCRIPT:
        /* An anchored script is recognised by the absence of "kind". */
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "owner", value(t, r->as.script.owner));
        put(t, o, "records", records(t, r->as.script.records, r->as.script.record_count));
        break;
    case NMF_ROOT_DOCUMENT:
    case NMF_ROOT_OBJECT:
    case NMF_ROOT_CLASS:
        put_kind(t, o, r->kind == NMF_ROOT_CLASS    ? "class"
                       : r->kind == NMF_ROOT_OBJECT ? "instance"
                                                    : "document");
        put(t, o, "attrs", attributes(t, r));
        if (r->name.text.size)
            put_name(t, o, "name", r->name);
        if (r->as.object.type.name.text.size)
            put_type_ref(t, o, r->as.object.type);
        put(t, o, "fields", value(t, r->as.object.fields));
        break;
    case NMF_ROOT_EXACT_OBJECT:
        put_kind(t, o, "object");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put_type_ref(t, o, r->as.object.type);
        put(t, o, "fields", value(t, r->as.object.fields));
        break;
    case NMF_ROOT_EXACT_DOCUMENT:
        put_kind(t, o, "document");
        put(t, o, "attrs", attributes(t, r));
        put(t, o, "records", records(t, r->as.document.records, r->as.document.record_count));
        break;
    case NMF_ROOT_OBJECT_OVERLAY:
        put_kind(t, o, r->as.object_overlay.remove ? "delete_object" : "object_overlay");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "selector", expression(t, r->as.object_overlay.selector));
        if (r->as.object_overlay.remove) break;
        if (r->as.object_overlay.updates.count > 1) {
            put(t, o, "updates", arguments(t, r->as.object_overlay.updates));
            break;
        }
        put(t, o, "target", expression(t, r->as.object_overlay.updates.items[0].key));
        put(t, o, "value", expression(t, r->as.object_overlay.updates.items[0].value));
        break;
    case NMF_ROOT_RECORD:
    case NMF_ROOT_SCHEMA: {
        bool schema = r->kind == NMF_ROOT_SCHEMA;
        put_kind(t, o, schema ? "schema" : "record");
        put_name(t, o, "name", r->name);
        if (schema)
            put_type_ref(t, o, r->as.aggregate.owner);
        json_t *fields = array(t);
        for (size_t i = 0; i < r->as.aggregate.count; ++i) {
            const nmf_field_decl_t *f = &r->as.aggregate.fields[i];
            json_t *entry = object(t);
            put_name(t, entry, "name", f->name);
            put_type_ref(t, entry, f->type);
            if (schema) {
                put(t, entry, "at", checked(t, yyjson_mut_uint(t->doc, f->column)));
                put(t, entry, "parameter", checked(t, yyjson_mut_bool(t->doc, f->parameter)));
            }
            append(t, fields, entry);
        }
        put(t, o, "fields", fields);
        break;
    }
    case NMF_ROOT_INTERFACE:
    case NMF_ROOT_ACTION:
    case NMF_ROOT_BLOCK: {
        json_t *parameters = array(t);
        for (size_t i = 0; i < r->as.block.parameter_count; i++) {
            const nmf_ast_parameter_t *parameter = &r->as.block.parameters[i];
            if (parameter->dependency) {
                append(t, parameters, dependency(t, parameter->dependency));
                continue;
            }
            json_t *entry = object(t);
            put_name(t, entry, "name", parameter->name);
            if (parameter->value_type.name.text.data)
                put_type_ref(t, entry, parameter->value_type);
            else
                put_name(t, entry, "type", parameter->type);
            if (parameter->fallback)
                put(t, entry, "default", expression(t, parameter->fallback));
            append(t, parameters, entry);
        }
        put_kind(t, o, r->kind == NMF_ROOT_ACTION ? (r->as.block.external ? "extern_action" : "action") :
                r->kind == NMF_ROOT_INTERFACE ? "interface" :
                r->as.block.external ? "extern_block" : "block");
        if (r->as.block.implements.name.text.data) {
            json_t *impl = object(t);
            put_type_ref(t, impl, r->as.block.implements);
            put(t, o, "implements", impl);
        }
        if (r->kind == NMF_ROOT_ACTION) {
            if (r->as.block.result.name.text.data)
                put_type_ref(t, o, r->as.block.result);
            put(t, o, "rejects", checked(t, yyjson_mut_bool(t->doc, r->as.block.rejects)));
            if (!r->as.block.external)
                put(t, o, "body", block(t, r->as.block.body));
        }
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "params", parameters);
        put(t, o, "items", items(t, r->as.block.items));
        break;
    }
    case NMF_ROOT_TYPE: {
        static const char *const bodies[] = {"plain", "enum", "flags", "struct"};
        json_t *members = array(t);
        for (size_t i = 0; i < r->as.type.member_count; i++) {
            const nmf_ast_member_t *m = &r->as.type.members[i];
            json_t *entry = object(t);
            put_name(t, entry, "name", m->name);
            if (r->as.type.body == NMF_TYPE_BODY_STRUCT)
                put_type_ref(t, entry, m->type);
            else
                put(t, entry, "value", value(t, m->value));
            append(t, members, entry);
        }
        put_kind(t, o, "extern_type");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "body", checked(t, yyjson_mut_str(t->doc, bodies[r->as.type.body])));
        put(t, o, "members", members);
        break;
    }
    case NMF_ROOT_OPERATION: {
        json_t *functions = array(t);
        for (size_t i = 0; i < r->as.operation.function_count; i++)
            append(t, functions, function(t, &r->as.operation.functions[i]));
        put_kind(t, o, "extern_operation");
        put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "functions", functions);
        break;
    }
    case NMF_ROOT_OPERATION_DEFINITION: {
        json_t *overloads = array(t);
        for (size_t i = 0; i < r->as.operation_definition.count; i++) {
            const nmf_ast_overload_t *overload = &r->as.operation_definition.overloads[i];
            json_t *f = object(t), *parameters = array(t), *result = object(t);
            for (size_t j = 0; j < overload->parameter_count; j++) {
                const nmf_ast_formal_t *parameter = &overload->parameters[j];
                json_t *p = object(t);
                put_name(t, p, "name", parameter->name);
                put_type_ref(t, p, parameter->type);
                append(t, parameters, p);
            }
            put(t, f, "params", parameters);
            put_type_ref(t, result, overload->result);
            put(t, f, "result", result);
            if (overload->body)
                put(t, f, "body", expression(t, overload->body));
            append(t, overloads, f);
        }
        put_kind(t, o, r->as.operation_definition.external ? "extern_operation_definition" : "operation_definition");
        if (r->attribute_count)
            put(t, o, "attrs", attributes(t, r));
        put_name(t, o, "name", r->name);
        put(t, o, "overloads", overloads);
        break;
    }
    case NMF_ROOT_EXTERN:
        break;
    }
    return o;
}

/* The declarations of a graph body as a JSON array of `doc`; NULL when memory
 * runs out. */
static yyjson_mut_val *tree_dump_items(yyjson_mut_doc *doc, nmf_ast_items_t list)
{
    tree_t t = {.doc = doc};
    json_t *converted = items(&t, list);
    return t.failed ? NULL : converted;
}

/* A whole tree; NULL when memory runs out. */
static yyjson_mut_doc *tree_dump_mode(const nmf_ast_t *ast, bool detailed)
{
    tree_t t = {.doc = yyjson_mut_doc_new(NULL), .detailed = detailed};
    if (!t.doc)
        return NULL;
    json_t *roots = array(&t);
    yyjson_mut_doc_set_root(t.doc, roots);
    for (size_t i = 0; roots && i < ast->root_count; i++)
        append(&t, roots, root(&t, ast->roots[i]));
    if (t.failed) {
        yyjson_mut_doc_free(t.doc);
        return NULL;
    }
    return t.doc;
}

static yyjson_mut_doc *tree_dump(const nmf_ast_t *ast)
{
    return tree_dump_mode(ast, false);
}

#endif
