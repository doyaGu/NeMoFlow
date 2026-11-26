/* Canonical source text of a syntax tree. Formatting a source and parsing the
 * result gives back an equal tree. */
#include "ast.h"
#include "lexer.h"
#include "literal.h"
#include "trivia.h"
#include "../model/number.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct detached_range {
    size_t source_offset, payload_offset;
    struct detached_range *next;
} detached_range_t;

typedef struct detached {
    nmf_arena_t arena;
    nmf_buffer_t payload;
    detached_range_t *first, *last;
    bool has_raw_records;
} detached_t;

typedef struct out {
    nmf_buffer_t *text;
    detached_t *detached;
    nmf_trivia_layout_t *layout;
    const nmf_source_t *source; /* Set only when keeping original token anchors. */
    nmf_ast_call_name_fn call_name;
    void *user;
} out_t;

/* Consecutive fragments before one visible token share a range. */
static out_t before_source(out_t *out)
{
    detached_t *detached = out->detached;
    if (!detached)
        return *out;
    if (!detached->last || detached->last->source_offset != out->text->size) {
        detached_range_t *range = nmf_arena_alloc(&detached->arena, sizeof(*range));
        if (!range)
            detached->payload.failed = true;
        else {
            range->source_offset = out->text->size;
            range->payload_offset = detached->payload.size;
            if (detached->last)
                detached->last->next = range;
            else
                detached->first = range;
            detached->last = range;
        }
    }
    return (out_t){.text = &detached->payload};
}

static void text(out_t *b, const char *s)
{
    nmf_append(b->text, s, strlen(s));
}
static void raw(out_t *b, nmf_ast_name_t name)
{
    nmf_append(b->text, name.text.data, name.text.size);
}
static void indent(out_t *b, unsigned depth)
{
    nmf_printf(b->text, "%*s", (int)(depth * 4), "");
}

static void name(out_t *b, nmf_ast_name_t n)
{
    nmf_literal_write_name(b->text, n.text);
}

/* A type in a place a declared type may be named: `Name` or `Qualifier.Name`. */
static void type_reference(out_t *b, nmf_ast_type_ref_t type)
{
    if (type.qualifier.text.data) {
        name(b, type.qualifier);
        text(b, ".");
    }
    name(b, type.name);
}

static void value(out_t *b, const nmf_ast_value_t *v, unsigned depth)
{
    switch (v->kind) {
    case NMF_VALUE_NONE:
        text(b, "none");
        break;
    case NMF_VALUE_BOOL:
        text(b, v->as.boolean ? "true" : "false");
        break;
    case NMF_VALUE_UNSIGNED:
        if (!v->as.unsigned_integer && b->source && b->source->text[v->span.begin] == '-')
            nmf_trivia_omit(b->layout, v->span.begin); /* Signed integer zero prints as 0. */
        nmf_printf(b->text, "%llu", (unsigned long long)v->as.unsigned_integer);
        break;
    case NMF_VALUE_SIGNED:
        nmf_printf(b->text, "%lld", (long long)v->as.signed_integer);
        break;
    case NMF_VALUE_REAL:
        nmf_literal_write_real(b->text, v->as.real);
        break;
    case NMF_VALUE_TIME: {
        char number[32]; /* sign, 17 digits, decimal point, exponent, unit and NUL */
        int n = nmf_snprintf_c(number, sizeof(number), "%.17gms", v->as.real);
        if (n < 0 || (size_t)n >= sizeof(number))
            b->text->failed = true;
        else
            nmf_append(b->text, number, (size_t)n);
        break;
    }
    case NMF_VALUE_STRING:
        nmf_literal_write_string(b->text, v->as.text);
        break;
    case NMF_VALUE_BYTES:
    case NMF_VALUE_GUID:
        nmf_printf(b->text, "%s\"%s\"", v->kind == NMF_VALUE_BYTES ? "bytes" : "guid",
                   v->as.text.data);
        break;
    case NMF_VALUE_ARRAY:
        text(b, "[");
        for (size_t i = 0; i < v->as.array.count; i++) {
            if (i)
                text(b, ", ");
            value(b, v->as.array.items[i], depth + 1);
        }
        text(b, "]");
        break;
    case NMF_VALUE_RECORD:
        text(b, "{");
        for (size_t i = 0; i < v->as.record.count; i++) {
            text(b, "\n");
            indent(b, depth);
            nmf_literal_write_string(b->text, v->as.record.fields[i].key);
            text(b, ": ");
            value(b, v->as.record.fields[i].value, depth + 1);
            text(b, ",");
        }
        text(b, "\n");
        indent(b, depth ? depth - 1 : 0);
        text(b, "}");
        break;
    case NMF_VALUE_TYPE:
        type_reference(b, v->as.type);
        break;
    }
}

static void expression(out_t *b, const nmf_ast_expr_t *e);

