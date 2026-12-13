/* A document's behavior graphs as a reader follows them (view.h): the
 * script model, with names a reader can tell apart and the values the
 * parameters read written out. */
#include "view.h"
#include "src/decompile/view.h"
#include "src/model/arena.h"
#include "behavior/nmo_script_model.h"

#include <stdlib.h>
#include <string.h>

enum { OPERATION_DEPTH = 8 };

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
} maker_t;

static const char *named(const char *name)
{
    return name && *name ? name : "(unnamed)";
}

static const char *keep(maker_t *m, const char *text)
{
    nmf_text_t t = nmf_arena_text(&m->arena, text ? text : "", text ? strlen(text) : 0);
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

/* A value saved in a parameter, as a reader writes it. */
static void literal(maker_t *m, nmo_object_id_t param, nmf_buffer_t *b)
{
    nmo_script_datum_t datum = {0};
    char *text = NULL;
    if (nmo_script_model_param_datum_dup(m->model, param, &datum, &text) != NMO_OK) {
        free(text);
        nmf_printf(b, "none");
        return;
    }
    char *path = NULL;
    switch (datum.kind) {
    case NMO_SCRIPT_DATUM_STRING:
        nmf_printf(b, "\"%s\"", datum.text ? datum.text : "");
        break;
    case NMO_SCRIPT_DATUM_MESSAGE:
        nmf_printf(b, "message \"%s\"", datum.text ? datum.text : "");
        break;
    case NMO_SCRIPT_DATUM_OBJECT:
        path = datum.object_id ? nmo_script_model_path(m->model, m->document, datum.object_id) : NULL;
        nmf_printf(b, "%s", datum.object_id ? (path ? path : "object") : "none");
        break;
    default: {
        char *value = NULL;
        if (nmo_script_model_param_value_dup(m->model, param, &value) == NMO_OK && value)
            nmf_printf(b, "%s", value);
        else
            nmf_printf(b, "?");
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
        literal(m, holder, b);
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

nmo_status_t nmf_libnmo_view(nmo_document_t *document, const char *title, char **out, size_t *size,
                             nmf_report_t *report)
{
    *out = NULL;
    *size = 0;
    nmo_script_model_t *model = NULL;
    nmo_status_t status = nmo_script_model_build(document, NULL, &model);
    if (status != NMO_OK)
        return nmf_error(report, status, "E_FLOW_STRUCTURE: cannot read the behavior graphs (status %d)", status);
    maker_t m = {.document = document, .model = model};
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
    nmf_arena_release(&m.arena);
    nmo_script_model_destroy(model);
    if (status != NMO_OK)
        nmf_error(report, status, "E_FLOW_STRUCTURE: cannot write the view (status %d)", status);
    return status;
}
