/* The ports of a prototype written as declarations. */
#include "ports.h"

#include "nmf/block_ids.h"
#include "../model/parameter_types.h"
#include "../model/behavior_flags.h"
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
static nmf_ast_expr_t *constructor(ports_t *p, const char *name, nmf_ast_expr_t *const *arguments,
                                   size_t count)
{
    nmf_ast_expr_t *e = nmf_arena_alloc(p->arena, sizeof(*e));
    nmf_ast_postfix_t *call = nmf_arena_alloc(p->arena, sizeof(*call));
    nmf_ast_argument_t *items = nmf_arena_alloc(p->arena, (count ? count : 1) * sizeof(*items));
    if (!e || !call || !items) {
        p->failed = true;
        return NULL;
    }
    for (size_t i = 0; i < count; i++)
        items[i] = (nmf_ast_argument_t){.value = arguments[i]};
    call->kind = NMF_POSTFIX_CALL;
    call->as.call = (nmf_ast_arguments_t){items, count};
    e->kind = NMF_EXPR_PATH;
    e->as.path.name = label(p, name);
    e->as.path.postfix = call;
    e->as.path.count = 1;
    return e;
}
/* A structure's value: its type's name and its members, each frozen as
 * exact bytes, or none for an object. */
static nmf_ast_expr_t *structure(ports_t *p, const nmf_catalog_t *catalog, const nmf_role_t *v,
                                 const char *type)
{
    nmf_store_member_t *members;
    size_t count;
    if (nmf_value_members(catalog, v, &members, &count) != NMF_OK) {
        p->failed = true;
        return NULL;
    }
    nmf_ast_expr_t **arguments = nmf_arena_alloc(p->arena, (count ? count : 1) * sizeof(*arguments));
    for (size_t i = 0; arguments && i < count; i++)
        arguments[i] = members[i].value.form == NMF_STORE_OBJECT
                           ? literal(p, (nmf_ast_value_t){.kind = NMF_VALUE_NONE})
                           : bytes_literal(p, members[i].value.bytes, members[i].value.size);
    free(members);
    if (!arguments) {
        p->failed = true;
        return NULL;
    }
    return constructor(p, type, arguments, count);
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
        item->as.port.type.name = label(p, type);
    p->items.data[p->items.count++] = item;
    return item;
}

nmf_status_t nmf_native_slots(const nmf_catalog_t *catalog, const nmf_prototype_t *p,
                              nmf_arena_t *arena, nmf_ast_items_t *out, nmf_diagnostic_t *r)
{
    ports_t body = {.arena = arena};
    *out = (nmf_ast_items_t){0};
    if (p->flags & NMF_BEHAVIOR_TARGETABLE) {
        nmf_guid_t type;
        int cid = p->compatible_class ? p->compatible_class : NMF_CLASS_BEHAVIORAL_OBJECT;
        const char *name = catalog->class_type(catalog->user, cid, &type)
                               ? catalog->type_name(catalog->user, type) : NULL;
        if (!name)
            return fail(r, "native target class has no registered parameter type");
        nmf_ast_item_t *target = port(&body, NMF_PORT_TARGET, "Target", name);
        if (target)
            target->as.port.host_type = type;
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
            if (q) {
                q->as.port.host_type = desc->type;
                uint32_t retypes = lane == 0 ? NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS |
                                                   NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS
                                   : lane == 1 ? NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS |
                                                   NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS
                                   : setting ? 0
                                             : NMF_BEHAVIOR_CREATES_LOCALS;
                q->as.port.retypable = (p->flags & retypes) != 0;
            }
        }
    if (body.failed)
        return NMF_OUT_OF_MEMORY;
    *out = body.items;
    return NMF_OK;
}

/* Freeze one unoverridden catalog default in the syntax for its storage. A
 * slot given another type keeps the default only if that type holds it. */
