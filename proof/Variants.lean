import Lowering

namespace Flow

-- The actual multi-constructor ABI has a single signed ordinal, then all
-- payloads in declaration order. It is not a tree of binary discriminants.
-- Each alternative's product is described by one Ty, including unit.
abbrev Alternatives := List (Ty × Expr)

def sizeV (xs : Alternatives) : Nat := (xs.map (fun arm => arm.1.width)).sum

def dispatchV (s : Mem) (ρ : List Lanes) : List (Nat × Plan) → Int → Lanes → Eval Lanes
  | [], _, _ => .invalid
  | (n, k) :: rest, i, data =>
    if i = 0 then execV s k (data.take n :: ρ)
    else dispatchV s ρ rest (i - 1) (data.drop n)

def tableV (xs : Alternatives) := xs.map fun arm => (arm.1.width, lowerV arm.2)

-- No argument about the contents of inactive fields is needed.
theorem SkipInactive (s ρ before after) (ty : Ty) (arm : Expr) (pre payload post : Lanes)
    (size : pre.length = sizeV before) (width : payload.length = ty.width) :
    dispatchV s ρ (tableV (before ++ (ty, arm) :: after)) before.length (pre ++ payload ++ post) =
    execV s (lowerV arm) (payload :: ρ) := by
  induction before generalizing pre with
  | nil =>
    simp [sizeV] at size
    subst pre
    simp [tableV, dispatchV, ← width]
  | cons a rest ih =>
    simp only [sizeV, List.map_cons, List.sum_cons] at size
    have cut : a.1.width ≤ pre.length := by omega
    have len : (pre.drop a.1.width).length = sizeV rest := by
      simp only [List.length_drop, sizeV]
      omega
    simp only [List.cons_append, List.length_cons, Int.natCast_add, Int.cast_ofNat_Int,
      tableV, List.map_cons, dispatchV]
    have ne : (rest.length : Int) + 1 ≠ 0 := by omega
    rw [if_neg ne, Int.add_sub_cancel]
    rw [List.drop_append_of_le_length (by simp; omega), List.drop_append_of_le_length cut]
    exact ih _ len

-- Constructor capture precedes dispatch; a failed payload has no tag
-- visible to an arm. Invalid signed ordinals exhaust the table.
def makePacket (tag : Int32) (l r : Nat) (x : Eval Lanes) : Eval Lanes :=
  seqV x fun data => .ok (tag :: (zeros l ++ data ++ zeros r))

def matchPacket (s : Mem) (μ : List Lanes) (xs : Alternatives) (v : Eval Lanes) :=
  seqV v fun data =>
    match data with
    | [] => .invalid
    | tag :: fields => dispatchV s μ (tableV xs) tag.toInt fields

theorem ConstructorDispatch {s Γ ρ μ ty arm result a u} (before after : Alternatives)
    (tag : Int32) (ordinal : tag.toInt = before.length)
    (locals : Locals Γ ρ μ) (subject : Agrees ty a u)
    (typed : Typed Ground (ty :: Γ) arm result) :
    Agrees result (seqV a fun v => evalV s arm (v :: ρ))
      (matchPacket s μ (before ++ (ty, arm) :: after)
        (makePacket tag (sizeV before) (sizeV after) u)) := by
  cases subject with
  | failure => exact .failure
  | @value x ws tr rep =>
    simp only [makePacket, matchPacket, seqV, Eval.before, List.append_nil, ordinal]
    rw [SkipInactive _ _ _ _ _ _ _ _ _ (by simp [zeros]) (PayloadWidth rep)]
    exact (ValueSimulation typed s (locals.push rep)).before tr

theorem InvalidOrdinal (s ρ table i data)
    (bad : i < 0 ∨ (List.length table : Int) ≤ i) :
    dispatchV s ρ table i data = .invalid := by
  induction table generalizing i data with
  | nil => rfl
  | cons entry rest ih =>
    simp only [List.length_cons, Int.natCast_add] at bad
    simp only [dispatchV, if_neg (show i ≠ 0 by omega)]
    apply ih
    omega

end Flow
