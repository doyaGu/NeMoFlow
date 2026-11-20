#include "nemoflow_internal.h"
#include "behavior/nmo_script_model.h"
#include "runtime/nmo_workspace.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_ref.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "core/nmo_arena.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *raw_kind(uint32_t c)
{
    switch (c) {
    case NMO_CID_BEHAVIOR:
        return "behavior";
    case NMO_CID_BEHAVIORIO:
        return "io";
    case NMO_CID_BEHAVIORLINK:
        return "link";
    case NMO_CID_PARAMETEROPERATION:
        return "operation";
    case NMO_CID_PARAMETER:
    case NMO_CID_PARAMETERIN:
    case NMO_CID_PARAMETEROUT:
    case NMO_CID_PARAMETERLOCAL:
        return "parameter";
    default:
        return NULL;
    }
}
static yyjson_mut_val *reference(yyjson_mut_doc *d, nmo_object_repository_t *repo,
                                 const nmo_ref_t *r)
{
    yyjson_mut_val *v = yyjson_mut_obj(d);
    uint32_t id = r->state == NMO_REF_RESOLVED ? flow_file_id(repo, r->id) : r->raw_id;
    if (!v || !yyjson_mut_obj_add_uint(d, v, "state", r->state) ||
        !yyjson_mut_obj_add_uint(d, v, "id", id))
        return NULL;
    return v;
}
static yyjson_mut_val *lane(yyjson_mut_doc *d, nmo_object_repository_t *repo, const nmo_array_t *a)
{
    yyjson_mut_val *v = yyjson_mut_arr(d);
    const nmo_behavior_ref_t *r = a->data;
    if (!v || (a->count && !r))
        return NULL;
    for (size_t i = 0; i < a->count; i++) {
        yyjson_mut_val *entry = yyjson_mut_obj(d);
        if (!entry || !yyjson_mut_obj_add_val(d, entry, "ref", reference(d, repo, &r[i].ref)) ||
            !yyjson_mut_obj_add_val(d, entry, "chunk", flow_chunk(d, r[i].chunk, 0)) ||
            !yyjson_mut_arr_append(v, entry))
            return NULL;
    }
    return v;
}
#define PUT_U(key, x)                                                                              \
    do {                                                                                           \
        if (!yyjson_mut_obj_add_uint(d, v, key, (uint64_t)(x)))                                    \
            return NULL;                                                                           \
    } while (0)
#define PUT_I(key, x)                                                                              \
    do {                                                                                           \
        if (!yyjson_mut_obj_add_sint(d, v, key, (int64_t)(x)))                                     \
            return NULL;                                                                           \
    } while (0)
#define PUT_V(key, x)                                                                              \
    do {                                                                                           \
        if (!yyjson_mut_obj_add_val(d, v, key, (x)))                                               \
            return NULL;                                                                           \
    } while (0)
