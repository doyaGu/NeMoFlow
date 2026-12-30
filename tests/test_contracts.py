"""Exercise the contracts grammar through public syntax, CLI and engine paths."""
from pathlib import Path
from subprocess import run, PIPE, STDOUT
import re
import sys
import tempfile


def invoke(*args, success=True):
    result = run(args, stdout=PIPE, stderr=STDOUT, text=True, timeout=40)
    assert (result.returncode == 0 if success else result.returncode > 0), (args, result.stdout[:1500])
    return result.stdout


def syntax(directory, corpus):
    file = directory / "example.nmf"

    def check(source, stage=None):
        file.write_text(source)
        out = invoke(corpus, "dump", file).split("[analyze]", 1)
        assert "stable=1\nfaithful=1" in out[0], (source, out[0][:1400])
        if stage:
            assert f"requires H{stage} " in out[1].splitlines()[1], out[1][:500]
        return out[1].split("[damage]", 1)[0]

    def reject(source, message, location=None):
        file.write_text(source)
        out = invoke(corpus, "dump", file).split("[format]", 1)[0]
        assert "line=" in out and "column=" in out and message in out, (source, out[:600])
        if location:
            assert f"E_FLOW_SYNTAX {location}:" in out, out[:600]

    expanded = check("script Fan { in start; out x; out y; start -> [x, y]; }")
    assert "link " not in expanded and expanded.index("start -> x;") < expanded.index("start -> y;"), expanded[:500]

    # Exercise complete author examples without maintaining parallel copies.
    docs = Path(__file__).resolve().parents[1] / "docs/syntax-proposal/handwritten"
    for page, declaration in (("screen-modes", "export block ScanModes("),
                              ("level-menu", "export block List("),
                              ("tutorial", "export action captionFor")):
        examples = re.findall(r"^```nmf\n(.*?)^```", (docs / (page + ".md")).read_text(), re.M | re.S)
        example, = (code for code in examples if declaration in code)
        check(example)

    reject("script G {\n    a -> b\n    in adjacent;\n}", "Expected ';'", "3:5")
    reject("script G {\n    on tick as { }\n}", "name", "2:16")
    reject("script G {\n    a -> b delay visits(0);\n}", "32767", "2:25")
    reject("script G {\n    activation x: y;\n}", "at least two", "2:20")
    reject("script G {\n    on tick { let x = call f(1); }\n}", "named", "2:30")

    check("script G { [a, b] -> x -> [y, z]; s -> { case -1 -> _; default -> z; } }")
    check("script G { activation x: y < z; x -> z delay visits(2) loops as again; }")
    check("script G { activation -> delay; flow -> dispatch; on tick { emit done; } }")
    check("bundle Targets { write x: int; inout y: int; }")
    check("script G { graph Inner(write d: int = outbox) with (Input: from m, Output: writes [a, z]) { } }")
    check("script G { node n: F(pin[0]: from a, pout[\"Last\"]: writes [b,c], r: write d, t: inout d); }")
    check("script G { operation n: Add(int,int) -> int with { pin[0] = i; pout[\"Last\"] writes [a,z]; } }")
    check("script G { pin p: int from a; expose p as pin P from m; }")
    check("script G { node n: X(a: writes, b: writes[0]); }")
    check("script G { bundle b: B = { a: write dst, b: inout src }; }")
    reject("script G { node n: X(x: writes [a,b+1]); }", "data endpoint")
    reject("script G { node n: X(x: inout &a); }", "data endpoint")
    reject("script G { node n: X(x[0]: y); }", "argument")
    reject("script G { operation n: A(int) -> int with { pin[x] = i; } }", "static operation")
    check('export record Reading<T> where CaptureValue<T> { value: T; row: int; }')
    check('export schema Modes for DataArray { id: int at 0; width: float at 1; label: str at 2; obj: Parameter<A.Type> at 3; }', 5)
    check('export interface Observe<T>(read current: T) where CaptureValue<T> { in inspect: Reading<T>; out observed: Reading<T>; export write y: int; export bundle model: M; }', 6)
    check('block Observer<T>(read current: T) implements I.Observe<T> where CaptureValue<T> { in inspect: Reading<T>; }', 6)
    check('script G { view object table: Tables.Modes = &World.menu; export view read rows: Tables.Rows = data.raw; }', 5)
    check('script G { in ping: Record<int>; pulse p: int; out done: int; }', 6)
    check('action reset() rejects { return; }')
    check('export interface Scale(inout x:int) {in go; out done; pin amount:int=2; pout result:int;}')
    reject("interface F { node child: B; }", "interface member")
    reject("schema S for DataArray { id: bool at 1; }", "Parameter")
    reject("action f(x: int = 1) { }", "Expected ')'")
    reject("script G { view object t: S = raw; }", "Expected '&'")
    check('export action readFirstMode(object modes: Tables.Modes) -> Reading<int> rejects { let id = read(modes[0].id) else { reject; }; return make Reading<int>(value: id, row: 0); }')
    check('script G { on select { let {value: x, row} = call Display.readFirstMode(modes: rows) else { return; }; } }')
    check('script G { on e { match (r) { Ok({value: x, row: _}) => { write(t[0].column, x) else { return; }; } Err(_) => { return; } } } }')
    check('script G { on ping(let {row, revision: _}) as test { emit child.show(make Msg(id: row)); } }', 6)
    check('script G { on e { let r = match (x) => { Ok({id}) => id; Err(_) => 0; }; } }')
    check('script G { on e { let v = make A.T<int>(x: 3).x; } }')
    check('script G { on e { let v = read(table[row, field]); } }', 5)
    check('script G { on x.out[0](let y) { emit dest.in[1](y); } }', 6)
    check('script G { on e { if let Ok(v) = call test(x: write dst) { return; } } }')
    check('action set(inout storage: S) rejects { storage.a = 3; call f(x: inout storage.a) else { reject; }; }')
    check('script G { on "any"(let _) { emit "all"(1); } }', 6)
    check("script G { on e { write = 2; let t = make Maybe<int>::Some(1); } }")
    reject("script G { on e { let x = y else { return; }; } }", "guard")
    reject("script G { on e { let x = call f(1); } }", "named")
    reject("script G { on e { let x = make R(a: 1, 2); } }", "unquoted")
    reject("script G { on e { match (a) { Ok(x) => x; } } }", "Expected '{'")
    reject("script G { on e { emit p(1,2); } }", "Expected ')'")
    reject("script G { on any(let x) {} }", "single pulse")
    reject("script G { on x(let {}) {} }", "name")
    reject("action f() { emit done; }", "synchronous")
    reject("script G { on e { reject; } }", "action")
    check('overlay Bridge for script("Script") { ref old: edge = edge(a.out[0], b.in[0], initial_delay: -2, current_delay: 4, file_id: 3); delete old; graph G { in a; out b; a -> b; } }', 7)
    check('script G { fsm Mode(initial: Ready) { state Ready { on x { return; } on y as handler { return; } } } }')
    check('inline block B(source a, sink b) { a -> b; }')
    check('inline block B(source a, sink b) { on a { emit b; } }')
    check('script G { in a; out b; a -> b; on a { emit b; } }')
    check('script G { on x { if a < b { write = writes[0]; } } }')
    check('script G { in start; out done; activation start: relay.in[0] < child.enter; }')
    check('script G { on e { let x = match (y) => { A(a) => a; }; } }')
    check('script G { on tick { let v = read(table[0].id) else {return;}; } }')
    check('script G { "on" -> next; frame -> next; node n: B(x: writes "Root local", y: writes &"Root local"); }')
    check('inline block Join(source start, sink done) { activation start: a < b; start -> [a,b]; }')
    check('script G { in start; pulse p; start -> p; }')
    check('overlay Edit for script("Game") { a -> b; }', 7)
    reject('overlay Edit for script("Game") { ref x: edge = edge(a,b,file_id:0); }', "file ID")
    reject('overlay Edit for script("Game") { ref x: edge = edge(a,b,current_delay:32768); }', "signed 16-bit")
    reject('overlay Edit for script("Game") { ref x: edge = edge(a,b,file_id:2,file_id:3); }', "repeated")
    reject('script G { on tick { a -> b; } }', "graph body")
    reject('script G { a.pin[1] -> b; }', "named arguments")
    reject('script G { a -> b -> { default -> done; } }', "intermediate")
    reject('script G { fsm M(initial: S) { state S { a -> b; } } }', "graph body")
    reject('script G { on old(tick) {} }', "event")
    reject('script G { a -> b delay 1; }', "visits")
    reject('script G { a -> b delay visits(32768); }', "32767")
    reject('script G { on e { let v = x[i, field]; } }', "Expected ']'")
    for word in ("link", "flow", "enqueue", "dispatch"):
        reject(f"script G {{ {word} x -> y; }}", "bare arrow")
    for bad, message in (
        ("x -> y delay visits(0);", "32767"),
        ("a -> [x,y] -> z;", "intermediate"),
        ("x -> y as ; in z;", "name"),
        ("activation x: a;", "at least two"),
        ("x -> { case 1 -> a; }", "default"),
        ("x -> a -> b loops;", "single arrow"),
        ("on tick as { }", "name"),
    ):
        reject("script G { " + bad + " }", message)


