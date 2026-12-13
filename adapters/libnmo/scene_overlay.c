#include "scene_overlay.h"
#include "../../src/language/objects.h"
#include "object/builtin/nmo_camera_schemas.h"
#include "object/builtin/nmo_light_schemas.h"
#include "object/builtin/nmo_material_schemas.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/language/selector.h"
#include "format/nmo_chunk_api.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include "document/nmo_document_edit.h"

/* A plan is replayed on a fresh repository. Keep file identities and
 * verified offsets, never pointers into a particular load of the base. */
typedef enum {
    SCENE_FLAGS,
    INITIAL_POSITION,
    FOV,
    NEAR_PLANE,
    FAR_PLANE,
    MATRIX,
    MOVEABLE,
    RANGE,
    POWER,
    DIFFUSE,
    AMBIENT,
    SPECULAR,
    EMISSIVE,
    MODES,
    FLAGS
} field_t;

typedef struct nmf_object_field_edit {
    uint32_t object_file_id, member_file_id;
    uint32_t old_word, new_word, assigned;
    size_t word_offset, component, child_index;
    field_t field;
} edit_t;

typedef struct {
    const nmo_object_repository_t *repo;
    nmf_plan_t *plan;
    size_t capacity;
    nmf_report_t *report;
    nmo_arena_t *arena;
} planner_t;

typedef struct scene_member {
    nmo_chunk_t *chunk;
    nmo_scene_object_desc_t *descs;
    size_t count, index;
} scene_member_t;

static nmo_object_t *by_file(const nmo_object_repository_t *repo, uint32_t file_id)
{
    nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, file_id);
    return object && object->file_id == file_id ? object : NULL;
}

static bool bind(const nmo_object_repository_t *repo, const edit_t *edit, scene_member_t *out)
{
    const nmo_object_t *scene = by_file(repo, edit->object_file_id);
    const nmo_object_t *member = by_file(repo, edit->member_file_id);
    if (!scene || scene->class_id != NMO_CID_SCENE || !scene->state || !member)
        return false;
    const nmo_scene_state_t *state = scene->state;
    nmo_scene_object_desc_t *descs = state->object_descs.data;
    size_t count = state->object_descs.count, index = count;
    if (!descs)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (nmo_ref_runtime_id(&descs[i].ref) != member->id)
            continue;
        if (index != count)
            return false;
        index = i;
    }
    if (index == count)
        return false;
    *out = (scene_member_t){scene->chunk, descs, count, index};
    return true;
}

/* Modern SCENENEWDATA ends in one native DWORD of flags per descriptor in
 * saved order. Keep the original chunk and verify that its lane agrees with
 * the decoded lane before authorizing a word for mutation. */
static nmo_status_t word_offset(const scene_member_t *member, size_t *out)
{
    const nmo_chunk_t *chunk = member->chunk;
    if (!chunk || !chunk->data.data || chunk->is_compressed || chunk->data_version < 8 ||
        chunk->data_version > NMO_CHUNK_DATA_VERSION_CURRENT)
        return NMO_ERR_NOT_SUPPORTED;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_chunk_t reader = *chunk; /* Borrow the payload with a private read cursor. */
    reader.arena = arena;
    reader.parser_state = NULL;
    nmo_status_t status = nmo_chunk_start_read(&reader);
    size_t size = 0;
    if (status == NMO_OK)
        status = nmo_chunk_seek_identifier_with_size(&reader, CK_STATESAVE_SCENENEWDATA, &size);
    size_t start = nmo_chunk_get_position(&reader);
    if (status == NMO_OK) {
        const uint32_t *data = chunk->data.data;
        if (start > chunk->data.count || size > chunk->data.count - start || size < 2 ||
            member->count > size - 2 || data[start + 1] != member->count)
            status = NMO_ERR_INVALID_FORMAT;
        else {
            size_t flags = start + size - member->count;
            for (size_t i = 0; i < member->count; ++i)
                if (data[flags + i] != member->descs[i].flags) {
                    status = NMO_ERR_INVALID_FORMAT;
                    break;
                }
            if (status == NMO_OK)
                *out = flags + member->index;
        }
    }
    nmo_arena_destroy(arena);
    return status;
}

