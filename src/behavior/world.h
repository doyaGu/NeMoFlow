#ifndef NMF_BEHAVIOR_WORLD_H
#define NMF_BEHAVIOR_WORLD_H

#include "../../include/nmf/interpreter.h"
#include "model.h"

/* The surroundings of a behavior while it is executed for reference
 * (nmf/interpreter.h). A test sets them up and changes them between
 * accesses; an interpreter reads and writes them through the functions
 * below. */

/* ---- For interpreters -------------------------------------------------- */

uint64_t nmf_world_epoch(const nmf_world_t *);
bool nmf_world_live(const nmf_world_t *, uint64_t epoch, bool entity, unsigned index);

/* Read the clock. False when it is unavailable or ran backwards. */
bool nmf_world_sample_wall(nmf_world_t *, uint64_t *nanoseconds);
/* The word of a parameter's current value: an int, a bool, or the bits of a
 * time. */
int32_t nmf_world_parameter_word(const nmf_world_t *, unsigned index);
void nmf_world_set_parameter_word(nmf_world_t *, unsigned index, int32_t word);

typedef enum nmf_cell_result {
    NMF_CELL_OK,
    NMF_CELL_NOT_FOUND, /* The row does not exist. */
    NMF_CELL_LOST       /* The array itself is gone. */
} nmf_cell_result_t;
nmf_cell_result_t nmf_world_read(const nmf_world_t *, unsigned column, int32_t row,
                                   int32_t *value);
nmf_cell_result_t nmf_world_write(nmf_world_t *, unsigned column, int32_t row, int32_t value);

/* False when the entity no longer exists. */
bool nmf_world_position(const nmf_world_t *, unsigned entity, float position[3]);
bool nmf_world_move(nmf_world_t *, unsigned entity, bool relative, const float vector[3]);

#endif
