/* From roles to the objects of a host. */
#include "structure.h"
#include "values.h"

#include "../model/behavior_flags.h"
#include "../model/common.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"

#include <stdlib.h>
#include <string.h>

/* How a parameter's value is handed to the host; a structure's with its
 * `members`. */
static nmf_store_t stored(const nmf_structure_t *s, const nmf_objects_t *objects,
                          const nmf_role_t *v, const nmf_store_member_t *members,
                          size_t member_count, const nmf_object_t *held)
{
    if (v->object_list)
        return (nmf_store_t){
            .form = NMF_STORE_OBJECTS, .objects = held, .object_count = nmf_role_object_count(v)};
    if (v->members)
        return (nmf_store_t){
            .form = NMF_STORE_MEMBERS, .members = members, .member_count = member_count};
    if (v->kind == NMF_ROLE_LOCAL && v->from >= 0)
        return (nmf_store_t){.form = NMF_STORE_OBJECT, .object = s->roles[v->from].id};
    if (v->extended) {
        uint32_t saved = v->copy_file_id ? v->copy_file_id : v->reference_file_id;
        nmf_object_t object = objects && objects->saved && saved ? objects->saved(objects->user, saved) : 0;
        if (v->copy_file_id)
            return (nmf_store_t){.form = NMF_STORE_COPY, .object = object};
        if (v->storage_mode == NMF_STORAGE_MANAGER)
            return (nmf_store_t){.form = NMF_STORE_MANAGER,
                                 .manager = v->manager_guid,
                                 .index = v->manager_index};
        if (v->storage_mode == NMF_STORAGE_OBJECT)
            return (nmf_store_t){.form = NMF_STORE_OBJECT, .object = object};
        return (nmf_store_t){.form = v->storage_mode == NMF_STORAGE_SUBCHUNK ? NMF_STORE_CHUNK
                                                                            : NMF_STORE_SIZED,
                             .bytes = v->bytes,
                             .size = v->byte_count};
    }
    if (nmf_original_names_types(v->type) && v->byte_count == 8)
        return (nmf_store_t){.form = NMF_STORE_TYPE, .type = nmf_value_guid(v->bytes)};
    /* A string is stored as text up to its first zero byte; one with bytes
     * after that is stored as its bytes. */
    bool text = nmf_guid_equal(v->type, NMF_GUID_STRING) && v->byte_count &&
                memchr(v->bytes, 0, v->byte_count) == v->bytes + v->byte_count - 1;
    return (nmf_store_t){.form = text ? NMF_STORE_TEXT : NMF_STORE_BYTES,
                         .bytes = v->bytes,
                         .size = v->byte_count};
}

/* Whether a new parameter is given a value: an input and a target take
 * theirs from what they are connected to. */
static bool valued(const nmf_role_t *v)
{
    if (v->self_ref)
        return false;
    if (v->kind == NMF_ROLE_LOCAL && v->from >= 0)
        return true;
    return v->kind != NMF_ROLE_PIN && v->kind != NMF_ROLE_TARGET &&
           (v->extended || !v->object_value);
}

/* An operation, and the ids of the parameters the host made with it: its
 * inputs in order, then its output. */
static int operation(nmf_structure_t *s, const nmf_builder_t *b, nmf_role_t *v,
                     nmf_object_t parent)
{
    nmf_object_t parameters[3] = {0, 0, 0};
    int status = b->operation(b->user, parent, v->operation, &v->function, &v->id, parameters);
    size_t input = 0;
    for (int i = status ? -1 : v->first_child; i >= 0; i = s->roles[i].next_sibling)
        s->roles[i].id = parameters[s->roles[i].kind == NMF_ROLE_POUT ? 2 : input++];
    return status;
}