static void arguments(out_t *b, nmf_ast_arguments_t list)
{
    text(b, "(");
    for (size_t i = 0; i < list.count; i++) {
        if (i)
            text(b, ", ");
        if (list.items[i].key) {
            expression(b, list.items[i].key);
            text(b, ": ");
        }
        expression(b, list.items[i].value);
    }
    text(b, ")");
}

static bool unsigned_literal(const nmf_ast_expr_t *e)
{
    if (e->kind != NMF_EXPR_VALUE)
        return false;
    const nmf_ast_value_t *v = e->as.value;
    return v->kind == NMF_VALUE_UNSIGNED ||
           ((v->kind == NMF_VALUE_REAL || v->kind == NMF_VALUE_TIME) && !signbit(v->as.real));
}

static int precedence(const nmf_ast_expr_t *e)
{
    switch (e->kind) {
    case NMF_EXPR_CONDITIONAL: return NMF_PREC_CONDITIONAL;
    case NMF_EXPR_BINARY: return nmf_binary_precedence(e->as.binary.op);
    case NMF_EXPR_UNARY: return NMF_PREC_UNARY;
    default: return NMF_PREC_PRIMARY;
    }
}

static bool path_has_call(const nmf_ast_expr_t *e)
{
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == NMF_POSTFIX_CALL)
            return true;
    return false;
}

static void expression_at(out_t *b, const nmf_ast_expr_t *e, int minimum)
{
    int level = precedence(e);
    bool group = level < minimum;
    if (b->layout)
        for (const nmf_grouping_t *p = e->grouping; p && (!group || p->inner); p = p->inner) {
            nmf_trivia_omit(b->layout, p->span.begin);
            nmf_trivia_omit(b->layout, p->span.end - 1);
        }
    if (group) {
        if (!e->grouping)
            nmf_trivia_add(b->layout, b->text->size);
        text(b, "(");
    }
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        value(b, e->as.value, 1);
        break;
    case NMF_EXPR_LIST:
        text(b, "[");
        for (size_t i = 0; i < e->as.list.count; i++) {
            if (i)
                text(b, ", ");
            expression(b, e->as.list.items[i]);
        }
        text(b, "]");
        break;
    case NMF_EXPR_UNARY: {
        const nmf_ast_expr_t *operand = e->as.unary.operand;
        nmf_printf(b->text, "%c", e->as.unary.op);
        /* Without the parentheses, -(1) would become a signed literal. */
        expression_at(b, operand, e->as.unary.op == '-' && unsigned_literal(operand)
                                      ? NMF_PREC_PRIMARY + 1 : NMF_PREC_UNARY);
        break;
    }
    case NMF_EXPR_BINARY:
        expression_at(b, e->as.binary.left, level);
        nmf_printf(b->text, " %s ", e->as.binary.op);
        /* Binary operators associate to the left, even when both are '+'. */
        expression_at(b, e->as.binary.right, level + 1);
        break;
    case NMF_EXPR_CONDITIONAL:
        expression_at(b, e->as.conditional.condition, NMF_PREC_CONDITIONAL + 1);
        text(b, " ? ");
        expression(b, e->as.conditional.then);
        text(b, " : ");
        expression(b, e->as.conditional.otherwise);
        break;
    case NMF_EXPR_PATH: {
        const char *bound = b->call_name ? b->call_name(b->user, e) : NULL;
        if (bound) {
            text(b, bound);
            arguments(b, e->as.path.postfix[e->as.path.count - 1].as.call);
            break;
        }
        /* A bare callee or a word standing alone (such as `self`) must
         * remain bare. A path head cannot print as a literal or punctuation. */
        nmf_text_t head = e->as.path.name.text;
        bool word = nmf_literal_word(head);
        bool literal = nmf_text_is(head, "true") || nmf_text_is(head, "false") ||
                       nmf_text_is(head, "none") || nmf_text_is(head, "bytes") ||
                       nmf_text_is(head, "guid");
        bool lifecycle = e->as.path.count == 1 && nmf_text_is(head, "lifecycle") &&
                         e->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER &&
                         (nmf_text_is(e->as.path.postfix[0].as.member.text, "start") ||
                          nmf_text_is(e->as.path.postfix[0].as.member.text, "stop"));
        if (lifecycle || (word && !literal && (!e->as.path.count || path_has_call(e))))
            raw(b, e->as.path.name);
        else
            name(b, e->as.path.name);
        for (size_t i = 0; i < e->as.path.count; i++) {
            const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            switch (step->kind) {
            case NMF_POSTFIX_CALL:
                arguments(b, step->as.call);
                break;
            case NMF_POSTFIX_INDEX:
                text(b, "[");
                expression(b, step->as.index);
                text(b, "]");
                break;
            case NMF_POSTFIX_MEMBER:
                text(b, ".");
                name(b, step->as.member);
                break;
            case NMF_POSTFIX_PORT:
                text(b, ".");
                raw(b, step->as.port.lane);
                text(b, "[");
                expression(b, step->as.port.index);
                text(b, "]");
                break;
            }
        }
        break;
    }
    }
    if (group) {
        if (!e->grouping)
            nmf_trivia_add(b->layout, b->text->size);
        text(b, ")");
    }
}

