/* Structures against a host that exists only here: declarations become
 * roles and roles become calls of the host's builder. With "declared", the
 * host's catalog is the program that declares its blocks.
 *
 *   structure_test roles|refusals|behaviors|regions|scale|script|catalog|operations
 *   [declared] */
#include "../src/build/structure.h"
#include "../src/build/script.h"
#include "../src/build/values.h"
#include "nmf/build.h"
#include "behaviors.h"
#include "fake_host.h"

static int failures;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* A structure made from the first root of a source. */
typedef struct made {
    fake_host_t host;
    behavior_set_t set;
    nmf_structure_t s;
    nmf_diagnostic_t d;
    nmf_status_t status;
} made_t;

static void made_open(made_t *m)
{
    memset(m, 0, sizeof(*m));
    const nmf_catalog_t catalog = fake_catalog(&m->host);
    nmf_structure_init(&m->s, &catalog, test_libraries());
}
/* Declare the script a source consists of; the structure keeps its roles
 * from one source to the next. */
static bool declare(made_t *m, const char *source)
{
    behaviors_close(&m->set);
    if (!behaviors_open(&m->set, source, strlen(source))) {
        fprintf(stderr, "%s\n%s\n", source, m->set.error);
        failures++;
        m->status = NMF_INVALID_ARGUMENT;
        return false;
    }
    m->status = nmf_structure_declare_script(&m->s, m->set.tree->roots[0], NULL, &m->d);
    return m->status == NMF_OK;
}
static void made_close(made_t *m)
{
    nmf_structure_release(&m->s);
    behaviors_close(&m->set);
    fake_host_release(&m->host);
    nmf_diagnostic_release(&m->d);
}

static const char *detail(const nmf_diagnostic_t *d)
{
    return d->detail ? d->detail : "";
}
/* Whether a source is refused with this reason. */
static bool refused(const char *source, const char *reason)
{
    made_t m;
    made_open(&m);
    bool ok = !declare(&m, source) && m.status == NMF_INVALID_SOURCE && strstr(detail(&m.d), reason);
    if (!ok)
        fprintf(stderr, "  %s\n  status %d, %s\n", source, (int)m.status, detail(&m.d));
    made_close(&m);
    return ok;
}
/* The same for declarations that are read as they are written, without the
 * checks a source goes through first. */
static nmf_ast_t *physical(const char *text)
{
    nmf_diagnostics_t diagnostics = {0};
    nmf_ast_t *tree = nmf_syntax_parse((nmf_source_t){"internal", text, strlen(text)}, &diagnostics, true);
    nmf_diagnostics_release(&diagnostics);
    return tree;
}

static bool refused_unchecked(const char *source, const char *reason)
{
    made_t m;
    made_open(&m);
    nmf_ast_t *tree = NULL;
    tree = physical(source);
    bool ok = tree &&
              nmf_structure_declare_script(&m.s, tree->roots[0], NULL, &m.d) == NMF_INVALID_SOURCE &&
              strstr(detail(&m.d), reason);
    if (!ok)
        fprintf(stderr, "  %s\n  %s\n", source, detail(&m.d));
    nmf_ast_destroy(tree);
    made_close(&m);
    return ok;
}
static const nmf_role_t *role_of(const nmf_structure_t *s, const char *key)
{
    int at = nmf_structure_find(s, key);
    return at < 0 ? NULL : &s->roles[at];
}
static nmf_status_t emit(made_t *m, nmf_object_t parent, nmf_emitted_t *out)
{
    const nmf_builder_t builder = fake_builder(&m->host);
    const nmf_objects_t objects = fake_objects(&m->host);
    free(m->host.log.data);
    m->host.log = (nmf_buffer_t){0};
    m->host.calls = 0;
    m->host.made = 0;
    return nmf_structure_emit(&m->s, &builder, &objects, parent, out, &m->d);
}
/* The calls that start with this. */
static size_t calls(const fake_host_t *host, const char *prefix)
{
    size_t n = 0, length = strlen(prefix);
    for (const char *line = host->log.data; line && *line; line = strchr(line, '\n') + 1)
        n += !strncmp(line, prefix, length);
    return n;
}

static const char counting[] =
    "script Demo {\n"
    " in Start; out Done;\n"
    " pin limit: int = 3;\n"
    " local label: str = \"hi\";\n"
    " local latest: int = -1;\n"
    " node counter: Counter {\n"
    "  in In; in \"Loop In\"; out Out; out \"Loop Out\";\n"
    "  pin Count: int from limit; pin \"Start Index\": int = 1; pin Step: int = 1; pout Value: int = 0 writes latest;\n"
    " }\n"
    " node relay: Nop { in In; out Out; }\n"
    " Start -> counter.in[0];\n"
    " counter.out[0] -> relay.in[\"In\"];\n"
    " relay.out[0] -> Done;\n"
    "}\n";
/* What the builder is asked for it: objects in the order declared, an input
 * with a value reading a local made for it, then pulse links, then data. */
static const char counting_calls[] =
    "graph #1 in #0 \"Demo\"\n"
    "pulse #2 of #1 in \"Start\"\n"
    "pulse #3 of #1 out \"Done\"\n"
    "parameter #4 of #1 in 5a5716fd-44e276d7 \"limit\"\n"
    "parameter #5 of #1 local 5a5716fd-44e276d7 "
    "\"graph/pin:5:limit/5a5716fd-44e276d7/value\"\n"
    "store #5 bytes 03000000\n"
    "parameter #6 of #1 local 6bd010e2-115617ea \"label\"\n"
    "store #6 text 686900\n"
    "parameter #7 of #1 local 5a5716fd-44e276d7 \"latest\"\n"
    "store #7 bytes ffffffff\n"
    "node #8 in #1 998f000f-f000f899 \"counter\" priority=0\n"
    "pulse #9 of #8 in \"In\"\n"
    "pulse #10 of #8 in \"Loop In\"\n"
    "pulse #11 of #8 out \"Out\"\n"
    "pulse #12 of #8 out \"Loop Out\"\n"
    "parameter #13 of #8 in 5a5716fd-44e276d7 \"Count\"\n"
    "parameter #14 of #8 in 5a5716fd-44e276d7 \"Start Index\"\n"
    "parameter #15 of #1 local 5a5716fd-44e276d7 "
    "\"graph/node:7:counter/998f000f-f000f899/pin[1]/5a5716fd-44e276d7/value\"\n"
    "store #15 bytes 01000000\n"
    "parameter #16 of #8 in 5a5716fd-44e276d7 \"Step\"\n"
    "parameter #17 of #1 local 5a5716fd-44e276d7 "
    "\"graph/node:7:counter/998f000f-f000f899/pin[2]/5a5716fd-44e276d7/value\"\n"
    "store #17 bytes 01000000\n"
    "parameter #18 of #8 out 5a5716fd-44e276d7 \"Value\"\n"
    "store #18 bytes 00000000\n"
    "node #19 in #1 302561c4-0d282980 \"relay\" priority=0\n"
    "pulse #20 of #19 in \"In\"\n"
    "pulse #21 of #19 out \"Out\"\n"
    "link #22 in #1 #2 -> #9\n"
    "link #23 in #1 #11 -> #20\n"
    "link #24 in #1 #21 -> #3\n"
    "connect #5 -> #4\n"
    "connect #15 -> #14\n"
    "connect #17 -> #16\n"
    "connect #4 -> #13\n"
    "connect #18 -> #7\n";

static void test_roles(void)
{
    made_t m;
    nmf_emitted_t out;
    made_open(&m);

    /* Declarations to roles, roles to calls. */
    bool declared = declare(&m, counting);
    CHECK(declared);
    if (!declared) {
        made_close(&m);
        return;
    }
    CHECK(m.s.standalone && m.s.root == 0 && !strcmp(m.s.roles[0].key, "graph"));
    CHECK(m.s.count == 24 && nmf_structure_present(&m.s) == 24 && m.s.wire_count == 5);
    const nmf_role_t *counter = role_of(&m.s, "graph/node:7:counter/998f000f-f000f899");
    CHECK(counter && counter->kind == NMF_ROLE_NATIVE && counter->prototype &&
          !strcmp(counter->prototype->name, "Counter"));
    CHECK(role_of(&m.s, "graph/node:5:relay") &&
          role_of(&m.s, "graph/node:5:relay")->kind == NMF_ROLE_NOP);
    CHECK(role_of(&m.s, "graph/node:5:relay/input[0]") && !role_of(&m.s, "graph/node:5:other"));
    CHECK(emit(&m, 0, &out) == NMF_OK && out.created == 24 && !out.host_status);
    CHECK(m.host.log.data && !strcmp(m.host.log.data, counting_calls));
    if (m.host.log.data && strcmp(m.host.log.data, counting_calls))
        fprintf(stderr, "%s", m.host.log.data);
    for (size_t i = 0; i < m.s.count; i++)
        CHECK(m.s.roles[i].id != 0);

    /* Emission preserves source ranges even after the declarations go away. */
    behaviors_close(&m.set);
    m.host.fail_at = 1;
    m.host.fail_with = 42;
    CHECK(emit(&m, 0, &out) == NMF_HOST_FAILED && out.host_status == 42 && !out.created &&
          !strcmp(detail(&m.d), "E_FLOW_NATIVE: cannot allocate role graph") &&
          !m.d.path && m.d.line == 1 && m.d.column == 1 && m.d.end_line == 14 &&
          m.d.end_column == 2);
    m.host.fail_at = 28; /* The first pulse link, after 21 objects and 6 values. */
    CHECK(emit(&m, 0, &out) == NMF_HOST_FAILED && out.host_status == 42 && out.created == 21 &&
          strstr(detail(&m.d), "cannot build pulse link") && m.d.line == 11 && m.d.column == 11 &&
          !calls(&m.host, "link"));
    m.host.fail_at = 34; /* The explicit wire, after three pulse links and three defaults. */
    CHECK(emit(&m, 0, &out) == NMF_HOST_FAILED && out.host_status == 42 && out.created == 24 &&
          strstr(detail(&m.d), "cannot connect") && m.d.line == 8 && m.d.column == 3);
    m.host.fail_at = 0;

    /* Declared again without the relay: the roles keep their places, and
     * those that are gone are not present. */
    int counter_at = nmf_structure_find(&m.s, "graph/node:7:counter/998f000f-f000f899");
    m.s.roles[counter_at].file_id = 77;
    CHECK(declare(&m, "script Demo {\n"
                      " in Start; out Done;\n"
                      " node counter: Counter {\n"
                      "  in In; in \"Loop In\"; out Out;\n"
                      "  out \"Loop Out\";\n"
                      "  pin Count: int; pin \"Start Index\": int; pin Step: int; pout Value: int;\n"
                      " }\n"
                      " Start -> counter.in[0];\n"
                      " counter.out[1] -> Done;\n"
                      "}\n"));
    CHECK(nmf_structure_find(&m.s, "graph/node:7:counter/998f000f-f000f899") == counter_at &&
          m.s.roles[counter_at].present && m.s.roles[counter_at].file_id == 77);
    CHECK(role_of(&m.s, "graph/node:5:relay") && !role_of(&m.s, "graph/node:5:relay")->present);
    CHECK(nmf_structure_present(&m.s) == 14 && m.s.wire_count == 0 && m.s.count == 25);
    CHECK(emit(&m, 0, &out) == NMF_OK && out.created == 14 && calls(&m.host, "link") == 2 &&
          !calls(&m.host, "connect") && calls(&m.host, "store #") == 1);
    made_close(&m);

    /* Values that are not plain bytes of their type are handed over in the
     * form they are kept in; a reference to nothing is not handed over. */
    made_open(&m);
    CHECK(declare(&m, "script Forms {\n"
                      " local payload: Buffer = bytes\"010203\";\n"
                      " local chunk: Vector = subchunk(bytes\"0a0b\");\n"
                      " local go: Message = message(\"Go\");\n"
                      " local slot: Attribute = attribute(4);\n"
                      " local sound: \"Wave Sound\" = object(file_id: 3);\n"
                      " local copied: int = saved_value(file_id: 7);\n"
                      " local nothing: \"Wave Sound\" = none;\n"
                      "}\n"));
    CHECK(emit(&m, 0, &out) == NMF_OK && out.created == 8);
    CHECK(calls(&m.host, "store #2 sized 010203\n") == 1 &&
          calls(&m.host, "store #3 chunk 0a0b\n") == 1 &&
          calls(&m.host, "store #4 manager 466a0fac-00000000 0\n") == 1 &&
          calls(&m.host, "store #5 manager 3d242466-00000000 4\n") == 1 &&
          calls(&m.host, "store #6 object #1000003\n") == 1 &&
          calls(&m.host, "store #7 copy #1000007\n") == 1 && calls(&m.host, "store #") == 6);
    CHECK(role_of(&m.s, "graph/local:2:go/03881e12-5ba34e2b") &&
          !strcmp(role_of(&m.s, "graph/local:2:go/03881e12-5ba34e2b")->symbol, "Go"));
    made_close(&m);

    /* Roles recorded earlier are found by their keys. */
    made_open(&m);
    CHECK(nmf_structure_record(&m.s, "graph", NMF_ROLE_GRAPH, 70));
    CHECK(nmf_structure_record(&m.s, "graph/node:5:relay", NMF_ROLE_NOP, 71));
    CHECK(nmf_structure_record(&m.s, "graph/node:4:gone", NMF_ROLE_NOP, 72));
    CHECK(!nmf_structure_record(&m.s, "graph", NMF_ROLE_GRAPH, 73) && m.s.count == 3);
    CHECK(!nmf_structure_present(&m.s));
    CHECK(declare(&m, counting));
    CHECK(m.s.root == 0 && m.s.roles[0].file_id == 70 && m.s.roles[1].present &&
          m.s.roles[1].file_id == 71 && !m.s.roles[2].present && m.s.count == 25);
    made_close(&m);
    made_open(&m);
    CHECK(nmf_structure_record(&m.s, "graph/node:5:relay", NMF_ROLE_GRAPH, 71));
    CHECK(!declare(&m, counting) && strstr(detail(&m.d), "role kind change"));
    made_close(&m);

    /* A name belongs to the graph it is declared in: the same one may be
     * used again inside another. */
    made_open(&m);
    CHECK(declare(&m, "script Nested {\n"
                      " in Go; out Done;\n"
                      " graph inner {\n"
                      "  in Go; out Done;\n"
                      "  node relay: Nop { in In; out Out; }\n"
                      "  Go -> relay.in[0]; relay.out[0] -> Done;\n"
                      " }\n"
                      " Go -> inner.in[0]; inner.out[\"Done\"] -> Done;\n"
                      "}\n"));
    CHECK(role_of(&m.s, "graph/graph:5:inner/input:2:Go") && role_of(&m.s, "graph/input:2:Go"));
    CHECK(emit(&m, 0, &out) == NMF_OK && out.created == 13 && calls(&m.host, "link") == 4 &&
          calls(&m.host, "graph #4 in #1 \"inner\"") == 1);
    made_close(&m);

    /* An input or a target that is written with a value reads it from a
     * local made for it. */
    made_open(&m);
    CHECK(declare(&m, "script Waiting {\n"
                      " node wait: \"Wait Message\" {\n"
                      "  in In; in Stop; out Out;\n"
                      "  pin Message: Message = message(\"Go\");\n"
                      "  target Target: \"Behavioral Object\" = none;\n"
                      " }\n"
                      "}\n"));
    CHECK(m.s.wire_count == 2 && nmf_structure_present(&m.s) == 9);
    CHECK(emit(&m, 0, &out) == NMF_OK && calls(&m.host, "parameter #") == 4 &&
          calls(&m.host, "store #") == 1 && calls(&m.host, "connect") == 2);
    made_close(&m);

    /* What a structure may grow to. */
    made_open(&m);
    m.s.limits.roles = 23;
    CHECK(!declare(&m, counting) && strstr(detail(&m.d), "role limit exceeded"));
    made_close(&m);
    made_open(&m);
    m.s.limits.roles = 24;
    CHECK(declare(&m, counting));
    made_close(&m);
    made_open(&m);
    m.s.limits.wires = 4;
    CHECK(!declare(&m, counting) && strstr(detail(&m.d), "data wire limit exceeded"));
    made_close(&m);
    made_open(&m);
    m.s.limits.storage = 22; /* An int, "hi" and four more ints are 23 bytes. */
    CHECK(!declare(&m, counting) && strstr(detail(&m.d), "storage exceeds"));
    m.s.limits.storage = 23;
    CHECK(declare(&m, counting) && m.s.storage == 23);
    made_close(&m);
}

