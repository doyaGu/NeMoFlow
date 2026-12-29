/* Compare isolated scripts and full project runs independently of the
 * byte comparison in document_inventory.py. */
#include "nmo.h"
#include "engine_objects.h"
#include "engine_harness.h"
#include "nmf/libnmo_engine.h"
#include "document_route_host.h"
#include "nmo_engine.h"
#include "bb/nmo_bb_virtools.h"
#ifdef NMF_TEST_TERRATOOLS
#include "bb/nmo_bb_terratools.h"
#endif
#ifdef NMF_TEST_PHYSICS
#include "bb/nmo_bb_physics.h"
#endif
#include "engine/nmo_engine_host.h"
#include "engine/nmo_engine_physics.h"
#include "engine/nmo_engine_render.h"
#include "engine/sdk/nmo_engine_block.h"
#include "engine/sdk/nmo_engine_files.h"
#include "engine/sdk/nmo_engine_sound.h"
#include "engine/sdk/nmo_engine_object.h"
#include "engine/sdk/nmo_engine_camera.h"
#include "engine/sdk/nmo_engine_physics_blocks.h"
#include "type/nmo_type_guids.h"
#include "document/nmo_document_load.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_object_repository.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    nmo_engine_event_t *events;
    size_t count, capacity;
    bool failed;
} event_log;

static void record(const nmo_engine_event_t *e, void *user)
{
    event_log *log = user;
    if (log->failed)
        return;
    if (log->count == log->capacity) {
        size_t n = log->capacity ? 2 * log->capacity : 128;
        void *p = realloc(log->events, n * sizeof(*log->events));
        if (!p) {
            log->failed = true;
            return;
        }
        log->events = p;
        log->capacity = n;
    }
    log->events[log->count++] = *e;
}

static bool same_events(const nmo_object_repository_t *repos[2], const event_log *a, const event_log *b)
{
    if (a->failed || b->failed)
        return false;
    for (size_t i = 0; i < a->count && i < b->count; ++i) {
        const nmo_engine_event_t *x = &a->events[i], *y = &b->events[i];
        if (x->kind != y->kind || x->frame != y->frame || x->time != y->time ||
            x->behavior_id != y->behavior_id || x->object_id != y->object_id || x->result != y->result ||
            x->depth != y->depth) {
            fprintf(stderr, "event %zu: kind/node/object/result %d/%u/%u/%d != %d/%u/%u/%d\n",
                    i, x->kind, x->behavior_id, x->object_id, x->result,
                    y->kind, y->behavior_id, y->object_id, y->result);
            return false;
        }
        if (repos && (x->kind == NMO_ENGINE_EVENT_LINK || x->kind == NMO_ENGINE_EVENT_LINK_ARRIVED)) {
            const nmo_object_t *left = nmo_object_repository_find_by_id(repos[0], x->object_id);
            const nmo_object_t *right = nmo_object_repository_find_by_id(repos[1], y->object_id);
            if (!left || !right || left->class_id != NMO_CID_BEHAVIORLINK ||
                right->class_id != left->class_id || left->file_id != right->file_id ||
                nmo_behaviorlink_out_io_id(left->state) != nmo_behaviorlink_out_io_id(right->state) ||
                nmo_behaviorlink_in_io_id(left->state) != nmo_behaviorlink_in_io_id(right->state))
                return false;
        }
    }
    return a->count == b->count;
}

static bool same_array(nmo_engine_t *a, nmo_engine_t *b, nmo_object_id_t id)
{
    int rows = nmo_engine_array_row_count(a, id), cols = nmo_engine_array_column_count(a, id);
    if (rows != nmo_engine_array_row_count(b, id) || cols != nmo_engine_array_column_count(b, id) ||
        nmo_engine_array_key_column(a, id) != nmo_engine_array_key_column(b, id))
        return false;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            nmo_engine_cell_t x = {0}, y = {0};
            if (nmo_engine_array_get_cell(a, id, r, c, &x) != NMO_OK ||
                nmo_engine_array_get_cell(b, id, r, c, &y) != NMO_OK || x.type != y.type ||
                x.value != y.value || x.size != y.size ||
                !nmo_guid_equals(x.parameter_type, y.parameter_type) || !!x.text != !!y.text ||
                (x.text && strcmp(x.text, y.text)) ||
                (x.size && (!x.data || !y.data || memcmp(x.data, y.data, x.size))))
                return false;
        }
    return true;
}

static bool same_state(nmo_engine_t *a, nmo_engine_t *b, nmo_object_id_t id, nmo_class_id_t cls)
{
    switch (cls) {
    case NMO_CID_3DENTITY:
    case NMO_CID_3DOBJECT:
    case NMO_CID_TARGETCAMERA:
    case NMO_CID_CAMERA:
    case NMO_CID_LIGHT:
    case NMO_CID_TARGETLIGHT:
    case NMO_CID_SPRITE3D:
    case NMO_CID_CURVE:
    case NMO_CID_CURVEPOINT: {
        float left[16], right[16];
        bool exists = nmo_engine_entity_world_matrix(a, id, left);
        if (exists != nmo_engine_entity_world_matrix(b, id, right) ||
            (exists && memcmp(left, right, sizeof(left))))
            return false;
        return nmo_engine_object_is_visible(a, id) == nmo_engine_object_is_visible(b, id);
    }
    case NMO_CID_2DENTITY:
        return nmo_engine_object_is_visible(a, id) == nmo_engine_object_is_visible(b, id);
    case NMO_CID_BEHAVIOR:
        return nmo_engine_behavior_flags(a, id) == nmo_engine_behavior_flags(b, id);
    case NMO_CID_GROUP: {
        int32_t n = nmo_engine_group_count(a, id);
        if (n != nmo_engine_group_count(b, id))
            return false;
        for (int32_t i = 0; i < n; ++i)
            if (nmo_engine_group_object(a, id, i) != nmo_engine_group_object(b, id, i))
                return false;
        return true;
    }
    case NMO_CID_DATAARRAY:
        return same_array(a, b, id);
    case NMO_CID_PARAMETER:
    case NMO_CID_PARAMETERLOCAL:
    case NMO_CID_PARAMETEROUT: {
        const void *x, *y;
        size_t nx, ny;
        nmo_guid_t tx, ty;
        nmo_status_t sx = nmo_engine_param_value(a, id, &x, &nx, &tx);
        nmo_status_t sy = nmo_engine_param_value(b, id, &y, &ny, &ty);
        return sx == sy && (sx == NMO_ERR_NOT_FOUND || (sx == NMO_OK && nx == ny && nmo_guid_equals(tx, ty) &&
                                                        (!nx || (x && y && !memcmp(x, y, nx)))));
    }
    default:
        return true;
    }
}

typedef struct {
    size_t scripts, frames, links, executions, unknown, errors, active, clean;
} totals;

/* Dedicated player profile. The stock host reports 4096 MB and only
 * 4:3 modes. Supply machine data through the two TT query prototypes,
 * leaving threshold tests, filtering and path replacement to base.cmo. */
static int memory_status(nmo_engine_block_t *block)
{
    const int32_t load = 50;
    const float mb[] = {64, 32, 2048, 1536};
    if (nmo_engine_block_set_output_value(block, 0, &load, sizeof(load)) != NMO_OK)
        return NMO_ENGINE_BR_GENERICERROR;
    for (int i = 0; i < 4; ++i)
        if (nmo_engine_block_set_output_value(block, i + 1, &mb[i], sizeof(mb[i])) != NMO_OK)
            return NMO_ENGINE_BR_GENERICERROR;
    nmo_engine_block_activate_output(block, 0, true);
    return NMO_ENGINE_BR_OK;
}

static int display_modes(nmo_engine_block_t *block)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t table = nmo_engine_block_get_input_object(block, 1);
    int32_t driver = -1, current = nmo_engine_screen_mode(engine);
    int32_t count = nmo_engine_screen_mode_count();
    if (nmo_engine_block_get_input_value(block, 0, &driver, sizeof(driver)) != NMO_OK || driver ||
        !table || nmo_engine_array_clear(engine, table) != NMO_OK)
        return NMO_ENGINE_BR_GENERICERROR;
    while (nmo_engine_array_column_count(engine, table) > 0)
        if (nmo_engine_array_remove_column(engine, table, 0) != NMO_OK)
            return NMO_ENGINE_BR_GENERICERROR;
    for (int i = 0; i < 4; ++i)
        if (nmo_engine_array_insert_column(engine, table, -1, CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK)
            return NMO_ENGINE_BR_GENERICERROR;
    for (int32_t i = 0; i < count + 2; ++i) {
        int32_t row[] = {i, 1280, i == count ? 1024 : 720, 32};
        if ((i < count && !nmo_engine_screen_mode_info(i, &row[1], &row[2], &row[3])) ||
            nmo_engine_array_insert_row(engine, table, -1, NULL) != NMO_OK)
            return NMO_ENGINE_BR_GENERICERROR;
        for (int c = 0; c < 4; ++c) {
            nmo_engine_cell_t cell = {.type = CKARRAYTYPE_INT, .value = row[c]};
            if (nmo_engine_array_set_cell(engine, table, i, c, &cell) != NMO_OK)
                return NMO_ENGINE_BR_GENERICERROR;
        }
    }
    if (nmo_engine_block_set_output_value(block, 0, &current, sizeof(current)) != NMO_OK)
        return NMO_ENGINE_BR_GENERICERROR;
    nmo_engine_block_activate_output(block, 0, true);
    return NMO_ENGINE_BR_OK;
}

static bool register_machine(nmo_engine_t *engine)
{
    const nmo_engine_block_desc_t memory = {
        NMO_GUID_INIT(0x3b826e04, 0x6e764285), "TT GetMemoryStatus", memory_status, NULL, NULL};
    const nmo_engine_block_desc_t modes = {
        NMO_GUID_INIT(0x4e7a0194, 0x040328fd), "TT List ScreenModes", display_modes, NULL, NULL};
    /* getPath strips the four-character Bin suffix before TT_ReplacePath. */
    return nmo_engine_set_current_directory(engine, "C:\\Ballance\\Bin") == NMO_OK &&
           nmo_engine_add_path(engine, 2, "C:\\Ballance\\Sounds\\") == NMO_OK &&
           nmo_engine_register_block(engine, &memory) == NMO_OK &&
           nmo_engine_register_block(engine, &modes) == NMO_OK;
}

static bool filtered_modes(nmo_engine_t *engine)
{
    nmo_object_id_t table = nmo_engine_object_named(engine, "ScreenModes", NMO_CID_DATAARRAY);
    int rows = nmo_engine_array_row_count(engine, table);
    if (!table || rows <= 0 || nmo_engine_array_column_count(engine, table) != 4)
        return false;
    for (int r = 0; r < rows; ++r) {
        nmo_engine_cell_t id = {0};
        if (nmo_engine_array_get_cell(engine, table, r, 0, &id) != NMO_OK ||
            id.type != CKARRAYTYPE_INT || id.value >= (uint32_t)nmo_engine_screen_mode_count())
            return false;
    }
    return true;
}

static bool make_executor(nmo_document_t *doc, nmo_engine_t **out, uint32_t flags);

static bool make_engine(nmo_document_t *doc, nmo_engine_t **out)
{
    return make_executor(doc, out, 0);
}

static bool make_executor(nmo_document_t *doc, nmo_engine_t **out, uint32_t flags)
{
    nmo_engine_options_t opts = nmo_engine_options_default();
    opts.exec_flags |= flags;
    opts.random_seed = 42;
    if (nmo_engine_create(doc, &opts, out) != NMO_OK || nmo_bb_virtools_register(*out) != NMO_OK)
        return false;
#ifdef NMF_TEST_TERRATOOLS
    if (nmo_bb_terratools_register(*out) != NMO_OK)
        return false;
#endif
#ifdef NMF_TEST_PHYSICS
    if (nmo_bb_physics_register(*out) != NMO_OK)
        return false;
#endif
    return true;
}

