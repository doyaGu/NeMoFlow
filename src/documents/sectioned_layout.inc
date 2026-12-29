/* Version 22 editor interfaces use table indices and linked sections.
 * Keep the same layout parts as the sequential codec, deriving every
 * section offset and count from its typed contents on reconstruction. */
typedef struct layout_chain {
    size_t origin, previous;
} layout_chain;

static void layout_section(codec *c, layout_chain *chain, uint32_t tag)
{
    if (chain->previous)
        patch(c, chain->previous, (uint32_t)(c->pos - chain->origin));
    fixed(c, tag);
    chain->previous = reserve(c);
}

static bool layout_has(codec *c, layout_chain *chain, uint32_t tag, const char *key)
{
    if (c->error || (c->text ? c->pos >= c->end || c->src[c->pos] != tag : !present(c, key)))
        return false;
    layout_section(c, chain, tag);
    return true;
}

static size_t layout_positions(codec *c, const char *key)
{
    size_t n = list(c, key);
    EACH(i, n) {
        enter(c, NULL, false);
        number(c, "x", false);
        number(c, "y", false);
        leave(c);
    }
    leave(c);
    return n;
}

static void layout_parts(codec *c, layout_chain *chain, uint32_t i)
{
    if (layout_has(c, chain, 0xb0030000u + i, "routes")) {
        size_t n = list(c, "routes");
        EACH(j, n) {
            enter(c, NULL, false);
            integer(c, "highlight");
            integer(c, "style");
            ref(c, "link", 0);
            ref(c, "from", 0);
            number(c, "out_index", false);
            integer(c, "out_type");
            size_t m = list(c, "points");
            EACH(k, m) vector(c, NULL, 2, true);
            leave(c);
            ref(c, "to", 0);
            number(c, "in_index", false);
            integer(c, "in_type");
            leave(c);
        }
        leave(c);
    }
    if (layout_has(c, chain, 0xb0020000u + i, "operations")) {
        size_t n = list(c, "operations");
        EACH(j, n) {
            enter(c, NULL, false);
            ref(c, "operation", OP);
            vector(c, "position", 2, true);
            leave(c);
        }
        leave(c);
    }
    if (layout_has(c, chain, 0xb0080000u + i, "comments")) {
        size_t n = list(c, "comments");
        EACH(j, n) {
            enter(c, NULL, false);
            vector(c, "bounds", 4, true);
            string_field(c, "text", false);
            integer(c, "style");
            leave(c);
        }
        leave(c);
    }
    for (unsigned shared = 0; shared < 2; ++shared) {
        const char *key = shared ? "shared" : "locals";
        if (!layout_has(c, chain, (shared ? 0xb0090000u : 0xb0040000u) + i, key))
            continue;
        size_t n = layout_positions(c, key);
        vector(c, shared ? "shared_styles" : "local_styles", n, false);
        if (shared) {
            enter(c, "shared_sources", true);
            EACH(j, n) ref(c, NULL, 0);
            leave(c);
        }
    }
    if (layout_has(c, chain, 0xb0050000u + i, "inward_inputs")) {
        layout_positions(c, "inward_inputs");
        layout_positions(c, "outward_inputs");
    }
    if (layout_has(c, chain, 0xb0060000u + i, "inward_outputs")) {
        layout_positions(c, "inward_outputs");
        layout_positions(c, "outward_outputs");
    }
    if (layout_has(c, chain, 0xb00a0000u + i, "editor_flags"))
        integer(c, "editor_flags");
}

static void sectioned_layout(codec *c, const char *key, size_t length)
{
    fixed(c, 0);
    fixed(c, 0x70000);
    size_t size = reserve(c);
    fixed(c, 1);
    fixed(c, 0);
    fixed(c, 0);
    fixed(c, 0);
    layout_chain chain = {.origin = c->pos};
    layout_section(c, &chain, 0xb0000001u);
    fixed(c, 22);
    layout_section(c, &chain, 0xb0000002u);
    size_t n = list(c, key);
    if (!n || n > 65536)
        bad(c, "invalid layout count");
    EACH(i, n) {
        enter(c, NULL, false);
        if (!i)
            marker(c, "sectioned");
        layout_section(c, &chain, i ? 0xb0010000u + (uint32_t)i : 0xb0070000u);
        ref(c, "node", BEHAVIOR);
        integer(c, "style");
        integer(c, i ? "depth" : "index");
        vector(c, "position", 2, true);
        if (i) {
            vector(c, "size", 2, true);
            vector(c, "expanded", 2, true);
        } else {
            vector(c, "start", 2, true);
            real(c, "height");
            fixed(c, 0);
            fixed(c, 0);
        }
        layout_parts(c, &chain, (uint32_t)i);
        leave(c);
    }
    leave(c);
    patch(c, chain.previous, 0);
    patch(c, size, (uint32_t)(c->pos - chain.origin));
    patch(c, length, (uint32_t)(c->pos - length - 1));
}
