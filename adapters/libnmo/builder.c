/* The builder of the host interface on libnmo: every callback is one step of
 * a script edit transaction. */
#include "structure.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_edit.h"
#include <stdio.h>

static nmo_guid_t guid(nmf_guid_t g)
{
    return NMO_GUID(g.d1, g.d2);
}

static int graph(void *user, nmf_object_t parent, const char *name, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_graph(tx, (uint32_t)parent, name, &id);
    *out = id;
    return status;
}

static int node(void *user, nmf_object_t parent, nmf_guid_t prototype, const char *name,
                int priority, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_script_edit_add_node_options_t options = {.exact_structure = true};
    uint32_t id = 0;
    nmo_status_t status =
        nmo_script_edit_add_node_ex(tx, (uint32_t)parent, guid(prototype), name, &options, &id);
    *out = id;
    if (status != NMO_OK || !priority)
        return status;
    nmo_script_edit_attributes_t attributes;
    status = nmo_script_edit_get_attributes(nmo_script_edit_workspace(tx), id, &attributes);
    if (status != NMO_OK)
        return status;
    attributes.priority = priority;
    return nmo_script_edit_set_attributes(tx, id, &attributes);
}

static int pulse(void *user, nmf_object_t owner, bool output, const char *name, nmf_object_t *out)
{
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_io(
        user, (uint32_t)owner, output ? NMO_SCRIPT_EDIT_IO_OUTPUT : NMO_SCRIPT_EDIT_IO_INPUT, name,
        &id);
    *out = id;
    return status;
}

static int parameter(void *user, nmf_object_t owner, nmf_parameter_kind_t kind, nmf_guid_t type,
                     const char *name, nmf_object_t *out)
{
    static const nmo_script_edit_parameter_kind_t kinds[] = {
        [NMF_PARAMETER_IN] = NMO_SCRIPT_EDIT_PARAM_IN,
        [NMF_PARAMETER_OUT] = NMO_SCRIPT_EDIT_PARAM_OUT,
        [NMF_PARAMETER_LOCAL] = NMO_SCRIPT_EDIT_PARAM_LOCAL,
        [NMF_PARAMETER_SETTING] = NMO_SCRIPT_EDIT_PARAM_SETTING,
        [NMF_PARAMETER_TARGET] = NMO_SCRIPT_EDIT_PARAM_TARGET,
    };
    uint32_t id = 0;
    nmo_status_t status =
        nmo_script_edit_add_parameter(user, (uint32_t)owner, kinds[kind], guid(type), name, &id);
    *out = id;
    return status;
}

static int store(void *user, nmf_object_t parameter, const nmf_store_t *value)
{
    nmo_script_edit_tx_t *tx = user;
    uint32_t id = (uint32_t)parameter;
    switch (value->form) {
    case NMF_STORE_BYTES:
        return nmo_script_edit_set_parameter_bytes(tx, id, value->bytes, value->size);
    case NMF_STORE_TEXT:
        return nmo_script_edit_set_parameter_value(tx, id, value->bytes);
    case NMF_STORE_CHUNK:
        return nmo_script_edit_set_parameter_subchunk(tx, id, value->bytes, value->size);
    case NMF_STORE_OBJECT:
        return value->object ? nmo_script_edit_set_parameter_object(tx, id, (uint32_t)value->object)
                             : NMO_ERR_NOT_FOUND;
    case NMF_STORE_COPY:
        return value->object ? nmo_script_edit_copy_parameter_value(tx, id, (uint32_t)value->object)
                             : NMO_ERR_NOT_FOUND;
    case NMF_STORE_MANAGER: {
        /* libnmo takes a manager entry as text. */
        char text[64];
        snprintf(text, sizeof(text), "manager{%08x-%08x}:%u", value->manager.d1, value->manager.d2,
                 value->index);
        return nmo_script_edit_set_parameter_value(tx, id, text);
    }
    case NMF_STORE_SIZED: {
        nmo_parameter_write_options_t options = {
            .resize = true, .manager_entry = nmo_manager_entry_options_default()};
        NMO_RETURN_IF_ERROR(nmo_object_edit_set_parameter_bytes_ex(
            nmo_script_edit_workspace_edit(tx), id, value->bytes, value->size, &options));
        nmo_script_edit_mark(tx, NMO_WORKSPACE_EDIT_OBJECT_STATE | NMO_WORKSPACE_EDIT_REFERENCES);
        return NMO_OK;
    }
    }
    return NMO_ERR_INVALID_ARGUMENT;
}

static int link(void *user, nmf_object_t owner, nmf_object_t from, nmf_object_t to,
                nmf_object_t *out)
{
    uint32_t id = 0;
    nmo_status_t status = nmo_script_edit_add_behavior_link(user, (uint32_t)owner, (uint32_t)from,
                                                            (uint32_t)to, 0, &id);
    *out = id;
    return status;
}

static int unlink_(void *user, nmf_object_t owner, nmf_object_t link)
{
    return nmo_script_edit_remove_behavior_link(user, (uint32_t)owner, (uint32_t)link);
}

static int connect(void *user, nmf_object_t from, nmf_object_t to)
{
    return nmo_script_edit_connect_parameter(user, (uint32_t)from, (uint32_t)to);
}

static int object(void *user, int class_id, const char *name, nmf_object_t *out)
{
    nmo_script_edit_tx_t *tx = user;
    nmo_object_create_desc_t desc = {.class_id = (nmo_class_id_t)class_id, .name = name};
    uint32_t id = 0;
    nmo_status_t status = nmo_object_edit_create(nmo_script_edit_workspace_edit(tx), &desc, &id);
    *out = id;
    if (status == NMO_OK)
        nmo_script_edit_mark(tx, NMO_WORKSPACE_EDIT_OBJECT_STATE | NMO_WORKSPACE_EDIT_REFERENCES);
    return status;
}

static nmf_object_t saved(void *user, uint32_t file_id)
{
    nmo_document_t *document = nmo_workspace_get_document(nmo_script_edit_workspace(user));
    const nmo_object_t *o =
        nmo_object_repository_find_by_file_id(nmo_document_get_repository(document), file_id);
    return o ? o->id : 0;
}

nmf_builder_t nmf_libnmo_builder(nmo_script_edit_tx_t *tx)
{
    return (nmf_builder_t){.size = sizeof(nmf_builder_t),
                           .user = tx,
                           .graph = graph,
                           .node = node,
                           .pulse = pulse,
                           .parameter = parameter,
                           .store = store,
                           .link = link,
                           .unlink = unlink_,
                           .connect = connect,
                           .object = object,
                           .saved = saved};
}
