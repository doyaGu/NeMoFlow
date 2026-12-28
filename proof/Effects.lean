import Source

namespace Flow

-- Step labels are ordered lists: prefixes may also stop inside a label.
def finish : Config → Result
  | .live p s => run p s
  | .failed op s => ⟨s, [], some op⟩

theorem Unroll {c t d} (st : Step c t d) :
    finish c = prepend t (finish d) := by
  cases st with
  | test l r s => cases e : s.flag <;> simp [finish, run, e]
  | act a k s =>
    cases e : action a s with
    | mk m v f => cases f <;> simp [finish, run, e, advance, prepend]

-- No silent divergence. Every synchronous successor strictly decreases rank.
noncomputable def rank : Config → Nat
  | .live p _ => sizeOf p
  | .failed .. => 0

theorem Decrease {c t d} (st : Step c t d) : rank d < rank c := by
  cases st with
  | test l r s => cases e : s.flag <;> simp [rank, e] <;> omega
  | act a k s => unfold advance; split <;> simp [rank] <;> omega

def effects : Act → List Tag
  | .save => [.rx, .bind]
  | .restore => [.wy]
  | .flip => [.rb, .wb]
  | .calc _ => [.rx, .ry, .wx]
  | .swap => [.ry, .stageX, .rx, .stageY, .wx, .wy]
  | .guarded => [.ry, .stageX, .rx, .ry, .stageY, .wx, .wy]
  | .probe => [.cell]
  | .emit => [.send]

def failures : Act → List Tag
  | .calc _ | .guarded => [.fault]
  | .probe => [.err]
  | _ => []

def summary (f : Act → List Tag) (test : List Tag) : Program → List Tag
  | .done => []
  | .act a k => f a ++ summary f test k
  | .branch l r => test ++ summary f test l ++ summary f test r

abbrev E := summary effects [.rb]
abbrev F := summary failures []

-- At the exact issuing step require a genuine trigger, the declared
-- continuation and the complete ordered prefix before the failure.
def legal (a : Act) (s : Mem) (r : Result) : Event → Prop
  | .missing => a = .probe ∧ s.row = none ∧ r.fault = none ∧ r.mem = s ∧
      r.trace = [.value .cell 0, .missing]
  | .arithFault op x y =>
      x = s.x ∧ y = s.y ∧ checked op x y = none ∧ r.fault = some op ∧ r.mem = s ∧
      ((a = .calc op ∧ r.trace = [.value .rx x, .value .ry y, .arithFault op x y]) ∨
       (a = .guarded ∧ op = .div ∧ r.trace = [.value .ry y, .value .stageX y,
         .value .rx x, .value .ry y, .arithFault op x y]))
  | .value .. => True

theorem FailureSite (a s) (e : Event) (h : e ∈ (action a s).trace) :
    legal a s (action a s) e := by
  cases a <;> simp [action] at h ⊢
  all_goals try split at h <;> simp_all
  all_goals repeat' first | (rcases h with _ | h; subst e) | subst e
  all_goals simp_all [legal]

def covered (es fs : List Tag) (e : Event) : Prop :=
  match e with
  | .value t _ => t ∈ es
  | .missing => Tag.err ∈ fs
  | .arithFault .. => Tag.fault ∈ fs

theorem PrimitiveBound (a s) (e : Event) (h : e ∈ (action a s).trace) :
    covered (effects a) (failures a) e := by
  cases a <;> simp [action, effects, failures] at h ⊢
  all_goals try split at h <;> simp_all
  all_goals repeat' first | (rcases h with _ | h; subst e) | subst e
  all_goals simp_all [covered]

private theorem unionBound {es fs es' fs' : List Tag} {e}
    (h : covered es fs e ∨ covered es' fs' e) : covered (es ++ es') (fs ++ fs') e := by
  cases e <;> simp_all [covered]

theorem Bound (p s) (e : Event) (h : e ∈ (run p s).trace) :
    covered (E p) (F p) e := by
  induction p generalizing s with
  | done => simp [run] at h
  | act a k ih =>
    apply unionBound
    simp only [run] at h
    split at h
    · exact .inl (PrimitiveBound a s e h)
    · rcases List.mem_append.mp h with m | m
      · exact .inl (PrimitiveBound a s e m)
      · exact .inr (ih _ m)
  | branch l r il ir =>
    apply unionBound
    rcases List.mem_append.mp h with m | m
    · simp at m
      subst e
      exact .inl (unionBound (.inl (by simp [covered])))
    · cases hs : s.flag <;> simp [hs] at m
      · exact .inr (ir s m)
      · exact .inl (unionBound (.inr (il s m)))

