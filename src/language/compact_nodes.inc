/* Elaborate positional native inputs to ordinary per-slot overrides.
 * The resulting graph follows the same alias, connection and build paths. */
typedef struct {
    elaboration_t *e;
    const symbols_t *outer;
    nmf_ast_item_t **items;
    size_t count;
    nmf_static_scope_t *env;
    struct compact_node *nodes;
} compact_graph_t;

/* The declaration a bare name in a statement reads: of this graph or one
 * around it. */
static const nmf_ast_item_t *compact_named(const compact_graph_t *v, const nmf_ast_expr_t *x)
{
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base || x->as.path.bound_slot || x->as.path.count)
        return NULL;
    nmf_text_t name = x->as.path.name.text;
    for (size_t i = 0; i < v->count; i++) {
        const nmf_ast_name_t *n = nmf_ast_item_name(v->items[i]);
        if (n && nmf_text_equal(n->text, name))
            return v->items[i];
    }
    /* An output alias is a read of the original parameter. */
    for (size_t i = 0; i < v->count; i++) {
        const nmf_ast_item_t *node = v->items[i];
        if (node->kind != NMF_ITEM_NODE)
            continue;
        for (size_t j = 0; node->as.node.with_values && j < node->as.node.body.count; j++)
            if (node->as.node.body.data[j]->kind == NMF_ITEM_PORT &&
                nmf_text_equal(node->as.node.body.data[j]->as.port.alias.text, name))
                return node->as.node.body.data[j];
    }
    for (const symbols_t *s = v->outer; s; s = s->parent ? s->parent : s->around) {
        const nmf_ast_item_t *item = find_symbol(s, name);
        if (item)
            return item;
    }
    return NULL;
}
/* What a qualified path names: its first name a graph here or around, or
 * a script; then graphs inside it by name; then a slot. */
static const nmf_ast_item_t *qualified_item(const compact_graph_t *v, const nmf_ast_expr_t *x)
{
    nmf_ast_expr_t first = {.kind = NMF_EXPR_PATH, .span = x->span, .as.path.name = x->as.path.name};
    return qualified_member(v->e, compact_named(v, &first), x);
}
/* The type of a slot, wire, register or document object an expression names.
 * Empty for literals and unnamed expressions. */
static nmf_ast_type_ref_t compact_slot_type(const compact_graph_t *v, const nmf_ast_expr_t *x)
{
    if (x && x->kind == NMF_EXPR_PATH && x->as.path.bound_slot)
        return x->as.path.bound_slot->as.port.type;
    const nmf_ast_item_t *d = compact_named(v, x);
    if (!d && x && x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count) {
        const nmf_static_binding_t *binding = nmf_static_find(v->env, x->as.path.name.text);
        if (binding && binding->type.text.size)
            return (nmf_ast_type_ref_t){.name = binding->type};
    }
    if (d && d->kind == NMF_ITEM_EXPOSE)
        x = d->as.expose.parameter;
    if (x && x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1 &&
        x->as.path.postfix[0].kind == NMF_POSTFIX_PORT) {
        nmf_ast_expr_t first = {.kind = NMF_EXPR_PATH, .as.path.name = x->as.path.name};
        const nmf_ast_item_t *child = compact_named(v, &first);
        bool out = nmf_text_is(x->as.path.postfix[0].as.port.lane.text, "pout");
        return child_slot_type(v->e, v->env, child, x, out ? NMF_PORT_OUT : NMF_PORT_IN);
    }
    bool members = x && x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count;
    for (size_t i = 0; members && i < x->as.path.count; i++)
        members = x->as.path.postfix[i].kind == NMF_POSTFIX_MEMBER;
    if (!d && members)
        d = qualified_item(v, x);
    if (d && d->kind == NMF_ITEM_PORT && !d->as.port.pulse)
        return d->as.port.type;
    if (d && d->kind == NMF_ITEM_WIRE)
        return d->as.wire.type;
    if (d && (d->kind == NMF_ITEM_REG || d->kind == NMF_ITEM_CONST))
        return (nmf_ast_type_ref_t){.name = d->as.variable.type};
    /* An object the source declares is of its class. */
    const nmf_ast_t *tree = !d && x && x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count
                                ? v->e->sources->units[v->e->unit].tree : NULL;
    for (size_t i = 0; tree && i < tree->root_count; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_OBJECT && nmf_text_equal(root->name.text, x->as.path.name.text))
            return root->as.object.type;
    }
    return (nmf_ast_type_ref_t){0};
}
/* Literal syntax constrains the possible native signatures. */
static nmf_ast_type_ref_t compact_type(const compact_graph_t *v, const nmf_ast_expr_t *x)
{
    nmf_ast_type_ref_t t = compact_slot_type(v, x);
    if (t.name.text.size)
        return t;
    int32_t components[3];
    const char *name = nmf_vector_literal(x, components) ? "vec3" : NULL;
    if (x && x->kind == NMF_EXPR_UNARY && x->as.unary.op == '-')
        x = x->as.unary.operand;
    if (x && x->kind == NMF_EXPR_VALUE)
        switch (x->as.value->kind) {
        case NMF_VALUE_BOOL: name = "bool"; break;
        case NMF_VALUE_UNSIGNED:
        case NMF_VALUE_SIGNED: name = "int"; break;
        case NMF_VALUE_REAL: name = "float"; break;
        case NMF_VALUE_STRING: name = "str"; break;
        case NMF_VALUE_TIME: name = "time"; break;
        case NMF_VALUE_ANGLE: name = "Angle"; break;
        default: break;
        }
    return (nmf_ast_type_ref_t){.name = {.text = name ? literal(name) : (nmf_text_t){0}, .span = x ? x->span : (nmf_span_t){0}}};
}