nmo_status_t nmf_stored_object(const nmo_object_repository_t *repo, const nmf_ast_root_t *root,
                               const char *sha, const nmf_ast_expr_t *expr, const char *kind,
                               nmo_object_t **out, nmf_report_t *report)
{
    const nmf_ast_argument_t *arg = nmf_selector_argument(expr, kind);
    const char *name = nmf_selector_name(arg);
    uint32_t id = nmf_selector_stored_id(arg);
    if (id || root->attribute_count)
        NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(root, sha, report));
    nmo_object_t *o = id ? by_file(repo, id) : NULL;
    for (size_t i = 0; name && i < nmo_object_repository_get_count(repo); ++i) {
        nmo_object_t *candidate = nmo_object_repository_get_by_index(repo, i);
        if (!candidate->name || strcmp(candidate->name, name))
            continue;
        if (o)
            return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: ambiguous object name '%s'",
                             name);
        o = candidate;
    }
    if (!o || !o->file_id)
        return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: expected one stored %s", kind);
    *out = o;
    return NMO_OK;
}

static nmo_status_t invalid(planner_t *p, const char *what)
{
    return nmf_error(p->report, NMO_ERR_INVALID_ARGUMENT, "E_FLOW_OBJECT: %s", what);
}

static bool section(planner_t *p, const nmo_chunk_t *chunk, uint32_t tag, size_t length, size_t *start)
{
    if (!chunk || !chunk->data.data || chunk->is_compressed ||
        chunk->data_version > NMO_CHUNK_DATA_VERSION_CURRENT)
        return false;
    nmo_chunk_t reader = *chunk;
    reader.arena = p->arena;
    reader.parser_state = NULL;
    size_t words = 0;
    if (nmo_chunk_start_read(&reader) != NMO_OK ||
        nmo_chunk_seek_identifier_with_size(&reader, tag, &words) != NMO_OK)
        return false;
    *start = nmo_chunk_get_position(&reader);
    return *start <= chunk->data.count && words <= chunk->data.count - *start && words >= length;
}

/* Each member contributes an initial and a reserved child. Walk their
 * declared lengths up to the flags lane, never search for a matching value.
 * Accept a CK2 child only when its entire data area matches the decoded one. */
static bool initial_offset(planner_t *p, const scene_member_t *m, size_t flags, edit_t *edit)
{
    const nmo_chunk_t *child = m->descs[m->index].initial_value;
    size_t start, matrix;
    if (!child || child->class_id != NMF_DOC_ENTITY ||
        !section(p, child, CK_STATESAVE_3DENTITYNDATA, 14, &matrix) ||
        !section(p, m->chunk, CK_STATESAVE_SCENENEWDATA, 4, &start))
        return false;
    const uint32_t *data = m->chunk->data.data;
    size_t end = flags - m->index;
    if (start >= end || end - start < 4 + m->count || data[start + 2] != m->count ||
        data[start + 3 + m->count] != 2 * m->count)
        return false;
    size_t at = start + 4 + m->count;
    const uint32_t *refs = m->chunk->chunk_refs.data;
    if (!refs || m->chunk->chunk_refs.count < 2 || refs[0] != UINT32_MAX || refs[1] != at - 1)
        return false;
    size_t cached = 0;
    for (size_t i = 0; i < m->count * 2; ++i) {
        if (at >= end || data[at] > end - at - 1)
            return false;
        if (i == 2 * m->index) {
            if (data[at] < 7 || data[at + 1] != child->class_id || data[at + 3] != child->data.count ||
                child->data.count > data[at] - 7 ||
                memcmp(data + at + 8, child->data.data, child->data.count * sizeof(uint32_t)))
                return false;
            edit->child_index = cached;
            edit->component = matrix + 11;
            edit->word_offset = at + 8 + edit->component;
        }
        if (data[at])
            ++cached;
        at += 1 + (size_t)data[at];
    }
    return at == end;
}

typedef struct {
    uint32_t *saved, *cached;
    void *state;
    size_t size;
} binding_t;