static int made(nmf_structure_t *s, const nmf_builder_t *b, const nmf_objects_t *objects,
                nmf_role_t *v, nmf_object_t parent, const nmf_store_member_t *members,
                size_t member_count, const nmf_object_t *held)
{
    if (v->owned)
        return 0; /* Its owner made it. */
    static const nmf_parameter_kind_t parameters[] = {
        [NMF_ROLE_PIN] = NMF_PARAMETER_IN,       [NMF_ROLE_POUT] = NMF_PARAMETER_OUT,
        [NMF_ROLE_LOCAL] = NMF_PARAMETER_LOCAL,  [NMF_ROLE_SETTING] = NMF_PARAMETER_SETTING,
        [NMF_ROLE_TARGET] = NMF_PARAMETER_TARGET,
    };
    const char *name = nmf_role_label(v);
    switch (v->kind) {
    case NMF_ROLE_GRAPH:
        return b->graph(b->user, parent, v->name, &v->id);
    case NMF_ROLE_NOP:
    case NMF_ROLE_NATIVE:
        return b->node(b->user, parent, v->prototype->guid, name, v->priority, &v->id);
    case NMF_ROLE_CLOCK_WAVE:
        return b->object(b->user, NMF_CLASS_WAVE_SOUND, v->name, &v->id);
    case NMF_ROLE_OPERATION:
        return operation(s, b, v, parent);
    case NMF_ROLE_IN:
    case NMF_ROLE_OUT:
        return b->pulse(b->user, parent, v->kind == NMF_ROLE_OUT, v->name, &v->id);
    default: {
        int status = b->parameter(b->user, parent, v->self_ref ? NMF_PARAMETER_THIS : parameters[v->kind],
                                  v->type, name, &v->id);
        if (!status && valued(v)) {
            nmf_store_t value = stored(s, objects, v, members, member_count, held);
            status = b->store(b->user, v->id, &value);
        }
        return status;
    }
    }
}

bool nmf_role_saved_state(const nmf_role_t *v, nmf_saved_state_t *out)
{
    *out = (nmf_saved_state_t){0};
    if (v->saved_active)
        out->present |= NMF_SAVED_ACTIVE;
    if (v->disabled)
        out->present |= NMF_SAVED_DISABLED;
    const nmf_ast_value_t *state = v->saved_state;
    for (size_t i = 0; state && i < state->as.record.count; i++) {
        const nmf_ast_field_t *f = &state->as.record.fields[i];
        /* The parser has checked each is a 32-bit integer of its kind. */
        int64_t n = f->value->kind == NMF_VALUE_SIGNED ? f->value->as.signed_integer
                                                       : (int64_t)f->value->as.unsigned_integer;
        if (nmf_text_is(f->key, "flags"))
            out->present |= NMF_SAVED_FLAGS, out->flags = (uint32_t)n;
        else if (nmf_text_is(f->key, "priority"))
            out->present |= NMF_SAVED_PRIORITY, out->priority = (int32_t)n;
        else if (nmf_text_is(f->key, "compatible_class"))
            out->present |= NMF_SAVED_CLASS, out->compatible_class = (int32_t)n;
        else if (nmf_text_is(f->key, "version"))
            out->present |= NMF_SAVED_VERSION, out->version = (uint32_t)n;
        else if (nmf_text_is(f->key, "runtime_flags"))
            out->present |= NMF_SAVED_RUNTIME_FLAGS, out->runtime_flags = (uint32_t)n;
        else if (nmf_text_is(f->key, "activity"))
            out->present |= NMF_SAVED_ACTIVITY, out->activity = (uint32_t)n;
    }
    if (out->present & NMF_SAVED_FLAGS) {
        /* Saved flags hold the runtime bits too, which go apart. */
        if (out->flags & NMF_BEHAVIOR_RUNTIME_STATE) {
            out->runtime_flags |= out->flags & NMF_BEHAVIOR_RUNTIME_STATE;
            out->present |= NMF_SAVED_RUNTIME_FLAGS;
        }
        /* Two bits only say that a priority, or a class other than any
         * object's, was saved after them: without them, none was. */
        if (!(out->flags & NMF_BEHAVIOR_SAVED_PRIORITY) && !(out->present & NMF_SAVED_PRIORITY))
            out->present |= NMF_SAVED_PRIORITY, out->priority = 0;
        if (!(out->flags & NMF_BEHAVIOR_SAVED_CLASS) && !(out->present & NMF_SAVED_CLASS))
            out->present |= NMF_SAVED_CLASS, out->compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT;
        out->flags &= ~(uint32_t)(NMF_BEHAVIOR_RUNTIME_STATE | NMF_BEHAVIOR_SAVED_PRIORITY |
                                  NMF_BEHAVIOR_SAVED_CLASS);
    }
    return out->present != 0;
}

