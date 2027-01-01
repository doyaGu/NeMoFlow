#include "nmf/core.h"
#include "nmf/syntax.h"
#include "libraries.h"
#include "../src/behavior/runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOURCE(path, text) {path, text, sizeof(text) - 1}

#define REQUIRE(condition)                                                       \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);        \
            exit(EXIT_FAILURE);                                                 \
        }                                                                       \
    } while (0)

static void rejects_syntax(const char *text, const char *message)
{
    char *out = NULL;
    size_t size = 0;
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_ast_format(text, strlen(text), &out, &size, &diagnostic);
    REQUIRE(status == NMF_INVALID_SOURCE && !out && size == 0);
    if (!diagnostic.detail || !strstr(diagnostic.detail, message))
        fprintf(stderr, "%s\nExpected %s, got %s\n", text, message,
                diagnostic.detail ? diagnostic.detail : "(none)");
    REQUIRE(diagnostic.detail && strstr(diagnostic.detail, message));
    nmf_diagnostic_release(&diagnostic);
    REQUIRE(nmf_ast_format(text, strlen(text), &out, &size, NULL) == status);
    REQUIRE(!out && size == 0);
}

static void parses_and_formats(void)
{
    const char source[] = "script Plain { in Run; out Done; }";
    char *first = NULL, *second = NULL;
    size_t first_size = 0, second_size = 0;
    nmf_diagnostic_t diagnostic = {0};
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &first, &first_size, &diagnostic)
            == NMF_OK);
    REQUIRE(nmf_ast_format(first, first_size, &second, &second_size, NULL) == NMF_OK);
    REQUIRE(first_size == second_size && !memcmp(first, second, first_size));
    nmf_free(second);
    nmf_free(first);

    const char broken[] = "// header\n/* still open";
    REQUIRE(nmf_ast_format(broken, sizeof(broken) - 1, &first, &first_size, &diagnostic)
            == NMF_INVALID_SOURCE);
    REQUIRE(!first && first_size == 0 && diagnostic.line == 2 && diagnostic.column == 1);
    REQUIRE(diagnostic.detail && strstr(diagnostic.detail, "E_FLOW_SYNTAX 2:1: Unterminated comment"));
    REQUIRE(diagnostic.end_line == 2 && diagnostic.end_column == 1 && !diagnostic.path);

    const char overlay[] =
        "overlay Probe for script(\"Script\") { ref src:node<Nop>=path(\"Source\");"
        " ref dst: graph = path(\"Target\");"
        " graph bridge { node relay: Nop { in Activate; } } }";
    REQUIRE(nmf_ast_format(overlay, sizeof(overlay) - 1, &first, &first_size, &diagnostic)
            == NMF_OK);
    REQUIRE(!diagnostic.detail && !diagnostic.path && diagnostic.status == NMF_OK &&
            !diagnostic.line && !diagnostic.column && !diagnostic.end_line && !diagnostic.end_column);
    REQUIRE(strstr(first, "ref src: node<Nop> = path(\"Source\");"));
    REQUIRE(strstr(first, "ref dst: graph = path(\"Target\");"));
    REQUIRE(strstr(first, "node relay: Nop {"));
    REQUIRE(nmf_ast_format(first, first_size, &second, &second_size, NULL) == NMF_OK);
    REQUIRE(first_size == second_size && !memcmp(first, second, first_size));
    nmf_free(second);
    nmf_free(first);

    rejects_syntax("overlay Probe for script(\"Script\") { ref node<Nop> src = path(\"Source\"); }",
                   "'node' is a reserved word");
    rejects_syntax("overlay Probe for script(\"Script\") { ref src: Nop = path(\"Source\"); }",
                   "Expected node, graph, edge, parameter or object but found 'Nop'");
    rejects_syntax("overlay Probe for script(\"Script\") {"
                   " graph bridge { node relay: Nop exact { in Activate; } } }",
                   "Expected ';' or a body but found 'exact'");
    rejects_syntax("complete script Plain { }", "Expected a declaration but found 'complete'");
    rejects_syntax("module M() { in In; }", "Expected a declaration but found 'module'");
    rejects_syntax("script S { generate bank for i in 0..3 step }",
                   "Expected an expression");
    rejects_syntax("script Plain { in Run: pulse; }", "reserved word");
    rejects_syntax("script Plain { in Count: int = 3; }", "Expected ';'");
    rejects_syntax("script Plain { out Value: int = 1; }", "Expected");
    rejects_syntax("@[file_id = 1] script Plain { }", "Expected ':' but found '='");
    rejects_syntax("script Plain { in A; in B; lifecycle { start: A; stop: B; } }",
                   "Expected '(' but found '{'");
    rejects_syntax("extern array Energy { column Points: int; }",
                   "Expected '=' but found '{'");
    rejects_syntax("script Plain { pin P: pulse; }", "A reserved word must be quoted in a type name");
    rejects_syntax("script Plain { node n: Nop(a.b: 1); }", "a name or a quoted name");
    rejects_syntax("extern block X { in A; reg r: int = 0; }", "declares only slots");
    rejects_syntax("script S { node n: P with { pin Count; } }",
                   "A slot override needs");
    rejects_syntax("script S { node n: P with { pin Count = 2; } { pin Count: int; } }",
                   "Expected a declaration");
    rejects_syntax("script S { in A; lifecycle(start: A); }", "names both start and stop");
    rejects_syntax("script S { in A; lifecycle(start: A, start: A, stop: A); }",
                   "Duplicate lifecycle field");
    rejects_syntax("script S { in A; lifecycle(begin: A, stop: A); }",
                   "fields start and stop");
    rejects_syntax("script S { reg r: lib.Type = 0; }", "qualified type name");
    rejects_syntax("script S { pin p: \"\"; }", "type name cannot be empty");
    rejects_syntax("@[file_id: 1] block X { in A; }", "cannot have the attribute 'file_id'");
    rejects_syntax("@[guid: guid\"00000001-00000002\"] script S { }",
                   "cannot have the attribute 'guid'");
    rejects_syntax("block Trap(self: Entity3D) { }", "'self' is a reserved word");
    rejects_syntax("script Plain { in self; }", "'self' is a reserved word");
    rejects_syntax("script Plain { in Run }", "Expected ';' but found '}'");
    rejects_syntax("script Plain none { }", "Expected '{' but found 'none'");

    const char disabled[] = "script Plain { raw w; }";
    nmf_ast_t *tree = NULL;
    REQUIRE(nmf_ast_parse(disabled, sizeof(disabled) - 1, &tree, &diagnostic) == NMF_INVALID_SOURCE);
    REQUIRE(!tree && diagnostic.status == NMF_INVALID_SOURCE);
    REQUIRE(nmf_ast_parse(disabled, sizeof(disabled) - 1, &tree, NULL) == NMF_INVALID_SOURCE);
    REQUIRE(!tree);
    nmf_diagnostic_release(&diagnostic);
    nmf_diagnostic_release(&diagnostic);
    nmf_diagnostic_release(NULL);
}

static void expands_behavior_instances(void)
{
    const char text[] =
        "script S { in Start; in Stop; lifecycle(start:Start, stop:Stop);"
        "generate bank for i in 0..2 {in I; out O; pin v:int; pout w:int; reg r:int=i;"
        "timer t(i:int):frames{r=i; emit O;}"
        "node relay:Nop; on I as h{call relay(); r += i; w=v+r; if r>0 {after t(1,i:7);} else {cancel t;}}"
        "order h < t;} }";
    nmf_source_t input = SOURCE("generated.nmf", text);
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(&input, 1, test_libraries(), &program, NULL) == NMF_OK);
    char *expanded = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &expanded, &size) == NMF_OK);
    REQUIRE(strstr(expanded, "bank[0].I") && strstr(expanded, "bank[1].O"));
    REQUIRE(strstr(expanded, "reg \"bank[0].r\"") && strstr(expanded, " = i;"));
    REQUIRE(strstr(expanded, "\"bank[1].w\" = \"bank[1].v\" + \"bank[1].r\";"));
    REQUIRE(strstr(expanded, "order \"bank[0].h\" < \"bank[0].t\";"));
    REQUIRE(strstr(expanded, "+= 0;") && strstr(expanded, "+= 1;") && !strstr(expanded, "const i "));
    nmf_program_destroy(program);
    input = (nmf_source_t){"expanded.nmf", expanded, size};
    program = NULL;
    REQUIRE(nmf_program_analyze(&input, 1, test_libraries(), &program, NULL) == NMF_OK);
    char *again = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &again, NULL) == NMF_OK);
    REQUIRE(!strcmp(expanded, again));
    nmf_free(again);
    nmf_program_destroy(program);
    nmf_free(expanded);
}

/* Each sibling uses the same constant name. Early bodies must still resolve
 * to their own declarations after the scope array has grown several times. */
static void expands_sibling_scopes(void)
{
    enum { siblings = 96 };
    char text[siblings * 80] = "script S {";
    size_t size = strlen(text);
    for (int i = 0; i < siblings; ++i) {
        int n = snprintf(text + size, sizeof(text) - size,
                         "graph G%d { const K = %d; local value%d: int = K; }", i, i, i);
        REQUIRE(n > 0 && (size_t)n < sizeof(text) - size);
        size += (size_t)n;
    }
    text[size++] = '}';
    nmf_source_t input = {"siblings.nmf", text, size};
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(&input, 1, test_libraries(), &program, NULL) == NMF_OK);
    char *expanded = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &expanded, NULL) == NMF_OK);
    for (int i = 0; i < siblings; ++i) {
        char expected[64];
        snprintf(expected, sizeof(expected), "local value%d: int = %d;", i, i);
        REQUIRE(strstr(expanded, expected));
    }
    nmf_free(expanded);
    nmf_program_destroy(program);
}

static void expands_imported_templates(void)
{
    char entry[] =
        "import \"./lib/wrapper.nmf\" as templates;\n"
        "script Example = templates.Wrap;\n";
    char wrapper[] =
        "import \"../worker parts.nmf\" as parts;\n"
        "const Count: int = 2;\n" /* Seen where Wrap is declared, not where it is used. */
        "export block Wrap {\n"
        "    generate bank for i in 0..Count { node worker: parts.Worker; }\n"
        "    node external: virtools.\"Wait Message\";\n"
        "}\n";
    char worker[] =
        "export block Worker {\n"
        "    in Start; in Stop; in Run; out Done;\n"
        "    reg score: int = 0; lifecycle(start: Start, stop: Stop);\n"
        "    on Run as run { score += 1; emit Done; }\n"
        "}\n";
    const nmf_source_t sources[] = {
        SOURCE("example/main.nmf", entry),
        SOURCE("example/lib/wrapper.nmf", wrapper),
        SOURCE("example/worker parts.nmf", worker),
    };
    nmf_program_t *program = NULL;
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_program_analyze(sources, 3, test_libraries(), &program, &diagnostic);
    if (status != NMF_OK)
        fprintf(stderr, "%s\n", diagnostic.detail ? diagnostic.detail : nmf_status_name(status));
    REQUIRE(status == NMF_OK && program);
    /* The owned IR and syntax must outlive the input buffers. */
    memset(entry, 0, sizeof(entry));
    memset(wrapper, 0, sizeof(wrapper));
    memset(worker, 0, sizeof(worker));
    REQUIRE(nmf_program_behavior_count(program) == 2);
    nmf_behavior_info_t first, second;
    REQUIRE(nmf_program_behavior(program, 0) && nmf_program_behavior(program, 1));
    REQUIRE(!nmf_program_behavior(program, 2));
    nmf_behavior_describe(nmf_program_behavior(program, 0), &first);
    nmf_behavior_describe(nmf_program_behavior(program, 1), &second);
    REQUIRE(!strcmp(first.name, "bank[0].worker"));
    REQUIRE(!strcmp(second.name, "bank[1].worker"));
    REQUIRE(first.members[NMF_MEMBER_INPUT] == 3 && first.members[NMF_MEMBER_OUTPUT] == 1 &&
            first.members[NMF_MEMBER_REGISTER] == 1 && first.handlers == 1 &&
            first.statements == 2 && first.start == 0 && first.stop == 1);
    nmf_member_t member;
    REQUIRE(nmf_behavior_member(nmf_program_behavior(program, 0), NMF_MEMBER_INPUT, 2, &member));
    REQUIRE(!strcmp(member.name, "Run"));
    REQUIRE(nmf_behavior_member(nmf_program_behavior(program, 0), NMF_MEMBER_REGISTER, 0, &member));
    REQUIRE(!strcmp(member.name, "score") && member.type == NMF_TYPE_INT);
    REQUIRE(!nmf_behavior_member(nmf_program_behavior(program, 0), NMF_MEMBER_REGISTER, 1, &member));
    char *expanded = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &expanded, NULL) == NMF_OK);
    REQUIRE(strstr(expanded, "bank[1].worker"));
    REQUIRE(strstr(expanded, "virtools.\"Wait Message\""));
    REQUIRE(!strstr(expanded, "generate") && !strstr(expanded, "import "));
    nmf_free(expanded);
    nmf_program_destroy(program);
}

