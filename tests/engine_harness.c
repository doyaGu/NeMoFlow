#include "engine_harness.h"

#include "../src/behavior/interpret.h"
#include "../src/synthesis/native.h"
#include "behaviors.h"
#include "script.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct scenario_storage {
    behavior_set_t set;
    char *text;
    nmf_ast_items_t declarations;
} scenario_storage_t;

double nmf_test_native_time_limit_ms(void)
{
    return (double)NMF_NATIVE_TIME_LIMIT_MS;
}

double nmf_test_native_time_quanta_per_ms(void)
{
    return (double)NMF_NATIVE_TIME_QUANTA_PER_MS;
}

const nmf_libraries_t *nmf_test_libraries(void)
{
    return test_libraries();
}

/* The graph's own pulse ports, which come before the siblings' (§3.16, U2). */
static size_t own_ports(const nmf_pulse_t *pulses, size_t count)
{
    size_t own = 0;
    while (own < count && !pulses[own].node.size)
        own++;
    return own;
}

/* The pin of the behavior a scenario line gives a value, when it is an
 * `input` of one; NULL otherwise. */
static const nmf_parameter_t *pin_input(const nmf_behavior_t *b, char *const *w, size_t n)
{
    if (n != 3 || strcmp(w[0], "input"))
        return NULL;
    for (size_t i = 0; i < b->parameter_count; i++) {
        const nmf_parameter_t *p = &b->parameters[i];
        if (p->lane == NMF_PORT_IN && p->name.size == strlen(w[1]) &&
            !memcmp(p->name.data, w[1], p->name.size))
            return p;
    }
    return NULL;
}

static bool starts_access(char *const *w, size_t n)
{
    return n && (!strcmp(w[0], "visit") || !strcmp(w[0], "send"));
}

/* A local of the harness for each pin the scenario gives a value before its
 * first visit, linked to the unit's pin. */
static void given_pins(nmf_buffer_t *out, const nmf_behavior_t *b, const char *script_text)
{
    char *copy = script_text ? malloc(strlen(script_text) + 1) : NULL, *cursor = copy;
    if (!copy) {
        out->failed |= script_text != NULL;
        return;
    }
    strcpy(copy, script_text);
    size_t given = 0;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        if (starts_access(w, n))
            break;
        const nmf_parameter_t *p = pin_input(b, w, n);
        if (!p)
            continue;
        double value = strtod(w[2], NULL);
        nmf_printf(out, " local given_%zu: %s = ", given,
                   p->type == NMF_TYPE_BOOL ? "bool" : p->type == NMF_TYPE_TIME ? "time" : "int");
        if (p->type == NMF_TYPE_BOOL)
            nmf_printf(out, "%s", value != 0 ? "true" : "false");
        else if (p->type == NMF_TYPE_TIME)
            nmf_printf(out, "%gms", value);
        else
            nmf_printf(out, "%lld", (long long)value);
        nmf_printf(out, ";\n link given_%zu -> unit.pin[\"%s\"];\n", given, w[1]);
        given++;
    }
    free(copy);
}

/* A source of two parts: the behavior's declarations as a block, printed
 * from the elaborated tree, and a harness script that holds one instance of
 * it, with the pins the scenario gives linked. NULL when memory runs out. */
