/* Exercise the public syntax API without a catalog, base file or sidecar.
 * Check a detailed tree independently of the stable corpus digest. */
#define SHA "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\""
#define SAVED "@[file_id: 1, base_sha256: " SHA "] "
#define SCRIPT SAVED "script Saved {\n"
#define EVENTS SAVED "@[control_lift: \"events.v15\"] script Saved {\n"
#define GUID "guid\"12345678-87654321\""
#define BODY "script Test {\n"
#define EDIT "overlay Edit for script(\"Host\") {\n"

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

/* A stable printer alone cannot detect a dropped comment, an event turned
 * into a pulse, or an error range displaced by a multibyte character. */
static bool flow_spelling(void)
{
    const char *source = BODY "/* 路径 */ frame->frame[0].x;\n"
        "sw -> {case -0 /* zero */ -> a -> [b, c,]; default -> _;}\n"
        "on frame as tick {} on \"frame\" as signal {} }";
    nmf_ast_t *tree = NULL;
    char *out = NULL;
    bool ok = roundtrip_source(source) &&
              nmf_ast_parse(source, strlen(source), &tree, NULL) == NMF_OK &&
              nmf_ast_print(tree, &out, NULL) == NMF_OK && tree->root_count == 1 &&
              tree->roots[0]->as.script.items.count == 4;
    if (ok) {
        nmf_ast_item_t **items = tree->roots[0]->as.script.items.data;
        ok = items[0]->kind == NMF_ITEM_FLOW && items[1]->kind == NMF_ITEM_FLOW &&
             items[1]->as.flow.count == 2 && items[1]->as.flow.choices[1].otherwise &&
             !items[1]->as.flow.choices[1].path.count &&
             items[2]->kind == NMF_ITEM_HANDLER && items[3]->kind == NMF_ITEM_HANDLER &&
             items[2]->as.handler.event->kind == NMF_EXPR_PATH &&
             items[3]->as.handler.event->kind == NMF_EXPR_VALUE &&
             source + items[0]->span.begin == strstr(source, "frame->") &&
             source + items[1]->as.flow.choices[0].label_span.end == strstr(source, " /* zero") &&
             source + items[1]->as.flow.choices[0].path.span.begin == strstr(source, "a ->") &&
             strstr(out, "/* 路径 */") && strstr(out, "\"frame\" -> frame[0].x;") &&
             strstr(out, "case 0 /* zero */ -> a -> [b, c];") && strstr(out, "default -> _;");
    }
    if (!ok)
        fprintf(stderr, "Flow spelling or source ranges changed: %s\n", out ? out : "(none)");
    nmf_free(out);
    nmf_ast_destroy(tree);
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
        BODY "on frame as run {if (%s) {} }}", BODY "on frame as run {case x {(%s)=>{}}}}",
        EDIT "graph G {wire value:int=(%s) + 2;}}", SCRIPT "raw self={field:(%s)};}",
    };
    static const struct { const char *scope, *source; } valid[] = {
        /* Revision 0.5: a bare match subject, match expression arms in commas,
         * case arms with '=>', guard blocks without ';', fetch and store, from on
         * an operation's inputs, and a trailing comma wherever a list is in commas. */
        {"standalone", "extern type E = enum {A:1, B:2,}; extern type F = flags {One:1,};\n"
         "extern type S = struct {a: int, b: int,}; extern operation Add { (int, int,)->int; }\n"
         "extern class Thing {a: int; b: float;}\n"
         "variant V { A(int); B(); }\n"
         BODY "in Go; out Done; reg n: int = 0;\n"
         "operation acc: Add(int, int) -> int with {pin[0] from n; pin[1] from n; pout[0] writes n;}\n"
         "on any(Go, Done,) as run {\n"
         " match v { A(k) => { n = k; } B() => { emit Done; } }\n"
         " match (pick(v)) { A(k) => { n = k; } B() => {} }\n"
         " let k = match v { A(k) => k, B() => 0, };\n"
         " let j = match (match v { A(k) => v, B() => v }) { A(k) => k, B() => 0 };\n"
         " if (match v { A(k) => true, B() => false }) { emit Done; }\n"
         " case k { 1, 2 => { emit Done; } default => { n = 0; } }\n"
         " let cell = fetch(T[0].id) else { return; }\n"
         " store(T[0].id, cell + 1) else { return; }\n"
         " let _ = store(T[1].id, 0); if let Ok(c) = fetch(T[1].id) { n = c; }\n"
         " call fetch(x: 1); n = \"store\"(2) + \"fetch\"(3);\n"
         "}\n"
         "node s: Nop with {pin A: int from n; pin B: int = 3; target T = &obj;}\n"
         "local floor: Floor = Floor(\"Floor Type\": 2, moving: true); local make: int = 1; wire w: int = make;}"},
        {"standalone", "object o: Camera {fov: 60; data: {a: 1, b: [1, 2], c: {d: 2,},}; }\n"
         "@[file_id: 3, base_sha256: " SHA "] object p: Camera {\"fov\": 60, \"far\": 1,}\n"
         "document {files: []; plugins: [];}"},
        {"standalone", "import \"./lib.nmf\" as L; import Catalog as C;\n"
         "@[guid: " GUID "] extern type T = struct {a: int, b: L.\"A B\"};\n"
         "extern type Bits = flags {\"\":0, One:1, Two:1+1}; extern type Kind = enum {A:1};\n"
         "extern operation Add { ()->int; (int)->int; (int,int)->int; }\n"
         "operation Calc { (x:int,y:int,)->int = x%y; ()->bool = true; }\n"
         "extern block Relay {in \"\"; out Done; pin x: int;}\n"
         "block Worker(n:int=2) {generate bank for i in 0..n step 1 {node a:L.X(k:i);}}\n"
         "script Main = Worker(n:4);"},
        {"standalone", BODY
         "in Start; in Stop; out Done; pulse tick; reg n: int = 0; lifecycle(stop:Stop,start:Start,);\n"
         "on lifecycle.start as begin {after t(2, value:1,);}\n"
         "timer t(value:int,):frames {n += value; emit tick;} timer w():wall {} timer u:time {}\n"
         "on any(Start,tick) as go { if let Ok(v) = fetch(A[0].value) { n %= v; }"
         " else if let Err(_) = fetch(A[1].value) {return;} else {cancel t;} }\n"
         "on all(Start,Stop) as both {update {n *= 2;} for i in 4..=0 step -1 {n -= i;}}\n"
         "on rise(n>1) as edge{} on fall(n>1) as other{} on change(n) as delta{}\n"
         "on message(\"Ready\",target:self) as receive {case n {1,2=>{emit Done;} default=>{return;}}}\n"
         "fsm Mode(initial:A){state A {enter {} on frame as next{goto B;} exit {}} state B {}}\n"
         "order Mode.A.next < begin; }"},
        {"standalone", BODY "local x:float=18446744073709551615; local y:float=-18446744073709551615;"
                            "local midpoint:float=9223373686122217471.0; }"},
        {"standalone", BODY "in \"in\"; in B; lifecycle(start:\"in\",stop:B); reg \"bank[0].r\":int;"
         "timer \"bank[0].t\":frames {\"bank[0].r\"=1;} on lifecycle.start as \"bank[0].h\"{"
         "after \"bank[0].t\"(1); cancel \"bank[0].t\";} fsm \"bank[0].F\"(initial:\"idle 0\"){"
         "state \"idle 0\" {on frame as \"do it\"{goto \"idle 0\";}}}"
         "order \"bank[0].h\" < \"bank[0].F\".\"idle 0\".\"do it\";}"},
        {"standalone", BODY "const a = (\"literal\").field; const b = \"literal\".field;\n"
         "const c = (\"x\").pin[0]; const d = -(1).x; const e = -(-0);\n"
         "const f = a ? b ? c : d : e || a && b; const g = (a.b)[0].out[1].x; }"},
        {"standalone", "script \"in\" {} document { objects: [&\"in\"]; }"},
        {"standalone", "document { objects: [&\"a.b\", &a.b, &\"a.b\".\"c.d\".in[\"x.y\"]]; }"},
        {"standalone", BODY "in \"any\"; on \"any\" as single{} on \"any\"(Go,More) as pair{} "
         "on \"message\"(\"Go\") as note{} on \"rise\"(true) as edge{} "
         "on \"lifecycle\".\"start\" as ready{} }"},
        {"managed", "overlay O for \"document\".x {} overlay P for \"manager\".x {}"},
        {"standalone", BODY "in \"self\"; out \"_\"; on \"self\" as h{ emit \"_\"; }}"},
        {"standalone", BODY "node x: \"Stop & Go\" { in \"\"; pin \"\": int; out Y; }\n"
         "on x.out[0] as run {if ({v:true}).v {emit x.in[0];} case (default) {1=>{return;}}} }"},
        {"standalone", BODY "on change(((x)) /* end */) as e {} on message(\"ok\",) as m {}"
         " on any((A), B /* last */) as j {} on all(A,B) as d {}"
         " on frame as q {let _ = any(1,); after wait(1s,);}}"},
        {"standalone", "extern class A: Entity3D {local_position:vec3;}\n"
         "object x:A {local_position:vec3(-2,0,3);name:\"中文\";} document {objects:[&x];}\n"
         "script Main for &x {} overlay Change for object(\"中文\"){set rows[0][2]=object(\"x\");}"},
        {"managed", "@[base_sha256:" SHA "] " EDIT
         "ref a:node<prototype<" GUID ">>=path(\"a\"); ref b:graph=path(file_id:2);\n"
         "ref p:parameter<int>=saved_value(file_id:3); ref o:object<Entity3D>=object(file_id:4);\n"
         "ref old:edge=edge(a.out[0],b.in[0],initial_delay:0,current_delay:1); delete old; delete region \"old.region\";\n"
         "replace old with updateOld {emit b.in[0];}\n"
         "@[layout:{x:3,y:4}] graph G {in Go;out Done;pin v:int;pout result:int;\n"
         "@[priority:-1] node relay:prototype<" GUID "> with {pin [0]=1; local x:int=2;}\n"
         "operation op:Add(int,int)->int; expose op.pin[0] as pin Input; expose op.pout[0] as pout Output;\n"
         "wire w:bool = v>0 && v%2==1 || v<0; pulse t; Go->t delay visits(1) as edge1;"
         "on t as fire{result=w?1:0; emit Done;}} a.out[0]->G.in[0];}"},
        {"managed", EDIT "graph G {generate bank for i in 0..3 {node r:lib.\"名称.1\";}\n"
         "on bank[0].r.out[\"done\"] as route {emit bank[1].r.in[0];} wire k:int=(\"word\").field;} }"},
        {"standalone", BODY "in Go; out Done; local x: int = 0; node sel: \"Parameter Selector\" with {"
         " @[raw_name: \"Saved 0\"] pin \"pIn 0\": int = 1;"
         " @[disabled: true, raw_name: \"Second\"] pin \"pIn 1\": int;"
         " @[saved_active: true, raw_name: \"Pulse 0\"] in \"In 0\";"
         " add in \"In 2\"; add pin \"pIn 2\": int = 2;"
         " @[raw_name: \"pIn 2\"] add pin pIn2_2: int = 3;"
         " @[raw_name: \"Picked\"] pout Selected: int writes x;"
         " without target; }\n"
         "Go -> sel.in[2]; sel.out[0] -> Done; }"},
        {"standalone", BODY "in flow; out Done; node add: Nop with { add pin add: int = 1; }\n"
         "flow -> add -> Done; }"},
        {"standalone", BODY "frame -> x; frame[0].x -> \"_\"; \"frame\" -> y;\n"
         "on frame as tick {} on \"frame\" as signal {} on Go as \"flow@1\" {} order tick < \"flow@1\"; }"},
        {"standalone", BODY "reg then:int; reg via:int; reg writes:int; in \"as\";\n"
         "on Go as h {emit Done; then += 1; via = then; writes = via;"
         "emit n.in[0] then out[0] {emit Done;} then out[\"fail\"] {return;} then += 1;}}"},
        {"standalone", BODY "[a, b.out[0],] -> c -> [d, e.in[1]]; a -> n loops;\n"
         "bank[0].sw -> {case -2147483648 -> chain -> [x, y]; case 2147483647 -> _;"
         "default -> \"_\";} }"},
        {"standalone", BODY "on A as a {let v=make \"Box\"::B(2); if (!match v {B(n)=>n>0}) {} }}"},
        {"managed", EDIT "graph G {on A as a {for i in 0..(match v {B(n)=>n}) {} }} }"},
        {"anchored", EVENTS "on A as a {let v=make Lib.\"Box\"<int>::B(3); if ok && (match v {B(n)=>true}) {} }}"},
        {"standalone", BODY "node n: Identity(flag ? x : y,) as saved writes [a, b] with {"
         "pout Result: int = 2 as value writes c; } node cmp: Compare(x,y) writes done;"
         "node pick: \"Switch On Parameter\"(choice, [2, 3]); node f: Worker(n: flag ? a : b);"
         "node rec: Identity({x:1}); node op: Op<Addition> with {pout res: int writes x;}"
         "node exact: Nop {pout p: int writes x;} }"},
        {"managed", EDIT "graph G {Go -> first -> second; on Go as count_go {n += 1;}"
         "node id: Identity(x) as value writes result; sw -> {case 1 -> _; default -> done;} } }"},
        {"managed", "overlay Edit for manager(" GUID ") {set chunk=bytes\"01ff\";} overlay M for document() {set mode=8;}"},
        {"anchored", SAVED "script A for object(file_id:4294967295) {raw self={};}"},
        {"anchored", SCRIPT "raw self={a:1+2, b:[1,2][0], c:(\"value\").length};"
         "raw behavior b={};raw io i={};raw parameter p={};raw operation op={};raw link l={};\n"
         "@[file_id:2,saved_active:true] in A; @[file_id:3,raw_name:\"v\",disabled:true] pin v:int;\n"
         "@[file_id:4,layout:{x:1},priority:-7,behavior_state:{flags:1}] node N:lib.Nop;\n"
         "@[file_id:5] graph Child {raw self={};} @[file_id:6] link e=A->N.in[0] {current_delay:0,initial_delay:2};}"},
        {"anchored", SAVED "object \"a.b\": Entity3D {x:1}\n@[base_sha256:" SHA "] document {raw object id={y:2};}"},
        {"anchored", EVENTS "in A; out B; pulse p; reg r:int=0; wire ok:bool=r>0;\n"
         "timer t:frames {emit p;} on A as start{after t(1);} on p as done{emit B;}\n"
         "fsm M(initial:S){state S{enter {r=1;} exit {} }} order start < done;}"},
        {"anchored", SCRIPT "@[file_id:2,region_lift:\"events.v15\"] graph Region {"
         "in A; out B; pulse p; A->p; on p as work{emit B;} } }"},
        {"anchored", SAVED "@[lift:\"wire.v5\"] script W for object(file_id: 2) {"
         "@[file_id:3] wire w:int = c ? a : b; }"},
        {"anchored", SCRIPT "@[file_id:2, operation:{guid:" GUID ",inputs:[" GUID "," GUID "],"
         "result:" GUID "}] node A:Op; @[file_id:3,cell_type:" GUID "] node B:GetCell;"
         "@[disabled:true] expose A.pin[0] as pin V; expose A.pout[0] as pout Result; }"},
    };
    static const struct { const char *source, *reason; } bad[] = {
        /* Revision 0.5: each older spelling is refused where it stands. */
        {BODY "on A as a {match v \v=> {B(n)=>{}}}}", "directly after the match subject"},
        {BODY "on A as a {let k = match v {B(n)=>n\v; C()=>0};}}", "separated by ','"},
        {BODY "on A as a {match \vmatch v {B(n)=>n} {C()=>{}}}}", "Parenthesize a match used as a match subject"},
        {BODY "on A as a {match \v{a:1} {C()=>{}}}}", "must be parenthesized"},
        {BODY "on A as a {let \vmatch = 1;}}", "reserved"},
        {BODY "on A as a {case k {1\v: {}}}}", "A case arm is written"},
        {BODY "on A as a {case k {1=>{} default\v: {}}}}", "A case arm is written"},
        {BODY "on A as a {let c = fetch(T[0].id) else {return;}\v;}}", "not followed by ';'"},
        {BODY "on A as a {store(T[0].id, 1) else {return;}\v;}}", "not followed by ';'"},
        {BODY "on A as a {let c = read(T[0].id) \velse {return;}}}", "Only call, fetch or store"},
        {"object o: Camera {fov: 60\v, far: 1;}", "ends with ';'"},
        {"object o: Camera {fov: 60; far: 1\v}", "also ends with ';'"},
        {"object o: Camera {data: {a: 1\v; b: 2};}", "separated by ','"},
        {"document {files: []\v, plugins: [];}", "ends with ';'"},
        {"extern class Thing {a: int\v, b: float;}", "ends with ';'"},
        {BODY "operation op: Add(int)->int with {pin[0] \v= x;}}", "Expected 'from'"},
        {BODY "operation op: Add(int)->int with {pin[0] from \v3;}}", "data endpoint"},
        {BODY "on A as a {if !\vmatch v {B(n)=>true} {} }}", "Parenthesize"},
        {EDIT "graph G {on A as a {if ok && \vmatch v {B(n)=>true} {} }} }", "Parenthesize"},
        {EVENTS "on A as a {for i in 0..(k+1) step ok?1:\vmatch v {B(n)=>n} {} }}", "Parenthesize"},
        {"script S \von none {}", "script host"},
        {"overlay O \von script(\"S\") {}", "for"},
        {"\vbehavior B {}", "Expected"},
        {"extern \vbehavior B {}", "Expected"},
        {"script S for &\vnone {}", "reserved"},
        {SAVED "script S for object(file_id:\v0) {}", "nonzero"},
        {SAVED "script S for object(file_id:\v4294967296) {}", "32-bit"},
        {BODY "local x:float=\v18446744073709551616;}", "uint64"},
        {BODY "local x:float=-\v0x10000000000000000;}", "uint64"},
        {BODY "on h\v(Go) {}}", "pulse or event"},
        {BODY "on Go as \v{}}", "name"},
        {BODY "in \vas;}", "reserved"},
        {BODY "\vlet x = 1;}", "inside a handler"},
        {BODY "a -> [b,\v\"b\"];}", "Duplicate endpoint"},
        {BODY "[frame,\v\"frame\"] -> x;}", "Duplicate endpoint"},
        {BODY "sw -> {case \v\"0\" -> _; default -> _;}}", "integer"},
        {BODY "sw -> {case 0 \v+ 1 -> _; default -> _;}}", "->"},
        {BODY "sw -> {case 0 -> \v[a,b] -> x; default -> _;}}", "intermediate"},
        {BODY "sw -> {case 0 -> _; default -> _;}\v;}", "Expected"},
        {BODY "node n: Identity(x) as y \vas z;}", "Expected"},
        {BODY "on Go as h {x = 1 \vvia n;}}", "via"},
        {BODY "on Go as h {let y = x \vvia n;}}", "via"},
        {BODY "on Go as h {if x \vvia n {}}}", "via"},
        {BODY "on Go as h {case x \vvia n {}}}", "via"},
        {BODY "on Go as h {emit n.in[0] then \v{}}}", "out"},
        {BODY "on Go as h {emit n.in[0] then \vother;}}", "out"},
        {BODY "on Go as h {emit n.in[0]; then \vout[0] {}}}", "Expected '='"},
        {BODY "on Go as h {x = 1 \vthen out[0] {}}}", "Expected ';'"},
        {BODY "flow \v(Go) {emit Done;} }", "structural pulse endpoint"},
        {BODY "message\v(\"Go\") -> x;}", "structural pulse"},
        {BODY "a -> \vn.in[0] -> b;}", "intermediate"},
        {BODY "a -> \v[b,c] -> d;}", "intermediate"},
        {BODY "a -> \v[b];}", "at least two"},
        {BODY "a -> [b,\vb];}", "Duplicate endpoint"},
        {BODY "a -> b -> c \vloops;}", "single arrow"},
        {BODY "sw.out[1] -> \v{case 0 -> x; default -> _;} }", "switch"},
        {BODY "a -> sw \v{case 0 -> x; default -> _;} }", "Expected ';'"},
        {BODY "sw -> {\vdefault -> _;} }", "case"},
        {BODY "sw -> {case 0 -> x; \v} }", "default"},
        {BODY "sw -> {case 0 -> x; case \v-0 -> y; default -> _;} }", "Duplicate case"},
        {BODY "sw -> {case \v2147483648 -> x; default -> _;} }", "int32"},
        {BODY "sw -> {case \v-2147483649 -> x; default -> _;} }", "int32"},
        {BODY "sw -> {case 0 -> x \vdefault -> _;} }", "Expected ';'"},
        {BODY "sw -> {case 0 -> x; default -> _; \vcase 1 -> z;} }", "Expected '}'"},
        {BODY "node n: Identity(\v);}", "without parentheses"},
        {BODY "node n: Identity(x, \vy:2);}", "mix"},
        {BODY "node n: B(x:1, \vy);}", "name: value"},
        {BODY "node n: N(a,b,\vc);}", "at most two"},
        {BODY "node n: Op<Add>(\vx);}", "exact node"},
        {BODY "node n: Op<Add>(\v;", "expression"},
        {BODY "node n: prototype<" GUID ">(\v", "expression"},
        {BODY "node n: Identity(x) as \v_;}", "reserved"},
        {BODY "node n: Identity(x) \v{pin x:int;}}", "with"},
        {BODY "node n: N with {pout r:int \v-> x;}}", "writes"},
        {BODY "node n: N with {pin x:int \vwrites y;}}", "Expected ';'"},
        {EDIT "ref e:edge=edge(a,b,\vdelay:1,current_delay:0);}", "repeated edge assertion"},
        {EDIT "ref e:edge=edge(a,b,initial_delay:1,current_delay:\v40000);}", "signed 16-bit"},
        {EDIT "ref e:edge=edge(a,b,current_delay:1,\vcurrent_delay:2);}", "repeated edge assertion"},
        {"extern operation Op {(int)\v- >int;}", "->"},
        {"operation Op {(x:int)\v-/* split */> int=x;}", "->"},
        {BODY "node n:lib.\v\"\";}", "empty"},
        {BODY "node n:\vself.X;}", "qualifier"},
        {BODY "wire x:int=\v\"\".value;}", "path name"},
        {EDIT "\v\"bad\\u0000name\".out[0]->g.in[0];}", "NUL"},
        {"script S = \v\"\";", "empty"},
        {EDIT "ref r:node<\v\"\">=path(\"r\");}", "empty"},
        {EDIT "graph G {on \vn.in[0] as go{}}}", "pulse or event"},
        {BODY "on frame as run {emit \vn.out[0];}}", "pulse output"},
        {EVENTS "on fall((x > 1)\v,) as run {}}", "trailing comma"},
        {BODY "on change(x\v,) as run {}}", "trailing comma"},
        {BODY "on rise(x\v,) as run {}}", "trailing comma"},
        {BODY "on frame as run {after t(1,\v2);}}", "parameter name"},
        {BODY "on frame as run {if \v{a:true} {}}}", "parenthesized"},
        {BODY "on frame as run {case x {default=>{} \v1=>{}}}}", "Expected '}'"},
        {BODY "wire x:int=1?\v;", "expression"},
        {BODY "node a:Nop;\n /* comment */\v", "end of the source"},
        {SCRIPT "node a:\v\"\";}", "empty"},
        {SAVED "@[lift:\v\"unknown\"] script S {}", "wire lift format"},
        {SAVED "@[control_lift:\v\"unknown\"] script S {}", "control lift format"},
        {SAVED "@[control_lift:\v\"\"] script S {}", "control lift format"},
        {SCRIPT "@[file_id:7] \vwire x:int=0;}", "wire lift format"},
        {SCRIPT "\von go(frame) {}}", "control_lift"},
        {SCRIPT "\vreg r:int;}", "control_lift"},
        {BODY "on \vself as h {}}", "pulse or event"},
        {BODY "on frame as h {emit \v_;}}", "pulse output"},
        {"script S = \vin;", "reserved"},
        {"overlay O for object(\"X\") {set x[\v-0]=0;}", "field index"},
        {"overlay O for object(\"X\") {set x[\v(0)]=0;}", "field index"},
        {SCRIPT "\vfsm M(initial:S) {}}", "control_lift"},
        {SCRIPT "\vtimer t:time {}}", "control_lift"},
        {SCRIPT "\vpulse p;}", "control_lift"},
        {SCRIPT "\vwire w:int=0;}", "lift"},
        {EVENTS "graph G {\von go(frame){}}}", "control_lift"},
        {SCRIPT "raw io x={};raw link \vx={};}", "Duplicate raw"},
        {SCRIPT "@[file_id:3] @[\vfile_id:4] in A;}", "Duplicate"},
        {SCRIPT "raw self={a:1,\va:2};}", "Duplicate record"},
        {BODY "on \v(Go) {}}", "Expected an event"},
        {BODY "fsm M(initial:S) {state S {\vGo -> End;}}}", "Pulse connections"},
        {SCRIPT "\vflow (Go) {}}", "Anchored edges"},
        {EVENTS "\vflow (Go) {}}", "Anchored edges"},
        {BODY "node n: P with { pin A \v\"Saved\": int = 1; }}", "A slot override"},
        {BODY "node n: P with { \vin \"In 2\"; }}", "Write 'add in"},
        {BODY "node n: P with { \vadd target T: Entity3D; }}", "target cannot be added"},
        {BODY "node n: P with { add pin[\v0]: int = 1; }}", "An added slot takes a name, not an index"},
        {BODY "node n: P with { \v@[raw_name: \"Saved\"] without pin A; }}", "no saved state"},
        {BODY "@[raw_name: \v\"Saved\"] pin A: int;}", "belongs in a node's with block"},
    };
    size_t count = 0, failures = 0;
    if (!strcmp(suite, "standalone")) {
        ++count;
        failures += !flow_spelling();
    }
    if (!strcmp(suite, "versions")) {
        ++count;
        failures += !roundtrip_source(EVENTS "lifecycle(start:A,stop:B); order a < b; "
                                     "on frame as a {} reg r:int; fsm M(initial:A) {state A {timer t:time {}}} "
                                     "pulse p; wire w:int=1;}");
        ++count;
        failures += !roundtrip_source(SAVED "@[lift:\"wire.v5\"] "
                                      "script Saved {@[file_id:2] wire w:int=a+b;}");
        static const char *const control[] = {"identity.v2", "branch.v2"};
        for (size_t i = 0; i < sizeof(control) / sizeof(*control); ++i) {
            char source[512];
            int n = snprintf(source, sizeof(source), SAVED "@[control_lift:\"%s\"] "
                             "script Saved {in A; out B; on A as relay{emit B;}}", control[i]);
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
