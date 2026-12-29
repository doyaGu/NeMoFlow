"""Recheck retail Key Event schedules with Lean and live libnmo project runs."""
import argparse
from collections import defaultdict, deque
from itertools import groupby, zip_longest
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

from behavior_graphs import Graphs, number
from document_inventory import run_project
from document_listeners import check_listener_steps, listener_routes
from document_replay import CAMERA_AFTER, HELD_RETURN, POINTER_RETURN, INITIAL_RELEASES, level_positions
from kernel_decode import require
from test_kernel import PROOF, audit


def array(items):
    return '[' + ','.join(map(str, items)) + ']'


def bit(b):
    return 'true' if b else 'false'


def samples(case, code):
    """Same held-key and single-frame inputs given to the player, independent of BB results."""
    actions = dict(case.inputs)
    require(len(actions) == len(case.inputs), 'overlapping host inputs')
    held = False
    for frame in range(1, case.frames + 1):
        action = actions.get(frame)
        if action in (f'down {code}', f'up {code}'):
            held = action == f'down {code}'
        yield held or action == code
        if action == code:
            held = False


class Scope:
    def __init__(self, graph, route, code, outer=False):
        self.route = None if outer else route
        self.nested = {}
        names = {number(fields['id']): name for name, (_, fields) in graph.objects.items()}

        def oid(name):
            return number(graph.fields(name)['id'])

        def ports(name, lane):
            return [oid(r.name) for r in graph.body(name).get(lane, [])]

        def edge(index):
            c = graph.fields(names[index])['connection']
            return (index, oid(c['from'].name), oid(c['to'].name),
                    number(c['initial_delay']), number(c['current_delay']))

        key = names[route.node]
        scope, = (n for n in graph.path if route.node in ports(n, 'nodes'))
        if outer:
            scope, = (n for n in graph.path if oid(scope) in ports(n, 'nodes'))
        self.graph = oid(scope)
        children = sorted((r.name for r in graph.body(scope)['nodes']),
                          key=lambda n: int(graph.path[n].rsplit('/', 1)[1]))
        priorities = [(oid(n), number(graph.body(n).get('priority'))) for n in children]
        require(all(not number(graph.body(n)['flags']) & 1 for n in children), 'active at load')
        require(all(not number(graph.fields(p.name)['flags']) & 0x40000000
                    for n in children + [scope] for lane in ('inputs', 'outputs')
                    for p in graph.body(n).get(lane, [])), 'pending pulse at load')
        inputs = [(p, oid(n)) for n in children for p in ports(n, 'inputs')]
        self.outputs = {oid(n): ports(n, 'outputs') for n in children}
        edges = [edge(i) for i in ports(scope, 'links')]
        self.sources = {i: src for i, src, *_ in edges}
        entries = ports(scope, 'inputs')
        self.incoming = {i: dst for i, n in names.items() if 'connection' in graph.fields(n)
                         and (dst := edge(i)[2]) in entries}
        self.entries = entries
        self.exits = ports(scope, "outputs")
        self.objects = set(self.outputs) | set(self.sources) | self.incoming.keys() | {self.graph}

        on, off = ports(key, 'inputs')
        pressed, released = ports(key, 'outputs')
        path = route.shutdown if len(route.shutdown) == 1 else (route.release - 1, *route.shutdown)

        def links(edges):
            return array('⟨%d,%d,%d,%d,%d⟩' % e for e in edges)

        parent, = (n for n in graph.path if self.graph in ports(n, 'nodes'))
        self.boundary = (f"⟨{self.graph},{ports(scope, 'outputs')},{entries},{ports(parent, 'nodes')},"
                         f"{links(map(edge, ports(parent, 'links')))}⟩")

        # Resolve the whole handoff, including the second Key Event and
        # the independent Esc watcher. Camera bindings come from the profile.
        self.codes = {}
        keys = []
        for n in children:
            body = graph.body(n)
            if str(body.get('prototype')) != 'guid"1af2274b-6b8c1524"':
                continue
            state, = body['pouts']
            require(str(graph.fields(state.name)['parameter']['value']) == 'false'
                    and state.name not in graph.writers and state.name not in graph.results,
                    f'non-private key latch {n}')
            pin, = body['pins']
            seen = set()
            source = pin.name
            while 'parameter' not in graph.fields(source):
                require(source not in seen, f'cyclic key binding {source}')
                seen.add(source)
                fields = graph.fields(source)
                source = (fields.get('shared') or fields['direct'])['source'].name
            value = number(graph.fields(source)['parameter']['value'])
            binding = {'camLeft': 203, 'camRight': 205, 'camRotation': 42, 'camUp': 57}.get(source, value)
            self.codes[oid(n)] = binding
            a, b = ports(n, 'inputs')
            x, y = ports(n, 'outputs')
            keys.append(f'({oid(n)},⟨{binding},{a},{b},{x},{y}⟩)')
        if outer:
            self.term = (f'{{g{route.release} with children := {priorities}, inputs := {inputs}, '
                         f'edges := {links(edges)}, keys := {array(keys)}}}')
            return
        require(self.codes[route.node] == code, f'wrong key for {route.node}')
        self.term = (f'⟨⟨{route.node},{route.release},{pressed},{off},{links(map(edge, path))}⟩,'
                     f'{on},{released},{priorities},{inputs},{links(edges)},{array(keys)}⟩')

    def visits(self, steps, down, readings, dispatch, probes):
        def render(call):
            obj, rc, fired = call
            if obj in self.codes or obj in self.nested:
                return '⟨false,[]⟩'  # no key gets an oracle
            # Supply only opaque sibling effects in declared output order.
            ports = [io for io in self.outputs[obj] if io in fired]
            return f'⟨{bit(rc)},{ports}⟩'

        pins, calls, expected = [], [], []
        started = None
        ends = [frame for frame, kind, obj, _ in steps if obj == self.graph and kind == 3]
        following = iter(ends[1:] + [None])
        for pos, (frame, kind, obj, rc) in enumerate(steps):
            if obj not in self.objects:
                continue
            require(1 <= frame <= len(down), f'invalid frame {frame}')
            if obj not in self.incoming:
                if started is None:
                    started = frame
                require(started == frame, f'graph {self.graph} crossed frames {started} and {frame}')
            if calls and kind in (4, 5) and obj in self.sources:
                calls[-1][2].add(self.sources[obj])
            if obj in self.incoming:
                if kind in (4, 6):
                    pins.append(self.incoming[obj])
            elif obj == self.graph:
                require(kind == 3 and rc == 0, f'incomplete graph {obj} at {frame}')
                # Parent fanout is emitted immediately after the graph returns.
                # Do not infer it from a later poll or a subsequent Off.
                returned = False
                if self.route and len(self.route.shutdown) == 2:
                    for j in range(pos + 1, len(steps)):
                        at, event, edge, _ = steps[j]
                        if at != frame or event not in (4, 5):
                            break
                        if event == 4 and edge == self.route.shutdown[0]:
                            returned = True
                end = next(following) != frame
                term = (f'⟨{down[frame-1]},{pins},{array(map(render, calls))},{array(expected)},'
                        f'{bit(returned)},{bit(end)}⟩')
                if not self.route:
                    inner = array(self.nested[n].popleft() for n, _, _ in calls if n in self.nested)
                    term = f'⟨{term},{inner}⟩'
                rows = []
                for stream in dispatch:
                    require(stream, f'missing VM entry {self.graph} at {frame}')
                    at, marks = stream.popleft()
                    require(at == frame, f'VM frame mismatch {self.graph} at {frame}')
                    rows.append(array(marks))
                evidence = []
                for n, _, _ in calls:
                    if n in self.codes:
                        require(probes, f'missing key instruction {frame} {n}')
                        at, node, record, _ = probes.popleft()
                        require((at, node) == (frame, n), f'wrong VM instruction {frame} {n}')
                        evidence.append(record)
                yield term, f'({rows[0]},{rows[1]})', array(evidence)
                pins, calls, expected = [], [], []
                started = None
            elif kind == 3:
                require(rc in (0, 1), f'unexpected result {obj} at {frame}')
                expected.append(f'.run {obj} {bit(rc)}')
                if obj in self.codes:
                    require(readings[obj], f'missing key sample {frame} {obj}')
                    at, result, code, pressed, held, active, mask = readings[obj].popleft()
                    require((at, result) == (frame, rc) and {pressed, held, active} <= {0, 1},
                            f'invalid key sample {frame} {obj}')
                    expected.append(f'.sample {obj} {code} {bit(pressed)} {bit(held)} {bit(active)} {mask}')
                calls.append((obj, rc, set()))
            elif kind == 5:
                expected.append(f'.queued {obj} {rc}')
            else:
                require(rc == 0, f'bad link result {obj} at {frame}')
                expected.append(('.fire ' if kind == 4 else '.arrive ') + str(obj))
        require(not (pins or calls or expected), f'unfinished visit for {self.graph}')

    def collect(self, steps, case, readings, codes, dispatch):
        down = [[] for _ in range(case.frames)]
        for code in sorted(set(codes)):
            for frame, pressed in enumerate(samples(case, code)):
                if pressed:
                    down[frame].append(code)
        logical_trace, physical_trace, (code, counts) = dispatch
        streams = [logical_trace[self.graph], physical_trace[self.graph]]
        probes = code[self.graph]
        for _, _, _, kind in probes:
            counts[kind] += 1
        logical, physical = ({op for _, row in stream for op, _ in row} for stream in streams)
        require(logical == {1, 2, 3, 4, 5} and 6 not in physical and {5, 7, 9, 10, 11} <= physical,
                f'incomplete VM dispatch or side exit in graph {self.graph}')
        if self.route:
            transitions = [(op, node) for _, row in streams[1] for op, node in row]
            require((9, self.route.node) in transitions and (10, self.route.node) not in transitions,
                    f'wrong physical key handoff {self.route.node}')
        else:
            require(8 in physical, 'no direct jump in camera graph')
        visits = list(self.visits(steps, down, readings, streams, probes))
        require(not probes, f'extra VM instruction for {self.graph}')
        require(not any(streams), f'extra VM entry for {self.graph}')
        require(not any(readings[n] for n in self.codes), f'extra key sample {self.graph}')
        require(visits, f'no visits for {self.graph}')
        self.observed = deque(v for v, _, _ in visits)
        groups = [(len(list(group)), *row) for row, group in groupby(visits)]
        self.probes = array(row for _, _, _, row in groups)
        return array(f'({count},{v})' for count, v, _, _ in groups), array(m for _, _, m, _ in groups)

    def theorem(self, steps, case, readings, dispatch):
        release = self.route.release
        runs, marks = self.collect(steps, case, readings, self.codes.values(), dispatch)
        print(f'{release}: {len(self.observed)} visits')
        return f"""
def g{release} : Graph := {self.term}
def b{release} : Frames.Boundary := {self.boundary}
def v{release} : List (Nat × Visit) := {runs}
theorem checked{release} : ∃ t, (expand v{release}).foldlM (visit g{release}) {{}} = some t :=
  ReplaySound (visit g{release}) {{}} v{release} (by decide +kernel)
#print axioms checked{release}
def marks{release} : List (List VM.Mark × List VM.Mark) := {marks}
theorem code{release} : VM.inspected g{release} v{release} marks{release} {self.probes} = true :=
  by decide +kernel
#print axioms code{release}
theorem vmChecked{release} : VM.aligned b{release}.scope v{release} marks{release} = true ∧
    (marks{release}.all fun row => !row.2.contains (10,g{release}.route.key)) = true ∧
    ∃ t, (expand v{release}).foldlM (visitWith VM.compiled g{release}) {{}} = some t := by
  refine ⟨by decide +kernel, by decide +kernel, ?_⟩
  rw [VMVisit]
  exact checked{release}
#print axioms vmChecked{release}
theorem unreachable{release} (p : Priority) (xs : List Input) :
    {release} ∉ g{release}.keyLinks p xs :=
  NoReleaseLink g{release} (by decide +kernel) p xs
#print axioms unreachable{release}
theorem nested{release} (p : Priority) (held : Bool) (xs : List Signal) (t : Frames.Stage)
    (run : Frames.Run (Frames.connect g{release} b{release}) p (.parent {{held}} false []) xs t) :
    {release} ∉ Frames.links g{release} xs :=
  Frames.NestedUnreachable _ _ (by decide +kernel) p held xs t run
#print axioms nested{release}
theorem vmSafe{release} (p : Priority) (held : Bool) (xs : List Signal) (t : Frames.Stage)
    (run : VM.Execution (Frames.connect g{release} b{release}) p (.parent {{held}} false []) xs t) :
    {release} ∉ Frames.links g{release} xs :=
  VM.Unreachable _ _ (by decide +kernel) p held xs t run
#print axioms vmSafe{release}
def paired{release} := VM.Correspondence g{release} b{release}
  (by decide +kernel) v{release} (by decide +kernel)
#print axioms paired{release}
"""


