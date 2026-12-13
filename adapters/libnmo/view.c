/* A document's behavior graphs as a reader follows them (view.h): the
 * script model, with names a reader can tell apart and the values the
 * parameters read written out. */
#include "view.h"
#include "src/decompile/view.h"
#include "src/language/ast.h"
#include "src/model/arena.h"
#include "behavior/nmo_behavior_view.h"
#include "behavior/nmo_script_model.h"
#include "core/nmo_arena.h"
#include "object/builtin/nmo_attributemanager_schemas.h"
#include "type/nmo_param_guids.h"

#include <inttypes.h>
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
    nmo_arena_t *attribute_arena;
    nmo_attributemanager_state_t attributes; /* Loaded on first use. */
    bool attributes_read;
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

/* Windows-1252, which Virtools files keep their text in, for 0x80 to 0x9f;
 * 0 for the bytes it leaves undefined. */
static const unsigned short cp1252_high[32] = {
    0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
    0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e, 0x0178};

static void append_code_point(nmf_buffer_t *b, unsigned c)
{
    unsigned char bytes[3];
    size_t n = 0;
    if (c < 0x80)
        bytes[n++] = (unsigned char)c;
    else if (c < 0x800) {
        bytes[n++] = (unsigned char)(0xc0 | c >> 6);
        bytes[n++] = (unsigned char)(0x80 | (c & 0x3f));
    } else {
        bytes[n++] = (unsigned char)(0xe0 | c >> 12);
        bytes[n++] = (unsigned char)(0x80 | (c >> 6 & 0x3f));
        bytes[n++] = (unsigned char)(0x80 | (c & 0x3f));
    }
    nmf_append(b, bytes, n);
}

/* Text kept for the view, UTF-8: text that is not UTF-8 is read as
 * Windows-1252. */
static const char *keep(maker_t *m, const char *text)
{
    if (!text)
        text = "";
    if (!utf8((const unsigned char *)text)) {
        nmf_buffer_t b = {0};
        for (const unsigned char *c = (const unsigned char *)text; *c; ++c) {
            unsigned code = *c >= 0x80 && *c < 0xa0 ? cp1252_high[*c - 0x80] : *c;
            append_code_point(&b, code ? code : 0xfffd);
        }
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
        /* fall through */
    default: {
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

/* A parameter operation as a call on what its inputs read. */
static void operation(maker_t *m, nmo_object_id_t id, unsigned depth, nmf_buffer_t *b)
{
    const nmo_script_operation_t *op = nmo_script_model_find_operation(m->model, id);
    if (!op) {
        nmf_printf(b, "?");
        return;
    }
    nmf_printf(b, "%s(", named(op->operation_name));
    const nmo_object_id_t inputs[2] = {op->input1_id, op->input2_id};
    bool first = true;
    for (size_t i = 0; i < 2; ++i) {
        const nmo_script_param_t *input = inputs[i] ? nmo_script_model_find_param(m->model, inputs[i]) : NULL;
        if (!input)
            continue;
        nmf_printf(b, "%s", first ? "" : ", ");
        first = false;
        if (depth >= OPERATION_DEPTH)
            nmf_printf(b, "...");
        else
            read_into(m, input, depth + 1, b);
    }
    nmf_printf(b, ")");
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
    else if (kind == NMO_SCRIPT_VALUE_SAVED)
        literal(m, holder, param, b);
    else if (h && h->role == NMO_SCRIPT_PARAM_OUTPUT)
        nmf_printf(b, "%s.%s", node_name(m, h->owner_id), named(h->name));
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
            writes[v->write_count++] = (nmf_view_slot_t){keep(m, named(param->name)), write_text(m, param)};
    }
    v->reads = reads;
    v->writes = writes;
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

nmo_status_t nmf_libnmo_view(nmo_document_t *document, const nmf_libraries_t *libraries, const char *title,
                             char **out, size_t *size, nmf_report_t *report)
{
    *out = NULL;
    *size = 0;
    nmo_script_model_t *model = NULL;
    nmo_status_t status = nmo_script_model_build(document, NULL, &model);
    if (status != NMO_OK)
        return nmf_error(report, status, "E_FLOW_STRUCTURE: cannot read the behavior graphs (status %d)", status);
    maker_t m = {.document = document, .model = model};
    read_types(&m, libraries);
    m.model_nodes = nmo_script_model_nodes(model, &m.model_count);
    size_t child_count = 0, root_count = 0, io_count = 0, param_count = 0;
    m.children = nmo_script_model_children(model, &child_count);
    const nmo_object_id_t *roots = nmo_script_model_roots(model, &root_count);
    const nmo_script_io_t *ios = nmo_script_model_ios(model, &io_count);
    const nmo_script_param_t *params = nmo_script_model_params(model, &param_count);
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
            for (size_t i = 0; i < m.count; ++i)
                describe(&m, i, ios, params);
            links = m.failed ? NULL : links_of(&m, &link_count);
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
    nmf_ast_destroy(m.types);
    if (m.attribute_arena)
        nmo_arena_destroy(m.attribute_arena);
    nmf_arena_release(&m.arena);
    nmo_script_model_destroy(model);
    if (status != NMO_OK)
        nmf_error(report, status, "E_FLOW_STRUCTURE: cannot write the view (status %d)", status);
    return status;
}
