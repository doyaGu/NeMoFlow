#include "nemoflow/core.h"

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
    nemoflow_diagnostic_t diagnostic;
    nemoflow_status_t status = nemoflow_format(text, strlen(text), &out, &size, &diagnostic);
    if (status != NEMOFLOW_INVALID_SOURCE || !strstr(diagnostic.detail, message))
        fprintf(stderr, "status %d, diagnostic %s\n", (int)status, diagnostic.detail);
    REQUIRE(status == NEMOFLOW_INVALID_SOURCE && !out && size == 0);
    REQUIRE(strstr(diagnostic.detail, message));
}

static void parses_and_formats(void)
{
    const char source[] = "complete script Plain on none { in Run: pulse; out Done: pulse; }";
    char *first = NULL, *second = NULL;
    size_t first_size = 0, second_size = 0;
    nemoflow_diagnostic_t diagnostic;
    REQUIRE(nemoflow_format(source, sizeof(source) - 1, &first, &first_size, &diagnostic)
            == NEMOFLOW_OK);
    REQUIRE(nemoflow_format(first, first_size, &second, &second_size, NULL) == NEMOFLOW_OK);
    REQUIRE(first_size == second_size && !memcmp(first, second, first_size));
    nemoflow_text_free(second);
    nemoflow_text_free(first);

    const char broken[] = "// header\n/* still open";
    REQUIRE(nemoflow_format(broken, sizeof(broken) - 1, &first, &first_size, &diagnostic)
            == NEMOFLOW_INVALID_SOURCE);
    REQUIRE(!first && first_size == 0 && diagnostic.line == 2 && diagnostic.column == 1);
    REQUIRE(strstr(diagnostic.detail, "E_FLOW_SYNTAX 2:1: Unterminated comment"));

    const char overlay[] =
        "overlay Probe on script(\"Script\") { ref src:node<Nop>=path(\"Source\");"
        " ref dst: graph = path(\"Target\");"
        " graph bridge { node relay: Nop exact { in Activate: pulse; } } }";
    REQUIRE(nemoflow_format(overlay, sizeof(overlay) - 1, &first, &first_size, &diagnostic)
            == NEMOFLOW_OK);
    REQUIRE(strstr(first, "ref src: node<Nop> = path(\"Source\");"));
    REQUIRE(strstr(first, "ref dst: graph = path(\"Target\");"));
    REQUIRE(strstr(first, "node relay: Nop exact {"));
    REQUIRE(nemoflow_format(first, first_size, &second, &second_size, NULL) == NEMOFLOW_OK);
    REQUIRE(first_size == second_size && !memcmp(first, second, first_size));
    nemoflow_text_free(second);
    nemoflow_text_free(first);

    rejects_syntax("overlay Probe on script(\"Script\") { ref node<Nop> src = path(\"Source\"); }",
                   "ref name: kind = selector;");
    rejects_syntax("overlay Probe on script(\"Script\") { ref src: Nop = path(\"Source\"); }",
                   "Expected node, graph, link, parameter or object but found 'Nop'");
    rejects_syntax("overlay Probe on script(\"Script\") {"
                   " graph bridge { node relay: Nop { in Activate: pulse; } } }",
                   "node name: Prototype exact { ... }");
    rejects_syntax("module Trap(self: Entity3D) { }", "'self' is a reserved word");
    rejects_syntax("complete script Plain on none { in self: pulse; }", "'self' is a reserved word");
    rejects_syntax("complete script Plain on none { in Run: pulse }", "Expected ';' but found '}'");
    rejects_syntax("complete script Plain none { }", "Expected 'on' but found 'none'");
}

static void expands_imported_templates(void)
{
    char entry[] =
        "import \"lib/wrapper.nmf\" as modules;\n"
        "complete script Example on none = modules.Wrap();\n";
    char wrapper[] =
        "import \"../worker parts.nmf\" as parts;\n"
        "module Wrap() {\n"
        "    generate bank for i in 0..2 { node worker: parts.Worker(); }\n"
        "    node external: virtools.\"Wait Message\";\n"
        "}\n";
    char worker[] =
        "module Worker() {\n"
        "    in Start: pulse; in Stop: pulse; in Run: pulse; out Done: pulse;\n"
        "    reg score: int = 0; lifecycle { start: Start; stop: Stop; }\n"
        "    on run(Run) { score += 1; emit Done; }\n"
        "}\n";
    const nemoflow_source_t sources[] = {
        SOURCE("example/main.nmf", entry),
        SOURCE("example/lib/wrapper.nmf", wrapper),
        SOURCE("example/worker parts.nmf", worker),
    };
    nemoflow_program_t *program = NULL;
    nemoflow_diagnostic_t diagnostic;
    nemoflow_status_t status = nemoflow_analyze(sources, 3, &program, &diagnostic);
    if (status != NEMOFLOW_OK)
        fprintf(stderr, "%s\n", diagnostic.detail);
    REQUIRE(status == NEMOFLOW_OK && program);
    /* The owned IR and syntax must outlive the input buffers. */
    memset(entry, 0, sizeof(entry));
    memset(wrapper, 0, sizeof(wrapper));
    memset(worker, 0, sizeof(worker));
    REQUIRE(nemoflow_program_behavior_count(program) == 2);
    nemoflow_behavior_info_t first, second;
    REQUIRE(nemoflow_program_behavior(program, 0, &first));
    REQUIRE(nemoflow_program_behavior(program, 1, &second));
    REQUIRE(!nemoflow_program_behavior(program, 2, &second));
    REQUIRE(!strcmp(first.name, "bank[0].worker"));
    REQUIRE(!strcmp(second.name, "bank[1].worker"));
    REQUIRE(first.inputs == 3 && first.outputs == 1 && first.registers == 1 &&
            first.handlers == 1 && first.statements == 2);
    char *expanded = NULL;
    REQUIRE(nemoflow_program_print(program, &expanded, NULL) == NEMOFLOW_OK);
    REQUIRE(strstr(expanded, "bank[1].worker"));
    REQUIRE(strstr(expanded, "virtools.\"Wait Message\""));
    REQUIRE(!strstr(expanded, "generate") && !strstr(expanded, "import "));
    nemoflow_text_free(expanded);
    nemoflow_program_destroy(program);
}

