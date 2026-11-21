#ifndef NEMOFLOW_BEHAVIOR_WORLD_H
#define NEMOFLOW_BEHAVIOR_WORLD_H

#include "model.h"

/* The surroundings of a behavior while it is executed for reference: the
 * monotonic clock, its time inputs, the arrays it reads and writes and the
 * entities it moves. A test sets these up and changes them between accesses;
 * an interpreter reads and writes them through the functions at the end. */
typedef struct flow_world flow_world_t;

/* The behavior must outlive the world. NULL when memory runs out. */
flow_world_t *flow_world_create(const flow_behavior_t *);
void flow_world_destroy(flow_world_t *);

/* Each returns false for a name the behavior does not declare. */
void flow_world_wall_clock(flow_world_t *, bool available, uint64_t nanoseconds);
bool flow_world_time_input(flow_world_t *, const char *name, float milliseconds);
bool flow_world_array_rows(flow_world_t *, const char *array, size_t rows);
bool flow_world_array_exists(flow_world_t *, const char *array, bool exists);
bool flow_world_cell(flow_world_t *, const char *array, const char *column, size_t row,
                     int32_t value);
bool flow_world_entity(flow_world_t *, const char *name, bool exists, const float position[3]);

/* ---- For interpreters -------------------------------------------------- */

/* Read the clock. False when it is unavailable or ran backwards. */
bool flow_world_sample_wall(flow_world_t *, uint64_t *nanoseconds);
/* The bits of a time input's current value. */
int32_t flow_world_time_input_bits(const flow_world_t *, unsigned index);

typedef enum flow_cell_result {
    FLOW_CELL_OK,
    FLOW_CELL_NOT_FOUND, /* The row does not exist. */
    FLOW_CELL_LOST       /* The array itself is gone. */
} flow_cell_result_t;
flow_cell_result_t flow_world_read(const flow_world_t *, unsigned column, int32_t row,
                                   int32_t *value);
flow_cell_result_t flow_world_write(flow_world_t *, unsigned column, int32_t row, int32_t value);

/* False when the entity no longer exists. */
bool flow_world_position(const flow_world_t *, unsigned entity, float position[3]);
bool flow_world_move(flow_world_t *, unsigned entity, bool relative, const float vector[3]);

#endif
