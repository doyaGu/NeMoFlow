#include "world.h"

#include <stdlib.h>
#include <string.h>

typedef struct array_column {
    int32_t *cells;
    size_t rows;
    bool missing;
} array_column_t;

typedef struct entity_state {
    bool missing;
    float position[3];
} entity_state_t;

struct flow_world {
    const flow_behavior_t *b;
    int32_t *time_inputs;
    array_column_t *columns;
    entity_state_t *entities;
    struct {
        bool available, seen;
        uint64_t now, last;
    } wall;
};

static bool is(flow_text_t text, const char *name)
{
    return name && strlen(name) == text.size && !memcmp(text.data, name, text.size);
}

flow_world_t *flow_world_create(const flow_behavior_t *b)
{
    flow_world_t *w = calloc(1, sizeof(*w));
    if (!w)
        return NULL;
    w->b = b;
    w->time_inputs = calloc(b->time_input_count ? b->time_input_count : 1, sizeof(*w->time_inputs));
    w->columns = calloc(b->column_count ? b->column_count : 1, sizeof(*w->columns));
    w->entities = calloc(b->entity_count ? b->entity_count : 1, sizeof(*w->entities));
    if (!w->time_inputs || !w->columns || !w->entities) {
        flow_world_destroy(w);
        return NULL;
    }
    for (size_t i = 0; i < b->time_input_count; i++)
        w->time_inputs[i] = b->time_inputs[i].initial[0];
    return w;
}

void flow_world_destroy(flow_world_t *w)
{
    if (!w)
        return;
    for (size_t i = 0; w->columns && i < w->b->column_count; i++)
        free(w->columns[i].cells);
    free(w->time_inputs);
    free(w->columns);
    free(w->entities);
    free(w);
}

void flow_world_wall_clock(flow_world_t *w, bool available, uint64_t nanoseconds)
{
    w->wall.available = available;
    w->wall.now = nanoseconds;
}

bool flow_world_time_input(flow_world_t *w, const char *name, float milliseconds)
{
    for (size_t i = 0; i < w->b->time_input_count; i++)
        if (is(w->b->time_inputs[i].name, name)) {
            memcpy(&w->time_inputs[i], &milliseconds, sizeof(milliseconds));
            return true;
        }
    return false;
}

bool flow_world_array_rows(flow_world_t *w, const char *array, size_t rows)
{
    bool found = false;
    for (size_t i = 0; i < w->b->column_count; i++) {
        array_column_t *column = &w->columns[i];
        if (!is(w->b->columns[i].array, array))
            continue;
        int32_t *cells = realloc(column->cells, (rows ? rows : 1) * sizeof(*cells));
        if (!cells)
            return false;
        for (size_t row = column->rows; row < rows; row++)
            cells[row] = 0;
        column->cells = cells;
        column->rows = rows;
        found = true;
    }
    return found;
}

bool flow_world_array_exists(flow_world_t *w, const char *array, bool exists)
{
    bool found = false;
    for (size_t i = 0; i < w->b->column_count; i++)
        if (is(w->b->columns[i].array, array)) {
            w->columns[i].missing = !exists;
            found = true;
        }
    return found;
}

bool flow_world_cell(flow_world_t *w, const char *array, const char *column, size_t row,
                     int32_t value)
{
    for (size_t i = 0; i < w->b->column_count; i++)
        if (is(w->b->columns[i].array, array) && is(w->b->columns[i].column, column) &&
            row < w->columns[i].rows) {
            w->columns[i].cells[row] = value;
            return true;
        }
    return false;
}

bool flow_world_entity(flow_world_t *w, const char *name, bool exists, const float position[3])
{
    for (size_t i = 0; i < w->b->entity_count; i++)
        if (is(w->b->entities[i].name, name)) {
            w->entities[i].missing = !exists;
            if (position)
                memcpy(w->entities[i].position, position, sizeof(w->entities[i].position));
            return true;
        }
    return false;
}

bool flow_world_sample_wall(flow_world_t *w, uint64_t *nanoseconds)
{
    if (!w->wall.available || (w->wall.seen && w->wall.now < w->wall.last))
        return false;
    w->wall.last = w->wall.now;
    w->wall.seen = true;
    *nanoseconds = w->wall.now;
    return true;
}

int32_t flow_world_time_input_bits(const flow_world_t *w, unsigned index)
{
    return w->time_inputs[index];
}

flow_cell_result_t flow_world_read(const flow_world_t *w, unsigned column, int32_t row,
                                   int32_t *value)
{
    const array_column_t *c = &w->columns[column];
    if (c->missing)
        return FLOW_CELL_LOST;
    if (row < 0 || (size_t)row >= c->rows)
        return FLOW_CELL_NOT_FOUND;
    *value = c->cells[row];
    return FLOW_CELL_OK;
}

flow_cell_result_t flow_world_write(flow_world_t *w, unsigned column, int32_t row, int32_t value)
{
    array_column_t *c = &w->columns[column];
    if (c->missing)
        return FLOW_CELL_LOST;
    if (row < 0 || (size_t)row >= c->rows)
        return FLOW_CELL_NOT_FOUND;
    c->cells[row] = value;
    return FLOW_CELL_OK;
}

bool flow_world_position(const flow_world_t *w, unsigned entity, float position[3])
{
    if (w->entities[entity].missing)
        return false;
    memcpy(position, w->entities[entity].position, sizeof(w->entities[entity].position));
    return true;
}

bool flow_world_move(flow_world_t *w, unsigned entity, bool relative, const float vector[3])
{
    entity_state_t *e = &w->entities[entity];
    if (e->missing)
        return false;
    for (unsigned i = 0; i < 3; i++)
        e->position[i] = relative ? e->position[i] + vector[i] : vector[i];
    return true;
}
