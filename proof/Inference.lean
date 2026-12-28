import Generic

namespace Flow

-- Collect nominal equalities for a chosen overload. Explicit type arguments,
-- non-literal operands and result evidence all contribute to the same list.
-- An absent result is not evidence. No range predicate is queried here.
abbrev Evidence := List (Nat × Ty)

def collectV : Ty → Ty → Option Evidence
  | .param i, t => some [(i, t)]
  | .pair a b, .pair x y => do return (← collectV a x) ++ (← collectV b y)
  | .variant n a b, .variant m x y =>
      if n = m then do return (← collectV a x) ++ (← collectV b y) else none
  | a, b => if a = b then some [] else none

def Solves (σ : Subst) (ev : Option Evidence) : Prop :=
  ∃ xs, ev = some xs ∧ ∀ p ∈ xs, σ p.1 = p.2

def mergeV (a b : Option Evidence) : Option Evidence := do return (← a) ++ (← b)

theorem JointSolution (σ a b) :
    Solves σ (mergeV a b) ↔ Solves σ a ∧ Solves σ b := by
  cases a <;> cases b <;> simp [Solves, mergeV, or_imp, forall_and]

theorem EvidenceCorrect (σ formal actual) :
    Solves σ (collectV formal actual) ↔ Ty.sub σ formal = actual := by
  induction formal generalizing actual with
  | param i => simp [collectV, Solves, Ty.sub]
  | pair a b l r =>
    cases actual <;> try (simp [Ty.sub, collectV, Solves]; done)
    rename_i x y
    simp only [collectV, Ty.sub, Ty.pair.injEq]
    exact (JointSolution σ _ _).trans (and_congr (l x) (r y))
  | variant n a b l r =>
    cases actual <;> try (simp [Ty.sub, collectV, Solves]; done)
    rename_i m x y
    by_cases eq : n = m
    · subst m
      simp only [collectV, if_true, Ty.sub, Ty.variant.injEq, true_and]
      exact (JointSolution σ _ _).trans (and_congr (l x) (r y))
    · simp [collectV, eq, Solves, Ty.sub]
  | _ => cases actual <;> simp [Ty.sub, collectV, Solves, and_assoc, exists_and_left]

-- When each variable has a witness, any two consistent inferences must
-- agree at that variable, independently of evidence order.
theorem ForcedArgument {σ τ xs i} (a : Solves σ (some xs)) (b : Solves τ (some xs))
    (used : ∃ t, (i, t) ∈ xs) : σ i = τ i := by
  obtain ⟨t, hit⟩ := used
  obtain ⟨_, eq, h⟩ := a
  obtain ⟨_, eq', k⟩ := b
  cases eq
  cases eq'
  exact (h _ hit).trans (k _ hit).symm

-- Slot constraints protect real block interfaces under the same
-- substitution used for all selected operations in the block.
theorem InterfaceClosure {D σ} (h : Satisfies D σ) (ports : List Nat)
    (req : ∀ i ∈ ports, Need.slot ∈ D i) :
    ∀ t ∈ ports.map σ, Ty.slot t = true := by
  intro t ht
  obtain ⟨i, hi, rfl⟩ := List.mem_map.mp ht
  exact (h i).2 _ (req i hi)

end Flow
