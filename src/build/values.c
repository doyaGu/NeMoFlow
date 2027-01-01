/* The values of parameters: from what a declaration writes, or a catalog
 * gives as a default, to the bytes or the reference a host stores. */
#include "values.h"

#include "nmf/block.h"

#include "../language/selector.h"
#include "../model/number.h"
#include "../model/member_text.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STORAGE_LIMIT = 1024 * 1024, PLAIN_LIMIT = NMF_PLAIN_VALUE_LIMIT };

static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

/* What went wrong with a plain value, and with one kept in a form of its own. */
static nmf_status_t fail(nmf_diagnostic_t *d, const char *code, const char *text)
{
    return nmf_core_error(d, NMF_INVALID_SOURCE, "%s: %s", code, text);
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

/* A guid as eight bytes: its two words, low byte first. */
static void guid_bytes(nmf_guid_t g, uint8_t *out)
{
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(g.d1 >> (8 * i));
        out[4 + i] = (uint8_t)(g.d2 >> (8 * i));
    }
}
nmf_guid_t nmf_value_guid(const uint8_t *bytes)
{
    nmf_guid_t g = {0, 0};
    for (int i = 0; i < 4; i++) {
        g.d1 |= (uint32_t)bytes[i] << (8 * i);
        g.d2 |= (uint32_t)bytes[4 + i] << (8 * i);
    }
    return g;
}
/* How many bytes a role keeps for a plain value of a type: a parameter
 * type's guid, or the type's own size. */
static size_t kept_size(nmf_guid_t type, const nmf_type_info_t *t)
{
    return nmf_original_names_types(type) ? 8 : t->size;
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

/* A Dependency Options value, none or full: the state chunk CK2's
 * CKDependenciesSaver saves for it, an identifier of the choice and no
 * data. A parameter of one of the four Dependencies types takes it. */
static nmf_status_t dependencies(nmf_role_t *v, const nmf_ast_expr_t *value, nmf_diagnostic_t *d)
{
    /* Plain braces: MSVC takes no compound literal in a static table. */
    static const nmf_guid_t types[] = {{0x748d4e0du, 0x3bf7195bu}, {0x69590c80u, 0x30b61630u},
                                       {0x7f2e61bdu, 0x007d6890u}, {0x0c187c6fu, 0x54f87691u}};
    bool dependency = false;
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
        dependency = dependency || nmf_guid_equal(v->type, types[i]);
    if (!dependency)
        return STORAGE("dependencies() requires a Dependencies parameter type");
    const char *choice = nmf_literal_text(value, NMF_VALUE_STRING);
    uint32_t tag = choice && !strcmp(choice, "none")   ? 0x12248766u
                   : choice && !strcmp(choice, "full") ? 0x12248767u
                                                       : 0;
    if (!tag)
        return STORAGE("dependencies() takes \"none\" or \"full\"");
    /* The chunk as a parameter keeps it: its version (7) and options (none)
     * packed, its size in words, then the identifier and the position of
     * the next one. */
    const uint32_t chunk[] = {0x70000u, 2, tag, 0};
    v->extended = true;
    v->storage_mode = NMF_STORAGE_SUBCHUNK;
    v->byte_count = sizeof(chunk);
    v->bytes = malloc(sizeof(chunk));
    if (!v->bytes)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < sizeof(chunk); i++)
        v->bytes[i] = (uint8_t)(chunk[i / 4] >> (8 * (i % 4)));
    return NMF_OK;
}

/* A value inside a record may stand as an expression the parser left
 * unfolded: a literal, or a list of them. */
static const nmf_ast_value_t *folded(const nmf_ast_value_t *x)
{
    while (x && x->kind == NMF_VALUE_EXPRESSION && x->as.expression && x->as.expression->kind == NMF_EXPR_VALUE)
        x = x->as.expression->as.value;
    return x;
}

