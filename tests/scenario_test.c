/* Scenarios for the reference interpreter.
 *
 *   scenario_test check LIST    run every scenario in LIST against its .trace
 *   scenario_test update LIST   rewrite the .trace files
 *
 * LIST holds one .scn path per line. NAME.scn drives the first behavior of
 * NAME.nmf, one command per line:
 *
 *   behavior NAME                use the behavior with this name instead
 *   rows ARRAY N                 give an extern array N rows of zeros
 *   cell ARRAY COLUMN ROW VALUE
 *   array ARRAY gone|back
 *   entity NAME X Y Z            place an entity
 *   entity NAME gone|back
 *   input NAME VALUE             set a parameter (a time in milliseconds)
 *   trace inputs                 record each live parameter read by name
 *   wall NANOSECONDS             set the monotonic clock
 *   wall unavailable
 *   send "MESSAGE" [to OBJECT]   deliver a message; default target is the owner
 *   visit FRAME DELTA [INPUT...] one access with these input pulses
 *   expect emits [OUTPUT...]     outputs of the last visit, in order
 *   expect emitted [OUTPUT...]   outputs of the last visit, each once, any order
 *   expect pulses N
 *   expect fault yes|no
 *   expect waiting N             scopes with a waiting subscription
 *   expect reg NAME WORD...      a register's int, bool (0/1) or float bits
 *   expect saw TEXT...           the last visit recorded exactly this line
 *
 * `expect` lines are written by hand and state what must hold. The .trace
 * file records every observation and guards against unintended change. */
#include "../src/behavior/interpret.h"
#include "../src/behavior/runtime.h"
#include "behaviors.h"
#include "script.h"

typedef struct scenario {
    behavior_set_t set;
    const nmf_behavior_t *behavior;
    nmf_steps_t *steps;
    nmf_world_t *world;
    nmf_interpreter_t *interpreter;
} scenario_t;

static bool trace_input(void *user, unsigned index, int32_t *out_word)
{
    scenario_t *s = user;
    nmf_runtime_note(s->interpreter, "sample %s", s->behavior->parameters[index].name.data);
    *out_word = nmf_world_parameter_word(s->world, index);
    return true;
}

static const nmf_runtime_hooks_t input_trace = {.read_parameter = trace_input};

static void close_scenario(scenario_t *s)
{
    nmf_interpreter_destroy(s->interpreter);
    nmf_world_destroy(s->world);
    nmf_steps_destroy(s->steps);
    behaviors_close(&s->set);
}

/* How the bodies of a scenario's behavior are run. */
typedef enum form {
    MODEL,     /* from the checked model */
    STEPS,     /* from its step form */
    SIMPLIFIED /* from its step form after folding */
} form_t;

/* Run the first behavior of the source, or the one called `wanted`. */
static bool open_scenario(scenario_t *s, const char *source_path, const char *wanted, form_t form)
{
    bool lowered = form != MODEL;
    char *text = NULL;
    size_t size = 0;
    if (!read_file(source_path, &text, &size)) {
        fprintf(stderr, "%s: cannot read\n", source_path);
        return false;
    }
    bool ok = behaviors_open(&s->set, text, size);
    free(text);
    for (size_t i = 0; ok && !s->behavior && i < s->set.count; i++)
        if (!wanted || !strcmp(wanted, s->set.items[i].name))
            s->behavior = s->set.items[i].model;
    if (s->behavior)
        nmf_world_create(s->behavior, &s->world);
    if (s->world && lowered)
        nmf_steps_build(s->behavior, &s->steps);
    if (s->steps && form == SIMPLIFIED && nmf_steps_fold(s->steps) != NMF_OK) {
        nmf_steps_destroy(s->steps);
        s->steps = NULL;
    }
    if (s->world && lowered && s->steps)
        nmf_interpreter_create_steps(s->steps, s->world, &s->interpreter);
    else if (s->world && !lowered)
        nmf_interpreter_create(s->behavior, s->world, &s->interpreter);
    if (!s->interpreter)
        fprintf(stderr, "%s: no behavior to run: %s\n", source_path, s->set.error);
    return s->interpreter != NULL;
}

