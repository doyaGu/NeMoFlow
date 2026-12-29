import VM

/- A trace checker for one complete Key Event subgraph, from first entry.
   Child order is the loader's order. Inputs are latched by parent links.
   Opaque siblings supply their return bit and emitted ports, never the next
   child, fan-out order, enqueue/arrival decisions or watched key outputs. -/
namespace Flow.Native

structure KeyPorts where
  code : Nat
  start : Nat
  stop : Nat
  pressed : Nat
  released : Nat

structure Graph where
  route : Route
  onIO : Nat
  releaseIO : Nat
  children : List (Nat × Int)
  inputs : List (Nat × Nat)  -- destination IO → child
  edges : List Edge
  keys : List (Nat × KeyPorts)

-- Project the key's signals through the actual saved output connections.
-- No other source may share the released link's identity.
def Graph.links (g : Graph) (io : Nat) : List Nat :=
  (g.edges.filter fun e => e.src == io).map Edge.id

def Graph.keyLinks (g : Graph) (p : Priority) (xs : List Input) : List Nat :=
  (signals p g.route {} xs).flatMap fun
    | .silent => []
    | .pressed => g.links g.route.pressedIO
    | .released => g.links g.releaseIO

def Graph.portsMatch (g : Graph) : Bool :=
  decide (g.inputs.lookup g.onIO = some g.route.key) &&
  decide (g.inputs.lookup g.route.offIO = some g.route.key) &&
  g.onIO != g.route.offIO &&
  (g.edges.map Edge.id).count g.route.release == 1 &&
  (g.links g.releaseIO).contains g.route.release &&
  match g.route.path with
  | [e] => decide (e ∈ g.edges)
  | [a,_,b] => decide (a ∈ g.edges ∧ b ∈ g.edges)
  | _ => false

def Graph.wired (g : Graph) : Bool :=
  g.portsMatch && decide (g.route ∈ retail) && decide (g.route.release ∉ g.links g.route.pressedIO)

theorem NoReleaseLink (g : Graph) (wired : g.wired = true) (p : Priority)
    (xs : List Input) : g.route.release ∉ g.keyLinks p xs := by
  simp only [Graph.wired, Bool.and_eq_true, decide_eq_true_eq] at wired
  obtain ⟨⟨_,member⟩,other⟩ := wired
  intro hit
  obtain ⟨sig,seen,sent⟩ := List.mem_flatMap.mp hit
  cases sig with
  | silent => contradiction
  | pressed => exact other sent
  | released => exact RetailUnreachable _ member p xs seen

inductive Event where
  | run (node : Nat) (again : Bool)
  | sample (node code : Nat) (down held active : Bool) (mask : Nat)
  | fire (id : Nat)
  | queued (id delay : Nat)
  | arrive (id : Nat)
  deriving DecidableEq, Repr

structure Machine where
  active : List Nat := []
  pins : List Nat := []
  held : List Nat := []
  waiting : List Timer := []
  spent : List Nat := []
  stack : List Nat := []
  events : List Event := []
  deriving DecidableEq, Repr

def Graph.priority (g : Graph) (n : Nat) : Int := (g.children.lookup n).getD 0

def deliverWith (d : Dispatch) (g : Graph) (s : Machine) (e : Edge) (now : Bool) : Machine :=
  match g.inputs.lookup e.dst with
  | none => s  -- graph output
  | some n =>
    {s with active := latch n s.active, pins := latch e.dst s.pins,
            stack := if now then d.enqueue g.priority n s.stack else s.stack}

def fireEdgeWith (d : Dispatch) (g : Graph) (s : Machine) (e : Edge) : Machine :=
  if e.initial == 0 then
    deliverWith d g {s with events := s.events ++ [.fire e.id]} e true
  else if s.waiting.any (fun t => t.edge.id == e.id) then s
  else
    let count := if e.id ∈ s.spent then 0 else e.current
    {s with waiting := arm {e with current := count} s.waiting,
            events := s.events ++ [.queued e.id e.initial]}

def fanoutWith (d : Dispatch) (g : Graph) (ports : List Nat) (s : Machine) : Machine :=
  (g.edges.filter fun e => ports.contains e.src).foldl (fireEdgeWith d g) s

def enterWith (d : Dispatch) (g : Graph) (s : Machine) (ports : List Nat) : Machine :=
  let t := fanoutWith d g ports s
  {t with stack := d.ready (g.children.map Prod.fst) t.active}

def finishWith (d : Dispatch) (g : Graph) (s : Machine) : Machine :=
  let (pending, due) := d.expire s.waiting
  due.foldl (fun t e => deliverWith d g
    {t with spent := latch e.id t.spent, events := t.events ++ [.arrive e.id]} e false)
    {s with waiting := pending}

structure Call where
  again : Bool
  ports : List Nat
  deriving Repr