nmf_status_t nmf_structure_check_layout(const nmf_structure_t *s, nmf_diagnostic_t *d)
{
    if (s->editor_layout_available)
        return NMF_OK;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *role = &s->roles[i];
        if (role->present && role->layout.fields) {
            nmf_core_error(d, NMF_UNSUPPORTED,
                           "E_FLOW_CAPABILITY: layout needs a file target with a writable editor interface");
            nmf_structure_locate(s, d, role->site);
            return NMF_UNSUPPORTED;
        }
    }
    return NMF_OK;
}

nmf_status_t nmf_structure_check_builder(const nmf_structure_t *s, const nmf_builder_t *b,
                                         nmf_diagnostic_t *d)
{
    nmf_status_t layout = nmf_structure_check_layout(s, d);
    if (layout != NMF_OK)
        return layout;
    if (s->exposed_count && !b->expose_parameter) {
        nmf_core_error(d, NMF_UNSUPPORTED,
                       "E_FLOW_CAPABILITY: the host cannot expose parameters");
        nmf_structure_locate(s, d, s->exposed[0].site);
        return NMF_UNSUPPORTED;
    }
    for (size_t i = 0; i < s->count && (!b->operation || !b->link_delayed || !b->saved); i++) {
        const nmf_role_t *v = &s->roles[i];
        if (!v->present)
            continue;
        const char *missing = NULL;
        if (v->kind == NMF_ROLE_OPERATION && !b->operation)
            missing = "parameter operations";
        if (v->kind == NMF_ROLE_LINK && (v->current_delay || v->initial_delay) && !b->link_delayed)
            missing = "delayed pulse links";
        nmf_saved_state_t state;
        if (!b->saved && nmf_role_saved_state(v, &state))
            missing = "saved behavior, pulse or pin state";
        if (missing) {
            nmf_core_error(d, NMF_UNSUPPORTED, "E_FLOW_CAPABILITY: the host cannot build %s", missing);
            nmf_structure_locate(s, d, v->site);
            return NMF_UNSUPPORTED;
        }
    }
    return NMF_OK;
}