static bool compare_script(nmo_document_t *docs[2], const nmo_object_t *script, totals *counts, bool trace, bool sweep)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(docs[0]);
    const nmo_object_repository_t *repos[] = {repo, nmo_document_get_repository(docs[1])};
    nmo_engine_t *engines[2] = {0};
    event_log logs[2] = {0};
    bool ok = false, entered = false;
    size_t start = counts->links, failures = counts->unknown + counts->errors;
    unsigned frame = 0;
    const nmo_behavior_state_t *root = script->state;
    const size_t inputs = root->inputs.count;
    nmf_test_wall_clock_t clocks[2] = {{.available = true}, {.available = true}};
    for (int i = 0; i < 2; ++i) {
        if (!make_engine(docs[i], &engines[i]) ||
            (sweep && (nmf_libnmo_engine_register_message_inbox(engines[i]) != NMO_OK ||
                       nmf_libnmo_engine_register_array_cells(engines[i]) != NMO_OK ||
                       nmf_libnmo_engine_register_sync_calls(engines[i]) != NMO_OK ||
                       nmf_libnmo_engine_register_entities(engines[i]) != NMO_OK ||
                       nmf_libnmo_engine_register_wall_timers(engines[i]) != NMO_OK ||
                       nmo_engine_set_monotonic_clock(engines[i], nmf_test_wall_read, &clocks[i]) != NMO_OK)) ||
            nmo_engine_start(engines[i], NMO_ENGINE_START_NONE) != NMO_OK)
            goto done;
        nmo_engine_set_trace(engines[i], record, &logs[i]);
        if (nmo_engine_activate_script(engines[i], script->id, true, true) != NMO_OK)
            goto done;
    }
    /* Two visits per public input, with Stop last for Start/Stop graphs.
     * Leave time for delayed edges and compare every intermediate state. */
    size_t stop = inputs;
    for (size_t j = 0; sweep && j < inputs; j++) {
        const nmo_object_t *io = nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(&root->inputs, j));
        if (io && io->name && !strcmp(io->name, "Stop"))
            stop = j;
    }
    for (frame = 1; frame <= (sweep ? 2 * inputs + 8 : 4); frame++) {
        if (sweep && frame <= 2 * inputs) {
            size_t j = (frame - 1) % inputs;
            size_t index = j < stop ? j : j + 1 == inputs ? stop : j + 1;
            for (int i = 0; i < 2; ++i)
                if (!nmo_engine_behavior_activate_input(engines[i], script->id, index))
                    goto done;
        }
        clocks[0].ns = clocks[1].ns = frame * UINT64_C(16000000);
        /* One space-key press and release, with a quiet frame at each end. */
        for (int i = 0; i < 2; ++i)
            nmo_engine_set_key(engines[i], 0x39, frame == 2);
        if (nmo_engine_step(engines[0], 16) != NMO_OK || nmo_engine_step(engines[1], 16) != NMO_OK ||
            clocks[0].reads != clocks[1].reads || !same_events(repos, &logs[0], &logs[1]))
            goto done;
        for (size_t i = 0; i < logs[0].count; i++) {
            const nmo_engine_event_t *e = &logs[0].events[i];
            if (trace && (e->kind == NMO_ENGINE_EVENT_EXECUTE || e->kind == NMO_ENGINE_EVENT_LINK ||
                          e->kind == NMO_ENGINE_EVENT_LINK_ARRIVED)) {
                nmo_object_id_t id = e->kind == NMO_ENGINE_EVENT_EXECUTE ? e->behavior_id : e->object_id;
                const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
                if (!object)
                    goto done;
                printf("step %u %u %d %u %d %u\n", script->file_id, frame, (int)e->kind, object->file_id,
                       (int)e->result, (unsigned)e->depth);
            }
            if (e->kind == NMO_ENGINE_EVENT_EXECUTE) {
                entered |= e->behavior_id == script->id;
                counts->executions++;
                if (e->result != NMO_ENGINE_BR_OK && e->result != NMO_ENGINE_BR_ACTIVATENEXTFRAME) {
                    counts->errors++;
                    const nmo_object_t *node = nmo_object_repository_find_by_id(repo, e->behavior_id);
                    if (!node || !node->state || node->class_id != NMO_CID_BEHAVIOR)
                        goto done;
                    const nmo_behavior_state_t *bb = node->state;
                    printf("return %d %u %u %u %08x-%08x\n", e->result, script->file_id, frame, node->file_id,
                           bb->block_guid.d1, bb->block_guid.d2);
                }
            }
            if (e->kind == NMO_ENGINE_EVENT_LINK || e->kind == NMO_ENGINE_EVENT_LINK_ARRIVED) {
                const nmo_object_t *edge = nmo_object_repository_find_by_id(repo, e->object_id);
                if (!edge || edge->class_id != NMO_CID_BEHAVIORLINK)
                    goto done;
                printf("edge %u\n", edge->file_id);
                counts->links++;
            }
            counts->unknown += e->kind == NMO_ENGINE_EVENT_UNKNOWN_BLOCK;
            counts->errors += e->kind == NMO_ENGINE_EVENT_INFINITE_LOOP ||
                              (e->kind == NMO_ENGINE_EVENT_OPERATION && e->result != NMO_OK);
        }
        logs[0].count = logs[1].count = 0;
        for (size_t j = 0; j < nmo_object_repository_get_count(repo); j++) {
            const nmo_object_t *o = nmo_object_repository_get_by_index(repo, j);
            if (!same_state(engines[0], engines[1], o->id, o->class_id) ||
                (sweep && o->class_id == NMO_CID_BEHAVIORIO &&
                 nmo_engine_io_is_active(engines[0], o->id) != nmo_engine_io_is_active(engines[1], o->id))) {
                fprintf(stderr, "state mismatch at object %u (%s)\n", o->id, o->name ? o->name : "");
                goto done;
            }
        }
        counts->frames++;
    }
    counts->scripts++;
    counts->active += counts->links > start;
    counts->clean += failures == counts->unknown + counts->errors && entered && counts->links > start;
    ok = entered;
done:
    if (!ok)
        fprintf(stderr, "original script %u (%s) frame %u: events %zu/%zu, entered=%d\n", script->id,
                script->name ? script->name : "", frame, logs[0].count, logs[1].count, entered);
    for (int i = 0; i < 2; ++i) {
        if (engines[i])
            nmo_engine_destroy(engines[i]);
        free(logs[i].events);
    }
    return ok;
}

bool compare_original(nmo_context_t *ctx, const char *path, const char *rebuilt, bool trace, bool sweep)
{
    nmo_document_t *docs[2] = {0};
    totals counts = {0};
    bool ok = false;
    if (sweep && (nmf_libnmo_register_message_inbox(ctx) != NMO_OK ||
                  nmf_libnmo_register_wall_timers(ctx) != NMO_OK ||
                  nmf_libnmo_register_entities(ctx) != NMO_OK ||
                  nmf_libnmo_register_array_cells(ctx) != NMO_OK ||
                  nmf_libnmo_register_sync_calls(ctx) != NMO_OK))
        goto done;
    if (nmo_document_load_file(ctx, path, NULL, &docs[0]) != NMO_OK ||
        nmo_document_load_file(ctx, rebuilt, NULL, &docs[1]) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(docs[0]);
    for (size_t j = 0; j < nmo_object_repository_get_count(repo); j++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, j);
        if (o->class_id != NMO_CID_BEHAVIOR || !o->state)
            continue;
        const nmo_behavior_state_t *state = o->state;
        if (!(state->flags & CKBEHAVIOR_SCRIPT))
            continue;
        if (sweep && !nmo_behavior_owner_id(state)) {
            nmo_object_id_t id = o->id;
            if (!bind_control_script(docs[0], id) || !bind_control_script(docs[1], id))
                goto done;
            repo = nmo_document_get_repository(docs[0]);
            o = nmo_object_repository_find_by_id(repo, id);
        }
        if (!o || !compare_script(docs, o, &counts, trace, sweep))
            goto done;
    }
    printf("packs virtools"
#ifdef NMF_TEST_TERRATOOLS
           " terratools"
#endif
#ifdef NMF_TEST_PHYSICS
           " physics"
#endif
           "\n");
    printf("scripts=%zu frames=%zu links=%zu executions=%zu unknown=%zu errors=%zu active=%zu clean=%zu\n",
           counts.scripts, counts.frames, counts.links, counts.executions, counts.unknown, counts.errors,
           counts.active, counts.clean);
    ok = counts.scripts > 0;
done:
    nmo_document_release(docs[0]);
    nmo_document_release(docs[1]);
    return ok;
}

/* A project is a list of (logical name, original, detached build) triples.
 * The engine can only resolve entries from its own side of that list. */
typedef struct {
    char **files;
    int count, side;
    uint64_t now;
    event_log requests;
    size_t unresolved;
    unsigned writes;
    bool deny_write, trace_missing;
} project_files;

static unsigned path_char(unsigned char ch)
{
    if (ch == '\\')
        return '/';
    return ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch;
}

static int file_index(const project_files *files, const char *name)
{
    if (!name)
        return -1;
    while (name[0] == '.' && path_char(name[1]) == '/')
        name += 2;
    for (int i = 0; i < files->count; i++) {
        const char *a = files->files[3 * i], *b = name;
        while (*a && path_char(*a) == path_char(*b)) {
            ++a;
            ++b;
        }
        if (!*a && !*b)
            return i;
    }
    return -1;
}

static const char *resolve_file(void *user, const char *name)
{
    project_files *files = user;
    int index = file_index(files, name);
    if (index < 0) {
        if (files->trace_missing)
            printf("absent %d %s\n", files->side, name);
        else if (!files->side)
            fprintf(stderr, "unresolved resource %s\n", name);
        ++files->unresolved;
    }
    record(&(nmo_engine_event_t){.frame = files->now, .result = index}, &files->requests);
    return index < 0 ? NULL : files->files[3 * index + 1 + files->side];
}

/* Never write to a resolver path. Preserve every save in the replay's
 * empty working directory, including intermediate commits on the same frame. */
static nmo_status_t save_database(void *user, const char *name, const void *data, size_t size)
{
    project_files *files = user;
    int index = file_index(files, name);
    if (index < 0 ||
        (index != file_index(files, "Database.tdb") && index != file_index(files, "../Database.tdb")) ||
        !size)
        goto failed;
    if (files->deny_write) {
        printf("denied %d %u %zu\n", files->side, (unsigned)(files->now / 16000000), size);
        return NMO_ERR_CANT_WRITE_FILE;
    }
    char path[64];
    snprintf(path, sizeof(path), "save-%d-%u.tdb", files->side, files->writes + 1);
    FILE *out = fopen(path, "wbx");
    if (!out)
        goto failed;
    size_t written = fwrite(data, 1, size, out);
    if (fclose(out) || written != size)
        goto failed;
    files->writes++;
    record(&(nmo_engine_event_t){.frame = files->now, .result = index, .kind = NMO_ENGINE_EVENT_EFFECT},
           &files->requests);
    if (!files->side)
        printf("save %u %u\n", (unsigned)(files->now / 16000000), files->writes);
    return NMO_OK;
failed:
    files->requests.failed = true;
    return NMO_ERR_CANT_WRITE_FILE;
}

static bool options_snapshot(nmo_engine_t *engine, unsigned frame)
{
    nmo_object_id_t table = nmo_engine_object_named(engine, "DB_Options", NMO_CID_DATAARRAY);
    if (!table || nmo_engine_array_column_count(engine, table) != 11)
        return false;
    printf("options %u", frame);
    for (int col = 0; col < 11; col++) {
        if (col == 9)
            continue; /* player name */
        nmo_engine_cell_t value = {0};
        if (nmo_engine_array_get_cell(engine, table, 0, col, &value) != NMO_OK)
            return false;
        printf(" %u", value.value);
    }
    putchar('\n');
    table = nmo_engine_object_named(engine, "DB_Highscore_Lv02", NMO_CID_DATAARRAY);
    if (!table || nmo_engine_array_row_count(engine, table) != 10 ||
        nmo_engine_array_column_type(engine, table, 1) != CKARRAYTYPE_INT)
        return false;
    printf("scores %u", frame);
    for (int row = 0; row < nmo_engine_array_row_count(engine, table); ++row) {
        nmo_engine_cell_t value = {0};
        if (nmo_engine_array_get_cell(engine, table, row, 1, &value) != NMO_OK)
            return false;
        printf(" %u", value.value);
    }
    putchar('\n');
    return true;
}

static bool project_clock(void *user, uint64_t *now)
{
    *now = ((project_files *)user)->now;
    return true;
}

typedef struct {
    nmo_object_id_t id;
    int file;
    const nmo_object_t *object;
    bool succeeded;
    nmo_object_id_t key_io[4]; /* On, Off, Pressed, Released in this load */
} live_object;

typedef struct {
    live_object *items;
    size_t count;
    nmo_document_t **documents;
    nmo_object_id_t chapter;
    bool sample_keys, physical;
} live_map;

static int order_id(const void *a, const void *b)
{
    nmo_object_id_t x = ((const live_object *)a)->id, y = ((const live_object *)b)->id;
    return (x > y) - (x < y);
}

static live_object *live(const live_map *map, nmo_object_id_t id)
{
    return bsearch(&(live_object){.id = id}, map->items, map->count, sizeof(live_object), order_id);
}

/* Object Load assigns fresh IDs. Use the engine's file-order enumeration,
 * never a name or an assumed offset, to recover the saved identity. */
static bool index_module(nmo_context_t *ctx, const project_files *files, nmo_engine_t **engines,
                         live_map *map, int module)
{
    int file = 0;
    if (module >= 0) {
        file = file_index(files, nmo_engine_loaded_file_name(engines[0], module));
        if (file < 0 || file != file_index(files, nmo_engine_loaded_file_name(engines[1], module)))
            return false;
        if (!map->documents[file] &&
            nmo_document_load_file(ctx, files->files[3 * file + 1], NULL, &map->documents[file]) != NMO_OK)
            return false;
        printf("module %d\n", file);
    }
    const nmo_object_repository_t *repo = nmo_document_get_repository(map->documents[file]);
    size_t n = nmo_object_repository_get_count(repo);
    if (module >= 0 && ((size_t)nmo_engine_loaded_object_count(engines[0], module) != n ||
                        (size_t)nmo_engine_loaded_object_count(engines[1], module) != n))
        return false;
    live_object *items = realloc(map->items, (map->count + n) * sizeof(*items));
    if (!items)
        return false;
    map->items = items;
    for (size_t i = 0; i < n; i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        nmo_object_id_t id = module < 0 ? o->id : nmo_engine_loaded_object(engines[0], module, (int)i);
        if (!id || (module >= 0 && id != nmo_engine_loaded_object(engines[1], module, (int)i)))
            return false;
        map->items[map->count++] = (live_object){.id = id, .file = file, .object = o};
    }
    /* Resolve Gameplay_Tutorial's first local within this specific load.
     * Fresh builds rename private locals and assign new file/runtime IDs. */
    if (module >= 0 && file == file_index(files, "3D Entities/Gameplay.nmo")) {
        const nmo_object_t *script = nmo_object_repository_find_by_name(repo, "Gameplay_Tutorial");
        if (!script || script->class_id != NMO_CID_BEHAVIOR || !script->state)
            return false;
        const nmo_behavior_state_t *behavior = script->state;
        nmo_object_id_t local = nmo_behavior_ref_array_get_id(&behavior->local_parameters, 0);
        map->chapter = 0;
        for (size_t i = map->count - n; i < map->count; ++i) {
            const live_object *item = &map->items[i];
            if (item->object->id == local && item->object->class_id == NMO_CID_PARAMETERLOCAL)
                map->chapter = item->id;
        }
        if (!map->chapter)
            return false;
        if (map->sample_keys) {
            for (size_t i = map->count - n; i < map->count; ++i) {
                live_object *item = &items[i];
                const nmo_behavior_state_t *key = item->object->state;
                if (item->object->class_id != NMO_CID_BEHAVIOR || !key ||
                    !nmo_guid_equals(key->block_guid, NMO_GUID(0x1af2274b, 0x6b8c1524)) ||
                    key->in_parameters.count != 1)
                    continue;
                if (key->inputs.count != 2 || key->outputs.count != 2 || key->out_parameters.count != 1)
                    return false;
                for (unsigned k = 0; k < 4; ++k) {
                    nmo_object_id_t ref = nmo_behavior_ref_array_get_id(k < 2 ? &key->inputs : &key->outputs, k % 2);
                    for (size_t j = map->count - n; j < map->count; ++j)
                        if (items[j].object->id == ref)
                            item->key_io[k] = items[j].id;
                    if (!item->key_io[k])
                        return false;
                }
            }
        }
    }
    qsort(map->items, map->count, sizeof(*items), order_id);
    for (size_t i = 1; i < map->count; i++)
        if (items[i - 1].id == items[i].id)
            return false;
    return true;
}