def RunPrefix (p : Program) (s : Mem) (t : Trace) : Prop := ∃ u, (run p s).trace = t ++ u

theorem EffectSoundness {p s t k v} (pre : RunPrefix p s t) (h : Event.value k v ∈ t) :
    k ∈ E p := by
  obtain ⟨u, hu⟩ := pre
  exact Bound p s (.value k v) (by rw [hu]; exact List.mem_append_left u h)

def failure (e : Event) : Prop :=
  match e with
  | .value .. => False
  | _ => True

theorem FailureSoundness {p s t e} (pre : RunPrefix p s t) (h : e ∈ t) (bad : failure e) :
    e.tag ∈ F p := by
  obtain ⟨u, hu⟩ := pre
  have b := Bound p s e (by rw [hu]; exact List.mem_append_left u h)
  cases e <;> simp_all [failure, covered, Event.tag]

theorem NoFailures {p s t e} (empty : F p = []) (pre : RunPrefix p s t) (h : e ∈ t) :
    ¬ failure e := by
  intro f
  have mem := FailureSoundness pre h f
  simp [empty] at mem

inductive Steps : Config → Trace → Config → Prop where
  | stop (c) : Steps c [] c
  | more {c t d u z} : Step c t d → Steps d u z → Steps c (t ++ u) z

-- Relate the executable reference used by the validator to actual small
-- steps. Terminal faults retain their own memory and failed operation.
theorem Complete {c} (ok : StateOK c) :
    ∃ d, Steps c (finish c).trace d ∧ StateOK d ∧ Terminal d ∧
      (finish d).mem = (finish c).mem ∧ (finish d).fault = (finish c).fault := by
  rcases RelativeProgress ok with term | ⟨t, d, st⟩
  · have empty : (finish c).trace = [] := by
      cases c with
      | live p s => cases p <;> simp_all [Terminal, finish, run]
      | failed => rfl
    exact ⟨c, empty.symm ▸ Steps.stop c, ok, term, rfl, rfl⟩
  · obtain ⟨z, path, good, endState, mem, code⟩ := Complete (Preservation ok st)
    rw [Unroll st]
    exact ⟨z, .more st path, good, endState, mem, code⟩
termination_by rank c
decreasing_by exact Decrease st

-- The prefix selects an occurrence, including when several reads produce
-- identical handled errors. The located primitive justifies the trigger,
-- pre-failure effects and continuation for that particular occurrence.
theorem FailureLocation {c t d} (path : Steps c t d) (ok : StateOK c)
    {before after : Trace} {e} (atSite : t = before ++ e :: after) (bad : failure e) :
    ∃ u a k s v w, Steps c u (.live (.act a k) s) ∧ StateOK (.live (.act a k) s) ∧
      before = u ++ v ∧ (action a s).trace = v ++ e :: w ∧
      legal a s (action a s) e ∧ e.tag ∈ failures a := by
  induction path generalizing before after with
  | stop => simp at atSite
  | @more c t d u z st rest ih =>
    rcases List.append_eq_append_iff.mp atSite with ⟨v, eq, tail⟩ | ⟨v, eq, tail⟩
    · obtain ⟨r, a, k, s, first, last, path, good, pre, post, valid, member⟩ :=
        ih (Preservation ok st) tail
      exact ⟨t ++ r, a, k, s, first, last, .more st path, good,
        by rw [eq, pre, List.append_assoc], post, valid, member⟩
    · cases v with
      | nil =>
        simp at tail eq
        obtain ⟨r, a, k, s, first, last, path, good, pre, post, valid, member⟩ :=
          ih (before := []) (after := after) (Preservation ok st) tail.symm
        exact ⟨t ++ r, a, k, s, first, last, .more st path, good,
          by rw [eq, List.append_assoc, ← pre, List.append_nil], post, valid, member⟩
      | cons x xs =>
        simp only [List.cons_append, List.cons.injEq] at tail
        have occurs : e ∈ t := by rw [eq, ← tail.1]; simp
        cases st with
        | test => simp at occurs; simp [occurs, failure] at bad
        | act a k s =>
          have h := PrimitiveBound a s e occurs
          exact ⟨[], a, k, s, before, xs, .stop _, ok, by simp, by rw [eq, ← tail.1],
            FailureSite a s e occurs, by cases e <;> simp_all [failure, covered, Event.tag]⟩

end Flow
