import Kernel

namespace Flow

/- Names are resolved declaration identities. Products group fields in order.
   Binary sums model two constructors, including empty and nested payloads.
   An instantiation maps every rigid variable of a scheme simultaneously. -/
inductive Ty where
  | param (i : Nat)
  | int | boolean | unit
  | bounded (id : Nat) (lo hi : Int32)
  | pair (a b : Ty)
  | variant (id : Nat) (a b : Ty)
  deriving DecidableEq, Repr

abbrev Subst := Nat → Ty

def Ty.sub (σ : Subst) : Ty → Ty
  | .param i => σ i
  | .pair a b => .pair (a.sub σ) (b.sub σ)
  | .variant n a b => .variant n (a.sub σ) (b.sub σ)
  | t => t

theorem ComposeTypes (t : Ty) (σ τ : Subst) :
    (t.sub σ).sub τ = t.sub (fun i => (σ i).sub τ) := by
  induction t <;> simp_all [Ty.sub]

def Ty.closed : Ty → Bool
  | .param _ => false
  | .bounded _ l h => decide (l ≤ h)
  | .pair a b | .variant _ a b => a.closed && b.closed
  | _ => true

def Ty.slot : Ty → Bool
  | .int | .boolean => true
  | _ => false

inductive Need where | capture | addable | ordered | equatable | slot
  deriving DecidableEq, Repr

-- In the synchronous domain only int supports arithmetic. An introduction
-- or elimination at a use site cannot manufacture a constraint instance.
def supports (t : Ty) : Need → Bool
  | .capture => t.closed
  | .slot | .equatable => t.slot
  | .ordered | .addable => decide (t = .int)

abbrev Bounds := Nat → List Need
def Satisfies (D : Bounds) (σ : Subst) : Prop :=
  ∀ i, (σ i).closed = true ∧ ∀ k ∈ D i, supports (σ i) k = true

def Numeric (D : Bounds) : Ty → Prop
  | .int => True
  | .param i => .addable ∈ D i
  | _ => False

theorem NumericSpecialization {D σ t} (h : Satisfies D σ) (n : Numeric D t) :
    Ty.sub σ t = .int := by
  cases t <;> simp [Numeric, Ty.sub] at n ⊢
  exact of_decide_eq_true ((h _).2 _ n)

theorem BlockBoundary {D σ i} (h : Satisfies D σ) (slot : Need.slot ∈ D i) :
    σ i = .int ∨ σ i = .boolean := by
  have ok := (h i).2 _ slot
  cases g : σ i <;> simp [g, supports, Ty.slot] at ok ⊢

-- Arguments and let bindings use de Bruijn indices. A call by value
-- elaborates to one strict bind per argument, even for an unused argument.
inductive Expr where
  | unit | word (n : Int32) | truth (b : Bool)
  | readX | readY | flag
  | localAt (index : Nat)
  | bind (arg body : Expr)
  | arith (op : Op) (a b : Expr)
  | choose (condition yes no : Expr)
  | pair (a b : Expr)
  | make (symbol : Nat) (right : Bool) (a b : Ty) (field : Expr)
  | arms (a b : Ty) (subject left right : Expr)
  | literal (symbol : Nat) (lo hi n : Int32)
  | clip (symbol : Nat) (lo hi : Int32) (e : Expr)
  | forget (e : Expr)
  deriving DecidableEq, Repr

def Expr.specialize (σ : Subst) : Expr → Expr
  | .bind a b => .bind (a.specialize σ) (b.specialize σ)
  | .arith op a b => .arith op (a.specialize σ) (b.specialize σ)
  | .choose c a b => .choose (c.specialize σ) (a.specialize σ) (b.specialize σ)
  | .pair a b => .pair (a.specialize σ) (b.specialize σ)
  | .make i k a b v => .make i k (a.sub σ) (b.sub σ) (v.specialize σ)
  | .arms a b v l r => .arms (a.sub σ) (b.sub σ) (v.specialize σ) (l.specialize σ) (r.specialize σ)
  | .clip i l h e => .clip i l h (e.specialize σ)
  | .forget e => .forget (e.specialize σ)
  | x => x