/* Capture the lookup argument synchronously. One iterator can visit a dozen
 * missing names in one frame, overwriting its row output each time. The
 * fixture's saved parameter IDs below are local to the node's own file.
 * document_inventory.py checks the file, node, prototype and argument. */
typedef struct {
    nmo_engine_t *engine;
    event_log *log;
    const live_map *map;
    int side;
    nmo_object_id_t sky_lookup;
    bool level_audit, gameplay_audit;
} observation;

static bool read_word(nmo_engine_t *engine, nmo_object_id_t pin, uint32_t *id)
{
    const void *data = NULL;
    size_t size = 0;
    if (!pin || nmo_engine_param_value(engine, pin, &data, &size, NULL) != NMO_OK || size != sizeof(*id) ||
        !data)
        return false;
    memcpy(id, data, size);
    return true;
}

/* Exercise one saved graph in isolation. Never edit its links or invoke
 * the handler's destination directly. Only activate graph inputs or
 * producer inputs. All output pulses must come from the engine. */
typedef struct {
    nmo_object_id_t graph, source, producer, entry, edge;
    unsigned saved, port;
    char profile[24];
} route_case;

static bool contains_ref(const nmo_array_t *refs, nmo_object_id_t id)
{
    for (size_t i = 0; i < refs->count; ++i)
        if (nmo_behavior_ref_array_get_id(refs, i) == id)
            return true;
    return false;
}

static bool find_route(const nmo_object_repository_t *repo, route_case *route)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (obj->class_id == NMO_CID_BEHAVIORLINK && obj->file_id == route->saved) {
            route->edge = obj->id;
            route->source = nmo_behaviorlink_in_io_id(obj->state);
            break;
        }
    }
    if (!route->source)
        return false;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (obj->class_id != NMO_CID_BEHAVIOR || !obj->state)
            continue;
        const nmo_behavior_state_t *node = obj->state;
        if (!contains_ref(&node->sub_behavior_links, route->edge))
            continue;
        route->graph = obj->id;
        if (contains_ref(&node->inputs, route->source))
            return true;
        for (size_t k = 0; k < node->sub_behaviors.count; ++k) {
            nmo_object_id_t id = nmo_behavior_ref_array_get_id(&node->sub_behaviors, k);
            const nmo_object_t *child = nmo_object_repository_find_by_id(repo, id);
            if (!child || child->class_id != NMO_CID_BEHAVIOR || !child->state)
                return false;
            const nmo_behavior_state_t *sub = child->state;
            if (contains_ref(&sub->outputs, route->source)) {
                route->producer = id;
                for (size_t pos = 0; pos < sub->outputs.count; ++pos)
                    if (nmo_behavior_ref_array_get_id(&sub->outputs, pos) == route->source)
                        route->port = (unsigned)pos;
                if (sub->inputs.count)
                    route->entry = nmo_behavior_ref_array_get_id(&sub->inputs, 0);
                return true;
            }
        }
    }
    return false;
}

static const char *intro_resource(void *user, const char *name)
{
    return !strcmp(name, "atari.bmp") ? "atari.bmp" : NULL;
}

static const char *no_resource(void *user, const char *name)
{
    (void)user;
    (void)name;
    return NULL;
}

static nmo_status_t no_save(void *user, const char *name, const void *data, size_t size)
{
    (void)user;
    (void)name;
    (void)data;
    (void)size;
    return NMO_ERR_CANT_WRITE_FILE;
}

static bool route_state(const nmo_object_repository_t *repo, nmo_engine_t **engines)
{
    /* A host profile can load one companion without activating its scripts.
     * Include its live tables, entities, sound playback and material colours. */
    int32_t count = nmo_engine_loaded_object_count(engines[0], 0);
    if (count != nmo_engine_loaded_object_count(engines[1], 0))
        return false;
    for (int32_t j = 0; j < count; ++j) {
        nmo_object_id_t id = nmo_engine_loaded_object(engines[0], 0, j);
        int32_t cls = nmo_engine_object_class(engines[0], id);
        if (id != nmo_engine_loaded_object(engines[1], 0, j) ||
            cls != nmo_engine_object_class(engines[1], id) || !same_state(engines[0], engines[1], id, cls))
            return false;
        if (cls == NMO_CID_MATERIAL) {
            nmo_engine_material_t a, b;
            if (!nmo_engine_material(engines[0], id, &a) || !nmo_engine_material(engines[1], id, &b) ||
                memcmp(a.diffuse, b.diffuse, sizeof(a.diffuse)))
                return false;
        }
        if (cls == NMO_CID_WAVESOUND &&
            nmo_engine_sound_is_playing(engines[0], id) != nmo_engine_sound_is_playing(engines[1], id))
            return false;
    }
    for (size_t j = 0; j < nmo_object_repository_get_count(repo); ++j) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, j);
        if (!same_state(engines[0], engines[1], o->id, o->class_id))
            return false;
        if (o->class_id == NMO_CID_BEHAVIORIO &&
            nmo_engine_io_is_active(engines[0], o->id) != nmo_engine_io_is_active(engines[1], o->id))
            return false;
    }
    return true;
}

/* A shared graph pin may pass through several ParameterIns. Only change
 * the live value in this fresh engine, never a saved binding. */
static bool stage_pin(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                      nmo_object_id_t id, const void *value, size_t size)
{
    for (size_t i = 0; id && i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
        if (!o || !o->state)
            return false;
        if (o->class_id != NMO_CID_PARAMETERIN) {
            return nmo_engine_set_param_value(engine, id, value, size) == NMO_OK;
        }
        id = nmo_parameterin_source_id(o->state);
    }
    return false;
}

static bool stage_value(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                        nmo_object_id_t producer, const void *value, size_t size)
{
    return stage_pin(engine, repo, nmo_engine_behavior_input_parameter(engine, producer, 0), value, size);
}

static bool player_progress(nmo_engine_t *engine, int level);
static nmo_status_t body_create(void *user, const nmo_engine_physics_object_t *body, void **out);

static double impact_time(void *user)
{
    return 10.0;
}

/* Two spherical bodies with no level attributes. The listener still
 * applies its speed, sleep and collision-id filters to the sample. */
static bool drive_impact(nmo_engine_t *engine, const nmo_object_repository_t *repo, nmo_object_id_t id)
{
    nmo_engine_physics_provider_t provider = {.user_data = engine, .create_object = body_create, .time = impact_time};
    nmo_engine_set_physics_provider(engine, &provider);
    nmo_engine_physics_ball_t ball = {.radius = 1};
    nmo_engine_physics_shapes_t shape = {.balls = &ball, .ball_count = 1};
    nmo_object_id_t bodies[2];
    for (int k = 0; k < 2; k++) {
        bodies[k] = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, k ? "Surface" : "Piece", true);
        nmo_engine_physics_object_t desc = {.entity = bodies[k], .mass = 1, .enable_collision = true};
        if (!bodies[k] || nmo_engine_physics_create_body(engine, desc, &shape) != NMO_ENGINE_BR_OK)
            return false;
    }
    int32_t untagged = -1;
    nmo_object_id_t filter = nmo_engine_behavior_input_parameter(engine, id, 3);
    if (!stage_pin(engine, repo, nmo_engine_behavior_target(engine, id), bodies, sizeof(bodies[0])) ||
        (filter && !stage_pin(engine, repo, filter, &untagged, sizeof(untagged))))
        return false;
    nmo_engine_call_behavior(engine, id, false);
    if (nmo_engine_step(engine, 16) != NMO_OK)
        return false;
    nmo_engine_physics_collision_t impact = {
        .object = bodies[0], .other = bodies[1], .normal = {0, 1, 0}, .speed = {0, 12, 0}
    };
    nmo_engine_physics_collision(engine, &impact);
    return true;
}

/* Supply the missing live inputs to these blocks without modifying
 * the saved operator, target binding, graph topology or output pins. */
static bool stage_fixture(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                          nmo_object_id_t id, const char *mode)
{
    if (!strcmp(mode, "texture")) {
        const char image[] = "atari.bmp";
        nmo_engine_set_file_resolver(engine, intro_resource, NULL);
        return stage_value(engine, repo, id, image, sizeof(image));
    } else if (!strcmp(mode, "tutorial")) {
        const nmo_object_t *flag = nmo_object_repository_find_by_name(repo, "Tutorial_Trans_Extrapoint");
        int32_t received = 1;
        return flag && flag->class_id == NMO_CID_PARAMETERLOCAL &&
               stage_pin(engine, repo, flag->id, &received, sizeof(received));
    } else if (!strcmp(mode, "items")) {
        nmo_object_id_t array = route_item_table(engine, nmo_engine_behavior_owner(engine, id));
        return array && stage_pin(engine, repo, nmo_engine_behavior_target(engine, id), &array, sizeof(array));
    } else if (!strcmp(mode, "level")) {
        nmo_object_id_t array = nmo_engine_object_create(engine, NMO_CID_DATAARRAY, "Host rows", true);
        const nmo_object_t *pin = nmo_object_repository_find_by_name(repo, "CurrentLevel Array");
        nmo_engine_cell_t cell = {.type = CKARRAYTYPE_INT, .value = 1};
        return array && pin && player_progress(engine, 2) &&
               stage_pin(engine, repo, pin->id, &array, sizeof(array)) &&
               nmo_engine_array_insert_column(engine, array, -1, CKARRAYTYPE_INT, NMO_GUID_NULL) == NMO_OK &&
               nmo_engine_array_insert_row(engine, array, -1, NULL) == NMO_OK &&
               nmo_engine_array_set_cell(engine, array, 0, 0, &cell) == NMO_OK;
    } else if (!strcmp(mode, "driver")) {
        int32_t unavailable = 1;
        return stage_value(engine, repo, id, &unavailable, sizeof(unavailable));
    } else if (!strcmp(mode, "extra") || !strcmp(mode, "distance") || !strcmp(mode, "volume")) {
        bool volume = !strcmp(mode, "volume");
        bool extra = !strcmp(mode, "extra");
        for (int k = 0; k < (extra ? 1 : 2); k++) {
            nmo_object_id_t entity = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, k ? "Other" : "Ball", true);
            nmo_object_id_t pin = nmo_engine_behavior_input_parameter(engine, id, k + (!volume && !extra));
            if (!entity || !stage_pin(engine, repo, pin, &entity, sizeof(entity)))
                return false;
            if (extra) {
                float matrix[16];
                if (!nmo_engine_entity_world_matrix(engine, nmo_engine_behavior_owner(engine, id), matrix) ||
                    nmo_engine_set_entity_world_matrix(engine, entity, matrix, false) != NMO_OK)
                    return false;
            }
        }
        if (volume) {
            nmo_object_id_t sound = nmo_engine_object_create(engine, NMO_CID_WAVESOUND, "Sample", true);
            return sound && stage_pin(engine, repo, nmo_engine_behavior_input_parameter(engine, id, 4),
                                      &sound, sizeof(sound));
        }
    } else if (!strcmp(mode, "interface")) {
        nmo_engine_set_interface_mode(engine, true);
    } else if (!strcmp(mode, "path")) {
        return nmo_engine_add_path(engine, 2, "\\Sounds\\") == NMO_OK;
    } else if (!strcmp(mode, "group")) {
        nmo_object_id_t group = nmo_engine_object_create(engine, NMO_CID_GROUP, "Members", true);
        nmo_object_id_t member = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Member", true);
        return group && member && nmo_engine_group_add(engine, group, member) &&
               stage_value(engine, repo, id, &group, sizeof(group));
    } else if (!strcmp(mode, "row")) {
        uint32_t array;
        int32_t row;
        return read_word(engine, nmo_engine_behavior_target(engine, id), &array) &&
               (nmo_engine_array_row_count(engine, array) > 0 ||
                nmo_engine_array_insert_row(engine, array, -1, &row) == NMO_OK);
    } else if (!strcmp(mode, "unphysicalize")) {
        nmo_object_id_t entity = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Body", true);
        return entity && stage_pin(engine, repo, nmo_engine_behavior_target(engine, id), &entity, sizeof(entity));
    } else if (!strcmp(mode, "threshold")) {
        float below = -1.0f;
        return stage_value(engine, repo, id, &below, sizeof(below));
    } else if (!strcmp(mode, "compare")) {
        uint32_t op;
        if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, id, 0), &op))
            return false;
        nmo_object_id_t rhs = nmo_engine_behavior_input_parameter(engine, id, 2);
        /* Isolated depth and score graphs start with zero on the left. */
        if (op == 3) {
            float depth = 1.0f;
            return stage_pin(engine, repo, rhs, &depth, sizeof(depth));
        }
        int32_t value = 1;
        return op == 2 && stage_pin(engine, repo, rhs, &value, sizeof(value));
    }
    return true;
}

