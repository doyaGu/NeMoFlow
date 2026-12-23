/* Pure C17 tests for nmf::runtime and nmf::build registered realization. */
#include "nmf/build.h"
#include "nmf/interpreter.h"
#include "nmf/runtime.h"

#include "../src/model/behavior_flags.h"
#include "../src/model/parameter_types.h"
#include "fake_host.h"
#include "libraries.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                   \
            fprintf(stderr, __VA_ARGS__);                                                          \
            fprintf(stderr, "\n");                                                                 \
            failed++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct test_env {
    int32_t pins[8];
    int32_t locals[8];
    bool has_pin[8];
    bool has_local[8];
    uint32_t emitted;
    unsigned emit_count;
    int32_t published[4];
    size_t writes;
    uint64_t wall_ns;
    bool wall_ok;
} test_env_t;

static bool env_read_param(void *user, const nmf_runtime_parameter_t *p, int32_t *out)
{
    const test_env_t *e = user;
    if (p->lane == NMF_SLOT_IN && p->slot_index < 8 && e->has_pin[p->slot_index]) {
        *out = e->pins[p->slot_index];
        return true;
    }
    if (p->lane == NMF_SLOT_LOCAL && p->slot_index < 8 && e->has_local[p->slot_index]) {
        *out = e->locals[p->slot_index];
        return true;
    }
    return false;
}

static void env_emit(void *user, unsigned output)
{
    test_env_t *e = user;
    if (output < 32)
        e->emitted |= UINT32_C(1) << output;
    e->emit_count++;
}

static bool env_wall(void *user, uint64_t *out_ns)
{
    const test_env_t *e = user;
    if (!e->wall_ok)
        return false;
    *out_ns = e->wall_ns;
    return true;
}

static nmf_runtime_env_t make_env(test_env_t *e)
{
    return (nmf_runtime_env_t){
        .user = e,
        .read_parameter = env_read_param,
        .emit_output = env_emit,
        .wall_clock_ns = env_wall,
    };
}

static int32_t float_bits(float v)
{
    int32_t w;
    memcpy(&w, &v, sizeof(w));
    return w;
}

/* ---- Test 1: eligibility, metadata, interleaved locals/settings -------- */

