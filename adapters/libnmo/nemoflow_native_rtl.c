/* Validate the catalog and adapt typed RTL to the native graph synthesizer. */
#include "nemoflow_rtl.h"
#include "nemoflow_native.h"
#include "../../src/artifacts/manifest.h"
#include "../../src/synthesis/native_rtl.h"
#include "object/nmo_context.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"
#include "type/nmo_type_query.h"
#include "type/nmo_object_guids.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_object_repository.h"
#include <stdlib.h>
#include <string.h>

static bool catalog(nmo_context_t *ctx)
{
    const nmo_behavior_proto_t *id = flow_native_find(ctx, "Identity");
    const nmo_behavior_proto_t *sw = flow_native_find(ctx, "Binary Switch");
    const nmo_behavior_proto_t *nop = flow_native_find(ctx, "Nop");
    return id && nmo_guid_equals(id->guid, NMO_GUID(0x15151652u, 0xaeefffd5u)) &&
           id->version == 65536 && id->input_count == 1 && id->output_count == 1 &&
           id->input_param_count == 1 && id->output_param_count == 1 &&
           id->input_params && id->output_params &&
           nmo_guid_equals(id->input_params[0].type_guid, CKPGUID_FLOAT) &&
           nmo_guid_equals(id->output_params[0].type_guid, CKPGUID_FLOAT) &&
           id->behavior_flags == (CKBEHAVIOR_VARIABLEPARAMETERINPUTS |
                                  CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS) &&
           id->compatible_class_id == NMO_CID_BEOBJECT && id->local_param_count == 0 &&
           id->setting_count == 0 &&
           sw && nmo_guid_equals(sw->guid, NMO_GUID(0xeb506901u, 0x984afcccu)) &&
           sw->version == 65536 && !sw->behavior_flags && sw->input_count == 1 &&
           sw->output_count == 2 && sw->outputs && sw->outputs[0] && sw->outputs[1] &&
           strcmp(sw->outputs[0], "True") == 0 &&
           strcmp(sw->outputs[1], "False") == 0 && sw->input_param_count == 1 && sw->input_params &&
           nmo_guid_equals(sw->input_params[0].type_guid, CKPGUID_BOOL) &&
           sw->compatible_class_id == NMO_CID_BEOBJECT && sw->output_param_count == 0 &&
           sw->local_param_count == 0 && sw->setting_count == 0 &&
           nop && nmo_guid_equals(nop->guid, NMO_GUID(FLOW_NATIVE_NOP_D1, FLOW_NATIVE_NOP_D2)) &&
           nop->version == FLOW_NATIVE_NOP_VERSION && nop->input_count == 1 &&
           nop->output_count == 1 && nop->compatible_class_id == NMO_CID_BEOBJECT &&
           nop->behavior_flags == (CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEOUTPUTS) &&
           nop->input_param_count == 0 && nop->output_param_count == 0 &&
           nop->local_param_count == 0 && nop->setting_count == 0;
}

