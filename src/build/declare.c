/* From declarations to roles: graphs, nodes of catalog prototypes, ports,
 * parameters with their values, pulse links and data links. Behaviors are
 * lowered to such declarations first. */
#include "contract_operation.h"
#include "lower.h"
#include "structure.h"
#include "wire_operators.h"
#include "values.h"

#include "../language/expression.h"
#include "../behavior/model.h"
#include "../model/common.h"
#include "nmf/block_ids.h"
#include "../synthesis/native.h"
#include "../../include/nmf/block.h"
#include "../../include/nmf/native.h"
#include "../model/behavior_flags.h"
#include "../model/parameter_types.h"

#include <stdlib.h>
#include <string.h>

typedef struct written {
    const nmf_source_t *source;
    nmf_span_t span;
} written_t;

static written_t written(const nmf_ast_item_t *v, written_t fallback)
{
    return v->origin ? (written_t){v->origin, v->span} : fallback;
}

/* What is being made, and where its declarations stand. */
/* A data link to a qualified path, resolved once every role is declared. */
typedef struct pending_remote {
    int owner, role;
    bool reads;
    size_t wire_position; /* Preserve writes order while resolving qualified paths. */
    const nmf_ast_expr_t *path;
    written_t at;
} pending_remote_t;

typedef struct declaring {
    nmf_structure_t *s;
    const nmf_objects_t *objects; /* NULL for none. */
    size_t order;                 /* The next role's place among all roles. */
    nmf_status_t role_status;      /* Status of the last attempted role. */
    nmf_diagnostic_t *d;
    written_t at;
    bool bound; /* Physical bindings in an indexed document. */
    bool region; /* The root is the one graph or node of a region. */
    pending_remote_t *remotes;
    size_t remote_count, remote_capacity;
} declaring_t;

static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmf_status_t located(const declaring_t *c, nmf_status_t status)
{
    if (status != NMF_OK && status != NMF_OUT_OF_MEMORY)
        nmf_diagnostic_locate(c->d, c->at.source, c->at.span);
    return status;
}

static nmf_build_site_t site(const declaring_t *c)
{
    return c->d ? nmf_structure_site(c->s, c->at.source, c->at.span) : (nmf_build_site_t){0};
}

static nmf_status_t fail(declaring_t *c, const char *text)
{
    return located(c, nmf_core_error(c->d, NMF_INVALID_SOURCE, "E_FLOW_STRUCTURE: %s", text));
}
/* ---- Reading declarations ---------------------------------------------- */

static bool lane(const nmf_ast_item_t *v, nmf_port_kind_t kind)
{
    return v->kind == NMF_ITEM_PORT && v->as.port.lane == kind;
}
/* The type a port names; NULL for a pulse. */
static const char *port_type(const nmf_ast_item_t *v)
{
    return v->kind == NMF_ITEM_PORT && !v->as.port.pulse ? v->as.port.type.name.text.data : NULL;
}
/* The name a declaration introduces, or NULL when it has none. Besides the
 * names a source declares, a structure keys what elaborated trees add and
 * what a deletion removes. */
static const char *declared(const nmf_ast_item_t *v)
{
    switch (v->kind) {
    case NMF_ITEM_CLOCK_WAVE:
        return v->as.resource.text.data;
    case NMF_ITEM_DELETE:
    case NMF_ITEM_DELETE_REGION:
        return v->as.remove.text.data;
    case NMF_ITEM_GENERATED:
        return v->as.generated.text.data;
    default: {
        const nmf_ast_name_t *name = nmf_ast_item_name(v);
        return name ? name->text.data : NULL;
    }
    }
}
/* The catalog prototype a node names and what qualifies it. */
static const char *prototype_name(const nmf_ast_item_t *v, const char **qualifier)
{
    nmf_ast_type_name_t type = v->as.node.type;
    *qualifier = type.count == 2 ? type.segments[0].text.data : type.count > 2 ? "" : NULL;
    return type.count ? type.segments[type.count - 1].text.data : NULL;
}

/* One end of a connection: a declaration by name, or a port of a node. */
typedef struct endpoint_ref {
    const char *name, *lane;
    const nmf_ast_expr_t *index;
} endpoint_ref_t;

static bool endpoint_ref(const nmf_ast_expr_t *e, endpoint_ref_t *out)
{
    *out = (endpoint_ref_t){0};
    if (nmf_literal_is(e, NMF_VALUE_STRING)) {
        out->name = nmf_literal_text(e, NMF_VALUE_STRING);
        return true;
    }
    if (!e || e->kind != NMF_EXPR_PATH)
        return false;
    out->name = e->as.path.name.text.data;
    for (size_t i = 0; i < e->as.path.count; i++) {
        const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
        if (step->kind != NMF_POSTFIX_PORT)
            return false; /* Calls, members and indices do not name an endpoint. */
        out->lane = step->as.port.lane.text.data;
        out->index = step->as.port.index;
    }
    return out->name != NULL;
}
/* Whether a port index selects the port at `ordinal` or the one called `name`. */
static bool selects(const nmf_ast_expr_t *index, size_t ordinal, const char *name)
{
    uint64_t number;
    return (nmf_literal_unsigned(index, &number) && number == ordinal) ||
           eq(name, nmf_literal_text(index, NMF_VALUE_STRING));
}

/* ---- Roles -------------------------------------------------------------- */

static bool behavior_kind(nmf_role_kind_t k)
{
    return k <= NMF_ROLE_NOP || k == NMF_ROLE_NATIVE;
}
static bool native_kind(nmf_role_kind_t k)
{
    return k == NMF_ROLE_NOP || k == NMF_ROLE_NATIVE;
}

static int role(declaring_t *c, const char *key, nmf_role_kind_t kind, const char *name, int parent,
                int from, int to)
{
    int at;
    c->role_status = located(c, nmf_structure_role(c->s, key, kind, name, parent, from, to,
                                                   &c->order, &at, c->d));
    if (at >= 0)
        c->s->roles[at].site = site(c);
    return at;
}
/* A role whose key is printed. */
static int keyed(declaring_t *c, nmf_buffer_t *key, nmf_role_kind_t kind, const char *name,
                 int parent, int from, int to)
{
    int at = -1;
    if (key->failed)
        c->role_status = NMF_OUT_OF_MEMORY;
    else
        at = role(c, key->data, kind, name, parent, from, to);
    free(key->data);
    return at;
}
/* How many roles of a kind a parent has so far. */
static size_t slots(const nmf_structure_t *s, int parent, nmf_role_kind_t kind)
{
    size_t n = 0;
    for (int i = s->roles[parent].first_child; i >= 0; i = s->roles[i].next_sibling)
        n += s->roles[i].kind == kind;
    return n;
}

static int named_role(declaring_t *c, int parent, const char *tag, const char *name,
                      nmf_role_kind_t kind)
{
    nmf_structure_t *s = c->s;
    nmf_buffer_t b = {0};
    if (native_kind(s->roles[parent].kind) && (kind == NMF_ROLE_IN || kind == NMF_ROLE_OUT))
        nmf_printf(&b, "%s/%s[%zu]", s->roles[parent].key, tag, slots(s, parent, kind));
    else
        nmf_named_role_key(&b, s->roles[parent].key, tag, name);
    return keyed(c, &b, kind, name, parent, -1, -1);
}

/* The one role of a lane that `index` selects by position or by name; -1
 * for none or several. `kinds` has a bit per nmf_role_kind_t. */
static int selected(const nmf_structure_t *s, int parent, unsigned kinds,
                    const nmf_ast_expr_t *index)
{
    int found = -1;
    size_t ordinal = 0;
    for (int i = s->roles[parent].first_child; i >= 0; i = s->roles[i].next_sibling) {
        if (!(kinds >> s->roles[i].kind & 1u) || s->roles[i].unused)
            continue;
        if (selects(index, ordinal++, s->roles[i].name)) {
            if (found >= 0)
                return -1;
            found = i;
        }
    }
    if (!(kinds & ((1u << NMF_ROLE_PIN) | (1u << NMF_ROLE_POUT))))
        return found;
    for (size_t i = 0; i < s->exposed_count; i++) {
        const nmf_exposed_parameter_t *v = &s->exposed[i];
        if (v->graph == parent && (kinds >> s->roles[v->parameter].kind & 1u) &&
            selects(index, ordinal++, v->name)) {
            if (found >= 0)
                return -1;
            found = v->parameter;
        }
    }
    return found;
}

/* ---- Pins a graph links to ---------------------------------------------- */

/* A pin of a node or graph that a data link of its owner reaches: the node
 * by name, the pin by position or name. Such a pin reads the link and not
 * its declaration's default. */
typedef struct linked_pin {
    const char *node;
    const nmf_ast_expr_t *index;
} linked_pin_t;
typedef struct linked_pins {
    linked_pin_t *items;
    size_t count;
} linked_pins_t;

static bool reaches_pin(const nmf_ast_item_t *v, endpoint_ref_t *to)
{
    return v->kind == NMF_ITEM_CONNECT && endpoint_ref(v->as.connect.to, to) && eq(to->lane, "pin");
}
static int by_node(const void *a, const void *b)
{
    return strcmp(((const linked_pin_t *)a)->node, ((const linked_pin_t *)b)->node);
}

/* Whether one of them is the pin at `ordinal` or the one called `name`. */
static bool linked(const linked_pins_t *pins, size_t ordinal, const char *name)
{
    for (size_t i = 0; pins && i < pins->count; i++)
        if (selects(pins->items[i].index, ordinal, name))
            return true;
    return false;
}

static bool linked_by_name(nmf_ast_items_t items, const char *name)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        endpoint_ref_t to;
        if (v->kind == NMF_ITEM_CONNECT && !v->as.connect.delays &&
            endpoint_ref(v->as.connect.to, &to) && !to.lane && eq(to.name, name))
            return true;
    }
    return false;
}

/* The pins the data links among a graph's declarations reach, by node;
 * false when memory runs out. */
static bool linked_pins(nmf_ast_items_t items, const linked_pins_t *reached, linked_pins_t *out)
{
    *out = (linked_pins_t){0};
    endpoint_ref_t to;
    size_t n = 0, ordinal = 0;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        n += reaches_pin(v, &to) || (v->kind == NMF_ITEM_EXPOSE && !v->as.expose.output);
        ordinal += lane(v, NMF_PORT_IN) && !v->as.port.pulse;
    }
    if (!n)
        return true;
    if (!(out->items = malloc(n * sizeof(*out->items))))
        return false;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (reaches_pin(v, &to))
            out->items[out->count++] = (linked_pin_t){to.name, to.index};
        else if (v->kind == NMF_ITEM_EXPOSE && !v->as.expose.output) {
            const char *name = v->as.expose.name.text.data;
            bool wired = linked(reached, ordinal++, name) || linked_by_name(items, name);
            if (wired && endpoint_ref(v->as.expose.parameter, &to) && eq(to.lane, "pin"))
                out->items[out->count++] = (linked_pin_t){to.name, to.index};
        }
    }
    qsort(out->items, out->count, sizeof(*out->items), by_node);
    return true;
}
/* Those of one node. */
static linked_pins_t pins_of(const linked_pins_t *all, const char *node)
{
    if (!all->count)
        return (linked_pins_t){0};
    size_t low = 0, high = all->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (strcmp(all->items[middle].node, node) < 0)
            low = middle + 1;
        else
            high = middle;
    }
    size_t end = low;
    while (end < all->count && !strcmp(all->items[end].node, node))
        end++;
    return (linked_pins_t){all->items + low, end - low};
}

/* The ledger writes expanded node bodies as exact bodies. Drop a connected
 * pin's implicit catalog default before printing could make it explicit. */
static bool ledger_node_defaults(nmf_arena_t *arena, nmf_ast_items_t *body,
                                  const linked_pins_t *pins)
{
    size_t ordinal = 0;
    for (size_t i = 0; i < body->count; i++) {
        const nmf_ast_item_t *v = body->data[i];
        if (!lane(v, NMF_PORT_IN) || v->as.port.pulse)
            continue;
        const size_t index = ordinal++;
        if (!v->as.port.value || v->as.port.given || !linked(pins, index, declared(v)))
            continue;
        nmf_ast_item_t *pin = nmf_arena_alloc(arena, sizeof(*pin));
        if (!pin)
            return false;
        *pin = *v;
        pin->as.port.value = NULL;
        body->data[i] = pin;
    }
    return true;
}

