#ifndef NMF_TEST_ENGINE_OBJECTS_H
#define NMF_TEST_ENGINE_OBJECTS_H

#include "nmo_engine.h"
#include "document/nmo_document_edit.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_repository.h"
#include <string.h>

/* ---- Looking into the saved graph and the engine ----------------------- */

static nmo_object_id_t behavior_named(const nmo_object_repository_t *repo, const char *name)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_BEHAVIOR && o->name && !strcmp(o->name, name))
            return o->id;
    }
    return 0;
}

/* An object that is not part of a graph, by its name. */
static nmo_object_id_t object_named(const nmo_object_repository_t *repo, const char *name)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id != NMO_CID_BEHAVIOR && o->class_id != NMO_CID_PARAMETERLOCAL && o->name &&
            !strcmp(o->name, name))
            return o->id;
    }
    return 0;
}

/* The one local parameter with this name; 0 when there is none or several. */
static nmo_object_id_t local_named(const nmo_object_repository_t *repo, const char *name)
{
    nmo_object_id_t found = 0;
    unsigned matches = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_PARAMETERLOCAL && o->name && !strcmp(o->name, name)) {
            found = o->id;
            matches++;
        }
    }
    return matches == 1 ? found : 0;
}

static bool word(const nmo_engine_t *engine, nmo_object_id_t parameter, int32_t *out)
{
    const void *data;
    size_t size;
    nmo_guid_t type;
    if (nmo_engine_param_value(engine, parameter, &data, &size, &type) != NMO_OK ||
        size < sizeof(*out))
        return false;
    memcpy(out, data, sizeof(*out));
    return true;
}

static inline bool bind_control_script(nmo_document_t *doc, nmo_object_id_t script)
{
    nmo_object_id_t owner = 0;
    nmo_document_edit_t *edit = NULL;
    nmo_object_create_desc_t desc = {.class_id = NMO_CID_BEOBJECT, .name = "Control test owner"};
    if (!script || nmo_document_edit_begin(doc, "bind-control-test", &edit) != NMO_OK)
        return false;
    if (nmo_object_edit_create(edit, &desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, script) != NMO_OK) {
        nmo_document_edit_rollback(edit);
        return false;
    }
    return nmo_document_edit_commit(edit) == NMO_OK;
}

#endif
