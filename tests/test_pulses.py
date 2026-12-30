"""No-value pulse contracts. Compare files, physical edges and per-visit engine traces."""
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory

from test_contracts import invoke


def pulses(folder, cli, engine, data):
    library = Path(__file__).resolve().parents[1] / "library"

    def build(name, body, error=None, prelude=""):
        source = folder / (name + ".nmf")
        graph = source.with_suffix(".nms")
        source.write_text(prelude + "script Forward { " + body + " }")
        log = invoke(cli, "--library", library, "compile", "--new", source, "-o", graph, success=not error)
        if error:
            assert error in log and "E_FLOW_SYNTAX" not in log and not graph.exists(), (name, log)
            assert re.search(r":\d+:\d+", log), (name, log)
        return graph

    def reload(graph):
        source = graph.with_suffix(".anchor.nmf")
        invoke(cli, "decompile", "--inline-raw", "--lift", graph, "-o", source)
        rebuilt = graph.with_suffix(".copy.nms")
        invoke(cli, "compile", source, graph, "-o", rebuilt)
        assert graph.read_bytes() == rebuilt.read_bytes()
        return source.read_text()

    root = "in go; out done; "
    pair = root + "pulse q; go -> q delay visits(2) as fast; go -> q delay visits(4) as slow; q -> done;"
    graph = build("parallel", pair)
    text = reload(graph)
    assert text.count("node q: Nop") == 1
    ids = re.findall(r"file_id: (\d+)\] link \w+ = go -> q.in\[0\]", text)
    assert len(ids) == len(set(ids)) == 2
    assert re.findall(r"current_delay: (-?\d+), initial_delay: (-?\d+)", text) == [("2", "2"), ("4", "4")]
    assert build("paths", pair.replace(" as fast", "").replace(" as slow", "")).read_bytes() == graph.read_bytes()
    equal = build("equal", root + "go -> done as go; go -> done as done;")
    assert reload(equal).count(" = go -> done ") == 2
    build("mixed", root + "go -> done; go -> done delay visits(1);")
    build("repeated", root + "go -> done as one; go -> done;", "Parallel paths")
    build("ambiguous", pair.replace("visits(4) as slow", "visits(2)"), "Parallel paths")
    build("duplicate", pair.replace("as slow", "as fast"), "Duplicate pulse path")
    build("relayChain", root + "pulse middle; go -> middle -> done;", "direct child")
    build("feedback", root + "go -> done delay visits(2) loops;", "loops marks a loop")

    children = "in go; in other; out finish; node a: Nop; node b: Nop; "
    routes = "go -> b; other -> a; go -> finish delay visits(1); go -> a; other -> b; "
    order = 'activation go: a.in["In 0"] < b; activation other: b < a.in[0];'
    inter = build("interleaved", children + order + routes)
    assert re.findall(r"link (?:wait1 = )?(\w+) -> (\w+)", reload(inter)) == [
        ("go", "a"), ("other", "b"), ("go", "finish"), ("go", "b"), ("other", "a")]
    assert build("ordinary", children + routes).read_bytes() == inter.read_bytes()
    moved = "go -> [a,b]; other -> [b,a]; go -> finish delay visits(1); "
    assert build("moved", children + moved + order).read_bytes() != inter.read_bytes()
    build("aliased", children + 'go -> a; a -> [b,finish]; activation a.out["Out 0"]: finish < b;')
    build("duplicateGroup", children + routes + order + "activation go: b < a;", "Duplicate activation")
    build("sameSlot", children + routes + "activation go: a < a.in[0];", "distinct destinations")
    build("missing", children + "activation go: a < b;", "existing immediate paths")
    build("delayedMember", children + routes + "activation go: b < finish;", "No immediate path")
    build("omitted", children + routes + order + "go -> finish;", "omitted")
    build("parallelGroup", children + "go -> a as left; go -> a as right; go -> b;" + order,
          "distinct destinations")
    build("internal", children + "pulse q; go -> [q,a]; activation go: q < a;", "not relays")
    build("aliasedInput", children + "go -> [a,a.in[0]];", "Repeated pulse")
    inline = "inline block Pair(source e,sink a,sink b) { activation e: a < b; e -> [b,a]; }"
    outputs = "in go; out one; out two; "
    call = "inline t: Pair(e: go, a: one, b: two); "
    assert build("inline", outputs + call, prelude=inline).read_bytes() == build(
        "flat", outputs + "go -> [two,one];").read_bytes()
    build("outside", outputs + "out three; " + call + "go -> three;", "omitted", inline)
    io = "in go; in alt; local x:int=7; local y:int; node copy:Identity(2) writes x; node peek:Identity(x) writes y; "
    fork = "go -> [copy,peek]; "
    ordered = "activation go: copy < peek; "
    build("unordered", io + fork, "access 'x'")
    build("causal", io + "go -> copy -> peek;")
    build("closed", io + fork + ordered)
    build("notClosed", io + fork + ordered + "on alt {}", "access 'x'")
    build("notCompletion", io + "on go { emit copy.in[0]; emit peek.in[0]; }", "access 'x'")


if __name__ == "__main__":
    with TemporaryDirectory() as temp:
        pulses(Path(temp), *sys.argv[1:])
