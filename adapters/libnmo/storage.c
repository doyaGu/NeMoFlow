/* Saved parameter storage: parse pure constructors, bind immutable origin,
 * then use Tier 1 writes. Manager tables are read-only dependencies. */
#include "storage.h"
#include "src/build/values.h"
#include "object/nmo_context.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "format/nmo_data.h"
#include "format/nmo_chunk_api.h"
#include "type/nmo_type_system.h"
#include "type/nmo_type_query.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_manager_guids.h"
#include "object/nmo_deserialize_context.h"
#include "object/builtin/nmo_parameter_schemas.h"
#include "object/builtin/nmo_messagemanager_schemas.h"
#include "object/builtin/nmo_attributemanager_schemas.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#define STORAGE_LIMIT (1024u * 1024u)
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmf_report_t *r, const char *s)
{
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_STORAGE: %s", s);
}
/* Decode exactly one saved manager. Holes and ambiguous names are not bindings. */
static nmo_status_t manager(nmo_document_t *doc, nmo_arena_t *arena, nmf_role_t *v,
                            nmf_report_t *r)
{
    if (!((nmo_guid_equals(nmf_libnmo_guid(v->type), CKPGUID_MESSAGE) &&
           nmo_guid_equals(nmf_libnmo_guid(v->manager_guid), NMO_MANAGER_GUID_MESSAGE)) ||
          (nmo_guid_equals(nmf_libnmo_guid(v->type), CKPGUID_ATTRIBUTE) &&
           nmo_guid_equals(nmf_libnmo_guid(v->manager_guid), NMO_MANAGER_GUID_ATTRIBUTE))))
        return fail(r, "manager GUID does not match the declared type");
    const nmo_file_state_t *f = nmo_document_get_file_state(doc);
    nmo_chunk_t *chunk = NULL;
    unsigned found = 0;
    for (uint32_t i = 0; f && i < f->manager_data_count; i++)
        if (nmo_guid_equals(f->manager_data[i].guid, nmf_libnmo_guid(v->manager_guid))) {
            found++;
            chunk = f->manager_data[i].chunk;
        }
    if (found != 1 || !chunk)
        return fail(r, "manager binding requires one existing origin manager");
    chunk = nmo_chunk_clone(chunk, arena);
    if (!chunk)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmo_chunk_start_read(chunk));
    nmo_deserialize_context_t d =
        nmo_deserialize_context_create(arena, NULL, NULL, NMO_DESER_FLAG_FILE_MODE);
    nmo_messagemanager_state_t messages = {0};
    nmo_attributemanager_state_t attributes = {0};
    bool message = nmo_guid_equals(nmf_libnmo_guid(v->manager_guid), NMO_MANAGER_GUID_MESSAGE);
    nmo_status_t rc = message ? nmo_messagemanager_deserialize(&messages, chunk, NULL, &d)
                              : nmo_attributemanager_deserialize(&attributes, chunk, NULL, &d);
    if (rc != NMO_OK)
        return fail(r, "malformed origin manager table");
    uint32_t count = message ? messages.message_type_count : attributes.attribute_count,
             matches = 0, index = 0;
    const char *selected = NULL;
    for (uint32_t i = 0; i < count; i++) {
        const char *name = message                            ? messages.message_type_names[i]
                           : attributes.attributes[i].present ? attributes.attributes[i].name
                                                              : NULL;
        if (!name || !name[0])
            continue;
        if (v->symbol ? eq(name, v->symbol) : i == v->manager_index) {
            matches++;
            index = i;
            selected = name;
        }
    }
    if (matches != 1)
        return fail(r, "manager entry is missing, unused, out of range or ambiguous");
    v->manager_index = index;
    free(v->symbol);
    v->symbol = strdup(selected);
    return v->symbol ? NMO_OK : NMO_ERR_NOMEM;
}
/* Whether a chunk names no object: each place its ids list marks, and each
 * item of a sequence it marks after UINT32_MAX, holds none, as a 2D
 * Curve's keys do. */
