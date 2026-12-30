"""Run the 0.4 suites, checking the complete CTest inventory against a verified H0 capture.

Usage: python3 -B tests/contract_suites.py H0_OUTPUT BUILD_DIR [-j 4]
The 0.2 input suites remain registered, and must run under H0 until migrated.
Never infer the exclusion list from failures in the build being tested.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
from subprocess import PIPE, check_output, run


# Remove entries as their last legacy source, embedded assertion or
# prerequisite fixture is migrated. Keep full names (no pattern exclusions).
PENDING_CORE = set("""
nmf_build_structure_catalog
nmf_build_structure_operations
nmf_build_structure_operations_declared
nmf_build_structure_refusals
nmf_build_structure_refusals_declared
nmf_build_structure_regions
nmf_build_structure_regions_declared
nmf_build_structure_roles
nmf_build_structure_roles_declared
nmf_build_structure_scale
nmf_build_structure_scale_declared
nmf_build_structure_script
nmf_build_structure_script_declared
nmf_core_conflicts
nmf_core_corpus_tracked
nmf_core_corpus_tracked_declared
nmf_core_expansion
nmf_core_operations
nmf_core_order
nmf_core_placement
nmf_core_scenarios
nmf_core_syntax
nmf_core_tree_expressions
nmf_core_tree_features
nmf_core_tree_format
nmf_core_tree_objects
nmf_effects
nmf_example_cpp
nmf_grammar_anchored
nmf_grammar_diagnostics
nmf_grammar_managed
nmf_grammar_standalone
nmf_runtime
nmf_semantics_corpus
nmf_semantics_facts
nmf_semantics_managed
nmf_semantics_standalone
nmf_units
""".split())

PENDING_FILES = set("""
nmf_file_cli
nmf_file_compact_nodes
nmf_file_corpus_controls_first
nmf_file_corpus_controls_second
nmf_file_data_links
nmf_file_data_slots
nmf_file_detached_sources
nmf_file_dispatch_engine
nmf_file_document_model
nmf_file_document_routes
nmf_file_engine
nmf_file_engine_corpus_first
nmf_file_engine_corpus_second
nmf_file_evidence
nmf_file_flow_routes
nmf_file_forward_handler
nmf_file_instances
nmf_file_managed_messages
nmf_file_managed_scenarios
nmf_file_message_lift
nmf_file_multiple_roots
nmf_file_nested_raw
nmf_file_protocol_lift
nmf_file_pulse_graphs
nmf_file_pulse_links
nmf_file_pulse_names
nmf_file_recovered_corpus
nmf_file_regions
nmf_file_registered
nmf_file_script_refs
nmf_file_script_values
nmf_file_setting_slots
nmf_file_specialization
nmf_file_structural_corpus
nmf_file_targets
nmf_libnmo_engine_install
nmf_unit_build
""".split())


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
    pending = PENDING_CORE | (PENDING_FILES if files else set())
    required = {"nmf_contracts_syntax", "nmf_events"}
    if files:
        required.update(("nmf_contracts_runtime", "nmf_assembly", "nmf_actions", "nmf_resources", "nmf_pulses", "nmf_pulse_scenarios", "nmf_saved_paths"))
    if not pending.issubset(old) or not set(old).union(required).issubset(actual):
        raise SystemExit(f"Unexpected exclusions {pending.difference(old)}, missing {(set(old) | required) - actual}")
    active = actual - pending
    print(f"{kind}: {len(actual)} registered, {len(active)} active, {len(pending)} pending H8", flush=True)
    exclude = "^(" + "|".join(map(re.escape, sorted(pending))) + ")$"
    result = run(["ctest", "--test-dir", args.build, "-j", str(args.j), "--output-on-failure",
                  "-E", exclude], text=True, stdout=PIPE)
    print(result.stdout, end="")
    passed = re.findall(r"Test\s+#\d+: (\S+) .*Passed", result.stdout)
    if result.returncode or sorted(passed) != sorted(active):
        raise SystemExit(f"Not passed {active.difference(passed)}, unexpected {set(passed) - active}")


if __name__ == "__main__":
    main()