/* Get the independently decoded counterpart of the retained word. */
static bool bind_field(const nmo_object_repository_t *repo, const edit_t *e, uint32_t expected, binding_t *b)
{
    nmo_object_t *o = by_file(repo, e->object_file_id);
    if (!o || !o->state || !o->chunk || !o->chunk->data.data || e->word_offset >= o->chunk->data.count)
        return false;
    b->saved = (uint32_t *)o->chunk->data.data + e->word_offset;
    if (*b->saved != expected)
        return false;
    b->cached = NULL;
    b->size = sizeof(expected);
    if (e->field == SCENE_FLAGS || e->field == INITIAL_POSITION) {
        scene_member_t m;
        if (!bind(repo, e, &m))
            return false;
        nmo_scene_object_desc_t *desc = m.descs + m.index;
        if (e->field == SCENE_FLAGS)
            b->state = &desc->flags;
        else {
            nmo_chunk_t *child = desc->initial_value;
            if (!child || !child->data.data || e->component >= child->data.count)
                return false;
            b->state = (uint32_t *)child->data.data + e->component;
            /* Loading also materializes a separate child cache from the
             * relocation sequence, omitting null entries. Keep all three
             * representations in sync, even for identical sibling states. */
            if (e->child_index >= o->chunk->chunks.count || !o->chunk->chunks.data)
                return false;
            nmo_chunk_t *cached = ((nmo_chunk_t **)o->chunk->chunks.data)[e->child_index];
            if (!cached || cached->class_id != child->class_id || !cached->data.data ||
                cached->data.count != child->data.count ||
                memcmp(cached->data.data, child->data.data, child->data.count * sizeof(uint32_t)))
                return false;
            b->cached = (uint32_t *)cached->data.data + e->component;
        }
    } else if (e->field >= POWER) {
        if (o->class_id != NMF_DOC_MATERIAL)
            return false;
        nmo_material_state_t *m = o->state;
        if (e->field == POWER)
            b->state = &m->power;
        else if (e->field == FLAGS || e->field == MODES) {
            b->state = m;
            b->size = sizeof(*m);
            return e->field == MODES ? nmo_material_packed_modes(m) == expected
                                     : (nmo_material_packed_flags(m) ^ expected) == (expected & 0x00f0f000u);
        } else {
            nmo_color_t *colors[] = {&m->diffuse, &m->ambient, &m->specular, &m->emissive};
            b->state = colors[e->field - DIFFUSE];
            b->size = sizeof(nmo_color_t);
            return nmo_material_color_argb(b->state) == expected;
        }
    } else if (e->field == RANGE) {
        if (!nmf_doc_derives(o->class_id, NMF_DOC_LIGHT))
            return false;
        b->state = &((nmo_light_state_t *)o->state)->light_data.range;
    } else if (e->field == MATRIX || e->field == MOVEABLE) {
        if (!nmf_doc_derives(o->class_id, NMF_DOC_ENTITY) || e->component >= 16)
            return false;
        nmo_3dentity_state_t *entity = o->state;
        b->state = e->field == MATRIX ? (void *)&entity->world_matrix[e->component]
                                      : (void *)&entity->moveable_flags;
    } else {
        if (!nmf_doc_derives(o->class_id, NMF_DOC_CAMERA))
            return false;
        nmo_camera_state_t *camera = o->state;
        b->state = e->field == FOV          ? &camera->fov
                   : e->field == NEAR_PLANE ? &camera->near_plane
                                            : &camera->far_plane;
    }
    return !memcmp(b->state, &expected, sizeof(expected));
}

static void set_word(const binding_t *b, field_t field, uint32_t word)
{
    *b->saved = word;
    if (b->cached)
        *b->cached = word;
    if (field == FLAGS)
        nmo_material_set_packed_flags(b->state, word);
    else if (field == MODES)
        nmo_material_set_packed_modes(b->state, word);
    else if (field >= DIFFUSE && field <= EMISSIVE)
        nmo_color_from_argb32(word, b->state);
    else
        memcpy(b->state, &word, sizeof(word));
}

/* Resolve aliases to the same physical word before checking conflicts.
 * Related flags can share a word. Implicit native side effects (e.g. two
 * blend factors both enable blending) may set the same bit twice. */