static const char *stimulus(const route_case *route, const nmo_behavior_state_t *node)
{
    if (!node)
        return "input";
    nmo_guid_t guid = node->block_guid;
    if (!route->port && nmo_guid_equals(guid, NMO_GUID(0x00e85ab1, 0x312a731c)))
        return "texture";
    if (nmo_guid_equals(guid, NMO_GUID(0x7435488d, 0x201d1188)))
        return "impact";
    if (nmo_guid_equals(guid, NMO_GUID(0x4e7a0194, 0x040328fd)))
        return "driver";
    if (nmo_guid_equals(guid, NMO_GUID(0x14d325d1, 0x6748654e)))
        return "click";
    if (nmo_guid_equals(guid, NMO_GUID(0x36106bd9, 0x51813906)))
        return "extra";
    if (nmo_guid_equals(guid, NMO_GUID(0x38571b61, 0x64cd2174)))
        return "volume";
    if (nmo_guid_equals(guid, NMO_GUID(0x2a2a63ca, 0x00826175)))
        return "distance";
    if (nmo_guid_equals(guid, NMO_GUID(0x6bec4be6, 0x12d64c7c)))
        return "items";
    if (nmo_guid_equals(guid, NMO_GUID(0x4587ffee, 0x4587ffdd)) ||
        nmo_guid_equals(guid, NMO_GUID(0x1bb23f1d, 0x17ff14b9)))
        return "message";
    if (nmo_guid_equals(guid, NMO_GUID(0x0694658d, 0x7ffd236f)))
        return "interface";
    if (nmo_guid_equals(guid, NMO_GUID(0x524a6bcb, 0x66f67774)))
        return "path";
    if (nmo_guid_equals(guid, NMO_GUID(0x6050252f, 0x3aa82d40)) && route->port == 1)
        return "group";
    if (nmo_guid_equals(guid, NMO_GUID(0x198f0af9, 0x0268249f)) && route->port == 1)
        return "row";
    if (nmo_guid_equals(guid, NMO_GUID(0x7522370e, 0x37ec15ec)) && route->port == 1)
        return "unphysicalize";
    if (nmo_guid_equals(guid, NMO_GUID(0x655e6af4, 0x08c0596f)))
        return "threshold";
    if (!route->port && (nmo_guid_equals(guid, NMO_GUID(0xa2a5a63a, 0xe4e7e8e5)) ||
                         nmo_guid_equals(guid, NMO_GUID(0xfff45680, 0xaa512a39))))
        return "delay";
    if (nmo_guid_equals(guid, NMO_GUID(0x1af2274b, 0x6b8c1524)))
        return route->port == 1 ? "release" : "press";
    if (nmo_guid_equals(guid, NMO_GUID(0xeb506901, 0x984afccc)))
        return "condition";
    if (nmo_guid_equals(guid, NMO_GUID(0x42530844, 0x257b6053)))
        return "sequence";
    if (nmo_guid_equals(guid, NMO_GUID(0x15d472a5, 0x3bea409f)))
        return "delay";
    if (nmo_guid_equals(guid, NMO_GUID(0x4c42aace, 0x1da45635)) && route->port)
        return "selector";
    if (nmo_guid_equals(guid, NMO_GUID(0x4c6513e9, 0x20e11177)) && route->port == 1)
        return "absent";
    if (nmo_guid_equals(guid, NMO_GUID(0xd02d67dd, 0x10211fdd)))
        return "memory";
    return "producer";
}

static bool drive_route(nmo_document_t **docs, const nmo_object_repository_t **repos,
                        const route_case *route, const char *mode, bool *hit)
{
    nmo_engine_t *engines[2] = {0};
    event_log logs[2] = {0};
    bool ok = false;
    bool release = !strcmp(mode, "release");
    bool sequence = !strcmp(mode, "sequence");
    unsigned steps = release ? 2 : sequence ? route->port + 1 : 1;
    unsigned executions = 0, errors = 0, links = 0;
    uint32_t keys[2] = {0};
    *hit = false;
    for (int i = 0; i < 2; ++i) {
        if (!make_engine(docs[i], &engines[i]))
            goto done;
        nmo_engine_t *engine = engines[i];
        nmo_engine_set_file_resolver(engine, no_resource, NULL);
        nmo_engine_set_file_writer(engine, no_save, NULL);
        if (nmo_engine_set_current_directory(engine, "C:\\Ballance\\Bin") != NMO_OK ||
            (strcmp(mode, "absent") &&
             nmo_engine_set_environment_variable(engine, "Gravity", "C:\\Ballance") != NMO_OK))
            goto done;
        if (nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
            goto done;
        if (*route->profile && !prepare_route_host(engine, repos[i], route->profile, route->saved, i)) {
            fprintf(stderr, "cannot prepare %s for link %u\n", route->profile, route->saved);
            goto done;
        }
        const nmo_behavior_state_t *graph = nmo_object_repository_find_by_id(repos[i], route->graph)->state;
        /* Reset arms a script's first input even in START_NONE. */
        for (size_t k = 0; k < graph->inputs.count; k++)
            if (nmo_engine_set_io_active(engine, nmo_behavior_ref_array_get_id(&graph->inputs, k), false) != NMO_OK)
                goto done;
        nmo_engine_set_trace(engine, record, &logs[i]);
        if (!route->producer) {
            if (nmo_engine_set_io_active(engine, route->source, true) != NMO_OK)
                goto done;
        } else {
            if (!stage_fixture(engine, repos[i], route->producer, mode))
                goto done;
            if (!strcmp(mode, "selector")) {
                const void *choice;
                size_t size;
                nmo_object_id_t pin = nmo_engine_behavior_input_parameter(engine, route->producer, route->port);
                if (nmo_engine_param_value(engine, pin, &choice, &size, NULL) != NMO_OK || !choice ||
                    !stage_value(engine, repos[i], route->producer, choice, size))
                    goto done;
            }
            if (!strcmp(mode, "condition")) {
                uint32_t flag = route->port == 0;
                if (!stage_value(engine, repos[i], route->producer, &flag, sizeof(flag)))
                    goto done;
            }
            if (release || !strcmp(mode, "press")) {
                if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, route->producer, 0), &keys[i]) ||
                    keys[i] > 255)
                    goto done;
                if (!keys[i]) {
                    /* Camera controls normally come from the options database. */
                    keys[i] = 203;
                    if (!stage_value(engine, repos[i], route->producer, &keys[i], sizeof(keys[i])))
                        goto done;
                }
                nmo_engine_set_key(engine, keys[i], true);
                if (nmo_engine_step(engine, 16) != NMO_OK)
                    goto done;
            }
            nmo_object_id_t entry = route->entry;
            if (!strcmp(mode, "memory") || !strcmp(mode, "unphysicalize") || !strcmp(mode, "volume")) {
                const nmo_behavior_state_t *node =
                    nmo_object_repository_find_by_id(repos[i], route->producer)->state;
                if (route->port >= node->inputs.count)
                    goto done;
                entry = nmo_behavior_ref_array_get_id(&node->inputs, route->port);
            }
            if (entry && nmo_engine_set_io_active(engine, entry, true) != NMO_OK)
                goto done;
            if (!strcmp(mode, "impact")) {
                if (!drive_impact(engine, repos[i], route->producer))
                    goto done;
            } else if (!strcmp(mode, "click") || !strcmp(mode, "message")) {
                nmo_engine_call_behavior(engine, route->producer, false);
                if (!strcmp(mode, "click")) {
                    uint32_t button;
                    if (!read_word(engine, nmo_engine_behavior_target(engine, route->producer), &button) || !button)
                        goto done;
                    nmo_engine_set_entity_under_mouse(engine, button);
                    nmo_engine_set_mouse_button(engine, 0, true);
                } else {
                    uint32_t type;
                    nmo_object_id_t owner = nmo_engine_behavior_owner(engine, route->producer);
                    if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, route->producer, 0), &type) ||
                        !owner || nmo_engine_send_message(engine, type, owner, 0) != NMO_OK)
                        goto done;
                }
                if (nmo_engine_step(engine, 16) != NMO_OK)
                    goto done;
                nmo_engine_call_behavior(engine, route->producer, false);
            } else if (!strcmp(mode, "extra") || !strcmp(mode, "distance")) {
                for (int tick = 0; tick < 320 && !nmo_engine_io_is_active(engine, route->source); tick++) {
                    if (tick == 32 && !strcmp(mode, "distance")) {
                        uint32_t other;
                        float matrix[16];
                        if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, route->producer, 2), &other) ||
                            !nmo_engine_entity_world_matrix(engine, other, matrix))
                            goto done;
                        matrix[12] += 1000;
                        if (nmo_engine_set_entity_world_matrix(engine, other, matrix, false) != NMO_OK)
                            goto done;
                    }
                    if (nmo_engine_step(engine, 16) != NMO_OK)
                        goto done;
                    nmo_engine_call_behavior(engine, route->producer, false);
                }
            } else if (!strcmp(mode, "delay")) {
                for (int tick = 0; tick < 4096 && !nmo_engine_io_is_active(engine, route->source); tick++) {
                    if (nmo_engine_step(engine, 16) != NMO_OK)
                        goto done;
                    nmo_engine_call_behavior(engine, route->producer, false);
                }
            } else {
                nmo_engine_call_behavior(engine, route->producer, false);
            }
        }
    }
    if (keys[0] != keys[1] || !same_events(repos, &logs[0], &logs[1]) || !route_state(repos[0], engines))
        goto done;
    for (unsigned step = 0; step < steps; step++) {
        for (int i = 0; i < 2; ++i) {
            if (step && sequence) {
                const nmo_behavior_state_t *node =
                    nmo_object_repository_find_by_id(repos[i], route->producer)->state;
                if (node->inputs.count < 2 ||
                    nmo_engine_set_io_active(engines[i], nmo_behavior_ref_array_get_id(&node->inputs, 1), true) != NMO_OK)
                    goto done;
                nmo_engine_call_behavior(engines[i], route->producer, false);
            } else if (step && release) {
                /* A key-down pulse cannot satisfy a release probe. */
                for (size_t j = 0; j < logs[i].count; j++)
                    if (logs[i].events[j].kind == NMO_ENGINE_EVENT_LINK &&
                        logs[i].events[j].object_id == route->edge)
                        goto done;
                nmo_engine_set_key(engines[i], keys[i], false);
                if (nmo_engine_step(engines[i], 16) != NMO_OK)
                    goto done;
                nmo_engine_call_behavior(engines[i], route->producer, false);
            }
            nmo_engine_call_behavior(engines[i], route->graph, false);
        }
        if (!same_events(repos, &logs[0], &logs[1]) || !route_state(repos[0], engines))
            goto done;
    }
    for (size_t i = 0; i < logs[0].count; ++i) {
        const nmo_engine_event_t *event = &logs[0].events[i];
        switch (event->kind) {
        case NMO_ENGINE_EVENT_LINK:
            ++links;
            if (event->object_id == route->edge && event->behavior_id == route->graph)
                *hit = true;
            break;
        case NMO_ENGINE_EVENT_EXECUTE:
            ++executions;
            if (event->result != NMO_ENGINE_BR_OK && event->result != NMO_ENGINE_BR_ACTIVATENEXTFRAME)
                ++errors;
            break;
        case NMO_ENGINE_EVENT_OPERATION:
            if (event->result != NMO_OK)
                ++errors;
            break;
        case NMO_ENGINE_EVENT_UNKNOWN_BLOCK:
        case NMO_ENGINE_EVENT_INFINITE_LOOP:
            goto done;
        default:
            break;
        }
    }
    if (*hit) {
        /* Emit only a completed probe. A comparison may have needed another
         * input before its selected output fired. Keep repetitions ordered. */
        for (size_t i = 0; i < logs[0].count; ++i) {
            const nmo_engine_event_t *event = &logs[0].events[i];
            if (event->kind != NMO_ENGINE_EVENT_EXECUTE)
                continue;
            const nmo_object_t *node = nmo_object_repository_find_by_id(repos[0], event->behavior_id);
            if (!node || node->class_id != NMO_CID_BEHAVIOR)
                goto done;
            printf("executed %u %u %d\n", route->saved, node->file_id, event->result);
        }
        printf("observed %u %s %u %u %u %u\n", route->saved, route->producer ? mode : "input",
               keys[0], links, executions, errors);
    }
    ok = true;
done:
    for (int i = 0; i < 2; ++i) {
        if (engines[i])
            nmo_engine_destroy(engines[i]);
        free(logs[i].events);
    }
    return ok;
}

/* An unconnected default cannot be observed through a saved edge.
 * Check the producer before its parent consumes the output pulses. */
static bool compare_choice(nmo_document_t **docs, const nmo_object_repository_t **repos,
                           unsigned saved, int32_t value, unsigned output)
{
    nmo_engine_t *engines[2] = {0};
    event_log logs[2] = {0};
    bool ok = false;
    for (int i = 0; i < 2; ++i) {
        const nmo_object_t *obj = NULL;
        for (size_t j = 0; j < nmo_object_repository_get_count(repos[i]); ++j) {
            const nmo_object_t *o = nmo_object_repository_get_by_index(repos[i], j);
            if (o->file_id == saved && o->class_id == NMO_CID_BEHAVIOR)
                obj = o;
        }
        const nmo_behavior_state_t *b = obj ? obj->state : NULL;
        if (!b || !nmo_guid_equals(b->block_guid, NMO_GUID(0x4c42aace, 0x1da45635)) ||
            b->inputs.count != 1 || output >= b->outputs.count || !make_engine(docs[i], &engines[i]))
            goto done;
        nmo_engine_t *engine = engines[i];
        if (nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK ||
            !stage_value(engine, repos[i], obj->id, &value, sizeof(value)) ||
            nmo_engine_set_io_active(engine, nmo_behavior_ref_array_get_id(&b->inputs, 0), true) != NMO_OK)
            goto done;
        for (size_t j = 0; j < b->outputs.count; ++j)
            if (nmo_engine_set_io_active(engine, nmo_behavior_ref_array_get_id(&b->outputs, j), false) != NMO_OK)
                goto done;
        nmo_engine_set_trace(engine, record, &logs[i]);
        nmo_engine_call_behavior(engine, obj->id, false);
        for (size_t j = 0; j < b->outputs.count; ++j)
            if (!!nmo_engine_io_is_active(engine, nmo_behavior_ref_array_get_id(&b->outputs, j)) != (j == output))
                goto done;
    }
    ok = same_events(repos, &logs[0], &logs[1]) && route_state(repos[0], engines);
done:
    for (int i = 0; i < 2; ++i) {
        if (engines[i])
            nmo_engine_destroy(engines[i]);
        free(logs[i].events);
    }
    return ok;
}

