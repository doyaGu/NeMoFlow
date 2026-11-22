/* Behaviors as graphs of catalog blocks: whether the catalog has the blocks
 * a behavior needs, exactly as NeMoFlow expects them, and the declarations
 * of the graph. */
#include "lower.h"

#include "literal.h"
#include "../model/common.h"
#include "../../include/nmf/native.h"
#include "../synthesis/native.h"

#include <stdlib.h>
#include <string.h>

static bool catalog(nmf_prototypes_t *prototypes)
{
    const nmf_prototype_t *id = nmf_prototypes_find(prototypes, "Identity");
    const nmf_prototype_t *sw = nmf_prototypes_find(prototypes, "Binary Switch");
    const nmf_prototype_t *nop = nmf_prototypes_find(prototypes, "Nop");
    return id && nmf_guid_equal(id->guid, NMF_BLOCK_IDENTITY) &&
           id->version == 65536 && id->input_count == 1 && id->output_count == 1 &&
           id->input_parameter_count == 1 && id->output_parameter_count == 1 &&
           id->input_parameters && id->output_parameters &&
           nmf_guid_equal(id->input_parameters[0].type, NMF_GUID_FLOAT) &&
           nmf_guid_equal(id->output_parameters[0].type, NMF_GUID_FLOAT) &&
           id->flags == (NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS |
                                  NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS) &&
           id->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT && id->local_count == 0 &&
           id->setting_count == 0 &&
           sw && nmf_guid_equal(sw->guid, NMF_BLOCK_BINARY_SWITCH) &&
           sw->version == 65536 && !sw->flags && sw->input_count == 1 &&
           sw->output_count == 2 && sw->outputs && sw->outputs[0] && sw->outputs[1] &&
           strcmp(sw->outputs[0], "True") == 0 &&
           strcmp(sw->outputs[1], "False") == 0 && sw->input_parameter_count == 1 && sw->input_parameters &&
           nmf_guid_equal(sw->input_parameters[0].type, NMF_GUID_BOOL) &&
           sw->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT && sw->output_parameter_count == 0 &&
           sw->local_count == 0 && sw->setting_count == 0 &&
           nop && nmf_guid_equal(nop->guid, NMF_BLOCK_NOP) &&
           nop->version == NMF_BLOCK_NOP_VERSION && nop->input_count == 1 &&
           nop->output_count == 1 && nop->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT &&
           nop->flags == (NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_VARIABLE_OUTPUTS) &&
           nop->input_parameter_count == 0 && nop->output_parameter_count == 0 &&
           nop->local_count == 0 && nop->setting_count == 0;
}

static bool visit_pump_catalog(nmf_prototypes_t *prototypes)
{
    const nmf_prototype_t *p = nmf_prototypes_find(prototypes, "Keep Active");
    return p && nmf_guid_equal(p->guid, NMF_BLOCK_KEEP_ACTIVE) &&
           p->version == 65536 && p->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT &&
           p->flags == (NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_CREATES_OUTPUTS) &&
           p->input_count == 2 && p->inputs && p->inputs[0] && p->inputs[1] &&
           !strcmp(p->inputs[0], "Reset") && !strcmp(p->inputs[1], "In 1") &&
           p->output_count == 2 && p->outputs && p->outputs[0] && p->outputs[1] &&
           !strcmp(p->outputs[0], "Out Reset") && !strcmp(p->outputs[1], "Out 1") &&
           p->input_parameter_count == 0 && p->output_parameter_count == 0 &&
           p->local_count == 1 && p->locals &&
           nmf_guid_equal(p->locals[0].type, NMF_GUID_INT) &&
           p->setting_count == 1 && p->settings &&
           nmf_guid_equal(p->settings[0].type, NMF_GUID_BOOL) &&
           p->setting_order[0] && !p->setting_order[1];
}

static bool port_names(const char *const *actual, unsigned count, const char *const *expected)
{
    if (!actual)
        return false;
    for (unsigned i = 0; i < count; ++i)
        if (!actual[i] || strcmp(actual[i], expected[i]))
            return false;
    return true;
}

