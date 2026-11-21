/* General static pulse graphs. The role ledger is independent of live membership
 * and native runtime IDs; every declaration path keeps its file identity. */
#include "nemoflow_structure.h"
#include "../../src/regions/ledger.h"
#include "nemoflow_native.h"
#include "nemoflow_rtl.h"
#include "nemoflow_storage.h"
#include "../../src/artifacts/manifest.h"
#include "behavior/nmo_script_model.h"
#include "type/nmo_object_guids.h"
#include "type/nmo_param_guids.h"
#include "type/nmo_type_system.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/builtin/nmo_sound_schemas.h"
#include "type/nmo_type_guids.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "runtime/nmo_workspace.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "format/nmo_interface_edit.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmo_flow_report_t *r, const char *s)
{
    return flow_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_STRUCTURE: %s", s);
}

/* ---- Reading declarations ---------------------------------------------- */

static bool lane(const flow_ast_item_t *v, flow_port_kind_t kind)
{
    return v->kind == FLOW_ITEM_PORT && v->as.port.lane == kind;
}
/* The type a port names; NULL for a pulse. */
static const char *port_type(const flow_ast_item_t *v)
{
    return v->kind == FLOW_ITEM_PORT && !v->as.port.pulse ? v->as.port.type.text.data : NULL;
}
/* The name a declaration introduces, or NULL when it has none. */
static const char *declared(const flow_ast_item_t *v)
{
    switch (v->kind) {
    case FLOW_ITEM_PORT:
        return v->as.port.name.text.data;
    case FLOW_ITEM_NODE:
        return v->as.node.name.text.data;
    case FLOW_ITEM_GRAPH:
    case FLOW_ITEM_STATE:
        return v->as.graph.name.text.data;
    case FLOW_ITEM_CLOCK_WAVE:
        return v->as.resource.text.data;
    case FLOW_ITEM_REG:
    case FLOW_ITEM_CONST:
        return v->as.variable.name.text.data;
    case FLOW_ITEM_REF:
        return v->as.ref.name.text.data;
    case FLOW_ITEM_DELETE:
    case FLOW_ITEM_DELETE_REGION:
        return v->as.remove.text.data;
    case FLOW_ITEM_GENERATED:
        return v->as.generated.text.data;
    case FLOW_ITEM_REPLACE:
        return v->as.replace.name.text.data;
    case FLOW_ITEM_GENERATE:
        return v->as.generate.name.text.data;
    case FLOW_ITEM_HANDLER:
        return v->as.handler.name.text.data;
    case FLOW_ITEM_FSM:
        return v->as.fsm.name.text.data;
    case FLOW_ITEM_EXTERN_OBJECT:
        return v->as.extern_object.name.text.data;
    case FLOW_ITEM_EXTERN_ARRAY:
        return v->as.extern_array.name.text.data;
    case FLOW_ITEM_CONNECT:
    case FLOW_ITEM_LIFECYCLE:
    case FLOW_ITEM_ENTER:
    case FLOW_ITEM_EXIT:
        break;
    }
    return NULL;
}
/* The catalog prototype a node names and what qualifies it. */
static const char *prototype_name(const flow_ast_item_t *v, const char **qualifier)
{
    flow_ast_type_name_t type = v->as.node.type;
    *qualifier = type.count == 2 ? type.segments[0].text.data : type.count > 2 ? "" : NULL;
    return type.count ? type.segments[type.count - 1].text.data : NULL;
}

/* One end of a connection: a declaration by name, or a port of a node. */
typedef struct endpoint_ref {
    const char *name, *lane;
    const flow_ast_expr_t *index;
} endpoint_ref_t;

static bool endpoint_ref(const flow_ast_expr_t *e, endpoint_ref_t *out)
{
    *out = (endpoint_ref_t){0};
    if (flow_literal_is(e, FLOW_VALUE_STRING)) {
        out->name = flow_literal_text(e, FLOW_VALUE_STRING);
        return true;
    }
    if (!e || e->kind != FLOW_EXPR_PATH)
        return false;
    out->name = e->as.path.name.text.data;
    for (size_t i = 0; i < e->as.path.count; i++) {
        const flow_ast_postfix_t *step = &e->as.path.postfix[i];
        if (step->kind != FLOW_POSTFIX_PORT)
            return false; /* Calls, members and indices do not name an endpoint. */
        out->lane = step->as.port.lane.text.data;
        out->index = step->as.port.index;
    }
    return out->name != NULL;
}
/* Whether a port index selects the port at `ordinal` or the one called `name`. */
static bool selects(const flow_ast_expr_t *index, size_t ordinal, const char *name)
{
    uint64_t number;
    return (flow_literal_unsigned(index, &number) && number == ordinal) ||
           eq(name, flow_literal_text(index, FLOW_VALUE_STRING));
}
static nmo_object_t *object(nmo_object_repository_t *r, uint32_t id)
{
    return nmo_object_repository_find_by_id(r, id);
}
static nmo_object_t *file(nmo_object_repository_t *r, uint32_t id)
{
    return nmo_object_repository_find_by_file_id(r, id);
}
void flow_structure_destroy(flow_structure_t *s)
{
    if (!s)
        return;
    for (size_t i = 0; i < s->count; ++i) {
        free(s->roles[i].key);
        free(s->roles[i].name);
        free(s->roles[i].bytes);
        free(s->roles[i].symbol);
    }
    free(s->roles);
    free(s->wires);
    free(s->resource_effects);
    nmo_arena_destroy(s->value_arena);
    free(s);
}
size_t flow_structure_count(const flow_region_item_t *v)
{
    if (!v->structure)
        return 10;
    size_t n = 0;
    for (size_t i = 0; i < v->structure->count; ++i)
        n += v->structure->roles[i].present;
    return n;
}
nmo_status_t flow_structure_upgrade(flow_catalog_t *c, nmo_flow_report_t *r)
{
    if (c->protocol >= 3)
        return NMO_OK;
    for (size_t i = 0; i < c->count; ++i) {
        c->items[i].seed_source = strdup(c->items[i].source);
        if (!c->items[i].seed_source)
            return NMO_ERR_NOMEM;
    }
    c->protocol = 3;
    (void)r;
    return NMO_OK;
}

static size_t region_role_limit(unsigned protocol)
{
    /* Stateful lowering includes the full native BB, parameter and link records. */
    return protocol >= FLOW_NATIVE_TIME_LEDGER ? 2048u : FLOW_ROLE_LIMIT;
}

static int role(flow_structure_t *s, const char *key, flow_role_kind_t kind, const char *name,
                int parent, int from, int to, size_t *order, nmo_flow_report_t *r)
{
    size_t index = 0;
    for (; index < s->count; ++index)
        if (eq(s->roles[index].key, key))
            break;
    if (index == s->count) {
        if (s->count >= region_role_limit(s->protocol)) {
            fail(r, "cumulative region role limit exceeded");
            return -1;
        }
        flow_role_t *p = realloc(s->roles, (s->count + 1) * sizeof(*p));
        if (!p)
            return -1;
        s->roles = p;
        memset(s->roles + index, 0, sizeof(*p));
        s->roles[index].key = strdup(key);
        s->count++;
        if (!s->roles[index].key)
            return -1;
    } else if (s->roles[index].present || s->roles[index].kind != kind) {
        fail(r, "duplicate role path or role kind change");
        return -1;
    }
    flow_role_t *v = &s->roles[index];
    free(v->name);
    v->name = name ? strdup(name) : NULL;
    if (name && !v->name)
        return -1;
    v->kind = kind;
    v->parent = parent;
    v->from = from;
    v->to = to;
    v->order = (*order)++;
    v->present = true;
    v->transition_limit = 0;
    v->id = 0;
    v->prototype = NULL;
    v->priority = 0;
    v->type = NMO_GUID_NULL;
    free(v->bytes);
    v->bytes = NULL;
    v->byte_count = 0;
    v->object_value = false;
    free(v->symbol);
    v->symbol = NULL;
    v->extended = false;
    v->storage_mode = 0;
    v->reference_file_id = v->copy_file_id = v->manager_index = 0;
    v->manager_guid = NMO_GUID_NULL;
    v->value_chunk = NULL;
    return (int)index;
}

static int named_role(flow_structure_t *s, int parent, const char *tag, const char *name,
                      flow_role_kind_t kind, size_t *order, nmo_flow_report_t *r)
{
    if (s->legacy_single && parent == s->root && kind == FLOW_ROLE_NOP && s->count >= 10)
        return role(s, s->roles[3].key, kind, name, parent, -1, -1, order, r);
    flow_buffer_t b = {0};
    if ((s->roles[parent].kind == FLOW_ROLE_NOP || s->roles[parent].kind == FLOW_ROLE_NATIVE) &&
        (kind == FLOW_ROLE_IN || kind == FLOW_ROLE_OUT)) {
        size_t index = 0;
        for (size_t i = 0; i < s->count; i++)
            index +=
                s->roles[i].present && s->roles[i].parent == parent && s->roles[i].kind == kind;
        flow_printf(&b, "%s/%s[%zu]", s->roles[parent].key, tag, index);
    } else
        flow_printf(&b, "%s/%s:%zu:%s", s->roles[parent].key, tag, strlen(name), name);
    int index = b.failed ? -1 : role(s, b.data, kind, name, parent, -1, -1, order, r);
    free(b.data);
    return index;
}
static bool behavior_kind(flow_role_kind_t k)
{
    return k <= FLOW_ROLE_NOP || k == FLOW_ROLE_NATIVE;
}
static bool native_kind(flow_role_kind_t k)
{
    return k == FLOW_ROLE_NOP || k == FLOW_ROLE_NATIVE;
}
/* The present roles under one parent whose kind is in `kinds`, a bit per
 * flow_role_kind_t, by their order and then by their position. */
typedef struct role_member {
    size_t order;
    int index;
} role_member_t;
static int member_order(const void *a, const void *b)
{
    const role_member_t *x = a, *y = b;
    return x->order != y->order ? (x->order < y->order ? -1 : 1) : x->index - y->index;
}
static bool members(const flow_structure_t *s, int parent, unsigned kinds, role_member_t **out,
                    size_t *count)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; i++) {
        const flow_role_t *v = &s->roles[i];
        n += v->present && v->parent == parent && (kinds >> v->kind & 1u) && v->order < s->count;
    }
    role_member_t *list = malloc((n + 1) * sizeof(*list));
    if (!list)
        return false;
    n = 0;
    for (size_t i = 0; i < s->count; i++) {
        const flow_role_t *v = &s->roles[i];
        if (v->present && v->parent == parent && (kinds >> v->kind & 1u) && v->order < s->count)
            list[n++] = (role_member_t){v->order, (int)i};
    }
    qsort(list, n, sizeof(*list), member_order);
    *out = list;
    *count = n;
    return true;
}
/* The one role of a lane that `index` selects by position or by name; -1
 * for none or several. */