/* A ledger is reopened with no imports. Use quoted GUIDs in its private
 * operation signatures so unrelated source aliases cannot affect replay.
 * Public source operations still go through normal lexical resolution. */
static nmf_ast_type_ref_t ledger_type(nmf_arena_t *arena, nmf_guid_t guid)
{
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%08x-%08x", guid.d1, guid.d2);
    nmf_ast_type_ref_t type = {0};
    if (!b.failed)
        type.name.text = nmf_arena_text(arena, b.data, b.size);
    free(b.data);
    return type;
}

static bool ledger_operation(nmf_arena_t *arena, nmf_ast_item_t *copy)
{
    nmf_ast_function_t *f = &copy->as.operation.function;
    const nmf_operation_function_t *types = &copy->as.operation.types;
    copy->as.operation.operation = ledger_type(arena, copy->as.operation.guid);
    f->result = ledger_type(arena, types->result);
    for (size_t i = 0; i < f->input_count; i++) {
        f->inputs[i] = ledger_type(arena, i ? types->input2 : types->input1);
        if (!f->inputs[i].name.text.data)
            return false;
    }
    return copy->as.operation.operation.name.text.data && f->result.name.text.data;
}

static nmf_status_t ledger_defaults(nmf_arena_t *arena, nmf_ast_items_t input,
                                     const linked_pins_t *reached, nmf_ast_items_t *out,
                                     nmf_diagnostic_t *d)
{
    linked_pins_t inner;
    if (!linked_pins(input, reached, &inner))
        return NMF_OUT_OF_MEMORY;
    out->data = nmf_arena_alloc(arena, input.count * sizeof(*out->data));
    out->count = input.count;
    nmf_status_t status = out->data ? NMF_OK : NMF_OUT_OF_MEMORY;
    size_t ordinal = 0;
    for (size_t i = 0; status == NMF_OK && i < input.count; i++) {
        nmf_ast_item_t *v = input.data[i];
        out->data[i] = v;
        if (lane(v, NMF_PORT_IN) && !v->as.port.pulse) {
            const size_t index = ordinal++;
            /* Expanded block instances are graphs by this point. A printed
             * graph pin would lose the explicit instance value's provenance. */
            if (v->as.port.given && v->as.port.value &&
                (linked(reached, index, declared(v)) || linked_by_name(input, declared(v)))) {
                status = nmf_core_error(d, NMF_INVALID_SOURCE,
                    "E_FLOW_STRUCTURE: a pin with an explicit instance value cannot have a data source");
                if (v->origin)
                    nmf_diagnostic_locate(d, v->origin, v->span);
            }
            continue;
        }
        if (v->kind != NMF_ITEM_GRAPH && v->kind != NMF_ITEM_NODE &&
            v->kind != NMF_ITEM_OPERATION)
            continue;
        const linked_pins_t pins = pins_of(&inner, declared(v));
        if (v->kind == NMF_ITEM_NODE && (!pins.count || !v->as.node.body.count))
            continue;
        nmf_ast_item_t *copy = nmf_arena_alloc(arena, sizeof(*copy));
        if (!copy) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        *copy = *v;
        out->data[i] = copy;
        if (v->kind == NMF_ITEM_OPERATION) {
            if (!ledger_operation(arena, copy))
                status = NMF_OUT_OF_MEMORY;
        } else if (v->kind == NMF_ITEM_GRAPH) {
            status = ledger_defaults(arena, v->as.graph.items, &pins, &copy->as.graph.items, d);
        } else {
            nmf_ast_items_t *body = &copy->as.node.body;
            body->data = nmf_arena_alloc(arena, body->count * sizeof(*body->data));
            if (body->data)
                memcpy(body->data, v->as.node.body.data, body->count * sizeof(*body->data));
            if (!body->data || !ledger_node_defaults(arena, body, &pins))
                status = NMF_OUT_OF_MEMORY;
        }
    }
    free(inner.items);
    return status;
}

nmf_status_t nmf_structure_ledger_defaults(nmf_arena_t *arena, nmf_ast_items_t input,
                                           nmf_ast_items_t *out, nmf_diagnostic_t *d)
{
    return ledger_defaults(arena, input, NULL, out, d);
}
/* ---- Data --------------------------------------------------------------- */

static int data_endpoint(const nmf_structure_t *s, int owner, const nmf_ast_expr_t *v)
{
    endpoint_ref_t ref;
    int found = -1;
    if (!endpoint_ref(v, &ref))
        return -1;
    if (!ref.lane)
        for (size_t i = 0; i < s->exposed_count; i++)
            if (s->exposed[i].graph == owner && eq(s->exposed[i].name, ref.name))
                return s->exposed[i].parameter;
    for (int i = nmf_structure_named(s, owner, ref.name); i >= 0;
         i = nmf_structure_named_next(s, i)) {
        const nmf_role_t *p = &s->roles[i];
        if (p->wire_internal)
            continue;
        int at = -1;
        if (!ref.lane && (p->kind == NMF_ROLE_LOCAL || p->kind == NMF_ROLE_SETTING ||
                          p->kind == NMF_ROLE_PIN || p->kind == NMF_ROLE_POUT ||
                          p->kind == NMF_ROLE_TARGET))
            at = i;
        /* An operation read by its name is its result, its only output. */
        if (!ref.lane && p->kind == NMF_ROLE_OPERATION)
            for (int k = p->first_child; k >= 0; k = s->roles[k].next_sibling)
                if (s->roles[k].kind == NMF_ROLE_POUT)
                    at = k;
        if (ref.lane && (behavior_kind(p->kind) || p->kind == NMF_ROLE_OPERATION)) {
            int k = eq(ref.lane, "pin")      ? NMF_ROLE_PIN
                    : eq(ref.lane, "pout")   ? NMF_ROLE_POUT
                    : eq(ref.lane, "local")  ? NMF_ROLE_LOCAL
                    : eq(ref.lane, "target") ? NMF_ROLE_TARGET
                                             : -1;
            if (k >= 0)
                at = selected(s, i, 1u << k, ref.index);
        }
        if (at >= 0) {
            if (found >= 0)
                return -1;
            found = at;
        }
    }
    return found;
}

static bool target_accepts(const nmf_catalog_t *catalog, nmf_guid_t source, nmf_guid_t target)
{
    nmf_type_info_t a, b;
    if (!catalog->type_info || !catalog->type_info(catalog->user, source, &a) ||
        !catalog->type_info(catalog->user, target, &b) || !a.object_class || !b.object_class)
        return false;
    return a.object_class == b.object_class ||
           (catalog->class_derives &&
            catalog->class_derives(catalog->user, a.object_class, b.object_class));
}

static bool graph_parameter(const nmf_structure_t *s, const nmf_role_t *p)
{
    return p->parent >= 0 && s->roles[p->parent].kind == NMF_ROLE_GRAPH &&
           !s->roles[p->parent].native_rtl;
}

static nmf_status_t wire(declaring_t *c, int owner, int from, int to)
{
    nmf_structure_t *s = c->s;
    if (from < 0 || to < 0 || from == to)
        return fail(c, "unbound/ambiguous data endpoint");
    const nmf_role_t *a = &s->roles[from], *b = &s->roles[to];
    if (!nmf_guid_equal(a->type, b->type)) {
        const nmf_catalog_t *catalog = &s->prototypes.catalog;
        if (!catalog->compatible || !catalog->compatible(catalog->user, a->type, b->type))
            return fail(c, "data connection requires a parameter of the same type or of a "
                           "type derived from it");
        /* Preserve native slot contracts. Authored graph parameters do not
         * acquire a conversion from CK's symmetric compatibility test. */
        if (!c->bound && b->kind != NMF_ROLE_TARGET && graph_parameter(s, a) && graph_parameter(s, b))
            return fail(c, "data connection requires graph parameters of the same type");
    }
    if (!(((b->kind == NMF_ROLE_PIN || b->kind == NMF_ROLE_TARGET) &&
           (a->kind == NMF_ROLE_PIN || a->kind == NMF_ROLE_POUT || a->kind == NMF_ROLE_LOCAL ||
            a->kind == NMF_ROLE_SETTING)) ||
          (a->kind == NMF_ROLE_POUT && (b->kind == NMF_ROLE_LOCAL || b->kind == NMF_ROLE_POUT))))
        return fail(c, "unsupported data source/destination direction");
    /* The locals of a lowered behavior are written from more than one place,
     * all of them made by lowering. */
    bool lowered = (a->kind == NMF_ROLE_LOCAL && a->parent == owner) ||
                   (a->parent >= 0 && s->roles[a->parent].synthesized);
    bool shared = s->roles[owner].native_rtl && b->parent == owner &&
                  b->kind == NMF_ROLE_LOCAL && lowered;
    if (b->kind == NMF_ROLE_POUT && s->roles[b->parent].native_rtl) {
        if (b->parent != owner || a->parent < 0 || s->roles[a->parent].parent != owner ||
            !s->roles[a->parent].synthesized)
            return fail(c, "only the handlers write a behavior's data outputs");
        shared = true;
    }
    /* Outputs write a Local or a graph's output as their nodes run, as
     * many as do so. */
    bool written = (b->kind == NMF_ROLE_LOCAL || b->kind == NMF_ROLE_POUT) && a->kind == NMF_ROLE_POUT;
    if (b->source >= 0 && !shared && !written)
        return fail(c, "parameter has multiple producers or a value plus an explicit source");
    if (s->limits.wires && s->wire_count >= s->limits.wires)
        return fail(c, "data wire limit exceeded");
    return nmf_structure_wire(s, owner, from, to, site(c)) ? NMF_OK : NMF_OUT_OF_MEMORY;
}

static nmf_status_t expose(declaring_t *c, int owner, const nmf_ast_item_t *v)
{
    nmf_structure_t *s = c->s;
    if (s->roles[owner].kind != NMF_ROLE_GRAPH)
        return fail(c, "expose requires a graph with native parameter slots");
    const nmf_ast_expr_t *value = v->as.expose.parameter;
    endpoint_ref_t ref;
    const char *lane_name = v->as.expose.output ? "pout" : "pin";
    if (!endpoint_ref(value, &ref) || !eq(ref.lane, lane_name))
        return fail(c, "expose needs a child slot of the same lane (pin or pout)");
    const int child = nmf_structure_named(s, owner, ref.name);
    if (child < 0 || !behavior_kind(s->roles[child].kind))
        return fail(c, "expose needs a direct child node or graph");
    const nmf_role_kind_t kind = v->as.expose.output ? NMF_ROLE_POUT : NMF_ROLE_PIN;
    const int parameter = selected(s, child, 1u << kind, ref.index);
    if (parameter < 0)
        return fail(c, "exposed parameter is missing or ambiguous");
    const char *name = v->as.expose.name.text.data;
    if (nmf_structure_named(s, owner, name) >= 0)
        return fail(c, "duplicate name in instantiated graph");
    for (size_t i = 0; i < s->exposed_count; i++) {
        const nmf_exposed_parameter_t *other = &s->exposed[i];
        if (other->graph != owner)
            continue;
        if (eq(other->name, name))
            return fail(c, "duplicate name in instantiated graph");
        if (other->parameter == parameter)
            return fail(c, "a graph can expose a parameter only once");
    }
    return nmf_structure_expose(s, owner, parameter, name, site(c)) ? NMF_OK : NMF_OUT_OF_MEMORY;
}

/* The type a declaration names: a declared type by its guid, which
 * elaboration has checked is the host's; any other by the host's name. */
