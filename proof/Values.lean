import Generic

namespace Flow

-- Only observable reads and checked failures occur inside a pure expression.
-- The concrete graph checker separately accounts for compiler-private captures.
inductive Value where
  | unit | word (n : Int32) | truth (v : Bool)
  | pair (x y : Value)
  | made (symbol : Nat) (right : Bool) (payload : Value)
  deriving DecidableEq, Repr

def Value.number : Value → Int32
  | .word n => n
  | _ => 0

inductive Eval (α : Type) where
  | ok (v : α) (events : Trace := [])
  | failed (op : Op) (events : Trace)
  | invalid
  deriving DecidableEq, Repr

def Eval.before (t : Trace) : Eval α → Eval α
  | .ok v u => .ok v (t ++ u)
  | .invalid => .invalid
  | .failed op u => .failed op (t ++ u)

def seqV (x : Eval α) (k : α → Eval β) : Eval β :=
  match x with
  | .invalid => .invalid
  | .failed op t => .failed op t
  | .ok v t => (k v).before t

def computeV (op : Op) (x y : Int32) (put : Int32 → α) : Eval α :=
  match checked op x y with
  | none => .failed op [.arithFault op x y]
  | some n => .ok (put n)

def clampV (lo hi x : Int32) := if x < lo then lo else if x > hi then hi else x

theorem RefinementIntro {lo hi : Int32} (valid : lo ≤ hi) (x : Int32) :
    lo ≤ clampV lo hi x ∧ clampV lo hi x ≤ hi := by
  unfold clampV
  split
  · exact ⟨Int32.le_refl _, valid⟩
  split
  · exact ⟨valid, Int32.le_refl _⟩
  · simp only [GT.gt, Int32.lt_iff_toInt_lt, Int32.le_iff_toInt_le, Int.not_lt] at *
    exact ⟨by assumption, by assumption⟩

def evalV (s : Mem) : Expr → List Value → Eval Value
  | .unit, _ => .ok .unit
  | .word n, _ | .literal _ _ _ n, _ => .ok (.word n)
  | .truth b, _ => .ok (.truth b)
  | .readX, _ => .ok (.word s.x) [.value .rx s.x]
  | .readY, _ => .ok (.word s.y) [.value .ry s.y]
  | .flag, _ => .ok (.truth s.flag) [.value .rb (bit s.flag)]
  | .localAt i, ρ => .ok (ρ[i]?.getD .unit)
  | .bind a b, ρ => seqV (evalV s a ρ) fun v => evalV s b (v :: ρ)
  | .arith op a b, ρ => seqV (evalV s a ρ) fun x => seqV (evalV s b ρ) fun y =>
      computeV op x.number y.number .word
  | .choose c a b, ρ => seqV (evalV s c ρ) fun v =>
      if v = .truth true then evalV s a ρ else evalV s b ρ
  | .pair a b, ρ => seqV (evalV s a ρ) fun x => seqV (evalV s b ρ) fun y => .ok (.pair x y)
  | .make n k _ _ a, ρ => seqV (evalV s a ρ) fun x => .ok (.made n k x)
  | .arms _ _ a l r, ρ => seqV (evalV s a ρ) fun v =>
      match v with
      | .made _ false x => evalV s l (x :: ρ)
      | .made _ true y => evalV s r (y :: ρ)
      | _ => .invalid
  | .clip _ l h a, ρ => seqV (evalV s a ρ) fun v => .ok (.word (clampV l h v.number))
  | .forget a, ρ => evalV s a ρ

theorem SpecializationTrace (σ s ρ e) :
    evalV s (Expr.specialize σ e) ρ = evalV s e ρ := by
  induction e generalizing ρ <;> simp_all [Expr.specialize, evalV]

abbrev Lanes := List Int32

def Ty.width : Ty → Nat
  | .unit => 0
  | .pair a b => a.width + b.width
  | .variant _ a b => 1 + (a.width + b.width)
  | _ => 1

