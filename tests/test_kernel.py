"""Replay S4 and S5 without cached proofs. Optionally validate live libnmo candidates."""
import argparse
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

import kernel_values
from kernel_decode import OPS, decode, records, require, wiring

PROOF = Path(__file__).resolve().parents[1] / "proof"
NMF = dict(save="let saved = x;", restore="y = saved;", flip="flag = !flag;",
           swap="update { x = y; y = x; }", guarded="update { x = y; y = x / y; }",
           probe="let _ = fetch(Energy[0].Points);", emit="emit Done;")
NMF.update({op: f"x = x {sign} y;" for op, sign in zip(OPS, "+-*/%")})


def source(actions):
    """Render one typed test input as both normal NMF and a source term.
    Neither form comes from the compiler dump or the engine's decisions."""
    if not actions:
        return "", ".done"
    head, *tail = actions
    if isinstance(head, tuple):
        a, l = source([*head[0], *tail])
        b, r = source([*head[1], *tail])
        return f"if flag {{ {a} }} else {{ {b} }}", f"(.branch {l} {r})"
    text, k = source(tail)
    op = f"(.calc .{head})" if head in OPS else f".{head}"
    return f"{NMF[head]} {text}", f"(.act {op} {k})"


def fixtures():
    for flag in (0, 1):
        yield (9, 3, flag), ["save", "sub", "restore", "flip", (["swap"], ["guarded"])], None
        yield (8, 0, flag), [(["flip"], ["guarded"])], None
    for x, y in [(7, 3), (-7, 3), (7, -3), (-2147483648, -1), (2147483647, 1), (1, 0)]:
        for op in OPS:
            yield (x, y, 0), [op], None
    yield (65536, 65536, 0), ["mul"], None
    yield (8, 0, 1), ["flip", "guarded"], None
    yield (8, 0, 1), ["probe", "div"], "missing"
    yield (-7, 3, 1), ["probe", "rem"], 456
    yield (0, 1, 0), ["probe", "swap"], "missing"


def create(directory):
    files, cases = [], {}
    for index, (initial, ops, row) in enumerate(fixtures(), 1):
        name = f"kernel{index}"
        x, y, flag = initial
        text, prog = source(ops + ["emit"])
        array, setup = "", ""
        if row is not None:
            array = 'extern array Energy = object("Energy") { column Points: int; }\n'
            setup = "rows Energy 0\n" if row == "missing" else f"rows Energy 1\ncell Energy Points 0 {row}\n"
        script = f"""script Core {{
    in Start; in Stop; in Run; out Done;
    reg x: int = {x}; reg y: int = {y}; reg flag: bool = {str(bool(flag)).lower()};
    lifecycle(start: Start, stop: Stop);
    on Run as run {{ {text} }}
}}
"""
        (directory / f"{name}.nmf").write_text(array + script)
        scenario = directory / f"{name}.scn"
        scenario.write_text(setup + "visit 1 0 Start\nvisit 2 0 Run\n")
        files.append(str(scenario))
        cases[name] = index, initial, prog, row
    manifest = directory / "cases.list"
    manifest.write_text("\n".join(files) + "\n")
    return manifest, cases


def observe(frames, initial):
    start, run = frames
    stores = [f"10:{i}:0:{int(i == 2)}:{v}:0" for i, v in enumerate(initial)]
    require(start == ["0:0:1:8:0:0", *stores, "21:0:0:8:0:0"], "initialization")
    require(run[:2] == ["0:0:4:8:0:0", "1:0:0:8:0:0"], "single Run dispatch")
    out, fault, sent = [], False, False
    for item in run[2:-1]:
        kind, i, detail, ty, val, failure = map(int, item.split(":"))
        require(not fault and detail == 0, "event after fault or wrong resource")
        if kind in (4, 5, 8, 10):
            bank = {4: ["rx", "ry", "rb"], 5: ["bind"], 8: ["stageX", "stageY"], 10: ["wx", "wy", "wb"]}
            require(not failure and 0 <= i < len(bank[kind]) and ty == int(i == 2), "value type")
            tag = bank[kind][i]
        elif kind == 14:
            require((i, ty) == (0, 0) and failure in (0, 5), "read result")
            tag = "cell"
        else:
            require((i, ty, val) == (0, 8, 0), "control payload")
            require((kind, failure) in [(13, 0), (20, 3)], "unknown control or wait")
            tag = "send" if kind == 13 else "fault"
            fault = kind == 20
            sent |= kind == 13
        require(-2147483648 <= val <= 2147483647, "word width")
        out.append((tag, val))
        if failure == 5:
            out.append(("err", 0))
    require(run[-1] == f"21:{int(sent)}:{int(fault)}:8:0:0", "terminal observation")
    return out, fault