static void test_refusals(void)
{
    CHECK(refused("script S { node a: Absent { } }",
                  "unknown or ambiguous native prototype"));
    CHECK(refused("script S { node a: Twin { } }",
                  "unknown or ambiguous native prototype"));
    CHECK(refused("script S { node a: Nop { in In; } }",
                  "omits catalog ports"));
    CHECK(refused("script S { node a: Nop { out Out; } }",
                  "omits catalog ports"));
    CHECK(refused_unchecked("script S { in a; out a; }",
                            "duplicate name in instantiated graph"));
    CHECK(refused_unchecked("script S { local a: int = 0; graph a { } }",
                            "duplicate name in instantiated graph"));
    CHECK(refused("script S { node a: Nop {"
                  " in In; out Out; pin x: int; } }",
                  "differs from catalog parameter signature"));
    CHECK(refused("script S { node a: Counter {"
                  " in In; in \"Loop In\"; out Out; out \"Loop Out\";"
                  " pin Count: int; pin \"Start Index\": int; pin Step: bool; pout Value: int; } }",
                  "parameter type differs from catalog"));
    CHECK(refused("script S { node a: \"Keep Active\" {"
                  " in Reset; in \"In 1\"; out \"Out Reset\";"
                  " out \"Out 1\"; local \"\": int = 0;"
                  " setting \"One at a time ?\": bool = false; } }",
                  "declaration order differs from catalog"));
    CHECK(refused("script S { node a: Nop {"
                  " in In; out Out; target T: \"Behavioral Object\"; } }",
                  "targetable catalog signature"));
    CHECK(refused("script S { local a: Unknown = 0; }",
                  "unknown exact parameter type name"));
    CHECK(refused_unchecked("script S { local a: int = true; }", "int32"));
    CHECK(refused_unchecked("script S { target t: int; }", "requires an object reference type"));
    CHECK(refused_unchecked("script S { target t: \"Behavioral Object\";"
                  " target u: \"Behavioral Object\"; }", "only one target"));
    CHECK(refused_unchecked("script S { in a; out b; physical data b -> a; }",
                  "unbound/ambiguous data endpoint"));
    CHECK(refused_unchecked("script S { local a: int = 0; pin c: bool; physical data a -> c; }",
                  "of a type derived from it"));
    CHECK(refused_unchecked("script S { local a: int = 0; pin b: int = 1;"
                  " physical data a -> b; physical data a -> b; }",
                  "multiple producers"));
    CHECK(refused_unchecked("script S { pin a: int; pin b: int;"
                  " physical data a -> b; physical data b -> a; }",
                  "cyclic parameter reference"));
    CHECK(refused_unchecked("script S { local a: int = 0; local b: int = 0;"
                  " physical data a -> b; }",
                  "unsupported data source/destination direction"));
    CHECK(refused_unchecked("script S {"
                  " node a: Nop { in In; out Out; }"
                  " node b: Nop { in In; out Out; }"
                  " physical pulse a.out[0] -> b.in[0]; physical pulse a.out[0] -> b.in[0]; }",
                  "duplicate role path"));
    CHECK(refused_unchecked("script S {"
                  " node a: Nop { in In; out Out; }"
                  " node b: Nop { in In; out Out; }"
                  " physical pulse a.out[1] -> b.in[0]; }",
                  "unbound/ambiguous data endpoint"));
}

/* The fake host, with a Nop whose pulses are named the way they are not. */
static int renamed_nop_slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                            nmf_slot_info_t *out)
{
    int status = fake_slot(user, entry, kind, index, out);
    if (!status && !strcmp(fake_block(entry - 1)->name, "Nop"))
        out->name = kind == NMF_SLOT_PULSE_IN ? "In" : "Out";
    return status;
}
/* The same host, writing "" for a parameter declared without a default, as
 * a catalog does. */
static int empty_default_slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                              nmf_slot_info_t *out)
{
    int status = fake_slot(user, entry, kind, index, out);
    if (!status && kind >= NMF_SLOT_IN && !out->value)
        out->value = "";
    return status;
}
/* A host that names no prototype by its name: it has them by their guids. */
static nmf_entry_t found_by_no_name(void *user, const char *name)
{
    (void)user;
    (void)name;
    return 0;
}
/* The fake host's types, with a Time that derives from nothing. */
static bool underived_time_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    if (!fake_type_info(user, guid, out))
        return false;
    if (nmf_guid_equal(guid, NMF_GUID_TIME))
        out->derived_from = (nmf_guid_t){0};
    return true;
}

/* The fake host's types, with a Boolean that is an enum. */
static bool boolean_enum_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    if (!fake_type_info(user, guid, out))
        return false;
    if (nmf_guid_equal(guid, NMF_GUID_BOOL))
        out->flags |= NMF_TYPE_ENUM;
    return true;
}

static void test_behaviors(void)
{
    /* A behavior is lowered to blocks of the catalog before it is declared,
     * at the level the structure allows. */
    static const char clock[] =
        "script Clock {\n"
        " in Start; in Stop; in Run; in Abort;\n"
        " out Tick; out Done; lifecycle(start: Start, stop: Stop);\n"
        " reg suppress:bool = true;\n"
        " on Run as arm {\n"
        "   let prevent = suppress; suppress = false;\n"
        "   after first(2ms, prevent: prevent); after second(2ms);\n"
        " }\n"
        " timer first(prevent: bool): time { emit Tick; if (prevent) { cancel second; } }\n"
        " timer second: time { emit Done; }\n"
        " on Abort as abort { cancel first; cancel second; }\n"
        "}\n";
    made_t m;
    nmf_emitted_t out;
    made_open(&m);
    CHECK(declare(&m, clock) && m.s.roles[m.s.root].native_rtl);
    CHECK(role_of(&m.s, "graph/input:3:Run") && role_of(&m.s, "graph/output:4:Tick"));
    size_t roles = nmf_structure_present(&m.s);
    CHECK(emit(&m, 0, &out) == NMF_OK && out.created == roles && roles > 100);
    CHECK(calls(&m.host, "node ") > 10 && calls(&m.host, "connect ") == m.s.wire_count);
    /* Every object is made inside one that was made before it, and every
     * link joins two that were made. */
    CHECK(calls(&m.host, "graph #1 in #0") == 1 && !strstr(m.host.log.data, " of #0 ") &&
          !strstr(m.host.log.data, " #0 ->") && !strstr(m.host.log.data, "-> #0\n"));
    for (size_t i = 0; i < m.s.count; i++)
        CHECK(!m.s.roles[i].present || m.s.roles[i].id);
    /* An acknowledgement that can run after an arm cannot certify a
     * frame boundary. Rechecking must discard the earlier proof. */
    nmf_role_t *acknowledge = NULL;
    size_t frame_entries = 0;
    const char ack_prefix[] = "$flow.visit_ack.";
    for (size_t i = 0; i < m.s.count; i++) {
        nmf_role_t *r = &m.s.roles[i];
        frame_entries += r->frame_entry;
        if (r->synthesized && r->name && !strncmp(r->name, ack_prefix, sizeof(ack_prefix) - 1))
            acknowledge = r;
    }
    CHECK(frame_entries == 1 && acknowledge);
    if (acknowledge) {
        const int priority = acknowledge->priority;
        acknowledge->priority = 0;
        CHECK(nmf_structure_check_pulse_cycles(&m.s, &m.d) == NMF_INVALID_SOURCE &&
              strstr(detail(&m.d), "E_FLOW_ZERO_DELAY"));
        nmf_diagnostic_release(&m.d);
        acknowledge->priority = priority;
        CHECK(nmf_structure_check_pulse_cycles(&m.s, &m.d) == NMF_OK);
    }
    CHECK((m.s.features & NMF_NATIVE_TIMERS) != 0);
    made_close(&m);

    /* Scalar registers are locals kept as one word as they are: a host whose
     * Boolean is anything else cannot hold them. */
    static const char scalar[] = "script Flag {\n"
                                 " in Start; in Stop; in Flip; out Done;\n"
                                 " lifecycle(start: Start, stop: Stop);\n"
                                 " reg on_: bool = false;\n"
                                 " on Flip as flip { on_ = !on_; if on_ { emit Done; } }\n"
                                 "}\n";
    made_open(&m);
    bool plain = declare(&m, scalar);
    if (!plain)
        fprintf(stderr, "scalar behavior: %s\n", detail(&m.d));
    CHECK(plain);
    made_close(&m);
    made_open(&m);
    m.s.prototypes.catalog.type_info = boolean_enum_info;
    CHECK(!declare(&m, scalar) && m.status == NMF_UNSUPPORTED &&
          strstr(detail(&m.d), "native-sync.scalar.v1 requires fixed int/bool Locals"));
    made_close(&m);

    /* A behavior's graph is made of the built-in library's blocks: a host
     * whose Nop is not the library's is refused with the first difference. */
    made_open(&m);
    m.s.prototypes.catalog.slot = renamed_nop_slot;
    CHECK(!declare(&m, scalar) && m.status == NMF_UNSUPPORTED &&
          strstr(detail(&m.d), "requires the exact Identity, Binary Switch and Nop catalog "
                             "signatures: 'Nop': input pulse 0: declared 'In 0', the host's is 'In'"));
    made_close(&m);
    /* "" is no default of its own; a host that names no prototype still has
     * the library's blocks by their guids, which the graph is made from. */
    made_open(&m);
    m.s.prototypes.catalog.slot = empty_default_slot;
    m.s.prototypes.catalog.find = found_by_no_name;
    plain = declare(&m, scalar);
    if (!plain)
        fprintf(stderr, "by guid: %s\n", detail(&m.d));
    CHECK(plain);
    made_close(&m);
    /* The types its ports are written with are the library's too. */
    static const char timed[] = "script Wait {\n"
                                " in Start; in Stop; in Go; out Done;\n"
                                " lifecycle(start: Start, stop: Stop);\n"
                                " reg delay: time = 0ms;\n"
                                " on Go as go { delay = 2ms; emit Done; }\n"
                                "}\n";
    made_open(&m);
    plain = declare(&m, timed);
    if (!plain)
        fprintf(stderr, "time register: %s\n", detail(&m.d));
    CHECK(plain);
    made_close(&m);
    made_open(&m);
    m.s.prototypes.catalog.type_info = underived_time_info;
    CHECK(!declare(&m, timed) && m.status == NMF_UNSUPPORTED &&
          strstr(detail(&m.d), "a behavior's graph needs type 'time' as the synthesis libraries "
                             "declare it: what it derives from"));
    made_close(&m);
}

