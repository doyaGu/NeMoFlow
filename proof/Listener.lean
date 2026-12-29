import Schedule

namespace Flow.Native

-- bb_key_event: Off has precedence and preserves the state word. On clears
-- that word before sampling, even when Off left a stale true there.
structure Key where
  active : Bool := false
  held : Bool := false
  start : Bool := false
  stop : Bool := false
  deriving DecidableEq, Repr

inductive Signal where | silent | pressed | released
  deriving DecidableEq, Repr

def poll (k : Key) (down : Bool) : Key × Signal :=
  if k.stop then ({k with active := false, stop := false}, .silent)
  else
    let before := !k.start && k.held
    (⟨true, down, false, false⟩,
     if before == down then .silent else if down then .pressed else .released)

-- Projection of a saved graph onto its unconditionally connected feedback
-- path. The middle link of a three-link path belongs to the parent graph.
structure Route where
  key : Nat
  release : Nat
  pressedIO : Nat
  offIO : Nat
  path : List Edge
  deriving DecidableEq, Repr

def connected (src dst : Nat) : List Edge → Bool
  | [] => src == dst
  | e :: more => e.src == src && e.initial == 0 && e.current == 0 && connected e.dst dst more

inductive ReturnPath where | direct | parent | absent
  deriving DecidableEq, Repr

def feedback (r : Route) : ReturnPath :=
  if connected r.pressedIO r.offIO r.path then
    match r.path with
    | [_] => .direct
    | [_, _, _] => .parent
    | _ => .absent
  else .absent

/- Projected stack. Work 0 is the watched key, 1 the pending return
   through its parent. Other work may arbitrarily interleave, including
   other graph inputs and arrivals. A parent return need not precede
   another poll, but cannot cross a drained frame boundary. Only graph
   inputs wake a stopped key. A pause can skip any number of passes. -/
structure State where
  key : Key := {}
  down : Bool := false
  stack : List Nat := []
  deriving DecidableEq, Repr

def pulse (p : Priority) (s : State) (off : Bool) : State :=
  {s with stack := wake p 0 s.stack,
          key := {s.key with active := true, stop := s.key.stop || off,
                             start := s.key.start || !off}}

def dispatch (p : Priority) (r : Route) (s : State) : State × Signal :=
  let (k, sig) := poll s.key s.down
  let next := {s with key := k}
  if sig == .pressed then
    match feedback r with
    | .direct => (pulse p next true, sig)
    | .parent => ({next with stack := wake p 1 s.stack}, sig)
    | .absent => (next, sig)
  else (next, sig)

inductive Input where
  | pin (off : Bool)
  | other (id : Nat)
  | pop
  | frame (down paused : Bool)
  | reset
  deriving Repr

def step (p : Priority) (r : Route) (s : State) : Input → State × Signal
  | .pin off => (pulse p s off, .silent)
  | .other i => ({s with stack := wake p (i+2) s.stack}, .silent)
  | .pop =>
    match s.stack with
    | [] => (s, .silent)
    | 0 :: rest => dispatch p r {s with stack := rest}
    | 1 :: rest => (pulse p {s with stack := rest} true, .silent)
    | _ :: rest => ({s with stack := rest}, .silent)
  | .frame down paused =>
    if s.stack.isEmpty then
      ({s with down, stack := if s.key.active && !paused then [0] else []}, .silent)
    else (s, .silent)
  | .reset => ({down := s.down, key := {held := s.key.held}}, .silent)

-- A stale true is harmless while stopped. A live true has a latched
-- reset/Off or an outstanding parent return with the key still down.
def Safe (s : State) : Prop :=
  s.key.held = true → s.key.start = false → s.key.stop = false →
    (s.key.active = false ∧ 0 ∉ s.stack) ∨ (s.down = true ∧ 1 ∈ s.stack)

theorem PulseSafe (p : Priority) (s : State) (off : Bool) :
    Safe (pulse p s off) := by cases off <;> simp [Safe, pulse]

theorem DispatchSafe (p : Priority) (r : Route) (valid : feedback r ≠ .absent)
    (s : State) (ready : Safe {s with stack := 0 :: s.stack})
    (unique : 0 ∉ s.stack) :
    Safe (dispatch p r s).1 ∧ (dispatch p r s).2 ≠ .released := by
  rcases s with ⟨⟨active, held, start, stop⟩, down, q⟩
  simp [Safe] at ready
  cases stop
  · cases down
    · cases start <;> cases held <;> simp_all [dispatch, poll, Safe]
    · cases h : feedback r with
      | absent => contradiction
      | direct | parent =>
        cases start <;> cases held <;> simp_all [dispatch, poll, pulse, Safe]
  · simp [dispatch, poll, Safe, unique]

def Good (s : State) := Safe s ∧ s.stack.Nodup

theorem WakeNodup (p : Priority) (s : State) (off : Bool) (h : s.stack.Nodup) :
    (pulse p s off).stack.Nodup := WakeUnique h

