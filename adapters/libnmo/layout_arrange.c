#include "layout_view.h"
#include "../../src/build/structure.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

typedef struct column {
    double step, x, next_y;
} column_t;

static bool visible(const nmf_role_t *role)
{
    return role->present && (role->kind == NMF_ROLE_GRAPH || role->kind == NMF_ROLE_NATIVE ||
                             role->kind == NMF_ROLE_NOP);
}

/* Place exposed slots alongside the child that contains them, even when
 * another graph deeper down owns the native parameter. */
static int child_for_port(const nmf_structure_t *s, int graph, int port)
{
    if (port < 0)
        return -1;
    for (int at = s->roles[port].parent; at >= 0 && at != graph; at = s->roles[at].parent)
        if (s->roles[at].parent == graph)
            return visible(&s->roles[at]) ? at : -1;
    return -1;
}

static bool connects(nmf_dependency_graph_t *dag, const nmf_structure_t *s, int graph, int from, int to)
{
    int source = child_for_port(s, graph, from);
    int target = child_for_port(s, graph, to);
    return source < 0 || target < 0 || source == target ||
           nmf_dependency_graph_add(dag, (size_t)source, (size_t)target, (nmf_build_site_t){0});
}

/* Explicit dimensions can widen the spacing. The usual cell leaves room
 * for labels, ports and link bends. Coordinates remain binary32 even when
 * an author supplies a dimension that spans nearly the entire range. */
static double spacing(const nmf_role_t *role, nmf_layout_field_t size, double minimum)
{
    if (!(role->layout.fields & (1u << size)))
        return minimum;
    double desired = (double)role->layout.values[size] + 32.0;
    return desired > minimum ? desired : minimum;
}

static float coordinate(double x)
{
    return x <= FLT_MAX ? (float)x : FLT_MAX;
}

nmo_status_t nmf_layout_positions(const nmf_structure_t *s, nmf_layout_position_t *positions)
{
    nmf_dependency_graph_t dag = {.vertices = s->count};
    size_t *rank = calloc(s->count, sizeof(*rank));
    column_t *columns = calloc(s->count, sizeof(*columns));
    nmo_status_t status = NMO_ERR_NOMEM;
    if (!rank || !columns)
        goto done;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *link = &s->roles[i];
        if (link->present && link->kind == NMF_ROLE_LINK && link->parent >= 0 &&
            !connects(&dag, s, link->parent, link->from, link->to))
            goto done;
    }
    for (size_t i = 0; i < s->wire_count; i++) {
        const nmf_wire_t *wire = &s->wires[i];
        if (!connects(&dag, s, wire->owner, wire->from, wire->to))
            goto done;
    }
    if (nmf_dependency_graph_ranks(&dag, rank) != NMF_OK)
        goto done;

    for (size_t graph = 0; graph < s->count; graph++) {
        const nmf_role_t *parent = &s->roles[graph];
        if (!parent->present || parent->kind != NMF_ROLE_GRAPH)
            continue;
        size_t count = 0;
        for (int at = parent->first_child; at >= 0; at = s->roles[at].next_sibling) {
            const nmf_role_t *child = &s->roles[at];
            if (!visible(child))
                continue;
            size_t col = rank[at];
            if (count <= col)
                count = col + 1;
            double step = spacing(child, NMF_LAYOUT_WIDTH, 160.0);
            if (columns[col].step < step)
                columns[col].step = step;
        }
        double x = 80.0;
        for (size_t i = 0; i < count; i++) {
            columns[i].x = x;
            columns[i].next_y = 40.0;
            x += columns[i].step;
        }
        /* The role's sibling order breaks ties within a column. */
        for (int at = parent->first_child; at >= 0; at = s->roles[at].next_sibling) {
            const nmf_role_t *child = &s->roles[at];
            if (!visible(child))
                continue;
            column_t *c = &columns[rank[at]];
            positions[at] = (nmf_layout_position_t){coordinate(c->x), coordinate(c->next_y)};
            c->next_y += spacing(child, NMF_LAYOUT_HEIGHT, 96.0);
        }
        memset(columns, 0, count * sizeof(*columns));
    }
    status = NMO_OK;