static void test_eligibility_and_metadata(void)
{
    const char *src =
        "const BASE: int = 10;\n"
        "operation double_it { (x: int) -> int = x + x; }\n"
        "@[guid: guid\"4E4D4610-00000001\", version: 3]\n"
        "block Gate {\n"
        "    in Start; in Stop; in Step;\n"
        "    out Done; out Faulted;\n"
        "    pin count: int = 7;\n"
        "    pin enabled: bool = true;\n"
        "    pin delay: time = 150ms;\n"
        "    local tag: str = \"hi\";\n"
        "    setting limit: int = 3;\n"
        "    local active_flag: bool = false;\n"
        "    reg acc: int = 0;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on step(Step) {\n"
        "        if enabled && !active_flag {\n"
        "            acc = acc + double_it(count) + BASE;\n"
        "            if acc >= limit { emit Done; }\n"
        "        }\n"
        "    }\n"
        "    on ping(message(\"Ping\")) {\n"
        "        emit Done;\n"
        "    }\n"
        "}\n"
        "@[guid: guid\"4E4D4610-00000002\", version: 1]\n"
        "block StructuralIdentity {\n"
        "    in Go; out Done;\n"
        "    node n: Nop;\n"
        "    link Go -> n.in[0];\n"
        "    link n.out[0] -> Done;\n"
        "}\n"
        "block NonIdentityHelper {\n"
        "    in Go; out Done;\n"
        "    on go(Go) { emit Done; }\n"
        "}\n"
        "script Demo on none {\n"
        "    in Start; in Stop; in Step; out Done;\n"
        "    @[guid: guid\"4E4D4610-00000003\", version: 2]\n"
        "    block InPlaceBehavior {\n"
        "        in Go; out Out;\n"
        "        on go(Go) { emit Out; }\n"
        "    }\n"
        "    node g: Gate;\n"
        "    node p: InPlaceBehavior;\n"
        "    link Start -> g.in[0];\n"
        "    link Stop -> g.in[1];\n"
        "    link Step -> g.in[2];\n"
        "    link g.out[0] -> p.in[0];\n"
        "    link p.out[0] -> Done;\n"
        "}\n";

    const nmf_source_t source = {"meta.nmf", src, strlen(src)};
    nmf_runtime_library_t *lib = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t st = nmf_runtime_compile(&source, 1, test_libraries(), &lib, &d);
    CHECK(st == NMF_OK, "compile failed: %s", d.detail ? d.detail : nmf_status_name(st));
    nmf_diagnostic_release(&d);
    if (!lib)
        return;

    /* Gate + InPlaceBehavior compiled; StructuralIdentity & NonIdentityHelper skipped. */
    CHECK(nmf_runtime_library_count(lib) == 2, "expected 2 runtime blocks, got %zu",
          nmf_runtime_library_count(lib));

    const nmf_guid_t gate_guid = {0x4E4D4610u, 0x00000001u};
    const nmf_guid_t struct_guid = {0x4E4D4610u, 0x00000002u};
    const nmf_guid_t inplace_guid = {0x4E4D4610u, 0x00000003u};
    const nmf_runtime_block_t *gate = nmf_runtime_library_find(lib, gate_guid);
    CHECK(gate != NULL, "Gate not found by guid");
    CHECK(nmf_runtime_library_find(lib, struct_guid) == NULL,
          "StructuralIdentity should not be compiled");
    CHECK(nmf_runtime_library_find(lib, inplace_guid) != NULL,
          "InPlaceBehavior should be compiled");

    if (gate) {
        nmf_block_info_t info;
        nmf_runtime_block_describe(gate, &info);
        CHECK(strcmp(info.name, "Gate") == 0, "unexpected name %s", info.name);
        CHECK(info.version == 3, "unexpected version %u", info.version);
        CHECK((info.flags & NMF_BEHAVIOR_MESSAGE_RECEIVER) != 0,
              "message handler should set NMF_BEHAVIOR_MESSAGE_RECEIVER (got 0x%x)", info.flags);
        CHECK(info.slots[NMF_SLOT_PULSE_IN] == 3, "expected 3 pulse inputs");
        CHECK(info.slots[NMF_SLOT_PULSE_OUT] == 2, "expected 2 pulse outputs");
        CHECK(info.slots[NMF_SLOT_IN] == 3, "expected 3 pins");
        CHECK(info.slots[NMF_SLOT_LOCAL] == 3, "expected 3 local/setting slots");

        nmf_runtime_slot_t s;
        CHECK(nmf_runtime_block_slot(gate, NMF_SLOT_IN, 0, &s) &&
                  strcmp(s.default_text, "7") == 0 && nmf_guid_equal(s.type_guid, NMF_GUID_INT),
              "pin 0 mismatch");
        CHECK(nmf_runtime_block_slot(gate, NMF_SLOT_IN, 1, &s) &&
                  strcmp(s.default_text, "TRUE") == 0 && nmf_guid_equal(s.type_guid, NMF_GUID_BOOL),
              "pin 1 mismatch");
        CHECK(nmf_runtime_block_slot(gate, NMF_SLOT_IN, 2, &s) &&
                  strcmp(s.default_text, "0m 0s 150ms") == 0 &&
                  nmf_guid_equal(s.type_guid, NMF_GUID_TIME),
              "pin 2 mismatch: got '%s'", s.default_text ? s.default_text : "(null)");
        CHECK(nmf_runtime_block_slot(gate, NMF_SLOT_LOCAL, 0, &s) && !s.setting &&
                  strcmp(s.default_text, "hi") == 0 && nmf_guid_equal(s.type_guid, NMF_GUID_STRING),
              "local 0 mismatch");
        CHECK(nmf_runtime_block_slot(gate, NMF_SLOT_LOCAL, 1, &s) && s.setting &&
                  strcmp(s.default_text, "3") == 0,
              "setting 1 mismatch");
        CHECK(nmf_runtime_block_slot(gate, NMF_SLOT_LOCAL, 2, &s) && !s.setting &&
                  strcmp(s.default_text, "FALSE") == 0,
              "local 2 mismatch");

        /* Check parameter-to-slot mapping skips unread `tag: str` at local index 0. */
        CHECK(nmf_runtime_block_parameter_count(gate) == 5, "expected 5 read parameters, got %zu",
              nmf_runtime_block_parameter_count(gate));
        nmf_runtime_parameter_t p;
        CHECK(nmf_runtime_block_parameter(gate, 3, &p) && strcmp(p.name, "limit") == 0 &&
                  p.lane == NMF_SLOT_LOCAL && p.slot_index == 1 && p.default_word == 3,
              "limit parameter mapping mismatch");
        CHECK(nmf_runtime_block_parameter(gate, 4, &p) && strcmp(p.name, "active_flag") == 0 &&
                  p.lane == NMF_SLOT_LOCAL && p.slot_index == 2 && p.default_word == 0,
              "active_flag parameter mapping mismatch");

        CHECK(nmf_runtime_block_message_count(gate) == 1 &&
                  strcmp(nmf_runtime_block_message(gate, 0), "Ping") == 0,
              "message table mismatch");

        /* Execute and verify source operation + file const + fallback defaults + overrides. */
        nmf_runtime_instance_t *inst = NULL;
        CHECK(nmf_runtime_instance_create(gate, &inst) == NMF_OK, "instance create failed");
        test_env_t env_state = {0};
        nmf_runtime_env_t env = make_env(&env_state);
        nmf_runtime_visit_result_t res = {0};

        /* Start (bit 0) */
        CHECK(nmf_runtime_visit(inst, 1u << 0, 1, 16.0, &env, &res) == NMF_OK, "start visit failed");
        CHECK(nmf_runtime_active(inst) && res.waiting == 1 && nmf_runtime_awaits_message(inst, 0),
              "should be active and awaiting Ping");

        /* Step (bit 2) using defaults: acc = 0 + 2*7 + 10 = 24 >= 3 -> emits Done (bit 0) */
        env_state.emitted = 0;
        CHECK(nmf_runtime_visit(inst, 1u << 2, 2, 16.0, &env, &res) == NMF_OK, "step visit failed");
        CHECK(env_state.emitted == 1u && nmf_runtime_register(inst, "acc")[0] == 24,
              "unexpected acc=%d emitted=%u", nmf_runtime_register(inst, "acc")[0],
              env_state.emitted);

        /* Override active_flag (local slot 2) = 1 -> suppresses Done */
        env_state.has_local[2] = true;
        env_state.locals[2] = 1;
        env_state.emitted = 0;
        CHECK(nmf_runtime_visit(inst, 1u << 2, 3, 16.0, &env, &res) == NMF_OK, "step 2 failed");
        CHECK(env_state.emitted == 0 && nmf_runtime_register(inst, "acc")[0] == 24,
              "local override should suppress handler body");

        /* Deliver Ping message -> emits Done */
        nmf_runtime_deliver_message(inst, 0);
        env_state.emitted = 0;
        CHECK(nmf_runtime_visit(inst, 0, 4, 16.0, &env, &res) == NMF_OK, "msg visit failed");
        CHECK(env_state.emitted == 1u && nmf_runtime_awaits_message(inst, 0),
              "Ping delivery should emit Done and re-arm");

        /* Reset clears active, waiting, and restores registers */
        nmf_runtime_instance_reset(inst);
        CHECK(!nmf_runtime_active(inst) && nmf_runtime_waiting(inst) == 0 &&
                  nmf_runtime_register(inst, "acc")[0] == 0,
              "reset should restore initial state");
        nmf_runtime_instance_destroy(inst);
    }

    nmf_runtime_library_destroy(lib);
}

