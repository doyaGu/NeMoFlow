/* Read saved data dependencies directly, including operations that the
 * decompiler preserves as raw records. */
#include "internal.h"

#include "../../src/build/dependency_graph.h"
#include "../../src/build/structure.h"
#include "../../src/model/parameter_types.h"
#include "../../src/model/set.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"

#include <stdlib.h>

typedef struct data_parameter {
    nmo_object_id_t id;
    uint32_t file_id;
    const nmo_object_t *object;
} data_parameter_t;

typedef struct data_scan {
    data_parameter_t *parameters;
    nmf_set_t by_id;
    nmf_dependency_graph_t reads, writes;
    nmf_report_t *report;
    size_t capacity;
    bool propagation;
} data_scan_t;

static bool same_parameter(const void *a, const void *b)
{
    return ((const data_parameter_t *)a)->id == ((const data_parameter_t *)b)->id;
}

static const data_parameter_t *parameter(const data_scan_t *scan, nmo_object_id_t id)
{
    const data_parameter_t key = {.id = id};
    return nmf_set_find(&scan->by_id, nmf_hash_u32(id), &key);
}

static bool link_parameters(nmf_dependency_graph_t *graph, const data_scan_t *scan,
                            const data_parameter_t *from, const data_parameter_t *to)
{
    return nmf_dependency_graph_add(graph, from - scan->parameters, to - scan->parameters,
                              (nmf_build_site_t){0});
}

static uint32_t saved_id(const nmo_object_t *obj, const nmo_id_remap_t *map)
{
    if (!map)
        return obj->file_id;
    uint32_t id = 0;
    (void)nmo_id_remap_lookup_id(map, obj->id, &id);
    return id;
}

static bool read_sources(nmf_dependency_graph_t *graph, const data_scan_t *scan,
                         const nmo_object_repository_t *repo, const nmo_id_remap_t *map)
{
    for (size_t i = 0; i < graph->vertices; i++) {
        const data_parameter_t *pin = &scan->parameters[i];
        if (pin->object->class_id != NMO_CID_PARAMETERIN)
            continue;
        const nmo_parameterin_state_t *state = pin->object->state;
        const data_parameter_t *source = parameter(scan, nmo_parameterin_source_id(state));
        /* Locals and ordinary parameters own their values and end the read. */
        if (source && !link_parameters(graph, scan, source, pin))
            return false;
    }
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (!obj || obj->class_id != NMO_CID_PARAMETEROPERATION || !obj->state ||
            (map && !saved_id(obj, map)))
            continue;
        const nmo_parameteroperation_state_t *op = obj->state;
        const data_parameter_t *out = parameter(scan, nmo_parameteroperation_out_id(op));
        if (!out || out->object->class_id != NMO_CID_PARAMETEROUT)
            continue;
        const nmo_object_id_t inputs[] = {nmo_parameteroperation_in1_id(op),
                                          nmo_parameteroperation_in2_id(op)};
        for (size_t j = 0; j < sizeof(inputs) / sizeof(*inputs); j++) {
            const data_parameter_t *in = parameter(scan, inputs[j]);
            if (!in || in->object->class_id != NMO_CID_PARAMETERIN)
                continue;
            const nmo_parameterin_state_t *pin = in->object->state;
            const nmf_guid_t type = {pin->type_guid.d1, pin->type_guid.d2};
            if (!nmf_guid_equal(type, NMF_GUID_NONE) && !link_parameters(graph, scan, in, out))
                return false;
        }
    }
    return true;
}

static bool read_destinations(nmf_dependency_graph_t *graph, const data_scan_t *scan)
{
    for (size_t i = 0; i < graph->vertices; i++) {
        const data_parameter_t *from = &scan->parameters[i];
        if (from->object->class_id != NMO_CID_PARAMETEROUT)
            continue;
        const nmo_parameterout_state_t *state = from->object->state;
        for (uint32_t j = 0; j < state->destination_count; j++) {
            const data_parameter_t *to = parameter(scan, nmo_parameterout_destination_id(state, j));
            if (to && to->object->class_id == NMO_CID_PARAMETEROUT &&
                !link_parameters(graph, scan, from, to))
                return false;
        }
    }
    return true;
}

static nmf_status_t scan_document(data_scan_t *scan, nmo_document_t *doc,
                                  const nmo_id_remap_t *map)
{
    if (!doc)
        return NMF_OK;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const size_t objects = nmo_object_repository_get_count(repo);
    if (!objects)
        return NMF_OK;
    scan->by_id.same = same_parameter;
    scan->parameters = calloc(objects, sizeof(*scan->parameters));
    if (!scan->parameters)
        return NMF_OUT_OF_MEMORY;

    for (size_t i = 0; i < objects; i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (!obj || !obj->state || (obj->class_id != NMO_CID_PARAMETERIN &&
                                    obj->class_id != NMO_CID_PARAMETEROUT))
            continue;
        uint32_t id = saved_id(obj, map);
        if (!id)
            continue;
        data_parameter_t *p = &scan->parameters[scan->reads.vertices++];
        *p = (data_parameter_t){obj->id, id, obj};
        if (!nmf_set_add(&scan->by_id, nmf_hash_u32(obj->id), p))
            return NMF_OUT_OF_MEMORY;
    }
    scan->writes.vertices = scan->reads.vertices;
    if (!read_sources(&scan->reads, scan, repo, map) || !read_destinations(&scan->writes, scan))
        return NMF_OUT_OF_MEMORY;
    return NMF_OK;
}

static void release_scan(data_scan_t *scan)
{
    nmf_dependency_graph_release(&scan->writes);
    nmf_dependency_graph_release(&scan->reads);
    nmf_set_release(&scan->by_id);
    free(scan->parameters);
}