/* The trace of a behavior through a fixed sequence of accesses, with the
 * name of one output written another way. */
static char *trace_of(const char *text, size_t behavior, const char *output, const char *as)
{
    const nmf_source_t sources[] = {{"main.nmf", text, strlen(text)}};
    nmf_program_t *program = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    REQUIRE(nmf_program_analyze(sources, 1, test_libraries(), &program, NULL) == NMF_OK);
    const nmf_behavior_t *b = nmf_program_behavior(program, behavior);
    REQUIRE(b && nmf_world_create(b, &world) == NMF_OK &&
            nmf_interpreter_create(b, world, &in) == NMF_OK);
    /* Start, the relayed pulse twice, Go alone, stop, restart, relayed. */
    const uint32_t visits[] = {1, 8, 8, 4, 2, 1, 8 | 4};
    for (size_t i = 0; i < sizeof(visits) / sizeof(*visits); i++) {
        nmf_visit_result_t result;
        REQUIRE(nmf_interpreter_visit(in, visits[i], i + 1, 16, &result) == NMF_OK);
    }
    size_t size;
    const char *trace = nmf_interpreter_trace(in, &size);
    char *out = calloc(size + 1, 1);
    REQUIRE(out);
    for (size_t at = 0, end = 0; at < size; at = end) {
        const char *line = trace + at;
        const char *newline = memchr(line, '\n', size - at);
        end = newline ? (size_t)(newline - trace) + 1 : size;
        size_t length = end - at, mention = strlen(output);
        if (length > 5 + mention && !memcmp(line, "emit ", 5) &&
            !memcmp(line + 5, output, mention) && line[5 + mention] == '\n') {
            strcat(out, "emit ");
            strcat(out, as);
            strcat(out, "\n");
        } else
            strncat(out, line, length);
    }
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    nmf_program_destroy(program);
    return out;
}

/* A behavior beside structure behaves as the same behavior in a graph of its
 * own, wired to the structure through ports (§3.16, U2): the siblings' ports
 * are the boundary of its accesses. */
static void behaves_beside_structure(void)
{
    static const char beside[] = "script S {\n"
                                 " in Start; in Stop; in Go; out Done;\n"
                                 " lifecycle(start: Start, stop: Stop);\n"
                                 " reg lit: bool = false;\n"
                                 " node relay: Nop; node back: Nop;\n"
                                 " Go -> relay.in[0]; back.out[0] -> Done;\n"
                                 " on relay.out[0] as toggled { lit = !lit; emit back.in[0]; }\n"
                                 " on lifecycle.stop as stopped { emit Done; }\n"
                                 "}\n";
    static const char apart[] = "script S {\n"
                                " in Start; in Stop; in Go; out Done;\n"
                                " node relay: Nop; node back: Nop;\n"
                                " graph b {\n"
                                "  in Start; in Stop; in Go; in Relayed; out Done; out Back;\n"
                                "  lifecycle(start: Start, stop: Stop);\n"
                                "  reg lit: bool = false;\n"
                                "  on Relayed as toggled { lit = !lit; emit Back; }\n"
                                "  on lifecycle.stop as stopped { emit Done; }\n"
                                " }\n"
                                " Start -> b.in[0]; Stop -> b.in[1];\n"
                                " Go -> relay.in[0]; relay.out[0] -> b.in[3];\n"
                                " b.out[1] -> back.in[0]; back.out[0] -> Done;\n"
                                " b.out[0] -> Done;\n"
                                "}\n";
    char *one = trace_of(beside, 0, "back.in[0]", "Back");
    char *two = trace_of(apart, 0, "Back", "Back");
    const char named[] =
        "import Logics as Logic;\n"
        "script S {\n"
        " in Start; in Stop; in Go; out Done; lifecycle(start: Start, stop: Stop);\n"
        " reg lit: bool = false;\n"
        " node relay: Logic.Nop; node back: Nop { in \"In 0\"; out \"Out 0\"; }\n"
        " Go -> relay.in[0]; back.out[0] -> Done;\n"
        " on relay.out[\"Out 0\"] as toggled { lit = !lit; emit back.in[\"In 0\"]; }\n"
        " on lifecycle.stop as stopped { emit Done; }\n"
        "}\n";
    char *three = trace_of(named, 0, "back.in[0]", "Back");
    REQUIRE(!strcmp(one, three));
    free(three);
    if (strcmp(one, two))
        fprintf(stderr, "beside:\n%s\napart:\n%s\n", one, two);
    REQUIRE(!strcmp(one, two) && strstr(one, "emit Back") && strstr(one, "write lit = true"));
    free(one);
    free(two);
}

static void rejects(const char *text, nmf_status_t expected, const char *message)
{
    const nmf_source_t sources[] = {{"main.nmf", text, strlen(text)}};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_program_analyze(sources, 1, test_libraries(), &program, &diagnostic);
    if (status != expected || !diagnostic.detail || !strstr(diagnostic.detail, message))
        fprintf(stderr, "%s\nstatus %d, diagnostic %s\n", text, (int)status,
                diagnostic.detail ? diagnostic.detail : "unavailable");
    REQUIRE(status == expected && diagnostic.status == status && !program);
    if (!diagnostic.detail || !strstr(diagnostic.detail, message))
        fprintf(stderr, "%s\nExpected %s, got %s\n", text, message,
                diagnostic.detail ? diagnostic.detail : "(none)");
    REQUIRE(diagnostic.detail && strstr(diagnostic.detail, message));
    nmf_diagnostic_release(&diagnostic);
    REQUIRE(nmf_program_analyze(sources, 1, test_libraries(), &program, NULL) == status);
    REQUIRE(!program);
}

static void checks_operation_declarations(void)
{
    const char input[] = "operation \"Choose Value\"{\n"
                         "() -> int=1;\n"
                         "(x:int,take:bool, fallback:int /* before comma */,)->int=take?(x):fallback;\n"
                         "(x:int,take:bool,fallback:int)->bool=x!=fallback;\n"
                         "}\n";
    const char canonical[] = "operation \"Choose Value\" {\n"
                             "    () -> int = 1;\n"
                             "    (x: int, take: bool, fallback: int /* before comma */ ) -> int = "
                             "take ? x : fallback;\n"
                             "    (x: int, take: bool, fallback: int) -> bool = x != fallback;\n"
                             "}\n";
    char *first = NULL, *second = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_format(input, sizeof(input) - 1, &first, &size, NULL) == NMF_OK);
    if (strcmp(first, canonical))
        fprintf(stderr, "Expected:\n%sActual:\n%s", canonical, first);
    REQUIRE(!strcmp(first, canonical));
    REQUIRE(nmf_ast_format(first, size, &second, NULL, NULL) == NMF_OK);
    REQUIRE(!strcmp(first, second));
    nmf_free(second);
    nmf_free(first);

    rejects_syntax("operation Empty {}", "at least one overload");
    rejects_syntax("operation Defaulted { (x: int = 0) -> int = x; }", "Expected ')'");
    rejects_syntax("operation Unfinished { () -> int; }", "Expected '='");
    rejects_syntax("@[guid: guid\"00000001-00000002\"] operation Plain { () -> bool = true; }",
                   "A source operation cannot have the attribute 'guid'");
    rejects_syntax("block B { operation Hidden { () -> int = 1; } }", "file top level");
    rejects_syntax("@[guid: guid\"00000001-00000002\"] extern operation Native {"
                   " (int, int, int) -> int; }", "at most two inputs");

    rejects("operation F { (x: int, x: bool) -> int = x; }", NMF_INVALID_SOURCE,
            "Duplicate operation parameter 'x'");
    rejects("operation F { (x: int) -> bool = true; (y: int) -> bool = false; }",
            NMF_INVALID_SOURCE, "Operation 'F' declares this overload twice");
    rejects("operation F { () -> Unknown = 1; }", NMF_INVALID_SOURCE,
            "'Unknown', which is not a declared type");
    rejects("operation F { (x: Missing.Type) -> int = 0; }", NMF_INVALID_SOURCE,
            "unknown module alias 'Missing'");
    rejects("operation F { () -> int = 1; } @[guid: guid\"00000001-00000002\"] "
            "extern operation F { () -> int; }", NMF_INVALID_SOURCE, "duplicate declaration 'F'");

    const char entry[] = "import \"./defs.nmf\" as lib;\n"
                         "operation Local { (a: int, b: bool) -> int = a;"
                         " (a: bool, b: int) -> int = b; }\n"
                         "@[guid: guid\"00000001-00000002\"] extern operation Native { (int) -> int; }\n"
                         "script Sample { operation n: file.Native(int) -> int; }\n";
    const char definitions[] = "@[guid: guid\"00000003-00000004\", size: 4] export extern type Code;\n"
                               "export operation Pick { (a: file.Code) -> file.Code = a;"
                               " (a: Code) -> bool = true; }\n";
    const nmf_source_t sources[] = {SOURCE("main.nmf", entry), SOURCE("defs.nmf", definitions)};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t diagnostic = {0};
    REQUIRE(nmf_program_analyze(sources, 2, test_libraries(), &program, &diagnostic) == NMF_OK);
    REQUIRE(nmf_program_operation_count(program) == 1);
    nmf_extern_operation_info_t info;
    nmf_extern_operation_describe(nmf_program_operation(program, 0), &info);
    REQUIRE(info.name && !strcmp(info.name, "Native"));
    char *expanded = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &expanded, NULL) == NMF_OK);
    REQUIRE(strstr(expanded, "operation n: file.Native(int) -> int;"));
    REQUIRE(!strstr(expanded, "operation Local") && !strstr(expanded, "operation Pick"));
    nmf_free(expanded);
    nmf_program_destroy(program);

    const char exact[] = "import \"./defs.nmf\" as lib;\n"
                         "script Sample { operation n: lib.Pick(int) -> int; }\n";
    const nmf_source_t instance[] = {SOURCE("main.nmf", exact), SOURCE("defs.nmf", definitions)};
    REQUIRE(nmf_program_analyze(instance, 2, test_libraries(), &program, &diagnostic)
            == NMF_INVALID_SOURCE);
    REQUIRE(!program && diagnostic.detail &&
            strstr(diagnostic.detail, "Source operation 'Pick' cannot be instantiated"));

    const char duplicate[] = "import \"./defs.nmf\" as left;\nimport \"./defs.nmf\" as right;\n"
                             "operation Duplicate {\n"
                             "    (x: left.Code) -> left.Code = x;\n"
                             "    (other: right.Code) -> right.Code = other;\n"
                             "}\n";
    const nmf_source_t aliases[] = {SOURCE("main.nmf", duplicate), SOURCE("defs.nmf", definitions)};
    REQUIRE(nmf_program_analyze(aliases, 2, test_libraries(), &program, &diagnostic)
            == NMF_INVALID_SOURCE);
    REQUIRE(!program && diagnostic.detail && strstr(diagnostic.detail, "module already bound"));

    const char overload[] = "import \"./defs.nmf\" as D;\n"
                            "operation Duplicate {\n"
                            "    (x: D.Code) -> D.Code = x;\n"
                            "    (other: D.Code) -> D.Code = other;\n"
                            "}\n";
    const nmf_source_t same[] = {SOURCE("main.nmf", overload), SOURCE("defs.nmf", definitions)};
    REQUIRE(nmf_program_analyze(same, 2, test_libraries(), &program, &diagnostic) == NMF_INVALID_SOURCE);
    REQUIRE(!program && diagnostic.line == 4 && diagnostic.column == 5 && diagnostic.detail &&
            strstr(diagnostic.detail, "Operation 'Duplicate' declares this overload twice"));

    const char bad_library[] = "operation Bad {\n () -> int = 1;\n () -> int = 2;\n}\n";
    const nmf_source_t imported[] = {SOURCE("main.nmf", entry), SOURCE("defs.nmf", bad_library)};
    REQUIRE(nmf_program_analyze(imported, 2, test_libraries(), &program, &diagnostic)
            == NMF_INVALID_SOURCE);
    REQUIRE(!program && diagnostic.path && strstr(diagnostic.path, "defs.nmf") &&
            diagnostic.line == 3 && diagnostic.column == 2 && diagnostic.detail &&
            strstr(diagnostic.detail, "Operation 'Bad' declares this overload twice"));
    nmf_diagnostic_release(&diagnostic);
}

