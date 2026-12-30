"""Decode the registered S5 scalar slice without consulting its source term."""
from dataclasses import dataclass
import re
import subprocess

from kernel_decode import OPS, program, records, require, wiring


def folded(rows, initial, marks):
    steps, cells, entry, seen = program(rows, initial, False)
    budget = 1024

    def walk(pc, env, captures):
        nonlocal budget
        budget -= 1
        require(pc >= 0 and budget >= 0, "incomplete expression")
        seen.add(pc)
        op, nxt, other, mark, args = steps[pc]

        def operand(text, ty=None):
            kind, actual, i = map(int, text.split(":"))
            require(actual in (0, 1) and ty in (None, actual), "operand type")
            if kind == 1:
                require(-2147483648 <= i <= 2147483647 and (not actual or i in (0, 1)), "literal")
                return f"(.literal ({i}))"
            if kind == 2:
                require(env.get(i) == actual, "undefined capture")
                return f"(.cell {i})"
            require(kind == 3 and 0 <= i < 3 and actual == int(i == 2), "register read")
            return (".x", ".y", ".flag")[i]

        if op == 1:
            require(mark == "-" and args[:2] == ("0", "0") and len(args) == 3, "store X")
            require(nxt in steps and steps[nxt] == (4, -1, 0, "-", ("0",)), "emit and exit")
            seen.add(nxt)
            require(captures == marks, "capture order")
            return f"(.storeX {operand(args[2], 0)})"
        if op == 2:
            require(mark == "-" and len(args) == 1, "branch shape")
            cond = operand(args[0], 1)
            yes = walk(nxt, env.copy(), captures)
            no = walk(other, env.copy(), captures)
            return f"(.branch {cond} {yes} {no})"
        require(op == 0 and len(args) == 5, "capture shape")
        dst, fn, a, b, c = args
        dst, fn = int(dst), int(fn)
        require(0 <= dst < cells and dst not in env and c == "0:0:0", "private destination")
        if fn == 0:
            require(b == "0:0:0", "copy arity")
            ty = int(a.split(":")[1])
            rhs = f"(.copy {operand(a)})"
        else:
            require(fn in (1, 2, 3, 4, 5, 6, 8, 10), "opcode")
            ty = int(fn >= 6)
            key = {6: ".eq", 8: ".lt", 10: ".gt"}[fn] if ty else ".arith ." + OPS[fn-1]
            rhs = f"({key} {operand(a, 0)} {operand(b, 0)})"
        if mark != "-":
            enabled, alternate, effect, index, cell, kind = map(int, mark.split(":"))
            require((enabled, alternate, cell, kind) == (1, 0, dst, ty), "capture binding")
            captures += ((effect, index, kind),)
        env[dst] = ty
        return f"(.save {dst} {rhs} {walk(nxt, env, captures)})"

    code = walk(entry, {}, ())
    require(seen == steps.keys(), "dead code")
    return code


@dataclass(frozen=True)
class Case:
    declaration: str
    action: str
    expression: str
    typing: str
    initial: tuple
    # (count of earlier public events, captured value). Index is lexical.
    captures: tuple
    effect: int = 6
    block: bool = False
    aborted_capture: bool = False
    latent_arithmetic: bool = False
    normal_captures: tuple = ()

    def marks(self):
        emitted = tuple((self.effect, i, int(type(v) is bool))
                        for i, (_, v) in enumerate(self.normal_captures or self.captures))
        # A checked division may abort before the second capture, but its
        # normal successor must still carry that snapshot.
        if self.aborted_capture:
            return emitted + ((self.effect, len(emitted), 0),)
        return emitted

    def render(self):
        x, y, flag = self.initial
        head = "block Worker<T>(a:T,b:T) where LocalStore<T>" if self.block else "script Core"
        regs = "reg x:T=a; reg y:T=b;" if self.block else f"reg x:int={x}; reg y:int={y};"
        tail = f"script Core=Worker<int>(a:{x},b:{y});" if self.block else ""
        return f"""{self.declaration}
{head} {{
    in Start; in Stop; in Run; out Done;
    {regs} reg flag:bool={str(bool(flag)).lower()};
    lifecycle(start:Start, stop:Stop);
    on Run as run {{ {self.action} emit Done; }}
}}
{tail}
"""