def camera(graph, routes, scopes, steps, case, readings, dispatch):
    parent = Scope(graph, routes[0], None, outer=True)
    parent.nested = {s.graph: s.observed for s in scopes}
    codes = {code for s in [parent, *scopes] for code in s.codes.values()}
    runs, marks = parent.collect(steps, case, readings, codes, dispatch)
    require(not any(parent.nested.values()), 'orphaned camera visits')
    subs = array(f'⟨{s.graph},g{s.route.release},{s.entries},{s.exits}⟩' for s in scopes)
    print(f'camera: {len(parent.observed)} parent visits')
    return f"""
def camera : Graph := {parent.term}
def children : List Subgraph := {subs}
def batches : List (Nat × Batch) := {runs}
theorem cameraRun : ∃ t, (expand batches).foldlM (batch camera children) {{}} = some t :=
  ReplaySound (batch camera children) {{}} batches (by decide +kernel)
#print axioms cameraRun
def parentMarks : List (List VM.Mark × List VM.Mark) := {marks}
theorem parentCode : VM.inspected camera (batches.map fun (n,b) => (n,b.caller))
    parentMarks {parent.probes} = true := by decide +kernel
#print axioms parentCode
theorem vmCamera : VM.aligned {parent.graph} (batches.map fun (n,b) => (n,b.caller)) parentMarks = true ∧
    ∃ t, (expand batches).foldlM (batchWith VM.compiled camera children) {{}} = some t := by
  refine ⟨by decide +kernel, ?_⟩
  rw [VMBatch]
  exact cameraRun
#print axioms vmCamera
"""