static void checks_types_and_bounds(void)
{
    rejects("import \"./missing.nmf\" as library;\n", NMF_SOURCE_UNAVAILABLE,
            "source unavailable");
    rejects("import \"./main.nmf\" as again;\nimport \"./main.nmf\" as again;", NMF_INVALID_SOURCE, "duplicate namespace alias");
    rejects("import \"../outside.nmf\" as library;\n", NMF_INVALID_ARGUMENT,
            "inside the entry directory");
    rejects("block Chain(count: int) { generate lanes for i in 0..count { node b: Nop; } }\n"
            "script Invalid = Chain(count: true);",
            NMF_INVALID_SOURCE, "E_FLOW_STATIC 2:24: Parameter 'count' of block 'Chain' must be int");
    /* An overlay may not write a region name like a generated one. */
    rejects("overlay E for script(\"S\") { graph \"routes[0].bridge\" { in A; } }",
            NMF_INVALID_SOURCE, "cannot contain '.', '[' or ']' in an overlay");
    /* An extern array names its object. */
    rejects("extern array Energy = path(\"E\") { column Points: int; }\n"
            "script S { in Hit; out Done;"
            " on Hit as hit { let _ = fetch(Energy[0].Points); emit Done; } }",
            NMF_INVALID_SOURCE, "names its array object as object(");
    rejects("script Invalid {\n"
            " in Work; reg score: int = 0;\n"
            " in Start; in Stop; lifecycle(start: Start, stop: Stop);\n"
            " on Work as work { score = false; }\n"
            "}", NMF_INVALID_SOURCE, "E_FLOW_RTL");
    rejects("script Invalid {\n"
            " in Work; out Done;\n"
            " on Work as work { for i in 0..9000 { emit Done; } }\n"
            "}", NMF_INVALID_SOURCE, "range");
}

static void accepts(const char *text)
{
    const nmf_source_t sources[] = {{"main.nmf", text, strlen(text)}};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_program_analyze(sources, 1, test_libraries(), &program, &diagnostic);
    if (status != NMF_OK) fprintf(stderr, "%s\n", diagnostic.detail ? diagnostic.detail : nmf_status_name(status));
    REQUIRE(status == NMF_OK && program);
    nmf_program_destroy(program);
}

/* Static analysis has declarations but no native catalog. */
static void checks_compact_bindings(void)
{
    accepts("import Logics as L; import operations as O;\n"
            "script S { out Hit; local x: int; local f: bool;\n"
            " node copy: L.Identity(x) as value;\n"
            " node test: L.Test(value < 1);\n"
            " node add: L.Op(value + 1) as sum;\n"
            " node mod: L.Op(O.Modulo(sum, 2)) writes x;\n"
            " node gate: L.\"Binary Switch\"(f);\n"
            " node sw: L.\"Switch On Parameter\"(x, [9,-2]);\n"
            " sw -> {case 9 -> Hit; case -2 -> _; default -> _;} }\n");
    rejects("import Logics as L; script S { node bad: L.Identity(1) as v; }",
            NMF_INVALID_SOURCE, "ambiguous");
    rejects("import Logics as L; script S {local x: int; node bad: L.\"Binary Switch\"(x);}",
            NMF_INVALID_SOURCE, "Conflicting types");
    rejects("import Logics as L; import operations as O;\n"
            "script S {local x: int; node bad: L.Op(O.Modulo(true, x));}",
            NMF_INVALID_SOURCE, "No matching native signature");
}

static void checks_grammar(void)
{
    accepts("");
    accepts("// library with no declarations\n");
    rejects("block Unused { on Missing as h { emit Bad; } } script S {}",
            NMF_INVALID_SOURCE, "Unknown pulse or child 'Missing'");
    rejects("block Unused { in X; on X as h { emit Bad; } }",
            NMF_INVALID_SOURCE, "Unknown pulse or child 'Bad'");
    accepts("block Unused { in X; pulse Mid; out Y; on any(X, Mid) as h { emit Y; } }");
    accepts("const guid = 1; const bytes = 2; const R = { k: guid + bytes, xs: [1, 4 + 5] };"
            "const K: int = R.k + R.xs[1] + [2, 3][0];"
            "script S { local V: int = K; pin P: int from W; wire W: int = R.k; }");
    rejects("const K = {a: 1}.b;", NMF_INVALID_SOURCE, "No record field");
    rejects("const K = {a: 1 / 0};", NMF_INVALID_SOURCE, "E_FLOW_STATIC");
    rejects("const K = [1,2][2];", NMF_INVALID_SOURCE, "outside the constant list");
    accepts("const Offset = 2; @[guid: guid\"4E4D4605-00000001\"] extern type Effect = enum "
            "{ A: 1 + 1, B: Offset + 1 };"
            "@[guid: guid\"4E4D4605-00000002\"] extern type Marks = flags { On: Offset * 2 };");
    rejects("@[guid: guid\"4E4D4605-00000001\"] extern type Effect = enum { A: 2 > 1 };",
            NMF_INVALID_SOURCE, "integer of 32 bits");
    /* A list in commas takes a trailing one. */
    accepts("@[guid: guid\"4E4D4605-00000011\"] extern type E = enum { A: 1, };"
            "@[guid: guid\"4E4D4605-00000012\"] extern type F = flags { A: 1, };"
            "@[guid: guid\"4E4D4605-00000013\"] extern type T = struct { A: int, };");
    rejects_syntax("extern type E = enum { A: 1,, };", "Expected");
    accepts("script S { in A; in B; lifecycle(\"start\": A, stop: B,);"
            "fsm M(\"initial\": Idle,) { state Idle { enter {} exit {} } } }");
    accepts("overlay Edit for script(\"Main\") { ref g: graph = "
            "path({name: \"Tar\" + \"get\", occurrence: 1 - 1}); }");
    rejects_syntax("script S { state A {} }", "inside a state machine");
    rejects_syntax("block B { enter {} }", "inside a state");
    rejects_syntax("block B { exit {} }", "inside a state");
    rejects_syntax("block B { fsm M(initial: A) { in Start; } }", "holds states only");
    rejects_syntax("block B { timer t: never {} }", "timer clock");
    rejects_syntax("const K = f((k): 3);", "a name or a quoted name");
    rejects_syntax("block B { on 1 + 2 as h {} }", "Expected a pulse or event");
    rejects_syntax("block B { on any(X, 1) as h {} }", "Expected a pulse or event");
    rejects_syntax("block B { on A as h { emit 1; } }", "pulse output");
    rejects_syntax("block B { on A as h { after t(); } }", "duration first");
    rejects_syntax("block B { on A as h { after t(1, 2); } }", "parameter name");
    rejects_syntax("block B { on A as h { if {a: 1} {} } }", "parenthesized");
    rejects("script S { in \"\"; }", NMF_INVALID_SOURCE, "slot name cannot be empty");
    rejects("script S { pin \"\": int; }", NMF_INVALID_SOURCE, "slot name cannot be empty");
}

static void checks_connections(void)
{
#define GRAPH(x) "script S { " x " }"
#define BAD(x, why) rejects(GRAPH(x), NMF_INVALID_SOURCE, why)
    accepts(GRAPH("in A; out B; graph N { in Run; out Done; }"
                  "A -> N.in[0]; N.out[\"Done\"] -> B;"));
    accepts(GRAPH("wire W: int = -7 % 3; pin P: int from W;"));
    BAD("target T: int;", "requires an object reference type");
    BAD("target T: Behavior; target U: Behavior;", "only one target");
    BAD("wire X: bool = 1;", "result does not match");
    BAD("wire X: float = 1;", "wire type must be int or bool");
    BAD("wire X: int = 1 / (1 - 1);", "divide by zero");
    BAD("wire Z: int = 0; wire X: int = 8 % Z;", "remainder divisor");
    BAD("wire X: int = -2147483648 % -1;", "remainder quotient");
    BAD("wire X: int = 2147483647 + 1;", "overflow int32");
    BAD("wire X: bool = false && (8 / 0 == 4);", "divide by zero");
    BAD("wire X: int = true ? 1 : false;", "alternatives");
    BAD("wire X: int = 1 ? 2 : 3;", "bool condition");
    BAD("pin X: int from Y; wire Y: int = X;", "cyclic wire dependency");
    BAD("pin X: int from Z; wire Y: int = X + 1; pin Z: int from Y;",
        "cyclic wire dependency");
    BAD("in A; out B; A -> B; A -> B;", "distinct name");
    BAD("pin X: int; pin Y: int; graph G with (Z: X) {pin Z:int from L; local L:int;}", "already has an explicit source");
    BAD("wire A: int = B; wire B: int = A;", "cyclic wire dependency");
    BAD("pin X: int from X;", "self-reference");
    BAD("target Actor: CKBeObject from X; local X: int;", "of a type derived from it");
    BAD("pin X: float; wire W: int = X;", "int or bool data endpoint");
    BAD("local X: str; pin P: int from X;", "of a type derived from it");
    BAD("in A; generate G for i in 0..1 { graph N { in Run; } } A -> G[1].N.in[0];",
        "graph pulse");
    BAD("local B: bool = true; wire X: int = B + B;", "take int");
    BAD("pin X: int; wire W: bool = !X;", "take bool");
    BAD("wire X: int = 1; pin A: bool from X;", "of a type derived from it");
    BAD("in R; R -> R;", "graph pulse");
    BAD("in A; out B; B -> A;", "graph pulse");
    BAD("local A: int; local B: int; A -> B;", "graph pulse");
    BAD("graph N { in Start; } in A; A -> N.in[42];", "out-of-range");
    BAD("node N: Nop { in A; out B; } out C; N.out[1] -> C;", "out-of-range");
    BAD("graph N { in Start; } in A; A -> N.in[0].x;", "structural pulse");
    BAD("pin A: int; wire X: int = 1; A -> X;", "graph pulse");
#undef BAD
#undef GRAPH
}

