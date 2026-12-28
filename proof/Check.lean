import Folded
import Inference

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
