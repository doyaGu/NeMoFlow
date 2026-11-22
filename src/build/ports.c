/* The ports of a prototype written as declarations. */
#include "ports.h"

#include "values.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

static nmf_status_t fail(nmf_diagnostic_t *d, const char *text)
{
    return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_NATIVE: %s", text);
}

typedef struct ports {
    nmf_arena_t *arena;
    nmf_ast_items_t items;
    bool failed;
} ports_t;

static nmf_ast_name_t label(ports_t *p, const char *text)
{
    nmf_ast_name_t name = {.text = nmf_arena_text(p->arena, text, strlen(text))};
    p->failed |= !name.text.data;
    return name;
}
static nmf_ast_expr_t *literal(ports_t *p, nmf_ast_value_t value)
{
    nmf_ast_expr_t *e = nmf_arena_alloc(p->arena, sizeof(*e));
    nmf_ast_value_t *v = nmf_arena_alloc(p->arena, sizeof(*v));
    if (!e || !v) {
        p->failed = true;
        return NULL;
    }
    *v = value;
    e->kind = NMF_EXPR_VALUE;
    e->as.value = v;
    return e;
}
/* A bytes literal: lower-case hexadecimal digits. */
static nmf_ast_expr_t *bytes_literal(ports_t *p, const uint8_t *data, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    char *hex = malloc(size * 2 + 1);
    if (!hex) {
        p->failed = true;
        return NULL;
    }
    for (size_t i = 0; i < size; i++) {
        hex[i * 2] = digits[data[i] >> 4];
        hex[i * 2 + 1] = digits[data[i] & 15];
    }
    nmf_ast_value_t value = {.kind = NMF_VALUE_BYTES,
                              .as.text = nmf_arena_text(p->arena, hex, size * 2)};
    free(hex);
    p->failed |= !value.as.text.data;
    return literal(p, value);
}
/* name(argument) */
static nmf_ast_expr_t *constructor(ports_t *p, const char *name, nmf_ast_expr_t *argument)
{
    nmf_ast_expr_t *e = nmf_arena_alloc(p->arena, sizeof(*e));
    nmf_ast_postfix_t *call = nmf_arena_alloc(p->arena, sizeof(*call));
    nmf_ast_argument_t *item = nmf_arena_alloc(p->arena, sizeof(*item));
    if (!e || !call || !item) {
        p->failed = true;
        return NULL;
    }
    item->value = argument;
    call->kind = NMF_POSTFIX_CALL;
    call->as.call = (nmf_ast_arguments_t){item, 1};
    e->kind = NMF_EXPR_PATH;
    e->as.path.name = label(p, name);
    e->as.path.postfix = call;
    e->as.path.count = 1;
    return e;
}
static nmf_ast_item_t *port(ports_t *p, nmf_port_kind_t lane, const char *name, const char *type)
{
    nmf_ast_item_t *item = nmf_arena_alloc(p->arena, sizeof(*item));
    nmf_ast_item_t **grown = NULL;
    if (item && !(p->items.count & (p->items.count - 1))) {
        grown = nmf_arena_alloc(p->arena,
                                 (p->items.count ? p->items.count * 2 : 1) * sizeof(*grown));
        if (grown && p->items.count)
            memcpy(grown, p->items.data, p->items.count * sizeof(*grown));
        if (grown)
            p->items.data = grown;
        else
            item = NULL;
    }
    if (!item) {
        p->failed = true;
        return NULL;
    }
    item->kind = NMF_ITEM_PORT;
    item->as.port.lane = lane;
    item->as.port.name = label(p, name);
    item->as.port.pulse = type == NULL;
    if (type)
        item->as.port.type = label(p, type);
    p->items.data[p->items.count++] = item;
    return item;
}