static nmf_status_t typed(const declaring_t *c, const nmf_ast_item_t *v, nmf_guid_t *out)
{
    if (v->as.port.declared) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(v->as.port.declared, &info);
        *out = info.guid;
        return NMF_OK;
    }
    if (v->as.port.host_type.d1 || v->as.port.host_type.d2) {
        *out = v->as.port.host_type;
        return NMF_OK;
    }
    if (nmf_type_named(&c->s->prototypes.catalog, port_type(v), out))
        return NMF_OK;
    return located(c, nmf_core_error(c->d, NMF_INVALID_SOURCE,
                                     "E_FLOW_NATIVE: unknown exact parameter type name"));
}
/* The value of a parameter role, counted against what the structure may hold. */
static nmf_status_t valued(declaring_t *c, int at, const nmf_ast_expr_t *value)
{
    nmf_structure_t *s = c->s;
    nmf_status_t status =
        nmf_value_encode(&s->prototypes.catalog, &s->roles[at], value, NULL, c->d);
    if (status == NMF_OK)
        s->storage += s->roles[at].byte_count;
    return located(c, status);
}

/* A slot of `owner`; `reached` are the pins of it its owner's data links
 * reach. */
static nmf_status_t parameter(declaring_t *c, int owner, const nmf_ast_item_t *v,
                              const linked_pins_t *reached, nmf_ast_items_t items)
{
    nmf_structure_t *s = c->s;
    const nmf_ast_expr_t *value = v->as.port.value;
    bool native = native_kind(s->roles[owner].kind);
    if (!native && (!declared(v) || !declared(v)[0]))
        return fail(c, "graph data declarations require a nonempty name");
    nmf_guid_t type;
    nmf_status_t status = typed(c, v, &type);
    if (status != NMF_OK)
        return status;
    nmf_role_kind_t kind = lane(v, NMF_PORT_TARGET)  ? NMF_ROLE_TARGET
                           : lane(v, NMF_PORT_IN)    ? NMF_ROLE_PIN
                           : lane(v, NMF_PORT_OUT)   ? NMF_ROLE_POUT
                           : lane(v, NMF_PORT_LOCAL) ? NMF_ROLE_LOCAL
                                                     : NMF_ROLE_SETTING;
    if (kind == NMF_ROLE_TARGET && !native) {
        if (slots(s, owner, kind))
            return fail(c, "a graph can declare only one target");
        const nmf_catalog_t *catalog = &s->prototypes.catalog;
        nmf_type_info_t info = {0};
        if (!catalog->type_info || !catalog->type_info(catalog->user, type, &info) ||
            !info.object_class)
            return fail(c, "a graph target requires an object reference type");
    }
    const char *name = declared(v), *tag = kind == NMF_ROLE_TARGET  ? "target"
                                           : kind == NMF_ROLE_PIN   ? "pin"
                                           : kind == NMF_ROLE_POUT  ? "pout"
                                           : kind == NMF_ROLE_LOCAL ? "local"
                                                                    : "setting";
    /* Its place among the owner's pins, when a link may reach it. */
    size_t ordinal = kind == NMF_ROLE_PIN && reached && reached->count ? slots(s, owner, kind) : 0;
    nmf_buffer_t key = {0};
    if (native)
        nmf_printf(&key, "%s/%s[%zu]/%08x-%08x", s->roles[owner].key, tag, slots(s, owner, kind),
                   type.d1, type.d2);
    else
        nmf_typed_role_key(&key, s->roles[owner].key, tag, name, type);
    int at = keyed(c, &key, kind, name, owner, -1, -1);
    if (at < 0)
        return c->role_status;
    s->roles[at].type = type;
    s->roles[at].inline_name = v->inline_name;
    s->roles[at].overridden = v->as.port.overridden;
    s->roles[at].disabled = v->as.port.disabled;
    const char *object_role = v->as.port.role.text.data;
    if (object_role) {
        if (!s->roles[owner].native_rtl || kind != NMF_ROLE_LOCAL ||
            !nmf_guid_equal(type, NMF_GUID_WAVE_SOUND))
            return fail(c, "invalid private clock binding");
        for (int i = nmf_structure_named(s, owner, object_role); i >= 0;
             i = nmf_structure_named_next(s, i))
            if (s->roles[i].kind == NMF_ROLE_CLOCK_WAVE) {
                s->roles[at].from = i;
                s->roles[at].object_value = true;
                return NMF_OK;
            }
        return fail(c, "unbound private clock object");
    }
    /* `local x: T = self;` holds the script's host, which CK gives it. */
    if (kind == NMF_ROLE_LOCAL && value && value->kind == NMF_EXPR_PATH && !value->as.path.base &&
        !value->as.path.count && nmf_text_is(value->as.path.name.text, "self")) {
        s->roles[at].self_ref = true;
        return NMF_OK;
    }
    if (kind != NMF_ROLE_PIN && kind != NMF_ROLE_TARGET)
        return valued(c, at, value);
    /* An incoming link in this graph or its parent replaces the pin's default.
     * A value written for this instance stays. */
    if (value && kind == NMF_ROLE_PIN && !v->as.port.given &&
        (linked(reached, ordinal, name) || (!native && linked_by_name(items, name))))
        return NMF_OK;
    /* `= none` for a pin of no object type leaves it with no source; an
     * object pin's none is the value of none. */
    if (value && value->kind == NMF_EXPR_VALUE && value->as.value->kind == NMF_VALUE_NONE) {
        const nmf_catalog_t *catalog = &s->prototypes.catalog;
        nmf_type_info_t info = {0};
        if (catalog->type_info && catalog->type_info(catalog->user, type, &info) && !info.object_class)
            return NMF_OK;
    }
    if (value) {
        /* Defaults of a direct native region belong to the new node. Its
         * enclosing saved graph has no owned role in the region. */
        int holder = native && s->roles[owner].parent >= 0 ? s->roles[owner].parent : owner;
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s/value", s->roles[at].key);
        /* Default parameter labels derive from the visible node. Only the
         * private role key carries its lexical scope. */
        nmf_buffer_t label = {0};
        const nmf_role_t *node = s->roles + owner;
        if (native && node->inline_name && node->prototype) {
            nmf_guid_t guid = node->prototype->guid;
            nmf_printf(&label, "%s/node:%zu:%s/%08x-%08x%s/value", s->roles[holder].key,
                       strlen(node->inline_name), node->inline_name, guid.d1, guid.d2,
                       s->roles[at].key + strlen(node->key));
        }
        b.failed |= label.failed;
        int local = keyed(c, &b, NMF_ROLE_LOCAL, label.data ? label.data : b.data, holder, -1, -1);
        free(label.data);
        if (local < 0)
            return c->role_status;
        s->roles[local].type = type;
        status = valued(c, local, value);
        return status == NMF_OK ? wire(c, holder, local, at) : status;
    }
    return NMF_OK;
}

/* ---- Nodes of catalog prototypes ---------------------------------------- */

/* Whether a with leaves out the block's slot `name` of a lane. */
static bool left_out(nmf_ast_items_t without, nmf_port_kind_t lane, const char *name)
{
    for (size_t i = 0; name && i < without.count; i++)
        if (!without.data[i]->as.port.pulse && without.data[i]->as.port.lane == lane &&
            nmf_text_is(without.data[i]->as.port.name.text, name))
            return true;
    return false;
}
/* Whether the exact body of a node is what its prototype declares, but for
 * the slots its with leaves out. */