static void expression(out_t *b, const nmf_ast_expr_t *e)
{
    expression_at(b, e, NMF_PREC_CONDITIONAL);
}

static void type_name(out_t *b, nmf_ast_type_name_t type)
{
    for (size_t i = 0; i < type.count; i++) {
        nmf_ast_name_t segment = type.segments[i];
        if (i)
            text(b, ".");
        /* Qualifiers are identifiers. The last segment is a catalog name and
         * is quoted whenever it is not shaped like one. */
        if (i + 1 < type.count || nmf_literal_word(segment.text))
            raw(b, segment);
        else
            nmf_literal_write_string(b->text, segment.text);
    }
}

static void range(out_t *b, nmf_ast_range_t r)
{
    expression(b, r.start);
    text(b, r.inclusive ? " ..= " : " .. ");
    expression(b, r.end);
    if (r.step) {
        /* The delimiter is contextual; the expressions may also name step. */
        text(b, " step ");
        expression(b, r.step);
    }
}

/* A bare `let` at the start of a condition would be parsed as `if let`. */
static bool starts_with_let(out_t *b, const nmf_ast_expr_t *e)
{
    while (e->kind == NMF_EXPR_BINARY || e->kind == NMF_EXPR_CONDITIONAL) {
        const nmf_ast_expr_t *left = e->kind == NMF_EXPR_BINARY ? e->as.binary.left
                                                              : e->as.conditional.condition;
        int minimum = precedence(e) + (e->kind == NMF_EXPR_CONDITIONAL);
        if (precedence(left) < minimum)
            return false; /* Canonical output already starts with a group. */
        e = left;
    }
    return e->kind == NMF_EXPR_PATH && nmf_text_is(e->as.path.name.text, "let") &&
           (!b->call_name || !b->call_name(b->user, e)) &&
           (!e->as.path.count || path_has_call(e));
}

/* " {" through the closing brace, without a final newline. */
static void block(out_t *b, nmf_ast_block_t body, unsigned depth)
{
    if (body.unbraced)
        nmf_trivia_add(b->layout, b->text->size + 1);
    text(b, " {\n");
    for (size_t i = 0; i < body.count; i++) {
        const nmf_ast_stmt_t *s = body.items[i];
        indent(b, depth);
        switch (s->kind) {
        case NMF_STMT_AFTER:
            text(b, "after ");
            raw(b, s->as.after.name);
            arguments(b, s->as.after.arguments);
            break;
        case NMF_STMT_FOR:
            text(b, "for ");
            raw(b, s->as.loop.name);
            text(b, " in ");
            range(b, s->as.loop.range);
            block(b, s->as.loop.body, depth + 1);
            text(b, "\n");
            continue;
        case NMF_STMT_CASE:
            text(b, "case ");
            expression(b, s->as.select.value);
            text(b, " {\n");
            for (size_t j = 0; j < s->as.select.arm_count; j++) {
                const nmf_ast_case_arm_t *arm = &s->as.select.arms[j];
                indent(b, depth + 1);
                for (size_t k = 0; k < arm->label_count; k++) {
                    if (k)
                        text(b, ", ");
                    expression(b, arm->labels[k]);
                }
                text(b, ":");
                block(b, arm->body, depth + 2);
                text(b, "\n");
            }
            if (s->as.select.has_default) {
                indent(b, depth + 1);
                text(b, "default:");
                block(b, s->as.select.fallback, depth + 2);
                text(b, "\n");
            }
            indent(b, depth);
            text(b, "}\n");
            continue;
        case NMF_STMT_IF:
            text(b, "if ");
            expression_at(b, s->as.branch.condition, starts_with_let(b, s->as.branch.condition)
                                                        ? NMF_PREC_PRIMARY + 1
                                                        : NMF_PREC_CONDITIONAL);
            block(b, s->as.branch.then, depth + 1);
            if (s->as.branch.has_else) {
                text(b, " else");
                block(b, s->as.branch.otherwise, depth + 1);
            }
            text(b, "\n");
            continue;
        case NMF_STMT_IF_LET:
            text(b, s->as.if_let.err ? "if let Err(" : "if let Ok(");
            raw(b, s->as.if_let.name);
            text(b, ") = ");
            expression(b, s->as.if_let.value);
            block(b, s->as.if_let.then, depth + 1);
            if (s->as.if_let.has_else) {
                text(b, " else");
                block(b, s->as.if_let.otherwise, depth + 1);
            }
            text(b, "\n");
            continue;
        case NMF_STMT_UPDATE:
            text(b, "update");
            block(b, s->as.update, depth + 1);
            text(b, "\n");
            continue;
        case NMF_STMT_CANCEL:
        case NMF_STMT_GOTO:
            text(b, s->kind == NMF_STMT_GOTO ? "goto " : "cancel ");
            raw(b, s->as.target);
            break;
        case NMF_STMT_RETURN:
            text(b, "return");
            break;
        case NMF_STMT_EMIT:
            text(b, "emit ");
            expression(b, s->as.emit);
            break;
        case NMF_STMT_CALL:
            text(b, "call ");
            expression(b, s->as.call);
            break;
        case NMF_STMT_LET:
            text(b, "let ");
            raw(b, s->as.let.name);
            if (s->as.let.type.text.data) {
                text(b, ": ");
                name(b, s->as.let.type);
            }
            text(b, " = ");
            expression(b, s->as.let.value);
            break;
        case NMF_STMT_ASSIGN:
            raw(b, s->as.assign.name);
            if (s->as.assign.compound)
                nmf_printf(b->text, " %c= ", s->as.assign.compound);
            else
                text(b, " = ");
            expression(b, s->as.assign.value);
            break;
        }
        text(b, ";\n");
    }
    indent(b, depth ? depth - 1 : 0);
    if (body.unbraced)
        nmf_trivia_add(b->layout, b->text->size);
    text(b, "}");
}

