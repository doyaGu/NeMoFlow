/* A document's behavior graphs as a reader follows them (view.h): the
 * script model, with names a reader can tell apart and the values the
 * parameters read written out. */
#include "view.h"
#include "text_encoding.h"
#include "type_names.h"
#include "src/language/literal.h"
#include "src/decompile/view.h"
#include "src/language/ast.h"
#include "src/model/angle.h"
#include "src/model/arena.h"
#include "src/model/parameter_types.h"
#include "behavior/nmo_behavior_view.h"
#include "behavior/nmo_script_model.h"
#include "core/nmo_arena.h"
#include "object/nmo_context.h"
#include "object/builtin/nmo_attributemanager_schemas.h"
#include "type/nmo_param_guids.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OPERATION_DEPTH = 8 };

/* The library whose enums and flags name integer values. */
static const char types_library[] = "types";

typedef struct maker {
    nmo_document_t *document;
    const nmo_script_model_t *model;
    const nmo_script_node_t *model_nodes;
    size_t model_count;
    const nmo_object_id_t *children;
    size_t *view_of; /* Per model node: its view node, or NMF_VIEW_NONE. */
    size_t *model_of; /* Per view node: its model node. */
    nmf_view_node_t *nodes;
    size_t count;
    nmf_arena_t arena;
    bool failed;
    nmf_ast_t *types; /* The types library, when it reads; NULL otherwise. */
    nmf_type_names_t type_names; /* How decompile names a parameter type. */
    nmo_arena_t *attribute_arena;
    nmo_attributemanager_state_t attributes; /* Loaded on first use. */
    bool attributes_read;
    nmf_text_decoder_t *decoder;
    const nmo_script_param_t *params;
    size_t param_count;
    bool *inlined; /* Per view node: an Op written where its result is read. */
    const char **result_names; /* Per parameter: the short name of a result nothing else names. */
    bool *constant; /* Per parameter: a Local read by name, declared by its graph. */
    const nmf_view_link_t *links; /* The view's links, once read. */
    size_t link_count;
} maker_t;

static const char *named(const char *name)
{
    return name && *name ? name : "(unnamed)";
}

/* Whether `text` is UTF-8 throughout. */
static bool utf8(const unsigned char *text)
{
    while (*text) {
        unsigned char c = *text;
        size_t more = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 && c >= 0xc2 ? 1 : (c & 0xf0) == 0xe0 ? 2
                      : (c & 0xf8) == 0xf0 && c <= 0xf4 ? 3 : SIZE_MAX;
        if (more == SIZE_MAX)
            return false;
        ++text;
        for (size_t i = 0; i < more; ++i, ++text)
            if ((*text & 0xc0) != 0x80)
                return false;
    }
    return true;
}

/* Text kept for the view, UTF-8: text that is not UTF-8 is read in the
 * view's encoding. */
static const char *keep(maker_t *m, const char *text)
{
    if (!text)
        text = "";
    if (!utf8((const unsigned char *)text)) {
        nmf_buffer_t b = {0};
        nmf_text_decode(m->decoder, text, &b);
        nmf_append(&b, "", 0);
        nmf_text_t t = b.failed ? (nmf_text_t){0} : nmf_arena_text(&m->arena, b.data, b.size);
        free(b.data);
        m->failed |= !t.data;
        return t.data;
    }
    nmf_text_t t = nmf_arena_text(&m->arena, text, strlen(text));
    m->failed |= !t.data;
    return t.data;
}

/* The buffer's text, kept; the buffer is emptied. */
static const char *keep_buffer(maker_t *m, nmf_buffer_t *b)
{
    m->failed |= b->failed;
    const char *text = b->failed ? NULL : keep(m, b->data ? b->data : "");
    free(b->data);
    *b = (nmf_buffer_t){0};
    return text;
}

static size_t view_node(const maker_t *m, nmo_object_id_t id)
{
    const nmo_script_node_t *n = id ? nmo_script_model_find_node(m->model, id) : NULL;
    return n ? m->view_of[n - m->model_nodes] : NMF_VIEW_NONE;
}

/* Scripts and the graphs they hold, each before what it holds. */
static void place(maker_t *m, nmo_object_id_t id, size_t parent)
{
    const nmo_script_node_t *n = nmo_script_model_find_node(m->model, id);
    if (!n || m->view_of[n - m->model_nodes] != NMF_VIEW_NONE)
        return;
    size_t index = m->count++;
    m->view_of[n - m->model_nodes] = index;
    m->model_of[index] = (size_t)(n - m->model_nodes);
    m->nodes[index].parent = parent;
    for (size_t i = 0; i < n->child_count; ++i)
        place(m, m->children[n->first_child + i], index);
}

typedef struct sibling {
    size_t parent, index;
    const char *name;
} sibling_t;

static int sibling_order(const void *a, const void *b)
{
    const sibling_t *x = a, *y = b;
    if (x->parent != y->parent)
        return x->parent < y->parent ? -1 : 1;
    int names = strcmp(x->name, y->name);
    if (names)
        return names;
    return x->index < y->index ? -1 : x->index > y->index;
}

/* Saved names, numbered `Name#2` where a graph has more than one. */
static bool name_nodes(maker_t *m)
{
    sibling_t *all = malloc((m->count + 1) * sizeof(*all));
    if (!all)
        return false;
    for (size_t i = 0; i < m->count; ++i)
        all[i] = (sibling_t){m->nodes[i].parent, i, named(m->model_nodes[m->model_of[i]].name)};
    qsort(all, m->count, sizeof(*all), sibling_order);
    for (size_t i = 0; i < m->count;) {
        size_t end = i + 1;
        while (end < m->count && all[end].parent == all[i].parent && !strcmp(all[end].name, all[i].name))
            ++end;
        for (size_t k = i; k < end; ++k) {
            nmf_buffer_t b = {0};
            if (end - i == 1)
                nmf_printf(&b, "%s", all[k].name);
            else
                nmf_printf(&b, "%s#%zu", all[k].name, k - i + 1);
            m->nodes[all[k].index].name = keep_buffer(m, &b);
        }
        i = end;
    }
    free(all);
    return !m->failed;
}

static const char *node_name(const maker_t *m, nmo_object_id_t id)
{
    size_t index = view_node(m, id);
    return index == NMF_VIEW_NONE ? "?" : m->nodes[index].name;
}

/* `text` in double quotes, with quotes, backslashes and control
 * characters escaped. */
static void quoted(nmf_buffer_t *b, const char *text)
{
    nmf_append(b, "\"", 1);
    for (const unsigned char *c = (const unsigned char *)(text ? text : ""); *c; ++c) {
        if (*c == '"' || *c == '\\')
            nmf_printf(b, "\\%c", *c);
        else if (*c == '\n')
            nmf_append(b, "\\n", 2);
        else if (*c == '\t')
            nmf_append(b, "\\t", 2);
        else if (*c < 0x20 || *c == 0x7f)
            nmf_printf(b, "\\x%02x", *c);
        else
            nmf_append(b, c, 1);
    }
    nmf_append(b, "\"", 1);
}

