"""First independent rebuild of every standalone input in the tracked corpus."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def main():
    cli, library, data, listing, dispatch = sys.argv[1:]
    root = Path(__file__).resolve().parents[1]
    inputs = [Path(line) for line in Path(listing).read_text(encoding="utf-8").splitlines() if line]
    command = [cli, "--library", library, "--data-dir", data,
               "--target", "nmo-ext", "--profile", "libnmo-message-v1"]
    counts = Counter()
    failures = []

    def run(cwd, *args):
        return subprocess.run([*command, *args], cwd=cwd, capture_output=True, text=True)

    for path in sorted(inputs):
        name = path.relative_to(root).as_posix()
        if name == "library/native.nmf":
            continue  # Shapes for lowering to read: its scripts are never the scripts of a file.
        document = name in ("examples/document.nmf", "examples/native-document.nmf",
                            "tests/bound_handler.nmf")
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            original = stage / ("original.nmo" if document else "original.nms")
            built = run(stage, "compile", "--new", path, "-o", original)
            if built.returncode == 2:
                continue  # Libraries, negative tests, fragments and base-dependent programs.
            assert built.returncode == 0, (name, built.stderr)
            counts["new"] += 1
            exported = stage / "export.nmf"
            result = run(stage, "decompile", "--objects", "--lift", original, "-o", exported)
            if result.returncode:
                failures.append((name, result.stderr))
                continue
            text = exported.read_text(encoding="utf-8")
            assert not re.search(r'(?m)^\s*(?:records\s*:|raw\s|// nmf raw sidecar|@\[file_id:)', text), name
            assert re.search(r"(?m)^script ", text), name
            assert not re.search(r"(?m)^\s*(?:script_bindings|object_order|layout|sectioned|routes):|"
                                 r"@\[(?:raw_name|layout):|\$flow\.", text), name
            assert not exported.with_suffix(".raw.nmf").exists(), name
            if path.stem == "bound_handler":
                assert '@[id: 4] node n: "Bezier Progression" {' in text, name
                assert '@[id: 5] in trigger;' in text and 'emit n.in["trigger"];' in text, name
                assert "on Run as " in text, name
            if path.stem == "native-document":
                assert 'id: 20,' in text and 'id: 23, name: "Start"' in text, name
                assert 'id: 26, name: "Finish"' in text and 'id: 39, path: "delayFinish"' in text, name
                assert 'start -> finish delay visits(7) as delayFinish;' in text, name
                assert text.count('@[behavior_state: {flags: 0x00000002}]') == 1, name
                assert text.count("current_delay: 2, initial_delay: 7") == 1, name
            if name != 'examples/native-document.nmf':
                assert '@[behavior_state:' not in text, name
            if not document:
                assert not re.search(r"(?m)^document ", text), name
                counts["plain"] += 1
            if path.stem in {"accept-block-identity-instance", "accept-script-identity-root",
                             "accept-type-components", "accept-pin-link-block-default"}:
                assert "block " in text and "@[guid:" in text, name
            if path.stem in {"accept-behavior-beside-any", "accept-behavior-beside-graph",
                             "accept-block-identity-gate", "accept-block-identity-exact-body",
                             "accept-script-identity-gate", "accept-pin-link-block-default", "accept-behavior-kept-slot",
                             "accept-behavior-parameter-read", "accept-behavior-shares-data",
                             "design-033"}:
                assert "    on " in text, name
            if path.stem == "design-033":
                assert text.count("update {") == 2 and "1 / 0" in text, name
            if path.stem in {"scratch-062", "scratch-063"}:
                assert "Group Iterator" in text, name
            if path.stem == "scratch-087":
                assert "graph Relay" in text, name
                # Exercise the explicit document view's schema independently of lifting.
                layout = stage / "layout.nmf"
                result = run(stage, "decompile", "--objects", original, "-o", layout)
                assert result.returncode == 0, result.stderr
                structured = layout.read_text(encoding="utf-8")
            # Neither the graph nor any companion is available to the second process.
            before = original.read_bytes()
            original.unlink()
            with tempfile.TemporaryDirectory() as empty:
                source = Path(empty) / "independent.nmf"
                source.write_bytes(exported.read_bytes())
                rebuilt = source.with_suffix(original.suffix)
                result = run(empty, "compile", "--new", source, "-o", rebuilt)
                if result.returncode or rebuilt.read_bytes() != before:
                    failures.append((name, result.stderr or "file bytes differ"))
                    continue
                counts["identical"] += 1
                # Restore the reference only after the isolated first build.
                original.write_bytes(before)
                replay = subprocess.run([dispatch, data, original, "detached", rebuilt],
                                        capture_output=True, text=True, timeout=30)
                assert replay.returncode == 0, (name, replay.stderr)
                stats = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", replay.stdout)}
                assert stats["scripts"] and stats["executions"] and not stats["unknown"], (name, stats)
                # The two iterator witnesses intentionally lack a Group input
                # or a DataArray owner. Check the exact native return on both visits.
                expected = {"scratch-062": (0xA008, "6050252f-3aa82d40"),
                            "scratch-063": (0xA004, "198f0af9-0268249f")}.get(path.stem)
                returns = [(int(line.split()[1]), line.split()[-1])
                           for line in replay.stdout.splitlines() if line.startswith("return ")]
                assert returns == ([expected] * 2 if expected else []), (name, returns)
                assert stats["errors"] == len(returns), (name, stats)
                counts.update(stats)
                if path.stem == "scratch-087":
                    assert "sectioned: true" in structured and "routes:" in structured
                    for mutation in ("sectioned: false", "sectioned: true, extra: 1"):
                        source.write_text(structured.replace("sectioned: true", mutation), encoding="utf-8")
                        invalid = run(empty, "compile", "--new", source, "--dry-run")
                        assert invalid.returncode == 2 and "E_FLOW_" in invalid.stderr, invalid.stderr
    print(f'{counts["identical"]}/{counts["new"]} independent first builds byte-identical')
    print(f'{counts["plain"]} standalone scripts, {counts["scripts"]} replays, '
          f'{counts["frames"]} frames, {counts["executions"]} executions, '
          f'{counts["errors"]} expected iterator returns')
    assert not failures, failures
    assert counts["new"] >= 134 and counts["plain"] >= 131, counts


if __name__ == "__main__":
    main()