static nmf_status_t native_contract(declaring_t *c, int at, nmf_ast_items_t items, nmf_ast_items_t without)
{
    const nmf_structure_t *s = c->s;
    const nmf_prototype_t *p = s->roles[at].prototype;
    const nmf_catalog_t *catalog = &s->prototypes.catalog;
    /* Inside a lowered behavior a few blocks are used at other types than
     * the catalog writes them with. */
    bool lowered = s->roles[at].synthesized;
    bool inbox = lowered && nmf_guid_equal(p->guid, NMF_INBOX_GUID) && p->version == NMF_INBOX_VERSION;
    size_t targets = 0, ins = 0, outs = 0, pins = 0, pouts = 0, li = 0, si = 0, total = 0;
    written_t node = c->at;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        c->at = written(v, node);
        bool pulse = port_type(v) == NULL;
        nmf_guid_t type;
        nmf_status_t status;
        if (lane(v, NMF_PORT_TARGET)) {
            nmf_guid_t expected;
            int cid = p->compatible_class ? p->compatible_class : NMF_CLASS_BEHAVIORAL_OBJECT;
            if (!(p->flags & NMF_BEHAVIOR_TARGETABLE) || targets++ ||
                !catalog->class_type(catalog->user, cid, &expected))
                return fail(c, "target slot requires a targetable catalog signature");
            if ((status = typed(c, v, &type)) != NMF_OK)
                return status;
            /* A saved node may hold its target at a type derived from the
             * block's class, or one the class derives from. */
            if (!nmf_guid_equal(type, expected) &&
                !(catalog->compatible && catalog->compatible(catalog->user, type, expected)))
                return fail(c, "target parameter type is not related to the block's compatible class");
            continue;
        }
        if (lane(v, NMF_PORT_IN) && pulse) {
            ins++;
            continue;
        }
        if (lane(v, NMF_PORT_OUT) && pulse) {
            outs++;
            continue;
        }
        if (inbox && (lane(v, NMF_PORT_IN) || lane(v, NMF_PORT_OUT))) {
            /* No user-authored exact body can bypass the catalog checks.
             * The compiler repeats a complete ticket group for each wait. */
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
            static const nmf_guid_t group[] = {NMF_GUID_MESSAGE, NMF_INBOX_RECEIVER, NMF_GUID_BOOL};
#pragma pop_macro("NMF_GUID_C")
            const bool input = lane(v, NMF_PORT_IN);
            if ((status = typed(c, v, &type)) != NMF_OK)
                return status;
            bool entity = input && pins % 3 == 1 && nmf_guid_equal(type, NMF_GUID_ENTITY_3D);
            if (!entity && !nmf_guid_equal(type, input ? group[pins % 3] : NMF_GUID_INT))
                return fail(c, "wrong message inbox parameter type");
            pins += input;
            pouts += !input;
            continue;
        }
        const nmf_slot_t *slot = NULL;
        while (lane(v, NMF_PORT_IN) && pins < p->input_parameter_count &&
               left_out(without, NMF_PORT_IN, p->input_parameters[pins].name))
            pins++;
        while (lane(v, NMF_PORT_OUT) && pouts < p->output_parameter_count &&
               left_out(without, NMF_PORT_OUT, p->output_parameters[pouts].name))
            pouts++;
        while ((lane(v, NMF_PORT_LOCAL) || lane(v, NMF_PORT_SETTING)) &&
               total < p->local_count + p->setting_count) {
            bool setting = p->setting_order[total];
            const nmf_slot_t *next = setting ? (si < p->setting_count ? &p->settings[si] : NULL)
                                             : (li < p->local_count ? &p->locals[li] : NULL);
            if (!next || !left_out(without, setting ? NMF_PORT_SETTING : NMF_PORT_LOCAL, next->name))
                break;
            total++;
            si += setting;
            li += !setting;
        }
        if (lane(v, NMF_PORT_IN) && pins < p->input_parameter_count)
            slot = &p->input_parameters[pins++];
        else if (lane(v, NMF_PORT_OUT) && pouts < p->output_parameter_count)
            slot = &p->output_parameters[pouts++];
        else if ((lane(v, NMF_PORT_LOCAL) || lane(v, NMF_PORT_SETTING)) &&
                 total < p->local_count + p->setting_count) {
            bool setting = p->setting_order[total++];
            if (setting != lane(v, NMF_PORT_SETTING))
                return fail(c, "native local/setting declaration order differs from catalog");
            if (setting && si < p->setting_count)
                slot = &p->settings[si++];
            else if (!setting && li < p->local_count)
                slot = &p->locals[li++];
        }
        /* An instance adds parameters after its block's own in a lane the
         * block lets grow; they take the types written for them. */
        uint32_t grows = lane(v, NMF_PORT_IN)    ? NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS |
                                                       NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS
                         : lane(v, NMF_PORT_OUT) ? NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS |
                                                       NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS
                         : lane(v, NMF_PORT_LOCAL) ? NMF_BEHAVIOR_CREATES_LOCALS
                                                   : 0;
        /* So does a slot its block adds for a setting, which the extern
         * block declares instead of the host's prototype. */
        if (!slot && ((p->flags & grows) || v->as.port.conditional)) {
            if ((status = typed(c, v, &type)) != NMF_OK)
                return status;
            continue;
        }
        if (!slot)
            return fail(c, "exact native body differs from catalog parameter signature");
        if ((status = typed(c, v, &type)) != NMF_OK)
            return status;
        bool identity = nmf_guid_equal(p->guid, NMF_BLOCK_IDENTITY);
        bool typed_identity = lowered && identity &&
                              (nmf_guid_equal(type, NMF_GUID_INT) ||
                               nmf_guid_equal(type, NMF_GUID_BOOL) ||
                               nmf_guid_equal(type, NMF_GUID_VECTOR));
        bool typed_switch = lowered && lane(v, NMF_PORT_IN) &&
                            nmf_guid_equal(p->guid, NMF_BLOCK_SWITCH_ON_PARAMETER) &&
                            nmf_guid_equal(slot->type, NMF_GUID_FLOAT) &&
                            nmf_guid_equal(type, NMF_GUID_INT);
        bool typed_time = lowered && nmf_guid_equal(type, NMF_GUID_TIME) &&
                          nmf_guid_equal(slot->type, NMF_GUID_FLOAT) &&
                          (identity || nmf_guid_equal(p->guid, NMF_BLOCK_MINI_CALCULATOR) ||
                           nmf_guid_equal(p->guid, NMF_BLOCK_TEST));
        /* An instance may give a slot of a variable or created lane another type. */
        uint32_t retypes = lane(v, NMF_PORT_IN)    ? NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS |
                                                         NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS
                           : lane(v, NMF_PORT_OUT) ? NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS |
                                                         NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS
                           : lane(v, NMF_PORT_LOCAL) ? NMF_BEHAVIOR_CREATES_LOCALS
                                                     : 0;
        /* A block may give an output a type related to its own, as an
         * editor callback retypes Collection Iterator's Element for the
         * collection it walks. */
        const nmf_catalog_t *types = &c->s->prototypes.catalog;
        bool narrowed = lane(v, NMF_PORT_OUT) && types->compatible &&
                        types->compatible(types->user, type, slot->type);
        if (!nmf_guid_equal(type, slot->type) && !typed_identity && !typed_switch && !typed_time &&
            !narrowed && !(p->flags & retypes))
            return fail(c, "exact native parameter type differs from catalog");
    }
    c->at = node;
    /* The slots the with leaves out after the last it keeps. */
    while (pins < p->input_parameter_count && left_out(without, NMF_PORT_IN, p->input_parameters[pins].name))
        pins++;
    while (pouts < p->output_parameter_count && left_out(without, NMF_PORT_OUT, p->output_parameters[pouts].name))
        pouts++;
    while (total < p->local_count + p->setting_count) {
        bool setting = p->setting_order[total];
        const nmf_slot_t *next = setting ? (si < p->setting_count ? &p->settings[si] : NULL)
                                         : (li < p->local_count ? &p->locals[li] : NULL);
        if (!next || !left_out(without, setting ? NMF_PORT_SETTING : NMF_PORT_LOCAL, next->name))
            break;
        total++;
        si += setting;
        li += !setting;
    }
    if (inbox)
        return pouts > 1 && pins == 3 * (pouts - 1) && ins == 2 * (pouts - 1) && outs == 1
                   ? NMF_OK : fail(c, "incomplete message inbox group");
    /* With no target parameter this native block listens on its owner. */
    bool implicit_wait_owner = nmf_guid_equal(p->guid, NMF_BLOCK_WAIT_MESSAGE) &&
                               p->version == NMF_BLOCK_WAIT_MESSAGE_VERSION;
    /* A node without its target works on its script's owner; one without
     * some of its block's pulses has the rest. */
    bool no_target = false;
    size_t ins_left = 0, outs_left = 0;
    for (size_t i = 0; i < without.count; i++) {
        no_target = no_target || without.data[i]->as.port.lane == NMF_PORT_TARGET;
        ins_left += without.data[i]->as.port.pulse && without.data[i]->as.port.lane == NMF_PORT_IN;
        outs_left += without.data[i]->as.port.pulse && without.data[i]->as.port.lane == NMF_PORT_OUT;
    }
    ins += ins_left;
    outs += outs_left;
    size_t required_targets = (p->flags & NMF_BEHAVIOR_TARGETABLE) && !no_target ? 1 : 0;
    /* Pulses past the block's own are ones an instance adds to a lane that grows. */
    bool more_ins = ins > p->input_count &&
                    (p->flags & (NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_CREATES_INPUTS));
    bool more_outs = outs > p->output_count &&
                     (p->flags & (NMF_BEHAVIOR_VARIABLE_OUTPUTS | NMF_BEHAVIOR_CREATES_OUTPUTS));
    return (targets == required_targets || (implicit_wait_owner && !targets)) &&
                   (ins == p->input_count || more_ins) && (outs == p->output_count || more_outs) &&
                   pins == p->input_parameter_count && pouts == p->output_parameter_count &&
                   li == p->local_count && si == p->setting_count
               ? NMF_OK
               : fail(c, "exact native body omits catalog ports or storage");
}

/* ---- Parameter operations ----------------------------------------------- */

/* An operation of a graph, and the parameters the host makes with it in the
 * original's order and with its names: two inputs and the output, of the
 * types of its function. An input the function does not take is of None's
 * type, and no link selects it. */
static int make_operation(declaring_t *c, int owner, nmf_buffer_t *key, const char *name,
                          nmf_guid_t guid, const nmf_operation_function_t *f)
{
    nmf_structure_t *s = c->s;
    int at = keyed(c, key, NMF_ROLE_OPERATION, name, owner, -1, -1);
    if (at < 0)
        return -1;
    s->roles[at].operation = guid;
    s->roles[at].function = *f;
    const nmf_guid_t types[] = {f->input1, f->input2, f->result};
    static const char *const names[] = {"Pin 0", "Pin 1", "Pout 0"};
    for (size_t i = 0; i < 3; i++) {
        nmf_buffer_t key = {0};
        nmf_printf(&key, "%s/%s[%zu]/%08x-%08x", s->roles[at].key, i < 2 ? "pin" : "pout",
                   i < 2 ? i : 0, types[i].d1, types[i].d2);
        int port = keyed(c, &key, i < 2 ? NMF_ROLE_PIN : NMF_ROLE_POUT, names[i], at, -1, -1);
        if (port < 0)
            return -1;
        s->roles[port].type = types[i];
        s->roles[port].owned = true;
        s->roles[port].unused = i < 2 && nmf_guid_equal(types[i], NMF_GUID_NONE);
    }
    return at;
}

static bool ledger_guid(nmf_ast_type_ref_t type, nmf_guid_t *out)
{
    nmf_ast_value_t value = {.kind = NMF_VALUE_GUID, .as.text = type.name.text};
    return !type.qualifier.text.data && type.name.quoted && value.as.text.size == 17 &&
           value.as.text.data[8] == '-' && nmf_ast_guid(&value, out) && (out->d1 || out->d2);
}

static bool replay_signature(const nmf_catalog_t *host, const nmf_ast_item_t *v,
                             nmf_guid_t *guid, nmf_operation_function_t *types)
{
    const nmf_ast_function_t *f = &v->as.operation.function;
    types->input1 = types->input2 = NMF_GUID_NONE;
    if (!ledger_guid(v->as.operation.operation, guid) || !ledger_guid(f->result, &types->result))
        return false;
    for (size_t i = 0; i < f->input_count; i++) {
        nmf_guid_t *type = i ? &types->input2 : &types->input1;
        if (!ledger_guid(f->inputs[i], type) || nmf_guid_equal(*type, NMF_GUID_NONE))
            return false;
    }
    return nmf_contract_operation_resolves(host, *guid, types);
}

static int operation(declaring_t *c, int owner, const nmf_ast_item_t *v, const char *name)
{
    nmf_guid_t guid = v->as.operation.guid;
    nmf_operation_function_t types = v->as.operation.types;
    if (!guid.d1 && !guid.d2 &&
        (c->s->standalone || !replay_signature(&c->s->prototypes.catalog, v, &guid, &types))) {
        c->role_status = fail(c, "invalid or unavailable saved operation signature");
        return -1;
    }
    nmf_buffer_t key = {0};
    nmf_printf(&key, "%s/operation:%zu:%s/%08x-%08x", c->s->roles[owner].key, strlen(name), name,
               guid.d1, guid.d2);
    return make_operation(c, owner, &key, name, guid, &types);
}

/* ---- Lazy scalar expressions -------------------------------------------- */

enum { WIRE_DEPTH = 128 };

static nmf_status_t defer_endpoint(declaring_t *c, int owner, int local, bool reads,
                                   const nmf_ast_expr_t *path)
{
    if (c->remote_count == c->remote_capacity) {
        size_t n = c->remote_capacity ? 2 * c->remote_capacity : 8;
        pending_remote_t *grown = realloc(c->remotes, n * sizeof(*grown));
        if (!grown)
            return NMF_OUT_OF_MEMORY;
        c->remotes = grown;
        c->remote_capacity = n;
    }
    c->remotes[c->remote_count++] =
        (pending_remote_t){owner, local, reads, c->s->wire_count, path, c->at};
    return NMF_OK;
}

/* A lazy operand can refer to a declaration whose owner has not yet
 * allocated its roles. Its type is known independently of that order.
 * Attach its actual source to the consuming pin in resolve_remotes. */
typedef struct wire_operand {
    int role;
    const nmf_ast_expr_t *path;
    nmf_guid_t type;
} wire_operand_t;

static wire_operand_t operand(nmf_structure_t *s, int role)
{
    return (wire_operand_t){.role = role, .type = role < 0 ? NMF_GUID_NONE : s->roles[role].type};
}

static bool present(wire_operand_t a)
{
    return a.path || a.role >= 0;
}

static nmf_status_t attach_operand(declaring_t *c, int owner, wire_operand_t a, int pin)
{
    return a.path ? defer_endpoint(c, owner, pin, true, a.path) : wire(c, owner, a.role, pin);
}

typedef struct wire_binding {
    const char *name;
    const nmf_ast_item_t *item;
    wire_operand_t result;
    bool building;
    size_t parts;
} wire_binding_t;

static int by_wire_name(const void *a, const void *b)
{
    return strcmp(((const wire_binding_t *)a)->name, ((const wire_binding_t *)b)->name);
}

static wire_binding_t *find_wire(wire_binding_t *bindings, size_t count, const nmf_ast_expr_t *expr)
{
    endpoint_ref_t ref;
    return count && !(expr->kind == NMF_EXPR_PATH && expr->as.path.bound_slot) &&
                   endpoint_ref(expr, &ref) && !ref.lane
               ? bsearch(&(wire_binding_t){.name = ref.name}, bindings, count,
                         sizeof(*bindings), by_wire_name)
               : NULL;
}

static wire_operand_t wire_error(declaring_t *c, const char *detail)
{
    c->role_status = fail(c, detail);
    return (wire_operand_t){.role = -1};
}

static bool scalar_wire_type(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_GUID_INT) || nmf_guid_equal(type, NMF_GUID_BOOL);
}

static wire_operand_t wire_operation_guid(declaring_t *c, int owner, wire_binding_t *binding, nmf_guid_t guid,
                                          wire_operand_t left, wire_operand_t right, nmf_guid_t result)
{
    nmf_structure_t *s = c->s;
    nmf_operation_function_t signature = {.input1 = left.type,
                                          .input2 = right.type,
                                          .result = result};
    if (!nmf_contract_operation_function(&s->prototypes.catalog, guid, &signature, NULL))
        return wire_error(c, "wire requires an exact scalar operation signature in the host catalog");
    nmf_buffer_t key = {0};
    nmf_named_role_key(&key, s->roles[owner].key, "wire", binding->name);
    nmf_printf(&key, "/operation/%zu/%08x-%08x", binding->parts++, guid.d1, guid.d2);
    int operation = make_operation(c, owner, &key, NULL, guid, &signature);
    if (operation < 0)
        return (wire_operand_t){.role = -1};
    s->roles[operation].wire_internal = true;
    int pin = s->roles[operation].first_child;
    c->role_status = attach_operand(c, owner, left, pin);
    if (c->role_status == NMF_OK && present(right))
        c->role_status = attach_operand(c, owner, right, s->roles[pin].next_sibling);
    return operand(s, c->role_status == NMF_OK ? s->roles[operation].last_child : -1);
}

