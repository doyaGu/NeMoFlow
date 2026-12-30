/* Project the writable native contracts. Never publish a detached projection
 * until a second, independent compile has reproduced the input file. */
#include "internal.h"
#include "fs.h"
#include "lift.h"
#include "behavior/nmo_script_model.h"
#include "src/decompile/pulse.h"
#include "document/nmo_document_save.h"
#include "document/nmo_document_load.h"
#include "src/documents/objects.h"
#include "src/language/literal.h"
#include "document/nmo_document_file_state.h"
#include "object/nmo_scene_edit.h"
#include "object/nmo_statesave_ids.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_data.h"
#include "format/nmo_header1.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/builtin/nmo_camera_schemas.h"
#include "object/builtin/nmo_dataarray_schemas.h"
#include "object/builtin/nmo_group_schemas.h"
#include "object/builtin/nmo_level_schemas.h"
#include "object/builtin/nmo_material_schemas.h"
#include "object/builtin/nmo_targetcamera_schemas.h"
#include "object/builtin/nmo_targetlight_schemas.h"
#include "object/builtin/nmo_mesh_schemas.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/builtin/nmo_texture_schemas.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct projection {
    nmf_buffer_t text;
    const nmo_object_repository_t *repo;
    const nmf_ast_t *tree;
    const nmo_object_t *current;
    char prefix[32];
    bool raw_initial, projected_initial, lift;
    size_t inferred_plugins;
} projection_t;

static void string(nmf_buffer_t *b, const char *s)
{
    if (!s) s = "";
    nmf_literal_write_string(b, (nmf_text_t){s, strlen(s)});
}

static void bytes(nmf_buffer_t *b, const void *data, size_t size)
{
    nmf_arena_t arena = {0};
    nmf_text_t hex = nmf_literal_encode_bytes(&arena, data, size);
    if (!hex.data) b->failed = true;
    else {
        nmf_printf(b, "bytes\"");
        nmf_append(b, hex.data, hex.size);
        nmf_printf(b, "\"");
    }
    nmf_arena_release(&arena);
}

static const nmf_ast_root_t *script(const projection_t *p, unsigned id)
{
    for (size_t i = 0; i < p->tree->root_count; ++i) {
        const nmf_ast_root_t *r = p->tree->roots[i];
        if (r->kind != NMF_ROOT_EXACT_SCRIPT) continue;
        const nmf_ast_attribute_t *attr = nmf_ast_attribute(r, "file_id");
        if (attr && attr->value->as.unsigned_integer == id) return r;
    }
    return NULL;
}

/* Script symbols are also their saved names. Reserve their namespace
 * before emitting any forward reference, including plugin references. */
static void object_prefix(projection_t *p)
{
    strcpy(p->prefix, "item_");
    size_t suffix = 0;
    size_t count = nmo_object_repository_get_count(p->repo);
    for (size_t i = 0; i < count;) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(p->repo, i++);
        if (o->class_id == NMF_DOC_SCRIPT && o->name &&
            !strncmp(o->name, p->prefix, strlen(p->prefix))) {
            snprintf(p->prefix, sizeof(p->prefix), "item%zu_", ++suffix);
            i = 0;
        }
    }
}

static void write_reference(const projection_t *p, nmf_buffer_t *b, const nmo_object_t *o)
{
    const nmf_ast_root_t *s = o->class_id == NMF_DOC_SCRIPT ? script(p, o->file_id) : NULL;
    nmf_append(b, "&", 1);
    if (s && o->name)
        nmf_literal_write_name(b, (nmf_text_t){o->name, strlen(o->name)});
    else
        nmf_printf(b, "%s%u", p->prefix, o->file_id);
}

static void reference(projection_t *p, nmo_ref_t ref)
{
    nmo_object_id_t id = nmo_ref_runtime_id(&ref);
    const nmo_object_t *o = id ? nmo_object_repository_find_by_id(p->repo, id) : NULL;
    if (!o) {
        nmf_printf(&p->text, "none");
        return;
    }
    write_reference(p, &p->text, o);
}

static void link_field(projection_t *p, const char *key, nmo_ref_t ref)
{
    if (!nmo_ref_runtime_id(&ref)) return;
    nmf_printf(&p->text, "    %s: ", key);
    reference(p, ref);
    nmf_printf(&p->text, ";\n");
}

static void refs(projection_t *p, const char *key, const nmo_ref_t *values, size_t n)
{
    if (!n) return;
    nmf_printf(&p->text, "    %s: [", key);
    for (size_t i = 0; i < n; ++i) {
        if (i) nmf_printf(&p->text, ", ");
        reference(p, values[i]);
    }
    nmf_printf(&p->text, "];\n");
}