def vm_dispatch(trace, file):
    visits = defaultdict(deque)
    for line in re.findall(rf'^vm (\d+) {file} (\d+) (\d+) (\d+)$', trace, re.M):
        frame, scope, node, kind = map(int, line)
        stream = visits[scope]
        if kind in (1, 2, 7):
            stream.append((frame, []))
        require(stream and stream[-1][0] == frame, f'VM dispatch outside graph {scope} at {frame}')
        stream[-1][1].append((kind, node))
    return visits


def vm_probes(trace, file, counts):
    """Preserve every raw word, including repeated visits and both generation stamps."""
    rows = defaultdict(deque)
    for match in re.finditer(rf'^vm_code (\d+) {file} (\d+) (\d+) (\d+) ([\d ]+)$', trace, re.M):
        frame, graph, node, kind = map(int, match.groups()[:4])
        fields = match[5].split()
        require(len(fields) == 39 and kind in (5, 12, 13), f'invalid key probe {frame} {node}')
        for i in (23, 19):
            fields[i:i+4] = ['⟨' + ','.join(fields[i:i+4]) + '⟩']
        record = f"⟨{node},{kind},{','.join(fields)}⟩"
        rows[graph].append((frame, node, record, kind))
    return rows, counts


def key_samples(trace, file):
    sides = [defaultdict(deque), defaultdict(deque)]
    for line in re.findall(rf'^key_sample ([01]) (\d+) {file} (\d+) (-?\d+) (\d+) (\d+) (\d+) (\d+) (\d+)$',
                           trace, re.M):
        side, frame, node, *sample = map(int, line)
        sides[side][node].append((frame, *sample))
    require(sides[0] and sides[0] == sides[1], 'missing or divergent live key state')
    return sides[0]


