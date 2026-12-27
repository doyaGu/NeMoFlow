/* Exercise the public syntax API without a catalog, base file or sidecar.
 * Check a detailed tree independently of the stable corpus digest. */
#define SHA "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\""
#define SAVED "@[file_id: 1, base_sha256: " SHA "] "
#define SCRIPT SAVED "script Saved on none {\n"
#define EVENTS SAVED "@[control_lift: \"events.v15\"] script Saved on none {\n"
#define GUID "guid\"12345678-87654321\""
#define BODY "script Test on none {\n"
#define EDIT "overlay Edit on script(\"Host\") {\n"

static char *detailed_tree(const nmf_ast_t *tree)
{
    yyjson_mut_doc *doc = tree ? tree_dump_mode(tree, true) : NULL;
    char *json = doc ? yyjson_mut_write(doc, 0, NULL) : NULL;
    yyjson_mut_doc_free(doc);
    return json;
}

static bool roundtrip_source(const char *source)
{
    nmf_ast_t *tree = NULL, *back = NULL;
    nmf_diagnostic_t d = {0};
    char *first = NULL, *second = NULL;
    size_t n = 0, m = 0;
    bool parsed = nmf_ast_parse(source, strlen(source), &tree, &d) == NMF_OK &&
                  nmf_ast_print(tree, &first, &n) == NMF_OK &&
                  nmf_ast_parse(first, n, &back, &d) == NMF_OK &&
                  nmf_ast_print(back, &second, &m) == NMF_OK;
    char *a = detailed_tree(tree), *b = detailed_tree(back);
    bool ok = parsed && n == m && !memcmp(first, second, n) && a && b && !strcmp(a, b);
    if (!ok)
        fprintf(stderr, "Tree or format mismatch: %s\n%s\nPrinted:\n%s\n",
                d.detail ? d.detail : "", source, first ? first : "(none)");
    free(a);
    free(b);
    nmf_free(first);
    nmf_free(second);
    nmf_ast_destroy(tree);
    nmf_ast_destroy(back);
    nmf_diagnostic_release(&d);
    return ok;
}

/* The vertical tab marks the first byte of the offending token. */
static bool diagnosis(const char *marked, const char *reason)
{
    const char *mark = strchr(marked, '\v');
    if (!mark)
        return false;
    char *source = malloc(strlen(marked));
    if (!source)
        return false;
    size_t line = 1, column = 1;
    for (const char *p = marked; p < mark; ++p) {
        if (*p == '\n') {
            ++line;
            column = 1;
        } else
            ++column;
    }
    memcpy(source, marked, (size_t)(mark - marked));
    strcpy(source + (mark - marked), mark + 1);
    nmf_ast_t *tree = NULL;
    nmf_diagnostic_t d = {0};
    char *out = NULL;
    bool ok = true;
    for (int format = 0; format < 2; ++format) {
        nmf_status_t st = format ? nmf_ast_format(source, strlen(source), &out, NULL, &d)
                                 : nmf_ast_parse(source, strlen(source), &tree, &d);
        if (st != NMF_INVALID_SOURCE || tree || out || d.line != line || d.column != column ||
            !d.detail || !strstr(d.detail, "E_FLOW_SYNTAX") || !strstr(d.detail, reason)) {
            fprintf(stderr, "Expected '%s' at %zu:%zu, got %s\n%s\n", reason, line, column,
                    d.detail ? d.detail : "(no diagnostic)", source);
            ok = false;
            break;
        }
    }
    nmf_free(out);
    nmf_ast_destroy(tree);
    nmf_diagnostic_release(&d);
    free(source);
    return ok;
}

