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
 *   input NAME MILLISECONDS      set a time input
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
#include "behaviors.h"

enum { WORDS = 40 };

static bool read_file(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    flow_buffer_t b = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        flow_append(&b, chunk, n);
    fclose(f);
    flow_append(&b, "", 0);
    if (b.failed || !b.data) {
        free(b.data);
        return false;
    }
    *data = b.data;
    *size = b.size;
    return true;
}

static char *sibling(const char *path, const char *extension)
{
    const char *dot = strrchr(path, '.');
    size_t stem = dot ? (size_t)(dot - path) : strlen(path);
    char *out = malloc(stem + strlen(extension) + 1);
    if (out) {
        memcpy(out, path, stem);
        strcpy(out + stem, extension);
    }
    return out;
}

/* The next line of a text that is cut up in place; NULL at its end. */
static char *next_line(char **cursor)
{
    char *line = *cursor;
    if (!line || !*line)
        return NULL;
    char *end = strchr(line, '\n');
    *cursor = end ? end + 1 : line + strlen(line);
    if (end)
        *end = 0;
    size_t size = strlen(line);
    if (size && line[size - 1] == '\r')
        line[size - 1] = 0;
    return line;
}

/* Split a line into words; a quoted word may hold spaces. */
static size_t split(char *line, char *words[WORDS])
{
    size_t count = 0;
    for (char *p = line; *p && count < WORDS;) {
        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        if (!*p || *p == '#')
            break;
        if (*p == '"') {
            words[count++] = ++p;
            while (*p && *p != '"')
                p++;
        } else {
            words[count++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r')
                p++;
        }
        if (*p)
            *p++ = 0;
    }
    return count;
}

typedef struct scenario {
    behavior_set_t set;
    const flow_behavior_t *behavior;
    flow_steps_t *steps;
    flow_world_t *world;
    flow_interpreter_t *interpreter;
} scenario_t;

static void close_scenario(scenario_t *s)
{
    flow_interpreter_destroy(s->interpreter);
    flow_world_destroy(s->world);
    flow_steps_destroy(s->steps);
    behaviors_close(&s->set);
}

/* Run the first behavior of the source, or the one called `wanted`, from the
 * model or from its step form. */
static bool open_scenario(scenario_t *s, const char *source_path, const char *wanted, bool lowered)
{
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
        s->world = flow_world_create(s->behavior);
    if (s->world && lowered)
        s->steps = flow_steps_build(s->behavior);
    if (s->world && (!lowered || s->steps))
        s->interpreter = lowered ? flow_interpreter_create_steps(s->steps, s->world)
                              : flow_interpreter_create(s->behavior, s->world);
    if (!s->interpreter)
        fprintf(stderr, "%s: no behavior to run: %s\n", source_path, s->set.error);
    return s->interpreter != NULL;
}

static int input_bit(const flow_behavior_t *b, const char *name)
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
static bool run_scenario(const char *path, flow_buffer_t *out, bool lowered)
{
    char *script = NULL, *source_path = sibling(path, ".nmf");
    size_t script_size = 0, line_number = 0;
    scenario_t s = {0};
    bool ok = source_path && read_file(path, &script, &script_size), opened = false;
    flow_buffer_t visit = {0};
    flow_visit_result_t last = {0};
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
            opened = open_scenario(&s, source_path, wanted, lowered);
            REQUIRE(opened);
        }
        flow_interpreter_t *in = s.interpreter;
        flow_world_t *world = s.world;
        if (strcmp(w[0], "expect"))
            flow_printf(out, "# %s\n", echo);
        if (!strcmp(w[0], "rows")) {
            REQUIRE(n == 3 && flow_world_array_rows(world, w[1], strtoul(w[2], NULL, 10)));
        } else if (!strcmp(w[0], "cell")) {
            REQUIRE(n == 5 && flow_world_cell(world, w[1], w[2], strtoul(w[3], NULL, 10),
                                                    (int32_t)strtol(w[4], NULL, 10)));
        } else if (!strcmp(w[0], "array")) {
            REQUIRE(n == 3 && flow_world_array_exists(world, w[1], !strcmp(w[2], "back")));
        } else if (!strcmp(w[0], "entity")) {
            float position[3];
            if (n == 5)
                for (int i = 0; i < 3; i++)
                    position[i] = strtof(w[2 + i], NULL);
            REQUIRE((n == 5 && flow_world_entity(world, w[1], true, position)) ||
                    (n == 3 && flow_world_entity(world, w[1], !strcmp(w[2], "back"), NULL)));
        } else if (!strcmp(w[0], "input")) {
            REQUIRE(n == 3 && flow_world_time_input(world, w[1], strtof(w[2], NULL)));
        } else if (!strcmp(w[0], "wall")) {
            REQUIRE(n == 2);
            if (!strcmp(w[1], "unavailable"))
                flow_world_wall_clock(world, false, 0);
            else
                flow_world_wall_clock(world, true, strtoull(w[1], NULL, 10));
        } else if (!strcmp(w[0], "send")) {
            REQUIRE(n == 2 || (n == 4 && !strcmp(w[2], "to")));
            flow_interpreter_deliver(in, w[1], n == 4 ? w[3] : NULL);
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
            last = flow_interpreter_visit(in, pulses, strtoull(w[1], NULL, 10), strtod(w[2], NULL),
                                          &visit);
            flow_append(out, visit.data ? visit.data : "", visit.size);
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
                holds = flow_interpreter_waiting(in) == strtoul(w[2], NULL, 10);
            else if (!strcmp(w[1], "reg") && n >= 4) {
                const int32_t *words = flow_interpreter_register(in, w[2]);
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
        flow_buffer_t actual = {0}, lowered = {0};
        if (!*line)
            continue;
        char *golden = sibling(line, ".trace"), *expected = NULL;
        size_t expected_size = 0;
        total++;
        if (!golden || !run_scenario(line, &actual, false))
            failed++;
        else if (!run_scenario(line, &lowered, true) || lowered.size != actual.size ||
                 memcmp(lowered.data, actual.data, actual.size)) {
            /* The step form of every body has to mean what the body means. */
            fprintf(stderr, "%s: the step form runs differently\n--- model\n%.*s--- steps\n%.*s",
                    line, (int)actual.size, actual.data, (int)lowered.size,
                    lowered.data ? lowered.data : "");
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
        free(expected);
        free(golden);
        free(actual.data);
        free(lowered.data);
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