static wire_operand_t wire_operation(declaring_t *c, int owner, wire_binding_t *binding, nmf_operator_t op,
                                     wire_operand_t left, wire_operand_t right, nmf_guid_t result)
{
    return wire_operation_guid(c, owner, binding, nmf_wire_operators[op].guid, left, right, result);
}

static wire_operand_t wire_remainder(declaring_t *c, int owner, wire_binding_t *binding,
                                     wire_operand_t left, wire_operand_t right)
{
    /* The native Modulo does not have the language's sign rule. As in the
     * checked behavior backend, use a - (a / b) * b. Only the result is named. */
    wire_operand_t quotient = wire_operation(c, owner, binding, NMF_OP_DIV, left, right, NMF_GUID_INT);
    if (!present(quotient))
        return (wire_operand_t){.role = -1};
    wire_operand_t product = wire_operation(c, owner, binding, NMF_OP_MUL, quotient, right, NMF_GUID_INT);
    if (!present(product))
        return (wire_operand_t){.role = -1};
    wire_operand_t result = wire_operation(c, owner, binding, NMF_OP_SUB, left, product, NMF_GUID_INT);
    if (present(result))
        c->s->roles[c->s->roles[result.role].parent].wire_quotient = quotient.role;
    return result;
}

static wire_operand_t wire_result(declaring_t *, int owner, wire_binding_t *, size_t count,
                                  wire_binding_t *, unsigned depth);

static wire_operand_t wire_value(declaring_t *c, int owner, wire_binding_t *bindings, size_t count,
                                 wire_binding_t *binding, const nmf_ast_expr_t *expr, unsigned depth)
{
    nmf_structure_t *s = c->s;
    if (depth > WIRE_DEPTH)
        return wire_error(c, "wire expression or alias chain is nested too deeply");
    c->at.span = expr->span;
    wire_binding_t *other = find_wire(bindings, count, expr);
    if (other)
        return wire_result(c, owner, bindings, count, other, depth + 1);
    int32_t word;
    nmf_type_t scalar = nmf_scalar_literal(expr, &word);
    if (scalar == NMF_TYPE_INT || scalar == NMF_TYPE_BOOL) {
        nmf_buffer_t key = {0};
        nmf_named_role_key(&key, s->roles[owner].key, "wire", binding->name);
        nmf_guid_t type = scalar == NMF_TYPE_INT ? NMF_GUID_INT : NMF_GUID_BOOL;
        nmf_printf(&key, "/literal/%zu/%08x-%08x", binding->parts++, type.d1, type.d2);
        int at = keyed(c, &key, NMF_ROLE_LOCAL, NMF_WIRE_LITERAL_NAME, owner, -1, -1);
        if (at < 0)
            return (wire_operand_t){.role = -1};
        s->roles[at].type = type;
        s->roles[at].wire_internal = true;
        c->role_status = valued(c, at, expr);
        if (c->role_status == NMF_OK && s->limits.storage && s->storage > s->limits.storage)
            return wire_error(c, "region storage exceeds 16 MiB");
        return operand(s, c->role_status == NMF_OK ? at : -1);
    }
    if (expr->kind == NMF_EXPR_PATH) {
        if (expr->as.path.bound_slot) {
            nmf_ast_type_ref_t type = expr->as.path.bound_slot->as.port.type;
            const nmf_word_t *word = nmf_word_of_name(type.name.text.data);
            if (!word || !scalar_wire_type(word->guid))
                return wire_error(c, "wire requires an int or bool position");
            return (wire_operand_t){.role = -1, .path = expr, .type = word->guid};
        }
        int at = data_endpoint(s, owner, expr);
        if (at >= 0 && scalar_wire_type(s->roles[at].type))
            return operand(s, at);
        return wire_error(c, "wire needs an unambiguous int or bool data endpoint");
    }

    if (expr->kind == NMF_EXPR_UNARY && expr->as.unary.op == '+') {
        wire_operand_t value = wire_value(c, owner, bindings, count, binding, expr->as.unary.operand, depth + 1);
        if (!present(value) || nmf_guid_equal(value.type, NMF_GUID_INT))
            return value;
        c->at.span = expr->span;
        return wire_error(c, "wire unary '+' takes an int operand");
    }

    if (expr->kind == NMF_EXPR_CONDITIONAL) {
        wire_operand_t condition = wire_value(c, owner, bindings, count, binding,
                                              expr->as.conditional.condition, depth + 1);
        if (!present(condition))
            return (wire_operand_t){.role = -1};
        if (!nmf_guid_equal(condition.type, NMF_GUID_BOOL))
            return wire_error(c, "wire conditional selection requires a bool condition");
        wire_operand_t yes = wire_value(c, owner, bindings, count, binding, expr->as.conditional.then, depth + 1);
        if (!present(yes))
            return (wire_operand_t){.role = -1};
        wire_operand_t no = wire_value(c, owner, bindings, count, binding, expr->as.conditional.otherwise, depth + 1);
        if (!present(no))
            return (wire_operand_t){.role = -1};
        c->at.span = expr->span;
        nmf_guid_t type = yes.type;
        if (!nmf_guid_equal(type, no.type))
            return wire_error(c, "wire conditional alternatives must have the same scalar type");
        const nmf_operation_function_t select = {.input1 = NMF_GUID_BOOL, .input2 = type, .result = type};
        if (!nmf_contract_operation_function(&s->prototypes.catalog, NMF_WIRE_SELECT, &select, NULL))
            return wire_error(c, "wire conditional selection requires the libnmo-wire-v1 profile");
        wire_operand_t choices = wire_operation_guid(c, owner, binding, NMF_WIRE_CHOICES, yes, no, type);
        if (!present(choices))
            return choices;
        return wire_operation_guid(c, owner, binding, NMF_WIRE_SELECT, condition, choices, type);
    }

    bool unary = expr->kind == NMF_EXPR_UNARY;
    const char unary_symbol[] = {unary ? expr->as.unary.op : '\0', '\0'};
    const char *symbol = expr->kind == NMF_EXPR_BINARY ? expr->as.binary.op : unary_symbol;
    const size_t operators = sizeof(nmf_wire_operators) / sizeof(*nmf_wire_operators);
    size_t index = 0;
    for (; index < operators; index++)
        if (nmf_wire_operators[index].unary == unary && eq(symbol, nmf_wire_operators[index].symbol))
            break;
    if (index == operators)
        return wire_error(c, "wire expressions use scalar values, comparisons, boolean logic and "
                             "int arithmetic (+, -, *, /, %)");
    nmf_operator_t op = (nmf_operator_t)index;

    wire_operand_t left = wire_value(c, owner, bindings, count, binding,
                                     unary ? expr->as.unary.operand : expr->as.binary.left, depth + 1);
    if (!present(left))
        return (wire_operand_t){.role = -1};
    wire_operand_t right = operand(s, -1);
    if (!unary) {
        right = wire_value(c, owner, bindings, count, binding, expr->as.binary.right, depth + 1);
        if (!present(right))
            return (wire_operand_t){.role = -1};
    }
    c->at.span = expr->span;
    nmf_guid_t type = left.type;
    bool arithmetic = op <= NMF_OP_MOD || op == NMF_OP_NEGATE;
    if (!unary && !nmf_guid_equal(type, right.type))
        return wire_error(c, "wire operands must have the same scalar type");
    if ((arithmetic || (op >= NMF_OP_LT && op <= NMF_OP_GE)) &&
        !nmf_guid_equal(type, NMF_GUID_INT))
        return wire_error(c, "wire arithmetic and ordering take int operands");
    if ((op == NMF_OP_NOT || op == NMF_OP_AND || op == NMF_OP_OR) &&
        !nmf_guid_equal(type, NMF_GUID_BOOL))
        return wire_error(c, "wire logical operators take bool operands");
    if (op == NMF_OP_MOD)
        return wire_remainder(c, owner, binding, left, right);
    return wire_operation(c, owner, binding, op, left, right,
                          arithmetic ? NMF_GUID_INT : NMF_GUID_BOOL);
}

static wire_operand_t wire_result(declaring_t *c, int owner, wire_binding_t *bindings, size_t count,
                                  wire_binding_t *binding, unsigned depth)
{
    if (present(binding->result))
        return binding->result;
    if (binding->building)
        return wire_error(c, "cyclic wire dependency");
    const nmf_ast_item_t *v = binding->item;
    written_t caller = c->at;
    c->at = written(v, caller);
    nmf_ast_type_ref_t type = v->as.wire.type;
    nmf_guid_t expected = NMF_GUID_NONE;
    if (!type.qualifier.text.data && nmf_text_is(type.name.text, "int"))
        expected = NMF_GUID_INT;
    else if (!type.qualifier.text.data && nmf_text_is(type.name.text, "bool"))
        expected = NMF_GUID_BOOL;
    if (!scalar_wire_type(expected))
        return wire_error(c, "wire type must be int or bool");
    binding->building = true;
    wire_operand_t result = wire_value(c, owner, bindings, count, binding, v->as.wire.value, depth);
    binding->building = false;
    if (present(result) && !nmf_guid_equal(result.type, expected))
        return wire_error(c, "wire result does not match its declared type");
    if (result.role >= 0)
        c->s->roles[result.role].wire_read = true;
    c->at = caller;
    return binding->result = result;
}

typedef struct wire_fact {
    uint8_t mark; /* 0 before visiting, 1 on the path, 2 after checking. */
    nmf_interval_t range;
} wire_fact_t;

static const char *wire_dependency(const nmf_structure_t *, int, wire_fact_t *, unsigned,
                                    nmf_build_site_t *);

static const char *wire_remainder_range(const nmf_structure_t *s, const nmf_role_t *op,
                                        wire_fact_t *facts, unsigned depth, nmf_interval_t *range,
                                        nmf_build_site_t *site)
{
    const nmf_role_t *division = &s->roles[s->roles[op->wire_quotient].parent];
    int left = division->first_child, right = s->roles[left].next_sibling;
    const char *error = wire_dependency(s, left, facts, depth + 1, site);
    if (!error)
        error = wire_dependency(s, right, facts, depth + 1, site);
    if (error)
        return error;

    nmf_remainder_status_t bounds = nmf_remainder_bounds(facts[left].range, facts[right].range, range);
    if (bounds != NMF_REMAINDER_SAFE) {
        *site = op->site;
        return bounds == NMF_REMAINDER_ZERO ? "wire remainder divisor can be zero"
                                            : "wire remainder quotient can overflow int32";
    }
    return NULL;
}

/* A containing graph may connect an input to a narrower expression, so prove
 * purity and arithmetic safety over the pull dependencies of the full graph. */
