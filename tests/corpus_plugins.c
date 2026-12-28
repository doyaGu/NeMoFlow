/* Contracts owned by the three external-plugin fixtures. Keep their
 * synthetic identities out of both the stock and ordinary behavior hosts. */
#include "corpus_plugins.h"
#include "extension/nmo_behavior_registry.h"
#include "engine/sdk/nmo_engine_block.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_type_system.h"
#include "type/nmo_operation_system.h"
#include "object/nmo_class_ids.h"
#include "nmf/host.h"
#include <string.h>

#define EFFECT NMO_GUID(0x4e4d4605, 1)
#define MARKS NMO_GUID(0x4e4d4605, 2)
#define SHARE NMO_GUID(0x4e4d4607, 1)
#define INPUT_A NMO_GUID(0x4e4d4601, 1)
#define OBSERVER NMO_GUID(0x4e4d46aa, 1)

static nmo_status_t compute(const void *a, const nmo_type_descriptor_t *ta,
                            const void *b, const nmo_type_descriptor_t *tb,
                            void *out, const nmo_type_descriptor_t *result, void *user)
{
    (void)result;
    (void)user;
    if ((!ta && (a || b || tb)) || (ta && !a) || (tb && !b) ||
        (ta && nmo_guid_equals(ta->guid, CKPGUID_INT) && !tb))
        return NMO_ERR_INVALID_ARGUMENT;
    if (!ta) {
        /* A deterministic first draw for the Random fixture. */
        float draw = 0.25f;
        memcpy(out, &draw, sizeof(draw));
    } else if (nmo_guid_equals(ta->guid, CKPGUID_INT)) {
        int32_t n;
        memcpy(&n, a, sizeof(n));
        if (tb && nmo_guid_equals(tb->guid, CKPGUID_INT)) {
            uint32_t m;
            memcpy(&m, b, sizeof(m));
            m += (uint32_t)n;
            memcpy(out, &m, sizeof(m));
        } else {
            float factor;
            memcpy(&factor, b, sizeof(factor));
            factor *= n;
            memcpy(out, &factor, sizeof(factor));
        }
    } else {
        float x, y;
        memcpy(&x, a, sizeof(x));
        if (tb) {
            memcpy(&y, b, sizeof(y));
            x += y;
        } else {
            x = -x;
        }
        memcpy(out, &x, sizeof(x));
    }
    return NMO_OK;
}

static nmo_status_t setup(nmo_type_registry_t *types, nmo_operation_registry_t *ops, void *user)
{
    (void)user;
    const nmo_type_engine_member_t effect[] = {
        {.name = "None"}, {.name = "TexGen", .value = 1}, {.name = "", .value = 7}
    };
    const nmo_type_engine_member_t marks[] = {{.name = "", .value = 1}, {.name = "Seen", .value = 2}};
    const nmo_type_descriptor_t values[] = {
        {.guid = EFFECT, .name = "Effect", .size = 4, .alignment = 4, .base_type = CKPGUID_INT,
         .category = NMO_TYPE_CATEGORY_ENUM,
         .engine = {.known = true, .derived_from = CKPGUID_INT, .default_size = 4,
                    .parameter_flags = NMF_TYPE_ENUM, .members = effect, .member_count = 3}},
        {.guid = MARKS, .name = "Marks", .size = 4, .alignment = 4, .base_type = CKPGUID_INT,
         .category = NMO_TYPE_CATEGORY_FLAGS,
         .engine = {.known = true, .derived_from = CKPGUID_INT, .default_size = 4,
                    .parameter_flags = NMF_TYPE_FLAGS, .members = marks, .member_count = 2}},
        {.guid = SHARE, .name = "Share", .size = 4, .alignment = 4, .base_type = CKPGUID_FLOAT,
         .category = NMO_TYPE_CATEGORY_SCALAR}
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(*values); ++i) {
        nmo_status_t status = nmo_type_registry_register(types, &values[i]);
        if (status != NMO_OK)
            return status;
    }
    const nmo_type_engine_function_t functions[] = {
        {CKPGUID_FLOAT, CKPGUID_FLOAT, CKPGUID_FLOAT}, {CKPGUID_INT, CKPGUID_INT, CKPGUID_INT},
        {CKPGUID_FLOAT, CKPGUID_FLOAT, CKPGUID_NONE}, {CKPGUID_FLOAT, CKPGUID_NONE, CKPGUID_NONE},
        {CKPGUID_FLOAT, CKPGUID_INT, CKPGUID_FLOAT}
    };
    const char *names[] = {"Addition", "Opposite", "Random", "Scale"};
    size_t offset = 0;
    for (size_t i = 0; i < 4; ++i) {
        const size_t count = i ? 1 : 2;
        const nmo_type_descriptor_t family = {
            .guid = NMO_GUID(0x4e4d4607, (uint32_t)i + 2), .name = names[i],
            .category = NMO_TYPE_CATEGORY_OPERATION,
            .engine = {.known = true, .functions = functions + offset, .function_count = count}
        };
        nmo_status_t status = nmo_type_registry_register(types, &family);
        if (status != NMO_OK)
            return status;
        for (size_t j = 0; j < count; ++j) {
            const nmo_type_engine_function_t f = functions[offset++];
            bool single = nmo_guid_equals(f.input2, CKPGUID_NONE);
            const nmo_operation_desc_t operation = {
                .operation_guid = family.guid, .name = family.name, .function = compute,
                .result_type_guid = f.result, .p1_type_guid = f.input1,
                .p2_type_guid = single ? NMO_GUID_NULL : f.input2, .flags = single ? NMO_OP_UNARY : 0
            };
            status = nmo_operation_registry_register(ops, &operation, types);
            if (status != NMO_OK)
                return status;
        }
    }
    return NMO_OK;
}

