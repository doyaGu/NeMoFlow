/* In a closed visit, a graph input bit is consumed once. The sole sender
 * cannot be rescheduled by a child, timer or feedback edge. The receiver
 * runs after the sender and before the graph can return or be saved. */
static unsigned sends(const nmf_behavior_t *b, nmf_actions_t seq)
{
    unsigned n = 0;
    for (size_t i = 0; i < seq.count && n < 2; ++i) {
        const nmf_action_t *a = seq.items[i];
        switch (a->kind) {
        case NMF_ACTION_EMIT:
            n += !!b->outputs[a->as.output].event;
            break;
        case NMF_ACTION_IF:
            n += sends(b, a->as.branch.then) + sends(b, a->as.branch.otherwise);
            break;
        case NMF_ACTION_MATCH:
            n += sends(b, a->as.match.then) + sends(b, a->as.match.otherwise);
            break;
        case NMF_ACTION_CASE:
            n += sends(b, a->as.select.fallback);
            for (size_t k = 0; k < a->as.select.arm_count && n < 2; k++)
                n += sends(b, a->as.select.arms[k].body);
            break;
        case NMF_ACTION_FOR:
            if (sends(b, a->as.loop.body))
                return 2;
            break;
        default:
            break;
        }
    }
    return n;
}

static nmf_status_t admit_events(const nmf_behavior_t *b, nmf_diagnostic_t *report)
{
    if (!b->events)
        return NMF_OK;
    for (size_t j = 0; j < b->topology.count; j++) {
        const nmf_ast_item_t *v = b->topology.data[j];
        if (v->kind == NMF_ITEM_PORT && v->event)
            return nmf_core_error(report, NMF_UNSUPPORTED,
                "E_FLOW_CAPABILITY: event '%s' needs persistent queued transport across graph/save boundaries",
                v->as.port.name.text.data);
        if (v->kind == NMF_ITEM_CONNECT || v->kind == NMF_ITEM_GRAPH || v->kind == NMF_ITEM_NODE)
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: event routes require a queue preserving order, delay "
                                  "and generation across saves");
    }
    bool safe = !b->state_count && !b->timer_count;
    unsigned total = 0;
    for (size_t j = 0; j < b->reaction_count; j++) {
        const nmf_reaction_t *r = b->reactions + j;
        unsigned n = sends(b, r->body);
        if (!n)
            continue;
        total += n;
        safe &= r->trigger == NMF_TRIGGER_PULSE && !(r->inputs & b->valued) && r->inputs &&
                !b->inputs[nmf_first_input(r->inputs)].node.size;
    }
    for (size_t j = 0; j < b->output_count; j++) {
        const nmf_pulse_t *o = b->outputs + j;
        if (!o->event)
            continue;
        bool matched = false;
        for (size_t i = 0; i < b->input_count; i++)
            matched |= o->internal && b->inputs[i].event == o->event && (b->subscribed >> i & 1);
        safe &= matched;
    }
    if (!safe || total != 1)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: native event snapshot needs a closed single-flight proof; "
                              "multiple or pending requests require a persistent queue");
    return NMF_OK;
}