/* Whether `root` carries `@[guid: guid"..."]` naming `guid`. */
static bool declares_guid(const nmf_ast_root_t *root, nmo_guid_t guid)
{
    char text[] = "xxxxxxxx-xxxxxxxx";
    snprintf(text, sizeof(text), "%08" PRIx32 "-%08" PRIx32, guid.d1, guid.d2);
    for (size_t i = 0; i < root->attribute_count; ++i) {
        const nmf_ast_attribute_t *a = &root->attributes[i];
        if (a->name.text.size == 4 && !memcmp(a->name.text.data, "guid", 4) && a->value &&
            a->value->kind == NMF_VALUE_GUID && a->value->as.text.size == sizeof(text) - 1 &&
            !memcmp(a->value->as.text.data, text, sizeof(text) - 1))
            return true;
    }
    return false;
}

/* The enum or flags type of parameter type `guid` the types library declares. */
static const nmf_ast_root_t *library_type(const maker_t *m, nmo_guid_t guid)
{
    if (!m->types)
        return NULL;
    for (size_t i = 0; i < m->types->root_count; ++i) {
        const nmf_ast_root_t *root = m->types->roots[i];
        if (root->kind == NMF_ROOT_TYPE &&
            (root->as.type.body == NMF_TYPE_BODY_ENUM || root->as.type.body == NMF_TYPE_BODY_FLAGS) &&
            declares_guid(root, guid))
            return root;
    }
    return NULL;
}

static bool member_value(const nmf_ast_member_t *member, int64_t *out)
{
    const nmf_ast_value_t *v = member->value;
    if (v && v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT64_MAX)
        return *out = (int64_t)v->as.unsigned_integer, true;
    if (v && v->kind == NMF_VALUE_SIGNED)
        return *out = v->as.signed_integer, true;
    return false;
}

/* `value` by the names of `type`'s members: one for an enum, the bits set
 * for flags. False when the names do not cover it. */
static bool member_names(nmf_buffer_t *b, const nmf_ast_root_t *type, int64_t value)
{
    const nmf_ast_member_t *members = type->as.type.members;
    size_t count = type->as.type.member_count;
    int64_t v = 0;
    if (type->as.type.body == NMF_TYPE_BODY_ENUM || value == 0) {
        for (size_t i = 0; i < count; ++i)
            if (member_value(&members[i], &v) && v == value) {
                nmf_append(b, members[i].name.text.data, members[i].name.text.size);
                return true;
            }
        return false;
    }
    uint64_t left = (uint64_t)value;
    for (size_t i = 0; i < count; ++i)
        if (member_value(&members[i], &v) && v > 0 && ((uint64_t)v & (uint64_t)value) == (uint64_t)v)
            left &= ~(uint64_t)v;
    if (left)
        return false;
    bool first = true;
    for (size_t i = 0; i < count; ++i)
        if (member_value(&members[i], &v) && v > 0 && ((uint64_t)v & (uint64_t)value) == (uint64_t)v) {
            if (!first)
                nmf_append(b, " | ", 3);
            first = false;
            nmf_append(b, members[i].name.text.data, members[i].name.text.size);
        }
    return true;
}

/* The name of attribute type `index`; NULL when the file names none. */
static const char *attribute_name(maker_t *m, int64_t index)
{
    if (!m->attributes_read) {
        m->attributes_read = true;
        m->attribute_arena = nmo_arena_create(NULL, 0);
        if (m->attribute_arena &&
            nmo_document_attribute_types(m->document, m->attribute_arena, &m->attributes) != NMO_OK)
            m->attributes = (nmo_attributemanager_state_t){0};
    }
    if (index < 0 || (uint64_t)index >= m->attributes.attribute_count)
        return NULL;
    const nmo_attribute_descriptor_t *a = &m->attributes.attributes[index];
    return a->name && *a->name ? a->name : NULL;
}

/* An integer by what the type of `typed` says it is. False to leave it to
 * libnmo. */
static bool integer(maker_t *m, const nmo_script_param_t *typed, int64_t value, nmf_buffer_t *b)
{
    if (!typed)
        return false;
    if (nmo_guid_equals(typed->type_guid, CKPGUID_ATTRIBUTE)) {
        const char *name = attribute_name(m, value);
        if (!name)
            return false;
        nmf_append(b, "attribute ", 10);
        quoted(b, keep(m, name));
        return true;
    }
    if (nmo_guid_equals(typed->type_guid, CKPGUID_KEY)) {
        const char *name = value > 0 && value <= UINT32_MAX ? nmo_behavior_keyboard_key_name((uint32_t)value) : NULL;
        if (value == 0)
            nmf_append(b, "none", 4);
        else if (name) {
            nmf_append(b, "key ", 4);
            quoted(b, name);
        } else
            return false;
        return true;
    }
    const nmf_ast_root_t *declared = library_type(m, typed->type_guid);
    size_t mark = b->size;
    if (declared && member_names(b, declared, value))
        return true;
    b->size = mark;
    return false;
}

/* A value saved in parameter `param`, read by `reader` (NULL: by itself),
 * as a reader writes it. */
/* A float as decompile writes it: the fewest digits that read back as it,
 * with ".0" after a whole number. */
static bool of_type(const nmo_script_param_t *param, nmf_guid_t type)
{
    return param && nmo_guid_equals(param->type_guid, (nmo_guid_t){type.d1, type.d2});
}

static void view_float(nmf_buffer_t *b, float value)
{
    const size_t at = b->size;
    nmf_literal_write_float(b, value);
    bool real = false;
    for (size_t i = at; !b->failed && i < b->size; ++i)
        real = real || ((b->data[i] < '0' || b->data[i] > '9') && b->data[i] != '-');
    if (!real)
        nmf_printf(b, ".0");
}

static void literal(maker_t *m, nmo_object_id_t param, const nmo_script_param_t *reader, nmf_buffer_t *b)
{
    nmo_script_datum_t datum = {0};
    char *text = NULL;
    if (nmo_script_model_param_datum_dup(m->model, param, &datum, &text) != NMO_OK) {
        free(text);
        nmf_printf(b, "none");
        return;
    }
    const nmo_script_param_t *own = nmo_script_model_find_param(m->model, param);
    const char *own_type = own ? own->type_name : NULL;
    char *path = NULL;
    switch (datum.kind) {
    case NMO_SCRIPT_DATUM_STRING:
        quoted(b, keep(m, datum.text));
        break;
    case NMO_SCRIPT_DATUM_MESSAGE:
        nmf_printf(b, "message ");
        quoted(b, keep(m, datum.text));
        break;
    case NMO_SCRIPT_DATUM_OBJECT:
        path = datum.object_id ? nmo_script_model_path(m->model, m->document, datum.object_id) : NULL;
        nmf_printf(b, "%s", datum.object_id ? (path ? keep(m, path) : "object") : "none");
        break;
    case NMO_SCRIPT_DATUM_INTEGER:
        if (integer(m, reader, datum.integer, b) || integer(m, own, datum.integer, b))
            break;
        goto described;
    case NMO_SCRIPT_DATUM_FLOAT:
        if (own && nmo_guid_equals(own->type_guid, CKPGUID_TIME)) {
            /* A time in milliseconds, as decompile writes it: 500ms. */
            nmf_literal_write_float(b, (float)datum.number);
            nmf_printf(b, "ms");
        } else if (own && of_type(own, NMF_GUID_ANGLE) && isfinite((float)datum.number))
            nmf_literal_write_degrees(b, nmf_angle_degrees((float)datum.number));
        else
            view_float(b, (float)datum.number);
        break;
    case NMO_SCRIPT_DATUM_FLOATS: {
        /* Several numbers read as their type applied to them, as decompile
         * writes them: vec3(0.0, 1.0, 0.0). */
        const char *type = own ? nmf_type_name(&m->type_names, own->type_guid) : NULL;
        if (!type)
            goto described;
        nmf_literal_write_name(b, (nmf_text_t){type, strlen(type)});
        nmf_printf(b, "(");
        for (uint32_t i = 0; i < datum.float_count; ++i) {
            if (i)
                nmf_printf(b, ", ");
            if (of_type(own, NMF_GUID_EULER_ANGLES) && isfinite(datum.floats[i]))
                nmf_literal_write_degrees(b, nmf_angle_degrees(datum.floats[i]));
            else
                view_float(b, datum.floats[i]);
        }
        nmf_printf(b, ")");
        break;
    }
    default:
    described: {
        char *value = NULL;
        if (nmo_script_model_param_value_dup(m->model, param, &value) != NMO_OK || !value)
            nmf_printf(b, "?");
        else if (!strncmp(value, "<subchunk", 9) || !strcmp(value, "(no value)") || !strcmp(value, "(empty buffer)"))
            nmf_printf(b, "[%s]", own_type && *own_type ? own_type : "saved data");
        else if (!strcmp(value, "(none)") || !strcmp(value, "(null)"))
            nmf_printf(b, "none");
        else
            nmf_printf(b, "%s", keep(m, value));
        free(value);
    }
    }
    free(path);
    free(text);
}

