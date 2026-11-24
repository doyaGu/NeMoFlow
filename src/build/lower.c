/* Behaviors as graphs of catalog blocks: whether the catalog has the blocks
 * a behavior needs, as the synthesis libraries declare them, and the
 * declarations of the graph. */
#include "lower.h"

#include "contract_operation.h"
#include "library.h"
#include "literal.h"
#include "../language/operation.h"
#include "../model/common.h"
#include "../model/parameter_types.h"
#include "../../include/nmf/native.h"
#include "../synthesis/native.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Whether the host has each of these blocks of the synthesis libraries as it is
 * declared there: the prototype of its guid, with the same contract. The
 * first difference goes to `why`. The list ends with NULL. */
static bool agree(nmf_prototypes_t *prototypes, nmf_buffer_t *why, const char *name, ...)
{
    va_list names;
    va_start(names, name);
    bool same = true;
    for (; same && name; name = va_arg(names, const char *)) {
        nmf_buffer_t difference = {0};
        same = nmf_build_library_agree_block(prototypes, name, why ? &difference : NULL) != NULL;
        if (!same)
            nmf_printf(why, ": '%s': %s", name, difference.data ? difference.data : "");
        free(difference.data);
    }
    va_end(names);
    return same;
}
/* What `why` says, for the end of a message. */
static const char *said(const nmf_buffer_t *why)
{
    return why && why->data && !why->failed ? why->data : "";
}

static nmf_status_t message_target(const nmf_objects_t *objects, const char *name, uint32_t *out,
                                   nmf_diagnostic_t *r)
{
    if (!name)
        return NMF_OK;
    return objects && objects->named(objects->user, name, NMF_CLASS_BEHAVIORAL_OBJECT, out) == 1
               ? NMF_OK
               : nmf_core_error(r, NMF_UNSUPPORTED,
                           "E_FLOW_CAPABILITY: message target must be one saved origin behavioral "
                           "object");
}

/* One Wait Message per scope: every message handler of a scope must name the
 * same message and receiver, and scopes that wait must not be active together. */
static nmf_status_t message_bindings(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                                     const nmf_behavior_t *b, uint32_t *targets,
                                     nmf_diagnostic_t *r)
{
    const nmf_reaction_t **keys = calloc(b->state_count + 1, sizeof(*keys));
    if (!keys)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = NMF_OK;
    int domain = -2; /* -1 is the module, nonnegative values identify a machine. */
    for (size_t i = 0; status == NMF_OK && i < b->reaction_count; ++i) {
        const nmf_reaction_t *event = &b->reactions[i];
        if (event->trigger != NMF_TRIGGER_MESSAGE)
            continue;
        const nmf_reaction_t *key = keys[event->owner];
        const char *receiver = event->target.data ? event->target.data : "";
        const char *previous_receiver = key && key->target.data ? key->target.data : "";
        int machine = event->owner ? (int)b->states[event->owner - 1].machine : -1;
        if (event->entity >= 0 ||
            (key && (strcmp(key->message.data, event->message.data) ||
                     strcmp(previous_receiver, receiver))))
            status = nmf_core_error(r, NMF_UNSUPPORTED,
                                "E_FLOW_CAPABILITY: behavior.native-message.v1 requires one static "
                                "message type and target per scope to preserve delivery order");
        else if (domain != -2 && domain != machine)
            status = nmf_core_error(r, NMF_UNSUPPORTED,
                                "E_FLOW_CAPABILITY: simultaneously active subscription scopes "
                                "cannot preserve native message delivery order");
        domain = machine;
        keys[event->owner] = event;
    }
    nmf_buffer_t why = {0};
    if (status == NMF_OK && domain != -2 && !agree(prototypes, r ? &why : NULL, "Wait Message", NULL))
        status = nmf_core_error(r, NMF_UNSUPPORTED,
                            "E_FLOW_CAPABILITY: behavior.native-message.v1 requires exact Wait "
                            "Message v1%s",
                            said(&why));
    free(why.data);
    for (size_t i = 0; status == NMF_OK && domain != -2 && i <= b->state_count; ++i)
        if (keys[i])
            status = message_target(objects, keys[i]->target.data, &targets[i], r);
    free(keys);
    return status;
}

/* ---- What the behaviors of a source ask of the ledger ------------------- */

static bool named(nmf_ast_name_t name, const char *text)
{
    size_t size = strlen(text);
    return name.text.size == size && !memcmp(name.text.data, text, size);
}