def zeros (n : Nat) : Lanes := List.replicate n 0

inductive Represents : Ty → Value → Lanes → Prop where
  | unit : Represents .unit .unit []
  | word : Represents .int (.word n) [n]
  | truth : Represents .boolean (.truth b) [bit b]
  | bounded : lo ≤ n → n ≤ hi → Represents (.bounded symbol lo hi) (.word n) [n]
  | pair : Represents a x u → Represents b y v → Represents (.pair a b) (.pair x y) (u ++ v)
  | left : Represents a x u →
      Represents (.variant symbol a b) (.made symbol false x) (0 :: (u ++ zeros b.width))
  | right : Represents b y v →
      Represents (.variant symbol a b) (.made symbol true y) (1 :: (zeros a.width ++ v))

theorem PayloadWidth {t x u} (h : Represents t x u) : u.length = t.width := by
  induction h <;> simp_all [Ty.width, zeros, Nat.add_comm]

-- Instruction tree after type elimination. Packets are ordinary ordered
-- words. A branch projects only the selected slice into its local scope.
inductive Plan where
  | const (v : Lanes)
  | x | y | flag | load (i : Nat)
  | save (v k : Plan)
  | compute (op : Op) (a b : Plan)
  | test (c a b : Plan)
  | append (a b : Plan)
  | splitAt (offset : Nat) (v left right : Plan)
  | clamp (lo hi : Int32) (v : Plan)
  deriving Repr, DecidableEq

def lowerV : Expr → Plan
  | .unit => .const []
  | .word n | .literal _ _ _ n => .const [n]
  | .truth b => .const [bit b]
  | .readX => .x
  | .readY => .y
  | .flag => .flag
  | .localAt i => .load i
  | .bind a b => .save (lowerV a) (lowerV b)
  | .arith op a b => .compute op (lowerV a) (lowerV b)
  | .choose c a b => .test (lowerV c) (lowerV a) (lowerV b)
  | .pair a b => .append (lowerV a) (lowerV b)
  | .make _ false _ b a => .append (.const [0]) (.append (lowerV a) (.const (zeros b.width)))
  | .make _ true a _ b => .append (.const (1 :: zeros a.width)) (lowerV b)
  | .arms a _ v l r => .splitAt a.width (lowerV v) (lowerV l) (lowerV r)
  | .clip _ l h v => .clamp l h (lowerV v)
  | .forget a => lowerV a

def headV (v : Lanes) := v.headD 0

def execV (s : Mem) : Plan → List Lanes → Eval Lanes
  | .const v, _ => .ok v
  | .x, _ => .ok [s.x] [.value .rx s.x]
  | .y, _ => .ok [s.y] [.value .ry s.y]
  | .flag, _ => .ok [bit s.flag] [.value .rb (bit s.flag)]
  | .load i, ρ => .ok (ρ[i]?.getD [])
  | .save v k, ρ => seqV (execV s v ρ) fun x => execV s k (x :: ρ)
  | .compute op a b, ρ => seqV (execV s a ρ) fun x => seqV (execV s b ρ) fun y =>
      computeV op (headV x) (headV y) (fun n => [n])
  | .test c a b, ρ => seqV (execV s c ρ) fun v =>
      if headV v = 1 then execV s a ρ else execV s b ρ
  | .append a b, ρ => seqV (execV s a ρ) fun x => seqV (execV s b ρ) fun y => .ok (x ++ y)
  | .splitAt n a l r, ρ => seqV (execV s a ρ) fun v =>
      match v with
      | [] => .invalid
      | k :: ws =>
        if k = 0 then execV s l (ws.take n :: ρ)
        else if k = 1 then execV s r (ws.drop n :: ρ) else .invalid
  | .clamp lo hi a, ρ => seqV (execV s a ρ) fun x =>
      .ok [if headV x < lo then lo else if hi < headV x then hi else headV x]

end Flow