static char *harness(nmf_ast_items_t declarations, const nmf_behavior_t *b, const char *script_text,
                     const nmf_ast_t *written, const nmf_guid_t *identity_guid, uint32_t version)
{
    nmf_ast_root_t unit_block = {.kind = NMF_ROOT_BLOCK,
                                 .name.text = {"FlowUnit", strlen("FlowUnit")},
                                 .as.block.items = declarations};
    nmf_ast_root_t **roots = calloc(written->root_count + 1, sizeof(*roots));
    if (!roots)
        return NULL;
    bool operations = false;
    for (size_t i = 0; i < written->root_count; i++)
        operations |= written->roots[i]->kind == NMF_ROOT_OPERATION_DEFINITION;
    size_t count = 0;
    for (size_t i = 0; operations && i < written->root_count; i++) {
        nmf_ast_root_t *v = written->roots[i];
        if (v->kind == NMF_ROOT_OPERATION_DEFINITION || v->kind == NMF_ROOT_CONST ||
            v->kind == NMF_ROOT_TYPE)
            roots[count++] = v;
    }
    roots[count++] = &unit_block;
    nmf_ast_t tree = {.roots = roots, .root_count = count};
    char *unit = NULL;
    size_t unit_size = 0;
    nmf_status_t printed = nmf_ast_print(&tree, &unit, &unit_size);
    free(roots);
    if (printed != NMF_OK)
        return NULL;
    nmf_buffer_t out = {0};
    if (identity_guid) {
        const char *block_kw = strstr(unit, "block FlowUnit");
        if (!block_kw) {
            free(unit);
            return NULL;
        }
        size_t prefix = (size_t)(block_kw - unit);
        nmf_append(&out, unit, prefix);
        nmf_printf(&out, "@[guid: guid\"%08X-%08X\", version: %u]\n",
                   (unsigned)identity_guid->d1, (unsigned)identity_guid->d2, (unsigned)version);
        nmf_append(&out, block_kw, unit_size - prefix);
    } else {
        nmf_append(&out, unit, unit_size);
    }
    free(unit);
    /* The drivers share a graph of their own, so every pulse of a frame has
     * left it before the unit runs: the pulses of one visit reach the unit in
     * one execution. */
    size_t inputs = own_ports(b->inputs, b->input_count);
    size_t outputs = own_ports(b->outputs, b->output_count);
    if (inputs) {
        nmf_printf(&out, "block FlowDrivers {\n in Go;\n");
        for (size_t i = 0; i < inputs; i++)
            nmf_printf(&out, " out Pulse%zu;\n node drive_%zu: Sequencer;\n"
                             " link Go -> drive_%zu.in[1];\n"
                             " link drive_%zu.out[1] -> Pulse%zu;\n",
                       i, i, i, i, i);
        nmf_printf(&out, "}\n");
    }
    nmf_printf(&out, "script Harness on none {\n in Go;\n"
                     " node unit: FlowUnit;\n");
    given_pins(&out, b, script_text);
    if (inputs)
        nmf_printf(&out, " node drivers: FlowDrivers;\n link Go -> drivers.in[\"Go\"];\n");
    for (size_t i = 0; i < inputs; i++)
        nmf_printf(&out, " link drivers.out[\"Pulse%zu\"] -> unit.in[\"%s\"];\n", i,
                   b->inputs[i].name.data);
    for (size_t i = 0; i < outputs; i++)
        nmf_printf(&out, " node sink_%zu: Nop;\n link unit.out[\"%s\"] -> sink_%zu.in[0];\n", i,
                   b->outputs[i].name.data, i);
    nmf_printf(&out, "}\n");
    nmf_append(&out, "", 1);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static uint64_t draw(uint64_t *state)
{
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    return *state * UINT64_C(0x2545F4914F6CDD1D);
}

static bool plain(const char *text)
{
    return !strpbrk(text, "\"\r\n");
}

/* Visits that pulse each input about one time in three, the lifecycle less
 * often, with durations a native graph can keep and now and then a message
 * one of the behavior's subscriptions waits for. NULL when a name cannot be
 * written as a word of a scenario. */
static char *invented(const nmf_behavior_t *b, const char *stem, const char *seed, size_t frames)
{
    static const char *const durations[] = {"0", "1", "16", "33.25", "0.5", "250", "1000"};
    uint64_t state = UINT64_C(0x9E3779B97F4A7C15);
    nmf_buffer_t out = {0};
    for (const char *p = stem; *p; p++)
        state = (state ^ (unsigned char)*p) * UINT64_C(0x100000001B3);
    for (const char *p = seed; *p; p++)
        state = (state ^ (unsigned char)*p) * UINT64_C(0x100000001B3);
    /* Only the graph's own inputs are driven; its siblings pulse what they do. */
    size_t inputs = own_ports(b->inputs, b->input_count);
    for (size_t i = 0; i < inputs; i++)
        if (!plain(b->inputs[i].name.data))
            return NULL;
    for (size_t frame = 1; frame <= frames; frame++) {
        for (size_t i = 0; i < b->reaction_count; i++) {
            const nmf_reaction_t *r = &b->reactions[i];
            if (r->trigger == NMF_TRIGGER_MESSAGE && !r->target.size && r->entity < 0 &&
                plain(r->message.data) && draw(&state) % 5 == 0)
                nmf_printf(&out, "send \"%s\"\n", r->message.data);
        }
        nmf_printf(&out, "visit %zu %s", frame,
                   durations[draw(&state) % (sizeof(durations) / sizeof(*durations))]);
        for (size_t i = 0; i < inputs; i++) {
            unsigned odds = (int)i == b->stop ? 16 : (int)i != b->start ? 3 : frame == 1 ? 1 : 12;
            if (draw(&state) % odds == 0)
                nmf_printf(&out, " \"%s\"", b->inputs[i].name.data);
        }
        nmf_printf(&out, "\n");
    }
    nmf_append(&out, "", 1);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static char *dup_text(const char *s)
{
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    if (copy)
        memcpy(copy, s, len + 1);
    return copy;
}

bool nmf_test_scenario_open(const char *path, const char *stem, const char *seed,
                            size_t invented_frames, nmf_test_scenario_t *out, char **error,
                            bool *skip_as_not_driven)
{
    memset(out, 0, sizeof(*out));
    if (error)
        *error = NULL;
    if (skip_as_not_driven)
        *skip_as_not_driven = false;

    const char *extension = strrchr(path, '.');
    bool written = !extension || strcmp(extension, ".nmf");
    char *source_path = sibling(path, ".nmf");
    size_t size = 0, script_size = 0;
    scenario_storage_t *storage = calloc(1, sizeof(*storage));
    char *script = NULL;

    if (!storage || !source_path || !read_file(source_path, &storage->text, &size) ||
        (written && !read_file(path, &script, &script_size))) {
        if (error)
            *error = dup_text("cannot read");
        free(source_path);
        free(script);
        if (storage) {
            free(storage->text);
            free(storage);
        }
        return false;
    }
    free(source_path);

    /* The behavior the scenario names, or the first one. */
    const char *wanted = NULL;
    size_t wanted_len = 0;
    char *named = script ? strstr(script, "\nbehavior ") : NULL;
    if (script && !strncmp(script, "behavior ", 9))
        named = script - 1;
    if (named) {
        const char *p = named + 10;
        while (*p == ' ' || *p == '\t')
            p++;
        wanted_len = strcspn(p, " \t\r\n");
        if (wanted_len)
            wanted = p;
    }

    bool opened = behaviors_open(&storage->set, storage->text, size);
    const nmf_behavior_t *b = NULL;
    nmf_ast_items_t declarations = {0};
    for (size_t i = 0; opened && !b && i < storage->set.count; i++) {
        const char *candidate = storage->set.items[i].name;
        if (!wanted ||
            (strlen(candidate) == wanted_len && !memcmp(candidate, wanted, wanted_len))) {
            b = storage->set.items[i].model;
            declarations = storage->set.items[i].declarations;
        }
    }

    char *wrapped = NULL;
    if (!b || b->input_count > 32 || b->output_count > 32 ||
        !(wrapped = harness(declarations, b, written ? script : NULL,
                            storage->set.sources.units[0].tree, NULL, 0)) ||
        (!written && !(script = invented(b, stem, seed ? seed : "", invented_frames)))) {
        if (error) {
            nmf_buffer_t msg = {0};
            nmf_printf(&msg, "no behavior to wrap: %s", storage->set.error);
            nmf_append(&msg, "", 1);
            *error = msg.failed ? NULL : msg.data;
            if (msg.failed)
                free(msg.data);
        }
        if (skip_as_not_driven && !written)
            *skip_as_not_driven = true;
        free(wrapped);
        free(script);
        behaviors_close(&storage->set);
        free(storage->text);
        free(storage);
        return false;
    }

    out->behavior = b;
    out->wrapped = wrapped;
    out->script = script;
    out->own_inputs = own_ports(b->inputs, b->input_count);
    out->own_outputs = own_ports(b->outputs, b->output_count);
    out->input_count = b->input_count;
    out->output_count = b->output_count;
    out->register_count = b->register_count;
    out->written = written;
    out->beside = out->own_inputs < b->input_count || out->own_outputs < b->output_count;
    out->timed = false;
    for (size_t i = 0; i < b->timer_count; i++)
        out->timed |= b->timers[i].clock == NMF_CLOCK_ACTIVITY;
    storage->declarations = declarations;
    out->opaque = storage;
    return true;
}

char *nmf_test_scenario_wrap_identity(const nmf_test_scenario_t *scenario, nmf_guid_t guid,
                                      uint32_t version)
{
    if (!scenario || !scenario->behavior || !scenario->opaque)
        return NULL;
    const nmf_behavior_t *b = scenario->behavior;
    if (scenario->beside || b->column_count || b->entity_count || b->instance_count)
        return NULL;
    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger == NMF_TRIGGER_MESSAGE && (r->target.size || r->entity >= 0))
            return NULL;
    }
    const scenario_storage_t *storage = scenario->opaque;
    nmf_ast_items_t src = storage->declarations;
    nmf_ast_item_t **filtered = calloc(src.count ? src.count : 1, sizeof(*filtered));
    if (!filtered)
        return NULL;
    size_t count = 0;
    for (size_t i = 0; i < src.count; i++) {
        nmf_ast_item_t *v = src.data[i];
        if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && v->as.port.lane == NMF_PORT_LOCAL &&
            nmf_text_is(v->as.port.name.text, "$flow.block"))
            continue;
        switch (v->kind) {
        case NMF_ITEM_PORT:
            if (!v->as.port.pulse &&
                (v->as.port.lane == NMF_PORT_OUT || v->as.port.lane == NMF_PORT_TARGET)) {
                free(filtered);
                return NULL;
            }
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
        case NMF_ITEM_LIFECYCLE:
        case NMF_ITEM_HANDLER:
        case NMF_ITEM_FSM:
        case NMF_ITEM_DECLARATION:
        case NMF_ITEM_ORDER:
        case NMF_ITEM_TIMER:
            break;
        default:
            free(filtered);
            return NULL;
        }
        filtered[count++] = v;
    }
    nmf_ast_items_t clean = {.data = filtered, .count = count};
    char *wrapped = harness(clean, b, scenario->written ? scenario->script : NULL,
                            storage->set.sources.units[0].tree, &guid, version);
    free(filtered);
    return wrapped;
}

