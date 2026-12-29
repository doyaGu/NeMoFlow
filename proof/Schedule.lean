import Std

/- One invocation of a native graph. The list head is the top of the
   iteration stack. The loader supplies the CK-sorted order for tied children
   at entry. Insertions during execution precede existing equal priorities. -/
namespace Flow.Native

abbrev Priority := Nat → Int

def Ordered (p : Priority) (q : List Nat) : Prop :=
  q.Pairwise fun a b => p b ≤ p a

def insertReady (p : Priority) (n : Nat) : List Nat → List Nat
  | [] => [n]
  | h :: t => if p h ≤ p n then n :: h :: t else h :: insertReady p n t

def wake (p : Priority) (n : Nat) (q : List Nat) :=
  if n ∈ q then q else insertReady p n q

variable {p : Priority} {q : List Nat} {n h : Nat}

@[simp] theorem memberInsert (k : Nat) :
    k ∈ insertReady p n q ↔ k = n ∨ k ∈ q := by
  induction q with
  | nil => simp [insertReady]
  | cons a t ih =>
    simp only [insertReady]
    split <;> simp only [List.mem_cons, ih] <;> first | rfl | exact or_left_comm

@[simp] theorem memberWake (k : Nat) :
    k ∈ wake p n q ↔ k = n ∨ k ∈ q := by
  unfold wake
  split
  · exact ⟨Or.inr, by rintro (rfl | mem) <;> assumption⟩
  · exact memberInsert k

theorem WakeOrdered (ok : Ordered p q) : Ordered p (wake p n q) := by
  unfold wake
  split
  · exact ok
  · rename_i fresh
    clear fresh
    unfold Ordered at *
    induction q with
    | nil => simp [insertReady]
    | cons a t ih =>
      rw [List.pairwise_cons] at ok
      rw [insertReady]
      split
      · rw [List.pairwise_cons]
        refine ⟨?_, List.pairwise_cons.mpr ok⟩
        intro k hk
        rcases List.mem_cons.mp hk with rfl | mem
        · assumption
        · exact Int.le_trans (ok.1 k mem) (by assumption)
      · rw [List.pairwise_cons]
        refine ⟨?_, ih ok.2⟩
        intro k hk
        rcases (memberInsert k).mp hk with rfl | mem
        · omega
        · exact ok.1 k mem

theorem WakeUnique (ok : q.Nodup) : (wake p n q).Nodup := by
  unfold wake
  split
  · exact ok
  · rename_i fresh
    induction q with
    | nil => simp [insertReady]
    | cons a t ih =>
      simp only [List.mem_cons, not_or] at fresh
      rw [List.nodup_cons] at ok
      rw [insertReady]
      split
      · simp [fresh, ok]
      · rw [List.nodup_cons, memberInsert]
        exact ⟨not_or.mpr ⟨Ne.symm fresh.1, ok.1⟩, ih ok.2 fresh.2⟩

theorem Coalesce (p : Priority) (n : Nat) (q : List Nat) :
    wake p n (wake p n q) = wake p n q :=
  if_pos ((memberWake n).mpr (Or.inl rfl))

theorem EqualPriority (fresh : n ∉ h :: q) (tie : p h = p n) :
    wake p n (h :: q) = n :: h :: q := by simp [wake, fresh, insertReady, tie]

theorem Reactivate (p : Priority) (ok : (n :: q).Nodup) :
    n ∉ q ∧ n ∈ wake p n q := ⟨(List.nodup_cons.mp ok).1, by simp⟩

-- A pulse is a latched bit, not a count of pending calls.
def latch (io : Nat) (pins : List Nat) := if io ∈ pins then pins else io :: pins

theorem PulseOnce (io : Nat) (pins : List Nat) :
    latch io (latch io pins) = latch io pins := by
  by_cases b : io ∈ pins <;> simp [latch, b]

structure Edge where
  id : Nat
  src : Nat
  dst : Nat
  initial : Nat
  current : Nat
  deriving DecidableEq, Repr

-- Only initial_delay selects immediate versus delayed. Current is the
-- saved countdown on first use; after delivery the next use starts afresh.
def Edge.start (e : Edge) := if e.current = 0 then e.initial else e.current

structure Timer where
  edge : Edge
  left : Nat
  deriving DecidableEq, Repr

def arm (e : Edge) (pending : List Timer) :=
  if pending.any (fun t => t.edge.id == e.id) then pending
  else pending ++ [⟨e, e.start⟩]

theorem DelayCoalesce (e : Edge) (ts : List Timer) : arm e (arm e ts) = arm e ts := by
  unfold arm
  split <;> simp_all

def tick (ts : List Timer) : List Timer × List Edge :=
  (ts.filterMap fun t => if t.left > 1 then some {t with left := t.left - 1} else none,
   ts.filterMap fun t => if t.left > 1 then none else some t.edge)

-- After k completed passes the timer still pending has exactly this
-- residual. Arrival is at pass d, after dispatch, never during enqueue.
def advance (k : Nat) (t : Timer) : List Timer :=
  Nat.rec [t] (fun _ ts => (tick ts).1) k

theorem Countdown (k : Nat) (t : Timer) (pos : 0 < t.left) :
    advance k t = if k < t.left then [{t with left := t.left - k}] else [] := by
  induction k with
  | zero => rw [if_pos pos]; rfl
  | succ k ih =>
    change (tick (advance k t)).1 = _
    rw [ih]
    by_cases past : k < t.left
    · by_cases last : k+1 < t.left
      · simp [past, last, tick, show 1 < t.left - k by omega, Nat.sub_sub]
      · simp [past, last, tick, show ¬1 < t.left - k by omega]
    · simp [past, tick, show ¬k+1 < t.left by omega]

theorem Arrival (t : Timer) (pos : 0 < t.left) :
    tick (advance (t.left - 1) t) = ([], [t.edge]) := by
  rw [Countdown _ t pos]
  simp [tick, show t.left - 1 < t.left by omega, show t.left - (t.left - 1) = 1 by omega]

end Flow.Native
