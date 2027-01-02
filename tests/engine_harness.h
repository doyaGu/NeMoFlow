/* Shared scenario, harness-wrapping and trace-matching helpers for engine
 * comparison tests (libnmo and CK2). Pure C17 with a C++-safe header. */
#ifndef NMF_TEST_ENGINE_HARNESS_H
#define NMF_TEST_ENGINE_HARNESS_H

#include "nmf/build.h"
#include "nmf/effects.h"
#include "nmf/interpreter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NMF_TEST_WORDS = 40 };

typedef struct nmf_test_wall_clock {
    uint64_t ns;
    bool available;
    unsigned reads;
} nmf_test_wall_clock_t;

bool nmf_test_wall_read(void *clock, uint64_t *out);
void nmf_test_wall_set(nmf_test_wall_clock_t *clock, const char *value);

/* Each operand is a Not operation so hosts can trace reads while leaving the
 * native boolean And and Or intact. */
extern const char nmf_test_wire_short_circuit_source[];
extern const struct nmf_test_wire_number {
    int32_t input, expected;
} nmf_test_wire_numbers[8];
extern const char nmf_test_node_priority_source[];
extern const char nmf_test_statement_order_source[];
extern const char nmf_test_fixed_pulse_budget_source[];
extern const char nmf_test_timed_budget_source[];
extern const char nmf_test_shared_waits_source[];
extern const char nmf_test_shared_feedback_source[];
extern const char nmf_test_message_feedback_source[];
extern const char nmf_test_timer_budget_source[];
extern const char nmf_test_timer_resume_source[];
extern const char nmf_test_legacy_timer_budget_source[];

typedef struct nmf_test_wire_reads {
    char order[13]; /* Up to twelve expected reads, followed by a terminator. */
    size_t count;
} nmf_test_wire_reads_t;

void nmf_test_wire_record_read(nmf_test_wire_reads_t *, char operand);
bool nmf_test_wire_reads_match(const nmf_test_wire_reads_t *, bool left, bool and_right);

typedef struct nmf_test_legacy_counter_case {
    int count, step, visits;
    int32_t published;
    bool count_unconnected;
} nmf_test_legacy_counter_case_t;

enum { NMF_TEST_LEGACY_COUNTER_CASES = 4 };
extern const nmf_test_legacy_counter_case_t nmf_test_legacy_counters[NMF_TEST_LEGACY_COUNTER_CASES];
bool nmf_test_legacy_counter_source(char *, size_t, const nmf_test_legacy_counter_case_t *);
bool nmf_test_reentered_delay_source(char *, size_t, bool child_input);
bool nmf_test_held_budget_source(char *, size_t, bool one_at_time);
bool nmf_test_message_recipients_source(char *, size_t, uint32_t resume, uint32_t restart);

typedef struct nmf_test_scenario {
    const nmf_behavior_t *behavior;
    const nmf_behavior_t *oracle; /* Optional original behavior for a lifted program. */
    char *wrapped; /* Harness .nmf source wrapping the behavior. */
    char *script;  /* Written .scn or invented scenario text. */
    size_t own_inputs;
    size_t own_outputs;
    size_t input_count;
    size_t output_count;
    size_t data_outputs;
    size_t register_count;
    bool recovered; /* Check recovered AST internals with the original fixture inputs. */
    bool written; /* True when opened from a .scn file, false for .nmf corpus. */
    bool beside;  /* True when behavior has sibling ports beside structure. */
    bool timed;   /* True when any timer uses activity clock. */
    /* Optional independent consumer of both ordered registered-frame traces. */
    void (*observe)(bool engine, const nmf_effect_t *events, size_t count);
    void *opaque; /* Owned internal behavior set and backing source text. */
} nmf_test_scenario_t;

/* Native activity-time lattice bounds. */
double nmf_test_native_time_limit_ms(void);
double nmf_test_native_time_quanta_per_ms(void);

