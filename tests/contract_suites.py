"""Require the current contract suites and check every registered CTest result."""
import argparse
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
    parser.add_argument("build", type=Path)
    parser.add_argument("-j", type=int, default=4)
    args = parser.parse_args()
    actual = inventory(args.build)
    files = "NMF_WITH_LIBNMO:BOOL=ON" in (args.build / "CMakeCache.txt").read_text().splitlines()
    kind = "ctest" if files else "core"
    required = {"nmf_contracts_syntax", "nmf_events", "nmf_semantics_facts", "nmf_semantics_extensions"}
    if files:
        required.update(("nmf_contracts_runtime", "nmf_assembly", "nmf_actions", "nmf_resources", "nmf_pulses", "nmf_pulse_scenarios", "nmf_saved_paths"))
    if not required.issubset(actual):
        raise SystemExit(f"Missing {required - actual}")
    print(f"{kind}: {len(actual)} registered", flush=True)
    result = run(["ctest", "--test-dir", args.build, "-j", str(args.j), "--output-on-failure"],
                 text=True, stdout=PIPE)
    print(result.stdout, end="")
    passed = re.findall(r"Test\s+#\d+: (\S+) .*Passed", result.stdout)
    if result.returncode or sorted(passed) != sorted(actual):
        raise SystemExit(f"Not passed {actual.difference(passed)}, unexpected {set(passed) - actual}")


if __name__ == "__main__":
    main()