static void floats(nmf_buffer_t *b, const char *key, const float *values, size_t n)
{
    nmf_printf(b, "    %s: %s", key, n > 1 ? "[" : "");
    for (size_t i = 0; i < n; ++i) {
        if (i) nmf_printf(b, ", ");
        nmf_literal_write_float(b, values[i]);
    }
    nmf_printf(b, "%s;\n", n > 1 ? "]" : "");
}

static bool initial_position(nmf_buffer_t *b, const nmo_chunk_t *chunk)
{
    nmo_arena_t *a = nmo_arena_create(NULL, 1024);
    if (!a) return false;
    nmo_chunk_t reader = *chunk;
    reader.arena = a;
    reader.parser_state = NULL;
    size_t size = 0;
    uint32_t flags;
    nmo_vector_t row;
    bool ok = chunk->class_id == NMF_DOC_ENTITY && nmo_chunk_start_read(&reader) == NMO_OK &&
        nmo_chunk_seek_identifier_with_size(&reader, CK_STATESAVE_3DENTITYNDATA, &size) == NMO_OK &&
        size >= 14 && nmo_chunk_read_dword(&reader, &flags) == NMO_OK &&
        nmo_chunk_read_dword(&reader, &flags) == NMO_OK;
    for (int k = 0; ok && k < 4; ++k) ok = nmo_chunk_read_vector3(&reader, &row) == NMO_OK;
    if (ok) {
        nmf_printf(b, ", initial_position: vec3(");
        nmf_literal_write_float(b, row.x);
        nmf_printf(b, ", ");
        nmf_literal_write_float(b, row.y);
        nmf_printf(b, ", ");
        nmf_literal_write_float(b, row.z);
        nmf_printf(b, ")");
    }
    nmo_arena_destroy(a);
    return ok;
}

static bool plugin_symbol(const void *context, uint32_t id, nmf_buffer_t *text)
{
    const projection_t *p = context;
    const nmo_object_t *o = nmo_object_repository_find_by_file_id(p->repo, id);
    if (!o || o->file_id != id) return false;
    if (o->class_id == NMF_DOC_SCRIPT) {
        if (!o->name || !script(p, id)) return false;
    } else if (!nmf_doc_class_name(o->class_id) && !nmf_plugin_class(o->class_id)) return false;
    write_reference(p, text, o);
    return !text->failed;
}

static bool emit_chunk(nmf_buffer_t *b, const nmo_chunk_t *chunk, const projection_t *p)
{
    nmo_arena_t *a = nmo_arena_create(NULL,1024);
    if (!a) return false;
    void *payload = NULL;
    size_t n = 0;
    unsigned plugin = p ? p->current->class_id : 0;
    /* Loading attaches a file context even to a saved-ID chunk. Serializing
     * that transient FILE bit would discard its relocation table. */
    nmo_chunk_t saved = *chunk;
    if (plugin && saved.ids.count) saved.chunk_options &= ~(uint32_t)NMO_CHUNK_OPTION_FILE;
    bool ok = nmo_chunk_serialize(&saved,&payload,&n,a) == NMO_OK;
    if (ok && (!plugin || !nmf_plugin_project(plugin,payload,n,b,plugin_symbol,p))) {
        if (plugin) nmf_printf(b,"chunk: ");
        bytes(b,payload,n);
    }
    nmo_arena_destroy(a);
    return ok && !b->failed;
}

static bool chunk_value(nmf_buffer_t *b, const nmo_chunk_t *chunk)
{
    return emit_chunk(b,chunk,NULL);
}

static bool scene(projection_t *p, const nmo_scene_state_t *s)
{
    const nmo_scene_object_desc_t *members = s->object_descs.data;
    nmf_buffer_t *b = &p->text;
    if (s->object_descs.count) {
        nmf_printf(b, "    members: [\n");
        for (size_t i = 0; i < s->object_descs.count; ++i) {
            uint32_t f = members[i].flags;
            nmf_printf(b, "        {object: ");
            reference(p, members[i].ref);
            if (members[i].initial_value && !p->raw_initial && initial_position(b,members[i].initial_value)) {
                p->projected_initial = true;
            } else if (members[i].initial_value) {
                nmf_printf(b,", initial_condition: ");
                if (!chunk_value(b,members[i].initial_value)) return false;
            }
            if (members[i].reserved) {
                nmf_printf(b,", reserved: ");
                if (!chunk_value(b,members[i].reserved)) return false;
            }
            if (f & CK_SCENEOBJECT_START_ACTIVATE) nmf_printf(b, ", startup: activate");
            if (f & CK_SCENEOBJECT_START_DEACTIVATE) nmf_printf(b, ", startup: deactivate");
            if (f & CK_SCENEOBJECT_START_LEAVE) nmf_printf(b, ", startup: leave");
            if (f & CK_SCENEOBJECT_START_RESET) nmf_printf(b, ", reset: true");
            if (f & CK_SCENEOBJECT_ACTIVE) nmf_printf(b, ", active: true");
            nmf_printf(b, "},\n");
        }
        nmf_printf(b, "    ];\n");
    }
    link_field(p, "camera", s->starting_camera);
    return true;
}

