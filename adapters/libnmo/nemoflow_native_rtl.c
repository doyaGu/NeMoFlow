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
#include <math.h>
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

static nmo_status_t message_bindings(nmo_context_t *ctx, const nmo_object_repository_t *origin,
                                     const flow_rtl_t *rtl, uint32_t *targets, nmo_flow_report_t *r)
{
    const flow_rtl_event_t *keys[FLOW_IR_STATES + 1] = {0};
    int domain = -2; /* -1 is the module, nonnegative values identify a machine. */
    for (size_t i = 0; i < rtl->event_count; ++i) {
        const flow_rtl_event_t *event = &rtl->events[i];
        if (event->kind != FLOW_EVENT_MESSAGE)
            continue;
        const flow_rtl_event_t *key = keys[event->owner];
        const char *receiver = event->target ? event->target : "";
        const char *previous_receiver = key && key->target ? key->target : "";
        if (event->reference >= 0 ||
            (key && (strcmp(key->message, event->message) ||
                     strcmp(previous_receiver, receiver))))
            return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: behavior.native-message.v1 requires one static "
                              "message type and target per scope to preserve delivery order");
        int machine = event->owner ? (int)rtl->states[event->owner - 1].machine : -1;
        if (domain != -2 && domain != machine)
            return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: simultaneously active subscription scopes "
                              "cannot preserve native message delivery order");
        domain = machine;
        keys[event->owner] = event;
    }
    if (domain == -2)
        return NMO_OK;
    if (!wait_catalog(ctx))
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-message.v1 requires exact Wait Message v1");
    for (size_t i = 0; i <= rtl->state_count; ++i)
        if (keys[i])
            NMO_RETURN_IF_ERROR(message_target(ctx, origin, keys[i]->target, &targets[i], r));
    return NMO_OK;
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

unsigned flow_native_rtl_protocol(yyjson_mut_val *items)
{
    if (flow_rtl_any_items(items))
        return FLOW_NATIVE_ANY_LEDGER;
    if (flow_rtl_edge_items(items))
        return FLOW_NATIVE_EDGE_LEDGER;
    if (flow_rtl_fsm_items(items))
        return FLOW_NATIVE_FSM_LEDGER;
    if (flow_rtl_event_items(items))
        return FLOW_NATIVE_RECEPTION_LEDGER;
    if (flow_rtl_time_items(items))
        return FLOW_NATIVE_TIME_LEDGER;
    return flow_rtl_timed_items(items) ? FLOW_NATIVE_FRAME_LEDGER : FLOW_NATIVE_RTL_LEDGER;
}