static nmo_status_t queue(planner_t *p, edit_t e, uint32_t mask, uint32_t bits, bool implicit)
{
    nmf_plan_t *plan = p->plan;
    /* The homogeneous column has no saved word. Track these components
     * together by mask until unchanged entries are discarded. */
    if (e.word_offset != SIZE_MAX) {
        const nmo_object_t *o = by_file(p->repo, e.object_file_id);
        if (!o || !o->chunk || !o->chunk->data.data || e.word_offset >= o->chunk->data.count)
            return NMO_ERR_NOT_SUPPORTED;
        e.old_word = ((uint32_t *)o->chunk->data.data)[e.word_offset];
        binding_t bound;
        if (!bind_field(p->repo, &e, e.old_word, &bound))
            return NMO_ERR_NOT_SUPPORTED;
    }
    for (size_t i = 0; i < plan->object_field_count; ++i) {
        edit_t *other = plan->object_fields + i;
        if (other->object_file_id != e.object_file_id || other->word_offset != e.word_offset)
            continue;
        if (other->field != e.field || other->member_file_id != e.member_file_id ||
            ((other->assigned & mask) && (!implicit || ((other->new_word ^ bits) & mask))))
            return invalid(p, "overlapping field assignments");
        other->assigned |= mask;
        other->new_word = (other->new_word & ~mask) | (bits & mask);
        return NMO_OK;
    }
    if (plan->object_field_count == p->capacity) {
        size_t capacity = p->capacity ? 2 * p->capacity : 8;
        if (capacity > SIZE_MAX / sizeof(e))
            return NMO_ERR_NOMEM;
        edit_t *grown = realloc(plan->object_fields, capacity * sizeof(e));
        if (!grown)
            return NMO_ERR_NOMEM;
        p->capacity = capacity;
        plan->object_fields = grown;
    }
    e.new_word = (e.old_word & ~mask) | (bits & mask);
    e.assigned = mask;
    plan->object_fields[plan->object_field_count++] = e;
    return NMO_OK;
}

static nmo_status_t scalar(planner_t *p, edit_t e, float x)
{
    if (!isfinite(x))
        return invalid(p, "expected a finite number");
    uint32_t word;
    memcpy(&word, &x, sizeof(word));
    return queue(p, e, UINT32_MAX, word, false);
}

static nmo_status_t scene_plan(planner_t *p, nmo_object_t *scene, nmo_object_t *member, nmf_text_t key,
                               const nmf_ast_expr_t *rhs)
{
    edit_t e = {.object_file_id = scene->file_id, .member_file_id = member->file_id, .field = SCENE_FLAGS};
    scene_member_t bound;
    if (!bind(p->repo, &e, &bound))
        return nmf_error(p->report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_BINDING: Scene file_id=%u needs one descriptor for member file_id=%u",
                         e.object_file_id, e.member_file_id);
    NMO_RETURN_IF_ERROR(word_offset(&bound, &e.word_offset));
    const nmf_ast_value_t *v = rhs->kind == NMF_EXPR_VALUE ? rhs->as.value : NULL;
    if (nmf_text_is(key, "initial_position")) {
        if (!v || v->kind != NMF_VALUE_ARRAY || v->as.array.count != 3)
            return invalid(p, "expected an initial position with three components");
        if (!nmf_doc_derives(member->class_id, NMF_DOC_ENTITY) ||
            !initial_offset(p, &bound, e.word_offset, &e))
            return NMO_ERR_NOT_SUPPORTED;
        e.field = INITIAL_POSITION;
        for (size_t i = 0; i < 3; ++i, ++e.word_offset, ++e.component)
            NMO_RETURN_IF_ERROR(scalar(p, e, (float)nmf_doc_number(v->as.array.items[i])));
        return NMO_OK;
    }
    if (nmf_text_is(key, "active") || nmf_text_is(key, "reset")) {
        if (!v || v->kind != NMF_VALUE_BOOL)
            return invalid(p, "expected a boolean scene flag");
        uint32_t mask = nmf_text_is(key, "active") ? CK_SCENEOBJECT_ACTIVE : CK_SCENEOBJECT_START_RESET;
        return queue(p, e, mask, v->as.boolean ? mask : 0, false);
    }
    if (!nmf_text_is(key, "startup"))
        return NMO_ERR_NOT_SUPPORTED;
    if (rhs->kind != NMF_EXPR_PATH || rhs->as.path.count)
        return invalid(p, "expected a startup policy");
    nmf_text_t policy = rhs->as.path.name.text;
    uint32_t mask =
        CK_SCENEOBJECT_START_ACTIVATE | CK_SCENEOBJECT_START_DEACTIVATE | CK_SCENEOBJECT_START_LEAVE;
    uint32_t old = bound.descs[bound.index].flags & mask;
    if (old && (old & (old - 1)))
        return invalid(p, "conflicting saved scene startup flags");
    uint32_t bits;
    if (nmf_text_is(policy, "activate"))
        bits = CK_SCENEOBJECT_START_ACTIVATE;
    else if (nmf_text_is(policy, "deactivate"))
        bits = CK_SCENEOBJECT_START_DEACTIVATE;
    else if (nmf_text_is(policy, "leave"))
        bits = CK_SCENEOBJECT_START_LEAVE;
    else if (nmf_text_is(policy, "default"))
        bits = 0;
    else
        return invalid(p, "unknown startup policy");
    return queue(p, e, mask, bits, false);
}