static bool no_refs(const nmo_chunk_t *c, unsigned depth)
{
    if (!c || depth > 32 || c->managers.count)
        return false;
    const uint32_t *ids = c->ids.data, *data = c->data.data;
    for (size_t i = 0; i < c->ids.count; i++) {
        bool sequence = ids[i] == UINT32_MAX && ++i < c->ids.count;
        size_t at = i < c->ids.count ? ids[i] : SIZE_MAX;
        if (at >= c->data.count || (sequence && data[at] >= c->data.count - at))
            return false;
        for (size_t k = sequence ? 1 : 0, n = sequence ? data[at] : 0; k <= n; k++)
            if (data[at + k])
                return false;
    }
    for (size_t i = 0; i < c->chunks.count; i++)
        if (!no_refs(((nmo_chunk_t **)c->chunks.data)[i], depth + 1))
            return false;
    return true;
}
static void literal_flags(nmo_chunk_t *c, bool root)
{
    c->chunk_options |= NMO_CHUNK_OPTION_FILE_KEPT;
    if (root)
        c->chunk_options |= NMO_CHUNK_OPTION_FILE;
    for (size_t i = 0; i < c->chunks.count; i++)
        literal_flags(((nmo_chunk_t **)c->chunks.data)[i], false);
}
size_t nmf_storage_size(const nmf_structure_t *s)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; i++)
        if (s->roles[i].present)
            n += s->roles[i].byte_count;
    return n;
}
/* A Collection's objects, each one the document saves under the numbers
 * the role keeps (not `consumed`): `host_value` becomes the chunk libnmo
 * makes of their IDs, the one the parameter holds once given them. */
nmo_status_t nmf_storage_object_list(nmo_arena_t *arena, const nmo_object_repository_t *repo,
                                     uint32_t consumed, nmf_role_t *v, nmf_report_t *r)
{
    size_t n = nmf_role_object_count(v);
    nmo_object_id_t *ids = malloc((n ? n : 1) * sizeof(*ids));
    if (!ids)
        return NMO_ERR_NOMEM;
    for (size_t k = 0; k < n; k++) {
        nmo_object_t *target = nmo_object_repository_find_by_file_id(repo, nmf_role_object(v, k));
        if (!target || (consumed && target->file_id == consumed)) {
            free(ids);
            return fail(r, "objects() names an object the document does not save");
        }
        ids[k] = target->id;
    }
    nmo_parameter_state_t made = {0};
    nmo_status_t rc = nmo_parameter_set_object_array(&made, arena, ids, n);
    free(ids);
    if (rc == NMO_OK)
        v->host_value = made.subchunk;
    return rc;
}
/* A sub-chunk literal in the form a parameter keeps it, with no
 * references; its bytes become that form's, and `host_value` the chunk the
 * parameter holds once given them. A `file` literal is file-encoded; any
 * other keeps the options it says. */