bool compare_routes(nmo_context_t *ctx, const char *path, const char *rebuilt)
{
    nmo_document_t *docs[2] = {0};
    const nmo_object_repository_t *repos[2];
    bool ok = false;
    char line[64], extra;
    unsigned edge = 0, count = 0;
    for (int i = 0; i < 2; ++i) {
        if (nmo_document_load_file(ctx, i ? rebuilt : path, NULL, &docs[i]) != NMO_OK)
            goto done;
        repos[i] = nmo_document_get_repository(docs[i]);
    }
    while (fgets(line, sizeof(line), stdin)) {
        int value;
        unsigned output;
        if (sscanf(line, "choice %u %d %u %c", &edge, &value, &output, &extra) == 3) {
            if (!compare_choice(docs, repos, edge, value, output))
                goto done;
            printf("choice %u %d %u\n", edge, value, output);
            ++count;
            continue;
        }
        route_case a = {0}, b = {0};
        int fields = sscanf(line, "%u %23s %c", &edge, a.profile, &extra);
        if (fields < 1 || fields > 2 || !edge)
            goto done;
        a.saved = b.saved = edge;
        if (!find_route(repos[0], &a) || !find_route(repos[1], &b) || a.graph != b.graph ||
            a.source != b.source || a.producer != b.producer || a.entry != b.entry || a.edge != b.edge || a.port != b.port)
            goto done;
        const nmo_behavior_state_t *node = a.producer ?
            nmo_object_repository_find_by_id(repos[0], a.producer)->state : NULL;
        const char *mode = stimulus(&a, node);
        if (node && !strcmp(mode, "producer")) {
            const nmo_object_t *child = nmo_object_repository_find_by_id(repos[0], a.producer);
            if (child->file_id == 7241 && a.saved == 7420)
                mode = "tutorial";
            if (child->file_id == 3957 && a.saved == 4041)
                mode = "level";
        }
        bool hit;
        if (!drive_route(docs, repos, &a, mode, &hit))
            goto done;
        if (!hit && node && !a.port && nmo_guid_equals(node->block_guid, NMO_GUID(0x17d66d26, 0x726b7dec)) &&
            (!drive_route(docs, repos, &a, "compare", &hit) || !hit))
            goto done;
        if (!hit)
            goto done;
        ++count;
    }
    ok = count && feof(stdin);
done:
    if (!ok)
        fprintf(stderr, "%s: route comparison failed for saved link %u\n", path, edge);
    nmo_document_release(docs[0]);
    nmo_document_release(docs[1]);
    return ok;
}

static const char *failure_argument(const observation *obs, nmo_object_id_t id, char *sample, size_t capacity)
{
    nmo_engine_t *engine = obs->engine;
    const live_object *node = live(obs->map, id);
    const char *name = nmo_engine_object_name(engine, id);
    nmo_object_id_t ref = 0;
    if (!name)
        return NULL;
    if (!strcmp(name, "TT ProximityVolumeControl")) {
        for (int i = 0; i < 2; ++i)
            if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, id, i), &ref) ||
                !nmo_engine_object_is_derived_from(engine, ref, NMO_CID_3DENTITY))
                return NULL;
        return read_word(engine, nmo_engine_behavior_input_parameter(engine, id, 4), &ref) && !ref
                   ? "empty-sound"
                   : NULL;
    }
    if (!node)
        return NULL;
    if (!node->file && node->object->file_id == 851 && !strcmp(name, "TT GetEnvironmentVariable") &&
        !nmo_engine_environment_variable(engine, "Gravity"))
        return "missing-Gravity";
    if (node->object->file_id == 376 && !strcmp(name, "Set Diffuse") &&
        read_word(engine, nmo_engine_behavior_target(engine, id), &ref) && !ref)
        return "missing-shadow";
    if (!strcmp(name, "TT Sky")) {
        if (!node->succeeded || !nmo_engine_object_named(engine, "TT_Sky_Mesh", NMO_CID_MESH))
            return NULL;
        if (!nmo_engine_object_is_active(engine, nmo_engine_behavior_owner(engine, id)))
            return "inactive-owner";
        if (!nmo_engine_parent_script_is_active(engine, id))
            return "inactive-script";
        return NULL;
    }
    /* The startup script resolves SkyLayer before the level loads. Exit
     * and reset reuse that empty parameter even with the entity present. */
    if (!node->file && !strcmp(name, "Hide") &&
        (node->object->file_id == 2741 || node->object->file_id == 3325)) {
        return read_word(engine, nmo_engine_behavior_target(engine, id), &ref) && !ref &&
                       nmo_engine_object_named(engine, "SkyLayer", NMO_CID_3DOBJECT)
                   ? "unbound-SkyLayer"
                   : NULL;
    }

    uint32_t source;
    switch (node->object->file_id) {
    case 1464:
        source = 1424;
        break; /* replacement table, Group Names */
    case 3303:
        source = 3288;
        break; /* DepthTestGroups */
    case 3699:
        source = 3682;
        break; /* Physicalize_Floors */
    case 1184:
        source = 1140;
        break; /* Sound, floor group */
    case 12015:
        source = 12018;
        break; /* Menu graphics, Get Object By Name */
    case 6945:
        source = 3219;
        break; /* Gameplay, bonus texture */
    case 1256:
        source = 2086;
        break; /* Sound, thunder */
    default:
        return NULL;
    }
    nmo_object_id_t pin = !strcmp(name, "Group Iterator") ? nmo_engine_behavior_input_parameter(engine, id, 0)
                                                          : nmo_engine_behavior_target(engine, id);
    if (!read_word(engine, pin, &ref) || ref)
        return NULL;
    for (size_t j = 0; j < obs->map->count; ++j) {
        const live_object *arg = &obs->map->items[j];
        if (arg->file != node->file || arg->object->file_id != source)
            continue;
        const void *data = NULL;
        size_t size = 0;
        if (nmo_engine_param_value(engine, arg->id, &data, &size, NULL) != NMO_OK || !data ||
            !memchr(data, 0, size) || !*(const char *)data)
            return NULL;
        /* Parameter storage is valid only until the next engine call. */
        size_t len = strlen(data);
        if (len >= capacity)
            return NULL;
        memcpy(sample, data, len + 1);
        /* The zone plays its wave before the sound script resolves its
         * target. In this case a named sound actually exists. */
        if (!strcmp(name, "Wave Player"))
            return nmo_engine_object_named(engine, sample, NMO_CID_WAVESOUND) ? sample : NULL;
        nmo_class_id_t cls = !strcmp(name, "Group Iterator") ? NMO_CID_GROUP
                             : !strcmp(name, "Hide")         ? NMO_CID_3DENTITY
                                                             : NMO_CID_TEXTURE;
        return nmo_engine_object_named(engine, sample, cls) ? NULL : sample;
    }
    return NULL;
}

/* Each cloned PlaySound graph has its own links. Resolve both routes
 * there and sample the gain before another fan can reuse the sound. */
static void fan_tick(const observation *obs, const nmo_engine_event_t *e, const char *name)
{
    nmo_engine_t *engine = obs->engine;
    nmo_object_id_t id = e->behavior_id, graph = nmo_engine_behavior_parent(engine, id);
    nmo_object_id_t on = nmo_engine_behavior_link(engine, graph, "Set Cell", name);
    nmo_object_id_t off = nmo_engine_behavior_link(engine, graph, "Identity", name);
    nmo_object_id_t sound;
    if (!on || !off || on == off ||
        !read_word(engine, nmo_engine_behavior_input_parameter(engine, id, 4), &sound)) {
        obs->log->failed = true;
        return;
    }
    unsigned pulses = 0, effects = 0;
    for (size_t i = obs->log->count - 1; i > 0; --i) {
        const nmo_engine_event_t *prev = &obs->log->events[i - 1];
        if (prev->kind == NMO_ENGINE_EVENT_EXECUTE && prev->behavior_id == id)
            break;
        if (prev->kind == NMO_ENGINE_EVENT_LINK && prev->behavior_id == graph) {
            if (prev->object_id == on)
                pulses |= 1;
            if (prev->object_id == off)
                pulses |= 2;
        }
        if (prev->kind == NMO_ENGINE_EVENT_EFFECT && prev->behavior_id == id) {
            if (prev->object_id != sound)
                obs->log->failed = true;
            ++effects;
        }
    }
    float gain = 0;
    if (sound && !nmo_engine_sound_read_control(engine, sound, NMO_ENGINE_SOUND_GAIN, &gain)) {
        obs->log->failed = true;
        return;
    }
    const char *wave = sound ? nmo_engine_object_name(engine, sound) : NULL;
    printf("fan_tick %d %u %u %u %d %u %u %a %s\n", obs->side, (unsigned)e->frame + 1, id, pulses,
           e->result, sound, effects, (double)gain, wave ? wave : "-");
}

/* Sample successful iterator inputs before the next row replaces them.
 * Only count populated groups, not the iterator's empty-list fast path. */
static void project_control(const observation *obs, const nmo_engine_event_t *e)
{
    nmo_engine_t *engine = obs->engine;
    nmo_object_id_t id = e->behavior_id;
    const char *name = nmo_engine_object_name(engine, id);
    if (!name)
        return;
    if (obs->level_audit && e->result == NMO_ENGINE_BR_OK && !strcmp(name, "Group Iterator")) {
        const live_object *node = live(obs->map, id);
        if (!node || (node->object->file_id != 1464 && node->object->file_id != 3303))
            return;
        nmo_object_id_t group, member;
        if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, id, 0), &group) ||
            !read_word(engine, nmo_engine_behavior_output_parameter(engine, id, 0), &member) ||
            !member || nmo_engine_group_count(engine, group) <= 0 ||
            member != nmo_engine_group_object(engine, group, 0))
            return;
        const char *label = nmo_engine_object_name(engine, group);
        if (label)
            printf("group_hit %d %u %u %u %u %s\n", obs->side, (unsigned)e->frame + 1,
                   (unsigned)node->file, node->object->file_id, group, label);
    }
    if (obs->gameplay_audit && !strcmp(name, "TT ProximityVolumeControl"))
        fan_tick(obs, e, name);
    if (obs->gameplay_audit && !strcmp(name, "TT Sky")) {
        const live_object *node = live(obs->map, id);
        if (node && node->object->file_id == 404)
            printf("sky_tick %d %u %u %d %d\n", obs->side, (unsigned)e->frame + 1, id, e->result,
                   nmo_engine_object_is_active(engine, nmo_engine_behavior_owner(engine, id)));
    }
}

/* Unbound nodes can have entirely different display names. Identify
 * the controller by prototype within its Wave Player graph and sample
 * at the effect, before the sound can be handed to another instance. */