static int grammar_cases(const char *suite)
{
    static const char *const operands[] = {
        "0", "-0", "1.25", "-3", "0xffffffff", "1e-6s", "-0.0", "true", "none", "\"key\"",
        "bytes\"01ff\"", "guid\"12345678-87654321\"", "[1,2]", "{k: 1}", "a", "a.b", "a.\"out\"[0]",
        "x ? y : z", "x + y * z", "!x", "-x", "a[0].out[1]", "(\"value\").field", "step", "default",
        "let[0]", "default + 1", "default[1]", "default()", "a.f(1).x", "a.x.f(1)[0]", "a.out[0].pin[1]"
    };
    static const char *const forms[] = {
        "const a = -(%s);", "const a = (%s).x;", "const a = (%s).in[0];",
        "const a = (%s)[1];", "const a = (%s) ? 1 : 2;", "const a = f(target:(%s),);",
        BODY "on run(frame) {if (%s) {} }}", BODY "on run(frame) {case x {(%s):{}}}}",
        EDIT "graph G {wire value:int=(%s) + 2;}}", SCRIPT "raw self={field:(%s)};}",
    };
    static const struct { const char *scope, *source; } valid[] = {
        {"standalone", "import \"lib.nmf\" as L; import Catalog as C;\n"
         "@[guid: " GUID "] extern type T = struct {a: int, b: L.\"A B\"};\n"
         "extern type Bits = flags {\"\":0, One:1, Two:1+1}; extern type Kind = enum {A:1};\n"
         "extern operation Add { ()->int; (int)->int; (int,int)->int; }\n"
         "operation Calc { (x:int,y:int,)->int = x%y; ()->bool = true; }\n"
         "extern behavior Relay {in \"\"; out Done; pin x: int;}\n"
         "behavior Worker(n:int=2) {generate bank for i in 0..n step 1 {node a:L.X(k:i);}}\n"
         "script Main on none = Worker(n:4);"},
        {"standalone", BODY
         "in Start; in Stop; out Done; pulse tick; reg n: int = 0; lifecycle(stop:Stop,start:Start,);\n"
         "on begin(lifecycle.start) {after t(2, value:1,);}\n"
         "timer t(value:int,):frames {n += value; emit tick;} timer w():wall {} timer u:time {}\n"
         "on go(any(Start,tick)) { if let Ok(v) = read(A[0].value) { n %= v; }"
         " else if let Err(_) = read(A[1].value) {return;} else {cancel t;} }\n"
         "on both(all(Start,Stop)) {update {n *= 2;} for i in 4..=0 step -1 {n -= i;}}\n"
         "on edge(rise(n>1)){} on other(fall(n>1)){} on delta(change(n)){}\n"
         "on receive(message(\"Ready\",target:self)) {case n {1,2:{emit Done;} default:{return;}}}\n"
         "fsm Mode(initial:A){state A {enter {} on next(frame){goto B;} exit {}} state B {}}\n"
         "order Mode.A.next < begin; }"},
        {"standalone", BODY "in \"in\"; in B; lifecycle(start:\"in\",stop:B); reg \"bank[0].r\":int;"
         "timer \"bank[0].t\":frames {\"bank[0].r\"=1;} on \"bank[0].h\"(lifecycle.start){"
         "after \"bank[0].t\"(1); cancel \"bank[0].t\";} fsm \"bank[0].F\"(initial:\"idle 0\"){"
         "state \"idle 0\" {on \"do it\"(frame){goto \"idle 0\";}}}"
         "order \"bank[0].h\" < \"bank[0].F\".\"idle 0\".\"do it\";}"},
        {"standalone", BODY "const a = (\"literal\").field; const b = \"literal\".field;\n"
         "const c = (\"x\").pin[0]; const d = -(1).x; const e = -(-0);\n"
         "const f = a ? b ? c : d : e || a && b; const g = (a.b)[0].out[1].x; }"},
        {"standalone", "script \"in\" on none {} document { objects: [&\"in\"]; }"},
        {"standalone", "document { objects: [&\"a.b\", &a.b, &\"a.b\".\"c.d\".in[\"x.y\"]]; }"},
        {"standalone", BODY "in \"any\"; on single(\"any\"){} on pair(\"any\"(Go,More)){} "
         "on note(\"message\"(\"Go\")){} on edge(\"rise\"(true)){} "
         "on ready(\"lifecycle\".\"start\"){} }"},
        {"managed", "overlay O on \"document\".x {} overlay P on \"manager\".x {}"},
        {"standalone", BODY "in \"self\"; out \"_\"; on h(\"self\"){ emit \"_\"; }}"},
        {"standalone", BODY "node x: \"Stop & Go\" { in \"\"; pin \"\": int; out Y; }\n"
         "on run(x.out[0]) {if ({v:true}).v {emit x.in[0];} case (default) {1:{return;}}} }"},
        {"standalone", BODY "on e(change(((x)) /* end */)) {} on m(message(\"ok\",)) {}"
         " on j(any((A), B /* last */)) {} on d(all(A,B)) {}"
         " on q(frame) {let _ = any(1,); after wait(1s,);}}"},
        {"standalone", "extern class A: Entity3D {local_position:vec3;}\n"
         "object x:A {local_position:vec3(-2,0,3);name:\"中文\";} document {objects:[&x];}\n"
         "script Main on x {} overlay Change on object(\"中文\"){set rows[0][2]=object(\"x\");}"},
        {"managed", "@[base_sha256:" SHA "] " EDIT
         "ref a:node<prototype<" GUID ">>=path(\"a\"); ref b:graph=path(file_id:2);\n"
         "ref p:parameter<int>=saved_value(file_id:3); ref o:object<Entity3D>=object(file_id:4);\n"
         "ref old:link=edge(a.out[0],b.in[0]); delete old; delete region \"old.region\";\n"
         "replace old with updateOld {emit b.in[0];}\n"
         "@[layout:{x:3,y:4}] graph G {in Go;out Done;pin v:int;pout result:int;\n"
         "@[priority:-1] node relay:prototype<" GUID "> with {pin [0]=1; local x:int=2;}\n"
         "operation op:Add(int,int)->int; expose op.pin[0] as pin Input; expose op.pout[0] as pout Output;\n"
         "wire w:bool = v>0 && v%2==1 || v<0; pulse t; link edge1=Go->t {current_delay:-2,initial_delay:1};"
         "on fire(t){result=w?1:0; emit Done;}} link a.out[0]->G.in[0];}"},
        {"managed", EDIT "graph G {generate bank for i in 0..3 {node r:lib.\"名称.1\";}\n"
         "on route(bank[0].r.out[\"done\"]) {emit bank[1].r.in[0];} wire k:int=(\"word\").field;} }"},
        {"standalone", BODY "in Go; out Done; local x: int = 0; node sel: \"Parameter Selector\" with {"
         " @[raw_name: \"Saved 0\"] pin \"pIn 0\": int = 1;"
         " @[disabled: true, raw_name: \"Second\"] pin \"pIn 1\": int;"
         " @[saved_active: true, raw_name: \"Pulse 0\"] in \"In 0\";"
         " add in \"In 2\"; add pin \"pIn 2\": int = 2;"
         " @[raw_name: \"pIn 2\"] add pin pIn2_2: int = 3;"
         " @[raw_name: \"Picked\"] pout Selected: int -> x;"
         " without target; }\n"
         "flow (Go) { emit sel.in[2] then Done; } }"},
        {"standalone", BODY "in flow; out Done; node add: Nop with { add pin add: int = 1; }\n"
         "flow (flow) { emit add.in[0] then Done; } }"},
        {"anchored", SCRIPT "raw self={a:1+2, b:[1,2][0], c:(\"value\").length};"
         "raw behavior b={};raw io i={};raw parameter p={};raw operation op={};raw link l={};\n"
         "@[file_id:2,saved_active:true] in A; @[file_id:3,raw_name:\"v\",disabled:true] pin v:int;\n"
         "@[file_id:4,layout:{x:1},priority:-7,behavior_state:{flags:1}] node N:lib.Nop;\n"
         "@[file_id:5] graph Child {raw self={};} @[file_id:6] link e=A->N.in[0] {current_delay:0,initial_delay:2};}"},
        {"anchored", SAVED "object \"a.b\": Entity3D {x:1}\n@[base_sha256:" SHA "] document {raw object id={y:2};}"},
        {"anchored", EVENTS "in A; out B; pulse p; reg r:int=0; wire ok:bool=r>0;\n"
         "timer t:frames {emit p;} on start(A){after t(1);} on done(p){emit B;}\n"
         "fsm M(initial:S){state S{enter {r=1;} exit {} }} order start < done;}"},
        {"anchored", SCRIPT "@[file_id:2,region_lift:\"events.v15\"] graph Region {"
         "in A; out B; pulse p; link A->p; on work(p){emit B;} } }"},
        {"anchored", SAVED "@[lift:\"wire.v5\"] script W on object(file_id: 2) {"
         "@[file_id:3] wire w:int = c ? a : b; }"},
        {"anchored", SCRIPT "@[file_id:2, operation:{guid:" GUID ",inputs:[" GUID "," GUID "],"
         "result:" GUID "}] node A:Op; @[file_id:3,cell_type:" GUID "] node B:GetCell;"
         "@[disabled:true] expose A.pin[0] as pin V; expose A.pout[0] as pout Result; }"},
    };
    static const struct { const char *source, *reason; } bad[] = {
        {"extern operation Op {(int)\v- >int;}", "->"},
        {"operation Op {(x:int)\v-/* split */> int=x;}", "->"},
        {BODY "operation op:Add(int,\v)->int;}", "input"},
        {BODY "node n:lib.\v\"\";}", "empty"},
        {BODY "node n:\vself.X;}", "qualifier"},
        {BODY "wire x:int=\v\"\".value;}", "path name"},
        {EDIT "link \v\"bad\\u0000name\".out[0]->g.in[0];}", "NUL"},
        {"script S on none = \v\"\";", "empty"},
        {EDIT "ref r:node<\v\"\">=path(\"r\");}", "empty"},
        {EDIT "graph G {on go(\vn.in[0]){}}}", "input pulse"},
        {BODY "on run(frame) {emit \vn.out[0];}}", "pulse output"},
        {BODY "on run(any(A /* end */\v,)) {}}", "trailing comma"},
        {EDIT "graph G {on run(all(A,(B)\v,)) {}}}", "trailing comma"},
        {EVENTS "on run(fall((x > 1)\v,)) {}}", "trailing comma"},
        {BODY "on run(change(x\v,)) {}}", "trailing comma"},
        {BODY "on run(rise(x\v,)) {}}", "trailing comma"},
        {BODY "on run(frame) {after t(1,\v2);}}", "parameter name"},
        {BODY "on run(frame) {if \v{a:true} {}}}", "parenthesized"},
        {BODY "on run(frame) {case x {default:{} \v1:{}}}}", "Expected '}'"},
        {BODY "wire x:int=1?\v;", "expression"},
        {BODY "node a:Nop;\n /* comment */\v", "end of the source"},
        {SCRIPT "node a:\v\"\";}", "empty"},
        {SAVED "@[lift:\v\"unknown\"] script S on none {}", "wire lift format"},
        {SAVED "@[control_lift:\v\"unknown\"] script S on none {}", "control lift format"},
        {SAVED "@[control_lift:\v\"\"] script S on none {}", "control lift format"},
        {SCRIPT "@[file_id:7] \vwire x:int=0;}", "wire lift format"},
        {SCRIPT "\von go(frame) {}}", "control_lift"},
        {SCRIPT "\vreg r:int;}", "control_lift"},
        {BODY "on h(\vself) {}}", "input pulse"},
        {BODY "on h(frame) {emit \v_;}}", "pulse output"},
        {"script S on none = \vin;", "reserved"},
        {"overlay O on object(\"X\") {set x[\v-0]=0;}", "field index"},
        {"overlay O on object(\"X\") {set x[\v(0)]=0;}", "field index"},
        {SCRIPT "\vfsm M(initial:S) {}}", "control_lift"},
        {SCRIPT "\vtimer t:time {}}", "control_lift"},
        {SCRIPT "\vpulse p;}", "control_lift"},
        {SCRIPT "\vwire w:int=0;}", "lift"},
        {EVENTS "graph G {\von go(frame){}}}", "control_lift"},
        {SCRIPT "raw io x={};raw link \vx={};}", "Duplicate raw"},
        {SCRIPT "@[file_id:3] @[\vfile_id:4] in A;}", "Duplicate"},
        {SCRIPT "raw self={a:1,\va:2};}", "Duplicate record"},
        {BODY "on \v(Go) {}}", "write 'flow (event) { ... }'"},
        {BODY "fsm M(initial:S) {state S {flow \v(Go) {}}}}", "state holds no links"},
        {SCRIPT "\vflow (Go) {}}", "anchored script"},
        {EVENTS "\vflow (Go) {}}", "anchored script"},
        {BODY "on \v\"flow@1\"(Go) {}}", "name of a flow"},
        {BODY "order \v\"flow@1\" < a;}", "has no name to order"},
        {BODY "node n: P with { pin A \v\"Saved\": int = 1; }}", "Expected '='"},
        {BODY "node n: P with { \vin \"In 2\"; }}", "Write 'add in"},
        {BODY "node n: P with { \vadd target T: Entity3D; }}", "target cannot be added"},
        {BODY "node n: P with { add pin[\v0]: int = 1; }}", "An added slot takes a name, not an index"},
        {BODY "node n: P with { \v@[raw_name: \"Saved\"] without pin A; }}", "no saved state"},
        {BODY "@[raw_name: \v\"Saved\"] pin A: int;}", "belongs in a node's with block"},
    };
    size_t count = 0, failures = 0;
    if (!strcmp(suite, "versions")) {
        ++count;
        failures += !roundtrip_source(EVENTS "lifecycle(start:A,stop:B); order a < b; "
                                     "on a(frame) {} reg r:int; fsm M(initial:A) {state A {timer t:time {}}} "
                                     "pulse p; wire w:int=1;}");
        ++count;
        failures += !roundtrip_source(SAVED "@[lift:\"wire.v5\"] "
                                      "script Saved on none {@[file_id:2] wire w:int=a+b;}");
        static const char *const control[] = {"identity.v2", "branch.v2"};
        for (size_t i = 0; i < sizeof(control) / sizeof(*control); ++i) {
            char source[512];
            int n = snprintf(source, sizeof(source), SAVED "@[control_lift:\"%s\"] "
                             "script Saved on none {in A; out B; on relay(A){emit B;}}", control[i]);
            ++count;
            failures += n < 0 || (size_t)n >= sizeof(source) || !roundtrip_source(source);
        }
    } else if (!strcmp(suite, "expressions")) {
        for (size_t i = 0; i < sizeof(forms) / sizeof(*forms); ++i)
            for (size_t j = 0; j < sizeof(operands) / sizeof(*operands); ++j) {
                char source[512];
                int n = snprintf(source, sizeof(source), forms[i], operands[j]);
                ++count;
                failures += n < 0 || (size_t)n >= sizeof(source) || !roundtrip_source(source);
            }
    } else if (!strcmp(suite, "diagnostics")) {
        for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
            ++count;
            failures += !diagnosis(bad[i].source, bad[i].reason);
        }
    } else {
        for (size_t i = 0; i < sizeof(valid) / sizeof(*valid); ++i)
            if (!strcmp(suite, valid[i].scope)) {
                ++count;
                failures += !roundtrip_source(valid[i].source);
            }
    }
    printf("%s: %zu cases, %zu failures\n", suite, count, failures);
    return count && !failures ? EXIT_SUCCESS : EXIT_FAILURE;
}
#undef SHA
#undef SAVED
#undef SCRIPT
#undef EVENTS
#undef GUID
#undef BODY
#undef EDIT