/* The infix spelling identifies a particular native operation. A local
 * operation with the same display name cannot capture the binding. */
static const struct {
    const char *symbol, *name;
    nmf_guid_t guid;
} compact_infix[] = {
    {"+", "Addition", {0x33cc6b49u, 0x3589282bu}},
    {"-", "Subtraction", {0x67641171u, 0x6499077au}},
    {"*", "Multiplication", {0x38996b85u, 0x334e35c2u}},
    {"/", "Division", {0x748c3502u, 0x0fea0cf1u}},
};

static enum compact_kind compact_schema(elaboration_t *e, const nmf_ast_item_t *node,
                                        nmf_ast_items_t *schema)
{
    const nmf_frontend_catalog_t *c = e->catalog;
    const void *native = resolve_native_node(e, node);
    const nmf_block_t *block = node->as.node.type.count
        ? nmf_blocks_resolve(&e->blocks, e->active->scope, node->as.node.type) : NULL;
    if (!c && node->as.node.declared_ports)
        for (size_t i = 0; i < e->blocks.count; ++i)
            if (node->as.node.declared_ports == &e->blocks.items[i].declaration->root->as.block.items)
                block = &e->blocks.items[i];
    if (block && !block->info.external)
        return UNKNOWN_NATIVE;
    for (int k = 0; k < UNKNOWN_NATIVE; ++k) {
        if (block && (!nmf_guid_equal(block->info.guid, shapes[k].guid) || block->info.version != shapes[k].version))
            continue;
        if (c) {
            if (!native || !c->prototype_has_guid || !c->prototype_version ||
                !c->prototype_has_guid(c->user, native, shapes[k].guid) ||
                c->prototype_version(c->user, native) != shapes[k].version)
                continue;
            if (!native_schema(e, node, native, schema))
                return UNKNOWN_NATIVE;
        } else {
            if (!block)
                continue;
            *schema = extern_slots(e, block);
        }
        size_t in = 0, out = 0, pins = 0, pouts = 0;
        for (size_t j = 0; j < schema->count; ++j) {
            const nmf_ast_item_t *p = schema->data[j];
            if (p->as.port.lane == NMF_PORT_IN)
                p->as.port.pulse ? ++in : ++pins;
            if (p->as.port.lane == NMF_PORT_OUT)
                p->as.port.pulse ? ++out : ++pouts;
        }
        if (in == 1 && out == shapes[k].outputs && pins == shapes[k].pins && pouts == shapes[k].pouts)
            return (enum compact_kind)k;
    }
    return UNKNOWN_NATIVE;
}

