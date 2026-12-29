include("${CMAKE_CURRENT_LIST_DIR}/file_graph_cases.cmake")

set(pre "local x: int; local y: int;")
set(copy [=[node n: Identity with {pin "pIn 0": int = 1; pout "pOut 0": int]=])
equivalent(publications "${copy} as result writes [y, x]; }"
    "${copy}; } link n.pout[0] -> y; link n.pout[0] -> x;")
reject(repeated "${copy} writes [x, \"x\"]; }" "duplicate publication")
reject(external "${copy} writes x; } link n.pout[0] -> x;" "duplicate publication")
reject(input "pin p: int; ${copy} writes p; }" "Local or graph output")
reject(register "reg r: int; ${copy} writes r; }" "handlers write register")

equivalent(copy "node n: Identity(1) as result writes [y, x];"
    "${copy} as result writes [y, x]; }")
equivalent(index [=[node n: Identity(3) as v with {pin[0]: int;} node b: Identity(v) writes y;]=]
    [=[node n: Identity with {pin "pIn 0": int = 3; pout "pOut 0": int as v;}
       node b: Identity with {pin "pIn 0": int = v; pout "pOut 0": int writes y;}]=])
reject(unknown "node n: Nop(x);" "supported prototype")
reject(ambiguous "node n: Identity(3) as v;" "ambiguous")
reject(double "node n: Identity(x) as a with {pout[0] as b;}" "Duplicate alias")
reject(doubleWrite "node n: Identity(x) writes x with {pout[0] writes y;}" "Duplicate alias")
reject(doublePin "node n: Identity(x) with {pin[0] = y;}" "Duplicate source")
reject(shape "node n: Identity(x) with {add pout Extra: int;}" "slot shape")
reject(badSlot "node n: Identity(x) with {pin[1]: int;}" "Unknown compact slot")
reject(wrongType "node n: Identity(x) with {pout[0]: float;}" "Conflicting types")
reject(gate [=[node n: "Binary Switch"(x);]=] "Conflicting types")
reject(test "node n: Test(x + y);" "one comparison")
reject(result "node n: Test(x == y) as foo;" "one data output")
reject(nested "node n: Op(x + y * x);" "single slot")
reject(modulo "node n: Op(x % y);" "imported operation")
reject(unbound "node n: Op(O.Addition(x, y));" "imported native operation")

set(pre "local x: int; local y: int; local flag: bool;")
equivalent(gate [=[node n: "Binary Switch"(flag);]=]
    [=[node n: "Binary Switch" with {pin Condition = flag;}]=])
set(code 0)
foreach(op IN ITEMS == != < <= > >=)
    math(EXPR code "${code}+1")
    equivalent(test "node n: Test(x ${op} 1);"
        "node n: Test with {pin Test = ${code}; pin A: int = x; pin B: int = 1;}")
endforeach()
equivalent(menu "node add: Op(x + 1) as sum writes x; node clear: Identity(0) writes x; node n: Identity(sum) writes y;"
    [=[node add: Op<Addition> with {pin p1: int = x; pin p2: int = 1; pout res: int as sum writes x;}
       node clear: Identity with {pin "pIn 0": int = 0; pout "pOut 0": int writes x;}
       node n: Identity with {pin "pIn 0": int = sum; pout "pOut 0": int writes y;}]=])
set(imports "import operations as O;")
equivalent(saved "node d: Op(O.Division(1.0, x)) as v with {pout res: float = 0.11111111;}"
    "node d: Op<Division> with {pin p1: float = 1.0; pin p2: int = x; pout res: float = 0.11111111 as v;}")
equivalent(unary [=[local arr: Array; node n: Op(O."Get Row Count"(arr)) as rows; node m: Op(rows - 1) writes y;]=]
    [=[local arr: Array; node n: Op<"Get Row Count"> with {pin p1: Array = arr; pin p2: none; pout res: int as rows;}
       node m: Op<Subtraction> with {pin p1: int = rows; pin p2: int = 1; pout res: int writes y;}]=])
reject(signature "node n: Op(O.Modulo(flag, x));" "No matching native signature")
set(imports "")

equivalent(named [=[node n: Test(x > y) with {@[raw_name: "iB"] pin B: int;}]=]
    [=[node n: Test with {pin Test = 5; pin A: int = x; @[raw_name: "iB"] pin B: int = y;}]=])
equivalent(backward "node a: Identity(3) as v; node b: Identity(v) writes y;"
    [=[node a: Identity with {pin "pIn 0": int = 3; pout "pOut 0": int as v;}
       node b: Identity with {pin "pIn 0": int = v; pout "pOut 0": int writes y;}]=])
equivalent(explicit "node n: Identity(1); link n.pout[0] -> x;" "${copy} writes x; }")
reject(source "node n: Identity(x); link y -> n.pin[0];" "multiple producers")
set(pre "local loadingCount: float; local sizefactor: float;")
set(pair [=[node n: Identity with {pin "pIn 0": float = 9; add pin "Pin 1": float = 0;]=])
equivalent(base
    [=[node n: Identity with {pin "pIn 0": float = 9; add pin "Pin 1": float = 0;
       pout "pOut 0": float = 9 writes loadingCount; add pout "pOut 1": float writes sizefactor;}]=]
    "${pair} pout \"pOut 0\": float = 9; add pout \"pOut 1\": float;}
     link n.pout[0] -> loadingCount; link n.pout[1] -> sizefactor;")
set(pre [=[local a: CKWaveSound; local b: CKWaveSound; local c: CKWaveSound;
    node selectSound: "Parameter Selector" with {add in "In 2"; pin "pIn 0": CKWaveSound = a;
    pin "pIn 1": CKWaveSound = b; add pin "pIn 2": CKWaveSound = c; pout Selected: CKWaveSound as selected;}]=])
equivalent(sound "node n: Test(selected != none);"
    "node n: Test with {pin Test = 2; pin A: CKWaveSound = selected; pin B: CKWaveSound = none;}")
set(pre "local x: int;")
set(sw [=[node sw: "Switch On Parameter"(x, [9, -2]);]=])
set(slots [=[node sw: "Switch On Parameter" with {pin Test: int = x; pin "Pin 1": int = 9;
    add pin "Pin 2": int = -2; add out "Out 2";}]=])
equivalent(labels "${sw}" "${slots}")
reject(duplicate [=[node n: "Switch On Parameter"(x, [0, -0]);]=] "Duplicate switch label")
reject(empty [=[node n: "Switch On Parameter"(x, []);]=] "nonempty")
reject(outside [=[node n: "Switch On Parameter"(x, [2147483648]);]=] "int32|integer")

set(pre "in Go; out Hit; out Miss; local x: int;")
set(table "flow sw {case 9 -> Hit; case -2 -> _; default -> Miss;}")
set(edges "link sw.out[1] -> Hit; link sw.out[0] -> Miss;")
equivalent(table "${sw} link Go -> sw.in[0]; ${table}" "${slots} link Go -> sw.in[0]; ${edges}")
equivalent(fullTable "${slots} ${table}" "${slots} ${edges}")
equivalent(generated "generate bank for i in 0..1 { ${sw} }
    flow bank[0].sw {case 9 -> _; case -2 -> [Hit, Miss]; default -> _;}"
    "generate bank for i in 0..1 { ${slots} } link bank[0].sw.out[2] -> Miss; link bank[0].sw.out[2] -> Hit;")
equivalent(limits [=[node sw: "Switch On Parameter"(x, [-2147483648, 2147483647]);
    flow sw {case -2147483648 -> _; case 2147483647 -> Hit; default -> _;}]=]
    [=[node sw: "Switch On Parameter" with {pin Test: int = x; pin "Pin 1": int = -2147483648;
       add pin "Pin 2": int = 2147483647; add out "Out 2";} link sw.out[2] -> Hit;]=])
equivalent(actual [=[node sw: "Switch On Parameter" with {pin Test: int = x; pin "Pin 1": int = 9;
    add pin "Pin 80": int = -2; add out "Out 70";} flow sw {case 9 -> _; case -2 -> Hit; default -> _;}]=]
    [=[node sw: "Switch On Parameter" with {pin Test: int = x; pin "Pin 1": int = 9;
    add pin "Pin 80": int = -2; add out "Out 70";} link sw.out[2] -> Hit;]=])
reject(notSwitch "node sw: Nop; ${table}" "Switch On Parameter child")
reject(swapped "${sw} flow sw {case -2 -> _; case 9 -> _; default -> _;}" "Expected case 9")
reject(missing "${sw} flow sw {case 9 -> _; default -> _;}" "one arm per label")
reject(extra "${sw} flow sw {case 9 -> _; case -2 -> _; case 2 -> _; default -> _;}" "one arm per label")
reject(twice "${sw} ${table} ${table}" "Only one choice")
reject(reader "${sw} link sw.out[2] -> Hit; ${table}" "outside the choice")
reject(namedReader "${sw} ${table} link sw.out[\"None\"] -> Miss;" "outside the choice")
reject(subscriber "${sw} ${table} on sw.out[0] as listener { emit Hit; }" "outside the choice")
reject(successor "${sw} ${table} on Go as start {emit sw.in[0] then out[1] {emit Hit;}}" "outside the choice")
reject(exposed "${sw} expose sw.pin[2] as pin shared; ${table}" "cannot be exposed")
string(REPLACE "int = 9" "int = x" shared "${slots}")
string(REPLACE "int = x" "int" linked "${shared}")
equivalent(shared "${shared} ${edges}" "${linked} ${edges} link x -> sw.pin[0]; link x -> sw.pin[1];")
reject(shared "${shared} ${table}" "independent int32")
string(REPLACE "add out \"Out 2\";" "" unbalanced "${slots}")
reject(unbalanced "${unbalanced} ${table}" "one arm per label")
string(REPLACE "pin Test: int = x" "pin Test: float = 1.0" floating "${slots}")
reject(float "${floating} ${table}" "int test and label")

set(pre "in Go; local x: int; local y: int;")
set(producer "node n: Identity(x) as a; expose n.pout[0] as pout result;")
equivalent(exposed "${producer} node m: Identity(result) writes y;"
    "${producer} node m: Identity(a) writes y;")
equivalent(physical "${producer} node m: Identity(n.pout[0]) writes y;"
    "${producer} node m: Identity(a) writes y;")
equivalent(snapshot "node n: Identity(x) as a writes y; wire w: int = a; node m: Identity(w) writes x;
    on Go as h {let snap = y;}"
    [=[node n: Identity with {pin "pIn 0": int = x; pout "pOut 0": int as a writes y;}
       wire w: int = a; node m: Identity with {pin "pIn 0": int = w; pout "pOut 0": int writes x;}
       on Go as h {let snap = y;}]=])
reject(aliasWrite "${producer} node m: Identity(x); link m.pout[0] -> a;" "alias is read-only")
reject(nativeWrite "${producer} node m: Identity(x); link m.pout[0] -> n.pout[0];" "only the native")
reject(aliasDuplicate "${producer} link result -> y; link a -> y;" "duplicate publication")
reject(handler "${producer} on Go as h {let q = result;}" "not a register")
reject(snapshotScope "node n: Identity(q) writes y; on Go as h {let q = x;}" "not a constant")
reject(wireWrite "wire w: int = x; node n: Identity(x) writes w;" "Local or graph output")

set(imports [=[@[guid: guid"15151652-aeefffd5", version: 65535, variable: ["pin"], creates: ["pout"]]
    extern block Identity {in In; out Out; pin "pIn 0": float; pout "pOut 0": float;}]=])
reject(version "node n: Identity(x);" "supported prototype, version")
set(imports "block Identity {in In; out Out; pin X: int; pout Y: int;}")
reject(shadow "node n: Identity(x);" "supported prototype")
set(imports "import operations as O;")
equivalent(modulo "node n: Op(O.Modulo(x, 2)) writes y;"
    "node n: Op<Modulo> with {pin p1: int = x; pin p2: int = 2; pout res: int writes y;}")
equivalent(multiply "node n: Op(x * 2) writes y;"
    "node n: Op<Multiplication> with {pin p1: int = x; pin p2: int = 2; pout res: int writes y;}")
equivalent(divide "node n: Op(x / 2) writes y;"
    "node n: Op<Division> with {pin p1: int = x; pin p2: int = 2; pout res: int writes y;}")
reject(unaryPin [=[node n: Op(O."Square Root"(1.0)) with {pin p2: int;}]=] "typeless")
reject(ambiguousOp "node n: Op(1 + 2) as sum;" "ambiguous")
reject(extraOperand "node n: Op(O.Modulo(x, y, x));" "unary or binary")
set(pre "local sky: CK3dEntity; local mesh: CKMesh;")
equivalent(objects [=[node n: Op(O."Get Current"(sky)) as m writes mesh with {pin p2: none; pout res: CKMesh;}]=]
    [=[node n: Op<"Get Current"> with {pin p1: CK3dEntity = sky; pin p2: none; pout res: CKMesh as m writes mesh;}]=])

set(imports "const Five: int = 5;")
set(pre "")
equivalent(typedConstant "node n: Identity(Five) as v;"
    [=[node n: Identity with {pin "pIn 0": int = Five; pout "pOut 0": int as v;}]=])
equivalent(vector "node n: Identity(vec3(1, 2, 3)) as v;"
    [=[node n: Identity with {pin "pIn 0": vec3 = vec3(1, 2, 3); pout "pOut 0": vec3 as v;}]=])
reject(noTargets "node n: Identity(1) writes [];" "at least one destination")

set(imports "")
set(pre "local x: int; local y: int; graph inner {export inout local dst: int; pin readOnly: int;}")
set(explicit "node n: Identity with {pin[0]: int; pout[0]: int;} link x -> n.pin[0];")
set(local "link n.pout[0] -> y;")
set(remote [=[link n.pout[0] -> inner.local["dst"];]=])
equivalent(remoteFirst "node n: Identity(x) writes [inner.dst, y];" "${explicit} ${remote} ${local}")
file(SHA256 "${SCRATCH}/short.nms" first)
equivalent(localFirst "node n: Identity(x) writes [y, inner.dst];" "${explicit} ${local} ${remote}")
file(SHA256 "${SCRATCH}/short.nms" second)
if(first STREQUAL second)
    message(FATAL_ERROR "Publication order was lost across graph boundaries")
endif()
reject(qualifiedPin "node n: Identity(x) writes inner.readOnly;" "read-only")
reject(qualifiedRepeat [=[node n: Identity(x) writes [inner.dst, inner."dst"];]=] "duplicate publication")
reject(qualifiedLink "node n: Identity(x) writes inner.dst; ${remote}" "duplicate publication")

# Structural actions must emit exactly the existing slots, outputs and links,
# including the stack order of a fork. A behavior dispatcher would change all three.
set(imports "")
set(pre "in Run; out Yes; out No; local score: int = 0; local lives: int = 2; local active: bool;")
equivalent(actionBranch [=[
    flow on Run as choose { let ready = active; if !ready { emit No; } else { emit Yes; } }
]=] [=[
    node choose: "Binary Switch"(active);
    flow Run -> choose.in[0]; flow choose.out["False"] -> No; flow choose.out["True"] -> Yes;
]=])
equivalent(actionWrite [=[
    flow on Run as award {
        let bonus = lives * 100;
        score = score + bonus;
        if score > 0 { emit Yes; emit No; }
    }
]=] [=[
    node award: Op(lives * 100) as award_value_1;
    node award_step_2: Op(score + award_value_1) writes score;
    node award_step_3: Test(score > 0);
    flow Run -> award -> award_step_2 -> award_step_3.in[0];
    flow award_step_3.out["True"] -> [Yes, No];
]=])
equivalent(actionCapture [=[
    flow on Run as swap { let old = lives; lives = score; score = old; emit Yes; }
]=] [=[
    node swap: Identity(lives) as swap_value_1;
    node swap_step_2: Identity(score) writes lives;
    node swap_step_3: Identity(swap_value_1) writes score;
    flow Run -> swap -> swap_step_2 -> swap_step_3 -> Yes;
]=])
set(pre "${pre} graph hud { export inout local total: int; }")
equivalent(actionRemote "flow on Run as copy { hud.total = score; }"
                        "node copy: Identity(score) writes hud.total; flow Run -> copy.in[0];")
reject(actionScope "flow on Run as bad { let n = lives; n = 1; }" "cannot be reassigned")
reject(actionJoin "flow on Run as bad { if active { emit Yes; } emit No; }" "must end its path")
reject(actionAfterEmit "flow on Run as bad { emit No; lives = 1; }" "may follow")
reject(actionValue "flow on Run as bad { if lives { emit Yes; } }" "Conflicting types")
reject(actionEmpty "flow on Run as bad {}" "Empty flow action")
reject(actionUpdate "flow on Run as bad { update { lives = 0; } }" "terminal if")
reject(actionGate "flow on rise(active) as bad { emit Yes; }" "pulse source")
reject(actionCompound "flow on Run as bad { score += 1; }" "plain assignment")
reject(actionShadow "flow on Run as bad { let lives = score; emit Yes; }" "cannot hide")
reject(actionEscape "flow on Run as bad { let x = lives; score = x; } node leak: Identity(bad_value_1) writes score;" "private flow output")
reject(actionForward "flow on Run as bad { emit Yes; }" "direct flow")