static void items(out_t *b, nmf_ast_items_t list, unsigned depth);
static void records(out_t *b, const nmf_ast_record_t *list, size_t count, unsigned depth);
static void definition(out_t *b, const nmf_ast_root_t *r, unsigned depth);

static void external(out_t *b, const nmf_ast_item_t *item, unsigned depth)
{
    indent(b, depth);
    if (item->kind == NMF_ITEM_EXTERN_OBJECT) {
        text(b, "extern object ");
        name(b, item->as.extern_object.name);
        text(b, ": ");
        name(b, item->as.extern_object.type);
        text(b, " = ");
        expression(b, item->as.extern_object.value);
        text(b, ";\n");
        return;
    }
    text(b, "extern array ");
    name(b, item->as.extern_array.name);
    text(b, " = ");
    expression(b, item->as.extern_array.object);
    text(b, " {\n");
    for (size_t i = 0; i < item->as.extern_array.column_count; i++) {
        indent(b, depth + 1);
        text(b, "column ");
        name(b, item->as.extern_array.columns[i].name);
        text(b, ": ");
        name(b, item->as.extern_array.columns[i].type);
        text(b, ";\n");
    }
    indent(b, depth);
    text(b, "}\n");
}

/* (Type, Type) -> Type */
static void function(out_t *b, const nmf_ast_function_t *f)
{
    text(b, "(");
    for (size_t j = 0; j < f->input_count; j++) {
        if (j)
            text(b, ", ");
        type_reference(b, f->inputs[j]);
    }
    text(b, ") -> ");
    type_reference(b, f->result);
}

static void item_anchor(out_t *b, const nmf_ast_record_t *record, unsigned depth)
{
    if (!record || !record->file_id)
        return;
    out_t anchor = before_source(b);
    b = &anchor;
    nmf_printf(b->text, "@[file_id: %u", record->file_id);
    if (record->raw_name) {
        text(b, ", raw_name: ");
        value(b, record->raw_name, depth);
    }
    if (record->saved_active)
        text(b, ", saved_active: true");
    if (record->operation) {
        text(b, ", operation: ");
        value(b, record->operation, depth);
    }
    if (record->cell_type) {
        text(b, ", cell_type: ");
        value(b, record->cell_type, depth);
    }
    text(b, "] ");
}