nmo_status_t nmf_storage_subchunk(nmo_arena_t *arena, nmf_role_t *v, bool file, nmf_report_t *r)
{
    nmo_chunk_t *chunk = NULL;
    nmo_status_t rc = nmo_chunk_deserialize(v->bytes, v->byte_count, arena, &chunk);
    if (rc != NMO_OK || !no_refs(chunk, 0))
        return fail(r, "subchunk literal must be valid, reference-free and bounded; use "
                       "saved_value() for origin references");
    if (file)
        literal_flags(chunk, true);
    void *encoded = NULL;
    size_t size = 0;
    NMO_RETURN_IF_ERROR(nmo_chunk_serialize_version1(chunk, &encoded, &size, arena));
    if (size > STORAGE_LIMIT)
        return fail(r, "canonical subchunk exceeds the 1 MiB limit");
    /* Serializing keeps only the low byte of each chunk's options; the
     * parameter keeps the file's tokens, or has no file. */
    nmo_chunk_t *kept = NULL;
    NMO_RETURN_IF_ERROR(nmo_chunk_deserialize(encoded, size, arena, &kept));
    kept->chunk_options |= NMO_CHUNK_OPTION_FILE_KEPT;
    uint8_t *buffer = malloc(size ? size : 1);
    if (!buffer)
        return NMO_ERR_NOMEM;
    memcpy(buffer, encoded, size);
    free(v->bytes);
    v->bytes = buffer;
    v->byte_count = size;
    v->host_value = kept;
    return NMO_OK;
}
nmo_status_t nmf_storage_bind(nmo_document_t *w, nmf_structure_t *s, uint32_t consumed,
                               nmf_report_t *r)
{
    nmo_document_t *doc = w;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_context_t *ctx = nmf_libnmo_structure(s)->ctx;
    nmo_arena_t *arena = nmf_libnmo_structure(s)->value_arena;
    size_t total = nmf_storage_size(s);
    for (size_t i = 0; i < s->count; i++) {
        nmf_role_t *v = &s->roles[i];
        if (!v->present || !v->extended)
            continue;
        if (v->object_list) {
            NMO_RETURN_IF_ERROR(nmf_storage_object_list(arena, repo, consumed, v, r));
            continue;
        }
        size_t before = v->byte_count;
        if (v->copy_file_id) {
            nmo_object_t *source = nmo_object_repository_find_by_file_id(repo, v->copy_file_id);
            const nmo_parameter_state_t *p =
                source && (source->class_id == NMO_CID_PARAMETERLOCAL ||
                           source->class_id == NMO_CID_PARAMETEROUT ||
                           source->class_id == NMO_CID_PARAMETER)
                    ? nmo_parameter_get_mutable_state(source)
                    : NULL;
            if (!p || !p->has_state || !nmo_guid_equals(p->type_guid, nmf_libnmo_guid(v->type)))
                return fail(r,
                            "saved_value() requires an origin value parameter of the exact type");
            v->storage_mode = p->mode;
            if (p->mode == CKPARAM_MODE_BUFFER) {
                if (p->buffer_data.count > STORAGE_LIMIT)
                    return fail(r, "saved buffer exceeds the 1 MiB limit");
                v->byte_count = p->buffer_data.count;
                v->bytes = malloc(v->byte_count ? v->byte_count : 1);
                if (!v->bytes)
                    return NMO_ERR_NOMEM;
                if (v->byte_count)
                    memcpy(v->bytes, p->buffer_data.data, v->byte_count);
            } else if (p->mode == CKPARAM_MODE_OBJECT) {
                v->object_value = true;
                uint32_t id = nmo_parameter_object_id(p);
                if (id) {
                    v->reference_file_id = nmf_file_id(repo, id);
                    if (!v->reference_file_id)
                        return fail(r, "saved object reference is not origin-bound");
                } else if (p->object_ref.raw_id)
                    return fail(r, "saved object reference is unresolved");
            } else if (p->mode == CKPARAM_MODE_MANAGER) {
                v->manager_guid = (nmf_guid_t){p->manager_guid.d1, p->manager_guid.d2};
                v->manager_index = p->manager_value;

            } else if (p->mode == CKPARAM_MODE_SUBCHUNK && p->subchunk) {
                /* This is an origin subchunk: its serialized reference tokens are
                   cloned with their file context, as Tier 1 copies them. */
                v->host_value = nmo_chunk_clone(p->subchunk, arena);
                if (!v->host_value)
                    return NMO_ERR_NOMEM;
                void *encoded = NULL;
                size_t length = 0;
                NMO_RETURN_IF_ERROR(
                    nmo_chunk_serialize_version1(p->subchunk, &encoded, &length, arena));
                v->byte_count = length;
                if (length > STORAGE_LIMIT)
                    return fail(r, "saved subchunk exceeds the 1 MiB limit");
            } else
                return fail(r, "saved value has no supported persisted storage mode");
        }
        if (v->storage_mode == CKPARAM_MODE_MANAGER) {
            if (nmo_guid_equals(nmf_libnmo_guid(v->type), CKPGUID_MESSAGE) ||
                nmo_guid_equals(nmf_libnmo_guid(v->type), CKPGUID_ATTRIBUTE))
                NMO_RETURN_IF_ERROR(manager(doc, arena, v, r));
            else if (!v->copy_file_id) {
                if (v->symbol)
                    return fail(r, "manager name lookup is only supported for Message and Attribute");
                if (nmo_guid_is_null(nmf_libnmo_guid(v->manager_guid)))
                    return fail(r, "manager value requires a non-null saver manager GUID");
            } else {
                const nmo_file_state_t *f = nmo_document_get_file_state(doc);
                size_t matches = 0;
                bool payload = false;
                for (uint32_t j = 0; f && j < f->manager_data_count; j++)
                    if (nmo_guid_equals(f->manager_data[j].guid,
                                        nmf_libnmo_guid(v->manager_guid))) {
                        matches++;
                        payload = f->manager_data[j].chunk != NULL;
                    }
                if (nmo_guid_is_null(nmf_libnmo_guid(v->manager_guid)) || matches != 1 || !payload)
                    return fail(
                        r, "saved manager value requires one immutable origin manager payload");
            }
        }
        if (v->storage_mode == CKPARAM_MODE_OBJECT && v->reference_file_id) {
            nmo_object_t *target =
                nmo_object_repository_find_by_file_id(repo, v->reference_file_id);
            const nmo_type_descriptor_t *t =
                nmo_type_registry_find_by_guid(nmo_context_get_type_registry(ctx),
                                               nmf_libnmo_guid(v->type));
            if (!target || target->file_id == consumed || !t ||
                !(t->category & NMO_TYPE_CATEGORY_OBJECT_REF) || !t->object_class_id ||
                !nmo_type_query_class_is_derived_from(nmo_context_get_type_registry(ctx),
                                                      target->class_id, t->object_class_id))
                return fail(r, "object() reference is missing, consumed or incompatible with its "
                               "declared object class");
        }
        if (v->storage_mode == CKPARAM_MODE_SUBCHUNK && !v->copy_file_id)
            NMO_RETURN_IF_ERROR(nmf_storage_subchunk(arena, v, true, r));
        total += v->byte_count - before;
        if (total > 16u * 1024u * 1024u)
            return fail(r, "region storage exceeds 16 MiB");
    }
    return NMO_OK;
}
/* A newly created script owns its saved Message table. Managed overlays
 * instead resolve the same parameter against their immutable preimage. */
