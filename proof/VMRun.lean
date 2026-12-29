import NestedReplay

namespace Flow.Native.VM
open Frames Frames.Stage

-- Project both VM frames onto the watched slot (0). Siblings are kept on
-- the stacks but their host code may produce arbitrary additional inputs.
def beginChild (c : Circuit) (k : Key) (entry : Bool) (rest : List Nat) :=
  let next := if entry && c.importPulse then pin k true else k
  child next false (prepare [0] (if next.active then [0] else [])) rest

theorem BeginChild (c : Circuit) (k : Key) (entry : Bool) (rest : List Nat) :
    beginChild c k entry rest = enter c k entry rest := by
  unfold beginChild enter
  split <;> cases k <;> rename_i active _ _ _ <;> cases active <;> rfl

def finishChild (c : Circuit) (p : Priority) (k : Key) (raised : Bool) (rest : List Nat) :=
  if raised && c.returnPulse then parent k true (enqueue p 0 rest)
  else parent k false rest

def keyOp (c : Circuit) (p : Priority) (k : Key) (raised : Bool)
    (q rest : List Nat) (down : Bool) : Stage × Signal :=
  let (next,sig) := sample k down
  let out := raised || (sig == .pressed && c.exportPulse)
  if sig == .pressed && c.direct then
    (child (pin next true) out (enqueue p 0 q) rest,sig)
  else (child next out q rest,sig)

theorem KeyOp (c : Circuit) (p : Priority) (k : Key) (raised : Bool)
    (q rest : List Nat) (down : Bool) :
    keyOp c p k raised q rest down = call c p k raised q rest [down] := by
  unfold keyOp call
  rw [Sample, Enqueue]
  cases hostKey k [down] with
  | mk next sig =>
    cases sig <;> cases direct : c.direct <;> simp [afterKey, direct]

inductive Step (c : Circuit) (p : Priority) : Stage → Signal → Stage → Prop where
  | schedule : Step c p (parent k entry q) .silent (parent k entry (enqueue p n q))
  | sibling : Step c p (parent k entry ((n+1) :: q)) .silent (parent k entry q)
  | push : Step c p (child k out q rest) .silent (child k out (enqueue p (n+1) q) rest)
  | pop : Step c p (child k out ((n+1) :: q) rest) .silent (child k out q rest)
  | input : Step c p (child k out q rest) .silent (child (pin k off) out (enqueue p 0 q) rest)
  | arrival : Step c p (child k out [] rest) .silent (child (pin k off) out [] rest)
  | invoke : Step c p (parent k entry (0 :: rest)) .silent (beginChild c k entry rest)
  | returnGraph : Step c p (child k out [] rest) .silent (finishChild c p k out rest)
  | execute (down : Bool) :
      Step c p (child k out (0 :: q) rest) (keyOp c p k out q rest down).2
        (keyOp c p k out q rest down).1
  | sleep : Step c p (child ⟨true,h,false,false⟩ out (0 :: q) rest) .silent
      (child ⟨true,h,false,false⟩ out q rest)
  | jump (fresh : 0 ∉ q) (top : ∀ h t, q = h :: t → p h ≤ p 0) :
      Step c p (child k out q rest) .silent (child (pin k off) out (0 :: q) rest)
  | nextFrame : Step c p (parent k entry []) .silent (parent k false [])
  | reset : Step c p s .silent (parent {held := kHeld} false [])

theorem RefineStep {c : Circuit} {p : Priority} {s t : Stage} {sig : Signal}
    (step : Step c p s sig t) : Move c p s sig t := by
  cases step with
  | schedule => rw [Enqueue]; exact .schedule
  | sibling => exact .sibling
  | push => rw [Enqueue]; exact .push
  | pop => exact .pop
  | input => rw [Enqueue]; exact .input
  | arrival => exact .arrival
  | invoke => rw [BeginChild]; exact .invoke
  | returnGraph => unfold finishChild; rw [Enqueue]; exact .returnGraph
  | execute down => rw [KeyOp]; exact .execute [down]
  | sleep =>
    rename_i h out q rest
    cases h
    · exact .execute [false]
    · exact .execute [true]
  | jump fresh top => rw [← TailJump _ _ _ fresh top, Enqueue]; exact .input
  | nextFrame => exact .nextFrame
  | reset => exact .reset

-- A fused re-entry does not take nextFrame. A side exit resumes with
-- precisely the published stacks, never a fresh call or an arbitrary state.
inductive Execution (c : Circuit) (p : Priority) : Stage → List Signal → Stage → Prop where
  | nil {s : Stage} : Execution c p s [] s
  | cons {s t u : Stage} {sig : Signal} {xs : List Signal} :
      Step c p s sig u → Execution c p u xs t → Execution c p s (sig :: xs) t
  | fallback {s t : Stage} {xs : List Signal} : Run c p s xs t → Execution c p s xs t

theorem Simulate {c : Circuit} {p : Priority} {s t : Stage} {xs : List Signal}
    (run : Execution c p s xs t) : Run c p s xs t := by
  induction run with
  | nil => exact .nil
  | cons step _ ih => exact .cons (RefineStep step) ih
  | fallback rest => exact rest

theorem Unreachable (g : Graph) (b : Boundary) (valid : certified g b = true)
    (p : Priority) (held : Bool) (xs : List Signal) (t : Stage)
    (run : Execution (connect g b) p (parent {held} false []) xs t) :
    g.route.release ∉ links g xs :=
  NestedUnreachable g b valid p held xs t (Simulate run)

end Flow.Native.VM

namespace Flow.Native.VM

-- Raw (dispatch kind, saved object) pairs from the read-only VM observer.
-- In these small graphs the first pop uses the mask. Materializing the
-- stack is irreversible until the next entry. No OSR marker is admissible.
abbrev Mark := Nat × Nat

def dispatches (first stack : Bool) : List Event → List Mark → Bool
  | [], ms => ms.isEmpty
  | .run n _ :: events, (3,m) :: ms =>
      !stack && n == m && dispatches false false events ms
  | .run n _ :: events, (4,m) :: ms =>
      !first && n == m && dispatches false true events ms
  | .sample n .. :: events, (5,m) :: ms =>
      n == m && dispatches first stack events ms
  | .run .. :: _, _ | .sample .. :: _, _ => false
  | _ :: events, ms => dispatches first stack events ms

def observed (scope : Nat) (v : Visit) : List Mark → Bool
  | (1,n) :: ms => n == scope && dispatches true false v.expected ms
  | (2,n) :: ms => n == scope && v.inputs.isEmpty && dispatches true false v.expected ms
  | _ => false

-- Each run-length group shares both the visit and its dispatch trace.
def aligned (scope : Nat) : List (Nat × Visit) → List (List Mark) → Bool
  | [], [] => true
  | (count,v) :: vs, ms :: more =>
      count != 0 && observed scope v ms && aligned scope vs more
  | _, _ => false

private def pollVisit : Visit :=
  ⟨[],[],[],[.run 2 true,.sample 2 42 false false true 0],false,true⟩

example : observed 1 pollVisit [(2,1),(3,2),(5,2)] = true := by decide
example : observed 1 pollVisit [(1,1),(3,2)] = false := by decide
example : observed 1 pollVisit [(1,1),(3,2),(5,2),(6,2)] = false := by decide
example : observed 1 pollVisit [(1,1),(3,4),(5,2)] = false := by decide
example : observed 1 pollVisit [(2,1),(4,2),(5,2)] = false := by decide

end Flow.Native.VM