def term(events, fault):
    pairs = ", ".join(f"(.{tag}, {v})" for tag, v in events)
    return f"([{pairs}], {str(fault).lower()})"


def failure_sites(frames, sites):
    """Keep the operation, operands and public trace position of every fault."""
    _, run = frames
    expected = [i for i, row in enumerate(run) if row.startswith("20:")]
    require(len(sites) == len(expected), "missing fault provenance")
    result = []
    operators = dict(zip(map(ord, "+-*/%"), OPS))
    for row, index in zip(sites, expected):
        at, op, a, b = map(int, row)
        require(at == index and op in operators, "fault provenance location or operation")
        require(all(-2147483648 <= v <= 2147483647 for v in (a, b)), "fault operand width")
        handled = sum(row.startswith("14:") and row.endswith(":5") for row in run[2:index])
        result.append(f"({index - 2 + handled}, .{operators[op]}, {a}, {b})")
    return "[" + ", ".join(result) + "]"


HEADER = """import Kernel
open Flow

def observe (r : Result) : List (Tag × Int32) × Bool :=
  (r.trace.map (fun e => (e.tag, match e with
    | .value _ v => v
    | _ => 0)), r.fault.isSome)

def failureSites (r : Result) : List (Nat × Op × Int32 × Int32) :=
  r.trace.zipIdx.filterMap fun (e, i) => match e with
    | .arithFault op a b => some (i, op, a, b)
    | _ => none
"""


# A single native effect class may describe several typed resources. The
# concrete register indices are checked by decode and by ordered observation.
def bounds(rows, serial):
    (e, f), = rows["bounds"]
    kinds = {4: "rx ry rb", 5: "bind", 8: "stageX stageY", 10: "wx wy wb",
             13: "send", 14: "cell"}
    errors = {3: "fault", 5: "err"}
    for name, bits, table in (("E", int(e), kinds), ("F", int(f), errors)):
        tags = ["." + t for i, names in table.items() if bits & (1 << i) for t in names.split()]
        mask = f"([{', '.join(tags)}] : List Tag)"
        yield f"example : ({name} p{serial}).all (fun t => {mask}.contains t) = true := by decide"


def mutations(rows):
    """Mutate decoded candidate facts, requiring the precise rejection."""
    def reject(group, row, field, value, error, check):
        old = row[field]
        row[field] = str(value)
        try:
            check()
        except ValueError as exc:
            require(str(exc) == error, f"{group}: expected {error}, got {exc}")
        else:
            raise AssertionError(f"accepted changed {group}: {error}")
        finally:
            row[field] = old

    wires = lambda: wiring(rows, 1, False)
    code = lambda: decode(rows, (9, 3, 0), False)
    reject("delay", rows["link"][-1], 4, 1, "delay", wires)
    reject("flow merge", rows["link"][-1], 2, rows["link"][-2][2], "physical edge", wires)
    reject("driver order", rows["link"][0], 2, rows["link"][4][2], "physical edge", wires)
    reject("prototype", rows["node"][1], 3, 2, "prototype", wires)
    reject("storage", rows["reg"][0], 1, 1, "register types and initial values", code)
    sub = next(r for r in rows["step"] if r[1] == "0" and r[7] == "2")
    reject("fault", sub, 4, -1, "failure exit", code)
    reject("source", sub, 8, sub[9], "operand order", code)
    store = next(r for r in rows["step"] if r[1] == "1")
    reject("destination", store, 6, 1, "writable place", code)
    reject("cycle", sub, 2, sub[0], "success edge", code)
    reject("extra dispatch", rows["engine"][-1], 1, "0:0:4:8:0:0", "single Run dispatch",
           lambda: observe(rows["engine"], (9, 3, 0)))
    reject("typed dispatch", rows["engine"][-1], 0, "0:0:4:7:0:0", "single Run dispatch",
           lambda: observe(rows["engine"], (9, 3, 0)))
    reject("wait", rows["engine"][-1], -2, "99:0:0:8:0:0", "unknown control or wait",
           lambda: observe(rows["engine"], (9, 3, 0)))


