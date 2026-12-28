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
    if row["stage"] == "run":
        return "engine-corpus"
    if row["stage"] == "lower" or row["category"] == "completed":
        return "corpus-hosts/controls/first"
    if row["category"] in ("structure", "structural-fragment", "passive", "plugin"):
        return "structural-corpus"
    if row["category"] not in ("reject", "import-reject", "host-base",
                               "declaration", "fragment"):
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--data-dir", type=Path, required=True)
    parser.add_argument("--library", type=Path, default=HERE.parent / "library")
    parser.add_argument("--jobs", type=int, default=3)
    args = parser.parse_args()
    build = args.build.resolve()
    cli = [build / "cli/nemoflow", "--data-dir", args.data_dir.resolve(),
           "--library", args.library.resolve(), "--target", "nmo-ext",
           "--profile", "libnmo-wire-v1"]
    with (HERE / "libnmo-corpus.tsv").open(encoding="utf-8") as manifest:
        rows = list(csv.DictReader(manifest, delimiter="\t"))

    def check(row):
        lane = graph(row)
        if lane is None:
            return None
        path = build / "tests" / lane / (row["source"] + ".nms")
        if not path.is_file():
            raise FileNotFoundError(path)
        for mode in ("plain", "lift"):
            try:
                verify(cli, path, mode)
            except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
                raise RuntimeError(f"{path} ({mode}): {exc}") from exc
        return "corrected" if row["stage"] == "lower" else row["category"]

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        counts = Counter(pool.map(check, rows))
    counts.pop(None, None)
    total = sum(counts.values())
    if not total:
        raise ValueError("Empty corpus")
    print(", ".join(f"{kind}={n}" for kind, n in sorted(counts.items())))
    print(f"{total} graphs, {2 * total} byte-identical round trips (plain + lift)")


if __name__ == "__main__":
    main()
