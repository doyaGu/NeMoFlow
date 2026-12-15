/* Read object IDs from a saved test fixture independently of NMF export. */
#include "timing_fixture.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "format/nmo_interface_edit.h"
#include "object/nmo_context.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_object_repository.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int save_budget(nmo_document_t *document, const char *value, const char *output)
{
    char *end = NULL;
    long budget = strtol(value, &end, 10);
    if (!*value || *end || budget < 0 || budget > INT32_MAX)
        return EXIT_FAILURE;
    return nmf_test_save_graph_with_budget(document, (int32_t)budget, output) ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int behavior_state(nmo_document_t *doc, const char *name, const char *runtime, const char *output)
{
    const nmo_object_t *object = nmo_object_repository_find_by_name(nmo_document_get_repository(doc), name);
    nmo_script_edit_attributes_t attrs;
    if (!object || object->class_id != NMO_CID_BEHAVIOR ||
        nmo_script_edit_get_attributes(doc, object->id, &attrs) != NMO_OK)
        return EXIT_FAILURE;
    if (!runtime) {
        printf("%" PRIu32 ";%" PRIu32 ";%" PRId32 ";%" PRId32 ";%" PRIu32 "\n",
               attrs.flags, attrs.runtime_flags, attrs.priority, attrs.compatible_class_id, attrs.block_version);
        return EXIT_SUCCESS;
    }
    char *end;
    unsigned long bits = strtoul(runtime, &end, 0);
    if (!*runtime || *end || bits > UINT32_MAX)
        return EXIT_FAILURE;
    attrs.flags |= CKBEHAVIOR_LOCKED;
    attrs.runtime_flags = (uint32_t)bits;
    attrs.priority = -7;
    nmo_script_edit_tx_t *tx = NULL;
    if (nmo_script_edit_begin(doc, "Set saved behavior attributes", &tx) != NMO_OK)
        return EXIT_FAILURE;
    if (nmo_script_edit_set_attributes(tx, object->id, &attrs) != NMO_OK) {
        nmo_script_edit_rollback(tx);
        return EXIT_FAILURE;
    }
    return nmo_script_edit_commit(tx) == NMO_OK && nmo_document_save_file(doc, output, NULL) == NMO_OK
        ? EXIT_SUCCESS : EXIT_FAILURE;
}

/* Construct saved sibling names that a source declaration cannot express. */
/* A name given as "hex:" and its bytes in hex, in place, for bytes a
 * command line cannot carry on every system (Windows passes only text). */
static bool decode_hex_name(char *name)
{
    if (strncmp(name, "hex:", 4))
        return true;
    const char *in = name + 4;
    size_t n = strlen(in);
    if (!n || n % 2)
        return false;
    for (size_t i = 0; i < n; i += 2) {
        unsigned value;
        if (sscanf(in + i, "%2x", &value) != 1)
            return false;
        name[i / 2] = (char)value;
    }
    name[n / 2] = 0;
    return true;
}

static int rename_behaviors(nmo_document_t *document, const char *output, int count, char **names)
{
    if (!count || count % 2)
        return EXIT_FAILURE;
    nmo_object_repository_t *repo = (nmo_object_repository_t *)nmo_document_get_repository(document);
    for (int i = 0; i < count; i += 2) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        if (!object || object->class_id != NMO_CID_BEHAVIOR || !decode_hex_name(names[i + 1]) ||
            nmo_object_repository_rename(repo, object->id, names[i + 1]) != NMO_OK)
            return EXIT_FAILURE;
    }
    return nmo_document_save_file(document, output, NULL) == NMO_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int save_without_layout(nmo_document_t *document, const char *script, const char *output)
{
    const nmo_object_t *owner = nmo_object_repository_find_by_name(nmo_document_get_repository(document), script);
    return owner && nmf_test_remove_layout(document, owner->id) &&
           nmo_document_save_file(document, output, NULL) == NMO_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int read_rectangle(nmo_document_t *document, const char *script, const char *name)
{
    nmo_object_repository_t *repo = (nmo_object_repository_t *)nmo_document_get_repository(document);
    const nmo_object_t *owner = nmo_object_repository_find_by_name(repo, script);
    const nmo_object_t *object = nmo_object_repository_find_by_name(repo, name);
    if (!owner || owner->class_id != NMO_CID_BEHAVIOR || !owner->state || !object ||
        nmo_behavior_parse_all_interfaces(repo, NULL) != NMO_OK)
        return EXIT_FAILURE;
    const nmo_behavior_state_t *state = owner->state;
    nmo_object_id_t id = state->interface_ids_are_runtime ? object->id : object->file_id;
    const nmo_interface_behavior_t *node = nmo_interface_find_sub(state->interface_data, id);
    if (!node)
        return EXIT_FAILURE;
    printf("%.9g;%.9g;%.9g;%.9g;%.9g;%.9g\n", node->h_pos, node->v_pos, node->h_size, node->v_size,
           node->h_expand_size, node->v_expand_size);
    return EXIT_SUCCESS;
}

static int duplicate_rectangle(nmo_document_t *document, const char *script, const char *name, const char *path)
{
    nmo_object_repository_t *repo = (nmo_object_repository_t *)nmo_document_get_repository(document);
    const nmo_object_t *owner = nmo_object_repository_find_by_name(repo, script);
    const nmo_object_t *object = nmo_object_repository_find_by_name(repo, name);
    if (!owner || owner->class_id != NMO_CID_BEHAVIOR || !owner->state || !object ||
        nmo_behavior_parse_all_interfaces(repo, NULL) != NMO_OK)
        return EXIT_FAILURE;
    nmo_script_edit_tx_t *tx = NULL;
    if (nmo_script_edit_begin(document, "Duplicate one editor rectangle", &tx) != NMO_OK)
        return EXIT_FAILURE;
    nmo_interface_data_t *data = NULL;
    nmo_arena_t *arena = NULL;
    const nmo_behavior_state_t *state = owner->state;
    nmo_object_id_t id = state->interface_ids_are_runtime ? object->id : object->file_id;
    if (nmo_script_edit_open_interface(tx, owner->id, &data, &arena) != NMO_OK)
        goto fail;
    const nmo_interface_behavior_t *entry = nmo_interface_find_sub(data, id);
    if (!entry || data->sub_count >= SIZE_MAX / sizeof(*data->subs))
        goto fail;
    size_t next = (size_t)(entry - data->subs) + 1;
    nmo_interface_behavior_t *subs = nmo_arena_alloc(arena, (data->sub_count + 1) * sizeof(*subs),
                                                    _Alignof(nmo_interface_behavior_t));
    if (!subs)
        goto fail;
    memcpy(subs, data->subs, next * sizeof(*subs));
    subs[next] = *entry;
    subs[next].h_pos += 12;
    memcpy(subs + next + 1, data->subs + next, (data->sub_count - next) * sizeof(*subs));
    data->subs = subs;
    data->sub_count++;
    if (nmo_script_edit_interface_changed(tx, owner->id) != NMO_OK)
        goto fail;
    return nmo_script_edit_commit(tx) == NMO_OK && nmo_document_save_file(document, path, NULL) == NMO_OK
        ? EXIT_SUCCESS : EXIT_FAILURE;
fail:
    nmo_script_edit_rollback(tx);
    return EXIT_FAILURE;
}

static int bend_route(nmo_document_t *doc, const char *script, const char *link_id, const char *path)
{
    char *end = NULL;
    unsigned long id = strtoul(link_id, &end, 10);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *owner = nmo_object_repository_find_by_name(repo, script);
    const nmo_object_t *link = id && !*end && id < UINT32_MAX
        ? nmo_object_repository_find_by_file_id(repo, (uint32_t)id) : NULL;
    nmo_script_edit_tx_t *tx = NULL;
    if (!owner || !link || link->class_id != NMO_CID_BEHAVIORLINK ||
        nmo_script_edit_begin(doc, "Add bends to a fixture route", &tx) != NMO_OK)
        return EXIT_FAILURE;
    nmo_interface_data_t *layout = NULL;
    nmo_arena_t *arena = NULL;
    if (nmo_script_edit_open_interface(tx, owner->id, &layout, &arena) != NMO_OK || !layout)
        goto fail;
    nmo_interface_body_t *body = &layout->script.body;
    for (size_t i = 0; i < body->link_count; i++) {
        nmo_interface_link_t *route = &body->links[i];
        if (route->link_id != link->id)
            continue;
        const float bends[] = {72.25f, 34.5f, 106.75f, 58.25f, 144.5f, 63.5f};
        route->points = nmo_arena_alloc(arena, sizeof(bends), _Alignof(float));
        if (!route->points)
            break;
        memcpy(route->points, bends, sizeof(bends));
        route->point_count = sizeof(bends) / (2 * sizeof(float));
        route->highlight = true;
        if (nmo_script_edit_interface_changed(tx, owner->id) != NMO_OK)
            break;
        return nmo_script_edit_commit(tx) == NMO_OK && nmo_document_save_file(doc, path, NULL) == NMO_OK
            ? EXIT_SUCCESS : EXIT_FAILURE;
    }
fail:
    nmo_script_edit_rollback(tx);
    return EXIT_FAILURE;
}

int main(int argc, char **argv)
{
    if (argc < 4)
        return EXIT_FAILURE; /* Data directory, graph, one or more names. */
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    if (!context)
        return EXIT_FAILURE;
    nmo_document_t *document = NULL;
    int result = EXIT_FAILURE;
    if (nmo_document_load_file(context, argv[2], NULL, &document) == NMO_OK) {
        if (argc == 6 && !strcmp(argv[3], "--with-budget")) {
            result = save_budget(document, argv[4], argv[5]);
        } else if (argc == 6 && !strcmp(argv[3], "--without-layout")) {
            result = save_without_layout(document, argv[4], argv[5]);
        } else if (argc == 6 && !strcmp(argv[3], "--rectangle")) {
            result = read_rectangle(document, argv[4], argv[5]);
        } else if (argc == 7 && !strcmp(argv[3], "--duplicate-rectangle")) {
            result = duplicate_rectangle(document, argv[4], argv[5], argv[6]);
        } else if (argc == 7 && !strcmp(argv[3], "--bend-route")) {
            result = bend_route(document, argv[4], argv[5], argv[6]);
        } else if (argc == 5 && !strcmp(argv[3], "--behavior-state")) {
            result = behavior_state(document, argv[4], NULL, NULL);
        } else if (argc == 7 && !strcmp(argv[3], "--set-behavior-state")) {
            result = behavior_state(document, argv[4], argv[5], argv[6]);
        } else if (argc >= 7 && !strcmp(argv[3], "--rename-behaviors")) {
            result = rename_behaviors(document, argv[4], argc - 5, &argv[5]);
        } else {
            const nmo_object_repository_t *repo = nmo_document_get_repository(document);
            result = EXIT_SUCCESS;
            for (int i = 3; i < argc; ++i) {
                const nmo_object_t *object = nmo_object_repository_find_by_name(repo, argv[i]);
                if (!object || !object->file_id) {
                    fprintf(stderr, "No saved object ID for '%s' in %s\n", argv[i], argv[2]);
                    result = EXIT_FAILURE;
                    break;
                }
                printf("%s%u", i == 3 ? "" : ";", object->file_id);
            }
            putchar('\n');
        }
    }
    nmo_document_release(document);
    nmo_context_release(context);
    return result;
}