def candidates(directory, runtime, data):
    manifest, cases = create(directory)
    raw = subprocess.check_output([runtime, data, directory, manifest, "--kernel"], text=True)
    goals = [HEADER]
    for chunk in re.split(r"(?m)^case ", raw)[1:]:
        name, *lines = chunk.splitlines()
        serial, initial, prog, row = cases.pop(name)
        rows = records(lines)
        wiring(rows, serial, row is not None)
        graph = decode(rows, initial, row is not None)
        x, y, flag = initial
        value = f"some {row}" if isinstance(row, int) else "none"
        mem = f"⟨{x}, {y}, {str(bool(flag)).lower()}, {value}, none⟩"
        goals.extend([f"def p{serial} : Program := {prog}",
                      f"def s{serial} : Mem := {mem}",
                      f"def g{serial} : Graph := {graph}",
                      f"example : validate p{serial} g{serial} = true := by decide"])
        for side, model in [("source", f"run p{serial} s{serial}"),
                            ("engine", f"execute g{serial} s{serial} {{}}")]:
            events, fault = observe(rows[side], initial)
            goals.append(f"example : observe ({model}) = {term(events, fault)} := by decide")
            sites = failure_sites(rows[side], rows[side + "_fault"])
            goals.append(f"example : failureSites ({model}) = {sites} := by decide")
            if fault:
                for field in range(4):
                    changed = [row.copy() for row in rows[side + "_fault"]]
                    old = int(changed[0][field])
                    changed[0][field] = str((ord('%') if old != ord('%') else ord('/')) if field == 1
                                           else old + 1 if old < 2147483647 else old - 1)
                    if field in (0, 1):
                        try:
                            failure_sites(rows[side], changed)
                        except ValueError:
                            continue
                    wrong = failure_sites(rows[side], changed)
                    goals.append(f"example : failureSites ({model}) ≠ {wrong} := by decide")
        if serial == 1:
            mutations(rows)
        goals.extend(bounds(rows, serial))
        # These are legal event shapes. Only ordered conformance (not the
        # upper bounds) rejects them, even with otherwise correct final state.
        if fault:
            lost = [e for e in events if e[0] != "fault"]
            goals.append(f"example : observe (run p{serial} s{serial}) ≠ {term(lost, False)} := by decide")
        if row == "missing":
            lost = [e for e in events if e[0] != "err"]
            goals.append(f"example : observe (run p{serial} s{serial}) ≠ {term(lost, fault)} := by decide")
        if any(tag == "stageY" for tag, _ in events):
            tags = [e[0] for e in events]
            second = tags.index("stageY")
            early = events.copy()
            early[second:second+2] = early[second:second+2][::-1]
            goals.append(f"example : observe (run p{serial} s{serial}) ≠ {term(early, fault)} := by decide")
    require(not cases, "incomplete kernel runs")
    (directory / "Candidates.lean").write_text("\n".join(goals) + "\n")


