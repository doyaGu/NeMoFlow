import Range

namespace Flow

/- Scalar target for the registered expression slice. Operand and temporary
   indices are taken from the decoded graph. The enclosing checked harness
   writes the returned word into x and emits Done only on success. -/
inductive InputV where
  | x | y | flag | literal (n : Int32) | cell (i : Nat)
  deriving Repr, DecidableEq

inductive ComputeV where
  | copy (a : InputV)
  | arith (op : Op) (a b : InputV)
  | eq (a b : InputV)
  | lt (a b : InputV)
  | gt (a b : InputV)
  deriving Repr, DecidableEq

inductive Folded where
  | save (dst : Nat) (rhs : ComputeV) (next : Folded)
  | branch (c : InputV) (yes no : Folded)
  | storeX (src : InputV)
  deriving Repr, DecidableEq

abbrev Bank := Nat → Int32

def fetchV (s : Mem) (b : Bank) : InputV → Eval Int32
  | .x => .ok s.x [.value .rx s.x]
  | .y => .ok s.y [.value .ry s.y]
  | .flag => .ok (bit s.flag) [.value .rb (bit s.flag)]
  | .literal n => .ok n
  | .cell i => .ok (b i)

def evalCompute (s : Mem) (b : Bank) : ComputeV → Eval Int32
  | .copy a => fetchV s b a
  | .arith op lhs rhs => seqV (fetchV s b lhs) fun l => seqV (fetchV s b rhs) fun r =>
      computeV op l r id
  | .eq lhs rhs => seqV (fetchV s b lhs) fun l => seqV (fetchV s b rhs) fun r => .ok (bit (l == r))
  | .lt lhs rhs => seqV (fetchV s b lhs) fun l => seqV (fetchV s b rhs) fun r => .ok (bit (decide (l < r)))
  | .gt lhs rhs => seqV (fetchV s b lhs) fun l => seqV (fetchV s b rhs) fun r => .ok (bit (decide (r < l)))

def foldedRun (s : Mem) : Folded → Bank → Eval Lanes
  | .storeX src, b => seqV (fetchV s b src) fun v => .ok [v]
  | .save i rhs k, b => seqV (evalCompute s b rhs) fun v =>
      foldedRun s k (fun j => if j = i then v else b j)
  | .branch c yes no, b => seqV (fetchV s b c) fun v =>
      if v = 1 then foldedRun s yes b else foldedRun s no b

def Implements (e : Expr) (g : Folded) : Prop :=
  ∀ (s : Mem) (b : Bank), foldedRun s g b = execV s (lowerV e) []

def sendDone : Program := .act .emit .done

theorem RegisteredSimulation {e g} (source : Typed Ground [] e .int)
    (code : Implements e g) (s : Mem) (b : Bank) (cells : Cells) :
    resumeV s (fun m => execute (layout sendDone) m cells) headV (foldedRun s g b) =
    resumeV s (run sendDone) Value.number (evalV s e []) := by
  rw [code]
  have env : Locals [] [] [] := by intro i t; simp
  exact HandlerSimulation (ValueSimulation source s env) (by decide) cells

end Flow