static void read_into(maker_t *m, const nmo_script_param_t *param, unsigned depth, nmf_buffer_t *b);

/* The operator an arithmetic operation reads as, with its spaces; NULL for
 * one that reads as a call. */
static const char *infix(const char *operation)
{
    static const char *const operators[][2] = {
        {"Addition", " + "}, {"Subtraction", " - "}, {"Multiplication", " * "}, {"Division", " / "}, {"Modulo", " % "},
    };
    for (size_t i = 0; operation && i < sizeof(operators) / sizeof(*operators); ++i)
        if (!strcmp(operation, operators[i][0]))
            return operators[i][1];
    return NULL;
}

/* A parameter operation as a call on what its inputs read. */
static void operation(maker_t *m, nmo_object_id_t id, unsigned depth, nmf_buffer_t *b)
{
    const nmo_script_operation_t *op = nmo_script_model_find_operation(m->model, id);
    if (!op) {
        nmf_printf(b, "?");
        return;
    }
    const nmo_object_id_t inputs[2] = {op->input1_id, op->input2_id};
    const nmo_script_param_t *params[2] = {NULL, NULL};
    for (size_t i = 0; i < 2; ++i)
        params[i] = inputs[i] ? nmo_script_model_find_param(m->model, inputs[i]) : NULL;
    const char *symbol = params[0] && params[1] ? infix(op->operation_name) : NULL;
    nmf_printf(b, "%s(", symbol ? "" : named(op->operation_name));
    bool first = true;
    for (size_t i = 0; i < 2; ++i) {
        const nmo_script_param_t *input = params[i];
        if (!input)
            continue;
        nmf_printf(b, "%s", first ? "" : symbol ? symbol : ", ");
        first = false;
        if (depth >= OPERATION_DEPTH)
            nmf_printf(b, "...");
        else
            read_into(m, input, depth + 1, b);
    }
    nmf_printf(b, ")");
}

/* The parameter output `id` writes, when it writes one and nothing else
 * writes that parameter: a read of the output can name it. NULL otherwise. */
static const nmo_script_param_t *sole_written(const maker_t *m, nmo_object_id_t id)
{
    size_t count = 0;
    const nmo_script_data_edge_t *const *uses = nmo_script_model_param_uses(m->model, id, &count);
    nmo_object_id_t written = 0;
    for (size_t i = 0; i < count; ++i) {
        if (uses[i]->source_id != id || uses[i]->kind != NMO_SCRIPT_DATA_WRITE)
            continue;
        if (written && uses[i]->target_id != written)
            return NULL;
        written = uses[i]->target_id;
    }
    if (!written)
        return NULL;
    uses = nmo_script_model_param_uses(m->model, written, &count);
    for (size_t i = 0; i < count; ++i)
        if (uses[i]->target_id == written && uses[i]->kind == NMO_SCRIPT_DATA_WRITE && uses[i]->source_id != id)
            return NULL;
    const nmo_script_param_t *param = nmo_script_model_find_param(m->model, written);
    return param && param->name && *param->name ? param : NULL;
}

/* The short name the view gives result `param`; NULL when it has none. */
static const char *result_name(const maker_t *m, const nmo_script_param_t *param)
{
    if (!m->result_names || param < m->params || param >= m->params + m->param_count)
        return NULL;
    return m->result_names[param - m->params];
}

/* What an Op building block computes: its operation on what its inputs
 * read, in parentheses inside another operation. */
static void op_block(maker_t *m, size_t index, unsigned depth, nmf_buffer_t *b)
{
    const nmo_script_node_t *n = &m->model_nodes[m->model_of[index]];
    const nmo_script_param_t *inputs[2] = {NULL, NULL};
    size_t count = 0;
    for (size_t i = 0; i < n->param_count && count < 2; ++i) {
        const nmo_script_param_t *param = &m->params[n->first_param + i];
        nmo_object_id_t holder = 0;
        if (param->role == NMO_SCRIPT_PARAM_INPUT &&
            nmo_script_model_value_source(m->model, param->id, &holder) != NMO_SCRIPT_VALUE_NONE)
            inputs[count++] = param;
    }
    const char *symbol = count == 2 ? infix(n->operation_name) : NULL;
    if (symbol)
        nmf_printf(b, "%s", depth > 1 ? "(" : "");
    else
        nmf_printf(b, "%s(", named(n->operation_name));
    for (size_t i = 0; i < count; ++i) {
        nmf_printf(b, "%s", !i ? "" : symbol ? symbol : ", ");
        if (depth >= OPERATION_DEPTH)
            nmf_printf(b, "...");
        else
            read_into(m, inputs[i], depth + 1, b);
    }
    nmf_printf(b, "%s", symbol && depth <= 1 ? "" : ")");
}

/* What a parameter reads: a saved value, a parameter outputs write, the
 * output of a node or the result of an operation. */
static void read_into(maker_t *m, const nmo_script_param_t *param, unsigned depth, nmf_buffer_t *b)
{
    nmo_object_id_t holder = 0;
    nmo_script_value_kind_t kind = nmo_script_model_value_source(m->model, param->id, &holder);
    const nmo_script_param_t *h = holder ? nmo_script_model_find_param(m->model, holder) : NULL;
    if (kind == NMO_SCRIPT_VALUE_NONE)
        nmf_printf(b, "_");
    else if (kind == NMO_SCRIPT_VALUE_SAVED && h && m->constant && m->constant[h - m->params])
        nmf_printf(b, "%s", named(h->name));
    else if (kind == NMO_SCRIPT_VALUE_SAVED)
        literal(m, holder, param, b);
    else if (h && h->role == NMO_SCRIPT_PARAM_OUTPUT) {
        size_t owner = view_node(m, h->owner_id);
        const nmo_script_param_t *written = NULL;
        if (owner != NMF_VIEW_NONE && m->inlined && m->inlined[owner] && depth < OPERATION_DEPTH)
            op_block(m, owner, depth + 1, b);
        else if ((written = sole_written(m, h->id)))
            nmf_printf(b, "%s", written->name); /* What it writes, and nothing else does. */
        else if (result_name(m, h))
            nmf_printf(b, "%s", result_name(m, h));
        else
            nmf_printf(b, "%s.%s", node_name(m, h->owner_id), named(h->name));
    }
    else if (h && h->role == NMO_SCRIPT_PARAM_OPERATION_OUTPUT)
        operation(m, h->owner_id, depth, b);
    else
        nmf_printf(b, "%s", h ? named(h->name) : "?");
}