nmf_status_t nmf_native_ports(const nmf_catalog_t *catalog, const nmf_prototype_t *p,
                              nmf_arena_t *arena, nmf_ast_items_t *out, nmf_diagnostic_t *r)
{
    ports_t body = {.arena = arena};
    *out = (nmf_ast_items_t){0};
    if (p->flags & NMF_BEHAVIOR_TARGETABLE) {
        nmf_guid_t type;
        int cid = p->compatible_class ? p->compatible_class : NMF_CLASS_BEHAVIORAL_OBJECT;
        if (!catalog->class_type(catalog->user, cid, &type))
            return fail(r, "native target class has no registered parameter type");
        port(&body, NMF_PORT_TARGET, "Target", catalog->type_name(catalog->user, type));
    }

    for (size_t i = 0; i < p->input_count; i++)
        port(&body, NMF_PORT_IN, p->inputs[i], NULL);
    for (size_t i = 0; i < p->output_count; i++)
        port(&body, NMF_PORT_OUT, p->outputs[i], NULL);
    size_t li = 0, si = 0, total = p->local_count + p->setting_count;
    for (unsigned lane = 0; lane < 3; lane++)
        for (size_t i = 0; i < (lane == 0   ? p->input_parameter_count
                                : lane == 1 ? p->output_parameter_count
                                            : total);
             i++) {
            bool setting = lane == 2 && p->setting_order[i];
            const nmf_slot_t *desc = lane == 0   ? &p->input_parameters[i]
                                     : lane == 1 ? &p->output_parameters[i]
                                     : setting   ? &p->settings[si++]
                                                 : &p->locals[li++];
            const char *type = catalog->type_name(catalog->user, desc->type);
            if (!type)
                return fail(r, "catalog parameter type has no stable name");
            nmf_ast_item_t *q = port(&body,
                                      lane == 0   ? NMF_PORT_IN
                                      : lane == 1 ? NMF_PORT_OUT
                                      : setting   ? NMF_PORT_SETTING
                                                  : NMF_PORT_LOCAL,
                                      desc->name, type);
            if (q && (lane != 0 || desc->value || desc->literal)) {
                nmf_role_t v = {.type = desc->type};
                nmf_status_t rc = nmf_value_encode(catalog, &v, desc->literal, desc->value, r);
                if (rc != NMF_OK) {
                    free(v.bytes);
                    free(v.symbol);
                    return rc;
                }
                nmf_ast_expr_t *value =
                    v.object_value ? literal(&body, (nmf_ast_value_t){.kind = NMF_VALUE_NONE})
                                   : bytes_literal(&body, v.bytes, v.byte_count);
                if (v.extended && v.storage_mode == NMF_STORAGE_MANAGER) {
                    nmf_ast_value_t slot = {.kind = NMF_VALUE_UNSIGNED,
                                             .as.unsigned_integer = v.manager_index};
                    if (v.symbol)
                        slot = (nmf_ast_value_t){.kind = NMF_VALUE_STRING,
                                                  .as.text = label(&body, v.symbol).text};
                    value = constructor(&body,
                                        nmf_guid_equal(v.type, NMF_GUID_MESSAGE) ? "message"
                                                                                 : "attribute",
                                        literal(&body, slot));
                }
                /* Strings have text syntax; all fixed-width defaults freeze exact bytes. */
                if (nmf_guid_equal(v.type, NMF_GUID_STRING))
                    value = literal(&body,
                                    (nmf_ast_value_t){.kind = NMF_VALUE_STRING,
                                                       .as.text = label(&body, (char *)v.bytes).text});
                q->as.port.value = value;
                free(v.bytes);
                free(v.symbol);
            }
        }
    if (body.failed)
        return NMF_OUT_OF_MEMORY;
    *out = body.items;
    return NMF_OK;
}

/* Anything beyond pulse ports and Nop relays is native parameter structure. */
typedef struct templates {
    const nmf_ast_t *tree;
} templates_t;
static bool native_item(const nmf_ast_item_t *v, void *user)
{
    const templates_t *templates = user;
    if (v->kind == NMF_ITEM_PORT)
        return !v->as.port.pulse ||
               (v->as.port.lane != NMF_PORT_IN && v->as.port.lane != NMF_PORT_OUT);
    if (v->kind != NMF_ITEM_NODE)
        return false;
    if (!v->as.node.type.count)
        return true;
    nmf_text_t leaf = v->as.node.type.segments[v->as.node.type.count - 1].text;
    if (leaf.size == 3 && !memcmp(leaf.data, "Nop", 3))
        return false;
    /* An instance of a module of this source is not a native node. */
    for (size_t i = 0; i < templates->tree->root_count; i++) {
        const nmf_ast_root_t *root = templates->tree->roots[i];
        if (root->kind == NMF_ROOT_MODULE && root->name.text.size == leaf.size &&
            !memcmp(root->name.text.data, leaf.data, leaf.size))
            return false;
    }
    return true;
}
bool nmf_source_uses_native(const nmf_ast_t *tree)
{
    const nmf_ast_search_t search = {.item = native_item, .user = &(templates_t){tree}};
    nmf_ast_items_t items;
    for (size_t i = 0; i < tree->root_count; i++)
        if (nmf_ast_root_children(tree->roots[i], &items) && nmf_ast_search_items(&search, items))
            return true;
    return false;
}