static nmf_status_t default_value(ports_t *body, const nmf_catalog_t *catalog,
                                  const nmf_slot_t *desc, nmf_ast_item_t *q, nmf_diagnostic_t *r)
{
    bool retyped = !nmf_guid_equal(q->as.port.host_type, desc->type);
    nmf_role_t v = {.type = retyped ? q->as.port.host_type : desc->type};
    nmf_status_t rc = nmf_value_encode(catalog, &v, desc->literal, desc->value, retyped ? NULL : r);
    if (retyped && rc != NMF_OK && rc != NMF_OUT_OF_MEMORY)
        rc = NMF_OK;
    else if (rc == NMF_OK) {
        const char *type = q->as.port.type.name.text.data;
        nmf_ast_expr_t *value;
        if (v.extended && v.storage_mode == NMF_STORAGE_MANAGER) {
            nmf_ast_value_t slot = {.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = v.manager_index};
            if (v.symbol)
                slot = (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = label(body, v.symbol).text};
            nmf_ast_expr_t *index = literal(body, slot);
            /* A message or an attribute by its constructor; another
             * manager's entry by its index or name alone. */
            bool message = nmf_guid_equal(v.type, NMF_GUID_MESSAGE);
            value = message || nmf_guid_equal(v.type, NMF_GUID_ATTRIBUTE)
                        ? constructor(body, message ? "message" : "attribute", &index, 1)
                        : index;
        } else if (nmf_guid_equal(v.type, NMF_GUID_STRING)) {
            bool cstr = v.bytes && v.byte_count && v.bytes[v.byte_count - 1] == 0 &&
                        !memchr(v.bytes, 0, v.byte_count - 1);
            value = cstr ? literal(body, (nmf_ast_value_t){.kind = NMF_VALUE_STRING,
                                                           .as.text = label(body, (char *)v.bytes).text})
                         : bytes_literal(body, v.bytes, v.byte_count);
        } else if (v.object_value && q->as.port.unfed) {
            value = NULL;
        } else {
            value = v.object_value ? literal(body, (nmf_ast_value_t){.kind = NMF_VALUE_NONE})
                    : v.members    ? structure(body, catalog, &v, type)
                                   : bytes_literal(body, v.bytes, v.byte_count);
        }
        q->as.port.value = value;
    }
    free(v.bytes);
    free(v.symbol);
    free(v.script);
    return body->failed ? NMF_OUT_OF_MEMORY : rc;
}

static bool slot_omitted(nmf_ast_items_t without, bool *used, nmf_port_kind_t lane, const char *name)
{
    if (!name)
        return false;
    for (size_t i = 0; i < without.count; i++) {
        const nmf_ast_item_t *w = without.data[i];
        if (!used[i] && w && w->kind == NMF_ITEM_PORT && w->as.port.absent && !w->as.port.pulse &&
            w->as.port.lane == lane && nmf_text_is(w->as.port.name.text, name)) {
            used[i] = true;
            return true;
        }
    }
    return false;
}

nmf_status_t nmf_native_defaults(const nmf_catalog_t *catalog, const nmf_prototype_t *p,
                                 nmf_arena_t *arena, nmf_ast_items_t slots, nmf_ast_items_t without,
                                 nmf_diagnostic_t *r)
{
    ports_t body = {.arena = arena};
    bool *used_without = without.count ? calloc(without.count, sizeof(*used_without)) : NULL;
    if (without.count && !used_without)
        return NMF_OUT_OF_MEMORY;
    const nmf_slot_t *next[] = {[NMF_PORT_IN] = p->input_parameters,
                                [NMF_PORT_OUT] = p->output_parameters,
                                [NMF_PORT_LOCAL] = p->locals, [NMF_PORT_SETTING] = p->settings};
    const nmf_slot_t *end[] = {[NMF_PORT_IN] = p->input_parameters + p->input_parameter_count,
                               [NMF_PORT_OUT] = p->output_parameters + p->output_parameter_count,
                               [NMF_PORT_LOCAL] = p->locals + p->local_count,
                               [NMF_PORT_SETTING] = p->settings + p->setting_count};
    nmf_status_t rc = NMF_OK;
    for (size_t i = 0; i < slots.count; i++) {
        nmf_ast_item_t *q = slots.data[i];
        nmf_port_kind_t lane = q->as.port.lane;
        if (q->as.port.pulse || lane == NMF_PORT_TARGET)
            continue;
        while (used_without && next[lane] < end[lane] &&
               slot_omitted(without, used_without, lane, next[lane]->name))
            next[lane]++;
        /* A slot the node adds beyond its prototype's has no default. */
        if (next[lane] == end[lane])
            continue;
        const nmf_slot_t *desc = next[lane]++;
        if (q->as.port.overridden || (lane == NMF_PORT_IN && !desc->value && !desc->literal))
            continue;
        rc = default_value(&body, catalog, desc, q, r);
        if (rc != NMF_OK)
            break;
    }
    free(used_without);
    return rc;
}
