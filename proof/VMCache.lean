import VMCode

namespace Flow.Native.VM.Cache

-- Non-wrapping generations within one host lifetime. Sizes may change
-- without a topology change. Restoring a binding requires re-subscription.
structure Stamp where
  epoch : Nat
  visible : Nat
  types : Nat
  ops : Nat
  deriving DecidableEq

inductive Action where
  | host | reuse | refresh | rebind | rebuild
  deriving DecidableEq

def selectPlan (old live : Stamp) (topology binding : Nat) (busy widths : Bool) :=
  if busy then Action.host
  else if old = live then .reuse
  else if old.epoch < topology || old.visible != live.visible || old.types != live.types ||
      old.ops != live.ops || !widths then .rebuild
  else if old.epoch < binding then .rebind
  else .refresh

theorem Reuse (a b : Stamp) (t r : Nat) (busy widths : Bool) :
    selectPlan a b t r busy widths = .reuse ↔ busy = false ∧ a = b := by
  unfold selectPlan
  cases busy <;> simp <;> repeat' split <;> simp_all

theorem Revalidate (a b : Stamp) (t r : Nat) (busy widths : Bool)
    (ok : selectPlan a b t r busy widths = .refresh ∨
          selectPlan a b t r busy widths = .rebind) :
    t ≤ a.epoch ∧ a.visible = b.visible ∧ a.types = b.types ∧ a.ops = b.ops ∧
    widths = true ∧ (selectPlan a b t r busy widths = .refresh ↔ r ≤ a.epoch) := by
  unfold selectPlan at *
  split at ok <;> simp_all
  split at ok <;> simp_all
  split at ok <;> simp_all
  split <;> simp_all <;> omega

-- The same packed key remains well typed after a successful width scan.
theorem RefreshKey (a b : Stamp) (t r src dst x y x' y' : Nat) (w : Word.W)
    (emitted : Code.emitKey src dst x y = some w)
    (checked : let action := selectPlan a b t r false (x' == 4 && y' == 4)
               action = .refresh ∨ action = .rebind) :
    Code.emitKey src dst x' y' = some w := by
  obtain ⟨_,_,hx,hy⟩ := Code.Emitted _ _ _ _ _ emitted
  have h := (Revalidate _ _ _ _ _ _ checked).2.2.2.2.1
  simp only [Bool.and_eq_true, beq_iff_eq] at h
  rw [h.1.trans hx.symm,h.2.trans hy.symm]
  exact emitted

-- The subscriptions are per storage slot, not per pin name. A keyboard
-- epoch advances for a changed input buffer even when this key is stable.
structure Watch where
  source : Nat
  state : Nat
  ports : List Nat

structure Live where
  params : Nat → Nat
  io : Nat → Bool
  keyboard : Nat
  keys : Nat → Bool
  ready : Nat
  dirty : Bool

inductive Change where
  | store (slot value : Nat)
  | pulse (port : Nat) (on : Bool)
  | input (keys : Nat → Bool)
  | activate (ready : Nat)
  | invalidate

def applyChange (w : Watch) (s : Live) : Change → Live
  | .store i n =>
    {s with params := fun j => if i = j then n else s.params j,
            dirty := s.dirty || i == w.source || i == w.state}
  | .pulse i on =>
    {s with io := fun j => if i = j then on else s.io j,
            dirty := s.dirty || (s.io i != on && w.ports.contains i)}
  | .input keys => {s with keys, keyboard := s.keyboard + 1}
  | .activate ready => {s with ready}
  | .invalidate => {s with dirty := true}

def agrees (w : Watch) (a b : Live) : Prop :=
  (b.dirty = false →
    b.params w.source = a.params w.source ∧ b.params w.state = a.params w.state ∧
    ∀ i ∈ w.ports, b.io i = a.io i) ∧
  a.keyboard ≤ b.keyboard ∧ (a.keyboard = b.keyboard → a.keys = b.keys)

theorem Preserve (w : Watch) (a b : Live) (ev : Change) (ok : agrees w a b) :
    agrees w a (applyChange w b ev) := by
  obtain ⟨same,le,keys⟩ := ok
  cases ev with
  | store i n =>
    refine ⟨fun clean => ?_,le,keys⟩
    simp [applyChange] at clean
    simp only [applyChange, if_neg clean.2, if_neg clean.1.2]
    exact same clean.1.1
  | pulse i on =>
    refine ⟨fun clean => ?_,le,keys⟩
    simp [applyChange] at clean
    obtain ⟨src,dst,ports⟩ := same clean.1
    refine ⟨src,dst,fun j mem => ?_⟩
    by_cases eq : i = j
    · subst j
      have unchanged : b.io i = on := by
        by_cases eq : b.io i = on
        · exact eq
        · exact False.elim (clean.2 eq mem)
      simp [applyChange,← unchanged,ports i mem]
    · simp [applyChange,eq,ports j mem]
  | input keys' => exact ⟨same,Nat.le.step le,fun bad => False.elim (Nat.ne_of_lt (Nat.lt_succ_of_le le) bad)⟩
  | activate => exact ⟨same,le,keys⟩
  | invalidate => exact ⟨by simp [applyChange],le,keys⟩