static bool visit_pump_catalog(nmo_context_t *ctx)
{
    const nmo_behavior_proto_t *p = flow_native_find(ctx, "Keep Active");
    return p && nmo_guid_equals(p->guid, NMO_GUID(FLOW_NATIVE_KEEP_ACTIVE_D1,
                                                 FLOW_NATIVE_KEEP_ACTIVE_D2)) &&
           p->version == 65536 && p->compatible_class_id == NMO_CID_BEOBJECT &&
           p->behavior_flags == (CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTS) &&
           p->input_count == 2 && p->inputs && p->inputs[0] && p->inputs[1] &&
           !strcmp(p->inputs[0], "Reset") && !strcmp(p->inputs[1], "In 1") &&
           p->output_count == 2 && p->outputs && p->outputs[0] && p->outputs[1] &&
           !strcmp(p->outputs[0], "Out Reset") && !strcmp(p->outputs[1], "Out 1") &&
           p->input_param_count == 0 && p->output_param_count == 0 &&
           p->local_param_count == 1 && p->local_params &&
           nmo_guid_equals(p->local_params[0].type_guid, CKPGUID_INT) &&
           p->setting_count == 1 && p->settings &&
           nmo_guid_equals(p->settings[0].type_guid, CKPGUID_BOOL) &&
           p->local_order_count == 2 && p->local_order && p->local_order[0] && !p->local_order[1];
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

static bool integer_switch_catalog(nmo_context_t *ctx)
{
    const nmo_behavior_proto_t *match = flow_native_find(ctx, "Switch On Parameter");
    const char *in[] = {"In"}, *branches[] = {"None", "Out 1"};
    return match && nmo_guid_equals(match->guid, NMO_GUID(0x4c42aace, 0x1da45635)) &&
           match->version == 65536 && match->compatible_class_id == NMO_CID_BEOBJECT &&
           match->behavior_flags == (CKBEHAVIOR_VARIABLEOUTPUTS | CKBEHAVIOR_VARIABLEPARAMETERINPUTS |
                                     CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS) &&
           match->input_count == 1 && port_names(match->inputs, 1, in) &&
           match->output_count == 2 && port_names(match->outputs, 2, branches) &&
           match->input_param_count == 2 && match->input_params &&
           nmo_guid_equals(match->input_params[0].type_guid, CKPGUID_FLOAT) &&
           nmo_guid_equals(match->input_params[1].type_guid, CKPGUID_FLOAT) &&
           match->output_param_count == 0 && match->local_param_count == 0 &&
           match->setting_count == 1 && match->settings &&
           nmo_guid_equals(match->settings[0].type_guid, CKPGUID_FLOAT);
}

static bool frame_catalog(nmo_context_t *ctx)
{
    const nmo_behavior_proto_t *sample = flow_native_find(ctx, "Get Sound Spectrum");
    const char *in[] = {"In"}, *out[] = {"Out"};
    return sample && nmo_guid_equals(sample->guid, NMO_GUID(0x47082a75, 0x112b7c1b)) &&
           sample->version == 65536 && sample->compatible_class_id == NMO_CID_WAVESOUND &&
           sample->behavior_flags == CKBEHAVIOR_TARGETABLE &&
           sample->input_count == 1 && port_names(sample->inputs, 1, in) &&
           sample->output_count == 1 && port_names(sample->outputs, 1, out) &&
           sample->input_param_count == 2 && sample->input_params &&
           nmo_guid_equals(sample->input_params[0].type_guid, CKPGUID_INT) &&
           nmo_guid_equals(sample->input_params[1].type_guid, CKPGUID_INT) &&
           sample->output_param_count == 1 && sample->output_params &&
           nmo_guid_equals(sample->output_params[0].type_guid, CKPGUID_PERCENTAGE) &&
           sample->local_param_count == 2 && sample->local_params &&
           sample->local_params[0].name && !strcmp(sample->local_params[0].name, "Tick") &&
           nmo_guid_equals(sample->local_params[0].type_guid, CKPGUID_INT) &&
           nmo_guid_equals(sample->local_params[1].type_guid, NMO_GUID(0x4d082c90, 0x0c8339a2)) &&
           sample->setting_count == 1 && sample->settings &&
           nmo_guid_equals(sample->settings[0].type_guid, CKPGUID_INT) &&
           sample->local_order_count == 3 && sample->local_order &&
           sample->local_order[0] && !sample->local_order[1] && !sample->local_order[2] &&
           integer_switch_catalog(ctx);
}

static bool counter_catalog(nmo_context_t *ctx)
{
    const nmo_behavior_proto_t *p = flow_native_find(ctx, "Counter");
    const char *inputs[] = {"In", "Loop In"}, *outputs[] = {"Out", "Loop Out"};
    return p && nmo_guid_equals(p->guid, NMO_GUID(0x998f000f, 0xf000f899)) &&
           p->version == 131072 && p->compatible_class_id == NMO_CID_BEOBJECT && !p->behavior_flags &&
           p->input_count == 2 && port_names(p->inputs, 2, inputs) &&
           p->output_count == 2 && port_names(p->outputs, 2, outputs) &&
           p->input_param_count == 3 && p->input_params &&
           nmo_guid_equals(p->input_params[0].type_guid, CKPGUID_INT) &&
           nmo_guid_equals(p->input_params[1].type_guid, CKPGUID_INT) &&
           nmo_guid_equals(p->input_params[2].type_guid, CKPGUID_INT) &&
           p->output_param_count == 1 && p->output_params &&
           nmo_guid_equals(p->output_params[0].type_guid, CKPGUID_INT) &&
           p->local_param_count == 0 && p->setting_count == 0;
}

static bool wait_catalog(nmo_context_t *ctx)
{
    const nmo_behavior_proto_t *p = flow_native_find(ctx, "Wait Message");
    const char *in[] = {"In", "Stop"}, *out[] = {"Out"};
    return p && nmo_guid_equals(p->guid, NMO_GUID(FLOW_NATIVE_WAIT_MESSAGE_D1,
                                                 FLOW_NATIVE_WAIT_MESSAGE_D2)) &&
           p->version == 65536 && p->compatible_class_id == NMO_CID_BEOBJECT &&
           p->behavior_flags == (CKBEHAVIOR_MESSAGERECEIVER | CKBEHAVIOR_TARGETABLE) &&
           p->input_count == 2 && port_names(p->inputs, 2, in) &&
           p->output_count == 1 && port_names(p->outputs, 1, out) &&
           p->input_param_count == 1 && p->input_params && p->input_params[0].name &&
           !strcmp(p->input_params[0].name, "Message") &&
           nmo_guid_equals(p->input_params[0].type_guid, CKPGUID_MESSAGE) &&
           p->output_param_count == 0 && p->local_param_count == 0 && p->setting_count == 0;
}

static nmo_status_t message_target(nmo_context_t *ctx, const nmo_object_repository_t *origin,
                                    const char *name, uint32_t *out, nmo_flow_report_t *r)
{
    if (!name)
        return NMO_OK;
    unsigned matches = 0;
    for (size_t i = 0; origin && i < nmo_object_repository_get_count(origin); ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(origin, i);
        if (object->name && !strcmp(object->name, name) && object->file_id &&
            nmo_type_query_class_is_derived_from(nmo_context_get_type_registry(ctx),
                                                 object->class_id, NMO_CID_BEOBJECT)) {
            ++matches;
            *out = object->file_id;
        }
    }
    return matches == 1 ? NMO_OK :
        flow_error(r, NMO_ERR_NOT_SUPPORTED,
                   "E_FLOW_CAPABILITY: message target must be one saved origin behavioral object");
}

/* One Wait Message per scope: every message handler of a scope must name the
 * same message and receiver, and scopes that wait must not be active together. */
static nmo_status_t message_bindings(nmo_context_t *ctx, const nmo_object_repository_t *origin,
                                     const flow_behavior_t *b, uint32_t *targets,
                                     nmo_flow_report_t *r)
{
    const flow_reaction_t **keys = calloc(b->state_count + 1, sizeof(*keys));
    if (!keys)
        return NMO_ERR_NOMEM;
    nmo_status_t status = NMO_OK;
    int domain = -2; /* -1 is the module, nonnegative values identify a machine. */
    for (size_t i = 0; status == NMO_OK && i < b->reaction_count; ++i) {
        const flow_reaction_t *event = &b->reactions[i];
        if (event->trigger != FLOW_TRIGGER_MESSAGE)
            continue;
        const flow_reaction_t *key = keys[event->owner];
        const char *receiver = event->target.data ? event->target.data : "";
        const char *previous_receiver = key && key->target.data ? key->target.data : "";
        int machine = event->owner ? (int)b->states[event->owner - 1].machine : -1;
        if (event->entity >= 0 ||
            (key && (strcmp(key->message.data, event->message.data) ||
                     strcmp(previous_receiver, receiver))))
            status = flow_error(r, NMO_ERR_NOT_SUPPORTED,
                                "E_FLOW_CAPABILITY: behavior.native-message.v1 requires one static "
                                "message type and target per scope to preserve delivery order");
        else if (domain != -2 && domain != machine)
            status = flow_error(r, NMO_ERR_NOT_SUPPORTED,
                                "E_FLOW_CAPABILITY: simultaneously active subscription scopes "
                                "cannot preserve native message delivery order");
        domain = machine;
        keys[event->owner] = event;
    }
    if (status == NMO_OK && domain != -2 && !wait_catalog(ctx))
        status = flow_error(r, NMO_ERR_NOT_SUPPORTED,
                            "E_FLOW_CAPABILITY: behavior.native-message.v1 requires exact Wait Message v1");
    for (size_t i = 0; status == NMO_OK && domain != -2 && i <= b->state_count; ++i)
        if (keys[i])
            status = message_target(ctx, origin, keys[i]->target.data, &targets[i], r);
    free(keys);
    return status;
}

static bool time_catalog(nmo_context_t *ctx, const char *name, nmo_guid_t guid, unsigned version,
                         uint32_t flags, unsigned in_count, const nmo_guid_t *inputs,
                         unsigned out_count, const nmo_guid_t *outputs, bool branch)
{
    const nmo_behavior_proto_t *p = flow_native_find(ctx, name);
    const char *in[] = {"In"}, *out[] = {"Out"}, *branches[] = {"True", "False"};
    if (!p || !nmo_guid_equals(p->guid, guid) || p->version != version ||
        p->compatible_class_id != NMO_CID_BEOBJECT || p->behavior_flags != flags ||
        p->input_count != 1 || !port_names(p->inputs, 1, in) || p->output_count != (branch ? 2 : 1) ||
        !port_names(p->outputs, p->output_count, branch ? branches : out) ||
        p->input_param_count != in_count || (in_count && !p->input_params) ||
        p->output_param_count != out_count || (out_count && !p->output_params) ||
        p->local_param_count || p->setting_count)
        return false;
    for (unsigned i = 0; i < in_count; ++i)
        if (!nmo_guid_equals(p->input_params[i].type_guid, inputs[i]))
            return false;
    for (unsigned i = 0; i < out_count; ++i)
        if (!nmo_guid_equals(p->output_params[i].type_guid, outputs[i]))
            return false;
    return true;
}

/* ---- What the declarations of a source ask of the ledger ---------------- */

static bool named(flow_ast_name_t name, const char *text)
{
    size_t size = strlen(text);
    return name.text.size == size && !memcmp(name.text.data, text, size);
}
/* A handler whose event is one of the named calls, such as rise(x). */
typedef struct events {
    const char *const *names;
} events_t;
static bool handles(const flow_ast_item_t *v, void *user)
{
    const events_t *events = user;
    const flow_ast_arguments_t *arguments;
    if (v->kind != FLOW_ITEM_HANDLER || !flow_literal_call(v->as.handler.event, &arguments) ||
        !arguments)
        return false;
    for (const char *const *name = events->names; *name; name++)
        if (named(v->as.handler.event->as.path.name, *name))
            return true;
    return false;
}
static bool machine_item(const flow_ast_item_t *v, void *user)
{
    (void)user;
    return v->kind == FLOW_ITEM_FSM || v->kind == FLOW_ITEM_STATE || v->kind == FLOW_ITEM_ENTER ||
           v->kind == FLOW_ITEM_EXIT;
}
static bool transition(const flow_ast_stmt_t *v, void *user)
{
    (void)user;
    return v->kind == FLOW_STMT_GOTO;
}
static bool timer(const flow_ast_stmt_t *v, void *user)
{
    (void)user;
    return v->kind == FLOW_STMT_AFTER || v->kind == FLOW_STMT_CANCEL;
}
/* A handler of the frame event; an input named frame makes it a pulse. */
static bool samples_frames(flow_ast_items_t items)
{
    bool pulse = false, handler = false;
    flow_ast_items_t children;
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        if (v->kind == FLOW_ITEM_PORT && v->as.port.lane == FLOW_PORT_IN &&
            named(v->as.port.name, "frame"))
            pulse = true;
        if (v->kind == FLOW_ITEM_HANDLER && v->as.handler.event->kind == FLOW_EXPR_PATH &&
            !v->as.handler.event->as.path.count &&
            named(v->as.handler.event->as.path.name, "frame"))
            handler = true;
    }
    if (handler && !pulse)
        return true;
    for (size_t i = 0; i < items.count; i++)
        if (flow_ast_item_children(items.data[i], &children) && samples_frames(children))
            return true;
    return false;
}
static bool time_literal(const flow_ast_value_t *v, void *user)
{
    (void)user;
    return v->kind == FLOW_VALUE_TIME;
}
static bool time_item(const flow_ast_item_t *v, void *user)
{
    (void)user;
    return (v->kind == FLOW_ITEM_REG || v->kind == FLOW_ITEM_CONST) &&
           named(v->as.variable.type, "time");
}
static bool time_statement(const flow_ast_stmt_t *v, void *user)
{
    const flow_ast_arguments_t *arguments;
    (void)user;
    if (v->kind == FLOW_STMT_LET)
        return named(v->as.let.type, "time");
    /* A timer that is not counted in frames runs on activity time. */
    return v->kind == FLOW_STMT_AFTER &&
           !(flow_literal_call(v->as.after.duration, &arguments) && arguments &&
             named(v->as.after.duration->as.path.name, "frames"));
}
/* Time is used by the behaviors among the graphs, and by replacements. */
static bool uses_time(flow_ast_items_t items)
{
    static const flow_ast_search_t search = {
        .item = time_item, .statement = time_statement, .value = time_literal,
    };
    if (flow_behavior_items(items))
        return flow_ast_search_items(&search, items);
    flow_ast_items_t children;
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        if ((flow_ast_item_children(v, &children) && uses_time(children)) ||
            (v->kind == FLOW_ITEM_REPLACE && flow_ast_search_block(&search, v->as.replace.body)))
            return true;
    }
    return false;
}

