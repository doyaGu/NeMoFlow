/* Whole-program proposals for nested scripts. A child graph alone has no
 * file identity: its defaults may be supplied by the parent, and an instance
 * may share a definition with a sibling. Verify the enclosing file once. */
typedef struct lifted_block {
    nmf_guid_t guid;
    uint32_t version;
    nmf_ast_root_t root;
} lifted_block_t;

typedef struct graph_lift {
    nmo_document_t *doc;
    nmo_arena_t *scratch;
    nmf_type_names_t types;
    lifted_block_t *blocks[EVENT_PORTS];
    size_t count, depth;
    bool imported;
} graph_lift_t;

static bool graph_type(graph_lift_t *g, nmf_arena_t *a, nmf_guid_t guid, nmf_ast_type_ref_t *type)
{
    const nmf_word_t *word = nmf_word_of_guid(guid);
    const char *name = word ? word->word : nmf_type_name(&g->types, nmf_libnmo_guid(guid));
    if (!name || !*name)
        return false;
    type->name = event_name(a, name);
    if (!word) {
        g->imported = true;
        type->qualifier = event_name(a, "Types");
    }
    return !a->failed;
}

static nmf_ast_expr_t *type_expression(nmf_arena_t *a, nmf_ast_type_ref_t type, nmf_ast_arguments_t args)
{
    bool qualified = type.qualifier.text.size != 0;
    nmf_ast_expr_t *x = nmf_arena_alloc(a, sizeof(*x));
    nmf_ast_postfix_t *parts = nmf_arena_alloc(a, 2 * sizeof(*parts));
    if (!x || !parts)
        return NULL;
    *x = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path = {
        .name = qualified ? type.qualifier : type.name, .postfix = parts}};
    if (qualified)
        parts[x->as.path.count++] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_MEMBER, .as.member = type.name};
    if (args.count)
        parts[x->as.path.count++] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = args};
    return x;
}

