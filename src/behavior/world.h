#ifndef NMF_BEHAVIOR_WORLD_H
#define NMF_BEHAVIOR_WORLD_H

#include "model.h"

/* The surroundings of a behavior while it is executed for reference: the
 * monotonic clock, its time inputs, the arrays it reads and writes and the
 * entities it moves. A test sets these up and changes them between accesses;
 * an interpreter reads and writes them through the functions at the end. */
typedef struct nmf_world nmf_world_t;

/* The behavior must outlive the world. NULL when memory runs out. */
nmf_world_t *nmf_world_create(const nmf_behavior_t *);
void nmf_world_destroy(nmf_world_t *);

/* Each returns false for a name the behavior does not declare. */
void nmf_world_wall_clock(nmf_world_t *, bool available, uint64_t nanoseconds);
bool nmf_world_time_input(nmf_world_t *, const char *name, float milliseconds);
bool nmf_world_array_rows(nmf_world_t *, const char *array, size_t rows);
bool nmf_world_array_exists(nmf_world_t *, const char *array, bool exists);
bool nmf_world_cell(nmf_world_t *, const char *array, const char *column, size_t row,
                     int32_t value);
bool nmf_world_entity(nmf_world_t *, const char *name, bool exists, const float position[3]);

/* ---- For interpreters -------------------------------------------------- */

/* Read the clock. False when it is unavailable or ran backwards. */
bool nmf_world_sample_wall(nmf_world_t *, uint64_t *nanoseconds);
/* The bits of a time input's current value. */
int32_t nmf_world_time_input_bits(const nmf_world_t *, unsigned index);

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
