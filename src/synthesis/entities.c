/* Saved entity bindings use a relocatable object Local and a weak identity
 * sampled at Start. The identity Locals survive stop, start and graph reset. */
#include "graph.h"
#include "stamp.h"

#include <string.h>

static const char *const handle_names[] = {
    NMF_ENTITY_ID_SLOT, NMF_ENTITY_LOW_SLOT, NMF_ENTITY_HIGH_SLOT,
};

void nmf_native_entities(nmf_native_t *n, const uint32_t *file_ids)
{
    if (!n->b->entity_count)
        return;
    n->entities = nmf_arena_alloc(&n->arena, n->b->entity_count * sizeof(*n->entities));
    if (!n->entities) {
        n->failed = true;
        return;
    }
    nmf_graph_t *g = &n->graph;
    for (size_t i = 0; i < n->b->entity_count; i++) {
        if (n->b->entities[i].storage != i)
            continue;
        nmf_entity_storage_t *entity = &n->entities[i];
        entity->object = nmf_graph_name(g, "entity_object", (unsigned)i);
        nmf_node_field(g, &g->items, NMF_PORT_LOCAL, entity->object, "3D Entity")->as.port.value =
            nmf_graph_object(g, file_ids[i]);
        for (size_t k = 0; k < NMF_ENTITY_HANDLE_WORDS; k++)
            entity->handle[k] = nmf_graph_local(g, nmf_graph_name(g, "entity_handle", (unsigned)i),
                                                NMF_TYPE_INT, 0);
    }
}

static nmf_ast_items_t *access(nmf_native_t *n, unsigned index, const char *node,
                                const char *prototype)
{
    nmf_graph_t *g = &n->graph;
    const nmf_entity_storage_t *entity = &n->entities[n->b->entities[index].storage];
    nmf_ast_items_t *ports = nmf_graph_node(g, node, prototype, "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Done");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Fault");
    nmf_node_field(g, ports, NMF_PORT_IN, NMF_ENTITY_OBJECT_SLOT, "3D Entity");
    nmf_graph_link(g, nmf_named(entity->object), nmf_pin(node, "pin", 0));
    for (unsigned k = 0; k < NMF_ENTITY_HANDLE_WORDS; k++) {
        nmf_node_field(g, ports, NMF_PORT_IN, handle_names[k], "int");
        nmf_graph_link(g, nmf_named(entity->handle[k]), nmf_pin(node, "pin", 1 + k));
    }
    return ports;
}

static nmf_pin_t result(nmf_graph_t *g, const char *node, nmf_pin_t next, nmf_pin_t fail)
{
    nmf_graph_link(g, nmf_pin(node, "out", 0), next);
    nmf_graph_link(g, nmf_pin(node, "out", 1), fail);
    return nmf_pin(node, "in", 0);
}

nmf_pin_t nmf_native_bind_entities(nmf_native_t *n, nmf_pin_t next, nmf_pin_t fail)
{
    if (!n->b->entity_count || n->failed)
        return next;
    nmf_graph_t *g = &n->graph;
    fail = nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->yes), nmf_named(n->fault),
                          "entity_bind_error", 0, fail, false);
    for (size_t i = n->b->entity_count; i-- > 0;) {
        if (n->b->entities[i].storage != i)
            continue;
        const char *node = nmf_graph_name(g, "bind_entity", (unsigned)i);
        nmf_ast_items_t *ports = access(n, (unsigned)i, node, NMF_ENTITY_BIND_NAME);
        for (unsigned k = 0; k < NMF_ENTITY_HANDLE_WORDS; k++) {
            nmf_node_field(g, ports, NMF_PORT_OUT, handle_names[k], "int");
            nmf_graph_link(g, nmf_pin(node, "pout", k), nmf_named(n->entities[i].handle[k]));
        }
        next = result(g, node, next, fail);
    }
    return next;
}

nmf_pin_t nmf_native_position(nmf_native_t *n, unsigned entity, unsigned dst,
                              nmf_pin_t next, nmf_pin_t fail)
{
    nmf_graph_t *g = &n->graph;
    const char *node = nmf_graph_name(g, "position", entity);
    nmf_ast_items_t *ports = access(n, entity, node, NMF_ENTITY_POSITION_NAME);
    nmf_node_field(g, ports, NMF_PORT_OUT, "Position", "vec3");
    if (n->cell_readers[dst])
        nmf_graph_link(g, nmf_pin(node, "pout", 0), nmf_named(nmf_native_cell(n, dst)));
    return result(g, node, next, fail);
}

typedef struct transform_places {
    nmf_native_t *n;
    const nmf_step_t *s;
    nmf_pin_t next, fail;
} transform_places_t;

/* The vector is found when its link is added: an operand that is a literal
 * adds the local that holds it. */
static nmf_pin_t transform_place(void *user, size_t parameter)
{
    /* entity, identity, low, high, instance, vector, go, next, fail */
    enum { ENTITY, HANDLE, VECTOR = HANDLE + NMF_ENTITY_HANDLE_WORDS + 1, GO, NEXT, FAIL };
    const transform_places_t *t = user;
    const nmf_entity_storage_t *entity =
        &t->n->entities[t->n->b->entities[t->s->as.invoke.entity].storage];
    if (parameter == ENTITY)
        return nmf_named(entity->object);
    if (parameter < HANDLE + NMF_ENTITY_HANDLE_WORDS)
        return nmf_named(entity->handle[parameter - HANDLE]);
    if (parameter == VECTOR)
        return nmf_named(nmf_native_operand(t->n, &t->s->as.invoke.a));
    return parameter == NEXT ? t->next : t->fail;
}

nmf_pin_t nmf_native_transform(nmf_native_t *n, const nmf_step_t *s, nmf_pin_t next, nmf_pin_t fail)
{
    nmf_graph_t *g = &n->graph;
    unsigned index = s->as.invoke.target;
    bool translate = n->b->instances[index].kind == NMF_INSTANCE_TRANSLATE;
    const char *instance = n->instances[index];
    const nmf_ast_expr_t *called = nmf_graph_value(
        g, (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = {instance, strlen(instance)}});
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(
                            g->templates,
                            translate ? NMF_TEMPLATE_TRANSLATE : NMF_TEMPLATE_SET_POSITION, 0),
                        .values = (const nmf_ast_expr_t *[]){NULL, NULL, NULL, NULL, called, NULL,
                                                             NULL, NULL, NULL},
                        .actual = transform_place,
                        .user = &(transform_places_t){n, s, next, fail},
                        .names = &(nmf_stamp_name_t){.kind = "transform", .slot = index},
                    },
                    &entry);
    return entry;
}

nmf_pin_t nmf_native_entity_guard(nmf_native_t *n, unsigned entity, nmf_pin_t next, nmf_pin_t fail)
{
    nmf_graph_t *g = &n->graph;
    const char *node = nmf_graph_name(g, "check_entity", entity);
    access(n, entity, node, NMF_ENTITY_GUARD_NAME);
    return result(g, node, next, fail);
}
