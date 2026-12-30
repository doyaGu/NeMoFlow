#include "runtime.h"
#include "nmf/block_ids.h"
#include "nmf/semantics.h"
#include "../model/common.h"

void nmf_interpreter_observe(nmf_interpreter_t *in, const nmf_observer_t *observer)
{
    if (in)
        in->observer = observer ? *observer : (nmf_observer_t){0};
}

static nmf_effect_t event(const nmf_interpreter_t *in, nmf_effect_kind_t kind, unsigned index,
                          int32_t detail, nmf_type_t type, const int32_t *words, nmf_failure_t failure)
{
    nmf_effect_t e = {.frame = in->visit_frame, .kind = kind, .index = index, .detail = detail,
                      .type = type, .failure = failure};
    if (words)
        memcpy(e.words, words, nmf_type_width(type) * sizeof(*words));
    if (kind == NMF_FX_FAULT) {
        e.arithmetic = in->arithmetic;
        memcpy(e.operands, in->fault_operands, sizeof(e.operands));
    }
    return e;
}

void nmf_effect(nmf_interpreter_t *in, nmf_effect_kind_t kind, unsigned index, int32_t detail,
                nmf_type_t type, const int32_t *words, nmf_failure_t failure)
{
    if (in->observer.record) {
        nmf_effect_t e = event(in, kind, index, detail, type, words, failure);
        in->observer.record(in->observer.user, &e);
    }
}

bool nmf_snapshot(nmf_interpreter_t *in, nmf_effect_kind_t kind, unsigned index,
                  nmf_type_t type, const int32_t *words)
{
    const nmf_observer_t *o = &in->observer;
    if (!o->record && !o->accept)
        return true;
    nmf_effect_t e = event(in, kind, index, 0, type, words, NMF_FAILURE_NONE);
    if (o->accept && !o->accept(o->user, &e)) {
        in->failure = kind == NMF_FX_PARAMETER ? NMF_FAILURE_READ : NMF_FAILURE_COPY;
        e.failure = in->failure;
    }
    if (o->record)
        o->record(o->user, &e);
    return e.failure == NMF_FAILURE_NONE;
}

/* Infer a may-set from the checked source, never from the run being
 * verified. Both arms contribute, but only a taken arm can emit events. */
#define BIT(k) (UINT64_C(1) << (k))
typedef nmf_effect_bounds_t bounds_t;

static void value(bounds_t *b, const nmf_value_t *v)
{
    if (!v)
        return;
    switch (v->form) {
    case NMF_FORM_PARAMETER:
        b->effects |= BIT(NMF_FX_PARAMETER);
        b->failures |= BIT(NMF_FAILURE_READ);
        break;
    case NMF_FORM_REGISTER: b->effects |= BIT(NMF_FX_REGISTER); break;
    case NMF_FORM_POSITION:
        b->effects |= BIT(NMF_FX_POSITION);
        b->failures |= BIT(NMF_FAILURE_RESOURCE);
        break;
    case NMF_FORM_INLINE:
        if (v->inlined->count)
            b->effects |= BIT(NMF_FX_ARGUMENT);
        for (size_t i = 0; i < v->inlined->count; ++i)
            value(b, v->inlined->arguments[i].value);
        value(b, v->inlined->body);
        break;
    case NMF_FORM_BINARY: case NMF_FORM_UNARY: case NMF_FORM_SELECT:
        if (v->form != NMF_FORM_SELECT && (v->type == NMF_TYPE_INT || v->type == NMF_TYPE_TIME))
            b->failures |= BIT(NMF_FAILURE_ARITHMETIC);
        value(b, v->a);
        if (v->form != NMF_FORM_UNARY)
            value(b, v->b);
        if (v->form == NMF_FORM_SELECT)
            value(b, v->c);
        break;
    default: break;
    }
}