static bool listed(const nmf_ast_value_t *x, size_t *count)
{
    x = folded(x);
    if (x && x->kind == NMF_VALUE_ARRAY)
        *count = x->as.array.count;
    else if (x && x->kind == NMF_VALUE_EXPRESSION && x->as.expression && x->as.expression->kind == NMF_EXPR_LIST)
        *count = x->as.expression->as.list.count;
    else
        return false;
    return true;
}

static const nmf_ast_value_t *item_at(const nmf_ast_value_t *x, size_t index)
{
    x = folded(x);
    if (x->kind == NMF_VALUE_ARRAY)
        return folded(x->as.array.items[index]);
    const nmf_ast_expr_t *e = x->as.expression->as.list.items[index];
    return e && e->kind == NMF_EXPR_VALUE ? folded(e->as.value) : NULL;
}

/* A number of a record, as the float the curve keeps. */
static bool real_at(const nmf_ast_value_t *x, float *out)
{
    double n;
    if (x && x->kind == NMF_VALUE_REAL)
        n = x->as.real;
    else if (x && x->kind == NMF_VALUE_UNSIGNED)
        n = (double)x->as.unsigned_integer;
    else if (x && x->kind == NMF_VALUE_SIGNED)
        n = (double)x->as.signed_integer;
    else
        return false;
    *out = (float)n;
    return isfinite(*out);
}

static const nmf_ast_value_t *field_at(const nmf_ast_value_t *record, size_t index, const char *name)
{
    return index < record->as.record.count && nmf_text_is(record->as.record.fields[index].key, name)
               ? folded(record->as.record.fields[index].value) : NULL;
}

/* A 2D Curve, {keys: [{flags, point, tcb, ease, tangents}, ...],
 * interpolation}: the state chunk CK2 saves for the curve. Its one
 * identifier holds the chunk of the curve itself, whose identifier 256
 * counts the keys, leaves a word for the object each key once was, then
 * gives the interpolation and twelve words a key. */
static nmf_status_t curve(nmf_role_t *v, const nmf_ast_value_t *record, nmf_diagnostic_t *d)
{
    static const struct { const char *name; size_t count; } parts[] = {
        {"point", 2}, {"tcb", 3}, {"ease", 2}, {"tangents", 4}};
    const nmf_ast_value_t *keys = field_at(record, 0, "keys"), *mode = field_at(record, 1, "interpolation");
    size_t n = 0;
    if (record->as.record.count != 2 || !keys || !listed(keys, &n) || !mode ||
        mode->kind != NMF_VALUE_UNSIGNED || mode->as.unsigned_integer > UINT32_MAX)
        return NATIVE("a 2D Curve is {keys: [...], interpolation: N}");
    if (n > (STORAGE_LIMIT / 4 - 18) / 13)
        return NATIVE("a 2D Curve exceeds the storage limit");
    const size_t inner = 4 + 13 * n, words = 2 + 3 + 7 + inner + 2 + 2;
    uint32_t *w = calloc(words, sizeof(*w));
    if (!w)
        return NMF_OUT_OF_MEMORY;
    size_t at = 0;
    w[at++] = 0x04070e00u;           /* Version 7 of class 14, with a list of chunks. */
    w[at++] = (uint32_t)(words - 4); /* Its data, up to that list. */
    w[at++] = 14;                    /* The identifier, and no other after it. */
    at++;
    w[at++] = (uint32_t)(7 + inner + 2);
    w[at++] = 14;
    w[at++] = 0x0007000au;
    w[at++] = (uint32_t)inner;
    at++;                            /* No file. */
    w[at++] = 2;                     /* A list of identifiers of two words; no chunks, no managers. */
    at += 2;
    w[at++] = 256;
    at++;
    w[at++] = (uint32_t)n;
    at += n;
    w[at++] = (uint32_t)mode->as.unsigned_integer;
    for (size_t i = 0; i < n; i++) {
        const nmf_ast_value_t *key = item_at(keys, i),
                              *flags = key && key->kind == NMF_VALUE_RECORD ? field_at(key, 0, "flags") : NULL;
        bool ok = flags && key->as.record.count == 5 && flags->kind == NMF_VALUE_UNSIGNED &&
                  flags->as.unsigned_integer <= UINT32_MAX;
        if (ok)
            w[at++] = (uint32_t)flags->as.unsigned_integer;
        for (size_t j = 0; ok && j < sizeof(parts) / sizeof(*parts); j++) {
            const nmf_ast_value_t *part = field_at(key, 1 + j, parts[j].name);
            size_t count = 0;
            ok = part && listed(part, &count) && count == parts[j].count;
            for (size_t k = 0; ok && k < parts[j].count; k++) {
                float x;
                ok = real_at(item_at(part, k), &x);
                if (ok)
                    memcpy(&w[at++], &x, sizeof(x));
            }
        }
        if (!ok) {
            free(w);
            return NATIVE("a key of a 2D Curve is {flags: N, point: [x, y], tcb: [t, c, b], ease: [in, out], "
                          "tangents: [a, b, c, d]}, its numbers finite binary32");
        }
    }
    w[at++] = UINT32_MAX;            /* The key objects, a sequence at the second word. */
    w[at++] = 2;
    w[at++] = 1;                     /* One chunk, at the third word of the data. */
    w[at++] = 2;
    v->bytes = malloc(words * 4);
    if (!v->bytes) {
        free(w);
        return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < words * 4; i++)
        v->bytes[i] = (uint8_t)(w[i / 4] >> (8 * (i % 4)));
    free(w);
    v->byte_count = words * 4;
    v->extended = true;
    v->storage_mode = NMF_STORAGE_SUBCHUNK;
    return NMF_OK;
}

