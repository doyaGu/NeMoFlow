/* Canonical source text of a syntax tree. Formatting a source and parsing the
 * result gives back an equal tree. */
#include "ast.h"
#include "lexer.h"
#include "literal.h"
#include "readable.h"
#include "selector.h"
#include "trivia.h"
#include "../model/ascii.h"
#include "../model/number.h"
#include "../model/set.h"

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
    /* The names the readable text uses: a raw record named there keeps its
     * declaration there, so that the source may rename it, and only its
     * body goes to the companion. */
    const nmf_set_t *named;
} detached_t;

typedef struct out {
    nmf_buffer_t *text;
    detached_t *detached;
    nmf_trivia_layout_t *layout;
    const nmf_source_t *source; /* Set only when keeping original token anchors. */
    nmf_ast_call_name_fn call_name;
    void *user;
    bool object_data, format_source, physical_routes, lifted_region;
    const nmf_set_t *identifiers;
    const nmf_ast_root_t *script; /* The anchored script being written. */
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
typedef struct {
    nmf_text_t key, identifier;
} printed_name_t;

static nmf_text_t spelling(const out_t *b, nmf_text_t key)
{
    const printed_name_t *entry = b->identifiers
        ? nmf_set_find(b->identifiers, nmf_hash_text(key), &key) : NULL;
    return entry ? entry->identifier : key;
}

static void raw(out_t *b, nmf_ast_name_t name)
{
    nmf_text_t printed = spelling(b, name.text);
    nmf_append(b->text, printed.data, printed.size);
}
static void indent(out_t *b, unsigned depth)
{
    nmf_printf(b->text, "%*s", (int)(depth * 4), "");
}

static void name(out_t *b, nmf_ast_name_t n)
{
    nmf_literal_write_name(b->text, spelling(b, n.text));
}

/* A type in a place a declared type may be named: `Name` or `Qualifier.Name`. */
static void type_reference(out_t *, nmf_ast_type_ref_t);

static void type_list(out_t *b, const nmf_type_args_t *args)
{
    for (size_t i = 0; i < args->count; ++i) {
        if (i)
            text(b, ", ");
        type_reference(b, args->items[i]);
    }
}

static void type_suffix(out_t *b, const nmf_type_args_t *args)
{
    if (args) {
        text(b, "<");
        type_list(b, args);
        text(b, args->trailing ? ",>" : ">");
    }
}

static void type_params(out_t *b, const nmf_type_params_t *p)
{
    if (!p->count)
        return;
    text(b, "<");
    for (size_t i = 0; i < p->count; ++i) {
        if (i)
            text(b, ", ");
        raw(b, p->items[i]);
    }
    text(b, ">");
}

static void bounds(out_t *b, const nmf_type_params_t *p)
{
    for (size_t i = 0; i < p->bound_count; ++i) {
        text(b, i ? ", " : " where ");
        raw(b, p->bounds[i].name);
        text(b, "<");
        raw(b, p->bounds[i].variable);
        text(b, ">");
    }
}

static void type_reference(out_t *b, nmf_ast_type_ref_t type)
{
    if (type.qualifier.text.data) {
        name(b, type.qualifier);
        text(b, ".");
    }
    name(b, type.name);
    type_suffix(b, type.args);
}

static void expression(out_t *b, const nmf_ast_expr_t *e);

static void value(out_t *b, const nmf_ast_value_t *v, unsigned depth)
{
    if (v->resource) {
        text(b, "bytes_file(");
        nmf_literal_write_string(b->text, v->resource->path.text);
        text(b, ")");
        return;
    }
    switch (v->kind) {
    case NMF_VALUE_NONE:
        text(b, "none");
        break;
    case NMF_VALUE_BOOL:
        text(b, v->as.boolean ? "true" : "false");
        break;
    case NMF_VALUE_WIDE:
        nmf_printf(b->text, "%s%llu", v->negative_magnitude ? "-" : "",
                   (unsigned long long)v->as.unsigned_integer);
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
        if (v->decimal) {
            if (signbit(v->as.real))
                text(b, "-");
            text(b, v->decimal);
        } else if (v->single) {
            const size_t at = b->text->size;
            nmf_literal_write_float(b->text, (float)v->as.real);
            bool real = false; /* A whole number still reads as a float. */
            for (size_t i = at; !b->text->failed && i < b->text->size; ++i)
                real = real || (!nmf_ascii_digit(b->text->data[i]) && b->text->data[i] != '-');
            if (!real)
                text(b, ".0");
        } else
            nmf_literal_write_real(b->text, v->as.real);
        break;
    case NMF_VALUE_ANGLE:
        nmf_literal_write_degrees(b->text, v->as.real);
        break;
    case NMF_VALUE_TIME: {
        if (v->single) {
            nmf_literal_write_float(b->text, (float)v->as.real);
            text(b, "ms");
            break;
        }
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
        text(b, v->vector_literal ? "vec3(" : "[");
        for (size_t i = 0; i < v->as.array.count; i++) {
            if (i)
                text(b, ", ");
            value(b, v->as.array.items[i], depth + 1);
        }
        text(b, v->vector_literal ? ")" : "]");
        break;
    case NMF_VALUE_RECORD:
        text(b, "{");
        if (v->record_base) {
            text(b, " ");
            expression(b, v->record_base);
            text(b, " with");
        }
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
    case NMF_VALUE_EXPRESSION:
        expression(b, v->as.expression);
        break;
    case NMF_VALUE_REF:
        text(b, "&");
        nmf_literal_write_ref(b->text, v->as.text, v->port ? &v->port->name : NULL, v->port && v->port->output);
        break;
    case NMF_VALUE_TYPE:
        /* Object enums are WORDs. Quoting a reserved word turns it into a string. */
        if (b->object_data && !v->as.type.qualifier.text.data)
            raw(b, v->as.type.name);
        else
            type_reference(b, v->as.type);
        break;
    }
    if (v->degree_suffix)
        text(b, "deg");
}

static void arguments(out_t *b, nmf_ast_arguments_t list)
{
    text(b, "(");
    for (size_t i = 0; i < list.count; i++) {
        if (i)
            text(b, ", ");
        if (list.items[i].key) {
            const nmf_ast_expr_t *key = list.items[i].key;
            if (key->kind == NMF_EXPR_PATH && !key->as.path.count) {
                if (nmf_literal_word(key->as.path.name.text))
                    raw(b, key->as.path.name);
                else
                    nmf_literal_write_string(b->text, key->as.path.name.text);
            } else
                expression(b, key);
            text(b, ": ");
        }
        expression(b, list.items[i].value);
    }
    text(b, ")");
}

/* A leading minus would attach to the literal before its postfix chain.
 * Signed integer zero also prints without a sign. */
static bool starts_with_number(const nmf_ast_expr_t *e)
{
    if (e->kind == NMF_EXPR_PATH && e->as.path.base)
        e = e->as.path.base;
    if (e->kind != NMF_EXPR_VALUE)
        return false;
    const nmf_ast_value_t *v = e->as.value;
    return (v->kind == NMF_VALUE_WIDE && !v->negative_magnitude) ||
           v->kind == NMF_VALUE_UNSIGNED || (v->kind == NMF_VALUE_SIGNED && !v->as.signed_integer) ||
           ((v->kind == NMF_VALUE_REAL || v->kind == NMF_VALUE_TIME || v->kind == NMF_VALUE_ANGLE) &&
            !signbit(v->as.real));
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

/* Only a quoted name followed by a dot reads back as a path head. Before
 * an index the same spelling would select a character of a string. */
static bool bare_path_head(const nmf_ast_expr_t *e)
{
    return !e->as.path.count || e->as.path.postfix[0].kind == NMF_POSTFIX_INDEX || path_has_call(e);
}

static void value_binding(out_t *b, nmf_ast_name_t id, const nmf_unpack_t *unpack)
{
    if (!unpack) {
        raw(b, id);
        return;
    }
    text(b, "{ ");
    for (size_t i = 0; i < unpack->count; ++i) {
        const nmf_unpack_field_t *f = unpack->fields + i;
        if (i)
            text(b, ", ");
        raw(b, f->label);
        if (f->binding.text.data) {
            text(b, ": ");
            raw(b, f->binding);
        }
    }
    text(b, " }");
}

static bool group_head(out_t *b, const nmf_ast_expr_t *e, const char *keyword);
static void expression_at(out_t *b, const nmf_ast_expr_t *e, int minimum);

/* The subject ends where the arms begin, as a statement head does. */
static void match_subject(out_t *b, const nmf_ast_expr_t *e)
{
    expression_at(b, e, group_head(b, e, NULL) ? NMF_PREC_PRIMARY + 1 : NMF_PREC_CONDITIONAL);
}

static void pattern(out_t *b, const nmf_match_arm_t *a)
{
    raw(b, a->name);
    text(b, "(");
    for (size_t j = 0; j < a->count; ++j) {
        if (j)
            text(b, ", ");
        value_binding(b, a->bindings[j], a->unpacks ? a->unpacks[j] : NULL);
    }
    text(b, ") =>");
}

static void expression_at(out_t *b, const nmf_ast_expr_t *e, int minimum)
{
    if (e->mode) {
        text(b, nmf_arg_prefix(e->mode));
        text(b, " ");
    }
    int level = precedence(e);
    bool group = level < minimum || (e->grouping && nmf_ast_header_match(e));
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
        expression_at(b, operand, e->as.unary.op == '-' && starts_with_number(operand)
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
        if (e->value_expr) {
            const nmf_value_expr_t *v = e->value_expr;
            if (v->subject) {
                text(b, "match ");
                match_subject(b, v->subject);
                text(b, " { ");
                for (size_t i = 0; i < v->count; ++i) {
                    const nmf_match_arm_t *a = &v->arms[i];
                    if (i)
                        text(b, ", ");
                    pattern(b, a);
                    text(b, " ");
                    expression(b, a->value);
                }
                text(b, " }");
            } else {
                text(b, "make ");
                type_reference(b, v->make);
                if (!v->record) {
                    text(b, "::");
                    raw(b, e->as.path.name);
                }
                arguments(b, e->as.path.postfix[0].as.call);
            }
            break;
        }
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
                       nmf_text_is(head, "none");
        bool lifecycle = e->as.path.count == 1 && nmf_text_is(head, "lifecycle") &&
                         e->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER &&
                         (nmf_text_is(e->as.path.postfix[0].as.member.text, "start") ||
                          nmf_text_is(e->as.path.postfix[0].as.member.text, "stop"));
        if (e->as.path.base) {
            /* "name".field selects a symbol, ("name").field a string value. */
            const nmf_ast_expr_t *base = e->as.path.base;
            bool string_member = base->kind == NMF_EXPR_VALUE && base->as.value->kind == NMF_VALUE_STRING &&
                                 e->as.path.count && (e->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER ||
                                                      e->as.path.postfix[0].kind == NMF_POSTFIX_PORT);
            expression_at(b, base, NMF_PREC_PRIMARY + string_member);
        } else if (e->as.path.name.quoted && (e->type_args ||
                                              (path_has_call(e) && nmf_reserved_word(head.data, head.size)) ||
                                              nmf_text_is(head, "document") ||
                                              nmf_text_is(head, "manager")))
            nmf_literal_write_string(b->text, head);
        else if (lifecycle || (word && b->object_data) ||
                 (word && !literal && bare_path_head(e)))
            raw(b, e->as.path.name);
        else
            name(b, e->as.path.name);
        for (size_t i = 0; i < e->as.path.count; i++) {
            const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            switch (step->kind) {
            case NMF_POSTFIX_CALL:
                if (e->type_args) {
                    text(b, "::");
                    type_suffix(b, e->type_args);
                }
                arguments(b, step->as.call);
                break;
            case NMF_POSTFIX_INDEX:
                text(b, "[");
                expression(b, step->as.index);
                if (step->column.text.data) {
                    text(b, ", ");
                    raw(b, step->column);
                }
                text(b, "]");
                break;
            case NMF_POSTFIX_MEMBER:
                text(b, ".");
                if (step->as.member.quoted && i + 1 < e->as.path.count &&
                    e->as.path.postfix[i + 1].kind == NMF_POSTFIX_CALL)
                    nmf_literal_write_string(b->text, step->as.member.text);
                else
                    name(b, step->as.member);
                break;
            case NMF_POSTFIX_PORT:
                text(b, ".");
                if (step->as.port.short_pulse) {
                    name(b, (nmf_ast_name_t){.text = step->as.port.index->as.value->as.text});
                    break;
                }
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
        if (i)
            text(b, ".");
        name(b, type.segments[i]);
    }
}

/* A link endpoint in an anchored script: the name a ref gives file_id(N)
 * there, else the expression. */
static void endpoint(out_t *b, const nmf_ast_expr_t *e, const nmf_ast_record_t *record)
{
    /* A region's source names a position that is not a slot of the graph
     * of the route from the region's root, as an anchored script does. */
    if (e->saved_anchor || (b->physical_routes && e->kind == NMF_EXPR_PATH && e->as.path.rooted)) {
        text(b, "anchor(");
        expression(b, e);
        text(b, ")");
        return;
    }
    const uint32_t id = record && b->script ? nmf_ast_file_selector(e) : 0;
    for (size_t i = 0; id && i < b->script->as.script.parameter_name_count; i++)
        if (b->script->as.script.parameter_names[i].file_id == id) {
            name(b, b->script->as.script.parameter_names[i].name);
            return;
        }
    expression(b, e);
}

static void prototype_ref(out_t *b, nmf_ast_type_name_t type, const nmf_ast_value_t *guid,
                          unsigned depth)
{
    if (guid) {
        text(b, "prototype<");
        value(b, guid, depth);
        text(b, ">");
    } else
        type_name(b, type);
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

/* A record opens a body, let introduces a pattern and default introduces
 * the fallback arm. Group expressions which would start with those tokens. */
static bool group_head(out_t *b, const nmf_ast_expr_t *e, const char *keyword)
{
    while (e->kind == NMF_EXPR_BINARY || e->kind == NMF_EXPR_CONDITIONAL) {
        const nmf_ast_expr_t *left = e->kind == NMF_EXPR_BINARY ? e->as.binary.left
                                                              : e->as.conditional.condition;
        int minimum = precedence(e) + (e->kind == NMF_EXPR_CONDITIONAL);
        if (precedence(left) < minimum)
            return false; /* Canonical output already starts with a group. */
        e = left;
    }
    if (e->kind == NMF_EXPR_PATH && e->as.path.base)
        e = e->as.path.base;
    if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_RECORD)
        return !keyword || strcmp(keyword, "default");
    return keyword && e->kind == NMF_EXPR_PATH && nmf_text_is(e->as.path.name.text, keyword) &&
           (!b->call_name || !b->call_name(b->user, e)) && bare_path_head(e);
}

static void route(out_t *b, nmf_ast_route_t path)
{
    for (size_t i = 0; i < path.count; i++) {
        text(b, " -> ");
        expression(b, path.steps[i]);
    }
}

static void output_binding(out_t *b, nmf_ast_name_t alias, const nmf_ast_expr_t *destination)
{
    if (alias.text.data) {
        text(b, " as ");
        name(b, alias);
    }
    if (destination) {
        text(b, " writes ");
        expression(b, destination);
    }
}

static void event_endpoint(out_t *b, const nmf_ast_expr_t *e, bool payload)
{
    /* A quoted event called "any" is not the composite event any(...). */
    if (payload && e->kind == NMF_EXPR_PATH && !e->as.path.count && e->as.path.name.quoted)
        nmf_literal_write_string(b->text, e->as.path.name.text);
    else
        expression(b, e);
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
            name(b, s->as.after.name);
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
            expression_at(b, s->as.select.value, group_head(b, s->as.select.value, NULL)
                                                     ? NMF_PREC_PRIMARY + 1 : NMF_PREC_CONDITIONAL);
            text(b, " {\n");
            for (size_t j = 0; j < s->as.select.arm_count; j++) {
                const nmf_ast_case_arm_t *arm = &s->as.select.arms[j];
                indent(b, depth + 1);
                for (size_t k = 0; k < arm->label_count; k++) {
                    if (k)
                        text(b, ", ");
                    expression_at(b, arm->labels[k], !k && group_head(b, arm->labels[k], "default")
                                                          ? NMF_PREC_PRIMARY + 1 : NMF_PREC_CONDITIONAL);
                }
                text(b, " =>");
                block(b, arm->body, depth + 2);
                text(b, "\n");
            }
            if (s->as.select.has_default) {
                indent(b, depth + 1);
                text(b, "default =>");
                block(b, s->as.select.fallback, depth + 2);
                text(b, "\n");
            }
            indent(b, depth);
            text(b, "}\n");
            continue;
        case NMF_STMT_IF:
            text(b, "if ");
            expression_at(b, s->as.branch.condition, group_head(b, s->as.branch.condition, "let")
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
            if (s->action_call)
                text(b, "call ");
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
            name(b, s->as.target);
            break;
        case NMF_STMT_MATCH:
            text(b, "match ");
            match_subject(b, s->as.match.subject);
            text(b, " {\n");
            for (size_t j = 0; j < s->as.match.count; ++j) {
                const nmf_match_arm_t *arm = s->as.match.arms + j;
                indent(b, depth + 1);
                pattern(b, arm);
                block(b, *arm->body, depth + 2);
                text(b, "\n");
            }
            indent(b, depth);
            text(b, "}\n");
            continue;
        case NMF_STMT_REJECT:
            text(b, "reject");
            break;
        case NMF_STMT_RETURN:
            text(b, "return");
            if (s->payload) {
                text(b, " ");
                expression(b, s->payload);
            }
            break;
        case NMF_STMT_EMIT:
            text(b, "emit ");
            event_endpoint(b, s->as.emit, s->payload != NULL);
            if (s->payload) {
                text(b, "(");
                expression(b, s->payload);
                text(b, ")");
            }
            if (s->loops)
                text(b, " loops");
            for (size_t i = 0; i < s->then_count; i++) {
                const nmf_ast_then_t *t = s->thens + i;
                text(b, " then out[");
                expression(b, t->port);
                text(b, "]");
                block(b, t->body, depth + 1);
            }
            if (s->then_count) {
                text(b, "\n");
                continue;
            }
            break;
        case NMF_STMT_WRITE:
            expression(b, s->as.call);
            break;
        case NMF_STMT_CALL:
            text(b, "call ");
            expression(b, s->as.call);
            break;
        case NMF_STMT_LET:
            text(b, "let ");
            value_binding(b, s->as.let.name, s->unpack);
            if (s->as.let.type.text.data) {
                text(b, ": ");
                if (s->as.let.annotation.args || s->as.let.annotation.qualifier.text.data)
                    type_reference(b, s->as.let.annotation);
                else
                    name(b, s->as.let.type);
            }
            text(b, " = ");
            if (s->action_call)
                text(b, "call ");
            expression(b, s->as.let.value);
            break;
        case NMF_STMT_ASSIGN:
            if (s->as.assign.place)
                expression(b, s->as.assign.place);
            else
                name(b, s->as.assign.name);
            if (s->as.assign.compound)
                nmf_printf(b->text, " %c= ", s->as.assign.compound);
            else
                text(b, " = ");
            expression(b, s->as.assign.value);
            break;
        }
        if (s->guard) {
            text(b, " else");
            block(b, *s->guard, depth + 1);
            text(b, "\n");
            continue;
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

static void priority_attribute(out_t *b, nmf_ast_priority_t priority)
{
    text(b, "priority: ");
    nmf_ast_value_t number = {.span = priority.span};
    if (priority.value < 0) {
        number.kind = NMF_VALUE_SIGNED;
        number.as.signed_integer = priority.value;
    } else {
        number.kind = NMF_VALUE_UNSIGNED;
        number.as.unsigned_integer = (uint32_t)priority.value;
    }
    value(b, &number, 1);
}

static void attribute_group(out_t *, const nmf_ast_attribute_t *, size_t,
                             const nmf_ast_attribute_join_t *, unsigned);
static void attribute_list(out_t *, const nmf_ast_attribute_t *, size_t,
                            const nmf_ast_attribute_join_t *, unsigned);

static bool source_anchor(out_t *b, const nmf_ast_record_t *record, unsigned depth)
{
    if (!b->format_source || !record || !record->annotations)
        return false;
    const nmf_ast_item_attributes_t *a = record->annotations;
    attribute_group(b, a->items, a->count, a->joins, depth + 1);
    text(b, " ");
    return true;
}

static void item_anchor(out_t *b, const nmf_ast_record_t *record, unsigned depth)
{
    if (!record || (!record->file_id && !record->priority.present))
        return;
    if (!record->file_id) {
        text(b, "@[");
        priority_attribute(b, record->priority);
        text(b, "] ");
        return;
    }
    out_t anchor = before_source(b);
    b = &anchor;
    nmf_printf(b->text, "@[file_id: %u", record->file_id);
    if (record->region_lift)
        text(b, ", region_lift: \"" NMF_EVENTS_LIFT "\"");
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
    if (record->priority.present) {
        text(b, ", ");
        priority_attribute(b, record->priority);
    }
    text(b, "] ");
}

static void saved_rectangle(out_t *b, const nmf_ast_record_t *record)
{
    if (!record || !record->layout.fields)
        return;
    text(b, "@[layout: {");
    bool first = true;
    if (record->layout_literal) {
        const nmf_ast_value_t *literal = record->layout_literal;
        for (size_t i = 0; i < literal->as.record.count; i++) {
            const nmf_ast_field_t *entry = &literal->as.record.fields[i];
            if (i)
                text(b, ", ");
            nmf_literal_write_name(b->text, entry->key);
            text(b, ": ");
            value(b, entry->value, 1);
        }
    } else {
        for (size_t i = 0; i < NMF_LAYOUT_FIELD_COUNT; i++) {
            if (!(record->layout.fields & (1u << i)))
                continue;
            if (!first)
                text(b, ", ");
            first = false;
            text(b, nmf_layout_field_name(i));
            text(b, ": ");
            nmf_literal_write_real(b->text, record->layout.values[i]);
        }
    }
    text(b, "}] ");
}

static void saved_behavior(out_t *b, const nmf_ast_behavior_state_t *state, const char *separator)
{
    if (!state->visible)
        return;
    text(b, "@[behavior_state: {");
    for (size_t i = 0; i < state->fields->as.record.count; i++) {
        const nmf_ast_field_t *field = &state->fields->as.record.fields[i];
        if (i)
            text(b, ", ");
        nmf_literal_write_name(b->text, field->key);
        text(b, ": ");
        value(b, field->value, 1);
    }
    text(b, "}]");
    text(b, separator);
}



/* What the editor saved about a record, its behavior state and rectangle;
 * a source with a raw companion keeps it there. */
static void editor_state(out_t *b, const nmf_ast_behavior_state_t *state, const nmf_ast_record_t *record,
                         const char *separator)
{
    if (!state->visible && !(record && record->layout.fields))
        return;
    out_t saved = before_source(b);
    saved_behavior(&saved, state, separator);
    saved_rectangle(&saved, record);
}

/* Whether a record value prints and parses back as an object-edit record
 * (`record_literal`) rather than a parenthesized expression record. */
static bool object_edit_value(const nmf_ast_value_t *v)
{
    switch (v->kind) {
    case NMF_VALUE_ARRAY:
        for (size_t i = 0; i < v->as.array.count; i++)
            if (!object_edit_value(v->as.array.items[i]))
                return false;
        return true;
    case NMF_VALUE_RECORD:
        if (v->record_base)
            return false;
        for (size_t i = 0; i < v->as.record.count; i++)
            if (!object_edit_value(v->as.record.fields[i].value))
                return false;
        return true;
    case NMF_VALUE_EXPRESSION: {
        const nmf_ast_expr_t *e = v->as.expression;
        if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base)
            return false;
        const nmf_ast_argument_t *arg = nmf_selector_argument(e, "object");
        return nmf_selector_name(arg) || nmf_selector_stored_id(arg);
    }
    case NMF_VALUE_WIDE:
    case NMF_VALUE_REF:
        return false;
    case NMF_VALUE_TYPE:
        return !v->as.type.qualifier.text.data && nmf_literal_word(v->as.type.name.text) &&
               !nmf_text_is(v->as.type.name.text, "true") &&
               !nmf_text_is(v->as.type.name.text, "false") &&
               !nmf_text_is(v->as.type.name.text, "none");
    default:
        return true;
    }
}

static void dependency(out_t *b, const nmf_dependency_t *d)
{
    text(b, nmf_dep_word(d->kind));
    text(b, " ");
    raw(b, d->name);
    if (d->is_bank) {
        text(b, "[");
        if (d->bank_length)
            expression(b, d->bank_length);
        text(b, "]");
    }
    if (d->type.name.text.data) {
        text(b, ": ");
        type_reference(b, d->type);
    }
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
    if (record && !source_anchor(b, record, depth)) {
        item_anchor(b, record, depth);
        editor_state(b, &record->behavior_state, record, " ");
        if (record->saved_disabled)
            text(b, "@[disabled: true] ");
    }
    /* A region's source declares a member of an instance by its key. The name
     * it is saved under is the one its block declares; read back, that name
     * is among its attributes already. */
    const nmf_ast_item_attributes_t *a = v->annotations;
    const char *saved_name = b->physical_routes && (v->kind == NMF_ITEM_NODE || v->kind == NMF_ITEM_PORT)
                                 ? v->inline_name : NULL;
    for (size_t i = 0; saved_name && a && i < a->count; i++)
        if (nmf_text_is(a->items[i].name.text, "raw_name"))
            saved_name = NULL;
    if (a || saved_name) {
        text(b, "@[");
        if (a)
            attribute_list(b, a->items, a->count, a->joins, depth + 1);
        if (saved_name) {
            text(b, a && a->count ? ", raw_name: " : "raw_name: ");
            nmf_literal_write_string(b->text, (nmf_text_t){saved_name, strlen(saved_name)});
        }
        text(b, "] ");
    }
    if (v->exported && v->kind != NMF_ITEM_PORT)
        text(b, "export ");
    switch (v->kind) {
    case NMF_ITEM_VIEW:
    case NMF_ITEM_BINDING: {
        if (v->kind == NMF_ITEM_VIEW)
            text(b, "view ");
        const nmf_dependency_t *d = &v->as.binding.declaration;
        dependency(b, d);
        if (!d->argument && !v->as.binding.fields.count)
            break;
        text(b, " = ");
        if (d->argument)
            expression(b, d->argument);
        else {
            text(b, "{\n");
            for (size_t i = 0; i < v->as.binding.fields.count; ++i) {
                const nmf_dependency_t *f = &v->as.binding.fields.items[i];
                indent(b, depth + 1);
                raw(b, f->name);
                text(b, ": ");
                expression(b, f->argument);
                text(b, ",\n");
            }
            indent(b, depth);
            text(b, "}");
        }
        break;
    }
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
        name(b, v->as.fsm.name);
        text(b, "(initial: ");
        name(b, v->as.fsm.initial);
        text(b, ")");
        items(b, v->as.fsm.items, depth + 1);
        return;
    case NMF_ITEM_STATE:
        text(b, "state ");
        name(b, v->as.graph.name);
        items(b, v->as.graph.items, depth + 1);
        return;
    case NMF_ITEM_ENTER:
    case NMF_ITEM_EXIT:
        text(b, v->kind == NMF_ITEM_ENTER ? "enter" : "exit");
        block(b, v->as.body, depth + 1);
        text(b, "\n");
        return;
    case NMF_ITEM_ACTIVATION:
        text(b, "activation ");
        expression(b, v->as.flow.source);
        for (size_t i = 0; i < v->as.flow.path.count; i++) {
            text(b, i ? " < " : ": ");
            expression(b, v->as.flow.path.steps[i]);
        }
        break;
    case NMF_ITEM_FLOW:
        expression(b, v->as.flow.source);
        if (!v->as.flow.count) {
            route(b, v->as.flow.path);
            if (v->as.flow.visits) {
                text(b, " delay visits(");
                value(b, v->as.flow.visits, depth);
                text(b, ")");
            }
            if (v->as.flow.loops)
                text(b, " loops");
            if (v->as.flow.name.text.data) {
                text(b, " as ");
                name(b, v->as.flow.name);
            }
            break;
        }
        text(b, " -> {\n");
        for (size_t i = 0; i < v->as.flow.count; i++) {
            const nmf_ast_choice_t *arm = v->as.flow.choices + i;
            indent(b, depth + 1);
            if (arm->otherwise)
                text(b, "default");
            else {
                if (!arm->label && b->source && b->source->text[arm->label_span.begin] == '-')
                    nmf_trivia_omit(b->layout, arm->label_span.begin);
                nmf_printf(b->text, "case %d", (int)arm->label);
            }
            if (arm->path.count)
                route(b, arm->path);
            else
                text(b, " -> _");
            text(b, ";\n");
        }
        indent(b, depth);
        text(b, "}\n");
        return;
    case NMF_ITEM_HANDLER:
        text(b, "on ");
        event_endpoint(b, v->as.handler.event, v->as.handler.payload.text.data || v->as.handler.unpack);
        if (v->as.handler.payload.text.data || v->as.handler.unpack) {
            text(b, "(let ");
            value_binding(b, v->as.handler.payload, v->as.handler.unpack);
            text(b, ")");
        }
        if (v->as.handler.name.text.data) {
            text(b, " as ");
            name(b, v->as.handler.name);
        }
        block(b, v->as.handler.body, depth + 1);
        text(b, "\n");
        return;
    case NMF_ITEM_TIMER:
        text(b, "timer ");
        name(b, v->as.timer.name);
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
        name(b, reversed ? stop : start);
        text(b, reversed ? ", start: " : ", stop: ");
        name(b, reversed ? start : stop);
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
        if (v->as.graph.bindings.count) {
            text(b, "(");
            for (size_t i = 0; i < v->as.graph.bindings.count; ++i) {
                const nmf_dependency_t *d = &v->as.graph.bindings.items[i];
                if (i)
                    text(b, ", ");
                dependency(b, d);
                text(b, " = ");
                expression(b, d->argument);
            }
            text(b, ")");
        }
        if (v->as.graph.arguments.count) {
            text(b, " with ");
            arguments(b, v->as.graph.arguments);
        }
        if (record && !record->region_lift)
            records(b, v->as.graph.records, v->as.graph.record_count, depth + 1);
        else {
            out_t scope = *b;
            scope.lifted_region |= record && record->region_lift;
            items(&scope, v->as.graph.items, depth + 1);
        }
        return;
    case NMF_ITEM_DECLARATION:
        definition(b, v->as.definition, depth);
        return;
    case NMF_ITEM_NODE:
        if (v->as.node.priority.present && !v->annotations) {
            text(b, "@[");
            priority_attribute(b, v->as.node.priority);
            text(b, "] ");
        }
        text(b, v->flat ? "inline " : "node ");
        name(b, v->as.node.name);
        text(b, ": ");
        prototype_ref(b, v->as.node.type, v->as.node.prototype_guid, depth);
        if (v->as.node.suffix)
            type_suffix(b, v->as.node.suffix);
        else if (v->as.node.operation.text.data) {
            text(b, "<");
            name(b, v->as.node.operation);
            text(b, ">");
        }
        if (v->as.node.has_arguments)
            arguments(b, v->as.node.arguments);
        output_binding(b, v->as.node.alias, v->as.node.destination);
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
        if (v->as.operation.bindings.count) {
            text(b, " with");
            items(b, v->as.operation.bindings, depth + 1);
            return;
        }
        break;
    case NMF_ITEM_REF:
        text(b, "ref ");
        name(b, v->as.ref.name);
        text(b, ": ");
        raw(b, v->as.ref.object);
        if (v->as.ref.type.count || v->as.ref.prototype_guid) {
            text(b, "<");
            prototype_ref(b, v->as.ref.type, v->as.ref.prototype_guid, depth);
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
        if (v->as.connect.file_id && !(record && b->format_source && record->annotations)) {
            out_t anchor = before_source(b);
            nmf_printf(anchor.text, "@[file_id: %u] ", v->as.connect.file_id);
        }
        if (!record && (b->physical_routes || v->as.connect.written)) {
            const nmf_ast_item_t *edge = b->physical_routes ? v : v->as.connect.written;
            if (b->physical_routes)
                text(b, edge->as.connect.pulse ? "physical pulse " : "physical data ");
            endpoint(b, edge->as.connect.from, NULL);
            text(b, " -> ");
            endpoint(b, edge->as.connect.to, NULL);
            if (edge->as.connect.visits)
                nmf_printf(b->text, " delay visits(%d)", edge->as.connect.visits);
            if (edge->as.connect.loops)
                text(b, " loops");
            if (edge->as.connect.name.text.size) {
                text(b, " as ");
                name(b, edge->as.connect.name);
            }
            const nmf_ast_item_t *contract = v->as.connect.contract;
            if (contract && !b->physical_routes) {
                text(b, "; activation ");
                expression(b, contract->as.flow.source);
                for (size_t i = 0; i < contract->as.flow.path.count; ++i) {
                    text(b, i ? " < " : ": ");
                    expression(b, contract->as.flow.path.steps[i]);
                }
            }
            break;
        }
        if (record || !v->as.connect.pulse || v->as.connect.name.text.data ||
            v->as.connect.delivery != NMF_LINK)
            text(b, v->as.connect.delivery == NMF_ENQUEUE ? "enqueue " :
                    v->as.connect.delivery == NMF_DISPATCH ? "dispatch " : "link ");
        if (v->as.connect.name.text.data) {
            name(b, v->as.connect.name);
            text(b, " = ");
        }
        endpoint(b, v->as.connect.from, record);
        text(b, " -> ");
        endpoint(b, v->as.connect.to, record);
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
    case NMF_ITEM_EXPOSE:
        text(b, "expose ");
        expression(b, v->as.expose.parameter);
        text(b, v->as.expose.output ? " as pout " : " as pin ");
        name(b, v->as.expose.name);
        if (v->as.expose.binding) {
            text(b, v->as.expose.output ? " writes " : " from ");
            expression(b, v->as.expose.binding);
        }
        break;
    case NMF_ITEM_PULSE:
        text(b, "pulse ");
        name(b, v->as.pulse);
        if (v->payload_type.name.text.data) {
            text(b, ": ");
            type_reference(b, v->payload_type);
        }
        break;
    case NMF_ITEM_WIRE:
        text(b, "wire ");
        name(b, v->as.wire.name);
        text(b, ": ");
        type_reference(b, v->as.wire.type);
        text(b, " = ");
        expression(b, v->as.wire.value);
        break;
    case NMF_ITEM_PORT: {
        bool show_saved_active = v->as.port.saved_active;
        bool show_disabled = v->as.port.disabled && !(record && record->saved_disabled);
        bool show_raw_name = v->as.port.label.text.data != NULL;
        /* Weave comments in source order before moving raw_name last. */
        if (b->layout && v->as.port.spelling) {
            const nmf_ast_item_attributes_t *a = v->as.port.spelling;
            if (a->count == 2 && nmf_text_is(a->items[0].name.text, "raw_name"))
                nmf_trivia_reverse_slot(b->layout, b->text->size + 1);
            attribute_group(b, a->items, a->count, a->joins, depth + 1);
            text(b, " ");
        } else if (show_saved_active || show_disabled || show_raw_name) {
            bool first = true;
            text(b, "@[");
            if (show_saved_active) {
                text(b, "saved_active: true");
                first = false;
            }
            if (show_disabled) {
                if (!first)
                    text(b, ", ");
                text(b, "disabled: true");
                first = false;
            }
            if (show_raw_name) {
                if (!first)
                    text(b, ", ");
                text(b, "raw_name: ");
                nmf_literal_write_string(b->text, v->as.port.label.text);
            }
            text(b, "] ");
        }
        if (v->exported)
            text(b, v->writable ? "export inout " : "export ");
        if (v->as.port.absent)
            text(b, "without ");
        else if (v->as.port.added)
            text(b, "add ");
        text(b, !v->as.port.pulse && v->as.port.lane <= NMF_PORT_OUT ? parameters[v->as.port.lane]
                                                                      : lanes[v->as.port.lane]);
        if (v->as.port.override_index) {
            text(b, "[");
            expression(b, v->as.port.override_index);
            text(b, "]");
        } else if (v->as.port.added_name) {
            text(b, " (");
            expression(b, v->as.port.added_name);
            text(b, ")");
        } else if (v->as.port.absent && v->as.port.lane == NMF_PORT_TARGET) {
        } else {
            text(b, " ");
            name(b, v->as.port.name);
        }
        if (v->as.port.typeless)
            text(b, ": none");
        else if (v->as.port.type.name.text.data) {
            text(b, ": ");
            type_reference(b, v->as.port.type);
        }
        if (v->as.port.value) {
            text(b, v->as.port.value->mode == NMF_ARG_FROM ? " " : " = ");
            const nmf_ast_expr_t *val = v->as.port.value;
            bool object_record = val->kind == NMF_EXPR_VALUE &&
                                 val->as.value->kind == NMF_VALUE_RECORD &&
                                 object_edit_value(val->as.value);
            bool saved = b->object_data;
            if (object_record)
                b->object_data = true;
            expression_at(b, val, !object_record && group_head(b, val, NULL)
                                      ? NMF_PREC_PRIMARY + 1 : NMF_PREC_CONDITIONAL);
            b->object_data = saved;
        }
        if (v->as.port.pulse && v->as.port.source_name.text.data) {
            text(b, " as ");
            name(b, v->as.port.source_name);
        }
        output_binding(b, v->as.port.alias, v->as.port.destination);
        if (v->as.port.when.text.data) {
            text(b, " when ");
            name(b, v->as.port.when);
            if (v->as.port.when_at_least)
                nmf_printf(b->text, " >= %llu", (unsigned long long)v->as.port.when_at_least);
        }
        break;
    }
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

/* Expanded graph paths remain the identities used for binding. Only
 * declarations requiring IDENT need a printable alias, shared by all uses. */
static bool needs_identifier(nmf_ast_items_t list, const nmf_ast_item_t *v)
{
    if (v->kind == NMF_ITEM_NODE)
        return !nmf_literal_plain_name(v->as.node.name.text) &&
               nmf_ast_behavior_calls(list, v->as.node.name.text);
    return v->kind == NMF_ITEM_CONST && !nmf_literal_plain_name(v->as.variable.name.text);
}

static bool identifiers(nmf_ast_items_t list, nmf_set_t *aliases)
{
    nmf_set_t names = {.arena = aliases->arena, .same = nmf_set_same_text};
    for (size_t i = 0; i < list.count; ++i) {
        const nmf_ast_name_t *n = nmf_ast_item_name(list.data[i]);
        if (n && !nmf_readable_reserve(&names, n->text))
            return false;
    }
    for (size_t i = 0; i < list.count; ++i) {
        const nmf_ast_item_t *v = list.data[i];
        if (!needs_identifier(list, v))
            continue;
        printed_name_t *entry = nmf_arena_alloc(aliases->arena, sizeof(*entry));
        if (!entry)
            return false;
        entry->key = nmf_ast_item_name(v)->text;
        entry->identifier = nmf_readable_name(&names, entry->key, "", "");
        if (!entry->identifier.data || !nmf_set_add(aliases, nmf_hash_text(entry->key), entry))
            return false;
    }
    return true;
}

static void items(out_t *b, nmf_ast_items_t list, unsigned depth)
{
    nmf_arena_t arena = {0};
    if (!b->physical_routes && !b->layout && !nmf_restore_inputs(&list, &arena))
        b->text->failed = true;
    /* A saved region lists individual paths in native submission order.
     * Invert the author's immediate fan-out, retaining the interleaved
     * slots of other sources and the positions of timed paths. */
    if (b->lifted_region && !b->physical_routes && !b->layout && !b->text->failed) {
        size_t *group = nmf_arena_alloc(&arena, list.count * sizeof(*group));
        bool *seen = nmf_arena_alloc(&arena, list.count * sizeof(*seen));
        if (arena.failed)
            b->text->failed = true;
        for (size_t i = 0; !arena.failed && i < list.count; ++i) {
            const nmf_ast_item_t *first = list.data[i];
            if (seen[i] || first->kind != NMF_ITEM_CONNECT || !first->as.connect.pulse)
                continue;
            size_t n = 0;
            for (size_t j = i; j < list.count; ++j) {
                nmf_ast_item_t *v = list.data[j];
                if (v->kind != NMF_ITEM_CONNECT || !v->as.connect.pulse ||
                    !nmf_ast_expr_equal(first->as.connect.from, v->as.connect.from))
                    continue;
                nmf_ast_item_t *edge = nmf_arena_alloc(&arena, sizeof(*edge));
                if (!edge)
                    break;
                *edge = *v;
                edge->as.connect.written = edge;
                list.data[j] = edge;
                seen[j] = true;
                if (!edge->as.connect.visits)
                    group[n++] = j;
            }
            for (size_t j = 0; j < n / 2; ++j) {
                size_t left = group[j], right = group[n - j - 1];
                nmf_ast_item_t *v = list.data[left];
                list.data[left] = list.data[right];
                list.data[right] = v;
            }
        }
        if (arena.failed)
            b->text->failed = true;
    }
    nmf_set_t aliases = {.arena = &arena, .same = nmf_set_same_text};
    const nmf_set_t *outer = b->identifiers;
    for (size_t i = 0; i < list.count; ++i)
        if (needs_identifier(list, list.data[i])) {
            if (!identifiers(list, &aliases))
                b->text->failed = true;
            b->identifiers = &aliases;
            break;
        }
    text(b, " {\n");
    for (size_t i = 0; i < list.count; i++)
        item(b, list.data[i], depth, NULL);
    b->identifiers = outer;
    nmf_arena_release(&arena);
    indent(b, depth ? depth - 1 : 0);
    text(b, "}\n");
}

/* An anchored node's with: one value on the node's line, several a line each. */
static void pin_values(out_t *b, const nmf_ast_record_t *record, unsigned depth)
{
    const bool block = record->pin_value_count > 1;
    text(b, block ? " with {\n" : " with { ");
    for (size_t i = 0; i < record->pin_value_count; i++) {
        const nmf_ast_pin_value_t *v = &record->pin_values[i];
        if (block)
            indent(b, depth + 1);
        out_t anchor = before_source(b);
        nmf_printf(anchor.text, "@[file_id: %u] ", v->file_id);
        text(b, "pin ");
        if (v->pin.text.size)
            name(b, v->pin);
        else
            nmf_printf(b->text, "[%u]", v->index);
        text(b, " = ");
        expression(b, v->value);
        text(b, block ? ";\n" : "; ");
    }
    if (block)
        indent(b, depth);
    text(b, "}\n");
}

static void exact_record(out_t *b, const nmf_ast_record_t *record, unsigned depth)
{
    indent(b, depth);
    if (!record->data) {
        if (!source_anchor(b, record, depth)) {
            item_anchor(b, record, depth);
            editor_state(b, &record->behavior_state, record, " ");
        }
        text(b, "node ");
        name(b, record->symbol);
        text(b, ": ");
        type_name(b, record->type);
        if (record->pin_value_count) {
            pin_values(b, record, depth);
            return;
        }
    } else {
        text(b, "raw ");
        raw(b, record->object);
        if (!nmf_text_is(record->object.text, "self")) {
            text(b, " ");
            if (!nmf_text_is(record->object.text, "object"))
                name(b, record->symbol);
            else
                raw(b, record->symbol);
        }
        text(b, " = ");
        value(b, record->data, depth + 1);
    }
    text(b, ";\n");
}

static bool named_raw(const detached_t *detached, const nmf_ast_record_t *record)
{
    if (!detached->named || nmf_text_is(record->object.text, "self") || nmf_text_is(record->object.text, "object"))
        return false;
    const nmf_text_t symbol = record->symbol.text;
    return symbol.size && nmf_set_find(detached->named, nmf_hash_text(symbol), &symbol);
}

static void records(out_t *b, const nmf_ast_record_t *list, size_t count, unsigned depth)
{
    text(b, " {\n");
    if (depth == 1 && b->script)
        for (size_t i = 0; i < b->script->as.script.parameter_name_count; i++) {
            const nmf_ast_parameter_name_t *named = &b->script->as.script.parameter_names[i];
            indent(b, depth);
            text(b, "ref ");
            name(b, named->name);
            text(b, ": parameter");
            if (named->type.text.size) {
                text(b, "<");
                name(b, named->type);
                text(b, ">");
            }
            nmf_printf(b->text, " = parameter(file_id: %u);\n", named->file_id);
        }
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_record_t *record = &list[i];
        if (b->detached && record->data && !record->item) {
            b->detached->has_raw_records = true;
            if (named_raw(b->detached, record)) {
                indent(b, depth);
                text(b, "raw ");
                raw(b, record->object);
                text(b, " ");
                name(b, record->symbol);
                out_t body = before_source(b);
                text(&body, " = ");
                value(&body, record->data, depth + 1);
                text(b, ";\n");
                continue;
            }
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

static void attribute_group(out_t *b, const nmf_ast_attribute_t *items, size_t count,
                             const nmf_ast_attribute_join_t *joins, unsigned depth)
{
    text(b, "@[");
    attribute_list(b, items, count, joins, depth);
    text(b, "]");
}

/* What an attribute group holds between its brackets. */
static void attribute_list(out_t *b, const nmf_ast_attribute_t *items, size_t count,
                           const nmf_ast_attribute_join_t *joins, unsigned depth)
{
    const nmf_ast_attribute_join_t *join = b->layout ? joins : NULL;
    for (size_t i = 0; i < count; i++) {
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
        raw(b, items[i].name);
        text(b, ": ");
        value(b, items[i].value, depth);
    }
}

static void attributes(out_t *b, const nmf_ast_root_t *root)
{
    if (root->attribute_count) {
        out_t anchor = before_source(b);
        attribute_group(&anchor, root->attributes, root->attribute_count, root->attribute_joins, 1);
        text(&anchor, "\n");
    }
    if (root->exported)
        text(b, "export ");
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
    text(b, r->as.operation_definition.external ? "extern operation " : "operation ");
    name(b, r->name);
    type_params(b, &r->parameters);
    bounds(b, &r->parameters);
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
        if (!r->as.operation_definition.external) {
            text(b, " = ");
            expression(b, overload->body);
        }
        text(b, ";\n");
    }
    text(b, "}\n");
}

static void definition(out_t *b, const nmf_ast_root_t *r, unsigned depth)
{
    attributes(b, r);
    if (r->attribute_count)
        indent(b, depth);
    if (r->value_decl) {
        const nmf_value_decl_t *d = r->value_decl;
        text(b, d->refinement ? "refine " : "variant ");
        raw(b, r->name);
        if (d->refinement) {
            nmf_printf(b->text, " = int[%lld..=%lld];\n", (long long)d->low, (long long)d->high);
        } else {
            type_params(b, &r->parameters);
            text(b, " {\n");
            for (size_t i = 0; i < d->count; ++i) {
                indent(b, 1);
                raw(b, d->constructors[i].name);
                text(b, "(");
                type_list(b, &d->constructors[i].fields);
                text(b, ");\n");
            }
            text(b, "}\n");
        }
        return;
    }
    if (r->kind == NMF_ROOT_TYPE) {
        type_declaration(b, r);
        return;
    }
    if (r->kind == NMF_ROOT_OPERATION) {
        operation_declaration(b, r, depth);
        return;
    }
    if (r->flat)
        text(b, "inline ");
    text(b, r->kind == NMF_ROOT_ACTION ? (r->as.block.external ? "extern action " : "action ") :
            r->kind == NMF_ROOT_INTERFACE ? "interface " :
            r->as.block.external ? "extern block " : "block ");
    name(b, r->name);
    type_params(b, &r->parameters);
    if (r->as.block.parameter_count || r->kind == NMF_ROOT_ACTION) {
        text(b, "(");
        for (size_t i = 0; i < r->as.block.parameter_count; i++) {
            const nmf_ast_parameter_t *parameter = &r->as.block.parameters[i];
            if (i)
                text(b, ", ");
            if (parameter->dependency) {
                dependency(b, parameter->dependency);
                continue;
            }
            raw(b, parameter->name);
            text(b, ": ");
            if (parameter->value_type.name.text.data)
                type_reference(b, parameter->value_type);
            else
                name(b, parameter->type);
            if (parameter->fallback) {
                text(b, " = ");
                expression(b, parameter->fallback);
            }
        }
        text(b, ")");
    }
    if (r->kind == NMF_ROOT_ACTION) {
        if (r->as.block.result.name.text.data) {
            text(b, " -> ");
            type_reference(b, r->as.block.result);
        }
        if (r->as.block.rejects)
            text(b, " rejects");
        if (r->as.block.external)
            text(b, ";\n");
        else
            block(b, r->as.block.body, depth + 1);
        return;
    }
    if (r->as.block.implements.name.text.data) {
        text(b, " implements ");
        type_reference(b, r->as.block.implements);
    }
    bounds(b, &r->parameters);
    items(b, r->as.block.items, depth + 1);
}

static void owner(out_t *b, const nmf_ast_value_t *file_id)
{
    if (file_id->as.unsigned_integer)
        nmf_printf(b->text, " for object(file_id: %llu)", (unsigned long long)file_id->as.unsigned_integer);
}

static void root(out_t *b, const nmf_ast_root_t *r)
{
    switch (r->kind) {
    case NMF_ROOT_SCHEMA:
    case NMF_ROOT_RECORD: {
        bool schema = r->kind == NMF_ROOT_SCHEMA;
        attributes(b, r);
        text(b, schema ? "schema " : "record ");
        raw(b, r->name);
        if (schema) {
            text(b, " for ");
            type_reference(b, r->as.aggregate.owner);
        } else {
            type_params(b, &r->parameters);
            bounds(b, &r->parameters);
        }
        text(b, " {\n");
        for (size_t i = 0; i < r->as.aggregate.count; ++i) {
            const nmf_field_decl_t *field = &r->as.aggregate.fields[i];
            indent(b, 1);
            raw(b, field->name);
            text(b, field->parameter ? ": Parameter<" : ": ");
            type_reference(b, field->type);
            if (field->parameter)
                text(b, ">");
            if (schema)
                nmf_printf(b->text, " at %u", field->column);
            text(b, ";\n");
        }
        text(b, "}");
        break;
    }
    case NMF_ROOT_BUNDLE:
        attributes(b, r);
        text(b, "bundle ");
        raw(b, r->name);
        text(b, " {\n");
        for (size_t i = 0; i < r->as.bundle.count; ++i) {
            indent(b, 1);
            dependency(b, &r->as.bundle.items[i]);
            text(b, ";\n");
        }
        text(b, "}\n");
        break;
    case NMF_ROOT_SAVED:
        attributes(b, r);
        text(b, "saved ");
        name(b, r->name);
        text(b, ": ");
        raw(b, r->as.saved_kind);
        text(b, ";\n");
        break;
    case NMF_ROOT_IMPORT:
        text(b, r->as.import.mount ? "mount " : "import ");
        if (r->as.import.library)
            nmf_append(b->text, r->as.import.path.data, r->as.import.path.size);
        else
            nmf_literal_write_string(b->text, r->as.import.path);
        text(b, " as ");
        raw(b, r->name);
        text(b, ";\n");
        break;
    case NMF_ROOT_EXTERN:
        attributes(b, r);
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
        text(b, " for ");
        expression(b, r->as.overlay.selector);
        items(b, r->as.overlay.items, 1);
        break;
    case NMF_ROOT_OBJECT_OVERLAY: {
        attributes(b, r);
        text(b, "overlay ");
        raw(b, r->name);
        text(b, " for ");
        expression(b, r->as.object_overlay.selector);
        if (r->as.object_overlay.remove) {
            text(b, " {\n    delete;\n}\n");
            break;
        }
        text(b, " {\n");
        out_t fields = *b;
        fields.object_data = true;
        for (size_t i = 0; i < r->as.object_overlay.updates.count; ++i) {
            const nmf_ast_argument_t *update = &r->as.object_overlay.updates.items[i];
            text(b, "    set ");
            expression(&fields, update->key);
            text(b, " = ");
            expression(&fields, update->value);
            text(b, ";\n");
        }
        text(b, "}\n");
        break;
    }
    case NMF_ROOT_SCRIPT:
    case NMF_ROOT_INSTANCE:
        attributes(b, r);
        text(b, "script ");
        name(b, r->name);
        if (r->as.script.host_identity) {
            text(b, " for ");
            value(b, r->as.script.host_identity, 0);
        } else if (r->as.script.owner_symbol.text.size) {
            text(b, " for ");
            text(b, "&");
            raw(b, r->as.script.owner_symbol);
        } else
            owner(b, r->as.script.owner);
        if (r->kind == NMF_ROOT_INSTANCE) {
            text(b, " = ");
            type_name(b, r->as.script.type);
            type_suffix(b, r->type_args);
            if (r->as.script.arguments.count)
                arguments(b, r->as.script.arguments);
            text(b, ";\n");
        } else
            items(b, r->as.script.items, 1);
        break;
    case NMF_ROOT_EXACT_SCRIPT:
        attributes(b, r);
        editor_state(b, &r->as.script.behavior_state, NULL, "\n");
        text(b, "script ");
        name(b, r->name);
        owner(b, r->as.script.owner);
        b->script = r;
        records(b, r->as.script.records, r->as.script.record_count, 1);
        b->script = NULL;
        text(b, "\n");
        break;
    case NMF_ROOT_CLASS:
    case NMF_ROOT_OBJECT:
    case NMF_ROOT_DOCUMENT: {
        attributes(b, r);
        if (r->kind == NMF_ROOT_DOCUMENT)
            text(b, "document");
        else {
            text(b, r->kind == NMF_ROOT_CLASS ? "extern class " : "object ");
            /* An object may be named in quotes; a class name is a bare word. */
            if (r->kind == NMF_ROOT_OBJECT)
                name(b, r->name);
            else
                raw(b, r->name);
            if (r->as.object.type.name.text.size) {
                text(b, ": ");
                type_reference(b, r->as.object.type);
            }
        }
        text(b, " {\n");
        const nmf_ast_value_t *fields = r->as.object.fields;
        out_t data = *b;
        data.object_data = r->kind != NMF_ROOT_CLASS;
        for (size_t i = 0; i < fields->as.record.count; ++i) {
            const nmf_ast_field_t *f = fields->as.record.fields + i;
            indent(b, 1);
            text(b, f->key.data);
            text(b, ": ");
            value(&data, f->value, 2);
            text(b, ";\n");
        }
        text(b, "}\n");
        break;
    }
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
    case NMF_ROOT_INTERFACE:
    case NMF_ROOT_ACTION:
    case NMF_ROOT_BLOCK:
    case NMF_ROOT_TYPE:
    case NMF_ROOT_OPERATION:
        definition(b, r, 0);
        break;
    case NMF_ROOT_OPERATION_DEFINITION:
        attributes(b, r);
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
    if (!ast || !out)
        return NMF_INVALID_ARGUMENT;
    nmf_buffer_t b = {0};
    nmf_trivia_layout_t layout = {0};
    bool keep = trivia && ast->trivia;
    out_t printer = {.text = &b, .physical_routes = ast->physical_routes, .format_source = trivia, .detached = detached, .layout = keep ? &layout : NULL,
                     .source = keep ? &ast->source : NULL, .call_name = call_name, .user = user};
    text(&printer, ""); /* Also return a string for an empty expanded tree. */
    for (size_t i = 0; i < ast->root_count; i++)
        root(&printer, ast->roots[i]);
    if (printer.layout)
        nmf_trivia_write(ast, &layout, &b);
    free(layout.omitted.data);
    free(layout.added.data);
    free(layout.reversed_slots.data);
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
    nmf_token_place_t place = {0};
    size_t previous_end = 0;
    nmf_append(raw, NMF_RAW_MAP_HEADER, sizeof(NMF_RAW_MAP_HEADER) - 1);
    for (const detached_range_t *range = detached->first; range; range = range->next) {
        while (!lex.error && lex.kind != NMF_TOKEN_END && lex.span.begin < range->source_offset) {
            previous_end = lex.span.end;
            nmf_token_place_step(&place, lex.kind);
            nmf_lexer_next(&lex);
        }
        if (lex.error || range->source_offset < previous_end || lex.span.begin < range->source_offset)
            return NMF_INVALID_SOURCE;
        const size_t length = (range->next ? range->next->payload_offset : detached->payload.size) -
                              range->payload_offset;
        /* The distance before the token preserves the original indentation. */
        nmf_printf(raw, NMF_RAW_MAP_RANGE "%zu %zu %zu %zu\n", place.boundaries, place.offset,
                   lex.span.begin - range->source_offset, length);
        nmf_append(raw, detached->payload.data + range->payload_offset, length);
        nmf_append(raw, "\n", 1);
    }
    return raw->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

/* The identifiers of a readable text, as views into it. */
static nmf_status_t identifiers_of(const char *source, size_t size, nmf_arena_t *arena, nmf_set_t *out)
{
    nmf_lexer_t lex;
    nmf_lexer_start(&lex, (nmf_source_t){.text = source, .size = size});
    for (; !lex.error && lex.kind != NMF_TOKEN_END; nmf_lexer_next(&lex)) {
        if (lex.kind != NMF_TOKEN_IDENTIFIER)
            continue;
        nmf_text_t *name = nmf_arena_alloc(arena, sizeof(*name));
        if (!name)
            return NMF_OUT_OF_MEMORY;
        *name = (nmf_text_t){source + lex.span.begin, lex.span.end - lex.span.begin};
        if (!nmf_set_add(out, nmf_hash_text(*name), name))
            return NMF_OUT_OF_MEMORY;
    }
    return lex.error ? NMF_INVALID_SOURCE : NMF_OK;
}

nmf_status_t nmf_ast_print_detached_raw(const nmf_ast_t *ast, char **out, size_t *size, nmf_buffer_t *raw)
{
    detached_t detached = {0};
    char *source = NULL;
    size_t source_size = 0;
    nmf_status_t status = print(ast, &source, &source_size, false, NULL, NULL, &detached);
    /* Again, with the raw records the readable text names declared in it. */
    nmf_arena_t names_arena = {0};
    nmf_set_t named = {.arena = &names_arena, .same = nmf_set_same_text};
    if (status == NMF_OK && detached.has_raw_records)
        status = identifiers_of(source, source_size, &names_arena, &named);
    if (status == NMF_OK && detached.has_raw_records) {
        char *first = source;
        free(detached.payload.data);
        nmf_arena_release(&detached.arena);
        detached = (detached_t){.named = &named};
        source = NULL;
        status = print(ast, &source, &source_size, false, NULL, NULL, &detached);
        free(first);
    }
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
    nmf_arena_release(&names_arena);
    return status;
}

nmf_status_t nmf_ast_print_bound_calls(const nmf_ast_t *ast, nmf_ast_call_name_fn call_name,
                                       void *user, char **out)
{
    return print(ast, out, NULL, false, call_name, user, NULL);
}