static void rejects(const char *text, nemoflow_status_t expected, const char *message)
{
    const nemoflow_source_t sources[] = {{"main.nmf", text, strlen(text)}};
    nemoflow_program_t *program = NULL;
    nemoflow_diagnostic_t diagnostic;
    nemoflow_status_t status = nemoflow_analyze(sources, 1, &program, &diagnostic);
    if (status != expected || !strstr(diagnostic.detail, message))
        fprintf(stderr, "status %d, diagnostic %s\n", (int)status, diagnostic.detail);
    REQUIRE(status == expected && diagnostic.status == status && !program);
    REQUIRE(strstr(diagnostic.detail, message));
}

static void checks_types_and_bounds(void)
{
    rejects("import \"missing.nmf\" as library;\n", NEMOFLOW_SOURCE_UNAVAILABLE,
            "source unavailable");
    rejects("import \"main.nmf\" as again;\n", NEMOFLOW_INVALID_SOURCE, "cyclic import");
    rejects("import \"../outside.nmf\" as library;\n", NEMOFLOW_INVALID_ARGUMENT,
            "inside the entry directory");
    rejects("module Chain(count: int) { generate lanes for i in 0..count { node b: Nop; } }\n"
            "complete script Invalid on none = Chain(count: true);",
            NEMOFLOW_INVALID_SOURCE, "E_FLOW_STATIC 2:41: Parameter 'count' of module 'Chain' must be int");
    rejects("complete script Invalid on none {\n"
            " in Work: pulse; reg score: int = 0;\n"
            " in Start: pulse; in Stop: pulse; lifecycle { start: Start; stop: Stop; }\n"
            " on work(Work) { score = false; }\n"
            "}", NEMOFLOW_INVALID_SOURCE, "E_FLOW_RTL");
    rejects("complete script Invalid on none {\n"
            " in Work: pulse; out Done: pulse;\n"
            " on work(Work) { for i in 0..1000 { emit Done; } }\n"
            "}", NEMOFLOW_INVALID_SOURCE, "range");
}

static void checks_effects(void)
{
    rejects("complete script Conflict on none {\n"
            " in Work: pulse; out Done: pulse; reg score: int = 0;\n"
            " in Start: pulse; in Stop: pulse; lifecycle { start: Start; stop: Stop; }\n"
            " on work(Work) { score += 1; }\n"
            " on sample(change(score)) { let snapshot = score; emit Done; }\n"
            "}", NEMOFLOW_INVALID_SOURCE, "work and sample access register score");
    rejects("complete script Conflict on none {\n"
            " in Start: pulse; in Stop: pulse; in Work: pulse; reg score: int = 0;\n"
            " lifecycle { start: Start; stop: Stop; }\n"
            " on boot(lifecycle.start) { after pending(frames(2)) { score = 3; } }\n"
            " on read(Work) { let snapshot = score; }\n"
            "}", NEMOFLOW_INVALID_SOURCE, "read and pending access register score");
    const char valid[] =
        "complete script Safe on none {\n"
        " in Work: pulse; in Trigger: pulse; out Done: pulse; reg score: int = 0;\n"
        " in Start: pulse; in Stop: pulse; lifecycle { start: Start; stop: Stop; }\n"
        " on work(Work) { score += 1; }\n"
        " on sample(change(score)) { emit Done; }\n"
        " on notify(Trigger) { if (false) { let unused = score; } emit Done; }\n"
        "}";
    const nemoflow_source_t sources[] = {SOURCE("main.nmf", valid)};
    nemoflow_program_t *program = NULL;
    nemoflow_diagnostic_t diagnostic;
    nemoflow_status_t status = nemoflow_analyze(sources, 1, &program, &diagnostic);
    if (status != NEMOFLOW_OK)
        fprintf(stderr, "%s\n", diagnostic.detail);
    REQUIRE(status == NEMOFLOW_OK && nemoflow_program_behavior_count(program) == 1);
    nemoflow_program_destroy(program);
}

int main(int argc, char **argv)
{
    REQUIRE(argc == 2);
    if (!strcmp(argv[1], "syntax"))
        parses_and_formats();
    else if (!strcmp(argv[1], "expansion"))
        expands_imported_templates();
    else if (!strcmp(argv[1], "types"))
        checks_types_and_bounds();
    else if (!strcmp(argv[1], "effects"))
        checks_effects();
    else
        REQUIRE(0);
    return EXIT_SUCCESS;
}