/* ---- Test 2: for loops, vec3, wall timers, FSM, order, multi-instance -- */

static void test_step_only_features_and_isolation(void)
{
    const char *src =
        "@[guid: guid\"4E4D4610-00000010\", version: 1]\n"
        "block Advanced {\n"
        "    in Start; in Stop; in Run; in Overflow;\n"
        "    out Ready; out WallFired; out First; out Second;\n"
        "    pin n: int = 4;\n"
        "    reg total: int = 0;\n"
        "    reg pos: vec3 = vec3(1.0, 2.0, 3.0);\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    timer alarm: wall {\n"
        "        emit WallFired;\n"
        "    }\n"
        "    on run(Run) {\n"
        "        for i in 1..=8 {\n"
        "            if i <= n { total = total + i; }\n"
        "        }\n"
        "        pos = vec3(2.0, 4.0, 3.0);\n"
        "        after alarm(10ms);\n"
        "        emit Ready;\n"
        "    }\n"
        "    on ovf(Overflow) {\n"
        "        total = 2147483647 + 1;\n"
        "        emit Ready;\n"
        "    }\n"
        "    on msg_b(message(\"Go\")) { emit Second; }\n"
        "    on msg_a(message(\"Go\")) { emit First; }\n"
        "    order run < ovf;\n"
        "    order msg_a < msg_b;\n"
        "}\n";

    const nmf_source_t source = {"advanced.nmf", src, strlen(src)};
    nmf_runtime_library_t *lib = NULL;
    nmf_diagnostic_t d = {0};
    CHECK(nmf_runtime_compile(&source, 1, test_libraries(), &lib, &d) == NMF_OK,
          "compile Advanced failed: %s", d.detail ? d.detail : "");
    nmf_diagnostic_release(&d);
    if (!lib)
        return;

    const nmf_runtime_block_t *blk = nmf_runtime_library_block(lib, 0);
    nmf_runtime_instance_t *a = NULL, *b = NULL;
    CHECK(nmf_runtime_instance_create(blk, &a) == NMF_OK, "create a failed");
    CHECK(nmf_runtime_instance_create(blk, &b) == NMF_OK, "create b failed");

    test_env_t ea = {.wall_ns = 1000000000ULL, .wall_ok = true};
    test_env_t eb = {.wall_ns = 1000000000ULL, .wall_ok = true};
    eb.has_pin[0] = true;
    eb.pins[0] = 6; /* sum(1..=6) = 21 vs default sum(1..=4) = 10 */

    nmf_runtime_env_t env_a = make_env(&ea);
    nmf_runtime_env_t env_b = make_env(&eb);
    nmf_runtime_visit_result_t ra = {0}, rb = {0};

    /* Start both independently */
    CHECK(nmf_runtime_visit(a, 1u << 0, 1, 16.0, &env_a, &ra) == NMF_OK, "start a");
    CHECK(nmf_runtime_visit(b, 1u << 0, 1, 16.0, &env_b, &rb) == NMF_OK, "start b");

    /* Run both: a gets 10, b gets 21, both arm 10ms wall timer */
    CHECK(nmf_runtime_visit(a, 1u << 2, 2, 16.0, &env_a, &ra) == NMF_OK, "run a");
    CHECK(nmf_runtime_visit(b, 1u << 2, 2, 16.0, &env_b, &rb) == NMF_OK, "run b");
    CHECK(nmf_runtime_register(a, "total")[0] == 10, "a total=%d", nmf_runtime_register(a, "total")[0]);
    CHECK(nmf_runtime_register(b, "total")[0] == 21, "b total=%d", nmf_runtime_register(b, "total")[0]);
    CHECK(nmf_runtime_register(a, "pos")[0] == float_bits(2.0f) &&
              nmf_runtime_register(a, "pos")[1] == float_bits(4.0f) &&
              nmf_runtime_register(a, "pos")[2] == float_bits(3.0f),
          "vec3 math mismatch");
    CHECK(ra.pending && rb.pending, "wall timer should keep instances pending");

    /* Advance wall clock by 9ms -> not due yet */
    ea.emitted = 0;
    ea.wall_ns += 9000000ULL;
    CHECK(nmf_runtime_visit(a, 0, 3, 16.0, &env_a, &ra) == NMF_OK, "tick a 9ms");
    CHECK(ea.emitted == 0 && ra.pending, "wall timer fired early");

    /* Advance wall clock by +1ms (total 10ms) -> fires on a; b still at 0ms elapsed */
    ea.wall_ns += 1000000ULL;
    CHECK(nmf_runtime_visit(a, 0, 4, 16.0, &env_a, &ra) == NMF_OK, "tick a 10ms");
    CHECK(ea.emitted == (1u << 1) && !ra.pending, "wall timer should fire on a");
    eb.emitted = 0;
    CHECK(nmf_runtime_visit(b, 0, 4, 16.0, &env_b, &rb) == NMF_OK, "tick b 0ms");
    CHECK(eb.emitted == 0 && rb.pending, "b must stay isolated from a's clock");

    /* Overflow faults cleanly without corrupting total or stopping instance */
    ea.emitted = 0;
    CHECK(nmf_runtime_visit(a, 1u << 3, 5, 16.0, &env_a, &ra) == NMF_OK, "overflow visit");
    CHECK(ra.fault && ea.emitted == 0 && nmf_runtime_register(a, "total")[0] == 10,
          "overflow should fault without writing total or emitting Ready");

    /* Verify explicit order msg_a < msg_b on shared message delivery */
    nmf_runtime_deliver_message(a, 0);
    ea.emitted = 0;
    ea.emit_count = 0;
    CHECK(nmf_runtime_visit(a, 0, 6, 16.0, &env_a, &ra) == NMF_OK, "msg visit");
    CHECK(ea.emitted == ((1u << 2) | (1u << 3)) && ea.emit_count == 2,
          "both ordered message handlers should run");

    nmf_runtime_instance_destroy(a);
    nmf_runtime_instance_destroy(b);
    nmf_runtime_library_destroy(lib);
}

