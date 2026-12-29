/* Inspect the saved document in a fresh context, without the compiler's
 * symbol table, load order, or knowledge of the assigned file IDs. */
#include "nmo.h"
#include "document/nmo_document_load.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_level_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool shared(nmo_document_t *doc, const char *order)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *scene = NULL, *level = NULL, *table = NULL, *scripts[2] = {0};
    bool shared_name = !strcmp(order, "shared");
    size_t script_count = 0, expected = shared_name ? 2 : 1;
    nmo_object_id_t refs[2];
    size_t n = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (!o || !o->state)
            return false;
        switch (o->class_id) {
        case NMO_CID_LEVEL: level = o; break;
        case NMO_CID_SCENE: scene = o; break;
        case NMO_CID_DATAARRAY:
            if (table || !o->name || strcmp(o->name, "ScreenModes"))
                return false;
            table = o;
            break;
        case NMO_CID_BEHAVIOR:
            if (script_count == expected || !o->name ||
                strcmp(o->name, shared_name ? "Default Level" : "defaultLevel"))
                return false;
            scripts[script_count++] = o;
            break;
        case NMO_CID_PARAMETERLOCAL: {
            const nmo_parameterlocal_state_t *slot = o->state;
            if (n == 2)
                return false;
            refs[n++] = nmo_parameter_object_id(&slot->base);
            break;
        }
        }
    }
    if (!level || !table || script_count != expected || n != 2 || refs[0] != table->id || refs[1] != table->id)
        return false;
    const nmo_level_state_t *world = level->state;
    if (world->base.scripts.count != expected)
        return false;
    if (shared_name && scripts[1]->file_id < scripts[0]->file_id) {
        const nmo_object_t *temp = scripts[0];
        scripts[0] = scripts[1];
        scripts[1] = temp;
    }
    for (size_t i = 0; i < expected; ++i)
        if (nmo_beobject_script_array_get_id(&world->base.scripts, i) != scripts[i]->id)
            return false;
    const nmo_object_t *script = scripts[0];
    if (!strcmp(order, "indexed"))
        return level->file_id == 77 && table->file_id == 6182 &&
               nmo_level_scene_contains(world, table->id) && nmo_level_scene_contains(world, script->id);
    if (!scene)
        return false;
    const nmo_scene_state_t *room = scene->state;
    const nmo_scene_object_desc_t *members = room->object_descs.data;
    return (script->file_id < level->file_id) == (shared_name || !strcmp(order, "scripts")) &&
           nmo_ref_runtime_id(&world->current_scene) == scene->id &&
           nmo_ref_runtime_id(&room->level) == level->id &&
           room->object_descs.count == 2 && nmo_ref_runtime_id(&members[0].ref) == script->id &&
           nmo_ref_runtime_id(&members[1].ref) == table->id;
}

/* A repeated host use must keep two THIS parameters, including the
 * nested one. Object and script dependencies keep their actual IDs. */
static bool roles(nmo_document_t *doc)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t table = 0, script = 0, data = 0, page = 0;
    size_t locals = 0, hosts = 0;
    nmo_object_id_t root_host = 0, nested_host = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_DATAARRAY)
            table = o->id;
        if (o->class_id == NMO_CID_BEHAVIOR && o->name && !strcmp(o->name, "Main"))
            script = o->id;
        if (o->class_id == NMO_CID_BEHAVIOR && o->name) {
            const nmo_behavior_state_t *b = o->state;
            for (size_t j = 0; j < b->local_parameters.count; ++j) {
                nmo_object_id_t id = nmo_behavior_ref_array_get_id(&b->local_parameters, j);
                const nmo_object_t *p = nmo_object_repository_find_by_id(repo, id);
                if (!p || p->class_id != NMO_CID_PARAMETERLOCAL)
                    return false;
                const nmo_parameterlocal_state_t *local = p->state;
                if (!local->is_myself)
                    continue;
                if (!strcmp(o->name, "Main") && !root_host)
                    root_host = id;
                else if (!strcmp(o->name, "nested") && !nested_host)
                    nested_host = id;
                else
                    return false;
            }
        }
        if (o->class_id != NMO_CID_PARAMETERLOCAL)
            continue;
        const nmo_parameterlocal_state_t *slot = o->state;
        ++locals;
        if (slot->is_myself)
            ++hosts;
        else if (o->name && !strcmp(o->name, "data"))
            data = nmo_parameter_object_id(&slot->base);
        else if (o->name && !strcmp(o->name, "pageRef"))
            page = nmo_parameter_object_id(&slot->base);
    }
    return locals == 4 && hosts == 2 && root_host && nested_host && root_host != nested_host &&
           table && script && data == table && page == script;
}

#ifdef NMF_UNIT_ENGINE
#include "engine_objects.h"
#include "bb/nmo_bb_virtools.h"
#include "object/builtin/nmo_parameterin_schemas.h"

typedef struct {
    const nmo_object_repository_t *repo;
    nmo_object_id_t source;
    unsigned pulls;
} sample_trace_t;

/* The two branches use Identity. Count executions consuming the original
 * parameter, including any accidental eager copies in forwarding graphs. */