static nmf_status_t report_cycle(void *user, const size_t *path, size_t count,
                                 const nmf_dependency_edge_t *closing)
{
    (void)closing;
    data_scan_t *scan = user;
    nmf_report_t *r = scan->report;
    if (r->data_cycle_count == scan->capacity) {
        if (scan->capacity > SIZE_MAX / 2 / sizeof(*r->data_cycles))
            return NMF_OUT_OF_MEMORY;
        size_t capacity = scan->capacity ? scan->capacity * 2 : 4;
        nmf_data_cycle_warning_t *cycles = realloc(r->data_cycles, capacity * sizeof(*cycles));
        if (!cycles)
            return NMF_OUT_OF_MEMORY;
        r->data_cycles = cycles;
        scan->capacity = capacity;
    }
    uint32_t *ids = calloc(count + 1, sizeof(*ids));
    if (!ids)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < count; i++)
        ids[i] = scan->parameters[path[i]].file_id;
    ids[count] = ids[0];
    r->data_cycles[r->data_cycle_count++] = (nmf_data_cycle_warning_t){ids, count + 1,
                                                                      scan->propagation};
    return NMF_OK;
}

nmo_status_t nmf_document_report_data_cycles(nmo_document_t *doc, nmf_report_t *r)
{
    if (!r)
        return NMO_OK;
    nmf_report_clear_data_cycles(r);
    data_scan_t scan = {.report = r};
    nmf_status_t status = scan_document(&scan, doc, NULL);
    if (status == NMF_OK)
        status = nmf_dependency_graph_cycles(&scan.reads, report_cycle, &scan);
    scan.propagation = true;
    if (status == NMF_OK)
        status = nmf_dependency_graph_cycles(&scan.writes, report_cycle, &scan);
    release_scan(&scan);
    return nmf_core_status(NULL, status, NULL);
}

static uint32_t parameter_file_id(const void *vertices, size_t index)
{
    return ((const data_parameter_t *)vertices)[index].file_id;
}

typedef struct data_delta {
    const data_scan_t *after;
    const nmf_structure_t *const *structures;
    size_t structure_count;
    nmf_report_t *report;
    bool propagation;
} data_delta_t;

static void locate_cycle(const data_delta_t *delta, const nmf_dependency_edge_t *edge,
                          nmf_diagnostic_t *d)
{
    nmf_object_t from = delta->after->parameters[edge->from].id;
    nmf_object_t to = delta->after->parameters[edge->to].id;
    for (size_t i = 0; i < delta->structure_count && !d->line; i++) {
        const nmf_structure_t *s = delta->structures[i];
        for (size_t j = 0; j < s->wire_count && !d->line; j++) {
            const nmf_wire_t *w = &s->wires[j];
            if (s->roles[w->from].id == from && s->roles[w->to].id == to)
                nmf_structure_locate(s, d, w->site);
        }
    }
    for (size_t i = 0; i < delta->structure_count && !d->line; i++) {
        const nmf_structure_t *s = delta->structures[i];
        for (size_t j = 0; j < s->count && !d->line; j++) {
            const nmf_role_t *r = &s->roles[j];
            if (r->present && (r->id == from || r->id == to))
                nmf_structure_locate(s, d, r->site);
        }
    }
}

static nmf_status_t reject_cycle(void *user, const size_t *path, size_t count,
                                 const nmf_dependency_edge_t *closing)
{
    const data_delta_t *delta = user;
    const data_parameter_t *parameters = delta->after->parameters;
    nmf_diagnostic_t d = {0};
    nmf_buffer_t text = {0};
    const char *kind = delta->propagation ? "output propagation" : "lazy read";
    for (size_t i = 0; i < count; i++)
        nmf_printf(&text, "%u -> ", parameters[path[i]].file_id);
    nmf_printf(&text, "%u", parameters[path[0]].file_id);
    const char *ids = text.failed ? NULL : text.data;
    nmf_core_error(&d, NMF_INVALID_SOURCE, "E_FLOW_DATA_CYCLE: new %s cycle%s%s%s", kind,
                   ids ? " (file IDs " : "", ids ? ids : "", ids ? ")" : "");
    free(text.data);
    locate_cycle(delta, closing, &d);
    if (delta->report)
        delta->report->file_id = parameters[closing->from].file_id;
    (void)nmf_core_status(delta->report, NMF_INVALID_SOURCE, &d);
    return NMF_INVALID_SOURCE;
}

nmo_status_t nmf_document_check_data_cycle_delta(nmo_document_t *before, nmo_document_t *after,
                                                 const nmo_id_remap_t *map,
                                                 const nmf_structure_t *const *structures,
                                                 size_t structure_count, nmf_report_t *r)
{
    data_scan_t old = {0}, next = {0};
    nmf_status_t status = scan_document(&old, before, NULL);
    if (status == NMF_OK)
        status = scan_document(&next, after, map);
    data_delta_t delta = {&next, structures, structure_count, r, false};
    if (status == NMF_OK)
        status = nmf_dependency_graph_cycle_delta(&old.reads, old.parameters, &next.reads,
                                                  next.parameters, parameter_file_id, NULL, reject_cycle, &delta);
    delta.propagation = true;
    if (status == NMF_OK)
        status = nmf_dependency_graph_cycle_delta(&old.writes, old.parameters, &next.writes,
                                                  next.parameters, parameter_file_id, NULL, reject_cycle, &delta);
    release_scan(&next);
    release_scan(&old);
    return nmf_core_status(NULL, status, NULL);
}
