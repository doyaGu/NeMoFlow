import VMProbe
import Folded
import Inference
import Variants

open Flow

-- Boundary vectors reduce in the kernel. No native_decide or external oracle.
example : checked .rem (-7) 3 = some (-1) := by decide
example : checked .div (-7) 3 = some (-2) := by decide
example : checked .rem (-2147483648) (-1) = none := by decide
example : checked .div 1 0 = none := by decide
example : checked .mul 65536 65536 = none := by decide
example : checked .add 2147483647 1 = none := by decide

example : validate (.act .restore .done) (.next .restore .stop) = false := by decide
example : scope (.branch (.act .save .done) (.act .restore .done)) false = false := by decide
example : scope (.act .save (.act .save .done)) false = false := by decide

-- Overwriting before the last capture, reversing operands, losing an Err,
-- swallowing a fault, and dropping an unselected edge all fail validation.
example : validate (.act .swap .done)
    (.next .pendingX (.next .commitX (.next .pendingY (.next .commitY .stop)))) = false := by decide
example : validate (.act (.calc .sub) .done)
    (.next .readY (.next .readX (.next (.compute .sub) (.next .putX .stop)))) = false := by decide
example : validate (.act .probe .done) .stop = false := by decide
example : validate (.act .guarded .done) (layout (.act .swap .done)) = false := by decide
example : validate (.branch .done (.act .emit .done)) (.test .stop .stop) = false := by decide

-- These witnesses would contradict any proposed empty failure bound.
example : Tag.err ∈ F (.act .probe .done) := by
  apply FailureSoundness (s := ⟨1, 0, false, none, none⟩) (t := [.value .cell 0, .missing])
    (e := .missing) ⟨[], by rfl⟩ (by decide) (by trivial)
example : Tag.fault ∈ F (.act (.calc .div) .done) := by
  apply FailureSoundness (s := ⟨1, 0, false, none, none⟩)
    (t := [.value .rx 1, .value .ry 0, .arithFault .div 1 0])
    (e := .arithFault .div 1 0) ⟨[], by decide⟩ (by decide) (by trivial)

#print axioms Flow.Preservation
#print axioms Flow.RelativeProgress
#print axioms Flow.RestoreBound
#print axioms Flow.SnapshotSafety
#print axioms Flow.Capture
#print axioms Flow.FailedUpdate
#print axioms Flow.Unroll
#print axioms Flow.Decrease
#print axioms Flow.FailureSite
#print axioms Flow.EffectSoundness
#print axioms Flow.FailureSoundness
#print axioms Flow.NoFailures
#print axioms Flow.Complete
#print axioms Flow.FailureLocation
#print axioms Flow.SmallStepSimulation
#print axioms Flow.Simulation
#print axioms Flow.CheckedLowering
#print axioms Flow.PrefixSimulation
#print axioms Flow.JointSolution
#print axioms Flow.EvidenceCorrect
#print axioms Flow.ForcedArgument
#print axioms Flow.InterfaceClosure
#print axioms Flow.SkipInactive
#print axioms Flow.ConstructorDispatch
#print axioms Flow.InvalidOrdinal
#print axioms Flow.ComposeTypes
#print axioms Flow.NumericSpecialization
#print axioms Flow.BlockBoundary
#print axioms Flow.ComposeSpecializations
#print axioms Flow.Specialization
#print axioms Flow.BindingMonotone
#print axioms Flow.RefinementIntro
#print axioms Flow.SpecializationTrace
#print axioms Flow.PayloadWidth
#print axioms Flow.Agrees.before
#print axioms Flow.Agrees.seq
#print axioms Flow.Locals.push
#print axioms Flow.GroundNumeric
#print axioms Flow.PackLeft
#print axioms Flow.PackRight
#print axioms Flow.ForgetSimulation
#print axioms Flow.ValueSimulation
#print axioms Flow.CheckedSpecialization
#print axioms Flow.SafeV.widen
#print axioms Flow.SafeV.seq
#print axioms Flow.SafeV.pure
#print axioms Flow.ExpressionBounds
#print axioms Flow.Agrees.progress
#print axioms Flow.Agrees.trace
#print axioms Flow.TargetPrefixBound
#print axioms Flow.TargetFailure
#print axioms Flow.HandlerSimulation
#print axioms Flow.Narrowing
#print axioms Flow.JoinSound
#print axioms Flow.Introduce
#print axioms Flow.NoNormal
#print axioms Flow.RegisteredSimulation
#print axioms Flow.Native.memberInsert
#print axioms Flow.Native.memberWake
#print axioms Flow.Native.WakeOrdered
#print axioms Flow.Native.WakeUnique
#print axioms Flow.Native.Coalesce
#print axioms Flow.Native.EqualPriority
#print axioms Flow.Native.Reactivate
#print axioms Flow.Native.PulseOnce
#print axioms Flow.Native.DelayCoalesce
#print axioms Flow.Native.Countdown
#print axioms Flow.Native.Arrival
#print axioms Flow.Native.PulseSafe
#print axioms Flow.Native.DispatchSafe
#print axioms Flow.Native.WakeNodup
#print axioms Flow.Native.StepSafe
#print axioms Flow.Native.NoRelease
#print axioms Flow.Native.RetailUnreachable
#print axioms Flow.Native.RepeatVisit
#print axioms Flow.Native.ReplaySound
#print axioms Flow.Native.NoReleaseLink
#print axioms Flow.Native.HostKeyPoll
#print axioms Flow.Native.VMKeyPoll
#print axioms Flow.Native.Frames.ReturnQueued
#print axioms Flow.Native.Frames.PinClearsRisk
#print axioms Flow.Native.Frames.EnterValid
#print axioms Flow.Native.Frames.ResumeValid
#print axioms Flow.Native.Frames.CallValid
#print axioms Flow.Native.Frames.FrameDrained
#print axioms Flow.Native.Frames.MoveValid
#print axioms Flow.Native.Frames.Prefix
#print axioms Flow.Native.Frames.NestedUnreachable
#print axioms Flow.Native.Frames.Snoc
#print axioms Flow.Native.Frames.Correspondence