static bool table(projection_t *p, const nmo_dataarray_state_t *s)
{
    if (!s->column_count) return true;
    nmf_buffer_t *b = &p->text;
    nmf_printf(b, "    columns: [\n");
    for (size_t i = 0; i < s->column_count; ++i) {
        const nmo_dataarray_column_format_t *col = s->column_formats + i;
        nmf_printf(b, "        {name: ");
        string(b, col->name);
        if (col->type == CKARRAYTYPE_PARAMETER) {
            nmo_guid_t g = col->parameter_type_guid;
            nmf_printf(b, ", type: Parameter, guid: guid\"%08x-%08x\"},\n",g.d1,g.d2);
            continue;
        }
        nmf_printf(b, ", type: %s},\n", col->type == CKARRAYTYPE_INT ? "int" :
                   col->type == CKARRAYTYPE_FLOAT ? "float" : col->type == CKARRAYTYPE_STRING ? "str" : "Object");
    }
    nmf_printf(b, "    ];\n    rows: [\n");
    for (size_t i = 0; i < s->row_count; ++i) {
        if (s->rows[i].column_count != s->column_count) return false;
        nmf_printf(b, "        [");
        for (size_t j = 0; j < s->column_count; ++j) {
            if (j) nmf_printf(b, ", ");
            const nmo_dataarray_cell_t *cell = &s->rows[i].cells[j];
            switch (s->column_formats[j].type) {
            case CKARRAYTYPE_INT: nmf_printf(b, "%d", cell->int_value); break;
            case CKARRAYTYPE_FLOAT: nmf_literal_write_float(b, cell->float_value); break;
            case CKARRAYTYPE_STRING: string(b, cell->string_value); break;
            case CKARRAYTYPE_PARAMETER: reference(p,cell->parameter.ref); break;
            case CKARRAYTYPE_OBJECT: reference(p, cell->object_ref); break;
            default: return false;
            }
        }
        nmf_printf(b, "],\n");
    }
    nmf_printf(b, "    ];\n");
    return true;
}

static bool texture(nmf_buffer_t *b, const nmo_texture_state_t *s)
{
    if (!s->slot_count) return true;
    if (s->slot_count != 1) return false;
    if (s->slot_filenames && s->slot_filenames[0] && s->slot_filenames[0][0]) {
        nmf_printf(b, "    file: ");
        string(b, s->slot_filenames[0]);
        nmf_printf(b, ";\n");
        return true;
    }
    nmo_arena_t *a = nmo_arena_create(NULL, 4096);
    if (!a) return false;
    nmo_texture_image_t image = {0};
    bool ok = nmo_texture_decode_slot(s, 0, a, &image, NULL) == NMO_OK;
    if (ok) {
        nmf_printf(b, "    width: %d;\n    height: %d;\n    rgba: ", image.width, image.height);
        bytes(b, image.rgba, (size_t)image.width * image.height * 4);
        nmf_printf(b, ";\n");
    }
    nmo_arena_destroy(a);
    return ok;
}

static void obj_vector(nmf_buffer_t *b, const char *tag, float x, float y, const float *z)
{
    nmf_printf(b, "%s ", tag);
    nmf_literal_write_float(b, x);
    nmf_printf(b, " ");
    nmf_literal_write_float(b, y);
    if (z) {
        nmf_printf(b, " ");
        nmf_literal_write_float(b, *z);
    }
    nmf_printf(b, "\n");
}