nmo_status_t flow_native_rtl_lower(nmo_context_t *ctx, const nmo_object_repository_t *origin,
                                   unsigned protocol, yyjson_mut_val *items,
                                   yyjson_mut_doc *doc,
                                   yyjson_mut_val **out, unsigned *transition_limit,
                                   nmo_flow_report_t *report)
{
    if (flow_rtl_entity_items(items))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: native-sync.scalar.v1 requires synchronous pulse handlers");

    flow_rtl_t rtl;
    nemoflow_diagnostic_t diagnostic = {0};
    nemoflow_status_t checked = flow_core_check_rtl(items, &rtl, &diagnostic);
    if (checked != NEMOFLOW_OK)
        return flow_core_status(report, checked, &diagnostic);
    if (rtl.wall)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-wall.v1 requires a verified native "
                          "monotonic clock that advances during pause and is readable by the graph");
    if (!flow_native_scalar_supported(&rtl))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: native scalar graphs support int/bool/time storage, "
                          "closed integer arithmetic, exact integer equality and synchronous scalar actions");
    if (!catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the exact Identity, Binary Switch and "
                          "Nop catalog signatures",
                          rtl.any ? "behavior.native-any.v1" : "native-sync.scalar.v1");
    if (rtl.machine_count && protocol < FLOW_NATIVE_FSM_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: fsm requires the native state machine ledger");
    if (rtl.edges && protocol < FLOW_NATIVE_EDGE_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: edges require the native edge ledger");
    if (rtl.any && protocol < FLOW_NATIVE_ANY_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: any requires the native pulse union ledger");
    if (flow_native_scalar_needs_integer_equality(&rtl) && !integer_switch_catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: behavior.native-int-equality.v1 requires exact "
                          "integer Switch On Parameter");
    for (size_t i = 0; i < rtl.stmt_count; ++i)
        if (rtl.stmts[i].op == RTL_GOTO) {
            if (!integer_switch_catalog(ctx))
                return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                                  "E_FLOW_CAPABILITY: behavior.native-fsm.v1 requires exact "
                                  "integer Switch On Parameter");
            /* One transition from admitted events and one from the frozen
             * timer batch per machine. */
            *transition_limit = 2u * (unsigned)rtl.machine_count;
            break;
        }
    uint32_t targets[FLOW_IR_STATES + 1] = {0};
    if (rtl.event_count) {
        if (protocol < FLOW_NATIVE_RECEPTION_LEDGER)
            return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: message and all require the native reception ledger");
        NMO_RETURN_IF_ERROR(message_bindings(ctx, origin, &rtl, targets, report));
    }
    if (rtl.timer_count && protocol < FLOW_NATIVE_QUEUED_LEDGER)
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: zero-frame timers require the queued timer ledger");
    bool clocked = flow_native_scalar_needs_frame(&rtl);
    if (clocked && (protocol < FLOW_NATIVE_FRAME_LEDGER || !frame_catalog(ctx)))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the native Get Sound Spectrum / "
                          "integer Switch On Parameter catalog signatures",
                          rtl.edges ? "behavior.native-edge.v1" : "behavior.native-frame.v1");
    bool activity_time = false;
    for (size_t i = 0; i < rtl.timer_count; ++i) {
        activity_time |= rtl.timers[i].kind == FLOW_TIMER_TIME;
        if (rtl.timers[i].frames > 0 && !counter_catalog(ctx))
            return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: positive frame timers require native Counter v2");
    }
    if (rtl.time) {
        const nmo_guid_t binary[] = {CKPGUID_BINARYOPERATOR, CKPGUID_FLOAT, CKPGUID_FLOAT};
        const nmo_guid_t comparison[] = {CKPGUID_COMPOPERATOR, CKPGUID_FLOAT, CKPGUID_FLOAT};
        const nmo_guid_t time[] = {CKPGUID_TIME}, scalar[] = {CKPGUID_FLOAT};
        bool math = activity_time || protocol < FLOW_NATIVE_EDGE_LEDGER;
        bool test = math;
        for (size_t i = 0; i < rtl.expr_count; ++i) {
            const flow_rtl_expr_t *expr = &rtl.exprs[i];
            if (expr->a < 0 || rtl.exprs[expr->a].type != RTL_TIME)
                continue;
            math |= expr->op == RTL_ADD || expr->op == RTL_SUB || expr->op == RTL_NEG;
            test |= expr->op >= RTL_EQ && expr->op <= RTL_GE;
        }
        for (size_t i = 0; i < rtl.event_count; ++i)
            if (flow_event_is_edge(rtl.events[i].kind) &&
                rtl.exprs[rtl.events[i].sample].type == RTL_TIME)
                test = true;
        if (protocol < FLOW_NATIVE_TIME_LEDGER ||
            (math && !time_catalog(ctx, "Mini Calculator", NMO_GUID(0x55bc3115, 0x1dfe1e40),
                                   65536, 0, 3, binary, 1, scalar, false)) ||
            ((test || math) && !time_catalog(ctx, "Test", NMO_GUID(0x17d66d26, 0x726b7dec), 65536,
                          CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS,
                          3, comparison, 0, NULL, true)) ||
            (activity_time &&
             !time_catalog(ctx, "Get Delta Time", NMO_GUID(0x47dc3232, 0x64bf203a),
                           131072, 0, 0, NULL, 1, time, false)))
            return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: %s is missing an exact Time catalog signature "
                              "for Test, Mini Calculator or Get Delta Time v2",
                              rtl.edges ? "behavior.native-edge.v1" : "native activity time");
    }
    for (size_t i = 0; activity_time && i < rtl.stmt_count; ++i) {
        const flow_rtl_stmt_t *stmt = &rtl.stmts[i];
        if (stmt->op != RTL_ARM || rtl.timers[stmt->slot].kind != FLOW_TIMER_TIME)
            continue;
        const flow_rtl_expr_t *duration = &rtl.exprs[stmt->expr];
        if (duration->op == RTL_LITERAL) {
            float value;
            memcpy(&value, &duration->value, sizeof(value));
            double quanta = (double)value * FLOW_NATIVE_TIME_QUANTA_PER_MS;
            if (value >= 0 && (value > FLOW_NATIVE_TIME_LIMIT_MS || floor(quanta) != quanta))
                return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                                  "E_FLOW_CAPABILITY: native activity-time literals must be "
                                  "within 262144 ms on the 2^-28 ms lattice");
        }
    }
    if ((rtl.timer_count || clocked) && !visit_pump_catalog(ctx))
        return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: active frame sampling and timers require the exact Keep Active signature");

    *out = flow_native_scalar_graph(&rtl, targets, doc);
    return *out ? NMO_OK : NMO_ERR_NOMEM;
}
