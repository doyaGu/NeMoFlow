"""Component contracts. Inspect reloaded graph data independently of source summaries."""
from pathlib import Path
from tempfile import TemporaryDirectory
import sys

from test_contracts import invoke


def contracts(directory, cli, unit, engine, data):
    def build(name, text, error=None):
        source = directory / (name + ".nmf")
        graph = source.with_suffix(".nms")
        source.write_text(text)
        log = invoke(cli, "--library", Path(__file__).resolve().parents[1] / "library", "compile", "--new", source, "-o", graph, success=not error)
        if error:
            assert error in log and not graph.exists(), (name, log)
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
    build("duplicate", "script S { local v:int; pout a:int writes [v,v]; }", "duplicate publication")
    build("publishCycle", "script S {pout a:int writes b; pout b:int writes a;}", "cyclic parameter output")
    build("pullCycle", "script S {pin a:int from b; pin b:int from a;}", "cyclic parameter reference")
    build("opSlot", """import operations as O;
        script S {local a:int; operation plus: O.Addition(int,int) -> int with {
            pin[0] = a; pin["Pin 0"] = a;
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
                pin[0] = total; pin[1] = amount; pout[0] writes total;
            }
            operation publish: O.Addition(int,int) -> int with {
                pin[0] = feed; pin[1] = amount; pout[0] writes snapshot;
            }
        }"""
    rows = edges(build("stored", feedback))
    total, amount, snapshot, value, forward = ids(rows, "total", "amount", "snapshot", "value", "next")
    assert rows[forward][2] == [value] and rows[value][2] == [snapshot]
    a, b = (row[2] for row in rows.values() if row[1] == "operation")
    assert [rows[i][2] for i in a + b] == [[total], [amount], [total], [forward], [amount], [snapshot]]
    build("opCycle", feedback.replace("= total;", "= accumulate.pout[0];"), "cyclic parameter")

    cross = """script S { local x:float=1; local y:float;
        node n:Threshold(pin["X"]:x, pout["X"]:writes y); }"""
    rows = edges(build("cross", cross))
    x, y = ids(rows, "x", "y")
    assert [r[1:] for r in rows.values() if r[0] == "X"] == [("input", [x]), ("output", [y])]
    build("ambiguous", cross.replace('pout["X"]', 'X'), "Ambiguous component")
    build("duplicateSlot", cross.replace('pout["X"]', 'pin[0]'), "Duplicate binding")
    build("mode", cross.replace('writes y', 'y'), "requires writes")
    build("private", "script S {graph G {local a:int;} pin tap:int from G.local[0];}", "private slot")
    build("twoSources", """script S {pin x:int; graph Y with (a:x){pin b:int;pin a:int from b;} }""",
          "explicit source")
    build("exposeValue", """block B { graph G {pin p:int;} expose G.pin[0] as pin visible; }
        script S {node n:B(visible:3);}""")
    build("literal", "block B<T>{pin x:T;} script S {node n:B(x:5);}")
    build("root", "block B {pin x:int;} script S = B(x:3);")
    module = directory / "block.nmf"
    module.write_text("export block B<T> {pin x:T; pout y:T;}")
    generic = """import "./block.nmf" as M;
        script S {local v:int=3; node n:M.B(x:v,y:writes v);}"""
    by_name = build("byName", generic)
    indexed = build("indexed", generic.replace("x:v,y:writes v", 'pout[0]:writes v,pin["x"]:v'))
    assert by_name.read_bytes() == indexed.read_bytes()
    build("conflicting", generic.replace("node n", "local b:bool; node n").replace("writes v", "writes b"),
          "Conflicting evidence")


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