static bool geometry(nmf_buffer_t *b, const nmo_mesh_state_t *s)
{
    if (!s->vertex_count) return true;
    if (!s->vertices || (s->face_count && !s->face_vertex_indices) || (s->line_count && !s->line_indices))
        return false;
    if (s->vertex_count == 24 && s->face_count == 12 && !s->line_count) {
        bool cube = true;
        for (size_t i = 0; i < s->vertex_count; ++i) {
            nmo_vector_t pos = s->vertices[i].position;
            if (fabsf(pos.x) != .5f || fabsf(pos.y) != .5f || fabsf(pos.z) != .5f)
                cube = false;
        }
        if (cube) {
            nmf_printf(b, "    primitive: cube;\n");
            return true;
        }
    }
    nmf_buffer_t obj = {0};
    bool normals = s->zero_normals_stored || !nmo_mesh_normals_are_derived(s);
    for (size_t i = 0; i < s->vertex_count; ++i) {
        const nmo_vertex_t *v = s->vertices + i;
        obj_vector(&obj, "v", v->position.x, v->position.y, &v->position.z);
        obj_vector(&obj, "vt", v->uv.x, v->uv.y, NULL);
        if (normals) obj_vector(&obj, "vn", v->normal.x, v->normal.y, &v->normal.z);
    }
    for (size_t pass = 0; pass < 2; ++pass) {
        const uint16_t *idx = pass ? s->line_indices : s->face_vertex_indices;
        size_t n = pass ? s->line_count : s->face_count, width = pass ? 2 : 3;
        for (size_t i = 0; i < n; ++i) {
            nmf_printf(&obj, "%s", pass ? "l" : "f");
            for (size_t j = 0; j < width; ++j) {
                unsigned v = (unsigned)idx[width*i+j] + 1;
                nmf_printf(&obj, " %u/%u", v, v);
                if (normals) nmf_printf(&obj, "/%u", v);
            }
            nmf_printf(&obj, "\n");
        }
    }
    nmf_printf(b, "    obj: ");
    string(b, obj.data);
    nmf_printf(b, ";\n");
    free(obj.data);
    return !obj.failed;
}

static void color(nmf_buffer_t *b, const char *key, nmo_color_t c)
{
    floats(b, key, (float[]){c.r,c.g,c.b,c.a}, 4);
}

static bool fields(projection_t *p, const nmo_object_t *o)
{
    nmf_buffer_t *b = &p->text;
    if (nmf_doc_derives(o->class_id, NMF_DOC_ENTITY)) {
        const nmo_3dentity_state_t *s = o->state;
        link_field(p, "parent", s->parent);
        link_field(p, "mesh", s->current_mesh);
        floats(b, "world_matrix", s->world_matrix, 16);
        nmf_printf(b, "    visible: %s;\n", s->moveable_flags & VX_MOVEABLE_VISIBLE ? "true" : "false");
        if (nmf_doc_derives(o->class_id, NMF_DOC_CAMERA)) {
            const nmo_camera_state_t *c = o->state;
            float degrees = c->fov / 0.01745329251994329577f;
            floats(b, "fov", &degrees, 1);
            floats(b, "near_plane", &c->near_plane, 1);
            floats(b, "far_plane", &c->far_plane, 1);
            if (o->class_id == NMF_DOC_TARGET_CAMERA)
                link_field(p, "target", ((const nmo_targetcamera_state_t *)o->state)->target);
        } else if (nmf_doc_derives(o->class_id,NMF_DOC_LIGHT)) {
            const nmo_light_state_t *l = o->state;
            if (l->has_light_data_chunk && l->light_data.range > 0) {
                nmf_printf(b, "    kind: %s;\n", l->light_data.type == VX_LIGHTSPOT ? "spot" :
                           l->light_data.type == VX_LIGHTDIREC ? "directional" : "point");
                color(b, "diffuse", l->light_data.diffuse);
                floats(b, "range", &l->light_data.range, 1);
            }
            if (o->class_id == NMF_DOC_TARGET_LIGHT)
                link_field(p, "target", ((const nmo_targetlight_state_t *)o->state)->target);
        }
    } else if (o->class_id == NMF_DOC_MATERIAL) {
        const nmo_material_state_t *s = o->state;
        color(b, "diffuse", s->diffuse);
        color(b, "ambient", s->ambient);
        color(b, "specular", s->specular);
        color(b, "emissive", s->emissive);
        floats(b, "specular_power", &s->power, 1);
        nmf_printf(b, "    two_sided: %s;\n    z_write: %s;\n    alpha_ref: %u;\n",
                   s->two_sided ? "true" : "false", s->z_write ? "true" : "false", (unsigned)s->alpha_ref);
        nmf_printf(b, "    texture_blend: %d;\n    min_filter: %d;\n    mag_filter: %d;\n    wrap: %d;\n",
                   s->texture_blend, s->min_filter, s->mag_filter, s->address_mode);
        if (s->alpha_blend)
            nmf_printf(b, "    source_blend: %d;\n    destination_blend: %d;\n", s->source_blend, s->dest_blend);
        if (s->alpha_test)
            nmf_printf(b, "    alpha_func: %d;\n", s->alpha_func);
        size_t n = 4;
        while (n && !nmo_ref_runtime_id(&s->textures[n-1])) --n;
        if (n == 1) link_field(p, "texture", s->textures[0]);
        else refs(p, "textures", s->textures, n);
    } else if (o->class_id == NMF_DOC_MESH) {
        const nmo_mesh_state_t *s = o->state;
        if (!geometry(b, s)) return false;
        if (s->material_group_count) link_field(p, "material", s->material_groups[0].material);
    } else if (o->class_id == NMF_DOC_TEXTURE) {
        return texture(b, o->state);
    } else if (o->class_id == NMF_DOC_PARAMETER) {
        const nmo_parameter_state_t *s = o->state;
        nmf_printf(b,"    guid: guid\"%08x-%08x\";\n",s->type_guid.d1,s->type_guid.d2);
        if (s->mode == CKPARAM_MODE_BUFFER) {
            nmf_printf(b,"    data: ");
            bytes(b,s->buffer_data.data,s->buffer_data.count);
            nmf_printf(b,";\n");
        } else if (s->mode == CKPARAM_MODE_OBJECT)
            link_field(p,"reference",s->object_ref);
        else return false;
    } else if (o->class_id == NMF_DOC_ARRAY) {
        return table(p, o->state);
    } else if (o->class_id == NMF_DOC_LEVEL) {
        const nmo_level_state_t *s = o->state;
        refs(p, "scenes", s->scene_ids.data, s->scene_ids.count);
        link_field(p, "scene", s->current_scene);
    } else if (o->class_id == NMF_DOC_GROUP) {
        const nmo_group_state_t *s = o->state;
        refs(p, "members", s->object_ids.data, s->object_ids.count);
    } else if (o->class_id == NMF_DOC_SCENE)
        return scene(p, o->state);
    return !b->failed;
}