static const char *read_text(maker_t *m, const nmo_script_param_t *param)
{
    nmo_object_id_t holder = 0;
    if (nmo_script_model_value_source(m->model, param->id, &holder) == NMO_SCRIPT_VALUE_NONE)
        return NULL;
    nmf_buffer_t b = {0};
    read_into(m, param, 0, &b);
    return keep_buffer(m, &b);
}

/* The parameters an output writes, by name. */
static const char *write_text(maker_t *m, const nmo_script_param_t *param)
{
    size_t count = 0;
    const nmo_script_data_edge_t *const *uses = nmo_script_model_param_uses(m->model, param->id, &count);
    nmf_buffer_t b = {0};
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        if (uses[i]->kind != NMO_SCRIPT_DATA_WRITE)
            continue;
        const nmo_script_param_t *target = nmo_script_model_find_param(m->model, uses[i]->target_id);
        nmf_printf(&b, "%s%s", first ? "" : ", ", target ? named(target->name) : "?");
        first = false;
    }
    return first ? (free(b.data), m->failed |= b.failed, NULL) : keep_buffer(m, &b);
}

/* Building blocks that read as statements, by prototype. */
static const struct {
    uint32_t d1, d2;
    nmf_view_form_t form;
} statement_blocks[] = {
    {0xeb506901u, 0x984afcccu, NMF_VIEW_IF},     /* Binary Switch */
    {0x17d66d26u, 0x726b7decu, NMF_VIEW_IF},     /* Test */
    {0x4c42aaceu, 0x1da45635u, NMF_VIEW_SWITCH}, /* Switch On Parameter */
    {0x63eb2b0cu, 0x27e2767eu, NMF_VIEW_SELECT}, /* Parameter Selector */
    {0x15151652u, 0xaeefffd5u, NMF_VIEW_ASSIGN}, /* Identity */
    {0x15d472a5u, 0x3bea409fu, NMF_VIEW_WAIT},   /* Delayer */
    {0x302561c4u, 0x0d282980u, NMF_VIEW_PASS},   /* Nop */
    {0x6050252fu, 0x3aa82d40u, NMF_VIEW_LOOP},   /* Group Iterator */
    {0x998f000fu, 0xf000f899u, NMF_VIEW_LOOP},   /* Counter */
    {0x1af2274bu, 0x6b8c1524u, NMF_VIEW_ASSIGN}, /* Key Event */
    {0xa20e8d5bu, 0xdf002150u, NMF_VIEW_ASSIGN}, /* Send Message */
    {0x4587ffeeu, 0x4587ffddu, NMF_VIEW_WAIT},   /* Wait Message */
    {0x42530844u, 0x257b6053u, NMF_VIEW_SWITCH}, /* Sequencer */
};

static bool block_is(const nmo_script_node_t *n, uint32_t d1, uint32_t d2)
{
    return n->prototype_guid.d1 == d1 && n->prototype_guid.d2 == d2;
}

/* The value a node's input `name` reads; NULL when it reads none. */
static const char *read_named(const nmf_view_node_t *v, const char *name)
{
    for (size_t i = 0; i < v->read_count; ++i)
        if (v->reads[i].name && !strcmp(v->reads[i].name, name))
            return v->reads[i].value;
    return NULL;
}

/* The index of the port called `name`, or UINT32_MAX. */
static uint32_t port_named(const char *const *names, size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(names[i], name))
            return (uint32_t)i;
    return UINT32_MAX;
}

/* What an output sets, as the reads of other nodes name it. */
static const char *set_by(maker_t *m, size_t index, const nmf_view_slot_t *w)
{
    if (w->value)
        return w->value;
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%s.%s", named(m->nodes[index].name), named(w->name));
    return keep_buffer(m, &b);
}

/* `prefix k`'s value for the port `from k` (such as "Pin 2" for "Out 2"),
 * per port; NULL where the port has no number or nothing to read. */
static const char *const *numbered(maker_t *m, const nmf_view_node_t *v, const char *const *ports, size_t count,
                                   const char *from, const char *prefix)
{
    const char **labels = nmf_arena_alloc(&m->arena, (count + 1) * sizeof(*labels));
    if (!labels) {
        m->failed = true;
        return NULL;
    }
    size_t length = strlen(from);
    for (size_t i = 0; i < count; ++i) {
        labels[i] = NULL;
        if (strncmp(ports[i], from, length) || !ports[i][length])
            continue;
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s%s", prefix, ports[i] + length);
        const char *pin = keep_buffer(m, &b);
        labels[i] = pin ? read_named(v, pin) : NULL;
        if (pin && !labels[i])
            labels[i] = "_";
    }
    return labels;
}

/* `Test`'s comparison of A and B. */
static const char *comparison(maker_t *m, const nmf_view_node_t *v)
{
    static const char *const operators[][2] = {
        {"Equal", "=="}, {"Not Equal", "!="}, {"Less than", "<"},
        {"Less or equal", "<="}, {"Greater than", ">"}, {"Greater or equal", ">="},
    };
    const char *test = read_named(v, "Test"), *a = read_named(v, "A"), *b = read_named(v, "B");
    if (!test)
        return NULL;
    for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); ++i)
        if (!strcmp(test, operators[i][0])) {
            test = operators[i][1];
            break;
        }
    nmf_buffer_t text = {0};
    nmf_printf(&text, "%s %s %s", a ? a : "_", test, b ? b : "_");
    return keep_buffer(m, &text);
}

/* The node that reads parameter `id`, through operations, when one input
 * alone reads it and nothing writes it; 0 otherwise. */
static nmo_object_id_t sole_reader(const maker_t *m, nmo_object_id_t id, unsigned depth)
{
    size_t count = 0;
    const nmo_script_data_edge_t *const *uses = nmo_script_model_param_uses(m->model, id, &count);
    nmo_object_id_t reader = 0, owner = 0;
    for (size_t i = 0; i < count; ++i) {
        if (uses[i]->source_id != id)
            continue;
        if (uses[i]->kind != NMO_SCRIPT_DATA_READ || (reader && uses[i]->target_id != reader))
            return 0;
        reader = uses[i]->target_id;
        owner = uses[i]->target_owner_id;
    }
    if (!reader)
        return 0;
    const nmo_script_operation_t *op = nmo_script_model_find_operation(m->model, owner);
    if (op)
        return depth < OPERATION_DEPTH ? sole_reader(m, op->output_id, depth + 1) : 0;
    return owner;
}

