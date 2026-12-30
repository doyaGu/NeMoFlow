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

    one = root + "node a:Nop; "
    plain = build("short", one + "on go {emit a;} on a {emit done;}")
    explicit = build("ordinal", one + "on go as send {emit a.in[0];} on a.out[0] as receive {emit done;}")
    follow = build("follow", one + "on go {emit a then out[0] {emit done;}}")
    relay = build("relay", root + "pulse a; on go {emit a;} on a {emit done;}")
    assert plain.read_bytes() == explicit.read_bytes() == follow.read_bytes() == relay.read_bytes()
    for graph in (plain, relay, follow,
                  build("projection", root + "graph c {in fire; out end; fire -> end;} "
                        "on go {emit c.fire;} on c.end {emit done;}"),
                  build("inlined", one + "inline t: H(e:go,b:a); a -> done;",
                        prelude="inline block H(source e,sink b) {on e as notify { emit b; }}"),
                  build("generated", root + "generate group for i in 0..1 {node n:Nop;} "
                        "on go {emit group[0].n;} on group[0].n {emit done;}")):
        invoke(engine, data, "--forward", graph)
    build("startTwice", one + "go -> a -> done; on go {emit a;}", "exclusive start")
    build("secondReader", one + "on go {emit a then out[0] {emit done;}} on a {}", "no other reader")
    build("ambiguousChild", root + "node t:Test; go -> t; on t {emit done;}", "one pulse output")
    build("duplicateEvent", one + "on a {} on a.out[0] {}", "already takes")
    build("hidden", one + "on go {let x = true; emit a then out[0] {if x {emit done;}}}", "cannot read")
    build("anonymousOrder", root + "on go {} order go < missing;", "Unknown handler")
    build("cycle", root + "in right; on go as a {} on right as b {} order a < b; order b < a;", "cycle")

    build("pending", io + "go -> peek; go -> copy delay visits(2);", "next owner visit")
    build("differentSources", io + "go -> copy delay visits(1); alt -> peek delay visits(3);",
          "Pulse conflict on delayed")
    build("pendingOrder", io + fork + ordered + "alt -> peek delay visits(3);", "multiple visits then due")
    build("outer", io + "node relay:Nop; node right:Identity(x) writes y; go -> [relay,right]; "
          "relay -> [copy,peek]; activation relay: copy < peek;", "access 'x'")
    child = "graph c { in start; out first; out second; start -> first; start -> second delay visits(1); }"
    build("sameReturn", io + child + "go -> c; c.first -> copy; c.second -> peek;", "owner return")
    build("priority", io.replace("node copy", "@[priority:100] node copy") + fork, "access 'x'")
    build("cross", io + "graph c(read z:int=x){in run;on run {let a=z;}} go -> [c,copy];", "access 'x'")
    build("outputAlias", io.replace("writes x", "as stored writes x") +
          "go -> copy; on go {let a=stored;}", "access 'pOut 0'")
    build("disjoint", io + "node branch:Test; go -> branch; branch.out[0] -> copy; branch.out[1] -> peek;")
    build("dead", io + "go -> copy; on go {let a=false && x > 0;}")


if __name__ == "__main__":
    with TemporaryDirectory() as temp:
        pulses(Path(temp), *sys.argv[1:])
