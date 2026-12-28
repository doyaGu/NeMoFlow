"""Verify both anchored round trips for the graphs built by the libnmo corpus tests."""

import argparse
import csv
import subprocess
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent


def graph(row):
    if row["category"] in ("recovered", "rebound"):
        return "recovered"
    if row["stage"] == "run":
        return "engine-corpus"
    if row["stage"] == "lower" or row["category"] == "completed":
        return "corpus-hosts/controls/first"
    if row["category"] in ("structure", "structural-fragment", "passive", "plugin"):
        return "structural-corpus"
    if row["category"] not in ("reject", "import-reject", "anchor-reject",
                               "declaration", "fragment-reject"):
        raise ValueError(f"Unclassified source: {row['source']}")
    return None


def verify(cli, original, mode):
    with tempfile.TemporaryDirectory(prefix="nmf-corpus-") as work:
        source = Path(work) / "graph.nmf"
        rebuilt = Path(work) / "rebuilt.nms"
        flags = ["--lift"] if mode == "lift" else []
        for command in (["decompile", original, "-o", source, *flags],
                        ["check", source, original],
                        ["compile", source, original, "-o", rebuilt],
                        ["compare", original, rebuilt]):
            result = subprocess.run([*cli, *command], cwd=work, capture_output=True,
                                    text=True, errors="replace", timeout=120)
            if result.returncode:
                raise RuntimeError(f"{command[0]}: {result.stderr or result.stdout}")
        if original.read_bytes() != rebuilt.read_bytes():
            raise ValueError("byte mismatch")


def inventory(build, rows, registered):
    """Enumerate produced files by contract, never by globbing old output."""
    root = build / "tests"
    controls = root / "corpus-hosts/controls"
    required = set((controls / "required").read_text().splitlines())
    for row in rows:
        lane = graph(row)
        if lane is None:
            continue
        name = row["source"]
        if lane == "corpus-hosts/controls/first":
            required.remove(name)
        yield ("corrected" if row["stage"] == "lower" else row["category"]), root / lane / (name + ".nms")
    for name in sorted(required):
        yield "additional-control", controls / "first" / (name + ".nms")
    for name in ("qualified-nop", "qualified-relay", "operations"):
        yield "structural-control", root / "structural-corpus" / (name + ".nms")
    if registered:
        for group in ("runs", "variants"):
            inputs = (root / "corpus-hosts" / (group + ".list")).read_text().splitlines()
            for source in inputs:
                for backend in ("inl", "reg"):
                    name = f"{Path(source).stem}.corpus.{backend}.nms"
                    yield f"{group}-{backend}", root / "engine-registered" / name


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--data-dir", type=Path, required=True)
    parser.add_argument("--library", type=Path, default=HERE.parent / "library")
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--registered", action="store_true",
                        help="also verify both graphs produced by nmf_file_registered")
    args = parser.parse_args()
    build = args.build.resolve()
    cli = [build / "cli/nemoflow", "--data-dir", args.data_dir.resolve(),
           "--library", args.library.resolve(), "--target", "nmo-ext",
           "--profile"]
    with (HERE / "libnmo-corpus.tsv").open(encoding="utf-8") as manifest:
        rows = list(csv.DictReader(manifest, delimiter="\t"))

    def check(entry):
        category, path = entry
        # The dual runtime installs the arrival-ordered message inbox,
        # including for variant scenarios with concurrent deliveries.
        profile = "libnmo-message-v1" if path.parent.name == "engine-registered" else "libnmo-wire-v1"
        if not path.is_file():
            raise FileNotFoundError(path)
        for mode in ("plain", "lift"):
            try:
                verify([*cli, profile], path, mode)
            except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
                raise RuntimeError(f"{path} ({mode}): {exc}") from exc
        return category

    entries = list(inventory(build, rows, args.registered))
    if len({path for _, path in entries}) != len(entries):
        raise ValueError("duplicate corpus graph")
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        counts = Counter(pool.map(check, entries))
    total = sum(counts.values())
    if not total:
        raise ValueError("Empty corpus")
    print(", ".join(f"{kind}={n}" for kind, n in sorted(counts.items())))
    print(f"{total} graphs, {2 * total} byte-identical round trips (plain + lift)")


if __name__ == "__main__":
    main()