typedef struct compact_node {
    enum compact_kind kind;
    nmf_ast_item_t *node, *pin[3], *result;
    const nmf_ast_expr_t *expression;
    const nmf_extern_operation_t *operation;
    nmf_guid_t operation_guid;
    size_t matched;
    struct compact_node *next;
} compact_node_t;

static nmf_ast_type_ref_t compact_builtin(const char *name, nmf_span_t span)
{
    return (nmf_ast_type_ref_t){.name = {.text = literal(name), .span = span}};
}

static bool compact_guid(elaboration_t *e, nmf_ast_type_ref_t t, nmf_guid_t *out)
{
    const nmf_word_t *word = t.qualifier.text.size ? NULL : nmf_word_of_name(t.name.text.data);
    if (!word)
        return written_type_guid(e, t, out);
    *out = word->guid;
    return true;
}

static bool constrain(elaboration_t *e, nmf_ast_item_t *p, nmf_ast_type_ref_t type)
{
    if (!type.name.text.size || e->st.failed)
        return false;
    if (!p->as.port.type.name.text.size) {
        p->as.port.type = type;
        return true;
    }
    nmf_guid_t a, b;
    if (compact_guid(e, p->as.port.type, &a) && compact_guid(e, type, &b) && !nmf_guid_equal(a, b))
        fail(e, type.name.span, "Conflicting types for compact slot '%s': %s and %s",
             p->as.port.name.text.data, p->as.port.type.name.text.data, type.name.text.data);
    return false;
}

/* Merge metadata and bindings by lane and ordinal before creating links.
 * Keep unrelated overrides (notably Float epsilon and Op's Buffer) intact. */
static nmf_ast_item_t *compact_port(elaboration_t *e, nmf_static_scope_t *env, compact_node_t *c,
                                    item_list_t *body, nmf_port_kind_t lane, size_t ordinal,
                                    nmf_ast_name_t name, bool added, nmf_ast_expr_t *value)
{
    const nmf_ast_item_t *node = c->node;
    nmf_ast_item_t *port = NULL;
    for (size_t i = 0; i < node->as.node.body.count; ++i) {
        const nmf_ast_item_t *p = node->as.node.body.data[i];
        if (p->as.port.pulse || p->as.port.lane != lane)
            continue;
        const nmf_ast_expr_t *index = p->as.port.override_index;
        int64_t n;
        if (index) {
            if (!nmf_static_int(nmf_static_eval(&e->st, env, index, 0), &n) || n < 0) {
                fail(e, index->span, "Expected a static slot index");
                return NULL;
            }
            if ((size_t)n != ordinal)
                continue;
        } else if (!nmf_text_equal(p->as.port.name.text, name.text))
            continue;
        if (port || (lane == NMF_PORT_IN && (p->as.port.value || (p->as.port.typeless && value)))) {
            fail(e, p->span, "Duplicate source or override for compact slot '%s'", name.text.data);
            return NULL;
        }
        ++c->matched;
        port = clone(e, p);
        if (!port)
            return NULL;
    }
    if (!port)
        port = new_item(e, NMF_ITEM_PORT, value ? value->span : node->span);
    if (!port)
        return NULL;
    port->as.port.lane = lane;
    port->as.port.name = name;
    port->as.port.override_index = NULL;
    port->as.port.added = added;
    if (lane == NMF_PORT_IN)
        port->as.port.value = value;
    else {
        if ((node->as.node.alias.text.data && port->as.port.alias.text.data) ||
            (node->as.node.destination && port->as.port.destination)) {
            fail(e, port->span, "Duplicate alias or writes role for the same output");
            return NULL;
        }
        if (node->as.node.alias.text.data)
            port->as.port.alias = node->as.node.alias;
        if (node->as.node.destination)
            port->as.port.destination = node->as.node.destination;
    }
    append(e, body, port);
    return port;
}

