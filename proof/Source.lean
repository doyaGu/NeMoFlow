import Std

/- S4 synchronous profile. One active Run handler, two int32 registers and
   one bool register. One lexical let per path, in tail scope. No implicit
   conversions or references. The host can expose one read-only row. -/
namespace Flow

inductive Op where | add | sub | mul | div | rem
  deriving DecidableEq, Repr

def checked (op : Op) (x y : Int32) : Option Int32 :=
  let a := x.toInt
  let b := y.toInt
  let bounded (z : Int) :=
    if -2147483648 ≤ z ∧ z ≤ 2147483647 then some z.toInt32 else none
  match op with
  | .add => bounded (a + b)
  | .sub => bounded (a - b)
  | .mul => bounded (a * b)
  | .div | .rem =>
    if b = 0 ∨ (a = -2147483648 ∧ b = -1) then none
    else bounded (if op = .div then a.tdiv b else a.tmod b)

structure Mem where
  x : Int32
  y : Int32
  flag : Bool
  row : Option Int32 := none
  saved : Option Int32 := none
  deriving DecidableEq, Repr

inductive Act where
  | save | restore | calc (op : Op) | flip | swap | guarded | probe | emit
  deriving DecidableEq, Repr

inductive Program where
  | done
  | act (a : Act) (k : Program)
  | branch (yes no : Program)
  deriving DecidableEq, Repr

-- Destination types are intrinsic. 'saved' is not a writable destination.
def scope : Program → Bool → Bool
  | .done, _ => true
  | .branch l r, b => scope l b && scope r b
  | .act .save k, b => !b && scope k true
  | .act .restore k, b => b && scope k b
  | .act _ k, b => scope k b

inductive Tag where
  | rx | ry | rb | bind | stageX | stageY | wx | wy | wb | send | cell | err | fault
  deriving DecidableEq, Repr

-- An error retains its operands even when the Result is consumed locally.
inductive Event where
  | value (kind : Tag) (v : Int32)
  | missing
  | arithFault (op : Op) (x y : Int32)
  deriving DecidableEq, Repr

def Event.tag : Event → Tag
  | .value t _ => t
  | .missing => .err
  | .arithFault .. => .fault

abbrev Trace := List Event
def bit (b : Bool) : Int32 := if b then 1 else 0

structure Result where
  mem : Mem
  trace : Trace
  fault : Option Op := none
  deriving DecidableEq, Repr

open Event in
def action (a : Act) (s : Mem) : Result :=
  match a with
  | .save => ⟨{s with saved := some s.x}, [value .rx s.x, value .bind s.x], none⟩
  | .restore => ⟨{s with y := s.saved.getD 0}, [value .wy (s.saved.getD 0)], none⟩
  | .flip => ⟨{s with flag := !s.flag}, [value .rb (bit s.flag), value .wb (bit (!s.flag))], none⟩
  | .calc op =>
    let reads := [value .rx s.x, value .ry s.y]
    match checked op s.x s.y with
    | some z => ⟨{s with x := z}, reads ++ [value .wx z], none⟩
    | none => ⟨s, reads ++ [arithFault op s.x s.y], some op⟩
  | .swap => ⟨{s with x := s.y, y := s.x},
      [value .ry s.y, value .stageX s.y, value .rx s.x, value .stageY s.x,
       value .wx s.y, value .wy s.x], none⟩
  | .guarded =>
    let reads := [value .ry s.y, value .stageX s.y, value .rx s.x, value .ry s.y]
    match checked .div s.x s.y with
    | some z => ⟨{s with x := s.y, y := z},
        reads ++ [value .stageY z, value .wx s.y, value .wy z], none⟩
    | none => ⟨s, reads ++ [arithFault .div s.x s.y], some .div⟩
  | .probe =>
    match s.row with
    | some v => ⟨s, [value .cell v], none⟩
    | none => ⟨s, [value .cell 0, missing], none⟩
  | .emit => ⟨s, [value .send 0], none⟩

def prepend (t : Trace) (r : Result) : Result := {r with trace := t ++ r.trace}

def run : Program → Mem → Result
  | .done, s => ⟨s, [], none⟩
  | .branch l r, s =>
    prepend [.value .rb (bit s.flag)] (if s.flag then run l s else run r s)
  | .act a k, s =>
    let r := action a s
    if r.fault.isSome then r else prepend r.trace (run k r.mem)

inductive Config where
  | live (p : Program) (s : Mem)
  | failed (op : Op) (s : Mem)

def StateOK : Config → Prop
  | .live p s => scope p s.saved.isSome = true
  | .failed op s => checked op s.x s.y = none

def advance (k : Program) (r : Result) : Config :=
  match r.fault with
  | some op => .failed op r.mem
  | none => .live k r.mem

inductive Step : Config → Trace → Config → Prop where
  | act (a k s) : Step (.live (.act a k) s) (action a s).trace (advance k (action a s))
  | test (l r s) : Step (.live (.branch l r) s) [.value .rb (bit s.flag)]
      (.live (if s.flag then l else r) s)

def Terminal : Config → Prop
  | .live .done _ => True
  | .failed op s => checked op s.x s.y = none
  | _ => False

theorem RelativeProgress {c} (h : StateOK c) : Terminal c ∨ ∃ t d, Step c t d := by
  cases c with
  | failed => exact .inl h
  | live p s =>
    cases p with
    | done => exact .inl trivial
    | act a k => exact .inr ⟨_, _, .act a k s⟩
    | branch l r => exact .inr ⟨_, _, .test l r s⟩

theorem Preservation {c t d} (h : StateOK c) (st : Step c t d) : StateOK d := by
  cases st with
  | test l r s =>
    simp [StateOK, scope] at h
    cases hs : s.flag <;> simp [StateOK, hs, h]
  | act a k s =>
    cases a <;> simp [StateOK, scope, advance, action] at h ⊢
    all_goals try exact h
    all_goals try exact h.2
    case «calc» op => cases e : checked op s.x s.y <;> simp [StateOK, h, e]
    case guarded => cases e : checked .div s.x s.y <;> simp [StateOK, h, e]
    case probe => cases s.row <;> simp [StateOK, h]

theorem RestoreBound {s : Mem} {k : Program}
    (ok : StateOK (.live (.act .restore k) s)) :
    ∃ v, s.saved = some v ∧ (action .restore s).mem.y = v := by
  cases h : s.saved <;> simp [StateOK, scope, h, action] at ok ⊢

theorem SnapshotSafety (p : Program) (s : Mem) (v : Int32)
    (bound : s.saved = some v) (ok : scope p true = true) : (run p s).mem.saved = some v := by
  induction p generalizing s with
  | done => exact bound
  | branch l r il ir =>
    simp [scope] at ok
    cases hs : s.flag <;> simp [run, hs, prepend, il s bound ok.1, ir s bound ok.2]
  | act a k ih =>
    have stable : (action a s).mem.saved = some v := by
      cases a <;> simp [action, scope, bound] at ok ⊢
      all_goals split <;> simp [bound]
    have tailOK : scope k true = true := by cases a <;> simp_all [scope]
    simp only [run]
    split
    · exact stable
    · exact ih _ stable tailOK

theorem Capture (p : Program) (s : Mem) (ok : scope p true = true) :
    (run (.act .save p) s).mem.saved = some s.x :=
  SnapshotSafety p _ s.x rfl ok

theorem FailedUpdate (s : Mem) (h : checked .div s.x s.y = none) (k : Program) :
    (run (.act .guarded k) s).mem = s ∧ (run (.act .guarded k) s).fault = some .div := by
  simp [run, action, h]

end Flow