static const char *wire_dependency(const nmf_structure_t *s, int at, wire_fact_t *facts,
                                    unsigned depth, nmf_build_site_t *site)
{
    wire_fact_t *fact = &facts[at];
    if (fact->mark == 2)
        return NULL;
    if (fact->mark == 1)
        return "cyclic wire dependency";
    if (depth > WIRE_DEPTH)
        return "wire dependency chain is nested too deeply";
    fact->mark = 1;
    const nmf_role_t *v = &s->roles[at];
    bool integer = nmf_guid_equal(v->type, NMF_GUID_INT);
    fact->range = integer ? (nmf_interval_t){INT32_MIN, INT32_MAX, false}
                          : (nmf_interval_t){0, 1, false};
    if (v->kind == NMF_ROLE_PIN) {
        if (v->source < 0) {
            /* The other script is allocated separately. Its declared local
             * is a storage root, never a promise about the current value. */
            for (size_t i = 0; i < s->remote_count; ++i) {
                const nmf_remote_t *r = &s->remotes[i];
                if (r->role == at && r->reads && r->local_source) {
                    fact->mark = 2;
                    return NULL;
                }
            }
            return "wire reads an input without a bound source";
        }
        const char *error = wire_dependency(s, v->source, facts, depth + 1, site);
        if (error)
            return error;
        fact->range = facts[v->source].range;
    } else if (v->kind == NMF_ROLE_POUT && s->roles[v->parent].kind == NMF_ROLE_OPERATION) {
        const nmf_role_t *op = &s->roles[v->parent];
        if (!op->wire_internal)
            return "wire reads an operation whose lazy evaluation is not verified";
        if (op->wire_quotient >= 0) {
            const char *error = wire_remainder_range(s, op, facts, depth, &fact->range, site);
            if (!error)
                fact->mark = 2;
            return error;
        }
        nmf_interval_t operands[2] = {0};
        size_t count = 0;
        for (int child = op->first_child; child >= 0; child = s->roles[child].next_sibling) {
            if (s->roles[child].kind != NMF_ROLE_PIN || s->roles[child].unused)
                continue;
            const char *error = wire_dependency(s, child, facts, depth + 1, site);
            if (error)
                return error;
            operands[count++] = facts[child].range;
        }
        if (nmf_guid_equal(op->operation, NMF_WIRE_CHOICES)) {
            int32_t low = operands[0].low < operands[1].low ? operands[0].low : operands[1].low;
            int32_t high = operands[0].high > operands[1].high ? operands[0].high : operands[1].high;
            fact->range = (nmf_interval_t){low, high, low == high};
        } else if (nmf_guid_equal(op->operation, NMF_WIRE_SELECT)) {
            fact->range = operands[1];
        } else if (integer) {
            const size_t operators = sizeof(nmf_wire_operators) / sizeof(*nmf_wire_operators);
            size_t opcode = 0;
            for (; opcode < operators; opcode++)
                if (nmf_guid_equal(op->operation, nmf_wire_operators[opcode].guid))
                    break;
            if (opcode == operators)
                return "wire reads an operation whose lazy evaluation is not verified";
            int64_t low, high;
            if (!nmf_integer_bounds((nmf_operator_t)opcode, operands[0], operands[1], &low, &high)) {
                *site = op->site;
                return "wire division can divide by zero";
            }
            if (low < INT32_MIN || high > INT32_MAX) {
                *site = op->site;
                return "wire arithmetic can overflow int32";
            }
            fact->range = (nmf_interval_t){(int32_t)low, (int32_t)high, low == high};
        }
    } else if (integer && v->kind == NMF_ROLE_LOCAL && v->wire_internal) {
        /* Only literals allocated by a wire are immutable. User slots may
         * change after construction, regardless of their saved defaults. */
        int32_t word;
        memcpy(&word, v->bytes, sizeof(word));
        fact->range = (nmf_interval_t){word, word, true};
    }
    fact->mark = 2;
    return NULL;
}

static nmf_status_t check_wire_dependencies(nmf_structure_t *s, nmf_diagnostic_t *d)
{
    wire_fact_t *facts = NULL;
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *v = &s->roles[i];
        if (!v->wire_read)
            continue;
        if (!facts && !(facts = calloc(s->count, sizeof(*facts))))
            return NMF_OUT_OF_MEMORY;
        nmf_build_site_t site = v->site;
        const char *error = wire_dependency(s, (int)i, facts, 0, &site);
        if (error) {
            status = nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_STRUCTURE: %s", error);
            nmf_structure_locate(s, d, site);
            break;
        }
    }
    free(facts);
    return status;
}

/* ---- Pulses ------------------------------------------------------------- */

bool nmf_build_linked_pulse(nmf_ast_items_t items, const char *name)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_CONNECT)
            continue;
        endpoint_ref_t ref;
        if ((endpoint_ref(v->as.connect.from, &ref) && !ref.lane && eq(ref.name, name)) ||
            (endpoint_ref(v->as.connect.to, &ref) && !ref.lane && eq(ref.name, name)))
            return true;
    }
    return false;
}

static nmf_status_t pulse(declaring_t *c, int owner, const char *name, nmf_ast_items_t items)
{
    nmf_structure_t *s = c->s;
    if (s->roles[owner].kind != NMF_ROLE_GRAPH)
        return fail(c, "internal pulses require a structural graph");
    if (!nmf_build_linked_pulse(items, name))
        return NMF_OK;

    const nmf_prototype_t *p = nmf_prototypes_can_lookup(&s->prototypes)
                                   ? nmf_prototypes_lookup(&s->prototypes, NMF_BLOCK_NOP)
                                   : nmf_prototypes_find(&s->prototypes, "Nop");
    if (!p || !nmf_guid_equal(p->guid, NMF_BLOCK_NOP) || (p->flags & NMF_BEHAVIOR_TARGETABLE) ||
        p->input_count != 1 || p->output_count != 1 || p->input_parameter_count ||
        p->output_parameter_count || p->local_count || p->setting_count)
        return fail(c, "an internal pulse requires the catalog's one-input, one-output Nop");

    int at = named_role(c, owner, "pulse", name, NMF_ROLE_NOP);
    if (at < 0)
        return c->role_status;
    s->roles[at].prototype = p;
    s->roles[at].internal_pulse = true;
    if (named_role(c, at, "input", p->inputs[0], NMF_ROLE_IN) < 0 ||
        named_role(c, at, "output", p->outputs[0], NMF_ROLE_OUT) < 0)
        return c->role_status;
    return NMF_OK;
}

static int endpoint(const nmf_structure_t *s, int owner, const nmf_ast_expr_t *v, bool from)
{
    endpoint_ref_t ref;
    if (!endpoint_ref(v, &ref))
        return -1;
    int found = -1;
    nmf_role_kind_t child_kind = from ? NMF_ROLE_OUT : NMF_ROLE_IN;
    for (int i = nmf_structure_named(s, owner, ref.name); i >= 0;
         i = nmf_structure_named_next(s, i)) {
        const nmf_role_t *p = &s->roles[i];
        int at;
        if (!ref.lane && p->kind == (from ? NMF_ROLE_IN : NMF_ROLE_OUT)) {
            at = i;
        } else if (!ref.lane && p->internal_pulse) {
            at = p->first_child;
            while (at >= 0 && s->roles[at].kind != child_kind)
                at = s->roles[at].next_sibling;
        } else if (!p->internal_pulse && behavior_kind(p->kind) &&
                   eq(ref.lane, from ? "out" : "in")) {
            at = selected(s, i, 1u << child_kind, ref.index);
        } else
            continue;
        if (at < 0 || found >= 0)
            return -1;
        found = at;
    }
    return found;
}
static int16_t link_delay(const nmf_ast_value_t *delays, const char *field)
{
    const nmf_ast_value_t *v = nmf_ast_record_field(delays, field);
    return v->kind == NMF_VALUE_SIGNED ? (int16_t)v->as.signed_integer
                                      : (int16_t)v->as.unsigned_integer;
}

static int add_link(declaring_t *c, int parent, int from, int to, const nmf_ast_item_t *v)
{
    const nmf_structure_t *s = c->s;
    if (from < 0 || to < 0) {
        c->role_status = fail(c, "control endpoint is unbound, ambiguous or has the wrong direction");
        return -1;
    }
    nmf_buffer_t b = {0};
    const nmf_ast_value_t *delays = v->as.connect.delays;
    if (v->as.connect.name.text.size)
        nmf_named_role_key(&b, s->roles[parent].key, "named-link", v->as.connect.name.text.data);
    else
        nmf_printf(&b, "%s/link:%zu:%s>%zu:%s", s->roles[parent].key, strlen(s->roles[from].key),
                   s->roles[from].key, strlen(s->roles[to].key), s->roles[to].key);
    if (!v->as.connect.name.text.size && v->as.connect.visits)
        nmf_printf(&b, "/visits:%d", v->as.connect.visits);
    int at = keyed(c, &b, NMF_ROLE_LINK, NULL, parent, from, to);
    if (at >= 0 && v->as.connect.visits)
        c->s->roles[at].current_delay = c->s->roles[at].initial_delay = v->as.connect.visits;
    if (at >= 0 && delays) {
        c->s->roles[at].current_delay = link_delay(delays, "current_delay");
        c->s->roles[at].initial_delay = link_delay(delays, "initial_delay");
        c->s->roles[at].loops = nmf_ast_record_field(delays, "loops") != NULL;
    }
    if (at >= 0 && v->as.connect.loops) {
        c->s->roles[at].loops = true;
        c->s->roles[at].loop_trips = v->as.connect.trips;
    }
    return at;
}

/* ---- Graphs ------------------------------------------------------------- */

static nmf_status_t graph(declaring_t *c, int owner, nmf_ast_items_t items, unsigned depth,
                          const linked_pins_t *reached);

/* A value kept as one word as it is: no members, no class, no manager. */
static bool plain_word(const nmf_type_info_t *t)
{
    return t->size == 4 && !(t->flags & (NMF_TYPE_VARIABLE_SIZE | NMF_TYPE_ENUM | NMF_TYPE_FLAGS |
                                         NMF_TYPE_STRUCT)) &&
           !t->object_class && !t->saved_by.d1 && !t->saved_by.d2;
}

/* A behavior becomes the declarations of an ordinary graph. */
static nmf_status_t behavior(declaring_t *c, int owner, nmf_ast_items_t items, unsigned depth,
                             const linked_pins_t *reached)
{
    nmf_structure_t *s = c->s;
    const nmf_catalog_t *catalog = &s->prototypes.catalog;
    if (s->roles[owner].kind != NMF_ROLE_GRAPH)
        return fail(c, "a handler requires a graph");
    nmf_type_info_t integer = {0}, boolean = {0};
    if (!catalog->type_info(catalog->user, NMF_GUID_INT, &integer) ||
        !catalog->type_info(catalog->user, NMF_GUID_BOOL, &boolean) || !plain_word(&integer) ||
        !plain_word(&boolean))
        return nmf_core_error(
            c->d, NMF_UNSUPPORTED,
            "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires fixed int/bool Locals");
    nmf_arena_t arena = {0};
    nmf_ast_items_t lowered;
    nmf_behavior_t *model = NULL;
    unsigned transition_limit = 0;
    const nmf_source_t *source = nmf_ast_items_origin(items, c->at.source);
    nmf_status_t status = located(c, nmf_native_rtl_lower(&s->prototypes, c->objects,
                                                         items, source, &arena, &lowered,
                                                         &transition_limit, &model, c->d));
    if (status == NMF_OK) {
        if (transition_limit)
            s->roles[owner].transition_limit = transition_limit;
        s->roles[owner].native_rtl = true;
        s->features |= nmf_native_features(model);
        status = graph(c, owner, lowered, depth, reached);
        if (status == NMF_OK)
            status = nmf_structure_handler_pulses(s, owner, model, c->d);
    }
    nmf_behavior_destroy(model);
    nmf_arena_release(&arena);
    return status;
}

static nmf_status_t connect(declaring_t *c, int owner, const nmf_ast_item_t *v,
                            wire_binding_t *bindings, size_t count)
{
    nmf_structure_t *s = c->s;
    const nmf_ast_expr_t *from = v->as.connect.from, *to = v->as.connect.to;
    if (v->as.connect.remote_from || v->as.connect.remote_to) {
        bool reads = v->as.connect.remote_from;
        int local = data_endpoint(s, owner, reads ? to : from);
        if (local < 0)
            return fail(c, "unbound/ambiguous data endpoint");
        if (reads && s->roles[local].overridden)
            return fail(c, "a slot overridden by 'with' cannot have an explicit data source");
        return defer_endpoint(c, owner, local, reads, reads ? from : to);
    }
    if (find_wire(bindings, count, to))
        return fail(c, "a wire is read-only");
    const wire_binding_t *source = find_wire(bindings, count, from);
    if (source) {
        int target = data_endpoint(s, owner, to);
        if (v->as.connect.delays || target < 0 || s->roles[target].kind != NMF_ROLE_PIN)
            return fail(c, "a wire can only feed a data input");
        if (s->roles[target].overridden)
            return fail(c, "a slot overridden by 'with' cannot have an explicit data source");
        return attach_operand(c, owner, source->result, target);
    }
    int a = endpoint(s, owner, from, true), b = endpoint(s, owner, to, false);
    if (v->as.connect.delays && s->roles[owner].kind != NMF_ROLE_GRAPH)
        return fail(c, "named pulse links require a graph with structural roles");
    if (v->as.connect.delays || (a >= 0 && b >= 0))
        return add_link(c, owner, a, b, v) < 0 ? c->role_status : NMF_OK;
    int target = data_endpoint(s, owner, to);
    if (target >= 0 && s->roles[target].overridden)
        return fail(c, "a slot overridden by 'with' cannot have an explicit data source");
    return wire(c, owner, data_endpoint(s, owner, from), target);
}