static void actions(const nmf_behavior_t *model, bounds_t *b, nmf_actions_t body, bool pending)
{
    for (size_t i = 0; i < body.count; ++i) {
        const nmf_action_t *a = body.items[i];
        switch (a->kind) {
        case NMF_ACTION_LET:
            value(b, a->as.let.value);
            b->effects |= BIT(NMF_FX_LET);
            break;
        case NMF_ACTION_ASSIGN:
            value(b, a->as.assign.value);
            b->effects |= BIT(a->as.assign.parameter ? NMF_FX_WRITE : NMF_FX_STORE);
            if (pending)
                b->effects |= BIT(a->as.assign.parameter ? NMF_FX_PENDING_PARAMETER : NMF_FX_PENDING_REGISTER);
            break;
        case NMF_ACTION_IF:
            value(b, a->as.branch.condition);
            actions(model, b, a->as.branch.then, pending);
            actions(model, b, a->as.branch.otherwise, pending);
            break;
        case NMF_ACTION_UPDATE: actions(model, b, a->as.update, true); break;
        case NMF_ACTION_CASE:
            value(b, a->as.select.selector);
            for (size_t k = 0; k < a->as.select.arm_count; ++k)
                actions(model, b, a->as.select.arms[k].body, pending);
            actions(model, b, a->as.select.fallback, pending);
            break;
        case NMF_ACTION_FOR:
            value(b, a->as.loop.start);
            value(b, a->as.loop.end);
            value(b, a->as.loop.step);
            actions(model, b, a->as.loop.body, pending);
            break;
        case NMF_ACTION_MATCH:
            if (a->as.match.action) {
                nmf_action_t *inner = a->as.match.action;
                actions(model, b, (nmf_actions_t){&inner, 1}, pending);
            }
            actions(model, b, a->as.match.then, pending);
            actions(model, b, a->as.match.otherwise, pending);
            break;
        case NMF_ACTION_ARRAY:
            value(b, a->as.array.row);
            value(b, a->as.array.value);
            value(b, a->as.array.token);
            b->effects |= BIT(a->as.array.value ? NMF_FX_CELL_WRITE : NMF_FX_CELL_READ);
            if (model->columns[a->as.array.column].operation >= NMF_ROWS_APPEND_FLAG &&
                model->columns[a->as.array.column].operation != NMF_ROWS_FLAG &&
                model->columns[a->as.array.column].operation != NMF_ROWS_TEXT)
                b->effects |= BIT(NMF_FX_CELL_WRITE);
            b->failures |= BIT(NMF_FAILURE_RESOURCE) | BIT(NMF_FAILURE_NOT_FOUND);
            break;
        case NMF_ACTION_CALL:
            value(b, a->as.call.vector);
            for (size_t j = 0; j < a->as.call.argument_count; ++j)
                value(b, a->as.call.arguments[j].value);
            if (a->as.call.vector || a->as.call.argument_count)
                b->effects |= BIT(NMF_FX_CALL_ARGUMENT);
            b->effects |= BIT(NMF_FX_CALL);
            b->failures |= BIT(NMF_FAILURE_CALL);
            break;
        case NMF_ACTION_ARM:
            value(b, a->as.arm.duration);
            for (size_t j = 0; j < model->timers[a->as.arm.timer].parameter_count; ++j) {
                b->effects |= BIT(NMF_FX_TIMER_ARGUMENT);
                value(b, a->as.arm.arguments[j].value);
            }
            b->effects |= BIT(NMF_FX_ARM);
            break;
        case NMF_ACTION_CANCEL: b->effects |= BIT(NMF_FX_CANCEL); break;
        case NMF_ACTION_EMIT: b->effects |= BIT(NMF_FX_EMIT); break;
        case NMF_ACTION_GOTO: case NMF_ACTION_RETURN: break;
        }
    }
}

bounds_t nmf_behavior_effect_bounds(const nmf_behavior_t *model)
{
    bounds_t b = {0};
    if (!model)
        return b;
    b.effects = BIT(NMF_FX_VISIT) | BIT(NMF_FX_END);
    if (model->register_count)
        b.effects |= BIT(NMF_FX_STORE);
    if (model->publication_count)
        b.effects |= BIT(NMF_FX_PUBLISH);
    for (size_t i = 0; i < model->reaction_count; ++i) {
        b.effects |= BIT(NMF_FX_HANDLER);
        if (model->reactions[i].trigger == NMF_TRIGGER_MESSAGE && model->reactions[i].entity >= 0)
            b.failures |= BIT(NMF_FAILURE_RESOURCE);
        value(&b, model->reactions[i].sample);
        actions(model, &b, model->reactions[i].body, false);
    }
    for (size_t i = 0; i < model->timer_count; ++i) {
        b.effects |= BIT(NMF_FX_CALLBACK);
        b.failures |= BIT(NMF_FAILURE_CLOCK);
        actions(model, &b, model->timers[i].body, false);
    }
    if (b.effects & (BIT(NMF_FX_LET) | BIT(NMF_FX_CALL_ARGUMENT) | BIT(NMF_FX_ARGUMENT) | BIT(NMF_FX_TIMER_ARGUMENT) |
                     BIT(NMF_FX_PENDING_REGISTER) | BIT(NMF_FX_PENDING_PARAMETER)))
        b.failures |= BIT(NMF_FAILURE_COPY);
    if (b.failures)
        b.effects |= BIT(NMF_FX_FAULT);
    return b;
}

