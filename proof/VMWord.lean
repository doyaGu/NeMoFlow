import VM

namespace Flow.Native.VM.Word

abbrev W := BitVec 64

-- Low-to-high logical slots. low models the portable low_bit loop.
def slots (n width : Nat) := (List.range width).filter n.testBit

def low : Nat → Nat → Nat
  | 0, _ => 0
  | w+1, n => if n.testBit 0 then 0 else low w (n/2) + 1

theorem SlotsSucc (n w : Nat) :
    slots n (w+1) = (if n.testBit 0 then [0] else []) ++ (slots (n/2) w).map Nat.succ := by
  simp only [slots, List.range_succ_eq_map, List.filter_cons, List.filter_map,
             Function.comp_def, Nat.testBit_succ]
  split <;> rfl

-- The predecessor borrow clears exactly the lowest set bit under AND.
theorem ClearLow (w n : Nat) (pos : 0 < n) (fits : n < 2^w) :
    slots n w = low w n :: slots (n &&& (n-1)) w := by
  induction w generalizing n with
  | zero => simp at fits; omega
  | succ w ih =>
    rw [SlotsSucc, SlotsSucc, Nat.testBit_and, Nat.and_div_two, low]
    by_cases odd : n % 2 = 1
    · have prev : (n-1) % 2 ≠ 1 := by omega
      have eq : (n-1)/2 = n/2 := by omega
      simp [Nat.testBit_zero, odd, prev, eq]
    · rw [Nat.pow_succ] at fits
      have eq : (n-1)/2 = n/2-1 := by omega
      simp only [Nat.testBit_zero, odd, decide_false, Bool.false_and, Bool.false_eq_true,
                 ↓reduceIte, List.nil_append, eq]
      rw [ih (n/2) (by omega) (by omega)]
      rfl

theorem Pop64 (word : W) (nz : word.toNat ≠ 0) :
    slots word.toNat 64 =
      low 64 word.toNat :: slots (word &&& (word - 1)).toNat 64 := by
  have fit := word.isLt
  have pred : (word - 1).toNat = word.toNat - 1 := by
    rw [BitVec.toNat_sub]
    have one : (1 : W).toNat = 1 := rfl
    rw [one]
    omega
  rw [BitVec.toNat_and, pred]
  exact ClearLow 64 _ (by omega) fit

theorem SlotBit (n width i : Nat) :
    i ∈ slots n width ↔ i < width ∧ n.testBit i = true := by simp [slots]

theorem Prepared (word : W) :
    prepare (List.range 64) (slots word.toNat 64) = slots word.toNat 64 := by
  rw [PrepareQueue]
  unfold slots
  apply List.filter_congr
  intro i mem
  simp [List.contains_iff_mem, List.mem_range.mp mem]

-- eng_vm_note_child and eng_set_io_active update only the selected lanes.
def write (word mask : W) (on : Bool) :=
  if on then word ||| mask else word &&& ~~~mask

private theorem highMask (w i : Nat) (lt : i < w) :
    (2^w-1 : Nat).testBit i = true := by
  induction w generalizing i with
  | zero => omega
  | succ w ih =>
    have pos : 0 < 2^w := Nat.two_pow_pos _
    rw [Nat.pow_succ]
    cases i with
    | zero => rw [Nat.testBit_zero, decide_eq_true (by omega)]
    | succ j =>
      rw [Nat.testBit_succ,show (2^w*2-1)/2 = 2^w-1 by omega]
      exact ih j (by omega)

theorem WriteBit (word mask : W) (on : Bool) (i : Nat) (bound : i < 64) :
    (write word mask on).getLsbD i =
      if mask.getLsbD i then on else word.getLsbD i := by
  have ones : (BitVec.allOnes 64).getLsbD i = true := highMask _ _ bound
  cases on <;> simp only [write, Bool.false_eq_true, ↓reduceIte, BitVec.getLsbD_or,
    BitVec.getLsbD_and, BitVec.not_def, BitVec.getLsbD_xor,
    ones] <;>
    cases mask.getLsbD i <;> cases word.getLsbD i <;> rfl

theorem WakeBit (word : W) (on : Bool) (i j : Nat) (bound : j < 64) :
    (write word (1#64 <<< i) on).getLsbD j =
      if i = j then on else word.getLsbD j := by
  rw [WriteBit _ _ _ _ bound, BitVec.getLsbD_shiftLeft, BitVec.getLsbD_one]
  by_cases h : i = j
  · subst i; simp [bound]
  · by_cases lt : j < i
    · simp [lt,h]
    · have ne : j-i ≠ 0 := by omega
      simp [ne,h]

theorem PollLane (word mask : W) (first j : Nat) :
    ((word >>> (first % 64)) &&& mask).getLsbD j =
      (word.getLsbD (first % 64 + j) && mask.getLsbD j) := by
  rw [BitVec.getLsbD_and, BitVec.getLsbD_ushiftRight]

end Flow.Native.VM.Word

namespace Flow.Native.VM.Word

-- The actual word scan implements the next pop of the projected queue.
theorem Dispatch (word : W) (nz : word.toNat ≠ 0) :
    pop (prepare (List.range 64) (slots word.toNat 64)) =
      some (low 64 word.toNat,slots (word &&& (word-1)).toNat 64) := by
  rw [Prepared,Pop64 word nz]
  rfl

example : low 64 (2^63) = 63 := by decide
example : slots ((1#64 <<< 63) ||| 1).toNat 64 = [0,63] := by decide
example : write (1#64 <<< 63) (1#64 <<< 63) false = 0 := by decide

end Flow.Native.VM.Word
