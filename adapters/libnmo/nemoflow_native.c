/* Catalog signatures and value normalization. No runtime execution or edits. */
#include "nemoflow_native.h"
#include "nemoflow_storage.h"
#include "object/nmo_context.h"
#include "type/nmo_type_system.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_class_ids.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <math.h>
#include <limits.h>
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmo_flow_report_t *r, const char *s)
{
    return flow_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_NATIVE: %s", s);
}
typedef struct lookup {
    const char *name;
    const nmo_behavior_proto_t *found;
    unsigned count;
} lookup_t;
static int visit(const nmo_behavior_proto_t *p, void *u)
{
    lookup_t *v = u;
    if (eq(p->name, v->name)) {
        v->found = p;
        v->count++;
    }
    return 0;
}
const nmo_behavior_proto_t *flow_native_find(nmo_context_t *ctx, const char *name)
{
    lookup_t v = {.name = name};
    nmo_behavior_registry_foreach(nmo_context_get_bb_registry(ctx), visit, &v);
    return v.count == 1 ? v.found : NULL;
}
nmo_status_t flow_native_type(nmo_context_t *ctx, const char *name, nmo_guid_t *out,
                              nmo_flow_report_t *r)
{
    if (eq(name, "int"))
        *out = CKPGUID_INT;
    else if (eq(name, "bool"))
        *out = CKPGUID_BOOL;
    else if (eq(name, "float"))
        *out = CKPGUID_FLOAT;
    else if (eq(name, "str"))
        *out = CKPGUID_STRING;
    else if (nmo_type_registry_name_to_guid(nmo_context_get_type_registry(ctx), name, out) !=
             NMO_OK)
        return fail(r, "unknown exact parameter type name");
    return NMO_OK;
}
/* Values use canonical buffers. Object references currently admit null only;
 * manager and custom SaveLoad storage are rejected before transaction creation. */