#define PUT_R(key, x) PUT_V(key, reference(d, repo, &(x)))
static yyjson_mut_val *object_record(yyjson_mut_doc *d, nmo_document_t *document, nmo_object_t *o,
                                     size_t ordinal, nmo_arena_t *arena,
                                     const nmo_id_remap_t *remap, nmo_status_t *status)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    yyjson_mut_val *v = yyjson_mut_obj(d);
    if (!v)
        return NULL;
    PUT_U("schema", 1);
    PUT_U("file_id", o->file_id);
    PUT_U("class_id", o->class_id);
    PUT_U("file_order", ordinal);
    PUT_U("object_flags", o->flags);
    PUT_U("save_flags", o->save_flags);
    PUT_V("raw_name", o->name ? flow_bytes(d, o->name, strlen(o->name)) : yyjson_mut_null(d));
    PUT_V("type_guid", flow_guid(d, o->type_guid));
    PUT_V("original", flow_chunk(d, o->chunk, 0));
    nmo_chunk_t *state_chunk = NULL;
    *status = flow_state_chunk(document, o, arena, remap, &state_chunk);
    if (*status != NMO_OK)
        return NULL;
    PUT_V("saved_state", flow_chunk(d, state_chunk, 0));
    void *state = o->state;
    if (!state) {
        PUT_U("opaque", 1);
        return v;
    }
    switch (o->class_id) {
    case NMO_CID_BEHAVIOR: {
        nmo_behavior_state_t *s = state;
        PUT_U("flags", s->flags);
        PUT_U("runtime_flags", s->runtime_flags);
        PUT_I("priority", s->priority);
        PUT_I("compatible_class", s->compatible_class_id);
        PUT_R("owner", s->owner);
        PUT_U("behavior_type", s->behavior_type);
        PUT_U("behavior_save_flags", s->save_flags);
        PUT_U("has_save_flags", s->has_save_flags);
        PUT_U("legacy_identifiers", s->use_legacy_identifiers);
        PUT_V("prototype", flow_guid(d, s->block_guid));
        PUT_U("version", s->block_version);
        PUT_R("target", s->target_parameter);
        PUT_V("children", lane(d, repo, &s->sub_behaviors));
        PUT_V("links", lane(d, repo, &s->sub_behavior_links));
        PUT_V("operations", lane(d, repo, &s->operations));
        PUT_V("in_parameters", lane(d, repo, &s->in_parameters));
        PUT_V("out_parameters", lane(d, repo, &s->out_parameters));
        PUT_V("local_parameters", lane(d, repo, &s->local_parameters));
        PUT_V("inputs", lane(d, repo, &s->inputs));
        PUT_V("outputs", lane(d, repo, &s->outputs));
        PUT_U("single_activity", s->single_activity_flags);
        PUT_U("has_single_activity", s->has_single_activity);
        PUT_U("has_interface", s->has_interface);
        PUT_V("interface_original", flow_chunk(d, s->interface_chunk, 0));
        break;
    }
    case NMO_CID_BEHAVIORIO: {
        nmo_behaviorio_state_t *s = state;
        PUT_U("io_flags", s->old_flags);
        PUT_U("has_flags", s->has_flags);
        break;
    }
    case NMO_CID_BEHAVIORLINK: {
        nmo_behaviorlink_state_t *s = state;
        PUT_I("current_delay", s->activation_delay);
        PUT_I("initial_delay", s->initial_activation_delay);
        PUT_R("source", s->in_io);
        PUT_R("destination", s->out_io);
        break;
    }
    case NMO_CID_PARAMETERIN: {
        nmo_parameterin_state_t *s = state;
        PUT_V("parameter_type", flow_guid(d, s->type_guid));
        PUT_R("owner", s->owner);
        PUT_R("source", s->source);
        PUT_U("is_shared", s->is_shared);
        PUT_U("disabled", s->is_disabled);
        break;
    }
    case NMO_CID_PARAMETEROPERATION: {
        nmo_parameteroperation_state_t *s = state;
        PUT_V("operation", flow_guid(d, s->operation_guid));
        PUT_R("owner", s->owner);
        PUT_R("in1", s->in1.ref);
        PUT_R("in2", s->in2.ref);
        PUT_R("result", s->out.ref);
        break;
    }
    default: {
        nmo_parameter_state_t *s = state;
        PUT_V("parameter_type", flow_guid(d, s->type_guid));
        PUT_U("storage", s->mode);
        PUT_U("has_state", s->has_state);
        PUT_V("buffer", flow_bytes(d, s->buffer_data.data, s->buffer_data.count));
        PUT_R("object", s->object_ref);
        PUT_V("manager", flow_guid(d, s->manager_guid));
        PUT_U("manager_value", s->manager_value);
        PUT_V("subchunk", flow_chunk(d, s->subchunk, 0));
        if (o->class_id == NMO_CID_PARAMETERLOCAL) {
            nmo_parameterlocal_state_t *local = state;
            PUT_R("owner", local->owner);
            PUT_U("is_setting", local->is_setting);
            PUT_U("is_myself", local->is_myself);
        } else if (o->class_id == NMO_CID_PARAMETEROUT) {
            nmo_parameterout_state_t *output = state;
            PUT_R("owner", output->owner);
            yyjson_mut_val *destinations = yyjson_mut_arr(d);
            if (output->destination_count && !output->destination_ids)
                return NULL;
            for (uint32_t i = 0; i < output->destination_count; i++)
                if (!yyjson_mut_arr_append(destinations,
                                           reference(d, repo, &output->destination_ids[i])))
                    return NULL;
            PUT_V("destinations", destinations);
            PUT_U("has_destinations", output->has_destinations);
        }
        break;
    }
    }
    return v;
}
#undef PUT_U
#undef PUT_I
#undef PUT_V
#undef PUT_R
static bool append_record(yyjson_mut_doc *d, yyjson_mut_val *records, const char *kind,
                          nmo_document_t *document, nmo_object_t *o, size_t ordinal,
                          nmo_arena_t *arena, const nmo_id_remap_t *remap, nmo_status_t *status)
{
    yyjson_mut_val *decl = yyjson_mut_obj(d);
    char symbol[32];
    snprintf(symbol, sizeof(symbol), "o_%u", o->file_id);
    yyjson_mut_val *record = object_record(d, document, o, ordinal, arena, remap, status);
    return decl && record && yyjson_mut_obj_add_strcpy(d, decl, "kind", kind) &&
           yyjson_mut_obj_add_strcpy(d, decl, "symbol", !strcmp(kind, "self") ? "self" : symbol) &&
           yyjson_mut_obj_add_val(d, decl, "data", record) && yyjson_mut_arr_append(records, decl);
}
yyjson_mut_doc *flow_source_build(nmo_workspace_t *workspace, const char *sha,
                                  nmo_flow_report_t *report)
{
    if (!workspace || !sha || strlen(sha) != 64) {
        flow_error(report, NMO_ERR_INVALID_ARGUMENT, "Invalid base SHA-256");
        return NULL;
    }
    for (size_t i = 0; i < 64; i++)
        if (!isxdigit((unsigned char)sha[i])) {
            flow_error(report, NMO_ERR_INVALID_ARGUMENT, "Invalid base SHA-256");
            return NULL;
        }
    nmo_document_t *document = nmo_workspace_get_document(workspace);
    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    /* Match the edit transaction's materialized layout view. Failed layouts
       remain raw and are still represented exactly. */
    if (flow_prepare_interfaces(repo) != NMO_OK)
        return NULL;
    nmo_script_model_t *model = NULL;
    nmo_status_t status = nmo_script_model_build(workspace, &model);
    if (status != NMO_OK)
        return NULL;
    size_t root_count = 0;
    const nmo_object_id_t *root_ids = nmo_script_model_roots(model, &root_count);
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    nmo_arena_t *arena = nmo_arena_create(NULL, 65536);
    nmo_arena_t *map_arena = nmo_arena_create(NULL, 65536);
    nmo_id_remap_t *remap = NULL;
    if (!d || !arena || !map_arena) {
        status = NMO_ERR_NOMEM;
        goto fail;
    }
    if (!root_count) {
        status = NMO_ERR_NOT_SUPPORTED;
        goto fail;
    }
    status = flow_file_remap(document, map_arena, &remap);
    if (status != NMO_OK)
        goto fail;
    yyjson_mut_val *roots = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, roots);
    size_t count = nmo_object_repository_get_count(repo);
    /* Raw records carry explicit native ownership. Non-root records are listed
       once, in file order, under the first root, including foreign parameters.
       The enclosing source block does not transfer their native ownership. */
    for (size_t r = 0; r < root_count; r++) {
        nmo_object_t *o = nmo_object_repository_find_by_id(repo, root_ids[r]);
        const nmo_script_node_t *root_node = nmo_script_model_find_node(model, root_ids[r]);
        if (!o || !o->file_id || !o->state) {
            status = NMO_ERR_NOT_SUPPORTED;
            goto fail;
        }
        yyjson_mut_val *root = yyjson_mut_obj(d), *attrs = yyjson_mut_obj(d),
                       *records = yyjson_mut_arr(d);
        char name[32];
        snprintf(name, sizeof(name), "script_%u", o->file_id);
        if (!root || !attrs || !records ||
            !yyjson_mut_obj_add_uint(d, attrs, "file_id", o->file_id) ||
            !yyjson_mut_obj_add_strcpy(d, attrs, "base_sha256", sha) ||
            !yyjson_mut_obj_add_val(d, root, "attrs", attrs) ||
            !yyjson_mut_obj_add_strcpy(d, root, "name", name) ||
            !yyjson_mut_obj_add_uint(
                d, root, "owner", flow_file_id(repo, root_node ? root_node->owner_object_id : 0)) ||
            !yyjson_mut_obj_add_val(d, root, "records", records) ||
            !yyjson_mut_arr_append(roots, root)) {
            status = NMO_ERR_NOMEM;
            goto fail;
        }
        size_t ordinal = 0;
        while (ordinal < count && nmo_object_repository_get_by_index(repo, ordinal) != o)
            ordinal++;
        if (!append_record(d, records, "self", document, o, ordinal, arena, remap, &status))
            goto fail;
        if (report) {
            report->roots++;
            report->objects++;
        }
        nmo_arena_reset(arena);
        if (r)
            continue;
        for (size_t i = 0; i < count; i++) {
            nmo_object_t *item = nmo_object_repository_get_by_index(repo, i);
            const char *kind = item ? raw_kind(item->class_id) : NULL;
            if (!kind)
                continue;
            bool is_root = false;
            for (size_t j = 0; j < root_count; j++)
                if (item->id == root_ids[j]) {
                    is_root = true;
                    break;
                }
            if (is_root)
                continue;
            if (!append_record(d, records, kind, document, item, i, arena, remap, &status))
                goto fail;
            if (report) {
                report->objects++;
                if (!item->state)
                    report->retained++;
            }
            nmo_arena_reset(arena);
        }
    }
    nmo_arena_destroy(arena);
    nmo_arena_destroy(map_arena);
    nmo_script_model_destroy(model);
    return d;