static void item(out_t *b, const nmf_ast_item_t *v, unsigned depth, const nmf_ast_record_t *record)
{
    static const char *const lanes[] = {"in", "out", "local", "setting", "target"};
    static const char *const parameters[] = {"pin", "pout"};
    if (v->kind == NMF_ITEM_EXTERN_OBJECT || v->kind == NMF_ITEM_EXTERN_ARRAY) {
        external(b, v, depth);
        return;
    }
    indent(b, depth);
    item_anchor(b, record, depth);
    switch (v->kind) {
    case NMF_ITEM_REPLACE:
        text(b, "replace ");
        raw(b, v->as.replace.old);
        text(b, " with ");
        raw(b, v->as.replace.name);
        block(b, v->as.replace.body, depth + 1);
        text(b, "\n");
        return;
    case NMF_ITEM_FSM:
        text(b, "fsm ");
        raw(b, v->as.fsm.name);
        text(b, "(initial: ");
        raw(b, v->as.fsm.initial);
        text(b, ")");
        items(b, v->as.fsm.items, depth + 1);
        return;
    case NMF_ITEM_STATE:
        text(b, "state ");
        raw(b, v->as.graph.name);
        items(b, v->as.graph.items, depth + 1);
        return;
    case NMF_ITEM_ENTER:
    case NMF_ITEM_EXIT:
        text(b, v->kind == NMF_ITEM_ENTER ? "enter" : "exit");
        block(b, v->as.body, depth + 1);
        text(b, "\n");
        return;
    case NMF_ITEM_HANDLER:
        text(b, "on ");
        raw(b, v->as.handler.name);
        text(b, "(");
        expression(b, v->as.handler.event);
        text(b, ")");
        block(b, v->as.handler.body, depth + 1);
        text(b, "\n");
        return;
    case NMF_ITEM_TIMER:
        text(b, "timer ");
        raw(b, v->as.timer.name);
        if (v->as.timer.parameter_count) {
            text(b, "(");
            for (size_t i = 0; i < v->as.timer.parameter_count; i++) {
                if (i)
                    text(b, ", ");
                raw(b, v->as.timer.parameters[i].name);
                text(b, ": ");
                name(b, v->as.timer.parameters[i].type);
            }
            text(b, ")");
        }
        text(b, ": ");
        raw(b, v->as.timer.clock);
        block(b, v->as.timer.body, depth + 1);
        text(b, "\n");
        return;
    case NMF_ITEM_ORDER:
        text(b, "order ");
        type_name(b, v->as.order.before);
        text(b, " < ");
        type_name(b, v->as.order.after);
        break;
    case NMF_ITEM_LIFECYCLE: {
        nmf_ast_name_t start = v->as.lifecycle.start, stop = v->as.lifecycle.stop;
        /* Keep field order when writing source trivia, so that a comment on
         * one field cannot move to the other. Structural output is sorted. */
        bool reversed = b->layout && stop.span.begin < start.span.begin;
        text(b, reversed ? "lifecycle(stop: " : "lifecycle(start: ");
        raw(b, reversed ? stop : start);
        text(b, reversed ? ", start: " : ", stop: ");
        raw(b, reversed ? start : stop);
        text(b, ");\n");
        return;
    }
    case NMF_ITEM_CONST:
    case NMF_ITEM_REG:
        text(b, v->kind == NMF_ITEM_CONST ? "const " : "reg ");
        name(b, v->as.variable.name);
        if (v->as.variable.type.text.data) {
            text(b, ": ");
            name(b, v->as.variable.type);
        }
        if (v->as.variable.value) {
            text(b, " = ");
            expression(b, v->as.variable.value);
        }
        text(b, ";\n");
        return;
    case NMF_ITEM_GENERATE:
        text(b, "generate ");
        raw(b, v->as.generate.name);
        text(b, " for ");
        raw(b, v->as.generate.variable);
        text(b, " in ");
        range(b, v->as.generate.range);
        items(b, v->as.generate.items, depth + 1);
        return;
    case NMF_ITEM_GRAPH:
        text(b, "graph ");
        name(b, v->as.graph.name);
        if (record)
            records(b, v->as.graph.records, v->as.graph.record_count, depth + 1);
        else
            items(b, v->as.graph.items, depth + 1);
        return;
    case NMF_ITEM_DECLARATION:
        definition(b, v->as.definition, depth);
        return;
    case NMF_ITEM_NODE:
        text(b, "node ");
        name(b, v->as.node.name);
        text(b, ": ");
        type_name(b, v->as.node.type);
        if (v->as.node.has_arguments)
            arguments(b, v->as.node.arguments);
        if (v->as.node.exact || v->as.node.with_values) {
            if (v->as.node.with_values)
                text(b, " with");
            items(b, v->as.node.body, depth + 1);
            return;
        }
        break;
    case NMF_ITEM_OPERATION:
        text(b, "operation ");
        name(b, v->as.operation.name);
        text(b, ": ");
        type_reference(b, v->as.operation.operation);
        function(b, &v->as.operation.function);
        break;
    case NMF_ITEM_REF:
        text(b, "ref ");
        name(b, v->as.ref.name);
        text(b, ": ");
        raw(b, v->as.ref.object);
        if (v->as.ref.type.count) {
            text(b, "<");
            type_name(b, v->as.ref.type);
            text(b, ">");
        }
        text(b, " = ");
        expression(b, v->as.ref.selector);
        break;
    case NMF_ITEM_DELETE:
        text(b, "delete ");
        name(b, v->as.remove);
        break;
    case NMF_ITEM_DELETE_REGION:
        text(b, "delete region ");
        nmf_literal_write_string(b->text, v->as.remove.text);
        break;
    case NMF_ITEM_CONNECT:
        if (v->as.connect.file_id) {
            out_t anchor = before_source(b);
            nmf_printf(anchor.text, "@[file_id: %u] ", v->as.connect.file_id);
        }
        text(b, "link ");
        if (v->as.connect.file_id) {
            name(b, v->as.connect.name);
            text(b, " = ");
        }
        expression(b, v->as.connect.from);
        text(b, " -> ");
        expression(b, v->as.connect.to);
        if (v->as.connect.delays) {
            const nmf_ast_value_t *delays = v->as.connect.delays;
            text(b, " { ");
            for (size_t i = 0; i < delays->as.record.count; ++i) {
                const nmf_ast_field_t *field = &delays->as.record.fields[i];
                if (i)
                    text(b, ", ");
                nmf_append(b->text, field->key.data, field->key.size);
                text(b, ": ");
                value(b, field->value, depth + 1);
            }
            text(b, " }");
        }
        break;
    case NMF_ITEM_PORT:
        text(b, !v->as.port.pulse && v->as.port.lane <= NMF_PORT_OUT ? parameters[v->as.port.lane]
                                                                      : lanes[v->as.port.lane]);
        if (v->as.port.override_index) {
            text(b, "[");
            expression(b, v->as.port.override_index);
            text(b, "]");
        } else {
            text(b, " ");
            name(b, v->as.port.name);
        }
        if (!v->as.port.pulse && v->as.port.type.name.text.data) {
            text(b, ": ");
            type_reference(b, v->as.port.type);
        }
        if (v->as.port.value) {
            text(b, " = ");
            expression(b, v->as.port.value);
        }
        break;
    case NMF_ITEM_GENERATED:
        text(b, "// generate ");
        raw(b, v->as.generated);
        text(b, "\n");
        return;
    case NMF_ITEM_CLOCK_WAVE:
        text(b, "// clock wave ");
        raw(b, v->as.resource);
        text(b, "\n");
        return;
    case NMF_ITEM_EXTERN_OBJECT:
    case NMF_ITEM_EXTERN_ARRAY:
        break;
    }
    text(b, ";\n");
}