static bool declaration(projection_t *p, const nmf_ast_root_t *source)
{
    nmf_ast_root_t r = *source, *root = &r;
    nmf_ast_t unit = {.roots = &root, .root_count = 1};
    char owner[48];
    size_t count = r.kind == NMF_ROOT_EXACT_SCRIPT ? r.as.script.record_count : 0;
    nmf_ast_item_t **items = calloc(count + 1, sizeof(*items));
    nmf_ast_item_t *nodes = calloc(count + 1, sizeof(*nodes));
    bool ok = false;
    if (!nodes || !items) goto done;
    if (r.kind == NMF_ROOT_EXACT_SCRIPT) {
        r.kind = NMF_ROOT_SCRIPT;
        r.attribute_count = 0;
        if (r.as.script.owner->as.unsigned_integer) {
            snprintf(owner, sizeof(owner), "%s%u", p->prefix, (unsigned)r.as.script.owner->as.unsigned_integer);
            r.as.script.owner_symbol.text = (nmf_text_t){owner, strlen(owner)};
        }
        r.as.script.items = (nmf_ast_items_t){.data = items, .count = count};
        for (size_t j = 0; j < count; ++j) {
            const nmf_ast_record_t *record = r.as.script.records + j;
            if (record->item && record->item->kind == NMF_ITEM_CONNECT) {
                /* The exact object view exposes physical links for editing.
                 * Never turn a data dependency into an author pulse. */
                if (!p->lift || !nmf_detach_pulse(nodes + j, record->item))
                    goto done;
                items[j] = nodes + j;
            } else if (record->item)
                items[j] = record->item;
            else if (!record->data) {
                nodes[j].kind = NMF_ITEM_NODE;
                nodes[j].as.node.name = record->symbol;
                nodes[j].as.node.type = record->type;
                items[j] = nodes + j;
            } else goto done;
        }
    }
    char *text = NULL;
    size_t size = 0;
    if (nmf_source_print(&unit, &text, &size) == NMO_OK) {
        nmf_append(&p->text, text, size);
        nmf_printf(&p->text, "\n");
        ok = !p->text.failed;
    }
    nmf_free(text);
done:
    free(items);
    free(nodes);
    return ok;
}

/* A standalone event proof expects just one graph. Isolate the contiguous
 * save group of a root, then put its document owner back in the declaration.
 * The final proof still covers every graph, binding and object together. */