/* ---- Test 3: nmf::build inline vs registered realization --------------- */

typedef struct runtime_overlay_catalog {
    nmf_catalog_t base;
    const nmf_runtime_library_t *library;
    bool corrupt_version; /* To verify contract mismatch rejection. */
} runtime_overlay_catalog_t;

enum { OVERLAY_BASE = 0x1000000u };

static const nmf_runtime_block_t *overlay_block(const runtime_overlay_catalog_t *c, nmf_entry_t id)
{
    if (!c->library || id < OVERLAY_BASE)
        return NULL;
    return nmf_runtime_library_block(c->library, (size_t)(id - OVERLAY_BASE));
}

static nmf_entry_t overlay_find(void *user, const char *name)
{
    const runtime_overlay_catalog_t *c = user;
    if (c->library) {
        size_t count = nmf_runtime_library_count(c->library);
        nmf_entry_t found = 0;
        for (size_t i = 0; i < count; i++) {
            nmf_block_info_t info;
            nmf_runtime_block_describe(nmf_runtime_library_block(c->library, i), &info);
            const char *bname = info.host_name ? info.host_name : info.name;
            if (bname && strcmp(bname, name) == 0) {
                if (found)
                    return 0;
                found = OVERLAY_BASE + i;
            }
        }
        if (found)
            return found;
    }
    return c->base.find(c->base.user, name);
}

static nmf_entry_t overlay_lookup(void *user, nmf_guid_t guid)
{
    const runtime_overlay_catalog_t *c = user;
    if (c->library) {
        size_t count = nmf_runtime_library_count(c->library);
        for (size_t i = 0; i < count; i++) {
            nmf_block_info_t info;
            nmf_runtime_block_describe(nmf_runtime_library_block(c->library, i), &info);
            if (nmf_guid_equal(info.guid, guid))
                return OVERLAY_BASE + i;
        }
    }
    return c->base.lookup(c->base.user, guid);
}

