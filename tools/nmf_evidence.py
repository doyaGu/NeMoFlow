"""Publish a new verified bundle or independently check an existing one.

The scope is structural replay on the selected target. No runtime or
optimization authority is implied. The ordinary preservation path is unchanged.
"""
import argparse
import os
from pathlib import Path
import sys
import tempfile

from evidence.artifacts import Target
from evidence.codec import require
from evidence.proof import Store, authorize, produce


def publish(target, store, source, base, output):
    require(not output.exists(), "destination already exists")
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        stage = Path(tmp) / "candidate"
        stage.mkdir()
        target.compile(stage, source, base)
        roots = produce(store, target.assess(stage, source, base))
        # A new context, fresh compiler and independent native reload derive
        # the obligation set again. No staged file is public at this point.
        actual = target.assess(stage, source, base)
        address = authorize(store, actual, roots)
        require(not output.exists(), "destination changed")
        stage.rename(output)
        if os.name == "posix":
            fd = os.open(output.parent, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
        return address


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("publish", "verify"))
    parser.add_argument("source", type=Path)
    parser.add_argument("bundle", type=Path, help="directory containing graph.nms and its committed group")
    parser.add_argument("--base", type=Path, help="base graph for managed replay or a bound rebuild")
    parser.add_argument("--bound", action="store_true", help="rebuild anchored source against --base")
    parser.add_argument("--cli", type=Path, required=True, help="nemoflow next to nmf_evidence_probe")
    parser.add_argument("--library", type=Path, required=True)
    parser.add_argument("--data-dir", type=Path, required=True)
    parser.add_argument("--store", type=Path, required=True, help="external type evidence directory")
    parser.add_argument("--profile", default="", help="nmo-ext target profile")
    args = parser.parse_args()
    target = Target(args.cli.resolve(), args.library, args.data_dir, args.profile, args.bound)
    store = Store(args.store)
    try:
        require(not args.store.resolve().is_relative_to(args.bundle.resolve()), "store inside bundle")
        if args.action == "publish":
            result = publish(target, store, args.source, args.base, args.bundle)
        else:
            actual = target.assess(args.bundle, args.source, args.base)
            result = authorize(store, actual)
        print("verified structural-rebuild", result)
        return 0
    except (ValueError, OSError, KeyError, TypeError, RecursionError) as exc:
        print("E_FLOW_EVIDENCE", exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