typedef bool (*question_t)(flow_ast_items_t);
static bool asks(const flow_ast_t *tree, const flow_ast_search_t *search, question_t question)
{
    flow_ast_items_t items;
    for (size_t i = 0; i < tree->root_count; i++)
        if (flow_ast_root_children(tree->roots[i], &items) &&
            (search ? flow_ast_search_items(search, items) : question(items)))
            return true;
    return false;
}

bool flow_native_rtl_timed(const flow_ast_t *tree)
{
    static const flow_ast_search_t timers = {.statement = timer};
    return asks(tree, &timers, NULL) || asks(tree, NULL, samples_frames);
}

unsigned flow_native_rtl_protocol(const flow_ast_t *tree)
{
    static const char *const unions[] = {"any", NULL};
    static const char *const edges[] = {"rise", "fall", "change", NULL};
    static const char *const receptions[] = {"message", "all", NULL};
    const flow_ast_search_t any = {.item = handles, .user = &(events_t){unions}};
    const flow_ast_search_t edge = {.item = handles, .user = &(events_t){edges}};
    const flow_ast_search_t machine = {.item = machine_item, .statement = transition};
    const flow_ast_search_t reception = {.item = handles, .user = &(events_t){receptions}};
    if (asks(tree, &any, NULL))
        return FLOW_NATIVE_ANY_LEDGER;
    if (asks(tree, &edge, NULL))
        return FLOW_NATIVE_EDGE_LEDGER;
    if (asks(tree, &machine, NULL))
        return FLOW_NATIVE_FSM_LEDGER;
    if (asks(tree, &reception, NULL))
        return FLOW_NATIVE_RECEPTION_LEDGER;
    if (asks(tree, NULL, uses_time))
        return FLOW_NATIVE_TIME_LEDGER;
    return flow_native_rtl_timed(tree) ? FLOW_NATIVE_FRAME_LEDGER : FLOW_NATIVE_RTL_LEDGER;
}