def observations(trace, file, routes):
    hits = check_listener_steps(trace, file, routes)
    for route in routes:
        require(hits[route.release - 1] and hits[route.rearm], f'missing handoff {route.release}')
    return [tuple(map(int, event)) for event in re.findall(
        rf'^step (\d+) ([3456]) {file} (\d+) (-?\d+) \d+$', trace, re.M)]


CASES = (('gameplay', CAMERA_AFTER, {2147: 203, 2192: 205}),
         ('tutorial', POINTER_RETURN, {7663: 28, 9481: 16}),
         ('tutorial', HELD_RETURN, {9299: 28, 9980: 28, 10120: 28, 10383: 28}))

HEADER = """import VMProbe
open Flow.Native
set_option maxRecDepth 16000
set_option maxHeartbeats 10000000
"""


# Change only the mathematical input to the checker. No event is injected
# into the live player. Each mutation must contradict the recorded run.
NEGATIVES = """
private def corrupt (word : Bool) : Event → Event
  | .sample n code down held active mask =>
    .sample n code down (if word then !held else held) active (if word then mask else mask + 1)
  | event => event

example : replay g9299 {} (v9299.map fun (n,v) =>
    (n,{v with expected := v.expected.map (corrupt true)})) = false := by decide +kernel
example : replay g2147 {} (v2147.map fun (n,v) =>
    (n,{v with expected := v.expected.map (corrupt false)})) = false := by decide +kernel
example : compressed (batch {camera with edges := camera.edges.filter (fun e => e.id != 2236)}
    children) {} batches = false := by decide +kernel
example : compressed (batch camera children) {}
    (batches.map fun (n,v) => (n, {v with nested := v.nested.take 2})) = false := by decide +kernel
open Flow.Native.Frames
example : compressed (joint g2147) ({}, start (connect g2147 b2147) g2147.priority)
    (v2147.map fun (n,v) => (n, {v with frameEnd := true})) = false := by decide +kernel
example : compressed (joint g2192) ({}, start (connect g2192 b2192) g2192.priority)
    (v2192.map fun (n,v) => (n, {v with returned := false})) = false := by decide +kernel
example : Frames.certified g2147 {b2147 with edges := b2147.edges.filter (fun e => e.id != 2236)} = false := by decide +kernel
example : Frames.certified g2192 {b2192 with edges := b2192.edges.map (fun e => if e.id == 2237 then {e with initial := 1} else e)} =
    false := by decide +kernel
example : replay {g9299 with children := g9299.children.map (fun c => (c.1, 0))}
    {} v9299 = false := by decide +kernel
example : replay {g9299 with edges := g9299.edges.map (fun e =>
    if e.id == 9314 then {e with current := 2} else e)}
    {} v9299 = false := by decide +kernel
example : replay g2147 {} (v2147.map fun (n,v) => (n, {v with down := []})) =
    false := by decide +kernel
example : replay {g2147 with edges := g2147.edges.filter (fun e => e.id != 2148)}
    {} v2147 = false := by decide +kernel
"""


