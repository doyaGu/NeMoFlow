/* The values of parameters: from what a declaration writes, or a catalog
 * gives as a default, to the bytes or the reference a host stores. */
#include "values.h"

#include "../model/original_values.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STORAGE_LIMIT = 1024 * 1024, PLAIN_LIMIT = 4096 };

static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

/* What went wrong with a plain value, and with one kept in a form of its own. */
static nmf_status_t fail(nmf_diagnostic_t *d, const char *code, const char *text)
{
    if (d) {
        d->status = NMF_INVALID_SOURCE;
        snprintf(d->detail, sizeof(d->detail), "%s: %s", code, text);
    }
    return NMF_INVALID_SOURCE;
}
#define NATIVE(text) fail(d, "E_FLOW_NATIVE", text)
#define STORAGE(text) fail(d, "E_FLOW_STORAGE", text)

static int digit(char c)
{
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}
/* Hexadecimal digits to bytes; false for anything that is not a digit. */
static bool decode(const char *hex, uint8_t *out, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        int high = digit(hex[2 * i]), low = high < 0 ? -1 : digit(hex[2 * i + 1]);
        if (low < 0)
            return false;
        out[i] = (uint8_t)(high << 4 | low);
    }
    return true;
}

/* A bytes literal of any length up to the limit. */
static nmf_status_t buffer(nmf_role_t *v, const nmf_ast_expr_t *value, nmf_diagnostic_t *d)
{
    const char *hex = nmf_literal_text(value, NMF_VALUE_BYTES);
    size_t digits = hex ? strlen(hex) : 0;
    if (!hex || digits % 2 || digits / 2 > STORAGE_LIMIT)
        return STORAGE("storage requires a bytes literal within the 1 MiB limit");
    v->byte_count = digits / 2;
    v->bytes = malloc(v->byte_count ? v->byte_count : 1);
    if (!v->bytes)
        return NMF_OUT_OF_MEMORY;
    return decode(hex, v->bytes, v->byte_count) ? NMF_OK : STORAGE("invalid storage bytes");
}

/* Values that are not plain bytes of their type: constructors, entries of a
 * manager's table and types whose values have a length of their own. */
static nmf_status_t stored(const nmf_type_info_t *t, nmf_role_t *v, const nmf_ast_expr_t *value,
                           const char *def, bool *handled, nmf_diagnostic_t *d)
{
    bool message = nmf_guid_equal(v->type, NMF_GUID_MESSAGE),
         attribute = nmf_guid_equal(v->type, NMF_GUID_ATTRIBUTE),
         manager = !nmf_guid_equal(t->saved_by, (nmf_guid_t){0}), object = t->object_class != 0;
    const nmf_ast_arguments_t *args;
    const char *call = nmf_literal_call(value, &args);
    uint64_t number = 0;
    *handled = true;
    /* A value of several numbers, or a structure's, is written with its
     * type's name. */
    if (call && (nmf_original_components(v->type) || (t->flags & NMF_TYPE_STRUCT)) &&
        !eq(call, "saved_value") &&
        !eq(call, "object") && !eq(call, "subchunk") && !eq(call, "message") &&
        !eq(call, "attribute"))
        call = NULL;
    if (call && args) {
        if (args->count != 1)
            return STORAGE("storage constructors require one argument");
        /* A named argument is not a value of any kind. */
        const nmf_ast_expr_t *arg = args->items[0].key ? NULL : args->items[0].value;
        if (eq(call, "saved_value") || eq(call, "object")) {
            if (!nmf_literal_unsigned(arg, &number) || !number || number >= UINT32_MAX)
                return STORAGE("storage reference requires a nonzero origin file ID");
            if (eq(call, "object") && !object)
                return STORAGE("object() requires an object reference type");
            v->extended = true;
            v->object_value = eq(call, "object");
            v->storage_mode = v->object_value ? NMF_STORAGE_OBJECT : NMF_STORAGE_NONE;
            if (v->object_value)
                v->reference_file_id = (uint32_t)number;
            else
                v->copy_file_id = (uint32_t)number;
            return NMF_OK;
        }
        if (eq(call, "subchunk")) {
            if (object || manager)
                return STORAGE("subchunk() requires a non-object, non-manager value type");
            v->extended = true;
            v->storage_mode = NMF_STORAGE_SUBCHUNK;
            return buffer(v, arg, d);
        }
        if (eq(call, "message") || eq(call, "attribute")) {
            if (!(eq(call, "message") ? message : attribute))
                return STORAGE("manager constructor does not match the parameter type");
            /* The constructor's argument stands for the value from here on. */
            value = arg;
            if (args->items[0].key)
                return STORAGE("manager value requires an exact name or an explicit "
                               "message(index)/attribute(index)");
        } else
            return STORAGE("unknown storage constructor");
    }
    if (manager) {
        v->extended = true;
        v->storage_mode = NMF_STORAGE_MANAGER;
        v->manager_guid = t->saved_by;
        if (nmf_literal_is(value, NMF_VALUE_STRING)) {
            v->symbol = strdup(nmf_literal_text(value, NMF_VALUE_STRING));
            if (!v->symbol)
                return NMF_OUT_OF_MEMORY;
            if (!v->symbol[0])
                return STORAGE("empty manager names are unused slots");
        } else if (call && nmf_literal_unsigned(value, &number) && number <= INT32_MAX)
            v->manager_index = (uint32_t)number;
        else if (!value) {
            if (def && def[0]) {
                v->symbol = strdup(def);
                if (!v->symbol)
                    return NMF_OUT_OF_MEMORY;
            } else
                v->manager_index = 0;
        } else
            return STORAGE("manager value requires an exact name or an explicit "
                           "message(index)/attribute(index)");
        return NMF_OK;
    }
    if (!object && !nmf_guid_equal(v->type, NMF_GUID_STRING) &&
        (!t->size || (t->flags & NMF_TYPE_VARIABLE_SIZE))) {
        v->extended = true;
        v->storage_mode = NMF_STORAGE_BUFFER;
        if (value)
            return buffer(v, value, d);
        if (def && def[0])
            return STORAGE("dynamic catalog default needs explicit bytes or saved_value()");
        return NMF_OK;
    }
    *handled = false;
    return NMF_OK;
}