-- S5. The declaration symbol and the ordered type arguments are nominal.
private def percent : Ty := .bounded 11 0 100
private def health : Ty := .bounded 12 0 100
private def splitSet : List Candidate :=
  [⟨1, percent, .boolean⟩, ⟨2, .int, .int⟩]

example : compatible percent health = false := by decide
example : supports percent .addable = false := by decide
example : supports (.variant 1 .unit .int) .slot = false := by decide
example : collectV (.variant 1 .unit (.param 0)) (.variant 2 .unit .int) = none := by decide
example : ¬ Solves (fun _ => .int)
    (collectV (.pair (.param 0) (.param 0)) (.pair .int .boolean)) := by
  rw [EvidenceCorrect]; decide

-- Even a failed proof on one candidate cannot rescue an ambiguous call.
example : discharge splitSet .int none (fun c => c.key == 2) = none := by decide
example : discharge splitSet .int none (fun _ => true) = none := by decide
example : discharge splitSet .int (some .boolean) (fun c => c.key == 2) = none := by decide
example : discharge splitSet .int (some .boolean) (fun _ => true) =
    some ⟨1, percent, .boolean⟩ := by decide
example : permits 0 100 (some ⟨0, 101⟩) = false := by decide
example : permits 0 100 (some ⟨0, 100⟩) = true := by decide
example : narrowV (some (fun _ => ⟨0, 100⟩)) 0 ⟨-2147483648, -1⟩ = none := by rfl
example : joinV none (some (fun _ => ⟨50, 50⟩)) = some (fun _ => ⟨50, 50⟩) := by rfl

private def demo : Mem := ⟨9, 0, true, none, none⟩
private def boom : Expr := .arith .div .readX .readY
private def someV (x : Expr) : Expr := .make 7 true .unit (.param 0) x
private def ignorePayload (x : Expr) : Expr :=
  .arms .unit (.param 0) (someV x) boom (.word 7)

-- Unused strict arguments and discarded payloads both retain a failure.
example : evalV demo (.bind .readX (.bind boom (.localAt 1))) [] =
    .failed .div [.value .rx 9, .value .rx 9, .value .ry 0, .arithFault .div 9 0] := by decide
example : execV demo (lowerV ((ignorePayload boom).specialize (fun _ => .int))) [] =
    .failed .div [.value .rx 9, .value .ry 0, .arithFault .div 9 0] := by decide
example : execV demo (lowerV ((ignorePayload .readX).specialize (fun _ => .int))) [] =
    .ok [7] [.value .rx 9] := by decide
example : execV demo (.splitAt 0 (.const [2]) (.const [1]) (.const [2])) [] = .invalid := by decide