static nmo_status_t material_plan(planner_t *p, const nmo_object_t *o, nmf_text_t key,
                                  const nmf_ast_value_t *v)
{
    size_t start;
    if (!o->chunk || o->chunk->data_version < 5 || !section(p, o->chunk, CK_STATESAVE_MATDATA, 9, &start))
        return NMO_ERR_NOT_SUPPORTED;
    edit_t e = {.object_file_id = o->file_id};
    if (nmf_text_is(key, "specular_power")) {
        float power = (float)nmf_doc_number(v);
        if (power < 0)
            return invalid(p, "negative specular power");
        e.field = POWER;
        e.word_offset = start + 4;
        return scalar(p, e, power);
    }
    const char *colors[] = {"diffuse", "ambient", "specular", "emissive"};
    for (size_t i = 0; i < 4; ++i) {
        if (!nmf_text_is(key, colors[i]))
            continue;
        if (!v || v->kind != NMF_VALUE_ARRAY || v->as.array.count != 4)
            return invalid(p, "expected four material color components");
        float f[4];
        for (size_t j = 0; j < 4; ++j) {
            double x = nmf_doc_number(v->as.array.items[j]);
            if (!(x >= 0 && x <= 1))
                return invalid(p, "color component outside [0,1]");
            f[j] = (float)x;
        }
        nmo_color_t c = {f[0], f[1], f[2], f[3]};
        e.field = (field_t)(DIFFUSE + i);
        e.word_offset = start + i;
        /* Authoring rounds to the nearest byte. The storage encoder
         * truncates colors which have already been quantized. */
        return queue(p, e, UINT32_MAX, nmo_color_to_argb32(&c), false);
    }
    static const struct {
        const char *name;
        field_t field;
        unsigned shift, max;
    } fields[] = {{"two_sided", FLAGS, 0, 1},           {"z_write", FLAGS, 1, 1},
                  {"alpha_ref", FLAGS, 24, 255},        {"alpha_func", FLAGS, 16, 15},
                  {"texture_blend", MODES, 0, 15},      {"min_filter", MODES, 4, 15},
                  {"mag_filter", MODES, 8, 15},         {"source_blend", MODES, 12, 15},
                  {"destination_blend", MODES, 16, 15}, {"wrap", MODES, 28, 15}};
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
        if (!nmf_text_is(key, fields[i].name))
            continue;
        bool boolean = fields[i].max == 1;
        if (!v || (boolean ? v->kind != NMF_VALUE_BOOL
                           : v->kind != NMF_VALUE_UNSIGNED || v->as.unsigned_integer > fields[i].max))
            return invalid(p, "invalid material render setting");
        uint32_t bits = boolean ? v->as.boolean : v->as.unsigned_integer;
        e.field = fields[i].field;
        e.word_offset = start + (e.field == MODES ? 7 : 8);
        NMO_RETURN_IF_ERROR(queue(p, e, fields[i].max << fields[i].shift, bits << fields[i].shift, false));
        /* Mirror the native render setter's implicit enable bits. */
        e.field = FLAGS;
        e.word_offset = start + 8;
        if (nmf_text_is(key, "source_blend") || nmf_text_is(key, "destination_blend"))
            return queue(p, e, 8, 8, true);
        if (nmf_text_is(key, "alpha_func") && bits != VXCMP_ALWAYS)
            return queue(p, e, 16, 16, true);
        return NMO_OK;
    }
    return NMO_ERR_NOT_SUPPORTED;
}

