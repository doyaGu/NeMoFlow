/* Shared scenario, harness-wrapping and trace-matching helpers for engine
 * comparison tests (libnmo and CK2). Pure C17 with a C++-safe header. */
#ifndef NMF_TEST_ENGINE_HARNESS_H
#define NMF_TEST_ENGINE_HARNESS_H

#include "nmf/build.h"
#include "nmf/interpreter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NMF_TEST_WORDS = 40 };

typedef struct nmf_test_scenario {
    const nmf_behavior_t *behavior;
    char *wrapped; /* Harness .nmf source wrapping the behavior. */
    char *script;  /* Written .scn or invented scenario text. */
    size_t own_inputs;
    size_t own_outputs;
    size_t input_count;
    size_t output_count;
    size_t register_count;
    bool written; /* True when opened from a .scn file, false for .nmf corpus. */
    bool beside;  /* True when behavior has sibling ports beside structure. */
    bool timed;   /* True when any timer uses activity clock. */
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
void nmf_test_scenario_close(nmf_test_scenario_t *scenario);

/* Re-wrap a pure-behavior scenario's FlowUnit as an identity block
 * `@[guid: ..., version: ...]` so the same source builds both inline and
 * registered. Returns NULL when the behavior holds structure, document
 * references, called nodes or targeted object messages. Caller frees. */
char *nmf_test_scenario_wrap_identity(const nmf_test_scenario_t *scenario, nmf_guid_t guid,
                                      uint32_t version);
/* True when any timer or handler requires the native frame clock (Get Sound
 * Spectrum) in inline realization. */
bool nmf_test_scenario_needs_frame_clock(const nmf_test_scenario_t *scenario);
/* True when the behavior can be lowered as a native inline graph (no for loops,
 * vec3, wall timers, etc.). */
bool nmf_test_scenario_inline_lowerable(const nmf_test_scenario_t *scenario);

/* What the scenario needs besides pulses, messages and pre-visit pin inputs;
 * NULL when it needs nothing else. */
const char *nmf_test_surroundings(const nmf_test_scenario_t *scenario);

/* True when words form an `input <pin> <value>` line targeting a behavior pin. */
bool nmf_test_is_pin_input(const nmf_behavior_t *behavior, char *const *words, size_t count);

/* Bitmask of behavior outputs emitted in an interpreter trace slice. */
uint32_t nmf_test_emitted(const nmf_behavior_t *behavior, const char *trace, size_t size);

/* Exact names and kinds of a behavior's inputs, outputs and registers. */
const char *nmf_test_input_name(const nmf_behavior_t *behavior, size_t index);
const char *nmf_test_output_name(const nmf_behavior_t *behavior, size_t index);
bool nmf_test_input_is_sibling(const nmf_behavior_t *behavior, size_t index);
bool nmf_test_output_is_sibling(const nmf_behavior_t *behavior, size_t index);
const char *nmf_test_register_name(const nmf_behavior_t *behavior, size_t index);
nmf_type_t nmf_test_register_type(const nmf_behavior_t *behavior, size_t index);

/* File and line helpers. */
bool nmf_test_read_file(const char *path, char **data, size_t *size);
bool nmf_test_write_file(const char *path, const char *text);
char *nmf_test_sibling(const char *path, const char *extension);
char *nmf_test_next_line(char **cursor);
size_t nmf_test_split(char *line, char *words[NMF_TEST_WORDS]);

#ifdef __cplusplus
}
#endif
#endif