static nmf_status_t connections(declaring_t *c, int owner, nmf_ast_items_t items,
                                written_t enclosing)
{
    size_t count = 0;
    for (size_t i = 0; i < items.count; i++)
        count += items.data[i]->kind == NMF_ITEM_WIRE;
    wire_binding_t *bindings = count ? calloc(count, sizeof(*bindings)) : NULL;
    if (count && !bindings)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = NMF_OK;
    for (size_t i = 0, at = 0; count && i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_WIRE)
            continue;
        c->at = written(v, enclosing);
        if (native_kind(c->s->roles[owner].kind)) {
            status = fail(c, "wires require a graph with native parameter operations");
            break;
        }
        bindings[at++] = (wire_binding_t){.name = declared(v), .item = v, .result.role = -1};
    }
    if (status == NMF_OK && count) {
        qsort(bindings, count, sizeof(*bindings), by_wire_name);
        for (size_t i = 0; i < count; i++) {
            wire_binding_t *b = &bindings[i];
            if ((i && eq(b[-1].name, b->name)) || nmf_structure_named(c->s, owner, b->name) >= 0) {
                c->at = written(b->item, enclosing);
                status = fail(c, "duplicate name in instantiated graph");
                break;
            }
        }
        for (size_t i = 0; status == NMF_OK && i < count; i++)
            if (!present(wire_result(c, owner, bindings, count, &bindings[i], 0)))
                status = c->role_status;
    }
    for (size_t i = 0; status == NMF_OK && i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_CONNECT)
            continue;
        c->at = written(v, enclosing);
        status = connect(c, owner, v, bindings, count);
    }
    free(bindings);
    return status;
}

/* The declarations of a graph that holds no behavior; `inner` are the pins
 * of its nodes and graphs its data links reach. */
static nmf_status_t members(declaring_t *c, int owner, nmf_ast_items_t items, unsigned depth,
                            const linked_pins_t *reached, const linked_pins_t *inner)
{
    nmf_structure_t *s = c->s;
    written_t enclosing = c->at;
    /* Graphs, nodes and ports first; connections may name what comes later. */
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_CONNECT || v->kind == NMF_ITEM_EXPOSE || v->kind == NMF_ITEM_WIRE)
            continue;
        c->at = written(v, enclosing);
        const char *name = declared(v);
        if (!name)
            return fail(c, "unnamed structural declaration");
        if (!native_kind(s->roles[owner].kind) && nmf_structure_named(s, owner, name) >= 0)
            return fail(c, "duplicate name in instantiated graph");
        int at = -1;
        bool in = lane(v, NMF_PORT_IN), out = lane(v, NMF_PORT_OUT);
        if ((in || out) && !port_type(v)) {
            const char *tag = in ? "input" : "output";
            nmf_role_kind_t kind = in ? NMF_ROLE_IN : NMF_ROLE_OUT;
            at = named_role(c, owner, tag, name, kind);
            if (at >= 0)
                s->roles[at].saved_active = v->as.port.saved_active;
        } else if (v->kind == NMF_ITEM_CLOCK_WAVE && s->roles[owner].native_rtl) {
            at = named_role(c, owner, "clock_wave", name, NMF_ROLE_CLOCK_WAVE);
        } else if (v->kind == NMF_ITEM_OPERATION && !native_kind(s->roles[owner].kind)) {
            at = operation(c, owner, v, name);
        } else if (v->kind == NMF_ITEM_PULSE) {
            nmf_status_t status = pulse(c, owner, name, items);
            if (status != NMF_OK)
                return status;
            continue;
        } else if (v->kind == NMF_ITEM_PORT) {
            nmf_status_t status = parameter(c, owner, v, reached, items);
            if (status != NMF_OK)
                return status;
            if (s->limits.storage && s->storage > s->limits.storage)
                return fail(c, "region storage exceeds 16 MiB");
            continue;
        } else if (v->kind == NMF_ITEM_GRAPH || v->kind == NMF_ITEM_NODE) {
            bool node = v->kind == NMF_ITEM_NODE;
            const char *qualifier = NULL;
            /* A node of a behavior's graph is bound to its prototype already. */
            /* By its guid where the host can look one up, else by name. */
            const char *named = node ? prototype_name(v, &qualifier) : NULL;
            bool by_guid = node && (v->as.node.prototype_guid ||
                ((v->as.node.guid.d1 || v->as.node.guid.d2) && nmf_prototypes_can_lookup(&s->prototypes)));
            const nmf_prototype_t *proto =
                !node                  ? NULL
                : v->as.node.prototype ? v->as.node.prototype
                : by_guid              ? nmf_prototypes_lookup(&s->prototypes, v->as.node.guid)
                                       : nmf_prototypes_find(&s->prototypes, named);
            if (node && (!proto || (qualifier && !eq(qualifier, "virtools")) ||
                         (v->as.node.prototype_guid && !nmf_guid_equal(proto->guid, v->as.node.guid))))
                return fail(c, "unknown or ambiguous native prototype");
            bool nop = proto && nmf_guid_equal(proto->guid, NMF_BLOCK_NOP);
            if (proto && !nop) {
                nmf_buffer_t b = {0};
                nmf_printf(&b, "%s/node:%zu:%s/%08x-%08x", s->roles[owner].key, strlen(name), name,
                           proto->guid.d1, proto->guid.d2);
                at = keyed(c, &b, NMF_ROLE_NATIVE, name, owner, -1, -1);
            } else
                at = named_role(c, owner, node ? "node" : "graph", name,
                                node ? NMF_ROLE_NOP : NMF_ROLE_GRAPH);
            if (at >= 0) {
                nmf_ast_items_t body = {0};
                nmf_status_t status = NMF_OK;
                if (!nmf_ast_item_children(v, &body))
                    body = (nmf_ast_items_t){0};
                s->roles[at].inline_name = v->inline_name;
                s->roles[at].prototype = proto;
                if (v->annotations) {
                    s->roles[at].layout = v->annotations->layout;
                    s->roles[at].saved_state = v->annotations->behavior_state;
                    s->roles[at].public_name = v->annotations->public_name;
                }
                if (node) {
                    s->roles[at].priority = v->as.node.priority.value;
                    s->roles[at].synthesized = s->roles[owner].native_rtl && v->as.node.synthesized;
                }
                if (proto)
                    status = native_contract(c, at, body, node ? v->as.node.without : (nmf_ast_items_t){0});
                linked_pins_t pins = pins_of(inner, name);
                if (status == NMF_OK)
                    status = graph(c, at, body, depth + 1, &pins);
                if (status != NMF_OK)
                    return status;
            }
        } else
            return fail(c, "unsupported graph statement after elaboration");
        if (at < 0)
            return c->role_status;
    }
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_EXPOSE)
            continue;
        c->at = written(v, enclosing);
        nmf_status_t status = expose(c, owner, v);
        if (status != NMF_OK)
            return status;
    }
    return connections(c, owner, items, enclosing);
}

/* A graph: its own slots, of which `reached` are the pins its owner's data
 * links reach, and what it holds. */
static nmf_status_t graph(declaring_t *c, int owner, nmf_ast_items_t items, unsigned depth,
                          const linked_pins_t *reached)
{
    if (depth > 32)
        return fail(c, "graph nesting limit exceeded");
    if (nmf_ast_behavior_items(items))
        return behavior(c, owner, items, depth, reached);
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->event && (v->kind == NMF_ITEM_PORT ||
                         (v->kind == NMF_ITEM_PULSE && !c->s->roles[owner].native_rtl))) {
            nmf_status_t status = nmf_core_error(c->d, NMF_UNSUPPORTED,
                "E_FLOW_CAPABILITY: native event '%s' needs persistent queued transport across graph/save boundaries",
                nmf_ast_item_name(v)->text.data);
            nmf_diagnostic_locate(c->d, v->origin ? v->origin : c->at.source, v->span);
            return status;
        }
    }
    linked_pins_t inner;
    if (!linked_pins(items, reached, &inner))
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = members(c, owner, items, depth, reached, &inner);
    free(inner.items);
    return status;
}

/* ---- Entries ------------------------------------------------------------ */

/* The declarations of a root that has a body. */
static nmf_ast_items_t root_items(const nmf_ast_root_t *root)
{
    switch (root->kind) {
    case NMF_ROOT_OVERLAY:
        return root->as.overlay.items;
    case NMF_ROOT_BLOCK:
        return root->as.block.items;
    case NMF_ROOT_SCRIPT:
    case NMF_ROOT_INSTANCE:
    case NMF_ROOT_EXACT_SCRIPT:
        return root->as.script.items;
    default:
        return (nmf_ast_items_t){0};
    }
}

static declaring_t begun(nmf_structure_t *s, const nmf_objects_t *objects, nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    nmf_structure_begin(s);
    s->root = s->in = s->out = s->incoming = s->outgoing = -1;
    return (declaring_t){.s = s, .objects = objects, .d = d};
}

/* A deferred connection occupies its authored position even if the other
 * end was declared later. Editor routing depends on this order too. */
static void restore_wire_order(nmf_structure_t *s, size_t at)
{
    size_t last = s->wire_count - 1;
    nmf_wire_t wire = s->wires[last];
    memmove(s->wires + at + 1, s->wires + at, (last - at) * sizeof(*s->wires));
    s->wires[at] = wire;
}

/* Each qualified path names a slot of this script, found from the graph
 * of its link outward, or of another script, which the document's builder
 * connects. */