static bool integer_switch_catalog(nmf_prototypes_t *prototypes)
{
    const nmf_prototype_t *match = nmf_prototypes_find(prototypes, "Switch On Parameter");
    const char *in[] = {"In"}, *branches[] = {"None", "Out 1"};
    return match && nmf_guid_equal(match->guid, NMF_BLOCK_SWITCH_ON_PARAMETER) &&
           match->version == 65536 && match->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT &&
           match->flags == (NMF_BEHAVIOR_VARIABLE_OUTPUTS | NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS |
                                     NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS) &&
           match->input_count == 1 && port_names(match->inputs, 1, in) &&
           match->output_count == 2 && port_names(match->outputs, 2, branches) &&
           match->input_parameter_count == 2 && match->input_parameters &&
           nmf_guid_equal(match->input_parameters[0].type, NMF_GUID_FLOAT) &&
           nmf_guid_equal(match->input_parameters[1].type, NMF_GUID_FLOAT) &&
           match->output_parameter_count == 0 && match->local_count == 0 &&
           match->setting_count == 1 && match->settings &&
           nmf_guid_equal(match->settings[0].type, NMF_GUID_FLOAT);
}

static bool frame_catalog(nmf_prototypes_t *prototypes)
{
    const nmf_prototype_t *sample = nmf_prototypes_find(prototypes, "Get Sound Spectrum");
    const char *in[] = {"In"}, *out[] = {"Out"};
    return sample && nmf_guid_equal(sample->guid, NMF_BLOCK_GET_SOUND_SPECTRUM) &&
           sample->version == 65536 && sample->compatible_class == NMF_CLASS_WAVE_SOUND &&
           sample->flags == NMF_BEHAVIOR_TARGETABLE &&
           sample->input_count == 1 && port_names(sample->inputs, 1, in) &&
           sample->output_count == 1 && port_names(sample->outputs, 1, out) &&
           sample->input_parameter_count == 2 && sample->input_parameters &&
           nmf_guid_equal(sample->input_parameters[0].type, NMF_GUID_INT) &&
           nmf_guid_equal(sample->input_parameters[1].type, NMF_GUID_INT) &&
           sample->output_parameter_count == 1 && sample->output_parameters &&
           nmf_guid_equal(sample->output_parameters[0].type, NMF_GUID_PERCENTAGE) &&
           sample->local_count == 2 && sample->locals &&
           sample->locals[0].name && !strcmp(sample->locals[0].name, "Tick") &&
           nmf_guid_equal(sample->locals[0].type, NMF_GUID_INT) &&
           nmf_guid_equal(sample->locals[1].type, (nmf_guid_t){0x4d082c90, 0x0c8339a2}) &&
           sample->setting_count == 1 && sample->settings &&
           nmf_guid_equal(sample->settings[0].type, NMF_GUID_INT) &&
           sample->setting_order[0] && !sample->setting_order[1] && !sample->setting_order[2] &&
           integer_switch_catalog(prototypes);
}

static bool counter_catalog(nmf_prototypes_t *prototypes)
{
    const nmf_prototype_t *p = nmf_prototypes_find(prototypes, "Counter");
    const char *inputs[] = {"In", "Loop In"}, *outputs[] = {"Out", "Loop Out"};
    return p && nmf_guid_equal(p->guid, NMF_BLOCK_COUNTER) &&
           p->version == 131072 && p->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT && !p->flags &&
           p->input_count == 2 && port_names(p->inputs, 2, inputs) &&
           p->output_count == 2 && port_names(p->outputs, 2, outputs) &&
           p->input_parameter_count == 3 && p->input_parameters &&
           nmf_guid_equal(p->input_parameters[0].type, NMF_GUID_INT) &&
           nmf_guid_equal(p->input_parameters[1].type, NMF_GUID_INT) &&
           nmf_guid_equal(p->input_parameters[2].type, NMF_GUID_INT) &&
           p->output_parameter_count == 1 && p->output_parameters &&
           nmf_guid_equal(p->output_parameters[0].type, NMF_GUID_INT) &&
           p->local_count == 0 && p->setting_count == 0;
}

static bool wait_catalog(nmf_prototypes_t *prototypes)
{
    const nmf_prototype_t *p = nmf_prototypes_find(prototypes, "Wait Message");
    const char *in[] = {"In", "Stop"}, *out[] = {"Out"};
    return p && nmf_guid_equal(p->guid, NMF_BLOCK_WAIT_MESSAGE) &&
           p->version == 65536 && p->compatible_class == NMF_CLASS_BEHAVIORAL_OBJECT &&
           p->flags == (NMF_BEHAVIOR_MESSAGE_RECEIVER | NMF_BEHAVIOR_TARGETABLE) &&
           p->input_count == 2 && port_names(p->inputs, 2, in) &&
           p->output_count == 1 && port_names(p->outputs, 1, out) &&
           p->input_parameter_count == 1 && p->input_parameters && p->input_parameters[0].name &&
           !strcmp(p->input_parameters[0].name, "Message") &&
           nmf_guid_equal(p->input_parameters[0].type, NMF_GUID_MESSAGE) &&
           p->output_parameter_count == 0 && p->local_count == 0 && p->setting_count == 0;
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
    if (status == NMF_OK && domain != -2 && !wait_catalog(prototypes))
        status = nmf_core_error(r, NMF_UNSUPPORTED,
                            "E_FLOW_CAPABILITY: behavior.native-message.v1 requires exact Wait Message v1");
    for (size_t i = 0; status == NMF_OK && domain != -2 && i <= b->state_count; ++i)
        if (keys[i])
            status = message_target(objects, keys[i]->target.data, &targets[i], r);
    free(keys);
    return status;
}

