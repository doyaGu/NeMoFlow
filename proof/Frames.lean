import Replay

/- Two nested eng_execute_graph_resume loops. Slot zero denotes the
   watched block on the inner stack and its graph on the outer stack.
   We retain siblings for ordering, but allow arbitrary sibling work,
   including any additional On or Off pulses. -/
namespace Flow.Native.Frames

structure Boundary where
  scope : Nat
  outputs : List Nat
  inputs : List Nat
  children : List Nat
  edges : List Edge

structure Circuit where
  direct : Bool
  exportPulse : Bool
  returnPulse : Bool
  importPulse : Bool
  deriving Repr

def immediate (edges : List Edge) (src dst : Nat) : Bool :=
  edges.any fun e => e.src == src && e.dst == dst && e.initial == 0

-- Derive each hop separately by scanning the owning graph. An output
-- does not wake a graph. Only the parent's link to a graph input does.
def connect (g : Graph) (b : Boundary) : Circuit :=
  let direct := immediate g.edges g.route.pressedIO g.route.offIO
  match g.route.path with
  | [out,_,back] =>
    ⟨direct, b.outputs.contains out.dst && immediate g.edges g.route.pressedIO out.dst,
     b.children.contains b.scope && immediate b.edges out.dst back.src,
     b.inputs.contains back.src && immediate g.edges back.src g.route.offIO⟩
  | _ => ⟨direct,false,false,false⟩

def Circuit.closed (c : Circuit) : Bool :=
  c.direct || (c.exportPulse && c.returnPulse && c.importPulse)

inductive Stage where
  | parent (k : Key) (entry : Bool) (q : List Nat)
  | child (k : Key) (raised : Bool) (q rest : List Nat)
  deriving Repr, DecidableEq

open Stage

def pin (k : Key) (off : Bool) : Key :=
  {k with active := true, stop := k.stop || off, start := k.start || !off}

-- eng_check_ios_activation consumes active graph inputs before stacking
-- active children. Other children can be inserted before the first pop.
def enter (c : Circuit) (k : Key) (entry : Bool) (rest : List Nat) : Stage :=
  let next := if entry && c.importPulse then pin k true else k
  child next false (if next.active then [0] else []) rest

-- eng_find_next after the child returns consumes its output immediately.
def resume (c : Circuit) (p : Priority) (k : Key) (raised : Bool) (rest : List Nat) : Stage :=
  if raised && c.returnPulse then parent k true (wake p 0 rest)
  else parent k false rest

def afterKey (c : Circuit) (p : Priority) (k : Key) (raised : Bool)
    (q rest : List Nat) (sig : Signal) : Stage :=
  if sig == .pressed then
    let out := raised || c.exportPulse
    if c.direct then child (pin k true) out (wake p 0 q) rest
    else child k out q rest
  else child k raised q rest

-- Return codes and sampling follow the native block. Each execution can
-- use an entirely different key binding, number of keys and sampled state.
def call (c : Circuit) (p : Priority) (k : Key) (raised : Bool)
    (q rest : List Nat) (keys : List Bool) : Stage × Signal :=
  let (next, sig) := hostKey k keys
  (afterKey c p next raised q rest sig, sig)

inductive Move (c : Circuit) (p : Priority) : Stage → Signal → Stage → Prop where
  | schedule : Move c p (parent k entry q) .silent (parent k entry (wake p n q))
  | sibling : Move c p (parent k entry ((n+1) :: q)) .silent (parent k entry q)
  | push : Move c p (child k out q rest) .silent (child k out (wake p (n+1) q) rest)
  | pop : Move c p (child k out ((n+1) :: q) rest) .silent (child k out q rest)
  | input : Move c p (child k out q rest) .silent (child (pin k off) out (wake p 0 q) rest)
  | arrival : Move c p (child k out [] rest) .silent (child (pin k off) out [] rest)
  | invoke : Move c p (parent k entry (0 :: rest)) .silent (enter c k entry rest)
  | returnGraph : Move c p (child k out [] rest) .silent (resume c p k out rest)
  | execute (keys : List Bool) :
      Move c p (child k out (0 :: q) rest) (call c p k out q rest keys).2
        (call c p k out q rest keys).1
  | nextFrame : Move c p (parent k entry []) .silent (parent k false [])
  | reset : Move c p s .silent (parent {held := kHeld} false [])