nmf_status_t nmf_structure_emit(nmf_structure_t *s, const nmf_builder_t *b,
                                const nmf_objects_t *objects, nmf_object_t parent_id,
                                nmf_emitted_t *out, nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    *out = (nmf_emitted_t){0};
    nmf_status_t result = nmf_structure_check_builder(s, b, d);
    if (result != NMF_OK)
        return result;
    /* The present roles by their order. */
    size_t present = nmf_structure_present(s);
    int *ordered = malloc((present + 1) * sizeof(*ordered));
    if (!ordered)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < present; i++)
        ordered[i] = -1;
    for (size_t i = 0; i < s->count; i++)
        if (s->roles[i].present && s->roles[i].order < present)
            ordered[s->roles[i].order] = (int)i;

    for (size_t n = 0; n < present && result == NMF_OK; n++) {
        nmf_role_t *v = ordered[n] < 0 ? NULL : &s->roles[ordered[n]];
        if (!v || v->bound_interface || v->kind == NMF_ROLE_LINK)
            continue;
        nmf_object_t parent = v->parent < 0 ? parent_id : s->roles[v->parent].id;
        if (!parent && !(s->standalone && ordered[n] == s->root)) {
            result = nmf_core_error(d, NMF_INVALID_SOURCE,
                                    "E_FLOW_STRUCTURE: role parent was not allocated");
            nmf_structure_locate(s, d, v->site);
            break;
        }
        nmf_store_member_t *members = NULL;
        size_t member_count = 0;
        if (v->members) {
            result = nmf_value_members(&s->prototypes.catalog, v, &members, &member_count);
            if (result == NMF_INVALID_ARGUMENT) {
                result = nmf_core_error(
                    d, result, "E_FLOW_NATIVE: role %s has a structure's value unlike its type",
                    v->key);
                nmf_structure_locate(s, d, v->site);
            }
            if (result != NMF_OK)
                break;
        }
        /* The objects a Collection holds, by the numbers they are saved under. */
        nmf_object_t *held = NULL;
        if (nmf_role_object_count(v)) {
            if (!(held = calloc(nmf_role_object_count(v), sizeof(*held)))) {
                free(members);
                result = NMF_OUT_OF_MEMORY;
                break;
            }
            for (size_t i = 0; i < nmf_role_object_count(v); i++)
                held[i] = objects && objects->saved
                              ? objects->saved(objects->user, nmf_role_object(v, i))
                              : 0;
        }
        out->host_status = made(s, b, objects, v, parent, members, member_count, held);
        free(members);
        free(held);
        /* A graph made inside this one takes its class now. */
        nmf_saved_state_t state;
        if (!out->host_status && v->kind == NMF_ROLE_GRAPH && nmf_role_saved_state(v, &state))
            out->host_status = b->saved(b->user, v->id, &state);
        if (out->host_status) {
            result = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot allocate role %s",
                                    v->key);
            nmf_structure_locate(s, d, v->site);
        } else
            out->created++;
    }
    for (size_t i = 0; i < s->exposed_count && result == NMF_OK; i++) {
        const nmf_exposed_parameter_t *v = &s->exposed[i];
        out->host_status = b->expose_parameter(b->user, s->roles[v->graph].id,
                                               s->roles[v->parameter].id);
        if (out->host_status) {
            result = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot expose parameter %s",
                                    v->name);
            nmf_structure_locate(s, d, v->site);
        }
    }
    for (size_t n = 0; n < present && result == NMF_OK; n++) {
        nmf_role_t *v = ordered[n] < 0 ? NULL : &s->roles[ordered[n]];
        if (!v || v->kind != NMF_ROLE_LINK || v->parent < 0)
            continue;
        nmf_object_t graph = s->roles[v->parent].id;
        nmf_object_t from = s->roles[v->from].id, to = s->roles[v->to].id;
        out->host_status = (v->current_delay || v->initial_delay)
                               ? b->link_delayed(b->user, graph, from, to, v->current_delay,
                                                 v->initial_delay, &v->id)
                               : b->link(b->user, graph, from, to, &v->id);
        if (out->host_status) {
            result = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot build pulse link %s",
                                    v->key);
            nmf_structure_locate(s, d, v->site);
        } else
            out->created++;
    }
    free(ordered);
    for (size_t i = 0; i < s->wire_count && result == NMF_OK; i++) {
        const nmf_wire_t *wire = &s->wires[i];
        const nmf_role_t *from = &s->roles[wire->from], *to = &s->roles[wire->to];
        out->host_status = b->connect(b->user, from->id, to->id);
        if (out->host_status) {
            result = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot connect %s -> %s",
                                    from->key, to->key);
            nmf_structure_locate(s, d, wire->site);
        }
    }
    /* Saved state goes on last: making slots and links can change a
     * behavior's flags. */
    for (size_t i = 0; i < s->count && result == NMF_OK; i++) {
        const nmf_role_t *v = &s->roles[i];
        nmf_saved_state_t state;
        if (!v->present || !v->id || v->bound_interface || !nmf_role_saved_state(v, &state))
            continue;
        out->host_status = b->saved(b->user, v->id, &state);
        if (out->host_status) {
            result = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_NATIVE: cannot give %s its saved state",
                                    v->key);
            nmf_structure_locate(s, d, v->site);
        }
    }
    return result;
}