static void checks_edit_placement(void)
{
#define EDIT(x) "overlay Edit for script(\"Main\") { " x " }"
#define EMPTY(x) EDIT("generate empty for i in 0..0 { " x " }")
#define WRONG(x) rejects(EMPTY(x), NMF_INVALID_SOURCE, "overlay edit level")
    rejects(EDIT("in Run;"), NMF_INVALID_SOURCE, "overlay edit level");
    WRONG("in Run;");
    WRONG("pin X: int;");
    WRONG("reg r: int = 0;");
    WRONG("on A as h {}");
    WRONG("timer t: time {}");
    WRONG("block Unused {}");
    WRONG("extern object O: Entity3D = object(\"O\");");
    WRONG("operation Plus: O.Addition(int, int) -> int;");
    rejects(EDIT("ref g: graph<Missing> = path(\"Target\");"), NMF_INVALID_SOURCE, "cannot assert");
    rejects(EMPTY("ref l: edge<Nop> = edge(A,B,initial_delay:0,current_delay:0);"), NMF_INVALID_SOURCE, "cannot assert");
    rejects(EMPTY("ref n: node = path(\"X\");"), NMF_INVALID_SOURCE, "requires an asserted type");
    rejects(EMPTY("ref p: parameter = parameter(file_id: 3);"), NMF_INVALID_SOURCE, "asserted type");
    rejects(EMPTY("ref o: object = object(file_id: 3);"), NMF_INVALID_SOURCE, "asserted type");
    rejects_syntax("@[base_sha256: 0] " EDIT(""), "base_sha256");
    rejects_syntax("@[base_sha256: none] " EDIT(""), "base_sha256");
    rejects_syntax("@[file_id: 3] " EDIT(""), "cannot have the attribute");
#undef WRONG
#undef EMPTY
#undef EDIT
    rejects("script S { graph A {}\n    delete A;\n}\n", NMF_INVALID_SOURCE,
            "E_FLOW_STATIC 2:5: 'delete' is not allowed in a script body");
    rejects("script S {\n    ref x: node<Nop> = path(\"X\");\n}\n", NMF_INVALID_SOURCE,
            "E_FLOW_STATIC 2:5: 'ref' is not allowed in a script body");
    rejects("overlay Edit for script(\"Main\") { graph New {\n    delete region \"old\";\n} }",
            NMF_INVALID_SOURCE, "E_FLOW_STATIC 2:5: 'delete region' is not allowed in a graph body");
    rejects("script S { generate empty for i in 0..0 {\n    replace old with r {}\n} }",
            NMF_INVALID_SOURCE, "E_FLOW_STATIC 2:5: 'replace' is not allowed in a script body");
    accepts("overlay Edit for script(\"Main\") { generate bank for i in 0..1 {"
            " ref x: graph = path(\"X\"); delete x; delete region \"old\"; } }");

    const nmf_source_t sources[] = {
        SOURCE("main.nmf", "import \"./defs.nmf\" as D; script S {}"),
        SOURCE("defs.nmf", "block Unused { block Nested {\n    ref x: graph = path(\"X\");\n} }")};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t diagnostic = {0};
    REQUIRE(nmf_program_analyze(sources, 2, test_libraries(), &program, &diagnostic)
            == NMF_INVALID_SOURCE);
    REQUIRE(!program && diagnostic.path && strstr(diagnostic.path, "defs.nmf") &&
            diagnostic.line == 2 && diagnostic.column == 5 && diagnostic.detail &&
            strstr(diagnostic.detail, "'ref' is not allowed in a block body"));
    nmf_diagnostic_release(&diagnostic);
}

static void checks_operation_bodies(void)
{
    accepts("operation Measure { (x: int) -> int = x; (x: int) -> bool = x != 0; }\n"
            "operation Keep { (b: bool, x: int) -> int = b ? x : 0; }\n"
            "operation Both { (x: int) -> int = Keep(Measure(x), Measure(x)); }\n"
            "operation Forward { () -> int = Later(); }\n"
            "operation Later { () -> int = 1 / 0; }\n"
            "operation Reuse { (x: int) -> int = Reuse(x != 0); (x: bool) -> int = x ? 1 : 0; }\n"
            "operation Pass { (x: float) -> float = x; }\n"
            "operation Axis { () -> vec3 = vec3(1, -2, 0.5); }\n");
    rejects("operation Wrong { (x: int) -> bool = x; }", NMF_INVALID_SOURCE,
            "Operation result is declared bool but the body is int");
    rejects("operation Wrong { (x: float) -> float = x + x; }", NMF_INVALID_SOURCE,
            "'+' cannot combine float and float");
    rejects("operation Wrong { (v: vec3) -> vec3 = v + v; }", NMF_INVALID_SOURCE,
            "'+' cannot combine vec3 and vec3");
    rejects("operation Choose { () -> int = 0 ? 1 : 2; }", NMF_INVALID_SOURCE,
            "needs a bool condition");
    rejects("operation Choose { () -> int = true ? 1 : false; }", NMF_INVALID_SOURCE,
            "needs two values of one type");
    rejects("operation F { () -> int = r; } script S { reg r: int = 0; }",
            NMF_INVALID_SOURCE, "'r' is not a parameter or definition-site constant");
    rejects("operation F { () -> int = fetch(0); }", NMF_INVALID_SOURCE,
            "'fetch' has no pure computation contract");
    rejects("@[guid: guid\"00000001-00000002\"] extern operation Native { () -> int; }\n"
            "operation F { () -> int = Native(); }", NMF_INVALID_SOURCE,
            "'Native' has no pure computation contract");
    rejects("operation F { (x: int) -> int = x; } operation G { () -> int = F(x: 1); }",
            NMF_INVALID_SOURCE, "arguments are positional");
    rejects("operation F { (x: int) -> int = x; } operation G { () -> int = F(true); }",
            NMF_INVALID_SOURCE, "No overload of 'F' matches");
    const char ambiguous[] =
        "operation F { () -> int = 1; () -> bool = true; }\n"
        "operation Pick { (x: int) -> bool = x != 0; (x: bool) -> bool = x; }\n"
        "operation G { () -> bool = Pick(F()); }";
    rejects(ambiguous, NMF_INVALID_SOURCE, "Ambiguous operation overload after joint inference");
    rejects("operation F { () -> int = true ? 0 : F(); }", NMF_INVALID_SOURCE,
            "Recursive source operation call to 'F'");
    rejects("operation F { () -> int = G(); } operation G { () -> int = F(); }",
            NMF_INVALID_SOURCE, "Recursive source operation call");

    const char entry[] = "import \"./defs.nmf\" as lib;\n"
                         "const Bias = false; const CallerOnly = 2;\n"
                         "operation Top { () -> int = lib.Apply(1); }\n";
    const char good[] = "const Bias = 4;\n"
                        "export operation Apply { (x: int) -> int = x + Bias; }\n";
    const nmf_source_t sources[] = {SOURCE("main.nmf", entry), SOURCE("defs.nmf", good)};
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(sources, 2, test_libraries(), &program, NULL) == NMF_OK);
    nmf_program_destroy(program);
    const char bad[] = "export operation Apply {\n    (x: int) -> int = x + CallerOnly;\n}\n";
    const nmf_source_t unbound[] = {SOURCE("main.nmf", entry), SOURCE("defs.nmf", bad)};
    nmf_diagnostic_t diagnostic = {0};
    REQUIRE(nmf_program_analyze(unbound, 2, test_libraries(), &program, &diagnostic)
            == NMF_INVALID_SOURCE);
    REQUIRE(!program && diagnostic.path && strstr(diagnostic.path, "defs.nmf") &&
            diagnostic.line == 2 && diagnostic.column == 27 && diagnostic.detail &&
            strstr(diagnostic.detail, "'CallerOnly' is not a parameter or definition-site constant"));
    nmf_diagnostic_release(&diagnostic);
}

#define LIFECYCLE " in Start; in Stop; lifecycle(start: Start, stop: Stop);\n"
#define SCRIPT(body) "script Checked {\n" LIFECYCLE body "}"
#define CONFLICT(where, what) "E_FLOW_RTL_CONFLICT " where ": " what " without ordering"