theorem History (w : Watch) (a : Live) (events : List Change) :
    agrees w a (events.foldl (applyChange w) a) := by
  suffices ∀ b, agrees w a b → agrees w a (events.foldl (applyChange w) b) from
    this a ⟨by simp,Nat.le_refl _,fun _ => rfl⟩
  induction events with
  | nil => exact fun _ h => h
  | cons ev es ih => exact fun b h => ih _ (Preserve w a b ev h)

def hit (a b : Live) : Bool :=
  b.ready != 0 && a.ready == b.ready && !b.dirty && a.keyboard == b.keyboard

def down (w : Watch) (s : Live) := s.keys (s.params w.source)

def quiet (w : Watch) (s : Live) : Prop :=
  s.params w.state = (down w s).toNat ∧ ∀ i ∈ w.ports, s.io i = false

theorem SleepHit (w : Watch) (armed : Live) (events : List Change) (known : quiet w armed)
    (hitNow : hit armed (events.foldl (applyChange w) armed) = true) :
    quiet w (events.foldl (applyChange w) armed) := by
  obtain ⟨same,_,keys⟩ := History w armed events
  simp only [hit,Bool.and_eq_true,Bool.not_eq_true',beq_iff_eq] at hitNow
  obtain ⟨src,dst,ports⟩ := same hitNow.1.2
  refine ⟨?_,fun i mem => (ports i mem).trans (known.2 i mem)⟩
  unfold down
  rw [dst,src,← keys hitNow.2]
  exact known.1

theorem Deferred (w : Watch) (s : Live) (clean : quiet w s)
    (on off : Nat) (start : on ∈ w.ports) (stop : off ∈ w.ports) :
    let k : Key := ⟨true,s.params w.state != 0,s.io on,s.io off⟩
    hostKey k [down w s] = (k,.silent) := by
  dsimp
  rw [clean.1,clean.2 on start,clean.2 off stop]
  cases down w s <;> rfl

end Flow.Native.VM.Cache

namespace Flow.Native.VM.Cache

theorem SafeSkip (w : Watch) (armed : Live) (events : List Change) (known : quiet w armed)
    (hitNow : hit armed (events.foldl (applyChange w) armed) = true)
    (on off : Nat) (start : on ∈ w.ports) (stop : off ∈ w.ports) :
    let s := events.foldl (applyChange w) armed
    let k : Key := ⟨true,s.params w.state != 0,s.io on,s.io off⟩
    hostKey k [down w s] = (k,.silent) :=
  Deferred w _ (SleepHit w armed events known hitNow) on off start stop

private def w : Watch := ⟨7,9,[12,13,14,15]⟩
private def armed : Live := ⟨fun _ => 0,fun _ => false,5,fun _ => false,1,false⟩
private def cached (xs : List Change) := hit armed (xs.foldl (applyChange w) armed)

example : cached [.store 8 3,.pulse 11 true] = true := by decide
example : cached [.store 7 3,.store 7 0] = false := by decide
example : cached [.store 9 256] = false := by decide
example : cached [.pulse 13 true,.pulse 13 false] = false := by decide
example : cached [.activate 2] = false := by decide
example : cached [.input (fun _ => true),.input (fun _ => false)] = false := by decide
example : cached [.invalidate] = false := by decide

private def old : Stamp := ⟨1,2,3,4⟩
private def updated : Stamp := {old with epoch := 2}
example : selectPlan old old 1 1 true true = .host := by decide
example : selectPlan old updated 1 1 false true = .refresh := by decide
example : selectPlan old updated 1 2 false true = .rebind := by decide
example : selectPlan old updated 2 2 false true = .rebuild := by decide
example : selectPlan old updated 1 1 false false = .rebuild := by decide
example : selectPlan old {old with visible := 8} 1 1 false true = .rebuild := by decide
example : selectPlan old {old with types := 5} 1 1 false true = .rebuild := by decide
example : selectPlan old {old with ops := 5} 1 1 false true = .rebuild := by decide

end Flow.Native.VM.Cache
