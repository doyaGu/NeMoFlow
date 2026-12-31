/* Only shorten complete prototype shapes. The document codec still owns
 * pulse order, constant sources, output storage and instance identity. */
typedef nmf_ast_item_t readable_item;

/* Before scoped names are substituted, each declaration and alias uses
 * its globally unique parameter symbol, including across nested graphs. */
static void remember_types(writer *w, nmf_ast_items_t body)
{
    for (size_t i = 0; i < body.count; ++i) {
        const readable_item *x = body.data[i];
        if (x->kind == NMF_ITEM_GRAPH)
            remember_types(w, x->as.graph.items);
        if (x->kind == NMF_ITEM_NODE)
            remember_types(w, x->as.node.body);
        nmf_text_t name, type;
        if (x->kind == NMF_ITEM_PORT && !x->as.port.pulse) {
            name = x->as.port.alias.text.size ? x->as.port.alias.text : x->as.port.name.text;
            type = x->as.port.type.name.text;
        } else if (x->kind == NMF_ITEM_WIRE) {
            name = x->as.wire.name.text;
            type = x->as.wire.type.name.text;
        } else
            continue;
        rename_entry *e = (rename_entry *)nmf_set_find(&w->aliases, nmf_hash_text(name), &name);
        if (e) {
            e->slot_type = type;
            e->output_alias = x->kind == NMF_ITEM_PORT && x->as.port.alias.text.size;
        }
    }
}

static const rename_entry *operand(writer *w, const nmf_ast_expr_t *x)
{
    if (x && x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count) {
        nmf_text_t name = x->as.path.name.text;
        return nmf_set_find(&w->aliases, nmf_hash_text(name), &name);
    }
    return NULL;
}

static nmf_text_t known_type(writer *w, const nmf_ast_expr_t *x, bool inference)
{
    const rename_entry *e = operand(w, x);
    /* A nonlocal saved identity is explicit, but is not a typed
     * lexical producer. Keep enough type information in the override. */
    if (inference && e && w->units && !position_name(w, w->graph_path, e->original))
        return (nmf_text_t){0};
    return !e ? (nmf_text_t){0} : e->slot_type.size ? e->slot_type : e->object->as.object.type.name.text;
}

static bool inferred_input(writer *w, const readable_item *pin)
{
    const nmf_ast_expr_t *x = pin->as.port.value;
    if (known_type(w, x, true).size)
        return true;
    if (x && x->kind == NMF_EXPR_UNARY && x->as.unary.op == '-')
        x = x->as.unary.operand;
    if (!x || x->kind != NMF_EXPR_VALUE)
        return false;
    return (x->as.value->kind == NMF_VALUE_STRING && nmf_text_is(pin->as.port.type.name.text, "string")) ||
           (x->as.value->kind == NMF_VALUE_REAL && nmf_text_is(pin->as.port.type.name.text, "float")) ||
           (x->as.value->kind == NMF_VALUE_BOOL && nmf_text_is(pin->as.port.type.name.text, "bool"));
}

static bool input_is(const readable_item *p, const char *name, const char *type)
{
    return p->as.port.lane == NMF_PORT_IN && !p->as.port.pulse && !p->as.port.added &&
           nmf_text_is(p->as.port.name.text, name) && (!type || nmf_text_is(p->as.port.type.name.text, type)) &&
           p->as.port.value;
}

static const char *comparison(const nmf_ast_expr_t *x)
{
    static const char *const names[] = {"Equal", "Not Equal", "Less than", "Less or equal",
                                        "Greater than", "Greater or equal"};
    static const char *const operators[] = {"==", "!=", "<", "<=", ">", ">="};
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_STRING)
        for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
            if (nmf_text_is(x->as.value->as.text, names[i]))
                return operators[i];
    return NULL;
}