static void test_regions(void)
{
    /* A region: one graph in the place of a link, with a pulse in and out. */
    static const char unit[] =
        "overlay Probe for script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:edge="
        "edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate;out Done;node relay:Nop {in Activate;out "
        "Done;}physical pulse Activate -> relay.in[0];physical pulse relay.out[0] -> Done;}"
        "physical pulse src.out[0] -> bridge.in[0];physical pulse bridge.out[0] -> dst.in[0];}";
    made_t m;
    nmf_emitted_t out;
    made_open(&m);
    const nmf_objects_t objects = fake_objects(&m.host);
    nmf_ast_t *region = NULL;
    region = physical(unit);
    CHECK(region != NULL);
    if (region) {
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_OK);
        CHECK(!m.s.standalone && m.s.count == 10 && m.s.root == 0);
        CHECK(m.s.in == nmf_structure_find(&m.s, "graph/input:8:Activate") &&
              m.s.out == nmf_structure_find(&m.s, "graph/output:4:Done") && m.s.in > 0 && m.s.out > 0);
        CHECK(m.s.incoming == nmf_structure_find(&m.s, "link.incoming") &&
              m.s.outgoing == nmf_structure_find(&m.s, "link.outgoing"));
        CHECK(m.s.roles[m.s.incoming].to == m.s.in && m.s.roles[m.s.outgoing].from == m.s.out);
        /* The links to and from the graph are the caller's. */
        CHECK(emit(&m, 500, &out) == NMF_OK && out.created == 8 &&
              calls(&m.host, "graph #1 in #500 \"bridge\"") == 1 && calls(&m.host, "link") == 2);
        CHECK(!m.s.roles[m.s.incoming].id && !m.s.roles[m.s.outgoing].id);
        /* A graph inside a script needs the script. */
        CHECK(emit(&m, 0, &out) == NMF_INVALID_SOURCE &&
              strstr(detail(&m.d), "role parent was not allocated"));
        nmf_ast_destroy(region);
    }
    static const char cyclic[] =
        "overlay Probe for script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:edge="
        "edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate;out Done;pin First: int;pin Second: int;physical data First -> Second; "
        "physical data Second -> First;physical pulse Activate -> Done;}physical pulse src.out[0] -> bridge.in[0];"
        "physical pulse bridge.out[0] -> dst.in[0];}";
    region = physical(cyclic);
    CHECK(region && nmf_structure_declare_region(&m.s, &objects, region, &m.d) ==
                        NMF_INVALID_SOURCE &&
          m.d.line == 1 && strstr(detail(&m.d), "cyclic parameter reference"));
    nmf_ast_destroy(region);
    /* What an instance put into the graph is declared by its key there, and
     * saved under the name its block declares. */
    static const char instance[] =
        "overlay Probe for script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:edge="
        "edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate;out Done;@[raw_name: \"count\"] local \"@pass.count\": int = 3;"
        "@[priority: 5, raw_name: \"hop\"] node \"@pass.hop\":Nop {in Activate;out Done;}"
        "physical pulse Activate -> \"@pass.hop\".in[0];"
        "physical pulse \"@pass.hop\".out[0] -> Done;}"
        "physical pulse src.out[0] -> bridge.in[0];physical pulse bridge.out[0] -> dst.in[0];}";
    region = physical(instance);
    CHECK(region != NULL);
    if (region) {
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_OK);
        const nmf_role_t *hop = role_of(&m.s, "graph/node:9:@pass.hop");
        CHECK(hop && !strcmp(hop->name, "@pass.hop") && !strcmp(nmf_role_label(hop), "hop"));
        CHECK(emit(&m, 500, &out) == NMF_OK && strstr(m.host.log.data, " \"hop\" priority=5\n") &&
              strstr(m.host.log.data, " \"count\"\n") && !strstr(m.host.log.data, "@pass"));
        nmf_ast_destroy(region);
    }
    /* A route reads or writes a position outside its graph by a path from
     * the region's root, which the path names first. */
#define POSITION_REGION(route)                                                                     \
    "overlay Probe for script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "              \
    "dst:graph=path(\"Target\");ref old:edge="                                                     \
    "edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0);delete old;graph bridge {in "      \
    "Activate;out Done;local kept: int = 1;graph inner {pin given: int;physical data " route ";}"  \
    "physical pulse Activate -> Done;}physical pulse src.out[0] -> bridge.in[0];"                  \
    "physical pulse bridge.out[0] -> dst.in[0];}"
    region = physical(POSITION_REGION("anchor(bridge.kept) -> given"));
    CHECK(region != NULL);
    if (region) {
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_OK);
        CHECK(m.s.wire_count == 1 && !strcmp(m.s.roles[m.s.wires[0].from].name, "kept") &&
              m.s.roles[m.s.wires[0].from].parent == m.s.root &&
              !strcmp(m.s.roles[m.s.wires[0].to].name, "given"));
        nmf_ast_destroy(region);
    }
    static const char *const lost[] = {POSITION_REGION("anchor(other.kept) -> given"),
                                       POSITION_REGION("anchor(bridge.lost) -> given"),
                                       POSITION_REGION("anchor(bridge.inner.kept) -> given")};
    for (size_t i = 0; i < sizeof(lost) / sizeof(*lost); i++) {
        region = physical(lost[i]);
        CHECK(region && nmf_structure_declare_region(&m.s, &objects, region, &m.d) ==
                            NMF_INVALID_SOURCE &&
              strstr(detail(&m.d), "the qualified path names no slot of that graph or node"));
        nmf_ast_destroy(region);
    }
    /* Without the form the same words are a slot of the route's own graph. */
    region = physical(POSITION_REGION("bridge.kept -> given"));
    CHECK(region && nmf_structure_declare_region(&m.s, &objects, region, &m.d) ==
                        NMF_INVALID_SOURCE &&
          strstr(detail(&m.d), "unbound/ambiguous data endpoint"));
    nmf_ast_destroy(region);
    CHECK(!physical(POSITION_REGION("anchor(bridge.kept) -> anchor(bridge.kept)")));
#undef POSITION_REGION
    /* A message is addressed to the one saved object of the name written. */
    static const char listening[] =
        "overlay Probe for script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:edge="
        "edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate;out Done;graph listener {in Start;in Stop;out "
        "Done;lifecycle(start: Start, stop: Stop);on message(\"Custom Ping\", target: "
        "object(\"Door\")) as heard {emit Done;}}physical pulse Activate -> listener.in[\"Start\"];"
        "physical pulse listener.out[\"Done\"] -> Done;}physical pulse src.out[0] -> bridge.in[0];"
        "physical pulse bridge.out[0] -> dst.in[0];}";
    region = physical(listening);
    CHECK(region != NULL);
    if (region) {
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_UNSUPPORTED &&
              strstr(detail(&m.d), "message target must be one saved origin behavioral object"));
        m.host.saved[1] = "Door";
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_OK);
        CHECK(emit(&m, 500, &out) == NMF_OK && calls(&m.host, "node ") > 3);
        CHECK(strstr(m.host.log.data, " object #1000002\n") != NULL);
        m.host.saved[3] = "Door";
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_UNSUPPORTED);
        /* Without saved objects there is none to address. */
        CHECK(nmf_structure_declare_region(&m.s, NULL, region, &m.d) == NMF_UNSUPPORTED);
        nmf_ast_destroy(region);
    }
    /* Anything else is not a region. */
    static const char loose[] = "overlay Probe for script(\"Script\") {graph bridge {in "
                                "Activate;out Done;}}";
    region = physical(loose);
    CHECK(region && nmf_structure_declare_region(&m.s, &objects, region, &m.d) ==
                        NMF_INVALID_SOURCE &&
          strstr(detail(&m.d), "anchored graph or native node"));
    nmf_ast_destroy(region);
    made_close(&m);
}

static void test_scale(void)
{
    /* Many roles: finding one does not depend on how many there are. */
    enum { CHAIN = 20000 };
    nmf_buffer_t source = {0};
    nmf_printf(&source, "script Chain {\n in Start; out Done;\n");
    for (int i = 0; i < CHAIN; i++)
        nmf_printf(&source, " node n%d: Nop { in In; out Out; }\n", i);
    nmf_printf(&source, " physical pulse Start -> n0.in[0];\n");
    for (int i = 1; i < CHAIN; i++)
        nmf_printf(&source, " physical pulse n%d.out[0] -> n%d.in[0];\n", i - 1, i);
    nmf_printf(&source, " physical pulse n%d.out[0] -> Done;\n}\n", CHAIN - 1);
    made_t m;
    nmf_emitted_t out;
    made_open(&m);
    /* More declarations than a source may expand into; they are read as
     * they are written. */
    nmf_ast_t *tree = NULL;
    if (!source.failed)
        tree = physical(source.data);
    CHECK(tree != NULL);
    if (tree) {
        const size_t roles = 3 + 3 * (size_t)CHAIN + CHAIN + 1;
        CHECK(nmf_structure_declare_script(&m.s, tree->roots[0], NULL, &m.d) == NMF_OK);
        CHECK(m.s.count == roles);
        CHECK(emit(&m, 0, &out) == NMF_OK && out.created == roles &&
              calls(&m.host, "link") == (size_t)CHAIN + 1);
        /* And again: every role is found where it was. */
        CHECK(nmf_structure_declare_script(&m.s, tree->roots[0], NULL, &m.d) == NMF_OK &&
              m.s.count == roles && nmf_structure_present(&m.s) == roles);
        nmf_ast_destroy(tree);
    }
    made_close(&m);
    free(source.data);

    /* The same names in many graphs: a name is looked up in its own graph,
     * however many others share a place in the table with it. */
    enum { GRAPHS = 3000 };
    source = (nmf_buffer_t){0};
    nmf_printf(&source, "script Many {\n in Go; out Done;\n");
    for (int i = 0; i < GRAPHS; i++)
        nmf_printf(&source,
                   " graph g%d { in Go; out Done;"
                   " node relay: Nop { in In; out Out; }"
                   " physical pulse Go -> relay.in[0]; physical pulse relay.out[0] -> Done; }\n",
                   i);
    nmf_printf(&source, " physical pulse Go -> g0.in[0];\n");
    for (int i = 1; i < GRAPHS; i++)
        nmf_printf(&source, " physical pulse g%d.out[0] -> g%d.in[0];\n", i - 1, i);
    nmf_printf(&source, " physical pulse g%d.out[0] -> Done;\n}\n", GRAPHS - 1);
    made_open(&m);
    tree = NULL;
    if (!source.failed)
        tree = physical(source.data);
    CHECK(tree != NULL);
    if (tree) {
        CHECK(nmf_structure_declare_script(&m.s, tree->roots[0], NULL, &m.d) == NMF_OK);
        CHECK(m.s.count == 3 + 8 * (size_t)GRAPHS + GRAPHS + 1);
        CHECK(emit(&m, 0, &out) == NMF_OK && calls(&m.host, "link") == 3 * (size_t)GRAPHS + 1);
        nmf_ast_destroy(tree);
    }
    made_close(&m);
    free(source.data);
}

/* ---- The public entry --------------------------------------------------- */

static const char receiving[] =
    "script Receive {\n"
    " in Start; in Stop; out Heard;\n"
    " lifecycle(start: Start, stop: Stop);\n"
    " on message(\"Ping\") as heard { emit Heard; }\n"
    "}\n";

/* Build a script from sources through the public entry; the host's log
 * starts empty. */
static nmf_status_t script(fake_host_t *host, const nmf_source_t *sources, size_t count,
                           const nmf_builder_t *builder, const nmf_build_limits_t *limits,
                           nmf_script_t *out, nmf_diagnostic_t *d)
{
    const nmf_catalog_t catalog = fake_catalog(host);
    const nmf_objects_t objects = fake_objects(host);
    const nmf_builder_t own = fake_builder(host);
    const nmf_host_t whole = {sizeof(whole), &catalog, &objects, builder ? builder : &own};
    return nmf_build_script(sources, count, test_libraries(), &whole, limits, out, d);
}