static void demand(nmf_ast_items_t items, nmf_native_demand_t *out)
{
    bool behavior = nmf_behavior_items(items);
    /* The graphs beside a behavior are graphs of their own; its states are
     * part of it. */
    for (size_t i = 0; i < items.count; i++) {
        nmf_ast_items_t children;
        if ((!behavior || items.data[i]->kind == NMF_ITEM_GRAPH) &&
            nmf_ast_item_children(items.data[i], &children))
            demand(children, out);
    }
    if (!behavior)
        return;
    /* A behavior that does not check is reported when its graph is built. */
    nmf_diagnostics_t diagnostics = {.quiet = true};
    nmf_behavior_t *b = nmf_behavior_check(items, NULL, &diagnostics);
    nmf_diagnostics_release(&diagnostics);
    if (!b)
        return;
    bool timed;
    unsigned protocol = nmf_native_level(b, &timed);
    out->timed |= timed;
    if (protocol > out->protocol)
        out->protocol = protocol;
    nmf_behavior_destroy(b);
}

nmf_native_demand_t nmf_native_rtl_demand(const nmf_ast_t *tree)
{
    nmf_native_demand_t result = {.protocol = NMF_NATIVE_RTL_LEDGER};
    nmf_ast_items_t items;
    for (size_t i = 0; i < tree->root_count; i++)
        if (nmf_ast_root_children(tree->roots[i], &items))
            demand(items, &result);
    return result;
}

/* A graph synthesis made is written with the synthesis libraries: each node
 * is made from the host's prototype that their block of its name agrees
 * with, and each typed port has their type of its name, which the host has
 * as declared. */
static nmf_status_t bind(nmf_prototypes_t *p, nmf_ast_items_t items, nmf_diagnostic_t *report)
{
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; status == NMF_OK && i < items.count; i++) {
        nmf_ast_item_t *v = items.data[i];
        nmf_buffer_t why = {0};
        nmf_buffer_t *difference = report ? &why : NULL;
        if (v->kind == NMF_ITEM_NODE) {
            nmf_ast_type_name_t type = v->as.node.type;
            const char *name = type.count ? type.segments[type.count - 1].text.data : "";
            if (!(v->as.node.prototype = nmf_build_library_agree_block(p, name, difference)))
                status = nmf_core_error(report, NMF_UNSUPPORTED,
                                        "E_FLOW_CAPABILITY: a behavior's graph needs '%s' as "
                                        "the synthesis libraries declare it: %s",
                                        name, said(&why));
        } else if (v->kind == NMF_ITEM_OPERATION) {
            const nmf_operation_function_t *signature = &v->as.operation.types;
            if (!nmf_contract_operation_function(&p->catalog, v->as.operation.guid, signature,
                                                 difference))
                status = nmf_core_error(report, NMF_UNSUPPORTED,
                                        "E_FLOW_CAPABILITY: behavior.native-int-%s.v1: '%s' %s",
                                        nmf_guid_equal(signature->result, NMF_GUID_BOOL)
                                            ? "comparison" : "arithmetic",
                                        v->as.operation.operation.name.text.data, said(&why));
        } else if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && v->as.port.type.name.text.data) {
            const char *name = v->as.port.type.name.text.data;
            const nmf_extern_type_t *type = nmf_build_library_find_type(p, name, difference);
            if (!type || !nmf_build_library_agree_type(p, type, difference))
                status = nmf_core_error(report, NMF_UNSUPPORTED,
                                        "E_FLOW_CAPABILITY: a behavior's graph needs type '%s' "
                                        "as the synthesis libraries declare it: %s",
                                        name, said(&why));
            v->as.port.declared = type;
        }
        if (status != NMF_OK)
            nmf_diagnostic_locate(report, v->origin, v->span);
        free(why.data);
        nmf_ast_items_t children;
        if (status == NMF_OK && nmf_ast_item_children(v, &children))
            status = bind(p, children, report);
    }
    return status;
}

/* `why` is where the first difference of a block the host does not have as
 * the synthesis libraries declare it goes. */
