import ValueEffects

namespace Flow

-- Only immutable identity keys enter this environment. An empty
-- intersection kills the entire path, including all unrelated bindings.
structure Interval where
  low : Int
  high : Int
  deriving DecidableEq, Repr

def Inside (i : Interval) (n : Int) := i.low ≤ n ∧ n ≤ i.high
abbrev Facts := Option (Nat → Interval)
abbrev Normal := Option Interval

def Models (v : Nat → Int) : Facts → Prop
  | none => False
  | some f => ∀ k, Inside (f k) (v k)

def intersect (x y : Interval) : Interval := ⟨max x.low y.low, min x.high y.high⟩
def hullV (x y : Interval) : Interval := ⟨min x.low y.low, max x.high y.high⟩

def narrowV (env : Facts) (k : Nat) (i : Interval) : Facts := do
  let f ← env
  let x := intersect (f k) i
  if x.low ≤ x.high then some (fun j => if j = k then x else f j) else none

def joinV : Facts → Facts → Facts
  | none, b => b
  | a, none => a
  | some a, some b => some fun k => hullV (a k) (b k)

theorem Narrowing {v env k i} (h : Models v env) (edge : Inside i (v k)) :
    Models v (narrowV env k i) := by
  cases env with
  | none => contradiction
  | some f =>
    have prev := h k
    have hit : Inside (intersect (f k) i) (v k) := by
      exact ⟨Int.max_le.mpr ⟨prev.1, edge.1⟩, Int.le_min.mpr ⟨prev.2, edge.2⟩⟩
    have nonempty := Int.le_trans hit.1 hit.2
    simp only [narrowV, Option.bind_eq_bind, Option.bind, nonempty, if_true, Models]
    intro j
    by_cases eq : j = k
    · simpa [eq] using hit
    · simpa [eq] using h j

theorem JoinSound {v l r} (h : Models v l ∨ Models v r) : Models v (joinV l r) := by
  cases l <;> cases r <;> simp only [joinV, Models, false_or, or_false] at *
  all_goals try exact h
  intro k
  rcases h with h | h <;> specialize h k
  · exact ⟨Int.le_trans (Int.min_le_left _ _) h.1, Int.le_trans h.2 (Int.le_max_left _ _)⟩
  · exact ⟨Int.le_trans (Int.min_le_right _ _) h.1, Int.le_trans h.2 (Int.le_max_right _ _)⟩

def NormalWithin (i : Normal) (r : Eval Value) : Prop :=
  ∀ x t, r = .ok (.word x) t → ∃ j, i = some j ∧ Inside j x.toInt

def permits (lo hi : Int32) : Normal → Bool
  | none => true
  | some j => decide (lo.toInt ≤ j.low ∧ j.high ≤ hi.toInt)

-- No target instruction and no new success are introduced by a proof.
theorem Introduce {v w i lo hi} (symbol : Nat) (h : Agrees .int v w)
    (bound : NormalWithin i v) (ok : permits lo hi i = true) (valid : lo ≤ hi) :
    (Ty.bounded symbol lo hi).closed = true ∧ Agrees (.bounded symbol lo hi) v w := by
  refine ⟨by simp [Ty.closed, valid], ?_⟩
  cases h with
  | failure => exact .failure
  | @value x u t rep =>
    cases rep with
    | @word n =>
      obtain ⟨j, rfl, hn⟩ := bound n t rfl
      simp [permits] at ok
      apply Agrees.value
      apply Represents.bounded <;> simp only [Int32.le_iff_toInt_le]
      · exact Int.le_trans ok.1 hn.1
      · exact Int.le_trans hn.2 ok.2

theorem NoNormal {v w} (h : Agrees .int v w) (empty : NormalWithin none v) :
    ∃ op t, v = .failed op t ∧ w = .failed op t := by
  rcases h.progress with ⟨x, u, t, eq, _, rep⟩ | fail
  · cases rep with
    | word => obtain ⟨_, absurdity, _⟩ := empty _ _ eq; contradiction
  · exact fail

end Flow