/* Marks the Op blocks a view writes where their result is read: one node
 * alone reads it, and the Op, entered one way, goes straight on to that
 * node, so nothing runs between the two. */
static bool mark_inlined(maker_t *m, const nmf_view_link_t *links, size_t link_count)
{
    m->inlined = calloc(m->count + 1, sizeof(*m->inlined));
    size_t *entering = calloc(m->count + 1, sizeof(*entering));
    size_t *leaving = calloc(m->count + 1, sizeof(*leaving));
    size_t *next = calloc(m->count + 1, sizeof(*next));
    bool ok = m->inlined && entering && leaving && next;
    for (size_t i = 0; ok && i < link_count; ++i) {
        const nmf_view_link_t *l = &links[i];
        if (l->to != l->graph)
            ++entering[l->to];
        if (l->from != l->graph) {
            ++leaving[l->from];
            next[l->from] = l->delay ? NMF_VIEW_NONE : l->to;
        }
    }
    for (size_t k = 0; ok && k < m->count; ++k) {
        const nmo_script_node_t *n = &m->model_nodes[m->model_of[k]];
        if (n->kind != NMO_SCRIPT_NODE_BUILDING_BLOCK || !n->operation_name || n->input_count != 1 ||
            n->output_count != 1 || entering[k] != 1 || leaving[k] != 1 || next[k] == NMF_VIEW_NONE ||
            next[k] == k || next[k] == m->nodes[k].parent)
            continue;
        const nmo_script_param_t *result = NULL;
        size_t results = 0;
        for (size_t i = 0; i < n->param_count; ++i)
            if (m->params[n->first_param + i].role == NMO_SCRIPT_PARAM_OUTPUT) {
                result = &m->params[n->first_param + i];
                ++results;
            }
        nmo_object_id_t reader = results == 1 ? sole_reader(m, result->id, 0) : 0;
        m->inlined[k] = reader && view_node(m, reader) == next[k];
    }
    free(entering);
    free(leaving);
    free(next);
    return ok;
}

/* `words` as one name: the words run together, each after the first
 * capitalized, the first letter lower case; "value" before a digit. */
static void camel(const char *words, nmf_buffer_t *b)
{
    bool first = true, capital = false;
    for (const unsigned char *c = (const unsigned char *)words; *c; ++c) {
        bool letter = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c >= 0x80;
        bool digit = *c >= '0' && *c <= '9';
        if (!letter && !digit) {
            capital = !first;
            continue;
        }
        if (first && digit)
            nmf_printf(b, "value");
        unsigned char out = *c;
        if (first && out >= 'A' && out <= 'Z')
            out = (unsigned char)(out - 'A' + 'a');
        else if (capital && out >= 'a' && out <= 'z')
            out = (unsigned char)(out - 'a' + 'A');
        nmf_append(b, &out, 1);
        first = capital = false;
    }
    if (first)
        nmf_printf(b, "value");
}

/* Whether a parameter of the document is called `name`. */
static bool param_called(const maker_t *m, const char *name)
{
    for (size_t i = 0; i < m->param_count; ++i)
        if (m->params[i].name && !strcmp(m->params[i].name, name))
            return true;
    return false;
}

/* Short names for the results the view reads that nothing else names: an
 * output that is read, but written to no parameter of its own and not
 * written where it is read. From the output's name, or an Op's operation;
 * one name once in a script, and none a parameter of the document has. */
typedef struct {
    const maker_t *m;
    const nmf_view_link_t *links;
    const size_t *starts, *leaving; /* Per node: its links out, in saved order. */
    bool *seen;
    size_t *order, count, *stack;
} reader_t;

static bool is_graph(const maker_t *m, size_t k)
{
    return m->model_nodes[m->model_of[k]].kind != NMO_SCRIPT_NODE_BUILDING_BLOCK;
}

/* From `node` on along the links of `graph`, output by output, each node
 * before what it activates, as the view writes them. */
static void read_flow(reader_t *r, size_t graph, size_t node)
{
    size_t top = 0;
    r->stack[top++] = node;
    while (top) {
        const size_t at = r->stack[--top];
        if (at != graph) {
            if (r->seen[at])
                continue;
            r->seen[at] = true;
            r->order[r->count++] = at;
        }
        /* Pushed last to first, so the first is read first. */
        for (size_t k = r->starts[at + 1]; k-- > r->starts[at];) {
            const nmf_view_link_t *l = &r->links[r->leaving[k]];
            if (l->graph == graph && l->to != graph && !r->seen[l->to] && top < r->m->count + 1)
                r->stack[top++] = l->to;
        }
    }
}

static void read_graph(reader_t *r, size_t graph)
{
    const maker_t *m = r->m;
    if (!r->seen[graph]) {
        r->seen[graph] = true;
        r->order[r->count++] = graph;
    }
    read_flow(r, graph, graph);
    for (size_t i = 0; i < m->count; ++i)
        if (m->nodes[i].parent == graph && !is_graph(m, i))
            read_flow(r, graph, i);
    for (size_t i = 0; i < m->count; ++i)
        if (m->nodes[i].parent == graph && is_graph(m, i))
            read_graph(r, i);
}

/* The view's nodes in the order it writes them: each script's flow from its
 * inputs, then what they do not reach, then the graphs it holds. */
static size_t *reading_order(const maker_t *m, const nmf_view_link_t *links, size_t link_count)
{
    size_t *starts = calloc(m->count + 2, sizeof(*starts));
    size_t *leaving = malloc((link_count + 1) * sizeof(*leaving));
    size_t *order = malloc((m->count + 1) * sizeof(*order));
    size_t *stack = malloc((m->count + link_count + 1) * sizeof(*stack));
    bool *seen = calloc(m->count + 1, sizeof(*seen));
    if (!starts || !leaving || !order || !stack || !seen) {
        free(order);
        order = NULL;
        goto done;
    }
    for (size_t k = 0; k < link_count; ++k)
        ++starts[links[k].from + 1];
    for (size_t i = 0; i < m->count; ++i)
        starts[i + 1] += starts[i];
    {
        size_t *fill = calloc(m->count + 1, sizeof(*fill));
        if (!fill) {
            free(order);
            order = NULL;
            goto done;
        }
        /* By output, then in saved order. */
        for (size_t k = 0; k < link_count; ++k)
            leaving[starts[links[k].from] + fill[links[k].from]++] = k;
        for (size_t i = 0; i < m->count; ++i) {
            size_t *first = &leaving[starts[i]], n = starts[i + 1] - starts[i];
            for (size_t a = 1; a < n; ++a) /* Stable by output. */
                for (size_t b = a; b > 0 && links[first[b - 1]].output > links[first[b]].output; --b) {
                    size_t t = first[b - 1];
                    first[b - 1] = first[b];
                    first[b] = t;
                }
        }
        free(fill);
    }
    reader_t r = {.m = m, .links = links, .starts = starts, .leaving = leaving, .seen = seen,
                  .order = order, .stack = stack};
    for (size_t i = 0; i < m->count; ++i)
        if (m->nodes[i].parent == NMF_VIEW_NONE)
            read_graph(&r, i);
    for (size_t i = 0; i < m->count; ++i)
        if (!seen[i])
            order[r.count++] = i;
done:
    free(starts);
    free(leaving);
    free(stack);
    free(seen);
    return order;
}

