#include "world.h"

#include <stdlib.h>
#include <string.h>

typedef struct array_column {
    int32_t *cells;
    size_t rows;
    uint64_t born;
    bool missing;
} array_column_t;

typedef struct entity_state {
    uint64_t born;
    bool missing;
    float position[3];
} entity_state_t;

struct nmf_world {
    uint64_t epoch;
    const nmf_behavior_t *b;
    int32_t *parameters;
    array_column_t *columns;
    entity_state_t *entities;
    struct {
        bool available, seen;
        uint64_t now, last;
    } wall;
};

static bool is(nmf_text_t text, const char *name)
{
    return name && strlen(name) == text.size && !memcmp(text.data, name, text.size);
}

nmf_status_t nmf_world_create(const nmf_behavior_t *b, nmf_world_t **out)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!b)
        return NMF_INVALID_ARGUMENT;
    nmf_world_t *w = calloc(1, sizeof(*w));
    if (!w)
        return NMF_OUT_OF_MEMORY;
    w->b = b;
    w->parameters = calloc(b->parameter_count ? b->parameter_count : 1, sizeof(*w->parameters));
    w->columns = calloc(b->column_count ? b->column_count : 1, sizeof(*w->columns));
    w->entities = calloc(b->entity_count ? b->entity_count : 1, sizeof(*w->entities));
    if (!w->parameters || !w->columns || !w->entities) {
        nmf_world_destroy(w);
        return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < b->parameter_count; i++)
        w->parameters[i] = b->parameters[i].initial;
    *out = w;
    return NMF_OK;
}

void nmf_world_destroy(nmf_world_t *w)
{
    if (!w)
        return;
    for (size_t i = 0; w->columns && i < w->b->column_count; i++)
        free(w->columns[i].cells);
    free(w->parameters);
    free(w->columns);
    free(w->entities);
    free(w);
}

void nmf_world_wall_clock(nmf_world_t *w, bool available, uint64_t nanoseconds)
{
    w->wall.available = available;
    w->wall.now = nanoseconds;
}

nmf_status_t nmf_world_parameter(nmf_world_t *w, const char *name, double value)
{
    for (size_t i = 0; i < w->b->parameter_count; i++) {
        const nmf_parameter_t *p = &w->b->parameters[i];
        if (p->lane == NMF_PORT_OUT || !is(p->name, name))
            continue;
        if (p->type == NMF_TYPE_TIME) {
            float milliseconds = (float)value;
            memcpy(&w->parameters[i], &milliseconds, sizeof(milliseconds));
            return NMF_OK;
        }
        bool fits = p->type == NMF_TYPE_BOOL ? value == 0 || value == 1
                                             : value >= INT32_MIN && value <= INT32_MAX &&
                                                   value == (double)(int32_t)value;
        if (!fits)
            return NMF_INVALID_ARGUMENT;
        w->parameters[i] = (int32_t)value;
        return NMF_OK;
    }
    return NMF_INVALID_ARGUMENT;
}

static nmf_text_t array_object(const nmf_world_t *w, const char *array)
{
    for (size_t i = 0; i < w->b->column_count; i++)
        if (is(w->b->columns[i].array, array))
            return w->b->columns[i].object;
    return (nmf_text_t){0};
}

nmf_status_t nmf_world_array_rows(nmf_world_t *w, const char *array, size_t rows)
{
    nmf_text_t object = array_object(w, array);
    if (!object.data)
        return NMF_INVALID_ARGUMENT;
    if (rows > SIZE_MAX / sizeof(int32_t))
        return NMF_OUT_OF_MEMORY;
    /* All columns have one length, including after allocation failure. */
    int32_t **next = calloc(w->b->column_count, sizeof(*next));
    if (!next)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < w->b->column_count; ++i) {
        const nmf_column_t *d = &w->b->columns[i];
        if (d->storage != i || !nmf_text_equal(d->object, object))
            continue;
        next[i] = calloc(rows ? rows : 1, sizeof(int32_t));
        if (!next[i]) {
            for (size_t j = 0; j < i; ++j)
                free(next[j]);
            free(next);
            return NMF_OUT_OF_MEMORY;
        }
        size_t old = w->columns[i].rows;
        if (old && rows)
            memcpy(next[i], w->columns[i].cells, (old < rows ? old : rows) * sizeof(int32_t));
    }
    for (size_t i = 0; i < w->b->column_count; ++i)
        if (next[i]) {
            free(w->columns[i].cells);
            w->columns[i].cells = next[i];
            w->columns[i].rows = rows;
        }
    free(next);
    return NMF_OK;
}

nmf_status_t nmf_world_array_exists(nmf_world_t *w, const char *array, bool exists)
{
    nmf_text_t object = array_object(w, array);
    if (!object.data)
        return NMF_INVALID_ARGUMENT;
    for (size_t i = 0; i < w->b->column_count; i++)
        if (w->b->columns[i].storage == i && nmf_text_equal(w->b->columns[i].object, object))
            w->columns[i].missing = !exists;
    return NMF_OK;
}