/* " {" through the closing brace and its newline. */
static void items(out_t *b, nmf_ast_items_t list, unsigned depth)
{
    text(b, " {\n");
    for (size_t i = 0; i < list.count; i++)
        item(b, list.data[i], depth, NULL);
    indent(b, depth ? depth - 1 : 0);
    text(b, "}\n");
}

static void exact_record(out_t *b, const nmf_ast_record_t *record, unsigned depth)
{
    indent(b, depth);
    if (!record->data) {
        item_anchor(b, record, depth);
        text(b, "node ");
        name(b, record->symbol);
        text(b, ": ");
        type_name(b, record->type);
    } else {
        text(b, "raw ");
        raw(b, record->object);
        if (!nmf_text_is(record->object.text, "self")) {
            text(b, " ");
            if (nmf_text_is(record->object.text, "behavior"))
                name(b, record->symbol);
            else
                raw(b, record->symbol);
        }
        text(b, " = ");
        value(b, record->data, depth + 1);
    }
    text(b, ";\n");
}

static void records(out_t *b, const nmf_ast_record_t *list, size_t count, unsigned depth)
{
    text(b, " {\n");
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_record_t *record = &list[i];
        if (b->detached && record->data && !record->item) {
            b->detached->has_raw_records = true;
            out_t raw_out = before_source(b);
            exact_record(&raw_out, record, depth);
            continue;
        }
        if (record->item) {
            item(b, record->item, depth, record);
            continue;
        }
        exact_record(b, record, depth);
    }
    indent(b, depth - 1);
    text(b, "}\n");
}

static void attributes(out_t *b, const nmf_ast_root_t *root)
{
    if (!root->attribute_count)
        return;
    out_t anchor = before_source(b);
    b = &anchor;
    const nmf_ast_attribute_join_t *join = b->layout ? root->attribute_joins : NULL;
    text(b, "@[");
    for (size_t i = 0; i < root->attribute_count; i++) {
        if (join && i == join->index) {
            nmf_trivia_omit(b->layout, join->close);
            nmf_trivia_omit(b->layout, join->at);
            nmf_trivia_omit(b->layout, join->open);
            if (!join->comma)
                nmf_trivia_add(b->layout, b->text->size);
            join = join->next;
        }
        if (i)
            text(b, ", ");
        raw(b, root->attributes[i].name);
        text(b, ": ");
        value(b, root->attributes[i].value, 1);
    }
    text(b, "]\n");
}

/* A block declaration, at the indentation of `depth`. */
static void type_declaration(out_t *b, const nmf_ast_root_t *r)
{
    static const char *const bodies[] = {[NMF_TYPE_BODY_ENUM] = "enum",
                                         [NMF_TYPE_BODY_FLAGS] = "flags",
                                         [NMF_TYPE_BODY_STRUCT] = "struct"};
    text(b, "extern type ");
    name(b, r->name);
    if (r->as.type.body != NMF_TYPE_BODY_PLAIN) {
        nmf_printf(b->text, " = %s { ", bodies[r->as.type.body]);
        for (size_t i = 0; i < r->as.type.member_count; i++) {
            const nmf_ast_member_t *m = &r->as.type.members[i];
            if (i)
                text(b, ", ");
            name(b, m->name);
            text(b, ": ");
            if (r->as.type.body == NMF_TYPE_BODY_STRUCT)
                type_reference(b, m->type);
            else
                value(b, m->value, 0);
        }
        text(b, " }");
    }
    text(b, ";\n");
}

/* An operation's declaration, its functions one to a line, at the
 * indentation of `depth`. */
