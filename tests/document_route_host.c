/* Live inputs normally populated by the parent graph or the player.
 * Saved ids refer to the document under test, never to the loaded module. */
#include "document_route_host.h"
#include "engine/nmo_engine_host.h"
#include "engine/nmo_engine_render.h"
#include "engine/sdk/nmo_engine_object.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "type/nmo_type_guids.h"
#include <string.h>

static const char *resolve_dependency(void *user, const char *name)
{
    return !strcmp(name, "host.nmo") ? user : NULL;
}

static const char *resolve_media(void *user, const char *name)
{
    if (!strcmp(name, "Extra_Hit.wav"))
        return "Extra_Hit.wav";
    if (!strcmp(name, "atari.bmp"))
        return "atari.bmp";
    return NULL;
}

static bool load_dependency(nmo_engine_t *engine, int side)
{
    nmo_engine_set_file_resolver(engine, resolve_dependency, side ? "rebuilt.nmo" : "original.nmo");
    return nmo_engine_load(engine, "host.nmo", false, NULL) == NMO_OK;
}

static bool bind_id(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                    unsigned saved, nmo_object_id_t value)
{
    const nmo_object_t *pin = nmo_object_repository_find_by_file_id(repo, saved);
    return value && pin && (pin->class_id == NMO_CID_PARAMETERLOCAL || pin->class_id == NMO_CID_PARAMETEROUT) &&
           nmo_engine_set_param_value(engine, pin->id, &value, sizeof(value)) == NMO_OK;
}

static bool bind_text(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                      unsigned saved, const char *value)
{
    const nmo_object_t *pin = nmo_object_repository_find_by_file_id(repo, saved);
    return pin && nmo_engine_set_param_value(engine, pin->id, value, strlen(value) + 1) == NMO_OK;
}

static bool loaded_group(nmo_engine_t *engine, const nmo_object_repository_t *repo)
{
    nmo_object_id_t group = nmo_engine_object_create(engine, NMO_CID_GROUP, "Loaded", true);
    nmo_object_id_t member = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Member", true);
    nmo_object_id_t table = nmo_engine_object_named(engine, "RegisterNMO", NMO_CID_DATAARRAY);
    if (!group || !member || !nmo_engine_group_add(engine, group, member) ||
        !table || nmo_engine_array_insert_row(engine, table, -1, NULL) != NMO_OK)
        return false;
    nmo_engine_cell_t cell = {.type = CKARRAYTYPE_PARAMETER, .data = &group, .size = sizeof(group)};
    return nmo_engine_array_set_cell(engine, table, 0, 0, &cell) == NMO_OK &&
           bind_id(engine, repo, 106, group) && bind_id(engine, repo, 90, group) && bind_id(engine, repo, 126, member);
}

nmo_object_id_t route_item_table(nmo_engine_t *engine, nmo_object_id_t owner)
{
    nmo_object_id_t ph = nmo_engine_object_create(engine, NMO_CID_DATAARRAY, "PH", true);
    const int columns[] = {CKARRAYTYPE_INT, CKARRAYTYPE_STRING, CKARRAYTYPE_PARAMETER,
                           CKARRAYTYPE_OBJECT, CKARRAYTYPE_INT};
    for (size_t i = 0; i < sizeof(columns) / sizeof(*columns); i++)
        if (nmo_engine_array_insert_column(engine, ph, -1, columns[i], CKPGUID_MATRIX) != NMO_OK)
            return 0;
    nmo_engine_cell_t cell = {.type = CKARRAYTYPE_OBJECT, .value = owner};
    if (!owner || nmo_engine_array_insert_row(engine, ph, -1, NULL) != NMO_OK ||
        nmo_engine_array_set_cell(engine, ph, 0, 3, &cell) != NMO_OK)
        return 0;
    return ph;
}

static bool extra_tables(nmo_engine_t *engine, const nmo_object_repository_t *repo)
{
    nmo_object_id_t owner = nmo_engine_object_named(engine, "P_Extra_Point_MF", NMO_CID_3DENTITY);
    return bind_id(engine, repo, 106, route_item_table(engine, owner)) &&
           bind_id(engine, repo, 84, nmo_engine_object_named(engine, "IngameParameter", NMO_CID_DATAARRAY)) &&
           bind_id(engine, repo, 150, nmo_engine_object_named(engine, "Energy", NMO_CID_DATAARRAY));
}