static nmo_status_t matrix_plan(planner_t *p, const nmo_object_t *o, const nmf_ast_expr_t *target,
                                const nmf_ast_value_t *v)
{
    size_t start;
    if (!nmf_doc_derives(o->class_id, NMF_DOC_ENTITY) ||
        !section(p, o->chunk, CK_STATESAVE_3DENTITYNDATA, 14, &start))
        return NMO_ERR_NOT_SUPPORTED;
    bool changed = false;
    size_t first = 0, end = 16;
    if (target->as.path.count) {
        const nmf_ast_postfix_t *step = target->as.path.postfix;
        if (target->as.path.count != 1 || step->kind != NMF_POSTFIX_INDEX ||
            step->as.index->kind != NMF_EXPR_VALUE || step->as.index->as.value->kind != NMF_VALUE_UNSIGNED ||
            step->as.index->as.value->as.unsigned_integer >= 16)
            return invalid(p, "invalid world matrix index");
        first = step->as.index->as.value->as.unsigned_integer;
        end = first + 1;
    } else if (!v || v->kind != NMF_VALUE_ARRAY || v->as.array.count != 16) {
        return invalid(p, "expected a 16-component world matrix");
    }
    edit_t e = {.object_file_id = o->file_id, .field = MATRIX};
    for (size_t i = first; i < end; ++i) {
        double x = nmf_doc_number(target->as.path.count ? v : v->as.array.items[i]);
        if (i % 4 == 3) {
            if (x != (i == 15 ? 1 : 0))
                return invalid(p, "invalid homogeneous matrix component");
            e.word_offset = SIZE_MAX;
            NMO_RETURN_IF_ERROR(queue(p, e, 1u << i, 0, false));
            continue;
        }
        e.component = i;
        e.word_offset = start + 2 + 3 * (i / 4) + i % 4;
        NMO_RETURN_IF_ERROR(scalar(p, e, (float)x));
        const nmo_3dentity_state_t *entity = o->state;
        float next = (float)x;
        changed |= memcmp(&next, &entity->world_matrix[i], sizeof(next)) != 0;
    }
    if (!changed)
        return NMO_OK;
    /* SetWorldMatrix invalidates the world-aligned optimization. */
    e.field = MOVEABLE;
    e.component = 0;
    e.word_offset = start + 1;
    return queue(p, e, VX_MOVEABLE_WORLDALIGNED, 0, true);
}

static nmo_status_t prepare(planner_t *p, const nmf_ast_root_t *r, const char *sha, nmo_object_t *o,
                            const nmf_ast_argument_t *update)
{
    const nmf_ast_expr_t *t = update->key, *rhs = update->value;
    if (t->kind != NMF_EXPR_PATH || t->as.path.base || t->as.path.name.quoted)
        return NMO_ERR_NOT_SUPPORTED;
    const nmf_ast_value_t *v = rhs->kind == NMF_EXPR_VALUE ? rhs->as.value : NULL;
    nmf_text_t key = t->as.path.name.text;
    if (nmf_text_is(key, "member") && t->as.path.count == 2 &&
        t->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER) {
        nmf_ast_expr_t selector = *t;
        selector.as.path.count = 1;
        nmo_object_t *member = NULL;
        NMO_RETURN_IF_ERROR(nmf_stored_object(p->repo, r, sha, &selector, "member", &member, p->report));
        return scene_plan(p, o, member, t->as.path.postfix[1].as.member.text, rhs);
    }
    if (nmf_text_is(key, "world_matrix"))
        return matrix_plan(p, o, t, v);
    if (t->as.path.count)
        return NMO_ERR_NOT_SUPPORTED;
    if (o->class_id == NMF_DOC_MATERIAL)
        return material_plan(p, o, key, v);
    edit_t e = {.object_file_id = o->file_id};
    float number = (float)nmf_doc_number(v);
    if (nmf_text_is(key, "range") && nmf_doc_derives(o->class_id, NMF_DOC_LIGHT)) {
        if (number <= 0)
            return invalid(p, "expected positive light range");
        if (!o->chunk || o->chunk->data_version < 5 ||
            !section(p, o->chunk, CK_STATESAVE_LIGHTDATA, 6, &e.word_offset))
            return NMO_ERR_NOT_SUPPORTED;
        e.word_offset += 5;
        e.field = RANGE;
        return scalar(p, e, number);
    }
    if (nmf_text_is(key, "fov"))
        e.field = FOV;
    else if (nmf_text_is(key, "near_plane"))
        e.field = NEAR_PLANE;
    else if (nmf_text_is(key, "far_plane"))
        e.field = FAR_PLANE;
    else
        return NMO_ERR_NOT_SUPPORTED;
    if (!nmf_doc_derives(o->class_id, NMF_DOC_CAMERA) || !o->state)
        return nmf_error(p->report, NMO_ERR_INVALID_STATE, "E_FLOW_BINDING: expected one Camera");
    if (number <= 0 || (e.field == FOV && (number >= 180 || number * 0.01745329251994329577f <= 0)))
        return invalid(p, "invalid camera setting");
    const nmo_camera_state_t *camera = o->state;
    bool combined = camera->has_cameraonly_chunk, fov = e.field == FOV;
    size_t index = combined ? (fov ? 1 : e.field == NEAR_PLANE ? 4 : 5) : e.field == FAR_PLANE;
    uint32_t tag = combined ? CK_STATESAVE_CAMERAONLY
                   : fov    ? CK_STATESAVE_CAMERAFOV
                            : CK_STATESAVE_CAMERAPLANES;
    if (!section(p, o->chunk, tag, index + 1, &e.word_offset))
        return NMO_ERR_NOT_SUPPORTED;
    e.word_offset += index;
    return scalar(p, e, fov ? number * 0.01745329251994329577f : number);
}