static int selected(flow_structure_t *s, int parent, unsigned kinds, const flow_ast_expr_t *index)
{
    role_member_t *list;
    size_t count;
    int found = -1;
    if (!members(s, parent, kinds, &list, &count))
        return -1;
    for (size_t ordinal = 0; ordinal < count; ordinal++)
        if (selects(index, ordinal, s->roles[list[ordinal].index].name)) {
            if (found >= 0) {
                found = -1;
                break;
            }
            found = list[ordinal].index;
        }
    free(list);
    return found;
}
static int data_port(flow_structure_t *s, int parent, flow_role_kind_t kind,
                     const flow_ast_expr_t *index)
{
    return selected(s, parent, 1u << kind, index);
}
static int data_endpoint(flow_structure_t *s, int owner, const flow_ast_expr_t *v)
{
    endpoint_ref_t ref;
    int found = -1;
    if (!endpoint_ref(v, &ref))
        return -1;
    const char *name = ref.name, *dir = ref.lane;
    for (size_t i = 0; i < s->count; i++) {
        flow_role_t *p = &s->roles[i];
        if (!p->present || p->parent != owner || !eq(p->name, name))
            continue;
        int at = -1;
        if (!dir &&
            (p->kind == FLOW_ROLE_LOCAL || p->kind == FLOW_ROLE_PIN || p->kind == FLOW_ROLE_POUT))
            at = (int)i;
        if (dir && behavior_kind(p->kind)) {
            int k = eq(dir, "pin")      ? FLOW_ROLE_PIN
                    : eq(dir, "pout")   ? FLOW_ROLE_POUT
                    : eq(dir, "local")  ? FLOW_ROLE_LOCAL
                    : eq(dir, "target") ? FLOW_ROLE_TARGET
                                        : -1;
            if (k >= 0)
                at = data_port(s, (int)i, (flow_role_kind_t)k, ref.index);
        }
        if (at >= 0) {
            if (found >= 0)
                return -1;
            found = at;
        }
    }
    return found;
}
static nmo_status_t wire(flow_structure_t *s, int owner, int from, int to, nmo_flow_report_t *r)
{
    if (from < 0 || to < 0 || from == to)
        return fail(r, "unbound/ambiguous data endpoint");
    flow_role_t *a = &s->roles[from], *b = &s->roles[to];
    if (!nmo_guid_equals(a->type, b->type)) {
        if (b->kind != FLOW_ROLE_TARGET ||
            !nmo_type_guids_compatible(nmo_context_get_type_registry(s->ctx), a->type, b->type))
            return fail(r, "data connection requires identical type GUIDs or a compatible object "
                           "source for a target");
    }
    if (!(((b->kind == FLOW_ROLE_PIN || b->kind == FLOW_ROLE_TARGET) &&
           (a->kind == FLOW_ROLE_PIN || a->kind == FLOW_ROLE_POUT || a->kind == FLOW_ROLE_LOCAL)) ||
          (a->kind == FLOW_ROLE_POUT && (b->kind == FLOW_ROLE_LOCAL || b->kind == FLOW_ROLE_POUT))))
        return fail(r, "unsupported data source/destination direction");
    for (size_t i = 0; i < s->wire_count; i++) {
        flow_wire_t *existing = &s->wires[i];
        if (existing->to != to ||
            (s->roles[owner].native_rtl && b->parent == owner && b->kind == FLOW_ROLE_LOCAL))
            continue;
        return fail(r, "parameter has multiple producers or a value plus an explicit source");
    }
    int at = from;
    for (size_t step = 0; step <= s->wire_count; step++) {
        if (at == to)
            return fail(r, "cyclic parameter reference");
        int prior = -1;
        for (size_t i = 0; i < s->wire_count; i++)
            if (s->wires[i].to == at)
                prior = s->wires[i].from;
        if (prior < 0)
            break;
        at = prior;
    }
    if (s->wire_count == FLOW_STRUCT_TOTAL_LIMIT)
        return fail(r, "data wire limit exceeded");
    flow_wire_t *p = realloc(s->wires, (s->wire_count + 1) * sizeof(*p));
    if (!p)
        return NMO_ERR_NOMEM;
    s->wires = p;
    s->wires[s->wire_count++] = (flow_wire_t){owner, from, to};
    return NMO_OK;
}
static nmo_status_t parameter(flow_structure_t *s, int owner, const flow_ast_item_t *v,
                              size_t *order, nmo_flow_report_t *r)
{
    const flow_ast_expr_t *value = v->as.port.value;
    if (!native_kind(s->roles[owner].kind) && (!declared(v) || !declared(v)[0]))
        return fail(r, "graph data declarations require a nonempty name");
    nmo_guid_t type;
    NMO_RETURN_IF_ERROR(flow_native_type(s->ctx, port_type(v), &type, r));
    flow_role_kind_t kind = lane(v, FLOW_PORT_TARGET)  ? FLOW_ROLE_TARGET
                            : lane(v, FLOW_PORT_IN)    ? FLOW_ROLE_PIN
                            : lane(v, FLOW_PORT_OUT)   ? FLOW_ROLE_POUT
                            : lane(v, FLOW_PORT_LOCAL) ? FLOW_ROLE_LOCAL
                                                       : FLOW_ROLE_SETTING;
    if ((kind == FLOW_ROLE_SETTING || kind == FLOW_ROLE_TARGET) &&
        !native_kind(s->roles[owner].kind))
        return fail(r, "target/setting requires a native BB catalog slot");
    const char *name = declared(v), *tag = kind == FLOW_ROLE_TARGET  ? "target"
                                              : kind == FLOW_ROLE_PIN   ? "pin"
                                              : kind == FLOW_ROLE_POUT  ? "pout"
                                              : kind == FLOW_ROLE_LOCAL ? "local"
                                                                        : "setting";
    flow_buffer_t key = {0};
    if (native_kind(s->roles[owner].kind)) {
        size_t slot = 0;
        for (size_t i = 0; i < s->count; i++)
            slot += s->roles[i].present && s->roles[i].parent == owner && s->roles[i].kind == kind;
        flow_printf(&key, "%s/%s[%zu]/%08x-%08x", s->roles[owner].key, tag, slot, type.d1, type.d2);
    } else
        flow_printf(&key, "%s/%s:%zu:%s/%08x-%08x", s->roles[owner].key, tag, strlen(name), name,
                    type.d1, type.d2);
    int at = key.failed ? -1 : role(s, key.data, kind, name, owner, -1, -1, order, r);
    free(key.data);
    if (at < 0)
        return NMO_ERR_VALIDATION_FAILED;
    s->roles[at].type = type;
    const char *object_role = v->as.port.role.text.data;
    if (object_role) {
        if (!s->roles[owner].native_rtl || kind != FLOW_ROLE_LOCAL ||
            s->protocol < FLOW_NATIVE_FRAME_LEDGER || !nmo_guid_equals(type, CKPGUID_WAVESOUND))
            return fail(r, "invalid private clock binding");
        for (size_t i = 0; i < s->count; ++i) {
            const flow_role_t *p = &s->roles[i];
            if (p->present && p->kind == FLOW_ROLE_CLOCK_WAVE && p->parent == owner &&
                eq(p->name, object_role)) {
                s->roles[at].from = (int)i;
                s->roles[at].object_value = true;
                return NMO_OK;
            }
        }
        return fail(r, "unbound private clock object");
    }
    if (kind != FLOW_ROLE_PIN && kind != FLOW_ROLE_TARGET)
        return flow_native_value(s->ctx, &s->roles[at], value, NULL, r);
    if (value) {
        int holder = native_kind(s->roles[owner].kind) ? s->roles[owner].parent : owner;
        flow_buffer_t b = {0};
        flow_printf(&b, "%s/value", s->roles[at].key);
        int local =
            b.failed ? -1 : role(s, b.data, FLOW_ROLE_LOCAL, b.data, holder, -1, -1, order, r);
        free(b.data);
        if (local < 0)
            return NMO_ERR_VALIDATION_FAILED;
        s->roles[local].type = type;
        NMO_RETURN_IF_ERROR(flow_native_value(s->ctx, &s->roles[local], value, NULL, r));
        return wire(s, holder, local, at, r);
    }
    return NMO_OK;
}
static nmo_status_t native_contract(flow_structure_t *s, int at, flow_ast_items_t items,
                                    nmo_flow_report_t *r)
{
    const nmo_behavior_proto_t *p = s->roles[at].prototype;
    unsigned targets = 0, ins = 0, outs = 0, pins = 0, pouts = 0, li = 0, si = 0, total = 0;
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        bool typed = port_type(v) != NULL;
        if (lane(v, FLOW_PORT_TARGET)) {
            nmo_guid_t actual, expected;
            uint32_t cid = p->compatible_class_id ? p->compatible_class_id : NMO_CID_BEOBJECT;
            if (!(p->behavior_flags & CKBEHAVIOR_TARGETABLE) || targets++ || s->protocol < 5 ||
                nmo_type_registry_class_id_to_guid(nmo_context_get_type_registry(s->ctx), cid,
                                                   &expected) != NMO_OK)
                return fail(r, "target slot requires a v5 targetable catalog signature");
            NMO_RETURN_IF_ERROR(flow_native_type(s->ctx, port_type(v), &actual, r));
            if (!nmo_guid_equals(actual, expected))
                return fail(r, "target parameter type differs from catalog compatible class");
            continue;
        }

        const nmo_behavior_param_desc_t *d = NULL;
        if (lane(v, FLOW_PORT_IN) && !typed) {
            ins++;
            continue;
        }
        if (lane(v, FLOW_PORT_OUT) && !typed) {
            outs++;
            continue;
        }
        if (lane(v, FLOW_PORT_IN) && pins < p->input_param_count)
            d = &p->input_params[pins++];
        else if (lane(v, FLOW_PORT_OUT) && pouts < p->output_param_count)
            d = &p->output_params[pouts++];
        else if ((lane(v, FLOW_PORT_LOCAL) || lane(v, FLOW_PORT_SETTING)) &&
                 total < p->local_param_count + p->setting_count) {
            bool setting =
                p->local_order && p->local_order_count == p->local_param_count + p->setting_count
                    ? p->local_order[total] != 0
                    : total >= p->local_param_count;
            total++;
            if (setting != lane(v, FLOW_PORT_SETTING))
                return fail(r, "native local/setting declaration order differs from catalog");
            if (setting && si < p->setting_count)
                d = &p->settings[si++];
            else if (!setting && li < p->local_param_count)
                d = &p->local_params[li++];
        }
        if (!d)
            return fail(r, "exact native body differs from catalog parameter signature");
        nmo_guid_t type;
        NMO_RETURN_IF_ERROR(flow_native_type(s->ctx, port_type(v), &type, r));
        bool typed_identity = s->roles[at].parent >= 0 &&
            s->roles[s->roles[at].parent].native_rtl &&
            nmo_guid_equals(p->guid, NMO_GUID(0x15151652u, 0xaeefffd5u)) &&
            (nmo_guid_equals(type, CKPGUID_INT) || nmo_guid_equals(type, CKPGUID_BOOL));
        bool typed_switch = s->roles[at].parent >= 0 && s->roles[s->roles[at].parent].native_rtl &&
            lane(v, FLOW_PORT_IN) &&
            nmo_guid_equals(p->guid, NMO_GUID(0x4c42aace, 0x1da45635)) &&
            nmo_guid_equals(d->type_guid, CKPGUID_FLOAT) &&
            nmo_guid_equals(type, CKPGUID_INT);
        bool typed_time = s->roles[at].parent >= 0 && s->roles[s->roles[at].parent].native_rtl &&
            s->protocol >= FLOW_NATIVE_TIME_LEDGER && nmo_guid_equals(type, CKPGUID_TIME) &&
            nmo_guid_equals(d->type_guid, CKPGUID_FLOAT) &&
            (nmo_guid_equals(p->guid, NMO_GUID(0x15151652u, 0xaeefffd5u)) ||
             nmo_guid_equals(p->guid, NMO_GUID(0x55bc3115u, 0x1dfe1e40u)) ||
             nmo_guid_equals(p->guid, NMO_GUID(0x17d66d26u, 0x726b7decu)));
        if (!nmo_guid_equals(type, d->type_guid) && !typed_identity && !typed_switch && !typed_time)
            return fail(r, "exact native parameter type differs from catalog");
    }
    bool implicit_wait_owner = s->protocol >= FLOW_NATIVE_RECEPTION_LEDGER &&
        s->roles[at].parent >= 0 && s->roles[s->roles[at].parent].native_rtl &&
        nmo_guid_equals(p->guid, NMO_GUID(FLOW_NATIVE_WAIT_MESSAGE_D1, FLOW_NATIVE_WAIT_MESSAGE_D2));
    unsigned required_targets = (p->behavior_flags & CKBEHAVIOR_TARGETABLE) ? 1u : 0u;
    return (targets == required_targets || (implicit_wait_owner && !targets)) &&
                   ins == p->input_count && outs == p->output_count &&
                   pins == p->input_param_count && pouts == p->output_param_count &&
                   li == p->local_param_count && si == p->setting_count
               ? NMO_OK
               : fail(r, "exact native body omits catalog ports or storage");
}
static int port(flow_structure_t *s, int parent, bool output, const flow_ast_expr_t *index)
{
    return selected(s, parent, 1u << (output ? FLOW_ROLE_OUT : FLOW_ROLE_IN), index);
}
static int endpoint(flow_structure_t *s, int owner, const flow_ast_expr_t *v, bool from)
{
    endpoint_ref_t ref;
    if (!endpoint_ref(v, &ref))
        return -1;
    const char *name = ref.name, *direction = ref.lane;
    int found = -1;
    for (size_t i = 0; i < s->count; ++i) {
        flow_role_t *p = &s->roles[i];
        if (!p->present || p->parent != owner || !eq(p->name, name))
            continue;
        if (!direction && p->kind == (from ? FLOW_ROLE_IN : FLOW_ROLE_OUT)) {
            if (found >= 0)
                return -1;
            found = (int)i;
        } else if (direction && behavior_kind(p->kind) && eq(direction, from ? "out" : "in")) {
            int at = port(s, (int)i, from, ref.index);
            if (at < 0 || found >= 0)
                return -1;
            found = at;
        }
    }
    return found;
}
static int add_link(flow_structure_t *s, int parent, int from, int to, size_t *order,
                    nmo_flow_report_t *r)
{
    if (from < 0 || to < 0) {
        fail(r, "control endpoint is unbound, ambiguous or has the wrong direction");
        return -1;
    }
    flow_buffer_t b = {0};
    flow_printf(&b, "%s/link:%zu:%s>%zu:%s", s->roles[parent].key, strlen(s->roles[from].key),
                s->roles[from].key, strlen(s->roles[to].key), s->roles[to].key);
    int index = b.failed ? -1 : role(s, b.data, FLOW_ROLE_LINK, NULL, parent, from, to, order, r);
    free(b.data);
    return index;
}
static nmo_status_t graph(flow_structure_t *s, int owner, flow_ast_items_t items, size_t *order,
                          unsigned depth, nmo_flow_report_t *r)
{
    if (depth > 32)
        return fail(r, "graph nesting limit exceeded");
    if (flow_behavior_items(items)) {
        if (s->protocol < FLOW_NATIVE_RTL_LEDGER || s->roles[owner].kind != FLOW_ROLE_GRAPH)
            return fail(r, "native scalar RTL requires a native RTL graph ledger");
        const nmo_type_registry_t *types = nmo_context_get_type_registry(s->ctx);
        const nmo_type_descriptor_t *integer = nmo_type_registry_find_by_guid(types, CKPGUID_INT);
        const nmo_type_descriptor_t *boolean = nmo_type_registry_find_by_guid(types, CKPGUID_BOOL);
        if (!integer || !boolean || integer->size != 4 || boolean->size != 4 ||
            integer->category != NMO_TYPE_CATEGORY_SCALAR ||
            boolean->category != NMO_TYPE_CATEGORY_SCALAR)
            return flow_error(
                r, NMO_ERR_NOT_SUPPORTED,
                "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires fixed int/bool Locals");
        /* The behavior becomes the declarations of an ordinary graph. */
        flow_arena_t arena = {0};
        flow_ast_items_t lowered;
        nmo_status_t status = flow_native_rtl_lower(s->ctx, s->standalone ? NULL : s->origin,
                                                     s->protocol, items, &arena, &lowered,
                                                     &s->roles[owner].transition_limit, r);
        if (status == NMO_OK) {
            s->roles[owner].native_rtl = true;
            status = graph(s, owner, lowered, order, depth, r);
        }
        flow_arena_release(&arena);
        return status;
    }
    /* Predeclare graphs, native nodes and ports; connect order is explicit. */
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        if (v->kind == FLOW_ITEM_CONNECT)
            continue;
        const char *name = declared(v);
        if (!name)
            return fail(r, "unnamed structural declaration");
        for (size_t j = 0; j < s->count; ++j)
            if (!native_kind(s->roles[owner].kind) && s->roles[j].present &&
                s->roles[j].parent == owner && eq(s->roles[j].name, name))
                return fail(r, "duplicate name in instantiated graph");
        int at = -1;
        bool in = lane(v, FLOW_PORT_IN), out = lane(v, FLOW_PORT_OUT);
        if ((in || out) && !port_type(v)) {
            const char *tag = in ? "input" : "output";
            flow_role_kind_t kind = in ? FLOW_ROLE_IN : FLOW_ROLE_OUT;
            if (owner == s->root && !s->standalone) {
                flow_buffer_t b = {0};
                flow_printf(&b, "graph.%s", tag);
                at = b.failed ? -1 : role(s, b.data, kind, name, owner, -1, -1, order, r);
                free(b.data);
            } else
                at = named_role(s, owner, tag, name, kind, order, r);
        } else if (v->kind == FLOW_ITEM_CLOCK_WAVE && s->roles[owner].native_rtl &&
                   s->protocol >= FLOW_NATIVE_FRAME_LEDGER) {
            at = named_role(s, owner, "clock_wave", name, FLOW_ROLE_CLOCK_WAVE, order, r);
        } else if (v->kind == FLOW_ITEM_PORT) {
            NMO_RETURN_IF_ERROR(parameter(s, owner, v, order, r));
            if (flow_storage_size(s) > 16u * 1024u * 1024u)
                return fail(r, "region storage exceeds 16 MiB");
            continue;
        } else if (v->kind == FLOW_ITEM_GRAPH || v->kind == FLOW_ITEM_NODE) {
            bool node = v->kind == FLOW_ITEM_NODE;
            const char *qualifier = NULL;
            const nmo_behavior_proto_t *proto =
                node ? flow_native_find(s->ctx, prototype_name(v, &qualifier)) : NULL;
            if (node && (!proto || (qualifier && !eq(qualifier, "virtools"))))
                return fail(r, "unknown or ambiguous native prototype");
            bool nop = proto && nmo_guid_equals(proto->guid, NMO_GUID(0x302561C4, 0x0D282980));
            if (proto && !nop) {
                flow_buffer_t b = {0};
                flow_printf(&b, "%s/node:%zu:%s/%08x-%08x", s->roles[owner].key, strlen(name), name,
                            proto->guid.d1, proto->guid.d2);
                at = b.failed ? -1
                              : role(s, b.data, FLOW_ROLE_NATIVE, name, owner, -1, -1, order, r);
                free(b.data);
            } else
                at = named_role(s, owner, node ? "node" : "graph", name,
                                node ? FLOW_ROLE_NOP : FLOW_ROLE_GRAPH, order, r);
            if (at >= 0) {
                flow_ast_items_t body = {0};
                nmo_status_t status = NMO_OK;
                if (!flow_ast_item_children(v, &body))
                    body = (flow_ast_items_t){0};
                s->roles[at].prototype = proto;
                if (node && s->roles[owner].native_rtl && v->as.node.prioritized)
                    s->roles[at].priority = (int)v->as.node.priority;
                if (status == NMO_OK && proto)
                    status = native_contract(s, at, body, r);
                if (status == NMO_OK)
                    status = graph(s, at, body, order, depth + 1, r);
                NMO_RETURN_IF_ERROR(status);
            }
        } else
            return fail(r, "unsupported graph statement after elaboration");
        if (at < 0)
            return r->detail[0] ? NMO_ERR_VALIDATION_FAILED : NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        if (v->kind != FLOW_ITEM_CONNECT)
            continue;
        int a = endpoint(s, owner, v->as.connect.from, true),
            b = endpoint(s, owner, v->as.connect.to, false);
        if (a >= 0 && b >= 0) {
            if (add_link(s, owner, a, b, order, r) < 0)
                return NMO_ERR_VALIDATION_FAILED;
        } else
            NMO_RETURN_IF_ERROR(wire(s, owner, data_endpoint(s, owner, v->as.connect.from),
                                     data_endpoint(s, owner, v->as.connect.to), r));
    }
    return NMO_OK;
}
/* The declarations of a root that has a body. */
static flow_ast_items_t root_items(const flow_ast_root_t *root)
{
    switch (root->kind) {
    case FLOW_ROOT_OVERLAY:
        return root->as.overlay.items;
    case FLOW_ROOT_MODULE:
        return root->as.module.items;
    case FLOW_ROOT_SCRIPT:
    case FLOW_ROOT_INSTANCE:
    case FLOW_ROOT_EXACT_SCRIPT:
        return root->as.script.items;
    default:
        return (flow_ast_items_t){0};
    }
}
/* Whether one end of a boundary connection is the given port of the graph. */
static bool boundary(const flow_ast_expr_t *e, const char *graph, const char *direction,
                     const char *port_name)
{
    endpoint_ref_t ref;
    return endpoint_ref(e, &ref) && eq(ref.name, graph) && eq(ref.lane, direction) &&
           selects(ref.index, 0, port_name);
}
static nmo_status_t build(flow_structure_t *s, const flow_ast_t *ast, nmo_flow_report_t *r)
{
    free(s->wires);
    s->wires = NULL;
    s->wire_count = 0;
    for (size_t i = 0; i < s->count; ++i) {
        s->roles[i].present = s->roles[i].native_rtl = false;
        s->roles[i].id = 0;
    }
    flow_ast_items_t items = ast->root_count == 1 ? root_items(ast->roots[0]) : (flow_ast_items_t){0};
    if (ast->root_count != 1 || items.count != 7 || items.data[4]->kind != FLOW_ITEM_GRAPH)
        return fail(r, "region must lower to an anchored graph unit");
    const flow_ast_item_t *g = items.data[4];
    flow_ast_items_t body = g->as.graph.items;
    const flow_ast_item_t *node = body.count > 2 ? body.data[2] : NULL;
    const char *qualifier = NULL, *graph_name = g->as.graph.name.text.data;
    s->legacy_single = s->seeded && body.count == 5 && node && node->kind == FLOW_ITEM_NODE &&
                       eq(prototype_name(node, &qualifier), "Nop");
    size_t order = 0;
    s->root = role(s, "graph", FLOW_ROLE_GRAPH, graph_name, -1, -1, -1, &order, r);
    if (s->root < 0)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(graph(s, s->root, body, &order, 0, r));
    s->in = s->out = -1;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].parent == s->root) {
            if (s->roles[i].kind == FLOW_ROLE_IN) {
                if (s->in >= 0)
                    return fail(r, "bridge graph requires exactly one pulse input");
                s->in = (int)i;
            }
            if (s->roles[i].kind == FLOW_ROLE_OUT) {
                if (s->out >= 0)
                    return fail(r, "bridge graph requires exactly one pulse output");
                s->out = (int)i;
            }
        }
    if (s->in < 0 || s->out < 0)
        return fail(r, "bridge graph requires one input and one output");
    const flow_ast_item_t *entry = items.data[5], *exit = items.data[6];
    if (entry->kind != FLOW_ITEM_CONNECT || exit->kind != FLOW_ITEM_CONNECT ||
        !boundary(entry->as.connect.to, graph_name, "in", s->roles[s->in].name) ||
        !boundary(exit->as.connect.from, graph_name, "out", s->roles[s->out].name))
        return fail(r, "region boundary must select its unique pulse input/output");
    s->incoming = role(s, "link.incoming", FLOW_ROLE_LINK, NULL, -1, -1, s->in, &order, r);
    s->outgoing = role(s, "link.outgoing", FLOW_ROLE_LINK, NULL, -1, s->out, -1, &order, r);
    return s->incoming >= 0 && s->outgoing >= 0 ? NMO_OK : NMO_ERR_NOMEM;
}
/* Build from the text of a region. */
static nmo_status_t build_source(flow_structure_t *s, const char *source, nmo_flow_report_t *r)
{
    flow_ast_t *tree = flow_region_parse(source, r);
    if (!tree)
        return NMO_ERR_INVALID_ARGUMENT;
    nmo_status_t status = build(s, tree, r);
    flow_ast_destroy(tree);
    return status;
}
/* A synthetic ONE-Nop body reuses the established anchor/reference gate only.
 * The actual instantiated topology has its own independent role oracle. */
