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

-- A fused re-entry does not take nextFrame. There is no constructor
-- accepting an ordinary suffix in place of the VM execution.
inductive Execution (c : Circuit) (p : Priority) : Stage → List Signal → Stage → Prop where
  | nil {s : Stage} : Execution c p s [] s
  | cons {s t u : Stage} {sig : Signal} {xs : List Signal} :
      Step c p s sig u → Execution c p u xs t → Execution c p s (sig :: xs) t

theorem Simulate {c : Circuit} {p : Priority} {s t : Stage} {xs : List Signal}
    (run : Execution c p s xs t) : Run c p s xs t := by
  induction run with
  | nil => exact .nil
  | cons step _ ih => exact .cons (RefineStep step) ih

-- Conversely, every observed ordinary step admits a VM expansion. For a
-- host call the projected input is the conjunction of all sampled keys.
theorem ExpandStep {c : Circuit} {p : Priority} {s t : Stage} {sig : Signal}
    (step : Move c p s sig t) : Step c p s sig t := by
  cases step with
  | schedule => rw [← Enqueue]; exact .schedule
  | sibling => exact .sibling
  | push => rw [← Enqueue]; exact .push
  | pop => exact .pop
  | input => rw [← Enqueue]; exact .input
  | arrival => exact .arrival
  | invoke => rw [← BeginChild]; exact .invoke
  | returnGraph => unfold resume; rw [← Enqueue]; exact .returnGraph
  | execute keys =>
    rename_i k out q rest
    have h := Step.execute (c := c) (p := p) (k := k) (out := out)
      (q := q) (rest := rest) (keys.all id)
    rw [KeyOp] at h
    unfold call at *
    rw [HostKeyPoll] at *
    simpa using h
  | nextFrame => exact .nextFrame
  | reset => exact .reset

theorem ExpandRun {c : Circuit} {p : Priority} {s t : Stage} {xs : List Signal}
    (run : Run c p s xs t) : Execution c p s xs t := by
  induction run with
  | nil => exact .nil
  | cons step _ ih => exact .cons (ExpandStep step) ih

-- An OSR exit may resume only from the same state. The two halves
-- compose with no replay of the last host call or lost pending signal.
theorem Resume {c : Circuit} {p : Priority} {s u t : Stage} {xs ys : List Signal}
    (vm : Execution c p s xs u) (rest : Run c p u ys t) :
    Run c p s (xs ++ ys) t := by
  induction vm with
  | nil => exact rest
  | cons step _ ih => exact .cons (RefineStep step) (ih rest)

theorem Unreachable (g : Graph) (b : Boundary) (valid : certified g b = true)
    (p : Priority) (held : Bool) (xs : List Signal) (t : Stage)
    (run : Execution (connect g b) p (parent {held} false []) xs t) :
    g.route.release ∉ links g xs :=
  NestedUnreachable g b valid p held xs t (Simulate run)

theorem Correspondence (g : Graph) (b : Boundary) (valid : certified g b = true)
    (runs : List (Nat × Visit))
    (ok : compressed (joint g) ({}, start (connect g b) g.priority) runs = true) :
    ∃ m path xs, (expand runs).foldlM (joint g) ({}, start (connect g b) g.priority) =
      some (m, path) ∧ Execution (connect g b) g.priority initial xs path.stage ∧
      g.route.release ∉ links g xs := by
  obtain ⟨m,path,xs,eq,run,_⟩ := Frames.Correspondence g b valid runs ok
  have vm := ExpandRun run
  exact ⟨m,path,xs,eq,vm,Unreachable g b valid _ false xs _ vm⟩

-- Raw (dispatch kind, saved object) pairs from the read-only VM observer.
-- In these small graphs the first pop uses the mask. Materializing the
-- stack is irreversible until the next entry. No OSR marker is admissible.
abbrev Mark := Nat × Nat

-- Only clean, still-active Key Event polls can disappear as a group
-- in the watched graphs. An empty visit may be waiting for input.
def sleeping : List Event → Bool
  | [] => true
  | .run n true :: .sample m _ down held true 0 :: more =>
      n == m && down == held && sleeping more
  | _ => false

-- Expand physical branch markers into the same key pulse observations.
-- A fast idle return (11) can only replace an unchanged silent poll.
def keyRest (n mask : Nat) (down held active : Bool) (ms : List Mark) : Option (List Mark) :=
  match mask,ms with
  | 4,(9,m) :: rest | 8,(10,m) :: rest => if n == m then some rest else none
  | 4,_ | 8,_ => none
  | 0,(11,m) :: rest => if n == m && down == held && active then some rest else none
  | _,_ => some ms

def dispatches (physical first stack : Bool) : List Event → List Mark → Bool
  | [], ms => ms.isEmpty
  | .run n _ :: events, (3,m) :: ms =>
      !stack && n == m && dispatches physical false false events ms
  | .run n _ :: events, (4,m) :: ms =>
      !first && n == m && dispatches physical false true events ms
  | .run n _ :: events, (8,m) :: ms =>
      physical && !first && n == m && dispatches physical false stack events ms
  | .sample n _ down held active mask :: events, (5,m) :: ms =>
      n == m && match (if physical then keyRest n mask down held active ms else some ms) with
        | some rest => dispatches physical first stack events rest
        | none => false
  | .run .. :: _, _ | .sample .. :: _, _ => false
  | _ :: events, ms => dispatches physical first stack events ms

def observed (scope : Nat) (v : Visit) (ms : List Mark) (physical := false) : Bool :=
  match ms with
  | (1,n) :: more => n == scope && dispatches physical true false v.expected more
  | (2,n) :: more => n == scope && v.inputs.isEmpty && dispatches physical true false v.expected more
  | [(7,n)] => physical && n == scope && v.inputs.isEmpty && sleeping v.expected
  | _ => false

-- Run-length compression groups identical triples only.
def aligned (scope : Nat) : List (Nat × Visit) → List (List Mark × List Mark) → Bool
  | [], [] => true
  | (count,v) :: vs, (logical,physical) :: more =>
      count != 0 && observed scope v logical && observed scope v physical true && aligned scope vs more
  | _, _ => false

private def pollVisit : Visit :=
  ⟨[],[],[],[.run 2 true,.sample 2 42 false false true 0],false,true⟩

private def releaseVisit : Visit :=
  {pollVisit with expected := [.run 2 true,.sample 2 42 false false true 8]}

example : observed 1 pollVisit [(7,1)] true = true := by decide
example : observed 1 releaseVisit [(7,1)] true = false := by decide
example : observed 1 releaseVisit [(1,1),(3,2),(5,2),(10,2)] true = true := by decide
example : observed 1 releaseVisit [(1,1),(3,2),(5,2),(9,2)] true = false := by decide
example : observed 1 releaseVisit [(1,1),(3,2),(5,2),(10,3)] true = false := by decide
example : observed 1 pollVisit [(2,1),(3,2),(5,2)] = true := by decide
example : observed 1 pollVisit [(1,1),(3,2)] = false := by decide
example : observed 1 pollVisit [(1,1),(3,2),(5,2),(6,2)] = false := by decide
example : observed 1 pollVisit [(1,1),(3,4),(5,2)] = false := by decide
example : observed 1 pollVisit [(2,1),(4,2),(5,2)] = false := by decide

end Flow.Native.VM
