import Values

namespace Flow

inductive Agrees (t : Ty) : Eval Value → Eval Lanes → Prop where
  | value : Represents t x u → Agrees t (.ok x trace) (.ok u trace)
  | failure : Agrees t (.failed op trace) (.failed op trace)

theorem Agrees.before {t a b} (same : Agrees t a b) (u : Trace) :
    Agrees t (a.before u) (b.before u) := by
  cases same with
  | value h => exact .value h
  | failure => exact .failure

theorem Agrees.seq {t a b r} {k : Value → Eval Value} {f : Lanes → Eval Lanes}
    (same : Agrees t a b) (rest : ∀ x u, Represents t x u → Agrees r (k x) (f u)) :
    Agrees r (seqV a k) (seqV b f) := by
  cases same with
  | value h => exact (rest _ _ h).before _
  | failure => exact .failure

def Locals (Γ : List Ty) (ρ : List Value) (μ : List Lanes) : Prop :=
  ∀ (i : Nat) t, Γ[i]? = some t → Represents t (ρ[i]?.getD .unit) (μ[i]?.getD [])

theorem Locals.push {Γ ρ μ t v u} (h : Locals Γ ρ μ) (x : Represents t v u) :
    Locals (t :: Γ) (v :: ρ) (u :: μ) := by
  intro i b g
  cases i with
  | zero => simp at g; subst b; exact x
  | succ i => exact h i b g

theorem GroundNumeric {a} (h : Numeric Ground a) : a = .int := by
  cases a <;> simp_all [Numeric, Ground]

theorem PackLeft {a b symbol x u}
    (h : Agrees a x u) :
    Agrees (.variant symbol a b)
      (seqV x fun v => .ok (.made symbol false v))
      (seqV (.ok [0]) fun tag =>
       seqV (seqV u fun w => seqV (.ok (zeros b.width)) fun z => .ok (w ++ z))
         fun body => .ok (tag ++ body)) := by
  cases h with
  | failure => simp [seqV, Eval.before]; exact .failure
  | value g => simp [seqV, Eval.before]; exact .value (.left g)

theorem PackRight {a b symbol x u}
    (h : Agrees b x u) :
    Agrees (.variant symbol a b)
      (seqV x fun v => .ok (.made symbol true v))
      (seqV (.ok (1 :: zeros a.width)) fun tag => seqV u fun w => .ok (tag ++ w)) := by
  cases h with
  | failure => simp [seqV, Eval.before]; exact .failure
  | value g => simp [seqV, Eval.before]; exact .value (.right g)

theorem ForgetSimulation {symbol lo hi a b}
    (same : Agrees (.bounded symbol lo hi) a b) : Agrees .int a b := by
  cases same with
  | failure => exact .failure
  | value h => cases h; exact .value .word

theorem ValueSimulation {Γ e t} (h : Typed Ground Γ e t) (s : Mem)
    {ρ μ} (env : Locals Γ ρ μ) : Agrees t (evalV s e ρ) (execV s (lowerV e) μ) := by
  induction h generalizing ρ μ <;> simp only [evalV, lowerV, execV]
  case unit => exact .value .unit
  case word | readX | readY => exact .value .word
  case flag | truth => exact .value .truth
  case var g => exact .value (env _ _ g)
  case intro l r => exact .value (.bounded l r)
  case bind ih kh => exact (ih env).seq (fun _ _ arg => kh (env.push arg))
  case arith op n _ _ ih kh =>
    cases GroundNumeric n
    apply (ih env).seq
    intro x u a
    apply (kh env).seq
    intro y v b
    cases a
    cases b
    simp only [Value.number, headV, List.headD, computeV]
    split
    · exact .failure
    · exact .value .word
  case choose cond yes no =>
    apply (cond env).seq
    intro x u a
    cases a with
    | @truth b => cases b <;> simp [bit, headV, yes env, no env]
  case pair ih kh =>
    exact (ih env).seq fun _ _ a => (kh env).seq fun _ _ b => .value (.pair a b)
  case left ih => exact PackLeft (ih env)
  case right ih => exact PackRight (ih env)
  case arms sub left right =>
    apply (sub env).seq
    intro x u hu
    cases hu with
    | left h =>
      simp only [if_true, ← PayloadWidth h, List.take_left]
      exact left (env.push h)
    | right h =>
      simp only [show (1 : Int32) ≠ 0 from by decide, if_false, if_true]
      have drop (n : Nat) (ws : Lanes) : (zeros n ++ ws).drop n = ws := by
        simp [zeros]
      simp only [drop]
      exact right (env.push h)
  case clip valid _ ih =>
    apply (ih env).seq
    intro x u a
    cases a with
    | @word n =>
      have b := RefinementIntro valid n
      exact .value (.bounded b.1 b.2)
  case forget ih => exact ForgetSimulation (ih env)

def validateV (σ : Subst) (e : Expr) (target : Plan) : Bool :=
  decide (lowerV (e.specialize σ) = target)

theorem CheckedSpecialization {D σ Γ e t target}
    (well : Typed D Γ e t) (args : Satisfies D σ) (checkedV : validateV σ e target = true)
    (s : Mem) {ρ μ} (env : Locals (Γ.map (Ty.sub σ)) ρ μ) :
    Agrees (t.sub σ) (evalV s e ρ) (execV s target μ) := by
  have ok := ValueSimulation (Specialization args well) s env
  rw [SpecializationTrace, of_decide_eq_true checkedV] at ok
  exact ok

end Flow
