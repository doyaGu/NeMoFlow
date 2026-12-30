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
        log = invoke(cli, "compile", "--new", source, "-o", graph, success=not error)
        if error:
            assert error in log and not graph.exists(), (name, log)
        else:
            return graph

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


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