-- Distinct packet widths: selecting the second arm must skip the entire
-- inactive first arm, including both of its fields.
private def packet : Expr :=
  .arms (.pair .int .boolean) .int
    (.make 5 true (.pair .int .boolean) .int .readX) boom (.localAt 0)
example : execV demo (lowerV packet) [] = .ok [9] [.value .rx 9] := by decide
example : validateV (fun _ => .int) packet
    (.splitAt 1 (lowerV (.make 5 true (.pair .int .boolean) .int .readX))
      (lowerV boom) (.load 0)) = false := by decide
example : validateV (fun _ => .int) (ignorePayload .readX)
    (lowerV ((ignorePayload .readY).specialize (fun _ => .int))) = false := by decide

private def choices : Alternatives :=
  [(.unit, .readY), (.pair .int .int, boom), (.int, .localAt 0)]
example : matchPacket demo [] choices (.ok [2, 77, 99, 6]) = .ok [6] := by decide
example : matchPacket demo [] choices (.ok [-1, 0, 0, 6]) = .invalid := by decide
example : matchPacket demo [] choices (.ok [1, 0, 0, 6]) =
    .failed .div [.value .rx 9, .value .ry 0, .arithFault .div 9 0] := by decide
#print axioms Flow.Native.VM.LowBit
#print axioms Flow.Native.VM.PrepareQueue
#print axioms Flow.Native.VM.ShiftOrder
#print axioms Flow.Native.VM.Enqueue
#print axioms Flow.Native.VM.TailJump
#print axioms Flow.Native.VM.Publish
#print axioms Flow.Native.VM.Sample
#print axioms Flow.Native.VM.Sleep
#print axioms Flow.Native.VM.Expiry
#print axioms Flow.Native.VM.LastEdge
#print axioms Flow.Native.VM.DispatchEq
#print axioms Flow.Native.VM.BeginChild
#print axioms Flow.Native.VM.KeyOp
#print axioms Flow.Native.VM.RefineStep
#print axioms Flow.Native.VM.Simulate
#print axioms Flow.Native.VM.ExpandStep
#print axioms Flow.Native.VM.ExpandRun
#print axioms Flow.Native.VM.Resume
#print axioms Flow.Native.VM.Correspondence
#print axioms Flow.Native.VM.Unreachable
#print axioms Flow.Native.VMVisit
#print axioms Flow.Native.VMBatch
#print axioms Flow.Native.VM.Word.SlotsSucc
#print axioms Flow.Native.VM.Word.ClearLow
#print axioms Flow.Native.VM.Word.Pop64
#print axioms Flow.Native.VM.Word.SlotBit
#print axioms Flow.Native.VM.Word.Prepared
#print axioms Flow.Native.VM.Word.WriteBit
#print axioms Flow.Native.VM.Word.WakeBit
#print axioms Flow.Native.VM.Word.PollLane
#print axioms Flow.Native.VM.Code.JoinFields
#print axioms Flow.Native.VM.Code.Fields
#print axioms Flow.Native.VM.Code.Extended
#print axioms Flow.Native.VM.Code.KeyWord
#print axioms Flow.Native.VM.Code.DecodeKey
#print axioms Flow.Native.VM.Code.Emitted
#print axioms Flow.Native.VM.Code.MaskBit
#print axioms Flow.Native.VM.Code.PollClean
#print axioms Flow.Native.VM.Code.ExecuteKey
#print axioms Flow.Native.VM.Cache.Reuse
#print axioms Flow.Native.VM.Cache.Revalidate
#print axioms Flow.Native.VM.Cache.RefreshKey
#print axioms Flow.Native.VM.Cache.Preserve
#print axioms Flow.Native.VM.Cache.History
#print axioms Flow.Native.VM.Cache.SleepHit
#print axioms Flow.Native.VM.Cache.Deferred
#print axioms Flow.Native.VM.Probe.Bound
#print axioms Flow.Native.VM.Word.Dispatch
#print axioms Flow.Native.VM.Cache.SafeSkip
#print axioms Flow.Native.VM.Probe.Simulate
#print axioms Flow.Native.VM.Code.Indexed
#print axioms Flow.Native.VM.Code.CallOperand
#print axioms Flow.Native.VM.Code.DelayOperand
#print axioms Flow.Native.VM.Code.GuardedJump
#print axioms Flow.Native.VM.Probe.Skipped