bounds_t nmf_program_effect_bounds(const nmf_program_t *program)
{
    bounds_t b = {0};
    if (!program)
        return b;
    for (size_t i = 0; i < nmf_program_behavior_count(program); ++i) {
        bounds_t graph = nmf_behavior_effect_bounds(nmf_program_behavior(program, i));
        b.effects |= graph.effects;
        b.failures |= graph.failures;
    }
    for (const nmf_static_fact_t *f = nmf_program_facts(program); f; f = f->next) {
        switch (f->kind) {
        case NMF_FACT_OPERATION: case NMF_FACT_WIRE:
            b.effects |= BIT(NMF_FX_PULL);
            /* A resolved signature alone says nothing about purity. */
            /* fall through */
        case NMF_FACT_NODE: case NMF_FACT_OPAQUE: case NMF_FACT_UNRESOLVED:
            b.effects |= BIT(NMF_FX_NATIVE) | BIT(NMF_FX_UNKNOWN) | BIT(NMF_FX_PUBLISH);
            b.failures |= BIT(NMF_FAILURE_CALL);
            break;
        case NMF_FACT_PUBLISH: b.effects |= BIT(NMF_FX_PUBLISH); break;
        case NMF_FACT_FORWARD: b.effects |= BIT(NMF_FX_FORWARD); break;
        case NMF_FACT_READ:
            b.effects |= BIT(NMF_FX_PULL);
            b.failures |= BIT(NMF_FAILURE_READ);
            break;
        default: break;
        }
    }
    if (b.failures)
        b.effects |= BIT(NMF_FX_FAULT);
    return b;
}

nmf_status_t nmf_effects_verify(bounds_t b, const nmf_effect_t *reference, size_t expected,
                                const nmf_effect_t *observed, size_t count, nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if ((!reference && expected) || (!observed && count))
        return NMF_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; ++i) {
        const nmf_effect_t *e = &observed[i];
        if ((unsigned)e->kind >= NMF_FX_COUNT || !(b.effects & BIT(e->kind)))
            return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_EFFECT: event %zu outside effect bound", i);
        if ((unsigned)e->failure >= NMF_FAILURE_COUNT || (e->failure && !(b.failures & BIT(e->failure))))
            return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_FAILURE: event %zu outside failure bound", i);
        if (i >= expected)
            return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_TRACE: unexpected event %zu", i);
        const nmf_effect_t *r = &reference[i];
        if (r->frame != e->frame || r->kind != e->kind || r->index != e->index ||
            r->detail != e->detail || r->type != e->type || r->failure != e->failure ||
            memcmp(r->words, e->words, sizeof(r->words)) || r->arithmetic != e->arithmetic ||
            memcmp(r->operands, e->operands, sizeof(r->operands)))
            return nmf_core_error(d, NMF_INVALID_SOURCE,
                                  "E_FLOW_TRACE: event %zu differs (frame %llu/%llu, kind %u/%u, "
                                  "index %u/%u, detail %d/%d, word %d/%d, failure %u/%u, "
                                  "arithmetic %d(%d,%d)/%d(%d,%d))",
                                  i, (unsigned long long)r->frame, (unsigned long long)e->frame,
                                  (unsigned)r->kind, (unsigned)e->kind, r->index, e->index,
                                  r->detail, e->detail, r->words[0], e->words[0],
                                  (unsigned)r->failure, (unsigned)e->failure,
                                  r->arithmetic, r->operands[0], r->operands[1],
                                  e->arithmetic, e->operands[0], e->operands[1]);
    }
    if (count != expected)
        return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_TRACE: missing event %zu", count);
    return NMF_OK;
}