def runtime(directory, cli, engine, data, unit, interpreter):
    rebuilt = directory / "detached"
    rebuilt.mkdir()
    runs = []
    counter = """script Count {
        in start; in stop; in tick; out done;
        lifecycle(start: start, stop: stop);
        reg count: int = 0;
        on tick { count = count + 1; if count == 2 { emit done; } }
    }"""
    for stem, text in (("route", "script Forward { in start; out done; start -> done; }"),
                       ("count", counter), ("named", counter.replace("tick {", "tick as bump {"))):
        source = directory / (stem + ".nmf")
        graph = source.with_suffix(".nms")
        lifted = directory / ("lift-" + source.name)
        source.write_text(text)
        invoke(cli, "compile", "--new", source, "-o", graph)
        anchored = directory / ("anchored-" + source.name)
        invoke(cli, "decompile", "--lift", "--inline-raw", graph, "-o", anchored)
        printed = invoke(unit, "format", anchored)
        anchored.write_text(printed)
        assert invoke(unit, "format", anchored) == printed
        invoke(cli, "compile", anchored, graph, "-o", anchored.with_suffix(".nms"))
        assert graph.read_bytes() == anchored.with_suffix(".nms").read_bytes()
        invoke(cli, "decompile", "--objects", "--lift", graph, "-o", lifted)
        code = lifted.read_text()
        assert ("start -> done;" if stem == "route" else "on tick") in code, code
        isolated = rebuilt / source.name
        isolated.write_text(code)
        again = isolated.with_suffix(".nms")
        invoke(cli, "compile", "--new", isolated, "-o", again)
        assert again.read_bytes() == graph.read_bytes()
        if stem == "route":
            for path in (graph, again):
                invoke(engine, data, "--forward", path)
        else:
            for path in (source, isolated):
                scenario = path.with_suffix(".scn")
                scenario.write_text("""visit 1 0 start
expect emits
visit 2 0 tick
expect emits
expect reg count 1
visit 3 0 tick
expect emits done
expect reg count 2
visit 4 0 stop tick
expect emits
expect reg count 2
""")
                runs.append(scenario)
                scenario.with_suffix(".trace").write_text("""# visit 1 0 start
write count = 0
# visit 2 0 tick
write count = 1
# visit 3 0 tick
write count = 2
emit done
# visit 4 0 stop tick
""")
    assert (directory / "count.nms").read_bytes() == (directory / "named.nms").read_bytes()
    invalid = directory / "invalid.nmf"
    for text, diagnostic in (
        ("script G { in a; in b; in start; in stop; lifecycle(start:start,stop:stop); "
         "reg n: int; on a {n=1;} on b {n=2;} }", "E_FLOW_RTL_CONFLICT"),
        ("script G { pin x: int; pout y: int; x -> y; }", "named arguments"),
        ("script G { in a; on a {} on a {} }", "already takes"),
        ("script G { in a; out b; a -> b as one; a -> b; }", "Parallel paths"),
        ("script G { in a; out b; a -> b; } record R { v: int; v: int; }", "Duplicate record field"),
    ):
        invalid.write_text(text)
        out = invalid.with_suffix(".nms")
        log = invoke(cli, "compile", "--new", invalid, "-o", out, success=False)
        assert diagnostic in log and not out.exists(), log
    mixed = directory / "mixed.nmf"
    mixed.write_text("""script Forward {
        in start; in stop; in tick; out done; out observed;
        lifecycle(start: start, stop: stop);
        tick -> done;
        on tick { emit observed; }
    }""")
    invoke(cli, "compile", "--new", mixed, "-o", mixed.with_suffix(".nms"))
    invoke(engine, data, "--forward", mixed.with_suffix(".nms"))
    scratch = directory / "engine"
    scratch.mkdir()
    listing = directory / "run.list"
    listing.write_text("".join(str(p) + "\n" for p in runs))
    required = directory / "required"
    required.write_text("count\nnamed\n")
    invoke(interpreter, "check", listing)
    out = invoke(engine, data, scratch, listing, required, "")
    assert "4 agreed, 0 not lowered, 0 not driven, 0 failed" in out, out


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        (syntax if len(sys.argv) == 2 else runtime)(Path(tmp), *sys.argv[1:])