static bool hosted(projection_t *p, nmo_document_t *doc, const nmf_libraries_t *libraries,
                   size_t first, const nmf_ast_root_t *source)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    size_t count = nmo_object_repository_get_count(p->repo);
    nmo_object_id_t *ids = calloc(count - first, sizeof(*ids));
    if (!ids) return false;
    nmo_save_options_t save = nmo_save_options_default();
    save.flags |= NMO_SAVE_SEQUENTIAL_IDS | NMO_SAVE_STRIP_INCLUDED_FILES | NMO_SAVE_REQUIRE_SCHEMA;
    save.include_ids = ids;
    save.include_count = 0;
    for (size_t i = first; i < count; ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(p->repo, i);
        if (i != first && nmf_doc_class_name(o->class_id) &&
            (o->class_id != NMF_DOC_SCRIPT || script(p, o->file_id))) break;
        ids[save.include_count++] = o->id;
    }
    nmo_document_t *standalone = NULL;
    nmo_script_model_t *model = NULL;
    char *dir = fs->make_temp_directory(fs->user, "nmf-hosted-");
    nmf_buffer_t path = {0};
    if (dir) nmf_printf(&path, "%s/root.nms", dir);
    nmf_arena_t arena = {0};
    nmf_event_projection_t event = {0};
    nmo_arena_t *mapping = nmo_arena_create(NULL, 4096);
    nmo_id_remap_t *map = mapping ? nmo_id_remap_create(mapping) : NULL;
    bool ok = map && dir && !path.failed && nmo_document_save_file(doc, path.data, &save) == NMO_OK &&
        nmo_document_load_file(nmo_document_get_context(doc), path.data, NULL, &standalone) == NMO_OK &&
        nmo_script_model_build(standalone, NULL, &model) == NMO_OK;
    if (ok) {
        /* Existing file IDs survive a filtered save. Compare the detached
         * graph in the ID space of a fresh script, including all its refs. */
        const nmo_object_repository_t *repo = nmo_document_get_repository(standalone);
        for (size_t i = 0; ok && i < nmo_object_repository_get_count(repo); ++i) {
            const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
            ok = nmo_id_remap_add(map, o->id, (uint32_t)i + 1) == NMO_OK;
        }
        /* bind_script specializes the root to its host class. Restore the
         * unbound contract solely in the isolated copy used by event lift. */
        const nmo_object_t *root = nmo_object_repository_get_by_index(repo, 0);
        if (!root || root->class_id != NMF_DOC_SCRIPT || !root->state)
            ok = false;
        else
            ((nmo_behavior_state_t *)root->state)->compatible_class_id = NMF_DOC_BE;
        ok = ok && nmf_lift_events(standalone, model, libraries, map, &arena, &event) == NMO_OK &&
             event.count;
    }
    nmo_arena_destroy(mapping);
    if (ok) {
        nmf_ast_root_t r = *source;
        r.name = event.name;
        r.as.script.records = event.records;
        r.as.script.record_count = event.count;
        for (size_t j = 0; ok && j < event.operation_count; ++j)
            ok = declaration(p, event.operations[j]);
        if (ok) ok = declaration(p, &r);
    }
    nmf_arena_release(&arena);
    nmo_script_model_destroy(model);
    nmo_document_release(standalone);
    if (path.data) fs->remove_file(fs->user, path.data);
    if (dir) fs->remove_directory(fs->user, dir);
    free(path.data);
    free(dir);
    free(ids);
    return ok;
}

static bool metadata(nmf_buffer_t *b, const nmo_file_state_t *file)
{
    if (!file) return true;
    if (file->manager_data_count) {
        nmf_printf(b,"    managers: [\n");
        for (size_t i = 0; i < file->manager_data_count; ++i) {
            const nmo_manager_data_t *m = file->manager_data+i;
            nmf_printf(b,"        {guid: guid\"%08x-%08x\", chunk: ",m->guid.d1,m->guid.d2);
            if (!m->chunk) bytes(b,NULL,0);
            else {
                nmo_chunk_t chunk = *m->chunk;
                if (m->flags & NMO_MANAGER_DATA_FLAG_ORIGINAL_NO_FILE)
                    chunk.chunk_options &= ~NMO_CHUNK_OPTION_FILE;
                if (!chunk_value(b,&chunk)) return false;
            }
            nmf_printf(b,"},\n");
        }
        nmf_printf(b,"    ];\n");
    }
    if (file->plugin_dep_count) {
        nmf_printf(b,"    plugins: [\n");
        for (size_t i = 0; i < file->plugin_dep_count; ) {
            uint32_t category = file->plugin_deps[i].category;
            nmf_printf(b,"        {category: %u, guids: [",category);
            do {
                nmo_guid_t g = file->plugin_deps[i++].guid;
                nmf_printf(b,"guid\"%08x-%08x\"",g.d1,g.d2);
                if (i == file->plugin_dep_count || file->plugin_deps[i].category != category) break;
                nmf_printf(b,", ");
            } while (true);
            nmf_printf(b,"]},\n");
        }
        nmf_printf(b,"    ];\n");
    }
    return !b->failed;
}