static bool time_catalog(nmf_prototypes_t *prototypes, const char *name, nmf_guid_t guid, unsigned version,
                         uint32_t flags, unsigned in_count, const nmf_guid_t *inputs,
                         unsigned out_count, const nmf_guid_t *outputs, bool branch)
{
    const nmf_prototype_t *p = nmf_prototypes_find(prototypes, name);
    const char *in[] = {"In"}, *out[] = {"Out"}, *branches[] = {"True", "False"};
    if (!p || !nmf_guid_equal(p->guid, guid) || p->version != version ||
        p->compatible_class != NMF_CLASS_BEHAVIORAL_OBJECT || p->flags != flags ||
        p->input_count != 1 || !port_names(p->inputs, 1, in) || p->output_count != (branch ? 2 : 1) ||
        !port_names(p->outputs, p->output_count, branch ? branches : out) ||
        p->input_parameter_count != in_count || (in_count && !p->input_parameters) ||
        p->output_parameter_count != out_count || (out_count && !p->output_parameters) ||
        p->local_count || p->setting_count)
        return false;
    for (unsigned i = 0; i < in_count; ++i)
        if (!nmf_guid_equal(p->input_parameters[i].type, inputs[i]))
            return false;
    for (unsigned i = 0; i < out_count; ++i)
        if (!nmf_guid_equal(p->output_parameters[i].type, outputs[i]))
            return false;
    return true;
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
    const nmf_source_t unlocated = {0};
    nmf_diagnostics_t diagnostics = {0};
    nmf_behavior_t *b = nmf_behavior_check(items, &unlocated, &diagnostics);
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

static nmf_status_t lower(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                          unsigned protocol, const nmf_behavior_t *b, uint32_t *targets,
                          nmf_arena_t *arena, nmf_ast_items_t *out, unsigned *transition_limit,
                          nmf_diagnostic_t *report)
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
                          "closed integer arithmetic, exact integer equality and synchronous scalar actions");
    if (!catalog(prototypes))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the exact Identity, Binary Switch and "
                          "Nop catalog signatures",
                          b->uses.any ? "behavior.native-any.v1" : "native-sync.scalar.v1");
    if (b->machine_count && protocol < NMF_NATIVE_FSM_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: fsm requires the native state machine ledger");
    if (b->uses.edges && protocol < NMF_NATIVE_EDGE_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: edges require the native edge ledger");
    if (b->uses.any && protocol < NMF_NATIVE_ANY_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: any requires the native pulse union ledger");
    if (needs.integer_equality && !integer_switch_catalog(prototypes))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-int-equality.v1 requires exact "
                          "integer Switch On Parameter");
    if (needs.transitions) {
        if (!integer_switch_catalog(prototypes))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: behavior.native-fsm.v1 requires exact "
                              "integer Switch On Parameter");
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
    if (b->timer_count && protocol < NMF_NATIVE_QUEUED_LEDGER)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: zero-frame timers require the queued timer ledger");
    if (needs.frame && (protocol < NMF_NATIVE_FRAME_LEDGER || !frame_catalog(prototypes)))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the native Get Sound Spectrum / "
                          "integer Switch On Parameter catalog signatures",
                          b->uses.edges ? "behavior.native-edge.v1" : "behavior.native-frame.v1");
    if (needs.frame_counter && !counter_catalog(prototypes))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: positive frame timers require native Counter v2");
    if (b->uses.time) {
        const nmf_guid_t binary[] = {NMF_GUID_BINARY_OPERATOR, NMF_GUID_FLOAT, NMF_GUID_FLOAT};
        const nmf_guid_t comparison[] = {NMF_GUID_COMPARISON_OPERATOR, NMF_GUID_FLOAT, NMF_GUID_FLOAT};
        const nmf_guid_t time[] = {NMF_GUID_TIME}, scalar[] = {NMF_GUID_FLOAT};
        bool math = needs.activity_time || protocol < NMF_NATIVE_EDGE_LEDGER;
        bool test = math || needs.time_comparison;
        math |= needs.time_arithmetic;
        if (protocol < NMF_NATIVE_TIME_LEDGER ||
            (math && !time_catalog(prototypes, "Mini Calculator", NMF_BLOCK_MINI_CALCULATOR,
                                   65536, 0, 3, binary, 1, scalar, false)) ||
            ((test || math) && !time_catalog(prototypes, "Test", NMF_BLOCK_TEST, 65536,
                          NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS | NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS,
                          3, comparison, 0, NULL, true)) ||
            (needs.activity_time &&
             !time_catalog(prototypes, "Get Delta Time", NMF_BLOCK_GET_DELTA_TIME,
                           131072, 0, 0, NULL, 1, time, false)))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: %s is missing an exact Time catalog signature "
                              "for Test, Mini Calculator or Get Delta Time v2",
                              b->uses.edges ? "behavior.native-edge.v1" : "native activity time");
    }
    if (needs.duration_off_lattice)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: native activity-time literals must be "
                          "within 262144 ms on the 2^-28 ms lattice");
    if ((b->timer_count || needs.frame) && !visit_pump_catalog(prototypes))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: active frame sampling and timers require the exact Keep Active signature");

    return nmf_native_scalar_graph(b, targets, arena, out) ? NMF_OK : NMF_OUT_OF_MEMORY;
}