static bool integer_cases(nmf_ast_items_t body)
{
    if (body.count < 2 || body.count % 2 || !input_is(body.data[0], "Test", "int"))
        return false;
    for (size_t i = 1; i <= body.count / 2; i++) {
        const readable_item *p = body.data[i];
        const nmf_ast_expr_t *x = p->as.port.value;
        char name[40];
        snprintf(name, sizeof(name), "Pin %zu", i);
        if (p->as.port.pulse || p->as.port.lane != NMF_PORT_IN || p->as.port.added != (i > 1) ||
            !nmf_text_is(p->as.port.name.text, name) || !nmf_text_is(p->as.port.type.name.text, "int") || !x)
            return false;
        if (x->kind == NMF_EXPR_UNARY && x->as.unary.op == '-')
            x = x->as.unary.operand;
        if (x->kind != NMF_EXPR_VALUE || x->as.value->kind != NMF_VALUE_UNSIGNED)
            return false;
        if (i > 1) {
            const readable_item *out = body.data[body.count / 2 + i - 1];
            snprintf(name, sizeof(name), "Out %zu", i);
            if (!out->as.port.pulse || out->as.port.lane != NMF_PORT_OUT || !out->as.port.added ||
                !nmf_text_is(out->as.port.name.text, name))
                return false;
        }
    }
    return true;
}

/* A compact argument is the pin's value or its source, bare: `from` belongs
 * to the pin clause it replaces. */
static void operand_text(nmf_buffer_t *out, const nmf_ast_expr_t *x)
{
    nmf_ast_expr_t bare = *x;
    bare.mode = NMF_ARG_VALUE;
    nmf_ast_write_expr(out, &bare);
}