static bool compact_operation(elaboration_t *e, compact_node_t *c, nmf_ast_expr_t **args)
{
    const nmf_ast_expr_t *x = c->expression;
    nmf_text_t op = {0};
    if (x->kind == NMF_EXPR_BINARY) {
        for (size_t j = 0; j < sizeof(compact_infix) / sizeof(*compact_infix); ++j) {
            if (strcmp(x->as.binary.op, compact_infix[j].symbol))
                continue;
            op = literal(compact_infix[j].name);
            c->operation_guid = compact_infix[j].guid;
            if (!e->catalog)
                for (size_t k = 0; k < e->blocks.operations.count; ++k) {
                    const nmf_extern_operation_t *decl = &e->blocks.operations.items[k];
                    if (nmf_guid_equal(c->operation_guid, decl->guid) && nmf_text_is(op, decl->name))
                        c->operation = decl;
                }
            break;
        }
        args[0] = x->as.binary.left;
        args[1] = x->as.binary.right;
    } else {
        nmf_ast_type_ref_t name;
        nmf_ast_arguments_t call;
        if (nmf_operation_call_name(x, &name, &call) && call.count && call.count <= 2) {
            size_t n = nmf_scopes_resolve_operation(&e->blocks.scopes, e->active->scope, name);
            if (n == NMF_NO_OPERATION ||
                e->blocks.scopes.operations[n].root->kind == NMF_ROOT_OPERATION_DEFINITION) {
                fail(e, x->span, "Op requires an imported native operation");
                return false;
            }
            c->operation = &e->blocks.operations.items[e->blocks.scopes.operations[n].index];
            c->operation_guid = c->operation->guid;
            op = literal(c->operation->name);
            for (size_t j = 0; j < call.count; ++j) {
                if (call.items[j].key)
                    op = (nmf_text_t){0};
                args[j] = call.items[j].value;
            }
        }
    }
    if (!op.size) {
        fail(e, x->span, "Op expects + - * / or a unary or binary imported operation");
        return false;
    }
    if (c->operation && e->catalog && e->catalog->declared_operation) {
        const char *why = NULL;
        if (!e->catalog->declared_operation(e->catalog->user, c->operation, &why)) {
            fail(e, x->span, "Imported operation '%s' differs from the host: %s",
                 op.data, why ? why : "unavailable signature");
            return false;
        }
    }
    c->node->as.node.operation = (nmf_ast_name_t){.text = op, .span = x->span, .quoted = true};
    return true;
}