-- An active stale true with no reset pin cannot be on the child stack.
-- Its only route to another visit is via a graph output and a latched input.
def stale (k : Key) := k.held = true ∧ k.start = false ∧ k.stop = false

def Valid (c : Circuit) : Stage → Prop
  | parent k entry q =>
    (entry = true → 0 ∈ q) ∧ (stale k → k.active = true → entry = true ∧ c.importPulse = true)
  | child k raised q _ =>
    q.Nodup ∧ (stale k → 0 ∉ q ∧ (k.active = true →
      raised = true ∧ c.returnPulse = true ∧ c.importPulse = true))

theorem ReturnQueued (c : Circuit) (p : Priority) (k : Key) (rest : List Nat)
    (link : c.returnPulse = true) :
    ∃ q, resume c p k true rest = parent k true q ∧ 0 ∈ q := by
  exact ⟨wake p 0 rest, by simp [resume, link], by simp⟩

theorem PinClearsRisk (k : Key) (off : Bool) : ¬stale (pin k off) := by
  cases off <;> simp [stale, pin]

theorem EnterValid (c : Circuit) (k : Key) (entry : Bool) (rest : List Nat)
    (ok : Valid c (parent k entry (0 :: rest))) : Valid c (enter c k entry rest) := by
  unfold enter
  split
  · simp [Valid, PinClearsRisk, show (pin k true).active = true from rfl]
  · rename_i no
    cases h : k.active
    · simp [Valid, h]
    · have safe : ¬stale k := fun s => no ((Bool.and_eq_true ..).mpr (ok.2 s h))
      simp [Valid, safe, h]

theorem ResumeValid (c : Circuit) (p : Priority) (k : Key) (out : Bool) (rest : List Nat)
    (ok : Valid c (child k out [] rest)) : Valid c (resume c p k out rest) := by
  unfold resume
  split
  · exact ⟨fun _ => by simp, fun s a => ⟨rfl, ((ok.2 s).2 a).2.2⟩⟩
  · rename_i no
    refine ⟨by simp, fun s a => ?_⟩
    obtain ⟨x,y,_⟩ := (ok.2 s).2 a
    exact False.elim (no ((Bool.and_eq_true ..).mpr ⟨x,y⟩))

theorem CallValid (c : Circuit) (closed : c.closed = true) (p : Priority)
    (k : Key) (out : Bool) (q rest : List Nat) (keys : List Bool)
    (ok : Valid c (child k out (0 :: q) rest)) :
    Valid c (call c p k out q rest keys).1 ∧ (call c p k out q rest keys).2 ≠ .released := by
  have safe : ¬stale k := fun s => (ok.2 s).1 (by simp)
  obtain ⟨absent,uniq⟩ := List.nodup_cons.mp ok.1
  unfold call
  rw [HostKeyPoll]
  rcases k with ⟨a,h,on,off⟩
  cases off
  · cases down : keys.all id
    · cases h <;> cases on <;> simp_all [Valid, poll, afterKey, stale]
    · have clear : (!on && h) = false := by cases h <;> cases on <;> simp_all [stale]
      have pulse := @WakeUnique p q 0 uniq
      simp only [poll, clear]
      cases d : c.direct <;>
        simp_all [Circuit.closed, Valid, poll, afterKey, PinClearsRisk, stale, pin]
  · simp [Valid, poll, afterKey, absent, uniq]

variable {c : Circuit} {p : Priority} {s t : Stage} {sig : Signal}

theorem FrameDrained {k : Key} {entry : Bool} (ok : Valid c (parent k entry [])) :
    entry = false ∧ (stale k → k.active = false) := by
  have clear : entry = false := by simpa using ok.1
  exact ⟨clear, fun risk => by
    cases a : k.active
    · rfl
    · have h := (ok.2 risk a).1; simp [clear] at h⟩