static void observe_sample(const nmo_engine_event_t *event, void *user)
{
    if (event->kind != NMO_ENGINE_EVENT_EXECUTE)
        return;
    sample_trace_t *t = user;
    const nmo_object_t *o = nmo_object_repository_find_by_id(t->repo, event->behavior_id);
    if (!o || o->class_id != NMO_CID_BEHAVIOR)
        return;
    const nmo_behavior_state_t *b = o->state;
    for (size_t i = 0; i < b->in_parameters.count; ++i) {
        nmo_object_id_t id = nmo_behavior_ref_array_get_id(&b->in_parameters, i);
        const nmo_object_t *p = nmo_object_repository_find_by_id(t->repo, id);
        if (p && p->class_id == NMO_CID_PARAMETERIN && nmo_parameterin_source_id(p->state) == t->source)
            ++t->pulls;
    }
}

/* Each named local must be unique in the entire reloaded document. */
static bool expected_local(const nmo_object_repository_t *repo, const nmo_engine_t *engine,
                           const char *name, const char *kind, const char *expected)
{
    nmo_object_id_t id = local_named(repo, name);
    const void *data = NULL;
    size_t size = 0;
    nmo_guid_t type;
    if (!id || nmo_engine_param_value(engine, id, &data, &size, &type) != NMO_OK || !data)
        return false;
    if (!strcmp(kind, "str"))
        return size == strlen(expected) + 1 && !memcmp(data, expected, size);
    if (!strcmp(kind, "float")) {
        float value = strtof(expected, NULL);
        return size == sizeof(value) && !memcmp(data, &value, size);
    }
    int32_t value = (int32_t)strtol(expected, NULL, 10);
    return !strcmp(kind, "int") && size == sizeof(value) && !memcmp(data, &value, size);
}

static void record_event(const nmo_engine_event_t *event, void *user)
{
    (void)user;
    printf("%llu %u %u %u %d %u\n", (unsigned long long)event->frame, (unsigned)event->kind,
           (unsigned)event->behavior_id, (unsigned)event->object_id, event->result, event->depth);
}

static bool execute(nmo_document_t *doc, int argc, char **argv)
{
    const char *mode = argv[2];
    bool values = !strcmp(mode, "values");
    if (values && (argc < 7 || (argc - 4) % 3))
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, values ? argv[3] : "Main");
    nmo_object_id_t points = local_named(repo, "points"), result = local_named(repo, "result");
    nmo_engine_t *engine = NULL;
    sample_trace_t trace = {.repo = repo, .source = points};
    int32_t before, after, sampled;
    bool ok = bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok && !strcmp(mode, "trace")) {
        nmo_engine_set_trace(engine, record_event, NULL);
        ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_behavior_activate_input(engine, script, 0);
        for (int i = 0; ok && i < 4; ++i) {
            nmo_status_t step = nmo_engine_step(engine, 16.0f);
            printf("step %d %d\n", i, (int)step);
            if (step != NMO_OK)
                break;
        }
        nmo_engine_destroy(engine);
        return ok;
    }
    if (ok && !values)
        nmo_engine_set_trace(engine, observe_sample, &trace);
    ok = ok && nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
         (values || (points && result && word(engine, points, &before) && before == 4)) &&
         nmo_engine_behavior_activate_input(engine, script, 0) &&
         nmo_engine_step(engine, 16.0f) == NMO_OK;
    if (values) {
        for (int i = 4; ok && i < argc; i += 3) {
            ok = expected_local(repo, engine, argv[i], argv[i + 1], argv[i + 2]);
            if (!ok)
                fprintf(stderr, "expected a unique local %s holding %s\n", argv[i], argv[i + 2]);
        }
    } else {
        ok = ok && word(engine, points, &after) && after == 9 &&
             word(engine, result, &sampled) && sampled == (!strcmp(mode, "live") ? 9 : 4);
        if (ok && strcmp(mode, "wire"))
            ok = trace.pulls == (unsigned)(strcmp(mode, "skipped") != 0);
    }
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}
#endif

int main(int argc, char **argv)
{
    if (argc < 3 || (argc != 3 && strcmp(argv[2], "values")))
        return 2;
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = getenv("NMO_DATA_DIR")});
    nmo_document_t *doc = NULL;
    bool ok = ctx && nmo_document_load_file(ctx, argv[1], NULL, &doc) == NMO_OK &&
              (!strcmp(argv[2], "roles") ? roles(doc) :
#ifdef NMF_UNIT_ENGINE
               (!strcmp(argv[2], "live") || !strcmp(argv[2], "capture") ||
                !strcmp(argv[2], "skipped") || !strcmp(argv[2], "wire") ||
                !strcmp(argv[2], "values") || !strcmp(argv[2], "trace")) ? execute(doc, argc, argv) :
#endif
               shared(doc, argv[2]));
    if (doc)
        nmo_document_release(doc);
    if (ctx)
        nmo_context_release(ctx);
    if (!ok)
        fprintf(stderr, "wrong object, host, scene, or allocation order after loading %s\n", argv[1]);
    return ok ? 0 : 1;
}
