/* A real libnmo candidate with cross-boundary edges before it is saved. */
#include "../adapters/libnmo/internal.h"
#include "../src/build/structure.h"

#include "document/nmo_document_edit.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do {                                                       \
    if (!(expr)) {                                                             \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
        return false;                                                          \
    }                                                                          \
} while (0)

static bool objects(nmo_document_t *doc, const nmo_class_id_t *classes, const uint32_t *ids,
                     size_t count, nmo_id_remap_t *planned, nmo_object_t **out)
{
    nmo_document_edit_t *edit = NULL;
    CHECK(nmo_document_edit_begin(doc, "data cycle fixture", &edit) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (size_t j = 0; j < count; j++) {
        /* Create candidate objects in a different runtime order. */
        size_t i = planned ? count - j - 1 : j;
        nmo_object_id_t id = 0;
        nmo_object_create_desc_t desc = {.class_id = classes[i], .name = "data"};
        CHECK(nmo_object_edit_create(edit, &desc, &id) == NMO_OK);
        out[i] = nmo_object_repository_find_by_id(repo, id);
        CHECK(out[i] && out[i]->state);
        if (planned)
            CHECK(nmo_id_remap_add(planned, id, ids[i]) == NMO_OK);
        else
            out[i]->file_id = ids[i];
    }
    CHECK(nmo_document_edit_commit(edit) == NMO_OK);
    return true;
}

static bool destinations(nmo_arena_t *arena, nmo_object_t *source, nmo_object_t *first,
                         nmo_object_t *second)
{
    nmo_parameterout_state_t *state = source->state;
    const uint32_t count = second ? 2 : 1;
    nmo_ref_t *refs = nmo_arena_alloc(arena, count * sizeof(*refs), _Alignof(nmo_ref_t));
    CHECK(refs);
    refs[0] = nmo_ref_from_id(first->id);
    if (second)
        refs[1] = nmo_ref_from_id(second->id);
    state->destination_ids = refs;
    state->destination_count = count;
    state->has_destinations = 1;
    return true;
}

static bool propagation(nmo_context_t *context, nmo_arena_t *arena)
{
    enum { D, B, C, A, count };
    const nmo_class_id_t classes[] = {NMO_CID_PARAMETEROUT, NMO_CID_PARAMETEROUT,
                                      NMO_CID_PARAMETEROUT, NMO_CID_PARAMETEROUT};
    const uint32_t ids[] = {44, 22, 33, 11};
    nmo_object_t *before[count], *after[count];
    nmo_document_t *base = nmo_document_create(context, NULL);
    nmo_document_t *candidate = nmo_document_create(context, NULL);
    nmo_id_remap_t *planned = nmo_id_remap_create(arena);
    CHECK(base && candidate && planned);
    CHECK(objects(base, classes + 1, ids + 1, count - 1, NULL, before + 1));
    CHECK(objects(candidate, classes, ids, count, planned, after));
    CHECK(!after[D]->file_id && before[A]->id != after[A]->id);

    CHECK(destinations(arena, before[A], before[B], before[C]));
    CHECK(destinations(arena, before[B], before[A], NULL));
    CHECK(destinations(arena, before[C], before[A], NULL));
    CHECK(destinations(arena, after[A], after[B], after[C]));
    CHECK(destinations(arena, after[B], after[A], NULL));
    CHECK(destinations(arena, after[C], after[A], after[D]));
    nmf_report_t report = {0};
    CHECK(nmf_document_report_data_cycles(base, &report) == NMO_OK && report.data_cycle_count);
    /* An added edge leaving the existing component is harmless. */
    CHECK(nmf_document_check_data_cycle_delta(base, candidate, planned, NULL, 0, &report) == NMO_OK);
    CHECK(report.data_cycle_count && !report.detail);

    /* Add an edge inside the old component. A DFS that reports only back
     * edges can still report the same old cycles, missing this new one. */
    CHECK(destinations(arena, after[B], after[A], after[C]));
    CHECK(nmf_document_check_data_cycle_delta(base, candidate, planned, NULL, 0, &report) ==
          NMO_ERR_VALIDATION_FAILED);
    CHECK(report.detail && strstr(report.detail, "new output propagation cycle") &&
          strstr(report.detail, "33 -> 11 -> 22 -> 33") && report.data_cycle_count);
    nmf_report_release(&report);
    nmo_document_release(candidate);
    nmo_document_release(base);
    return true;
}

static bool lazy_read(nmo_context_t *context, nmo_arena_t *arena)
{
    enum { old_output, old_input, input, output, operation, count };
    const nmo_class_id_t classes[] = {NMO_CID_PARAMETEROUT, NMO_CID_PARAMETERIN, NMO_CID_PARAMETERIN,
                                      NMO_CID_PARAMETEROUT, NMO_CID_PARAMETEROPERATION};
    const uint32_t ids[] = {11, 20, 52, 51, 53};
    nmo_object_t *before[count], *after[count];
    nmo_document_t *base = nmo_document_create(context, NULL);
    nmo_document_t *candidate = nmo_document_create(context, NULL);
    nmo_id_remap_t *planned = nmo_id_remap_create(arena);
    CHECK(base && candidate && planned);
    CHECK(objects(base, classes, ids, 3, NULL, before));
    CHECK(objects(candidate, classes, ids, count, planned, after));
    nmo_parameterin_set_source_id(before[old_input]->state, before[old_output]->id);
    nmo_parameterin_state_t *shared = before[input]->state;
    nmo_parameterin_set_source_id(shared, before[old_input]->id);
    shared->is_shared = 1;
    nmo_parameterin_set_source_id(after[old_input]->state, after[old_output]->id);
    nmo_parameterin_state_t *pin = after[input]->state;
    nmo_parameterin_set_source_id(pin, after[old_input]->id);
    pin->is_shared = 1;
    nmo_parameteroperation_set_in1_id(after[operation]->state, after[input]->id);
    nmo_parameteroperation_set_out_id(after[operation]->state, after[output]->id);

    nmf_report_t report = {0};
    CHECK(nmf_document_check_data_cycle_delta(base, candidate, planned, NULL, 0, &report) == NMO_OK);
    nmo_parameterin_set_source_id(after[old_input]->state, after[output]->id);

    nmf_structure_t authored;
    nmf_structure_init(&authored, &(nmf_catalog_t){0}, NULL);
    size_t order = 0;
    int producer = -1, consumer = -1;
    CHECK(nmf_structure_role(&authored, "produced", NMF_ROLE_POUT, "result", -1, -1, -1,
                             &order, &producer, NULL) == NMF_OK);
    CHECK(nmf_structure_role(&authored, "bound", NMF_ROLE_PIN, "input", -1, -1, -1,
                             &order, &consumer, NULL) == NMF_OK);
    authored.roles[producer].id = after[output]->id;
    authored.roles[consumer].id = after[old_input]->id;
    static const char text[] = "\n    link result -> input;\n";
    nmf_source_t source = {"boundary.nmf", text, sizeof(text) - 1};
    nmf_build_site_t site = nmf_structure_site(&authored, &source, (nmf_span_t){5, 26});
    CHECK(nmf_structure_wire(&authored, -1, producer, consumer, site));
    const nmf_structure_t *provenance = &authored;
    CHECK(nmf_document_check_data_cycle_delta(base, candidate, planned, &provenance, 1, &report) ==
          NMO_ERR_VALIDATION_FAILED);
    CHECK(report.detail && strstr(report.detail, "new lazy read cycle") &&
          strstr(report.detail, "20 -> 52 -> 51 -> 20") && report.file_id == 51);
    CHECK(report.path && !strcmp(report.path, "boundary.nmf") && report.line == 2 && report.column == 5);
    nmf_structure_release(&authored);
    nmf_report_release(&report);
    nmo_document_release(candidate);
    nmo_document_release(base);
    return true;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return EXIT_FAILURE;
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    bool passed = context && arena && propagation(context, arena) && lazy_read(context, arena);
    nmo_arena_destroy(arena);
    nmo_context_release(context);
    return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