static flow_ast_t *anchor_ast(const flow_ast_t *ast, nmo_flow_report_t *r)
{
    static const char unit[] =
        "overlay Probe on script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:link="
        "edge(src.out[0],dst.in[0],delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate:pulse;out Done:pulse;node relay:Nop exact {in Activate:pulse;out Done:pulse;}connect "
        "Activate -> relay.in[0];connect relay.out[0] -> Done;}connect src.out[0] -> "
        "bridge.in[0];connect bridge.out[0] -> dst.in[0];}";
    const flow_ast_root_t *root = ast->root_count ? ast->roots[0] : NULL;
    if (!root || root->kind != FLOW_ROOT_OVERLAY || root->as.overlay.items.count < 7 ||
        root->as.overlay.items.data[4]->kind != FLOW_ITEM_GRAPH ||
        root->as.overlay.items.data[5]->kind != FLOW_ITEM_CONNECT ||
        root->as.overlay.items.data[6]->kind != FLOW_ITEM_CONNECT)
        return NULL;
    flow_ast_t *d = flow_source_parse(unit, strlen(unit), r);
    if (!d)
        return NULL;
    /* The probe borrows the region's own declarations, which outlive it. */
    flow_ast_root_t *probe = d->roots[0];
    flow_ast_item_t **orig = root->as.overlay.items.data, **list = probe->as.overlay.items.data;
    probe->name = root->name;
    probe->as.overlay.selector = root->as.overlay.selector;
    probe->attributes = root->attributes;
    probe->attribute_count = root->attribute_count;
    for (size_t i = 0; i < 4; ++i)
        list[i] = orig[i];
    list[4]->as.graph.name = orig[4]->as.graph.name;
    /* The boundary may name its port by label; the probe's has only one. */
    flow_ast_expr_t *first = list[5]->as.connect.to->as.path.postfix[0].as.port.index;
    for (size_t i = 5; i < 7; ++i) {
        const flow_ast_expr_t *written = i == 5 ? orig[i]->as.connect.to : orig[i]->as.connect.from;
        flow_ast_item_t *edge = flow_arena_alloc(&d->arena, sizeof(*edge));
        flow_ast_expr_t *end = flow_arena_alloc(&d->arena, sizeof(*end));
        size_t steps = written->kind == FLOW_EXPR_PATH ? written->as.path.count : 0;
        flow_ast_postfix_t *postfix =
            flow_arena_alloc(&d->arena, (steps ? steps : 1) * sizeof(*postfix));
        if (!edge || !end || !postfix) {
            flow_ast_destroy(d);
            return NULL;
        }
        *edge = *orig[i];
        *end = *written;
        if (steps) {
            memcpy(postfix, written->as.path.postfix, steps * sizeof(*postfix));
            if (postfix[steps - 1].kind == FLOW_POSTFIX_PORT)
                postfix[steps - 1].as.port.index = first;
            end->as.path.postfix = postfix;
        }
        if (i == 5)
            edge->as.connect.to = end;
        else
            edge->as.connect.from = end;
        list[i] = edge;
    }
    return d;
}
static uint32_t fixed_array_target(nmo_object_repository_t *repo, nmo_object_id_t id)
{
    for (unsigned depth = 0; id && depth < 32; ++depth) {
        const nmo_object_t *o = object(repo, id);
        if (!o || !o->state)
            break;
        if (o->class_id == NMO_CID_PARAMETERIN) {
            id = nmo_parameterin_source_id(o->state);
            continue;
        }
        if (o->class_id == NMO_CID_PARAMETERLOCAL || o->class_id == NMO_CID_PARAMETER) {
            const nmo_parameter_state_t *p = o->state;
            if (nmo_guid_equals(p->type_guid, CKPGUID_DATAARRAY))
                return flow_file_id(repo, nmo_parameter_object_id(p));
        }
        break;
    }
    return 0; /* No statically known target. */
}
static bool native_peer_conflict(const nmo_script_model_t *model, nmo_object_repository_t *repo,
                                 const nmo_script_node_t *node, const flow_structure_t *s,
                                 unsigned depth)
{
    if (!node || depth > 32)
        return true;
    if ((node->flags & CKBEHAVIOR_USEFUNCTION) && node->compatible_class_id == NMO_CID_DATAARRAY) {
        const nmo_object_t *o = object(repo, node->id);
        uint32_t target = o && o->state
                              ? fixed_array_target(repo, nmo_behavior_target_parameter_id(o->state))
                              : 0;
        bool reads_only = nmo_guid_equals(node->prototype_guid, NMO_GUID(0x33b99f51u, 0x07d95c45u));
        for (size_t i = 0; i < s->resource_effect_count; ++i)
            if (s->resource_effects[i].column >= 0 &&
                (!target || target == s->resource_effects[i].file_id) &&
                (!reads_only || s->resource_effects[i].write))
                return true;
    }
    size_t count;
    const nmo_object_id_t *children = nmo_script_model_children(model, &count);
    for (size_t i = 0; i < node->child_count; ++i)
        if (native_peer_conflict(model, repo,
                                 nmo_script_model_find_node(model, children[node->first_child + i]),
                                 s, depth + 1))
            return true;
    return false;
}
static nmo_status_t check_native_array_peers(nmo_workspace_t *w, const flow_plan_t *plan,
                                             const flow_structure_t *s, nmo_flow_report_t *r)
{
    if (!s->resource_effect_count)
        return NMO_OK;
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    const nmo_object_t *source = file(repo, plan->source_file_id);
    if (!source)
        return NMO_ERR_VALIDATION_FAILED;
    nmo_script_model_t *model = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_model_build(w, &model));
    size_t count;
    const nmo_script_link_t *const *links =
        nmo_script_model_links_from_io(model, source->id, &count);
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < count; ++i) {
        const nmo_script_link_t *link = links[i];
        if (flow_file_id(repo, link->id) == plan->link_file_id)
            continue;
        const nmo_script_node_t *peer = nmo_script_model_find_node(model, link->target_node_id);
        if (native_peer_conflict(model, repo, peer, s, 0)) {
            status =
                flow_error(r, NMO_ERR_VALIDATION_FAILED,
                           "E_FLOW_RTL_ARRAY: unordered native array effect on a sibling branch");
            break;
        }
    }
    nmo_script_model_destroy(model);
    return status;
}
static const flow_resource_effect_t *conflicting_regions(const flow_structure_t *a, const flow_structure_t *b)
{
    for (size_t i = 0; i < a->resource_effect_count; ++i)
        for (size_t j = 0; j < b->resource_effect_count; ++j) {
            const flow_resource_effect_t *x = &a->resource_effects[i], *y = &b->resource_effects[j];
            if (x->file_id == y->file_id && x->column == y->column && (x->write || y->write))
                return x;
        }
    return NULL;
}
static nmo_status_t plan(nmo_workspace_t *w, const char *sha, flow_region_item_t *v,
                         nmo_flow_report_t *r)
{
    flow_plan_dispose(&v->plan);
    flow_ast_t *ast = flow_region_parse(v->source, r);
    if (!ast)
        return NMO_ERR_INVALID_ARGUMENT;
    char *canonical = NULL;
    size_t canonical_size = 0;
    nmo_status_t printed = flow_source_print(ast, &canonical, &canonical_size);
    bool exact = printed == NMO_OK && canonical && !strcmp(canonical, v->source);
    free(canonical);
    if (!exact) {
        flow_ast_destroy(ast);
        return printed == NMO_OK ? fail(r, "noncanonical structural region declaration") : printed;
    }
    if (!v->structure) {
        v->structure = calloc(1, sizeof(*v->structure));
        if (!v->structure) {
            flow_ast_destroy(ast);
            return NMO_ERR_NOMEM;
        }
    }
    v->structure->ctx = nmo_document_get_context(nmo_workspace_get_document(w));
    v->structure->resource_effect_count = 0;
    v->structure->origin = nmo_document_get_repository(nmo_workspace_get_document(w));
    nmo_status_t status = build(v->structure, ast, r);
    v->structure->origin = NULL;
    flow_ast_t *probe = status == NMO_OK ? anchor_ast(ast, r) : NULL;
    nmo_flow_report_t bound = {0};
    if (status == NMO_OK)
        status =
            probe ? flow_plan_structure(w, sha, probe, &v->plan, &bound) : NMO_ERR_INVALID_ARGUMENT;
    if (status != NMO_OK && bound.detail[0])
        flow_error(r, status, "%s", bound.detail);
    if (status == NMO_OK && v->active)
        status = check_native_array_peers(w, &v->plan, v->structure, r);
    if (status == NMO_OK)
        status = flow_storage_bind(w, v->structure, v->plan.link_file_id, r);
    if (status == NMO_OK) {
        flow_structure_t *s = v->structure;
        free(v->plan.graph_in);
        v->plan.graph_in = strdup(s->roles[s->in].name);
        free(v->plan.graph_out);
        v->plan.graph_out = strdup(s->roles[s->out].name);
        v->plan.structure = s;
        flow_buffer_t key = {0};
        const char *overlay = ast->roots[0]->name.text.data, *name = v->plan.graph_name;
        flow_printf(&key, "script:%u/overlay:%zu:%s/graph:%zu:%s", v->plan.root_file_id,
                    strlen(overlay), overlay, strlen(name), name);
        char actual[65];
        flow_sha256(key.data, key.size, actual);
        free(key.data);
        if (v->key[0] && strcmp(v->key, actual))
            status = fail(r, "region identity disagrees with its instantiated path");
        else
            memcpy(v->key, actual, 65);
        flow_sha256(v->source, strlen(v->source), v->plan.region.after_sha256);
    }
    flow_ast_destroy(probe);
    flow_ast_destroy(ast);
    return status;
}
static nmo_status_t seed_roles(nmo_context_t *ctx, flow_region_item_t *item, nmo_flow_report_t *r)
{
    flow_structure_t expected = {.ctx = ctx};
    nmo_status_t status = build_source(&expected, item->seed_source, r);
    if (status == NMO_OK && expected.count != 10)
        status = fail(r, "v2 seed does not describe ten bridge roles");
    if (status == NMO_OK && !item->structure) {
        item->structure = calloc(1, sizeof(*item->structure));
        if (!item->structure)
            status = NMO_ERR_NOMEM;
        else {
            *item->structure = expected;
            memset(&expected, 0, sizeof(expected));
        }
    }
    if (status == NMO_OK) {
        flow_structure_t *s = item->structure;
        if (s->count < 10)
            status = fail(r, "incomplete legacy role seed");
        for (size_t i = 0; i < 10 && status == NMO_OK; ++i) {
            if (expected.count && (!eq(s->roles[i].key, expected.roles[i].key) ||
                                   s->roles[i].kind != expected.roles[i].kind))
                status = fail(r, "legacy role path differs from its original seed");
            if (s->roles[i].file_id && s->roles[i].file_id != item->ids[i])
                status = fail(r, "legacy role ID differs from its original allocation");
            s->roles[i].file_id = item->ids[i];
        }
        s->seeded = true;
    }
    for (size_t i = 0; i < expected.count; ++i) {
        free(expected.roles[i].key);
        free(expected.roles[i].name);
    }
    free(expected.roles);
    return status;
}
nmo_status_t flow_structure_prepare(nmo_workspace_t *w, const char *sha, flow_catalog_t *c,
                                    nmo_flow_report_t *r)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    uint64_t highest = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        uint32_t id = nmo_object_repository_get_by_index(repo, i)->file_id;
        if (id > highest)
            highest = id;
    }
    flow_catalog_t *seeds = calloc(1, sizeof(*seeds));
    if (!seeds)
        return NMO_ERR_NOMEM;
    bool ended = false;
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < c->count; ++i) {
        flow_region_item_t *v = &c->items[i];
        if (!v->seed_source) {
            ended = true;
            continue;
        }
        if (ended) {
            status = fail(r, "legacy seeds must form the original ledger prefix");
            break;
        }
        flow_region_item_t *s = &seeds->items[seeds->count++];
        s->source = v->seed_source;
        s->legacy = v->legacy;
        memcpy(s->ids, v->ids, sizeof(s->ids));
    }
    if (status == NMO_OK)
        status = flow_catalog_prepare(w, sha, seeds, r);
    for (size_t i = 0; i < seeds->count && status == NMO_OK; ++i) {
        flow_region_item_t *v = &c->items[i];
        memcpy(v->ids, seeds->items[i].ids, sizeof(v->ids));
        for (size_t j = 0; j < 10; ++j)
            if (v->ids[j] > highest)
                highest = v->ids[j];
        status = seed_roles(nmo_document_get_context(nmo_workspace_get_document(w)), v, r);
    }
    flow_role_pool_t pool;
    size_t total = 0, storage_total = 0;
    if (c->count && !flow_region_role_pool(&pool, highest, FLOW_REGION_LIMIT,
                                          FLOW_ROLE_LIMIT, region_role_limit(c->protocol)))
        status = fail(r, "persistent structure role identity space exhausted");
    for (size_t i = 0; i < c->count && status == NMO_OK; ++i) {
        flow_region_item_t *v = &c->items[i];
        if (c->protocol == 3) {
            flow_ast_t *source = flow_region_parse(v->source, r);
            bool native = source && flow_source_uses_native(source);
            flow_ast_destroy(source);
            if (!source) {
                status = NMO_ERR_INVALID_ARGUMENT;
                break;
            }
            if (native) {
                status = fail(r, "v3 profile does not authorize native parameter structure");
                break;
            }
            if (v->structure)
                for (size_t j = 0; j < v->structure->count; j++)
                    if (v->structure->roles[j].kind > FLOW_ROLE_LINK) {
                        status = fail(r, "v3 profile does not authorize native role kinds");
                        break;
                    }
            if (status != NMO_OK)
                break;
        }
        if (!v->structure) {
            v->structure = calloc(1, sizeof(*v->structure));
            if (!v->structure) {
                status = NMO_ERR_NOMEM;
                break;
            }
        }
        v->structure->protocol = c->protocol;
        if (!v->structure->value_arena)
            v->structure->value_arena = nmo_arena_create(NULL, 4096);
        if (!v->structure->value_arena) {
            status = NMO_ERR_NOMEM;
            break;
        }
        nmo_arena_reset(v->structure->value_arena);
        status = plan(w, sha, v, r);
        if (status != NMO_OK)
            break;
        storage_total += flow_storage_size(v->structure);
        if (storage_total > 64u * 1024u * 1024u) {
            status = fail(r, "catalog storage exceeds 64 MiB");
            break;
        }
        if (v->seed_source &&
            !eq(v->plan.region.before_sha256, seeds->items[i].plan.region.before_sha256)) {
            status = fail(r, "instantiated region retargeted its legacy consumed anchor");
            break;
        }
        flow_structure_t *s = v->structure;
        total += s->count;
        if (total > FLOW_STRUCT_TOTAL_LIMIT) {
            status = fail(r, "total cumulative role limit exceeded");
            break;
        }
        for (size_t j = 0; j < s->count && status == NMO_OK; ++j) {
            flow_role_t *p = &s->roles[j];
            /* Allocate additional entries after every legacy region stride. */
            uint32_t expected = v->seed_source && j < 10 ? v->ids[j]
                                : eq(p->key, "link.incoming")
                                    ? v->plan.link_file_id
                                    : flow_region_role_id(&pool, i, j);
            if (p->file_id && p->file_id != expected)
                status = fail(r, "role ID disagrees with its reserved region birth slot");
            p->file_id = expected;
            for (size_t k = 0; k < j; ++k)
                if (eq(p->key, s->roles[k].key))
                    status = fail(r, "duplicate persistent role key");
        }
        memset(v->plan.region.created_file_ids, 0, sizeof(v->plan.region.created_file_ids));
        for (size_t j = 0; j < s->count && j < 10; ++j)
            v->plan.region.created_file_ids[j] = s->roles[j].file_id;
        v->plan.region.identities_planned = true;
        for (size_t j = 0; j < i && status == NMO_OK; ++j) {
            flow_region_item_t *other = &c->items[j];
            if (eq(other->key, v->key))
                status = fail(r, "duplicate region key");
            if (v->active && other->active && v->plan.root_file_id == other->plan.root_file_id &&
                (v->plan.link_file_id == other->plan.link_file_id ||
                 eq(v->plan.graph_name, other->plan.graph_name)))
                status = fail(r, "overlapping active regions");
            const flow_resource_effect_t *conflict = v->active && other->active
                ? conflicting_regions(s, other->structure) : NULL;
            if (conflict)
                status = flow_error(r, NMO_ERR_VALIDATION_FAILED,
                    conflict->column < 0
                        ? "E_FLOW_RTL_CONFLICT: active regions share entity file_id=%u"
                        : "E_FLOW_RTL_ARRAY: conflicting accesses in active regions (file_id=%u)",
                    conflict->file_id);
            if (v->active && other->active)
                for (size_t a = 0; a < s->count; ++a)
                    if (s->roles[a].present)
                        for (size_t b = 0; b < other->structure->count; ++b)
                            if (other->structure->roles[b].present &&
                                s->roles[a].file_id == other->structure->roles[b].file_id)
                                status = fail(r, "overlapping live role identities");
        }
    }
    for (size_t i = 0; i < seeds->count; ++i)
        seeds->items[i].source = NULL;
    flow_catalog_dispose(seeds);
    free(seeds);
    return status;
}
static const char *kinds[] = {"graph", "nop",     "input",           "output",
                              "link",  "native",  "parameter_input", "parameter_output",
                              "local", "setting", "target", "clock_wave"};