def fixtures():
    identity = "operation Id<T> { (v:T)->T=v; }"
    var = "(.var (by rfl))"
    yield Case(identity + " operation Wrap<U> { (v:U)->U=Id::<U>(v); }", "x=Wrap(x);",
               ".bind .readX (.bind (.localAt 0) (.localAt 0))",
               f".bind .readX (.bind {var} {var})", (-9, 3, 0), ((1, -9), (1, -9)))
    yield Case("action pick(a:int,b:int)->int{return a;}", "let r=call pick(b:y,a:x); x=r;",
               ".bind .readY (.bind .readX (.bind (.localAt 0) (.localAt 0)))",
               f".bind .readY (.bind .readX (.bind {var} {var}))", (9, 3, 0),
               ((1, 3), (2, 9), (2, 9)), 5)
    # A named product is laid out in declaration order, but evaluated
    # left to right. Destructuring and projection must not reread either slot.
    yield Case("record Pair<T> { left:T; right:T; }",
               "let {left,right:_}=make Pair<int>(right:y,left:x); x=left;",
               ".bind .readY (.bind .readX (.localAt 0))",
               f".bind .readY (.bind .readX {var})", (9, 3, 0), ((1, 3), (2, 9)), 5)
    for f in (0, 1):
        yield Case(identity, "x=Id::<bool>(flag) ? x : y;",
                   ".choose (.bind .flag (.localAt 0)) .readX .readY",
                   f".choose (.bind .flag {var}) .readX .readY", (9, 3, f), ((1, bool(f)),))
        yield Case("operation Pick<T> { (c:bool,a:T,b:T)->T=c?a:b; }", "x=Pick(flag,x,y);",
                   ".bind .flag (.bind .readX (.bind .readY (.choose (.localAt 2) (.localAt 1) (.localAt 0))))",
                   f".bind .flag (.bind .readX (.bind .readY (.choose {var} {var} {var})))",
                   (9, 3, f), ((1, bool(f)), (2, 9), (3, 3)))
    for x, y in ((-5, 2), (2147483647, 1)):
        yield Case("operation Plus<T> where Addable<T> { (a:T,b:T)->T=a+b; }", "x=Plus(x,y);",
                   ".bind .readX (.bind .readY (.arith .add (.localAt 1) (.localAt 0)))",
                   f".bind .readX (.bind .readY (.arith (a := .int) (by trivial) {var} {var}))",
                   (x, y, 0), ((1, x), (2, y)), block=True)
    div = "(.arith .div .readX .readY)"
    div_ok = "(.arith (a := .int) (by trivial) .readX .readY)"
    maybe = "variant Maybe<T> { Empty(); Some(T); }"
    for x, y in ((8, 2), (8, 0), (-2147483648, -1)):
        fault = y == 0 or y == -1
        yield Case("operation First<T> { (a:T,b:T)->T=a; }", "x=First(x,x/y);",
                   f".bind .readX (.bind {div} (.localAt 1))",
                   f".bind .readX (.bind {div_ok} {var})", (x, y, 1),
                   ((1, x),) if fault else ((1, x), (3, 4)), aborted_capture=fault)
    for x, y, flag in ((8, 2, 1), (8, 0, 1), (8, 0, 0), (-2147483648, -1, 1)):
        fault = flag and y <= 0
        captured = ((1, bool(flag)), (1, flag))
        if not fault:
            captured += ((3, 4),) if flag else ((1, 0),)
        yield Case(maybe, """let v=flag ? make Maybe<int>::Some(x/y) : make Maybe<int>::Empty();
                    x=match(v)=>{Empty()=>1;Some(_)=>y;};""",
                   f".arms .unit .int (.choose .flag (.make 7 true .unit .int {div}) "
                   "(.make 7 false .unit .int .unit)) (.word 1) .readY",
                   f".arms (.choose .flag (.right {div_ok}) (.left .unit)) .word .readY",
                   (x, y, flag), captured, 5, aborted_capture=fault)
    for flag, y in ((1, 0), (0, 0), (0, 2)):
        yield Case(maybe, """let v=flag ? make Maybe<int>::Some(x) : make Maybe<int>::Empty();
                     x=match(v)=>{Empty()=>x/y; Some(n)=>n;};""",
                   ".arms .unit .int (.choose .flag (.make 7 true .unit .int .readX) "
                   f"(.make 7 false .unit .int .unit)) {div} (.localAt 0)",
                   f".arms (.choose .flag (.right .readX) (.left .unit)) {div_ok} {var}",
                   (8, y, flag), ((1, bool(flag)), (1, flag), (1+flag, 8*flag)), 5)
    # The only reachable arms are One and Zero. Pair occupies two lanes
    # before One and would divide by zero on these inputs if evaluated.
    for flag in (0, 1):
        yield Case("variant Choice<T> {Zero(); Pair(T,T); One(T);}",
                   """let v=flag ? make Choice<int>::One(x) : make Choice<int>::Zero();
                      x=match(v)=>{ Zero()=>y; Pair(a,b)=>a/b; One(n)=>n; };""",
                   ".choose .flag .readX .readY", ".choose .flag .readX .readY",
                   (8, 0, flag), ((1, bool(flag)), (1, 2*flag), (1, 0), (1, 0),
                                  (1+flag, 8*flag)), 5, latent_arithmetic=True)
    for x in (-2147483648, 0, 37, 100, 101, 2147483647):
        yield Case("refine P=int[0..=100];", "let a=x; let p:P=a<0 ? 0 : (a>100 ? 100 : a); x=p;",
                   ".forget (.clip 9 0 100 .readX)", ".forget (.clip (by decide) .readX)",
                   (x, 0, 1), ((1, x), (1, min(100, max(0, x)))), 5)
    # A later field contains a match which introduces private snapshots.
    # The first field must finish (or fault) before any of them execute.
    for x, y in ((8, 2), (8, 0), (-2147483648, -1)):
        captures = ((2, 4), (2, 0), (3, 2), (4, 2), (4, 0), (4, 4), (4, 2))
        yield Case("variant V { Both(int,int); }",
                   "let v=make V::Both(x/y,match(make V::Both(y,y))=>{Both(a,b)=>a;});x=1;",
                   f".bind (.pair {div} (.bind .readY (.bind .readY (.localAt 1)))) (.word 1)",
                   f".bind (.pair {div_ok} (.bind .readY (.bind .readY {var}))) .word",
                   (x, y, 1), captures if y == 2 else (), 5, normal_captures=captures)