bool nmf_scene_overlay_changed(const nmf_plan_t *plan, uint32_t file_id)
{
    for (size_t i = 0; i < plan->object_field_count; ++i)
        if (plan->object_fields[i].object_file_id == file_id)
            return true;
    return false;
}

static nmo_status_t prepare_all(planner_t *p, const char *sha, const nmf_ast_t *tree)
{
    bool needs_projection = false;
    for (size_t i = 0; i < tree->root_count; ++i) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (r->kind != NMF_ROOT_OBJECT_OVERLAY || r->as.object_overlay.remove ||
            !nmf_text_is(r->as.object_overlay.selector->as.path.name.text, "object"))
            return NMO_ERR_NOT_SUPPORTED;
        if (r->attribute_count > 1)
            return invalid(p, "only one base_sha256 may qualify an object edit");
        nmo_object_t *o = NULL;
        NMO_RETURN_IF_ERROR(
            nmf_stored_object(p->repo, r, sha, r->as.object_overlay.selector, "object", &o, p->report));
        const nmf_ast_arguments_t *updates = &r->as.object_overlay.updates;
        for (size_t j = 0; j < updates->count; ++j) {
            nmo_status_t status = prepare(p, r, sha, o, updates->items + j);
            if (status == NMO_ERR_NOT_SUPPORTED)
                needs_projection = true;
            else if (status != NMO_OK)
                return status;
        }
    }
    if (needs_projection)
        return NMO_ERR_NOT_SUPPORTED;
    nmf_plan_t *plan = p->plan;
    /* Validate coupled settings in the final state, regardless of source
     * order or whether the two assignments are in different overlays. */
    for (size_t i = 0; i < plan->object_field_count; ++i) {
        const edit_t *e = plan->object_fields + i;
        if (e->field != NEAR_PLANE && e->field != FAR_PLANE)
            continue;
        const nmo_camera_state_t *camera = by_file(p->repo, e->object_file_id)->state;
        float near = camera->near_plane, far = camera->far_plane;
        for (size_t j = 0; j < plan->object_field_count; ++j) {
            const edit_t *other = plan->object_fields + j;
            if (other->object_file_id != e->object_file_id)
                continue;
            if (other->field == NEAR_PLANE)
                memcpy(&near, &other->new_word, sizeof(near));
            if (other->field == FAR_PLANE)
                memcpy(&far, &other->new_word, sizeof(far));
        }
        if (!(near > 0 && near < far))
            return invalid(p, "invalid Camera clipping planes");
    }
    size_t n = plan->object_field_count;
    plan->object_field_count = 0;
    for (size_t i = 0; i < n; ++i) {
        edit_t e = plan->object_fields[i];
        if (e.new_word == e.old_word)
            continue;
        if (p->report && !nmf_scene_overlay_changed(plan, e.object_file_id))
            ++p->report->changed_objects;
        if (e.member_file_id)
            plan->scene_lifecycle = true;
        plan->object_fields[plan->object_field_count++] = e;
    }
    if (p->report)
        p->report->objects = nmo_object_repository_get_count(p->repo);
    if (plan->object_field_count)
        plan->kind = NMF_OBJECT_FIELD;
    return NMO_OK;
}

