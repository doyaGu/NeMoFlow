/* Inspect the saved document in a fresh context, without the compiler's
 * symbol table, load order, or knowledge of the assigned file IDs. */
#include "nmo.h"
#include "document/nmo_document_load.h"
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
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_DATAARRAY)
            table = o->id;
        if (o->class_id == NMO_CID_BEHAVIOR && o->name && !strcmp(o->name, "Main"))
            script = o->id;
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
    return locals == 4 && hosts == 2 && table && script && data == table && page == script;
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = getenv("NMO_DATA_DIR")});
    nmo_document_t *doc = NULL;
    bool ok = ctx && nmo_document_load_file(ctx, argv[1], NULL, &doc) == NMO_OK &&
              (!strcmp(argv[2], "roles") ? roles(doc) : shared(doc, argv[2]));
    if (doc)
        nmo_document_release(doc);
    if (ctx)
        nmo_context_release(ctx);
    if (!ok)
        fprintf(stderr, "wrong object, host, scene, or allocation order after loading %s\n", argv[1]);
    return ok ? 0 : 1;
}
