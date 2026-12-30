"""Run the 0.4 suites, checking the complete CTest inventory against a verified H0 capture.

Usage: python3 -B tests/contract_suites.py H0_OUTPUT BUILD_DIR [-j 4]
Every registered test must run. Only the frozen inventory comes from H0.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
from subprocess import PIPE, check_output, run


def inventory(build):
    listing = check_output(["ctest", "--test-dir", build, "-N"], text=True)
    names = re.findall(r"Test\s+#\d+: (\S+)", listing)
    if len(set(names)) != len(names) or f"Total Tests: {len(names)}" not in listing:
        raise SystemExit("Invalid CTest inventory")
    return set(names)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("-j", type=int, default=4)
    args = parser.parse_args()
    actual = inventory(args.build)
    files = "NMF_WITH_LIBNMO:BOOL=ON" in (args.build / "CMakeCache.txt").read_text().splitlines()
    kind = "ctest" if files else "core"
    old = json.loads((args.reference / "index.json").read_text())[kind]
    expected = json.loads(Path(__file__).with_name("h0").joinpath("reference.json").read_text())["groups"][kind]
    digest = hashlib.sha256(json.dumps(old, separators=(",", ":")).encode()).hexdigest()
    if [len(old), digest] != expected:
        raise SystemExit("Unverified H0 suite inventory")
    required = {"nmf_contracts_syntax", "nmf_events"}
    if files:
        required.update(("nmf_contracts_runtime", "nmf_assembly", "nmf_actions", "nmf_resources", "nmf_pulses", "nmf_pulse_scenarios", "nmf_saved_paths"))
    if not set(old).union(required).issubset(actual):
        raise SystemExit(f"Missing {(set(old) | required) - actual}")
    print(f"{kind}: {len(actual)} registered", flush=True)
    result = run(["ctest", "--test-dir", args.build, "-j", str(args.j), "--output-on-failure"],
                 text=True, stdout=PIPE)
    print(result.stdout, end="")
    passed = re.findall(r"Test\s+#\d+: (\S+) .*Passed", result.stdout)
    if result.returncode or sorted(passed) != sorted(actual):
        raise SystemExit(f"Not passed {actual.difference(passed)}, unexpected {set(passed) - actual}")


if __name__ == "__main__":
    main()