def goal(i, f, g):
    cases = ["cases hf : s.flag"]
    equations = ["hf"]
    for op in OPS:
        if f".arith .{op} " in f.expression:
            cases.append(f"cases h{op} : checked .{op} s.x s.y")
            equations.append(f"h{op}")
    if ".clip" in f.expression:
        cases.extend(("by_cases hl : s.x < 0", "by_cases hh : (100 : Int32) < s.x"))
        equations.extend(("hl", "hh"))
    return f"""
def src{i} : Expr := {f.expression}
def code{i} : Folded := {g}
theorem typed{i} : Typed Ground [] src{i} .int := by
  unfold src{i}
  exact {f.typing}
theorem impl{i} : Implements src{i} code{i} := by
  intro s b
  {" <;> ".join(cases)} <;>
    simp [src{i}, code{i}, lowerV, foldedRun, evalCompute, fetchV, execV,
      headV, seqV, Eval.before, bit, Ty.width, zeros, computeV, {", ".join(equations)}]
theorem conforms{i} (s : Mem) (b : Bank) (c : Cells) :
    resumeV s (fun m => execute (layout sendDone) m c) headV (foldedRun s code{i} b) =
    resumeV s (run sendDone) Value.number (evalV s src{i} []) :=
  RegisteredSimulation typed{i} impl{i} s b c
#print axioms conforms{i}
"""


def public_frames(frames, f):
    """Check every private mark against the fixture before hiding it."""
    start, run = frames
    values, public = [], []
    for token in run[2:-1]:
        kind, index, detail, ty, n, failure = map(int, token.split(":"))
        if kind in (5, 6):
            require(detail == failure == 0, "capture status")
            values.append((kind, index, ty, len(public), n))
        else:
            public.append(token)
    expected = [(f.effect, i, int(type(v) is bool), pos, int(v))
                for i, (pos, v) in enumerate(f.captures)]
    require(values == expected, "capture trace")
    return [start, run[:2] + public + run[-1:]]


def check_bounds(rows, f):
    (effect, failure), = rows["bounds"]
    need = {4, f.effect, 10, 13}
    require(all(int(effect) & (1 << x) for x in need), "effect mask")
    if ".arith" in f.expression or f.latent_arithmetic:
        require(int(failure) & 8, "failure mask")