def executeChildWith (d : Dispatch) (g : Graph) (down : List Nat) (s : Machine) (input : Call)
    (graphCall := false) : Option Machine := do
  let n :: rest := s.stack | none
  let pins := s.pins.filter fun io => g.inputs.lookup io != some n
  let (again, ports, held, remaining, samples) :=
    match g.keys.lookup n with
    | some io =>
      let k : Key := ⟨true,s.held.contains n,s.pins.contains io.start,s.pins.contains io.stop⟩
      let pressed := down.contains io.code
      let (next, signal) := d.sample k pressed
      let sent := match signal with
        | .silent => []
        | .pressed => [io.pressed]
        | .released => [io.released]
      let sample := Event.sample n io.code pressed next.held next.active (next.mask signal)
      (next.active, sent, if next.held then latch n s.held else s.held.erase n,
        if next.start then latch io.start pins else pins, [sample])
    | none => (input.again, input.ports, s.held, pins, [])
  let t : Machine :=
    {s with stack := rest, held, pins := remaining,
            active := if again then s.active else s.active.erase n,
            events := s.events ++ [.run n (again && !graphCall)] ++ samples}
  -- Child output order precedes per-port link order (eng_find_next).
  return ports.foldl (fun acc io => fanoutWith d g [io] acc) t

structure Visit where
  down : List Nat
  inputs : List Nat
  calls : List Call
  expected : List Event
  returned : Bool
  frameEnd : Bool
  deriving Repr

def visitWith (d : Dispatch) (g : Graph) (s : Machine) (v : Visit) : Option Machine := do
  let t ← v.calls.foldlM (fun s a => executeChildWith d g v.down s a) (enterWith d g s v.inputs)
  guard t.stack.isEmpty
  let endState := finishWith d g t
  guard (decide (endState.events = v.expected))
  return {endState with events := []}

-- Fold identical consecutive observations only after proving a fixed point.
def compressed {α β : Type} [DecidableEq α] (step : α → β → Option α) (s : α) : List (Nat × β) → Bool
  | [] => true
  | (count,v) :: more =>
    match step s v with
    | none => false
    | some t => count > 0 && (count == 1 || decide (step t v = some t)) && compressed step t more

theorem RepeatVisit {α β : Type} (step : α → β → Option α) (s t : α) (v : β)
    (first : step s v = some t) (stable : step t v = some t) (n : Nat) :
    (List.replicate (n+1) v).foldlM step s = some t := by
  induction n with
  | zero => simpa using first
  | succ n ih =>
    rw [List.replicate_succ', List.foldlM_append, ih]
    simpa using stable


def expand {β : Type} (runs : List (Nat × β)) :=
  runs.flatMap fun (n,v) => List.replicate n v

theorem ReplaySound {α β : Type} [DecidableEq α] (step : α → β → Option α) (s : α) (runs : List (Nat × β))
    (ok : compressed step s runs = true) :
    ∃ t, (expand runs).foldlM step s = some t := by
  induction runs generalizing s with
  | nil => exact ⟨s, rfl⟩
  | cons head more ih =>
    rcases head with ⟨n,v⟩
    cases h : step s v with
    | none => simp [compressed, h] at ok
    | some t =>
      simp only [compressed, h, Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq,
                 beq_iff_eq] at ok
      obtain ⟨⟨pos, one | stable⟩, tail⟩ := ok
      · subst n
        simpa [expand, h] using ih t tail
      · cases n with
        | zero => contradiction
        | succ n =>
          unfold expand
          rw [List.flatMap_cons, List.foldlM_append, RepeatVisit step s t v h stable n]
          exact ih t tail

abbrev visit := visitWith ordinary

def replay (g : Graph) := compressed (visit g)

theorem VMVisit : visitWith VM.compiled = visit := by rw [VM.DispatchEq]

-- Two initial pulses latch one child. Its outputs wake both a delayed
-- destination and an immediate one. Arrival cannot run before the next pass.
private def sample : Graph :=
  ⟨⟨99,100,101,102,[]⟩,103,104,[(2,10),(1,0),(3,0)],[(11,1),(12,2),(13,3)],
   [⟨1,10,11,0,0⟩,⟨2,10,11,0,0⟩,⟨3,20,12,0,0⟩,⟨4,20,13,3,1⟩],[]⟩
private def firstPass : Visit :=
  ⟨[],[10],[⟨false,[20]⟩,⟨false,[]⟩],
   [.fire 1,.fire 2,.run 1 false,.fire 3,.queued 4 3,.run 2 false,.arrive 4],false,true⟩

example : replay sample {} [(1,firstPass),(1,⟨[],[],[⟨false,[]⟩],[.run 3 false],false,true⟩)] =
    true := by decide
example : replay sample {} [(2,firstPass)] = false := by decide
example : replay sample {} [(1,{firstPass with expected := firstPass.expected.reverse})] =
    false := by decide

end Flow.Native