static void portable_event(const nmo_engine_event_t *e, void *user)
{
    observation *obs = user;
    if (e->kind == NMO_ENGINE_EVENT_VM_DISPATCH) {
        const live_object *node = obs->map->count ? live(obs->map, e->behavior_id) : NULL;
        const live_object *graph = obs->map->count ? live(obs->map, e->object_id) : NULL;
        if (!obs->side)
            obs->log->failed = true;
        bool deferred = e->result == NMO_ENGINE_VM_KEY_POLL || e->result == NMO_ENGINE_VM_KEY_SLEEP;
        if (obs->map->physical && node && graph && node->key_io[0] &&
            (deferred || e->result == NMO_ENGINE_VM_KEY_EVENT)) {
            nmo_engine_vm_key_info_t k;
            uint32_t code, held;
            if (!nmo_engine_vm_key_info(obs->engine, node->id, &k) ||
                !read_word(obs->engine, nmo_engine_behavior_input_parameter(obs->engine, node->id, 0), &code) ||
                !read_word(obs->engine, nmo_engine_behavior_output_parameter(obs->engine, node->id, 0), &held)) {
                obs->log->failed = true;
                return;
            }
            const uint64_t fields[] = {
                k.ordinal, k.pc, k.next_pc, k.exit_pc, k.source, k.state, k.source_width, k.state_width,
                k.io[0], k.io[1], k.io[2], k.io[3], k.first, k.mask,
                k.enter, k.dispatch, k.instruction, k.route, k.exit,
                k.program_epoch, k.program_visibility, k.program_types, k.program_ops,
                k.live_epoch, k.live_visibility, k.live_types, k.live_ops,
                k.active, k.ready, k.controls, k.keyboard, k.armed_keyboard, k.dirty, k.watches_keys,
                k.wake, k.readers, code, held, nmo_engine_is_key_down(obs->engine, code)
            };
            printf("vm_code %u %d %u %u %d", (unsigned)e->frame + 1, node->file,
                   graph->object->file_id, node->object->file_id, e->result);
            for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
                printf(" %llu", (unsigned long long)fields[i]);
            putchar('\n');
        }
        if (!deferred && node && graph)
            printf("vm %u %d %u %u %d\n", (unsigned)e->frame + 1, node->file,
                   graph->object->file_id, node->object->file_id, e->result);
        return;
    }
    record(e, obs->log);
    nmo_engine_t *engine = obs->engine;
    /* EXECUTE is after the block return and before eng_find_next clears
     * its outputs. Read the real binding and state here, never at frame end. */
    if (obs->map->sample_keys && !obs->map->physical && e->kind == NMO_ENGINE_EVENT_EXECUTE && obs->map->count) {
        const live_object *item = live(obs->map, e->behavior_id);
        if (item && item->key_io[0]) {
            uint32_t code, state;
            if (!read_word(engine, nmo_engine_behavior_input_parameter(engine, item->id, 0), &code) ||
                !read_word(engine, nmo_engine_behavior_output_parameter(engine, item->id, 0), &state)) {
                obs->log->failed = true;
                return;
            }
            unsigned mask = 0;
            for (unsigned k = 0; k < 4; ++k)
                if (nmo_engine_io_is_active(engine, item->key_io[k]))
                    mask |= 1u << k;
            printf("key_sample %d %u %d %u %d %u %d %u %d %u\n", obs->side, (unsigned)e->frame + 1,
                   item->file, item->object->file_id, e->result, code, nmo_engine_is_key_down(engine, code),
                   state, nmo_engine_behavior_is_active(engine, item->id), mask);
        }
    }
    if (e->kind != NMO_ENGINE_EVENT_EFFECT || !e->object_id ||
        nmo_engine_object_class(engine, e->object_id) != NMO_CID_WAVESOUND)
        return;
    nmo_object_id_t player =
        nmo_engine_behavior_find_sibling(engine, e->behavior_id, NMO_GUID(0x5bde0e45, 0x2e2107d5));
    if (!player ||
        nmo_engine_behavior_find_sibling(engine, player, NMO_GUID(0x38571b61, 0x64cd2174)) != e->behavior_id)
        return;
    float gain;
    if (!nmo_engine_sound_read_control(engine, e->object_id, NMO_ENGINE_SOUND_GAIN, &gain)) {
        obs->log->failed = true;
        return;
    }
    const live_object *saved = live(obs->map, e->behavior_id);
    const char *wave = nmo_engine_object_name(engine, e->object_id);
    printf("fan_gain %d %u %d %u %u %a %s\n", obs->side, (unsigned)e->frame + 1, saved ? saved->file : -1,
           saved ? saved->object->file_id : e->behavior_id, e->object_id, (double)gain, wave ? wave : "-");
}

static void project_event(const nmo_engine_event_t *e, void *user)
{
    observation *obs = user;
    record(e, obs->log);
    if (!obs->log->failed && e->kind == NMO_ENGINE_EVENT_EXECUTE && (obs->level_audit || obs->gameplay_audit))
        project_control(obs, e);
    /* Capture the startup query synchronously, before the level loader
     * or a later node in the same frame can change the result. */
    if (obs->sky_lookup && e->kind == NMO_ENGINE_EVENT_EXECUTE && e->behavior_id == obs->sky_lookup) {
        nmo_object_id_t pin = nmo_engine_behavior_input_parameter(obs->engine, e->behavior_id, 0);
        const void *data = NULL;
        size_t size = 0;
        if (e->result != NMO_ENGINE_BR_OK || !pin ||
            nmo_engine_param_value(obs->engine, pin, &data, &size, NULL) != NMO_OK || !data ||
            size < sizeof("SkyLayer") || memcmp(data, "SkyLayer", sizeof("SkyLayer"))) {
            obs->log->failed = true;
            return;
        }
        printf("sky_lookup %d %u %u\n", obs->side, (unsigned)e->frame + 1,
               nmo_engine_object_named(obs->engine, "SkyLayer", NMO_CID_3DOBJECT));
    }
    if (e->kind != NMO_ENGINE_EVENT_EXECUTE || e->result == NMO_ENGINE_BR_OK ||
        e->result == NMO_ENGINE_BR_ACTIVATENEXTFRAME)
        return;
    char sample[256];
    const char *argument =
        obs->map->count ? failure_argument(obs, e->behavior_id, sample, sizeof(sample)) : NULL;
    if (!argument) {
        char path[256] = {0};
        nmo_engine_behavior_path(obs->engine, e->behavior_id, path, sizeof(path));
        const live_object *node = live(obs->map, e->behavior_id);
        fprintf(stderr, "unclassified return %d at frame %u, behavior %u (saved %u, %s)\n", e->result,
                (unsigned)e->frame + 1, e->behavior_id, node ? node->object->file_id : 0, path);
        obs->log->failed = true;
        return;
    }
    printf("argument %d %u %u %s\n", obs->side, (unsigned)e->frame + 1, e->behavior_id, argument);
}

static bool zone_pick(void *user, int32_t x, int32_t y, nmo_engine_pick_t *out)
{
    (void)x;
    (void)y;
    *out = (nmo_engine_pick_t){.object = nmo_engine_object_named(user, "I_Zone_SuDu_Pick", NMO_CID_3DENTITY)};
    return out->object != 0;
}

/* Reproduce a player who has reached this level. Only the engine's
 * in-memory progress table is updated, never the installed database. */
static bool player_progress(nmo_engine_t *engine, int level)
{
    nmo_object_id_t table = nmo_engine_object_named(engine, "DB_Levelfreischaltung", NMO_CID_DATAARRAY);
    if (!table || nmo_engine_array_row_count(engine, table) != 12 ||
        nmo_engine_array_column_type(engine, table, 0) != CKARRAYTYPE_INT)
        return false;
    nmo_engine_cell_t cell = {.type = CKARRAYTYPE_INT, .value = 1};
    for (int row = 0; row < level && row < 12; ++row)
        if (nmo_engine_array_set_cell(engine, table, row, 0, &cell) != NMO_OK)
            return false;
    return true;
}

static bool screen_command(void *user, const nmo_engine_player_message_t *command)
{
    return user && command->message == NMO_ENGINE_PLAYER_SCREEN_MODE_CHANGE && command->param2 == 0 &&
           nmo_engine_set_screen_mode(user, command->param) == NMO_OK;
}

/* Set up the current ball like the level host. These are references to
 * actual project objects in the engine, never guessed file IDs. */
static bool bind_ball(nmo_engine_t *engine)
{
    nmo_object_id_t array = nmo_engine_object_named(engine, "CurrentLevel", NMO_CID_DATAARRAY);
    const char *names[] = {"Ball_Wood", "Ball_Pos_Frame"};
    const char *columns[] = {"ActiveBall", "Ball_Pos_Frame"};
    for (int i = 0; i < 2; ++i) {
        const char *column = nmo_engine_array_column_name(engine, array, i + 1);
        nmo_object_id_t id = nmo_engine_object_named(engine, names[i], NMO_CID_3DENTITY);
        nmo_engine_cell_t cell = {.type = CKARRAYTYPE_OBJECT, .value = id};
        if (!id || !column || strcmp(column, columns[i]) ||
            nmo_engine_array_column_type(engine, array, i + 1) != CKARRAYTYPE_OBJECT ||
            nmo_engine_array_set_cell(engine, array, 0, i + 1, &cell) != NMO_OK)
            return false;
    }
    return true;
}

/* Levelinit's fillDepthTestGroup builds this transient group when a level
 * is assembled. The isolated PH fixture loads just its dependencies. */
static nmo_object_id_t depth_group(nmo_engine_t *engine)
{
    nmo_object_id_t source = nmo_engine_object_named(engine, "DepthTestGroups", NMO_CID_DATAARRAY);
    if (!source)
        return 0;
    nmo_object_id_t target = nmo_engine_object_create(engine, NMO_CID_GROUP, "DepthTest", true);
    if (!target)
        return 0;
    int rows = nmo_engine_array_row_count(engine, source);
    for (int row = 0; row < rows; ++row) {
        nmo_engine_cell_t name = {0};
        if (nmo_engine_array_get_cell(engine, source, row, 0, &name) != NMO_OK || !name.text)
            return 0;
        nmo_object_id_t group = nmo_engine_object_named(engine, name.text, NMO_CID_GROUP);
        if (!group)
            continue;
        int members = nmo_engine_group_count(engine, group);
        for (int i = 0; i < members; ++i)
            if (!nmo_engine_group_add(engine, target, nmo_engine_group_object(engine, group, i)))
                return 0;
    }
    return target;
}

static bool activate_set(nmo_engine_t *engine, const nmo_object_repository_t *repo, bool init)
{
    for (size_t j = 0; j < nmo_object_repository_get_count(repo); ++j) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, j);
        if (o->class_id != NMO_CID_BEHAVIOR || !o->state)
            continue;
        const nmo_behavior_state_t *state = o->state;
        if (!(state->flags & CKBEHAVIOR_SCRIPT))
            continue;
        bool is_init = o->name && (strstr(o->name, "Init") || strstr(o->name, "init"));
        if (is_init == init && nmo_engine_activate_script(engine, o->id, true, true) != NMO_OK)
            return false;
    }
    return true;
}

/* A project replay supplies one input per line, in increasing frame order.
 * Clicks and key taps last one frame. Down/up span multiple frames. */
typedef struct {
    unsigned frame, release;
    char action[16], value[96];
} replay_event;

static bool next_input(replay_event *event, unsigned previous, unsigned limit)
{
    char line[160], extra;
    if (!fgets(line, sizeof(line), stdin)) {
        event->frame = 0;
        return feof(stdin) != 0;
    }
    return sscanf(line, "%u %15s %95s %c", &event->frame, event->action, event->value, &extra) == 3 &&
           event->frame > previous && event->frame <= limit;
}

/* A headless physics host supplies the ball's world translation. Leave
 * checkpoint detection, sector changes and scoring to the saved graphs. */
static double body_clock(void *user)
{
    return ((project_files *)user)->now * 1e-9;
}

static nmo_status_t body_create(void *user, const nmo_engine_physics_object_t *body, void **out)
{
    *out = user;
    return NMO_OK;
}

static bool move_ball(nmo_engine_t *engine, const char *value)
{
    float xyz[3], matrix[16];
    char extra;
    if (sscanf(value, "%f,%f,%f%c", xyz, xyz + 1, xyz + 2, &extra) != 3 || !isfinite(xyz[0]) ||
        !isfinite(xyz[1]) || !isfinite(xyz[2]))
        return false;
    nmo_object_id_t table = nmo_engine_object_named(engine, "CurrentLevel", NMO_CID_DATAARRAY);
    nmo_engine_cell_t cell = {0};
    if (!table || nmo_engine_array_get_cell(engine, table, 0, 1, &cell) != NMO_OK ||
        cell.type != CKARRAYTYPE_OBJECT || !cell.value ||
        !nmo_engine_entity_world_matrix(engine, cell.value, matrix))
        return false;
    memcpy(matrix + 12, xyz, sizeof(xyz));
    return nmo_engine_set_entity_world_matrix(engine, cell.value, matrix, false) == NMO_OK;
}

/* Report samples at the provider boundary. The saved listeners still
 * filter object attributes, speed thresholds and contact delays. */
static bool surface_event(nmo_engine_t *engine, const replay_event *event)
{
    char first[48], second[48], extra;
    if (sscanf(event->value, "%47[^,],%47s %c", first, second, &extra) != 2)
        return false;
    nmo_object_id_t object = nmo_engine_object_named(engine, first, NMO_CID_3DENTITY);
    nmo_object_id_t other = nmo_engine_object_named(engine, second, NMO_CID_3DENTITY);
    nmo_engine_physics_object_t body;
    if (!object || !other || object == other || !nmo_engine_physics_object(engine, object, &body) ||
        !nmo_engine_physics_object(engine, other, &body))
        return false;
    if (!strcmp(event->action, "hit")) {
        float matrix[16];
        if (!nmo_engine_entity_world_matrix(engine, object, matrix))
            return false;
        nmo_engine_physics_collision_t hit = {
            .object = object, .other = other, .object_first = false,
            .normal = {0, 1, 0}, .speed = {0, 12, 0}, .point = {matrix[12], matrix[13] - 2, matrix[14]}
        };
        nmo_engine_physics_collision(engine, &hit);
    } else {
        nmo_engine_physics_contact(engine, object, other, !strcmp(event->action, "touch"));
    }
    return true;
}

/* The fade graph looks up Music. Expose the loaded soundtrack under that
 * name without replacing any saved object, listener, or behavior input. */
static bool music_group(nmo_engine_t *engine)
{
    nmo_object_id_t source = nmo_engine_object_named(engine, "All_Musicfiles", NMO_CID_GROUP);
    if (!source || nmo_engine_object_named(engine, "Music", NMO_CID_GROUP))
        return false;
    int count = nmo_engine_group_count(engine, source);
    nmo_object_id_t group = nmo_engine_object_create(engine, NMO_CID_GROUP, "Music", true);
    if (!group || count <= 0)
        return false;
    for (int j = 0; j < count; ++j)
        if (!nmo_engine_group_add(engine, group, nmo_engine_group_object(engine, source, j)))
            return false;
    return true;
}

/* Resolve a saved child slot within this particular module load. Private
 * names and file IDs can change when the project is rebuilt without bindings. */
static nmo_object_id_t project_child(nmo_engine_t *engine, const live_map *map, nmo_object_id_t id, unsigned index)
{
    const live_object *parent = live(map, id);
    if (!parent || parent->object->class_id != NMO_CID_BEHAVIOR || !parent->object->state)
        return 0;
    const nmo_behavior_state_t *graph = parent->object->state;
    if (index >= graph->sub_behaviors.count)
        return 0;
    nmo_object_id_t child = nmo_behavior_ref_array_get_id(&graph->sub_behaviors, index);
    for (size_t i = 0; i < map->count; ++i) {
        const live_object *item = &map->items[i];
        if (item->file == parent->file && item->object->id == child && item->object->class_id == NMO_CID_BEHAVIOR &&
            nmo_engine_behavior_parent(engine, item->id) == id)
            return item->id;
    }
    return 0;
}

