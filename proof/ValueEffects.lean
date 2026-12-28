import Lowering

namespace Flow

def Eval.events : Eval α → Trace
  | .invalid => []
  | .ok _ t | .failed _ t => t

-- A failure must retain its exact operands and the already completed reads.
def Eval.authentic : Eval α → Prop
  | .failed op t => ∃ pre a b, t = pre ++ [.arithFault op a b] ∧ checked op a b = none
  | _ => True

def summaryV : Expr → List Tag
  | .readX => [.rx]
  | .readY => [.ry]
  | .flag => [.rb]
  | .bind a b | .pair a b => summaryV a ++ summaryV b
  | .arith _ a b => summaryV a ++ summaryV b ++ [.fault]
  | .choose v l r | .arms _ _ v l r => summaryV v ++ summaryV l ++ summaryV r
  | .make _ _ _ _ x | .clip _ _ _ x | .forget x => summaryV x
  | _ => []

def SafeV (tags : List Tag) (r : Eval α) : Prop :=
  r.authentic ∧ ∀ e ∈ r.events, e.tag ∈ tags

theorem SafeV.widen {a b : List Tag} {r : Eval α} (h : SafeV a r)
    (sub : ∀ t ∈ a, t ∈ b) : SafeV b r :=
  ⟨h.1, fun e m => sub _ (h.2 e m)⟩

theorem SafeV.seq {a : List Tag} {r : Eval α} {k : α → Eval β}
    (h : SafeV a r) (rest : ∀ x, SafeV a (k x)) : SafeV a (seqV r k) := by
  cases r with
  | invalid => exact ⟨trivial, by simp [seqV, Eval.events]⟩
  | failed => exact ⟨h.1, h.2⟩
  | ok x t =>
    have g := rest x
    cases e : k x <;> rw [e] at g
    · simp only [seqV, e, Eval.before]
      exact ⟨trivial, fun v m => (List.mem_append.mp m).elim (h.2 v) (g.2 v)⟩
    · rename_i op u
      obtain ⟨⟨pre, l, r, eq, bad⟩, bound⟩ := g
      simp only [seqV, e, Eval.before]
      refine ⟨⟨t ++ pre, l, r, by simp [eq], bad⟩, ?_⟩
      intro v m
      exact (List.mem_append.mp m).elim (h.2 v) (bound v)
    · simp [seqV, e, SafeV, Eval.events, Eval.before, Eval.authentic]

theorem SafeV.pure (a : List Tag) (x : α) : SafeV a (.ok x) := by
  simp [SafeV, Eval.authentic, Eval.events]

theorem ExpressionBounds (s e ρ) : SafeV (summaryV e) (evalV s e ρ) := by
  induction e generalizing ρ <;> simp only [evalV, summaryV]
  case bind ih kh =>
    exact ((ih ρ).widen (by simp_all)).seq (fun x => (kh (x :: ρ)).widen (by simp_all))
  case pair ih kh =>
    apply SafeV.seq ((ih ρ).widen (by simp_all))
    intro x
    exact ((kh ρ).widen (by simp_all)).seq fun _ => .pure _ _
  case arith op _ _ ih kh =>
    apply SafeV.seq ((ih ρ).widen (by simp_all))
    intro x
    apply SafeV.seq ((kh ρ).widen (by simp_all))
    intro y
    unfold computeV
    split
    · exact ⟨⟨[], _, _, rfl, by assumption⟩, by simp [Eval.events, Event.tag]⟩
    · exact .pure _ _
  case choose ih l r =>
    apply SafeV.seq ((ih ρ).widen (by simp_all))
    intro x
    split
    · exact (l ρ).widen (by simp_all)
    · exact (r ρ).widen (by simp_all)
  case arms ih l r =>
    apply SafeV.seq ((ih ρ).widen (by simp_all))
    intro v
    split
    · exact (l _).widen (by simp_all)
    · exact (r _).widen (by simp_all)
    · exact ⟨trivial, by simp [Eval.events]⟩
  case clip ih | make ih => exact (ih ρ).seq fun _ => .pure _ _
  case forget ih => exact ih ρ
  all_goals simp [SafeV, Eval.events, Eval.authentic, Event.tag]

theorem Agrees.progress {t a b} (ok : Agrees t a b) :
    (∃ v u tr, a = .ok v tr ∧ b = .ok u tr ∧ Represents t v u) ∨
    (∃ op tr, a = .failed op tr ∧ b = .failed op tr) := by
  cases ok with
  | value rep => exact .inl ⟨_, _, _, rfl, rfl, rep⟩
  | failure => exact .inr ⟨_, _, rfl, rfl⟩

theorem Agrees.trace {t a b} (ok : Agrees t a b) : b.events = a.events := by cases ok <;> rfl

theorem TargetPrefixBound {s e ρ μ g t}
    (ok : Agrees t (evalV s e ρ) (execV s g μ)) {pre post ev}
    (atSite : (execV s g μ).events = pre ++ ev :: post) : ev.tag ∈ summaryV e := by
  apply (ExpressionBounds s e ρ).2
  rw [← ok.trace, atSite]
  simp

theorem TargetFailure {s e ρ μ g t}
    (ok : Agrees t (evalV s e ρ) (execV s g μ)) {op tr}
    (failed : execV s g μ = .failed op tr) :
    .fault ∈ summaryV e ∧ ∃ pre a b, tr = pre ++ [.arithFault op a b] ∧ checked op a b = none := by
  have h : evalV s e ρ = .failed op tr := by
    rcases ok.progress with ⟨_, _, _, _, h, _⟩ | ⟨_, _, h, eq⟩
    · rw [failed] at h; contradiction
    · rw [failed] at eq
      cases eq; exact h
  have safety := ExpressionBounds s e ρ
  rw [h] at safety
  obtain ⟨pre, a, b, site, _⟩ := safety.1
  exact ⟨safety.2 (.arithFault op a b) (by simp [Eval.events, site]), safety.1⟩

-- Atomic write-back into the existing S4 continuation. Nothing from the
-- continuation, including its emit, can occur on the exceptional edge.
def resumeV (s : Mem) (k : Mem → Result) (get : α → Int32) : Eval α → Result
  | .ok v t => prepend (t ++ [.value .wx (get v)]) (k {s with x := get v})
  | .failed op t => ⟨s, t, some op⟩
  | .invalid => ⟨s, [], none⟩

theorem HandlerSimulation {s e ρ μ g}
    (ok : Agrees .int (evalV s e ρ) (execV s g μ))
    {p target} (valid : validate p target = true) (cells : Cells) :
    resumeV s (fun m => execute target m cells) headV (execV s g μ) =
    resumeV s (run p) Value.number (evalV s e ρ) := by
  obtain ⟨_, rfl⟩ := (show scope p false = true ∧ layout p = target by simpa [validate] using valid)
  rcases ok.progress with ⟨v, u, tr, a, b, rep⟩ | ⟨op, tr, a, b⟩
  · cases rep
    simp [a, b, resumeV, Simulation, headV, Value.number]
  · simp [a, b, resumeV]

end Flow