static bool project(projection_t *p, nmo_document_t *doc, const nmf_libraries_t *libraries)
{
    nmf_buffer_t *b = &p->text;
    for (size_t i = 0; i < p->tree->root_count; ++i)
        if (p->tree->roots[i]->kind == NMF_ROOT_IMPORT && !declaration(p, p->tree->roots[i]))
            return false;
    bool used[NMF_DOC_ARRAY+1] = {false};
    size_t count = nmo_object_repository_get_count(p->repo);
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(p->repo, i);
        p->current = o;
        /* Project files may carry a standalone base Object. Only the
         * indexed writer can preserve its empty state and stored identity. */
        if (o->class_id == NMF_DOC_OBJECT) return false;
        if (o->class_id == NMF_DOC_SCRIPT) {
            const nmf_ast_root_t *s = script(p, o->file_id);
            if (s && !declaration(p, s) && !hosted(p, doc, libraries, i, s)) return false;
            continue;
        }
        const char *name = nmf_doc_class_name(o->class_id);
        if (!name && nmf_plugin_class(o->class_id)) {
            bool first = true;
            for (size_t j = 0; j < i; ++j)
                if (nmo_object_repository_get_by_index(p->repo,j)->class_id == o->class_id) first = false;
            if (first) nmf_printf(b,"@[class: %u] extern class Plugin_%u: Object { chunk: bytes;%s }\n",
                                  o->class_id,o->class_id,o->class_id <= UINT8_MAX ? " sections: Sections;" : "");
            nmf_printf(b,"object %s%u: Plugin_%u {\n    name: ",p->prefix,o->file_id,o->class_id);
            string(b,o->name);
            if (o->chunk) {
                nmf_printf(b,";\n    ");
                if (!emit_chunk(b,o->chunk,p)) return false;
            }
            nmf_printf(b,";\n}\n\n");
            continue;
        }
        if (!name) continue; /* Graph records are owned by the script. */
        if (!o->state || (unsigned)o->class_id >= sizeof(used)/sizeof(*used)) return false;
        if (!used[o->class_id]) {
            nmf_printf(b, "extern class %s { name: str; }\n", name);
            used[o->class_id] = true;
        }
        nmf_printf(b, "object %s%u: %s {\n    name: ", p->prefix, o->file_id, name);
        string(b, o->name);
        nmf_printf(b, ";\n");
        if (!fields(p, o)) return false;
        nmf_printf(b, "}\n\n");
    }
    p->current = NULL;
    uint32_t n = 0;
    const nmo_included_file_t *files = nmo_document_get_included_files(doc, &n);
    nmf_printf(b, "document {\n    objects: [");
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(p->repo, i);
        if ((!nmf_doc_class_name(o->class_id) && !nmf_plugin_class(o->class_id)) || (o->class_id == NMF_DOC_SCRIPT && !script(p, o->file_id)))
            continue;
        if (!first) nmf_printf(b, ", ");
        first = false;
        reference(p, nmo_ref_from_id(o->id));
    }
    nmf_printf(b, "];\n");
    const nmo_file_state_t *file = nmo_document_get_file_state(doc);
    p->inferred_plugins = !n && file && !file->manager_data_count && file->plugin_dep_count ? b->size : 0;
    if (!metadata(b, file)) return false;
    if (n) {
        nmf_printf(b, "    files: [\n");
        for (size_t i = 0; i < n; ++i) {
            nmf_printf(b, "        {name: ");
            string(b, files[i].name);
            nmf_printf(b, ", data: ");
            bytes(b, files[i].data, files[i].size);
            nmf_printf(b, "},\n");
        }
        nmf_printf(b, "    ];\n");
    }
    nmf_printf(b, "}\n");
    return !b->failed && !first;
}