static int override_test_slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind,
                               size_t index, nmf_slot_info_t *out)
{
    int status = fake_slot(user, entry, kind, index, out);
    nmf_prototype_info_t prototype;
    if (!status && kind == NMF_SLOT_IN && !fake_describe(user, entry, &prototype)) {
        if (index == 0 && !strcmp(prototype.name, "Bool Event"))
            out->value = "not a boolean";
        if (index == 2 && !strcmp(prototype.name, "Counter"))
            out->name = "Count";
    }
    return status;
}

static void test_native_overrides(void)
{
    fake_host_t host = {0};
    nmf_catalog_t catalog = fake_catalog(&host);
    catalog.slot = override_test_slot;
    const nmf_builder_t builder = fake_builder(&host);
    const nmf_objects_t objects = fake_objects(&host);
    const nmf_host_t whole = {sizeof(whole), &catalog, &objects, &builder};
    const char *const good[] = {
        "script S { node e: \"Bool Event\" { in In; in Reset; out \"Change Detected\"; "
        "out \"No Change\"; pin Value: bool = true; local \"\": bool = false; } }",
        "script S { node e: \"Bool Event\" with { pin Value: Boolean = true; } }",
        "import Logics as L; script S { node e: L.\"Bool Event\" with { pin[0] = true; } }",
    };
    char *log = NULL;
    nmf_script_t out;
    nmf_diagnostic_t d = {0};
    for (size_t i = 0; i < sizeof(good) / sizeof(*good); i++) {
        const nmf_source_t input = {"native-values.nmf", good[i], strlen(good[i])};
        CHECK(nmf_build_script(&input, 1, test_libraries(), &whole, NULL, &out, &d) == NMF_OK);
        CHECK(host.log.data);
        if (!log) {
            log = strdup(host.log.data);
            CHECK(log);
        } else
            CHECK(!strcmp(log, host.log.data));
        fake_host_release(&host);
    }
    free(log);
    const char indexed[] = "script S { node e: Counter with { pin[2] = 42; } }";
    const nmf_source_t ordinal = {"native-values.nmf", indexed, sizeof(indexed) - 1};
    CHECK(nmf_build_script(&ordinal, 1, test_libraries(), &whole, NULL, &out, &d) == NMF_OK);
    fake_host_release(&host);

    const char with_target[] =
        "import types as T;\n"
        "@[guid: guid\"4587ffee-4587ffdd\", version: 65536, messages: [\"receive\"]]\n"
        "extern block \"Wait Message\" { in In; in Stop; out Out; pin Message: T.Message = \"OnClick\"; "
        "target Receiver: T.\"Behavioral Object\"; }\n"
        "script S { node n: \"Wait Message\" with { pin Message = message(0); "
        "target Receiver: T.\"Behavioral Object\" = none; } }";
    const nmf_source_t target = {"native-values.nmf", with_target, sizeof(with_target) - 1};
    CHECK(nmf_build_script(&target, 1, test_libraries(), &whole, NULL, &out, &d) == NMF_OK);
    CHECK(calls(&host, "connect") == 2);
    fake_host_release(&host);

    static const struct { const char *text, *error; } rejected[] = {
        {"script S { node e: Counter with { pin Count = 42; } }",
         "Slot name 'Count' is ambiguous in this lane"},
        {"script S { node e: \"Bool Event\" with { local[0] = true; } }",
         "unrecognized catalog bool default"},
        {"import Logics as L; script S { node e: L.\"Bool Event\" with { local[0] = true; } }",
         "the default of pin slot 'Value'"},
        {"script S { node e: \"Bool Event\" with { pin Value = true; pin[0] = false; } }",
         "Slot 'Value' is overridden twice"},
        {"script S { node e: \"Bool Event\" with { pin[0]: Integer = 1; } }",
         "The override type differs from slot 'Value'"},
        {"script S { local Feed: bool = false; node e: \"Bool Event\"(pin[0]: Feed) with { pin[0] = true; }"
         " }", "Duplicate binding of port"},
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        const nmf_source_t input = {"bad-native-values.nmf", rejected[i].text, strlen(rejected[i].text)};
        nmf_status_t status = nmf_build_script(&input, 1, test_libraries(), &whole, NULL, &out, &d);
        CHECK(status == NMF_INVALID_SOURCE && strstr(detail(&d), rejected[i].error) && !host.log.size);
        CHECK(nmf_build_script(&input, 1, test_libraries(), &whole, NULL, &out, NULL) == status);
        fake_host_release(&host);
    }
    nmf_diagnostic_release(&d);
}

static int read_test_budget(void *user, int32_t *out)
{
    const fake_host_t *host = user;
    *out = 0;
    return host->fail_with;
}

static void test_script_budget(void)
{
    static const char source[] =
        "script Budget {\n"
        " in Start; node First: Nop; node Second: Nop;\n"
        " Start -> First.in[0]; First.out[0] -> Second.in[0];\n"
        "}\n";
    const nmf_source_t input = {"budget.nmf", source, sizeof(source) - 1};
    fake_host_t host = {0};
    nmf_builder_t builder = fake_builder(&host);
    builder.iteration_budget = read_test_budget;
    nmf_script_t out;
    nmf_diagnostic_t d = {0};

    CHECK(script(&host, &input, 1, &builder, NULL, &out, &d) == NMF_INVALID_SOURCE);
    CHECK(!host.calls && !out.graph && !out.objects && !out.host_status);
    CHECK(d.line == 1 && strstr(detail(&d), "2 dequeues") && strstr(detail(&d), "budget 0 permits 1"));

    host.fail_with = 34;
    CHECK(script(&host, &input, 1, &builder, NULL, &out, &d) == NMF_HOST_FAILED);
    CHECK(!host.calls && !out.graph && !out.objects && out.host_status == 34);
    CHECK(d.line == 1 && strstr(detail(&d), "cannot read the iteration budget"));

    builder.size = sizeof(builder) - 1;
    CHECK(script(&host, &input, 1, &builder, NULL, &out, &d) == NMF_INVALID_ARGUMENT);
    CHECK(!host.calls && !out.graph && strstr(detail(&d), "E_FLOW_HOST"));
    builder.size = sizeof(builder);
    builder.iteration_budget = NULL;
    CHECK(script(&host, &input, 1, &builder, NULL, &out, &d) == NMF_OK);
    CHECK(out.graph && out.objects && !out.host_status);
    fake_host_release(&host);
    nmf_diagnostic_release(&d);
}