static int overlay_describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    const runtime_overlay_catalog_t *c = user;
    const nmf_runtime_block_t *b = overlay_block(c, entry);
    if (!b)
        return c->base.describe(c->base.user, entry, out);
    nmf_block_info_t info;
    nmf_runtime_block_describe(b, &info);
    *out = (nmf_prototype_info_t){
        .guid = info.guid,
        .name = info.host_name ? info.host_name : info.name,
        .version = c->corrupt_version ? info.version + 1u : info.version,
        .flags = info.flags,
        .compatible_class = info.compatible_class_id ? info.compatible_class_id
                                                     : NMF_CLASS_BEHAVIORAL_OBJECT,
    };
    memcpy(out->slots, info.slots, sizeof(out->slots));
    return 0;
}

static int overlay_slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                        nmf_slot_info_t *out)
{
    const runtime_overlay_catalog_t *c = user;
    const nmf_runtime_block_t *b = overlay_block(c, entry);
    if (!b)
        return c->base.slot(c->base.user, entry, kind, index, out);
    nmf_runtime_slot_t s;
    if (!nmf_runtime_block_slot(b, kind, index, &s))
        return 1;
    nmf_guid_t tguid = s.type_guid;
    if (s.type && !tguid.d1 && !tguid.d2)
        (void)c->base.type(c->base.user, s.type, &tguid);
    *out = (nmf_slot_info_t){
        .name = s.name,
        .type = tguid,
        .value = s.default_text,
        .setting = s.setting,
        .literal = false,
    };
    return 0;
}

static bool overlay_type(void *u, const char *n, nmf_guid_t *o)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.type(c->base.user, n, o);
}
static const char *overlay_type_name(void *u, nmf_guid_t t)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.type_name(c->base.user, t);
}
static bool overlay_class_type(void *u, int cid, nmf_guid_t *o)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.class_type(c->base.user, cid, o);
}
static bool overlay_type_info(void *u, nmf_guid_t t, nmf_type_info_t *o)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.type_info(c->base.user, t, o);
}
static bool overlay_compatible(void *u, nmf_guid_t a, nmf_guid_t b)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.compatible(c->base.user, a, b);
}
static bool overlay_member(void *u, nmf_guid_t t, size_t i, nmf_type_member_t *o)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.member(c->base.user, t, i, o);
}
static const char *overlay_operation(void *u, nmf_guid_t g, size_t *f)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.operation(c->base.user, g, f);
}
static bool overlay_operation_function(void *u, nmf_guid_t g, size_t i,
                                       nmf_operation_function_t *o)
{
    const runtime_overlay_catalog_t *c = u;
    return c->base.operation_function(c->base.user, g, i, o);
}

static nmf_catalog_t make_overlay_catalog(runtime_overlay_catalog_t *ov)
{
    return (nmf_catalog_t){
        .size = sizeof(nmf_catalog_t),
        .user = ov,
        .find = overlay_find,
        .describe = overlay_describe,
        .slot = overlay_slot,
        .type = overlay_type,
        .type_name = overlay_type_name,
        .class_type = overlay_class_type,
        .type_info = overlay_type_info,
        .compatible = overlay_compatible,
        .lookup = overlay_lookup,
        .member = overlay_member,
        .operation = overlay_operation,
        .operation_function = overlay_operation_function,
    };
}