static int input_bit(const nmf_behavior_t *b, const char *name)
{
    for (size_t i = 0; i < b->input_count; i++)
        if (!strcmp(b->inputs[i].name.data, name))
            return (int)i;
    return -1;
}

/* The outputs named by the "emit" lines of one visit's trace. */
static size_t emitted(const char *trace, size_t size, const char *outputs[WORDS], char *storage)
{
    size_t count = 0;
    memcpy(storage, trace, size);
    storage[size] = 0;
    for (char *line = strtok(storage, "\n"); line && count < WORDS; line = strtok(NULL, "\n"))
        if (!strncmp(line, "emit ", 5))
            outputs[count++] = line + 5;
    return count;
}

/* Run one scenario. The whole trace goes to `out`; false with a message on
 * stderr when a command is malformed or an expectation does not hold. */
typedef struct observations {
    nmf_effect_t *items;
    size_t count, capacity;
} observations_t;

static void observe(void *user, const nmf_effect_t *event)
{
    observations_t *a = user;
    if (a->count == a->capacity) {
        a->capacity = a->capacity ? 2 * a->capacity : 128;
        a->items = realloc(a->items, a->capacity * sizeof(*a->items));
        if (!a->items)
            abort();
    }
    a->items[a->count++] = *event;
}

static bool run_scenario(const char *path, nmf_buffer_t *out, form_t form, observations_t *reference)
{
    char *script = NULL, *source_path = sibling(path, ".nmf");
    size_t script_size = 0, line_number = 0;
    observations_t actual = {0};
    scenario_t s = {0};
    bool ok = source_path && read_file(path, &script, &script_size), opened = false;
    nmf_buffer_t visit = {0};
    nmf_visit_result_t last = {0};
    const char *wanted = NULL;
    char *cursor = script;
    if (!ok)
        fprintf(stderr, "%s: cannot read\n", path);
    for (char *line = ok ? next_line(&cursor) : NULL; ok && line; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        char echo[256];
        snprintf(echo, sizeof(echo), "%s", line);
        size_t n = split(line, w);
        line_number++;
        if (!n)
            continue;
#define REQUIRE(condition)                                                                         \
    if (!(condition)) {                                                                            \
        fprintf(stderr, "%s:%zu: %s\n", path, line_number, echo);                                  \
        ok = false;                                                                                \
        break;                                                                                     \
    }
        if (!strcmp(w[0], "behavior")) {
            REQUIRE(n == 2 && !opened);
            wanted = w[1];
            continue;
        }
        if (!opened) {
            opened = open_scenario(&s, source_path, wanted, form);
            REQUIRE(opened);
        }
        nmf_interpreter_t *in = s.interpreter;
        nmf_interpreter_observe(in, &(nmf_observer_t){&actual, observe, NULL});
        nmf_world_t *world = s.world;
        if (strcmp(w[0], "expect"))
            nmf_printf(out, "# %s\n", echo);
        if (!strcmp(w[0], "rows")) {
            REQUIRE(n == 3 && nmf_world_array_rows(world, w[1], strtoul(w[2], NULL, 10)) == NMF_OK);
        } else if (!strcmp(w[0], "cell")) {
            REQUIRE(n == 5 && nmf_world_cell(world, w[1], w[2], strtoul(w[3], NULL, 10),
                                             (int32_t)strtol(w[4], NULL, 10)) == NMF_OK);
        } else if (!strcmp(w[0], "array")) {
            REQUIRE(n == 3 && nmf_world_array_exists(world, w[1], !strcmp(w[2], "back")) == NMF_OK);
        } else if (!strcmp(w[0], "entity")) {
            float position[3];
            if (n == 5)
                for (int i = 0; i < 3; i++)
                    position[i] = strtof(w[2 + i], NULL);
            REQUIRE((n == 5 && nmf_world_entity(world, w[1], true, position) == NMF_OK) ||
                    (n == 3 &&
                     nmf_world_entity(world, w[1], !strcmp(w[2], "back"), NULL) == NMF_OK));
        } else if (!strcmp(w[0], "input")) {
            REQUIRE(n == 3 && nmf_world_parameter(world, w[1], strtod(w[2], NULL)) == NMF_OK);
        } else if (!strcmp(w[0], "trace")) {
            REQUIRE(n == 2 && !strcmp(w[1], "inputs"));
            nmf_interpreter_set_hooks(in, &input_trace, &s);
        } else if (!strcmp(w[0], "wall")) {
            REQUIRE(n == 2);
            if (!strcmp(w[1], "unavailable"))
                nmf_world_wall_clock(world, false, 0);
            else
                nmf_world_wall_clock(world, true, strtoull(w[1], NULL, 10));
        } else if (!strcmp(w[0], "send")) {
            REQUIRE(n == 2 || (n == 4 && !strcmp(w[2], "to")));
            nmf_interpreter_deliver(in, w[1], n == 4 ? w[3] : NULL);
        } else if (!strcmp(w[0], "visit")) {
            REQUIRE(n >= 3);
            uint32_t pulses = 0;
            bool known = true;
            for (size_t i = 3; i < n; i++) {
                int bit = input_bit(s.behavior, w[i]);
                known &= bit >= 0;
                if (bit >= 0)
                    pulses |= UINT32_C(1) << bit;
            }
            REQUIRE(known);
            visit.size = 0;
            REQUIRE(nmf_interpreter_visit(in, pulses, strtoull(w[1], NULL, 10),
                                          strtod(w[2], NULL), &last) == NMF_OK);
            size_t size;
            const char *trace = nmf_interpreter_trace(in, &size);
            nmf_append(&visit, trace, size);
            nmf_interpreter_clear_trace(in);
            nmf_append(out, visit.data ? visit.data : "", visit.size);
        } else if (!strcmp(w[0], "expect") && n >= 2) {
            const char *outputs[WORDS];
            char *storage = malloc(visit.size + 1);
            REQUIRE(storage);
            size_t count = emitted(visit.data ? visit.data : "", visit.size, outputs, storage);
            bool holds = false;
            if (!strcmp(w[1], "emits")) {
                holds = count == n - 2;
                for (size_t i = 0; holds && i < count; i++)
                    holds = !strcmp(outputs[i], w[2 + i]);
            } else if (!strcmp(w[1], "emitted")) {
                holds = count == n - 2;
                for (size_t i = 2; holds && i < n; i++) {
                    size_t seen = 0;
                    for (size_t j = 0; j < count; j++)
                        seen += !strcmp(outputs[j], w[i]);
                    holds = seen == 1;
                }
            } else if (!strcmp(w[1], "pulses") && n == 3)
                holds = last.pulses == strtoul(w[2], NULL, 10);
            else if (!strcmp(w[1], "fault") && n == 3)
                holds = last.fault == !strcmp(w[2], "yes");
            else if (!strcmp(w[1], "waiting") && n == 3)
                holds = nmf_interpreter_waiting(in) == strtoul(w[2], NULL, 10);
            else if (!strcmp(w[1], "reg") && n >= 4) {
                const int32_t *words = nmf_interpreter_register(in, w[2]);
                holds = words != NULL;
                for (size_t i = 3; holds && i < n && i < 6; i++)
                    holds = words[i - 3] == (int32_t)strtol(w[i], NULL, 0);
            }
            else if (!strcmp(w[1], "saw") && n >= 3) {
                /* Compare word by word, so spacing in the scenario is free. */
                memcpy(storage, visit.data ? visit.data : "", visit.size);
                storage[visit.size] = 0;
                char *rest = storage;
                for (char *seen = next_line(&rest); seen && !holds; seen = next_line(&rest)) {
                    char *v[WORDS] = {0};
                    size_t m = split(seen, v);
                    holds = m == n - 2;
                    for (size_t i = 0; holds && i < m; i++)
                        holds = !strcmp(v[i], w[2 + i]);
                }
            }
            if (!holds)
                fprintf(stderr, "--- observed in the last visit\n%.*s", (int)visit.size,
                        visit.data ? visit.data : "");
            free(storage);
            REQUIRE(holds);
        } else
            REQUIRE(false);
#undef REQUIRE
    }
    ok = ok && opened && !out->failed;
    if (ok && form == MODEL)
        *reference = actual;
    else {
        nmf_diagnostic_t d = {0};
        if (ok && nmf_effects_verify(nmf_behavior_effect_bounds(s.behavior), reference->items,
                                     reference->count, actual.items, actual.count, &d) != NMF_OK) {
            fprintf(stderr, "%s: %s\n", path, d.detail);
            ok = false;
        }
        nmf_diagnostic_release(&d);
        free(actual.items);
    }
    close_scenario(&s);
    free(visit.data);
    free(script);
    free(source_path);
    return ok;
}