static void test_script(void)
{
    test_native_overrides();
    test_script_budget();
    fake_host_t host = {0};
    nmf_script_t out;
    nmf_diagnostic_t d = {0};
    const nmf_source_t plain[] = {{"main.nmf", counting, sizeof(counting) - 1}};

    /* Structure alone: the same calls as declaring and emitting it. */
    CHECK(script(&host, plain, 1, NULL, NULL, &out, &d) == NMF_OK);
    CHECK(host.log.data && !strcmp(host.log.data, counting_calls));
    CHECK(out.graph == 1 && out.objects == 24 && !out.features &&
          !out.timed && !out.host_status);
    fake_host_release(&host);

    const char layout[] = "script S { @[layout: {x: 2}] graph Inner {} }";
    const nmf_source_t positioned = {"main.nmf", layout, sizeof(layout) - 1};
    CHECK(script(&host, &positioned, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "writable editor interface") && !host.log.size && !out.graph);
    nmf_diagnostic_release(&d);

    /* A behavior that waits for a message: its type first, then the graph. */
    const nmf_source_t listen[] = {{"main.nmf", receiving, sizeof(receiving) - 1}};
    CHECK(script(&host, listen, 1, NULL, NULL, &out, &d) == NMF_OK);
    CHECK((out.features & NMF_NATIVE_RECEPTION) && !out.timed && out.graph);
    CHECK(host.log.data && !strncmp(host.log.data, "message \"Ping\" index 0 added\n", 29));
    CHECK(calls(&host, "message") == 1 && calls(&host, "graph #") >= 1);
    fake_host_release(&host);

    /* Binding uses the same origin as emission, before any builder call. */
    static const char targeted[] =
        "script Listener { in Start; in Stop; out Heard;\n"
        " lifecycle(start: Start, stop: Stop);\n"
        " on message(\"Ping\", target: object(\"Door\")) as ping { emit Heard; }\n"
        "}\n";
    const nmf_source_t addressed = {"targeted.nmf", targeted, sizeof(targeted) - 1};
    CHECK(script(&host, &addressed, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "message target must be one saved") && !host.log.size);
    host.saved[1] = host.saved[3] = "Door";
    CHECK(script(&host, &addressed, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "message target must be one saved") && !host.log.size);
    host.saved[3] = NULL;
    CHECK(script(&host, &addressed, 1, NULL, NULL, &out, &d) == NMF_OK &&
          host.log.data && strstr(host.log.data, " object #1000002\n"));
    fake_host_release(&host);

    /* A host that fails to add the message type. */
    host.fail_at = 1;
    host.fail_with = 78;
    CHECK(script(&host, listen, 1, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 78 && !out.objects && !out.graph);
    fake_host_release(&host);

    /* One that keeps time. */
    static const char clock[] =
        "script Clock {\n"
        " in Start; in Stop; in Run; out Done;\n"
        " lifecycle(start: Start, stop: Stop);\n"
        " on Run as arm { after task(2); }\n"
        " timer task: frames { emit Done; }\n"
        "}\n";
    const nmf_source_t timed[] = {{"main.nmf", clock, sizeof(clock) - 1}};
    CHECK(script(&host, timed, 1, NULL, NULL, &out, &d) == NMF_OK);
    CHECK((out.features & NMF_NATIVE_TIMERS) && out.timed && !calls(&host, "message"));
    fake_host_release(&host);

    /* Optional callbacks are checked before any graph mutation. */
    nmf_builder_t limited = fake_builder(&host);
    limited.message = NULL;
    CHECK(script(&host, listen, 1, &limited, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "cannot add message types") && !host.log.size);
    fake_host_release(&host);

    static const char delayed[] =
        "script S { in Start; out Done;"
        " Start -> Done delay visits(2) as queued; }";
    static const char delayed_with_message[] =
        "script S { in Start; in Stop; in Kick; out Done; out Heard;"
        " lifecycle(start: Start, stop: Stop);"
        " on message(\"Ping\") as heard { emit Heard; }"
        " Kick -> Done delay visits(2) as queued; }";
    const nmf_source_t delay[] = {{"main.nmf", delayed, sizeof(delayed) - 1},
                                  {"main.nmf", delayed_with_message,
                                   sizeof(delayed_with_message) - 1}};
    limited = fake_builder(&host);
    limited.link_delayed = NULL;
    for (size_t i = 0; i < sizeof(delay) / sizeof(*delay); i++) {
        CHECK(script(&host, &delay[i], 1, &limited, NULL, &out, &d) == NMF_UNSUPPORTED &&
              strstr(detail(&d), "cannot build delayed pulse links") && !host.log.size);
        fake_host_release(&host);
    }

    static const char exposed[] =
        "script S { graph Child { pin Value: int; } expose Child.pin[0] as pin Input; }";
    const nmf_source_t exposure = {"main.nmf", exposed, sizeof(exposed) - 1};
    limited = fake_builder(&host);
    limited.expose_parameter = NULL;
    CHECK(script(&host, &exposure, 1, &limited, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "cannot expose parameters") && !host.log.size);
    fake_host_release(&host);

    /* Imports are found among the sources. */
    static const char entry[] = "import \"./parts/relay.nmf\" as parts;\n"
                                "script Main = parts.Relay;\n";
    static const char relay[] = "export block Relay {\n"
                                " in In; out Out;\n"
                                " node relay: Nop;\n"
                                " In -> relay.in[0];\n"
                                " relay.out[0] -> Out;\n"
                                "}\n";
    const nmf_source_t imported[] = {{"main.nmf", entry, sizeof(entry) - 1},
                                     {"parts/relay.nmf", relay, sizeof(relay) - 1}};
    CHECK(script(&host, imported, 2, NULL, NULL, &out, &d) == NMF_OK);
    /* The node written without a body has the ports of its prototype. */
    CHECK(calls(&host, "node #") == 1 && calls(&host, "pulse #") == 4 && out.objects == 8);
    fake_host_release(&host);

    host.fail_with = 77;
    host.fail_at = 1;
    CHECK(script(&host, imported, 2, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 77 && d.path && !strcmp(d.path, "main.nmf") &&
          d.line == 2 && d.column == 1 && d.end_line == 2 && d.end_column == 27);
    fake_host_release(&host);
    host.fail_with = 77;
    host.fail_at = 7;
    CHECK(script(&host, imported, 2, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 77 && d.path && !strcmp(d.path, "parts/relay.nmf") &&
          d.line == 4 && d.column == 8 && d.end_line == 4 && d.end_column == 19);
    fake_host_release(&host);

    static const char generated[] =
        "script S {\n"
        " generate g for i in 0..1 {\n"
        "  node n: Nop;\n"
        " }\n"
        "}\n";
    const nmf_source_t generating[] = {{"generate.nmf", generated, sizeof(generated) - 1}};
    host.fail_with = 42;
    host.fail_at = 2;
    CHECK(script(&host, generating, 1, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 42 && d.path && !strcmp(d.path, "generate.nmf") &&
          d.line == 3 && d.column == 3 && d.end_line == 3 && d.end_column == 15);
    fake_host_release(&host);

    static const char handled[] =
        "export block Relay {\n"
        " in Start; in Stop;\n"
        " lifecycle(start: Start, stop: Stop);\n"
        " on Start as go {}\n"
        "}\n";
    const nmf_source_t reserved[] = {imported[0], {imported[1].path, handled, sizeof(handled) - 1}};
    CHECK(script(&host, reserved, 2, NULL, NULL, &out, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "'Start' is reserved by lifecycle") &&
          strstr(detail(&d), "use 'lifecycle.start'") && d.path && !strcmp(d.path, reserved[1].path) &&
          d.line == 4 && d.column == 5 && d.end_line == 4 && d.end_column == 10);
    CHECK(script(&host, reserved, 2, NULL, NULL, &out, NULL) == NMF_INVALID_SOURCE && !host.log.size);

    /* A synthesized pulse still points at its declaration, not the call site. */
    static const char triggered[] = "export block Relay {\n in Go; out Done;\n"
                                    " on Go as go { emit Done; }\n}\n";
    const nmf_source_t lowered[] = {imported[0], {imported[1].path, triggered, sizeof(triggered) - 1}};
    host.fail_with = 42;
    host.fail_at = 2;
    CHECK(script(&host, lowered, 2, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 42 && d.path && !strcmp(d.path, imported[1].path) &&
          d.line == 2 && d.column == 5 && d.end_line == 2 && d.end_column == 7);
    fake_host_release(&host);

    static const char time_pin[] =
        "script S {\n"
        " in Go;\n"
        " pin delay: time = 0ms;\n"
        " on Go as go { let tick: time = delay; }\n"
        "}\n";
    const nmf_source_t timing[] = {{"main.nmf", time_pin, sizeof(time_pin) - 1}};
    CHECK(script(&host, timing, 1, NULL, NULL, &out, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "A 'time' pin needs 'lifecycle(") && d.path && !strcmp(d.path, "main.nmf") &&
          d.line == 3 && d.column == 13 && d.end_line == 3 && d.end_column == 17);
    CHECK(script(&host, timing, 1, NULL, NULL, &out, NULL) == NMF_INVALID_SOURCE && !host.log.size);

    /* An inline instance of a block with identity is built as the graph
     * written out by hand, with the identity in a local; so is a script that
     * is one. */
#define GATE_BODY                                                                                \
    " in Start; in Stop; in Go; out Done; out Skipped;\n"                                        \
    " pin Open: bool = true; setting Limit: int = 2;\n"                                          \
    " lifecycle(start: Start, stop: Stop);\n"                                                    \
    " reg mode: int = 0;\n"                                                                      \
    " on Go as go { if (Open && (mode == Limit)) /* then */ { mode = 0; emit Done; }\n"             \
    "             else { mode = 2; emit Skipped; } }\n"
#define GATE_WIRING                                                                              \
    " Start -> g.in[0]; Stop -> g.in[1]; Go -> g.in[2];\n"               \
    " g.out[0] -> Finished; g.out[1] -> Missed;\n"
#define GATE_IDENTITY " local \"$flow.block\": str = \"4E4D4601-00000002 1\";\n"
    static const char gate[] = "@[guid: guid\"4E4D4601-00000002\", version: 1]\n"
                               "block Gate {\n" GATE_BODY "}\n";
    static const char instance[] = "script Demo {\n"
                                   " in Start; in Stop; in Go; out Finished; out Missed;\n"
                                   " node g: Gate;\n" GATE_WIRING "}\n";
    static const char by_hand[] = "script Demo {\n"
                                  " in Start; in Stop; in Go; out Finished; out Missed;\n"
                                  " graph g {\n" GATE_BODY GATE_IDENTITY " }\n" GATE_WIRING "}\n";
    static const char root[] = "script Demo = Gate;\n";
    static const char root_by_hand[] = "script Demo {\n" GATE_BODY GATE_IDENTITY "}\n";
#undef GATE_BODY
#undef GATE_WIRING
#undef GATE_IDENTITY
    const struct {
        const char *made, *written;
    } pairs[] = {{instance, by_hand}, {root, root_by_hand}};
    for (size_t i = 0; i < sizeof(pairs) / sizeof(*pairs); i++) {
        nmf_buffer_t made = {0};
        nmf_printf(&made, "%s%s", gate, pairs[i].made);
        const nmf_source_t from_block[] = {{"main.nmf", made.data, made.size}};
        const nmf_source_t written[] = {{"main.nmf", pairs[i].written, strlen(pairs[i].written)}};
        fake_host_t other = {0};
        nmf_script_t a, b;
        CHECK(!made.failed && script(&host, from_block, 1, NULL, NULL, &a, &d) == NMF_OK);
        CHECK(script(&other, written, 1, NULL, NULL, &b, &d) == NMF_OK);
        CHECK(host.log.data && other.log.data && host.log.size == other.log.size &&
              !memcmp(host.log.data, other.log.data, host.log.size));
        CHECK(a.objects == b.objects && a.features == b.features && a.objects > 100);
        CHECK(host.log.data && strstr(host.log.data, "$flow.block"));
        char *formatted = NULL;
        size_t size = 0;
        CHECK(nmf_ast_format(made.data, made.size, &formatted, &size, &d) == NMF_OK &&
              formatted && strstr(formatted, "if Open && mode == Limit /* then */"));
        const nmf_source_t canonical[] = {{"main.nmf", formatted, size}};
        fake_host_release(&other);
        CHECK(formatted && script(&other, canonical, 1, NULL, NULL, &b, &d) == NMF_OK &&
              a.objects == b.objects && a.features == b.features && host.log.size == other.log.size &&
              !memcmp(host.log.data, other.log.data, host.log.size));
        nmf_free(formatted);
        free(made.data);
        fake_host_release(&host);
        fake_host_release(&other);
    }

    /* A link to a pin replaces its declared default: the library's for an
     * extern block, by position or by name, and a block's own; the graph is
     * the one written with no default at all. A value written for the
     * instance stays, and a link to it as well is refused. */
    static const char *const linked[][2] = {
        {"import Logics as L;\nscript S { in In; local lit: bool = false;\n"
         " node gate: L.\"Binary Switch\"(pin[0]: lit); In -> gate.in[0];\n"
         " }\n",
         "import Logics as L;\nscript S { in In; local lit: bool = false;\n"
         " node gate: L.\"Binary Switch\" { in In; out True; out False; pin Condition: bool from lit; }\n"
         " In -> gate.in[0]; }\n"},
        {"import Logics as L;\nscript S { in In; local lit: bool = false;\n"
         " node gate: L.\"Binary Switch\"(pin[\"Condition\"]: lit); In -> gate.in[0];\n"
         " }\n",
         "import Logics as L;\nscript S { in In; local lit: bool = false;\n"
         " node gate: L.\"Binary Switch\"(pin[0]: lit); In -> gate.in[0];\n"
         " }\n"},
        {"block M { in In; pin P: int = 4; node n: Nop; In -> n.in[0]; }\n"
         "script S { in In; local v: int = 1; node m: M(pin[0]: v); In -> m.in[0];\n"
         " }\n",
         "block M { in In; pin P: int; node n: Nop; In -> n.in[0]; }\n"
         "script S { in In; local v: int = 1; node m: M(pin[0]: v); In -> m.in[0];\n"
         " }\n"},
    };
    for (size_t i = 0; i < sizeof(linked) / sizeof(*linked); i++) {
        const nmf_source_t a_source[] = {{"main.nmf", linked[i][0], strlen(linked[i][0])}};
        const nmf_source_t b_source[] = {{"main.nmf", linked[i][1], strlen(linked[i][1])}};
        fake_host_t other = {0};
        nmf_script_t a, b;
        CHECK(script(&host, a_source, 1, NULL, NULL, &a, &d) == NMF_OK);
        CHECK(script(&other, b_source, 1, NULL, NULL, &b, &d) == NMF_OK);
        CHECK(host.log.data && other.log.data && host.log.size == other.log.size &&
              !memcmp(host.log.data, other.log.data, host.log.size) && a.objects == b.objects);
        fake_host_release(&host);
        fake_host_release(&other);
    }
    /* An extern block declared under a name of its own says the host's; its
     * instance is the host's prototype of its guid. */
    static const char renamed[] =
        "@[guid: guid\"302561c4-0d282980\", version: 65536, variable: [\"in\", \"out\"],\n"
        "  name: \"Nop\"] extern block Relay { in \"In 0\"; out \"Out 0\"; }\n"
        "script S { in In; out Out; node r: Relay;\n"
        " In -> r.in[0]; r.out[0] -> Out; }\n";
    static const char direct[] =
        "import Logics as L;\nscript S { in In; out Out; node r: L.Nop;\n"
        " In -> r.in[0]; r.out[0] -> Out; }\n";
    {
        const nmf_source_t a_source[] = {{"main.nmf", renamed, sizeof(renamed) - 1}};
        const nmf_source_t b_source[] = {{"main.nmf", direct, sizeof(direct) - 1}};
        fake_host_t other = {0};
        nmf_script_t a, b;
        CHECK(script(&host, a_source, 1, NULL, NULL, &a, &d) == NMF_OK);
        CHECK(script(&other, b_source, 1, NULL, NULL, &b, &d) == NMF_OK);
        CHECK(host.log.data && other.log.data && host.log.size == other.log.size &&
              !memcmp(host.log.data, other.log.data, host.log.size));
        fake_host_release(&host);
        fake_host_release(&other);
    }
    static const char given[] =
        "import Logics as L;\nscript S { in In; local lit: bool = false;\n"
        " node gate: L.\"Binary Switch\"(pin[0]: lit) { in In; out True; out False;\n"
        " pin Condition: bool = true; }\n"
        " In -> gate.in[0]; }\n";
    const nmf_source_t given_source[] = {{"main.nmf", given, sizeof(given) - 1}};
    CHECK(script(&host, given_source, 1, NULL, NULL, &out, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "Duplicate binding") && !host.log.size &&
          d.path && !strcmp(d.path, "main.nmf") && d.line == 3 && d.column == 39);
    CHECK(script(&host, given_source, 1, NULL, NULL, &out, NULL) == NMF_INVALID_SOURCE &&
          !host.log.size);
    fake_host_release(&host);

    /* What a host cannot or will not do. */
    host.fail_at = 3;
    host.fail_with = 77;
    CHECK(script(&host, plain, 1, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 77 && out.objects == 2 && !out.graph);
    fake_host_release(&host);
    const nmf_build_limits_t limits = {.roles = 23};
    CHECK(script(&host, plain, 1, NULL, &limits, &out, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "role limit exceeded") && !host.log.size);
    CHECK(script(&host, plain, 1, NULL, &limits, &out, NULL) == NMF_INVALID_SOURCE &&
          !host.log.size);
    fake_host_release(&host);
    const nmf_host_t empty = {sizeof(empty), NULL, NULL, NULL};
    CHECK(nmf_build_script(plain, 1, test_libraries(), &empty, NULL, &out, &d) == NMF_INVALID_ARGUMENT &&
          !d.path && !d.line && !d.column && !d.end_line && !d.end_column);

    /* Only one script on no owner. */
    static const char two[] = "script A { }\nscript B { }\n";
    static const char owned[] = "script A for &host { }\n";
    static const char none[] = "block M { in In; }\n";
    const nmf_source_t twice[] = {{"main.nmf", two, sizeof(two) - 1}};
    const nmf_source_t bound[] = {{"main.nmf", owned, sizeof(owned) - 1}};
    const nmf_source_t empty_set[] = {{"main.nmf", none, sizeof(none) - 1}};
    CHECK(script(&host, twice, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "exactly one script"));
    CHECK(script(&host, empty_set, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "exactly one script"));
    CHECK(script(&host, bound, 1, NULL, NULL, &out, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "E_FLOW_NAME") && strstr(detail(&d), "'host'"));
    /* An anchored script is written with its saved records, a kind of its own. */
    static const char anchored[] =
        "@[file_id: 7, base_sha256: "
        "\"abababababababababababababababababababababababababababababababab\"]\n"
        "script S {\n}\n";
    const nmf_source_t exact[] = {{"main.nmf", anchored, sizeof(anchored) - 1}};
    CHECK(script(&host, exact, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "without base bindings"));
    nmf_diagnostic_release(&d);
    CHECK(!host.log.size);
    fake_host_release(&host);
}

/* ---- The declared catalog ------------------------------------------------ */

/* A default as a role holds it: what both catalogs give has to be stored
 * alike. */
static bool same_default(const nmf_catalog_t *a, const nmf_slot_info_t *x, const nmf_catalog_t *b,
                         const nmf_slot_info_t *y)
{
    nmf_role_t u = {.type = x->type}, v = {.type = y->type};
    nmf_arena_t arena = {0};
    nmf_diagnostics_t diagnostics = {0};
    const nmf_ast_expr_t *p = x->literal && x->value ? nmf_syntax_parse_expression(
                                                           &arena, x->value, strlen(x->value),
                                                           &diagnostics)
                                                     : NULL;
    const nmf_ast_expr_t *q = y->literal && y->value ? nmf_syntax_parse_expression(
                                                           &arena, y->value, strlen(y->value),
                                                           &diagnostics)
                                                     : NULL;
    bool same = (!x->literal || !x->value || p) && (!y->literal || !y->value || q) &&
                nmf_value_encode(a, &u, p, x->literal ? NULL : x->value, NULL) == NMF_OK &&
                nmf_value_encode(b, &v, q, y->literal ? NULL : y->value, NULL) == NMF_OK &&
                u.byte_count == v.byte_count &&
                (!u.byte_count || !memcmp(u.bytes, v.bytes, u.byte_count)) &&
                u.object_value == v.object_value && u.extended == v.extended &&
                u.storage_mode == v.storage_mode && u.manager_index == v.manager_index &&
                (u.symbol == v.symbol || (u.symbol && v.symbol && !strcmp(u.symbol, v.symbol)));
    free(u.bytes);
    free(u.symbol);
    free(v.bytes);
    free(v.symbol);
    nmf_diagnostics_release(&diagnostics);
    nmf_arena_release(&arena);
    return same;
}

/* A host whose classes all refer to buffers. */
static bool skewed_class_type(void *user, int class_id, nmf_guid_t *out)
{
    (void)user;
    (void)class_id;
    *out = (nmf_guid_t){0x4d082c90, 0x0c8339a2}; /* Buffer */
    return true;
}

/* A source with every `from` in it written as `to`. */
static nmf_buffer_t replaced(const char *source, const char *from, const char *to)
{
    nmf_buffer_t changed = {0};
    const char *rest = source;
    CHECK(strstr(rest, from));
    for (const char *at; (at = strstr(rest, from)); rest = at + strlen(from)) {
        nmf_append(&changed, rest, (size_t)(at - rest));
        nmf_append(&changed, to, strlen(to));
    }
    nmf_append(&changed, rest, strlen(rest));
    CHECK(!changed.failed);
    return changed;
}

/* The declarations restate the table: every prototype the same, slot by slot. */
static void test_catalog(void)
{
    fake_host_t host = {0};
    const nmf_catalog_t table = fake_table(&host), *declared = fake_declared_table();
    for (size_t i = 0; i < fake_block_count(); i++) {
        const char *name = fake_block(i)->name;
        nmf_entry_t x = table.find(table.user, name), y = declared->find(declared->user, name);
        CHECK(!x == !y);
        if (!x || !y)
            continue;
        nmf_prototype_info_t p = {0}, q = {0};
        CHECK(!table.describe(table.user, x, &p) && !declared->describe(declared->user, y, &q));
        CHECK(nmf_guid_equal(p.guid, q.guid) && !strcmp(p.name, q.name) &&
              p.version == q.version && p.flags == q.flags &&
              p.compatible_class == q.compatible_class);
        for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
            CHECK(p.slots[kind] == q.slots[kind]);
            for (size_t j = 0; j < p.slots[kind] && j < q.slots[kind]; j++) {
                nmf_slot_info_t s = {0}, t = {0};
                CHECK(!table.slot(table.user, x, (nmf_slot_kind_t)kind, j, &s) &&
                      !declared->slot(declared->user, y, (nmf_slot_kind_t)kind, j, &t));
                CHECK(!strcmp(s.name, t.name) && nmf_guid_equal(s.type, t.type) &&
                      s.setting == t.setting && !s.literal && (!t.value || t.literal));
                if (kind != NMF_SLOT_PULSE_IN && kind != NMF_SLOT_PULSE_OUT)
                    CHECK(same_default(&table, &s, declared, &t));
            }
        }
    }
    /* Twin is declared twice under one name: no single prototype. */
    CHECK(!declared->find(declared->user, "Twin") && !declared->find(declared->user, "Missing"));
    CHECK(declared->describe(declared->user, 99999, &(nmf_prototype_info_t){0}) != 0);
    CHECK(declared->slot(declared->user, declared->find(declared->user, "Nop"), NMF_SLOT_IN, 0,
                         &(nmf_slot_info_t){0}) != 0);

    /* What the host's types cannot resolve is refused when the catalog is made. */
    static const struct {
        const char *source, *reason;
    } unresolved[] = {
        {"@[guid: guid\"4E4D4601-00000001\", version: 1] extern block A { pin X: Mystery; }",
         "block 'A': the host has no parameter type 'Mystery'"},
        {"@[guid: guid\"4E4D4601-00000001\", version: 1]\n"
         "extern block A { pin X: Integer = \"ten\"; }",
         "integer storage requires an int32 value (the default of 'X' in block 'A')"},
        {"@[guid: guid\"4E4D4601-00000001\", version: 1] extern block A { target T: Integer; }",
         "block 'A': the target's type 'Integer' does not refer to objects of a class"},
        {"@[guid: guid\"4E4D4601-00000001\", version: 1, compatible_class: \"Mystery\"]\n"
         "extern block A { in In; }",
         "the host has no parameter type 'Mystery'"},
        {"@[guid: guid\"4E4D4601-00000001\", version: 1, compatible_class: \"Integer\"]\n"
         "extern block A { in In; }",
         "block 'A': the compatible class 'Integer' does not refer to objects of a class"},
        /* A declared type is the host's of its guid, which has to be the one
         * declared; so is the class a declared type names. */
        {"@[guid: guid\"F3C84B4E-0FFACC34\", size: 8, derives: \"float\"] extern type Share;\n"
         "@[guid: guid\"4E4D4601-00000001\", version: 1] extern block A { pin X: Share; }",
         "block 'A': type 'Share' is not the host's type of its guid: its size: declared 8, the "
         "host's is 4"},
        {"@[guid: guid\"4BF74E5E-45F409EF\", size: 4, class: 25] extern type Sound;\n"
         "@[guid: guid\"4E4D4601-00000001\", version: 1, compatible_class: \"Sound\"]\n"
         "extern block A { in In; }",
         "block 'A': type 'Sound' is not the host's type of its guid: what it derives from: "
         "declared none"},
    };
    const nmf_catalog_t types = table;
    for (size_t i = 0; i < sizeof(unresolved) / sizeof(*unresolved); i++) {
        const nmf_source_t source = {"main.nmf", unresolved[i].source, strlen(unresolved[i].source)};
        nmf_program_t *program = NULL;
        nmf_build_catalog_t *made = (nmf_build_catalog_t *)&made;
        nmf_diagnostic_t d = {0};
        CHECK(nmf_program_analyze(&source, 1, test_libraries(), &program, &d) == NMF_OK);
        CHECK(nmf_build_catalog_create(program, &types, &made, &d) == NMF_INVALID_SOURCE &&
              !made && strstr(detail(&d), unresolved[i].reason));
        if (!strstr(detail(&d), unresolved[i].reason))
            fprintf(stderr, "%s\n", detail(&d));
        nmf_diagnostic_release(&d);
        nmf_program_destroy(program);
    }

    /* A program's types: the standard declaration's first, then its own, each
     * as a host's catalog describes a type. */
    {
        static const char declaring[] =
            "@[guid: guid\"79B90856-75D070FF\"] extern type Test = enum { Equal: 1, Unequal: 2 };\n"
            "script S { graph g {\n"
            "    @[guid: guid\"4E4D4602-00000002\"] extern type Pair = struct { A: Test, B: int };\n"
            "} }\n";
        const nmf_source_t source = {"game/types.nmf", declaring, sizeof(declaring) - 1};
        nmf_program_t *program = NULL;
        CHECK(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
        CHECK(nmf_program_type_count(program) == 8 && !nmf_program_type(program, 8));
        nmf_extern_type_info_t info;
        /* The language gives these their meaning by guid; the standard
         * declaration, the library "standard", declares them in the order
         * the original registers them. */
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
        static const struct {
            const char *word;
            nmf_guid_t guid;
        } words[] = {{"int", NMF_GUID_INT},     {"bool", NMF_GUID_BOOL},  {"float", NMF_GUID_FLOAT},
                     {"str", NMF_GUID_STRING},  {"time", NMF_GUID_TIME},
                     {"vec3", {0x48824eae, 0x2fe47960}}};
#pragma pop_macro("NMF_GUID_C")
        nmf_extern_type_info_t word[6];
        for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++) {
            size_t at = 0;
            do
                nmf_extern_type_describe(nmf_program_type(program, at), &word[i]);
            while (strcmp(word[i].name, words[i].word) && ++at < 6);
            CHECK(at < 6 && nmf_guid_equal(word[i].guid, words[i].guid) &&
                  !strcmp(word[i].path, "standard") && !word[i].place);
        }
        CHECK(word[0].type.size == 4 && !word[0].type.flags);
        CHECK(nmf_guid_equal(word[1].type.derived_from, NMF_GUID_INT));
        CHECK(nmf_guid_equal(word[4].type.derived_from, NMF_GUID_FLOAT));
        CHECK(word[3].type.size == 64 &&
              word[3].type.flags == (NMF_TYPE_VARIABLE_SIZE | NMF_TYPE_NO_ENDIAN_CONVERSION));
        nmf_extern_type_describe(nmf_program_type(program, 6), &info);
        CHECK(!strcmp(info.name, "Test") && !strcmp(info.path, "game/types.nmf") && !info.place &&
              info.type.flags == NMF_TYPE_ENUM && info.type.size == 4 &&
              nmf_guid_equal(info.type.derived_from, NMF_GUID_INT) && info.type.members == 2);
        nmf_type_member_t m;
        CHECK(nmf_extern_type_member(nmf_program_type(program, 6), 1, &m) &&
              !strcmp(m.name, "Unequal") && m.value == 2 &&
              !nmf_extern_type_member(nmf_program_type(program, 6), 2, &m));
        const nmf_extern_type_t *pair = nmf_program_type(program, 7);
        nmf_extern_type_describe(pair, &info);
        CHECK(!strcmp(info.place, "S.g") && info.type.flags == NMF_TYPE_STRUCT &&
              info.type.size == 8 && nmf_guid_equal(info.type.derived_from, (nmf_guid_t){0}));
        CHECK(nmf_extern_type_member(pair, 0, &m) && !strcmp(m.name, "A") &&
              nmf_guid_equal(m.type, NMF_GUID_COMPARISON_OPERATOR) &&
              nmf_extern_type_member(pair, 1, &m) && nmf_guid_equal(m.type, NMF_GUID_INT));
        nmf_program_destroy(program);
    }

    /* Definitions are not the host's; extern blocks of one guid are one entry,
     * and a class named by its type is that type's. */
    static const char main_source[] =
        "import \"./other.nmf\" as other;\n"
        "@[guid: guid\"4E4D4601-00000001\", version: 1] block D { in In; }\n"
        "@[guid: guid\"4E4D4601-00000002\", version: 1, compatible_class: \"Wave Sound\"]\n"
        "extern block E { in In; pin Level: Percentage = 0.25; }\n";
    static const char other_source[] =
        "@[guid: guid\"4E4D4601-00000002\", version: 1, compatible_class: \"Wave Sound\"]\n"
        "extern block E { in In; pin Level: Percentage = 0.25; }\n";
    const nmf_source_t sources[] = {{"game/main.nmf", main_source, sizeof(main_source) - 1},
                                    {"game/other.nmf", other_source, sizeof(other_source) - 1}};
    nmf_program_t *program = NULL;
    nmf_build_catalog_t *made = NULL;
    nmf_diagnostic_t d = {0};
    CHECK(nmf_program_analyze(sources, 2, test_libraries(), &program, &d) == NMF_OK &&
          nmf_build_catalog_create(program, &types, &made, &d) == NMF_OK);
    const nmf_catalog_t *c = nmf_build_catalog_table(made);
    nmf_entry_t e = c ? c->find(c->user, "E") : 0;
    nmf_prototype_info_t p = {0};
    nmf_slot_info_t level = {0};
    CHECK(c && !c->find(c->user, "D") && e == 1 && !c->describe(c->user, e, &p) &&
          p.compatible_class == NMF_CLASS_WAVE_SOUND && p.slots[NMF_SLOT_IN] == 1 &&
          !c->slot(c->user, e, NMF_SLOT_IN, 0, &level) && level.literal &&
          !strcmp(level.value, "0.25") && nmf_guid_equal(level.type, NMF_GUID_PERCENTAGE));
    /* A node made from it stores the default the literal writes: a quarter,
     * where a host's own text "0.25" would be a quarter of a percent. */
    static const char user_source[] = "script S { in In; node e: E; In -> e.in[0]; }\n";
    const nmf_source_t using = {"main.nmf", user_source, sizeof(user_source) - 1};
    const nmf_objects_t objects = fake_objects(&host);
    const nmf_builder_t builder = fake_builder(&host);
    const nmf_host_t whole = {sizeof(whole), c, &objects, &builder};
    nmf_script_t made_script;
    CHECK(c && nmf_build_script(&using, 1, test_libraries(), &whole, NULL, &made_script, &d) == NMF_OK &&
          host.log.data && strstr(host.log.data, " \"Level\"\n") &&
          strstr(host.log.data, " bytes 0000803e\n"));
    fake_host_release(&host);
    nmf_build_catalog_destroy(made);
    nmf_program_destroy(program);

    /* A target's type is the one its class refers to through the host. */
    static const char targeted[] =
        "@[guid: guid\"4E4D4601-00000001\", version: 1] extern block A { target T: \"Wave Sound\"; }\n";
    const nmf_source_t aimed = {"main.nmf", targeted, sizeof(targeted) - 1};
    nmf_catalog_t skewed = types;
    skewed.class_type = skewed_class_type;
    CHECK(nmf_program_analyze(&aimed, 1, test_libraries(), &program, &d) == NMF_OK);
    CHECK(nmf_build_catalog_create(program, &types, &made, &d) == NMF_OK);
    nmf_build_catalog_destroy(made);
    CHECK(nmf_build_catalog_create(program, &skewed, &made, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "the target's type 'Wave Sound' is not the type of its class, 'Buffer'"));
    nmf_program_destroy(program);
    /* So is a class written without a target: one spelling per class. */
    static const char classed[] =
        "@[guid: guid\"4E4D4601-00000001\", version: 1, compatible_class: \"Wave Sound\"]\n"
        "extern block A { in In; }\n";
    const nmf_source_t owned = {"main.nmf", classed, sizeof(classed) - 1};
    CHECK(nmf_program_analyze(&owned, 1, test_libraries(), &program, &d) == NMF_OK);
    CHECK(nmf_build_catalog_create(program, &skewed, &made, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d),
                 "the compatible class 'Wave Sound' is not the type of its class, 'Buffer'"));
    nmf_program_destroy(program);

    /* A node of an extern block is the host's prototype of its guid. */
    static const char missing[] =
        "@[guid: guid\"4E4D4601-00000009\", version: 1] extern block Missing { in In; }\n"
        "script S { in In; node m: Missing; In -> m.in[0]; }\n";
    const nmf_source_t absent = {"main.nmf", missing, sizeof(missing) - 1};
    nmf_script_t built;
    CHECK(script(&host, &absent, 1, NULL, NULL, &built, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "Block 'Missing' is not the host's prototype of its guid: the host "
                           "has no prototype of guid 4E4D4601-00000009") &&
          !host.log.size);
    /* With the prototype there, the declaration takes nothing away. */
    static const char present[] =
        "@[guid: guid\"302561C4-0D282980\", version: 0x00010000, variable: [\"in\", \"out\"]]\n"
        "extern block Nop { in \"In 0\"; out \"Out 0\"; }\n"
        "script S { in In; node m: Nop; In -> m.in[0]; }\n";
    const nmf_source_t there = {"main.nmf", present, sizeof(present) - 1};
    CHECK(script(&host, &there, 1, NULL, NULL, &built, &d) == NMF_OK && built.graph);
    fake_host_release(&host);

    /* Every part of an extern block's contract is checked against the host's
     * prototype of its guid, before anything is built: each change of the
     * host's Get Sound Spectrum below is the first difference reported. */
    static const char spectrum[] =
        "@[guid: guid\"47082A75-112B7C1B\", version: 0x00010000]\n"
        "extern block \"Get Sound Spectrum\" {\n"
        "    in In; out Out;\n"
        "    pin \"Start Frequency\": Integer = 0; pin \"End Frequency\": Integer = 44100;\n"
        "    pout Value: Percentage = 0;\n"
        "    setting \"Band Count\": Integer = 128; local Tick: Integer = 0;\n"
        "    local Band: Buffer;\n"
        "    target Target: \"Wave Sound\";\n"
        "}\n"
        "script S { in In; node s: \"Get Sound Spectrum\"; In -> s.in[0]; }\n";
    static const struct {
        const char *from, *to, *reported;
    } changes[] = {
        {"\"Get Sound Spectrum\"", "Spectrum",
         "its name: declared 'Spectrum', the host's is 'Get Sound Spectrum'"},
        {"version: 0x00010000]", "version: 0x00010001]",
         "its version: declared 0x00010001, the host's is 0x00010000"},
        {"version: 0x00010000]", "version: 0x00010000, variable: [\"pin\"]]", "its behavior flags"},
        {"target Target: \"Wave Sound\";", "target Target: \"Behavioral Object\";",
         "its compatible class: declared Behavioral Object, the host's is Wave Sound"},
        {"in In; out Out;", "in Go; out Out;", "input pulse 0: declared 'Go', the host's is 'In'"},
        {"in In; out Out;", "in In; in Again; out Out;", "its input pulses: 2 declared"},
        {"in In; out Out;", "in In; out Done;", "output pulse 0: declared 'Done'"},
        {"pin \"Start Frequency\": Integer", "pin Start: Integer",
         "pin slot 0: declared 'Start', the host's is 'Start Frequency'"},
        {"pin \"End Frequency\": Integer = 44100;", "pin \"End Frequency\": Float = 44100;",
         "the type of pin slot 'End Frequency': declared Float, the host's is Integer"},
        {"pin \"Start Frequency\": Integer = 0;", "pin \"Start Frequency\": Integer = 5;",
         "the default of pin slot 'Start Frequency'"},
        {"pin \"Start Frequency\": Integer = 0;", "pin \"Start Frequency\": Integer;",
         "the default of pin slot 'Start Frequency': declared none, the host's has one"},
        {"pout Value: Percentage = 0;", "pout Value: Integer = 0;",
         "the type of pout slot 'Value'"},
        {"pout Value: Percentage = 0;", "", "its pout slots: 0 declared, the host's has 1"},
        {"local Tick: Integer = 0;", "local Tick: Integer = 3;",
         "the default of local slot 'Tick'"},
        {"local Band: Buffer;", "local Band: Buffer; local Extra: Integer;",
         "its local slots: 3 declared, the host's has 2"},
        {"setting \"Band Count\": Integer = 128;", "setting \"Band Count\": Integer = 2;",
         "the default of setting slot 'Band Count'"},
        {"setting \"Band Count\": Integer = 128; local Tick: Integer = 0;",
         "local Tick: Integer = 0; setting \"Band Count\": Integer = 128;",
         "the order of its locals and settings at 0"},
        {"guid\"47082A75-112B7C1B\"", "guid\"47082A75-112B7C1C\"",
         "the host has no prototype of guid 47082A75-112B7C1C"},
    };
    const nmf_source_t exact = {"main.nmf", spectrum, sizeof(spectrum) - 1};
    CHECK(script(&host, &exact, 1, NULL, NULL, &built, &d) != NMF_INVALID_SOURCE ||
          !strstr(detail(&d), "is not the host's prototype"));
    fake_host_release(&host);
    for (size_t i = 0; i < sizeof(changes) / sizeof(*changes); i++) {
        /* Every place it is written, so that a renamed block is still used. */
        nmf_buffer_t changed = replaced(spectrum, changes[i].from, changes[i].to);
        const nmf_source_t source = {"main.nmf", changed.data, changed.size};
        nmf_status_t status = script(&host, &source, 1, NULL, NULL, &built, &d);
        if (status != NMF_INVALID_SOURCE || !strstr(detail(&d), changes[i].reported))
            fprintf(stderr, "change %zu: %s\n", i, detail(&d));
        CHECK(status == NMF_INVALID_SOURCE && strstr(detail(&d), "Block '") &&
              strstr(detail(&d), "is not the host's prototype of its guid") &&
              strstr(detail(&d), changes[i].reported) && !host.log.size);
        free(changed.data);
        fake_host_release(&host);
    }
    /* Every part of an extern type's contract is checked against the host's
     * type of its guid where the type is used: each change below is the first
     * difference reported. One that is not used is not asked about. */
    static const char typed[] =
        "@[guid: guid\"79B90856-75D070FF\"]\n"
        "extern type Test = enum { \"Equal\": 1, \"Not Equal\": 2, \"Less than\": 3,\n"
        "    \"Less or equal\": 4, \"Greater than\": 5, \"Greater or equal\": 6 };\n"
        "@[guid: guid\"F3C84B4E-0FFACC34\", size: 4, derives: \"float\"] extern type Share;\n"
        "@[guid: guid\"03881E12-5BA34E2B\", size: 4, saved_by: guid\"466A0FAC-00000000\"]\n"
        "extern type Heard;\n"
        "@[guid: guid\"4D082C90-0C8339A2\", size: 10, variable_size: true,\n"
        "  no_endian_conversion: true] extern type Data;\n"
        "@[guid: guid\"30EC20AB-6DF6517D\", size: 4, class: 1] extern type Basic;\n"
        "@[guid: guid\"5BDF2D37-64EA731F\", size: 4, class: 11, derives: Basic] extern type Scene;\n"
        "@[guid: guid\"71D80779-402F42F3\", size: 4, class: 19, derives: Scene]\n"
        "extern type Behaving;\n"
        "@[guid: guid\"40194410-3A773F80\", size: 4, class: 24, derives: Behaving]\n"
        "extern type Noise;\n"
        "@[guid: guid\"4BF74E5E-45F409EF\", size: 4, class: 25, derives: Noise] extern type Sound;\n"
        "@[guid: guid\"11262CF5-30B0233A\", size: 8] extern type Unused;\n"
        "script S {\n"
        "    local t: Test = 2; local s: Share = 0.5; local h: Heard = \"Hit\";\n"
        "    local d: Data = bytes\"01\"; local w: Sound = none;\n"
        "    local b: bool = true; local f: float = 1; local x: str = \"x\"; local n: int = 1;\n"
        "    local k: time = 2ms; local v: vec3 = bytes\"000000000000000000000000\";\n"
        "}\n";
    static const struct {
        const char *from, *to, *type, *reported;
    } type_changes[] = {
        {"\"Not Equal\": 2", "\"Unequal\": 2", "Test",
         "member 1: declared 'Unequal', the host's is 'Not Equal'"},
        {"\"Less than\": 3", "\"Less than\": 7", "Test",
         "the value of member 'Less than': declared 7, the host's is 3"},
        {", \"Greater or equal\": 6", "", "Test", "its members: 5 declared, the host's has 6"},
        {"= enum", "= flags", "Test",
         "how its values are kept: declared flags, the host's are an enum"},
        {"size: 4, derives: \"float\"", "size: 8, derives: \"float\"", "Share",
         "its size: declared 8, the host's is 4"},
        {"derives: \"float\"", "derives: \"int\"", "Share",
         "what it derives from: declared 'Integer', the host's is 'Float'"},
        {", saved_by: guid\"466A0FAC-00000000\"", "", "Heard",
         "the manager that saves its values: declared none, the host's is 466A0FAC-00000000"},
        {"variable_size: true,\n  no_endian_conversion: true", "variable_size: true", "Data",
         "how its values are kept: declared of variable size, the host's are of variable size, "
         "without endian conversion"},
        {"class: 25", "class: 26", "Sound",
         "the class its values refer to: declared 26, the host's is 25"},
        {"class: 25, derives: Noise", "class: 25", "Sound",
         "what it derives from: declared none, the host's is 'Sound'"},
        {"guid\"F3C84B4E-0FFACC34\"", "guid\"F3C84B4E-0FFACC35\"", "Share",
         "the host has no type of guid F3C84B4E-0FFACC35"},
    };
    const nmf_source_t as_declared = {"main.nmf", typed, sizeof(typed) - 1};
    nmf_status_t typed_status = script(&host, &as_declared, 1, NULL, NULL, &built, &d);
    if (typed_status != NMF_OK)
        fprintf(stderr, "declared types: %s\n", detail(&d));
    CHECK(typed_status == NMF_OK && built.graph);
    fake_host_release(&host);
    for (size_t i = 0; i < sizeof(type_changes) / sizeof(*type_changes); i++) {
        nmf_buffer_t changed = replaced(typed, type_changes[i].from, type_changes[i].to);
        const nmf_source_t source = {"main.nmf", changed.data, changed.size};
        nmf_status_t status = script(&host, &source, 1, NULL, NULL, &built, &d);
        nmf_buffer_t lead = {0};
        nmf_printf(&lead, "Type '%s' is not the host's type of its guid: %s", type_changes[i].type,
                   type_changes[i].reported);
        if (status != NMF_INVALID_SOURCE || !lead.data || !strstr(detail(&d), lead.data))
            fprintf(stderr, "type change %zu: %s\n", i, detail(&d));
        CHECK(status == NMF_INVALID_SOURCE && lead.data && strstr(detail(&d), lead.data) &&
              !host.log.size);
        free(lead.data);
        free(changed.data);
        fake_host_release(&host);
    }
    /* Enum validation needs the host member list. */
    {
        nmf_catalog_t limited = fake_catalog(&host);
        limited.member = NULL;
        const nmf_objects_t objects = fake_objects(&host);
        const nmf_builder_t builder = fake_builder(&host);
        const nmf_host_t whole = {sizeof(whole), &limited, &objects, &builder};
        CHECK(nmf_build_script(&as_declared, 1, test_libraries(), &whole, NULL, &built, &d) == NMF_INVALID_SOURCE &&
              strstr(detail(&d), "Type 'Test' is not the host's type of its guid: the host does "
                               "not list its members"));
        fake_host_release(&host);
    }
    /* A declared type in an extern block's slot is part of its contract. */
    static const char calculating[] =
        "@[guid: guid\"2CE46C85-4B791332\"] extern type Op = enum { \"+\": 1, \"-\": 2, \"*\": 3,\n"
        "    \"/\": 4 };\n"
        "@[guid: guid\"55BC3115-1DFE1E40\", version: 0x00010000]\n"
        "extern block \"Mini Calculator\" { in In; out Out; pin Operator: Op = 1;\n"
        "    pin a: float; pin b: float; pout x: float; }\n"
        "script S { in In; node c: \"Mini Calculator\"; In -> c.in[0]; }\n";
    const nmf_source_t calculator = {"main.nmf", calculating, sizeof(calculating) - 1};
    nmf_status_t calculated = script(&host, &calculator, 1, NULL, NULL, &built, &d);
    if (calculated != NMF_OK)
        fprintf(stderr, "declared slot type: %s\n", detail(&d));
    CHECK(calculated == NMF_OK && built.graph);
    fake_host_release(&host);
    nmf_buffer_t miscalculating = replaced(calculating, "\"/\": 4", "\"/\": 5");
    const nmf_source_t miscalculator = {"main.nmf", miscalculating.data, miscalculating.size};
    CHECK(script(&host, &miscalculator, 1, NULL, NULL, &built, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "Block 'Mini Calculator' is not the host's prototype of its guid: "
                           "the type of pin slot 'Operator', 'Op': the value of member '/': "
                           "declared 5, the host's is 4") &&
          !host.log.size);
    free(miscalculating.data);
    fake_host_release(&host);

    /* Two prototypes of one source, each by its own guid; and a host that
     * is itself a program's catalog, which names prototypes by guid too. */
    static const char counted[] =
        "@[guid: guid\"302561C4-0D282980\", version: 0x00010000, variable: [\"in\", \"out\"]]\n"
        "extern block Nop { in \"In 0\"; out \"Out 0\"; }\n"
        "@[guid: guid\"998F000F-F000F899\", version: 0x00020000]\n"
        "extern block Counter {\n"
        "    in In; in \"Loop In\"; out Out; out \"Loop Out\";\n"
        "    pin Count: Integer = 10; pin \"Start Index\": Integer = 1; pin Step: Integer = 1;\n"
        "    pout Value: Integer = 0;\n"
        "}\n"
        "script S { in In; node n: Nop; node c: Counter;\n"
        "  In -> n.in[0]; n.out[0] -> c.in[0]; }\n";
    const nmf_source_t both = {"main.nmf", counted, sizeof(counted) - 1};
    const bool asked = fake_declared;
    for (int declared = 0; declared < 2; declared++) {
        fake_declared = declared;
        nmf_status_t status = script(&host, &both, 1, NULL, NULL, &built, &d);
        if (status != NMF_OK)
            fprintf(stderr, "two prototypes: %s\n", detail(&d));
        CHECK(status == NMF_OK && built.graph);
        fake_host_release(&host);
    }
    fake_declared = asked;

    /* A block with a body whose name a host prototype also has is ambiguous. */
    static const char twin_name[] =
        "block Nop { in In; out Out; }\nscript S { in In; node m: Nop; }\n";
    const nmf_source_t ambiguous = {"main.nmf", twin_name, sizeof(twin_name) - 1};
    CHECK(script(&host, &ambiguous, 1, NULL, NULL, &built, &d) == NMF_INVALID_SOURCE &&
          strstr(detail(&d), "'Nop' is both a block and a native prototype"));
    fake_host_release(&host);

    /* What it is made from has to be there. */
    const nmf_catalog_t untyped = {.size = sizeof(untyped)};
    CHECK(nmf_build_catalog_create(NULL, &types, &made, &d) == NMF_INVALID_ARGUMENT && !made);
    CHECK(nmf_program_analyze(sources, 2, test_libraries(), &program, &d) == NMF_OK &&
          nmf_build_catalog_create(program, &untyped, &made, &d) == NMF_INVALID_ARGUMENT &&
          !made && !nmf_build_catalog_table(NULL));
    nmf_program_destroy(program);
    nmf_build_catalog_destroy(NULL);
    fake_host_release(&host);
    nmf_diagnostic_release(&d);
}

/* Parameter operations (§3.10.18): each is made with its three parameters,
 * an input it does not take being None's, and its inputs and output are
 * linked like any parameters. */
static void test_operations(void)
{
    static const char source[] =
        "import operations as O;\n"
        "script Ops {\n"
        " local a: time = 1.5s; local b: float = 2.0; pout total: float;\n"
        " operation sum: O.Addition(time, float) -> time with {pin[0] from a; pin[\"Pin 1\"] from b;}\n"
        " operation root: O.\"Square Root\"(float) -> float with {pin[0] from b; pout[0] writes total;}\n"
        " operation mouse: O.\"Get Mouse X\"() -> int;\n"
        "}\n";
    static const char expected[] =
        "graph #1 in #0 \"Ops\"\n"
        "parameter #2 of #1 local 54b4422b-730f0f4f \"a\"\n"
        "store #2 bytes 0080bb44\n"
        "parameter #3 of #1 local 47884c3f-432c2c20 \"b\"\n"
        "store #3 bytes 00000040\n"
        "parameter #4 of #1 out 47884c3f-432c2c20 \"total\"\n"
        "store #4 bytes 00000000\n"
        "operation #5 in #1 33cc6b49-3589282b (#6 54b4422b-730f0f4f, #7 47884c3f-432c2c20) -> "
        "#8 54b4422b-730f0f4f\n"
        "operation #9 in #1 5af143aa-24751d48 (#10 47884c3f-432c2c20, #11 1cb10760-419f50c5) -> "
        "#12 47884c3f-432c2c20\n"
        "operation #13 in #1 53c51abe-0eba68de (#14 1cb10760-419f50c5, #15 1cb10760-419f50c5) -> "
        "#16 5a5716fd-44e276d7\n"
        "connect #2 -> #6\n"
        "connect #3 -> #7\n"
        "connect #3 -> #10\n"
        "connect #12 -> #4\n";
    fake_host_t host = {0};
    nmf_script_t out;
    nmf_diagnostic_t d = {0};
    const nmf_source_t sources[] = {{"main.nmf", source, sizeof(source) - 1}};
    CHECK(script(&host, sources, 1, NULL, NULL, &out, &d) == NMF_OK);
    if (!host.log.data || strcmp(host.log.data, expected))
        fprintf(stderr, "%s\n%s\n", detail(&d), host.log.data ? host.log.data : "");
    CHECK(host.log.data && !strcmp(host.log.data, expected));
    /* Four objects for each operation. */
    CHECK(out.objects == 4 + 3 * 4 && out.graph == 1);
    fake_host_release(&host);

    /* An input left out cannot be linked to. */
    static const char unlinked[] = "import operations as O;\n"
                                   "script Ops {\n"
                                   " local b: float = 2.0;\n"
                                   " operation root: O.\"Square Root\"(float) -> float with {pin[1] from b;}\n"
                                   "}\n";
    const nmf_source_t one[] = {{"main.nmf", unlinked, sizeof(unlinked) - 1}};
    CHECK(script(&host, one, 1, NULL, NULL, &out, &d) == NMF_INVALID_SOURCE);
    CHECK(strstr(detail(&d), "Unknown operation slot"));
    fake_host_release(&host);

    nmf_builder_t limited = fake_builder(&host);
    limited.operation = NULL;
    CHECK(script(&host, sources, 1, &limited, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(detail(&d), "cannot build parameter operations") && !host.log.size);
    fake_host_release(&host);

    /* H4: a marked `loops` link must not mask an unmarked zero-delay cycle
     * sharing nodes in the same graph. */
    {
        static const char masked[] =
            "script Masked {\n"
            "    in Start; out Done;\n"
            "    graph a { in A; out B; A -> B; }\n"
            "    graph b { in A; out B; A -> B; }\n"
            "    graph c { in A; out B; A -> B; }\n"
            "    Start -> a.in[0];\n"
            "    a.out[0] -> b.in[0];\n"
            "    b.out[0] -> a.in[0] loops as back;\n"
            "    b.out[0] -> c.in[0];\n"
            "    c.out[0] -> b.in[0];\n"
            "}\n";
        const nmf_source_t input = {"masked.nmf", masked, sizeof(masked) - 1};
        nmf_status_t st = script(&host, &input, 1, NULL, NULL, &out, &d);
        CHECK(st == NMF_INVALID_SOURCE && strstr(detail(&d), "E_FLOW_ZERO_DELAY"));
        fake_host_release(&host);
    }

    /* H1: omitting an earlier prototype pin with `without` must not shift
     * its catalog default (Count = 10 -> 0a000000) onto the following pin. */
    {
        static const char omitted[] =
            "script Omit {\n"
            "    node c: Counter with { without pin Count; }\n"
            "}\n";
        const nmf_source_t input = {"omit.nmf", omitted, sizeof(omitted) - 1};
        CHECK(script(&host, &input, 1, NULL, NULL, &out, &d) == NMF_OK);
        CHECK(host.log.data && !strstr(host.log.data, "bytes 0a000000") &&
              strstr(host.log.data, "bytes 01000000"));
        fake_host_release(&host);
    }

    /* H3: reusing a structure via nmf_structure_begin resets saved_active/disabled/self_ref. */
    {
        made_t m;
        made_open(&m);
        size_t order = 0;
        int g = -1, p = -1;
        CHECK(nmf_structure_role(&m.s, "g", NMF_ROLE_GRAPH, "g", -1, -1, -1, &order, &g, &m.d) == NMF_OK);
        CHECK(nmf_structure_role(&m.s, "g/p", NMF_ROLE_PIN, "p", g, -1, -1, &order, &p, &m.d) == NMF_OK);
        m.s.roles[p].disabled = true;
        m.s.roles[p].saved_active = true;
        m.s.roles[p].self_ref = true;
        m.s.roles[p].overridden = true;
        nmf_structure_begin(&m.s);
        order = 0;
        CHECK(nmf_structure_role(&m.s, "g", NMF_ROLE_GRAPH, "g", -1, -1, -1, &order, &g, &m.d) == NMF_OK);
        CHECK(nmf_structure_role(&m.s, "g/p", NMF_ROLE_PIN, "p", g, -1, -1, &order, &p, &m.d) == NMF_OK);
        CHECK(!m.s.roles[p].disabled && !m.s.roles[p].saved_active && !m.s.roles[p].self_ref &&
              !m.s.roles[p].overridden);
        /* M14: nmf_structure_path resolves through a NMF_ROLE_NATIVE intermediate segment. */
        int n = -1, pout = -1;
        CHECK(nmf_structure_role(&m.s, "g/n", NMF_ROLE_NATIVE, "n", g, -1, -1, &order, &n, &m.d) == NMF_OK);
        CHECK(nmf_structure_role(&m.s, "g/n/o", NMF_ROLE_POUT, "o", n, -1, -1, &order, &pout, &m.d) == NMF_OK);
        char *segs[] = {"n", "o"};
        CHECK(nmf_structure_path(&m.s, g, segs, 2) == pout);
        made_close(&m);
    }

    nmf_diagnostic_release(&d);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*run)(void);
    } suites[] = {{"roles", test_roles},     {"refusals", test_refusals},
                  {"behaviors", test_behaviors}, {"regions", test_regions},
                  {"scale", test_scale},     {"script", test_script},
                  {"catalog", test_catalog}, {"operations", test_operations}};
    fake_declared = argc == 3 && !strcmp(argv[2], "declared");
    for (size_t i = 0; (argc == 2 || fake_declared) && i < sizeof(suites) / sizeof(*suites); i++)
        if (!strcmp(argv[1], suites[i].name)) {
            suites[i].run();
            return failures ? EXIT_FAILURE : EXIT_SUCCESS;
        }
    fprintf(stderr,
            "usage: structure_test roles|refusals|behaviors|regions|scale|script|catalog|"
            "operations [declared]\n");
    return EXIT_FAILURE;
}
