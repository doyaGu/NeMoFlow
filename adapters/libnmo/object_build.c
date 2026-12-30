/* A new document owns all objects until the verified file is published.
 * Create identities first, then link them. No reference is resolved by
 * display name, and no runtime ID is serialized as a file ID. */
#include "internal.h"
#include "structure.h"
#include "src/documents/objects.h"
#include "src/model/number.h"
#include "object/nmo_object_edit.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "object/nmo_scene_edit.h"
#include "object/nmo_asset_edit.h"
#include "object/nmo_entity_edit.h"
#include "object/nmo_context.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/builtin/nmo_camera_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/builtin/nmo_level_schemas.h"
#include "format/nmo_obj_parser.h"
#include "format/nmo_chunk_api.h"
#include "object/nmo_serialize_context.h"
#include "object/nmo_statesave_ids.h"
#include "document/nmo_document_edit.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef nmf_ast_value_t value_t;
typedef struct creation {
    const nmf_ast_t *tree;
    nmo_document_edit_t *edit;
    const nmo_object_repository_t *repo;
    nmo_arena_t *arena;
    nmo_object_id_t *ids;
    const nmo_id_remap_t *saved_ids;
    nmf_structure_t **graphs;
    const value_t *settings;
    unsigned char *resolved;
} creation_t;

#define field nmf_ast_record_field
static nmo_object_id_t resolve(const creation_t *c, const value_t *ref)
{
    if (!ref || ref->kind == NMF_VALUE_NONE)
        return 0;
    size_t i = nmf_doc_index(c->tree, ref->as.text);
    return i == SIZE_MAX ? 0 : c->ids[i];
}

static float number(const value_t *body, const char *key, float fallback)
{
    const value_t *v = field(body, key);
    return v ? (float)nmf_doc_number(v) : fallback;
}

static unsigned char hex(char c)
{
    return (unsigned char)(c <= '9' ? c - '0' : c - 'a' + 10);
}

static const void *bytes(creation_t *c, const value_t *v)
{
    size_t n = v->as.text.size / 2;
    unsigned char *data = nmo_arena_alloc(c->arena, n + 1, 1);
    if (data)
        for (size_t i = 0; i < n; ++i)
            data[i] = (unsigned char)((hex(v->as.text.data[2*i]) << 4) | hex(v->as.text.data[2*i + 1]));
    return data;
}

static nmo_status_t checked_chunk(creation_t *c, const void *payload, size_t length, nmo_chunk_t **out)
{
    if (!payload) return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmo_chunk_deserialize(payload,length,c->arena,out));
    if (!*out) return NMO_ERR_INVALID_FORMAT;
    void *encoded = NULL;
    size_t size = 0;
    NMO_RETURN_IF_ERROR(nmo_chunk_serialize(*out,&encoded,&size,c->arena));
    if (size != length || memcmp(encoded,payload,size)) return NMO_ERR_INVALID_FORMAT;
    return NMO_OK;
}

static nmo_status_t raw_chunk(creation_t *c, const value_t *v, nmo_chunk_t **out)
{
    return checked_chunk(c, bytes(c,v), v->as.text.size/2, out);
}

static bool read_color(const value_t *body, const char *key, float out[4])
{
    const value_t *v = field(body, key);
    if (!v) return false;
    for (size_t i = 0; i < 4; ++i)
        out[i] = (float)nmf_doc_number(v->as.array.items[i]);
    return true;
}