static void test_build_realization_modes(void)
{
    const char *src =
        "@[guid: guid\"4E4D4620-00000001\", version: 1]\n"
        "block Gate {\n"
        "    in Start; in Stop; in Go; out Done;\n"
        "    pin limit: int = 2;\n"
        "    setting fast: bool = false;\n"
        "    reg count: int = 0;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on go(Go) {\n"
        "        count = count + 1;\n"
        "        if fast || count >= limit { emit Done; }\n"
        "    }\n"
        "}\n"
        "block PassThrough {\n"
        "    in In; out Out;\n"
        "    node n: Nop;\n"
        "    link In -> n.in[0];\n"
        "    link n.out[0] -> Out;\n"
        "}\n"
        "script Demo on none {\n"
        "    in Start; in Stop; in Go; out Out;\n"
        "    node p: PassThrough;\n"
        "    node g: Gate with { pin limit = 5; setting fast = true; }\n"
        "    link Start -> g.in[0];\n"
        "    link Stop -> g.in[1];\n"
        "    link Go -> p.in[0];\n"
        "    link p.out[0] -> g.in[2];\n"
        "    link g.out[0] -> Out;\n"
        "}\n";

    const nmf_source_t source = {"realize.nmf", src, strlen(src)};
    nmf_runtime_library_t *lib = NULL;
    nmf_diagnostic_t d = {0};
    CHECK(nmf_runtime_compile(&source, 1, test_libraries(), &lib, &d) == NMF_OK,
          "runtime compile failed: %s", d.detail ? d.detail : "");
    nmf_diagnostic_release(&d);
    if (!lib)
        return;

    fake_host_t cat_host = {0};
    runtime_overlay_catalog_t ov = {.base = fake_catalog(&cat_host), .library = lib};
    nmf_catalog_t cat = make_overlay_catalog(&ov);

    /* 1. Inline build expands Gate into a graph with $flow.block local. */
    fake_host_t inline_host = {0};
    nmf_builder_t ib = fake_builder(&inline_host);
    nmf_host_t h_in = {.size = sizeof(h_in), .catalog = &cat, .builder = &ib};
    nmf_build_options_t opt_in = {.size = sizeof(opt_in), .realization = NMF_REALIZE_INLINE};
    nmf_script_t s_in = {0};
    CHECK(nmf_build_script_ex(&source, 1, test_libraries(), &h_in, &opt_in, &s_in, &d) == NMF_OK,
          "inline build failed: %s", d.detail ? d.detail : "");
    CHECK(inline_host.log.data && strstr(inline_host.log.data, "$flow.block") != NULL,
          "inline build should emit $flow.block identity local");
    nmf_diagnostic_release(&d);
    fake_host_release(&inline_host);

    /* 2. Registered build emits Gate as a single node of its GUID, while
     * PassThrough (no identity) still expands inline as a graph. */
    fake_host_t reg_host = {0};
    nmf_builder_t rb = fake_builder(&reg_host);
    nmf_host_t h_reg = {.size = sizeof(h_reg), .catalog = &cat, .builder = &rb};
    nmf_build_options_t opt_reg = {.size = sizeof(opt_reg), .realization = NMF_REALIZE_REGISTERED};
    nmf_script_t s_reg = {0};
    CHECK(nmf_build_script_ex(&source, 1, test_libraries(), &h_reg, &opt_reg, &s_reg, &d) == NMF_OK,
          "registered build failed: %s", d.detail ? d.detail : "");
    CHECK(reg_host.log.data && strstr(reg_host.log.data, "4e4d4620-00000001") != NULL,
          "registered build should emit node with Gate's guid:\n%s",
          reg_host.log.data ? reg_host.log.data : "");
    CHECK(reg_host.log.data && strstr(reg_host.log.data, "$flow.block") == NULL,
          "registered build must not emit $flow.block");
    CHECK(reg_host.log.data && strstr(reg_host.log.data, "in #1 \"p\"") != NULL,
          "non-identity helper block must still expand inline as a graph:\n%s",
          reg_host.log.data ? reg_host.log.data : "");
    CHECK(s_reg.objects < s_in.objects,
          "registered script (%zu objs) should be much smaller than inline (%zu objs)",
          s_reg.objects, s_in.objects);
    nmf_diagnostic_release(&d);
    fake_host_release(&reg_host);

    /* 3. Unregistered host rejects registered realization cleanly. */
    runtime_overlay_catalog_t empty_ov = {.base = fake_catalog(&cat_host), .library = NULL};
    nmf_catalog_t empty_cat = make_overlay_catalog(&empty_ov);
    fake_host_t fail_host = {0};
    nmf_builder_t fb = fake_builder(&fail_host);
    nmf_host_t h_empty = {.size = sizeof(h_empty), .catalog = &empty_cat, .builder = &fb};
    nmf_script_t s_fail = {0};
    CHECK(nmf_build_script_ex(&source, 1, test_libraries(), &h_empty, &opt_reg, &s_fail, &d) !=
              NMF_OK,
          "registered build without registered prototype must fail");
    CHECK(d.detail && strstr(d.detail, "4E4D4620-00000001") != NULL,
          "missing prototype diagnostic should name guid: %s", d.detail ? d.detail : "(null)");
    nmf_diagnostic_release(&d);
    fake_host_release(&fail_host);

    /* 4. Contract mismatch (wrong version on host) rejects cleanly. */
    runtime_overlay_catalog_t bad_ov = {
        .base = fake_catalog(&cat_host), .library = lib, .corrupt_version = true};
    nmf_catalog_t bad_cat = make_overlay_catalog(&bad_ov);
    nmf_host_t h_bad = {.size = sizeof(h_bad), .catalog = &bad_cat, .builder = &fb};
    CHECK(nmf_build_script_ex(&source, 1, test_libraries(), &h_bad, &opt_reg, &s_fail, &d) !=
              NMF_OK,
          "contract mismatch must fail");
    CHECK(d.detail && strstr(d.detail, "version") != NULL,
          "mismatch diagnostic should mention version: %s", d.detail ? d.detail : "(null)");
    nmf_diagnostic_release(&d);
    fake_host_release(&fail_host);

    /* 5. Structural identity block is refused under registered realization (§3.10.6). */
    const char *struct_src =
        "@[guid: guid\"4E4D4620-00000009\", version: 1]\n"
        "block HasNode {\n"
        "    in Go; out Done;\n"
        "    node n: Nop;\n"
        "    link Go -> n.in[0];\n"
        "    link n.out[0] -> Done;\n"
        "}\n"
        "script Demo on none {\n"
        "    in Go; out Done;\n"
        "    node h: HasNode;\n"
        "    link Go -> h.in[0];\n"
        "    link h.out[0] -> Done;\n"
        "}\n";
    const nmf_source_t struct_source = {"struct.nmf", struct_src, strlen(struct_src)};
    CHECK(nmf_build_script_ex(&struct_source, 1, test_libraries(), &h_reg, &opt_reg, &s_fail,
                              &d) == NMF_UNSUPPORTED,
          "structural identity block must be refused under registered realization");
    CHECK(d.detail && strstr(d.detail, "pure behavior") != NULL,
          "refusal diagnostic should explain pure behavior rule: %s",
          d.detail ? d.detail : "(null)");
    nmf_diagnostic_release(&d);
    fake_host_release(&reg_host);
    /* Same structural identity block still builds cleanly inline. */
    CHECK(nmf_build_script_ex(&struct_source, 1, test_libraries(), &h_in, &opt_in, &s_in, &d) ==
              NMF_OK,
          "structural identity block should still build inline: %s", d.detail ? d.detail : "");
    nmf_diagnostic_release(&d);
    fake_host_release(&inline_host);

    nmf_runtime_library_destroy(lib);
}