static nmf_ast_item_t *typed_storage(graph_lift_t *g, nmf_arena_t *a, const event_storage_t *s)
{
    const nmo_parameter_state_t *v = s->typed;
    const nmf_guid_t guid = {v->type_guid.d1, v->type_guid.d2};
    const uint8_t *bytes = v->buffer_data.data;
    nmf_ast_item_t *item = nmf_arena_alloc(a, sizeof(*item));
    if (!item || !bytes || v->mode != CKPARAM_MODE_BUFFER || !nmo_guid_is_null(v->manager_guid))
        return NULL;
    *item = (nmf_ast_item_t){.kind = NMF_ITEM_PORT,
        .as.port = {.name = event_name(a, s->object->name), .lane = s->lane}};
    if (!graph_type(g, a, guid, &item->as.port.type))
        return NULL;
    if (nmf_guid_equal(guid, NMF_GUID_REGISTERED_PARAMETER) && v->buffer_data.count == 8) {
        uint32_t words[2];
        for (size_t i = 0; i < 2; i++, bytes += 4)
            words[i] = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
                       (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
        nmf_guid_t held = {words[0], words[1]};
        if (nmf_guid_equal(held, NMF_GUID_NONE))
            return item;
        nmf_ast_type_ref_t name = {0};
        if (!graph_type(g, a, held, &name))
            return NULL;
        item->as.port.value = type_expression(a, name, (nmf_ast_arguments_t){0});
    } else {
        bool simple = nmf_guid_equal(guid, NMF_GUID_PERCENTAGE) || nmf_guid_equal(guid, NMF_GUID_FLOAT);
        size_t n = simple ? 1 : nmf_original_components(guid);
        if (!n || v->buffer_data.count != 4 * n || nmf_guid_equal(guid, NMF_GUID_EULER_ANGLES))
            return NULL;
        nmf_ast_argument_t *args = nmf_arena_alloc(a, n * sizeof(*args));
        if (!args)
            return NULL;
        for (size_t i = 0; i < n; i++) {
            float f;
            memcpy(&f, bytes + 4 * i, sizeof(f));
            nmf_ast_expr_t *x = scalar_value(a, (event_scalar_t){NMF_TYPE_INT, 0});
            if (!isfinite(f) || !x)
                return NULL;
            *x->as.value = (nmf_ast_value_t){.kind = NMF_VALUE_REAL, .single = true, .as.real = f};
            args[i] = (nmf_ast_argument_t){.value = x};
        }
        item->as.port.value = simple ? args[0].value :
            type_expression(a, item->as.port.type, (nmf_ast_arguments_t){args, n});
    }
    return item->as.port.value ? item : NULL;
}

/* A compiler identity local becomes a named declaration. The original
 * declaration name is not stored. Use the instance name as a readable stem. */
static bool graph_body(events_t *e, nmf_arena_t *a, nmf_ast_items_t *body, nmf_ast_type_name_t *type)
{
    graph_lift_t *g = e->standalone;
    const nmo_behavior_state_t *s = e->graph;
    if (!s || !identifier(e->root->name) || s->inputs.count > EVENT_PORTS || s->outputs.count > EVENT_PORTS ||
        s->sub_behaviors.count > EVENT_PORTS ||
        !capture_storage(e, &s->in_parameters, NMF_PORT_IN) ||
        !capture_storage(e, &s->out_parameters, NMF_PORT_OUT) ||
        !capture_storage(e, &s->local_parameters, NMF_PORT_LOCAL))
        return false;
    const char *identity = NULL;
    for (size_t i = 0; i < e->storage_count; i++) {
        if (!strcmp(e->storage[i].object->name, NMF_BLOCK_IDENTITY_LOCAL)) {
            identity = e->storage[i].text;
            e->storage[i] = e->storage[--e->storage_count];
            break;
        }
    }
    find_shared(e);
    order_storage(e);
    bool protocol = false;
    for (size_t i = 0; i < s->sub_behaviors.count; i++) {
        const nmo_object_t *child = event_child(e, i);
        if (!child)
            return false;
        protocol |= role_name(child, "$flow.active.") || role_name(child, "$flow.latch.");
    }
    e->inline_tests = true;
    e->prefer_if = true;
    if (protocol ? !capture_protocol(g->doc, e, g->scratch, a) : !ordinary_graph(e, a))
        return false;
    nmf_ast_item_t *life;
    bool order;
    if (event_items(e, a, body, &life, &order) != NMO_OK || !body->data)
        return false;
    body->count += e->orders.count;
    if (!identity)
        return true;
    /* A block declares its interface before its implementation. Native
     * register allocation can precede the ordinary parameter records. */
    size_t at = 0;
    for (size_t i = 0; i < body->count; i++) {
        nmf_ast_item_t *item = body->data[i];
        if (item->kind != NMF_ITEM_PORT)
            continue;
        memmove(body->data + at + 1, body->data + at, (i - at) * sizeof(item));
        body->data[at++] = item;
    }
    nmf_guid_t guid;
    uint32_t version;
    if (!nmf_block_identity_read(identity, &guid, &version))
        return false;
    for (size_t i = 0; i < g->count; i++) {
        lifted_block_t *b = g->blocks[i];
        if (nmf_guid_equal(b->guid, guid) && b->version == version) {
            *type = (nmf_ast_type_name_t){&b->root.name, 1};
            body->count = at;
            return true;
        }
    }
    if (g->count == EVENT_PORTS)
        return false;
    lifted_block_t *b = nmf_arena_alloc(a, sizeof(*b));
    if (!b)
        return false;
    char name[96];
    snprintf(name, sizeof(name), "%.72sBlock", e->root->name);
    *b = (lifted_block_t){guid, version, {.kind = NMF_ROOT_BLOCK, .name = event_name(a, name), .as.block.items = *body}};
    g->blocks[g->count++] = b;
    *type = (nmf_ast_type_name_t){&b->root.name, 1};
    *body = (nmf_ast_items_t){0};
    return !a->failed;
}

static bool nested_graph(events_t *parent, nmf_arena_t *a, const nmo_object_t *o)
{
    graph_lift_t *g = parent->standalone;
    if (g->depth >= 32)
        return false;
    events_t *child = nmf_arena_alloc(a, sizeof(*child));
    if (!child)
        return false;
    *child = (events_t){.repo = parent->repo, .model = parent->model, .root = o, .graph = o->state,
                        .identified = parent->identified,
                        .stop = 1, .standalone = g};
    nmf_ast_items_t body = {0};
    nmf_ast_type_name_t type = {0};
    g->depth++;
    bool ok = graph_body(child, a, &body, &type);
    g->depth--;
    if (!ok)
        return false;
    nmf_ast_item_t *item = protocol_item(parent, a, 0, type.count ? NMF_ITEM_NODE : NMF_ITEM_GRAPH);
    if (!item || !identify_item(parent, a, item, o->id))
        return false;
    if (type.count) {
        item->as.node.name = event_name(a, o->name);
        item->as.node.type = type;
        item->as.node.exact = body.count != 0;
        item->as.node.body = body;
    } else {
        item->as.graph.name = event_name(a, o->name);
        item->as.graph.items = body;
    }
    return !a->failed;
}

nmo_status_t nmf_graph_source(nmo_document_t *doc, const nmf_libraries_t *libraries, nmf_arena_t *a,
                              const nmf_ast_root_t *bound, bool identified, nmf_buffer_t *text)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    if (!libraries || nmo_object_repository_get_count(repo) > EVENT_OBJECTS)
        return NMO_ERR_NOT_SUPPORTED;
    nmo_script_model_t *model = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_model_build(doc, NULL, &model));
    size_t count;
    const nmo_object_id_t *ids = nmo_script_model_roots(model, &count);
    const nmo_object_t *root = count == 1 ? nmo_object_repository_find_by_id(repo, ids[0]) : NULL;
    graph_lift_t g = {.doc = doc, .scratch = nmo_arena_create(NULL, 4096)};
    nmf_type_names_open(&g.types, libraries, nmo_context_get_type_registry(nmo_document_get_context(doc)));
    nmf_ast_value_t owner = {.kind = NMF_VALUE_UNSIGNED};
    nmf_ast_root_t script = {.kind = NMF_ROOT_SCRIPT, .as.script.owner = &owner};
    events_t e = {.repo = repo, .model = model, .root = root, .graph = root ? root->state : NULL,
                  .stop = 1, .standalone = &g, .identified = identified};
    bool ok = root && root->class_id == NMO_CID_BEHAVIOR && g.scratch &&
              graph_body(&e, a, &script.as.script.items, &script.as.script.type);
    if (ok && bound) {
        script.as.script.owner_symbol = bound->as.script.owner_symbol;
        script.as.script.host_identity = bound->as.script.host_identity;
    }
    if (ok && bound && identified) {
        script.attributes = id_attribute(a, root);
        script.attribute_count = 1;
        ok = script.attributes && !g.count;
    } else if (ok && bound) {
        /* The binding owns the physical slot shape of a native instance. */
        bool handler = false;
        for (size_t i = 0; i < script.as.script.items.count; i++) {
            nmf_ast_item_t *item = script.as.script.items.data[i];
            handler |= item->kind == NMF_ITEM_HANDLER;
            if (item->kind == NMF_ITEM_NODE) {
                item->as.node.exact = false;
                item->as.node.body = (nmf_ast_items_t){0};
            }
        }
        ok = handler && !g.count;
        script.attribute_count = bound->attribute_count;
        script.attributes = bound->attributes;
    }
    if (ok) {
        if (g.imported)
            nmf_printf(text, "import types as Types;\n\n");
        for (size_t i = 0; i < g.count; i++) {
            lifted_block_t *b = g.blocks[i];
            nmf_printf(text, "@[guid: guid\"%08X-%08X\", version: %u]\n", b->guid.d1, b->guid.d2, b->version);
            nmf_ast_write_root(text, &b->root);
            nmf_printf(text, "\n");
        }
        script.name = bound && !identified ? bound->name : event_name(a, root->name);
        if (script.as.script.type.count)
            script.kind = NMF_ROOT_INSTANCE;
        if (bound)
            nmf_ast_write_root(text, &script);
        else
            nmf_readable_standalone(text, a, &script);
    }
    nmf_type_names_close(&g.types);
    nmo_script_model_destroy(model);
    if (!g.scratch)
        return NMO_ERR_NOMEM;
    nmo_arena_destroy(g.scratch);
    return text->failed || a->failed ? NMO_ERR_NOMEM : ok ? NMO_OK : NMO_ERR_NOT_SUPPORTED;
}
