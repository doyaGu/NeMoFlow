"""Component contracts. Inspect reloaded graph data independently of source summaries."""
from pathlib import Path
from tempfile import TemporaryDirectory
import os
import sys

from test_contracts import invoke


def contracts(directory, cli, unit, engine, data):
    library = Path(__file__).resolve().parents[1] / "library"
    os.environ["NMF_LIBRARY_DIR"] = str(library)

    def build(name, text, error=None, at=None):
        source = directory / (name + ".nmf")
        graph = source.with_suffix(".nms")
        source.write_text(text)
        log = invoke(cli, "--library", library, "compile", "--new", source, "-o", graph, success=not error)
        if error:
            assert error in log and "E_FLOW_SYNTAX" not in log and not graph.exists(), (name, log)
            if at:
                prefix = text[:text.index(at)]
                line = prefix.count("\n") + 1
                column = len(prefix.rsplit("\n", 1)[-1]) + 1
                assert f":{line}:{column})" in log, (name, log)
        else:
            return graph

    def edges(graph):
        rows = invoke(engine, data, "--data-edges", graph)
        return {ident: (name, kind, ports) for ident, name, kind, *ports in
                (r.split("\t") for r in rows.splitlines())}

    def ids(rows, *names):
        for name in names:
            ident, = [i for i, row in rows.items() if row[0] == name]
            yield ident

    grant = """block Grant(write x: int) {}
        script Main { local score: int = 0; node stage: Grant(x: write score); }"""
    build("empty", grant)
    build("implicit", grant.replace("write score", "score"), "requires write")
    build("cannotRead", grant.replace("{}", "{ in next; on next { let v = x; } }"), "write-only")
    build("constant", grant.replace("local score", "pin score"), "read-only")
    build("narrow", grant.replace("{}", "{ node b: B(n: inout x); }") +
          "block B(inout n: int) {}", "write-only")
    build("readonly", grant.replace("write x", "read x").replace("write score", "score")
          .replace("{}", "{ node b: B(n: write x); }") + "block B(write n: int) {}", "read-only")
    build("wrongType", grant.replace("int = 0", "bool = false"), "requires exactly")
    build("implicitInout", grant.replace("write x", "inout x").replace("write score", "score"),
          "requires inout")
    build("wireIsNotStorage", grant.replace("local score", "wire score"), "position")
    build("bundleMode", """bundle Targets { write score: int; }
        script Main { local v: int; bundle t: Targets = {score: v}; }""", "binding mode")

    for name, clause, expected in (
            ("innerFirst", "internal, outside", ["internal", "score"]),
            ("outerFirst", "outside, internal", ["score", "internal"])):
        graph = build(name, """block B(write outside: int) {
                local internal: int;
                pout result: int writes [ORDER];
            }
            script Main { local score: int; node b: B(outside: write score); }""".replace("ORDER", clause))
        rows = edges(graph)
        result, = ids(rows, "result")
        assert rows[result][2] == list(ids(rows, *expected)), rows

    exposed = edges(build("exposed", """script Outer {
        local sink: int;
        graph Stage {
            graph Leaf { pout Result: int = 21 writes internal; local internal: int; }
            expose Leaf.pout[0] as pout StageResult;
        }
        expose Stage.pout[0] as pout PublicResult writes sink;
    }"""))
    assert [r[2] for r in exposed.values() if r[1] == "output"] == [list(ids(exposed, "internal", "sink"))]
    bundle = edges(build("bundle", """bundle Targets { write score: int; }
        block Forward(bundle targets: Targets) { pout result: int = 0 writes targets.score; }
        script Publishing {
            graph Stage { pout Result: int = 0; }
            bundle awards: Targets = {score: write Stage.pout[0]};
            node forward: Forward(targets: awards);
        }"""))
    first, last = ids(bundle, "result", "Result")
    assert bundle[first][2] == [last] and first != last
    diamond = edges(build("diamond", """script D {
        local d: int; pout a: int writes [b,c]; pout b: int writes d; pout c: int writes d;
    }"""))
    a, b, c, d = ids(diamond, "a", "b", "c", "d")
    assert diamond[a][2] == [b, c] and diamond[b][2] == diamond[c][2] == [d]
    publish = build("publish", """script D {
        local shared: int; local middle: int; local tail: int;
        pout rootValue: int writes [left, second, right, tail];
        pout left: int writes shared; pout second: int writes middle;
        pout right: int writes shared; pout incompatible: str = "";
    }""")
    invoke(engine, data, "--data-publication", publish)
    build("duplicate", "script S { local v:int; pout a:int writes [v,v]; }", "duplicate publication")
    build("publishCycle", "script S {pout a:int writes b; pout b:int writes a;}", "cyclic parameter output")
    build("pullCycle", "script S {pin a:int from b; pin b:int from a;}", "cyclic parameter reference")
    build("opSlot", """import operations as O;
        script S {local a:int; operation plus: O.Addition(int,int) -> int with {
            pin[0] from a; pin["Pin 0"] from a;
        }}""", "Duplicate operation slot")

    shared = edges(build("shared", """script S {
        pin Source: int = 7;
        pin Tap: int from Source;
        pin Published: int from First.pin[1];
        graph First with (Input: Tap) { pin Input:int; pin Alias:int from Input; }
    }"""))
    chain = list(ids(shared, "Published", "Alias", "Input", "Tap", "Source"))
    assert all(shared[x][2] == [y] for x, y in zip(chain, chain[1:])), shared

    feedback = """import operations as O;
        script S { local total:int; local amount:int = 1; pout snapshot:int = 0;
            graph Relay with (value: snapshot) { pin value:int; pin next:int from value; }
            expose Relay.pin["next"] as pin feed;
            operation accumulate: O.Addition(int,int) -> int with {
                pin[0] from total; pin[1] from amount; pout[0] writes total;
            }
            operation publish: O.Addition(int,int) -> int with {
                pin[0] from feed; pin[1] from amount; pout[0] writes snapshot;
            }
        }"""
    rows = edges(build("stored", feedback))
    total, amount, snapshot, value, forward = ids(rows, "total", "amount", "snapshot", "value", "next")
    assert rows[forward][2] == [value] and rows[value][2] == [snapshot]
    a, b = (row[2] for row in rows.values() if row[1] == "operation")
    assert [rows[i][2] for i in a + b] == [[total], [amount], [total], [forward], [amount], [snapshot]]
    build("opCycle", feedback.replace("from total;", "from accumulate.pout[0];"), "cyclic parameter")

    cross = """script S { local x:float=1; local y:float;
        node n:Threshold(pin["X"]:x, pout["X"]:writes y); }"""
    rows = edges(build("cross", cross))
    x, y = ids(rows, "x", "y")
    assert [r[1:] for r in rows.values() if r[0] == "X"] == [("input", [x]), ("output", [y])]
    build("ambiguous", cross.replace('pout["X"]', 'X'), "Ambiguous component", at="X:writes")
    build("duplicateSlot", cross.replace('pout["X"]', 'pin[0]'), "Duplicate binding", at="pin[0]")
    build("mode", cross.replace('writes y', 'y'), "requires writes", at="y);")
    build("sameOutputTwice", """script S {
        local x:float=1; local a:float; local b:float;
        node n:Threshold(pin["X"]:x, pout["X"]:writes a) with { pout X:float writes b; }
    }""", "Duplicate binding")
    build("sameInputTwice", """script S {
        local x:float=1; node n:Threshold(pin["X"]:x) with { pin X:float=2; }
    }""", "Duplicate binding")
    forward = """block B(write x:int) {export write y:int=x;}
        script S {local n:int; local v:int; node c:Identity(v) writes b.y; node b:B(x:write n);}"""
    build("cannotForward", forward.replace("write x", "read x").replace("write n", "n"), "read-only")
    build("circularAlias", """script S {graph G {export read x:int=y;export read y:int=x;} pin p:int from G.x;}""", "cyclic alias")
    build("unusedGrant", """block W(write dst:int){} script S {
        graph G {in t; pout v:int; on t {v=1;}} node w:W(dst:write G.v);
    }""", "read-only")
    forwarded = edges(build("beforeProvider", forward))
    n, out = ids(forwarded, "n", "pOut 0")
    assert forwarded[out][2] == [n]
    borrowed = edges(build("beforeReader", """
        block B(read x:int) {export read y:int=x;}
        script S {local n:int;pin p:int from b.y;node b:B(x:n);}"""))
    n, tap = ids(borrowed, "n", "p")
    assert borrowed[tap][2] == [n]
    reused = edges(build("inline", """
        inline block B(write x:int){local y:int=3;node c:Identity(y) writes x;}
        script S {local a:int;inline b:B(x:write a);}"""))
    source, dest, pin, out = ids(reused, "y", "a", "pIn 0", "pOut 0")
    assert reused[pin][2] == [source] and reused[out][2] == [dest]
    same_slot = edges(build("independentGrants", """
        block A(write x:int,read y:int){node cp:Identity(y) writes x;}
        script S {local a:int; node a1:A(x:write a,y:a);}"""))
    a, pin, out = ids(same_slot, "a", "pIn 0", "pOut 0")
    assert same_slot[pin][2] == same_slot[out][2] == [a]
    build("private", "script S {graph G {local a:int;} pin tap:int from G.local[0];}", "private slot")
    build("twoSources", """script S {pin x:int; graph Y with (a:x){pin b:int;pin a:int from b;} }""",
          "explicit source")
    build("exposeValue", """block B { graph G {pin p:int;} expose G.pin[0] as pin visible; }
        script S {node n:B(visible:3);}""")
    # Only independent evidence may select a specialization. Port
    # spelling, defaults on actual pins and destinations do not infer T.
    for name, text in (
        ("untyped", "block B<T>{pin x:T;} script S {node n:B(x:5);}"),
        ("sink", "block B<T>{pin x:T;} script S {local a:int;node n:B(x:a);}"),
        ("give", "block B<T>{pout x:T;} script S {local a:int;node n:B(x:writes a);}"),
        ("put", "block B<T>(write x:T){} script S {local a:int;node n:B(x:write a);}"),
    ):
        build(name, text, "Undetermined type argument")
        build(name + "Explicit", text.replace("n:B(", "n:B<int>("))
    for literal in ('key("Esc")', 'message("Menu_Click")'):
        build("staticLiteral", "block B(n:int){} script S {node n:B(n:" + literal + ");}", "must be int")
    build("root", "block B {pin x:int;} script S = B(x:3);")
    module = directory / "block.nmf"
    module.write_text("export block B<T>(read data:T) {pin x:T; pout y:T;}")
    generic = """import "./block.nmf" as M;
        script S {local v:int=3; node n:M.B(data:v,x:v,y:writes v);}"""
    by_name = build("byName", generic)
    indexed = build("indexed", generic.replace("data:v,x:v,y:writes v", 'pout[0]:writes v,pin["x"]:v,data:v'))
    assert by_name.read_bytes() == indexed.read_bytes()
    build("conflicting", generic.replace("node n", "local b:bool; node n").replace("writes v", "writes b"),
          "same type")

    def reads(name):
        out = invoke(unit, "effects", "--library", library,
                     directory / (name + ".nmf"))
        return [(r[1].split("#")[-1], r[3], r[5].split("#")[-1])
                for r in (line.split("\t") for line in out.splitlines()[1:]) if r[2] == "read"]

    # Check the effects against physical inputs, never against alias spellings alone.
    score = edges(build("score", """script Score {local a:int=6; local b:int=7; local sink:int; local result:int;
        node one: Identity(a) as selected;
        node two: Identity(b) as hits writes sink;
        node times: Op(selected * hits) writes result with { pout res:int; }
        }"""))
    assert reads("score")[-2:] == [("Score.times", "selected", "Score.one.pout[0]"),
                                  ("Score.times", "hits", "Score.two.pout[0]")]
    p1, p2, sink = ids(score, "p1", "p2", "sink")
    first, second = [i for i in score if score[i][0] == "pOut 0"]
    assert score[p1][2] == [first] and score[p2][2] == [second] and score[second][2] == [sink]

    screen = edges(build("screen", """import operations as O; script Modes { local a:int=5; local b:int=6; local x:float; local y:float;
        wire convertH:float = O.Convert(height);
        wire convertW:float = O.Convert(width);
        node h: Identity with {pin "pIn 0":int from a; pout "pOut 0":int as height;}
        node w: Identity with {pin "pIn 0":int from b; pout "pOut 0":int as width;}
        node hh: Identity(convertH) writes y;
        node ww: Identity(convertW) writes x;
        }"""))
    assert reads("screen")[:2] == [("Modes.convertH", "height", 'Modes.h.pout["pOut 0"]'),
                                   ("Modes.convertW", "width", 'Modes.w.pout["pOut 0"]')]
    height, width, _, _ = [i for i in screen if screen[i][0] == "pOut 0"]
    sources = [(screen[a][2], screen[b][2]) for _, k, (a, b, _) in
               (row for row in screen.values() if row[1] == "operation")]
    assert sources == [([height], ["0"]), ([width], ["0"])]

    life = edges(build("life", """block Lose(write lives:int, inout xPos:int) {
        local n:int=2;local offset:int=1;
        node get:Identity(n) as result writes lives;
        node test:Test(result >= 0);
        node sub:Op(xPos - offset) writes xPos; }
        script Main {local count:int;local x:int;node lose:Lose(lives: write count,xPos:inout x);}"""))
    count, x, original, test, left, result = ids(life, "count", "x", "pOut 0", "A", "p1", "res")
    assert life[original][2] == [count] and life[test][2] == [original]
    assert life[left][2] == life[result][2] == [x]
    clear = edges(build("clear", """script Scores {
        local a:int; local b:int; local c:int; local d:int;
        node clear:Identity(0) writes [b,a,d,c];
    }"""))
    assert [r[2] for r in clear.values() if r[1] == "output"] == [list(ids(clear, "b", "a", "d", "c"))]

    parameter = """object store: Parameter {name:"Value";guid:guid"5a5716fd-44e276d7";value:"0";}"""
    joint = """block Reader(read n:int){pin borrowed:int from n;}
    block Writer(write dst:int){local initial:int=5;node cp:Identity(initial) writes dst;}
    script S {local x:int;local y:int;
    pin direct:int from &store;
    node r: Reader(n:&store);
    node w: Writer(dst:write &store);
    pout published:int writes [x,&store,y];
    }"""
    rows = edges(build("parameter", parameter + joint))
    store, direct, borrowed, out, x, y, published = ids(
        rows, "Value", "direct", "borrowed", "pOut 0", "x", "y", "published")
    assert rows[direct][2] == rows[borrowed][2] == rows[out][2] == [store]
    assert rows[published][2] == [x, store, y]
    imported = directory / "positions.nmf"
    imported.write_text("export " + parameter)
    use = 'import "./positions.nmf" as P; ' + joint.replace("&store", "&P.store")
    build("notMounted", use, "not mounted")
    linked = edges(build("mounted", use.replace("import", "mount")))
    assert linked == rows
    mixed = edges(build("mixed", parameter + """
        script W {export inout local x:int;}
        script S {local y:int; pout v:int writes [W.x,&store,y];}"""))
    v, = ids(mixed, "v")
    assert mixed[v][2] == list(ids(mixed, "x", "Value", "y"))
    build("repeated", parameter + """script S {export write sink:int=&store;
          local x:int; node n:Identity(x) writes [sink,&store];}""", "duplicate publication")
    build("ordinary", "object g:Group {} script S {pout x:int writes &g;}", "assembled Parameter")
    build("payload", parameter + "script S {pout x:bool writes &store;}", "payload type")
    build("exclusive", """script S {local x:int; graph C {pout v:int; in tick;on tick {v=0;}}
          node n:Identity(x) writes C.v;}""", "read-only")
    build("deadArm", "script S {wire v:bool=false && (8/0==4);}", "divide by zero")
    build("overflow", "script S {local a:int; local b:int; wire v:int=a+b;}", "overflow int32")

    member = """script Forward {
        in tick; out done;
        graph n { export local a:int=42; }
        on tick { let v=n.a; if v==42 && v>1 {emit done;} }
    }"""
    capture = """block B(inout n:int) {
        in tick; out done;
        on tick { let v=n; if v==42 {emit done;} }
    }
    script Forward {
        in tick; out done; local a:int=42;
        node b:B(n:inout a);
        tick -> b -> done;
    }"""
    read = capture.replace("inout n", "read n").replace("inout a", "a")
    for name, text in (("member", member), ("inout", capture), ("read", read)):
        for named in ("", " as check"):
            graph = build(name + ("Named" if named else ""), text.replace("on tick", "on tick" + named))
            rows = edges(graph)
            source, = ids(rows, "a")
            assert sum(k == "input" and src == [source] for _, k, src in rows.values()) == 1
            invoke(engine, data, "--forward", graph)
    alias = edges(build("alias", """script S {in tick;out done;local a:int=1;node n: Identity(a) as y; on tick {if y>0 {emit done;}}}"""))
    original, = [i for i, (n, k, dest) in alias.items() if n == "pOut 0" and not dest]
    assert any(k == "input" and src == [original] for _, k, src in alias.values())
    build("timeOutput", """script S {in tick; graph n {pout wait:time=1ms;} on tick {let z=n.wait;}}""", "No handler read protocol")
    build("exposedOnly", """script S {in tick; graph n {pout x:int=0;} expose n.pout[0] as pout y; on tick {let z=y;}}""", "is not a register")

    identity_alias = build("identityAlias", """script Forward {
        in tick; out done; local a:CK3dEntity=none;
        node cp:Identity(a) as current;
        graph refs {export local b:CK3dEntity=none;}
        on tick {let saved=current; if saved==refs.b {emit done;}}
    }""")
    invoke(engine, data, "--forward", identity_alias)
    # A path and a quoted parameter can have the same display text.
    collision = build("collision", """script Forward {
        in tick; out done;
        graph G {export local value:int=3;}
        pin "G.value":int=4;
        on tick {if G.value==3 {emit done;}}
    }""")
    rows = edges(collision)
    real, other = ids(rows, "value", "G.value")
    assert any(k == "input" and src == [real] for _, k, src in rows.values())
    assert not any(k == "input" and src == [other] for _, k, src in rows.values())
    invoke(engine, data, "--forward", collision)

    same = """script Forward {
        in tick; out done;
        graph refs { export local a:CK3dEntity=none; export local b:CK3dEntity=none; }
        on tick { let saved=refs.a; if saved==refs.b {emit done;} }
    }"""
    for name, text in (("equal", same), ("notEqual", same.replace("saved==refs.b", "!(saved!=refs.b)"))):
        graph = build(name, text)
        invoke(engine, data, "--data-identity", graph)
        invoke(engine, data, "--data-model", directory / (name + ".nmf"))
    build("differentClass", same.replace("b:CK3dEntity", "b:CKMaterial"), "same object class")
    build("noOrder", same.replace("saved==", "saved<"), "cannot combine")
    build("notNumeric", same.replace("refs.b {emit", "0 {emit"), "cannot combine")
    build("mixedClass", same.replace("b:CK3dEntity", "b:CKMaterial")
          .replace("saved=refs.a", "saved=true ? refs.a : refs.b"), "two values of one type")

    names = build("names", """import operations as O;
    script Names {
        in request;
        local activeBall:CK3dEntity=none; local table:CKDataArray=none;
        wire shape:str=O."Get Name"(activeBall);
        wire key:str=O."Get Name"(activeBall);
        node select: "Switch On Parameter" with {
            pin Test:str from shape; pin "Pin 1":str="Stone";
        }
        node lookup: "Get Key Row" with {
            target Target:CKDataArray from table;
            add pin "Key Value":str from key; add pout Ballname:str="";
        }
        request -> lookup;
        lookup.Found -> select;
    }""")
    invoke(engine, data, "--data-names", names)
    invoke(engine, data, "--data-runtime", directory)

    # '=' gives a value or a fixed identity; a live source is named with from,
    # on a graph's pin, on a node's pin and in an operation's binding.
    def logged(name, text):
        source = directory / (name + ".nmf")
        source.write_text(text)
        log = invoke(cli, "--library", library, "compile", "--new", source, "-o", source.with_suffix(".nms"))
        return source.with_suffix(".nms").read_bytes(), log

    sources = """import operations as O; import types as T;
        script Sources {
            in go; out ok;
            local n: int = 3; local total: int = 0; local sink: int = 0;
            pin Level: int from n;
            node copy: Identity with { pin "pIn 0": int from n; pout "pOut 0": int writes sink; }
            node next: Op(n + 1) writes total with { pout res: int; }
            operation sum: O.Addition(int, int) -> int with { pin[0] from n; pin[1] from total; }
            go -> copy -> next -> ok;
        }"""
    build("sources", sources)
    for new, old in (('pin Level: int from n;', 'pin Level: int = n;'),
                     ('pin "pIn 0": int from n;', 'pin "pIn 0": int = n;')):
        assert new in sources
        build("valued", sources.replace(new, old), "A live source is written 'from'")

    # A role parameter that stands for one object may be written either way:
    # the slot holds that object.
    identity = """import Visuals as Vis;
        object first: Entity2D { name: "First"; }
        object lvl: Level { name: "Level"; }
        script Main for &lvl {
            in go;
            graph sub(object shown: Entity2D = &first) {
                in show;
                node reveal: Vis.Show with { target Target = shown; }
                show -> reveal.In;
            }
            go -> sub.show;
        }"""
    held, _ = logged("identity", identity)
    linked, _ = logged("identitySource", identity.replace("target Target = shown;", "target Target from shown;"))
    assert linked == held

    # A host structure's members may be named; the stored value is the same.
    def floor(arguments):
        return f"""import types as T;
        script Values {{ local surface: T.Floor = T.Floor({arguments}); }}"""

    values = ["0", "true", "0", "false", "true"]
    spelled = ['"Floor Geometry"', '"Moving Floor"', '"Floor Type"', '"Use Hierarchy?"', '"First Contact?"']
    by_place = build("byPlace", floor(", ".join(values))).read_bytes()
    named = [f"{name}: {value}" for name, value in zip(spelled, values)]
    assert build("byName", floor(", ".join(named))).read_bytes() == by_place
    assert build("byNameReordered", floor(", ".join(reversed(named)))).read_bytes() == by_place
    build("mixedMembers", floor(", ".join([values[0]] + named[1:])), "Name every member of 'Floor' or none")
    build("twiceMember", floor(", ".join(named[:-1] + [named[0]])), "is given twice")
    build("unknownMember", floor(", ".join(named[:-1] + ["nothing: 0"])), "'Floor' has no member 'nothing'")



if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
