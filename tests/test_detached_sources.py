"""First independent rebuild of every standalone input in the tracked corpus."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def main():
    cli, library, data, listing = sys.argv[1:]
    root = Path(__file__).resolve().parents[1]
    inputs = [Path(line) for line in Path(listing).read_text(encoding="utf-8").splitlines() if line]
    command = [cli, "--library", library, "--data-dir", data,
               "--target", "nmo-ext", "--profile", "libnmo-message-v1"]
    counts = Counter()
    failures = []
    required = {"accept-parameter-type-value", "accept-script-identity-root", "scratch-063",
                "accept-wire-conditional", "accept-import-library-instance-body", "for-loops",
                "accept-block-in-place", "accept-type-components", "design-033"}

    def run(cwd, *args):
        return subprocess.run([*command, *args], cwd=cwd, capture_output=True, text=True)

    for path in sorted(inputs):
        name = path.relative_to(root).as_posix()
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
            if path.stem in required:
                assert re.search(r"(?m)^script ", text), name
                required.remove(path.stem)
            assert not exported.with_suffix(".raw.nmf").exists(), name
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
                if path.stem == "scratch-087":
                    assert "sectioned: true" in text and "flow " in text
                    for mutation in ("sectioned: false", "sectioned: true, extra: 1"):
                        source.write_text(text.replace("sectioned: true", mutation), encoding="utf-8")
                        invalid = run(empty, "compile", "--new", source, "--dry-run")
                        assert invalid.returncode == 2 and "E_FLOW_" in invalid.stderr, invalid.stderr
    print(f'{counts["identical"]}/{counts["new"]} independent first builds byte-identical')
    assert not failures, failures
    assert not required, required
    assert counts["new"] >= 134, counts


if __name__ == "__main__":
    main()