static bool compact_shape(elaboration_t *e, nmf_static_scope_t *env, compact_node_t *c)
{
    nmf_ast_item_t *node = c->node;
    nmf_ast_items_t schema = {0};
    c->kind = compact_schema(e, node, &schema);
    if (c->kind == UNKNOWN_NATIVE) {
        fail(e, node->span, "Compact native inputs require a supported prototype, version and slot shape");
        return false;
    }
    const nmf_ast_arguments_t a = node->as.node.arguments;
    if (node->as.node.destination && node->as.node.destination->kind == NMF_EXPR_LIST &&
        !node->as.node.destination->as.list.count) {
        fail(e, node->as.node.destination->span, "writes requires at least one destination");
        return false;
    }
    if (a.count != (c->kind == CHOOSE ? 2 : 1)) {
        fail(e, node->span, "Wrong number of compact native inputs");
        return false;
    }
    if (!shapes[c->kind].pouts && (node->as.node.alias.text.data || node->as.node.destination)) {
        fail(e, node->span, "as and writes require exactly one data output");
        return false;
    }
    nmf_ast_expr_t *x = a.items[0].value, *args[3] = {x};
    c->expression = x;
    size_t pins = shapes[c->kind].pins;
    if (c->kind == COMPUTE) {
        if (!compact_operation(e, c, args))
            return false;
    } else if (c->kind == COMPARE) {
        int code = 0;
        for (int j = 1; x->kind == NMF_EXPR_BINARY && j <= 6; ++j)
            if (!strcmp(x->as.binary.op, native_comparisons[j]))
                code = j;
        if (!code) {
            fail(e, x->span, "Test requires one comparison");
            return false;
        }
        args[0] = (nmf_ast_expr_t *)nmf_static_make_int(&e->st, code, x->span);
        args[1] = x->as.binary.left;
        args[2] = x->as.binary.right;
    } else if (c->kind == CHOOSE) {
        const nmf_ast_expr_t *labels = a.items[1].value;
        if (labels->kind != NMF_EXPR_LIST || !labels->as.list.count) {
            fail(e, labels->span, "Switch requires a nonempty list of int32 labels");
            return false;
        }
        pins = 1 + labels->as.list.count;
    }
    item_list_t body = {0};
    for (size_t i = 0; i < node->as.node.body.count; ++i) {
        const nmf_ast_item_t *p = node->as.node.body.data[i];
        if (p->as.port.absent || p->as.port.added) {
            fail(e, p->span, "Compact native inputs cannot change the required slot shape");
            return false;
        }
        if (p->as.port.pulse || (p->as.port.lane != NMF_PORT_IN && p->as.port.lane != NMF_PORT_OUT)) {
            ++c->matched;
            append(e, &body, p);
        }
    }
    size_t next = 0;
    for (size_t i = 0; i < pins && !e->st.failed; ++i) {
        bool added = i >= shapes[c->kind].pins;
        nmf_ast_expr_t *value = c->kind == CHOOSE && i ? a.items[1].value->as.list.items[i-1] : args[i];
        if (value && (value->kind == NMF_EXPR_BINARY || value->kind == NMF_EXPR_CONDITIONAL)) {
            fail(e, value->span, "A compact operand must be a single slot source or constant");
            return false;
        }
        nmf_ast_name_t name = {.span = node->span, .quoted = true};
        if (added)
            name.text = formatted(e, "Pin %lld", (long long)i);
        else {
            while (schema.data[next]->as.port.pulse || schema.data[next]->as.port.lane != NMF_PORT_IN)
                ++next;
            name.text = schema.data[next++]->as.port.name.text;
        }
        nmf_ast_item_t *p = compact_port(e, env, c, &body, NMF_PORT_IN, i, name, added, value);
        if (!p)
            return false;
        if (i < 3)
            c->pin[i] = p;
        if (c->kind == CHOOSE) {
            constrain(e, p, compact_builtin("int", value->span));
            if (i) {
                int64_t label;
                const nmf_ast_expr_t *v = nmf_static_eval(&e->st, env, value, 0);
                if (!nmf_static_int(v, &label) || label < INT32_MIN || label > INT32_MAX) {
                    fail(e, value->span, "Expected an independent int32 switch label");
                    return false;
                }
                for (size_t j = 0; j + 1 < body.count; ++j) {
                    const nmf_ast_item_t *prev = body.items[j];
                    int64_t other;
                    if (prev->as.port.lane == NMF_PORT_IN && prev != c->pin[0] &&
                        nmf_static_int(prev->as.port.value, &other) && label == other) {
                        fail(e, value->span, "Duplicate switch label");
                        return false;
                    }
                }
                p->as.port.value = (nmf_ast_expr_t *)v;
            }
        }
        if (added) {
            nmf_ast_item_t *out = new_item(e, NMF_ITEM_PORT, value->span);
            if (!out)
                return false;
            out->as.port.lane = NMF_PORT_OUT;
            out->as.port.pulse = out->as.port.added = true;
            out->as.port.name = (nmf_ast_name_t){.text = formatted(e, "Out %lld", (long long)i),
                                                 .span = value->span, .quoted = true};
            append(e, &body, out);
        }
    }
    if (e->st.failed)
        return false;
    if (shapes[c->kind].pouts) {
        size_t j = 0;
        while (schema.data[j]->as.port.pulse || schema.data[j]->as.port.lane != NMF_PORT_OUT)
            ++j;
        c->result = compact_port(e, env, c, &body, NMF_PORT_OUT, 0,
            (nmf_ast_name_t){.text = schema.data[j]->as.port.name.text, .span = node->span, .quoted = true},
            false, NULL);
        if (!c->result)
            return false;
    }
    if (c->kind == BINARY_GATE)
        constrain(e, c->pin[0], compact_builtin("bool", x->span));
    if (c->kind == COMPUTE && !args[1]) {
        nmf_ast_item_t *p = c->pin[1];
        if (p->as.port.type.name.text.size && !p->as.port.typeless)
            fail(e, p->span, "A unary Op requires a typeless second pin");
        p->as.port.typeless = true;
        p->as.port.type = compact_builtin("None", x->span);
    }
    if (c->matched != node->as.node.body.count) {
        fail(e, node->span, "Unknown compact slot name or index");
        return false;
    }
    node->as.node.body = (nmf_ast_items_t){body.items, body.count};
    node->as.node.with_values = true;
    node->as.node.has_arguments = false;
    node->as.node.arguments = (nmf_ast_arguments_t){0};
    node->as.node.alias = (nmf_ast_name_t){0};
    node->as.node.destination = NULL;
    return !e->st.failed;
}

