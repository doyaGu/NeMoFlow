import Witness

namespace Flow.Native

-- All nested invocations use the parent sample. The parent supplies
-- neither the child graph's activity bit nor its output ports.
structure Subgraph where
  node : Nat
  graph : Graph
  inputs : List Nat
  outputs : List Nat

structure Tree where
  parent : Machine := {}
  children : List (Nat × Machine) := []
  deriving DecidableEq

structure Batch where
  caller : Visit
  nested : List Visit

def emitted (g : Graph) (events : List Event) (io : Nat) : Bool :=
  events.any fun
    | .fire id | .arrive id => g.edges.any fun e => e.id == id && e.dst == io
    | _ => false

def invoke (g : Graph) (subs : List Subgraph) (keys : List Nat)
    (cursor : Tree × List Visit) (a : Call) : Option (Tree × List Visit) := do
  let (s, more) := cursor
  let n :: _ := s.parent.stack | none
  match subs.find? (fun sub => sub.node == n) with
  | none =>
    let t ← executeChild g keys s.parent a
    return ({s with parent := t}, more)
  | some sub =>
    let v :: tail := more | none
    let inputs := sub.inputs.filter (s.parent.pins.contains ·)
    guard (sub.inputs.all fun io => inputs.contains io == v.inputs.contains io)
    let prev := (s.children.lookup n).getD {}
    let next ← visit sub.graph prev {v with inputs, down := keys}
    let ports := sub.outputs.filter (emitted sub.graph v.expected)
    let activity := !next.active.isEmpty || !next.waiting.isEmpty
    -- eng_check_activity leaves pending work active even when the graph
    -- returns OK. eng_find_next uses emitted IO after that return.
    let caller ← executeChild g keys s.parent ⟨activity,ports⟩ true
    return (⟨caller,(n,next) :: s.children.filter (fun pair => pair.1 != n)⟩,tail)

def batch (g : Graph) (subs : List Subgraph) (s : Tree) (b : Batch) : Option Tree := do
  let v := b.caller
  let first := {s with parent := enter g s.parent v.inputs}
  let (t,rest) ← v.calls.foldlM (invoke g subs v.down) (first,b.nested)
  guard (rest.isEmpty && t.parent.stack.isEmpty)
  let last := finish g t.parent
  guard (decide (last.events = v.expected))
  return {t with parent := {last with events := []}}

end Flow.Native