bool nmf_test_scenario_needs_frame_clock(const nmf_test_scenario_t *scenario)
{
    if (!scenario || !scenario->behavior)
        return false;
    nmf_native_needs_t needs = {0};
    if (nmf_native_assess(scenario->behavior, &needs) == NMF_OK && needs.frame)
        return true;
    const nmf_behavior_t *b = scenario->behavior;
    return b->uses.frame_handler || b->uses.edges || b->timer_count > 0;
}

bool nmf_test_scenario_inline_lowerable(const nmf_test_scenario_t *scenario)
{
    if (!scenario || !scenario->behavior)
        return false;
    nmf_native_needs_t needs = {0};
    return nmf_native_assess(scenario->behavior, &needs) == NMF_OK && needs.supported;
}

void nmf_test_scenario_close(nmf_test_scenario_t *scenario)
{
    if (!scenario)
        return;
    scenario_storage_t *storage = scenario->opaque;
    if (storage) {
        behaviors_close(&storage->set);
        free(storage->text);
        free(storage);
    }
    free(scenario->wrapped);
    free(scenario->script);
    memset(scenario, 0, sizeof(*scenario));
}

const char *nmf_test_surroundings(const nmf_test_scenario_t *scenario)
{
    static const char *const needs[] = {"rows", "cell", "array", "entity", "input", "wall"};
    const char *script_text = scenario->script;
    const nmf_behavior_t *b = scenario->behavior;
    char *copy = malloc(strlen(script_text) + 1), *cursor = copy;
    const char *found = NULL;
    if (!copy)
        return "memory";
    strcpy(copy, script_text);
    bool started = false;
    for (char *line = next_line(&cursor); line && !found; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        started |= starts_access(w, n);
        if (!started && pin_input(b, w, n))
            continue;
        for (size_t i = 0; n && i < sizeof(needs) / sizeof(*needs); i++)
            if (!strcmp(w[0], needs[i]))
                found = needs[i];
    }
    free(copy);
    return found;
}