/* Keep only facts shared by all viable signatures. A later node may supply
 * the missing type through an alias; do not pick the first catalog entry. */
static bool compact_signature(elaboration_t *e, compact_node_t *c)
{
    const nmf_catalog_t *host = e->st.native_catalog;
    nmf_text_t name = c->node->as.node.operation.text;
    nmf_guid_t guid = c->operation_guid;
    size_t count = 0;
    if (c->operation)
        count = c->operation->function_count;
    else if (host && host->size >= offsetof(nmf_catalog_t, operation_function) + sizeof(host->operation_function)
             && host->operation && host->operation_function) {
        const char *registered = host->operation(host->user, guid, &count);
        if (!registered || !nmf_text_is(name, registered))
            count = 0;
    }
    nmf_ast_item_t *slots[] = {c->pin[0], c->pin[1], c->result};
    nmf_guid_t types[3] = {0}, common[3] = {0};
    bool known[3] = {0};
    for (int j = 0; j < 3; ++j) {
        nmf_ast_type_ref_t t = slots[j]->as.port.type;
        if (slots[j]->as.port.typeless) {
            types[j] = NMF_GUID_NONE;
            known[j] = true;
        } else if (t.name.text.size) {
            if (!compact_guid(e, t, &types[j]))
                return false;
            known[j] = true;
        }
    }
    /* With concrete slots use the same lookup as the builder. It knows
     * about the host's parent chains and the binary swapped fallback. */
    if (known[0] && known[1] && known[2] && host) {
        nmf_operation_function_t f = {types[2], types[0], types[1]};
        nmf_operation_binding_t *binding = nmf_static_alloc(&e->st, sizeof(*binding));
        if (!binding)
            return false;
        if (!count || !nmf_catalog_operation_bind(host, guid, &f, binding))
            fail(e, c->expression->span, "No matching native signature for Op '%s'", name.data);
        else
            c->node->native_binding = binding;
        return false;
    }
    size_t matches = 0;
    for (size_t i = 0; i < count; ++i) {
        nmf_operation_function_t f;
        if (c->operation)
            f = c->operation->functions[i];
        else if (!host->operation_function(host->user, guid, i, &f)) {
            fail(e, c->expression->span, "Incomplete native signature catalog for Op '%s'", name.data);
            return false;
        }
        nmf_guid_t candidate[] = {f.input1, f.input2, f.result};
        bool fits = true;
        for (int j = 0; j < 3; ++j) {
            if (slots[j]->as.port.typeless != nmf_guid_equal(candidate[j], NMF_GUID_NONE))
                fits = false;
            if (known[j] && !nmf_guid_equal(types[j], candidate[j]) &&
                !(host && host->compatible && !nmf_word_of_guid(types[j]) &&
                  host->compatible(host->user, types[j], candidate[j])))
                fits = false;
        }
        if (!fits)
            continue;
        for (int j = 0; j < 3; ++j)
            if (!matches)
                common[j] = candidate[j];
            else if (!nmf_guid_equal(common[j], candidate[j]))
                common[j] = (nmf_guid_t){0};
        ++matches;
    }
    if (!matches) {
        fail(e, c->expression->span, "No matching native signature for Op '%s'", name.data);
        return false;
    }
    bool changed = false;
    for (int j = 0; j < 3; ++j) {
        if (known[j] || !(common[j].d1 || common[j].d2))
            continue;
        const nmf_word_t *word = nmf_word_of_guid(common[j]);
        const char *type = word ? word->word : host && host->type_name ? host->type_name(host->user, common[j]) : NULL;
        if (type)
            changed |= constrain(e, slots[j], compact_builtin(type, slots[j]->span));
    }
    return changed;
}