/* A member of an enum or flags, named as a catalog writes a default. */
/* The value of a member of a type of the catalog, by its name. */
typedef struct catalog_type {
    const nmf_catalog_t *catalog;
    nmf_guid_t type;
} catalog_type_t;

static bool catalog_member(void *user, size_t index, const char **name, int32_t *value)
{
    const catalog_type_t *t = user;
    nmf_type_member_t m;
    if (!nmf_type_member(t->catalog, t->type, index, &m))
        return false;
    *name = m.name;
    *value = m.value;
    return true;
}

/* The numbers of a value written Type(...); NULL for any other value. */
static const nmf_ast_arguments_t *constructed(const nmf_ast_expr_t *value)
{
    if (!value || value->kind != NMF_EXPR_PATH || !value->as.path.count)
        return NULL;
    const nmf_ast_postfix_t *last = &value->as.path.postfix[value->as.path.count - 1];
    if (last->kind != NMF_POSTFIX_CALL)
        return NULL;
    double x;
    for (size_t i = 0; i < last->as.call.count; i++)
        if (last->as.call.items[i].key || !nmf_literal_number(last->as.call.items[i].value, &x))
            return NULL;
    return last->as.call.count ? &last->as.call : NULL;
}

nmf_status_t nmf_value_encode(const nmf_catalog_t *c, nmf_role_t *v, const nmf_ast_expr_t *value,
                              const char *def, nmf_diagnostic_t *d)
{
    nmf_type_info_t t = {0};
    if (!c->type_info(c->user, v->type, &t))
        return NATIVE("parameter type is absent from the frozen registry");
    free(v->bytes);
    v->bytes = NULL;
    v->byte_count = 0;
    v->object_value = false;
    bool handled = false;
    nmf_status_t status = stored(&t, v, value, def, &handled, d);
    if (status != NMF_OK || handled)
        return status;

    if (t.object_class) {
        if ((value && !nmf_literal_is(value, NMF_VALUE_NONE)) ||
            (def && def[0] && strcmp(def, "NULL") && strcmp(def, "0")))
            return NATIVE("object storage currently requires none; external references need an "
                          "ownership contract");
        v->object_value = true;
        return NMF_OK;
    }
    if (t.flags & NMF_TYPE_STRUCT)
        return NATIVE("a structure's value is its member parameters, outside the structural "
                      "value profile");
    if (t.size > PLAIN_LIMIT)
        return NATIVE("a value larger than 4 KiB is outside the structural value profile");
    const char *text = nmf_literal_text(value, NMF_VALUE_STRING);
    if (nmf_guid_equal(v->type, NMF_GUID_STRING)) {
        if (value && !text)
            return NATIVE("str storage requires a string literal");
        if (!text)
            text = def ? def : "";
        v->byte_count = strlen(text) + 1;
        if (v->byte_count > PLAIN_LIMIT)
            return NATIVE("string storage limit exceeded");
        v->bytes = malloc(v->byte_count);
        if (!v->bytes)
            return NMF_OUT_OF_MEMORY;
        memcpy(v->bytes, text, v->byte_count);
        return NMF_OK;
    }
    v->byte_count = t.size;
    if (!t.size)
        return NATIVE("custom/empty storage requires a future SaveLoad profile");
    v->bytes = calloc(1, t.size);
    if (!v->bytes)
        return NMF_OUT_OF_MEMORY;
    const char *hex = nmf_literal_text(value, NMF_VALUE_BYTES);
    if (hex) {
        if (strlen(hex) != t.size * 2)
            return NATIVE("buffer literal does not match the exact type width");
        return decode(hex, v->bytes, t.size) ? NMF_OK : NATIVE("invalid buffer literal");
    }
    if (nmf_guid_equal(v->type, NMF_GUID_BOOL)) {
        uint32_t x = 0;
        if (value) {
            if (!nmf_literal_is(value, NMF_VALUE_BOOL))
                return NATIVE("bool storage requires true/false");
            x = value->as.value->as.boolean;
        } else if (def && def[0]) {
            bool yes;
            if (!nmf_original_read_bool(def, &yes))
                return NATIVE("unrecognized catalog bool default");
            x = yes;
        }
        memcpy(v->bytes, &x, 4);
        return NMF_OK;
    }
    bool named = t.flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS);
    if (nmf_guid_equal(v->type, NMF_GUID_INT) || named) {
        int64_t x = 0;
        if (value) {
            uint64_t written;
            if (!nmf_literal_integer(value) ||
                (nmf_literal_unsigned(value, &written) && written > INT32_MAX))
                return NATIVE("integer storage requires an int32 value");
            x = nmf_literal_unsigned(value, &written) ? (int64_t)written
                                                      : value->as.value->as.signed_integer;
        } else if (def && def[0]) {
            /* As the original reads the text of an int, an enum or flags. */
            catalog_type_t named_type = {c, v->type};
            int32_t member = nmf_original_read_int(def);
            if (named && !nmf_original_read_members(def, v->type, t.flags & NMF_TYPE_FLAGS,
                                                    catalog_member, &named_type, &member))
                return NATIVE("a default that names no member of a type whose members the "
                              "original fills while it runs");
            x = member;
        }
        if (t.size != 4 || x < INT32_MIN || x > INT32_MAX)
            return NATIVE("integer width/range mismatch");
        int32_t n = (int32_t)x;
        memcpy(v->bytes, &n, 4);
        return NMF_OK;
    }
    if (nmf_guid_equal(v->type, NMF_GUID_FLOAT) || nmf_guid_equal(v->type, NMF_GUID_TIME) ||
        nmf_guid_equal(v->type, NMF_GUID_ANGLE) || nmf_guid_equal(v->type, NMF_GUID_PERCENTAGE)) {
        double x = 0;
        if (nmf_literal_number(value, &x))
            ;
        else if (nmf_literal_is(value, NMF_VALUE_TIME) && nmf_guid_equal(v->type, NMF_GUID_TIME))
            x = value->as.value->as.real; /* Milliseconds, as the type keeps them. */
        else if (text) {
            char *end;
            errno = 0;
            x = strtod(text, &end);
            if (errno || end == text || *end)
                return NATIVE("invalid finite float value");
        } else if (value)
            return NATIVE("float storage requires a number or numeric string");
        else if (def && def[0]) {
            /* A catalog writes these as the original does; a time or an angle
             * may also be a plain number. */
            bool read = nmf_guid_equal(v->type, NMF_GUID_PERCENTAGE)
                            ? nmf_original_read_percentage(def, &x)
                        : nmf_guid_equal(v->type, NMF_GUID_TIME)
                            ? nmf_original_read_time(def, &x) || nmf_original_read_float(def, &x)
                        : nmf_guid_equal(v->type, NMF_GUID_ANGLE)
                            ? nmf_original_read_angle(def, &x)
                            : nmf_original_read_float(def, &x);
            if (!read)
                return NATIVE("invalid finite float value");
        }
        float f = (float)x;
        if (!isfinite(f))
            return NATIVE("float storage must be finite binary32");
        memcpy(v->bytes, &f, 4);
        return NMF_OK;
    }
    /* A value of several numbers: written Type(...), whose type the
     * language has checked, or the original's text of one. */
    size_t count = nmf_original_components(v->type);
    const nmf_ast_arguments_t *numbers = count ? constructed(value) : NULL;
    if (numbers || (count && !value && def && def[0])) {
        float parts[16];
        if (count * 4 != t.size || (numbers && numbers->count != count))
            return NATIVE("a value of several numbers has four bytes for each of them");
        if (!numbers && !nmf_original_read_components(v->type, def, parts))
            return NATIVE("unrecognized catalog default of several numbers");
        for (size_t i = 0; numbers && i < count; i++) {
            double x;
            if (!nmf_literal_number(numbers->items[i].value, &x) || !isfinite((float)x))
                return NATIVE("a value of several numbers is made of finite binary32 numbers");
            parts[i] = (float)x;
        }
        memcpy(v->bytes, parts, t.size);
        return NMF_OK;
    }
    if (!value && def && def[0] && nmf_original_system_names(v->type))
        return NATIVE("what this default names depends on the system the original runs on");
    /* A text the original does not read leaves the value as it starts. */
    if (!value && nmf_original_reads_no_text(v->type))
        return NMF_OK;
    if (value || (def && def[0]))
        return NATIVE("this buffer type requires an exact bytes literal");
    return NMF_OK;
}