def prove(lean, work, source):
    for module in ('Schedule', 'Listener', 'KeyEvent', 'VM', 'Replay', 'Frames', 'Witness',
                   'NestedReplay', 'VMRun', 'VMWord', 'VMCode', 'VMCache', 'VMProbe', 'Observed'):
        path = work / f'{module}.lean'
        if module == 'Observed':
            path.write_text(source)
        else:
            path.write_bytes((PROOF / path.name).read_bytes())
        result = subprocess.run([lean, '-DwarningAsError=true', '-o', module + '.olean', path.name],
                                cwd=work, env=dict(os.environ, LEAN_PATH=str(work)),
                                stdout=subprocess.PIPE, text=True)
        if result.returncode:
            raise ValueError(f'{module}: {result.stdout[:2000]}')
    names = ('checked', 'unreachable', 'nested', 'paired', 'vmChecked', 'vmSafe', 'code')
    audit(result.stdout, r"'((?:\w+)\d+|cameraRun|vmCamera|parentCode)'",
          {f'{name}{i}' for i in INITIAL_RELEASES for name in names} | {'cameraRun', 'vmCamera', 'parentCode'})


def paired_vm(dispatch, root, mode, docs, points, case):
    # Compare each VM with ordinary execution in C. Match physical
    # counters with tracing disabled to catch observer-induced changes.
    def run(path):
        result, saved = run_project(dispatch, root, {p: p for p in docs}, f'portable-{path}-{mode}',
                                    docs, points, case, portable=True)
        trace = result.stdout
        require(result.returncode == 0 and 'missing=0 unresolved=0\n' in trace
                and f'frames={case.frames} executions=' in trace,
                f'{case.title} {path}: {result.stderr[-500:]} {trace[-250:]}')
        summary = re.findall(rf'^vm_checked {case.frames} (\d+) (\d+) (\d+) (\d+)$', trace, re.M)
        require(len(summary) == 1, f'{path}: missing VM snapshot checks')
        graphs, calls, tails, exits = map(int, summary[0])
        require(graphs and calls and (tails > 0) == (path != 'schedule'), f'{path}: wrong VM mode')
        print(f'{path}: {case.frames} frames, {graphs} graphs, {calls} inline, {tails} tails, {exits} exits')
        return trace, saved, (graphs, calls, tails, exits)

    observed, saved, count = run('schedule')
    physical, data, stats = run('physical')
    optimized, other, untraced = run('optimized')
    require(saved == data == other and stats == untraced and count[0] == stats[0]
            and '\nvm ' not in optimized, f'{case.title}: inconsistent VM runs')
    controls = re.compile(r'^(?:step|active|message) .*$', re.M)
    def events(text):
        return (m[0] for m in controls.finditer(text))

    for logical, fast, plain in zip_longest(events(observed), events(physical), events(optimized)):
        if logical != fast or logical != plain:
            raise ValueError(f'{case.title}: reference drift {logical} / {fast} / {plain}')
    return observed, physical