/* Handlers that can meet in a frame and use one resource with a write. */
static void checks_conflicts(void)
{
    const char active_random[] =
        "import operations as O; import Logics as L; script Pull {in Go;local Lo:int=0;local Hi:int=99;"
        "local First:int=-1;local Second:int=-1;wire pick:int=O.Random(Lo,Hi);"
        "node a:L.Identity(pick) writes First;node b:L.Identity(pick) writes Second;";
    char random_fork[600];
    snprintf(random_fork, sizeof(random_fork), "%s Go -> [a,b];}", active_random);
    rejects(random_fork, NMF_INVALID_SOURCE, "random source");
    snprintf(random_fork, sizeof(random_fork), "%s on Go as go {emit a.in[0];emit b.in[0];}}", active_random);
    rejects(random_fork, NMF_INVALID_SOURCE, "random source");
    snprintf(random_fork, sizeof(random_fork), "%s Go -> a -> b;}", active_random);
    accepts(random_fork);
#define ARRAYS(name) "extern array A=object(\"Storage\"){column Points:int;}" \
                     "extern array B=object(\"" name "\"){column Points:int;}"
#define FORK "script S{in Go;graph left{" LIFECYCLE "in Go;" \
             "on Go as put{let _=store(A[0].Points,7);}}" \
             "graph right{" LIFECYCLE "in Go;on Go as get{let _=fetch(B[1].Points);}}" \
             "Go -> [left.in[2],right.in[2]];}"
    rejects(ARRAYS("Storage") FORK, NMF_INVALID_SOURCE, "Pulse conflict");
    accepts(ARRAYS("Other") FORK);
#undef ARRAYS
#undef FORK
    rejects("extern object a:Entity3D=object(\"Ball\");extern object b:Entity3D=object(\"Ball\");"
            "script S{in Go;graph left{" LIFECYCLE "in Go;node move:Translate;"
            "on Go as put{call move(target:a,\"Translate Vector\":vec3(1,0,0));}}"
            "graph right{" LIFECYCLE "in Go;on Go as get{let pos=position(b);}}"
            "Go -> [left.in[2],right.in[2]];}", NMF_INVALID_SOURCE, "access 'Ball'");
#define NATIVE_FORK "Go -> [a.in[0],b.in[0]];}"
    rejects("import Logics as L;script S{in Go;node a:L.Random;@[priority:1] node b:L.Random;"
            NATIVE_FORK, NMF_INVALID_SOURCE, "random source");
    rejects("import Logics as L;script S{in Go;node a:L.\"Send Message\";node b:L.\"Broadcast Message\";"
            NATIVE_FORK, NMF_INVALID_SOURCE, "message queue");
    accepts("import Logics as L;script S{in Go;node a:L.\"Get Cell\";node b:L.\"Get Cell\";"
            NATIVE_FORK);
    rejects("import Logics as L;script S{in Go;node a:L.\"Set Cell\";node b:L.\"Get Cell\";"
            NATIVE_FORK, NMF_INVALID_SOURCE, "array storage");
    accepts("import Sounds as Snd;import physics_RT as P;script S{in Go;"
            "node a:Snd.\"Wave Player\";node b:P.\"Set Physics Hinge\";" NATIVE_FORK);
    rejects("script S{in Go;node a:CustomA {in X;}node b:CustomB {in X;}"
            NATIVE_FORK, NMF_INVALID_SOURCE, "unknown host resource");
    accepts("import Logics as L;script S{in Go;node a:L.Random;node b:L.Random;"
            "Go -> a.in[0];a.out[0] -> b.in[0];}");
#undef NATIVE_FORK
#define LATCH "in Go; node relay:Nop;reg x:int;on Go as start{x=1;emit relay.in[0];}" \
              "on relay.out[0] as resume{let old=x;}"
    rejects(SCRIPT(LATCH), NMF_INVALID_SOURCE, "without ordering");
    accepts(SCRIPT(LATCH "order start < resume;"));
#undef LATCH
    /* A column is one resource whatever the row; reads are shared. */
    rejects("extern array Energy = object(\"Energy\") { column Points: int; column Bonus: int; }\n"
            SCRIPT(" in A; in B; out Done;\n"
                   " on A as first { if let Ok(points) = fetch(Energy[0].Points) { emit Done; } }\n"
                   " on B as second { let _ = store(Energy[1].Points, 5); }\n"),
            NMF_INVALID_SOURCE,
            CONFLICT("6:19", "first and second access array column Energy.Points"));
    accepts("extern array Energy = object(\"Energy\") { column Points: int; column Bonus: int; }\n"
            SCRIPT(" in A; in B; in C; out Done;\n"
                   " on A as first { if let Ok(points) = fetch(Energy[0].Points) { emit Done; } }\n"
                   " on C as again { if let Ok(points) = fetch(Energy[0].Points) { emit Done; } }\n"
                   " on B as second { let _ = store(Energy[0].Bonus, 5); }\n"));
    /* Entities declared apart can be the same saved object. */
    rejects("extern object trap: Entity3D = object(\"Trap_01\");\n"
            "extern object same: Entity3D = object(\"Trap_01\");\n"
            SCRIPT(" in A; in B; node shake: Translate;\n"
                   " on A as look { let position = position(trap); }\n"
                   " on B as move { call shake(target: same, \"Translate Vector\": vec3(0.0, 1.0, 0.0)); }\n"),
            NMF_INVALID_SOURCE, CONFLICT("7:17", "look and move access entity Trap_01"));
    accepts("extern object trap: Entity3D = object(\"Trap_01\");\n"
            "extern object other: Entity3D = object(\"Trap_02\");\n"
            SCRIPT(" in A; in B; in C; node shake: Translate;\n"
                   " on A as look { let position = position(trap); }\n"
                   " on C as peek { let position = position(trap); }\n"
                   " on B as move { call shake(target: other, \"Translate Vector\": vec3(0.0, 1.0, 0.0)); }\n"));
    /* States of one machine are never current together. */
    accepts(SCRIPT(" in A; in B; reg n: int = 0;\n"
                   " fsm Mode(initial: One) {\n"
                   "  state One { on A as a { n = 1; } on B as go { goto Two; } }\n"
                   "  state Two { on A as b { n = 2; } on B as back { goto One; } }\n"
                   " }\n"));
    rejects(SCRIPT(" in A; in B; reg n: int = 0;\n"
                   " fsm Mode(initial: One) { state One { on A as a { n = 1; } on B as b { n = 2; } } }\n"),
            NMF_INVALID_SOURCE, CONFLICT("4:72", "a and b access register n"));
    rejects(SCRIPT(" in A; in B; reg n: int = 0;\n"
                   " fsm Mode(initial: One) { state One { on A as a { n = 1; } } }\n"
                   " fsm Gear(initial: Up) { state Up { on B as b { n = 2; } } }\n"),
            NMF_INVALID_SOURCE, CONFLICT("5:49", "a and b access register n"));
    rejects(SCRIPT(" in A; in B; reg n: int = 0;\n"
                   " on A as top { n = 3; }\n"
                   " fsm Mode(initial: One) { state One { on B as b { let seen = n; } } }\n"),
            NMF_INVALID_SOURCE, CONFLICT("5:62", "top and b access register n"));
    /* A transition runs the exit and enter blocks inside the handler that
     * asked for it; the blocks are not handlers of their own. */
    rejects(SCRIPT(" in A; in B; reg n: int = 0; reg m: int = 0;\n"
                   " on A as top { m = n; }\n"
                   " fsm Mode(initial: One) {\n"
                   "  state One { on B as go { goto Two; } }\n"
                   "  state Two { enter { n = 2; } }\n"
                   " }\n"),
            NMF_INVALID_SOURCE, CONFLICT("7:23", "top and go access register n"));
    rejects(SCRIPT(" in A; in B; reg n: int = 0; reg m: int = 0;\n"
                   " on A as top { m = n; }\n"
                   " fsm Mode(initial: One) {\n"
                   "  state One { exit { n = 1; } on B as go { goto Two; } }\n"
                   "  state Two { }\n"
                   " }\n"),
            NMF_INVALID_SOURCE, CONFLICT("6:22", "top and go access register n"));
    accepts(SCRIPT(" in A; in B; out Done; reg n: int = 0; reg m: int = 0;\n"
                   " on A as top { m = n; }\n"
                   " fsm Mode(initial: One) {\n"
                   "  state One { enter { n = 2; } exit { n = 1; } on B as stay { emit Done; } }\n"
                   " }\n"));
    /* The lifecycle's handlers are barriers. */
    accepts(SCRIPT(" in A; reg n: int = 0;\n"
                   " on lifecycle.start as boot { n = 1; }\n"
                   " on lifecycle.stop as halt { n = 2; }\n"
                   " on A as work { n += 1; }\n"));
    /* What a constant rules out does not count. */
    accepts(SCRIPT(" in A; in B; out Done; reg n: int = 0;\n"
                   " on A as work { n += 1; }\n"
                   " on B as other {\n"
                   "  if (false) { n = 0; }\n"
                   "  case (2) { 1 => { n = 5; } default => { emit Done; } }\n"
                   "  let unread = false && (n > 0);\n"
                   "  let chosen = true ? 1 : n;\n"
                   "  for i in 0..0 { n = 9; }\n"
                   " }\n"));
    rejects(SCRIPT(" in A; in B; out Done; reg n: int = 0;\n"
                   " on A as work { n += 1; }\n"
                   " on B as other {\n"
                   "  case (1) { 1 => { n = 5; } default => { emit Done; } }\n"
                   " }\n"),
            NMF_INVALID_SOURCE, CONFLICT("6:21", "work and other access register n"));
    /* Arming reads the duration; a local the callback uses was read where it
     * was bound; the callback is a handler of its own. */
    rejects(SCRIPT(" in A; in B; out Done; reg wait: time = 10ms;\n"
                   " on A as arm { after later(wait); }\n"
                   " on B as set { wait = 20ms; }\n"
                   " timer later: time { emit Done; }\n"),
            NMF_INVALID_SOURCE, CONFLICT("5:16", "arm and set access register wait"));
    rejects(SCRIPT(" in A; in B; reg n: int = 0; reg m: int = 0;\n"
                   " on A as arm { let saved = n; after later(1, saved: saved); }\n"
                   " on B as set { n = 1; }\n"
                   " timer later(saved: int): frames { m = saved; }\n"),
            NMF_INVALID_SOURCE, CONFLICT("5:16", "arm and set access register n"));
    rejects(SCRIPT(" in A; in B; reg n: int = 0; "
                   " on A as arm { after later(0, sample: n); } on B as set { n = 1; } "
                   " timer later(sample: int): frames {}"),
            NMF_INVALID_SOURCE, "arm and set access register n without ordering");
    /* Different stages already have a barrier. */
    accepts(SCRIPT(" in A; in B; reg m: int = 0;\n"
                   " on A as arm { after later(1); }\n"
                   " on B as set { m = 2; }\n"
                   " timer later: frames { m = 1; }\n"));
    rejects("extern array Energy = object(\"Energy\") { column Points: int; }\n"
            "extern array Alias = object(\"Energy\") { column Points: int; }\n"
            SCRIPT(" in A; in B;\n"
                   " on A as first { let _ = fetch(Energy[0].Points); }\n"
                   " on B as second { let _ = store(Alias[1].Points, 5); }\n"),
            NMF_INVALID_SOURCE, "first and second access array column Energy.Points without ordering");
}

