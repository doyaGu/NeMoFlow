import KeyEvent

namespace Flow.Native

-- Shared observable operations. The active list is in loaded slot order.
-- The arguments to sample are the key state and current host input.
structure Dispatch where
  ready : List Nat → List Nat → List Nat
  enqueue : Priority → Nat → List Nat → List Nat
  sample : Key → Bool → Key × Signal
  expire : List Timer → List Timer × List Edge

def ordinary : Dispatch :=
  ⟨fun children active => children.filter (active.contains ·), wake,
   fun k down => hostKey k [down], tick⟩

namespace VM

-- Logical bits in increasing slot order. A hole is a zero bit; a set bit
-- names its bound child. The same scan applies to extra words above 63.
abbrev Bits := List (Option Nat)

def mask (slots active : List Nat) : Bits :=
  slots.map fun n => if active.contains n then some n else none

def takeLow : Bits → Option (Nat × Bits)
  | [] => none
  | none :: bits => takeLow bits
  | some n :: bits => some (n,bits)

def pop : List Nat → Option (Nat × List Nat)
  | [] => none
  | n :: q => some (n,q)

theorem LowBit (bits : Bits) :
    (takeLow bits).map (fun (n, tail) => (n,tail.reduceOption)) =
      pop bits.reduceOption := by
  induction bits with
  | nil => rfl
  | cons x xs ih => cases x <;> first | exact ih | rfl

def prepare (slots active : List Nat) := (mask slots active).reduceOption

theorem PrepareQueue (slots active : List Nat) :
    prepare slots active = slots.filter (active.contains ·) := by
  induction slots with
  | nil => rfl
  | cons n ns ih =>
    unfold prepare mask at *
    cases h : active.contains n <;>
      simp only [List.map_cons, List.filter_cons, h, Bool.false_eq_true, ↓reduceIte] <;>
      first | exact ih | exact congrArg (n :: ·) ih

-- flush writes top last. A dynamic insertion moves past exactly the
-- strictly higher priorities. In particular it passes no equal priority.
def shift (p : Priority) (n : Nat) : List Nat → List Nat
  | [] => [n]
  | x :: rest =>
    if p x > p n then shift p n rest ++ [x]
    else rest.reverse ++ [x,n]

theorem ShiftOrder (p : Priority) (n : Nat) (q : List Nat) :
    shift p n q = (insertReady p n q).reverse := by
  induction q with
  | nil => rfl
  | cons h t ih =>
    by_cases higher : p h > p n
    · simp [shift, insertReady, higher, Int.not_le.mpr higher, ih]
    · simp [shift, insertReady, higher, Int.le_of_not_gt higher]

def enqueue (p : Priority) (n : Nat) (q : List Nat) :=
  if q.contains n then q else (shift p n q).reverse

theorem Enqueue (p : Priority) (n : Nat) (q : List Nat) :
    enqueue p n q = wake p n q := by simp [enqueue, wake, ShiftOrder]

theorem TailJump (p : Priority) (n : Nat) (q : List Nat) (fresh : n ∉ q)
    (top : ∀ h t, q = h :: t → p h ≤ p n) : enqueue p n q = n :: q := by
  rw [Enqueue, wake, if_neg fresh]
  cases q with
  | nil => rfl
  | cons h t => simp [insertReady, top h t rfl]

-- Publishing the ready set on a host exit preserves the next pop,
-- including after part of a statically ordered mask has been consumed.
theorem Publish (bits : Bits) :
    (bits.reduceOption.reverse).reverse = bits.reduceOption := List.reverse_reverse _

def sample (k : Key) (down : Bool) :=
  vmKey k down (k.active && !k.start && !k.stop)

theorem Sample (k : Key) (down : Bool) : sample k down = hostKey k [down] := by
  apply VMKeyPoll
  simp [and_assoc]

-- A sleep hit is a stuttering transition on the block's private state.
-- Execution accounting is still observable. This is not a skipped edge.
theorem Sleep (held : Bool) :
    sample ⟨true,held,false,false⟩ held = (⟨true,held,false,false⟩,.silent) := by
  cases held <;> rfl

def sweep : List Timer → List Timer × List Edge
  | [] => ([],[])
  | t :: ts =>
    let (keep,due) := sweep ts
    if t.left > 1 then ({t with left := t.left - 1} :: keep,due)
    else (keep,t.edge :: due)

theorem Expiry (ts : List Timer) : sweep ts = tick ts := by
  induction ts with
  | nil => rfl
  | cons t ts ih =>
    by_cases later : t.left > 1 <;> simp [sweep, ih, tick, later]

theorem LastEdge (e : Edge) (one : e.initial = 1) (fresh : e.current = 0) :
    sweep (arm e []) = ([],[e]) := by simp [arm, Edge.start, one, fresh, sweep]

def compiled : Dispatch := ⟨prepare,enqueue,sample,sweep⟩

theorem DispatchEq : compiled = ordinary := by
  unfold compiled ordinary
  rw [funext (fun slots => funext (PrepareQueue slots)),
      funext (fun p => funext fun n => funext (Enqueue p n)),
      funext (fun k => funext (Sample k)), funext Expiry]

end VM
end Flow.Native