/* Shared standard libraries loaded from NMF_TEST_LIBRARY_DIR. */
const nmf_libraries_t *nmf_test_libraries(void);

/* Open a scenario (.scn) or corpus source (.nmf), select its behavior, build
 * the FlowDrivers/Harness wrapper source, and (for .nmf) invent a scenario.
 * Returns true on success; on failure writes a newly allocated message into
 * `*error` (caller frees) and sets `*skip_as_not_driven` when a corpus source
 * holds no wrappable behavior. */
bool nmf_test_scenario_open(const char *path, const char *stem, const char *seed,
                            size_t invented_frames, nmf_test_scenario_t *out, char **error,
                            bool *skip_as_not_driven);
/* Include libnmo host resources and instantiate unbound behavior definitions. */
bool nmf_test_scenario_open_libnmo(const char *path, const char *stem, const char *seed,
                                   size_t frames, nmf_test_scenario_t *out, char **error, bool *skip);
void nmf_test_scenario_close(nmf_test_scenario_t *scenario);

/* Re-wrap a pure-behavior scenario's FlowUnit as an identity block
 * `@[guid: ..., version: ...]` so the same source builds both inline and
 * registered. Returns NULL when the behavior holds structure, document
 * references, called nodes or targeted object messages. Caller frees. */
char *nmf_test_scenario_wrap_identity(const nmf_test_scenario_t *scenario, nmf_guid_t guid,
                                      uint32_t version);
/* Wrap a registered host prototype, leaving surrounding structure inline. */
char *nmf_test_scenario_wrap_bound(const nmf_test_scenario_t *, nmf_guid_t guid);
/* True when any timer or handler requires the native frame clock (Get Sound
 * Spectrum) in inline realization. */
bool nmf_test_scenario_needs_frame_clock(const nmf_test_scenario_t *scenario);
/* True when the behavior can be lowered as a native inline graph. */
bool nmf_test_scenario_inline_lowerable(const nmf_test_scenario_t *scenario);

/* What the scenario needs besides pulses, messages and pin inputs;
 * NULL when it needs nothing else. */
const char *nmf_test_surroundings(const nmf_test_scenario_t *scenario, bool wall_clock);

typedef struct nmf_test_input {
    char local[32];
    double value;
    int32_t word;
} nmf_test_input_t;
/* Parse an input line for a behavior pin and locate its live source. */
bool nmf_test_pin_input(const nmf_test_scenario_t *, char *const *words, size_t count, nmf_test_input_t *);

/* Bitmask of behavior outputs emitted in an interpreter trace slice. */
uint32_t nmf_test_emitted(const nmf_behavior_t *behavior, const char *trace, size_t size);

/* Exact names and kinds of a behavior's inputs, outputs and registers. */
const char *nmf_test_input_name(const nmf_behavior_t *behavior, size_t index);
const char *nmf_test_output_name(const nmf_behavior_t *behavior, size_t index);
bool nmf_test_input_is_sibling(const nmf_behavior_t *behavior, size_t index);
bool nmf_test_output_is_sibling(const nmf_behavior_t *behavior, size_t index);
const char *nmf_test_register_name(const nmf_behavior_t *behavior, size_t index);
nmf_type_t nmf_test_register_type(const nmf_behavior_t *behavior, size_t index);
/* The reference value of a data output compared with a native destination. */
bool nmf_test_data_output_matches(const nmf_behavior_t *, const nmf_interpreter_t *,
                                  size_t index, int32_t actual, int32_t *expected);

/* File and line helpers. */
bool nmf_test_read_file(const char *path, char **data, size_t *size);
bool nmf_test_write_file(const char *path, const char *text);
const char *nmf_test_file_name(const char *path);
char *nmf_test_sibling(const char *path, const char *extension);
char *nmf_test_next_line(char **cursor);
size_t nmf_test_split(char *line, char *words[NMF_TEST_WORDS]);

#ifdef __cplusplus
}
#endif
#endif
