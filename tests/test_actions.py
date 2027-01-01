"""Source contracts through the public compiler and both runtime paths."""
from pathlib import Path
from tempfile import TemporaryDirectory
import json
import sys

from test_contracts import invoke


def contracts(directory, cli, unit, engine, data, registered):
    runs = []

    def script(body, declarations="", items=""):
        return f"""{declarations}
script Example {{
    in start; in stop; in go; out done; out missed;
    lifecycle(start:start, stop:stop);
    reg n:int=3; reg other:int=9;
    {items}
    on go {{ {body} emit done; }}
}}
"""

    def build(name, text, error=None, scenario=None):
        src = directory / (name + ".nmf")
        src.write_text(text)
        dst = src.with_suffix(".nms")
        log = invoke(cli, "compile", "--new", src, "-o", dst, success=not error)
        if error:
            assert error in log and "E_FLOW_SYNTAX" not in log and not dst.exists(), (name, log)
            assert ".nmf:" in log, log
            return
        if scenario:
            drive(src, scenario)
        return dst

    def drive(src, scenario):
        scn = src.with_suffix(".scn")
        scn.write_text("visit 1 0 start\nvisit 2 0 go\n" + scenario + "\n")
        runs.append(scn)

    record = "record Pair<T> { first:T; second:int; } "
    product = "make Pair<int>(second:other,first:n)"
    build("snapshot", script(f"let {{first,second:s}}={product}; n=s; other=first;", record),
          scenario="expect emits done\nexpect reg n 9\nexpect reg other 3")
    build("nested", script(f"n=First({product});", record +
          "operation First<T> { (p:Pair<T>)->T=p.first; }"), scenario="expect reg n 3")
    build("projection", script(f"n={product}.second;", record), scenario="expect reg n 9")
    build("ignoredFault", script("n=make Pair<int>(second:n/0,first:1).first;", record),
          scenario="expect fault yes\nexpect emits\nexpect reg n 3")
    build("payload", script(f"""n=match make Maybe::Some({product}) {{
        Some({{second,first:_}})=>second, Empty()=>1/0 }};""",
          record + "variant Maybe { Some(Pair<int>); Empty(); }"), scenario="expect reg n 9")
    for key, body, diagnostic in [
        ("duplicate", "let a=make Pair<int>(first:n,first:n);", "Duplicate record field"),
        ("missing", "let a=make Pair<int>(second:n);", "Missing record field"),
        ("unknown", f"let p={product}; n=p.absent;", "Unknown record field"),
        ("partial", f"let {{first}}={product};", "Missing field"),
        ("shadow", f"let {{first:n,second:_}}={product};", "shadowing"),
        ("nominal", f"let a:Other={product};", "Incompatible nominal"),
        ("range", "let p=make Pair<P>(first:11,second:0);", "Cannot prove refinement"),
    ]:
        build(key, script(body, record+"record Other {first:int;second:int;} refine P=int[0..=10];"),
              diagnostic)
    build("cycle", script("", "record R { next:R; }"), "Recursive")
    build("persist", script("", record, "reg p:Pair;"), "type arguments")

    change = record + """
action bump(inout v:int, read live:int, old:int) -> Pair<int> rejects {
    v = old+4;
    if live>10 { reject; }
    return make Pair<int>(second:live,first:old);
}
action forward(inout counter:int) -> Pair<int> rejects {
    let pair=call bump(old:counter,live:counter,v:inout counter) else {reject;}
    return pair;
}
"""
    call = "call forward(counter:inout n)"
    build("commit", script(f"let {{first,second}}={call} else {{return;}} n=first; other=second;", change),
          scenario="expect emits done\nexpect reg n 3\nexpect reg other 7")
    build("rejected", script(f"n=7; let result={call}; match result {{ "
          "Err(_) => {emit missed; return;} Ok({second,first:_}) => {other=second;} }", change),
          scenario="expect emits missed\nexpect fault no\nexpect reg n 11\nexpect reg other 9")
    build("discard", script(f"n=7;let _={call};", change),
          scenario="expect emits done\nexpect reg n 11")
    build("checked", script("let p=call bounded(x:n) else {return;}other=p;",
          "refine P=int[0..=10];action bounded(x:int)->P rejects {if x<0||x>10 {reject;}return x;}"),
          scenario="expect reg other 3")
    build("joined", script("let x=n;let v=make Side::Left();match v {"
          "Left()=>{if x<0||x>10{return;}} Right()=>{return;}} let y:P=x;other=y;",
          "variant Side {Left(); Right();} refine P=int[0..=10];"), scenario="expect reg other 3")
    scoped = "action f() rejects {}"
    build("armScope", script("let r=call f();match r {Ok(_)=>{let tmp=1;n=tmp;}Err(_)=>{}} "
          "let tmp=5;other=tmp;", scoped), scenario="expect reg n 1\nexpect reg other 5")
    build("ifScope", script("let r=call f();if let Ok(_) = r {let tmp=1;n=tmp;} "
          "let tmp=5;other=tmp;", scoped), scenario="expect reg n 1\nexpect reg other 5")
    build("armEscape", script("let r=call f();match r {Ok(_)=>{let tmp=1;}Err(_)=>{}} n=tmp;",
          scoped), "tmp")
    build("singleEscape", script("let v=make One::Only();match v {Only()=>{let tmp=1;}} n=tmp;",
          "variant One {Only();}"), "tmp")
    build("unselected", script("let r=call f();match r {Ok(_)=>{}Err(_)=>{n=absent;}}", scoped),
          "Unknown value")
    build("unknownGuard", script("call f() else {absent=1;return;}", scoped), "assignment target")
    build("absentOutput", script("call f() else {emit typo;return;}", scoped), "Unknown emit")
    build("reason", script("let r=call f();match r {Ok(_)=>{}Err(e)=>{if e==NotFound{n=1;}}}",
          scoped), "Wrong Result error")
    build("chosen", script(f"let result={call}; other=match result {{"
          "Err(_)=>1/0, Ok({second,first:_})=>second};", change),
          scenario="expect emits done\nexpect reg n 7\nexpect reg other 7")
    build("scalar", script("let n2=call sum(y:other,x:n); n=n2;",
          "action sum(x:int,y:int)->int{return x+y;}"), scenario="expect reg n 12")
    build("ignored", script("call zero(dst:write n);", "action zero(write dst:int){dst=0;}"),
          scenario="expect reg n 0")
    build("loop", script("call sum(dst:inout n);",
          "action sum(inout dst:int){for i in 1..=4 {dst=dst+i;}}"),
          scenario="expect emits done\nexpect reg n 13")
    build("early", script("let v=call seek(dst:inout n,x:other); other=v;", """
action seek(inout dst:int,x:int)->int {
    if x<7||x>10 {return 0;}
    for i in x..=10 {dst=dst+1; if i==9 {return dst;}}
    return 10;
}"""), scenario="expect emits done\nexpect reg n 4\nexpect reg other 4")
    build("reverse", script("call seek(dst:inout n) else {emit missed;return;}",
          "action seek(inout dst:int) rejects {for i in 3..0 step -1 {dst=dst+i;if i==2 {reject;}}}"),
          scenario="expect emits missed\nexpect reg n 8")
    build("unhandled", script("call fails(dst:write n,x:n) else {emit missed;return;}",
          "action fails(write dst:int,x:int) rejects {dst=x+1; dst=x/(x-x);}"),
          scenario="expect fault yes\nexpect emits\nexpect reg n 4")
    # A rejection that ends the handler never resumes a caller, so such a call
    # rejoins after its branches and keeps its loops. What follows a branch is
    # lowered once; the same action bound to a Result still takes every path.
    sweep = """
action sweep(inout dst:int,limit:int) rejects {
    for i in 0..COUNT {
        if i>=limit {reject;}
        if limit>i+6||limit<i+2 {dst=dst+i+1;}
    }
    dst=dst+100;
}"""
    guarded = script("call sweep(dst:inout n,limit:bound) else {emit missed;return;}", sweep,
                     "pin bound:int=9;")
    outcome = ("expect emits done\nexpect reg n 109\ninput bound 2\nvisit 3 0 go\n"
               "expect emits missed\nexpect fault no\nexpect reg n 111")
    short = build("rejoin", guarded.replace("COUNT", "4"), scenario=outcome)
    long = build("rejoinLong", guarded.replace("COUNT", "8"), scenario=outcome)
    assert long.stat().st_size < 2 * short.stat().st_size, (short.stat().st_size, long.stat().st_size)
    build("rejoinBound", script("let r=call sweep(dst:inout n,limit:bound);"
          "match r {Ok(_)=>{} Err(_)=>{emit missed;return;}}", sweep, "pin bound:int=9;")
          .replace("COUNT", "4"), scenario=outcome)
    build("rejoinNested", script("call walk(dst:inout n,first:bound) else {emit missed;return;}", """
action step(inout dst:int,x:int) rejects {
    if x>5 {if x>8 {reject;} dst=dst+1;}
    dst=dst+2;
}
action walk(inout dst:int,first:int) rejects {
    for i in 0..3 {call step(dst:inout dst,x:first+i) else {reject;}}
    dst=dst+50;
}""", "pin bound:int=6;"), scenario="expect emits done\nexpect reg n 62\ninput bound 7\n"
          "visit 3 0 go\nexpect emits missed\nexpect fault no\nexpect reg n 68")
    build("rejoinReturn", script("let v=call pick(dst:inout n,x:other) else {emit missed;return;} other=v;", """
action pick(inout dst:int,x:int)->int rejects {
    if x>100 {reject;}
    if x>5 {dst=dst+1;return 1;}
    dst=dst+2;
    return 2;
}"""), scenario="expect emits done\nexpect reg n 4\nexpect reg other 1")
    # A range keeps one body and leads back to its bound test, so the graph
    # has the same size whatever the trip count. The trips are paid for in
    # dequeues: the proven bound counts the body once per trip, nested ranges
    # multiply, and a bound over the saved allowance is refused.
    def ranged(name, body, items="", scenario=None):
        graph = build(name, script(body, items=items), scenario=scenario)
        report = json.loads(invoke(cli, "--format", "json", "compile", "--dry-run", "--new",
                                   graph.with_suffix(".nmf")))
        budget = report["schedule"]["private_budget"]
        assert budget["checked"] and budget["proven"], (name, budget)
        return report["objects"], budget["max_dequeues_per_graph"]

    few = ranged("rangeFew", "for i in 0..4 {n=n+i;}", scenario="expect emits done\nexpect reg n 9")
    many = ranged("rangeMany", "for i in 0..64 {n=n+i;}", scenario="expect emits done\nexpect reg n 2019")
    assert few[0] == many[0], (few, many)
    assert many[1] > few[1] and (many[1] - few[1]) % 60 == 0 and many[1] > 64, (few, many)
    guard = ranged("rangeGuard", "for i in 0..64 {if i<bound {n=n+i;}}", "pin bound:int=5;",
                   "expect emits done\nexpect reg n 13\ninput bound 40\nvisit 3 0 go\nexpect reg n 793")
    leave = ranged("rangeLeave", "for i in 0..64 {if i>=bound {emit missed;return;} n=n+i;}",
                   "pin bound:int=5;", "expect emits missed\nexpect reg n 13")
    assert guard[1] > 64 and leave[1] > 64, (guard, leave)
    ranged("rangeFault", "for i in 0..8 {other=other/(3-i); n=n+1;}",
           scenario="expect fault yes\nexpect emits\nexpect reg n 6")
    ranged("rangeDown", "for i in 6..=2 step -2 {n=n*10+i;}", scenario="expect emits done\nexpect reg n 3642")
    ranged("rangeSampled", "for i in other%4..(other%4+bound%5) {n=n+i;}", "pin bound:int=3;",
           "expect emits done\nexpect reg n 9")
    inner = ranged("rangeInner", "for i in 0..8 {n=n+1;}")
    outer = ranged("rangeNested", "for i in 0..8 {for j in 0..8 {n=n+i*j;}}",
                   scenario="expect emits done\nexpect reg n 787")
    assert outer[1] > 8 * inner[1] // 2, (inner, outer)
    full = ranged("rangeFull", "for i in 0..24 {for j in 0..24 {n=n+1;}}",
                  scenario="expect emits done\nexpect reg n 579")
    assert 7000 < full[1] <= 8001, full
    over = directory / "rangeOver.nmf"
    over.write_text(script("for i in 0..25 {for j in 0..24 {n=n+1;}}"))
    log = invoke(cli, "compile", "--new", over, "-o", over.with_suffix(".nms"), success=False)
    assert "E_FLOW_BUDGET: native graph Example needs a saved allowance of at least" in log, log
    assert not over.with_suffix(".nms").exists()
    # The language holds a kept range to 8000 trips; below that the dequeue
    # allowance decides. A bound read at run time needs a limit the check
    # can see: a conditional that holds the value to one, written in the
    # range or in a let before it.
    long = ranged("rangeLong", "for i in 0..600 {n=n+i;}", scenario="expect emits done\nexpect reg n 179703")
    assert long[0] == few[0] and many[1] < long[1] <= 8001, (few, many, long)
    stepped = ("expect emits done\nexpect reg n 13\ninput bound 150\nvisit 3 0 go\nexpect reg n 11188\n"
               "input bound 1000\nvisit 4 0 go\nexpect reg n 31088\ninput bound -3\nvisit 5 0 go\n"
               "expect emits done\nexpect reg n 31088")
    held = ranged("rangeHeld", "for i in 0..(bound>200 ? 200 : bound) {n=n+i;}", "pin bound:int=5;", stepped)
    named = ranged("rangeNamed", "let m=bound<200 ? bound : 200; for i in 0..m {n=n+i;}", "pin bound:int=5;",
                   stepped)
    assert held[1] < long[1] and named[1] < long[1], (held, named, long)
    ranged("rangeFloor", "for i in 200..(bound<190 ? 190 : bound) step -1 {n=n+1;}", "pin bound:int=5;",
           "expect emits done\nexpect reg n 13\ninput bound 195\nvisit 3 0 go\nexpect reg n 18")
    # A guard bounds a let, which cannot change after it, for a range that
    # names it: inside the guarded block, or after a block that leaves.
    quiet = stepped.replace("expect reg n 31088", "expect reg n 11188")
    ranged("rangeWithin", "let m=bound; if m<=200 {for i in 0..m {n=n+i;}}", "pin bound:int=5;", quiet)
    ranged("rangeAfter", "let m=bound; if m>200 {emit missed;return;} for i in 0..m {n=n+i;}", "pin bound:int=5;",
           "expect emits done\nexpect reg n 13\ninput bound 150\nvisit 3 0 go\nexpect reg n 11188\n"
           "input bound 1000\nvisit 4 0 go\nexpect emits missed\nexpect reg n 11188")
    for name, source, header in (("rangeLong", "for i in 0..600", "for index_1 in 0 .. 600 {"),
                                 ("rangeHeld", "bound>200", "for index_1 in 0 .. bound > 200 ? 200 : bound {"),
                                 ("rangeNamed", "let m=", "let saved_1 = bound < 200 ? bound : 200;"),
                                 ("rangeWithin", "if m<=200", "for index_1 in 0 .. saved_1 > 200 ? 200 : saved_1 {")):
        graph = directory / (name + ".nms")
        assert source in graph.with_suffix(".nmf").read_text()
        invoke(cli, "decompile", graph, "--lift", "-o", graph.with_suffix(".lift.nmf"))
        recovered = graph.with_suffix(".lift.nmf").read_text()
        assert header in recovered and "$flow." not in recovered, (name, recovered)
    for name, body, error in (
        ("rangeLimit", "for i in 0..8001 {n=n+1;}", "at most 8000 iterations"),
        ("rangeLoose", "for i in 0..(bound>200 ? bound : 200) {n=n+i;}", "at most 8000 iterations"),
        ("rangeElsewhere", "for i in 0..(other>200 ? 200 : bound) {n=n+i;}", "at most 8000 iterations"),
        ("rangeOpen", "for i in 0..bound {n=n+i;}", "at most 8000 iterations"),
        ("rangeUnguarded", "let m=bound; if m<=200 {n=0;} for i in 0..m {n=n+i;}", "at most 8000 iterations"),
        ("rangeWide", "let m=bound; if m<=9000 {for i in 0..m {n=n+i;}}", "at most 8000 iterations"),
    ):
        build(name, script(body, items="pin bound:int=5;"), error)
    # 8000 trips pass the language's limit and then exceed the allowance.
    most = directory / "rangeAllowance.nmf"
    most.write_text(script("for i in 0..8000 {n=n+1;}"))
    log = invoke(cli, "compile", "--new", most, "-o", most.with_suffix(".nms"), success=False)
    assert "E_FLOW_BUDGET: native graph Example needs a saved allowance of at least" in log, log
    # A bound that the path proves, by a refined type or a guard in an
    # action, reaches the range held to that limit. Only a loop that the
    # front end expands, one that can resume its caller after leaving early,
    # keeps the 64 trips.
    few_type = "refine Few=int[0..=200]; action few(x:int)->Few rejects {if x<0||x>200 {reject;} return x;}"
    refused = ("expect emits done\nexpect reg n 13\ninput bound 150\nvisit 3 0 go\nexpect reg n 11188\n"
               "input bound 1000\nvisit 4 0 go\nexpect emits missed\nexpect reg n 11188")
    build("rangeRefined", script("let m=call few(x:bound) else {emit missed;return;} for i in 0..m {n=n+i;}",
          few_type, "pin bound:int=5;"), scenario=refused)
    build("rangeGuarded", script("call fill(d:inout n,x:bound);",
          "action fill(inout d:int,x:int) {if x<=200 {for i in 0..x {d=d+i;}}}", "pin bound:int=5;"),
          scenario="expect emits done\nexpect reg n 13\ninput bound 150\nvisit 3 0 go\nexpect reg n 11188\n"
          "input bound 1000\nvisit 4 0 go\nexpect emits done\nexpect reg n 11188")
    scan = "action scan(inout d:int,x:int) rejects {for i in 0..(x>200 ? 200 : x) {if i==150 {reject;} d=d+i;}}"
    build("rangeLeft", script("call scan(d:inout n,x:bound) else {emit missed;return;}", scan, "pin bound:int=5;"),
          scenario="expect emits done\nexpect reg n 13\ninput bound 150\nvisit 3 0 go\nexpect emits done\n"
          "expect reg n 11188\ninput bound 1000\nvisit 4 0 go\nexpect emits missed\nexpect reg n 22363")
    # A loop that leaves its handler from inside, and an action that begins
    # with a loop, are read back as the loops they were written as.
    build("rangeFirst", script("call fill(d:inout n,x:bound) else {emit missed;return;}",
          "action fill(inout d:int,x:int) rejects {for i in 0..8 {d=d+i;} if x>200 {reject;}}", "pin bound:int=5;"),
          scenario="expect emits done\nexpect reg n 31")
    # So are an early exit under a second branch of the loop, a handler
    # that leaves from a branch with only part of what follows as its else,
    # and a value or a range end chosen by a test whose arm computes.
    build("leaveNested", script("for i in 0..8 {if i>=2 {if n>=bound {emit missed;return;} n=n+1;} n=n+i;}",
          items="pin bound:int=9;"),
          scenario="expect emits done\nexpect reg n 37\ninput bound 5\nvisit 3 0 go\nexpect emits missed")
    build("leaveElse", script("if n>=bound {emit missed;return;} else {n=n+1;} n=n+2;", items="pin bound:int=9;"),
          scenario="expect emits done\nexpect reg n 6")
    build("chosenEnd", script("for i in 0..(bound>2 ? 2 : bound%3) {n=n+i;}", items="pin bound:int=9;"),
          scenario="expect emits done\nexpect reg n 4")
    build("chosenLet", script("let m=bound>2 ? 2 : bound%3; n=n+m;", items="pin bound:int=9;"),
          scenario="expect emits done\nexpect reg n 5")
    for name, header in (("rangeLeft", " == 150 {\n"), ("rangeFirst", "for index_1 in 0 .. 8 {"),
                         ("rejoin", "for index_1 in "), ("rejoinLong", "for index_1 in "),
                         ("leaveNested", "return;\n                }\n                n = n + 1;"),
                         ("leaveElse", "} else {\n            n = n + 1;\n        }\n        n = n + 2;"),
                         ("chosenEnd", " .. bound > 2 ? 2 : bound % 3 {"),
                         ("chosenLet", " = bound > 2 ? 2 : bound % 3;")):
        graph = directory / (name + ".nms")
        invoke(cli, "decompile", graph, "--lift", "-o", graph.with_suffix(".lift.nmf"))
        recovered = graph.with_suffix(".lift.nmf").read_text()
        assert header in recovered and "$flow." not in recovered, (name, recovered)
        invoke(cli, "compile", graph.with_suffix(".lift.nmf"), graph, "-o", graph.with_suffix(".again.nms"))
        invoke(cli, "compare", graph, graph.with_suffix(".again.nms"))
    build("rangeResumed", script("let r=call scan(d:inout n,x:bound); match r {Ok(_)=>{} Err(_)=>{emit missed;return;}}",
          scan, "pin bound:int=5;"), "leaves its action early must be provably at most 64 iterations")
    build("conditional", script(f"if let Ok(p)={call} {{other=p.second;}}", change),
          scenario="expect reg other 7")
    build("variant", script("let q=make M::A(n); match q {B()=>{other=1/0;} A(x)=>{other=x;}}",
          "variant M { A(int); B(); }"), scenario="expect reg other 3")
    for key, decl, body, error in [
        ("noReturn", "action A(x:int)->int{if x>0 {return x;}}", "", "Missing action return"),
        ("cell", "action A(){let x=fetch(Missing[0].Id) else {return;}}", "", "Unknown extern array"),
        ("update", "action A(write x:int){x=0;}", "update {call A(x:write n);}", "assignments and if"),
        ("unbounded", "action A(x:int){for i in 0..x {return;}}", "", "at most 8000"),
        ("zeroStep", "action A(){for i in 0..1 step 0 {}}", "", "nonzero step"),
        ("cycleCall", "action A(){call B();} action B(){call A();}", "", "Recursive"),
        ("implicit", change, f"{call};", "Result binding"),
        ("lost", change, f"let r={call};", "must be matched"),
        ("unsafe", change, f"let r={call} else {{n=3;}}", "must terminate"),
        ("missingMode", change, "let r=call forward(counter:n);", "exact parameter mode"),
        ("missingArm", change, f"let r={call}; match r {{Err(_)=>{{}}}}", "exhaustive"),
        ("duplicateArm", change, f"let r={call}; match r {{Err(_)=>{{}} Err(_)=>{{}}}}", "one Ok"),
        ("hidden", change, f"let r={call}; let x=make Pair<int>(first:r,second:0);", "complete Result"),
        ("readonly", "action A(read x:int){x=1;}", "", "cannot write through read-only"),
        ("writeonly", "action A(write x:int){x=x+1;}", "", "write-only"),
        ("forwardRead", "action A(read x:int){call B(y:write x);} action B(write y:int){}",
         "", "cannot write through read-only"),
        ("copy", "action A(write x:int){}", "let a=n; call A(x:write a);", "requires a position"),
        ("capture", "action A()->int{return n;}", "", "Unknown value"),
        ("unit", "action A() rejects {}", "let r=call A(); match r {Ok(x)=>{}Err(_)=>{}}", "Ok(_)"),
        ("badReject", "action A(){reject;}", "", "rejects signature"),
    ]:
        build(key, script(body, decl), error)

    grouped = """
bundle Bindings { read initial:int; inout total:int; }
action inc(inout x:int){x=x+1;}
action adjust(bundle inputs:Bindings){
    call inc(x:inout inputs.total);
    inputs.total=inputs.total+inputs.initial;
}
action run(bundle forwarded:Bindings){call adjust(inputs:forwarded);}
"""
    client = script("call run(forwarded:slots);n=acc;", grouped,
                    "local acc:int=0;pin base:int=4;bundle slots:Bindings={initial:base,total:inout acc};")
    group_graph = build("group", client, scenario="expect reg n 5\nexpect emits done")
    flat = script("call adjust(total:inout acc,initial:base);n=acc;", """
action inc(inout x:int){x=x+1;}
action adjust(inout total:int,read initial:int){
    call inc(x:inout total);
    total=total+initial;
}""", "local acc:int=0;pin base:int=4;")
    ungrouped = build("ungrouped", flat, scenario="expect reg n 5\nexpect emits done")
    assert ungrouped.read_bytes() == group_graph.read_bytes()
    build("groupRead", client.replace("inout total", "read total"), "read-only")
    build("groupValue", client.replace("call run(forwarded:slots);", "let v=slots;"), "bundle cannot")
    build("wrongBundle", "bundle Other {read initial:int;inout total:int;}" +
          client.replace("slots:Bindings", "slots:Other"), "nominal bundle")
    build("groupWrite", client.replace("inout total", "write total").replace("total:inout", "total:write")
          .replace("inputs.total+inputs.initial", "inputs.initial"), "exceeds the available")
    build("pinBorrow", client.replace("n=acc;", "call inc(x:inout base);"), "exceeds the available")

    array = directory / "cells.nmf"
    array.write_text(script("let value=call fetch(index:0) else {emit missed; return;} n=value;", """
extern array Energy = object("Energy") { column Points:int; }
action fetch(index:int)->int rejects {
    let points=fetch(Energy[index].Points) else {reject;}
    store(Energy[index].Points,points+1) else {reject;}
    return points;
}"""))
    scn = array.with_suffix(".scn")
    scn.write_text("""rows Energy 1
cell Energy Points 0 8
visit 1 0 start
visit 2 0 go
expect saw read Energy.Points[0] -> Ok(8)
expect saw store Energy.Points[0] = 9 -> Ok
expect emits done
expect reg n 8
rows Energy 0
visit 3 0 go
expect emits missed
expect fault no
array Energy gone
visit 4 0 go
expect emits
expect fault yes
""")
    runs.append(scn)

    # P1-07. A bad row cannot suppress the arithmetic fault in the RHS.
    put = directory / "save.nmf"
    put.write_text(script("call store(row:-1,value:n,divisor:d) else {emit missed;return;}", """
extern array Energy = object("Energy") { column Points:int; }
action store(row:int,value:int,divisor:int) rejects {
    store(Energy[row].Points,value/divisor) else {reject;}
}""", "pin d:int=1;"))
    scn = put.with_suffix(".scn")
    scn.write_text("""rows Energy 0
visit 1 0 start
input d 0
visit 2 0 go
expect fault yes
expect emits
input d 2
visit 3 0 go
expect saw store Energy.Points[-1] = 1 -> Err(NotFound)
expect fault no
expect emits missed
""")
    runs.append(scn)

    ports = "in go; out done; pin amount:int=2; pout result:int=0;"
    signature = "interface Scale {" + ports + "}"
    impl = "block Twice implements Scale {" + ports + "on go {result=amount*2;emit done;} }"
    root = "script Forward=Twice;"
    original = build("twice", signature + impl + root)
    other = build("different", signature + impl.replace("amount*2", "amount+amount") + root)
    for name, changed in [("order", ports.replace("in go; out done;", "out done; in go;")),
                          ("default", ports.replace("=2", "=3")),
                          ("wrongType", ports.replace("pin amount:int=2", "pin amount:bool=true")),
                          ("wrongDirection", ports.replace("pin", "pout"))]:
        build(name, signature + impl.replace(ports, changed).replace("amount*2", "1") + root, "Interface port")
    build("instantiate", signature + "script G=Scale;", "not an instantiable block")
    build("portBinding", "interface I {pin feed:int;} block B implements I {"
          "graph X {pin p:int;} expose X.pin[0] as pin feed;} script G{node b:B;}")
    build("public", "interface I {export read src:int;} block B implements I {"
          "local n:int=0; export write src:int=n;} script G{}", "position or bundle mismatch")
    build("private", "record Hidden {x:int;} export action A(v:Hidden){} script G{}", "private type")
    build("direct", "interface X(write slot:int){in go;} action clear(write x:int){x=0;}"
          "block B(write slot:int) implements X{in go;on go{call clear(x:write slot);}}"
          "script G {local v:int=0; node b:B(slot:write v);}", "not a register")
    model = """interface Observe<T>(read current:T) where CaptureValue<T> {in go;out done;}
block Observer<U>(read current:U) implements Observe<U> where CaptureValue<U> {in go;out done; go->done;}
script G {local n:int=0;node one:Observer(current:n);node two:Observer(current:n);}"""
    build("model", model)
    build("restrict", model.replace("CaptureValue<U>", "Ordered<U>"), "strengthens")
    build("mode", model.replace("read current:U", "inout current:U"), "argument name, mode")
    module = directory / "library.nmf"
    module.write_text("export " + signature + " export " + record +
                      " export action double(x:int)->Pair<int>{return make Pair<int>(first:x,second:x);}")
    build("client", 'import "./library.nmf" as Lib; ' +
          impl.replace("Scale", "Lib.Scale").replace("result=amount*2;",
          "let p=call Lib.double(x:amount); result=p.first+p.second;") + root)
    module.write_text(signature)
    build("privateInterface", 'import "./library.nmf" as Lib; ' +
          impl.replace("Scale","Lib.Scale") + root, "private module")
    instance = build("isolated", """interface Counter<T>(seed:T) {in start; in stop; in tick; out first; out again;}
block B<U>(seed:U) implements Counter<U> {in start;in stop;in tick;out first;out again;
reg data:U=seed;reg seen:bool=false; lifecycle(start:start,stop:stop); on tick {if seen {emit again;}else {emit first;} seen=true;}}
script Forward {in start;in left;in right; out newItem;out next; node a:B<int>(seed:0);node b:B<int>(seed:0);
start->[a.start,b.start]; left->a.tick;right->b.tick; a.first->newItem; b.first->newItem; a.again->next;b.again->next;}""")
    def observe(graph, *inputs):
        normal, vm = [invoke(engine, data, "--visits", graph, mode, *inputs).splitlines()
                      for mode in ("normal", "vm")]
        assert normal[:-1] == vm[:-1]
        return [l.split("\t")[-1] for l in normal if l.startswith("send\t")]
    assert [v for v in observe(instance, "", "1", "1", "2", "2") if v in ("newItem", "next")] == [
        "newItem", "next", "newItem", "next"]
    for graph in (original, other):
        assert "done" in observe(graph, "")
    # Independent source reconstruction after erasing compile-time abstractions.
    snapshot = build("productLift", record + """script Forward {
        in start;in stop;in go;out done;pout n:int=0;pin a:int=4;pin b:int=2;
        on go {let {first,second:t}=make Pair<int>(second:b,first:a); n=first+t;emit done;}
    }""")
    for graph in (snapshot, original, group_graph):
        with TemporaryDirectory() as detached:
            dst = Path(detached) / "fresh.nmf"
            invoke(cli, "decompile", "--objects", "--lift", graph, "-o", dst)
            restored = dst.with_suffix(".nms")
            invoke(cli, "compile", "--new", dst, "-o", restored)
            assert restored.read_bytes() == graph.read_bytes(), graph

    library = Path(__file__).resolve().parents[1] / "library"
    # A separately pinned assembly, never the candidate's own refreshed bound.
    before, after = [directory / x / "main.nmf" for x in ("before", "after")]
    before.parent.mkdir()
    after.parent.mkdir()
    baseline = signature + impl + root
    before.write_text(baseline)

    def replace(candidate, error=None):
        after.write_text(candidate)
        dest = after.with_suffix(".nms")
        log = invoke(unit, "compile", "--library", library, "--against", before,
                     "-o", dest, after, success=not error)
        if error:
            assert error in log and not dest.exists(), log
        else:
            assert dest.is_file()
            dest.unlink()

    before.write_text(baseline.replace("emit done;", "let unused=2;emit done;"))
    replace(baseline.replace("Twice", "Alternative"))
    alias = directory / "alias.nms"
    alias.symlink_to(before)
    pinned = before.read_bytes()
    log = invoke(unit, "compile", "--library", library, "--against", before,
                 "-o", alias, after, success=False)
    assert "aliases a reference" in log and before.read_bytes() == pinned, log
    before.write_text(baseline)
    replace(baseline.replace("emit done;", "result=1;emit done;"), "synchronous prefix")
    replace(baseline.replace("amount*2", "amount/0"), "may-fault")
    replace(baseline.replace("emit done;", "let x=3;emit done;"), "cost")
    before.write_text(script(f"let r={call} else {{return;}} other=r.second;", change))
    replace(before.read_text().replace("return pair;", "reject;"), "reject")
    summary = invoke(unit, "effects", "--library", library, before)
    rows = [r.split("\t") for r in summary.splitlines() if r.startswith("main.nmf#Example\t")]
    events = [r[2] for r in rows]
    assert events.index("may-fault") < events.index("assign") < events.index("reject"), events
    assert events.count("read") == 3 and all(r[5].endswith("#Example.n") for r in rows if r[2]=="read"), rows
    assert rows[-2][2] == "cost" and int(rows[-2][3]) > 0
    before.write_text(script("call validate(pass:true) else {return;}",
          "action validate(pass:bool) rejects {if !pass {reject;}}"))
    replace(before.read_text().replace("pass:true", "pass:false"), "argument")
    before.write_text(script("n=1;", "action f(){}", "go -> missed;"))
    replace(before.read_text().replace("go -> missed;", "go -> missed delay visits(1);"), "schedule")
    before.write_text(script("call sum(dst:inout n);",
          "action sum(inout dst:int){for i in 1..=4 {dst=dst+i;}}"))
    summary = invoke(unit, "effects", "--library", library, before)
    assert "\trepeat\t4\t" in summary and "\tcost\tunknown" not in summary
    replace(before.read_text().replace("..=4", "..=5"), "repeat")
    # Compare independently linked plans before any target-specific transport
    # is selected. The generic call and the actual instance both matter.
    observe = """record Reading<T> {chapter:T;}
interface Observe<T>(read current:T) where CaptureValue<T> {
    in inspect:Reading<T>; out observed:Reading<T>;
}
block Observer<T>(read current:T) implements Observe<T> where CaptureValue<T> {
    in inspect:Reading<T>;out observed:Reading<T>;
    on inspect(let item) {emit observed(item);}
}
script G {
    in go:Reading<int>;out done:Reading<int>;local z:int=1;local other:int=1;
    node sink:Observer<int>(current:z);go -> sink.inspect;sink.observed -> done;
}"""

    def check_effect(source, candidate, error=None):
        before.write_text(source)
        after.write_text(candidate)
        log = invoke(unit, "effects", "--library", library, "--against", before, after,
                     success=not error)
        if error:
            assert error in log, log
        return log

    summary = check_effect(observe, observe.replace("Observer", "Other"))
    assert all("\t" + key + "\t" in summary for key in
               ("protocol", "bind", "specialize", "consume", "snapshot", "pending", "cancel"))
    check_effect(observe, observe.replace("chapter:T", "chapter /* label */ : T"))
    check_effect(observe, observe.replace("chapter:T", "lesson:T"), "layout")
    check_effect(observe, observe.replace("current:z", "current:other"), "prefix")
    check_effect(observe, observe.replace("sink.inspect;", "sink.inspect delay visits(1);"), "schedule")
    check_effect(observe, observe.replace("observed(item);", "observed(item);emit observed(item);"), "cost")
    check_effect(observe, observe.replace("observed(item);", "observed(make Reading<T>(chapter:current));"),
                 "prefix")

    # Same interface and success action, opposite rejection postcondition.
    removal = """interface Display {in go;out removed;}
action remove(row:int) rejects {if row<0 {reject;}}
block Life implements Display {in go;out removed;
    on go {if let Ok(_) = call remove(row:1) {emit removed;}}}
script G=Life;"""
    check_effect(removal, removal.replace("Life", "NewLife"))
    check_effect(removal, removal.replace("Ok(_)", "Err(_)"), "arm")

    # The same typed notification does not justify a different mutation,
    # even if both columns have the same representation.
    table = """schema Table for DataArray {lives:int at 0;}
object scores:DataArray {
    name:"Score"; columns:[{name:"first", type:int},{name:"second", type:int}]; rows:[[9,9]];
}
object lvl:Level {name:"Level";}
script G for &lvl {in go;out removed:int;view object data:Table=&scores;
    on go {if let Ok(_) = store(data[0].lives,0) {emit removed(1);}}
}"""
    summary = check_effect(table, table)
    assert "\tborrow\tdata\tobject\tmain.nmf#scores" in summary
    assert summary.index("\tpostcondition\t") < summary.index("\tsnapshot\t")
    check_effect(table, table.replace("Ok(_)", "Err(_)"), "arm")
    check_effect(table, table.replace("lives,0", "lives,1"), "postcondition")
    check_effect(table, table.replace("int at 0", "int at 1"), "schema")

    for key, src, error in [
        ("noValue", "script G {in x:int;on x {}}", "to receive"),
        ("discard", "script G {in x;on x(let _) {}}", "No payload"),
        ("noCapture", "script G {in x;out y:int;on x {emit y;}}", "requires a payload"),
        ("extra", "script G {in x;out y;on x {emit y(1);}}", "untyped"),
        ("typedStart", "script G {in x:int;in y;lifecycle(start:x,stop:y);}", "Lifecycle"),
        ("typedAny", "script G {in s;in e;in x:int;in y;lifecycle(start:s,stop:e);on any(x,y) {}}", "any/all"),
        ("typedRepeat", "script G {in x:int;on x(let _){}on x(let y) as b {}}", "already takes"),
        ("opaque", "script G {in x:str;on x(let _) {}}", "lifetime"),
        ("abstractOpaque", "interface I {out x:str;}script G {in go;}", "lifetime"),
        ("budget", "record R {" + "".join(f"f{i}:int;" for i in range(65)) +
         "} script G {in x:R;on x(let _) {}}", "word budget"),
        ("rawEvent", "script G {in a:int; out b; a -> b;}", "nominal payload"),
        ("recordEvent", "record A {x:int;} record B {x:int;} script G {in a:A;out b:B;a -> b;}", "nominal payload"),
        ("typedTemplate", "block F<T>{in a:T;out b:bool;a->b;}script G{in go;}", "nominal payload"),
        ("typedInterface", observe.replace("in inspect:Reading<T>;out", "in inspect:Reading<bool>;out")
         .replace("emit observed(item);", ""), "Interface port"),
        ("queuedTarget", observe, "persistent queued"),
        ("overlap", "script G {in go;pulse p:int;on go {emit p(1);emit p(1);}on p(let _) {}}", "single-flight"),
        ("delayed", "script G {in go;pulse p:int;pulse r:int;on go {emit p(1);}p -> r delay visits(1);"
         "on r(let _) {}}", "across saves"),
    ]:
        build("event_" + key, src, error)


    scratch = directory / "engine"
    scratch.mkdir()
    listing = directory / "run.list"
    listing.write_text("".join(str(p) + "\n" for p in runs))
    required = directory / "required"
    required.write_text("".join(p.stem + "\n" for p in runs))
    out = invoke(engine, data, scratch, listing, required, "")
    assert f"{len(runs)} agreed, 0 not lowered, 0 not driven, 0 failed" in out, out
    invoke(registered, data, scratch, listing)


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