static void env_publish(void *user, const nmf_runtime_parameter_t *p, int32_t word)
{
    test_env_t *env = user;
    CHECK(p->lane == NMF_SLOT_OUT && p->slot_index == 0 && !strcmp(p->name, "Count"),
          "wrong output binding");
    if (env->writes < 4)
        env->published[env->writes] = word;
    ++env->writes;
}

static void env_store_local(void *user, const nmf_runtime_parameter_t *p, int32_t word)
{
    test_env_t *env = user;
    CHECK(p->lane == NMF_SLOT_LOCAL && p->slot_index < 8, "wrong local binding");
    env->locals[p->slot_index] = word;
    env->has_local[p->slot_index] = true;
}

/* A local is the host's: a write goes there and a read comes from there, so a
 * node that writes it between visits is seen, and a reset leaves it alone. */
static void test_shared_local(void)
{
    const char src[] =
        "@[guid: guid\"4E4D4610-0000000A\", version: 1]\n"
        "block Share { in Go; out Done; setting Step: int = 2; local Total: int = 5;\n"
        "    on run(Go) { Total += Step; Total *= 2; if Total == 14 { emit Done; } }\n"
        "}\n";
    const nmf_source_t source = {"share.nmf", src, sizeof(src) - 1};
    nmf_diagnostic_t d = {0};
    nmf_runtime_library_t *lib = NULL;
    CHECK(nmf_runtime_compile(&source, 1, test_libraries(), &lib, &d) == NMF_OK &&
          nmf_runtime_library_count(lib) == 1, "compile Share: %s", d.detail ? d.detail : "");
    nmf_diagnostic_release(&d);
    const nmf_runtime_block_t *block = nmf_runtime_library_block(lib, 0);
    nmf_runtime_instance_t *instance = NULL;
    if (!block || nmf_runtime_instance_create(block, &instance) != NMF_OK) {
        CHECK(false, "missing Share instance");
        nmf_runtime_library_destroy(lib);
        return;
    }
    size_t total = 0;
    for (size_t i = 0; i < nmf_runtime_block_parameter_count(block); ++i) {
        nmf_runtime_parameter_t p;
        if (nmf_runtime_block_parameter(block, i, &p) && !strcmp(p.name, "Total"))
            total = p.slot_index;
    }
    test_env_t env = {0};
    nmf_runtime_env_t hooks = make_env(&env);
    hooks.publish_parameter = env_store_local;
    uint32_t outputs = 0;
    CHECK(nmf_runtime_visit(instance, 1, 1, 1, &hooks, NULL) == NMF_OK &&
          nmf_runtime_last_visit(instance, NULL, &outputs, NULL) && outputs == 1 &&
          env.locals[total] == 14, "a local's writes reach the host in order");
    env.locals[total] = 5; /* A node writes it. */
    CHECK(nmf_runtime_visit(instance, 1, 2, 1, &hooks, NULL) == NMF_OK &&
          nmf_runtime_last_visit(instance, NULL, &outputs, NULL) && outputs == 1 &&
          env.locals[total] == 14, "the handler reads what the node wrote");
    nmf_runtime_instance_reset(instance);
    CHECK(nmf_runtime_visit(instance, 1, 3, 1, &hooks, NULL) == NMF_OK && env.locals[total] == 32,
          "a reset keeps the host's local");
    nmf_runtime_instance_destroy(instance);
    nmf_runtime_library_destroy(lib);
}