static bool positional_node(writer *w, nmf_buffer_t *out, const readable_item *node, int indent)
{
    if (!node->as.node.with_values || node->as.node.type.count != 1 || node->as.node.has_arguments)
        return false;
    nmf_text_t type = node->as.node.type.segments[0].text;
    nmf_ast_items_t body = node->as.node.body;
    readable_item **p = body.data;
    bool test = nmf_text_is(type, "Test"), choose = nmf_text_is(type, "Switch On Parameter");
    bool op = nmf_text_is(type, "Op"), copy = nmf_text_is(type, "Identity");
    for (size_t i = 0; i < body.count; i++) {
        if (p[i]->kind != NMF_ITEM_PORT || p[i]->as.port.absent || p[i]->as.port.disabled ||
            p[i]->as.port.override_index || (p[i]->as.port.label.text.size && !(test && i)))
            return false;
    }
    /* A native slot can accept a related type by conversion. Positional
     * inference requires equality, so leave such edges fully typed. */
    for (size_t i = 0; i < body.count; i++) {
        if (p[i]->as.port.pulse)
            continue;
        nmf_text_t source = known_type(w, p[i]->as.port.lane == NMF_PORT_OUT
                                          ? p[i]->as.port.destination : p[i]->as.port.value, false);
        if (nmf_text_is(source, "str") && nmf_text_is(p[i]->as.port.type.name.text, "string"))
            continue;
        if (source.size && !nmf_text_equal(source, p[i]->as.port.type.name.text))
            return false;
    }
    const readable_item *result = NULL;
    const char *infix = NULL;
    nmf_text_t operation = node->as.node.operation.text;
    if (choose) {
        if (!integer_cases(body))
            return false;
    } else if (test) {
        if (body.count != 3 || !input_is(p[0], "Test", "CK_COMPOPERATOR") ||
            !input_is(p[1], "A", NULL) || !input_is(p[2], "B", NULL) ||
            !nmf_text_equal(p[1]->as.port.type.name.text, p[2]->as.port.type.name.text) ||
            !(infix = comparison(p[0]->as.port.value)))
            return false;
    } else if (op || copy) {
        if (body.count != (op ? 3 : 2) || !input_is(p[0], op ? "p1" : "pIn 0", NULL))
            return false;
        result = p[body.count - 1];
        if (result->as.port.lane != NMF_PORT_OUT || result->as.port.pulse || result->as.port.added ||
            !nmf_text_is(result->as.port.name.text, op ? "res" : "pOut 0") ||
            (!result->as.port.destination && !result->as.port.alias.text.size && !result->as.port.value))
            return false;
        if (op) {
            if (!operation.size || (!input_is(p[1], "p2", NULL) && !p[1]->as.port.typeless))
                return false;
            if (!p[1]->as.port.typeless)
                infix = nmf_text_is(operation, "Addition") ? "+" : nmf_text_is(operation, "Subtraction") ? "-" :
                        nmf_text_is(operation, "Multiplication") ? "*" : nmf_text_is(operation, "Division") ? "/" : NULL;
        } else if (!nmf_text_equal(p[0]->as.port.type.name.text, result->as.port.type.name.text))
            return false;
    } else if (!nmf_text_is(type, "Binary Switch") || body.count != 1 || !input_is(p[0], "Condition", "bool"))
        return false;

    nmf_literal_write_name(out, type);
    nmf_printf(out, "(");
    if (op && !infix) {
        w->calls_operation = true;
        nmf_printf(out, "O.");
        nmf_literal_write_name(out, operation);
        nmf_printf(out, "(");
    }
    operand_text(out, p[test ? 1 : 0]->as.port.value);
    if (choose) {
        nmf_printf(out, ", [");
        for (size_t i = 1; i <= body.count / 2; i++) {
            if (i > 1)
                nmf_printf(out, ", ");
            operand_text(out, p[i]->as.port.value);
        }
        nmf_printf(out, "]");
    } else if (infix) {
        nmf_printf(out, " %s ", infix);
        operand_text(out, p[test ? 2 : 1]->as.port.value);
    } else if (op) {
        if (!p[1]->as.port.typeless) {
            nmf_printf(out, ", ");
            operand_text(out, p[1]->as.port.value);
        }
        nmf_printf(out, ")");
    }
    nmf_printf(out, ")");
    if (result && result->as.port.alias.text.size) {
        nmf_printf(out, " as ");
        nmf_literal_write_name(out, result->as.port.alias.text);
    }
    if (result && result->as.port.destination) {
        nmf_printf(out, " writes ");
        nmf_ast_write_expr(out, result->as.port.destination);
    }
    /* Retain types where overload selection or literal defaults need
     * context. Never erase an output's saved value or a custom pin label. */
    bool overrides = false;
    for (size_t i = test; (op || copy || test) && i < body.count; i++) {
        const readable_item *v = p[i];
        bool output = v == result;
        if (v->as.port.typeless)
            continue;
        if (!v->as.port.label.text.size) {
            if (output) {
                if (!v->as.port.value && (known_type(w, v->as.port.destination, true).size ||
                                          (copy && inferred_input(w, p[0]))))
                    continue;
            } else {
                /* A consumer may be elaborated before its producer. Do
                 * not let a native signature infer a wider parent type
                 * for an output that has not yet acquired its type. */
                const rename_entry *src = operand(w, v->as.port.value);
                if (inferred_input(w, v) && !(op && !infix && src && src->output_alias))
                    continue;
                if ((!w->units || !src) && nmf_text_is(v->as.port.type.name.text, "int")) {
                    if (copy || (test && (i == 2 || inferred_input(w, p[2]))))
                        continue;
                    if (op && infix && nmf_text_is(p[1 - i]->as.port.type.name.text, "int") &&
                        inferred_input(w, p[1 - i]))
                        continue;
                }
            }
        }
        if (!overrides)
            nmf_printf(out, " with {");
        overrides = true;
        nmf_printf(out, "\n%*s", indent + 4, "");
        if (v->as.port.label.text.size) {
            nmf_printf(out, "@[raw_name: ");
            nmf_literal_write_string(out, v->as.port.label.text);
            nmf_printf(out, "] ");
        }
        nmf_printf(out, "%s ", output ? "pout" : "pin");
        nmf_literal_write_name(out, v->as.port.name.text);
        nmf_printf(out, ": ");
        nmf_literal_write_name(out, v->as.port.type.name.text);
        if (output && v->as.port.value) {
            nmf_printf(out, " = ");
            nmf_ast_write_expr(out, v->as.port.value);
        }
        nmf_printf(out, ";");
    }
    if (overrides)
        nmf_printf(out, "\n%*s}", indent, "");
    else
        nmf_printf(out, ";");
    return true;
}

/* Rewrite only the selector and slot body, leaving declaration attributes,
 * link positions and all surrounding source intact for scoped renaming. */
static void positional_items(writer *w, nmf_buffer_t *out, nmf_ast_items_t items, int indent, size_t *last)
{
    for (size_t i = 0; i < items.count && !out->failed; i++) {
        const readable_item *v = items.data[i];
        if (v->kind == NMF_ITEM_GRAPH) {
            nmf_text_t parent = w->graph_path;
            if (w->units)
                w->graph_path = nmf_ref_join(w->aliases.arena, parent, v->as.graph.name.text);
            positional_items(w, out, v->as.graph.items, indent + 4, last);
            w->graph_path = parent;
        }
        if (v->kind != NMF_ITEM_NODE || !v->as.node.type.count)
            continue;
        size_t start = v->as.node.type.segments[0].span.begin;
        nmf_append(out, w->source + *last, start - *last);
        *last = positional_node(w, out, v, indent) ? v->span.end : start;
    }
}