static nmo_status_t compile_projection(nmo_document_t *input, const nmf_libraries_t *libraries,
                                       const nmf_buffer_t *b, const char *sha, nmf_buffer_t *edited,
                                       nmf_report_t *report)
{
    nmo_context_t *ctx = nmo_document_get_context(input);
    const nmf_fs_t *fs = nmf_libnmo_fs();
    char *dir = fs->make_temp_directory(fs->user, "nmf-objects-");
    if (!dir) return NMO_ERR_CANT_WRITE_FILE;
    nmf_buffer_t source = {0}, output = {0};
    nmf_printf(&source, "%s/source.nmf", dir);
    nmf_printf(&output, "%s/document.cmo", dir);
    nmf_compile_options_t options = {.libraries = libraries};
    nmf_report_t trial = {0};
    char digest[65];
    nmo_status_t st = source.failed || output.failed ? NMO_ERR_NOMEM : nmf_write(source.data, b->data, b->size);
    if (st == NMO_OK)
        st = nmf_libnmo_compile_new(ctx, source.data, output.data, &options, &trial);
    if (st == NMO_OK)
        st = edited ? nmf_read(output.data, edited) : nmf_file_sha256(output.data, digest);
    if (st != NMO_OK)
        nmf_error(report, st, "E_FLOW_OBJECT: detached compilation failed: %s; use --records or anchored decompile",
                  trial.detail ? trial.detail : "cannot build candidate");
    else if (!edited && strcmp(sha, digest)) {
        nmo_document_t *built = NULL;
        nmf_libnmo_snapshot_t *before = NULL, *after = NULL;
        nmf_report_t diff = {0};
        const char *reason = "file bytes differ";
        if (nmo_document_load_file(ctx, output.data, NULL, &built) == NMO_OK &&
            nmf_snapshot_native(input, NULL, NULL, 0, &before) == NMO_OK &&
            nmf_snapshot_native(built, NULL, NULL, 0, &after) == NMO_OK) {
            if (nmf_snapshot_compare(before, after, &diff) == NMO_OK)
                reason = "matching snapshots with different file bytes";
            else if (diff.detail)
                reason = diff.detail;
        }
        st = nmf_error(report, NMO_ERR_INVALID_FORMAT,
                       "E_FLOW_OBJECT: cannot reproduce the complete file: %s; use --records or anchored decompile",
                       reason);
        nmf_report_release(&diff);
        nmf_libnmo_snapshot_destroy(before);
        nmf_libnmo_snapshot_destroy(after);
        nmo_document_release(built);
    }
    nmf_report_release(&trial);
    if (output.data) fs->remove_file(fs->user, output.data);
    if (source.data) fs->remove_file(fs->user, source.data);
    fs->remove_directory(fs->user, dir);
    free(source.data);
    free(output.data);
    free(dir);
    return st;
}

nmo_status_t nmf_prove_objects(nmo_document_t *input, const nmf_libraries_t *libraries, const nmf_buffer_t *b,
                               const char *sha, nmf_report_t *report)
{
    return compile_projection(input, libraries, b, sha, NULL, report);
}

nmo_status_t nmf_compile_projection(nmo_document_t *input, const nmf_libraries_t *libraries,
                                    const nmf_buffer_t *b, nmf_buffer_t *out, nmf_report_t *report)
{
    return compile_projection(input, libraries, b, NULL, out, report);
}

nmo_status_t nmf_export_objects(nmo_document_t *doc, const nmf_ast_t *tree,
                                const nmf_libraries_t *libraries, const char *sha,
                                bool lift, char **out, size_t *size, nmf_report_t *report)
{
    projection_t p = {.repo = nmo_document_get_repository(doc), .tree = tree, .lift = lift};
    object_prefix(&p);
    nmo_status_t st = project(&p, doc, libraries)
        ? nmf_prove_objects(doc, libraries, &p.text, sha, report)
        : p.current
            ? nmf_error(report, NMO_ERR_INVALID_FORMAT,
                        "E_FLOW_OBJECT: document requires --records or anchored decompile at class %u, file_id %u",
                        (unsigned)p.current->class_id, p.current->file_id)
            : nmf_error(report, NMO_ERR_INVALID_FORMAT, "E_FLOW_OBJECT: document requires --records or anchored decompile");
    /* Explicit plugin overrides repack both compressed streams. If the
     * native writer already derives the same table, try its original
     * compression path as well. Only an exact file match may omit it. */
    if (st == NMO_ERR_INVALID_FORMAT && p.inferred_plugins && !p.current && !p.text.failed) {
        p.text.size = p.inferred_plugins;
        nmf_printf(&p.text, "}\n");
        nmf_report_clear_diagnostic(report);
        st = p.text.failed ? NMO_ERR_NOMEM : nmf_prove_objects(doc, libraries, &p.text, sha, report);
    }
    if (st != NMO_OK && p.projected_initial) {
        /* A position alone cannot describe a rotation or additional sections. */
        free(p.text.data);
        p.text = (nmf_buffer_t){0};
        p.raw_initial = true;
        if (project(&p,doc,libraries)) {
            nmf_report_clear_diagnostic(report);
            st = nmf_prove_objects(doc,libraries,&p.text,sha,report);
        }
    }
    if (st == NMO_OK) {
        *out = p.text.data;
        *size = p.text.size;
    } else free(p.text.data);
    return st;
}