static void test_output_publication(void)
{
    const char src[] =
        "@[guid: guid\"4E4D4610-00000009\", version: 1]\n"
        "block Publish { in Go; out Done; pout Count: int = 5;\n"
        "    pin divisor: int = 2;\n"
        "    on run(Go) { Count += 1; Count /= divisor; emit Done; }\n"
        "}\n";
    const nmf_source_t source = {"publish.nmf", src, sizeof(src) - 1};
    nmf_diagnostic_t d = {0};
    nmf_runtime_library_t *lib = NULL;
    CHECK(nmf_runtime_compile(&source, 1, test_libraries(), &lib, &d) == NMF_OK &&
          nmf_runtime_library_count(lib) == 1, "compile Publish: %s", d.detail ? d.detail : "");
    nmf_diagnostic_release(&d);
    const nmf_runtime_block_t *block = nmf_runtime_library_block(lib, 0);
    nmf_runtime_instance_t *instance = NULL;
    if (!block || nmf_runtime_instance_create(block, &instance) != NMF_OK) {
        CHECK(false, "missing Publish instance");
        nmf_runtime_library_destroy(lib);
        return;
    }
    test_env_t env = {0};
    nmf_runtime_env_t hooks = make_env(&env);
    hooks.publish_parameter = env_publish;
    uint32_t inputs = 0, outputs = 0;
    bool fault = false;
    CHECK(!nmf_runtime_last_visit(instance, NULL, NULL, NULL), "spurious initial visit");
    CHECK(nmf_runtime_visit(instance, 1, 1, 1, &hooks, NULL) == NMF_OK &&
          nmf_runtime_last_visit(instance, &inputs, &outputs, &fault) &&
          inputs == 1 && outputs == 1 && !fault && env.writes == 2 &&
          env.published[0] == 6 && env.published[1] == 3, "output order and read-after-write");
    env.has_pin[0] = true;
    CHECK(nmf_runtime_visit(instance, 1, 2, 1, &hooks, NULL) == NMF_OK &&
          nmf_runtime_last_visit(instance, NULL, &outputs, &fault) && fault && !outputs &&
          env.writes == 3 && env.published[2] == 4, "failed division must not publish");
    nmf_runtime_instance_reset(instance);
    CHECK(!nmf_runtime_last_visit(instance, NULL, NULL, NULL), "reset left a stale visit");
    CHECK(nmf_runtime_visit(instance, 1, 3, 1, &hooks, NULL) == NMF_OK &&
          env.writes == 4 && env.published[3] == 6, "reset must restore the output default");
    nmf_runtime_instance_destroy(instance);
    nmf_runtime_library_destroy(lib);
}

/* Same message, distinct simultaneous recipients. The registered runtime
 * keeps a slot per receiver even if the native profile cannot order them. */
static void test_message_targets(void)
{
    const char source[] =
        "script Listeners on none { in Start; in Stop; out Owner; out Named; out Third;"
        " lifecycle(start: Start, stop: Stop);"
        " on here(message(\"Ping\")) { emit Owner; }"
        " on there(message(\"Ping\", target: object(\"Other\"))) { emit Named; }"
        " on last(message(\"Ping\", target: object(\"Another\"))) { emit Third; } }";
    const nmf_source_t entry = {"targets.nmf", source, sizeof(source) - 1};
    nmf_program_t *program = NULL;
    nmf_runtime_library_t *lib = NULL;
    nmf_runtime_instance_t *instance = NULL;
    nmf_diagnostic_t diag = {0};
    CHECK(nmf_program_analyze(&entry, 1, test_libraries(), &program, &diag) == NMF_OK &&
          nmf_runtime_compile_behavior(nmf_program_behavior(program, 0), "Listeners",
              (nmf_guid_t){0x4E4D4610u, 19}, 1, &lib, &diag) == NMF_OK,
          "message targets: %s", diag.detail ? diag.detail : "cannot compile");
    if (lib) {
        const nmf_runtime_block_t *block = nmf_runtime_library_block(lib, 0);
        test_env_t state = {0};
        nmf_runtime_env_t env = make_env(&state);
        CHECK(nmf_runtime_block_message_count(block) == 3 &&
              nmf_runtime_instance_create(block, &instance) == NMF_OK &&
              nmf_runtime_visit(instance, 1, 1, 1, &env, NULL) == NMF_OK,
              "three subscriptions must be armed");
        unsigned seen = 0;
        for (size_t i = 0; instance && i < 3; ++i) {
            const char *name = nmf_runtime_block_message_target(block, i);
            unsigned bit = !name ? 1u : !strcmp(name, "Other") ? 2u : !strcmp(name, "Another") ? 4u : 0;
            state.emitted = 0;
            CHECK(!nmf_runtime_block_message_entity(block, i) && nmf_runtime_awaits_message(instance, i),
                  "wrong subscription %zu", i);
            nmf_runtime_deliver_message(instance, i);
            CHECK(nmf_runtime_visit(instance, 0, i + 2, 1, &env, NULL) == NMF_OK && state.emitted == bit,
                  "message %zu reached outputs %u instead of %u", i, state.emitted, bit);
            seen |= bit;
        }
        CHECK(seen == 7, "message targets were merged");
    }
    nmf_diagnostic_release(&diag);
    nmf_runtime_instance_destroy(instance);
    nmf_runtime_library_destroy(lib);
    nmf_program_destroy(program);
}

int main(void)
{
    test_message_targets();
    test_eligibility_and_metadata();
    test_output_publication();
    test_shared_local();
    test_step_only_features_and_isolation();
    test_build_realization_modes();
    if (failed) {
        fprintf(stderr, "runtime_test: %d check(s) failed\n", failed);
        return EXIT_FAILURE;
    }
    printf("runtime_test: all checks passed\n");
    return EXIT_SUCCESS;
}