/* External requests only stage an input. The enclosing script must be
 * running and the ordinary project step must schedule the child. Neither
 * the saved links nor the listener state are changed by the harness. */
static bool project_request(nmo_engine_t *engine, const live_map *map, const char *action)
{
    static const struct {
        const char *action, *script;
        unsigned depth, path[3], port;
    } requests[] = {
        {"database", "Default Level", 1, {6}, 0},
        {"mipmap", "Levelinit_build", 2, {4, 3}, 0},
        {"lookup-diagnostic", "Levelinit_build", 3, {5, 0, 3}, 0},
        {"atmo", "Music_Manager", 1, {1}, 1},
        {"move", "Gameplay_Tutorial", 2, {5, 14}, 0},
        {"timer", "Gameplay_Energy", 1, {24}, 0},
        {"seed-clock", "Gameplay_Energy", 2, {24, 7}, 0},
    };
    for (size_t i = 0; i < sizeof(requests) / sizeof(*requests); ++i) {
        if (strcmp(action, requests[i].action))
            continue;
        nmo_object_id_t id = nmo_engine_object_named(engine, requests[i].script, NMO_CID_BEHAVIOR);
        if (!id || !nmo_engine_behavior_is_active(engine, id))
            return false;
        for (unsigned j = 0; j < requests[i].depth && id; ++j)
            id = project_child(engine, map, id, requests[i].path[j]);
        return id && nmo_engine_behavior_activate_input(engine, id, requests[i].port);
    }
    return false;
}

static bool replay_input(nmo_engine_t **engines, const live_map *map, replay_event *event,
                         unsigned frame, unsigned limit)
{
    for (int i = 0; i < 2; i++) {
        nmo_engine_t *engine = engines[i];
        if (event->release)
            nmo_engine_set_key(engine, event->release, false);
        nmo_engine_set_mouse_button(engine, 0, false);
    }
    event->release = 0;
    if (frame != event->frame)
        return true;
    if (!strcmp(event->action, "key") || !strcmp(event->action, "down") || !strcmp(event->action, "up")) {
        char *end;
        unsigned long key = strtoul(event->value, &end, 0);
        if (*end || !key || key > 255)
            return false;
        for (int i = 0; i < 2; i++)
            nmo_engine_set_key(engines[i], (int)key, strcmp(event->action, "up") != 0);
        if (!strcmp(event->action, "key"))
            event->release = (unsigned)key;
    } else if (!strcmp(event->action, "hover") || !strcmp(event->action, "click")) {
        for (int i = 0; i < 2; i++) {
            nmo_object_id_t id = nmo_engine_object_named(engines[i], event->value, NMO_CID_2DENTITY);
            if (!id)
                return false;
            nmo_engine_set_mouse_position(engines[i], 400, 100 + (float)(frame % 300));
            nmo_engine_set_entity_under_mouse(engines[i], id);
            nmo_engine_set_mouse_button(engines[i], 0, !strcmp(event->action, "click"));
        }
    } else if ((!strcmp(event->action, "fall") && !strcmp(event->value, "Ball_Off")) ||
               (!strcmp(event->action, "sound") &&
                (!strcmp(event->value, "Ball_Off") || !strcmp(event->value, "Unpause_Level")))) {
        const char *group = !strcmp(event->action, "fall") ? "All_Gameplay" : "All_Sound";
        bool resume = !strcmp(event->value, "Unpause_Level");
        for (int i = 0; i < 2; ++i) {
            int32_t message = nmo_engine_message_type(engines[i], resume ? "Unpause Level" : "Ball Off");
            nmo_object_id_t recipient = nmo_engine_object_named(engines[i], group, NMO_CID_GROUP);
            if (message < 0 || !recipient || (resume && !music_group(engines[i])) ||
                nmo_engine_send_message(engines[i], message, recipient, 0) != NMO_OK)
                return false;
        }
    } else if (!strcmp(event->action, "hit") || !strcmp(event->action, "touch") ||
               !strcmp(event->action, "separate")) {
        for (int i = 0; i < 2; i++)
            if (!surface_event(engines[i], event))
                return false;
    } else if (!strcmp(event->action, "host")) {
        for (int i = 0; i < 2; ++i)
            if (!project_request(engines[i], map, event->value))
                return false;
    } else if (!strcmp(event->action, "restart") && !strcmp(event->value, "tutorial")) {
        for (int i = 0; i < 2; ++i) {
            nmo_object_id_t script = nmo_engine_object_named(engines[i], "Gameplay_Tutorial", NMO_CID_BEHAVIOR);
            if (!script || nmo_engine_activate_script(engines[i], script, true, true) != NMO_OK)
                return false;
        }
    } else if (!strcmp(event->action, "unload") && !strcmp(event->value, "all")) {
        for (int i = 0; i < 2; ++i) {
            nmo_engine_t *engine = engines[i];
            nmo_object_id_t registry = nmo_engine_object_named(engine, "RegisterNMO", NMO_CID_DATAARRAY);
            nmo_object_id_t script = nmo_engine_object_named(engine, "Delete_All_Loaded_NMO", NMO_CID_BEHAVIOR);
            /* Request the level lifecycle script on the live menu. Only the
             * player populates RegisterNMO and the two iterators supply all links. */
            if (!registry || !script || nmo_engine_array_row_count(engine, registry) != 9 ||
                nmo_engine_activate_script(engine, script, true, true) != NMO_OK)
                return false;
        }
    } else if (!strcmp(event->action, "detach") &&
               (!strcmp(event->value, "paper") || !strcmp(event->value, "wood"))) {
        /* The saved base.cmo attribute manager assigns TrafoType slot 52.
         * Remove it from the live object after dispatch, before ringOpen
         * completes. Neither the selected material nor the graph is edited. */
        const int32_t trafo_type = 52;
        for (int i = 0; i < 2; ++i) {
            nmo_engine_t *engine = engines[i];
            nmo_object_id_t table = nmo_engine_object_named(engine, "IngameParameter", NMO_CID_DATAARRAY);
            nmo_engine_cell_t cell = {0};
            const void *value = NULL;
            size_t size = 0, length = strlen(event->value);
            if (!table || nmo_engine_array_get_cell(engine, table, 0, 0, &cell) != NMO_OK ||
                cell.type != CKARRAYTYPE_OBJECT || !cell.value ||
                nmo_engine_object_attribute_value(engine, cell.value, trafo_type, &value, &size, NULL) != NMO_OK ||
                !value || size < length || memcmp(value, event->value, length) ||
                (size > length && ((const char *)value)[length]) ||
                !nmo_engine_object_remove_attribute(engine, cell.value, trafo_type) ||
                nmo_engine_object_has_attribute(engine, cell.value, trafo_type))
                return false;
        }
    } else if (!strcmp(event->action, "drop")) {
        /* Supply a falling obstacle's pose at the physics boundary. The
         * saved depth check decides whether to remove and hide it. */
        for (int i = 0; i < 2; ++i) {
            nmo_object_id_t id = nmo_engine_object_named(engines[i], event->value, NMO_CID_3DENTITY);
            nmo_engine_physics_object_t body;
            float matrix[16];
            if (!id || !nmo_engine_physics_object(engines[i], id, &body) ||
                !nmo_engine_entity_world_matrix(engines[i], id, matrix))
                return false;
            matrix[13] -= 500.0f;
            if (nmo_engine_set_entity_world_matrix(engines[i], id, matrix, false) != NMO_OK)
                return false;
        }
    } else if (!strcmp(event->action, "ball")) {
        for (int i = 0; i < 2; i++)
            if (!move_ball(engines[i], event->value))
                return false;
    } else
        return false;
    return next_input(event, frame, limit);
}