static nmo_status_t assets(creation_t *c, unsigned type, nmo_object_id_t id, const value_t *body)
{
    nmo_document_edit_t *e = c->edit;
    if (type == NMF_DOC_TEXTURE) {
        const value_t *file = field(body, "file"), *rgba = field(body, "rgba");
        if (file)
            return nmo_asset_edit_set_texture_external(e, id, file->as.text.data);
        if (rgba) {
            const void *data = bytes(c, rgba);
            if (!data) return NMO_ERR_NOMEM;
            return nmo_asset_edit_set_texture_rgba(e, id, data, (uint32_t)field(body, "width")->as.unsigned_integer,
                                                    (uint32_t)field(body, "height")->as.unsigned_integer);
        }
    } else if (type == NMF_DOC_MATERIAL) {
        const value_t *slots = field(body, "textures");
        nmo_asset_material_channels_t channels = {0};
        if (read_color(body, "diffuse", channels.diffuse)) {
            const float *f = channels.diffuse;
            NMO_RETURN_IF_ERROR(nmo_asset_edit_set_material_color(e, id, f[0], f[1], f[2], f[3]));
        }
        channels.has_ambient = read_color(body, "ambient", channels.ambient);
        channels.has_specular = read_color(body, "specular", channels.specular);
        channels.has_emissive = read_color(body, "emissive", channels.emissive);
        channels.has_specular_power = field(body, "specular_power") != NULL;
        channels.specular_power = number(body, "specular_power", 0);
        if (channels.has_ambient || channels.has_specular || channels.has_emissive || channels.has_specular_power)
            NMO_RETURN_IF_ERROR(nmo_asset_edit_set_material_channels(e, id, &channels));
        nmo_asset_material_render_flags_t flags = {0};
        bool render = false;
        const value_t *v;
        if ((v = field(body, "texture_blend"))) {
            render = flags.has_texture_blend = true;
            flags.texture_blend = v->as.unsigned_integer;
        }
        if ((v = field(body, "min_filter"))) {
            render = flags.has_min_filter = true;
            flags.min_filter = v->as.unsigned_integer;
        }
        if ((v = field(body, "mag_filter"))) {
            render = flags.has_mag_filter = true;
            flags.mag_filter = v->as.unsigned_integer;
        }
        if ((v = field(body, "source_blend"))) {
            render = flags.has_source_blend = true;
            flags.source_blend = v->as.unsigned_integer;
        }
        if ((v = field(body, "destination_blend"))) {
            render = flags.has_destination_blend = true;
            flags.destination_blend = v->as.unsigned_integer;
        }
        if ((v = field(body, "wrap"))) {
            render = flags.has_wrap = true;
            flags.wrap = v->as.unsigned_integer;
        }
        if ((v = field(body, "alpha_func"))) {
            render = flags.has_alpha_func = true;
            flags.alpha_func = v->as.unsigned_integer;
        }
        if ((v = field(body, "alpha_ref"))) {
            render = flags.has_alpha_ref = true;
            flags.alpha_ref = v->as.unsigned_integer;
        }
        if ((v = field(body, "two_sided"))) {
            render = flags.has_two_sided = true;
            flags.two_sided = v->as.boolean;
        }
        if ((v = field(body, "z_write"))) {
            render = flags.has_z_write = true;
            flags.z_write = v->as.boolean;
        }
        if (render)
            NMO_RETURN_IF_ERROR(nmo_asset_edit_set_material_render_flags(e, id, &flags));
        nmo_object_id_t texture = resolve(c, field(body, "texture"));
        if (texture)
            NMO_RETURN_IF_ERROR(nmo_asset_edit_bind_material_texture(e, id, texture, 0));
        for (size_t i = 0; slots && i < slots->as.array.count; ++i) {
            texture = resolve(c, slots->as.array.items[i]);
            if (texture)
                NMO_RETURN_IF_ERROR(nmo_asset_edit_bind_material_texture(e, id, texture, (uint32_t)i));
        }
    } else if (type == NMF_DOC_MESH) {
        nmo_object_id_t material = resolve(c, field(body, "material"));
        if (field(body, "primitive"))
            return nmo_asset_edit_set_primitive_mesh(e, id, NMO_PRIMITIVE_CUBE, material);
        const value_t *obj = field(body, "obj");
        if (obj) {
            nmo_obj_data_t data = {0};
            NMO_RETURN_IF_ERROR(nmo_obj_parse(c->arena, obj->as.text.data, obj->as.text.size, &data));
            nmo_asset_mesh_import_options_t opts = {.default_material_id = material};
            return nmo_asset_edit_set_obj_mesh(e, id, &data, &opts);
        }
    }
    return NMO_OK;
}

