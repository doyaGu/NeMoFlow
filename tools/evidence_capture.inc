/* Observe the actual Structure value in a private copy of the artifact. */
#ifdef NMF_EVIDENCE_ENGINE
#include "edit/nmo_script_edit.h"
#include "engine/sdk/nmo_engine_block.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
enum { CAPTURE_MEMBERS = 32, CAPTURE_EVENTS = 96 };
typedef struct capture_probe {
    size_t count, events;
    nmo_engine_t *engine;
    nmo_object_id_t output[CAPTURE_MEMBERS], destination[CAPTURE_MEMBERS];
    struct {
        size_t member;
        nmo_object_id_t destination;
        int32_t word;
        bool publish;
    } trace[CAPTURE_EVENTS];
    bool recording;
} capture_probe_t;
static void capture_event(const nmo_engine_event_t *event, void *user) {
    capture_probe_t *p = user;
    if (!p->recording)
        return;
    for (size_t i = 0; i < p->count; ++i) {
        bool copied = event->kind == NMO_ENGINE_EVENT_PARAMETER_WRITE && event->object_id == p->output[i];
        bool published = event->kind == NMO_ENGINE_EVENT_PARAMETER_COPY &&
                         event->object_id == p->destination[i] &&
                         (nmo_object_id_t)event->result == p->output[i];
        if (!copied && !published)
            continue;
        const void *data;
        size_t size;
        nmo_guid_t type;
        if (nmo_engine_param_value(p->engine, event->object_id, &data, &size, &type) != NMO_OK ||
            size != sizeof(int32_t) || p->events >= CAPTURE_EVENTS)
            return;
        p->trace[p->events].member = i;
        p->trace[p->events].destination = event->object_id;
        memcpy(&p->trace[p->events].word, data, sizeof(int32_t));
        p->trace[p->events++].publish = published;
        return;
    }
}
static int capture_value(nmo_context_t *ctx, const nmf_program_t *program, const char *graph,
                         const nmf_static_fact_t *fact, const nmo_type_descriptor_t *type) {
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    nmo_script_edit_tx_t *tx = NULL;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    capture_probe_t p = {.count = type->engine.member_count};
    int32_t input[CAPTURE_MEMBERS], retained[CAPTURE_MEMBERS];
    int ok = -1;
    const nmf_static_fact_t *owner_fact = NULL, *source_fact = NULL;
    size_t source_id = 0;
    for (const nmf_static_fact_t *f = nmf_program_facts(program); f; f = f->next) {
        if (f->id == fact->owner)
            owner_fact = f;
        if ((f->kind == NMF_FACT_DIRECT || f->kind == NMF_FACT_SHARED) && f->to == fact->id)
            source_id = f->from;
    }
    for (const nmf_static_fact_t *f = nmf_program_facts(program); f; f = f->next)
        if (f->id == source_id)
            source_fact = f;
    if (!owner_fact || owner_fact->kind != NMF_FACT_NODE) {
        ok = 0;
        goto done;
    }
    if (!arena || !p.count || p.count > CAPTURE_MEMBERS || !fact->name ||
        nmo_document_load_file(ctx, graph, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *source = NULL;
    nmo_object_id_t node = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id != NMO_CID_BEHAVIOR || !o->name || !owner_fact->name ||
            strcmp(o->name, owner_fact->name))
            continue;
        const nmo_behavior_state_t *b = o->state;
        if (nmo_guid_equals(b->block_guid, NMO_GUID(0x2689057b, 0x1a1a446a))) {
            if (node)
                goto done;
            node = o->id;
            if (b->out_parameters.count != p.count)
                goto done;
            for (size_t j = 0; j < p.count; ++j)
                p.output[j] = nmo_behavior_ref_array_get_id(&b->out_parameters, j);
        }
    }
    if (!node)
        goto done;
    if (!source_fact || !source_fact->name)
        goto done;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        const nmo_parameter_state_t *state = nmo_parameter_get_state(o);
        if (state && o->name && !strcmp(o->name, source_fact->name) &&
            nmo_guid_equals(state->type_guid, type->guid)) {
            if (source)
                goto done;
            source = o;
        }
    }
    if (!source)
        goto done;
    nmo_parameter_struct_member_t *fields;
    size_t count;
    if (nmo_parameter_read_struct(nmo_parameter_get_state(source), arena, &fields, &count) != NMO_OK ||
        count != p.count)
        goto done;
    for (size_t i = 0; i < p.count; ++i) {
        if (fields[i].mode == CKPARAM_MODE_MANAGER)
            input[i] = (int32_t)fields[i].manager_value;
        else if (fields[i].mode == CKPARAM_MODE_BUFFER && fields[i].buffer_size == sizeof(int32_t))
            memcpy(input + i, fields[i].buffer_data, sizeof(int32_t));
        else
            goto done;
    }
    nmo_object_id_t root, owner;
    if (nmo_script_edit_begin(doc, "Observe Structure capture", &tx) != NMO_OK ||
        nmo_script_edit_add_graph(tx, 0, "Evidence sinks", &root) != NMO_OK)
        goto done;
    for (size_t i = 0; i < p.count; ++i) {
        for (size_t j = 0; j < i; ++j)
            if (nmo_guid_equals(type->engine.members[i].type, type->engine.members[j].type)) {
                p.destination[i] = p.destination[j];
                break;
            }
        if ((!p.destination[i] && nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_LOCAL,
                                                                type->engine.members[i].type, "Published",
                                                                p.destination + i) != NMO_OK) ||
            nmo_script_edit_connect_parameter(tx, p.output[i], p.destination[i]) != NMO_OK)
            goto done;
    }
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    const nmo_object_create_desc_t owner_type = {.class_id = NMO_CID_BEOBJECT, .name = "Evidence owner"};
    if (nmo_object_edit_create(edit, &owner_type, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, root) != NMO_OK)
        goto done;
    nmo_status_t committed = nmo_script_edit_commit(tx);
    tx = NULL;
    if (committed != NMO_OK || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK)
        goto done;
    p.engine = engine;
    nmo_engine_set_trace(engine, capture_event, &p);
    nmo_engine_set_trace_events(engine, (UINT64_C(1) << NMO_ENGINE_EVENT_PARAMETER_WRITE) |
                                            (UINT64_C(1) << NMO_ENGINE_EVENT_PARAMETER_COPY));
    if (nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK ||
        !nmo_engine_behavior_exists(engine, node))
        goto done;
    p.recording = true;
    nmo_engine_call_behavior(engine, node, false);
    p.recording = false;
    if (p.events != 2 * p.count)
        goto done;
    const void *bytes;
    size_t size;
    nmo_guid_t guid;
    if (nmo_engine_param_value(engine, source->id, &bytes, &size, &guid) != NMO_OK || !size)
        goto done;
    void *zero = calloc(size, 1);
    bool overwritten = zero && nmo_engine_set_param_value(engine, source->id, zero, size) == NMO_OK;
    free(zero);
    if (!overwritten)
        goto done;
    for (size_t i = 0; i < p.count; ++i) {
        if (nmo_engine_param_value(engine, p.output[i], &bytes, &size, &guid) != NMO_OK ||
            size != sizeof(int32_t))
            goto done;
        memcpy(retained + i, bytes, sizeof(int32_t));
    }
    for (size_t i = 0; i < p.count; ++i)
        printf("observation capture-input %zu %zu %d %u\n", fact->id, i, input[i], p.destination[i]);
    for (size_t i = 0; i < p.events; ++i)
        printf("observation capture-event %zu %zu %d %u %d\n", fact->id, p.trace[i].member,
               p.trace[i].publish, p.trace[i].destination, p.trace[i].word);
    for (size_t i = 0; i < p.count; ++i)
        printf("observation capture-readback %zu %zu %d\n", fact->id, i, retained[i]);
    ok = 1;
done:
    if (tx)
        nmo_script_edit_rollback(tx);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    nmo_arena_destroy(arena);
    return ok;
}
#endif