def mutate(rows, f):
    def reject(row, col, value, error, check):
        old = row[col]
        try:
            row[col] = value
            check()
        except ValueError as ex:
            require(str(ex) == error, f"mutation expected {error}, got {ex}")
        else:
            raise AssertionError(f"missed mutation: {error}")
        finally:
            row[col] = old

    code = lambda: folded(rows, f.initial, f.marks())
    mark = next(s for s in rows["step"] if s[5] != "-")
    reject(mark, 5, "-", "capture order", code)
    reject(mark, 5, "1:0:6:0:999:0", "capture binding", code)
    reject(mark, 8, "2:0:999", "undefined capture", code)
    reject(mark, 4, "-1", "failure exit", code)
    event = rows["engine"][1]
    k = next(i for i, text in enumerate(event) if text.startswith("6:"))
    reject(event, k, "6:1:0:0:99:0", "capture trace", lambda: public_frames(rows["engine"], f))
    reject(rows["bounds"][0], 1, "0", "failure mask", lambda: check_bounds(rows, f))


def wrong_arm(i, rows, f):
    # Keep valid def-use and all observations for the tested false input.
    # Changing only the other branch must still refute universal simulation.
    branch, = (s for s in rows["step"] if s[1] == "2")
    left = rows["step"][int(branch[2])]
    right = rows["step"][int(branch[3])]
    old = left[8]
    left[8] = right[8]
    try:
        mutant = folded(rows, f.initial, f.marks())
    finally:
        left[8] = old
    return f"""
def bad{i} : Folded := {mutant}
example : foldedRun m{i} bad{i} (fun _ => 0) = foldedRun m{i} code{i} (fun _ => 0) := by decide
example : ¬ Implements src{i} bad{i} := by
  intro h
  have wrong := h {{m{i} with flag := true}} (fun _ => 0)
  exact (by decide : foldedRun {{m{i} with flag := true}} bad{i} (fun _ => 0) ≠
    execV {{m{i} with flag := true}} (lowerV src{i}) []) wrong
"""


def candidates(directory, runtime, data, header, observe, term, failure_sites):
    cases, files = {}, []
    for i, f in enumerate(fixtures(), 1):
        name = f"value{i}"
        (directory / f"{name}.nmf").write_text(f.render())
        scenario = directory / f"{name}.scn"
        scenario.write_text("visit 1 0 Start\nvisit 2 0 Run\n")
        files.append(str(scenario))
        cases[name] = i, f
    manifest = directory / "values.list"
    manifest.write_text("\n".join(files) + "\n")
    raw = subprocess.check_output([runtime, data, directory, manifest, "--kernel"], text=True)
    goals = [header.replace("import Kernel", "import Folded")]
    for chunk in re.split(r"(?m)^case ", raw)[1:]:
        name, *lines = chunk.splitlines()
        i, f = cases.pop(name)
        rows = records(lines)
        wiring(rows, i, False)
        code = folded(rows, f.initial, f.marks())
        check_bounds(rows, f)
        goals.append(goal(i, f, code))
        x, y, flag = f.initial
        goals.append(f"def m{i} : Mem := ⟨{x}, {y}, {str(bool(flag)).lower()}, none, none⟩")
        for side, model in (
            ("source", f"resumeV m{i} (run sendDone) Value.number (evalV m{i} src{i} [])"),
            ("engine", f"resumeV m{i} (fun s => execute (layout sendDone) s {{}}) "
                       f"headV (foldedRun m{i} code{i} (fun _ => 0))"),
        ):
            public = public_frames(rows[side], f)
            events, fault = observe(public, f.initial)
            goals.append(f"example : observe ({model}) = {term(events, fault)} := by decide")
            sites = []
            for raw in rows[side + "_fault"]:
                at, op, a, b = map(int, raw)
                require(0 <= at < len(rows[side][1]) and rows[side][1][at].startswith("20:"),
                        "fault provenance location")
                hidden = sum(int(t.split(":")[0]) in (5, 6) for t in rows[side][1][:at])
                sites.append(list(map(str, (at - hidden, op, a, b))))
            actual = failure_sites(public, sites)
            goals.append(f"example : failureSites ({model}) = {actual} := by decide")
        if "x=Pick(" in f.action and not flag:
            goals.append(wrong_arm(i, rows, f))
        if ".add" in f.expression:
            mutate(rows, f)
    require(not cases, "missing S5 graph")
    (directory / "Specialized.lean").write_text("\n".join(goals) + "\n")
    return len(files)