/* The member at `index` of a structure's value: an argument of the value
 * written Type(...), or a part of the original's text. */
static void member_of(const nmf_ast_expr_t *literal, const char *text, size_t index,
                      const nmf_ast_expr_t **member, char **part)
{
    *member = NULL;
    *part = NULL;
    if (literal) {
        const nmf_ast_postfix_t *last =
            literal->kind == NMF_EXPR_PATH && literal->as.path.count
                ? &literal->as.path.postfix[literal->as.path.count - 1]
                : NULL;
        if (last && last->kind == NMF_POSTFIX_CALL && index < last->as.call.count)
            *member = last->as.call.items[index].value;
        return;
    }
    for (size_t i = 0; text && *text; i++) {
        size_t length = strcspn(text, ";");
        if (i == index) {
            if (length && (*part = malloc(length + 1))) {
                memcpy(*part, text, length);
                (*part)[length] = '\0';
            }
            return;
        }
        text += length + (text[length] != '\0');
    }
}

nmf_status_t nmf_value_check(const nmf_catalog_t *c, nmf_guid_t type, const nmf_ast_expr_t *literal,
                             const char *text, nmf_diagnostic_t *d)
{
    nmf_type_info_t t = {0};
    if (c->type_info(c->user, type, &t) && (t.flags & NMF_TYPE_STRUCT)) {
        nmf_status_t status = NMF_OK;
        nmf_type_member_t m;
        for (size_t i = 0; status == NMF_OK && nmf_type_member(c, type, i, &m); i++) {
            const nmf_ast_expr_t *x;
            char *p;
            member_of(literal, literal ? NULL : text, i, &x, &p);
            status = nmf_value_check(c, m.type, x, p, d);
            free(p);
        }
        return status;
    }
    nmf_role_t role = {.type = type};
    nmf_status_t status = nmf_value_encode(c, &role, literal, text, d);
    free(role.bytes);
    free(role.symbol);
    return status;
}

