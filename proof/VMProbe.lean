import VMCache
import VMRun

namespace Flow.Native.VM

-- Numeric fields copied from the same-build diagnostics. Source and
-- state refer to the loaded pin chain and output, not decoded operands.
structure Probe where
  node : Nat
  kind : Nat
  slot : Nat
  pc : Nat
  nextPc : Nat
  exitPc : Nat
  source : Nat
  state : Nat
  sourceWidth : Nat
  stateWidth : Nat
  on : Nat
  off : Nat
  pressed : Nat
  released : Nat
  first : Nat
  mask : Nat
  enter : Nat
  dispatch : Nat
  instruction : Nat
  route : Nat
  exit : Nat
  program : Cache.Stamp
  live : Cache.Stamp
  active : Nat
  ready : Nat
  controls : Nat
  keyboard : Nat
  armedKeyboard : Nat
  dirty : Nat
  watches : Nat
  wake : Nat
  readers : Nat
  code : Nat
  held : Nat
  down : Nat

def Probe.block (p : Probe) : Bool :=
  let ios := [p.on,p.off,p.pressed,p.released]
  p.enter == 0 && p.dispatch == 1 && p.exit == 8 &&
  2 ≤ p.pc && p.pc + 2 == p.nextPc && p.nextPc ≤ p.exitPc &&
  p.first == p.on && p.first < 65536 && p.mask == Code.mask p.on ios &&
  p.instruction < 2^64 &&
  Code.emitKey p.source p.state p.sourceWidth p.stateWidth == some (BitVec.ofNat 64 p.instruction) &&
  p.route == (Code.route p.pressed p.released).toNat &&
  decide (p.program = p.live)

theorem Probe.Bound (p : Probe) (h : p.block = true) :
    Code.operands (BitVec.ofNat 64 p.instruction) = (44,p.source,p.state) ∧ p.program = p.live := by
  simp only [block,Bool.and_eq_true,beq_iff_eq,decide_eq_true_eq] at h
  exact ⟨(Code.Emitted _ _ _ _ _ h.1.1.2).1,h.2⟩

def Probe.idle (p : Probe) :=
  p.mask != 0 && ((p.controls >>> (p.first%64)) &&& p.mask) == 0

def Probe.sleep (p : Probe) : Bool :=
  p.idle && p.active.testBit p.slot && p.held == p.down &&
  (p.kind == 12 || (p.kind == 13 && p.ready == p.active && p.keyboard == p.armedKeyboard &&
    p.dirty == 0 && p.watches == 1 && p.wake == 15 && p.readers == 3))

-- Re-execute the actual instruction with its pre-call values. Compare
-- with the reference sample after return and before the output is consumed.
def Probe.result (p : Probe) : Option Event := do
  let read := fun i => if i == p.source then p.down == 1 else p.held != 0
  let (k,sig) ← Code.execute (BitVec.ofNat 64 p.instruction) read
    (p.controls.testBit (p.on%64)) (p.controls.testBit (p.off%64)) p.idle
  return .sample p.node p.code (p.down == 1) k.held k.active (k.mask sig)

def Probe.check (g : Graph) (deferred : Bool) (p : Probe) (e : Event) : Bool :=
  (g.children[p.slot]?).map Prod.fst == some p.node &&
  p.on/64 == p.off/64 && p.down ≤ 1 && p.block &&
  (if deferred then p.sleep else p.kind == 5) && decide (p.result = some e)

def samplesMatch (g : Graph) (deferred : Bool) : List Event → List Probe → Bool
  | [], ps => ps.isEmpty
  | (e@(.sample ..)) :: es, p :: ps => p.check g deferred e && samplesMatch g deferred es ps
  | .sample .. :: _, [] => false
  | _ :: es, ps => samplesMatch g deferred es ps

def inspected (g : Graph) : List (Nat × Visit) → List (List Mark × List Mark) →
    List (List Probe) → Bool
  | [], [], [] => true
  | (_,v) :: vs, (_, (kind,_) :: _) :: marks, ps :: more =>
    samplesMatch g (kind == 7) v.expected ps && inspected g vs marks more
  | _, _, _ => false

-- A checked instruction implements the same Dispatch.sample used by
-- visitWith and batchWith, for arbitrary live values at the two slots.
theorem Probe.Simulate (p : Probe) (ok : p.block = true) (word : Word.W)
    (values : Nat → Bool) :
    let on := word.toNat.testBit (p.on%64)
    let off := word.toNat.testBit (p.off%64)
    let idle := p.mask != 0 && ((word.toNat >>> (p.on%64)) &&& p.mask) == 0
    Code.execute (BitVec.ofNat 64 p.instruction) values on off idle =
      some (compiled.sample ⟨true,values p.state,on,off⟩ (values p.source)) := by
  simp only [block,Bool.and_eq_true,beq_iff_eq,decide_eq_true_eq] at ok
  have emit := ok.1.1.2
  have mask := ok.1.1.1.1.2
  dsimp only
  rw [mask,DispatchEq]
  exact Code.ExecuteKey _ _ _ _ _ emit values _ _ [p.pressed,p.released] word true p.on p.off rfl rfl

-- A tiny diagnostic record with a nontrivial 24-bit key index and
-- high state bit. Mutate only the certificate, never an engine event.
private def record : Probe :=
  ⟨17,13,0,2,4,4,0xffffff,0x80000000,4,4,60,61,62,63,60,15,
   0,1,0x80000000ffffff2c,0x0000003e00030004,8,
   ⟨4,5,6,7⟩,⟨4,5,6,7⟩,1,1,1,3,3,0,1,15,3,57,0,0⟩

example : record.block && record.sleep := by decide +kernel
example : {record with instruction := record.instruction ^^^ 0x100}.block = false := by decide
example : {record with route := record.route ^^^ 0x10000}.block = false := by decide
example : {record with nextPc := 3}.block = false := by decide
example : {record with mask := 7}.block = false := by decide
example : {record with live := {record.live with ops := 8}}.block = false := by decide
example : {record with wake := 13}.sleep = false := by decide
example : {record with readers := 1}.sleep = false := by decide
example : {record with controls := 2^61}.sleep = false := by decide
example : {record with dirty := 1}.sleep = false := by decide
example : {record with keyboard := 4}.sleep = false := by decide
example : {record with held := 256}.sleep = false := by decide

-- A physical cache hit is also checked independently of the history
-- invariant. Its actual word and input lanes must make a real call quiet.
theorem Probe.Skipped (p : Probe) (valid : p.block = true) (skipped : p.sleep = true) :
    hostKey ⟨true,p.held != 0,p.controls.testBit (p.on%64),p.controls.testBit (p.off%64)⟩
      [p.down != 0] = (⟨true,p.held != 0,false,false⟩,.silent) := by
  simp only [block,Bool.and_eq_true,beq_iff_eq,decide_eq_true_eq] at valid
  have mask := valid.1.1.1.1.2
  have first := valid.1.1.1.1.1.1.2
  simp only [sleep,idle,Bool.and_eq_true,beq_iff_eq,bne_iff_ne] at skipped
  obtain ⟨⟨⟨⟨nz,clear⟩,_⟩,held⟩,_⟩ := skipped
  rw [mask] at nz
  rw [first,mask] at clear
  have bit := Code.PollClean _ _ p.controls nz clear
  rw [bit p.on (by simp),bit p.off (by simp),held]
  cases p.down != 0 <;> rfl

end Flow.Native.VM