static void checks_resource_aliases(void)
{
    const char text[] =
        "extern array Energy = object(\"Storage\") { column Points: int; }"
        "extern array Alias = object(\"Storage\") { column Points: int; }"
        "extern object trap: Entity3D = object(\"Trap\");"
        "extern object alias: Entity3D = object(\"Trap\");"
        SCRIPT("in Go; out Read; order write_point < inspect; "
               "on lifecycle.start as write_point { let _ = store(Energy[0].Points, 7); "
               "let q = position(trap); } "
               "on Go as inspect { if let Ok(n) = fetch(Alias[0].Points) { "
               "if (n == 7) { emit Read; } } let p = position(alias); }");
    const nmf_source_t source = SOURCE("resources.nmf", text);
    nmf_program_t *program = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    REQUIRE(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    REQUIRE(b && nmf_world_create(b, &world) == NMF_OK &&
            nmf_interpreter_create(b, world, &in) == NMF_OK);
    REQUIRE(nmf_world_array_rows(world, "Alias", 1) == NMF_OK);
    REQUIRE(nmf_world_entity(world, "trap", true, (const float[]){2, 3, 4}) == NMF_OK);
    nmf_visit_result_t got;
    REQUIRE(nmf_interpreter_visit(in, 1 | 4, 1, 0, &got) == NMF_OK && got.pulses == 1 && !got.fault);
    const char *position = strstr(nmf_interpreter_trace(in, NULL), "vec3(2, 3, 4)");
    REQUIRE(position && strstr(position + 1, "vec3(2, 3, 4)"));
    REQUIRE(nmf_world_array_exists(world, "Energy", false) == NMF_OK);
    REQUIRE(nmf_interpreter_visit(in, 4, 2, 0, &got) == NMF_OK && !got.pulses);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    nmf_program_destroy(program);
}

/* The source span of a then precedes later named handlers, but its
 * dispatch is appended after those handlers, parent before child. */
static void continuation_order(void)
{
    static const char text[] = SCRIPT(
        "in Go; in Alt; out Done; node a: Nop; node b: Nop; "
        "on Go as startChain {emit a.in[0] then out[0] {emit b.in[0] then out[0] {emit Done;}}} "
        "on Alt as other {} order startChain < other;");
    const nmf_source_t source = SOURCE("tie.nmf", text);
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    REQUIRE(b && b->dispatch.event_count == 4);
    for (size_t i = 0; i < 4; i++) {
        REQUIRE(b->dispatch.events[i].reaction == i);
        REQUIRE(b->reactions[i].continuation == (i >= 2));
    }
    nmf_program_destroy(program);
}

static void checks_order(void)
{
    continuation_order();
    accepts(SCRIPT("in A; on lifecycle.start as boot {} on A as run {} order boot < run;"));
    rejects(SCRIPT("on lifecycle.start as boot {} on lifecycle.stop as halt {} order boot < halt;"),
            NMF_INVALID_SOURCE, "Lifecycle handlers cannot be ordered");
    rejects(SCRIPT("in Go; node a: Nop; on Go as run {emit a.in[0] then out[0] {}} "
                   "order run < \"run@1\";"), NMF_INVALID_SOURCE, "Unknown handler or timer");
#define PUBLISH "in A; in B; pout x: int writes dst; local dst: int = 0; " \
                "on A as set { update { x = 2; } } on B as readDst { let q = dst; } "
    rejects(SCRIPT(PUBLISH), NMF_INVALID_SOURCE, "set and readDst access local dst without ordering");
    accepts(SCRIPT(PUBLISH "order set < readDst;"));
#undef PUBLISH
#define CHAIN " in A; in B; in C; reg n: int = 0; " \
              "on A as first { n = 1; } on B as middle {} on C as last { let saved = n; } "
    accepts(SCRIPT(CHAIN "order last < middle; order middle < first;"));
    rejects(SCRIPT(CHAIN "order first < middle;"),
            NMF_INVALID_SOURCE, "first and last access register n without ordering");
    rejects(SCRIPT(CHAIN "order last < middle; order middle < first; order first < last;"),
            NMF_INVALID_SOURCE, "Order constraints contain a cycle");
    rejects(SCRIPT(CHAIN "order first < first;"), NMF_INVALID_SOURCE,
            "Order constraints contain a cycle");
    rejects(SCRIPT(CHAIN "order first < missing;"), NMF_INVALID_SOURCE,
            "Unknown handler or timer 'missing' in order");
    rejects(SCRIPT(CHAIN "order first < Mode.Running;"), NMF_INVALID_SOURCE,
            "as name or Machine.State.name");
    rejects(SCRIPT(CHAIN "order first < Mode.Running.work;"), NMF_INVALID_SOURCE,
            "Unknown state 'Mode.Running' in order");
#undef CHAIN
#define TIMERS " in A; in B; reg n: int = 0; " \
               "on A as one { after first(0); } on B as two { after second(0); } " \
               "timer first: frames { n = 1; } timer second: frames { n = 2; } "
    rejects(SCRIPT(TIMERS), NMF_INVALID_SOURCE, "first and second access register n without ordering");
    accepts(SCRIPT(TIMERS "order second < first; order one < second;"));
    rejects(SCRIPT(TIMERS "order second < one;"), NMF_INVALID_SOURCE,
            "cannot reverse the lifecycle, event and timer stages");
#undef TIMERS
    accepts(SCRIPT(" in A; in B; reg n: int = 0; on A as plan { n = 1; } "
                   " fsm Mode(initial: Running) { state Running { "
                   " on B as work { n = 2; } on any(A, B) as more { n = 3; } order more < work; } } "
                   " order plan < Mode.Running.more; "));
    accepts(SCRIPT(" in A; in B; reg n: int = 0; "
                   " on A as sample { let saved = n; } "
                   " fsm Mode(initial: Idle) { state Idle { on B as go { goto Active; } } "
                   " state Active { enter { n = 9; } } } order Mode.Idle.go < sample;"));
    rejects(SCRIPT(" in A; in B; on A as a { after b(0); } on B as b {} timer b: frames {} order b < a;"),
            NMF_INVALID_SOURCE, "both a handler and a timer");
    rejects(SCRIPT(" in A; on A as go {} on lifecycle.start as init {} order go < init;"),
            NMF_INVALID_SOURCE, "cannot reverse the lifecycle, event and timer stages");
}

static void checks_timer_slots(void)
{
    rejects_syntax(SCRIPT("in A; on A as go { after later(0) {} }"), "Expected ';' but found '{'");
    accepts(SCRIPT("in A; on A as go { let timer = true; after late(0 + 2, flag: timer); } "
                   "timer late(flag: bool): frames { if flag { after late(0, flag: false); } }"));
    accepts(SCRIPT("in A; fsm Mode(initial: Idle) { "
                   "state Idle { enter { after wait(0); } timer wait: frames { goto Busy; } } "
                   "state Busy { on A as go { after wait(1ms); } timer wait: time { goto Idle; } } }"));
    rejects(SCRIPT("in A; on A as go { after late(0); }"), NMF_INVALID_SOURCE, "There is no timer 'late'");
    rejects(SCRIPT("in A; timer late: frames {} timer late: wall {}"), NMF_INVALID_SOURCE,
            "Timer 'late' is declared twice");
    rejects(SCRIPT("in A; timer late: global {}"), NMF_INVALID_SOURCE, "A timer clock is");
    rejects(SCRIPT("in A; timer late(v: int, v: int): frames {}"), NMF_INVALID_SOURCE,
            "Timer parameter 'v' is declared twice");
    rejects(SCRIPT("in A; timer late(v: string): frames {}"), NMF_INVALID_SOURCE,
            "A timer parameter must be");
    rejects(SCRIPT("in A; timer late(v: int): frames { v = 3; }"), NMF_INVALID_SOURCE,
            "'v' is not a register that can be assigned");
    rejects(SCRIPT("in A; on A as go { let captured = true; after late(0); } "
                   "timer late: frames { if captured {} }"), NMF_INVALID_SOURCE,
            "'captured' is not a register, local, slot or constant");
    rejects(SCRIPT("in A; on A as go { after late(0); } "
                   "fsm Mode(initial: Idle) { state Idle { timer late: frames {} } }"),
            NMF_INVALID_SOURCE, "There is no timer 'late' in this module");
    rejects(SCRIPT("in A; timer late: frames {} fsm Mode(initial: Idle) { "
                   "state Idle { on A as go { cancel late; } } }"),
            NMF_INVALID_SOURCE, "There is no timer 'late' in this state");
    rejects(SCRIPT("in A; pin n: int = 2; timer late: frames {} on A as go { after late(n); }"),
            NMF_INVALID_SOURCE, "A frame count must be a nonnegative constant int");
    rejects(SCRIPT("in A; timer late: frames {} on A as go { after late(-1); }"),
            NMF_INVALID_SOURCE, "A frame count must be a nonnegative constant int");
    rejects(SCRIPT("in A; timer late: wall {} on A as go { after late(2); }"),
            NMF_INVALID_SOURCE, "takes a time duration");
    rejects(SCRIPT("in A; timer late: frames {} on A as go { after late(); }"),
            NMF_INVALID_SOURCE, "takes the duration first");
    rejects(SCRIPT("in A; timer late(v: int): frames {} on A as go { after late(0); }"),
            NMF_INVALID_SOURCE, "1 named argument");
    rejects(SCRIPT("in A; timer late(v: int): frames {} on A as go { after late(0, 2); }"),
            NMF_INVALID_SOURCE, "A timer argument needs a parameter name");
    rejects(SCRIPT("in A; timer late(v: int): frames {} on A as go { after late(0, x: 2); }"),
            NMF_INVALID_SOURCE, "Unknown timer parameter 'x'");
    rejects(SCRIPT("in A; timer late(v: int, w: int): frames {} on A as go { after late(0, v: 2, v: 3); }"),
            NMF_INVALID_SOURCE, "Timer parameter 'v' supplied twice");
    rejects(SCRIPT("in A; timer late(v: int): frames {} on A as go { after late(0, v: true); }"),
            NMF_INVALID_SOURCE, "takes int, not bool");
    rejects(SCRIPT("in A; timer late: frames {} on lifecycle.stop as stop { after late(0); }"),
            NMF_INVALID_SOURCE, "The stop handler cannot start a timer");
}

static void checks_effects(void)
{
    rejects("script Conflict {\n"
            " in Work; out Done; reg score: int = 0;\n"
            " in Start; in Stop; lifecycle(start: Start, stop: Stop);\n"
            " on Work as work { score += 1; }\n"
            " on change(score) as sample { let snapshot = score; emit Done; }\n"
            "}", NMF_INVALID_SOURCE, "work and sample access register score");
    accepts("script Phases {\n"
            " in Start; in Stop; in Work; reg score: int = 0;\n"
            " lifecycle(start: Start, stop: Stop);\n"
            " on lifecycle.start as boot { after pending(2); }\n"
            " on Work as read { let snapshot = score; }\n"
            " timer pending: frames { score = 3; }\n"
            "}");
    const char valid[] =
        "script Safe {\n"
        " in Work; in Trigger; out Done; reg score: int = 0;\n"
        " in Start; in Stop; lifecycle(start: Start, stop: Stop);\n"
        " on Work as work { score += 1; }\n"
        " on change(score) as sample { emit Done; }\n"
        " on Trigger as notify { if (false) { let unused = score; } emit Done; }\n"
        "}";
    const nmf_source_t sources[] = {SOURCE("main.nmf", valid)};
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(sources, 1, test_libraries(), &program, NULL) == NMF_OK &&
            nmf_program_behavior_count(program) == 1);
    nmf_program_destroy(program);
}

static void checks_overlay_selectors(void)
{
    static const char valid[] =
        "const Id = 2; overlay Edit for script(file_id: Id) {"
        " ref a: node<Nop> = path(file_id: 4294967295); ref b: graph = path(\"Outer\"); }";
    const nmf_source_t source[] = {SOURCE("overlay.nmf", valid)};
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(source, 1, test_libraries(), &program, NULL) == NMF_OK);
    char *text = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &text, NULL) == NMF_OK);
    REQUIRE(strstr(text, "script(file_id: 2)") && strstr(text, "path(file_id: 4294967295)"));
    nmf_free(text);
    nmf_program_destroy(program);

    rejects("overlay Edit for path(\"Main\") {}", NMF_INVALID_SOURCE, "Expected script(");
    rejects("overlay Edit for script(\"Main\") { ref a: graph = file_id(2); }",
            NMF_INVALID_SOURCE, "Expected path(");
    rejects("overlay Edit for script(\"Main\") { ref a: graph = script(file_id: 2); }",
            NMF_INVALID_SOURCE, "Expected path(");
    rejects("overlay Edit for script(file_id: 4294967296) {}", NMF_INVALID_SOURCE,
            "Integer does not fit a 32-bit field");
    rejects("overlay Edit for script(\"Main\") { ref a: graph = path(file_id: 0); }",
            NMF_INVALID_SOURCE, "nonzero unsigned 32-bit");
    rejects("overlay Edit for script(\"Main\\u0000Other\") {}", NMF_INVALID_SOURCE,
            "A static string cannot contain NUL");
    rejects("overlay Edit for script(\"Main\") { ref a: parameter<int> = path(file_id: 4); }",
            NMF_INVALID_SOURCE, "Expected parameter(file_id: N)");
    rejects("overlay Edit for script(\"Main\") { ref a: object<int> = object(file_id: 4); }",
            NMF_INVALID_SOURCE, "requires an object reference type");
}

static void checks_event_pulses(void)
{
#define HEAD "script S { in Start; in Stop; in A; out Done; " \
             "lifecycle(start: Start, stop: Stop); " \
             "graph peer { in In; out Other; pout Data: int; out Ready; } "
    rejects(HEAD "on peer.out[\"Ready\"] as left {} on peer.out[1] as right {} }",
            NMF_INVALID_SOURCE, "Another handler already takes the event");
    rejects(HEAD "fsm F(initial: Active) { state Active { on peer.out[\"Ready\"] as left {} "
                 "on peer.out[1] as right {} } } }",
            NMF_INVALID_SOURCE, "not handled by another handler");
    rejects(HEAD "on any(peer.out[1], peer.out[\"Ready\"]) as both {} }",
            NMF_INVALID_SOURCE, "any takes distinct input pulses");
    rejects(HEAD "on all(peer.out[\"Ready\"], peer.out[1]) as both {} }",
            NMF_INVALID_SOURCE, "all takes distinct input pulses");
    rejects(HEAD "on peer.out[\"Data\"] as bad {} }",
            NMF_INVALID_SOURCE, "out-of-range pulse output");
    rejects(HEAD "on A as bad { emit peer.in[\"Missing\"]; } }",
            NMF_INVALID_SOURCE, "out-of-range pulse input");
    rejects(HEAD "node duplicate: Nop { in Take; out Ready; out Ready; } "
                 "on duplicate.out[\"Ready\"] as bad {} }",
            NMF_INVALID_SOURCE, "out-of-range pulse output");
    rejects(HEAD "in message; on message as bad {} }",
            NMF_INVALID_SOURCE, "'message' is an event keyword here; rename");
    rejects(HEAD "in fall; fsm F(initial: Active) { state Active { on fall as bad {} } } }",
            NMF_INVALID_SOURCE, "'fall' is an event keyword here; rename");
    rejects(HEAD "in rise; on any(A, rise) as bad {} }",
            NMF_INVALID_SOURCE, "'rise' is an event keyword here; rename");
    const char good[] = HEAD "in message; graph sibling { out frame; } "
                              "on message(\"Ping\") as heard {} on sibling.out[\"frame\"] as arrival {} }";
#undef HEAD
    const nmf_source_t source = SOURCE("event-names.nmf", good);
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    nmf_program_destroy(program);
}

static void checks_slot_overrides(void)
{
#define TEMPLATE "block P(n: int) { pin Count: int = n; local First: int = 2; " \
                 "setting Mask: int = 3; local Last: int = 4; } " \
                 "script S { node p: P(n: 1) with { "
    rejects(TEMPLATE "pin Count = 8; pin[0] = 9; } }", NMF_INVALID_SOURCE,
            "Slot 'Count' is overridden twice");
    rejects(TEMPLATE "setting[1] = 9; } }", NMF_INVALID_SOURCE,
            "No data slot in this lane matches the override");
    rejects(TEMPLATE "pin[-1] = 9; } }", NMF_INVALID_SOURCE,
            "override index must be a nonnegative static integer");
    rejects(TEMPLATE "local Last: float = 9; } }", NMF_INVALID_SOURCE,
            "override type differs from slot 'Last'");
    rejects("script S { node n: Nop with { pin[0] = 2; } }", NMF_UNSUPPORTED,
            "requires a host catalog or an extern block declaration");
    rejects("import Logics as Logic; script S { node n: Logic.Counter with { "
            "pin Count = 3; pin[0] = 4; } }", NMF_INVALID_SOURCE, "Slot 'Count' is overridden twice");
    const char declared[] = "import Logics as Logic; script S { "
                            "node n: Logic.Counter with { pin Count: int = 3; } }";
    const nmf_source_t declared_input = SOURCE("declared-with.nmf", declared);
    nmf_program_t *seen = NULL;
    REQUIRE(nmf_program_analyze(&declared_input, 1, test_libraries(), &seen, NULL) == NMF_OK);
    char *declared_text = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(seen), &declared_text, NULL) == NMF_OK);
    REQUIRE(strstr(declared_text, "pin Count: int = 3;") &&
            strstr(declared_text, "pin \"Start Index\": int = 1;"));
    nmf_free(declared_text);
    nmf_program_destroy(seen);
    rejects("block P { local Count: int = 1; }\n"
            "@[guid: guid\"4E4D4601-00000042\", version: 1] block Closed { "
            "node part: P with { local Count = saved_value(file_id: 2); } }",
            NMF_INVALID_SOURCE, "it cannot name a saved object with saved_value(...)");
    const char source[] = TEMPLATE "pin[0]: int = 8; local[1] = 9; setting Mask = 7; } }";