theorem ComposeSpecializations (e : Expr) (σ τ : Subst) :
    (e.specialize σ).specialize τ = e.specialize (fun i => (σ i).sub τ) := by
  induction e <;> simp_all [Expr.specialize, ComposeTypes]

inductive Typed (D : Bounds) : List Ty → Expr → Ty → Prop where
  | unit : Typed D Γ .unit .unit
  | word : Typed D Γ (.word n) .int
  | truth : Typed D Γ (.truth b) .boolean
  | readX : Typed D Γ .readX .int
  | readY : Typed D Γ .readY .int
  | flag : Typed D Γ .flag .boolean
  | var : Γ[i]? = some t → Typed D Γ (.localAt i) t
  | bind : Typed D Γ x a → Typed D (a :: Γ) y b → Typed D Γ (.bind x y) b
  | arith : Numeric D a → Typed D Γ x a → Typed D Γ y a → Typed D Γ (.arith op x y) a
  | choose : Typed D Γ c .boolean → Typed D Γ x a → Typed D Γ y a →
      Typed D Γ (.choose c x y) a
  | pair : Typed D Γ x a → Typed D Γ y b → Typed D Γ (.pair x y) (.pair a b)
  | left : Typed D Γ x a → Typed D Γ (.make symbol false a b x) (.variant symbol a b)
  | right : Typed D Γ y b → Typed D Γ (.make symbol true a b y) (.variant symbol a b)
  | arms : Typed D Γ x (.variant symbol a b) → Typed D (a :: Γ) l c → Typed D (b :: Γ) r c →
      Typed D Γ (.arms a b x l r) c
  | intro : lo ≤ n → n ≤ hi → Typed D Γ (.literal symbol lo hi n) (.bounded symbol lo hi)
  | clip : lo ≤ hi → Typed D Γ x .int → Typed D Γ (.clip symbol lo hi x) (.bounded symbol lo hi)
  | forget : Typed D Γ x (.bounded symbol lo hi) → Typed D Γ (.forget x) .int

abbrev Ground : Bounds := fun _ => []

theorem Specialization {D σ Γ e t} (ok : Satisfies D σ) (typed : Typed D Γ e t) :
    Typed Ground (Γ.map (Ty.sub σ)) (e.specialize σ) (t.sub σ) := by
  induction typed <;> simp only [Expr.specialize, Ty.sub, List.map_cons]
  case var h => exact .var (by simp [h])
  case arith n _ _ l r =>
    have eq := NumericSpecialization ok n
    rw [eq] at l r ⊢
    exact .arith (by trivial) l r
  all_goals constructor <;> assumption

-- Overload selection is a function only of nominal evidence. Range checks
-- can reject the winning binding, never remove a competing candidate.
structure Candidate where
  key : Nat
  input : Ty
  output : Ty
  deriving DecidableEq, Repr

def compatible (src dst : Ty) : Bool :=
  decide (src = dst) || match src, dst with
  | .int, .bounded .. | .bounded .., .int => true
  | _, _ => false

def selectBinding (cs : List Candidate) (actual : Ty) (want : Option Ty) : Option Candidate :=
  match (cs.filter fun c => compatible actual c.input &&
    (want.all fun t => compatible c.output t)).eraseDups with
  | [c] => some c
  | _ => none

def discharge (cs : List Candidate) (a : Ty) (w : Option Ty) (proof : Candidate → Bool) :=
  (selectBinding cs a w).filter proof

theorem BindingMonotone {cs a w p q c}
    (more : ∀ x, p x = true → q x = true)
    (h : discharge cs a w p = some c) : discharge cs a w q = some c := by
  unfold discharge at *
  cases he : selectBinding cs a w with
  | none => simp [he, Option.filter] at h
  | some v =>
    by_cases hv : p v = true
    · simp [he, Option.filter, hv] at h
      subst c
      simp [Option.filter, more v hv]
    · simp [he, Option.filter, hv] at h

end Flow