nmo_context_t *corpus_plugin_host(const char *data)
{
    nmo_context_t *ctx = nmo_context_create_with_catalog(&(nmo_context_desc_t){.data_dir = data}, setup, NULL);
    if (!ctx)
        return NULL;
    static const char *const inputs[] = {"In"};
    const nmo_behavior_param_desc_t p = {"p", CKPGUID_INT, "3"};
    const nmo_behavior_param_desc_t observed[] = {
        {"Sum", SHARE, NULL}, {"Negative", CKPGUID_FLOAT, NULL}, {"Draw", CKPGUID_FLOAT, NULL},
        {"Scaled", CKPGUID_FLOAT, NULL}, {"Doubled", CKPGUID_INT, NULL}
    };
    nmo_behavior_proto_t proto = {
        .guid = INPUT_A, .name = "A", .version = 1, .compatible_class_id = NMO_CID_BEOBJECT,
        .inputs = inputs, .input_count = 1, .input_params = &p, .input_param_count = 1
    };
    nmo_behavior_registry_t *registry = nmo_context_get_bb_registry(ctx);
    if (nmo_behavior_registry_add(registry, &proto) == NMO_OK) {
        proto.guid = OBSERVER;
        proto.name = "Read Operations";
        proto.input_params = observed;
        proto.input_param_count = 5;
        if (nmo_behavior_registry_add(registry, &proto) == NMO_OK)
            return ctx;
    }
    nmo_context_release(ctx);
    return NULL;
}

static int sample(nmo_engine_block_t *block)
{
    corpus_samples_t *s = nmo_engine_block_user_data(block);
    nmo_engine_block_activate_input(block, 0, false);
    int count = nmo_engine_block_input_parameter_count(block);
    if (count != 1 && count != 5)
        s->failed = true;
    for (int i = 0; i < count && !s->failed; i++) {
        int32_t bits;
        if (nmo_engine_block_get_input_value(block, i, &bits, sizeof(bits)) != NMO_OK)
            s->failed = true;
        else if (count == 1)
            s->failed = bits != 3;
        else
            s->values[i] = bits;
    }
    ++s->calls;
    return NMO_ENGINE_BR_OK;
}

bool corpus_bind_samples(nmo_engine_t *engine, corpus_samples_t *samples)
{
    nmo_engine_block_desc_t block = {.guid = INPUT_A, .name = "A", .function = sample, .user_data = samples};
    if (nmo_engine_register_block(engine, &block) != NMO_OK)
        return false;
    block.guid = OBSERVER;
    block.name = "Read Operations";
    return nmo_engine_register_block(engine, &block) == NMO_OK;
}