bool nmf_value_same(const nmf_catalog_t *c, nmf_guid_t type, const nmf_ast_expr_t *a_literal,
                    const char *a_text, const nmf_ast_expr_t *b_literal, const char *b_text)
{
    nmf_type_info_t t = {0};
    if (c->type_info(c->user, type, &t) && (t.flags & NMF_TYPE_STRUCT)) {
        bool same = true;
        nmf_type_member_t m;
        for (size_t i = 0; same && nmf_type_member(c, type, i, &m); i++) {
            const nmf_ast_expr_t *x, *y;
            char *p, *q;
            member_of(a_literal, a_literal ? NULL : a_text, i, &x, &p);
            member_of(b_literal, b_literal ? NULL : b_text, i, &y, &q);
            same = nmf_value_same(c, m.type, x, p, y, q);
            free(p);
            free(q);
        }
        return same;
    }
    nmf_role_t x = {.type = type}, y = {.type = type};
    nmf_diagnostic_t d;
    bool same = nmf_value_encode(c, &x, a_literal, a_text, &d) == NMF_OK &&
                nmf_value_encode(c, &y, b_literal, b_text, &d) == NMF_OK &&
                x.byte_count == y.byte_count &&
                (!x.byte_count || !memcmp(x.bytes, y.bytes, x.byte_count)) &&
                x.object_value == y.object_value && x.extended == y.extended &&
                x.storage_mode == y.storage_mode &&
                x.reference_file_id == y.reference_file_id && x.copy_file_id == y.copy_file_id &&
                x.manager_index == y.manager_index &&
                nmf_guid_equal(x.manager_guid, y.manager_guid) &&
                (x.symbol == y.symbol || (x.symbol && y.symbol && !strcmp(x.symbol, y.symbol)));
    free(x.bytes);
    free(x.symbol);
    free(y.bytes);
    free(y.symbol);
    return same;
}