#undef TEMPLATE
    const nmf_source_t input = SOURCE("with.nmf", source);
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(&input, 1, test_libraries(), &program, NULL) == NMF_OK);
    char *expanded = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &expanded, NULL) == NMF_OK);
    REQUIRE(strstr(expanded, "pin Count: int = 8;"));
    REQUIRE(strstr(expanded, "local First: int = 2;\n        setting Mask: int = 7;\n"
                             "        local Last: int = 9;"));
    nmf_free(expanded);
    nmf_program_destroy(program);
}

static void expands_contextual_names(void)
{
    const char text[] =
        "const step: int = 2;\n"
        "block module { in input; out step; }\n"
        "script this {\n"
        "    generate bank for i in step - 2..=step step step { node n: module; }\n"
        "}\n";
    const nmf_source_t source = SOURCE("names.nmf", text);
    nmf_program_t *program = NULL;
    REQUIRE(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    char *expanded = NULL;
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &expanded, NULL) == NMF_OK);
    REQUIRE(strstr(expanded, "script this"));
    REQUIRE(strstr(expanded, "bank[0].n") && strstr(expanded, "bank[2].n"));
    REQUIRE(!strstr(expanded, "bank[1].n"));
    nmf_free(expanded);
    nmf_program_destroy(program);
}

/* Inject a delivery during dispatch. Ordinary scenario input only delivers
 * between accesses, and the libnmo engine delivers at its frame boundary. */
static bool deliver_during_body(nmf_interpreter_t *in, unsigned reaction)
{
    nmf_text_t name = in->b->reactions[reaction].name;
    if (nmf_text_is(name, "first"))
        in->engine = &nmf_model_engine; /* Deliver again only on the first message dispatch. */
    if (nmf_text_is(name, "inject") || nmf_text_is(name, "first"))
        nmf_interpreter_deliver(in, "Ping", NULL);
    return nmf_model_engine.reaction(in, reaction);
}