/* The objects a Collection holds, by the numbers the document saves them
 * under: objects([N, ...]). The host keeps them as the list CK2 saves. */
static nmf_status_t object_list(nmf_role_t *v, const nmf_ast_expr_t *value, nmf_diagnostic_t *d)
{
    const nmf_ast_value_t *array =
        value && value->kind == NMF_EXPR_VALUE && value->as.value->kind == NMF_VALUE_ARRAY
            ? value->as.value : NULL;
    bool expr_list = value && value->kind == NMF_EXPR_LIST;
    if (!nmf_guid_equal(v->type, NMF_GUID_COLLECTION))
        return STORAGE("objects() requires a Collection parameter type");
    size_t n = array ? array->as.array.count : expr_list ? value->as.list.count : 0;
    if (!n)
        return STORAGE("objects() takes a list of one or more saved object numbers");
    if (n > STORAGE_LIMIT / 4)
        return STORAGE("objects() exceeds the storage limit");
    uint8_t *bytes = malloc(n * 4);
    if (!bytes)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < n; i++) {
        const nmf_ast_value_t *x = array ? array->as.array.items[i]
            : value->as.list.items[i] && value->as.list.items[i]->kind == NMF_EXPR_VALUE
                ? value->as.list.items[i]->as.value : NULL;
        if (!x || x->kind != NMF_VALUE_UNSIGNED || !x->as.unsigned_integer ||
            x->as.unsigned_integer >= UINT32_MAX) {
            free(bytes);
            return STORAGE("objects() takes saved object numbers between 1 and 4294967294");
        }
        uint32_t id = (uint32_t)x->as.unsigned_integer;
        memcpy(bytes + i * 4, &id, 4);
    }
    v->bytes = bytes;
    v->byte_count = n * 4;
    v->extended = v->object_list = true;
    v->storage_mode = NMF_STORAGE_SUBCHUNK;
    return NMF_OK;
}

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

/* Values that are not plain bytes of their type: constructors, entries of a
 * manager's table and types whose values have a length of their own. */