nmo_status_t flow_native_value(nmo_context_t *ctx, flow_role_t *v, const flow_ast_expr_t *value,
                               const char *def, nmo_flow_report_t *r)
{
    const nmo_type_descriptor_t *t =
        nmo_type_registry_find_by_guid(nmo_context_get_type_registry(ctx), v->type);
    if (!t)
        return fail(r, "parameter type is absent from the frozen registry");
    free(v->bytes);
    v->bytes = NULL;
    v->byte_count = 0;
    v->object_value = false;
    bool handled = false;
    NMO_RETURN_IF_ERROR(flow_storage_parse(ctx, v, value, def, &handled, r));
    if (handled)
        return NMO_OK;
    if (nmo_guid_equals(v->type, CKPGUID_MESSAGE) || nmo_guid_equals(v->type, CKPGUID_ATTRIBUTE))
        return fail(r,
                    "manager-backed values require an explicit existing-manager binding profile");
    if (t->category & NMO_TYPE_CATEGORY_OBJECT_REF) {
        if ((value && !flow_literal_is(value, FLOW_VALUE_NONE)) ||
            (def && def[0] && strcmp(def, "NULL") && strcmp(def, "0")))
            return fail(r, "object storage currently requires none; external references need an "
                           "ownership contract");
        v->object_value = true;
        return NMO_OK;
    }
    if (t->category & (NMO_TYPE_CATEGORY_POINTER | NMO_TYPE_CATEGORY_ARRAY) || t->size > 4096)
        return fail(r, "custom pointer/array storage is outside the structural value profile");
    bool string = nmo_guid_equals(v->type, CKPGUID_STRING);
    const char *text = flow_literal_text(value, FLOW_VALUE_STRING);
    if (string) {
        if (value && !text)
            return fail(r, "str storage requires a string literal");
        if (!text)
            text = def ? def : "";
        v->byte_count = strlen(text) + 1;
        if (v->byte_count > 4096)
            return fail(r, "string storage limit exceeded");
        v->bytes = malloc(v->byte_count);
        if (!v->bytes)
            return NMO_ERR_NOMEM;
        memcpy(v->bytes, text, v->byte_count);
        return NMO_OK;
    }
    v->byte_count = t->size;
    if (!t->size)
        return fail(r, "custom/empty storage requires a future SaveLoad profile");
    v->bytes = calloc(1, t->size);
    if (!v->bytes)
        return NMO_ERR_NOMEM;
    const char *hex = flow_literal_text(value, FLOW_VALUE_BYTES);
    if (hex) {
        if (strlen(hex) != t->size * 2)
            return fail(r, "buffer literal does not match the exact type width");
        for (size_t i = 0; i < t->size; i++) {
            unsigned x;
            if (sscanf(hex + 2 * i, "%2x", &x) != 1)
                return fail(r, "invalid buffer literal");
            v->bytes[i] = (uint8_t)x;
        }
        return NMO_OK;
    }
    if (nmo_guid_equals(v->type, CKPGUID_BOOL)) {
        uint32_t x = 0;
        if (value) {
            if (!flow_literal_is(value, FLOW_VALUE_BOOL))
                return fail(r, "bool storage requires true/false");
            x = value->as.value->as.boolean;
        } else if (def && def[0]) {
            if (!eq(def, "TRUE") && !eq(def, "FALSE") && !eq(def, "true") && !eq(def, "false") &&
                !eq(def, "0") && !eq(def, "1"))
                return fail(r, "unrecognized catalog bool default");
            x = eq(def, "TRUE") || eq(def, "true") || eq(def, "1");
        }
        memcpy(v->bytes, &x, 4);
        return NMO_OK;
    }
    if (nmo_guid_equals(v->type, CKPGUID_INT) ||
        (t->category & (NMO_TYPE_CATEGORY_ENUM | NMO_TYPE_CATEGORY_FLAGS))) {
        int64_t x = 0;
        if (value) {
            uint64_t written;
            if (!flow_literal_integer(value) ||
                (flow_literal_unsigned(value, &written) && written > INT32_MAX))
                return fail(r, "integer storage requires an int32 value");
            x = flow_literal_unsigned(value, &written) ? (int64_t)written
                                                       : value->as.value->as.signed_integer;
        } else if (def && def[0]) {
            char *end;
            errno = 0;
            x = strtoll(def, &end, 0);
            if (errno || *end)
                return fail(r, "symbolic catalog default requires an explicit exact body");
        }
        if (t->size != 4 || x < INT32_MIN || x > INT32_MAX)
            return fail(r, "integer width/range mismatch");
        int32_t n = (int32_t)x;
        memcpy(v->bytes, &n, 4);
        return NMO_OK;
    }
    bool floating = nmo_guid_equals(v->type, CKPGUID_FLOAT) ||
                    nmo_guid_equals(v->type, CKPGUID_TIME) ||
                    nmo_guid_equals(v->type, CKPGUID_ANGLE) ||
                    nmo_guid_equals(v->type, CKPGUID_PERCENTAGE);
    if (floating) {
        double x = 0;
        if (flow_literal_number(value, &x))
            ;
        else if (text || (def && def[0])) {
            char *end;
            errno = 0;
            x = strtod(text ? text : def, &end);
            if (!text && *end == 'f')
                end++;
            if (errno || end == (text ? text : def) || *end)
                return fail(r, "invalid finite float value");
        } else if (value)
            return fail(r, "float storage requires a number or numeric string");
        if (!value && nmo_guid_equals(v->type, CKPGUID_PERCENTAGE))
            x *= .01;
        float f = (float)x;
        if (!isfinite(f))
            return fail(r, "float storage must be finite binary32");
        memcpy(v->bytes, &f, 4);
        return NMO_OK;
    }
    if (value || (def && def[0]))
        return fail(r, "this buffer type requires an exact bytes literal");
    return NMO_OK;
}
/* ---- Default ports ----------------------------------------------------- */

typedef struct ports {
    flow_arena_t *arena;
    flow_ast_items_t items;
    bool failed;
} ports_t;