def main():
    parser = argparse.ArgumentParser()
    for name in ('cli', 'library', 'data-dir', 'root', 'dispatch'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--lean', default='lean')
    args = parser.parse_args()
    version = subprocess.check_output([args.lean, '--version'], text=True)
    require('version 4.19.0,' in version, f'expected Lean 4.19.0, got {version}')
    root = args.root.resolve()
    entities = root / '3D Entities'
    gameplay = entities / 'Gameplay.nmo'
    docs = [root / 'base.cmo'] + sorted(p for p in entities.rglob('*') if p.suffix.lower() in ('.nmo', '.cmo'))
    cli = [args.cli.resolve(), '--data-dir', args.data_dir.resolve(), '--library', args.library.resolve()]
    dispatch = [args.dispatch.resolve(), args.data_dir.resolve()]
    with TemporaryDirectory(prefix='nmf-schedule-') as tmp:
        work = Path(tmp)

        def source(name):
            out = work / 'view.nmf'
            subprocess.run([*cli, 'decompile', '--objects', entities / name, '-o', out], check=True)
            return out.read_text()

        graph = Graphs(source(gameplay.name))
        points = level_positions(source('Level/Level_02.NMO'))
        points.update({k: v for k, v in level_positions(source('Tutorial.nmo')).items() if k.startswith('Tut_')})
        terms = HEADER
        samples_checked = 0
        probes_checked = {5: 0, 12: 0, 13: 0}
        for mode, case, codes in CASES:
            trace, physical = paired_vm(dispatch, root, mode, docs, points, case)
            case.check(trace, docs.index(entities / 'Menu.nmo'))
            routes = listener_routes(graph, codes)
            steps = observations(trace, docs.index(gameplay), routes)
            readings = key_samples(trace, docs.index(gameplay))
            file = docs.index(gameplay)
            markers = vm_dispatch(trace, file), vm_dispatch(physical, file), vm_probes(physical, file, probes_checked)
            before = sum(map(len, readings.values()))
            scopes = [Scope(graph, route, codes[route.release]) for route in routes]
            for scope in scopes:
                terms += scope.theorem(steps, case, readings, markers)
            if case == CAMERA_AFTER:
                terms += camera(graph, routes, scopes, steps, case, readings, markers)
            samples_checked += before - sum(map(len, readings.values()))
        require(all(probes_checked.values()) and sum(probes_checked.values()) == samples_checked,
                f'incomplete key evidence {probes_checked}')
        extracted = array(f'g{i}.route' for i in INITIAL_RELEASES)
        terms += f'example : {extracted} = retail := by decide +kernel\n'
        prove(args.lean, work, terms + NEGATIVES)
        print(f'VM key instructions {probes_checked[5]}, deferred polls {probes_checked[12]}, '
              f'cached polls {probes_checked[13]}')
        print(f'Eight saved routes, nested camera execution and {samples_checked} key samples checked')


if __name__ == '__main__':
    main()