bool nmf_test_is_pin_input(const nmf_behavior_t *behavior, char *const *words, size_t count)
{
    return pin_input(behavior, words, count) != NULL;
}

uint32_t nmf_test_emitted(const nmf_behavior_t *b, const char *trace, size_t size)
{
    uint32_t outputs = 0;
    for (const char *line = trace, *end = trace + size; line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        size_t length = next ? (size_t)(next - line) : (size_t)(end - line);
        for (size_t i = 0; length > 5 && !strncmp(line, "emit ", 5) && i < b->output_count; i++)
            if (b->outputs[i].name.size == length - 5 &&
                !memcmp(b->outputs[i].name.data, line + 5, length - 5))
                outputs |= UINT32_C(1) << i;
        line += length + 1;
    }
    return outputs;
}

const char *nmf_test_input_name(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->input_count ? behavior->inputs[index].name.data : NULL;
}

const char *nmf_test_output_name(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->output_count ? behavior->outputs[index].name.data : NULL;
}

bool nmf_test_input_is_sibling(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->input_count && behavior->inputs[index].node.size != 0;
}

bool nmf_test_output_is_sibling(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->output_count && behavior->outputs[index].node.size != 0;
}

const char *nmf_test_register_name(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->register_count ? behavior->registers[index].name.data : NULL;
}

nmf_type_t nmf_test_register_type(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->register_count ? behavior->registers[index].type : NMF_TYPE_INVALID;
}

bool nmf_test_read_file(const char *path, char **data, size_t *size)
{
    return read_file(path, data, size);
}

bool nmf_test_write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    bool ok = f && fputs(text, f) >= 0;
    return (!f || fclose(f) == 0) && ok;
}

char *nmf_test_sibling(const char *path, const char *extension)
{
    return sibling(path, extension);
}

char *nmf_test_next_line(char **cursor)
{
    return next_line(cursor);
}

size_t nmf_test_split(char *line, char *words[NMF_TEST_WORDS])
{
    return split(line, words);
}
