/* Structures against a host that exists only here: declarations become
 * roles and roles become calls of the host's builder.
 *
 *   structure_test roles|refusals|behaviors|regions|scale */
#include "../src/build/structure.h"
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
    nmf_structure_init(&m->s, &catalog);
    m->s.protocol = NMF_NATIVE_ANY_LEDGER;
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
    m->status = nmf_structure_declare_script(&m->s, m->set.tree->roots[0], &m->d);
    return m->status == NMF_OK;
}
static void made_close(made_t *m)
{
    nmf_structure_release(&m->s);
    behaviors_close(&m->set);
    fake_host_release(&m->host);
}
/* Whether a source is refused with this reason. */
static bool refused(const char *source, const char *reason)
{
    made_t m;
    made_open(&m);
    bool ok = !declare(&m, source) && m.status == NMF_INVALID_SOURCE && strstr(m.d.detail, reason);
    if (!ok)
        fprintf(stderr, "  %s\n  status %d, %s\n", source, (int)m.status, m.d.detail);
    made_close(&m);
    return ok;
}
/* The same for declarations that are read as they are written, without the
 * checks a source goes through first. */
static bool refused_unchecked(const char *source, const char *reason)
{
    made_t m;
    made_open(&m);
    nmf_ast_t *tree = NULL;
    nmf_ast_parse(source, strlen(source), &tree, &m.d);
    bool ok = tree &&
              nmf_structure_declare_script(&m.s, tree->roots[0], &m.d) == NMF_INVALID_SOURCE &&
              strstr(m.d.detail, reason);
    if (!ok)
        fprintf(stderr, "  %s\n  %s\n", source, m.d.detail);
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
    "complete script Demo on none {\n"
    " in Start: pulse; out Done: pulse;\n"
    " in limit: int = 3;\n"
    " local label: str = \"hi\";\n"
    " local latest: int = -1;\n"
    " node counter: Counter exact {\n"
    "  in In: pulse; in \"Loop In\": pulse; out Out: pulse; out \"Loop Out\": pulse;\n"
    "  in Count: int; in \"Start Index\": int = 1; in Step: int = 1; out Value: int = 0;\n"
    " }\n"
    " node relay: Nop exact { in In: pulse; out Out: pulse; }\n"
    " connect Start -> counter.in[0];\n"
    " connect counter.out[0] -> relay.in[\"In\"];\n"
    " connect relay.out[0] -> Done;\n"
    " connect limit -> counter.pin[\"Count\"];\n"
    " connect counter.pout[0] -> latest;\n"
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
    CHECK(declare(&m, counting));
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

    /* The host fails: its status comes back, with the role that was asked
     * for when there is one. */
    m.host.fail_at = 1;
    m.host.fail_with = 42;
    CHECK(emit(&m, 0, &out) == NMF_HOST_FAILED && out.host_status == 42 && !out.created &&
          !strcmp(m.d.detail, "E_FLOW_NATIVE: cannot allocate role graph"));
    m.host.fail_at = 28; /* The first link, after 21 objects and 6 values. */
    m.d = (nmf_diagnostic_t){0};
    CHECK(emit(&m, 0, &out) == NMF_HOST_FAILED && out.host_status == 42 && out.created == 21 &&
          !m.d.detail[0] && !calls(&m.host, "link"));
    m.host.fail_at = 0;

    /* Declared again without the relay: the roles keep their places, and
     * those that are gone are not present. */
    int counter_at = nmf_structure_find(&m.s, "graph/node:7:counter/998f000f-f000f899");
    m.s.roles[counter_at].file_id = 77;
    CHECK(declare(&m, "complete script Demo on none {\n"
                      " in Start: pulse; out Done: pulse;\n"
                      " node counter: Counter exact {\n"
                      "  in In: pulse; in \"Loop In\": pulse; out Out: pulse;\n"
                      "  out \"Loop Out\": pulse;\n"
                      "  in Count: int; in \"Start Index\": int; in Step: int; out Value: int;\n"
                      " }\n"
                      " connect Start -> counter.in[0];\n"
                      " connect counter.out[1] -> Done;\n"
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
    CHECK(declare(&m, "complete script Forms on none {\n"
                      " local payload: Buffer = bytes\"010203\";\n"
                      " local chunk: Vector = subchunk(bytes\"0a0b\");\n"
                      " local go: Message = message(\"Go\");\n"
                      " local slot: Attribute = attribute(4);\n"
                      " local sound: \"Wave Sound\" = object(3);\n"
                      " local copied: int = saved_value(7);\n"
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
    CHECK(!declare(&m, counting) && strstr(m.d.detail, "role kind change"));
    made_close(&m);

    /* A name belongs to the graph it is declared in: the same one may be
     * used again inside another. */
    made_open(&m);
    CHECK(declare(&m, "complete script Nested on none {\n"
                      " in Go: pulse; out Done: pulse;\n"
                      " graph inner {\n"
                      "  in Go: pulse; out Done: pulse;\n"
                      "  node relay: Nop exact { in In: pulse; out Out: pulse; }\n"
                      "  connect Go -> relay.in[0]; connect relay.out[0] -> Done;\n"
                      " }\n"
                      " connect Go -> inner.in[0]; connect inner.out[\"Done\"] -> Done;\n"
                      "}\n"));
    CHECK(role_of(&m.s, "graph/graph:5:inner/input:2:Go") && role_of(&m.s, "graph/input:2:Go"));
    CHECK(emit(&m, 0, &out) == NMF_OK && out.created == 13 && calls(&m.host, "link") == 4 &&
          calls(&m.host, "graph #4 in #1 \"inner\"") == 1);
    made_close(&m);

    /* An input or a target that is written with a value reads it from a
     * local made for it. */
    made_open(&m);
    CHECK(declare(&m, "complete script Waiting on none {\n"
                      " node wait: \"Wait Message\" exact {\n"
                      "  in In: pulse; in Stop: pulse; out Out: pulse;\n"
                      "  in Message: Message = message(\"Go\");\n"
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
    CHECK(!declare(&m, counting) && strstr(m.d.detail, "role limit exceeded"));
    made_close(&m);
    made_open(&m);
    m.s.limits.roles = 24;
    CHECK(declare(&m, counting));
    made_close(&m);
    made_open(&m);
    m.s.limits.wires = 4;
    CHECK(!declare(&m, counting) && strstr(m.d.detail, "data wire limit exceeded"));
    made_close(&m);
    made_open(&m);
    m.s.limits.storage = 22; /* An int, "hi" and four more ints are 23 bytes. */
    CHECK(!declare(&m, counting) && strstr(m.d.detail, "storage exceeds"));
    m.s.limits.storage = 23;
    CHECK(declare(&m, counting) && m.s.storage == 23);
    made_close(&m);
}

static void test_refusals(void)
{
    CHECK(refused("complete script S on none { node a: Absent exact { } }",
                  "unknown or ambiguous native prototype"));
    CHECK(refused("complete script S on none { node a: Twin exact { } }",
                  "unknown or ambiguous native prototype"));
    CHECK(refused("complete script S on none { node a: Nop exact { in In: pulse; } }",
                  "omits catalog ports"));
    CHECK(refused("complete script S on none { node a: Nop exact { out Out: pulse; } }",
                  "omits catalog ports"));
    CHECK(refused_unchecked("complete script S on none { in a: pulse; out a: pulse; }",
                            "duplicate name in instantiated graph"));
    CHECK(refused_unchecked("complete script S on none { local a: int = 0; graph a { } }",
                            "duplicate name in instantiated graph"));
    CHECK(refused("complete script S on none { node a: Nop exact {"
                  " in In: pulse; out Out: pulse; in x: int; } }",
                  "differs from catalog parameter signature"));
    CHECK(refused("complete script S on none { node a: Counter exact {"
                  " in In: pulse; in \"Loop In\": pulse; out Out: pulse; out \"Loop Out\": pulse;"
                  " in Count: int; in \"Start Index\": int; in Step: bool; out Value: int; } }",
                  "parameter type differs from catalog"));
    CHECK(refused("complete script S on none { node a: \"Keep Active\" exact {"
                  " in Reset: pulse; in \"In 1\": pulse; out \"Out Reset\": pulse;"
                  " out \"Out 1\": pulse; local \"\": int = 0;"
                  " setting \"One at a time ?\": bool = false; } }",
                  "declaration order differs from catalog"));
    CHECK(refused("complete script S on none { node a: Nop exact {"
                  " in In: pulse; out Out: pulse; target T: \"Behavioral Object\"; } }",
                  "targetable catalog signature"));
    CHECK(refused("complete script S on none { local a: Unknown = 0; }",
                  "unknown exact parameter type name"));
    CHECK(refused("complete script S on none { local a: int = true; }", "int32"));
    CHECK(refused("complete script S on none { setting a: int = 0; }",
                  "requires a native BB catalog slot"));
    CHECK(refused("complete script S on none { in a: pulse; out b: pulse; connect b -> a; }",
                  "unbound/ambiguous data endpoint"));
    CHECK(refused("complete script S on none { local a: int = 0; in c: bool; connect a -> c; }",
                  "identical type GUIDs"));
    CHECK(refused("complete script S on none { local a: int = 0; in b: int = 1;"
                  " connect a -> b; }",
                  "multiple producers"));
    CHECK(refused("complete script S on none { in a: int; in b: int;"
                  " connect a -> b; connect b -> a; }",
                  "cyclic parameter reference"));
    CHECK(refused("complete script S on none { local a: int = 0; local b: int = 0;"
                  " connect a -> b; }",
                  "unsupported data source/destination direction"));
    CHECK(refused("complete script S on none {"
                  " node a: Nop exact { in In: pulse; out Out: pulse; }"
                  " node b: Nop exact { in In: pulse; out Out: pulse; }"
                  " connect a.out[0] -> b.in[0]; connect a.out[0] -> b.in[0]; }",
                  "duplicate role path"));
    CHECK(refused("complete script S on none {"
                  " node a: Nop exact { in In: pulse; out Out: pulse; }"
                  " node b: Nop exact { in In: pulse; out Out: pulse; }"
                  " connect a.out[1] -> b.in[0]; }",
                  "unbound/ambiguous data endpoint"));
}

static void test_behaviors(void)
{
    /* A behavior is lowered to blocks of the catalog before it is declared,
     * at the level the structure allows. */
    static const char clock[] =
        "complete script Clock on none {\n"
        " in Start:pulse; in Stop:pulse; in Run:pulse; in Abort:pulse;\n"
        " out Tick:pulse; out Done:pulse; lifecycle { start:Start; stop:Stop; }\n"
        " reg suppress:bool = true;\n"
        " on arm(Run) {\n"
        "   let prevent = suppress; suppress = false;\n"
        "   after first(2ms) { emit Tick; if (prevent) { cancel second; } }\n"
        "   after second(2ms) { emit Done; }\n"
        " }\n"
        " on abort(Abort) { cancel first; cancel second; }\n"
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
    m.s.protocol = NMF_NATIVE_RTL_LEDGER;
    CHECK(!declare(&m, clock) && m.status == NMF_UNSUPPORTED &&
          !strncmp(m.d.detail, "E_FLOW_CAPABILITY:", 18));
    m.s.protocol = 5;
    CHECK(!declare(&m, clock) && m.status == NMF_INVALID_SOURCE);
    made_close(&m);
}

static void test_regions(void)
{
    /* A region: one graph in the place of a link, with a pulse in and out. */
    static const char unit[] =
        "overlay Probe on script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:link="
        "edge(src.out[0],dst.in[0],delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate:pulse;out Done:pulse;node relay:Nop exact {in Activate:pulse;out "
        "Done:pulse;}connect Activate -> relay.in[0];connect relay.out[0] -> Done;}connect "
        "src.out[0] -> bridge.in[0];connect bridge.out[0] -> dst.in[0];}";
    made_t m;
    nmf_emitted_t out;
    made_open(&m);
    const nmf_objects_t objects = fake_objects(&m.host);
    nmf_ast_t *region = NULL;
    nmf_ast_parse(unit, strlen(unit), &region, &m.d);
    CHECK(region != NULL);
    if (region) {
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_OK);
        CHECK(!m.s.standalone && m.s.count == 10 && m.s.root == 0);
        CHECK(m.s.in == nmf_structure_find(&m.s, "graph.input") &&
              m.s.out == nmf_structure_find(&m.s, "graph.output") && m.s.in > 0 && m.s.out > 0);
        CHECK(m.s.incoming == nmf_structure_find(&m.s, "link.incoming") &&
              m.s.outgoing == nmf_structure_find(&m.s, "link.outgoing"));
        CHECK(m.s.roles[m.s.incoming].to == m.s.in && m.s.roles[m.s.outgoing].from == m.s.out);
        /* The links to and from the graph are the caller's. */
        CHECK(emit(&m, 500, &out) == NMF_OK && out.created == 8 &&
              calls(&m.host, "graph #1 in #500 \"bridge\"") == 1 && calls(&m.host, "link") == 2);
        CHECK(!m.s.roles[m.s.incoming].id && !m.s.roles[m.s.outgoing].id);
        /* A graph inside a script needs the script. */
        CHECK(emit(&m, 0, &out) == NMF_INVALID_SOURCE &&
              strstr(m.d.detail, "role parent was not allocated"));
        nmf_ast_destroy(region);
    }
    /* A message is addressed to the one saved object of the name written. */
    static const char listening[] =
        "overlay Probe on script(\"Script\") {ref src:node<Nop> =path(\"Source\");ref "
        "dst:graph=path(\"Target\");ref old:link="
        "edge(src.out[0],dst.in[0],delay:0,current_delay:0);delete old;graph bridge {in "
        "Activate:pulse;out Done:pulse;graph listener {in Start:pulse;in Stop:pulse;out "
        "Done:pulse;lifecycle {start:Start;stop:Stop;}on heard(message(\"Custom Ping\", target: "
        "object(\"Door\"))) {emit Done;}}connect Activate -> listener.in[\"Start\"];connect "
        "listener.out[\"Done\"] -> Done;}connect src.out[0] -> bridge.in[0];connect "
        "bridge.out[0] -> dst.in[0];}";
    nmf_ast_parse(listening, strlen(listening), &region, &m.d);
    CHECK(region != NULL);
    if (region) {
        CHECK(nmf_structure_declare_region(&m.s, &objects, region, &m.d) == NMF_UNSUPPORTED &&
              strstr(m.d.detail, "message target must be one saved origin behavioral object"));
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
    static const char loose[] = "overlay Probe on script(\"Script\") {graph bridge {in "
                                "Activate:pulse;out Done:pulse;}}";
    nmf_ast_parse(loose, strlen(loose), &region, &m.d);
    CHECK(region && nmf_structure_declare_region(&m.s, &objects, region, &m.d) ==
                        NMF_INVALID_SOURCE &&
          strstr(m.d.detail, "anchored graph unit"));
    nmf_ast_destroy(region);
    made_close(&m);
}

static void test_scale(void)
{
    /* Many roles: finding one does not depend on how many there are. */
    enum { CHAIN = 20000 };
    nmf_buffer_t source = {0};
    nmf_printf(&source, "complete script Chain on none {\n in Start: pulse; out Done: pulse;\n");
    for (int i = 0; i < CHAIN; i++)
        nmf_printf(&source, " node n%d: Nop exact { in In: pulse; out Out: pulse; }\n", i);
    nmf_printf(&source, " connect Start -> n0.in[0];\n");
    for (int i = 1; i < CHAIN; i++)
        nmf_printf(&source, " connect n%d.out[0] -> n%d.in[0];\n", i - 1, i);
    nmf_printf(&source, " connect n%d.out[0] -> Done;\n}\n", CHAIN - 1);
    made_t m;
    nmf_emitted_t out;
    made_open(&m);
    /* More declarations than a source may expand into; they are read as
     * they are written. */
    nmf_ast_t *tree = NULL;
    if (!source.failed)
        nmf_ast_parse(source.data, source.size, &tree, &m.d);
    CHECK(tree != NULL);
    if (tree) {
        const size_t roles = 3 + 3 * (size_t)CHAIN + CHAIN + 1;
        CHECK(nmf_structure_declare_script(&m.s, tree->roots[0], &m.d) == NMF_OK);
        CHECK(m.s.count == roles);
        CHECK(emit(&m, 0, &out) == NMF_OK && out.created == roles &&
              calls(&m.host, "link") == (size_t)CHAIN + 1);
        /* And again: every role is found where it was. */
        CHECK(nmf_structure_declare_script(&m.s, tree->roots[0], &m.d) == NMF_OK &&
              m.s.count == roles && nmf_structure_present(&m.s) == roles);
        nmf_ast_destroy(tree);
    }
    made_close(&m);
    free(source.data);

    /* The same names in many graphs: a name is looked up in its own graph,
     * however many others share a place in the table with it. */
    enum { GRAPHS = 3000 };
    source = (nmf_buffer_t){0};
    nmf_printf(&source, "complete script Many on none {\n in Go: pulse; out Done: pulse;\n");
    for (int i = 0; i < GRAPHS; i++)
        nmf_printf(&source,
                   " graph g%d { in Go: pulse; out Done: pulse;"
                   " node relay: Nop exact { in In: pulse; out Out: pulse; }"
                   " connect Go -> relay.in[0]; connect relay.out[0] -> Done; }\n",
                   i);
    nmf_printf(&source, " connect Go -> g0.in[0];\n");
    for (int i = 1; i < GRAPHS; i++)
        nmf_printf(&source, " connect g%d.out[0] -> g%d.in[0];\n", i - 1, i);
    nmf_printf(&source, " connect g%d.out[0] -> Done;\n}\n", GRAPHS - 1);
    made_open(&m);
    tree = NULL;
    if (!source.failed)
        nmf_ast_parse(source.data, source.size, &tree, &m.d);
    CHECK(tree != NULL);
    if (tree) {
        CHECK(nmf_structure_declare_script(&m.s, tree->roots[0], &m.d) == NMF_OK);
        CHECK(m.s.count == 3 + 8 * (size_t)GRAPHS + GRAPHS + 1);
        CHECK(emit(&m, 0, &out) == NMF_OK && calls(&m.host, "link") == 3 * (size_t)GRAPHS + 1);
        nmf_ast_destroy(tree);
    }
    made_close(&m);
    free(source.data);
}

/* ---- The public entry --------------------------------------------------- */

static const char receiving[] =
    "complete script Receive on none {\n"
    " in Start: pulse; in Stop: pulse; out Heard: pulse;\n"
    " lifecycle { start: Start; stop: Stop; }\n"
    " on heard(message(\"Ping\")) { emit Heard; }\n"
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
    return nmf_build_script(sources, count, &whole, limits, out, d);
}

static void test_script(void)
{
    fake_host_t host = {0};
    nmf_script_t out;
    nmf_diagnostic_t d;
    const nmf_source_t plain[] = {{"main.nmf", counting, sizeof(counting) - 1}};

    /* Structure alone: the same calls as declaring and emitting it. */
    CHECK(script(&host, plain, 1, NULL, NULL, &out, &d) == NMF_OK);
    CHECK(host.log.data && !strcmp(host.log.data, counting_calls));
    CHECK(out.graph == 1 && out.objects == 24 && out.level == NMF_NATIVE_RTL_LEDGER &&
          !out.timed && !out.host_status);
    fake_host_release(&host);

    /* A behavior that waits for a message: its type first, then the graph. */
    const nmf_source_t listen[] = {{"main.nmf", receiving, sizeof(receiving) - 1}};
    CHECK(script(&host, listen, 1, NULL, NULL, &out, &d) == NMF_OK);
    CHECK(out.level == NMF_NATIVE_RECEPTION_LEDGER && !out.timed && out.graph);
    CHECK(host.log.data && !strncmp(host.log.data, "message \"Ping\" index 0 added\n", 29));
    CHECK(calls(&host, "message") == 1 && calls(&host, "graph #") >= 1);
    fake_host_release(&host);

    /* A host that fails to add the message type. */
    host.fail_at = 1;
    host.fail_with = 78;
    CHECK(script(&host, listen, 1, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 78 && !out.objects && !out.graph);
    fake_host_release(&host);

    /* One that keeps time. */
    static const char clock[] =
        "complete script Clock on none {\n"
        " in Start: pulse; in Stop: pulse; in Run: pulse; out Done: pulse;\n"
        " lifecycle { start: Start; stop: Stop; }\n"
        " on arm(Run) { after task(frames(2)) { emit Done; } }\n"
        "}\n";
    const nmf_source_t timed[] = {{"main.nmf", clock, sizeof(clock) - 1}};
    CHECK(script(&host, timed, 1, NULL, NULL, &out, &d) == NMF_OK);
    CHECK(out.level == NMF_NATIVE_FRAME_LEDGER && out.timed && !calls(&host, "message"));
    fake_host_release(&host);

    /* A host built before message types were asked for cannot build it. */
    nmf_builder_t older = fake_builder(&host);
    older.size = offsetof(nmf_builder_t, message);
    CHECK(script(&host, listen, 1, &older, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(d.detail, "cannot add message types") && !host.log.size);
    fake_host_release(&host);

    /* Imports are found among the sources. */
    static const char entry[] = "import \"parts/relay.nmf\" as parts;\n"
                                "complete script Main on none = parts.Relay();\n";
    static const char relay[] = "module Relay() {\n"
                                " in In: pulse; out Out: pulse;\n"
                                " node relay: Nop;\n"
                                " connect In -> relay.in[0];\n"
                                " connect relay.out[0] -> Out;\n"
                                "}\n";
    const nmf_source_t imported[] = {{"main.nmf", entry, sizeof(entry) - 1},
                                     {"parts/relay.nmf", relay, sizeof(relay) - 1}};
    CHECK(script(&host, imported, 2, NULL, NULL, &out, &d) == NMF_OK);
    /* The node written without a body has the ports of its prototype. */
    CHECK(calls(&host, "node #") == 1 && calls(&host, "pulse #") == 4 && out.objects == 8);
    fake_host_release(&host);

    /* What a host cannot or will not do. */
    host.fail_at = 3;
    host.fail_with = 77;
    CHECK(script(&host, plain, 1, NULL, NULL, &out, &d) == NMF_HOST_FAILED &&
          out.host_status == 77 && out.objects == 2 && !out.graph);
    fake_host_release(&host);
    const nmf_build_limits_t limits = {.roles = 23};
    CHECK(script(&host, plain, 1, NULL, &limits, &out, &d) == NMF_INVALID_SOURCE &&
          strstr(d.detail, "role limit exceeded") && !host.log.size);
    fake_host_release(&host);
    const nmf_host_t empty = {sizeof(empty), NULL, NULL, NULL};
    CHECK(nmf_build_script(plain, 1, &empty, NULL, &out, &d) == NMF_INVALID_ARGUMENT);

    /* Only one complete script on no owner. */
    static const char two[] = "complete script A on none { }\ncomplete script B on none { }\n";
    static const char owned[] = "complete script A on object(file_id(5)) { }\n";
    static const char none[] = "module M() { in In: pulse; }\n";
    const nmf_source_t twice[] = {{"main.nmf", two, sizeof(two) - 1}};
    const nmf_source_t bound[] = {{"main.nmf", owned, sizeof(owned) - 1}};
    const nmf_source_t empty_set[] = {{"main.nmf", none, sizeof(none) - 1}};
    CHECK(script(&host, twice, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(d.detail, "exactly one script"));
    CHECK(script(&host, empty_set, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(d.detail, "exactly one script"));
    CHECK(script(&host, bound, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(d.detail, "on none"));
    /* An anchored script is written with its saved records, a kind of its own. */
    static const char anchored[] =
        "@[file_id = 7, base_sha256 = "
        "\"abababababababababababababababababababababababababababababababab\"]\n"
        "complete script S on none {\n}\n";
    const nmf_source_t exact[] = {{"main.nmf", anchored, sizeof(anchored) - 1}};
    CHECK(script(&host, exact, 1, NULL, NULL, &out, &d) == NMF_UNSUPPORTED &&
          strstr(d.detail, "without base bindings"));
    CHECK(!host.log.size);
    fake_host_release(&host);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*run)(void);
    } suites[] = {{"roles", test_roles},
                  {"refusals", test_refusals},
                  {"behaviors", test_behaviors},
                  {"regions", test_regions},
                  {"scale", test_scale},
                  {"script", test_script}};
    for (size_t i = 0; argc == 2 && i < sizeof(suites) / sizeof(*suites); i++)
        if (!strcmp(argv[1], suites[i].name)) {
            suites[i].run();
            return failures ? EXIT_FAILURE : EXIT_SUCCESS;
        }
    fprintf(stderr, "usage: structure_test roles|refusals|behaviors|regions|scale|script\n");
    return EXIT_FAILURE;
}