nmo_status_t nmf_scene_overlay_plan(nmo_document_t *doc, const char *sha, const nmf_ast_t *tree,
                                    nmf_plan_t *plan, nmf_report_t *report)
{
    planner_t p = {.repo = nmo_document_get_repository(doc),
                   .plan = plan,
                   .report = report,
                   .arena = nmo_arena_create(NULL, 4096)};
    if (!p.arena)
        return NMO_ERR_NOMEM;
    nmo_status_t status = prepare_all(&p, sha, tree);
    nmo_arena_destroy(p.arena);
    if (status == NMO_ERR_NOT_SUPPORTED)
        return nmf_error(report, status, "E_FLOW_CAPABILITY: no verified native field for this object edit");
    return status;
}

nmo_status_t nmf_scene_overlay_apply(const nmo_object_repository_t *repo, nmo_script_edit_tx_t *tx,
                                     const nmf_plan_t *plan, nmf_report_t *report)
{
    nmo_document_edit_t *journal = nmo_script_edit_document_edit(tx);
    for (size_t i = 0; i < plan->object_field_count; ++i) {
        const edit_t *e = plan->object_fields + i;
        binding_t binding;
        if (!bind_field(repo, e, e->old_word, &binding))
            return nmf_error(report, NMO_ERR_INVALID_STATE,
                             "E_FLOW_PRECONDITION: bound object changed before edit");
        NMO_RETURN_IF_ERROR(nmo_document_edit_snapshot_bytes(journal, binding.state, binding.size));
        NMO_RETURN_IF_ERROR(nmo_document_edit_snapshot_bytes(journal, binding.saved, sizeof(*binding.saved)));
        if (binding.cached && binding.cached != binding.state)
            NMO_RETURN_IF_ERROR(
                nmo_document_edit_snapshot_bytes(journal, binding.cached, sizeof(*binding.cached)));
        set_word(&binding, e->field, e->new_word);
    }
    nmo_script_edit_mark(tx, NMO_DOCUMENT_EDIT_OBJECT_STATE);
    return NMO_OK;
}

nmo_status_t nmf_scene_overlay_audit(nmo_document_t *base, nmo_document_t *edited, const nmf_plan_t *plan,
                                     nmf_report_t *report)
{
    size_t n = plan->object_field_count;
    binding_t *bindings = calloc(n, sizeof(*bindings));
    if (!bindings)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < n; ++i) {
        const edit_t *e = plan->object_fields + i;
        binding_t original;
        if (!bind_field(nmo_document_get_repository(base), e, e->old_word, &original) ||
            !bind_field(nmo_document_get_repository(edited), e, e->new_word, bindings + i)) {
            free(bindings);
            return nmf_error(report, NMO_ERR_INVALID_STATE,
                             "E_FLOW_DELTA: expected saved and decoded object field");
        }
    }
    /* Mask every approved word together, compare the complete document,
     * then restore the edits even if snapshot capture failed. */
    nmf_libnmo_snapshot_t *before = NULL, *masked = NULL;
    nmo_status_t status = nmf_libnmo_snapshot_capture(base, &before);
    if (status == NMO_OK) {
        for (size_t i = 0; i < n; ++i)
            set_word(bindings + i, plan->object_fields[i].field, plan->object_fields[i].old_word);
        status = nmf_libnmo_snapshot_capture(edited, &masked);
        for (size_t i = 0; i < n; ++i)
            set_word(bindings + i, plan->object_fields[i].field, plan->object_fields[i].new_word);
    }
    if (status == NMO_OK)
        status = nmf_snapshot_compare(before, masked, report);
    nmf_libnmo_snapshot_destroy(masked);
    nmf_libnmo_snapshot_destroy(before);
    free(bindings);
    return status;
}