static bool name_results(maker_t *m)
{
    m->result_names = calloc(m->param_count + 1, sizeof(*m->result_names));
    typedef struct { size_t script; const char *name; } used_t;
    used_t *used = NULL;
    size_t used_count = 0, used_capacity = 0;
    /* Numbered in the order the view writes them. */
    size_t *order = reading_order(m, m->links, m->link_count);
    bool ok = m->result_names != NULL && order != NULL;
    for (size_t r = 0; ok && r < m->count; ++r) {
        const size_t k = order[r];
        const nmo_script_node_t *n = &m->model_nodes[m->model_of[k]];
        if (n->kind != NMO_SCRIPT_NODE_BUILDING_BLOCK || m->inlined[k])
            continue;
        size_t script = k;
        while (m->nodes[script].parent != NMF_VIEW_NONE)
            script = m->nodes[script].parent;
        for (size_t i = 0; ok && i < n->param_count; ++i) {
            const nmo_script_param_t *param = &m->params[n->first_param + i];
            if (param->role != NMO_SCRIPT_PARAM_OUTPUT || sole_written(m, param->id))
                continue;
            size_t count = 0;
            const nmo_script_data_edge_t *const *uses = nmo_script_model_param_uses(m->model, param->id, &count);
            bool read = false, written = false;
            for (size_t u = 0; u < count; ++u)
                if (uses[u]->source_id == param->id) {
                    read |= uses[u]->kind == NMO_SCRIPT_DATA_READ;
                    written |= uses[u]->kind == NMO_SCRIPT_DATA_WRITE;
                }
            if (!read || written)
                continue;
            nmf_buffer_t base = {0};
            const char *operation = n->operation_name;
            if (operation && !strncmp(operation, "Get ", 4))
                operation += 4;
            camel(operation ? operation : named(param->name), &base);
            nmf_append(&base, "", 1);
            for (unsigned number = 1; ok && !base.failed; ++number) {
                nmf_buffer_t candidate = {0};
                nmf_printf(&candidate, number == 1 ? "%s" : "%s%u", base.data, number);
                const char *name = keep_buffer(m, &candidate);
                bool taken = !name;
                for (size_t u = 0; name && !taken && u < used_count; ++u)
                    taken = used[u].script == script && !strcmp(used[u].name, name);
                if (taken || (name && param_called(m, name)))
                    continue;
                if (used_count == used_capacity) {
                    size_t capacity = used_capacity ? 2 * used_capacity : 64;
                    used_t *more = realloc(used, capacity * sizeof(*used));
                    if (!more) {
                        ok = false;
                        break;
                    }
                    used = more;
                    used_capacity = capacity;
                }
                used[used_count++] = (used_t){script, name};
                m->result_names[param - m->params] = name;
                break;
            }
            ok &= !base.failed && !m->failed;
            free(base.data);
        }
    }
    free(used);
    free(order);
    return ok;
}

/* The statement node `index` reads as, when its block is one; a call
 * otherwise. */
static void shape(maker_t *m, size_t index, const nmo_script_node_t *n)
{
    nmf_view_node_t *v = &m->nodes[index];
    if (n->kind != NMO_SCRIPT_NODE_BUILDING_BLOCK)
        return;
    nmf_view_form_t form = NMF_VIEW_CALL;
    for (size_t i = 0; i < sizeof(statement_blocks) / sizeof(*statement_blocks); ++i)
        if (n->prototype_guid.d1 == statement_blocks[i].d1 && n->prototype_guid.d2 == statement_blocks[i].d2)
            form = statement_blocks[i].form;
    uint32_t loop_in = port_named(v->inputs, v->input_count, "Loop In");
    uint32_t loop_out = port_named(v->outputs, v->output_count, "Loop Out");
    if (m->inlined[index]) {
        v->form = NMF_VIEW_PASS; /* Written where its result is read. */
        return;
    }
    if (n->operation_name && v->write_count == 1) {
        /* An Op: its operation on what its inputs read. */
        nmf_buffer_t b = {0};
        op_block(m, index, 0, &b);
        v->form = NMF_VIEW_ASSIGN;
        v->expression = keep_buffer(m, &b);
        v->target = set_by(m, index, &v->writes[0]);
        return;
    }
    bool get_cell = n->prototype_guid.d1 == 0x33b99f51u && n->prototype_guid.d2 == 0x07d95c45u;
    bool set_cell = n->prototype_guid.d1 == 0x30ed1c6du && n->prototype_guid.d2 == 0x4a3b7067u;
    if ((get_cell || set_cell) && v->output_count == 2 && (set_cell || v->write_count == 1)) {
        /* A cell of an array, read or written: output 0 runs when the row
         * and column are in it, output 1 when they are not. */
        const char *array = read_named(v, "target"), *row = read_named(v, "Row Index");
        const char *column = read_named(v, "Column Index"), *value = read_named(v, "Value");
        nmf_buffer_t b = {0};
        if (get_cell)
            nmf_printf(&b, "%s = ", set_by(m, index, &v->writes[0]));
        nmf_printf(&b, "%s[%s, %s]", array ? array : "_", row ? row : "_", column ? column : "_");
        if (set_cell)
            nmf_printf(&b, " = %s", value ? value : "_");
        v->form = NMF_VIEW_IF;
        v->expression = keep_buffer(m, &b);
        return;
    }
    switch (form) {
    case NMF_VIEW_ASSIGN: {
        if (block_is(n, 0x1af2274bu, 0x6b8c1524u) || block_is(n, 0xa20e8d5bu, 0xdf002150u)) {
            /* Key Event, from On: watch a key, Pressed and Released below.
             * Send Message: send a message to an object. */
            const bool key = block_is(n, 0x1af2274bu, 0x6b8c1524u);
            const char *what = read_named(v, key ? "Key Waited" : "Message");
            const char *dest = key ? NULL : read_named(v, "Dest");
            if (!what || (!key && !dest))
                return;
            nmf_buffer_t b = {0};
            if (key)
                nmf_printf(&b, "watch %s", what);
            else
                nmf_printf(&b, "send %s to %s", what, dest);
            v->expression = keep_buffer(m, &b);
            v->on = port_named(v->inputs, v->input_count, key ? "On" : "In");
            if (v->on == UINT32_MAX)
                return;
            break;
        }
        /* Identity: each input to its output. */
        if (!v->read_count || v->read_count != v->write_count)
            return;
        nmf_buffer_t target = {0}, value = {0};
        for (size_t i = 0; i < v->read_count; ++i) {
            nmf_printf(&target, "%s%s", i ? ", " : "", set_by(m, index, &v->writes[i]));
            nmf_printf(&value, "%s%s", i ? ", " : "", v->reads[i].value ? v->reads[i].value : "_");
        }
        v->target = keep_buffer(m, &target);
        v->expression = keep_buffer(m, &value);
        break;
    }
    case NMF_VIEW_IF:
        if (v->output_count != 2)
            return;
        v->expression = v->read_count == 1 ? read_named(v, "Condition") : comparison(m, v);
        break;
    case NMF_VIEW_SWITCH:
        if (block_is(n, 0x42530844u, 0x257b6053u)) {
            /* Sequencer, from In: its next output. Exit Reset, which only
             * Reset runs, runs nothing, or only In at once: then Reset starts
             * its steps over from the first. */
            v->on = port_named(v->inputs, v->input_count, "In");
            uint32_t reset = port_named(v->outputs, v->output_count, "Exit Reset");
            uint32_t start = port_named(v->inputs, v->input_count, "Reset");
            const char **labels = nmf_arena_alloc(&m->arena, (v->output_count + 1) * sizeof(*labels));
            size_t resets = 0, steps = 0;
            for (size_t k = 0; reset != UINT32_MAX && k < m->link_count; ++k) {
                const nmf_view_link_t *l = &m->links[k];
                if (l->from == index && l->graph != index && l->output == reset) {
                    ++resets;
                    steps += l->to == index && l->input == v->on && !l->delay;
                }
            }
            if (v->on == UINT32_MAX)
                return;
            /* Any other way, it reads as a call, entered on In as its next step. */
            v->form = form;
            v->steps = true;
            if (!resets && start != UINT32_MAX)
                v->clear = start + 1;
            if (!labels || (resets && (resets != steps || start == UINT32_MAX)))
                return;
            if (resets)
                v->restart = start + 1;
            for (size_t o = 0; o < v->output_count; ++o)
                labels[o] = strncmp(v->outputs[o], "Out ", 4) ? NULL : keep(m, v->outputs[o] + 4);
            nmf_buffer_t b = {0};
            nmf_printf(&b, "next step of %s", named(v->name));
            v->quiet = reset == UINT32_MAX ? 0 : reset + 1;
            v->expression = keep_buffer(m, &b);
            v->labels = labels;
            break;
        }
        v->expression = read_named(v, "Test");
        v->labels = numbered(m, v, v->outputs, v->output_count, "Out ", "Pin ");
        break;
    case NMF_VIEW_SELECT:
        if (v->write_count != 1)
            return;
        v->target = set_by(m, index, &v->writes[0]);
        v->labels = numbered(m, v, v->inputs, v->input_count, "In ", "pIn ");
        break;
    case NMF_VIEW_WAIT:
        if (block_is(n, 0x4587ffeeu, 0x4587ffddu)) {
            /* Wait Message, from In. */
            v->expression = read_named(v, "Message");
            v->on = port_named(v->inputs, v->input_count, "In");
            if (v->on == UINT32_MAX)
                return;
            break;
        }
        v->expression = read_named(v, "Time to Wait");
        break;
    case NMF_VIEW_PASS:
        if (v->input_count != 1 || v->output_count != 1)
            return;
        break;
    case NMF_VIEW_LOOP:
    default:
        if (loop_in == UINT32_MAX || loop_out == UINT32_MAX)
            return;
        form = NMF_VIEW_LOOP;
        v->body = loop_out;
        v->again = loop_in;
        if (n->prototype_guid.d1 == 0x6050252fu && v->write_count >= 1) {
            /* Group Iterator: each element of the group, and its index. */
            const char *group = read_named(v, "Group");
            nmf_buffer_t b = {0};
            nmf_printf(&b, "each %s", set_by(m, index, &v->writes[0]));
            if (v->write_count > 1 && v->writes[1].value)
                nmf_printf(&b, " (index %s)", v->writes[1].value);
            nmf_printf(&b, " in %s", group ? group : "_");
            v->expression = keep_buffer(m, &b);
        } else if (block_is(n, 0x998f000fu, 0xf000f899u) && v->write_count >= 1) {
            /* Counter: from its start index to its count, by its step. */
            const char *count = read_named(v, "Count");
            const char *start = read_named(v, "Start Index"), *step = read_named(v, "Step");
            if (!count)
                count = read_named(v, "Max Count");
            nmf_buffer_t b = {0};
            /* `_` for a count nothing reads. */
            nmf_printf(&b, "%s from %s to %s", v->writes[0].value ? v->writes[0].value : "_",
                       start ? start : "_", count ? count : "_");
            if (step && strcmp(step, "1"))
                nmf_printf(&b, " step %s", step);
            v->expression = keep_buffer(m, &b);
        }
        break;
    }
    v->form = form;
}

