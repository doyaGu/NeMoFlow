/* Independent reader of the saved registered harness and the executable
 * attached by GUID. No lifting, IR printer or compiler certificate. */
#include "kernel_probe.h"
#include "../src/behavior/steps.h"
#include "document/nmo_document.h"
#include "document/nmo_document_load.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_repository.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

void nmf_kernel_events(bool engine, const nmf_effect_t *events, size_t count)
{
    printf("%s", engine ? "engine" : "source");
    for (size_t i = 0; i < count; ++i) {
        const nmf_effect_t *e = events + i;
        printf(" %d:%u:%d:%d:%d:%d", e->kind, e->index, e->detail, e->type, e->words[0], e->failure);
    }
    puts("");
    for (size_t i = 0; i < count; ++i)
        if (events[i].kind == NMF_FX_FAULT) {
            const nmf_effect_t *e = events + i;
            printf("%s_fault %zu %u %d %d\n", engine ? "engine" : "source", i,
                   (unsigned char)e->arithmetic, e->operands[0], e->operands[1]);
        }
}

static void operand(nmf_operand_t v)
{
    printf(" %d:%d:%d", v.kind, v.type, v.kind == NMF_OPERAND_LITERAL ? v.words[0] : (int)v.index);
}

static bool program(const nmf_steps_t *code)
{
    const nmf_behavior_t *b = code->model;
    if (b->reaction_count != 1 || b->reactions[0].trigger != NMF_TRIGGER_PULSE ||
        b->reactions[0].owner || b->state_count || b->machine_count || b->timer_count ||
        b->entity_count || b->instance_count || b->parameter_count || b->input_count != 3 ||
        b->output_count != 1 || b->start != 0 || b->stop != 1 || b->reactions[0].inputs != 4 ||
        code->stop != NMF_STEP_END || code->arrive[0] != NMF_STEP_END)
        return false;
    nmf_effect_bounds_t bounds = nmf_behavior_effect_bounds(b);
    printf("bounds %" PRIu64 " %" PRIu64 "\n", bounds.effects, bounds.failures);
    printf("code %zu %zu %d %d\n", code->count, code->cell_count, code->start, code->reactions[0]);
    for (size_t i = 0; i < b->register_count; ++i)
        printf("reg %s %d %d\n", b->registers[i].name.data, b->registers[i].type, b->registers[i].initial[0]);
    for (size_t i = 0; i < b->column_count; ++i)
        printf("column %s %s\n", b->columns[i].object.data, b->columns[i].column.data);
    for (size_t i = 0; i < code->count; ++i) {
        const nmf_step_t *s = code->items + i;
        printf("step %zu %d %d %d %d", i, s->op, s->next, s->otherwise, s->fail);
        if (s->snapshot.next || s->snapshot.otherwise)
            printf(" %d:%d:%d:%u:%u:%d", s->snapshot.next, s->snapshot.otherwise,
                   s->snapshot.kind, s->snapshot.index, s->snapshot.cell, s->snapshot.type);
        else
            printf(" -");
        switch (s->op) {
        case NMF_STEP_CAPTURE:
            printf(" %u %d", s->as.capture.dst, s->as.capture.compute);
            operand(s->as.capture.a);
            operand(s->as.capture.b);
            operand(s->as.capture.c);
            break;
        case NMF_STEP_STORE:
            printf(" %d %u", s->as.store.parameter, s->as.store.index);
            operand(s->as.store.value);
            break;
        case NMF_STEP_TEST:
            operand(s->as.test);
            break;
        case NMF_STEP_EMIT:
            printf(" %u", s->as.output);
            break;
        case NMF_STEP_INVOKE:
            printf(" %d %u %u", s->as.invoke.kind, s->as.invoke.target, s->as.invoke.dst);
            operand(s->as.invoke.a);
            break;
        default:
            return false;
        }
        puts("");
    }
    return true;
}

static void ports(const nmo_array_t *refs)
{
    printf(" %zu", refs->count);
    for (size_t j = 0; j < refs->count; ++j)
        printf(" %u", nmo_behavior_ref_array_get_id(refs, j));
}

bool nmf_kernel_probe(nmo_context_t *ctx, const char *scratch, const char *stem,
                      const nmf_runtime_library_t *lib)
{
    nmf_buffer_t path = {0};
    nmf_printf(&path, "%s/%s.nms", scratch, stem);
    nmo_document_t *doc = NULL;
    bool ok = !path.failed && nmo_document_load_file(ctx, path.data, NULL, &doc) == NMO_OK;
    free(path.data);
    if (!ok)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    unsigned matched = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_BEHAVIORLINK) {
            const nmo_behaviorlink_state_t *e = o->state;
            printf("link %u %u %u %d %d\n", o->id, nmo_behaviorlink_in_io_id(e),
                   nmo_behaviorlink_out_io_id(e), e->activation_delay, e->initial_activation_delay);
        } else if (o->class_id == NMO_CID_BEHAVIOR) {
            const nmo_behavior_state_t *b = o->state;
            nmf_guid_t guid = {b->block_guid.d1, b->block_guid.d2};
            printf("node %u %s %08x-%08x %u", o->id, o->name ? o->name : "-",
                   guid.d1, guid.d2, b->block_version);
            ports(&b->inputs);
            ports(&b->outputs);
            ports(&b->sub_behaviors);
            ports(&b->sub_behavior_links);
            puts("");
            const nmf_runtime_block_t *block = nmf_runtime_library_find(lib, guid);
            if (block) {
                ++matched;
                ok = ok && program(nmf_runtime_block_steps(block));
            }
        }
    }
    nmo_document_release(doc);
    return ok && matched == 1;
}