static nmf_status_t lowered(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                            unsigned protocol, const nmf_behavior_t *b, uint32_t *targets,
                            nmf_arena_t *arena, nmf_ast_items_t *out, unsigned *transition_limit,
                            nmf_buffer_t *why, nmf_diagnostic_t *report)
{
    if (b->uses.wall)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-wall.v1 requires a verified native "
                          "monotonic clock that advances during pause and is readable by the graph");
    nmf_native_needs_t needs;
    if (nmf_native_assess(b, &needs) != NMF_OK)
        return NMF_OUT_OF_MEMORY;
    if (!needs.supported)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: native scalar graphs support int/bool/time storage, "
                          "checked integer arithmetic, exact integer comparisons and synchronous scalar actions");
    if (!agree(prototypes, why, "Identity", "Binary Switch", "Nop", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the exact Identity, Binary Switch and "
                          "Nop catalog signatures%s",
                          b->uses.any ? "behavior.native-any.v1" : "native-sync.scalar.v1",
                          said(why));
    if (b->machine_count && protocol < NMF_NATIVE_FSM_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: fsm requires the native state machine ledger");
    if (b->uses.edges && protocol < NMF_NATIVE_EDGE_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: edges require the native edge ledger");
    if (b->uses.any && protocol < NMF_NATIVE_ANY_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: any requires the native pulse union ledger");
    if (b->dispatch.explicit_order && protocol < NMF_NATIVE_ORDER_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: order requires the native dispatch order ledger");
    if (b->timer_count && protocol < NMF_NATIVE_TIMER_SLOTS_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: timer declarations require the native timer slot ledger");
    if (needs.transitions) {
        if (!agree(prototypes, why, "Switch On Parameter", NULL))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: behavior.native-fsm.v1 requires exact "
                              "integer Switch On Parameter%s",
                              said(why));
        /* One transition from admitted events and one from the frozen
         * timer batch per machine. */
        *transition_limit = 2u * (unsigned)b->machine_count;
    }
    if (needs.reception) {
        if (protocol < NMF_NATIVE_RECEPTION_LEDGER)
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: message and all require the native reception ledger");
        nmf_status_t bound = message_bindings(prototypes, objects, b, targets, report);
        if (bound != NMF_OK)
            return bound;
    }
    if (needs.frame && (protocol < NMF_NATIVE_FRAME_LEDGER ||
                        !agree(prototypes, why, "Get Sound Spectrum", "Switch On Parameter", NULL)))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the native Get Sound Spectrum / "
                          "integer Switch On Parameter catalog signatures%s",
                          b->uses.edges ? "behavior.native-edge.v1" : "behavior.native-frame.v1",
                          said(why));
    if (needs.frame_counter && !agree(prototypes, why, "Counter", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: positive frame timers require native Counter v2%s",
                          said(why));
    if (b->uses.time) {
        bool math = needs.activity_time || protocol < NMF_NATIVE_EDGE_LEDGER;
        bool test = math || needs.time_comparison;
        math |= needs.time_arithmetic;
        if (protocol < NMF_NATIVE_TIME_LEDGER ||
            (math && !agree(prototypes, why, "Mini Calculator", NULL)) ||
            ((test || math) && !agree(prototypes, why, "Test", NULL)) ||
            (needs.activity_time && !agree(prototypes, why, "Get Delta Time", NULL)))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: %s is missing an exact Time catalog signature "
                              "for Test, Mini Calculator or Get Delta Time v2%s",
                              b->uses.edges ? "behavior.native-edge.v1" : "native activity time",
                              said(why));
    }
    if (needs.duration_off_lattice)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: native activity-time literals must be "
                          "within 262144 ms on the 2^-28 ms lattice");
    if ((b->timer_count || needs.frame) && !agree(prototypes, why, "Keep Active", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: active frame sampling and timers require the exact "
                          "Keep Active signature%s",
                          said(why));

    if (!nmf_native_scalar_graph(b, targets, arena, out))
        return NMF_OUT_OF_MEMORY;
    return bind(prototypes, *out, report);
}

static nmf_status_t lower(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                          unsigned protocol, const nmf_behavior_t *b, uint32_t *targets,
                          nmf_arena_t *arena, nmf_ast_items_t *out, unsigned *transition_limit,
                          nmf_diagnostic_t *report)
{
    nmf_buffer_t why = {0};
    nmf_status_t status = lowered(prototypes, objects, protocol, b, targets, arena, out,
                                  transition_limit, report ? &why : NULL, report);
    free(why.data);
    return status;
}

/* Entities, vectors and time parameters: what the native scalar graph
 * cannot hold. */
static bool entity_item(const nmf_ast_item_t *v, void *user)
{
    *(const nmf_ast_item_t **)user = v;
    switch (v->kind) {
    case NMF_ITEM_EXTERN_OBJECT:
        return true;
    case NMF_ITEM_PORT:
        return !v->as.port.pulse &&
               (named(v->as.port.type.name, "vec3") ||
                (v->as.port.lane == NMF_PORT_IN && named(v->as.port.type.name, "time")));
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST:
        return named(v->as.variable.type, "vec3");
    case NMF_ITEM_EXTERN_ARRAY:
        for (size_t i = 0; i < v->as.extern_array.column_count; i++)
            if (named(v->as.extern_array.columns[i].type, "vec3"))
                return true;
        return false;
    case NMF_ITEM_NODE: {
        nmf_ast_type_name_t type = v->as.node.type;
        return type.count && (named(type.segments[type.count - 1], "Translate") ||
                              named(type.segments[type.count - 1], "Set Position"));
    }
    default:
        return false;
    }
}
static bool entity_statement(const nmf_ast_stmt_t *v, void *user)
{
    (void)user;
    return v->kind == NMF_STMT_LET && named(v->as.let.type, "vec3");
}
static bool entity_expression(const nmf_ast_expr_t *e, void *user)
{
    const nmf_ast_arguments_t *arguments;
    const nmf_ast_item_t *item = *(const nmf_ast_item_t **)user;
    return nmf_literal_call(e, &arguments) && arguments &&
           (named(e->as.path.name, "vec3") || named(e->as.path.name, "position")) &&
           !nmf_operation_callee(item, e);
}
/* What the behavior itself holds; the structure beside it is built as
 * structure. */
static bool uses_entities(nmf_ast_items_t items)
{
    const nmf_ast_item_t *item = NULL;
    const nmf_ast_search_t search = {
        .item = entity_item, .statement = entity_statement, .expression = entity_expression,
        .user = &item,
    };
    for (size_t i = 0; i < items.count; i++)
        if (!nmf_behavior_beside(items, items.data[i]) &&
            nmf_ast_search_items(&search, (nmf_ast_items_t){&items.data[i], 1}))
            return true;
    return false;
}

/* What of a behavior's graph goes into the lowered graph as it is written:
 * the structure beside the behavior, and the graph's data slots, which the
 * synthesized nodes read by name. */
static bool kept(nmf_ast_items_t items, const nmf_ast_item_t *v)
{
    return nmf_behavior_beside(items, v) || (v->kind == NMF_ITEM_PORT && !v->as.port.pulse);
}

/* The lowered behavior with what it keeps: one graph. */
static nmf_status_t beside(nmf_ast_items_t items, nmf_arena_t *arena, nmf_ast_items_t *out)
{
    size_t count = out->count;
    for (size_t i = 0; i < items.count; i++)
        count += kept(items, items.data[i]);
    if (count == out->count)
        return NMF_OK;
    nmf_ast_item_t **all = nmf_arena_alloc(arena, count * sizeof(*all));
    if (!all)
        return NMF_OUT_OF_MEMORY;
    memcpy(all, out->data, out->count * sizeof(*all));
    for (size_t i = 0, at = out->count; i < items.count; i++)
        if (kept(items, items.data[i]))
            all[at++] = items.data[i];
    *out = (nmf_ast_items_t){all, count};
    return NMF_OK;
}

nmf_status_t nmf_native_rtl_lower(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                                   unsigned protocol, nmf_ast_items_t items,
                                   const nmf_source_t *source, nmf_arena_t *arena,
                                   nmf_ast_items_t *out, unsigned *transition_limit,
                                   nmf_diagnostic_t *report)
{
    nmf_diagnostics_t diagnostics = {.quiet = !report};
    nmf_behavior_t *b = nmf_behavior_check(items, source, &diagnostics);
    nmf_status_t status = NMF_OK;
    if (!b || !nmf_behavior_check_conflicts(b, source, &diagnostics))
        status = nmf_diagnostics_report(&diagnostics, source, report);
    nmf_diagnostics_release(&diagnostics);
    if (status != NMF_OK) {
        nmf_behavior_destroy(b);
        return status;
    }
    if (uses_entities(items)) {
        nmf_behavior_destroy(b);
        return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires synchronous pulse handlers");
    }
    /* Per scope, the module first: the saved object a Wait Message targets. */
    uint32_t *targets = calloc(b->state_count + 1, sizeof(*targets));
    nmf_status_t lowered = targets ? lower(prototypes, objects, protocol, b, targets, arena, out,
                                           transition_limit, report)
                                   : NMF_OUT_OF_MEMORY;
    if (lowered == NMF_OK)
        lowered = beside(items, arena, out);
    free(targets);
    nmf_behavior_destroy(b);
    return lowered;
}