static nmo_status_t lower(nmo_context_t *ctx, const nmo_object_repository_t *origin,
                          unsigned protocol, const flow_behavior_t *b, uint32_t *targets,
                          flow_arena_t *arena, flow_ast_items_t *out, unsigned *transition_limit,
                          nmo_flow_report_t *report)
{
    if (b->uses.wall)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-wall.v1 requires a verified native "
                          "monotonic clock that advances during pause and is readable by the graph");
    if (!flow_native_scalar_supported(b))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: native scalar graphs support int/bool/time storage, "
                          "closed integer arithmetic, exact integer equality and synchronous scalar actions");
    flow_native_needs_t needs;
    flow_native_scalar_needs(b, &needs);
    if (!catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the exact Identity, Binary Switch and "
                          "Nop catalog signatures",
                          b->uses.any ? "behavior.native-any.v1" : "native-sync.scalar.v1");
    if (b->machine_count && protocol < FLOW_NATIVE_FSM_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: fsm requires the native state machine ledger");
    if (b->uses.edges && protocol < FLOW_NATIVE_EDGE_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: edges require the native edge ledger");
    if (b->uses.any && protocol < FLOW_NATIVE_ANY_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: any requires the native pulse union ledger");
    if (needs.integer_equality && !integer_switch_catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-int-equality.v1 requires exact "
                          "integer Switch On Parameter");
    if (needs.transitions) {
        if (!integer_switch_catalog(ctx))
            return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: behavior.native-fsm.v1 requires exact "
                              "integer Switch On Parameter");
        /* One transition from admitted events and one from the frozen
         * timer batch per machine. */
        *transition_limit = 2u * (unsigned)b->machine_count;
    }
    if (needs.reception) {
        if (protocol < FLOW_NATIVE_RECEPTION_LEDGER)
            return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: message and all require the native reception ledger");
        NMO_RETURN_IF_ERROR(message_bindings(ctx, origin, b, targets, report));
    }
    if (b->timer_count && protocol < FLOW_NATIVE_QUEUED_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: zero-frame timers require the queued timer ledger");
    if (needs.frame && (protocol < FLOW_NATIVE_FRAME_LEDGER || !frame_catalog(ctx)))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the native Get Sound Spectrum / "
                          "integer Switch On Parameter catalog signatures",
                          b->uses.edges ? "behavior.native-edge.v1" : "behavior.native-frame.v1");
    if (needs.frame_counter && !counter_catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: positive frame timers require native Counter v2");
    if (b->uses.time) {
        const nmo_guid_t binary[] = {CKPGUID_BINARYOPERATOR, CKPGUID_FLOAT, CKPGUID_FLOAT};
        const nmo_guid_t comparison[] = {CKPGUID_COMPOPERATOR, CKPGUID_FLOAT, CKPGUID_FLOAT};
        const nmo_guid_t time[] = {CKPGUID_TIME}, scalar[] = {CKPGUID_FLOAT};
        bool math = needs.activity_time || protocol < FLOW_NATIVE_EDGE_LEDGER;
        bool test = math || needs.time_comparison;
        math |= needs.time_arithmetic;
        if (protocol < FLOW_NATIVE_TIME_LEDGER ||
            (math && !time_catalog(ctx, "Mini Calculator", NMO_GUID(0x55bc3115, 0x1dfe1e40),
                                   65536, 0, 3, binary, 1, scalar, false)) ||
            ((test || math) && !time_catalog(ctx, "Test", NMO_GUID(0x17d66d26, 0x726b7dec), 65536,
                          CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS,
                          3, comparison, 0, NULL, true)) ||
            (needs.activity_time &&
             !time_catalog(ctx, "Get Delta Time", NMO_GUID(0x47dc3232, 0x64bf203a),
                           131072, 0, 0, NULL, 1, time, false)))
            return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: %s is missing an exact Time catalog signature "
                              "for Test, Mini Calculator or Get Delta Time v2",
                              b->uses.edges ? "behavior.native-edge.v1" : "native activity time");
    }
    if (needs.duration_off_lattice)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: native activity-time literals must be "
                          "within 262144 ms on the 2^-28 ms lattice");
    if ((b->timer_count || needs.frame) && !visit_pump_catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: active frame sampling and timers require the exact Keep Active signature");

    return flow_native_scalar_graph(b, targets, arena, out) ? NMO_OK : NMO_ERR_NOMEM;
}

/* Entities, vectors and time inputs: what the native scalar graph cannot
 * hold. */
static bool entity_item(const flow_ast_item_t *v, void *user)
{
    (void)user;
    switch (v->kind) {
    case FLOW_ITEM_EXTERN_OBJECT:
        return true;
    case FLOW_ITEM_PORT:
        return !v->as.port.pulse &&
               (named(v->as.port.type, "vec3") ||
                (v->as.port.lane == FLOW_PORT_IN && named(v->as.port.type, "time")));
    case FLOW_ITEM_REG:
    case FLOW_ITEM_CONST:
        return named(v->as.variable.type, "vec3");
    case FLOW_ITEM_EXTERN_ARRAY:
        for (size_t i = 0; i < v->as.extern_array.column_count; i++)
            if (named(v->as.extern_array.columns[i].type, "vec3"))
                return true;
        return false;
    case FLOW_ITEM_NODE: {
        flow_ast_type_name_t type = v->as.node.type;
        return type.count && (named(type.segments[type.count - 1], "Translate") ||
                              named(type.segments[type.count - 1], "Set Position"));
    }
    default:
        return false;
    }
}
static bool entity_statement(const flow_ast_stmt_t *v, void *user)
{
    (void)user;
    return v->kind == FLOW_STMT_LET && named(v->as.let.type, "vec3");
}
static bool entity_expression(const flow_ast_expr_t *e, void *user)
{
    const flow_ast_arguments_t *arguments;
    (void)user;
    return flow_literal_call(e, &arguments) && arguments &&
           (named(e->as.path.name, "vec3") || named(e->as.path.name, "GetPosition"));
}
static bool uses_entities(flow_ast_items_t items)
{
    static const flow_ast_search_t search = {
        .item = entity_item, .statement = entity_statement, .expression = entity_expression,
    };
    return flow_ast_search_items(&search, items);
}

nmo_status_t flow_native_rtl_lower(nmo_context_t *ctx, const nmo_object_repository_t *origin,
                                   unsigned protocol, flow_ast_items_t items, flow_arena_t *arena,
                                   flow_ast_items_t *out, unsigned *transition_limit,
                                   nmo_flow_report_t *report)
{
    if (uses_entities(items))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires synchronous pulse handlers");

    /* Declarations reach here without the text they were written in. */
    const flow_source_t unlocated = {0};
    flow_diagnostics_t diagnostics = {0};
    nemoflow_diagnostic_t diagnostic = {0};
    flow_behavior_t *b = flow_behavior_check(items, &unlocated, &diagnostics);
    nemoflow_status_t status = NEMOFLOW_OK;
    if (!b || !flow_behavior_check_conflicts(b, &unlocated, &diagnostics))
        status = flow_diagnostics_report(&diagnostics, &unlocated, &diagnostic);
    flow_diagnostics_release(&diagnostics);
    if (status != NEMOFLOW_OK) {
        flow_behavior_destroy(b);
        return flow_core_status(report, status, &diagnostic);
    }
    /* Per scope, the module first: the saved object a Wait Message targets. */
    uint32_t *targets = calloc(b->state_count + 1, sizeof(*targets));
    nmo_status_t lowered = targets ? lower(ctx, origin, protocol, b, targets, arena, out,
                                           transition_limit, report)
                                   : NMO_ERR_NOMEM;
    free(targets);
    flow_behavior_destroy(b);
    return lowered;
}