bool compare_project(nmo_context_t *ctx, const char *mode, int count, char **paths)
{
    observation observations[2];
    /* An unbound build has fresh IDs. Emit the complete execution stream
     * for a join by script, child path and link ordinal in the driver.
     * The regular paired audit also checks probes at fixed saved IDs. */
    bool portable = !strncmp(mode, "portable-", 9);
    if (portable)
        mode += 9;
    bool sample_keys = portable && !strncmp(mode, "schedule-", 9);
    bool physical = portable && !strncmp(mode, "physical-", 9);
    bool untraced = portable && !strncmp(mode, "optimized-", 10);
    bool verify_vm = sample_keys || physical || untraced;
    if (verify_vm)
        mode += untraced ? 10 : 9;
    bool locked_score = !strcmp(mode, "locked-score");
    bool deny_write = !strcmp(mode, "readonly") || locked_score;
    bool evaluation = !strcmp(mode, "evaluation"), trial = !strcmp(mode, "trial");
    bool installed = !strcmp(mode, "installed"), editor = installed || !strcmp(mode, "interface");
    bool reject = !strcmp(mode, "reject"), reject_change = !strcmp(mode, "reject-change");
    bool reject_second = !strcmp(mode, "reject-second");
    bool machine = !strcmp(mode, "low-memory");
    bool menu = machine || !strcmp(mode, "menu") || !strcmp(mode, "readonly") || evaluation || trial || editor ||
                reject || reject_change || reject_second;
    bool physics = !strcmp(mode, "physics") || !strcmp(mode, "physics-3") || !strcmp(mode, "physics-8");
    bool finale = !strcmp(mode, "finale");
    bool gameplay = !strcmp(mode, "gameplay") || physics || finale || locked_score;
    bool tutorial = !strcmp(mode, "tutorial"), zone = !strcmp(mode, "zone");
    bool debug = !strcmp(mode, "debug"), practice = !strcmp(mode, "practice");
    bool replay = menu || gameplay || tutorial || zone || debug || practice;
    replay_event input = {0};
    int which = 0;
    if (zone)
        which = 13;
    else if (finale)
        which = 12;
    else if (!strcmp(mode, "physics-3"))
        which = 3;
    else if (!strcmp(mode, "physics-8"))
        which = 8;
    else if (tutorial || !strcmp(mode, "level"))
        which = 1;
    else if (gameplay || debug || practice)
        which = 2;
    for (int n = 1; n <= 13; n++) {
        char key[16];
        snprintf(key, sizeof(key), "level-%d", n);
        if (!strcmp(mode, key))
            which = n;
    }
    bool level = which != 0;
    char start[32];
    snprintf(start, sizeof(start), "M_Start_But_%02d", which);
    bool boot = menu || level || !strcmp(mode, "boot"), ok = false;
    unsigned dynamic_links = 0, dynamic_nodes = 0;
    if (!boot && strcmp(mode, "hosted"))
        return false;
    unsigned limit = level ? 2300 : boot ? 1600 : 16;
    if (replay) {
        char header[32], extra;
        if (!fgets(header, sizeof(header), stdin) || sscanf(header, "%u %c", &limit, &extra) != 1 ||
            limit > 24000 || !next_input(&input, installed ? 0 : menu ? 1200 : 1429, limit) || !input.frame)
            return false;
    }
    nmo_document_t *docs[2] = {0};
    event_log logs[2] = {0};
    nmo_engine_t *engines[2] = {0};
    project_files files[2] = {0};
    nmo_object_id_t depth[2] = {0};
    live_map map = {.documents = calloc(count, sizeof(nmo_document_t *)),
                    .sample_keys = sample_keys || physical, .physical = physical};
    if (!map.documents)
        return false;
    unsigned chapter = UINT32_MAX;
    unsigned frame = 0, executions = 0, links = 0, errors = 0, missed = 0;
    for (int i = 0; i < 2; ++i) {
        files[i] = (project_files){.files = paths, .count = count, .side = i};
        uint32_t flags = 0;
        if (verify_vm) {
            flags = NMO_ENGINE_EXEC_VERIFY_VM;
            if (!i)
                flags |= NMO_ENGINE_EXEC_DISABLE_VM;
            else if (!untraced)
                flags |= NMO_ENGINE_EXEC_TRACE_VM;
        }
        if (nmo_document_load_file(ctx, paths[1 + i], NULL, &docs[i]) != NMO_OK ||
            !make_executor(docs[i], &engines[i], flags))
            goto done;
        if (machine && !register_machine(engines[i]))
            goto done;
        nmo_engine_set_file_resolver(engines[i], resolve_file, &files[i]);
        files[i].deny_write = deny_write;
        files[i].trace_missing = trial || machine;
        if (physics) {
            nmo_engine_physics_provider_t provider = {
                .user_data = &files[i], .create_object = body_create, .time = body_clock
            };
            nmo_engine_set_physics_provider(engines[i], &provider);
        }
        if (replay)
            nmo_engine_set_file_writer(engines[i], save_database, &files[i]);
        if (installed && nmo_engine_set_environment_variable(engines[i], "Gravity", "..\\") != NMO_OK)
            goto done;
        if (editor)
            nmo_engine_set_interface_mode(engines[i], true);
        nmo_engine_set_player_command_handler(engines[i], screen_command, reject ? NULL : engines[i]);
        if (nmo_engine_set_monotonic_clock(engines[i], project_clock, &files[i]) != NMO_OK ||
            nmo_engine_set_player_render_size(engines[i], 800, 600) != NMO_OK)
            goto done;
        observations[i] = (observation){engines[i], &logs[i], &map, i, 0, which && !replay, gameplay && which == 2};
        if (!untraced || !i)
            nmo_engine_set_trace(engines[i], portable ? portable_event : project_event, &observations[i]);
        if (physical && i)
            nmo_engine_set_trace_events(engines[i], UINT64_C(1) << NMO_ENGINE_EVENT_VM_DISPATCH);
        if (nmo_engine_start(engines[i], boot ? NMO_ENGINE_START_SCENE_DEFAULT : NMO_ENGINE_START_NONE) !=
            NMO_OK)
            goto done;
        if (debug || practice || evaluation || trial) {
            /* Change the in-memory profile before the first startup tick. */
            nmo_object_id_t table = nmo_engine_object_named(engines[i], "GameSettings", NMO_CID_DATAARRAY);
            int column = evaluation ? 14 : trial ? 8 : debug ? 7 : 6;
            const char *field = evaluation ? "Evaluation" : trial ? "Fullversion?" : debug ? "Debug?" : "Godmode?";
            const char *name = table ? nmo_engine_array_column_name(engines[i], table, column) : NULL;
            int32_t on = 1;
            nmo_engine_cell_t setting = {0};
            if (!name || strcmp(name, field) ||
                nmo_engine_array_get_cell(engines[i], table, 0, column, &setting) != NMO_OK ||
                setting.type != (trial ? CKARRAYTYPE_INT : CKARRAYTYPE_PARAMETER))
                goto done;
            if (trial)
                setting.value = 3;
            else {
                if (setting.size != sizeof(on))
                    goto done;
                setting.data = &on;
            }
            if (nmo_engine_array_set_cell(engines[i], table, 0, column, &setting) != NMO_OK)
                goto done;
        }
        if (!boot) {
            for (int k = 1; k < count; k++)
                if (nmo_engine_load(engines[i], paths[3 * k], false, NULL) != NMO_OK)
                    goto done;
            depth[i] = depth_group(engines[i]);
            if (!depth[i] || !bind_ball(engines[i]) ||
                !activate_set(engines[i], nmo_document_get_repository(docs[i]), true))
                goto done;
        }
    }
    map.documents[0] = docs[0];
    if (!index_module(ctx, files, engines, &map, -1))
        goto done;
    if (replay) {
        for (size_t i = 0; i < map.count; ++i)
            if (map.items[i].object->file_id == 4925)
                observations[0].sky_lookup = observations[1].sky_lookup = map.items[i].id;
    }
    for (frame = 1; frame <= limit; ++frame) {
        for (int i = 0; i < 2; ++i) {
            if ((reject_change && frame == 1201) || (reject_second && frame == 16))
                nmo_engine_set_player_command_handler(engines[i], screen_command, NULL);
            files[i].now += 16000000;
            if (!boot && frame == 3 && !activate_set(engines[i], nmo_document_get_repository(docs[i]), false))
                goto done;
            if (!menu && !level) {
                /* Boot and hosted tests use the original startup sequence. */
                nmo_engine_set_key(engines[i], 0x39,
                                   frame == 5 || frame == 60 || frame == 600 || frame == 1200);
                nmo_engine_set_key(engines[i], 0x1c,
                                   frame == 8 || frame == 120 || frame == 900 || frame == 1450);
                nmo_engine_set_key(engines[i], 0x01,
                                   frame == 13 || frame == 180 || frame == 750 || frame == 1050);
            } else if (!replay || frame < (menu ? 1201u : 1430u)) {
                /* Replays take over after startup or level selection. */
                nmo_engine_set_key(engines[i], 0x39, frame == 5 || frame == 60 || frame == 600);
                nmo_engine_set_key(engines[i], 0x1c,
                                   frame == 8 || frame == 120 || (level && frame == 1300) ||
                                       (which == 1 && frame == 1420));
                nmo_engine_set_key(engines[i], 0x01,
                                   frame == 13 || (!replay && (frame == 2050 || frame == 2200)));
            }
            if (level && frame == 1240 && which > 1 && !player_progress(engines[i], which))
                goto done;
            if (which == 13 && !zone && frame >= 1430) {
                /* The extra level opens a 3D picker after its menu button. */
                if (frame == 1430)
                    nmo_engine_set_picker(engines[i], zone_pick, engines[i]);
                nmo_engine_set_mouse_button(engines[i], 0, frame == 1600);
            }
            if (level && frame >= 1240 && frame < 1430) {
                const char *button = frame < 1380 ? "M_Main_But_1" : start;
                nmo_object_id_t hover = nmo_engine_object_named(engines[i], button, NMO_CID_2DENTITY);
                if (!hover)
                    goto done;
                nmo_engine_set_mouse_position(engines[i], 400, frame < 1380 ? 200 : 100);
                nmo_engine_set_entity_under_mouse(engines[i], hover);
                nmo_engine_set_mouse_button(engines[i], 0, frame == 1300 || frame == 1420);
            }
        }
        /* Only database creation may precede editor startup. Don't replace
         * the startup keyboard/mouse sequence with replay input. */
        if (installed && frame == 1 && input.frame <= 1200) {
            if (input.frame != 1 || strcmp(input.action, "host") || strcmp(input.value, "database") ||
                !project_request(engines[0], &map, input.value) || !project_request(engines[1], &map, input.value) ||
                !next_input(&input, 1200, limit))
                goto done;
        }
        if (replay && frame >= (menu ? 1201u : 1430u) && !replay_input(engines, &map, &input, frame, limit))
            goto done;
        for (int i = 0; i < 2; i++) {
            if (nmo_engine_step(engines[i], 16) != NMO_OK)
                goto done;
        }
        if (verify_vm) {
            nmo_engine_vm_frame_t a, b;
            if (!nmo_engine_vm_frame(engines[0], &a) || !nmo_engine_vm_frame(engines[1], &b) ||
                a.graphs || !a.size || a.size != b.size || memcmp(a.bytes, b.bytes, a.size)) {
                fprintf(stderr, "VM state mismatch at %u\n", frame);
                goto done;
            }
            if (frame == limit) {
                if (!b.graphs || !b.inline_calls)
                    goto done;
                printf("vm_checked %u %llu %llu %llu %llu\n", frame, (unsigned long long)b.graphs,
                       (unsigned long long)b.inline_calls, (unsigned long long)b.tails,
                       (unsigned long long)b.osr_exits);
            }
        }
        if (logs[0].failed || logs[1].failed ||
            (!(physical || untraced) && !same_events(NULL, &logs[0], &logs[1])) ||
            !same_events(NULL, &files[0].requests, &files[1].requests) ||
            nmo_engine_screen_mode(engines[0]) != nmo_engine_screen_mode(engines[1]) ||
            nmo_engine_render_camera(engines[0]) != nmo_engine_render_camera(engines[1]) ||
            nmo_engine_cursor_is_visible(engines[0]) != nmo_engine_cursor_is_visible(engines[1]) ||
            nmo_engine_entity_under_mouse(engines[0]) != nmo_engine_entity_under_mouse(engines[1]) ||
            depth[0] != depth[1] ||
            (depth[0] && !same_state(engines[0], engines[1], depth[0], NMO_CID_GROUP)))
            goto done;
        if (replay && (frame == 1200 || frame == limit) && !options_snapshot(engines[0], frame))
            goto done;
        files[0].requests.count = files[1].requests.count = 0;
        for (size_t j = 0; j < logs[0].count; ++j) {
            const nmo_engine_event_t *e = &logs[0].events[j];
            if (portable && (e->kind == NMO_ENGINE_EVENT_LINK || e->kind == NMO_ENGINE_EVENT_EXECUTE ||
                             e->kind == NMO_ENGINE_EVENT_LINK_DELAYED || e->kind == NMO_ENGINE_EVENT_LINK_ARRIVED)) {
                bool edge = e->kind != NMO_ENGINE_EVENT_EXECUTE;
                nmo_object_id_t target = edge ? e->object_id : e->behavior_id;
                const live_object *saved = live(&map, target);
                printf("step %u %u %d %u %d %u\n", frame, e->kind, saved ? saved->file : -1,
                       saved ? saved->object->file_id : target, e->result, e->depth);
            }
            if (replay && e->kind == NMO_ENGINE_EVENT_MESSAGE_SENT) {
                const char *name = nmo_engine_message_type_name(engines[0], e->result);
                const char *other = nmo_engine_message_type_name(engines[1], e->result);
                if (!name || !other || strcmp(name, other))
                    goto done;
                if (!strcmp(name, "Deleted_All")) {
                    for (int side = 0; side < 2; ++side) {
                        nmo_object_id_t registry =
                            nmo_engine_object_named(engines[side], "RegisterNMO", NMO_CID_DATAARRAY);
                        if (!registry || nmo_engine_array_row_count(engines[side], registry) != 0)
                            goto done;
                    }
                }
                printf("message %u %s\n", frame, name);
            }
            if (replay && e->kind == NMO_ENGINE_EVENT_ACTIVATE) {
                const live_object *script = live(&map, e->behavior_id);
                if (script)
                    printf("active %u %d %u %d\n", frame, script->file, script->object->file_id, e->result);
            }
            if (e->kind == NMO_ENGINE_EVENT_FILE_LOADED) {
                if (e->result < 0)
                    ++missed;
                else if (!index_module(ctx, files, engines, &map, e->result))
                    goto done;
            } else if (e->kind == NMO_ENGINE_EVENT_LINK || e->kind == NMO_ENGINE_EVENT_LINK_ARRIVED) {
                const live_object *edge = live(&map, e->object_id);
                /* The level creates copies with fresh IDs. Both event streams
                 * must agree, but a copy is not a saved source route. */
                if (level && !edge &&
                    nmo_engine_object_class(engines[0], e->object_id) == NMO_CID_BEHAVIORLINK &&
                    nmo_engine_object_class(engines[1], e->object_id) == NMO_CID_BEHAVIORLINK) {
                    ++dynamic_links;
                    continue;
                }
                if (!edge || edge->object->class_id != NMO_CID_BEHAVIORLINK) {
                    fprintf(stderr, "unmapped edge %u\n", e->object_id);
                    goto done;
                }
                printf("pulse %d %u %u\n", edge->file, edge->object->file_id, frame);
                links++;
            } else if (e->kind == NMO_ENGINE_EVENT_EXECUTE) {
                executions++;
                live_object *obj = live(&map, e->behavior_id);
                if (level && !obj &&
                    nmo_engine_object_class(engines[0], e->behavior_id) == NMO_CID_BEHAVIOR &&
                    nmo_engine_object_class(engines[1], e->behavior_id) == NMO_CID_BEHAVIOR &&
                    same_state(engines[0], engines[1], e->behavior_id, NMO_CID_BEHAVIOR)) {
                    if (e->result != NMO_ENGINE_BR_OK && e->result != NMO_ENGINE_BR_ACTIVATENEXTFRAME) {
                        char path[2][256];
                        for (int k = 0; k < 2; k++)
                            if (nmo_engine_behavior_path(engines[k], e->behavior_id, path[k],
                                                         sizeof(path[k])) >= sizeof(path[k]))
                                goto done;
                        if (!path[0][0] || strcmp(path[0], path[1]))
                            goto done;
                        printf("copy_failure %u %u %d %s\n", frame, e->behavior_id, e->result, path[0]);
                        ++errors;
                    }
                    ++dynamic_nodes;
                    continue;
                }
                if (!obj || obj->object->class_id != NMO_CID_BEHAVIOR) {
                    fprintf(stderr, "unmapped node %u\n", e->behavior_id);
                    goto done;
                }
                if (e->result == NMO_ENGINE_BR_OK || e->result == NMO_ENGINE_BR_ACTIVATENEXTFRAME) {
                    if (!obj->succeeded) {
                        printf("success %d %u\n", obj->file, obj->object->file_id);
                        obj->succeeded = true;
                    }
                } else {
                    const nmo_behavior_state_t *bb = obj->object->state;
                    printf("failure %d %u %u %u %d %08x-%08x\n", obj->file, obj->object->file_id, frame,
                           e->behavior_id, e->result, bb->block_guid.d1, bb->block_guid.d2);
                    ++errors;
                }
            } else if (e->kind == NMO_ENGINE_EVENT_INFINITE_LOOP ||
                       e->kind == NMO_ENGINE_EVENT_UNKNOWN_BLOCK ||
                       (e->kind == NMO_ENGINE_EVENT_OPERATION && e->result != NMO_OK)) {
                fprintf(stderr, "bad event %u %u %d\n", e->kind, e->behavior_id, e->result);
                goto done;
            }
        }
        for (size_t j = 0; j < map.count; j++) {
            const live_object *item = &map.items[j];
            if (tutorial && item->id == map.chapter) {
                uint32_t value;
                if (!read_word(engines[0], item->id, &value))
                    goto done;
                if (value != chapter) {
                    printf("chapter %u %u\n", frame, value);
                    chapter = value;
                }
            }
            if (!same_state(engines[0], engines[1], item->id, item->object->class_id)) {
                fprintf(stderr, "state mismatch %d/%u\n", item->file, item->object->file_id);
                goto done;
            }
        }
        logs[0].count = logs[1].count = 0;
    }
    printf("dynamic_links=%u dynamic_nodes=%u\n", dynamic_links, dynamic_nodes);
    if (machine && (!filtered_modes(engines[0]) || !filtered_modes(engines[1])))
        goto done;
    printf("frames=%u executions=%u links=%u errors=%u missing=%u unresolved=%zu\n", limit, executions, links,
           errors, missed, files[0].unresolved);
    /* The project audit checks each sampled return against the input timeline. */
    ok = links > 0 && executions > 0 && (level || menu || !errors) && !missed &&
         files[0].unresolved == (trial || machine ? 5u : 0u) && files[1].unresolved == files[0].unresolved;
done:
    if (!ok)
        fprintf(stderr, "%s %s frame %u events %zu/%zu objects %zu: %s\n", mode, paths[0], frame,
                logs[0].count, logs[1].count, map.count,
                nmo_last_error_message() ? nmo_last_error_message() : "");
    for (int i = 0; i < 2; i++) {
        if (engines[i])
            nmo_engine_destroy(engines[i]);
        free(logs[i].events);
        free(files[i].requests.events);
        nmo_document_release(docs[i]);
    }
    for (int i = 1; i < count; i++)
        nmo_document_release(map.documents[i]);
    free(map.documents);
    free(map.items);
    return ok;
}