done:
    nmf_dependency_graph_release(&dag);
    free(columns);
    free(rank);
    return status;
}

nmf_layout_position_t nmf_layout_region_position(const nmf_structure_t *s, size_t index)
{
    const nmf_role_t *role = &s->roles[index];
    if (role->editor_position.owner_file_id)
        return (nmf_layout_position_t){role->editor_position.x, role->editor_position.y};
    if (s->seeded && index == 3)
        return (nmf_layout_position_t){80.f, 40.f};
    return (nmf_layout_position_t){80.f + 160.f * (float)(index % 8),
                                    40.f + 96.f * (float)(index / 8)};
}

typedef struct vertical_span {
    double min, max;
} vertical_span_t;

static int compare_spans(const void *a, const void *b)
{
    double first = ((const vertical_span_t *)a)->min;
    double second = ((const vertical_span_t *)b)->min;
    return first < second ? -1 : first > second;
}

static double field(const nmf_role_t *role, nmf_layout_field_t which, double fallback)
{
    return role->present && (role->layout.fields & (1u << which)) ? role->layout.values[which] : fallback;
}

/* When a new node would overlap a saved sibling, keep its column and use
 * the first free row below the suggested origin. Tombstones still reserve
 * their default rectangles, so restoring a declaration can reuse its slot. */
static float free_y(const nmf_structure_t *s, const nmf_role_t *role, uint32_t owner,
                    nmf_layout_position_t suggested, vertical_span_t *occupied)
{
    if (role->layout.fields & (1u << NMF_LAYOUT_Y))
        return suggested.y;
    const double gap = 32.0;
    double left = field(role, NMF_LAYOUT_X, suggested.x);
    double right = left + field(role, NMF_LAYOUT_WIDTH, 60.0);
    double height = field(role, NMF_LAYOUT_HEIGHT, role->kind == NMF_ROLE_GRAPH ? 40.0 : 32.0);
    size_t count = 0;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *sibling = &s->roles[i];
        if (sibling->editor_position.owner_file_id != owner)
            continue;
        double x = field(sibling, NMF_LAYOUT_X, sibling->editor_position.x);
        if (right + gap <= x || x + field(sibling, NMF_LAYOUT_WIDTH, 60.0) + gap <= left)
            continue;
        double y = field(sibling, NMF_LAYOUT_Y, sibling->editor_position.y);
        double size = field(sibling, NMF_LAYOUT_HEIGHT, sibling->kind == NMF_ROLE_GRAPH ? 40.0 : 32.0);
        occupied[count++] = (vertical_span_t){y, y + size};
    }
    qsort(occupied, count, sizeof(*occupied), compare_spans);
    double y = suggested.y;
    for (size_t i = 0; i < count; i++) {
        if (y + height + gap <= occupied[i].min)
            break;
        if (y < occupied[i].max + gap)
            y = occupied[i].max + gap;
    }
    return coordinate(y);
}

nmo_status_t nmf_layout_remember_positions(nmf_structure_t *s, bool legacy)
{
    size_t count = s->count;
    nmf_layout_position_t *defaults = legacy ? NULL : calloc(count, sizeof(*defaults));
    vertical_span_t *occupied = legacy ? NULL : calloc(count, sizeof(*occupied));
    nmo_status_t status = NMO_OK;
    if (!legacy)
        status = !defaults || !occupied ? NMO_ERR_NOMEM : nmf_layout_positions(s, defaults);
    for (size_t i = 0; status == NMO_OK && i < count; i++) {
        nmf_role_t *role = &s->roles[i];
        if (!visible(role) || role->parent < 0)
            continue;
        uint32_t owner = s->roles[role->parent].file_id;
        if (role->editor_position.owner_file_id) {
            if (role->editor_position.owner_file_id != owner)
                status = NMO_ERR_INVALID_STATE;
            continue;
        }
        nmf_layout_position_t pos = legacy ? nmf_layout_region_position(s, i) : defaults[i];
        if (!legacy)
            pos.y = free_y(s, role, owner, pos, occupied);
        role->editor_position.owner_file_id = owner;
        role->editor_position.x = pos.x;
        role->editor_position.y = pos.y;
    }
    free(occupied);
    free(defaults);
    return status;
}