yyjson_mut_val *flow_structure_roles_write(yyjson_mut_doc *doc, const flow_region_item_t *v)
{
    yyjson_mut_val *roles = yyjson_mut_arr(doc);
    flow_structure_t *s = v->structure;
    for (size_t i = 0; i < s->count; ++i) {
        const flow_role_t *p = &s->roles[i];
        yyjson_mut_val *o = yyjson_mut_obj(doc);
        bool ok = yyjson_mut_obj_add_strcpy(doc, o, "role", p->key) &&
                  yyjson_mut_obj_add_str(doc, o, "kind", kinds[p->kind]) &&
                  yyjson_mut_obj_add_uint(doc, o, "file_id", p->file_id) &&
                  yyjson_mut_obj_add_bool(doc, o, "present", p->present) &&
                  yyjson_mut_arr_append(roles, o);
        if (!ok)
            return NULL;
    }
    return roles;
}
nmo_status_t flow_structure_roles_read(yyjson_val *value, flow_region_item_t *v, unsigned protocol,
                                       nmo_flow_report_t *r)
{
    if (protocol < 3 || !yyjson_is_arr(value) || !yyjson_arr_size(value) ||
        yyjson_arr_size(value) > region_role_limit(protocol))
        return fail(r, "invalid persistent structure role ledger");
    v->structure = calloc(1, sizeof(*v->structure));
    if (!v->structure)
        return NMO_ERR_NOMEM;
    flow_structure_t *s = v->structure;
    s->count = yyjson_arr_size(value);
    s->roles = calloc(s->count, sizeof(*s->roles));
    if (!s->roles) {
        s->count = 0;
        return NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < s->count; ++i) {
        yyjson_val *o = yyjson_arr_get(value, i);
        const char *key = yyjson_get_str(yyjson_obj_get(o, "role")),
                   *kind = yyjson_get_str(yyjson_obj_get(o, "kind"));
        uint64_t id = yyjson_get_uint(yyjson_obj_get(o, "file_id"));
        if (!key || !key[0] || !id || id >= UINT32_MAX ||
            !yyjson_is_uint(yyjson_obj_get(o, "file_id")) ||
            !yyjson_is_bool(yyjson_obj_get(o, "present")))
            return fail(r, "malformed role record");
        size_t k = 0;
        for (; k < sizeof(kinds) / sizeof(*kinds); ++k)
            if (eq(kind, kinds[k]))
                break;
        if (k == sizeof(kinds) / sizeof(*kinds) ||
            (k == FLOW_ROLE_CLOCK_WAVE && protocol < FLOW_NATIVE_FRAME_LEDGER))
            return fail(r, "unknown role kind");
        s->roles[i].key = strdup(key);
        s->roles[i].kind = (flow_role_kind_t)k;
        s->roles[i].file_id = (uint32_t)id;
        if (!s->roles[i].key)
            return NMO_ERR_NOMEM;
    }
    return NMO_OK;
}
static nmo_status_t apply_roles(nmo_script_edit_tx_t *tx, nmo_object_repository_t *repo,
                                uint32_t root_id, flow_plan_t *p, nmo_flow_report_t *r)
{
    flow_structure_t *s = p->structure;
    size_t count = flow_structure_count(&(flow_region_item_t){.structure = s});
    for (size_t ordinal = 0; ordinal < count; ++ordinal)
        for (size_t i = 0; i < s->count; ++i) {
            flow_role_t *v = &s->roles[i];
            if (!v->present || v->order != ordinal || v->kind == FLOW_ROLE_LINK)
                continue;
            uint32_t parent = v->parent < 0 ? root_id : s->roles[v->parent].id;
            nmo_status_t status = NMO_OK;
            if (!parent && !(s->standalone && (int)i == s->root))
                return fail(r, "role parent was not allocated");
            if (v->kind == FLOW_ROLE_GRAPH)
                status = nmo_script_edit_add_graph(tx, parent, v->name, &v->id);
            else if (native_kind(v->kind)) {
                nmo_script_edit_add_node_options_t options = {.exact_structure = true};
                status = nmo_script_edit_add_node_ex(tx, parent, v->prototype->guid, v->name,
                                                     &options, &v->id);
                if (status == NMO_OK && v->priority) {
                    nmo_script_edit_attributes_t attributes;
                    status = nmo_script_edit_get_attributes(nmo_script_edit_workspace(tx), v->id,
                                                            &attributes);
                    if (status == NMO_OK) {
                        attributes.priority = v->priority;
                        status = nmo_script_edit_set_attributes(tx, v->id, &attributes);
                    }
                }
            } else if (v->kind == FLOW_ROLE_CLOCK_WAVE) {
                nmo_object_create_desc_t desc = {.class_id = NMO_CID_WAVESOUND, .name = v->name};
                status = nmo_object_edit_create(nmo_script_edit_workspace_edit(tx), &desc, &v->id);
                if (status == NMO_OK)
                    nmo_script_edit_mark(tx, NMO_WORKSPACE_EDIT_OBJECT_STATE |
                                            NMO_WORKSPACE_EDIT_REFERENCES);
            } else if (v->kind >= FLOW_ROLE_PIN) {
                nmo_script_edit_parameter_kind_t kind =
                    v->kind == FLOW_ROLE_TARGET  ? NMO_SCRIPT_EDIT_PARAM_TARGET
                    : v->kind == FLOW_ROLE_PIN   ? NMO_SCRIPT_EDIT_PARAM_IN
                    : v->kind == FLOW_ROLE_POUT  ? NMO_SCRIPT_EDIT_PARAM_OUT
                    : v->kind == FLOW_ROLE_LOCAL ? NMO_SCRIPT_EDIT_PARAM_LOCAL
                                                 : NMO_SCRIPT_EDIT_PARAM_SETTING;
                status = nmo_script_edit_add_parameter(tx, parent, kind, v->type, v->name, &v->id);
                if (status == NMO_OK && v->kind == FLOW_ROLE_LOCAL && v->from >= 0)
                    status = nmo_script_edit_set_parameter_object(tx, v->id, s->roles[v->from].id);
                else if (status == NMO_OK && v->kind != FLOW_ROLE_PIN && v->kind != FLOW_ROLE_TARGET &&
                    v->extended)
                    status = flow_storage_apply(tx, repo, v);
                else if (status == NMO_OK && v->kind != FLOW_ROLE_PIN &&
                         v->kind != FLOW_ROLE_TARGET && !v->object_value)
                    status =
                        nmo_guid_equals(v->type, CKPGUID_STRING)
                            ? nmo_script_edit_set_parameter_value(tx, v->id, (const char *)v->bytes)
                            : nmo_script_edit_set_parameter_bytes(tx, v->id, v->bytes,
                                                                  v->byte_count);
            } else
                status = nmo_script_edit_add_io(tx, parent,
                                                v->kind == FLOW_ROLE_IN ? NMO_SCRIPT_EDIT_IO_INPUT
                                                                        : NMO_SCRIPT_EDIT_IO_OUTPUT,
                                                v->name, &v->id);
            if (status != NMO_OK)
                return flow_error(r, status, "E_FLOW_NATIVE: cannot allocate role %s", v->key);
            p->created_count++;
        }
    for (size_t ordinal = 0; ordinal < count; ++ordinal)
        for (size_t i = 0; i < s->count; ++i) {
            flow_role_t *v = &s->roles[i];
            if (!v->present || v->order != ordinal || v->kind != FLOW_ROLE_LINK || v->parent < 0)
                continue;
            NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(
                tx, s->roles[v->parent].id, s->roles[v->from].id, s->roles[v->to].id, 0, &v->id));
            p->created_count++;
        }
    for (size_t i = 0; i < s->wire_count; i++)
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(tx, s->roles[s->wires[i].from].id,
                                                              s->roles[s->wires[i].to].id));
    return NMO_OK;
}
nmo_status_t flow_structure_apply(nmo_behavior_execution_t *e, flow_plan_t *p, nmo_flow_report_t *r)
{
    flow_structure_t *s = p->structure;
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = file(repo, p->root_file_id), *old = file(repo, p->link_file_id),
                 *from = file(repo, p->source_file_id), *to = file(repo, p->target_file_id);
    if (!root || !old || !from || !to)
        return fail(r, "original anchor disappeared");
    memset(p->created, 0, sizeof(p->created));
    p->created_count = 0;
    p->removed = old->id;
    NMO_RETURN_IF_ERROR(apply_roles(tx, repo, root->id, p, r));
    NMO_RETURN_IF_ERROR(nmo_script_edit_remove_behavior_link(tx, root->id, old->id));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(
        tx, root->id, from->id, s->roles[s->in].id, 0, &s->roles[s->incoming].id));
    p->created_count++;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, root->id, s->roles[s->out].id, to->id,
                                                          0, &s->roles[s->outgoing].id));
    p->created_count++;
    p->created[0] = s->roles[s->root].id;
    p->created[1] = s->roles[s->in].id;
    p->created[2] = s->roles[s->out].id;
    p->created[8] = s->roles[s->incoming].id;
    p->created[9] = s->roles[s->outgoing].id;
    return flow_structure_layout_apply(e, p, r);
}
static bool lane_manifest(const nmo_array_t *a, const flow_structure_t *s, int parent, int kind)
{
    static const unsigned kinds[] = {
        1u << FLOW_ROLE_GRAPH | 1u << FLOW_ROLE_NOP | 1u << FLOW_ROLE_NATIVE,
        1u << FLOW_ROLE_IN,
        1u << FLOW_ROLE_OUT,
        1u << FLOW_ROLE_LINK,
        1u << FLOW_ROLE_PIN,
        1u << FLOW_ROLE_POUT,
        1u << FLOW_ROLE_LOCAL | 1u << FLOW_ROLE_SETTING,
    };
    role_member_t *list;
    size_t count;
    if (!members(s, parent, kinds[kind], &list, &count))
        return false;
    bool same = count == a->count;
    for (size_t n = 0; same && n < count; n++) {
        const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)a->data + n;
        same = ref->ref.state == NMO_REF_RESOLVED && ref->ref.id == s->roles[list[n].index].id &&
               !ref->chunk;
    }
    free(list);
    return same;
}
bool flow_structure_valid(nmo_object_repository_t *repo, const flow_plan_t *p)
{
    const flow_structure_t *s = p->structure;
    nmo_object_t *owner = NULL, *from = NULL, *to = NULL;
    if (!s->standalone) {
        owner = file(repo, p->root_file_id);
        from = file(repo, p->source_file_id);
        to = file(repo, p->target_file_id);
    }
    if (!s->standalone && (!owner || !from || !to))
        return false;
    size_t actual = 0;
    for (size_t i = 0; i < s->count; ++i) {
        const flow_role_t *v = &s->roles[i];
        if (!v->present)
            continue;
        actual++;
        nmo_object_t *o = object(repo, v->id);
        uint32_t cid = behavior_kind(v->kind)      ? NMO_CID_BEHAVIOR
                       : v->kind <= FLOW_ROLE_OUT  ? NMO_CID_BEHAVIORIO
                       : v->kind == FLOW_ROLE_LINK ? NMO_CID_BEHAVIORLINK
                       : (v->kind == FLOW_ROLE_PIN || v->kind == FLOW_ROLE_TARGET)
                           ? NMO_CID_PARAMETERIN
                       : v->kind == FLOW_ROLE_POUT ? NMO_CID_PARAMETEROUT
                       : v->kind == FLOW_ROLE_CLOCK_WAVE ? NMO_CID_WAVESOUND
                                                   : NMO_CID_PARAMETERLOCAL;
        if (!o || o->class_id != cid || !o->state || o->file_id || o->flags || o->save_flags ||
            o->chunk || o->type_guid.d1 || o->type_guid.d2 ||
            ((nmo_object_state_t *)o->state)->visibility_flags != NMO_CKOBJECT_VISIBLE ||
            (v->name ? !eq(o->name, v->name) : o->name != NULL))
            return false;
        if (behavior_kind(v->kind)) {
            const nmo_behavior_state_t *b = o->state;
            bool nop = native_kind(v->kind);
            bool root = s->standalone && (int)i == s->root;
            int32_t compatible =
                v->parent < 0
                    ? (root ? NMO_CID_BEOBJECT
                            : ((nmo_behavior_state_t *)owner->state)->compatible_class_id)
                    : ((nmo_behavior_state_t *)object(repo, s->roles[v->parent].id)->state)
                          ->compatible_class_id;
            if (b->runtime_flags || b->priority != v->priority || b->behavior_type || b->use_legacy_identifiers ||
                b->operations.count || b->has_interface || b->interface_chunk ||
                b->interface_data || b->has_single_activity || b->single_activity_flags)
                return false;
            if (b->flags != (nop ? (CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION |
                                    v->prototype->behavior_flags)
                                 : root ? CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST : 0) ||
                b->block_guid.d1 != (nop ? v->prototype->guid.d1 : 0) ||
                b->block_guid.d2 != (nop ? v->prototype->guid.d2 : 0) ||
                b->block_version !=
                    (nop ? (v->prototype->version ? v->prototype->version : 65536u) : 0) ||
                b->compatible_class_id != (nop ? v->prototype->compatible_class_id : compatible) ||
                nmo_behavior_owner_id(b) !=
                    (v->parent < 0 ? (root ? 0 : owner->id) : s->roles[v->parent].id) ||
                !b->has_save_flags)
                return false;
            int target = -1;
            for (size_t j = 0; j < s->count; j++)
                if (s->roles[j].present && s->roles[j].parent == (int)i &&
                    s->roles[j].kind == FLOW_ROLE_TARGET)
                    target = (int)j;
            if (nmo_behavior_target_parameter_id(b) != (target < 0 ? 0 : s->roles[target].id))
                return false;
            uint32_t flags = 0;
            if (target >= 0)
                flags |= CK_STATESAVE_BEHAVIORTARGET;
            if (b->inputs.count)
                flags |= CK_STATESAVE_BEHAVIORINPUTS;
            if (b->outputs.count)
                flags |= CK_STATESAVE_BEHAVIOROUTPUTS;
            if (b->sub_behaviors.count)
                flags |= CK_STATESAVE_BEHAVIORSUBBEHAV;
            if (b->sub_behavior_links.count)
                flags |= CK_STATESAVE_BEHAVIORSUBLINKS;
            if (b->in_parameters.count)
                flags |= CK_STATESAVE_BEHAVIORINPARAMS;
            if (b->out_parameters.count)
                flags |= CK_STATESAVE_BEHAVIOROUTPARAMS;
            if (b->local_parameters.count)
                flags |= CK_STATESAVE_BEHAVIORLOCALPARAMS;
            if (!lane_manifest(&b->in_parameters, s, (int)i, 4) ||
                !lane_manifest(&b->out_parameters, s, (int)i, 5) ||
                !lane_manifest(&b->local_parameters, s, (int)i, 6))
                return false;
            if (b->save_flags != flags || !lane_manifest(&b->inputs, s, (int)i, 1) ||
                !lane_manifest(&b->outputs, s, (int)i, 2) ||
                !lane_manifest(&b->sub_behaviors, s, (int)i, 0) ||
                !lane_manifest(&b->sub_behavior_links, s, (int)i, 3))
                return false;
        } else if (v->kind <= FLOW_ROLE_OUT) {
            const nmo_behaviorio_state_t *io = o->state;
            if (!io->has_flags ||
                io->old_flags !=
                    (v->kind == FLOW_ROLE_IN ? NMO_BEHAVIORIO_OLD_IN : NMO_BEHAVIORIO_OLD_OUT))
                return false;
        } else if (v->kind == FLOW_ROLE_CLOCK_WAVE) {
            const nmo_wavesound_state_t *wave = o->state;
            if (wave->base.file_name || wave->has_wave_file_name || wave->has_duration ||
                wave->has_data2 || nmo_ref_runtime_id(&wave->attached_object))
                return false;
        } else if (v->kind >= FLOW_ROLE_PIN) {
            uint32_t parent = s->roles[v->parent].id;
            if (v->kind == FLOW_ROLE_PIN || v->kind == FLOW_ROLE_TARGET) {
                const nmo_parameterin_state_t *a = o->state;
                int source = -1;
                for (size_t j = 0; j < s->wire_count; j++)
                    if (s->wires[j].to == (int)i)
                        source = s->wires[j].from;
                if (!nmo_guid_equals(a->type_guid, v->type) ||
                    nmo_parameterin_owner_id(a) != parent ||
                    nmo_parameterin_source_id(a) != (source < 0 ? 0 : s->roles[source].id) ||
                    a->is_shared != (source >= 0 && s->roles[source].kind == FLOW_ROLE_PIN) ||
                    a->is_disabled || a->has_legacy_layout || !a->has_data ||
                    a->has_file_type_guid || !a->has_owner || !a->has_source)
                    return false;
            } else {
                const nmo_parameter_state_t *a;
                if (v->kind == FLOW_ROLE_POUT) {
                    const nmo_parameterout_state_t *q = o->state;
                    a = &q->base;
                    if (nmo_parameterout_owner_id(q) != parent)
                        return false;
                    size_t n = 0;
                    for (size_t j = 0; j < s->wire_count; j++)
                        if (s->wires[j].from == (int)i &&
                            s->roles[s->wires[j].to].kind != FLOW_ROLE_PIN &&
                            s->roles[s->wires[j].to].kind != FLOW_ROLE_TARGET) {
                            if (n >= q->destination_count ||
                                nmo_parameterout_destination_id(q, (uint32_t)n) !=
                                    s->roles[s->wires[j].to].id)
                                return false;
                            n++;
                        }
                    if (n != q->destination_count || q->has_destinations != 0)
                        return false;
                } else {
                    const nmo_parameterlocal_state_t *q = o->state;
                    a = &q->base;
                    if (nmo_parameterlocal_owner_id(q) != parent || q->is_myself ||
                        q->is_setting != (v->kind == FLOW_ROLE_SETTING))
                        return false;
                }
                if (v->extended) {
                    if (!flow_storage_valid(repo, v, a))
                        return false;
                    continue;
                }
                if (!nmo_guid_equals(a->type_guid, v->type) || !a->has_state ||
                    a->manager_guid.d1 || a->manager_guid.d2 || a->manager_value || a->subchunk ||
                    nmo_parameter_object_id(a) != (v->from < 0 ? 0 : s->roles[v->from].id))
                    return false;
                if (v->object_value) {
                    if (a->mode != CKPARAM_MODE_OBJECT || a->buffer_data.count)
                        return false;
                } else if (a->mode != CKPARAM_MODE_BUFFER ||
                           a->buffer_data.count != v->byte_count ||
                           (v->byte_count && memcmp(a->buffer_data.data, v->bytes, v->byte_count)))
                    return false;
            }
        } else {
            const nmo_behaviorlink_state_t *l = o->state;
            if ((v->from < 0 && !from) || (v->to < 0 && !to))
                return false;
            uint32_t a = v->from < 0 ? from->id : s->roles[v->from].id,
                     b = v->to < 0 ? to->id : s->roles[v->to].id;
            if (nmo_behaviorlink_in_io_id(l) != a || nmo_behaviorlink_out_io_id(l) != b ||
                l->activation_delay || l->initial_activation_delay || !l->has_format ||
                !l->use_new_format || l->has_legacy_curdelay || l->has_legacy_ios ||
                l->has_legacy_delay)
                return false;
        }
    }
    return actual == p->created_count;
}
size_t flow_structure_layout_count(const flow_plan_t *p)
{
    if (!p->structure)
        return 2;
    size_t count = 0;
    for (size_t i = 0; i < p->structure->count; ++i)
        if (p->structure->roles[i].present && behavior_kind(p->structure->roles[i].kind))
            count++;
    return count;
}
static size_t port_count(const flow_structure_t *s, int owner, bool out)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].parent == owner &&
            s->roles[i].kind == (out ? FLOW_ROLE_OUT : FLOW_ROLE_IN))
            n++;
    return n;
}
static nmo_interface_endpoint_t layout_endpoint(const flow_structure_t *s, int at)
{
    const flow_role_t *p = &s->roles[at];
    int32_t ordinal = 0;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].parent == p->parent && s->roles[i].kind == p->kind &&
            s->roles[i].order < p->order)
            ordinal++;
    if (p->kind >= FLOW_ROLE_PIN)
        return (nmo_interface_endpoint_t){
            p->id, ordinal,
            p->kind == FLOW_ROLE_TARGET ? NMO_INTERFACE_ENDPOINT_TARGET_PIN
            : p->kind == FLOW_ROLE_PIN  ? NMO_INTERFACE_ENDPOINT_PIN
            : p->kind == FLOW_ROLE_POUT ? NMO_INTERFACE_ENDPOINT_POUT
                                        : NMO_INTERFACE_ENDPOINT_PLOCAL};
    return (nmo_interface_endpoint_t){s->roles[p->parent].id, ordinal,
                                      p->kind == FLOW_ROLE_IN ? NMO_INTERFACE_ENDPOINT_BIN
                                                              : NMO_INTERFACE_ENDPOINT_BOUT};
}
static unsigned nesting(const flow_structure_t *s, int at)
{
    unsigned depth = 1;
    while (s->roles[at].parent >= 0) {
        depth++;
        at = s->roles[at].parent;
    }
    return depth;
}
static void *allocated(nmo_arena_t *a, size_t count, size_t size, size_t alignment)
{
    void *p = nmo_arena_alloc(a, (count ? count : 1) * size, alignment);
    if (p)
        memset(p, 0, (count ? count : 1) * size);
    return p;
}
static nmo_status_t graph_body(nmo_arena_t *arena, const flow_structure_t *s, int owner,
                               nmo_interface_body_t *b)
{
    *b = (nmo_interface_body_t){.has_body = true,
                                .has_params = true,
                                .has_links_section = true,
                                .has_graph_io = true,
                                .has_graph_inputs_section = true,
                                .has_graph_outputs_section = true};
    size_t inputs = port_count(s, owner, false), outputs = port_count(s, owner, true);
    nmo_interface_graph_io_t *io =
        allocated(arena, 1, sizeof(*io), _Alignof(nmo_interface_graph_io_t));
    int32_t *in = allocated(arena, inputs, sizeof(*in), _Alignof(int32_t)),
            *out = allocated(arena, outputs, sizeof(*out), _Alignof(int32_t));
    if (!io || !in || !out)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < inputs; ++i)
        in[i] = (int32_t)i;
    for (size_t i = 0; i < outputs; ++i)
        out[i] = (int32_t)i;
    io->inward_inputs = io->outward_inputs = in;
    io->inward_outputs = io->outward_outputs = out;
    io->inward_input_count = io->outward_input_count = inputs;
    io->inward_output_count = io->outward_output_count = outputs;
    b->graph_io = io;
    for (size_t i = 0; i < s->count; ++i)
        if (s->roles[i].present && s->roles[i].kind == FLOW_ROLE_LINK &&
            s->roles[i].parent == owner)
            b->link_count++;
    for (size_t i = 0; i < s->wire_count; i++)
        if (s->wires[i].owner == owner)
            b->link_count++;
    for (size_t i = 0; i < s->count; i++)
        if (s->roles[i].present && s->roles[i].parent == owner &&
            (s->roles[i].kind == FLOW_ROLE_LOCAL || s->roles[i].kind == FLOW_ROLE_SETTING))
            b->params.local_count++;
    b->has_local_params_section = b->params.local_count != 0;
    b->params.locals = allocated(arena, b->params.local_count, sizeof(*b->params.locals),
                                 _Alignof(nmo_interface_param_t));
    if (!b->params.locals)
        return NMO_ERR_NOMEM;
    size_t local = 0;
    for (size_t order = 0; order < s->count; order++)
        for (size_t i = 0; i < s->count; i++)
            if (s->roles[i].present && s->roles[i].parent == owner && s->roles[i].order == order &&
                (s->roles[i].kind == FLOW_ROLE_LOCAL || s->roles[i].kind == FLOW_ROLE_SETTING))
                b->params.locals[local++] =
                    (nmo_interface_param_t){.h_pos = (int32_t)(i % 8),
                                            .v_pos = (int32_t)(i / 8),
                                            .style = NMO_INTERFACE_PARAM_STYLE_NAMEVALUE};
    b->links = allocated(arena, b->link_count, sizeof(*b->links), _Alignof(nmo_interface_link_t));
    if (!b->links)
        return NMO_ERR_NOMEM;
    size_t n = 0;
    for (size_t order = 0; order < s->count; ++order)
        for (size_t i = 0; i < s->count; ++i) {
            const flow_role_t *p = &s->roles[i];
            if (!p->present || p->kind != FLOW_ROLE_LINK || p->parent != owner || p->order != order)
                continue;
            b->links[n++] = (nmo_interface_link_t){.type = NMO_INTERFACE_LINK_BEHAVIOR,
                                                   .link_id = p->id,
                                                   .start = layout_endpoint(s, p->from),
                                                   .end = layout_endpoint(s, p->to)};
        }
    for (size_t i = 0; i < s->wire_count; i++)
        if (s->wires[i].owner == owner) {
            flow_wire_t w = s->wires[i];
            b->links[n++] = (nmo_interface_link_t){.type = NMO_INTERFACE_LINK_PARAMETER,
                                                   .start = layout_endpoint(s, w.from),
                                                   .end = layout_endpoint(s, w.to)};
        }
    return NMO_OK;
}
nmo_status_t flow_structure_create_script(nmo_behavior_execution_t *e, const flow_ast_root_t *decl,
                                          unsigned protocol, flow_plan_t *p, nmo_flow_report_t *r)
{
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    flow_structure_t *s = calloc(1, sizeof(*s));
    if (!s)
        return NMO_ERR_NOMEM;
    p->structure = s;
    s->standalone = true;
    s->protocol = protocol;
    s->ctx = nmo_document_get_context(doc);
    s->origin = repo;
    s->value_arena = nmo_arena_create(NULL, 4096);
    if (!s->value_arena)
        return NMO_ERR_NOMEM;
    size_t order = 0;
    s->root = role(s, "graph", FLOW_ROLE_GRAPH, decl->name.text.data, -1, -1, -1, &order, r);
    if (s->root < 0)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(graph(s, s->root, root_items(decl), &order, 0, r));
    if (protocol >= FLOW_NATIVE_RECEPTION_LEDGER)
        NMO_RETURN_IF_ERROR(flow_storage_seed_script_messages(tx, s));
    NMO_RETURN_IF_ERROR(apply_roles(tx, repo, 0, p, r));
    if (!flow_structure_valid(repo, p))
        return flow_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_ORACLE: new script violates role manifest");

    nmo_object_t *root = object(repo, s->roles[s->root].id);
    nmo_behavior_state_t *b = root->state;
    nmo_arena_t *arena = nmo_object_get_storage_arena(root);
    nmo_interface_data_t *d = allocated(arena, 1, sizeof(*d), _Alignof(nmo_interface_data_t));
    if (!d)
        return NMO_ERR_NOMEM;
    d->version = 0x16;
    d->format_flags = NMO_INTERFACE_FORMAT_SECTIONED | NMO_INTERFACE_FORMAT_SECTION_PRESENCE;
    d->script.behavior_id = root->id;
    d->script.v_size = 40;
    NMO_RETURN_IF_ERROR(graph_body(arena, s, s->root, &d->script.body));
    size_t count = flow_structure_layout_count(p) - 1;
    d->subs = allocated(arena, count, sizeof(*d->subs), _Alignof(nmo_interface_behavior_t));
    if (!d->subs)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < s->count; ++i) {
        const flow_role_t *v = &s->roles[i];
        if ((int)i == s->root || !v->present || !behavior_kind(v->kind))
            continue;
        bool native = native_kind(v->kind);
        nmo_interface_behavior_t *sub = &d->subs[d->sub_count++];
        *sub = (nmo_interface_behavior_t){.behavior_id = v->id,
                                          .depth = (int32_t)(nesting(s, (int)i) - 1),
                                          .flags = native ? NMO_INTERFACE_FLAG_HEADER_ONLY : 0,
                                          .h_pos = 80.f + 160.f * (float)(i % 8),
                                          .v_pos = 40.f + 96.f * (float)(i / 8),
                                          .h_size = 60,
                                          .v_size = native ? 32 : 40,
                                          .h_expand_size = native ? 60 : 240,
                                          .v_expand_size = native ? 32 : 120};
        if (!native)
            NMO_RETURN_IF_ERROR(graph_body(arena, s, (int)i, &sub->body));
    }
    b->has_interface = true;
    b->interface_data = d;
    b->interface_ids_are_runtime = true;
    return nmo_script_edit_interface_changed(tx, root->id);
}
nmo_status_t flow_structure_layout_apply(nmo_behavior_execution_t *e, flow_plan_t *p,
                                         nmo_flow_report_t *r)
{
    if (!p->routed_layout)
        return NMO_OK;
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = file(repo, p->root_file_id);
    nmo_behavior_state_t *b = root->state;
    nmo_arena_t *arena = nmo_object_get_storage_arena(root);
    nmo_interface_data_t *d = NULL;
    nmo_status_t copied = flow_layout_copy_runtime(doc, b, arena, &d);
    if (copied != NMO_OK)
        return flow_error(r, copied, "E_FLOW_NATIVE: cannot copy routed interface");
    if (!d)
        return fail(r, "original routed interface is missing");
    size_t index = 0;
    while (index < d->script.body.link_count && d->script.body.links[index].link_id != p->removed)
        index++;
    if (index == d->script.body.link_count)
        return fail(r, "consumed route disappeared");
    nmo_interface_link_t old = d->script.body.links[index];
    size_t middle = old.point_count / 2;
    nmo_interface_behavior_t *from = nmo_interface_find_sub(d, old.start.id),
                             *to = nmo_interface_find_sub(d, old.end.id);
    if (!from || !to)
        return fail(r, "route endpoint layout disappeared");
    float x = old.point_count ? old.points[middle * 2] : from->h_pos / 2 + to->h_pos / 2;
    float y = old.point_count ? old.points[middle * 2 + 1] : from->v_pos / 2 + to->v_pos / 2;
    nmo_interface_link_t *links = allocated(arena, d->script.body.link_count + 1, sizeof(*links),
                                            _Alignof(nmo_interface_link_t));
    size_t count = flow_structure_layout_count(p);
    nmo_interface_behavior_t *subs =
        allocated(arena, d->sub_count + count, sizeof(*subs), _Alignof(nmo_interface_behavior_t));
    if (!links || !subs)
        return NMO_ERR_NOMEM;
    memcpy(links, d->script.body.links, index * sizeof(*links));
    links[index] = links[index + 1] = old;
    links[index].link_id = p->created[8];
    links[index].end = (nmo_interface_endpoint_t){p->created[0], 0, NMO_INTERFACE_ENDPOINT_BIN};
    links[index].point_count = old.point_count ? middle + 1 : 0;
    links[index + 1].link_id = p->created[9];
    links[index + 1].start =
        (nmo_interface_endpoint_t){p->created[0], 0, NMO_INTERFACE_ENDPOINT_BOUT};
    links[index + 1].point_count = old.point_count ? old.point_count - middle : 0;
    links[index + 1].points = old.point_count ? old.points + middle * 2 : NULL;
    memcpy(links + index + 2, d->script.body.links + index + 1,
           (d->script.body.link_count - index - 1) * sizeof(*links));
    memcpy(subs, d->subs, d->sub_count * sizeof(*subs));
    flow_structure_t *s = p->structure;
    size_t out = d->sub_count;
    for (size_t order = 0; order < s->count; ++order)
        for (size_t i = 0; i < s->count; ++i) {
            const flow_role_t *v = &s->roles[i];
            if (!v->present || v->order != order || !behavior_kind(v->kind))
                continue;
            bool top = (int)i == s->root, nop = native_kind(v->kind);
            nmo_interface_behavior_t *sub = &subs[out++];
            *sub = (nmo_interface_behavior_t){
                .behavior_id = v->id,
                .depth = (int32_t)nesting(s, (int)i),
                .flags = nop ? NMO_INTERFACE_FLAG_HEADER_ONLY : 0,
                .h_pos = top ? x : (s->seeded && i == 3 ? 80.f : 80.f + 160.f * (float)(i % 8)),
                .v_pos = top ? y : (s->seeded && i == 3 ? 40.f : 40.f + 96.f * (float)(i / 8)),
                .h_size = 60,
                .v_size = nop ? 32 : 40,
                .h_expand_size = nop ? 60 : 240,
                .v_expand_size = nop ? 32 : 120};
            if (!nop)
                NMO_RETURN_IF_ERROR(graph_body(arena, s, (int)i, &sub->body));
        }
    d->script.body.links = links;
    d->script.body.link_count++;
    d->subs = subs;
    d->sub_count += count;
    b->interface_data = d;
    b->interface_chunk = NULL;
    b->interface_ids_are_runtime = true;
    return nmo_script_edit_interface_changed(nmo_behavior_execution_transaction(e), root->id);
}
/* Independent rule manifest: this never calls graph_body or the mutator. */
nmo_status_t flow_structure_layout_audit(nmo_arena_t *arena, const nmo_interface_data_t *original,
                                         const nmo_interface_behavior_t *actual, size_t count,
                                         const flow_plan_t *p, float x, float y)
{
    const flow_structure_t *s = p->structure;
    nmo_interface_behavior_t *expected =
        allocated(arena, count, sizeof(*expected), _Alignof(nmo_interface_behavior_t));
    if (!expected)
        return NMO_ERR_NOMEM;
    size_t next = 0;
    for (size_t order = 0; order < s->count; ++order)
        for (size_t i = 0; i < s->count; ++i) {
            const flow_role_t *v = &s->roles[i];
            if (!v->present || v->order != order || !behavior_kind(v->kind))
                continue;
            if (next == count)
                return NMO_ERR_INVALID_STATE;
            bool top = (int)i == s->root, nop = native_kind(v->kind);
            unsigned depth = 1;
            for (int parent = v->parent; parent >= 0; parent = s->roles[parent].parent)
                depth++;
            nmo_interface_behavior_t *b = expected + next++;
            *b = (nmo_interface_behavior_t){
                .behavior_id = v->id,
                .depth = (int32_t)depth,
                .flags = nop ? 0x8000 : 0,
                .h_pos = top ? x : (s->seeded && i == 3 ? 80.f : 80.f + 160.f * (float)(i % 8)),
                .v_pos = top ? y : (s->seeded && i == 3 ? 40.f : 40.f + 96.f * (float)(i / 8)),
                .h_size = 60,
                .v_size = nop ? 32 : 40,
                .h_expand_size = nop ? 60 : 240,
                .v_expand_size = nop ? 32 : 120};
            if (nop)
                continue;
            b->body = (nmo_interface_body_t){.has_body = true,
                                             .has_params = true,
                                             .has_links_section = true,
                                             .has_graph_io = true,
                                             .has_graph_inputs_section = true,
                                             .has_graph_outputs_section = true};
            nmo_interface_graph_io_t *io =
                allocated(arena, 1, sizeof(*io), _Alignof(nmo_interface_graph_io_t));
            if (!io)
                return NMO_ERR_NOMEM;
            b->body.graph_io = io;
            size_t ins = 0, outs = 0, links = 0;
            for (size_t j = 0; j < s->count; ++j)
                if (s->roles[j].present && s->roles[j].parent == (int)i) {
                    ins += s->roles[j].kind == FLOW_ROLE_IN;
                    outs += s->roles[j].kind == FLOW_ROLE_OUT;
                    links += s->roles[j].kind == FLOW_ROLE_LINK;
                }
            int32_t *a = allocated(arena, ins, sizeof(*a), _Alignof(int32_t)),
                    *z = allocated(arena, outs, sizeof(*z), _Alignof(int32_t));
            if (!a || !z)
                return NMO_ERR_NOMEM;
            for (size_t j = 0; j < ins; ++j)
                a[j] = (int32_t)j;
            for (size_t j = 0; j < outs; ++j)
                z[j] = (int32_t)j;
            io->inward_inputs = io->outward_inputs = a;
            io->inward_outputs = io->outward_outputs = z;
            io->inward_input_count = io->outward_input_count = ins;
            io->inward_output_count = io->outward_output_count = outs;
            size_t local_count = 0;
            for (size_t j = 0; j < s->count; j++)
                if (s->roles[j].present && s->roles[j].parent == (int)i &&
                    (s->roles[j].kind == FLOW_ROLE_LOCAL || s->roles[j].kind == FLOW_ROLE_SETTING))
                    local_count++;
            b->body.has_local_params_section = local_count > 0;
            b->body.params.local_count = local_count;
            b->body.params.locals = allocated(arena, local_count, sizeof(nmo_interface_param_t),
                                              _Alignof(nmo_interface_param_t));
            if (!b->body.params.locals)
                return NMO_ERR_NOMEM;
            size_t local = 0;
            for (size_t ordinal = 0; ordinal < s->count; ordinal++)
                for (size_t j = 0; j < s->count; j++)
                    if (s->roles[j].present && s->roles[j].parent == (int)i &&
                        s->roles[j].order == ordinal &&
                        (s->roles[j].kind == FLOW_ROLE_LOCAL ||
                         s->roles[j].kind == FLOW_ROLE_SETTING))
                        b->body.params.locals[local++] = (nmo_interface_param_t){
                            .h_pos = (int32_t)(j % 8), .v_pos = (int32_t)(j / 8), .style = 0x1000};
            for (size_t j = 0; j < s->wire_count; j++)
                if (s->wires[j].owner == (int)i)
                    links++;
            b->body.links = allocated(arena, links, sizeof(nmo_interface_link_t),
                                      _Alignof(nmo_interface_link_t));
            if (!b->body.links)
                return NMO_ERR_NOMEM;
            b->body.link_count = links;
            size_t k = 0;
            for (size_t ordinal = 0; ordinal < s->count; ++ordinal)
                for (size_t j = 0; j < s->count; ++j) {
                    const flow_role_t *l = &s->roles[j];
                    if (!l->present || l->kind != FLOW_ROLE_LINK || l->parent != (int)i ||
                        l->order != ordinal)
                        continue;
                    nmo_interface_link_t *q = &b->body.links[k++];
                    q->type = 1;
                    q->link_id = l->id;
                    int ends[] = {l->from, l->to};
                    nmo_interface_endpoint_t *target[] = {&q->start, &q->end};
                    for (size_t end = 0; end < 2; ++end) {
                        const flow_role_t *io_role = &s->roles[ends[end]];
                        int32_t index = 0;
                        for (size_t m = 0; m < s->count; ++m)
                            if (s->roles[m].present && s->roles[m].parent == io_role->parent &&
                                s->roles[m].kind == io_role->kind &&
                                s->roles[m].order < io_role->order)
                                index++;
                        *target[end] =
                            (nmo_interface_endpoint_t){s->roles[io_role->parent].id, index,
                                                       io_role->kind == FLOW_ROLE_IN ? 12 : 13};
                    }
                }
            for (size_t j = 0; j < s->wire_count; j++) {
                const flow_wire_t *w = &s->wires[j];
                if (w->owner != (int)i)
                    continue;
                nmo_interface_link_t *q = &b->body.links[k++];
                q->type = 2;
                int ends[] = {w->from, w->to};
                nmo_interface_endpoint_t *targets[] = {&q->start, &q->end};
                for (size_t end = 0; end < 2; end++) {
                    const flow_role_t *param = &s->roles[ends[end]];
                    int32_t slot = 0;
                    for (size_t m = 0; m < s->count; m++)
                        if (s->roles[m].present && s->roles[m].parent == param->parent &&
                            s->roles[m].kind == param->kind && s->roles[m].order < param->order)
                            slot++;
                    *targets[end] =
                        (nmo_interface_endpoint_t){param->id, slot,
                                                   param->kind == FLOW_ROLE_TARGET ? 10u
                                                   : param->kind == FLOW_ROLE_PIN  ? 7u
                                                   : param->kind == FLOW_ROLE_POUT ? 8u
                                                                                   : 9u};
                }
            }
        }
    if (next != count)
        return NMO_ERR_INVALID_STATE;
    nmo_interface_data_t a = {.version = original->version,
                              .format_flags = original->format_flags,
                              .script = {.behavior_id = original->script.behavior_id,
                                         .flags = NMO_INTERFACE_FLAG_HEADER_ONLY,
                                         .graph_root = original->script.graph_root},
                              .subs = expected,
                              .sub_count = count};
    nmo_interface_data_t b = a;
    b.subs = (nmo_interface_behavior_t *)actual;
    nmo_chunk_t *left = nmo_chunk_create(arena), *right = nmo_chunk_create(arena);
    if (!left || !right)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmo_interface_chunk_write(left, &a, NULL));
    NMO_RETURN_IF_ERROR(nmo_interface_chunk_write(right, &b, NULL));
    return flow_chunks_equal(left, right, 0) ? NMO_OK : NMO_ERR_INVALID_STATE;
}
