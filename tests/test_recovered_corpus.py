"""Exercise the context of extracted snippets without changing their frontend goldens."""
import hashlib
import re
import subprocess
import sys
from pathlib import Path

from libnmo_roundtrip import verify

HERE = Path(__file__).resolve().parent
SAMPLES = HERE / "corpus"


def main(cli, driver, data, library, work, rename):
    work.mkdir(exist_ok=True)
    command = [cli, "--library", library, "--data-dir", data]

    def run(*args, error=None):
        result = subprocess.run([*command, *args], cwd=work, capture_output=True,
                                text=True, timeout=60)
        if error is None:
            if result.returncode == 0:
                return
        elif result.returncode == 2 and error in result.stderr:
            return
        raise RuntimeError(f"{args}: {result.returncode}: {result.stdout} {result.stderr}")

    def check_graph(graph, name, reference, *others):
        for mode in ("plain", "lift"):
            verify(command, graph, mode)
        subprocess.run([driver, data, reference, name, graph, *others], cwd=work,
                       check=True, timeout=60)

    def rebuild(source, base, output):
        run("check", source, base)
        run("compile", source, base, "-o", output)
        run("compare", base, output)
        if base.read_bytes() != output.read_bytes():
            raise ValueError(f"{source} changed its base")

    # Both core_test.c rejections in ff9f416 start with the same header.
    header = (SAMPLES / "scratch-017.nmf").read_text()
    for case, body, diagnostic in (
        ("assignment", """in Work; reg score: int = 0;
in Start; in Stop; lifecycle(start: Start, stop: Stop);
on Work as work { score = false; }""", "Register 'score' is int but the value is bool"),
        ("range", """in Work; out Done;
on Work as work { for i in 0..9000 { emit Done; } }""", "at most 8000 iterations"),
    ):
        path = work / f"scratch-017-{case}.nmf"
        path.write_text(header + body + "\n}\n")
        run("compile", "--new", path, "-o", "invalid.nms", error=diagnostic)

    # Reproduced with ff9f416 + libnmo 2cf6645f, compile --new on
    # examples/merge.nmf and tests/corpus/unit-009.nmf, respectively.
    merge = HERE / "bases/merge.nms"
    graph = work / "level0-merge-000.nms"
    rebuild(SAMPLES / "level0-merge-000.nmf", merge, graph)
    check_graph(graph, "MergePulses", HERE.parent / "examples/merge.nmf", merge)

    # standalone_file_adapter asserted a substring of the old export of
    # unit-009. Current exports use the saved name and project all four
    # records. Check the original base before detaching the projection.
    relay = HERE / "bases/relay.nms"
    run("compile", "--new", SAMPLES / "unit-009.nmf", "-o", "standalone.nms")
    run("compare", relay, "standalone.nms")
    source = work / "standalone.nmf"
    run("decompile", relay, "-o", source)
    rebuild(source, relay, work / "reloaded.nms")
    prefix = (SAMPLES / "unit-010.nmf").read_text()
    _, marker, body = source.read_text().partition("script Standalone {")
    if not marker or prefix != "script script_1":
        raise ValueError("unexpected adapter assertion or projection")
    source = work / "unit-010.nmf"
    # The projection is anchored. Create the independent input with an
    # authored pulse, after checking the complete saved topology.
    if body.count("link Run -> Done;") != 1:
        raise ValueError("missing relay edge")
    source.write_text(prefix + " {" + body.replace("link Run -> Done;", "Run -> Done;"))
    graph = work / "unit-010.nms"
    run("compile", "--new", source, "-o", graph)
    check_graph(graph, "script_1", SAMPLES / "scratch-016.nmf")
    check_graph(relay, "Standalone", SAMPLES / "scratch-016.nmf",
                "standalone.nms", "reloaded.nms")

    # These grammar examples carry conspicuous sample digests. Require the
    # original assertion to fail before binding a separate test instance.
    def bind(name, base, expected="ab" * 32):
        path = SAMPLES / (name + ".nmf")
        run("check", path, base, error="E_FLOW_PRECONDITION")
        text = path.read_text()
        if text.count(expected) != 1:
            raise ValueError(f"revisit provenance of {name}")
        return text.replace(expected, hashlib.sha256(base.read_bytes()).hexdigest())

    # An empty script and an empty overlay have different host requirements.
    source = work / "groups.nmf"
    source.write_text("script S { }")
    empty = work / "empty.nms"
    run("compile", "--new", source, "-o", empty)
    source.write_text(bind("accept-attribute-groups", empty, "0123456789abcdef" * 4))
    graph = work / "accept-attribute-groups.nms"
    rebuild(source, empty, graph)
    check_graph(graph, "S", "-")

    source = work / "overlay.nmf"
    source.write_text(bind("accept-overlay-attributes", relay).replace("file_id: 4", "file_id: 1"))
    graph = work / "accept-overlay-attributes.nms"
    rebuild(source, relay, graph)
    check_graph(graph, "Standalone", SAMPLES / "scratch-016.nmf")

    # Recreate even the non-UTF8 and duplicate labels. A saved empty
    # native name reloads as none. File IDs come from the actual save.
    source = work / "nested.nmf"
    sample = (SAMPLES / "accept-exact-pulse.nmf").read_text()
    seed = re.sub(r"@\[file_id: [^]]*\]\s*", "", sample)
    seed = re.sub(r"link edge_11 = (.*?) \{.*?\};", r"\1 delay visits(32767) as edge_11;", seed)
    seed = re.sub(r"link edge_10 = (.*?) \{.*?\};", r"\1 as edge_10;", seed)
    source.write_text(seed.replace("link ", ""))
    run("compile", "--new", source, "-o", "seed.nms")
    run("decompile", "--objects", "seed.nms", "-o", "physical.nmf")
    physical = work / "physical.nmf"
    text = physical.read_text()
    assert text.count("current_delay: 32767") == 1
    physical.write_text(text.replace("current_delay: 32767", "current_delay: 32768"))
    run("compile", "--new", physical, "-o", "seed.nms")
    base = work / "nested.nms"
    ids = subprocess.check_output([rename, data, "seed.nms", base, "--nested"],
                                  cwd=work, text=True, timeout=60).strip().split(";")
    run("decompile", base, "-o", "labels.nmf")
    labels = (work / "labels.nmf").read_text()
    edges = re.findall(r"@\[file_id: (\d+)\] link .*?current_delay: (-?\d+), initial_delay: (\d+)", labels)
    if len(ids) != 6 or [edge[1:] for edge in edges] != [("-32768", "32767"), ("0", "0")]:
        raise ValueError(f"unexpected saved pulse graph: {labels}")
    mapping = dict(zip((7, 8, 9, 13, 14, 12, 11, 10), ids + [e[0] for e in edges]))
    text = re.sub(r"(file_id: |_)(\d+)", lambda m: m[1] + mapping[int(m[2])],
                  bind("accept-exact-pulse", base))
    source.write_text(text.replace('raw_name: ""', 'raw_name: none'))
    graph = work / "accept-exact-pulse.nms"
    rebuild(source, base, graph)
    check_graph(graph, "--ff", SAMPLES / "scratch-016.nmf", base)
    changed = work / "changed-delay.nmf"
    changed.write_text(source.read_text().replace("-32768", "-32767"))
    run("check", changed, base, error="E_FLOW_PRECONDITION")

    # All three raw payloads omit even the mandatory schema field. Check
    # the payload diagnostic independently of the dummy digest and ID.
    for name in ("accept-exact-kinds", "accept-exact-script", "reject-integer-double-minus"):
        source = work / (name + ".nmf")
        text = bind(name, merge).replace("file_id: 7", "file_id: 1")
        source.write_text(text.replace("script S {", "script script_1 {"))
        run("compile", source, merge, "-o", "invalid.nms", error="records[0].data.schema")


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