static int run_list(const char *list_path, bool update)
{
    char *list = NULL;
    size_t list_size = 0, total = 0, failed = 0;
    if (!read_file(list_path, &list, &list_size)) {
        fprintf(stderr, "cannot read %s\n", list_path);
        return EXIT_FAILURE;
    }
    char *cursor = list;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        nmf_buffer_t actual = {0}, lowered = {0}, simplified = {0};
        if (!*line)
            continue;
        char *golden = sibling(line, ".trace"), *expected = NULL;
        size_t expected_size = 0;
        total++;
        observations_t reference = {0};
        if (!golden || !run_scenario(line, &actual, MODEL, &reference))
            failed++;
        else if (!run_scenario(line, &lowered, STEPS, &reference) || lowered.size != actual.size ||
                 memcmp(lowered.data, actual.data, actual.size)) {
            /* The step form of every body has to mean what the body means. */
            fprintf(stderr, "%s: the step form runs differently\n--- model\n%.*s--- steps\n%.*s",
                    line, (int)actual.size, actual.data, (int)lowered.size,
                    lowered.data ? lowered.data : "");
            failed++;
        } else if (!run_scenario(line, &simplified, SIMPLIFIED, &reference) ||
                   simplified.size != actual.size ||
                   memcmp(simplified.data, actual.data, actual.size)) {
            /* And folding must not change what the step form does. */
            fprintf(stderr,
                    "%s: the simplified step form runs differently\n--- model\n%.*s--- steps\n%.*s",
                    line, (int)actual.size, actual.data, (int)simplified.size,
                    simplified.data ? simplified.data : "");
            failed++;
        } else if (update) {
            FILE *f = fopen(golden, "wb");
            if (!f || fwrite(actual.data, 1, actual.size, f) != actual.size) {
                fprintf(stderr, "%s: cannot write\n", golden);
                failed++;
            }
            if (f)
                fclose(f);
        } else if (!read_file(golden, &expected, &expected_size)) {
            fprintf(stderr, "%s: missing trace\n", line);
            failed++;
        } else if (expected_size != actual.size || memcmp(expected, actual.data, actual.size)) {
            fprintf(stderr, "%s: trace differs\n--- expected\n%s--- actual\n%.*s", line, expected,
                    (int)actual.size, actual.data);
            failed++;
        }
        free(reference.items);
        free(expected);
        free(golden);
        free(actual.data);
        free(lowered.data);
        free(simplified.data);
    }
    free(list);
    printf("%zu scenarios, %zu failed\n", total, failed);
    return total && !failed ? EXIT_SUCCESS : EXIT_FAILURE;
}

int main(int argc, char **argv)
{
    if (argc == 3 && (!strcmp(argv[1], "check") || !strcmp(argv[1], "update")))
        return run_list(argv[2], argv[1][0] == 'u');
    fprintf(stderr, "usage: scenario_test check|update LIST\n");
    return EXIT_FAILURE;
}