static void operation_declaration(out_t *b, const nmf_ast_root_t *r, unsigned depth)
{
    text(b, "extern operation ");
    name(b, r->name);
    text(b, " {\n");
    for (size_t i = 0; i < r->as.operation.function_count; i++) {
        indent(b, depth + 1);
        function(b, &r->as.operation.functions[i]);
        text(b, ";\n");
    }
    indent(b, depth);
    text(b, "}\n");
}

static void operation_definition(out_t *b, const nmf_ast_root_t *r)
{
    text(b, "operation ");
    name(b, r->name);
    text(b, " {\n");
    for (size_t i = 0; i < r->as.operation_definition.count; i++) {
        const nmf_ast_overload_t *overload = &r->as.operation_definition.overloads[i];
        indent(b, 1);
        text(b, "(");
        for (size_t j = 0; j < overload->parameter_count; j++) {
            const nmf_ast_formal_t *p = &overload->parameters[j];
            if (j)
                text(b, ", ");
            raw(b, p->name);
            text(b, ": ");
            type_reference(b, p->type);
        }
        text(b, ") -> ");
        type_reference(b, overload->result);
        text(b, " = ");
        expression(b, overload->body);
        text(b, ";\n");
    }
    text(b, "}\n");
}

static void definition(out_t *b, const nmf_ast_root_t *r, unsigned depth)
{
    if (r->attribute_count) {
        attributes(b, r);
        indent(b, depth);
    }
    if (r->kind == NMF_ROOT_TYPE) {
        type_declaration(b, r);
        return;
    }
    if (r->kind == NMF_ROOT_OPERATION) {
        operation_declaration(b, r, depth);
        return;
    }
    text(b, r->as.block.external ? "extern block " : "block ");
    name(b, r->name);
    if (r->as.block.parameter_count) {
        text(b, "(");
        for (size_t i = 0; i < r->as.block.parameter_count; i++) {
            const nmf_ast_parameter_t *parameter = &r->as.block.parameters[i];
            if (i)
                text(b, ", ");
            raw(b, parameter->name);
            text(b, ": ");
            name(b, parameter->type);
            if (parameter->fallback) {
                text(b, " = ");
                expression(b, parameter->fallback);
            }
        }
        text(b, ")");
    }
    items(b, r->as.block.items, depth + 1);
}

static void owner(out_t *b, const nmf_ast_value_t *file_id)
{
    if (file_id->as.unsigned_integer)
        nmf_printf(b->text, "object(file_id: %llu)", (unsigned long long)file_id->as.unsigned_integer);
    else
        text(b, "none");
}

static void root(out_t *b, const nmf_ast_root_t *r)
{
    switch (r->kind) {
    case NMF_ROOT_IMPORT:
        text(b, "import ");
        if (r->as.import.library)
            nmf_append(b->text, r->as.import.path.data, r->as.import.path.size);
        else
            nmf_literal_write_string(b->text, r->as.import.path);
        text(b, " as ");
        raw(b, r->name);
        text(b, ";\n");
        break;
    case NMF_ROOT_EXTERN:
        external(b, r->as.item, 0);
        break;
    case NMF_ROOT_CONST:
        attributes(b, r);
        text(b, "const ");
        raw(b, r->name);
        if (r->as.constant.type.text.data) {
            text(b, ": ");
            name(b, r->as.constant.type);
        }
        text(b, " = ");
        expression(b, r->as.constant.value);
        text(b, ";\n");
        break;
    case NMF_ROOT_OVERLAY:
        attributes(b, r);
        text(b, "overlay ");
        raw(b, r->name);
        text(b, " on ");
        expression(b, r->as.overlay.selector);
        items(b, r->as.overlay.items, 1);
        break;
    case NMF_ROOT_OBJECT_OVERLAY:
        attributes(b, r);
        text(b, "overlay ");
        raw(b, r->name);
        text(b, " on ");
        expression(b, r->as.object_overlay.selector);
        text(b, " {\n    set ");
        expression(b, r->as.object_overlay.target);
        text(b, " = ");
        expression(b, r->as.object_overlay.value);
        text(b, ";\n}\n");
        break;
    case NMF_ROOT_SCRIPT:
    case NMF_ROOT_INSTANCE:
        text(b, "script ");
        name(b, r->name);
        text(b, " on ");
        owner(b, r->as.script.owner);
        if (r->kind == NMF_ROOT_INSTANCE) {
            text(b, " = ");
            type_name(b, r->as.script.type);
            if (r->as.script.arguments.count)
                arguments(b, r->as.script.arguments);
            text(b, ";\n");
        } else
            items(b, r->as.script.items, 1);
        break;
    case NMF_ROOT_EXACT_SCRIPT:
        attributes(b, r);
        text(b, "script ");
        name(b, r->name);
        text(b, " on ");
        owner(b, r->as.script.owner);
        records(b, r->as.script.records, r->as.script.record_count, 1);
        text(b, "\n");
        break;
    case NMF_ROOT_EXACT_OBJECT:
        attributes(b, r);
        text(b, "object ");
        name(b, r->name);
        text(b, ": ");
        type_reference(b, r->as.object.type);
        text(b, " ");
        value(b, r->as.object.fields, 1);
        text(b, "\n");
        break;
    case NMF_ROOT_EXACT_DOCUMENT:
        attributes(b, r);
        text(b, "document");
        records(b, r->as.document.records, r->as.document.record_count, 1);
        text(b, "\n");
        break;
    case NMF_ROOT_BLOCK:
    case NMF_ROOT_TYPE:
    case NMF_ROOT_OPERATION:
        definition(b, r, 0);
        break;
    case NMF_ROOT_OPERATION_DEFINITION:
        operation_definition(b, r);
        break;
    }
}