/* The Locals that nothing writes and more than one input reads, with a
 * name: their graphs declare them, and their readers name them. */
static bool mark_constants(maker_t *m)
{
    m->constant = calloc(m->param_count + 1, sizeof(*m->constant));
    if (!m->constant)
        return false;
    for (size_t i = 0; i < m->param_count; ++i) {
        const nmo_script_param_t *param = &m->params[i];
        /* Not a name NeMoFlow gives its own Locals, which read better as values. */
        if (param->role != NMO_SCRIPT_PARAM_LOCAL || param->is_setting || !param->name || !*param->name ||
            *param->name == '$' || !utf8((const unsigned char *)param->name))
            continue;
        size_t count = 0, readers = 0;
        bool written = false;
        const nmo_script_data_edge_t *const *uses = nmo_script_model_param_uses(m->model, param->id, &count);
        for (size_t u = 0; u < count; ++u) {
            written |= uses[u]->target_id == param->id && uses[u]->kind == NMO_SCRIPT_DATA_WRITE;
            if (uses[u]->source_id == param->id && uses[u]->kind == NMO_SCRIPT_DATA_READ) {
                nmo_object_id_t holder = 0;
                readers += nmo_script_model_value_source(m->model, uses[u]->target_id, &holder) ==
                               NMO_SCRIPT_VALUE_SAVED && holder == param->id;
            }
        }
        m->constant[i] = !written && readers > 1 && view_node(m, param->owner_id) != NMF_VIEW_NONE;
    }
    return true;
}

static void describe(maker_t *m, size_t index, const nmo_script_io_t *ios, const nmo_script_param_t *params)
{
    const nmo_script_node_t *n = &m->model_nodes[m->model_of[index]];
    nmf_view_node_t *v = &m->nodes[index];
    if (n->kind == NMO_SCRIPT_NODE_BUILDING_BLOCK) {
        nmf_buffer_t b = {0};
        if (n->operation_name)
            nmf_printf(&b, "%s[%s]", named(n->prototype_name), n->operation_name);
        else
            nmf_printf(&b, "%s", n->prototype_name ? n->prototype_name : "?");
        v->block = keep_buffer(m, &b);
    }
    if (n->kind == NMO_SCRIPT_NODE_SCRIPT && n->owner_object_id) {
        char *owner = nmo_script_model_path(m->model, m->document, n->owner_object_id);
        v->owner = owner ? keep(m, owner) : NULL;
        free(owner);
    }
    const char **inputs = nmf_arena_alloc(&m->arena, (n->input_count + 1) * sizeof(*inputs));
    const char **outputs = nmf_arena_alloc(&m->arena, (n->output_count + 1) * sizeof(*outputs));
    nmf_view_slot_t *reads = nmf_arena_alloc(&m->arena, (n->param_count + 1) * sizeof(*reads));
    nmf_view_slot_t *writes = nmf_arena_alloc(&m->arena, (n->param_count + 1) * sizeof(*writes));
    if (!inputs || !outputs || !reads || !writes) {
        m->failed = true;
        return;
    }
    for (size_t i = 0; i < n->input_count + n->output_count; ++i) {
        const nmo_script_io_t *io = &ios[n->first_io + i];
        if (i < n->input_count)
            inputs[i] = keep(m, named(io->name));
        else
            outputs[i - n->input_count] = keep(m, named(io->name));
    }
    v->inputs = inputs;
    v->input_count = n->input_count;
    v->outputs = outputs;
    v->output_count = n->output_count;
    for (size_t i = 0; i < n->param_count; ++i) {
        const nmo_script_param_t *param = &params[n->first_param + i];
        if (param->role == NMO_SCRIPT_PARAM_TARGET)
            reads[v->read_count++] = (nmf_view_slot_t){"target", read_text(m, param)};
        else if (param->role == NMO_SCRIPT_PARAM_INPUT)
            reads[v->read_count++] = (nmf_view_slot_t){keep(m, named(param->name)), read_text(m, param)};
        else if (param->role == NMO_SCRIPT_PARAM_OUTPUT)
        {
            const char *set = write_text(m, param);
            writes[v->write_count++] = (nmf_view_slot_t){keep(m, named(param->name)), set ? set : result_name(m, param)};
        }
    }
    v->reads = reads;
    v->writes = writes;
    if (n->kind != NMO_SCRIPT_NODE_BUILDING_BLOCK) {
        size_t count = 0;
        for (size_t i = 0; i < m->param_count; ++i)
            count += m->constant[i] && m->params[i].owner_id == n->id;
        nmf_view_slot_t *constants = count ? nmf_arena_alloc(&m->arena, count * sizeof(*constants)) : NULL;
        if (count && !constants) {
            m->failed = true;
            return;
        }
        for (size_t i = 0; constants && i < m->param_count; ++i)
            if (m->constant[i] && m->params[i].owner_id == n->id) {
                nmf_buffer_t b = {0};
                literal(m, m->params[i].id, NULL, &b);
                constants[v->constant_count++] =
                    (nmf_view_slot_t){keep(m, m->params[i].name), keep_buffer(m, &b)};
            }
        v->constants = constants;
    }
    shape(m, index, n);
}