theorem StepSafe (p : Priority) (r : Route) (valid : feedback r ≠ .absent)
    (s : State) (ok : Good s) (i : Input) :
    Good (step p r s i).1 ∧ (step p r s i).2 ≠ .released := by
  rcases ok with ⟨safe, uniq⟩
  cases i with
  | reset => simp [step, Good, Safe]
  | pin off => exact ⟨⟨PulseSafe p s off, WakeNodup p s off uniq⟩, by simp [step]⟩
  | other n =>
    refine ⟨⟨?_, WakeUnique uniq⟩, by simp [step]⟩
    intro a b c
    rcases safe a b c with ⟨inactive, mem⟩ | ⟨down, mem⟩
    · exact Or.inl ⟨inactive, fun m => mem (((memberWake 0).mp m).resolve_left (by omega))⟩
    · exact Or.inr ⟨down, (memberWake 1).mpr (Or.inr mem)⟩
  | frame down paused =>
    rcases s with ⟨k, d, _ | ⟨n, q⟩⟩
    · simp [Safe] at safe
      cases h : k.active <;> cases paused <;> simp_all [step, Good, Safe]
    · exact ⟨⟨safe, uniq⟩, by simp [step]⟩
  | pop =>
    rcases s with ⟨k, d, _ | ⟨n, q⟩⟩
    · exact ⟨⟨safe, uniq⟩, by simp [step]⟩
    simp only [List.nodup_cons] at uniq
    match n with
    | 0 =>
      have h := DispatchSafe p r valid ⟨k,d,q⟩ safe uniq.1
      refine ⟨⟨h.1, ?_⟩, h.2⟩
      simp only [step, dispatch]
      split
      · split <;> first | exact WakeUnique uniq.2 | exact uniq.2
      · exact uniq.2
    | 1 =>
      exact ⟨⟨PulseSafe p ⟨k,d,q⟩ true, WakeNodup p ⟨k,d,q⟩ true uniq.2⟩, by simp [step]⟩
    | _+2 =>
      refine ⟨⟨?_, uniq.2⟩, by simp [step]⟩
      intro a b c
      rcases safe a b c with ⟨inactive, mem⟩ | ⟨down, mem⟩
      · exact Or.inl ⟨inactive, fun m => mem (List.mem_cons_of_mem _ m)⟩
      · exact Or.inr ⟨down, (List.mem_cons.mp mem).resolve_left (by omega)⟩

def signals (p : Priority) (r : Route) (s : State) : List Input → List Signal
  | [] => []
  | i :: more => (step p r s i).2 :: signals p r (step p r s i).1 more

theorem NoRelease (p : Priority) (r : Route) (valid : feedback r ≠ .absent)
    (is : List Input) (s : State) (ok : Good s) : .released ∉ signals p r s is := by
  induction is generalizing s with
  | nil => simp [signals]
  | cons i more ih =>
    have h := StepSafe p r valid s ok i
    rw [signals, List.mem_cons]
    exact not_or.mpr ⟨Ne.symm h.2, ih _ h.1⟩

-- Saved IO and link identities. The project check re-extracts these from
-- Gameplay.nmo and requires equality to this list, including both delays.
def retail : List Route := [
  ⟨2141, 2147, 2137, 2136, [⟨2146,2137,2157,0,0⟩, ⟨2236,2157,2156,0,0⟩, ⟨2148,2156,2136,0,0⟩]⟩,
  ⟨2186, 2192, 2182, 2181, [⟨2191,2182,2202,0,0⟩, ⟨2237,2202,2201,0,0⟩, ⟨2193,2201,2181,0,0⟩]⟩,
  ⟨7646, 7663, 7642, 7641, [⟨7664,7642,7641,0,0⟩]⟩,
  ⟨9282, 9299, 9278, 9277, [⟨9300,9278,9277,0,0⟩]⟩,
  ⟨9464, 9481, 9460, 9459, [⟨9482,9460,9459,0,0⟩]⟩,
  ⟨9963, 9980, 9959, 9958, [⟨9981,9959,9958,0,0⟩]⟩,
  ⟨10103,10120,10099,10098,[⟨10121,10099,10098,0,0⟩]⟩,
  ⟨10366,10383,10362,10361,[⟨10384,10362,10361,0,0⟩]⟩]

theorem RetailUnreachable (r : Route) (member : r ∈ retail)
    (p : Priority) (is : List Input) : .released ∉ signals p r {} is := by
  have checked : ∀ x ∈ retail, feedback x ≠ .absent := by decide
  exact NoRelease p r (checked r member) is {} (by simp [Good, Safe])

-- Remove self-Off: an ordinary down/up now reaches Released.
example : .released ∈ signals (fun _ => 0) ⟨9282,9299,9278,9277,[]⟩ {}
    [.frame true false, .pin false, .pop, .frame false false, .pop] := by decide

example : feedback ⟨9282,9299,9278,9277,[⟨9300,9278,9277,2,0⟩]⟩ = .absent := by decide
example : feedback ⟨2141,2147,2137,2136,
    [⟨2146,2137,2157,0,0⟩, ⟨2233,2157,2201,0,0⟩, ⟨2148,2156,2136,0,0⟩]⟩ = .absent := by decide
example : poll ⟨true,true,true,true⟩ false = (⟨false,true,true,false⟩,.silent) := by decide
example : wake (fun n => if n == 3 then 100 else 0) 1 [3,2] = [3,1,2] := by decide
example : wake (fun _ => 0) 2 [1,2] = [1,2] := by decide

end Flow.Native