def audit(output, pattern, required):
    lines = re.findall(pattern + r" (?:depends on axioms: \[(.*?)\]|does not depend on any axioms)$",
                       output, flags=re.M)
    require(set(dict(lines)) == required and len(lines) == len(required), "incomplete axiom audit")
    for theorem, deps in lines:
        if deps:
            require(set(deps.split(", ")) <= {"propext", "Quot.sound"}, f"{theorem}: {deps}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lean", default="lean")
    ap.add_argument("--runtime", type=Path)
    ap.add_argument("--data", type=Path)
    args = ap.parse_args()
    version = subprocess.check_output([args.lean, "--version"], text=True)
    require("version 4.19.0," in version, f"expected Lean 4.19.0, got {version}")
    with TemporaryDirectory(prefix="nmf-proof-") as tmp:
        directory = Path(tmp)

        def check(module):
            return subprocess.check_output([args.lean, "-DwarningAsError=true", "-o",
                                            module + ".olean", module + ".lean"],
                                           cwd=directory, env=dict(os.environ, LEAN_PATH=tmp), text=True)

        for module in ("Source", "Effects", "Kernel", "Generic", "Inference", "Values", "Lowering",
                       "Variants", "ValueEffects", "Range", "Folded", "Schedule", "Listener", "KeyEvent", "VM", "Replay", "Frames", "Witness", "NestedReplay", "VMRun",
                       "VMWord", "VMCode", "VMCache", "VMProbe", "Check"):
            path = PROOF / f"{module}.lean"
            (directory / path.name).write_bytes(path.read_bytes())
            output = check(module)
        required = {"Preservation", "RelativeProgress", "RestoreBound", "SnapshotSafety", "Capture",
                    "FailedUpdate", "Unroll", "Decrease", "FailureSite", "EffectSoundness",
                    "FailureSoundness", "NoFailures", "Complete", "FailureLocation", "SmallStepSimulation",
                    "Simulation", "CheckedLowering", "PrefixSimulation"}
        required.update({
            "JointSolution", "EvidenceCorrect", "ForcedArgument", "InterfaceClosure",
            "SkipInactive", "ConstructorDispatch", "InvalidOrdinal",
            "ComposeTypes", "NumericSpecialization", "BlockBoundary", "ComposeSpecializations",
            "Specialization", "BindingMonotone", "RefinementIntro", "SpecializationTrace",
            "PayloadWidth", "Agrees.before", "Agrees.seq", "Locals.push", "GroundNumeric",
            "PackLeft", "PackRight", "ForgetSimulation", "ValueSimulation", "CheckedSpecialization",
            "SafeV.widen", "SafeV.seq", "SafeV.pure", "ExpressionBounds", "Agrees.progress",
            "Agrees.trace", "TargetPrefixBound", "TargetFailure", "HandlerSimulation",
            "Narrowing", "JoinSound", "Introduce", "NoNormal", "RegisteredSimulation",
            "Native.memberInsert", "Native.memberWake", "Native.WakeOrdered", "Native.WakeUnique",
            "Native.Coalesce", "Native.EqualPriority", "Native.Reactivate", "Native.PulseOnce",
            "Native.DelayCoalesce", "Native.Countdown", "Native.Arrival", "Native.PulseSafe",
            "Native.DispatchSafe", "Native.WakeNodup", "Native.StepSafe", "Native.NoRelease",
            "Native.RetailUnreachable", "Native.RepeatVisit", "Native.ReplaySound",
            "Native.NoReleaseLink", "Native.HostKeyPoll", "Native.VMKeyPoll",
            "Native.VM.Code.Indexed", "Native.VM.Code.CallOperand", "Native.VM.Code.DelayOperand",
            "Native.VM.Code.GuardedJump", "Native.VM.Probe.Skipped",
            "Native.VM.Word.Dispatch", "Native.VM.Cache.SafeSkip", "Native.VM.Probe.Simulate",
            "Native.VM.Word.SlotsSucc", "Native.VM.Word.ClearLow", "Native.VM.Word.Pop64",
            "Native.VM.Word.SlotBit", "Native.VM.Word.Prepared", "Native.VM.Word.WriteBit",
            "Native.VM.Word.WakeBit", "Native.VM.Word.PollLane", "Native.VM.Code.JoinFields",
            "Native.VM.Code.Fields", "Native.VM.Code.Extended", "Native.VM.Code.KeyWord",
            "Native.VM.Code.DecodeKey", "Native.VM.Code.Emitted", "Native.VM.Code.MaskBit",
            "Native.VM.Code.PollClean", "Native.VM.Code.ExecuteKey", "Native.VM.Cache.Reuse",
            "Native.VM.Cache.Revalidate", "Native.VM.Cache.RefreshKey", "Native.VM.Cache.Preserve",
            "Native.VM.Cache.History", "Native.VM.Cache.SleepHit", "Native.VM.Cache.Deferred",
            "Native.VM.Probe.Bound",
            "Native.VM.LowBit", "Native.VM.PrepareQueue", "Native.VM.ShiftOrder",
            "Native.VM.Enqueue", "Native.VM.TailJump", "Native.VM.Publish",
            "Native.VM.Sample", "Native.VM.Sleep", "Native.VM.Expiry",
            "Native.VM.LastEdge", "Native.VM.DispatchEq", "Native.VM.BeginChild",
            "Native.VM.ExpandStep", "Native.VM.ExpandRun", "Native.VM.Resume", "Native.VM.Correspondence",
            "Native.VM.KeyOp", "Native.VM.RefineStep", "Native.VM.Simulate",
            "Native.VM.Unreachable", "Native.VMVisit", "Native.VMBatch",
            "Native.Frames.ReturnQueued", "Native.Frames.PinClearsRisk",
            "Native.Frames.EnterValid", "Native.Frames.ResumeValid",
            "Native.Frames.CallValid", "Native.Frames.FrameDrained",
            "Native.Frames.MoveValid", "Native.Frames.Prefix",
            "Native.Frames.NestedUnreachable", "Native.Frames.Snoc", "Native.Frames.Correspondence",
        })
        audit(output, r"'Flow\.([\w.]+)'", required)
        print(f"{len(required)} theorem dependencies checked")
        if args.runtime:
            candidates(directory, args.runtime.resolve(), args.data.resolve())
            check("Candidates")
            count = kernel_values.candidates(directory, args.runtime.resolve(), args.data.resolve(),
                                             HEADER, observe, term, failure_sites)
            output = check("Specialized")
            audit(output, r"'(conforms\d+)'", {f"conforms{i}" for i in range(1, count+1)})
            print(f"{count} specialized graphs proved for all inputs and checked against live traces")
            print(f"{len(list(fixtures()))} reloaded graphs, source and engine observations checked")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        print(error.output)
        raise
