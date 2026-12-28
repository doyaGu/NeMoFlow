"""Exercise the context of extracted snippets without changing their frontend goldens."""
import subprocess
import sys
from pathlib import Path

from libnmo_roundtrip import verify

HERE = Path(__file__).resolve().parent
SAMPLES = HERE / "corpus"


def main(cli, driver, data, library, work):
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
on Work as work { for i in 0..1000 { emit Done; } }""", "at most 64 iterations"),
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
    source.write_text(prefix + " {" + body)
    graph = work / "unit-010.nms"
    run("compile", "--new", source, "-o", graph)
    check_graph(graph, "script_1", SAMPLES / "scratch-016.nmf")
    check_graph(relay, "Standalone", SAMPLES / "scratch-016.nmf",
                "standalone.nms", "reloaded.nms")


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