bool prepare_route_host(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                        const char *profile, unsigned edge, int side)
{
    if (!strcmp(profile, "depth"))
        return bind_id(engine, repo, 1908, nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Falling", true));
    if (!strcmp(profile, "shadow"))
        return load_dependency(engine, side) &&
               bind_text(engine, repo, 274, "P_Trafo_Wood_Shadow");
    if (!strcmp(profile, "look"))
        return load_dependency(engine, side) &&
               bind_id(engine, repo, 7565, nmo_engine_object_named(engine, "Tut_Pfeile", NMO_CID_3DENTITY));
    if (!strcmp(profile, "checkpoint"))
        return load_dependency(engine, side) &&
               nmo_engine_object_named(engine, "Tut_Checkpoint", NMO_CID_3DENTITY) &&
               bind_id(engine, repo, 91, nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Ball_Wood", true));
    if (!strcmp(profile, "arrow")) {
        if (!load_dependency(engine, side))
            return false;
        nmo_object_id_t entity = nmo_engine_object_named(engine, "Tut_Richt_Pfeil01", NMO_CID_3DOBJECT);
        nmo_object_id_t mesh = nmo_engine_entity_mesh_id(engine, entity);
        /* Do not prefill a result that the probe itself computes.
         * Get Material uses the first real group after the empty slot. */
        if (!bind_id(engine, repo, 7569, entity))
            return false;
        if (edge == 8763)
            return true;
        if (edge == 8764)
            return bind_id(engine, repo, 8717, mesh);
        return bind_id(engine, repo, 8661, nmo_engine_mesh_material(engine, mesh, 1));
    }
    if (!strcmp(profile, "settings"))
        return load_dependency(engine, side) &&
               bind_id(engine, repo, 935, nmo_engine_object_named(engine, "GameSettings", NMO_CID_DATAARRAY)) &&
               bind_id(engine, repo, 1463, nmo_engine_object_named(engine, "DB_Options", NMO_CID_DATAARRAY));
    if (!strcmp(profile, "extra"))
        return load_dependency(engine, side) && extra_tables(engine, repo);
    if (!strcmp(profile, "fan")) {
        if (!load_dependency(engine, side))
            return false;
        nmo_object_id_t table = nmo_engine_object_named(engine, "P_Modul18_ActiveSounds", NMO_CID_DATAARRAY);
        return bind_id(engine, repo, 86, nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Ball_Pos_Frame", true)) &&
               table && nmo_engine_array_set_cell_text(engine, table, 0, 0, "Misc_Ventilator_01");
    }
    if (!strcmp(profile, "atmo"))
        return load_dependency(engine, side) &&
               bind_id(engine, repo, 1421, nmo_engine_object_named(engine, "Music_Atmo_1", NMO_CID_WAVESOUND));
    if (!strcmp(profile, "music")) {
        nmo_object_id_t group = nmo_engine_object_create(engine, NMO_CID_GROUP, "Music", true);
        return load_dependency(engine, side) &&
               bind_id(engine, repo, 750, nmo_engine_object_named(engine, "DB_Options", NMO_CID_DATAARRAY)) &&
               bind_id(engine, repo, 708, group);
    }
    if (!strcmp(profile, "register"))
        return loaded_group(engine, repo);
    if (!strcmp(profile, "textures") || !strcmp(profile, "materials")) {
        bool textures = !strcmp(profile, "textures");
        nmo_object_id_t group = nmo_engine_object_create(engine, NMO_CID_GROUP, "Resources", true);
        return bind_id(engine, repo, textures ? 1100 : 1071, group);
    }
    if (!strcmp(profile, "groups")) {
        const unsigned groups[] = {1720, 2144, 2360};
        for (size_t i = 0; i < sizeof(groups) / sizeof(*groups); i++)
            if (!bind_id(engine, repo, groups[i], nmo_engine_object_create(engine, NMO_CID_GROUP, "Objects", true)))
                return false;
        return true;
    }
    if (!strcmp(profile, "sky") || !strcmp(profile, "bitmap")) {
        bool present = !strcmp(profile, "bitmap");
        nmo_engine_set_file_resolver(engine, resolve_media, NULL);
        return bind_id(engine, repo, 740, nmo_engine_object_create(engine, NMO_CID_TEXTURE, "Sky", true)) &&
               bind_id(engine, repo, 579, nmo_engine_object_create(engine, NMO_CID_GROUP, "All_Level", true)) &&
               bind_text(engine, repo, 801, present ? "atari.bmp" : "missing.bmp");
    }
    if (!strncmp(profile, "track", 5) || !strncmp(profile, "audio", 5)) {
        if (strlen(profile) != 6 || profile[5] < '1' || profile[5] > '3')
            return false;
        nmo_engine_set_file_resolver(engine, resolve_media, NULL);
        const unsigned targets[] = {131, 213, 287}, names[] = {124, 199, 280};
        int k = profile[5] - '1';
        return bind_id(engine, repo, targets[k], nmo_engine_object_create(engine, NMO_CID_WAVESOUND, "Track", true)) &&
               bind_id(engine, repo, 136, nmo_engine_object_create(engine, NMO_CID_GROUP, "Music", true)) &&
               bind_text(engine, repo, names[k], profile[0] == 'a' ? "Extra_Hit.wav" : "missing.wav");
    }
    return false;
}