static nmo_guid_t guid(const value_t *v)
{
    nmf_guid_t id;
    return nmf_ast_guid(v,&id) ? NMO_GUID(id.d1,id.d2) : NMO_GUID_NULL;
}

static nmo_status_t parameter(creation_t *c, nmo_object_id_t id, const value_t *body)
{
    const value_t *value = field(body,"value"), *data = field(body,"data"), *ref = field(body,"reference");
    const nmo_object_t *o = nmo_object_repository_find_by_id(c->repo,id);
    const nmo_parameter_state_t *state = o ? o->state : NULL;
    if (!state || (state->mode == CKPARAM_MODE_OBJECT ? value || data : ref != NULL))
        return NMO_ERR_INVALID_ARGUMENT;
    if (value) return nmo_object_edit_set_parameter_value(c->edit,id,value->as.text.data);
    if (data) {
        const void *p = bytes(c,data);
        return p ? nmo_object_edit_set_parameter_bytes(c->edit,id,p,data->as.text.size/2) : NMO_ERR_NOMEM;
    }
    if (ref) {
        char text[32];
        snprintf(text,sizeof(text),"%u",(unsigned)resolve(c,ref));
        return nmo_object_edit_set_parameter_value(c->edit,id,text);
    }
    return NMO_OK;
}

static nmo_status_t table(creation_t *c, nmo_object_id_t id, const value_t *body)
{
    const value_t *cols = field(body, "columns"), *rows = field(body, "rows");
    for (size_t i = 0; cols && i < cols->as.array.count; ++i) {
        const value_t *column = cols->as.array.items[i];
        const char *name = field(column, "name")->as.text.data;
        const char *type = nmf_doc_word(field(column, "type"));
        uint32_t kind = !strcmp(type, "int") ? CKARRAYTYPE_INT : !strcmp(type, "float") ? CKARRAYTYPE_FLOAT :
                        !strcmp(type, "str") ? CKARRAYTYPE_STRING :
                        !strcmp(type, "Parameter") ? CKARRAYTYPE_PARAMETER : CKARRAYTYPE_OBJECT;
        NMO_RETURN_IF_ERROR(nmo_object_edit_add_dataarray_column(c->edit, id, name, kind, guid(field(column,"guid"))));
    }
    for (size_t i = 0; rows && i < rows->as.array.count; ++i) {
        uint32_t row;
        NMO_RETURN_IF_ERROR(nmo_object_edit_add_dataarray_row(c->edit, id, &row));
        for (size_t j = 0; j < cols->as.array.count; ++j) {
            const value_t *v = rows->as.array.items[i]->as.array.items[j];
            char buf[64];
            const char *text = buf;
            if (v->kind == NMF_VALUE_STRING)
                text = v->as.text.data;
            else if (v->kind == NMF_VALUE_REF || v->kind == NMF_VALUE_NONE)
                nmf_snprintf_c(buf, sizeof(buf), "%u", (unsigned)resolve(c, v));
            else
                nmf_snprintf_c(buf, sizeof(buf), "%.17g", nmf_doc_number(v));
            NMO_RETURN_IF_ERROR(nmo_object_edit_set_dataarray_cell(c->edit, id, row, (uint32_t)j, text));
        }
    }
    return NMO_OK;
}

/* Parent transforms are ready before a local position is composed with
 * them. Walk the chain without using the C call stack. */