void nmf_ast_write_expr(nmf_buffer_t *b, const nmf_ast_expr_t *e)
{
    out_t out = {.text = b};
    expression(&out, e);
}

void nmf_ast_write_root(nmf_buffer_t *b, const nmf_ast_root_t *r)
{
    out_t out = {.text = b};
    root(&out, r);
}

static nmf_status_t print(const nmf_ast_t *ast, char **out, size_t *size, bool trivia,
                          nmf_ast_call_name_fn call_name, void *user, detached_t *detached)
{
    nmf_buffer_t b = {0};
    nmf_trivia_layout_t layout = {0};
    bool keep = trivia && ast->trivia;
    out_t printer = {.text = &b, .detached = detached, .layout = keep ? &layout : NULL,
                     .source = keep ? &ast->source : NULL, .call_name = call_name, .user = user};
    text(&printer, ""); /* Also return a string for an empty expanded tree. */
    for (size_t i = 0; i < ast->root_count; i++)
        root(&printer, ast->roots[i]);
    if (printer.layout)
        nmf_trivia_write(ast, &layout, &b);
    free(layout.omitted.data);
    free(layout.added.data);
    if (b.failed || (detached && detached->payload.failed)) {
        free(b.data);
        return NMF_OUT_OF_MEMORY;
    }
    *out = b.data;
    if (size)
        *size = b.size;
    return NMF_OK;
}

nmf_status_t nmf_ast_print(const nmf_ast_t *ast, char **out, size_t *size)
{
    return print(ast, out, size, true, NULL, NULL, NULL);
}

nmf_status_t nmf_ast_print_structure(const nmf_ast_t *ast, char **out, size_t *size)
{
    return print(ast, out, size, false, NULL, NULL, NULL);
}

static nmf_status_t write_detached_map(const detached_t *detached, const char *source, size_t size,
                                       nmf_buffer_t *raw)
{
    nmf_lexer_t lex;
    nmf_lexer_start(&lex, (nmf_source_t){.text = source, .size = size});
    size_t token = 0, previous_end = 0;
    nmf_append(raw, NMF_RAW_MAP_HEADER, sizeof(NMF_RAW_MAP_HEADER) - 1);
    for (const detached_range_t *range = detached->first; range; range = range->next) {
        while (!lex.error && lex.kind != NMF_TOKEN_END && lex.span.begin < range->source_offset) {
            previous_end = lex.span.end;
            nmf_lexer_next(&lex);
            ++token;
        }
        if (lex.error || range->source_offset < previous_end || lex.span.begin < range->source_offset)
            return NMF_INVALID_SOURCE;
        const size_t length = (range->next ? range->next->payload_offset : detached->payload.size) -
                              range->payload_offset;
        /* The distance before the token preserves the original indentation. */
        nmf_printf(raw, NMF_RAW_MAP_RANGE "%zu %zu %zu\n", token, lex.span.begin - range->source_offset, length);
        nmf_append(raw, detached->payload.data + range->payload_offset, length);
        nmf_append(raw, "\n", 1);
    }
    return raw->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

nmf_status_t nmf_ast_print_detached_raw(const nmf_ast_t *ast, char **out, size_t *size, nmf_buffer_t *raw)
{
    detached_t detached = {0};
    char *source = NULL;
    size_t source_size = 0;
    nmf_status_t status = print(ast, &source, &source_size, false, NULL, NULL, &detached);
    if (status == NMF_OK && detached.has_raw_records)
        status = write_detached_map(&detached, source, source_size, raw);
    if (status == NMF_OK && detached.has_raw_records) {
        *out = source;
        if (size)
            *size = source_size;
    } else {
        free(source);
        if (status == NMF_OK)
            status = nmf_ast_print_structure(ast, out, size);
    }
    free(detached.payload.data);
    nmf_arena_release(&detached.arena);
    return status;
}

nmf_status_t nmf_ast_print_bound_calls(const nmf_ast_t *ast, nmf_ast_call_name_fn call_name,
                                       void *user, char **out)
{
    return print(ast, out, NULL, false, call_name, user, NULL);
}
