/* From declarations to roles: graphs, nodes of catalog prototypes, ports,
 * parameters with their values, pulse links and data links. Behaviors are
 * lowered to such declarations first. */
#include "lower.h"
#include "structure.h"
#include "values.h"

#include "../behavior/model.h"
#include "../model/common.h"
#include "../../include/nmf/block.h"
#include "../../include/nmf/native.h"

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
typedef struct declaring {
    nmf_structure_t *s;
    const nmf_objects_t *objects; /* NULL for none. */
    size_t order;                 /* The next role's place among all roles. */
    nmf_status_t role_status;      /* Status of the last attempted role. */
    nmf_diagnostic_t *d;
    written_t at;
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
    if (s->legacy_single && parent == s->root && kind == NMF_ROLE_NOP && s->count >= 10)
        return role(c, s->roles[3].key, kind, name, parent, -1, -1);
    nmf_buffer_t b = {0};
    if (native_kind(s->roles[parent].kind) && (kind == NMF_ROLE_IN || kind == NMF_ROLE_OUT))
        nmf_printf(&b, "%s/%s[%zu]", s->roles[parent].key, tag, slots(s, parent, kind));
    else
        nmf_printf(&b, "%s/%s:%zu:%s", s->roles[parent].key, tag, strlen(name), name);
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
/* The pins the data links among a graph's declarations reach, by node;
 * false when memory runs out. */
static bool linked_pins(nmf_ast_items_t items, linked_pins_t *out)
{
    *out = (linked_pins_t){0};
    endpoint_ref_t to;
    size_t n = 0;
    for (size_t i = 0; i < items.count; i++)
        n += reaches_pin(items.data[i], &to);
    if (!n)
        return true;
    if (!(out->items = malloc(n * sizeof(*out->items))))
        return false;
    for (size_t i = 0; i < items.count; i++)
        if (reaches_pin(items.data[i], &to))
            out->items[out->count++] = (linked_pin_t){to.name, to.index};
    qsort(out->items, out->count, sizeof(*out->items), by_node);
    return true;
}
/* Those of one node. */
static linked_pins_t pins_of(const linked_pins_t *all, const char *node)
{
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
/* Whether one of them is the pin at `ordinal` or the one called `name`. */
static bool linked(const linked_pins_t *pins, size_t ordinal, const char *name)
{
    for (size_t i = 0; pins && i < pins->count; i++)
        if (selects(pins->items[i].index, ordinal, name))
            return true;
    return false;
}

/* ---- Data --------------------------------------------------------------- */

static int data_endpoint(const nmf_structure_t *s, int owner, const nmf_ast_expr_t *v)
{
    endpoint_ref_t ref;
    int found = -1;
    if (!endpoint_ref(v, &ref))
        return -1;
    for (int i = nmf_structure_named(s, owner, ref.name); i >= 0;
         i = nmf_structure_named_next(s, i)) {
        const nmf_role_t *p = &s->roles[i];
        int at = -1;
        if (!ref.lane && (p->kind == NMF_ROLE_LOCAL || p->kind == NMF_ROLE_SETTING ||
                          p->kind == NMF_ROLE_PIN || p->kind == NMF_ROLE_POUT))
            at = i;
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

static nmf_status_t wire(declaring_t *c, int owner, int from, int to)
{
    nmf_structure_t *s = c->s;
    if (from < 0 || to < 0 || from == to)
        return fail(c, "unbound/ambiguous data endpoint");
    const nmf_role_t *a = &s->roles[from], *b = &s->roles[to];
    if (!nmf_guid_equal(a->type, b->type)) {
        const nmf_catalog_t *catalog = &s->prototypes.catalog;
        if (b->kind != NMF_ROLE_TARGET || !catalog->compatible(catalog->user, a->type, b->type))
            return fail(c, "data connection requires identical type GUIDs or a compatible "
                           "object source for a target");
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
    if (b->source >= 0 && !shared)
        return fail(c, "parameter has multiple producers or a value plus an explicit source");
    int at = from;
    for (size_t step = 0; step <= s->wire_count; step++) {
        if (at == to)
            return fail(c, "cyclic parameter reference");
        at = s->roles[at].source;
        if (at < 0)
            break;
    }
    if (s->limits.wires && s->wire_count >= s->limits.wires)
        return fail(c, "data wire limit exceeded");
    return nmf_structure_wire(s, owner, from, to, site(c)) ? NMF_OK : NMF_OUT_OF_MEMORY;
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
                              const linked_pins_t *reached)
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
    if (kind == NMF_ROLE_TARGET && !native)
        return fail(c, "a graph's target is not built yet");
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
        nmf_printf(&key, "%s/%s:%zu:%s/%08x-%08x", s->roles[owner].key, tag, strlen(name), name,
                   type.d1, type.d2);
    int at = keyed(c, &key, kind, name, owner, -1, -1);
    if (at < 0)
        return c->role_status;
    s->roles[at].type = type;
    s->roles[at].overridden = v->as.port.overridden;
    const char *object_role = v->as.port.role.text.data;
    if (object_role) {
        if (!s->roles[owner].native_rtl || kind != NMF_ROLE_LOCAL ||
            s->protocol < NMF_NATIVE_FRAME_LEDGER || !nmf_guid_equal(type, NMF_GUID_WAVE_SOUND))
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
    if (kind != NMF_ROLE_PIN && kind != NMF_ROLE_TARGET)
        return valued(c, at, value);
    /* A pin a link reaches reads the link: its declaration's default is not
     * kept. A value written for this instance stays, and the link to it is
     * refused. */
    if (value && kind == NMF_ROLE_PIN && !v->as.port.given && linked(reached, ordinal, name))
        return NMF_OK;
    if (value) {
        /* An input with a value reads it from a local made for it. */
        int holder = native ? s->roles[owner].parent : owner;
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s/value", s->roles[at].key);
        int local = keyed(c, &b, NMF_ROLE_LOCAL, b.data, holder, -1, -1);
        if (local < 0)
            return c->role_status;
        s->roles[local].type = type;
        status = valued(c, local, value);
        return status == NMF_OK ? wire(c, holder, local, at) : status;
    }
    return NMF_OK;
}

/* ---- Nodes of catalog prototypes ---------------------------------------- */

/* Whether the exact body of a node is what its prototype declares. */
static nmf_status_t native_contract(declaring_t *c, int at, nmf_ast_items_t items)
{
    const nmf_structure_t *s = c->s;
    const nmf_prototype_t *p = s->roles[at].prototype;
    const nmf_catalog_t *catalog = &s->prototypes.catalog;
    /* Inside a lowered behavior a few blocks are used at other types than
     * the catalog writes them with. */
    bool lowered = s->roles[at].synthesized;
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
            if (!(p->flags & NMF_BEHAVIOR_TARGETABLE) || targets++ || s->protocol < 5 ||
                !catalog->class_type(catalog->user, cid, &expected))
                return fail(c, "target slot requires a v5 targetable catalog signature");
            if ((status = typed(c, v, &type)) != NMF_OK)
                return status;
            if (!nmf_guid_equal(type, expected))
                return fail(c, "target parameter type differs from catalog compatible class");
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
        const nmf_slot_t *slot = NULL;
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
        if (!slot)
            return fail(c, "exact native body differs from catalog parameter signature");
        if ((status = typed(c, v, &type)) != NMF_OK)
            return status;
        bool identity = nmf_guid_equal(p->guid, NMF_BLOCK_IDENTITY);
        bool typed_identity = lowered && identity &&
                              (nmf_guid_equal(type, NMF_GUID_INT) ||
                               nmf_guid_equal(type, NMF_GUID_BOOL));
        bool typed_switch = lowered && lane(v, NMF_PORT_IN) &&
                            nmf_guid_equal(p->guid, NMF_BLOCK_SWITCH_ON_PARAMETER) &&
                            nmf_guid_equal(slot->type, NMF_GUID_FLOAT) &&
                            nmf_guid_equal(type, NMF_GUID_INT);
        bool typed_time = lowered && s->protocol >= NMF_NATIVE_TIME_LEDGER &&
                          nmf_guid_equal(type, NMF_GUID_TIME) &&
                          nmf_guid_equal(slot->type, NMF_GUID_FLOAT) &&
                          (identity || nmf_guid_equal(p->guid, NMF_BLOCK_MINI_CALCULATOR) ||
                           nmf_guid_equal(p->guid, NMF_BLOCK_TEST));
        if (!nmf_guid_equal(type, slot->type) && !typed_identity && !typed_switch && !typed_time)
            return fail(c, "exact native parameter type differs from catalog");
    }
    c->at = node;
    /* A Wait Message of a lowered behavior may leave its target to its owner. */
    bool implicit_wait_owner = s->protocol >= NMF_NATIVE_RECEPTION_LEDGER && lowered &&
                               nmf_guid_equal(p->guid, NMF_BLOCK_WAIT_MESSAGE);
    size_t required_targets = (p->flags & NMF_BEHAVIOR_TARGETABLE) ? 1 : 0;
    return (targets == required_targets || (implicit_wait_owner && !targets)) &&
                   ins == p->input_count && outs == p->output_count &&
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
static int operation(declaring_t *c, int owner, const nmf_ast_item_t *v, const char *name)
{
    nmf_structure_t *s = c->s;
    if (!v->as.operation.declared) {
        c->role_status = fail(c, "an operation without its declaration");
        return -1;
    }
    nmf_extern_operation_info_t info;
    nmf_extern_operation_describe(v->as.operation.declared, &info);
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%s/operation:%zu:%s/%08x-%08x", s->roles[owner].key, strlen(name), name,
               info.guid.d1, info.guid.d2);
    int at = keyed(c, &b, NMF_ROLE_OPERATION, name, owner, -1, -1);
    if (at < 0)
        return -1;
    const nmf_operation_function_t *f = &v->as.operation.types;
    s->roles[at].operation = info.guid;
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

/* ---- Pulses ------------------------------------------------------------- */

static int endpoint(const nmf_structure_t *s, int owner, const nmf_ast_expr_t *v, bool from)
{
    endpoint_ref_t ref;
    if (!endpoint_ref(v, &ref))
        return -1;
    int found = -1;
    for (int i = nmf_structure_named(s, owner, ref.name); i >= 0;
         i = nmf_structure_named_next(s, i)) {
        const nmf_role_t *p = &s->roles[i];
        if (!ref.lane && p->kind == (from ? NMF_ROLE_IN : NMF_ROLE_OUT)) {
            if (found >= 0)
                return -1;
            found = i;
        } else if (ref.lane && behavior_kind(p->kind) && eq(ref.lane, from ? "out" : "in")) {
            int at = selected(s, i, 1u << (from ? NMF_ROLE_OUT : NMF_ROLE_IN), ref.index);
            if (at < 0 || found >= 0)
                return -1;
            found = at;
        }
    }
    return found;
}
static int add_link(declaring_t *c, int parent, int from, int to)
{
    const nmf_structure_t *s = c->s;
    if (from < 0 || to < 0) {
        c->role_status = fail(c, "control endpoint is unbound, ambiguous or has the wrong direction");
        return -1;
    }
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%s/link:%zu:%s>%zu:%s", s->roles[parent].key, strlen(s->roles[from].key),
               s->roles[from].key, strlen(s->roles[to].key), s->roles[to].key);
    return keyed(c, &b, NMF_ROLE_LINK, NULL, parent, from, to);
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
    if (s->protocol < NMF_NATIVE_RTL_LEDGER || s->roles[owner].kind != NMF_ROLE_GRAPH)
        return fail(c, "native scalar RTL requires a native RTL graph ledger");
    nmf_type_info_t integer = {0}, boolean = {0};
    if (!catalog->type_info(catalog->user, NMF_GUID_INT, &integer) ||
        !catalog->type_info(catalog->user, NMF_GUID_BOOL, &boolean) || !plain_word(&integer) ||
        !plain_word(&boolean))
        return nmf_core_error(
            c->d, NMF_UNSUPPORTED,
            "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires fixed int/bool Locals");
    nmf_arena_t arena = {0};
    nmf_ast_items_t lowered;
    unsigned transition_limit = 0;
    const nmf_source_t *source = nmf_ast_items_origin(items, c->at.source);
    nmf_status_t status = located(c, nmf_native_rtl_lower(&s->prototypes, c->objects, s->protocol,
                                                         items, source, &arena, &lowered,
                                                         &transition_limit, c->d));
    if (status == NMF_OK) {
        if (transition_limit)
            s->roles[owner].transition_limit = transition_limit;
        s->roles[owner].native_rtl = true;
        status = graph(c, owner, lowered, depth, reached);
    }
    nmf_arena_release(&arena);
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
        if (v->kind == NMF_ITEM_CONNECT)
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
            if (owner == s->root && !s->standalone) {
                nmf_buffer_t b = {0};
                nmf_printf(&b, "graph.%s", tag);
                at = keyed(c, &b, kind, name, owner, -1, -1);
            } else
                at = named_role(c, owner, tag, name, kind);
        } else if (v->kind == NMF_ITEM_CLOCK_WAVE && s->roles[owner].native_rtl &&
                   s->protocol >= NMF_NATIVE_FRAME_LEDGER) {
            at = named_role(c, owner, "clock_wave", name, NMF_ROLE_CLOCK_WAVE);
        } else if (v->kind == NMF_ITEM_OPERATION && !native_kind(s->roles[owner].kind)) {
            at = operation(c, owner, v, name);
        } else if (v->kind == NMF_ITEM_PORT) {
            nmf_status_t status = parameter(c, owner, v, reached);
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
            bool by_guid = node && (v->as.node.guid.d1 || v->as.node.guid.d2) &&
                           nmf_prototypes_can_lookup(&s->prototypes);
            const nmf_prototype_t *proto =
                !node                  ? NULL
                : v->as.node.prototype ? v->as.node.prototype
                : by_guid              ? nmf_prototypes_lookup(&s->prototypes, v->as.node.guid)
                                       : nmf_prototypes_find(&s->prototypes, named);
            if (node && (!proto || (qualifier && !eq(qualifier, "virtools"))))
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
                s->roles[at].prototype = proto;
                if (node && s->roles[owner].native_rtl && v->as.node.prioritized) {
                    s->roles[at].priority = (int)v->as.node.priority;
                    s->roles[at].synthesized = true;
                }
                if (proto)
                    status = native_contract(c, at, body);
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
        if (v->kind != NMF_ITEM_CONNECT)
            continue;
        c->at = written(v, enclosing);
        int a = endpoint(s, owner, v->as.connect.from, true),
            b = endpoint(s, owner, v->as.connect.to, false);
        if (a >= 0 && b >= 0) {
            if (add_link(c, owner, a, b) < 0)
                return c->role_status;
        } else {
            int to = data_endpoint(s, owner, v->as.connect.to);
            if (to >= 0 && s->roles[to].overridden)
                return fail(c, "a slot overridden by 'with' cannot have an explicit data source");
            nmf_status_t status = wire(c, owner, data_endpoint(s, owner, v->as.connect.from), to);
            if (status != NMF_OK)
                return status;
        }
    }
    return NMF_OK;
}

/* A graph: its own slots, of which `reached` are the pins its owner's data
 * links reach, and what it holds. */
static nmf_status_t graph(declaring_t *c, int owner, nmf_ast_items_t items, unsigned depth,
                          const linked_pins_t *reached)
{
    if (depth > 32)
        return fail(c, "graph nesting limit exceeded");
    if (nmf_behavior_items(items))
        return behavior(c, owner, items, depth, reached);
    linked_pins_t inner;
    if (!linked_pins(items, &inner))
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

nmf_status_t nmf_structure_declare_script(nmf_structure_t *s, const nmf_ast_root_t *script,
                                          nmf_diagnostic_t *d)
{
    /* A script of its own has no saved objects to address messages to. */
    declaring_t c = begun(s, NULL, d);
    s->standalone = true;
    c.at = (written_t){script->origin, script->span};
    s->root = role(&c, "graph", NMF_ROLE_GRAPH, script->name.text.data, -1, -1, -1);
    if (s->root < 0)
        return c.role_status;
    return graph(&c, s->root, root_items(script), 0, NULL);
}

/* Whether one end of a boundary connection is the given port of the graph. */
static bool boundary(const nmf_ast_expr_t *e, const char *graph_name, const char *direction,
                     const char *port_name)
{
    endpoint_ref_t ref;
    return endpoint_ref(e, &ref) && eq(ref.name, graph_name) && eq(ref.lane, direction) &&
           selects(ref.index, 0, port_name);
}

nmf_status_t nmf_structure_declare_region(nmf_structure_t *s, const nmf_objects_t *objects,
                                          const nmf_ast_t *region, nmf_diagnostic_t *d)
{
    declaring_t c = begun(s, objects, d);
    s->standalone = false;
    /* Three references, the removal of the link, the graph and the two
     * connections that take the link's place. */
    nmf_ast_items_t items =
        region->root_count == 1 ? root_items(region->roots[0]) : (nmf_ast_items_t){0};
    if (region->root_count == 1)
        c.at = (written_t){region->roots[0]->origin, region->roots[0]->span};
    if (region->root_count != 1 || items.count != 7 || items.data[4]->kind != NMF_ITEM_GRAPH)
        return fail(&c, "region must lower to an anchored graph unit");
    const nmf_ast_item_t *g = items.data[4];
    written_t enclosing = written(g, c.at);
    c.at = enclosing;
    nmf_ast_items_t body = g->as.graph.items;
    const nmf_ast_item_t *node = body.count > 2 ? body.data[2] : NULL;
    const char *qualifier = NULL, *graph_name = g->as.graph.name.text.data;
    s->legacy_single = s->seeded && body.count == 5 && node && node->kind == NMF_ITEM_NODE &&
                       eq(prototype_name(node, &qualifier), "Nop");
    s->root = role(&c, "graph", NMF_ROLE_GRAPH, graph_name, -1, -1, -1);
    if (s->root < 0)
        return c.role_status;
    nmf_status_t status = graph(&c, s->root, body, 0, NULL);
    if (status != NMF_OK)
        return status;
    for (int i = s->roles[s->root].first_child; i >= 0; i = s->roles[i].next_sibling) {
        if (s->roles[i].kind == NMF_ROLE_IN) {
            if (s->in >= 0) {
                status = nmf_core_error(c.d, NMF_INVALID_SOURCE,
                                        "E_FLOW_STRUCTURE: bridge graph requires exactly one pulse input");
                nmf_structure_locate(s, c.d, s->roles[i].site);
                return status;
            }
            s->in = i;
        }
        if (s->roles[i].kind == NMF_ROLE_OUT) {
            if (s->out >= 0) {
                status = nmf_core_error(c.d, NMF_INVALID_SOURCE,
                                        "E_FLOW_STRUCTURE: bridge graph requires exactly one pulse output");
                nmf_structure_locate(s, c.d, s->roles[i].site);
                return status;
            }
            s->out = i;
        }
    }
    c.at = enclosing;
    if (s->in < 0 || s->out < 0)
        return fail(&c, "bridge graph requires one input and one output");
    const nmf_ast_item_t *entry = items.data[5], *exit = items.data[6];
    c.at = written(entry, enclosing);
    if (entry->kind != NMF_ITEM_CONNECT ||
        !boundary(entry->as.connect.to, graph_name, "in", s->roles[s->in].name))
        return fail(&c, "region boundary must select its unique pulse input/output");
    if (exit->kind != NMF_ITEM_CONNECT ||
        !boundary(exit->as.connect.from, graph_name, "out", s->roles[s->out].name)) {
        c.at = written(exit, enclosing);
        return fail(&c, "region boundary must select its unique pulse input/output");
    }
    s->incoming = role(&c, "link.incoming", NMF_ROLE_LINK, NULL, -1, -1, s->in);
    if (s->incoming < 0)
        return c.role_status;
    c.at = written(exit, enclosing);
    s->outgoing = role(&c, "link.outgoing", NMF_ROLE_LINK, NULL, -1, s->out, -1);
    return c.role_status;
}