static nmo_status_t entity(creation_t *c, size_t i, size_t *chain)
{
    size_t count = 0;
    while (!c->resolved[i]) {
        if (count >= c->tree->root_count) return NMO_ERR_INVALID_ARGUMENT;
        chain[count++] = i;
        const value_t *parent = field(c->tree->roots[i]->as.object.fields, "parent");
        if (!parent || parent->kind == NMF_VALUE_NONE) break;
        i = nmf_doc_index(c->tree, parent->as.text);
        if (i == SIZE_MAX) return NMO_ERR_NOT_FOUND;
    }
    while (count) {
        i = chain[--count];
        const value_t *body = c->tree->roots[i]->as.object.fields;
        nmo_object_id_t id = c->ids[i], parent = resolve(c, field(body, "parent"));
        const value_t *pos = field(body, "local_position"), *world = field(body, "world_matrix");
        float matrix[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        if (parent) {
            NMO_RETURN_IF_ERROR(nmo_entity_edit_set_parent(c->edit, id, parent));
            const nmo_object_t *p = nmo_object_repository_find_by_id(c->repo, parent);
            if (!p || !p->state) return NMO_ERR_NOT_FOUND;
            const nmo_3dentity_state_t *state = p->state;
            memcpy(matrix, state->world_matrix, sizeof(matrix));
        }
        if (world)
            for (size_t k = 0; k < 16; ++k) matrix[k] = (float)nmf_doc_number(world->as.array.items[k]);
        if (pos)
            for (size_t axis = 0; axis < 3; ++axis)
                for (size_t k = 0; k < 3; ++k)
                    matrix[12 + axis] += matrix[4*k + axis] * (float)nmf_doc_number(pos->as.array.items[k]);
        for (size_t k = 0; k < 16; ++k)
            if (!isfinite(matrix[k])) return NMO_ERR_INVALID_ARGUMENT;
        NMO_RETURN_IF_ERROR(nmo_entity_edit_set_world_matrix(c->edit, id, matrix));
        const value_t *visible = field(body, "visible");
        if (visible)
            NMO_RETURN_IF_ERROR(nmo_entity_edit_set_visible(c->edit, id, visible->as.boolean));
        nmo_object_id_t mesh = resolve(c, field(body, "mesh"));
        if (mesh)
            NMO_RETURN_IF_ERROR(nmo_asset_edit_bind_entity_mesh(c->edit, id, mesh));
        unsigned type = c->tree->roots[i]->as.object.class_id;
        nmo_object_id_t target = resolve(c, field(body, "target"));
        if (nmf_doc_derives(type, NMF_DOC_CAMERA)) {
            nmo_entity_camera_settings_t camera = {
                .fov = number(body, "fov", 60) * 0.01745329251994329577f,
                .near_plane = number(body, "near_plane", 0.1f),
                .far_plane = number(body, "far_plane", 1000)};
            if (camera.near_plane >= camera.far_plane) return NMO_ERR_INVALID_ARGUMENT;
            NMO_RETURN_IF_ERROR(nmo_entity_edit_set_camera_settings(c->edit, id, &camera));
            if (target)
                NMO_RETURN_IF_ERROR(nmo_entity_edit_set_camera_target(c->edit, id, target));
        } else if (nmf_doc_derives(type, NMF_DOC_LIGHT)) {
            if (field(body,"kind") || field(body,"range") || field(body,"diffuse")) {
                const char *kind = nmf_doc_word(field(body, "kind"));
                nmo_entity_light_settings_t light = {
                    .diffuse = {1,1,1,1}, .range = number(body, "range", 100),
                    .type = !strcmp(kind, "spot") ? VX_LIGHTSPOT :
                            !strcmp(kind, "directional") ? VX_LIGHTDIREC : VX_LIGHTPOINT};
                read_color(body,"diffuse",light.diffuse);
                NMO_RETURN_IF_ERROR(nmo_entity_edit_set_light_settings(c->edit, id, &light));
            }
            if (target)
                NMO_RETURN_IF_ERROR(nmo_entity_edit_set_light_target(c->edit, id, target));
        }
        c->resolved[i] = 1;
    }
    return NMO_OK;
}

static nmo_status_t scene(creation_t *c, nmo_object_id_t id, const value_t *body)
{
    const value_t *members = field(body, "members");
    for (size_t i = 0; members && i < members->as.array.count; ++i) {
        const value_t *m = members->as.array.items[i];
        const char *start = nmf_doc_word(field(m, "startup"));
        const value_t *active = field(m, "active"), *reset = field(m, "reset");
        uint32_t flags = active && active->as.boolean ? NMO_SCENE_MEMBERSHIP_ACTIVE : 0;
        if (!strcmp(start, "activate")) flags |= NMO_SCENE_MEMBERSHIP_START_ACTIVE;
        NMO_RETURN_IF_ERROR(nmo_scene_edit_add_object(c->edit, id, resolve(c, field(m, "object")), flags));
        /* This descriptor was just appended in the same edit. Its rollback
         * removes the whole descriptor. Never change other scenes' flags. */
        nmo_scene_state_t *state = nmo_object_repository_find_by_id(c->repo, id)->state;
        nmo_scene_object_desc_t *descs = state->object_descs.data;
        nmo_scene_object_desc_t *desc = &descs[state->object_descs.count - 1];
        if (!strcmp(start, "deactivate")) desc->flags |= CK_SCENEOBJECT_START_DEACTIVATE;
        if (!strcmp(start, "leave")) desc->flags |= CK_SCENEOBJECT_START_LEAVE;
        if (reset && reset->as.boolean) desc->flags |= CK_SCENEOBJECT_START_RESET;
        const value_t *chunk_value = field(m,"initial_condition"), *reserved = field(m,"reserved");
        if (chunk_value) {
            NMO_RETURN_IF_ERROR(raw_chunk(c,chunk_value,&desc->initial_value));
            desc->initial_value->chunk_options |= NMO_CHUNK_OPTION_FILE_KEPT;
        }
        if (reserved) {
            NMO_RETURN_IF_ERROR(raw_chunk(c,reserved,&desc->reserved));
            desc->reserved->chunk_options |= NMO_CHUNK_OPTION_FILE_KEPT;
        }
        const value_t *initial = field(m, "initial_position");
        if (initial) {
            /* Each descriptor owns a separate non-file state chunk. The
             * entity and the other scenes retain their original matrices. */
            nmo_arena_t *arena = c->arena;
            nmo_chunk_t *chunk = nmo_chunk_create(arena);
            if (!chunk) return NMO_ERR_NOMEM;
            chunk->class_id = chunk->chunk_class_id = NMF_DOC_ENTITY;
            chunk->data_version = NMO_CHUNK_DATA_VERSION_CURRENT;
            const nmo_object_t *object = nmo_object_repository_find_by_id(c->repo, nmo_ref_runtime_id(&desc->ref));
            if (!object || !object->state) return NMO_ERR_INVALID_STATE;
            nmo_3dentity_state_t value = *(const nmo_3dentity_state_t *)object->state;
            for (size_t k = 0; k < 3; ++k)
                value.world_matrix[12+k] = (float)nmf_doc_number(initial->as.array.items[k]);
            nmo_serialize_context_t context = nmo_serialize_context_create_nonfile(
                arena, (void *)c->repo, CK_STATESAVE_3DENTITYMATRIX);
            NMO_RETURN_IF_ERROR(nmo_chunk_start_write(chunk));
            NMO_RETURN_IF_ERROR(nmo_3dentity_serialize(&value, chunk, NULL, &context));
            nmo_chunk_close(chunk);
            /* The retained child header is written as a file sub-chunk. */
            chunk->chunk_options |= NMO_CHUNK_OPTION_FILE | NMO_CHUNK_OPTION_FILE_KEPT;
            desc->initial_value = chunk;
        }
    }
    nmo_object_id_t camera = resolve(c, field(body, "camera"));
    return camera ? nmo_scene_edit_set_active_camera(c->edit, id, camera) : NMO_OK;
}

static nmo_status_t level(creation_t *c, nmo_object_id_t id, const value_t *body)
{
    const value_t *scenes = field(body, "scenes");
    nmo_object_id_t initial = resolve(c, field(body, "scene"));
    nmo_level_state_t *state = nmo_object_repository_find_by_id(c->repo, id)->state;
    if (!state) return NMO_ERR_INVALID_STATE;
    size_t count = scenes ? scenes->as.array.count : initial != 0;
    if (count) {
        /* The level reads the list when the document is saved, after the
           edit's own memory is gone, so it lives in the creation's storage. */
        nmo_ref_t *ids = nmo_arena_alloc(c->arena, count * sizeof(*ids), _Alignof(nmo_ref_t));
        if (!ids) return NMO_ERR_NOMEM;
        bool found = !initial;
        for (size_t i = 0; i < count; ++i) {
            nmo_object_id_t member = scenes ? resolve(c, scenes->as.array.items[i]) : initial;
            nmo_scene_state_t *s = nmo_object_repository_find_by_id(c->repo, member)->state;
            if (!s || nmo_ref_runtime_id(&s->level)) return NMO_ERR_INVALID_ARGUMENT;
            s->level = nmo_ref_from_id(id);
            ids[i] = nmo_ref_from_id(member);
            found |= member == initial;
        }
        if (!found) return NMO_ERR_INVALID_ARGUMENT;
        state->scene_ids = (nmo_array_t){.count = count, .capacity = count, .data = ids,
                                         .element_size = sizeof(*ids)};
        state->current_scene = initial ? nmo_ref_from_id(initial) : ids[0];
        nmo_document_edit_mark(c->edit, NMO_DOCUMENT_EDIT_REFERENCES | NMO_DOCUMENT_EDIT_OBJECT_STATE);
    }
    /* current_scene is a reference. level_scene would embed a distinct scene. */
    return NMO_OK;
}

static nmo_status_t populate(creation_t *c, nmo_script_edit_tx_t *tx,
                             const nmf_libraries_t *libraries, nmf_report_t *report)
{
    size_t n = c->tree->root_count;
    size_t *chain = nmo_arena_alloc(c->arena, n * sizeof(*chain), _Alignof(size_t));
    if (!chain) return NMO_ERR_NOMEM;
    for (size_t i = 0; i < n; ++i) {
        const nmf_ast_root_t *r = c->tree->roots[i];
        if (r->kind == NMF_ROOT_DOCUMENT) {
            c->settings = r->as.object.fields;
        } else if (r->kind == NMF_ROOT_OBJECT) {
            const value_t *name = field(r->as.object.fields, "name");
            nmo_object_create_desc_t desc = {r->as.object.class_id, name ? name->as.text.data : r->site ? r->site->spelling.data : r->name.text.data,
                                             NMO_GUID_NULL};
            nmo_status_t st = desc.class_id == NMF_DOC_PARAMETER
                ? nmo_object_edit_create_parameter(c->edit,desc.name,guid(field(r->as.object.fields,"guid")),&c->ids[i])
                : nmo_object_edit_create(c->edit, &desc, &c->ids[i]);
            const value_t *payload = field(r->as.object.fields,"chunk");
            if (st == NMO_OK && nmf_plugin_class(desc.class_id) && payload) {
                nmo_object_t *o = nmo_object_repository_find_by_id(c->repo,c->ids[i]);
                if (!o || o->state || o->chunk) return NMO_ERR_NOT_SUPPORTED;
                st = raw_chunk(c,payload,&o->chunk);
                if (st == NMO_OK && o->chunk->chunk_class_id != (uint8_t)desc.class_id)
                    st = NMO_ERR_INVALID_FORMAT;
            }
            if (st != NMO_OK)
                return nmf_error(report, st, "E_FLOW_OBJECT: cannot create %s '%s': %s",
                                 r->as.object.type.name.text.data, r->name.text.data, nmo_error_string(st));
        }
    }
    for (size_t i = 0; i < n; ++i) {
        const nmf_ast_root_t *r = c->tree->roots[i];
        if (r->kind != NMF_ROOT_SCRIPT) continue;
        nmf_plan_t plan = {0};
        nmo_status_t status = nmf_structure_create_script(tx, r, libraries, &plan, report);
        c->graphs[i] = plan.structure;
        if (status != NMO_OK) return status;
        c->ids[i] = plan.structure->roles[plan.structure->root].id;
        nmf_text_t name = r->as.script.owner_symbol.text;
        if (name.size)
            NMO_RETURN_IF_ERROR(nmo_object_edit_bind_script(c->edit, c->ids[nmf_doc_index(c->tree, name)], c->ids[i]));
    }
    /* Establish shared resources before entities, scenes before levels. */
    for (unsigned pass = 0; pass < 5; ++pass) {
        for (size_t i = 0; i < n; ++i) {
            const nmf_ast_root_t *r = c->tree->roots[i];
            if (r->kind != NMF_ROOT_OBJECT) continue;
            unsigned type = r->as.object.class_id;
            const value_t *body = r->as.object.fields;
            nmo_object_id_t id = c->ids[i];
            nmo_status_t status = NMO_OK;
            if (pass == 0 && type == NMF_DOC_TEXTURE)
                status = assets(c, type, id, body);
            if (pass == 1 && (type == NMF_DOC_MATERIAL || type == NMF_DOC_MESH))
                status = assets(c, type, id, body);
            if (pass == 2 && nmf_doc_derives(type, NMF_DOC_ENTITY))
                status = entity(c, i, chain);
            if (pass == 1 && type == NMF_DOC_PARAMETER)
                status = parameter(c,id,body);
            if (pass == 2 && type == NMF_DOC_ARRAY)
                status = table(c, id, body);
            if (pass == 2 && type == NMF_DOC_GROUP) {
                const value_t *members = field(body, "members");
                for (size_t j = 0; members && j < members->as.array.count && status == NMO_OK; ++j)
                    status = nmo_object_edit_add_group_member(c->edit, id, resolve(c, members->as.array.items[j]));
            }
            if (pass == 3 && type == NMF_DOC_SCENE)
                status = scene(c, id, body);
            if (pass == 4 && type == NMF_DOC_LEVEL)
                status = level(c, id, body);
            if (status != NMO_OK)
                return nmf_error(report, status, "E_FLOW_OBJECT: cannot populate %s '%s': %s",
                                 r->as.object.type.name.text.data, r->name.text.data, nmo_error_string(status));
        }
    }
    const value_t *files = field(c->settings, "files");
    for (size_t i = 0; files && i < files->as.array.count; ++i) {
        const value_t *v = files->as.array.items[i], *data = field(v, "data");
        const void *payload = bytes(c, data);
        if (!payload) return NMO_ERR_NOMEM;
        NMO_RETURN_IF_ERROR(nmo_document_edit_add_included_file(c->edit, field(v, "name")->as.text.data,
                                      payload, (uint32_t)(data->as.text.size / 2), NULL));
    }
    return NMO_OK;
}

static uint32_t plugin_file_id(const void *context, nmf_text_t name)
{
    const creation_t *c = context;
    size_t i = nmf_doc_index(c->tree, name);
    nmo_object_id_t id = 0;
    return i != SIZE_MAX && nmo_id_remap_lookup_id(c->saved_ids, c->ids[i], &id) == NMO_OK ? id : 0;
}

/* libnmo reuses opaque chunks verbatim. Resolve references only once the
 * final save plan includes forward declarations and all script records. */
static nmo_status_t bind_plugin_sections(creation_t *c, nmf_report_t *report)
{
    for (size_t i = 0; i < c->tree->root_count; ++i) {
        const nmf_ast_root_t *r = c->tree->roots[i];
        if (r->kind != NMF_ROOT_OBJECT || !nmf_plugin_class(r->as.object.class_id)) continue;
        const value_t *sections = field(r->as.object.fields,"sections");
        if (!sections) continue;
        nmo_object_t *o = nmo_object_repository_find_by_id(c->repo,c->ids[i]);
        if (!o || o->state || o->chunk) return NMO_ERR_NOT_SUPPORTED;
        nmf_buffer_t binary = {0};
        nmo_status_t st = nmf_plugin_sections(o->class_id, sections, &binary, plugin_file_id, c)
            ? checked_chunk(c,binary.data,binary.size,&o->chunk)
            : (binary.failed ? NMO_ERR_NOMEM : NMO_ERR_INVALID_FORMAT);
        free(binary.data);
        if (st != NMO_OK)
            return nmf_error(report, st, "E_FLOW_OBJECT: cannot bind plugin sections in '%s'", r->name.text.data);
    }
    return NMO_OK;
}

nmo_status_t nmf_create_objects(nmo_behavior_execution_t *execution, const nmf_ast_t *tree,
                                 const nmf_libraries_t *libraries, nmo_save_options_t *save,
                                 nmo_object_id_t **order, nmf_libnmo_snapshot_t **expected,
                                 nmo_arena_t *storage, nmf_report_t *report)
{
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(execution);
    nmo_document_t *doc = nmo_behavior_execution_document(execution);
    size_t n = tree->root_count;
    creation_t c = {.tree = tree, .edit = nmo_script_edit_document_edit(tx),
                    .repo = nmo_document_get_repository(doc), .arena = storage,
                    .ids = calloc(n, sizeof(*c.ids)), .graphs = calloc(n, sizeof(*c.graphs)),
                    .resolved = calloc(n, 1)};
    const nmf_structure_t **graphs = calloc(n, sizeof(*graphs));
    nmo_status_t st = NMO_ERR_NOMEM;
    nmo_object_t **objects = NULL;
    nmo_save_id_remap_plan_t *map = NULL;
    if (!c.ids || !c.graphs || !c.arena || !graphs || !c.resolved) goto done;
    st = populate(&c, tx, libraries, report);
    if (st == NMO_OK) {
        bool linked = false;
        for (size_t i = 0; i < n; ++i)
            linked |= tree->roots[i]->site != NULL;
        st = nmf_structure_connect_remotes(tx, (const nmf_structure_t *const *)c.graphs, n,
                                            linked ? tree : NULL, c.ids, storage, report);
    }
    if (st != NMO_OK) goto done;
    size_t count = nmo_object_repository_get_count(c.repo);
    if (!count) {
        st = nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "E_FLOW_OBJECT: empty document");
        goto done;
    }
    objects = calloc(count, sizeof(*objects));
    *order = calloc(count, sizeof(**order));
    if (!objects || !*order) { st = NMO_ERR_NOMEM; goto done; }
    const value_t *list = field(c.settings, "objects");
    size_t cursor = 0, scripts = 0;
    for (size_t j = 0; j < (list ? list->as.array.count : n); ++j) {
        size_t i = list ? nmf_doc_index(tree, list->as.array.items[j]->as.text) : j;
        if (i == SIZE_MAX) { st = NMO_ERR_NOT_FOUND; goto done; }
        if (!c.ids[i]) continue;
        const nmf_structure_t *g = c.graphs[i];
        size_t width = g ? g->count : 1;
        if (width > count - cursor) { st = NMO_ERR_INVALID_STATE; goto done; }
        if (g) {
            graphs[scripts++] = g;
            for (size_t k = 0; k < width; ++k) {
                if (g->roles[k].order >= width) { st = NMO_ERR_INVALID_STATE; goto done; }
                (*order)[cursor + g->roles[k].order] = g->roles[k].id;
            }
        } else
            (*order)[cursor] = c.ids[i];
        cursor += width;
    }
    if (cursor != count) { st = NMO_ERR_INVALID_STATE; goto done; }
    for (size_t k = 0; k < count; ++k)
        objects[k] = nmo_object_repository_find_by_id(c.repo, (*order)[k]);
    map = nmo_save_id_remap_plan_create(c.repo, objects, count);
    if (!map) { st = NMO_ERR_NOMEM; goto done; }
    const nmo_id_remap_t *ids = nmo_save_id_remap_plan_get_table(map);
    c.saved_ids = ids;
    st = bind_plugin_sections(&c, report);
    for (size_t i = 0; i < scripts && st == NMO_OK; ++i)
        st = nmf_schedule_script_budget(doc, ids, graphs[i], report);
    if (st == NMO_OK && scripts)
        st = nmf_document_check_data_cycle_delta(NULL, doc, ids, graphs, scripts, report);
    if (st == NMO_OK && scripts)
        st = nmf_document_check_control_cycle_delta(NULL, doc, ids, graphs, scripts, report);
    if (st == NMO_OK) st = nmf_snapshot_native(doc, ids, *order, count, expected);
    if (st == NMO_OK) {
        save->include_ids = *order;
        save->include_count = count;
        if (report) {
            report->roots = scripts;
            report->objects = report->created_objects = count;
        }
    }
done:
    nmo_save_id_remap_plan_destroy(map);
    if (c.graphs)
        for (size_t i = 0; i < n; ++i)
            nmf_structure_destroy(c.graphs[i]);
    free(graphs);
    free(objects);
    free(c.graphs);
    free(c.ids);
    free(c.resolved);
    return st;
}