static nmf_status_t stored(const nmf_catalog_t *c, const nmf_type_info_t *t, nmf_role_t *v,
                           const nmf_ast_expr_t *value, const char *def, bool *handled,
                           nmf_diagnostic_t *d)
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
        !eq(call, "attribute") && !eq(call, "key") && !eq(call, "dependencies") &&
        !eq(call, "objects"))
        call = NULL;
    if (call && args) {
        if (args->count != 1)
            return STORAGE("storage constructors require one argument");
        if (eq(call, "saved_value") || eq(call, "object")) {
            uint32_t id = nmf_selector_stored_id(nmf_selector_argument(value, call));
            if (!id)
                return STORAGE("use object(file_id: N) or saved_value(file_id: N) with an origin "
                               "file ID between 1 and 4294967294");
            if (eq(call, "object") && !object)
                return STORAGE("object() requires an object reference type");
            v->extended = true;
            v->object_value = eq(call, "object");
            v->storage_mode = v->object_value ? NMF_STORAGE_OBJECT : NMF_STORAGE_NONE;
            if (v->object_value)
                v->reference_file_id = id;
            else
                v->copy_file_id = id;
            return NMF_OK;
        }
        const nmf_ast_expr_t *arg = args->items[0].key ? NULL : args->items[0].value;
        if (eq(call, "subchunk")) {
            if (object || manager)
                return STORAGE("subchunk() requires a non-object, non-manager value type");
            v->extended = true;
            v->storage_mode = NMF_STORAGE_SUBCHUNK;
            return buffer(v, arg, d);
        }
        if (eq(call, "key")) {
            *handled = false; /* Encoded with the type's other values. */
            return NMF_OK;
        }
        if (eq(call, "dependencies"))
            return dependencies(v, arg, d);
        if (eq(call, "objects"))
            return object_list(v, arg, d);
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
        bool named = (t->flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS)) != 0;
        if (nmf_literal_is(value, NMF_VALUE_STRING)) {
            const char *s = nmf_literal_text(value, NMF_VALUE_STRING);
            if (!message && !attribute && named) {
                catalog_type_t named_type = {c, v->type};
                int32_t member = 0;
                if (!nmf_member_text_read(s, strlen(s), t->flags & NMF_TYPE_FLAGS,
                                          catalog_member, &named_type, &member) ||
                    member < 0)
                    return NATIVE("the name is no member of the value's type");
                v->manager_index = (uint32_t)member;
                return NMF_OK;
            }
            v->symbol = strdup(s);
            if (!v->symbol)
                return NMF_OUT_OF_MEMORY;
            if (!v->symbol[0])
                return STORAGE("empty manager names are unused slots");
        } else if ((call || (!message && !attribute)) && nmf_literal_unsigned(value, &number) &&
                   number <= INT32_MAX)
            /* Message and attribute indexes are written message(N) and
             * attribute(N); another manager's entries by their index. */
            v->manager_index = (uint32_t)number;
        else if (!value) {
            if (def && def[0]) {
                if (!message && !attribute) {
                    if (named) {
                        catalog_type_t named_type = {c, v->type};
                        int32_t member = 0;
                        if (nmf_member_text_read(def, strlen(def), t->flags & NMF_TYPE_FLAGS,
                                                 catalog_member, &named_type, &member) &&
                            member >= 0) {
                            v->manager_index = (uint32_t)member;
                            return NMF_OK;
                        }
                    }
                    char *end = NULL;
                    unsigned long parsed = strtoul(def, &end, 10);
                    if (end != def && !*end && parsed <= INT32_MAX) {
                        v->manager_index = (uint32_t)parsed;
                        return NMF_OK;
                    }
                }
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

/* The arguments of a value written Type(...); NULL for any other value. */
static const nmf_ast_arguments_t *called(const nmf_ast_expr_t *value)
{
    if (!value || value->kind != NMF_EXPR_PATH || !value->as.path.count)
        return NULL;
    const nmf_ast_postfix_t *last = &value->as.path.postfix[value->as.path.count - 1];
    return last->kind == NMF_POSTFIX_CALL ? &last->as.call : NULL;
}
/* The numbers of a value written Type(...); NULL for any other value. */
static const nmf_ast_arguments_t *constructed(nmf_guid_t type, const nmf_ast_expr_t *value)
{
    const nmf_ast_arguments_t *written = called(value);
    double x;
    for (size_t i = 0; written && i < written->count; i++)
        if (written->items[i].key || !nmf_literal_component(type, written->items[i].value, &x))
            return NULL;
    return written && written->count ? written : NULL;
}

/* The member at `index` of a structure's value: an argument of the value
 * written Type(...), or a part of the original's text. */
static void member_of(const nmf_ast_arguments_t *written, const char *text, size_t index,
                      const nmf_ast_expr_t **member, char **part)
{
    *member = NULL;
    *part = NULL;
    if (written) {
        if (index < written->count)
            *member = written->items[index].value;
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

/* A parameter type, kept as its guid, which the original saves: written by
 * the type's name, or the exact bytes of a guid; a catalog's text names the
 * type as the host names it (an index is what the running original gives a
 * type, not known here); a new value is index 0, None. */
static nmf_status_t parameter_type(const nmf_catalog_t *c, nmf_role_t *v,
                                   const nmf_ast_expr_t *value, const char *def,
                                   nmf_diagnostic_t *d)
{
    nmf_guid_t type = NMF_GUID_NONE;
    const char *hex = nmf_literal_text(value, NMF_VALUE_BYTES);
    uint8_t written[8];
    if (value && value->kind == NMF_EXPR_PATH && value->as.path.names) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(value->as.path.names, &info);
        type = info.guid;
    } else if (hex) {
        if (strlen(hex) != 16 || !decode(hex, written, 8))
            return NATIVE("a parameter type's exact bytes are the eight of its guid");
        type = nmf_value_guid(written);
    } else if (value)
        return NATIVE("a value of a parameter type is the type it names, written by its name");
    else if (def && def[0] && !c->type(c->user, def, &type))
        return NATIVE("a default that names no parameter type of the host (an index is what "
                      "the running original gives a type)");
    v->bytes = malloc(8);
    if (!v->bytes)
        return NMF_OUT_OF_MEMORY;
    guid_bytes(type, v->bytes);
    v->byte_count = 8;
    return NMF_OK;
}

/* A structure's value, of which the host makes a parameter for each member
 * (CK2.dll's CKStructCreator): written with its type's name and a value for
 * each member, or the original's text of one, read as CKStructStringFunc
 * reads it, parts between semicolons, an empty part leaving a member as it
 * starts. A member is a plain value of its type, or an object, which is
 * none. */
static nmf_status_t structure(const nmf_catalog_t *c, const nmf_type_info_t *t, nmf_role_t *v,
                              const nmf_ast_expr_t *value, const char *def, nmf_diagnostic_t *d)
{
    const nmf_ast_arguments_t *written = called(value);
    if (value && (!written || written->count != t->members))
        return NATIVE("a structure's value is its type's name and a value for each member");
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; status == NMF_OK && i < t->members; i++) {
        nmf_type_member_t m;
        nmf_type_info_t member_type = {0};
        if (!nmf_type_member(c, v->type, i, &m) ||
            !c->type_info(c->user, m.type, &member_type))
            return NATIVE("a structure's member type is absent from the frozen registry");
        if (member_type.flags & NMF_TYPE_STRUCT)
            return NATIVE("a structure's member is not itself a structure");
        const nmf_ast_expr_t *x;
        char *part;
        member_of(written, value ? NULL : def, i, &x, &part);
        nmf_role_t member = {.type = m.type};
        status = nmf_value_encode(c, &member, x, part, d);
        free(part);
        if (status == NMF_OK &&
            (member.extended || member.script ||
             (!member.object_value && member.byte_count != kept_size(m.type, &member_type))))
            status = NATIVE("a structure's member is a plain value of its type or an object, "
                            "which is none");
        if (status == NMF_OK && member.byte_count) {
            uint8_t *grown = realloc(v->bytes, v->byte_count + member.byte_count);
            if (grown) {
                memcpy(grown + v->byte_count, member.bytes, member.byte_count);
                v->bytes = grown;
                v->byte_count += member.byte_count;
            } else
                status = NMF_OUT_OF_MEMORY;
        }
        free(member.bytes);
        free(member.symbol);
        free(member.script);
    }
    v->members = status == NMF_OK;
    return status;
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
    free(v->symbol);
    v->symbol = NULL;
    free(v->script);
    v->script = NULL;
    v->object_value = false;
    v->extended = false;
    v->members = false;
    v->object_list = false;
    v->storage_mode = 0;
    v->reference_file_id = v->copy_file_id = v->manager_index = 0;
    v->manager_guid = (nmf_guid_t){0, 0};
    if (nmf_guid_equal(v->type, NMF_GUID_2D_CURVE) && nmf_literal_is(value, NMF_VALUE_RECORD))
        return curve(v, value->as.value, d);
    bool handled = false;
    nmf_status_t status = stored(c, &t, v, value, def, &handled, d);
    if (status != NMF_OK || handled)
        return status;

    if (t.object_class && nmf_literal_is(value, NMF_VALUE_REF)) {
        /* Indexed objects are already present in the document. Ordinary
         * instances are resolved after all scripts have been allocated. */
        if (value->as.value->linked_file_id) {
            v->extended = v->object_value = true;
            v->storage_mode = NMF_STORAGE_OBJECT;
            v->reference_file_id = value->as.value->linked_file_id;
            return NMF_OK;
        }
        const nmf_text_t name = value->as.value->as.text;
        free(v->script);
        if (!(v->script = malloc(name.size + 1)))
            return NMF_OUT_OF_MEMORY;
        memcpy(v->script, name.data, name.size);
        v->script[name.size] = 0;
        v->object_value = true;
        return NMF_OK;
    }
    if (t.object_class) {
        if ((value && !nmf_literal_is(value, NMF_VALUE_NONE)) ||
            (def && def[0] && strcmp(def, "NULL") && strcmp(def, "0")))
            return NATIVE("object storage currently requires none; external references need an "
                          "ownership contract");
        v->object_value = true;
        return NMF_OK;
    }
    if (t.flags & NMF_TYPE_STRUCT)
        return structure(c, &t, v, value, def, d);
    if (nmf_original_names_types(v->type))
        return parameter_type(c, v, value, def, d);
    if (t.size > PLAIN_LIMIT)
        return NATIVE("a value larger than 4 KiB is outside the structural value profile");
    const char *text = nmf_literal_text(value, NMF_VALUE_STRING);
    if (nmf_guid_equal(v->type, NMF_GUID_STRING)) {
        /* A string saved in another encoding, or in a longer buffer, or a
         * buffer a block keeps other bytes in: its bytes as saved. */
        const char *saved = nmf_literal_text(value, NMF_VALUE_BYTES);
        if (saved) {
            const size_t digits = strlen(saved);
            if (!digits || digits % 2 || digits / 2 > PLAIN_LIMIT)
                return NATIVE("string bytes must be whole bytes within the storage limit");
            v->byte_count = digits / 2;
            v->bytes = malloc(v->byte_count);
            if (!v->bytes)
                return NMF_OUT_OF_MEMORY;
            if (!decode(saved, v->bytes, v->byte_count))
                return NATIVE("string bytes must be hexadecimal digits");
            return NMF_OK;
        }
        if (value && !text)
            return NATIVE("str storage requires a string literal or its bytes");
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
    /* A plain scalar declared with derives: float has the same numeric
     * encoding. Retain its nominal GUID for links and operation lookup. */
    bool derived_float = t.size == sizeof(float) && !t.flags && !t.members &&
                         nmf_guid_equal(t.saved_by, (nmf_guid_t){0}) &&
                         nmf_guid_equal(t.derived_from, NMF_GUID_FLOAT);
    bool original = nmf_original_numbers(v->type, t.flags);
    if (!value && (original || derived_float)) {
        const char *why;
        nmf_guid_t codec = original ? v->type : NMF_GUID_FLOAT;
        return nmf_original_default_numbers(c, codec, &t, def ? def : "", v->bytes, &why) ? NMF_OK : NATIVE(why);
    }
    if (nmf_guid_equal(v->type, NMF_GUID_BOOL)) {
        uint32_t x = 0;
        if (value) {
            if (!nmf_literal_is(value, NMF_VALUE_BOOL))
                return NATIVE("bool storage requires true/false");
            x = value->as.value->as.boolean;
        }
        memcpy(v->bytes, &x, 4);
        return NMF_OK;
    }
    bool named = t.flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS);
    bool key = nmf_guid_equal(v->type, NMF_GUID_KEYBOARD_KEY);
    const nmf_ast_arguments_t *key_args;
    const char *keyed = nmf_literal_call(value, &key_args);
    if (keyed && eq(keyed, "key")) {
        const char *name = key && key_args && key_args->count == 1 && !key_args->items[0].key
                               ? nmf_literal_text(key_args->items[0].value, NMF_VALUE_STRING)
                               : NULL;
        if (!name)
            return NATIVE(key ? "key() takes the name of a key" : "key() requires a Keyboard Key value");
        uint32_t code = nmf_catalog_key(c, name);
        if (!code || code > INT32_MAX || t.size != 4)
            return NATIVE("key() names no key the host knows");
        memcpy(v->bytes, &code, 4);
        return NMF_OK;
    }
    const char *member_name = named ? nmf_literal_text(value, NMF_VALUE_STRING) : NULL;
    if (nmf_guid_equal(v->type, NMF_GUID_INT) || named || (key && value && !member_name)) {
        int64_t x = 0;
        if (member_name) {
            catalog_type_t named_type = {c, v->type};
            int32_t member;
            if (!nmf_member_text_read(member_name, strlen(member_name), t.flags & NMF_TYPE_FLAGS,
                                      catalog_member, &named_type, &member))
                return NATIVE("the name is no member of the value's type");
            x = member;
        } else if (value) {
            uint64_t written;
            if (!nmf_literal_integer(value) ||
                (nmf_literal_unsigned(value, &written) && written > INT32_MAX))
                return NATIVE("integer storage requires an int32 value");
            x = nmf_literal_unsigned(value, &written) ? (int64_t)written
                                                      : value->as.value->as.signed_integer;
        }
        if (t.size != 4 || x < INT32_MIN || x > INT32_MAX)
            return NATIVE("integer width/range mismatch");
        int32_t n = (int32_t)x;
        memcpy(v->bytes, &n, 4);
        return NMF_OK;
    }
    if (derived_float || nmf_guid_equal(v->type, NMF_GUID_FLOAT) || nmf_guid_equal(v->type, NMF_GUID_TIME) ||
        nmf_guid_equal(v->type, NMF_GUID_ANGLE) || nmf_guid_equal(v->type, NMF_GUID_PERCENTAGE)) {
        if (t.size != sizeof(float))
            return NATIVE("a float has four bytes");
        double x = 0;
        if (nmf_literal_number(value, &x))
            ;
        else if (nmf_literal_is(value, NMF_VALUE_TIME) && nmf_guid_equal(v->type, NMF_GUID_TIME))
            x = value->as.value->as.real; /* Milliseconds, as the type keeps them. */
        else if (nmf_literal_is(value, NMF_VALUE_ANGLE) && nmf_guid_equal(v->type, NMF_GUID_ANGLE))
            x = nmf_angle_radians(value->as.value->as.real);
        else if (text) {
            char *end;
            errno = 0;
            x = nmf_strtod_c(text, &end);
            if (errno || end == text || *end)
                return NATIVE("invalid finite float value");
        } else if (value)
            return NATIVE("float storage requires a number or numeric string");
        float f = (float)x;
        if (!isfinite(f))
            return NATIVE("float storage must be finite binary32");
        memcpy(v->bytes, &f, 4);
        return NMF_OK;
    }
    /* A value of several numbers: written Type(...), whose type the
     * language has checked, or the original's text of one. */
    size_t count = nmf_original_components(v->type);
    const nmf_ast_arguments_t *numbers = count ? constructed(v->type, value) : NULL;
    if (numbers) {
        float parts[16];
        if (count * 4 != t.size || (numbers && numbers->count != count))
            return NATIVE("a value of several numbers has four bytes for each of them");
        for (size_t i = 0; i < count; i++) {
            double x;
            if (!nmf_literal_component(v->type, numbers->items[i].value, &x) || !isfinite((float)x))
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

nmf_status_t nmf_value_members(const nmf_catalog_t *c, const nmf_role_t *v,
                               nmf_store_member_t **out, size_t *count)
{
    *out = NULL;
    *count = 0;
    nmf_type_info_t t = {0};
    if (!v->members || !c->type_info(c->user, v->type, &t))
        return NMF_INVALID_ARGUMENT;
    nmf_store_member_t *members = calloc(t.members ? t.members : 1, sizeof(*members));
    if (!members)
        return NMF_OUT_OF_MEMORY;
    size_t at = 0;
    for (size_t i = 0; i < t.members; i++) {
        nmf_type_member_t m;
        nmf_type_info_t member_type = {0};
        size_t size = 0;
        if (!nmf_type_member(c, v->type, i, &m) ||
            !c->type_info(c->user, m.type, &member_type) ||
            (!member_type.object_class &&
             (size = kept_size(m.type, &member_type)) > v->byte_count - at)) {
            free(members);
            return NMF_INVALID_ARGUMENT;
        }
        members[i].type = m.type;
        if (member_type.object_class)
            members[i].value = (nmf_store_t){.form = NMF_STORE_OBJECT};
        else if (nmf_original_names_types(m.type))
            members[i].value =
                (nmf_store_t){.form = NMF_STORE_TYPE, .type = nmf_value_guid(v->bytes + at)};
        else
            members[i].value =
                (nmf_store_t){.form = NMF_STORE_BYTES, .bytes = v->bytes + at, .size = size};
        at += size;
    }
    *out = members;
    *count = t.members;
    return NMF_OK;
}

nmf_status_t nmf_value_check(const nmf_catalog_t *c, nmf_guid_t type, const nmf_ast_expr_t *literal,
                             const char *text, nmf_diagnostic_t *d)
{
    nmf_role_t role = {.type = type};
    nmf_status_t status = nmf_value_encode(c, &role, literal, text, d);
    free(role.bytes);
    free(role.symbol);
    free(role.script);
    return status;
}

bool nmf_value_same(const nmf_catalog_t *c, nmf_guid_t type, const nmf_ast_expr_t *a_literal,
                    const char *a_text, const nmf_ast_expr_t *b_literal, const char *b_text)
{
    nmf_role_t x = {.type = type}, y = {.type = type};
    bool same = nmf_value_encode(c, &x, a_literal, a_text, NULL) == NMF_OK &&
                nmf_value_encode(c, &y, b_literal, b_text, NULL) == NMF_OK &&
                x.byte_count == y.byte_count &&
                (!x.byte_count || !memcmp(x.bytes, y.bytes, x.byte_count)) &&
                x.object_value == y.object_value && x.extended == y.extended &&
                x.members == y.members && x.object_list == y.object_list &&
                x.storage_mode == y.storage_mode &&
                x.reference_file_id == y.reference_file_id && x.copy_file_id == y.copy_file_id &&
                x.manager_index == y.manager_index &&
                nmf_guid_equal(x.manager_guid, y.manager_guid) &&
                (x.symbol == y.symbol || (x.symbol && y.symbol && !strcmp(x.symbol, y.symbol))) &&
                (x.script == y.script || (x.script && y.script && !strcmp(x.script, y.script)));
    free(x.bytes);
    free(x.symbol);
    free(x.script);
    free(y.bytes);
    free(y.symbol);
    free(y.script);
    return same;
}