static bool compact_types(const compact_graph_t *g, compact_node_t *c)
{
    elaboration_t *e = g->e;
    bool changed = false;
    for (int j = c->kind == COMPARE; j < 3 && c->pin[j]; ++j) {
        nmf_ast_item_t *p = c->pin[j];
        const nmf_ast_expr_t *x = p->as.port.value;
        if (!x)
            continue;
        nmf_ast_type_ref_t type = compact_slot_type(g, x);
        if (!type.name.text.size && !p->as.port.type.name.text.size) {
            type = compact_type(g, x);
            if (nmf_text_is(type.name.text, "int"))
                continue; /* An integer token alone does not choose int over float. */
        }
        changed |= constrain(e, p, type);
        const nmf_ast_item_t *source = compact_named(g, x);
        if (source && source->kind == NMF_ITEM_PORT && source->as.port.alias.text.data)
            for (compact_node_t *producer = g->nodes; producer; producer = producer->next)
                if (source == producer->result)
                    changed |= constrain(e, producer->result, p->as.port.type);
    }
    if (c->result) {
        for (size_t i = 0; i < g->count; ++i) {
            const nmf_ast_item_t *link = g->items[i];
            if (link->kind != NMF_ITEM_CONNECT)
                continue;
            const nmf_ast_expr_t *src = link->as.connect.from;
            if (compact_named(g, src) == c->result ||
                (src->kind == NMF_EXPR_PATH && src->as.path.count == 1 &&
                 src->as.path.postfix[0].kind == NMF_POSTFIX_PORT &&
                 nmf_text_is(src->as.path.postfix[0].as.port.lane.text, "pout") &&
                 nmf_text_equal(src->as.path.name.text, c->node->as.node.name.text)))
                changed |= constrain(e, c->result, compact_slot_type(g, link->as.connect.to));
        }
        const nmf_ast_expr_t *dest = c->result->as.port.destination;
        for (size_t i = 0; dest && i < (dest->kind == NMF_EXPR_LIST ? dest->as.list.count : 1); ++i) {
            const nmf_ast_expr_t *to = dest->kind == NMF_EXPR_LIST ? dest->as.list.items[i] : dest;
            nmf_text_t name;
            nmf_ast_expr_t path = {.kind = NMF_EXPR_PATH};
            if (!(to->kind == NMF_EXPR_PATH && to->as.path.bound_slot) &&
                nmf_ast_endpoint_name(to, &name)) {
                path.as.path.name.text = name;
                to = &path;
            }
            changed |= constrain(e, c->result, compact_slot_type(g, to));
        }
    }
    nmf_ast_item_t *a = c->pin[c->kind == COMPARE];
    nmf_ast_item_t *b = c->kind == COPY_VALUE ? c->result : c->kind == COMPARE ? c->pin[2] : NULL;
    if (b) {
        changed |= constrain(e, a, b->as.port.type);
        changed |= constrain(e, b, a->as.port.type);
    }
    if (c->kind == COMPUTE && !e->st.failed) {
        for (int j = 0; j < 2; ++j) {
            nmf_ast_item_t *p = c->pin[j];
            nmf_ast_type_ref_t peer = c->pin[1-j]->as.port.type;
            if (!p->as.port.type.name.text.size && nmf_text_is(compact_type(g, p->as.port.value).name.text, "int") &&
                (nmf_text_is(peer.name.text, "int") || nmf_text_is(peer.name.text, "float")))
                changed |= constrain(e, p, peer);
        }
        changed |= compact_signature(e, c);
    }
    return changed;
}