/* Entities, vectors and time inputs: what the native scalar graph cannot
 * hold. */
static bool entity_item(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    switch (v->kind) {
    case NMF_ITEM_EXTERN_OBJECT:
        return true;
    case NMF_ITEM_PORT:
        return !v->as.port.pulse &&
               (named(v->as.port.type, "vec3") ||
                (v->as.port.lane == NMF_PORT_IN && named(v->as.port.type, "time")));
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
    (void)user;
    return nmf_literal_call(e, &arguments) && arguments &&
           (named(e->as.path.name, "vec3") || named(e->as.path.name, "position"));
}
/* What the behavior itself holds; the structure beside it is built as
 * structure. */
static bool uses_entities(nmf_ast_items_t items)
{
    static const nmf_ast_search_t search = {
        .item = entity_item, .statement = entity_statement, .expression = entity_expression,
    };
    for (size_t i = 0; i < items.count; i++)
        if (!nmf_behavior_beside(items, items.data[i]) &&
            nmf_ast_search_items(&search, (nmf_ast_items_t){&items.data[i], 1}))
            return true;
    return false;
}

/* The lowered behavior with the structure beside it: one graph. */
static nmf_status_t beside(nmf_ast_items_t items, nmf_arena_t *arena, nmf_ast_items_t *out)
{
    size_t count = out->count;
    for (size_t i = 0; i < items.count; i++)
        count += nmf_behavior_beside(items, items.data[i]);
    if (count == out->count)
        return NMF_OK;
    nmf_ast_item_t **all = nmf_arena_alloc(arena, count * sizeof(*all));
    if (!all)
        return NMF_OUT_OF_MEMORY;
    memcpy(all, out->data, out->count * sizeof(*all));
    for (size_t i = 0, at = out->count; i < items.count; i++)
        if (nmf_behavior_beside(items, items.data[i]))
            all[at++] = items.data[i];
    *out = (nmf_ast_items_t){all, count};
    return NMF_OK;
}

nmf_status_t nmf_native_rtl_lower(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                                   unsigned protocol, nmf_ast_items_t items, nmf_arena_t *arena,
                                   nmf_ast_items_t *out, unsigned *transition_limit,
                                   nmf_diagnostic_t *report)
{
    if (uses_entities(items))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires synchronous pulse handlers");

    /* Declarations reach here without the text they were written in. */
    const nmf_source_t unlocated = {0};
    nmf_diagnostics_t diagnostics = {0};
    nmf_diagnostic_t diagnostic = {0};
    nmf_behavior_t *b = nmf_behavior_check(items, &unlocated, &diagnostics);
    nmf_status_t status = NMF_OK;
    if (!b || !nmf_behavior_check_conflicts(b, &unlocated, &diagnostics))
        status = nmf_diagnostics_report(&diagnostics, &unlocated, &diagnostic);
    nmf_diagnostics_release(&diagnostics);
    if (status != NMF_OK) {
        nmf_behavior_destroy(b);
        if (report)
            *report = diagnostic;
        return status;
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
