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
nmo_status_t flow_native_value(nmo_context_t *ctx, flow_role_t *v, yyjson_mut_val *value,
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
        if ((value && !yyjson_mut_is_null(value)) ||
            (def && def[0] && strcmp(def, "NULL") && strcmp(def, "0")))
            return fail(r, "object storage currently requires none; external references need an "
                           "ownership contract");
        v->object_value = true;
        return NMO_OK;
    }
    if (t->category & (NMO_TYPE_CATEGORY_POINTER | NMO_TYPE_CATEGORY_ARRAY) || t->size > 4096)
        return fail(r, "custom pointer/array storage is outside the structural value profile");
    bool string = nmo_guid_equals(v->type, CKPGUID_STRING);
    const char *text = yyjson_mut_get_str(value);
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
    const char *hex = yyjson_mut_get_str(yyjson_mut_obj_get(value, "$bytes"));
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
            if (!yyjson_mut_is_bool(value))
                return fail(r, "bool storage requires true/false");
            x = yyjson_mut_get_bool(value);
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
            if (!yyjson_mut_is_int(value) ||
                (yyjson_mut_is_uint(value) && yyjson_mut_get_uint(value) > INT32_MAX))
                return fail(r, "integer storage requires an int32 value");
            x = yyjson_mut_get_sint(value);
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
        if (value && yyjson_mut_is_num(value))
            x = yyjson_mut_get_num(value);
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
static yyjson_mut_val *port(yyjson_mut_doc *d, const char *kind, const char *name, const char *type)
{
    yyjson_mut_val *p = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, p, "kind", kind);
    yyjson_mut_obj_add_strcpy(d, p, "name", name);
    if (type)
        yyjson_mut_obj_add_strcpy(d, p, "type", type);
    return p;
}
yyjson_mut_val *flow_native_body(nmo_context_t *ctx, yyjson_mut_doc *d,
                                 const nmo_behavior_proto_t *p, nmo_flow_report_t *r)
{
    yyjson_mut_val *body = yyjson_mut_arr(d);
    if (p->behavior_flags & CKBEHAVIOR_TARGETABLE) {
        nmo_guid_t type;
        uint32_t cid = p->compatible_class_id ? p->compatible_class_id : NMO_CID_BEOBJECT;
        if (nmo_type_registry_class_id_to_guid(nmo_context_get_type_registry(ctx), cid, &type) !=
            NMO_OK) {
            fail(r, "native target class has no registered parameter type");
            return NULL;
        }
        const char *name = nmo_type_registry_guid_to_name(nmo_context_get_type_registry(ctx), type);
        yyjson_mut_arr_append(body, port(d, "target", "Target", name));
    }

    for (uint32_t i = 0; i < p->input_count; i++)
        yyjson_mut_arr_append(body, port(d, "in", p->inputs[i], NULL));
    for (uint32_t i = 0; i < p->output_count; i++)
        yyjson_mut_arr_append(body, port(d, "out", p->outputs[i], NULL));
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
            if (!type) {
                fail(r, "catalog parameter type has no stable name");
                return NULL;
            }
            yyjson_mut_val *q = port(d,
                                     lane == 0   ? "in"
                                     : lane == 1 ? "out"
                                     : setting   ? "setting"
                                                 : "local",
                                     desc->name, type);
            if (lane != 0 || desc->default_value) {
                flow_role_t v = {.type = desc->type_guid};
                nmo_status_t rc = flow_native_value(ctx, &v, NULL, desc->default_value, r);
                if (rc != NMO_OK) {
                    free(v.bytes);
                    free(v.symbol);
                    return NULL;
                }
                yyjson_mut_val *value =
                    v.object_value ? yyjson_mut_null(d) : flow_bytes(d, v.bytes, v.byte_count);
                if (v.extended && v.storage_mode == CKPARAM_MODE_MANAGER) {
                    value = yyjson_mut_obj(d);
                    yyjson_mut_val *args = yyjson_mut_arr(d);
                    yyjson_mut_obj_add_str(d, value, "name",
                                           nmo_guid_equals(v.type, CKPGUID_MESSAGE) ? "message"
                                                                                    : "attribute");
                    yyjson_mut_obj_add_val(d, value, "args", args);
                    yyjson_mut_arr_append(args, v.symbol ? yyjson_mut_strcpy(d, v.symbol)
                                                         : yyjson_mut_uint(d, v.manager_index));
                }
                /* Strings have text syntax; all fixed-width defaults freeze exact bytes. */
                if (nmo_guid_equals(v.type, CKPGUID_STRING))
                    value = yyjson_mut_strcpy(d, (char *)v.bytes);
                yyjson_mut_obj_add_val(d, q, "value", value);
                free(v.bytes);
                free(v.symbol);
            }
            yyjson_mut_arr_append(body, q);
        }
    return body;
}
bool flow_source_uses_native(yyjson_mut_doc *doc)
{
    const char *modules[64];
    size_t module_count = 0, i0, n0;
    yyjson_mut_val *root;
    yyjson_mut_arr_foreach(
        yyjson_mut_doc_get_root(doc), i0, n0,
        root) if (eq(yyjson_mut_get_str(yyjson_mut_obj_get(root, "kind")), "module") &&
                  module_count < 64) modules[module_count++] =
        yyjson_mut_get_str(yyjson_mut_obj_get(root, "name"));
    yyjson_mut_val *stack[8192];
    size_t n = 1;
    stack[0] = yyjson_mut_doc_get_root(doc);
    while (n) {
        yyjson_mut_val *v, *a = stack[--n];
        size_t i, m;
        yyjson_mut_arr_foreach(a, i, m, v)
        {
            const char *k = yyjson_mut_get_str(yyjson_mut_obj_get(v, "kind"));
            const char *proto = yyjson_mut_get_str(yyjson_mut_obj_get(v, "prototype"));
            bool templ = false;
            for (size_t j = 0; j < module_count; j++)
                if (eq(proto, modules[j]))
                    templ = true;
            if (eq(k, "local") || eq(k, "setting") || eq(k, "target") ||
                ((eq(k, "in") || eq(k, "out")) && yyjson_mut_obj_get(v, "type")) ||
                (eq(k, "node") && !templ && !eq(proto, "Nop")))
                return true;
            if (yyjson_mut_obj_get(v, "items")) {
                if (n == 8192)
                    return true;
                stack[n++] = yyjson_mut_obj_get(v, "items");
            }
        }
    }
    return false;
}