static nmf_status_t resolve_remotes(declaring_t *c)
{
    nmf_structure_t *s = c->s;
    nmf_status_t status = NMF_OK;
    size_t inserted = 0, counted = 0;
    size_t *ordinals = c->remote_count ? calloc(s->count, sizeof(*ordinals)) : NULL;
    if (c->remote_count && !ordinals)
        status = NMF_OUT_OF_MEMORY;
    for (size_t i = 0; status == NMF_OK && i < c->remote_count; i++) {
        const pending_remote_t *r = &c->remotes[i];
        const nmf_ast_expr_t *e = r->path;
        size_t n = e->as.path.count + 1;
        char **path = calloc(n, sizeof(*path));
        for (size_t k = 0; path && k < n; k++) {
            nmf_text_t t = k ? e->as.path.postfix[k - 1].as.member.text : e->as.path.name.text;
            if (!(path[k] = malloc(t.size + 1)))
                break;
            memcpy(path[k], t.data, t.size);
            path[k][t.size] = 0;
        }
        bool complete = path && path[n - 1];
        c->at = r->at;
        int found = -1;
        bool here = e->as.path.rooted;
        /* A region's root is its graph, which a path from the root names first. */
        if (complete && here && c->region)
            found = n > 1 && eq(path[0], s->roles[s->root].name)
                        ? nmf_structure_path(s, s->root, path + 1, n - 1) : -1;
        else if (complete && here)
            found = nmf_structure_path(s, s->root, path, n);
        if (complete && r->owner >= 0 && !here && !e->as.path.script_site)
            for (int k = nmf_structure_named(s, r->owner, path[0]); k >= 0; k = nmf_structure_named_next(s, k))
                /* Only a direct child is visible without an explicit root. */
                if (s->roles[k].kind == NMF_ROLE_GRAPH || s->roles[k].kind == NMF_ROLE_NATIVE) {
                    here = true;
                    found = nmf_structure_path(s, k, path + 1, n - 1);
                    break;
                }
        if (!complete)
            status = NMF_OUT_OF_MEMORY;
        else if (here && found < 0)
            status = fail(c, "the qualified path names no slot of that graph or node");
        else if (here && r->reads) {
            status = wire(c, r->owner, found, r->role);
            if (status == NMF_OK && (e->as.path.bound_slot || c->region))
                restore_wire_order(s, r->wire_position + inserted++);
        } else if (here) {
            const nmf_role_t *dst = &s->roles[found];
            if ((dst->kind != NMF_ROLE_LOCAL && dst->kind != NMF_ROLE_POUT) ||
                dst->parent < 0 || s->roles[dst->parent].kind != NMF_ROLE_GRAPH)
                status = fail(c, "writes requires a Local or graph output");
            /* Only deferred publications can collide with a different
             * spelling not visible to the per-graph connection checker. */
            if (dst->source >= 0)
                for (size_t j = 0; j < s->wire_count; ++j)
                    if (s->wires[j].from == r->role && s->wires[j].to == found) {
                        status = fail(c, "duplicate publication destination");
                        break;
                    }
            if (status == NMF_OK)
                status = wire(c, r->owner, r->role, found);
            if (status == NMF_OK)
                restore_wire_order(s, r->wire_position + inserted++);
        } else if (!s->standalone)
            status = fail(c, "the qualified path names no graph here");
        else {
            nmf_remote_t *grown = realloc(s->remotes, (s->remote_count + 1) * sizeof(*grown));
            if (!grown)
                status = NMF_OUT_OF_MEMORY;
            else {
                /* Qualified endpoints are visited in emission order. Include
                 * earlier local publications, excluding pulls of the same output. */
                while (counted < r->wire_position + inserted) {
                    nmf_wire_t wire = s->wires[counted++];
                    if (s->roles[wire.to].kind == NMF_ROLE_LOCAL || s->roles[wire.to].kind == NMF_ROLE_POUT)
                        ++ordinals[wire.from];
                }
                size_t ordinal = r->reads ? 0 : ordinals[r->role]++;
                s->remotes = grown;
                s->remotes[s->remote_count++] =
                    (nmf_remote_t){.role = r->role, .reads = r->reads, .path = path, .count = n,
                                   .ordinal = ordinal, .parameter = n == 1 && e->as.path.bound_slot,
                                   .local_source = e->as.path.bound_slot &&
                                       e->as.path.bound_slot->as.port.lane == NMF_PORT_LOCAL,
                                   .site = site(c)};
                path = NULL;
            }
        }
        for (size_t k = 0; path && k < n; k++)
            free(path[k]);
        free(path);
    }
    free(ordinals);
    /* The last writer cached by nmf_structure_wire follows the final
     * publication order, including the links that were already present. */
    if (inserted && status == NMF_OK)
        for (size_t j = 0; j < s->wire_count; ++j)
            if (s->roles[s->wires[j].from].kind == NMF_ROLE_POUT)
                s->roles[s->wires[j].to].source = s->wires[j].from;
    free(c->remotes);
    c->remotes = NULL;
    c->remote_count = c->remote_capacity = 0;
    /* A value that names a script: the script's behavior, which the
     * document's builder gives it with the other scripts' paths. */
    for (size_t i = 0; status == NMF_OK && i < s->count; i++) {
        if (!s->roles[i].script)
            continue;
        if (!s->standalone)
            return fail(c, "a script's name holds its behavior only in a document of scripts");
        char **path = calloc(1, sizeof(*path));
        nmf_remote_t *grown = path ? realloc(s->remotes, (s->remote_count + 1) * sizeof(*grown)) : NULL;
        if (!grown) {
            free(path);
            return NMF_OUT_OF_MEMORY;
        }
        s->remotes = grown;
        path[0] = s->roles[i].script;
        s->roles[i].script = NULL;
        s->remotes[s->remote_count++] =
            (nmf_remote_t){.role = (int)i, .object = true, .path = path, .count = 1, .site = s->roles[i].site};
    }
    return status;
}

static bool native_output(const nmf_structure_t *s, const nmf_role_t *p)
{
    return p->kind == NMF_ROLE_POUT && p->parent >= 0 && native_kind(s->roles[p->parent].kind) &&
           !s->roles[p->parent].synthesized;
}

/* Native interfaces can carry a generic object from a node output to
 * another native target, including through a published Local. Resolve the
 * entire publication list first: a later writer cannot hide an earlier one.
 * This preserves a CK connection, never a subtype fact for a graph target. */
static nmf_status_t check_targets(nmf_structure_t *s, nmf_diagnostic_t *d)
{
    enum { NATIVE = 1, OTHER = 2 };
    unsigned char *writers = NULL;
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < s->wire_count; ++i) {
        const nmf_wire_t *w = &s->wires[i];
        const nmf_role_t *a = &s->roles[w->from], *b = &s->roles[w->to];
        if (b->kind != NMF_ROLE_TARGET || nmf_guid_equal(a->type, b->type) ||
            target_accepts(&s->prototypes.catalog, a->type, b->type))
            continue;
        if (b->parent >= 0 && native_kind(s->roles[b->parent].kind)) {
            if (native_output(s, a))
                continue;
            if (a->kind == NMF_ROLE_LOCAL && graph_parameter(s, a)) {
                if (!writers) {
                    writers = calloc(s->count, sizeof(*writers));
                    if (!writers)
                        return NMF_OUT_OF_MEMORY;
                    for (size_t j = 0; j < s->wire_count; ++j) {
                        const nmf_wire_t *edge = &s->wires[j];
                        writers[edge->to] |= native_output(s, &s->roles[edge->from]) ? NATIVE : OTHER;
                    }
                }
                if (writers[w->from] == NATIVE)
                    continue;
            }
        }
        status = nmf_core_error(d, NMF_INVALID_SOURCE,
                                "E_FLOW_STRUCTURE: target requires a source of its class or a derived class");
        nmf_structure_locate(s, d, w->site);
        break;
    }
    free(writers);
    return status;
}

static nmf_status_t check_structure(nmf_structure_t *s, nmf_diagnostic_t *d, bool bound)
{
    nmf_status_t status = bound ? NMF_OK : check_targets(s, d);
    if (status == NMF_OK)
        status = check_wire_dependencies(s, d);
    if (status == NMF_OK)
        status = nmf_structure_check_data_cycles(s, d);
    return status == NMF_OK ? nmf_structure_check_pulse_cycles(s, d) : status;
}

nmf_status_t nmf_structure_declare_script(nmf_structure_t *s, const nmf_ast_root_t *script,
                                          const nmf_objects_t *objects, nmf_diagnostic_t *d)
{
    /* The host may already own message targets or checked resources. */
    declaring_t c = begun(s, objects, d);
    s->standalone = true;
    c.bound = script->as.script.native_binding != NULL;
    c.at = (written_t){script->origin, script->span};
    /* Linked references have already selected a declaration. Publish the
     * native name independently of both the instance key and its spelling. */
    const nmf_ast_attribute_t *published = script->site ? nmf_ast_attribute(script, "name") : NULL;
    const char *name = published ? published->value->as.text.data
                       : script->site ? script->site->spelling.data : script->name.text.data;
    s->root = role(&c, "graph", NMF_ROLE_GRAPH, name, -1, -1, -1);
    if (s->root < 0)
        return c.role_status;
    const nmf_ast_attribute_t *state = nmf_ast_attribute(script, "behavior_state");
    s->roles[s->root].saved_state = state ? state->value : NULL;
    nmf_status_t status = graph(&c, s->root, root_items(script), 0, NULL);
    if (status == NMF_OK)
        status = resolve_remotes(&c);
    else
        free(c.remotes);
    return status == NMF_OK ? check_structure(s, d, c.bound) : status;
}

nmf_status_t nmf_structure_declare_region(nmf_structure_t *s, const nmf_objects_t *objects,
                                          const nmf_ast_t *region, nmf_diagnostic_t *d)
{
    declaring_t c = begun(s, objects, d);
    c.region = true;
    s->standalone = false;
    /* Three references, the removal of the link, the graph and the two
     * connections that take the link's place. */
    nmf_ast_items_t items =
        region->root_count == 1 ? root_items(region->roots[0]) : (nmf_ast_items_t){0};
    if (region->root_count == 1)
        c.at = (written_t){region->roots[0]->origin, region->roots[0]->span};
    if (region->root_count != 1 || items.count != 7 ||
        (items.data[4]->kind != NMF_ITEM_GRAPH && items.data[4]->kind != NMF_ITEM_NODE))
        return fail(&c, "region must lower to an anchored graph or native node");
    const nmf_ast_item_t *g = items.data[4];
    written_t enclosing = written(g, c.at);
    c.at = enclosing;
    const bool native = g->kind == NMF_ITEM_NODE;
    nmf_ast_items_t body = native ? g->as.node.body : g->as.graph.items;
    const char *qualifier = NULL, *graph_name = declared(g);
    const nmf_prototype_t *proto = NULL;
    if (native) {
        const char *name = prototype_name(g, &qualifier);
        proto = g->as.node.prototype_guid ? nmf_prototypes_lookup(&s->prototypes, g->as.node.guid)
                                         : nmf_prototypes_find(&s->prototypes, name);
        if (!g->as.node.exact || !proto || (qualifier && !eq(qualifier, "virtools")))
            return fail(&c, "native region requires a resolved prototype and exact slots");
        nmf_buffer_t key = {0};
        nmf_printf(&key, "native/%08x-%08x", proto->guid.d1, proto->guid.d2);
        s->root = keyed(&c, &key, NMF_ROLE_NATIVE, graph_name, -1, -1, -1);
    } else
        s->root = role(&c, "graph", NMF_ROLE_GRAPH, graph_name, -1, -1, -1);
    if (s->root < 0)
        return c.role_status;
    if (g->annotations) {
        s->roles[s->root].layout = g->annotations->layout;
        s->roles[s->root].saved_state = g->annotations->behavior_state;
    }
    if (proto) {
        s->roles[s->root].prototype = proto;
        s->roles[s->root].priority = g->as.node.priority.value;
        nmf_status_t contract = native_contract(&c, s->root, body, g->as.node.without);
        if (contract != NMF_OK)
            return contract;
    }
    nmf_status_t status = graph(&c, s->root, body, 0, NULL);
    if (status == NMF_OK)
        status = resolve_remotes(&c);
    else
        free(c.remotes);
    if (status != NMF_OK)
        return status;
    const nmf_ast_item_t *entry = items.data[5], *exit = items.data[6];
    /* A bridge consumes one edge. Only the two terminals selected by
     * that edge are external, even for a graph with a lifecycle or FSM. */
    const nmf_ast_item_t *edges[] = {entry, exit};
    for (unsigned side = 0; side < 2; ++side) {
        const nmf_ast_item_t *edge = edges[side];
        endpoint_ref_t ref;
        c.at = written(edge, enclosing);
        if (edge->kind != NMF_ITEM_CONNECT || edge->as.connect.delays || edge->as.connect.visits ||
            edge->as.connect.name.text.size || edge->as.connect.loops || edge->as.connect.delivery ||
            !endpoint_ref(side ? edge->as.connect.from : edge->as.connect.to, &ref) ||
            !eq(ref.name, graph_name) || !eq(ref.lane, side ? "out" : "in"))
            return fail(&c, "region boundary must name one input and one output");
        int port = selected(s, s->root, 1u << (side ? NMF_ROLE_OUT : NMF_ROLE_IN), ref.index);
        if (port < 0)
            return fail(&c, "region boundary must select unambiguous pulse ports");
        if (side)
            s->out = port;
        else
            s->in = port;
    }
    c.at = written(entry, enclosing);
    s->incoming = role(&c, "link.incoming", NMF_ROLE_LINK, NULL, -1, -1, s->in);
    if (s->incoming < 0)
        return c.role_status;
    c.at = written(exit, enclosing);
    s->outgoing = role(&c, "link.outgoing", NMF_ROLE_LINK, NULL, -1, s->out, -1);
    return c.role_status == NMF_OK ? check_structure(s, d, false) : c.role_status;
}