static void freezes_message_deliveries(bool ordered)
{
#define HANDLERS "script S { in Start; in Stop; in Go; out A; out B;" \
                 "lifecycle(start: Start, stop: Stop); on Go as inject {}" \
                 "on message(\"Ping\") as first { emit A; } on message(\"Ping\") as second { emit B; }"
    const char *text = ordered ? HANDLERS "order inject < first; order first < second; }"
                               : HANDLERS "}";
#undef HANDLERS
    const nmf_source_t source = {"batch.nmf", text, strlen(text)};
    nmf_program_t *program = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    REQUIRE(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    REQUIRE(b && nmf_world_create(b, &world) == NMF_OK &&
            nmf_interpreter_create(b, world, &in) == NMF_OK);
    nmf_engine_t inject = nmf_model_engine;
    inject.reaction = deliver_during_body;
    in->engine = &inject;

    nmf_visit_result_t result;
    REQUIRE(nmf_interpreter_visit(in, 1 | 4, 1, 0, &result) == NMF_OK && !result.pulses);
    REQUIRE(!nmf_interpreter_waiting(in));
    const char expected[] = "message Ping\nemit A\nmessage Ping\nemit B\n";
    for (size_t i = 0; i < 2; i++) {
        nmf_interpreter_clear_trace(in);
        REQUIRE(nmf_interpreter_visit(in, 0, 1, 0, &result) == NMF_OK && result.pulses == 2);
        REQUIRE(!strcmp(nmf_interpreter_trace(in, NULL), expected));
        REQUIRE(nmf_interpreter_waiting(in) == i);
    }
    REQUIRE(nmf_interpreter_visit(in, 0, 1, 0, &result) == NMF_OK && !result.pulses);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    nmf_program_destroy(program);
}

static void check_expanded_source(const char *text, const char *expected)
{
    const nmf_source_t source = {"main.nmf", text, strlen(text)};
    nmf_program_t *program = NULL;
    nmf_ast_t *again = NULL;
    char *printed = NULL;
    size_t size = 0;
    REQUIRE(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    REQUIRE(nmf_ast_print(nmf_program_ast(program), &printed, &size) == NMF_OK);
    REQUIRE(strstr(printed, expected));
    REQUIRE(nmf_ast_parse(printed, size, &again, NULL) == NMF_OK);
    nmf_ast_destroy(again);
    nmf_free(printed);
    nmf_program_destroy(program);
}

static void checks_review_regressions(void)
{
    accepts("object \"a.b\": Entity3D {} object c: Entity3D {parent: &\"a.b\";}");
    rejects("object \"a.b\": Entity3D {} object c: Entity3D {parent: &a.b;}",
            NMF_INVALID_SOURCE, "no declaration of the required kind in this module for 'a'");
#define LIFTED "@[file_id:1, base_sha256:\"" \
               "0000000000000000000000000000000000000000000000000000000000000000\"]" \
               " script Saved { @[file_id:2,region_lift:\"events.v15\"] graph R { in Go; out Done;"
#define ID_PAIR " local y: float = 0.0; graph g { export inout local x: float = 0.0; export local z: float = 0.0; }" \
                " node a: L.Identity(1.0) writes g.x;"
#define RACE " node b: L.Identity(g.x) writes y; Go -> [a, b];"
    rejects("import Logics as L; script S { in Go;" ID_PAIR RACE "}",
            NMF_INVALID_SOURCE, "Pulse conflict");
    rejects("import Logics as L; overlay Edit for script(\"Host\") {graph R { in Go;" ID_PAIR RACE "}}",
            NMF_INVALID_SOURCE, "Pulse conflict");
    rejects("import Logics as L;" LIFTED ID_PAIR RACE "}}", NMF_INVALID_SOURCE, "Pulse conflict");
    accepts("import Logics as L; script S { in Go;" ID_PAIR
            "node b: L.Identity(g.z) writes y; Go -> [a, b]; }");
    accepts("import Logics as L;" LIFTED ID_PAIR
            "node b: L.Identity(g.x) writes y; Go -> a -> b; }}");
    /* A graph an overlay adds is the root of what it instantiates in place:
     * an instance takes the graph's own pulses and positions. */
    accepts("import Logics as L;"
            "inline block Move(read from: float, write to: float, source go, sink done) {"
            " node copy: L.Identity(from) writes to; go -> copy.in[0]; copy.out[0] -> done; }"
            "overlay Edit for script(\"Host\") {graph R { in Go; out Done;"
            " local x: float = 1.0; local y: float = 0.0;"
            " inline move: Move(from: x, to: write y, go: Go, done: Done); }}");
    rejects("inline block Hop(sink next) { node hop: Nop { in In; out Out; } hop.out[0] -> next; }"
            "overlay Edit for script(\"Host\") {graph R { in Go; inline pass: Hop(next: Missing); }}",
            NMF_INVALID_SOURCE, "not declared");
    rejects(LIFTED "frame -> Done; }}", NMF_INVALID_SOURCE, "not declared");
    rejects(LIFTED "Go -> Missing; }}", NMF_INVALID_SOURCE, "not declared");
    accepts(LIFTED "Go -> Done; }}");
#undef RACE
#undef ID_PAIR
#undef LIFTED
#define WRITE_INT "import Logics as L; script S { in Start; in Stop; lifecycle(start: Start, stop: Stop);" \
                  "in Go; local x: int = 0; reg y: int = 0; node a: L.Identity(1) writes x;" \
                  "on Go as handler { emit a.in[0];"
    rejects(WRITE_INT "y = \"x\"; }}", NMF_INVALID_SOURCE, "conflict");
    rejects(WRITE_INT "x += 2; }}", NMF_INVALID_SOURCE, "conflict");
    accepts(WRITE_INT "emit relay.in[0]; } node relay: L.Nop; }");
#undef WRITE_INT
#define BOUND_NODE(slots) \
    "object host: Group { id: 1; name: \"Host\"; scripts: []; members: []; }" \
    "script Compute for &host { in Run; node n: prototype<guid\"6bb8699a-29fb6a4b\"> with {" slots "} }" \
    "document { format:8; engine:318906370; mode:8; max_id:10; product:3; build:33619982;" \
    " compression:[5,2,6,2]; managers:[]; plugins:[]; files:[];" \
    " script_bindings: [{instance:&Compute, symbol:&saved, index:0, id:2, name:\"Compute\"," \
    " settings:{flags:2}, inputs:[{symbol:&entry,index:1,id:3,name:\"Run\",flags:1}]}," \
    " {instance:&Compute.n, symbol:&savedn, index:2, id:4, name:\"n\", settings:{flags:32776, version:65541}}]; }"
    accepts(BOUND_NODE(""));
    rejects(BOUND_NODE("@[raw_name:\"ghost\"] add in fake;"), NMF_INVALID_SOURCE, "with adds none");
    /* A node or a stored slot of a graph is saved under the name it is
     * declared by. Only the stored source of a region says otherwise. */
    rejects("script S { in Go; @[raw_name: \"other\"] node relay: Nop { in In; out Out; } Go -> relay.in[0]; }",
            NMF_INVALID_SOURCE, "Attribute 'raw_name' is not allowed on a node");
    rejects("script S { in Go; @[raw_name: \"other\"] local kept: int = 1; }",
            NMF_INVALID_SOURCE, "Attributes on items are not supported");
    rejects(BOUND_NODE("add pin fake: int;"), NMF_INVALID_SOURCE, "no pin");
    rejects(BOUND_NODE("add pout fake: int;"), NMF_INVALID_SOURCE, "no pin");
#undef BOUND_NODE
    /* A message string does not connect a graph output to a handler. */
    rejects("import Logics as L; script S { in Start; in Stop; out Done; node relay: L.Nop;"
            " lifecycle(start: Start, stop: Stop); on message(\"Done\") as h { emit relay.in[0]; }"
            " relay.out[0] -> Done loops; }",
            NMF_INVALID_SOURCE, "loops marks a loop");
    rejects("import Logics as L; script S { in Start; in Stop; out Done; node relay: L.Nop;"
            " lifecycle(start: Start, stop: Stop); on message(\"Done\") as h { emit relay.in[0]; }"
            " relay.out[0] -> Done delay visits(1) loops as back; }",
            NMF_INVALID_SOURCE, "loops marks a loop");
    /* The authored part of a bound script is printed by the corpus dumper. */
    check_expanded_source(
        "object host: Group { id: 1; name: \"Host\"; scripts: []; members: []; }\n"
        "script Compute for &host { in Run; on Run as hit {} }\n"
        "document { format:8; engine:318906370; mode:8; max_id:10; product:3; build:33619982;"
        " compression:[5,2,6,2]; managers:[]; plugins:[]; files:[];"
        " script_bindings: [{instance:&Compute, symbol:&saved, index:0, id:2, name:\"Compute\","
        " settings:{flags:2}, inputs:[{symbol:&entry,index:1,id:3,name:\"Run\",flags:1}]}]; }",
        "script Compute");
    check_expanded_source(
        "script S { in Go; out Done; node n: Nop;"
        " on Go as flow { emit n.in[0] then out[0] { emit Done; } } }", "on Go as flow");

    /* Expansion must preserve the continuation edge and publication. */
    check_expanded_source("import Logics as L; script S { in Go; out Done; local x: float = 0.0;"
                          "node id: L.Identity(42.0) writes x; node tail: L.Nop;"
                          "Go -> id -> tail -> Done; }", "id.out[0] -> tail.in[0];");
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};

    /* H5: `without in` may only omit trailing pulses, and `without` is rejected on user blocks. */
    rejects("import Logics as L;\n"
            "script S { node c: L.Counter with { without in In; } }\n",
            NMF_INVALID_SOURCE, "without in can only omit trailing pulses");
    rejects("block B { local x: int = 1; }\n"
            "script S { node b: B with { without local x; } }\n",
            NMF_INVALID_SOURCE, "without");

    /* C5: Flow rejects out-of-range selector indices cleanly. */
    rejects("import Logics as L;\n"
            "script S {\n"
            "    in Go; local x: int = 0;\n"
            "    node sel: L.\"Parameter Selector\";\n"
            "    Go -> sel.in[5000];\n"
            "}\n",
            NMF_INVALID_SOURCE, "pulse input");

    /* C4: deep `then` chains (> 512) are rejected cleanly without stack overflow. */
    nmf_buffer_t deep = {0};
    nmf_printf(&deep, "script S { in Go; out Done; on Go as go { emit a.in[0]");
    for (int i = 0; i < 600; i++)
        nmf_printf(&deep, " then out[0] { emit a.in[0]");
    for (int i = 0; i < 600; i++)
        nmf_printf(&deep, " }");
    nmf_printf(&deep, "; } }\n");
    nmf_append(&deep, "", 1);
    REQUIRE(!deep.failed);
    nmf_ast_t *tree = NULL;
    REQUIRE(nmf_ast_parse(deep.data, deep.size - 1, &tree, &d) == NMF_INVALID_SOURCE);
    REQUIRE(!tree);
    nmf_diagnostic_release(&d);
    free(deep.data);

    /* An unbraced statement cannot serve as an output continuation. */
    rejects_syntax("script S {on Go as go {emit relay.in[0] then let x = 1;}}", "Expected 'out'");
    rejects_syntax("script S {on Go as go {emit relay.in[0] then x = 1;}}", "Expected 'out'");
    rejects_syntax("script S {on Go as go {emit relay.in[0] then g.x = 1;}}", "Expected 'out'");
    {
        const char braced_then_let[] =
            "import Logics as L;\n"
            "script S {\n"
            "    in Start; in Stop; in Go; lifecycle(start: Start, stop: Stop);\n"
            "    reg count: int = 0; node relay: L.Nop;\n"
            "    on Go as go { emit relay.in[0] then out[0] { let x = 1; count += x; } }\n"
            "}\n";
        const nmf_source_t ok_src = SOURCE("braced-then-let.nmf", braced_then_let);
        program = NULL;
        REQUIRE(nmf_program_analyze(&ok_src, 1, test_libraries(), &program, &d) == NMF_OK);
        nmf_program_destroy(program);
        nmf_diagnostic_release(&d);
    }

    /* `loops` marks are checked on quoted pulses (both open and cyclic) and
     * inside for, if let, timer, and fsm/state containers. */
    rejects("import Logics as L;\n"
            "script S {\n"
            "    in \"Go Now\"; out \"Done Now\"; node a: L.Nop;\n"
            "    \"Go Now\" -> a.in[0];\n"
            "    a.out[0] -> \"Done Now\" loops;\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done Now' starts leads back here");
    rejects("import Logics as L;\n"
            "script S {\n"
            "    in \"Go Now\"; out \"Done Now\"; node a: L.Nop;\n"
            "    \"Go Now\" -> a.in[0];\n"
            "    a.out[0] -> \"Done Now\" loops as e;\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done Now' starts leads back here");
    {
        const char *const valid_quoted_loops[] = {
            "import Logics as L;\n"
            "script S {\n"
            "    in \"Go Now\"; pulse \"Loop Back\"; node a: L.Nop;\n"
            "    \"Go Now\" -> \"Loop Back\";\n"
            "    \"Loop Back\" -> a.in[0];\n"
            "    a.out[0] -> \"Loop Back\" loops as e;\n"
            "}\n",
            "import Logics as L;\n"
            "script S {\n"
            "    in \"Go Now\";\n"
            "    graph g {\n"
            "        in \"Loop In\"; out \"Loop Out\"; node a: L.Nop;\n"
            "        \"Loop In\" -> a.in[0];\n"
            "        a.out[0] -> \"Loop Out\" loops;\n"
            "    }\n"
            "    \"Go Now\" -> g.in[\"Loop In\"];\n"
            "    g.out[\"Loop Out\"] -> g.in[\"Loop In\"];\n"
            "}\n",
        };
        for (size_t i = 0; i < sizeof(valid_quoted_loops) / sizeof(*valid_quoted_loops); i++) {
            const nmf_source_t loop_src = {"quoted-loop.nmf", valid_quoted_loops[i],
                                           strlen(valid_quoted_loops[i])};
            program = NULL;
            REQUIRE(nmf_program_analyze(&loop_src, 1, test_libraries(), &program, &d) == NMF_OK);
            nmf_program_destroy(program);
            nmf_diagnostic_release(&d);
        }
    }
    /* Anchored scripts run nmf_static_loops directly on un-elaborated ASTs
     * where quoted pulses are NMF_VALUE_STRING expressions. */
    rejects("@[file_id: 1, base_sha256: \""
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"]\n"
            "script S {\n"
            "    @[file_id: 2] in \"Go Now\";\n"
            "    @[file_id: 3] out \"Done Now\";\n"
            "    @[file_id: 4] node a: Nop;\n"
            "    @[file_id: 5] link e = \"Go Now\" -> \"Done Now\" "
            "{ current_delay: 0, initial_delay: 0, loops: true };\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done Now' starts leads back here");
    {
        const char anchored_quoted_loop[] =
            "@[file_id: 1, base_sha256: \""
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"]\n"
            "script S {\n"
            "    @[file_id: 2] in \"Go Now\";\n"
            "    @[file_id: 3] graph g {\n"
            "        @[file_id: 4] in \"Loop In\";\n"
            "        @[file_id: 5] out \"Loop Out\";\n"
            "        @[file_id: 6] link l1 = \"Loop In\" -> \"Loop Out\" "
            "{ current_delay: 0, initial_delay: 0, loops: true };\n"
            "    }\n"
            "    @[file_id: 7] link l2 = \"Go Now\" -> g.in[\"Loop In\"] { current_delay: 0, initial_delay: 0 };\n"
            "    @[file_id: 8] link l3 = g.out[\"Loop Out\"] -> g.in[\"Loop In\"] { current_delay: 0, initial_delay: 0 };\n"
            "}\n";
        const nmf_source_t anchored_src = SOURCE("anchored-quoted-loop.nmf", anchored_quoted_loop);
        program = NULL;
        REQUIRE(nmf_program_analyze(&anchored_src, 1, test_libraries(), &program, &d) == NMF_OK);
        nmf_program_destroy(program);
        nmf_diagnostic_release(&d);
    }
    rejects("script S {\n"
            "    in Go; out Done;\n"
            "    on Go as go { for i in 0..1 { emit Done loops; } }\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done' starts leads back here");
    rejects("script S {\n"
            "    in Go; out Done;\n"
            "    timer tick: frames { emit Done loops; }\n"
            "    on Go as go { after tick(1); }\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done' starts leads back here");
    rejects("script S {\n"
            "    in Go; out Done;\n"
            "    fsm m(initial: idle) {\n"
            "        state idle { enter { emit Done loops; } }\n"
            "    }\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done' starts leads back here");
    rejects("script S {\n"
            "    extern array A = object(\"Data\") { column v: int; }\n"
            "    in Go; out Done;\n"
            "    on Go as go { if let Ok(_) = fetch(A[0].v) { emit Done loops; } }\n"
            "}\n",
            NMF_INVALID_SOURCE, "loops marks a loop, but nothing 'Done' starts leads back here");

    rejects_syntax("script S { in Go; out Done; on (Go) { emit Done; } }", "Expected an event after");
#define SIBLING "import Logics as L; script S { in Go; local x:float=0.0; local y:float=0.0;" \
                "node first:L.Nop; node id:L.Identity(1.0) writes x; node id2:L.Identity(x) writes y;" \
                "Go -> first.in[0];"
    rejects(SIBLING "first.out[0] -> [id, id2]; }", NMF_INVALID_SOURCE, "Pulse conflict");
    accepts(SIBLING "first.out[0] -> id -> id2; }");
#undef SIBLING

    /* 3B: `add` is required for dynamic slots in `with` and rejected on user
     * blocks or existing prototype slots; `@[raw_name]` renames slots. */
    rejects("block B { local x: int = 1; }\n"
            "script S { node b: B with { add local y: int = 2; } }\n",
            NMF_INVALID_SOURCE, "add applies only to native nodes");
    rejects("import Logics as L;\n"
            "script S {\n"
            "    node sel: L.\"Parameter Selector\" with { pin \"pIn 2\": float = 1.0; }\n"
            "}\n",
            NMF_INVALID_SOURCE, "write 'add ...' to add a slot");
    rejects("import Logics as L;\n"
            "script S {\n"
            "    node sel: L.\"Parameter Selector\" with { add pin \"pIn 0\": float = 1.0; }\n"
            "}\n",
            NMF_INVALID_SOURCE, "already a slot of the block; leave out add to override it");
    rejects("import Logics as L;\n"
            "script S {\n"
            "    node sel: L.\"Parameter Selector\" with {\n"
            "        add in \"In 2\";\n"
            "        @[raw_name: \"Alias\"] in \"In 2\";\n"
            "    }\n"
            "}\n",
            NMF_INVALID_SOURCE, "Pulse 'In 2' is given a saved name twice");
    {
        const char explicit_add_and_raw[] =
            "import Logics as L;\n"
            "script S {\n"
            "    in Go; local out_val: float = 0.0;\n"
            "    node sel: L.\"Parameter Selector\" with {\n"
            "        @[raw_name: \"Saved 0\"] pin \"pIn 0\": float = 1.0;\n"
            "        @[raw_name: \"\"] pin[1]: float = 1.5;\n"
            "        add in \"In 2\";\n"
            "        add pin \"pIn 2\": float = 2.0;\n"
            "        @[raw_name: \"pIn 2\"] add pin pIn2_2: float = 3.0;\n"
            "        @[raw_name: \"Picked\"] pout Selected: float writes out_val;\n"
            "    }\n"
            "    Go -> sel.in[2];\n"
            "}\n";
        const nmf_source_t ok_add = SOURCE("with-add-raw.nmf", explicit_add_and_raw);
        program = NULL;
        nmf_status_t add_rc = nmf_program_analyze(&ok_add, 1, test_libraries(), &program, &d);
        if (add_rc != NMF_OK)
            fprintf(stderr, "explicit_add_and_raw failed (%d): %s\n", add_rc, d.detail ? d.detail : "");
        REQUIRE(add_rc == NMF_OK);
        nmf_program_destroy(program);
        nmf_diagnostic_release(&d);
    }
}

int main(int argc, char **argv)
{
    REQUIRE(argc == 2);
    if (!strcmp(argv[1], "syntax"))
        parses_and_formats();
    else if (!strcmp(argv[1], "expansion")) {
        expands_sibling_scopes();
        expands_imported_templates();
        expands_behavior_instances();
        behaves_beside_structure();
        checks_event_pulses();
        checks_slot_overrides();
        checks_overlay_selectors();
        checks_grammar();
        checks_connections();
        expands_contextual_names();
        checks_review_regressions();
    } else if (!strcmp(argv[1], "placement"))
        checks_edit_placement();
    else if (!strcmp(argv[1], "types"))
        checks_types_and_bounds();
    else if (!strcmp(argv[1], "operations")) {
        checks_operation_declarations();
        checks_operation_bodies();
        checks_compact_bindings();
    } else if (!strcmp(argv[1], "effects"))
        checks_effects();
    else if (!strcmp(argv[1], "conflicts")) {
        checks_conflicts();
        checks_resource_aliases();
    } else if (!strcmp(argv[1], "order"))
        checks_order();
    else if (!strcmp(argv[1], "timers"))
        checks_timer_slots();
    else if (!strcmp(argv[1], "batch")) {
        freezes_message_deliveries(false);
        freezes_message_deliveries(true);
    } else
        REQUIRE(0);
    return EXIT_SUCCESS;
}