fail:
    if (status == NMO_OK)
        status = NMO_ERR_NOMEM;
    flow_error(report, status, "E_FLOW_STRUCTURE: cannot export complete Level 0 (status %d)",
               status);
    yyjson_mut_doc_free(d);
    nmo_arena_destroy(arena);
    nmo_arena_destroy(map_arena);
    nmo_script_model_destroy(model);
    return NULL;
}
nmo_status_t nmo_flow_decompile(nmo_workspace_t *workspace, const char *sha, char **out,
                                size_t *size, nmo_flow_report_t *report)
{
    if (!out)
        return NMO_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (size)
        *size = 0;
    if (report)
        memset(report, 0, sizeof(*report));
    yyjson_mut_doc *d = flow_source_build(workspace, sha, report);
    if (!d)
        return nmo_last_error_code() != NMO_OK ? nmo_last_error_code() : NMO_ERR_NOT_SUPPORTED;
    nmo_status_t status = flow_source_print(d, out, size);
    yyjson_mut_doc_free(d);
    return status;
}
static void first_difference(yyjson_mut_val *a, yyjson_mut_val *b, char *path, size_t capacity)
{
    if (yyjson_mut_is_obj(a) && yyjson_mut_is_obj(b)) {
        size_t i, n;
        yyjson_mut_val *key, *v;
        yyjson_mut_obj_foreach(a, i, n, key, v)
        {
            const char *name = yyjson_mut_get_str(key);
            yyjson_mut_val *other = yyjson_mut_obj_get(b, name);
            if (!other || !yyjson_mut_equals(v, other)) {
                size_t used = strlen(path);
                snprintf(path + used, capacity - used, ".%s", name);
                if (other)
                    first_difference(v, other, path, capacity);
                return;
            }
        }
    } else if (yyjson_mut_is_arr(a) && yyjson_mut_is_arr(b)) {
        size_t i, n;
        yyjson_mut_val *v;
        yyjson_mut_arr_foreach(a, i, n, v)
        {
            yyjson_mut_val *other = yyjson_mut_arr_get(b, i);
            if (!other || !yyjson_mut_equals(v, other)) {
                size_t used = strlen(path);
                snprintf(path + used, capacity - used, "[%zu]", i);
                if (other)
                    first_difference(v, other, path, capacity);
                return;
            }
        }
    } else if (yyjson_mut_is_num(a) && yyjson_mut_is_num(b)) {
        size_t used = strlen(path);
        snprintf(path + used, capacity - used, " (%lld != %lld)", (long long)yyjson_mut_get_sint(a),
                 (long long)yyjson_mut_get_sint(b));
    }
}
nmo_status_t flow_complete_plan(nmo_workspace_t *workspace, const char *sha, yyjson_mut_doc *input,
                                flow_plan_t *plan, nmo_flow_report_t *report)
{
    yyjson_mut_doc *expected = flow_source_build(workspace, sha, report);
    if (!expected)
        return NMO_ERR_NOT_SUPPORTED;
    size_t i, n, j, m;
    yyjson_mut_val *root, *decl;
    nmo_object_repository_t *repo =
        nmo_document_get_repository(nmo_workspace_get_document(workspace));
    yyjson_mut_arr_foreach(yyjson_mut_doc_get_root(expected), i, n, root)
    {
        yyjson_mut_val *other_root = yyjson_mut_arr_get(yyjson_mut_doc_get_root(input), i);
        yyjson_mut_arr_foreach(yyjson_mut_obj_get(root, "records"), j, m, decl)
        {
            yyjson_mut_val *original = yyjson_mut_obj_get(decl, "data");
            yyjson_mut_val *other = yyjson_mut_obj_get(
                yyjson_mut_arr_get(yyjson_mut_obj_get(other_root, "records"), j), "data");
            yyjson_mut_val *a = yyjson_mut_obj_get(original, "buffer");
            yyjson_mut_val *b = yyjson_mut_obj_get(other, "buffer");
            if (!a || !b || yyjson_mut_equals(a, b))
                continue;
            uint32_t id = (uint32_t)yyjson_mut_get_uint(yyjson_mut_obj_get(original, "file_id"));
            nmo_object_t *obj = NULL;
            for (size_t k = 0; k < nmo_object_repository_get_count(repo); ++k) {
                nmo_object_t *o = nmo_object_repository_get_by_index(repo, k);
                if (o->file_id == id) {
                    obj = o;
                    break;
                }
            }
            nmo_parameterlocal_state_t *s =
                obj && obj->class_id == NMO_CID_PARAMETERLOCAL ? obj->state : NULL;
            bool is_int =
                s && s->base.type_guid.d1 == 0x5a5716fdu && s->base.type_guid.d2 == 0x44e276d7u;
            bool is_bool =
                s && s->base.type_guid.d1 == 0x1ad52a8eu && s->base.type_guid.d2 == 0x5e741920u;
            const char *bytes = yyjson_mut_get_str(yyjson_mut_obj_get(b, "$bytes"));
            if (plan->kind != FLOW_KEEP || !s || obj->class_id != NMO_CID_PARAMETERLOCAL ||
                (!is_int && !is_bool) || s->is_setting || s->is_myself || !s->base.has_state ||
                s->base.mode != CKPARAM_MODE_BUFFER || s->base.buffer_data.count != 4 || !bytes ||
                strlen(bytes) != 8 || obj->fidelity_canonical) {
                yyjson_mut_doc_free(expected);
                return flow_error(report, NMO_ERR_NOT_SUPPORTED,
                                  "E_FLOW_CAPABILITY: one fixed int/bool Local buffer edit is "
                                  "supported; all other fields assert the base");
            }
            unsigned x[4];
            if (sscanf(bytes, "%2x%2x%2x%2x", &x[0], &x[1], &x[2], &x[3]) != 4) {
                yyjson_mut_doc_free(expected);
                return NMO_ERR_INVALID_ARGUMENT;
            }
            for (size_t k = 0; k < 4; ++k)
                plan->value[k] = (uint8_t)x[k];
            if (is_bool && (x[0] > 1 || x[1] || x[2] || x[3])) {
                yyjson_mut_doc_free(expected);
                return flow_error(report, NMO_ERR_INVALID_ARGUMENT,
                                  "E_FLOW_VALUE: Boolean must be 0 or 1");
            }
            plan->kind = FLOW_VALUE;
            plan->value_file_id = id;
            yyjson_mut_obj_put(other, yyjson_mut_str(input, "buffer"),
                               yyjson_mut_val_mut_copy(input, a));
        }
    }
    bool same =
        yyjson_mut_equals(yyjson_mut_doc_get_root(input), yyjson_mut_doc_get_root(expected));
    char path[160] = "source";
    if (!same)
        first_difference(yyjson_mut_doc_get_root(expected), yyjson_mut_doc_get_root(input), path,
                         sizeof(path));
    yyjson_mut_doc_free(expected);
    if (!same)
        return flow_error(report, NMO_ERR_INVALID_STATE,
                          "E_FLOW_PRECONDITION: mismatch at %s; fields outside the declared delta "
                          "are base assertions",
                          path);
    if (report && plan->kind == FLOW_VALUE) {
        report->changed_objects = 1;
        report->schedule_preserved = false;
        report->schedule_warnings = 1;
        report->schedule_budget_unknown = true;
    }
    return NMO_OK;
}
nmo_status_t nmo_flow_check(nmo_workspace_t *workspace, const char *sha, const char *source,
                            size_t size, nmo_flow_report_t *report)
{
    if (report)
        memset(report, 0, sizeof(*report));
    yyjson_mut_doc *input = flow_source_parse(source, size, report);
    if (!input)
        return nmo_last_error_code() == NMO_ERR_NOT_SUPPORTED ? NMO_ERR_NOT_SUPPORTED
                                                              : NMO_ERR_INVALID_ARGUMENT;
    flow_plan_t plan = {0};
    nmo_status_t status = flow_plan_build(workspace, sha, input, &plan, report);
    flow_plan_dispose(&plan);
    yyjson_mut_doc_free(input);
    return status;
}
