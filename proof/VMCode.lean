import VMWord

namespace Flow.Native.VM.Code
open Word

-- The C packer joins fields with zero extension, left shifts and OR.
def join {m n : Nat} (hi : BitVec m) (lo : BitVec n) : BitVec (m+n) :=
  (hi.setWidth (m+n) <<< n) ||| lo.setWidth (m+n)

theorem JoinFields {m n : Nat} (hi : BitVec m) (lo : BitVec n) :
    join hi lo = hi ++ lo := by
  apply BitVec.eq_of_getLsbD_eq
  intro i h
  simp only [join, BitVec.getLsbD_or, BitVec.getLsbD_shiftLeft, BitVec.getLsbD_append,
    BitVec.getLsbD_setWidth, decide_eq_true h, decide_eq_true (show i-n < m+n by omega)]
  by_cases lt : i < n
  · simp [lt]
  · simp [lt, BitVec.getLsbD_ge lo i (by omega)]

-- I, S and C use imm. R4 reserves the byte between C and AUX.
def pack (op d a b : BitVec 8) (imm : BitVec 32) : W :=
  join imm (join b (join a (join d op)))

def r4 (op d a b c : BitVec 8) (aux : BitVec 16) : W :=
  pack op d a b (join aux (join 0#8 c))

theorem Fields (op d a b : BitVec 8) (imm : BitVec 32) :
    let w := pack op d a b imm
    (w.setWidth 8, (w >>> 8).setWidth 8, (w >>> 16).setWidth 8,
     (w >>> 24).setWidth 8, (w >>> 32).setWidth 32) = (op,d,a,b,imm) := by
  simp only [pack, JoinFields, Prod.mk.injEq]
  repeat' apply And.intro
  all_goals
    apply BitVec.eq_of_getLsbD_eq
    intro i h
    simp only [BitVec.getLsbD_setWidth, BitVec.getLsbD_ushiftRight, BitVec.getLsbD_append,
      decide_eq_true h, Bool.true_and]
    repeat' split
    all_goals first | omega | congr 1 <;> omega

theorem Extended (op d a b c : BitVec 8) (aux : BitVec 16) :
    let w := r4 op d a b c aux
    ((w >>> 32).setWidth 8, (w >>> 40).setWidth 8, (w >>> 48).setWidth 16) = (c,0#8,aux) := by
  simp only [r4, pack, JoinFields, Prod.mk.injEq]
  repeat' apply And.intro
  all_goals
    apply BitVec.eq_of_getLsbD_eq
    intro i h
    simp only [BitVec.getLsbD_setWidth, BitVec.getLsbD_ushiftRight, BitVec.getLsbD_append,
      decide_eq_true h, Bool.true_and]
    repeat' split
    all_goals first | omega | congr 1 <;> omega

def key (src : BitVec 24) (dst : BitVec 32) : W :=
  pack 44 (src.setWidth 8) ((src >>> 8).setWidth 8) ((src >>> 16).setWidth 8) dst

theorem KeyWord (src : BitVec 24) (dst : BitVec 32) :
    key src dst = dst ++ (src ++ 44#8) := by
  simp only [key, pack, JoinFields]
  apply BitVec.eq_of_getLsbD_eq
  intro i h
  simp only [BitVec.getLsbD_append, BitVec.getLsbD_setWidth, BitVec.getLsbD_ushiftRight]
  repeat' split
  all_goals
    first | rfl | omega | rw [decide_eq_true (by omega), Bool.true_and] <;> congr 1 <;> omega

def decode (w : W) : BitVec 8 × BitVec 24 × BitVec 32 :=
  (w.setWidth 8, (w >>> 8).setWidth 24, (w >>> 32).setWidth 32)

theorem DecodeKey (src : BitVec 24) (dst : BitVec 32) :
    decode (key src dst) = (44,src,dst) := by
  simp only [decode, KeyWord, Prod.mk.injEq]
  repeat' apply And.intro
  all_goals
    apply BitVec.eq_of_getLsbD_eq
    intro i h
    simp only [BitVec.getLsbD_setWidth, BitVec.getLsbD_ushiftRight, BitVec.getLsbD_append,
      decide_eq_true h, Bool.true_and]
    repeat' split
    all_goals first | omega | congr 1 <;> omega

-- Reading the decoded operands uses the live source and destination
-- independently. The guard rejects truncation, aliasing and stale sizes.
def emitKey (source state sourceWidth stateWidth : Nat) : Option W :=
  if source < 2^24 && state < 2^32 && source != state &&
     sourceWidth == 4 && stateWidth == 4 then
    some (key (BitVec.ofNat 24 source) (BitVec.ofNat 32 state))
  else none

def operands (w : W) : Nat × Nat × Nat :=
  let (op,src,dst) := decode w
  (op.toNat,src.toNat,dst.toNat)

theorem Emitted (s t a b : Nat) (w : W) (ok : emitKey s t a b = some w) :
    operands w = (44,s,t) ∧ s ≠ t ∧ a = 4 ∧ b = 4 := by
  unfold emitKey at ok
  split at ok
  · rename_i guards
    simp only [Bool.and_eq_true, decide_eq_true_eq, bne_iff_ne, beq_iff_eq] at guards
    obtain ⟨⟨⟨⟨hs,ht⟩,ne⟩,ha⟩,hb⟩ := guards
    cases ok
    unfold operands
    rw [DecodeKey]
    exact ⟨by simp [BitVec.toNat_ofNat,Nat.mod_eq_of_lt hs,Nat.mod_eq_of_lt ht],ne,ha,hb⟩
  · contradiction

-- A nonzero mask enables poll_idle only when both inputs and both
-- outputs fit its window. A cross-word layout disables that shortcut.
def mask (first : Nat) (ios : List Nat) : Nat :=
  if ios.all (fun i => first ≤ i && i-first < 16 && i/64 == first/64) then
    ios.foldl (fun m i => m ||| (1 <<< (i-first))) 0
  else 0

def route (pressed released : Nat) : W :=
  pack 4 0 (BitVec.ofNat 8 (mask pressed [pressed,released]))
    (BitVec.ofNat 8 (mask pressed [pressed,released] >>> 8)) (BitVec.ofNat 32 pressed)

theorem MaskBit (first : Nat) (ios : List Nat) (i : Nat) (hi : i ∈ ios)
    (enabled : mask first ios ≠ 0) :
    first ≤ i ∧ i / 64 = first / 64 ∧ i-first < 16 ∧
      (mask first ios).testBit (i-first) = true := by
  unfold mask at *
  split at enabled
  · rename_i h
    rw [if_pos h]
    have guard := List.all_eq_true.mp h i hi
    simp only [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq] at guard
    refine ⟨guard.1.1,guard.2,guard.1.2,?_⟩
    suffices ∀ (xs : List Nat) (acc : Nat), i ∈ xs ∨ acc.testBit (i-first) = true →
        (xs.foldl (fun m j => m ||| (1 <<< (j-first))) acc).testBit (i-first) = true from
      this ios 0 (.inl hi)
    intro xs
    induction xs with
    | nil => simp
    | cons j js ih =>
      intro acc ok
      apply ih
      rw [Nat.testBit_or]
      rcases ok with mem | set
      · rcases List.mem_cons.mp mem with eq | more
        · subst j
          exact .inr (by simp [Nat.shiftLeft_eq, Nat.testBit_two_pow])
        · exact .inl more
      · exact .inr (by simp [set])
  · contradiction

theorem PollClean (first : Nat) (ios : List Nat) (word : Nat)
    (enabled : mask first ios ≠ 0)
    (clear : (word >>> (first%64)) &&& mask first ios = 0)
    (i : Nat) (mem : i ∈ ios) : word.testBit (i%64) = false := by
  obtain ⟨le,same,_,set⟩ := MaskBit first ios i mem enabled
  have eq := congrArg (fun n : Nat => n.testBit (i-first)) clear
  simp only [Nat.testBit_and, Nat.testBit_shiftRight, set, Bool.and_true, Nat.zero_testBit] at eq
  rw [show first%64 + (i-first) = i%64 by omega] at eq
  exact eq

def execute (w : W) (read : Nat → Bool) (on off idle : Bool) : Option (Key × Signal) :=
  let (op,s,t) := operands w
  if op == 44 then some (vmKey ⟨true,read t,on,off⟩ (read s) idle) else none

theorem ExecuteKey (s t a b : Nat) (w : W) (ok : emitKey s t a b = some w)
    (read : Nat → Bool) (on off : Bool) (other : List Nat) (word : W) (enabled : Bool)
    (first stop : Nat) (onBit : on = word.toNat.testBit (first%64))
    (offBit : off = word.toNat.testBit (stop%64)) :
    let m := mask first (first :: stop :: other)
    execute w read on off (enabled && m != 0 && ((word.toNat >>> (first%64)) &&& m) == 0) =
      some (hostKey ⟨true,read t,on,off⟩ [read s]) := by
  unfold execute
  rw [(Emitted _ _ _ _ _ ok).1]
  dsimp
  apply congrArg some
  apply VMKeyPoll
  intro h
  simp only [Bool.and_eq_true, bne_iff_ne, beq_iff_eq] at h
  have clean := PollClean _ _ word.toNat h.1.2 h.2
  exact ⟨rfl,onBit.trans (clean first (by simp)),offBit.trans (clean stop (by simp))⟩

example : emitKey (2^24) 2 4 4 = none := by decide
example : emitKey 1 1 4 4 = none := by decide
example : emitKey 1 2 4 8 = none := by decide
example : mask 62 [62,63,64,65] = 0 := by decide

-- Both emit_call and the final instruction of a child split the target
-- ordinal between A and B. UINT16_MAX denotes no immediate child.
def indexed (op flags : BitVec 8) (slot : BitVec 16) (id : BitVec 32) : W :=
  pack op flags (slot.setWidth 8) ((slot >>> 8).setWidth 8) id

def indexFields (w : W) : BitVec 8 × BitVec 8 × BitVec 16 × BitVec 32 :=
  (w.setWidth 8,(w >>> 8).setWidth 8,(w >>> 16).setWidth 16,(w >>> 32).setWidth 32)

theorem Indexed (op flags : BitVec 8) (slot : BitVec 16) (id : BitVec 32) :
    indexFields (indexed op flags slot id) = (op,flags,slot,id) := by
  simp only [indexFields,indexed,pack,JoinFields,Prod.mk.injEq]
  repeat' apply And.intro
  all_goals
    apply BitVec.eq_of_getLsbD_eq
    intro i h
    simp only [BitVec.getLsbD_setWidth, BitVec.getLsbD_ushiftRight, BitVec.getLsbD_append,
      decide_eq_true h, Bool.true_and]
    repeat' split
    all_goals first | omega | rfl | rw [decide_eq_true (by omega), Bool.true_and] <;> congr 1 <;> omega |
      congr 1 <;> omega

def call (host : Bool) (caps : BitVec 8) (slot : BitVec 16) (node : BitVec 32) :=
  indexed (if host then 42 else 41) caps slot node

theorem CallOperand (host : Bool) (caps : BitVec 8) (slot : BitVec 16) (node : BitVec 32) :
    indexFields (call host caps slot node) = (if host then 42 else 41,caps,slot,node) :=
  Indexed _ _ _ _

-- vm_ir_build, before producer/consumer fusion. target is the resolved
-- input child ordinal or the sentinel for a graph boundary.
def single (delay : Nat) (target : BitVec 16) (link : BitVec 32)
    (distinct tailTarget firstInput : Bool) : W :=
  if delay != 0 then indexed 5 0 65535 link
  else if distinct && target != 65535 && tailTarget && firstInput then indexed 2 0 target link
  else indexed 3 0 target link

theorem DelayOperand (delay : Nat) (nz : delay ≠ 0) (target : BitVec 16)
    (link : BitVec 32) (d t f : Bool) :
    indexFields (single delay target link d t f) = (5,0,65535,link) := by
  rw [single,if_pos (bne_iff_ne.mpr nz),Indexed]

theorem GuardedJump (delay : Nat) (target : BitVec 16) (link : BitVec 32)
    (d t f : Bool) (slot : BitVec 16) (id : BitVec 32)
    (jump : indexFields (single delay target link d t f) = (2,0,slot,id))
    (p : Priority) (q : List Nat) (fresh : slot.toNat ∉ q)
    (top : ∀ h rest, q = h :: rest → p h ≤ p slot.toNat) :
    delay = 0 ∧ target ≠ 65535 ∧ target = slot ∧ link = id ∧
      enqueue p slot.toNat q = slot.toNat :: q := by
  unfold single at jump
  split at jump
  · rw [Indexed] at jump
    have bad : (5 : BitVec 8) ≠ 2 := by decide
    exact False.elim (bad (congrArg Prod.fst jump))
  rename_i immediate
  split at jump <;> rw [Indexed] at jump
  · rename_i ok
    simp only [Bool.and_eq_true,bne_iff_ne] at ok
    simp only [Prod.mk.injEq] at jump
    exact ⟨by simpa using immediate,ok.1.1.2,jump.2.2.1,jump.2.2.2,TailJump _ _ _ fresh top⟩
  · have bad : (3 : BitVec 8) ≠ 2 := by decide
    exact False.elim (bad (congrArg Prod.fst jump))

example : indexFields (single 0 65535 42 true true true) = (3,0,65535,42) := by decide
example : indexFields (single 0 7 42 false true true) = (3,0,7,42) := by decide
example : indexFields (single 0 7 42 true true true) = (2,0,7,42) := by decide

end Flow.Native.VM.Code