static flow_ast_name_t label(ports_t *p, const char *text)
{
    flow_ast_name_t name = {.text = flow_arena_text(p->arena, text, strlen(text))};
    p->failed |= !name.text.data;
    return name;
}
static flow_ast_expr_t *literal(ports_t *p, flow_ast_value_t value)
{
    flow_ast_expr_t *e = flow_arena_alloc(p->arena, sizeof(*e));
    flow_ast_value_t *v = flow_arena_alloc(p->arena, sizeof(*v));
    if (!e || !v) {
        p->failed = true;
        return NULL;
    }
    *v = value;
    e->kind = FLOW_EXPR_VALUE;
    e->as.value = v;
    return e;
}
/* A bytes literal: lower-case hexadecimal digits. */
static flow_ast_expr_t *bytes_literal(ports_t *p, const uint8_t *data, size_t size)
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
    flow_ast_value_t value = {.kind = FLOW_VALUE_BYTES,
                              .as.text = flow_arena_text(p->arena, hex, size * 2)};
    free(hex);
    p->failed |= !value.as.text.data;
    return literal(p, value);
}
/* name(argument) */
static flow_ast_expr_t *constructor(ports_t *p, const char *name, flow_ast_expr_t *argument)
{
    flow_ast_expr_t *e = flow_arena_alloc(p->arena, sizeof(*e));
    flow_ast_postfix_t *call = flow_arena_alloc(p->arena, sizeof(*call));
    flow_ast_argument_t *item = flow_arena_alloc(p->arena, sizeof(*item));
    if (!e || !call || !item) {
        p->failed = true;
        return NULL;
    }
    item->value = argument;
    call->kind = FLOW_POSTFIX_CALL;
    call->as.call = (flow_ast_arguments_t){item, 1};
    e->kind = FLOW_EXPR_PATH;
    e->as.path.name = label(p, name);
    e->as.path.postfix = call;
    e->as.path.count = 1;
    return e;
}
static flow_ast_item_t *port(ports_t *p, flow_port_kind_t lane, const char *name, const char *type)
{
    flow_ast_item_t *item = flow_arena_alloc(p->arena, sizeof(*item));
    flow_ast_item_t **grown = NULL;
    if (item && !(p->items.count & (p->items.count - 1))) {
        grown = flow_arena_alloc(p->arena,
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
    item->kind = FLOW_ITEM_PORT;
    item->as.port.lane = lane;
    item->as.port.name = label(p, name);
    item->as.port.pulse = type == NULL;
    if (type)
        item->as.port.type = label(p, type);
    p->items.data[p->items.count++] = item;
    return item;
}

nmo_status_t flow_native_ports(nmo_context_t *ctx, const nmo_behavior_proto_t *p,
                               flow_arena_t *arena, flow_ast_items_t *out, nmo_flow_report_t *r)
{
    ports_t body = {.arena = arena};
    *out = (flow_ast_items_t){0};
    if (p->behavior_flags & CKBEHAVIOR_TARGETABLE) {
        nmo_guid_t type;
        uint32_t cid = p->compatible_class_id ? p->compatible_class_id : NMO_CID_BEOBJECT;
        if (nmo_type_registry_class_id_to_guid(nmo_context_get_type_registry(ctx), cid, &type) !=
            NMO_OK)
            return fail(r, "native target class has no registered parameter type");
        const char *name = nmo_type_registry_guid_to_name(nmo_context_get_type_registry(ctx), type);
        port(&body, FLOW_PORT_TARGET, "Target", name);
    }

    for (uint32_t i = 0; i < p->input_count; i++)
        port(&body, FLOW_PORT_IN, p->inputs[i], NULL);
    for (uint32_t i = 0; i < p->output_count; i++)
        port(&body, FLOW_PORT_OUT, p->outputs[i], NULL);
    uint32_t li = 0, si = 0, total = p->local_param_count + p->setting_count;
    for (uint32_t lane = 0; lane < 3; lane++)
        for (uint32_t i = 0; i < (lane == 0   ? p->input_param_count
                                  : lane == 1 ? p->output_param_count
                                              : total);
             i++) {
            bool setting = lane == 2 && (p->local_order && p->local_order_count == total
                                             ? p->local_order[i] != 0
                                             : i >= p->local_param_count);
            const nmo_behavior_param_desc_t *desc = lane == 0   ? &p->input_params[i]
                                                    : lane == 1 ? &p->output_params[i]
                                                    : setting   ? &p->settings[si++]
                                                                : &p->local_params[li++];
            const char *type =
                nmo_type_registry_guid_to_name(nmo_context_get_type_registry(ctx), desc->type_guid);
            if (!type)
                return fail(r, "catalog parameter type has no stable name");
            flow_ast_item_t *q = port(&body,
                                      lane == 0   ? FLOW_PORT_IN
                                      : lane == 1 ? FLOW_PORT_OUT
                                      : setting   ? FLOW_PORT_SETTING
                                                  : FLOW_PORT_LOCAL,
                                      desc->name, type);
            if (q && (lane != 0 || desc->default_value)) {
                flow_role_t v = {.type = desc->type_guid};
                nmo_status_t rc = flow_native_value(ctx, &v, NULL, desc->default_value, r);
                if (rc != NMO_OK) {
                    free(v.bytes);
                    free(v.symbol);
                    return rc;
                }
                flow_ast_expr_t *value =
                    v.object_value ? literal(&body, (flow_ast_value_t){.kind = FLOW_VALUE_NONE})
                                   : bytes_literal(&body, v.bytes, v.byte_count);
                if (v.extended && v.storage_mode == CKPARAM_MODE_MANAGER) {
                    flow_ast_value_t slot = {.kind = FLOW_VALUE_UNSIGNED,
                                             .as.unsigned_integer = v.manager_index};
                    if (v.symbol)
                        slot = (flow_ast_value_t){.kind = FLOW_VALUE_STRING,
                                                  .as.text = label(&body, v.symbol).text};
                    value = constructor(&body,
                                        nmo_guid_equals(v.type, CKPGUID_MESSAGE) ? "message"
                                                                                 : "attribute",
                                        literal(&body, slot));
                }
                /* Strings have text syntax; all fixed-width defaults freeze exact bytes. */
                if (nmo_guid_equals(v.type, CKPGUID_STRING))
                    value = literal(&body,
                                    (flow_ast_value_t){.kind = FLOW_VALUE_STRING,
                                                       .as.text = label(&body, (char *)v.bytes).text});
                q->as.port.value = value;
                free(v.bytes);
                free(v.symbol);
            }
        }
    if (body.failed)
        return NMO_ERR_NOMEM;
    *out = body.items;
    return NMO_OK;
}

/* Anything beyond pulse ports and Nop relays is native parameter structure. */
typedef struct templates {
    const flow_ast_t *tree;
} templates_t;
static bool native_item(const flow_ast_item_t *v, void *user)
{
    const templates_t *templates = user;
    if (v->kind == FLOW_ITEM_PORT)
        return !v->as.port.pulse ||
               (v->as.port.lane != FLOW_PORT_IN && v->as.port.lane != FLOW_PORT_OUT);
    if (v->kind != FLOW_ITEM_NODE)
        return false;
    if (!v->as.node.type.count)
        return true;
    flow_text_t leaf = v->as.node.type.segments[v->as.node.type.count - 1].text;
    if (leaf.size == 3 && !memcmp(leaf.data, "Nop", 3))
        return false;
    /* An instance of a module of this source is not a native node. */
    for (size_t i = 0; i < templates->tree->root_count; i++) {
        const flow_ast_root_t *root = templates->tree->roots[i];
        if (root->kind == FLOW_ROOT_MODULE && root->name.text.size == leaf.size &&
            !memcmp(root->name.text.data, leaf.data, leaf.size))
            return false;
    }
    return true;
}
bool flow_source_uses_native(const flow_ast_t *tree)
{
    const flow_ast_search_t search = {.item = native_item, .user = &(templates_t){tree}};
    flow_ast_items_t items;
    for (size_t i = 0; i < tree->root_count; i++)
        if (flow_ast_root_children(tree->roots[i], &items) && flow_ast_search_items(&search, items))
            return true;
    return false;
}
