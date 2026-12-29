import Listener

/- Field-level models of controllers.c:bb_key_event and vm_exec.c:BB_KEY_EVENT.
   A call starts active. State is the truth of the private word. Off returns
   OK before consuming On, reading any bindings or changing that word. -/
namespace Flow.Native

def hostKey (k : Key) (keys : List Bool) : Key × Signal :=
  if k.stop then ({k with stop := false, active := false}, .silent)
  else
    let state := if k.start then false else k.held
    let missing := keys.any (!·)
    if missing && state then (⟨true,false,false,false⟩, .released)
    else if !missing && !state then (⟨true,true,false,false⟩, .pressed)
    else (⟨true,state,false,false⟩, .silent)

theorem HostKeyPoll (k : Key) (keys : List Bool) :
    hostKey k keys = poll k (keys.all id) := by
  have h : keys.any (!·) = !(keys.all id) := by
    induction keys with
    | nil => rfl
    | cons a xs ih => cases a <;> simp [ih]
  rcases k with ⟨a,b,c,d⟩
  unfold hostKey
  rw [h]
  cases b <;> cases c <;> cases d <;> cases keys.all id <;> rfl

-- The VM only specializes a single binding. Idle shortcut requires
-- no pending IO and an already canonical word equal to the new value.
def vmKey (k : Key) (down idle : Bool) : Key × Signal :=
  if !idle && k.stop then ({k with stop := false, active := false}, .silent)
  else
    let prev := if !idle && k.start then false else k.held
    if idle && prev == down then (k, .silent)
    else (⟨true,down,false,false⟩,
      if prev != down then (if down then .pressed else .released) else .silent)

theorem VMKeyPoll (k : Key) (down idle : Bool)
    (eligible : idle = true → k.active = true ∧ k.start = false ∧ k.stop = false) :
    vmKey k down idle = hostKey k [down] := by
  rw [HostKeyPoll]
  rcases k with ⟨a,b,c,d⟩
  cases idle
  · cases b <;> cases c <;> cases d <;> cases down <;> rfl
  · obtain ⟨rfl,rfl,rfl⟩ := eligible rfl
    cases b <;> cases down <;> rfl

def Key.mask (k : Key) (sig : Signal) : Nat :=
  (if k.start then 1 else 0) + (if k.stop then 2 else 0) +
  match sig with
  | .silent => 0
  | .pressed => 4
  | .released => 8

example : hostKey ⟨true,true,true,true⟩ [false] = (⟨false,true,true,false⟩,.silent) := by decide
example : hostKey ⟨true,true,false,false⟩ [true,false] = (⟨true,false,false,false⟩,.released) := by decide
example : vmKey ⟨true,true,false,true⟩ false true ≠ hostKey ⟨true,true,false,true⟩ [false] := by decide

end Flow.Native
