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


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
