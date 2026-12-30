/* Validate the creation contract before a native transaction exists. */
#include "objects.h"
#include "../language/facts.h"
#include <float.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

typedef nmf_ast_value_t value_t;
typedef nmf_ast_root_t root_t;
static const struct { unsigned id, base; const char *name; } classes[] = {
    {NMF_DOC_OBJECT, 0, "Object"}, {NMF_DOC_SCENE_OBJECT, NMF_DOC_OBJECT, "SceneObject"},
    {NMF_DOC_BE, NMF_DOC_SCENE_OBJECT, "BeObject"}, {NMF_DOC_SCRIPT, NMF_DOC_SCENE_OBJECT, "Behavior"},
    {NMF_DOC_ANIMATION, NMF_DOC_SCENE_OBJECT, "Animation"},
    {NMF_DOC_KEYED_ANIMATION, NMF_DOC_ANIMATION, "KeyedAnimation"},
    {NMF_DOC_SOUND, NMF_DOC_BE, "Sound"}, {NMF_DOC_WAVE_SOUND, NMF_DOC_SOUND, "WaveSound"},
    {NMF_DOC_ENTITY2D, NMF_DOC_BE, "Entity2D"},
    {NMF_DOC_ENTITY, NMF_DOC_BE, "Entity3D"}, {NMF_DOC_3DOBJECT, NMF_DOC_ENTITY, "Object3D"},
    {NMF_DOC_CAMERA, NMF_DOC_ENTITY, "Camera"}, {NMF_DOC_LIGHT, NMF_DOC_ENTITY, "Light"},
    {NMF_DOC_TARGET_CAMERA, NMF_DOC_CAMERA, "TargetCamera"}, {NMF_DOC_TARGET_LIGHT, NMF_DOC_LIGHT, "TargetLight"},
    {NMF_DOC_ARRAY, NMF_DOC_BE, "DataArray"}, {NMF_DOC_GROUP, NMF_DOC_BE, "Group"},
    {NMF_DOC_LEVEL, NMF_DOC_BE, "Level"}, {NMF_DOC_SCENE, NMF_DOC_BE, "Scene"},
    {NMF_DOC_TEXTURE, NMF_DOC_BE, "Texture"}, {NMF_DOC_MATERIAL, NMF_DOC_BE, "Material"},
    {NMF_DOC_MESH, NMF_DOC_BE, "Mesh"}, {NMF_DOC_PARAMETER,NMF_DOC_OBJECT,"Parameter"}
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define field nmf_ast_record_field

unsigned nmf_doc_native_class(nmf_text_t name)
{
    for (size_t i = 0; i < COUNT(classes); ++i)
        if (nmf_text_is(name, classes[i].name))
            return classes[i].id;
    return 0;
}

const char *nmf_doc_class_name(unsigned id)
{
    for (size_t i = 0; i < COUNT(classes); ++i)
        if (classes[i].id == id)
            return classes[i].name;
    return NULL;
}

bool nmf_doc_derives(unsigned id, unsigned base)
{
    if (!id || !base)
        return false;
    if (nmf_plugin_class(id) && base == NMF_DOC_OBJECT) return true;
    if (id == base)
        return true;
    for (size_t i = 0; i < COUNT(classes); ++i)
        if (classes[i].id == id)
            return nmf_doc_derives(classes[i].base, base);
    return false;
}

double nmf_doc_number(const value_t *v)
{
    if (v) {
        if (v->kind == NMF_VALUE_REAL) return v->as.real;
        if (v->kind == NMF_VALUE_UNSIGNED) return (double)v->as.unsigned_integer;
        if (v->kind == NMF_VALUE_SIGNED) return (double)v->as.signed_integer;
    }
    return NAN;
}

const char *nmf_doc_word(const value_t *v)
{
    if (v && v->kind == NMF_VALUE_TYPE && !v->as.type.qualifier.text.size)
        return v->as.type.name.text.data;
    return "";
}

size_t nmf_doc_index(const nmf_ast_t *a, nmf_text_t name)
{
    for (size_t i = 0; i < a->root_count; ++i) {
        const root_t *r = a->roots[i];
        if ((r->kind == NMF_ROOT_OBJECT || r->kind == NMF_ROOT_SCRIPT) && nmf_text_equal(name, r->name.text))
            return i;
    }
    return SIZE_MAX;
}

bool nmf_doc_authored(const nmf_ast_t *a)
{
    for (size_t i = 0; i < a->root_count; ++i) {
        const root_t *r = a->roots[i];
        if (r->kind == NMF_ROOT_OBJECT || r->kind == NMF_ROOT_DOCUMENT ||
            ((r->kind == NMF_ROOT_SCRIPT || r->kind == NMF_ROOT_INSTANCE) && r->as.script.owner_symbol.text.size))
            return true;
    }
    return false;
}

static const struct { unsigned owner; const char *name, *type; } fields[] = {
    {NMF_DOC_OBJECT, "name", "str"},
    {NMF_DOC_ENTITY, "local_position", "vec3"}, {NMF_DOC_ENTITY, "world_matrix", "matrix"},
    {NMF_DOC_ENTITY, "parent", "Entity3D"}, {NMF_DOC_ENTITY, "mesh", "Mesh"},
    {NMF_DOC_ENTITY, "visible", "bool"},
    {NMF_DOC_CAMERA, "fov", "float"}, {NMF_DOC_CAMERA, "near_plane", "float"},
    {NMF_DOC_CAMERA, "far_plane", "float"},
    {NMF_DOC_TARGET_CAMERA, "target", "Entity3D"}, {NMF_DOC_TARGET_LIGHT, "target", "Entity3D"},
    {NMF_DOC_LIGHT, "kind", "LightKind"}, {NMF_DOC_LIGHT, "range", "float"}, {NMF_DOC_LIGHT, "diffuse", "color"},
    {NMF_DOC_MATERIAL, "ambient", "color"}, {NMF_DOC_MATERIAL, "specular", "color"},
    {NMF_DOC_MATERIAL, "emissive", "color"}, {NMF_DOC_MATERIAL, "specular_power", "float"},
    {NMF_DOC_MATERIAL, "two_sided", "bool"}, {NMF_DOC_MATERIAL, "z_write", "bool"},
    {NMF_DOC_MATERIAL, "alpha_ref", "byte"}, {NMF_DOC_MATERIAL, "alpha_func", "nibble"},
    {NMF_DOC_MATERIAL, "min_filter", "nibble"}, {NMF_DOC_MATERIAL, "mag_filter", "nibble"},
    {NMF_DOC_MATERIAL, "wrap", "nibble"}, {NMF_DOC_MATERIAL, "texture_blend", "nibble"},
    {NMF_DOC_MATERIAL, "source_blend", "nibble"}, {NMF_DOC_MATERIAL, "destination_blend", "nibble"},
    {NMF_DOC_TEXTURE, "file", "str"}, {NMF_DOC_TEXTURE, "rgba", "bytes"},
    {NMF_DOC_TEXTURE, "width", "int"}, {NMF_DOC_TEXTURE, "height", "int"},
    {NMF_DOC_MATERIAL, "diffuse", "color"}, {NMF_DOC_MATERIAL, "texture", "Texture"},
    {NMF_DOC_MATERIAL, "textures", "Textures"},
    {NMF_DOC_MESH, "material", "Material"}, {NMF_DOC_MESH, "primitive", "Primitive"},
    {NMF_DOC_MESH, "obj", "str"},
    {NMF_DOC_SCENE, "members", "Members"}, {NMF_DOC_SCENE, "camera", "Camera"},
    {NMF_DOC_LEVEL, "scene", "Scene"}, {NMF_DOC_LEVEL, "scenes", "Scenes"},
    {NMF_DOC_GROUP, "members", "Objects"},
    {NMF_DOC_ARRAY, "columns", "Columns"}, {NMF_DOC_ARRAY, "rows", "Rows"},
    {NMF_DOC_PARAMETER, "guid", "guid"}, {NMF_DOC_PARAMETER, "value", "str"},
    {NMF_DOC_PARAMETER, "data", "bytes"}, {NMF_DOC_PARAMETER, "reference", "Object"},
    {0, "managers", "Managers"}, {0,"plugins","Plugins"}, {0, "objects", "Objects"}, {0, "files", "Files"}
};

static const char *contract(unsigned id, nmf_text_t key)
{
    if (nmf_plugin_class(id) && id <= UINT8_MAX && nmf_text_is(key,"sections")) return "Sections";
    if (nmf_plugin_class(id) && nmf_text_is(key,"chunk")) return "bytes";
    for (size_t i = 0; i < COUNT(fields); ++i)
        if ((id == fields[i].owner || nmf_doc_derives(id, fields[i].owner)) && nmf_text_is(key, fields[i].name))
            return fields[i].type;
    return NULL;
}

static unsigned schema_id(const root_t *r)
{
    const nmf_ast_attribute_t *attr = nmf_ast_attribute(r, "class");
    if (!attr)
        return nmf_doc_native_class(r->name.text);
    const value_t *v = attr->value;
    return v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= UINT32_MAX
        ? (unsigned)v->as.unsigned_integer : 0;
}

static const root_t *schema_for(const nmf_sources_t *sources, size_t unit, nmf_ast_type_ref_t t)
{
    if (t.qualifier.text.size) {
        size_t i = 0;
        for (; i < sources->import_count; ++i) {
            const nmf_import_t *imp = sources->imports + i;
            if (imp->from == unit && nmf_text_is(t.qualifier.text, imp->alias)) {
                unit = imp->to;
                break;
            }
        }
        if (i == sources->import_count) return 0;
    }
    const nmf_ast_t *a = sources->units[unit].tree;
    for (size_t i = 0; i < a->root_count; ++i)
        if (a->roots[i]->kind == NMF_ROOT_CLASS && nmf_text_equal(a->roots[i]->name.text, t.name.text))
            return a->roots[i];
    return NULL;
}

static unsigned resolve(const nmf_sources_t *sources, size_t unit, nmf_ast_type_ref_t t)
{
    const root_t *decl = schema_for(sources, unit, t);
    if (decl) return schema_id(decl);
    return t.qualifier.text.size ? 0 : nmf_doc_native_class(t.name.text);
}

static bool reference(const nmf_ast_t *a, const value_t *v, unsigned id)
{
    if (!v || v->kind != NMF_VALUE_REF || v->port)
        return false;
    size_t i = nmf_doc_index(a, v->as.text);
    if (i == SIZE_MAX)
        return false;
    const root_t *r = a->roots[i];
    return nmf_doc_derives(r->kind == NMF_ROOT_SCRIPT ? NMF_DOC_SCRIPT : r->as.object.class_id, id);
}

static bool scalar(const nmf_ast_t *a, const char *type, const value_t *v)
{
    if (!v)
        return false;
    if (!strcmp(type, "str"))
        return v->kind == NMF_VALUE_STRING && !memchr(v->as.text.data, 0, v->as.text.size);
    if (!strcmp(type, "guid")) {
        nmf_guid_t g;
        return nmf_ast_guid(v,&g) && (g.d1 || g.d2);
    }
    if (!strcmp(type, "bool")) return v->kind == NMF_VALUE_BOOL;
    if (!strcmp(type, "bytes")) return v->kind == NMF_VALUE_BYTES;
    if (!strcmp(type, "int"))
        return (v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT32_MAX) ||
               (v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT32_MIN && v->as.signed_integer <= INT32_MAX);
    if (!strcmp(type, "float")) return fabs(nmf_doc_number(v)) <= FLT_MAX;
    if (!strcmp(type, "LightKind")) {
        const char *kind = nmf_doc_word(v);
        return !strcmp(kind,"point") || !strcmp(kind,"spot") || !strcmp(kind,"directional");
    }
    if (!strcmp(type, "byte") || !strcmp(type, "nibble"))
        return v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= (type[0] == 'b' ? 255u : 15u);
    if (!strcmp(type, "Primitive")) return !strcmp(nmf_doc_word(v), "cube");
    size_t width = !strcmp(type, "vec3") ? 3 : !strcmp(type, "matrix") ? 16 : !strcmp(type, "color") ? 4 : 0;
    if (width) {
        if (v->kind != NMF_VALUE_ARRAY || v->as.array.count != width) return false;
        for (size_t i = 0; i < width; ++i) {
            double x = nmf_doc_number(v->as.array.items[i]);
            if (!isfinite(x) || fabs(x) > FLT_MAX) return false;
            if (width == 4 && (x < 0 || x > 1)) return false;
            /* Entity matrices save four vectors of three components. */
            if (width == 16 && i % 4 == 3 && x != (i == 15 ? 1 : 0)) return false;
        }
        return true;
    }
    unsigned id = nmf_doc_native_class((nmf_text_t){type, strlen(type)});
    if (id)
        return v->kind == NMF_VALUE_NONE || reference(a, v, id);
    return false;
}

static bool only(const value_t *record, const char *const *keys, size_t n)
{
    if (record->kind != NMF_VALUE_RECORD)
        return false;
    for (size_t i = 0; i < record->as.record.count; ++i) {
        size_t j = 0;
        while (j < n && !nmf_text_is(record->as.record.fields[i].key, keys[j])) ++j;
        if (j == n) return false;
    }
    return true;
}

static bool is(const value_t *v, int kind)
{
    return v && (int)v->kind == kind;
}

static bool u32(const value_t *v)
{
    return is(v,NMF_VALUE_UNSIGNED) && v->as.unsigned_integer <= UINT32_MAX;
}

/* Section links and relocation offsets count words from the start of data. */
static void write_word(nmf_buffer_t *b, uint32_t word)
{
    uint8_t bytes[4] = {(uint8_t)word, (uint8_t)(word >> 8), (uint8_t)(word >> 16), (uint8_t)(word >> 24)};
    nmf_append(b, bytes, sizeof(bytes));
}

static uint32_t read_word(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t declared_plugin_target(const void *context, nmf_text_t name)
{
    return nmf_doc_index(context, name) != SIZE_MAX;
}

static bool plugin_reference(const value_t *v, nmf_buffer_t *binary, nmf_plugin_id_fn resolve,
                             const void *context)
{
    uint32_t id = 0;
    if (is(v, NMF_VALUE_REF)) {
        id = resolve(context, v->as.text);
        if (!id) return false;
    } else if (!is(v, NMF_VALUE_NONE)) return false;
    if (binary) write_word(binary, id);
    return true;
}

#include "plugin_state.inc"

bool nmf_plugin_project(unsigned id, const void *bytes, size_t size, nmf_buffer_t *text,
                        nmf_plugin_symbol_fn symbol, const void *context)
{
    /* Keep any raw fallback free of partially projected fields. */
    nmf_buffer_t body = {0};
    bool ok = plugin_body(id, bytes, size, &body, symbol, context, 0);
    if (body.failed) text->failed = true;
    if (ok) nmf_append(text, body.data, body.size);
    free(body.data);
    return ok && !text->failed;
}

static int compare_id(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

bool nmf_records_valid(const value_t *v)
{
    const char *keys[] = {"format","engine","mode","max_id","product","build","compression",
                          "managers","records","plugins","files"};
    if (!is(v,NMF_VALUE_RECORD) || v->as.record.count != COUNT(keys)) return false;
    for (size_t i = 0; i < COUNT(keys); ++i) {
        const value_t *x = field(v,keys[i]);
        if (i < 6 ? !u32(x) : !is(x,NMF_VALUE_ARRAY)) return false;
    }
    const value_t *c = field(v,"compression"), *objects = field(v,"records");
    if ((field(v,"format")->as.unsigned_integer != 8 && field(v,"format")->as.unsigned_integer != 9) || c->as.array.count != 4 ||
        !objects->as.array.count) return false;
    for (size_t i = 0; i < 4; ++i) {
        const value_t *n = c->as.array.items[i];
        if (!u32(n) || n->as.unsigned_integer > (i % 2 ? 3 : 9)) return false;
    }
    for (size_t i = 7; i < COUNT(keys); ++i) {
        const value_t *xs = field(v,keys[i]);
        for (size_t j = 0; j < xs->as.array.count; ++j) {
            const value_t *x = xs->as.array.items[j];
            if (!is(x,NMF_VALUE_RECORD) || x->as.record.count != (i == 8 ? 5 : 2)) return false;
            if (i <= 8 && !is(field(x,"chunk"),NMF_VALUE_BYTES)) return false;
            if (i == 7 && !is(field(x,"guid"),NMF_VALUE_GUID)) return false;
            if (i == 8 && (!u32(field(x,"index")) || field(x,"index")->as.unsigned_integer != j ||
                           !u32(field(x,"id")) || !field(x,"id")->as.unsigned_integer ||
                           !u32(field(x,"class")) || !field(x,"class")->as.unsigned_integer ||
                           !is(field(x,"name"),NMF_VALUE_BYTES))) return false;
            if (i == 9) {
                const value_t *gs = field(x,"guids");
                if (!u32(field(x,"category")) || !is(gs,NMF_VALUE_ARRAY)) return false;
                for (size_t k = 0; k < gs->as.array.count; ++k)
                    if (!is(gs->as.array.items[k],NMF_VALUE_GUID)) return false;
            }
            if (i == 10 && (!is(field(x,"name"),NMF_VALUE_BYTES) || !is(field(x,"data"),NMF_VALUE_BYTES)))
                return false;
        }
    }
    size_t n = objects->as.array.count;
    uint32_t *ids = calloc(n,sizeof(*ids));
    if (!ids) return false;
    for (size_t i = 0; i < n; ++i)
        ids[i] = field(objects->as.array.items[i],"id")->as.unsigned_integer & 0x7fffffffu;
    qsort(ids,n,sizeof(*ids),compare_id);
    bool valid = ids[0] != 0;
    for (size_t i = 1; i < n; ++i) valid &= ids[i-1] != ids[i];
    free(ids);
    return valid;
}

static bool metadata(const value_t *v, bool managers)
{
    if (!is(v,NMF_VALUE_ARRAY)) return false;
    for (size_t i = 0; i < v->as.array.count; ++i) {
        const value_t *x = v->as.array.items[i];
        if (!is(x,NMF_VALUE_RECORD) || x->as.record.count != 2) return false;
        if (managers) {
            const value_t *g = field(x,"guid");
            if (!is(g,NMF_VALUE_GUID) || !is(field(x,"chunk"),NMF_VALUE_BYTES)) return false;
            for (size_t j = 0; j < i; ++j)
                if (nmf_text_equal(g->as.text, field(v->as.array.items[j],"guid")->as.text)) return false;
        } else {
            const value_t *gs = field(x,"guids");
            if (!u32(field(x,"category")) || !is(gs,NMF_VALUE_ARRAY)) return false;
            for (size_t j = 0; j < gs->as.array.count; ++j)
                if (!is(gs->as.array.items[j],NMF_VALUE_GUID)) return false;
        }
    }
    return true;
}

static bool member(const nmf_ast_t *a, const value_t *v)
{
    const char *keys[] = {"object", "startup", "active", "reset", "initial_position", "initial_condition", "reserved"};
    if (!only(v, keys, COUNT(keys)) || !reference(a, field(v, "object"), NMF_DOC_SCENE_OBJECT))
        return false;
    const value_t *initial = field(v, "initial_position");
    const value_t *chunk = field(v,"initial_condition"), *reserved = field(v,"reserved");
    if ((chunk && (initial || !scalar(a,"bytes",chunk) || chunk->as.text.size < 16)) ||
        (reserved && (!scalar(a,"bytes",reserved) || reserved->as.text.size < 16))) return false;
    if (initial && (!reference(a, field(v, "object"), NMF_DOC_ENTITY) ||
                    !scalar(a, "vec3", initial))) return false;
    const value_t *start = field(v, "startup");
    const char *s = nmf_doc_word(start);
    return (!start || !strcmp(s, "activate") || !strcmp(s, "deactivate") || !strcmp(s, "leave") ||
            !strcmp(s, "default")) &&
           (!field(v, "reset") || scalar(a, "bool", field(v, "reset"))) &&
           (!field(v, "active") || scalar(a, "bool", field(v, "active")));
}

static bool list(const nmf_ast_t *a, const char *type, const value_t *v)
{
    if (v->kind != NMF_VALUE_ARRAY)
        return false;
    bool materials = !strcmp(type, "Textures");
    bool members = !strcmp(type, "Members");
    if (materials && v->as.array.count > 4) return false;
    for (size_t i = 0; i < v->as.array.count; ++i) {
        const value_t *item = v->as.array.items[i], *key = item;
        if (members) {
            if (!member(a, item)) return false;
            key = field(item, "object");
        } else if (!strcmp(type, "Files")) {
            const char *keys[] = {"name", "data"};
            key = field(item, "name");
            if (!only(item, keys, COUNT(keys)) || !scalar(a, "str", key) || !key->as.text.size ||
                !scalar(a, "bytes", field(item, "data"))) return false;
        } else if (materials) {
            if (!scalar(a, "Texture", item)) return false;
            continue; /* Multiple texture slots may share one identity. */
        } else if (!reference(a, item, !strcmp(type, "Scenes") ? NMF_DOC_SCENE : NMF_DOC_OBJECT))
            return false;
        for (size_t j = 0; j < i; ++j) {
            const value_t *other = v->as.array.items[j];
            if (members) other = field(other, "object");
            if (!strcmp(type, "Files")) other = field(other, "name");
            if (nmf_text_equal(key->as.text, other->as.text))
                return false;
        }
    }
    return true;
}

static bool table(const nmf_ast_t *a, const value_t *body)
{
    const value_t *columns = field(body, "columns"), *rows = field(body, "rows");
    if (!columns) return !rows;
    if (columns->kind != NMF_VALUE_ARRAY || !columns->as.array.count ||
        (rows && rows->kind != NMF_VALUE_ARRAY)) return false;
    for (size_t i = 0; i < columns->as.array.count; ++i) {
        const value_t *column = columns->as.array.items[i];
        const char *keys[] = {"name", "type", "guid"};
        const value_t *name = field(column, "name");
        const char *type = nmf_doc_word(field(column, "type"));
        bool parameter = !strcmp(type, "Parameter");
        const value_t *guid = field(column,"guid");
        if (parameter ? !scalar(a,"guid",guid) : guid != NULL) return false;
        if (!only(column, keys, COUNT(keys)) || !scalar(a, "str", name) || !name->as.text.size ||
            (strcmp(type, "int") && strcmp(type, "float") && strcmp(type, "str") && strcmp(type, "Object") && !parameter))
            return false;
        for (size_t j = 0; j < i; ++j)
            if (nmf_text_equal(field(columns->as.array.items[j], "name")->as.text, name->as.text))
                return false;
        for (size_t j = 0; rows && j < rows->as.array.count; ++j) {
            const value_t *row = rows->as.array.items[j];
            if (row->kind != NMF_VALUE_ARRAY || row->as.array.count != columns->as.array.count ||
                !scalar(a, type, row->as.array.items[i]))
                return false;
            const value_t *cell = row->as.array.items[i];
            if (parameter && cell->kind == NMF_VALUE_REF) {
                const root_t *p = a->roots[nmf_doc_index(a,cell->as.text)];
                const value_t *actual = field(p->as.object.fields,"guid");
                if (!is(actual,NMF_VALUE_GUID) || !nmf_text_equal(actual->as.text,guid->as.text)) return false;
            }
        }
    }
    return true;
}

static bool valid_fields(nmf_static_t *s, const nmf_ast_t *a, const root_t *r, unsigned id)
{
    const value_t *body = r->as.object.fields;
    for (size_t i = 0; i < body->as.record.count; ++i) {
        const nmf_ast_field_t *f = body->as.record.fields + i;
        const char *type = contract(id, f->key);
        const value_t *v = f->value;
        bool valid = false;
        if (type) {
            if (r->kind == NMF_ROOT_CLASS)
                valid = !strcmp(type, nmf_doc_word(v));
            else if (!strcmp(type,"Sections"))
                valid = !field(body,"chunk") && nmf_plugin_sections(id, v, NULL, declared_plugin_target, a);
            else if (!strcmp(type,"Managers") || !strcmp(type,"Plugins"))
                valid = metadata(v,!strcmp(type,"Managers"));
            else if (!strcmp(type, "Rows") || !strcmp(type, "Columns"))
                valid = v->kind == NMF_VALUE_ARRAY;
            else if (!strcmp(type, "Members") || !strcmp(type, "Files") || !strcmp(type, "Textures") ||
                     !strcmp(type, "Objects") || !strcmp(type, "Scenes"))
                valid = list(a, type, v);
            else
                valid = scalar(a, type, v);
        }
        if (!valid) {
            nmf_static_fail(s, v->span, "Invalid object field '%s' (expected %s)", f->key.data,
                            type ? type : "a field in the native class contract");
            return false;
        }
    }
    return true;
}

static bool constraints(const nmf_ast_t *a, const root_t *r)
{
    const value_t *body = r->as.object.fields;
    if (r->kind == NMF_ROOT_DOCUMENT) {
        const value_t *objects = field(body, "objects");
        size_t count = 0;
        for (size_t i = 0; i < a->root_count; ++i)
            count += a->roots[i]->kind == NMF_ROOT_OBJECT || a->roots[i]->kind == NMF_ROOT_SCRIPT;
        return !objects || objects->as.array.count == count;
    }
    if (field(body, "local_position") && field(body, "world_matrix"))
        return false;
    if (field(body, "texture") && field(body, "textures"))
        return false;
    if (r->as.object.class_id == NMF_DOC_TEXTURE) {
        const value_t *data = field(body, "rgba"), *file = field(body, "file");
        const value_t *w = field(body, "width"), *h = field(body, "height");
        if (!data) return !w && !h && (!file || file->as.text.size);
        return !file && w && h && w->kind == NMF_VALUE_UNSIGNED && h->kind == NMF_VALUE_UNSIGNED &&
               w->as.unsigned_integer && h->as.unsigned_integer &&
               w->as.unsigned_integer * h->as.unsigned_integer <= UINT32_MAX / 4 &&
               data->as.text.size == 8 * w->as.unsigned_integer * h->as.unsigned_integer;
    }
    const value_t *target = field(body, "target");
    if (target && target->kind == NMF_VALUE_REF && nmf_text_equal(target->as.text, r->name.text))
        return false;
    if (nmf_doc_derives(r->as.object.class_id, NMF_DOC_LIGHT)) {
        const value_t *color = field(body,"diffuse"), *range = field(body,"range");
        return (!range || (float)nmf_doc_number(range) > 0) &&
               (!color || nmf_doc_number(color->as.array.items[3]) == 1);
    }
    if (r->as.object.class_id == NMF_DOC_MATERIAL) {
        const value_t *power = field(body,"specular_power");
        return !power || nmf_doc_number(power) >= 0;
    }
    if (nmf_doc_derives(r->as.object.class_id, NMF_DOC_CAMERA)) {
        const value_t *fov = field(body, "fov"), *near = field(body, "near_plane"), *far = field(body, "far_plane");
        return (!fov || (nmf_doc_number(fov) > 0 && nmf_doc_number(fov) < 180)) &&
               (!near || (float)nmf_doc_number(near) > 0) &&
               (near ? (float)nmf_doc_number(near) : 0.1f) < (far ? (float)nmf_doc_number(far) : 1000.f);
    }
    if (r->as.object.class_id == NMF_DOC_MESH)
        return !(field(body, "primitive") && field(body, "obj")) &&
               (!field(body, "material") || field(body, "primitive") || field(body, "obj"));
    if (r->as.object.class_id == NMF_DOC_PARAMETER)
        return field(body,"guid") && (!!field(body,"value")+!!field(body,"data")+!!field(body,"reference") <= 1);
    if (r->as.object.class_id == NMF_DOC_ARRAY)
        return table(a, body);
    if (r->as.object.class_id == NMF_DOC_GROUP) {
        const value_t *members = field(body, "members");
        for (size_t i = 0; members && i < members->as.array.count; ++i)
            if (!reference(a, members->as.array.items[i], NMF_DOC_BE) ||
                nmf_text_equal(members->as.array.items[i]->as.text, r->name.text))
                return false;
    }
    return true;
}

#include "private_fields.inc"

static void check_classes(nmf_static_t *s, const nmf_sources_t *sources, size_t unit, nmf_ast_t *a)
{
    const nmf_ast_t *source = sources->units[unit].tree;
    s->source = &source->source;
    for (size_t i = 0; i < source->root_count; ++i) {
        const root_t *r = source->roots[i];
        if (r->kind != NMF_ROOT_CLASS) continue;
        unsigned id = schema_id(r), known = nmf_doc_native_class(r->name.text);
        unsigned base = resolve(sources, unit, r->as.object.type);
        if ((!nmf_doc_class_name(id) && !nmf_plugin_class(id)) || (known && id != known) ||
            (r->as.object.type.name.text.size && (!nmf_doc_derives(id, base) || base == id))) {
            nmf_static_fail(s, r->span, "Invalid native class ID or base for '%s'", r->name.text.data);
            return;
        }
        for (size_t j = 0; j < i; ++j)
            if (source->roots[j]->kind == NMF_ROOT_CLASS && nmf_text_equal(r->name.text, source->roots[j]->name.text)) {
                nmf_static_fail(s, r->span, "Duplicate extern class '%s'", r->name.text.data);
                return;
            }
        if (nmf_ast_attribute(r, "section")) {
            if (!private_schema(r))
                nmf_static_fail(s, r->span, "Invalid plugin field contract for '%s'", r->name.text.data);
            if (s->failed) return;
        } else if (!valid_fields(s, a, r, id)) return;
    }
}

static bool relationships(nmf_static_t *s, const nmf_ast_t *a)
{
    /* Count incoming group edges for topological cycle detection, and
     * bind each Scene to at most one Level. */
    size_t n = a->root_count;
    size_t *incoming = nmf_static_alloc(s, n * sizeof(*incoming));
    size_t *queue = nmf_static_alloc(s, n * sizeof(*queue));
    bool *assigned = nmf_static_alloc(s, n * sizeof(*assigned));
    if (!incoming || !queue || !assigned) return false;
    for (size_t i = 0; i < n; ++i) {
        const root_t *r = a->roots[i];
        if (r->kind != NMF_ROOT_OBJECT) continue;
        const value_t *body = r->as.object.fields, *members = field(body, "members");
        if (r->as.object.class_id == NMF_DOC_GROUP) {
            for (size_t j = 0; members && j < members->as.array.count; ++j)
                ++incoming[nmf_doc_index(a, members->as.array.items[j]->as.text)];
        } else if (r->as.object.class_id == NMF_DOC_SCENE) {
            const value_t *camera = field(body, "camera");
            bool found = !camera || camera->kind == NMF_VALUE_NONE;
            for (size_t j = 0; members && j < members->as.array.count; ++j) {
                const value_t *ref = field(members->as.array.items[j], "object");
                if (nmf_text_equal(ref->as.text, r->name.text)) return false;
                if (!found && nmf_text_equal(camera->as.text, ref->as.text)) found = true;
            }
            if (!found) return false;
        } else if (r->as.object.class_id == NMF_DOC_LEVEL) {
            const value_t *list = field(body, "scenes"), *current = field(body, "scene");
            bool found = !current || current->kind == NMF_VALUE_NONE;
            size_t count = list ? list->as.array.count : !found;
            for (size_t j = 0; j < count; ++j) {
                const value_t *scene = list ? list->as.array.items[j] : current;
                size_t k = nmf_doc_index(a, scene->as.text);
                if (assigned[k]) return false;
                assigned[k] = true;
                if (!found && nmf_text_equal(current->as.text, scene->as.text)) found = true;
            }
            if (!found) return false;
        }
    }
    size_t end = 0;
    for (size_t i = 0; i < n; ++i) if (!incoming[i]) queue[end++] = i;
    for (size_t i = 0; i < end; ++i) {
        const root_t *r = a->roots[queue[i]];
        if (r->kind != NMF_ROOT_OBJECT || r->as.object.class_id != NMF_DOC_GROUP) continue;
        const value_t *members = field(r->as.object.fields, "members");
        for (size_t j = 0; members && j < members->as.array.count; ++j) {
            size_t k = nmf_doc_index(a, members->as.array.items[j]->as.text);
            if (!--incoming[k]) queue[end++] = k;
        }
    }
    return end == n;
}

const nmf_document_hooks_t nmf_document_hooks = {.indexed = nmf_has_indexed_document, .check = nmf_doc_check,
                                                  .class_id = resolve, .derives = nmf_doc_derives,
                                                  .parameter_class = NMF_DOC_PARAMETER};

void nmf_doc_check(nmf_static_t *s, const nmf_sources_t *sources, nmf_ast_t *a)
{
    const nmf_ast_t *source = sources->units[0].tree;
    for (size_t i = 0; i < sources->count && !s->failed; ++i)
        check_classes(s, sources, i, a);
    s->source = &source->source;
    if (s->failed) return;
    nmf_span_t site;
    const char *why = nmf_doc_edit_error(a, &site);
    if (why) {
        nmf_static_fail(s, site, "%s", why);
        return;
    }
    if (!nmf_doc_authored(a)) return;
    for (size_t i = 0; i < a->root_count; ++i) {
        root_t *r = a->roots[i];
        if (r->kind == NMF_ROOT_OBJECT)
            r->as.object.class_id = resolve(sources, r->site ? r->site->unit : 0, r->as.object.type);
    }
    unsigned format = private_format(a);
    /* Keep declared identities and field spans before private sections and
     * indexed scripts replace the authored representation. */
    if (s->facts)
        for (size_t i = 0; i < a->root_count && !s->failed; ++i) {
            const root_t *r = a->roots[i];
            if (r->kind == NMF_ROOT_DOCUMENT || r->kind == NMF_ROOT_OBJECT)
                nmf_fact_object(s, r, format);
        }
    for (size_t i = 0; i < a->root_count; ++i) {
        root_t *r = a->roots[i];
        if (r->kind != NMF_ROOT_OBJECT || !nmf_plugin_class(r->as.object.class_id)) continue;
        const root_t *schema = schema_for(sources, r->site ? r->site->unit : 0, r->as.object.type);
        if (schema && nmf_ast_attribute(schema, "section") && !lower_private(s,a,r,schema,format))
            return;
    }
    if (nmf_indexed_lower(s, a, sources)) return;
    bool document = false;
    for (size_t i = 0; i < a->root_count; ++i) {
        root_t *r = a->roots[i];
        if (sources->linked) s->source = r->origin;
        if (r->kind == NMF_ROOT_DOCUMENT && !document) {
            document = true;
            continue;
        }
        if (r->kind != NMF_ROOT_OBJECT && r->kind != NMF_ROOT_SCRIPT) {
            nmf_static_fail(s, r->span, "A new document cannot mix anchored roots, overlays or duplicate documents");
            return;
        }
        if (nmf_doc_index(a, r->name.text) != i) {
            nmf_static_fail(s, r->span, "Duplicate document symbol '%s'", r->name.text.data);
            return;
        }
        if (r->kind == NMF_ROOT_OBJECT) {
            unsigned id = r->as.object.class_id;
            if (!id || id == NMF_DOC_OBJECT || id == NMF_DOC_SCRIPT || id == NMF_DOC_SCENE_OBJECT ||
                id == NMF_DOC_ANIMATION || id == NMF_DOC_KEYED_ANIMATION ||
                id == NMF_DOC_SOUND || id == NMF_DOC_WAVE_SOUND) {
                nmf_static_fail(s, r->span, "Unknown or non-constructible class '%s'", r->as.object.type.name.text.data);
                return;
            }
        }
    }
    for (size_t i = 0; i < a->root_count; ++i) {
        root_t *r = a->roots[i];
        if (sources->linked) s->source = r->origin;
        if (r->kind == NMF_ROOT_SCRIPT) {
            nmf_ast_name_t owner = r->as.script.owner_symbol;
            size_t j = nmf_doc_index(a, owner.text);
            const nmf_ast_attribute_t *state = nmf_ast_attribute(r, "behavior_state");
            size_t allowed = (state != NULL) + (nmf_ast_attribute(r, "name") != NULL);
            if (r->as.script.owner->as.unsigned_integer || r->attribute_count > allowed ||
                (owner.text.size && (j == SIZE_MAX || a->roots[j]->kind != NMF_ROOT_OBJECT ||
                 !nmf_doc_derives(a->roots[j]->as.object.class_id, NMF_DOC_BE)))) {
                nmf_static_fail(s, r->span, "Invalid new document script owner");
                return;
            }
            continue;
        }
        if (r->kind == NMF_ROOT_DOCUMENT && field(r->as.object.fields, "records")) {
            if (a->root_count != 1 || !nmf_records_valid(r->as.object.fields))
                nmf_static_fail(s,r->span,"Invalid detached document records, IDs or order");
            return;
        }
        if (!valid_fields(s, a, r, r->as.object.class_id)) return;
        if (!constraints(a, r)) {
            nmf_static_fail(s, r->span, "Invalid fields, dimensions or relationships in '%s'",
                            r->site ? r->site->spelling.data : r->name.text.size ? r->name.text.data : "document");
            return;
        }
    }
    if (!relationships(s, a)) {
        nmf_static_fail(s, a->roots[0]->span, "Invalid level/scene membership or cycle in groups");
        return;
    }
    for (size_t i = 0; i < a->root_count; ++i) {
        const root_t *r = a->roots[i];
        for (size_t n = 0; r->kind == NMF_ROOT_OBJECT; ++n) {
            const value_t *v = field(r->as.object.fields, "parent");
            if (!v || v->kind == NMF_VALUE_NONE) break;
            if (n >= a->root_count) {
                nmf_static_fail(s, v->span, "Cycle in entity parents");
                return;
            }
            r = a->roots[nmf_doc_index(a, v->as.text)];
        }
    }
}