bool nmf_storage_valid(const nmo_object_repository_t *repo, const nmf_role_t *v,
                        const nmo_parameter_state_t *p)
{
    if (!nmo_guid_equals(p->type_guid, nmf_libnmo_guid(v->type)) ||
        (int)p->mode != v->storage_mode || !p->has_state)
        return false;
    if (p->mode == CKPARAM_MODE_BUFFER)
        return !p->subchunk && !nmo_parameter_object_id(p) && nmo_guid_is_null(p->manager_guid) &&
               !p->manager_value && p->buffer_data.count == v->byte_count &&
               (!v->byte_count || !memcmp(p->buffer_data.data, v->bytes, v->byte_count));
    if (p->mode == CKPARAM_MODE_MANAGER)
        return !p->subchunk && !nmo_parameter_object_id(p) &&
               nmo_guid_equals(p->manager_guid, nmf_libnmo_guid(v->manager_guid)) &&
               p->manager_value == v->manager_index;
    if (p->mode == CKPARAM_MODE_OBJECT) {
        nmo_object_t *target =
            v->reference_file_id ? nmo_object_repository_find_by_file_id(repo, v->reference_file_id)
                                 : NULL;
        return !p->subchunk && nmo_guid_is_null(p->manager_guid) && !p->manager_value &&
               nmo_parameter_object_id(p) == (target ? target->id : 0);
    }
    return p->mode == CKPARAM_MODE_SUBCHUNK && nmo_guid_is_null(p->manager_guid) &&
           !p->manager_value && !nmo_parameter_object_id(p) &&
           nmf_chunks_equal(p->subchunk, v->host_value, 0);
}
/* CKStructSaver saves a structure's value with no file: an identifier and
 * the number of members, then each member parameter (a CKParameterOut that
 * CKStructCreator made) as CKParameter::Save saves it, its type's guid and
 * its value, kept as a buffer (a parameter type's guid in its place) or as
 * an object, which is none. */