nmf_status_t nmf_world_cell(nmf_world_t *w, const char *array, const char *column, size_t row,
                            int32_t value)
{
    for (size_t i = 0; i < w->b->column_count; i++) {
        const nmf_column_t *definition = &w->b->columns[i];
        array_column_t *storage = &w->columns[definition->storage];
        if (is(definition->array, array) && is(definition->column, column) && row < storage->rows) {
            storage->cells[row] = value;
            return NMF_OK;
        }
    }
    return NMF_INVALID_ARGUMENT;
}

nmf_status_t nmf_world_entity(nmf_world_t *w, const char *name, bool exists,
                              const float position[3])
{
    for (size_t i = 0; i < w->b->entity_count; i++)
        if (is(w->b->entities[i].name, name)) {
            entity_state_t *storage = &w->entities[w->b->entities[i].storage];
            storage->missing = !exists;
            if (position)
                memcpy(storage->position, position, sizeof(storage->position));
            return NMF_OK;
        }
    return NMF_INVALID_ARGUMENT;
}

uint64_t nmf_world_epoch(const nmf_world_t *w)
{
    return w->epoch;
}

/* The world has fixed storage IDs. A single binding epoch covers every
 * alias and column, even for an object first used by a later callback. */
bool nmf_world_live(const nmf_world_t *w, uint64_t epoch, bool entity, unsigned index)
{
    if (entity) {
        const entity_state_t *s = &w->entities[w->b->entities[index].storage];
        return !s->missing && s->born <= epoch;
    }
    const array_column_t *s = &w->columns[w->b->columns[index].storage];
    return !s->missing && s->born <= epoch;
}

nmf_status_t nmf_world_replace_entity(nmf_world_t *w, const char *name, const float position[3])
{
    if (!w || w->epoch == UINT64_MAX)
        return NMF_INVALID_ARGUMENT;
    for (size_t i = 0; i < w->b->entity_count; ++i)
        if (is(w->b->entities[i].name, name)) {
            entity_state_t *s = &w->entities[w->b->entities[i].storage];
            *s = (entity_state_t){.born = ++w->epoch};
            if (position)
                memcpy(s->position, position, sizeof(s->position));
            return NMF_OK;
        }
    return NMF_INVALID_ARGUMENT;
}

nmf_status_t nmf_world_replace_array(nmf_world_t *w, const char *name)
{
    if (!w || w->epoch == UINT64_MAX)
        return NMF_INVALID_ARGUMENT;
    nmf_text_t object = array_object(w, name);
    if (!object.data)
        return NMF_INVALID_ARGUMENT;
    ++w->epoch;
    for (size_t i = 0; i < w->b->column_count; ++i)
        if (w->b->columns[i].storage == i && nmf_text_equal(w->b->columns[i].object, object)) {
            free(w->columns[i].cells);
            w->columns[i] = (array_column_t){.born = w->epoch};
        }
    return NMF_OK;
}

bool nmf_world_sample_wall(nmf_world_t *w, uint64_t *nanoseconds)
{
    if (!w->wall.available || (w->wall.seen && w->wall.now < w->wall.last))
        return false;
    w->wall.last = w->wall.now;
    w->wall.seen = true;
    *nanoseconds = w->wall.now;
    return true;
}

int32_t nmf_world_parameter_word(const nmf_world_t *w, unsigned index)
{
    return w->parameters[index];
}

void nmf_world_set_parameter_word(nmf_world_t *w, unsigned index, int32_t word)
{
    w->parameters[index] = word;
}

nmf_cell_result_t nmf_world_read(const nmf_world_t *w, unsigned column, int32_t row,
                                   int32_t *value)
{
    const array_column_t *c = &w->columns[w->b->columns[column].storage];
    if (c->missing)
        return NMF_CELL_LOST;
    if (row < 0 || (size_t)row >= c->rows)
        return NMF_CELL_NOT_FOUND;
    *value = c->cells[row];
    return NMF_CELL_OK;
}

nmf_cell_result_t nmf_world_write(nmf_world_t *w, unsigned column, int32_t row, int32_t value)
{
    array_column_t *c = &w->columns[w->b->columns[column].storage];
    if (c->missing)
        return NMF_CELL_LOST;
    if (row < 0 || (size_t)row >= c->rows)
        return NMF_CELL_NOT_FOUND;
    c->cells[row] = value;
    return NMF_CELL_OK;
}

bool nmf_world_position(const nmf_world_t *w, unsigned entity, float position[3])
{
    const entity_state_t *storage = &w->entities[w->b->entities[entity].storage];
    if (storage->missing)
        return false;
    memcpy(position, storage->position, sizeof(storage->position));
    return true;
}

bool nmf_world_move(nmf_world_t *w, unsigned entity, bool relative, const float vector[3])
{
    entity_state_t *e = &w->entities[w->b->entities[entity].storage];
    if (e->missing)
        return false;
    for (unsigned i = 0; i < 3; i++)
        e->position[i] = relative ? e->position[i] + vector[i] : vector[i];
    return true;
}