theorem MoveValid (closed : c.closed = true) (ok : Valid c s) (m : Move c p s sig t) :
    Valid c t ∧ sig ≠ .released := by
  cases m with
  | schedule => exact ⟨⟨fun h => (memberWake _).mpr (Or.inr (ok.1 h)),ok.2⟩, by decide⟩
  | sibling =>
    exact ⟨⟨fun h => (List.mem_cons.mp (ok.1 h)).resolve_left (Nat.succ_ne_zero _ |>.symm),ok.2⟩, by decide⟩
  | push =>
    refine ⟨⟨WakeUnique ok.1,fun h => ⟨?_,(ok.2 h).2⟩⟩, by decide⟩
    exact fun m => (ok.2 h).1 (((memberWake _).mp m).resolve_left (Nat.succ_ne_zero _).symm)
  | pop =>
    exact ⟨⟨(List.nodup_cons.mp ok.1).2,fun h =>
      ⟨fun m => (ok.2 h).1 (List.mem_cons_of_mem _ m),(ok.2 h).2⟩⟩, by decide⟩
  | input => exact ⟨⟨WakeUnique ok.1,by simp [PinClearsRisk]⟩, by decide⟩
  | arrival => simp [Valid,PinClearsRisk]
  | invoke => exact ⟨EnterValid _ _ _ _ ok, by decide⟩
  | returnGraph => exact ⟨ResumeValid _ _ _ _ _ ok, by decide⟩
  | execute => exact CallValid _ closed _ _ _ _ _ _ ok
  | nextFrame =>
    have h := FrameDrained ok
    exact ⟨⟨by simp, fun risk => by simp [h.2 risk]⟩, by decide⟩
  | reset => simp [Valid]

inductive Run (c : Circuit) (p : Priority) : Stage → List Signal → Stage → Prop where
  | nil {s : Stage} : Run c p s [] s
  | cons {s t u : Stage} {sig : Signal} {more : List Signal} : Move c p s sig u → Run c p u more t → Run c p s (sig :: more) t

theorem Prefix (closed : c.closed = true) {xs : List Signal}
    (run : Run c p s xs t) (ok : Valid c s) : Valid c t ∧ .released ∉ xs := by
  induction run with
  | nil => exact ⟨ok, by simp⟩
  | cons move _ ih =>
    obtain ⟨next, quiet⟩ := MoveValid closed ok move
    obtain ⟨last, rest⟩ := ih next
    exact ⟨last, fun h => ((List.mem_cons.mp h).resolve_right rest).symm |> quiet⟩

-- This certificate has no retail whitelist and no frame-stable-key
-- hypothesis. Resolve the actual key ports, then check the three owners.
def certified (g : Graph) (b : Boundary) : Bool :=
  g.portsMatch && (connect g b).closed &&
  decide (g.route.release ∉ g.links g.route.pressedIO) &&
  match g.keys.lookup g.route.key with
  | none => false
  | some k => k.start == g.onIO && k.stop == g.route.offIO &&
      k.pressed == g.route.pressedIO && k.released == g.releaseIO

def links (g : Graph) (xs : List Signal) : List Nat :=
  xs.flatMap fun
    | .silent => []
    | .pressed => g.links g.route.pressedIO
    | .released => g.links g.releaseIO

theorem NestedUnreachable (g : Graph) (b : Boundary) (valid : certified g b = true)
    (p : Priority) (held : Bool) (xs : List Signal) (t : Stage)
    (run : Run (connect g b) p (parent {held} false []) xs t) :
    g.route.release ∉ links g xs := by
  simp only [certified, Bool.and_eq_true, decide_eq_true_eq] at valid
  obtain ⟨⟨⟨_,closed⟩,unique⟩,_⟩ := valid
  have quiet := (Prefix closed run (by simp [Valid])).2
  intro hit
  obtain ⟨sig,seen,sent⟩ := List.mem_flatMap.mp hit
  cases sig with
  | silent => contradiction
  | pressed => exact unique sent
  | released => exact quiet seen

end Flow.Native.Frames