nmo_status_t nmf_storage_members(nmo_arena_t *arena, const nmf_store_member_t *members,
                                 size_t count, nmo_chunk_t **out)
{
    enum { STRUCTURE = 0x12348765u, PARAMETER = 0x40u, AS_BUFFER = 1, AS_OBJECT = 2 };
    *out = NULL;
    nmo_chunk_t *chunk = nmo_chunk_create(arena);
    if (!chunk || count > INT32_MAX)
        return chunk ? NMO_ERR_INVALID_ARGUMENT : NMO_ERR_NOMEM;
    chunk->chunk_version = NMO_CHUNK_VERSION4;
    NMO_RETURN_IF_ERROR(nmo_chunk_start_write(chunk));
    NMO_RETURN_IF_ERROR(nmo_chunk_write_identifier(chunk, STRUCTURE));
    NMO_RETURN_IF_ERROR(nmo_chunk_write_int(chunk, (int32_t)count));
    for (size_t i = 0; i < count; i++) {
        const nmf_store_t *value = &members[i].value;
        nmo_chunk_t *member = nmo_chunk_create(arena);
        if (!member)
            return NMO_ERR_NOMEM;
        member->class_id = NMO_CID_PARAMETEROUT;
        member->chunk_version = NMO_CHUNK_VERSION4;
        member->data_version = NMO_CHUNK_DATA_VERSION_CURRENT;
        NMO_RETURN_IF_ERROR(nmo_chunk_start_write(member));
        NMO_RETURN_IF_ERROR(nmo_chunk_write_identifier(member, PARAMETER));
        NMO_RETURN_IF_ERROR(nmo_chunk_write_guid(member, nmf_libnmo_guid(members[i].type)));
        if (value->form == NMF_STORE_OBJECT && !value->object) {
            NMO_RETURN_IF_ERROR(nmo_chunk_write_dword(member, AS_OBJECT));
            NMO_RETURN_IF_ERROR(nmo_chunk_write_object_id(member, NMO_OBJECT_ID_NONE));
        } else if (value->form == NMF_STORE_BYTES) {
            NMO_RETURN_IF_ERROR(nmo_chunk_write_dword(member, AS_BUFFER));
            NMO_RETURN_IF_ERROR(nmo_chunk_write_buffer(member, value->bytes, value->size));
        } else if (value->form == NMF_STORE_TYPE) {
            /* A parameter type is saved as its guid. */
            NMO_RETURN_IF_ERROR(nmo_chunk_write_dword(member, AS_BUFFER));
            NMO_RETURN_IF_ERROR(nmo_chunk_write_guid(member, nmf_libnmo_guid(value->type)));
        } else
            return NMO_ERR_INVALID_ARGUMENT;
        nmo_chunk_close(member);
        NMO_RETURN_IF_ERROR(nmo_chunk_write_sub_chunk(chunk, member));
    }
    nmo_chunk_close(chunk);
    *out = chunk;
    return NMO_OK;
}
bool nmf_storage_members_valid(const nmf_catalog_t *catalog, const nmf_role_t *v,
                               const nmo_parameter_state_t *p)
{
    if (!nmo_guid_equals(p->type_guid, nmf_libnmo_guid(v->type)) || !p->has_state ||
        p->mode != CKPARAM_MODE_SUBCHUNK || !p->subchunk || nmo_parameter_object_id(p) ||
        !nmo_guid_is_null(p->manager_guid) || p->manager_value)
        return false;
    nmf_store_member_t *members = NULL;
    size_t count = 0;
    if (nmf_value_members(catalog, v, &members, &count) != NMF_OK)
        return false;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    nmo_chunk_t *chunk = NULL;
    void *kept = NULL, *built = NULL;
    size_t kept_size = 0, built_size = 0;
    /* What the parameter keeps, written as the members would be. */
    bool same = arena && nmf_storage_members(arena, members, count, &chunk) == NMO_OK &&
                nmo_chunk_serialize_version1(chunk, &built, &built_size, arena) == NMO_OK &&
                nmo_chunk_serialize_version1(p->subchunk, &kept, &kept_size, arena) == NMO_OK &&
                kept_size == built_size && !memcmp(kept, built, kept_size);
    free(members);
    if (arena)
        nmo_arena_destroy(arena);
    return same;
}
