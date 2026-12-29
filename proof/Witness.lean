import Frames

/- Erase unrelated work from the very same observations replayed by the
   full graph. Each retained transition constructs a legal Move. -/
namespace Flow.Native.Frames
open Stage

def initial : Stage := parent {} false []

variable {c : Circuit} {p : Priority} {s t : Stage} {sig : Signal}

theorem Snoc {base : Stage} {xs : List Signal} (run : Run c p base xs s) (m : Move c p s sig t) :
    Run c p base (xs ++ [sig]) t := by
  induction run with
  | nil => exact .cons m .nil
  | cons first _ ih => exact .cons first (ih m)

structure Path (c : Circuit) (p : Priority) where
  stage : Stage
  legal : ∃ xs, Run c p initial xs stage

instance : DecidableEq (Path c p) := fun x y =>
  if h : x.stage = y.stage then isTrue (by cases x; cases y; simp_all)
  else isFalse (fun e => h (congrArg Path.stage e))

def start (c : Circuit) (p : Priority) : Path c p :=
  ⟨initial, [], .nil⟩

def advance (h : ∃ xs, Run c p initial xs s) (m : Move c p s sig t) : Path c p :=
  ⟨t, by obtain ⟨xs,run⟩ := h; exact ⟨_, Snoc run m⟩⟩

-- At entry the caller may already have scheduled this scope. In that
-- case the outstanding return must be consumed, not a second activation.
def beginVisit : Path c p → Option (Path c p)
  | ⟨parent _ _ [],h⟩ =>
    let queued := advance h (Move.schedule (n := 0))
    some (advance queued.legal .invoke)
  | ⟨parent _ _ (0 :: _),h⟩ => some (advance h .invoke)
  | _ => none

def input (off delayed : Bool) : Path c p → Option (Path c p)
  | ⟨child _ _ q _,h⟩ =>
    if delayed then
      match q with
      | [] => some (advance h (.arrival (off := off)))
      | _ => none
    else some (advance h (.input (off := off)))
  | _ => none

def sampleKey (down held active : Bool) (mask : Nat) : Path c p → Option (Path c p)
  | ⟨child k _ (0 :: _) _,h⟩ =>
    let (next, sig) := hostKey k [down]
    if next.held == held && next.active == active && next.mask sig == mask then
      some (advance h (.execute [down]))
    else none
  | _ => none

def observe (g : Graph) (path : Path c p) (e : Event) : Option (Path c p) :=
  match e with
  | .sample n _ down held active mask =>
    if n == g.route.key then sampleKey down held active mask path else some path
  | .fire id | .arrive id => do
    let edge ← g.edges.find? fun link => link.id == id
    let due := match e with | .arrive _ => true | _ => false
    if edge.dst == g.onIO then input false due path
    else if edge.dst == g.route.offIO then
      -- The model already delivered self-Off or a parent's pending Off.
      -- Never manufacture the former from the recorded feedback event.
      match path.stage with
      | child k _ _ _ =>
        if k.stop then some path
        else if edge.src == g.route.pressedIO then none
        else input true due path
      | _ => none
    else some path
  | _ => some path

def leave : Path c p → Option (Path c p)
  | ⟨child _ _ [] _,h⟩ => some (advance h .returnGraph)
  | _ => none

def boundary (returned frameEnd : Bool) : Path c p → Option (Path c p)
  | path@⟨parent _ entry q,h⟩ =>
    if entry != returned then none
    else if frameEnd then
      match q with
      | [] => some (advance h .nextFrame)
      | _ => none
    else some path
  | _ => none

def project (g : Graph) (path : Path c p) (v : Visit) : Option (Path c p) := do
  let first ← beginVisit path
  let last ← v.expected.foldlM (observe g) first
  boundary v.returned v.frameEnd (← leave last)

def joint (g : Graph) (s : Machine × Path c p) (v : Visit) : Option (Machine × Path c p) := do
  return (← visit g s.1 v, ← project g s.2 v)

theorem Correspondence (g : Graph) (b : Boundary) (valid : certified g b = true)
    (runs : List (Nat × Visit))
    (ok : compressed (joint g) ({}, start (connect g b) g.priority) runs = true) :
    ∃ m path xs, (expand runs).foldlM (joint g) ({}, start (connect g b) g.priority) =
      some (m, path) ∧ Run (connect g b) g.priority initial xs path.stage ∧
      g.route.release ∉ links g xs := by
  obtain ⟨⟨m,path⟩,eq⟩ := ReplaySound _ _ _ ok
  obtain ⟨xs,run⟩ := path.legal
  exact ⟨m,path,xs,eq,run,NestedUnreachable g b valid _ false xs _ run⟩

end Flow.Native.Frames

-- Small fixtures for machines without the retail documents. Even a
-- different sample on immediate re-entry must give Off precedence.
namespace Flow.Native.Frames

private def viaParent : Circuit := ⟨false,true,true,true⟩
private def runReturn (cut sampled : Bool) : Option Stage := do
  let p := start viaParent (fun _ => 0)
  let s ← beginVisit p
  let s ← input false false s
  let s ← sampleKey true true true 4 s
  let s ← boundary true cut (← leave s)
  let s ← beginVisit s
  let s ← sampleKey sampled true false 0 s
  let s ← boundary false true (← leave s)
  return s.stage

example : runReturn true true = none := by decide
example : runReturn false false = some (.parent {held := true} false []) := by decide
example : runReturn false true = runReturn false false := by decide
example : (viaParent.closed, {viaParent with importPulse := false}.closed) =
    (true,false) := by decide
example : (call {viaParent with returnPulse := false} (fun _ => 0)
    ⟨true,true,false,false⟩ false [] [] [false]).2 = .released := by decide

end Flow.Native.Frames
