/* Finite observations of the exact reloaded artifact. Every row identifies
 * the source obligation that requested it. Unknown use sites remain unknown.
 * This probe does not certify future callbacks or grant execution authority. */
#include "evidence_capture.inc"
#include "evidence_resources.inc"
#ifdef NMF_EVIDENCE_ENGINE
static nmo_engine_t *host_engine(nmo_context_t *ctx, const char *graph, nmo_document_t **doc) {
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, graph, NULL, doc) != NMO_OK ||
        nmo_engine_create(*doc, NULL, &engine) != NMO_OK || nmo_bb_virtools_register(engine) != NMO_OK ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK) {
        if (engine)
            nmo_engine_destroy(engine);
        return NULL;
    }
    return engine;
}

static void time_uses(nmo_engine_t *engine, size_t behavior, const nmf_behavior_t *b, nmf_actions_t body) {
    for (size_t i = 0; i < body.count; ++i) {
        const nmf_action_t *a = body.items[i];
        switch (a->kind) {
        case NMF_ACTION_ARM: {
            const nmf_timer_slot_t *t = b->timers + a->as.arm.timer;
            const nmf_value_t *duration = a->as.arm.duration;
            float ms = 0;
            bool literal = duration && duration->form == NMF_FORM_LITERAL;
            if (literal)
                memcpy(&ms, duration->words, sizeof(ms));
            double delta = engine ? nmo_engine_frame_delta(engine, 16.0f) : -1;
            printf("observation timer %zu %zu %u %d %d %.17g %.17g\n", behavior, a->span.begin,
                   a->as.arm.timer, t->clock, literal, (double)ms, delta);
            break;
        }
        case NMF_ACTION_IF:
            time_uses(engine, behavior, b, a->as.branch.then);
            time_uses(engine, behavior, b, a->as.branch.otherwise);
            break;
        case NMF_ACTION_UPDATE:
            time_uses(engine, behavior, b, a->as.update);
            break;
        case NMF_ACTION_CASE:
            for (size_t j = 0; j < a->as.select.arm_count; ++j)
                time_uses(engine, behavior, b, a->as.select.arms[j].body);
            time_uses(engine, behavior, b, a->as.select.fallback);
            break;
        case NMF_ACTION_FOR:
            time_uses(engine, behavior, b, a->as.loop.body);
            break;
        case NMF_ACTION_MATCH:
            time_uses(engine, behavior, b, a->as.match.then);
            time_uses(engine, behavior, b, a->as.match.otherwise);
            break;
        default:
            break;
        }
    }
}
#endif

static bool host_observations(nmo_context_t *ctx, const nmf_program_t *program, const char *graph) {
    if (!resource_sites(ctx, graph))
        return false;
    /* Structure copying requires an observed memberwise copier. A type's
     * width, saved payload or a rebuild alone supplies no such evidence. */
    const nmo_type_registry_t *types = nmo_context_get_type_registry(ctx);
    for (const nmf_static_fact_t *f = nmf_program_facts(program); f; f = f->next) {
        const nmo_type_descriptor_t *type =
            nmo_type_registry_find_by_guid(types, NMO_GUID(f->type.d1, f->type.d2));
        if (f->kind == NMF_FACT_PIN && type && (type->engine.parameter_flags & CKPARAMETERTYPE_STRUCT)) {
            int observed = -1;
#ifdef NMF_EVIDENCE_ENGINE
            observed = capture_value(ctx, program, graph, f, type);
#endif
            if (observed)
                printf("observation capture %zu %zu %d\n", f->id, type->engine.member_count, observed > 0);
        }
    }
    for (size_t i = 0; i < nmf_program_behavior_count(program); ++i) {
        const nmf_behavior_t *b = nmf_program_behavior(program, i);
#ifdef NMF_EVIDENCE_ENGINE
        for (size_t j = 0; j < b->entity_count; ++j) {
            nmo_document_t *doc = NULL;
            nmo_engine_t *engine = host_engine(ctx, graph, &doc);
            nmo_object_id_t id =
                engine ? nmo_engine_object_named(engine, b->entities[j].object.data, NMO_CID_3DENTITY) : 0;
            nmo_engine_entity_handle_t handle = {0};
            float matrix[16];
            bool valid = id && nmo_engine_entity_handle(engine, id, &handle) &&
                         nmo_engine_entity_resolve(engine, handle) == id &&
                         nmo_engine_entity_world_matrix(engine, id, matrix);
            bool retired = false;
            if (valid) {
                nmo_engine_destroy_object(engine, id);
                retired = !nmo_engine_entity_resolve(engine, handle);
            }
            printf("observation entity %zu %zu %u %llu %d %d\n", i, j, id,
                   (unsigned long long)handle.instance, valid, retired);
            if (engine)
                nmo_engine_destroy(engine);
            nmo_document_release(doc);
        }
        if (b->timer_count) {
            nmo_document_t *doc = NULL;
            nmo_engine_t *engine = host_engine(ctx, graph, &doc);
            for (size_t j = 0; j < b->reaction_count; ++j)
                time_uses(engine, i, b, b->reactions[j].body);
            for (size_t j = 0; j < b->timer_count; ++j)
                time_uses(engine, i, b, b->timers[j].body);
            if (engine)
                nmo_engine_destroy(engine);
            nmo_document_release(doc);
        }
#else
        for (size_t j = 0; j < b->entity_count; ++j)
            printf("observation entity %zu %zu 0 0 0 0\n", i, j);
        for (size_t j = 0; j < b->timer_count; ++j)
            printf("observation unavailable-timer %zu %zu\n", i, j);
#endif
    }
    return !ferror(stdout);
}