static nmf_ast_items_t compact_nodes(elaboration_t *e, nmf_static_scope_t *env, nmf_ast_items_t input,
                                     const symbols_t *outer, bool bound, native_math_t **math)
{
    compact_node_t *nodes = NULL;
    nmf_static_scope_t constants = {.parent = env};
    compact_graph_t g = {e, outer, NULL, input.count, &constants, NULL};
    for (size_t i = 0; i < input.count; ++i) {
        const nmf_ast_item_t *v = input.data[i];
        if (v->kind != NMF_ITEM_NODE || !v->as.node.positional)
            continue;
        if (!g.items) {
            g.items = nmf_static_alloc(&e->st, input.count * sizeof(*g.items));
            if (!g.items)
                return input;
            memcpy(g.items, input.data, input.count * sizeof(*g.items));
            for (size_t j = 0; j < input.count; ++j) {
                const nmf_ast_item_t *d = input.data[j];
                if (d->kind == NMF_ITEM_CONST)
                    nmf_static_define(&e->st, &constants, d->as.variable.name, d->as.variable.type, d->as.variable.value);
            }
        }
        compact_node_t *c = nmf_static_alloc(&e->st, sizeof(*c));
        if (!c || !(c->node = clone(e, v)) || !compact_shape(e, &constants, c))
            return input;
        g.items[i] = c->node;
        c->next = nodes;
        nodes = c;
    }
    if (!nodes)
        return input;
    g.nodes = nodes;
    bool changed;
    do {
        changed = false;
        for (compact_node_t *c = nodes; c && !e->st.failed; c = c->next)
            changed |= compact_types(&g, c);
    } while (changed && !e->st.failed);
    for (compact_node_t *c = nodes; c && !e->st.failed; c = c->next) {
        c->node->as.node.positional = false;
        nmf_ast_item_t *ports[] = {c->pin[0], c->pin[1], c->pin[2], c->result};
        for (int i = c->kind == COMPARE; i < 4; ++i) {
            if (!ports[i])
                continue;
            nmf_ast_type_ref_t *type = &ports[i]->as.port.type;
            if (!type->name.text.size) {
                fail(e, ports[i]->span, "Compact native inputs are ambiguous; specify the type of '%s' in with",
                     ports[i]->as.port.name.text.data);
                return input;
            }
            /* The native string slot and the source str literal share
             * a GUID. The document codec reads the catalog spelling. */
            if (bound && !type->qualifier.text.size && nmf_text_is(type->name.text, "str"))
                type->name.text = literal("string");
        }
        /* A bound Op retains its named selector. The document codec owns
         * the saved GUID locals and reconstructs them from that selector. */
        if (bound && c->kind == COMPARE)
            constrain(e, c->pin[0], compact_builtin("CK_COMPOPERATOR", c->expression->span));
        if (c->kind == COMPUTE) {
            if (bound) {
                const nmf_catalog_t *h = e->st.native_catalog;
                nmf_guid_t guid;
                if (!h || h->size < offsetof(nmf_catalog_t, operation_named) + sizeof(h->operation_named) ||
                    !h->operation_named || !h->operation_named(h->user, c->node->as.node.operation.text.data, &guid) ||
                    !nmf_guid_equal(guid, c->operation_guid)) {
                    fail(e, c->expression->span, "Bound Op requires the same registered operation");
                    return input;
                }
            } else if (!op_values(e, c->node, c->operation_guid))
                return input;
        }
        if ((c->kind == COMPUTE || c->kind == COMPARE) && c->expression->kind == NMF_EXPR_BINARY) {
            native_math_t *m = nmf_static_alloc(&e->st, sizeof(*m));
            if (!m)
                return input;
            int j = c->kind == COMPARE;
            m->value = c->expression;
            m->integers = nmf_text_is(c->pin[j]->as.port.type.name.text, "int") &&
                          nmf_text_is(c->pin[j+1]->as.port.type.name.text, "int");
            m->next = *math;
            *math = m;
        }
    }
    return (nmf_ast_items_t){g.items, input.count};
}
