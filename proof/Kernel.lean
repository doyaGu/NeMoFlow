import Effects

namespace Flow

/- Normalized executable for the registered Run port. Each node is one
   folded step. Private cell names are roles after checking def-use chains.
   All fallible instructions have one implicit edge to the fault exit. -/
inductive Instruction where
  | remember | restore
  | readX | readY | compute (op : Op) | putX
  | invert | putFlag
  | pendingX | pendingY | quotient | commitX | commitY
  | probe | emit
  deriving DecidableEq, Repr

inductive Graph where
  | stop
  | next (i : Instruction) (k : Graph)
  | test (yes no : Graph)
  deriving DecidableEq, Repr

structure Cells where
  left : Int32 := 0
  right : Int32 := 0
  result : Int32 := 0
  neg : Bool := false
  first : Int32 := 0
  second : Int32 := 0

open Event in
def execute : Graph → Mem → Cells → Result
  | .stop, s, _ => ⟨s, [], none⟩
  | .test l r, s, c =>
    prepend [value .rb (bit s.flag)] (if s.flag then execute l s c else execute r s c)
  | .next i k, s, c =>
    match i with
    | .remember => prepend [value .rx s.x, value .bind s.x]
        (execute k {s with saved := some s.x} c)
    | .restore =>
      let v := s.saved.getD 0
      prepend [value .wy v] (execute k {s with y := v} c)
    | .readX => prepend [value .rx s.x] (execute k s {c with left := s.x})
    | .readY => prepend [value .ry s.y] (execute k s {c with right := s.y})
    | .compute op =>
      match checked op c.left c.right with
      | none => ⟨s, [arithFault op c.left c.right], some op⟩
      | some z => execute k s {c with result := z}
    | .putX => prepend [value .wx c.result] (execute k {s with x := c.result} c)
    | .invert => prepend [value .rb (bit s.flag)] (execute k s {c with neg := !s.flag})
    | .putFlag => prepend [value .wb (bit c.neg)] (execute k {s with flag := c.neg} c)
    | .pendingX => prepend [value .ry s.y, value .stageX s.y] (execute k s {c with first := s.y})
    | .pendingY => prepend [value .rx s.x, value .stageY s.x] (execute k s {c with second := s.x})
    | .quotient =>
      match checked .div c.left c.right with
      | none => ⟨s, [arithFault .div c.left c.right], some .div⟩
      | some z => prepend [value .stageY z] (execute k s {c with second := z})
    | .commitX => prepend [value .wx c.first] (execute k {s with x := c.first} c)
    | .commitY => prepend [value .wy c.second] (execute k {s with y := c.second} c)
    | .probe =>
      match s.row with
      | none => prepend [value .cell 0, missing] (execute k s c)
      | some z => prepend [value .cell z] (execute k s c)
    | .emit => prepend [value .send 0] (execute k s c)

open Graph in
def layout : Program → Graph
  | .done => stop
  | .branch l r => test (layout l) (layout r)
  | .act a p =>
    let k := layout p
    match a with
    | .save => next .remember k
    | .restore => next .restore k
    | .calc op => next .readX (next .readY (next (.compute op) (next .putX k)))
    | .flip => next .invert (next .putFlag k)
    | .swap => next .pendingX (next .pendingY (next .commitX (next .commitY k)))
    | .guarded => next .pendingX (next .readX (next .readY
        (next .quotient (next .commitX (next .commitY k)))))
    | .probe => next .probe k
    | .emit => next .emit k

-- Quantification over all private cells is essential at joins. In particular
-- neither a stale arithmetic result nor a previous pending value may leak.
theorem Simulation (p s c) : execute (layout p) s c = run p s := by
  induction p generalizing s c with
  | done => rfl
  | branch l r il ir => simp [layout, execute, run, il, ir]
  | act a k ih =>
    cases a <;> simp [layout, execute, run, action, ih, prepend]
    case «calc» op => cases h : checked op s.x s.y <;> simp [h, prepend]
    case guarded => cases h : checked .div s.x s.y <;> simp [h, prepend]
    case probe => cases s.row <;> simp [prepend]

def validate (p : Program) (g : Graph) : Bool :=
  scope p false && decide (layout p = g)

theorem CheckedLowering {p g} (ok : validate p g = true) (s : Mem) (init : s.saved = none) :
    StateOK (.live p s) ∧ ∀ c, execute g s c = run p s := by
  simp [validate] at ok
  exact ⟨by simp [StateOK, init, ok.1], fun c => ok.2 ▸ Simulation p s c⟩

theorem PrefixSimulation {p g} (ok : validate p g = true) (s : Mem) (init : s.saved = none)
    (t : Trace) (c : Cells) :
    RunPrefix p s t ↔ ∃ u, (execute g s c).trace = t ++ u := by
  rw [(CheckedLowering ok s init).2 c]
  rfl

theorem SmallStepSimulation {p g} (ok : validate p g = true)
    (s : Mem) (init : s.saved = none) (c : Cells) :
    ∃ d, Steps (.live p s) (execute g s c).trace d ∧ StateOK d ∧ Terminal d ∧
      (finish d).mem = (execute g s c).mem ∧ (finish d).fault = (execute g s c).fault := by
  obtain ⟨good, same⟩ := CheckedLowering ok s init
  rw [same c]
  exact Complete good

end Flow