/* The links of every graph, by the view's nodes and the IOs' places. */
static nmf_view_link_t *links_of(maker_t *m, size_t *count)
{
    size_t all = 0;
    const nmo_script_link_t *links = nmo_script_model_links(m->model, &all);
    nmf_view_link_t *out = malloc((all + 1) * sizeof(*out));
    *count = 0;
    if (!out)
        return NULL;
    for (size_t g = 0; g < m->count; ++g) {
        const nmo_script_node_t *n = &m->model_nodes[m->model_of[g]];
        for (size_t i = 0; i < n->link_count; ++i) {
            const nmo_script_link_t *l = &links[n->first_link + i];
            const nmo_script_io_t *from = nmo_script_model_find_io(m->model, l->source_io_id);
            const nmo_script_io_t *to = nmo_script_model_find_io(m->model, l->target_io_id);
            size_t source = from ? view_node(m, from->node_id) : NMF_VIEW_NONE;
            size_t target = to ? view_node(m, to->node_id) : NMF_VIEW_NONE;
            if (source == NMF_VIEW_NONE || target == NMF_VIEW_NONE)
                continue;
            out[(*count)++] = (nmf_view_link_t){
                .graph = g, .from = source, .to = target, .output = from->index, .input = to->index,
                .delay = l->initial_activation_delay};
        }
    }
    return out;
}

/* The types library, parsed from a copy that lives as long as the view's
 * text; none when it does not read or parse. */
static void read_types(maker_t *m, const nmf_libraries_t *libraries)
{
    const char *text = NULL;
    size_t size = 0;
    if (!libraries || !libraries->read || libraries->read(libraries->user, types_library, &text, &size) != NMF_OK)
        return;
    nmf_text_t copy = nmf_arena_text(&m->arena, text, size);
    if (!copy.data || nmf_source_parse((nmf_source_t){types_library, copy.data, copy.size}, &m->types, NULL) != NMO_OK)
        m->types = NULL;
}

nmo_status_t nmf_libnmo_view(nmo_document_t *document, const nmf_libraries_t *libraries, const char *encoding,
                             const char *title, char **out, size_t *size, nmf_report_t *report)
{
    *out = NULL;
    *size = 0;
    nmf_text_decoder_t *decoder = NULL;
    if (!nmf_text_decoder_open(encoding, &decoder))
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_USAGE: this system cannot read text in the encoding '%s'", encoding ? encoding : "");
    nmo_script_model_t *model = NULL;
    nmo_status_t status = nmo_script_model_build(document, NULL, &model);
    if (status != NMO_OK) {
        nmf_text_decoder_close(decoder);
        return nmf_error(report, status, "E_FLOW_STRUCTURE: cannot read the behavior graphs (status %d)", status);
    }
    maker_t m = {.document = document, .model = model, .decoder = decoder};
    size_t param_count = 0;
    m.params = nmo_script_model_params(model, &param_count);
    m.param_count = param_count;
    read_types(&m, libraries);
    nmf_type_names_open(&m.type_names, libraries, nmo_context_get_type_registry(nmo_document_get_context(document)));
    m.model_nodes = nmo_script_model_nodes(model, &m.model_count);
    size_t child_count = 0, root_count = 0, io_count = 0;
    m.children = nmo_script_model_children(model, &child_count);
    const nmo_object_id_t *roots = nmo_script_model_roots(model, &root_count);
    const nmo_script_io_t *ios = nmo_script_model_ios(model, &io_count);
    m.view_of = malloc((m.model_count + 1) * sizeof(*m.view_of));
    m.model_of = malloc((m.model_count + 1) * sizeof(*m.model_of));
    m.nodes = calloc(m.model_count + 1, sizeof(*m.nodes));
    nmf_view_link_t *links = NULL;
    size_t link_count = 0;
    nmf_buffer_t text = {0};
    status = NMO_ERR_NOMEM;
    if (m.view_of && m.model_of && m.nodes) {
        for (size_t i = 0; i < m.model_count; ++i)
            m.view_of[i] = NMF_VIEW_NONE;
        for (size_t i = 0; i < root_count; ++i)
            place(&m, roots[i], NMF_VIEW_NONE);
        if (name_nodes(&m)) {
            links = links_of(&m, &link_count);
            m.links = links;
            m.link_count = link_count;
            if (!links || !mark_inlined(&m, links, link_count) || !name_results(&m) || !mark_constants(&m))
                m.failed = true;
            for (size_t i = 0; !m.failed && i < m.count; ++i)
                describe(&m, i, ios, m.params);
        }
        nmf_view_t view = {.title = title, .nodes = m.nodes, .node_count = m.count,
                           .links = links, .link_count = link_count};
        if (links && !m.failed && nmf_view_print(&view, &text)) {
            *out = text.data;
            *size = text.size;
            text.data = NULL;
            status = NMO_OK;
        }
    }
    free(text.data);
    free(links);
    free(m.view_of);
    free(m.model_of);
    free(m.nodes);
    free(m.inlined);
    free(m.result_names);
    free(m.constant);
    nmf_ast_destroy(m.types);
    nmf_type_names_close(&m.type_names);
    nmf_text_decoder_close(decoder);
    if (m.attribute_arena)
        nmo_arena_destroy(m.attribute_arena);
    nmf_arena_release(&m.arena);
    nmo_script_model_destroy(model);
    if (status != NMO_OK)
        nmf_error(report, status, "E_FLOW_STRUCTURE: cannot write the view (status %d)", status);
    return status;
}
