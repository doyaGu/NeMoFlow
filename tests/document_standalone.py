"""Check that lifted scripts stand on their own: lift each document of a local
Virtools corpus, drop what only its bindings use, and compile the rest as a
new document.

The lift keeps `document.script_bindings`, `object_order` and `layout` so a
bound rebuild is byte-identical. Dropping the bindings subjects each graph to
ordinary pulse conflict and prototype checks. Verify the exact retail refusals
separately from portable scripts. With --compare verify physical order, and
with --dispatch also compare the four-frame execution of each script.
"""

import argparse
import collections
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import behavior_graphs  # noqa: E402

# Removing native scheduling evidence must not authorize unordered writers.
# Each tuple pins the actual source, both consumers and their shared place.
CONFLICTS = {
    # ringOpen and ringClose both write animTrafoRingpart1.
    'AnimTrafo.nmo': ('Out', 'setPositionAnimTrafoFrame01', 'setPositionAnimTrafoFrame01', 'entity transform'),
    'Levelinit.nmo': ('output', 'sendPartLoaded5', 'sendPartLoaded', 'message queue'),
    'PC_TwoFlames.nmo': ('Out', 'activateScript', 'deactivateScript3', 'script activation'),
    'P_Extra_Life.nmo': ('start', 'scalePExtraLifeSphere', 'setPositionPExtraLifeMf', 'entity transform'),
    'Balls.nmo': ('input', 'physicsCollDetectionBallWoodPiece01', 'physicsCollDetectionBallWoodPiece07', 'speed0_1'),
    'Gameplay.nmo': ('Out', 'setCamRotActive', 'binaryMemoryCamRotActive', 'camRotActive2'),
    'Intro.nmo': ('nop', 'linearProgression', 'interpolator', 'Value'),
    'Menu.nmo': ('Exit On', 'parameterSelector', 'setActiveRow2', 'Selected'),
    # Off cannot feed EnterRange back into either fork. The array targets
    # remain dynamic, and both hinge paths still use the physics manager.
    'P_Extra_Point.nmo': ('Activated', 'getIngameParameterArray', 'setEnergyArray', 'array storage'),
    'P_Modul_08.nmo': ('Out', 'ifActive2', 'setActive2', 'active'),
    'P_Modul_18.nmo': ('input0', 'setTurnOffPermission', 'ifTurnOnPermission', 'turnOnPermission'),
    'P_Modul_26.nmo': ('Out', 'ifActive', 'setActive2', 'active'),
    'P_Modul_29.nmo': ('True', 'setPhysicsHingePModul29Platte06',
                       'setPhysicsHingePModul29HingeFrame01', 'physics constraints'),
    'Sound.nmo': ('Found', 'getKeyRowBallSound', 'getHitDome', 'HitDome'),
    'base.cmo': ('output', 'getIntroEnd', 'executeScript', 'res'),
}
# TT Sky and TT SpeedOMeter already exceeded the M0 standalone catalog.
FIXED = {'MenuLevel.nmo': '1.Side-Mat', 'PE_Balloon.nmo': 'Minimum Speed'}


def expected_rejection(name):
    if name in CONFLICTS:
        return "Pulse conflict on '{}': '{}' and '{}' access '{}' without ordering".format(*CONFLICTS[name])
    if name in FIXED:
        return f"The block has a fixed number of these slots; with adds no '{FIXED[name]}'"


PARAMETER = re.compile(r'^object ("[^"]*"|[^ :]+): (ParameterIn|ParameterOut|ParameterLocal|ParameterOperation)\b')
WORD = re.compile(r'("(?:[^"\\]|\\.)*"|[A-Za-z_][A-Za-z0-9_.]*)(?!\s*:)(?![A-Za-z0-9_."])')
BOUND = re.compile(r'^    (script_bindings|object_order|layout):')


def roots(text):
    """Top-level declarations, each as its lines."""
    out, current = [], []
    for line in text.split('\n'):
        if line and not line[0].isspace() and not line.startswith('}') and current:
            out.append(current)
            current = []
        current.append(line)
    if current:
        out.append(current)
    return out


def unbound(text):
    """The source without its bindings and the records only they use."""
    declared = roots(text)

    def parameter(r):
        m = PARAMETER.match(r[0])
        return m.group(1).strip('"') if m else None

    def names(r):
        return {w.strip('"') for w in WORD.findall('\n'.join(r[1:]))}

    parameters = {parameter(r): r for r in declared if parameter(r)}
    keep, todo = set(), []
    for r in declared:
        if not parameter(r) and not r[0].startswith(('script', 'document')):
            todo += [w for w in names(r) if w in parameters]
    while todo:
        w = todo.pop()
        if w not in keep:
            keep.add(w)
            todo += [x for x in names(parameters[w]) if x in parameters]
    out = []
    for r in declared:
        n = parameter(r)
        if n and n not in keep:
            continue
        if r[0].startswith('document'):
            kept, skip = [], False
            for line in r:
                if re.match(r'^    [a-z_]+:', line):
                    skip = bool(BOUND.match(line))
                if not skip or line == '}':
                    kept.append(line)
            r = kept
        out += r
    return '\n'.join(out)


def first_error(result):
    lines = (result.stderr or result.stdout).split('\n')
    line = next((l for l in lines if l.startswith('Error')), lines[0] if lines else '')
    return re.sub(r'\s*\(in [^)]*\)', '', line).strip()


def execution(dispatch, path, text):
    """Join file IDs to owner/script position, child path and physical link index."""
    graph = behavior_graphs.Graphs(text)
    positions = {}
    for node, where in graph.path.items():
        positions[behavior_graphs.number(graph.fields(node)['id'])] = where
        for i, link in enumerate(graph.body(node).get('links') or []):
            positions[behavior_graphs.number(graph.fields(link.name)['id'])] = f'{where}.links[{i}]'
    trace = subprocess.check_output([*dispatch, path, 'trace'], text=True, timeout=300)
    events = collections.defaultdict(list)
    for line in trace.splitlines():
        if line.startswith('step '):
            _, root, frame, kind, target, result, depth = line.split()
            events[positions[int(root)]].append((frame, kind, positions[int(target)], result, depth))
    stats = dict(re.findall(r'(\w+)=(\d+)', trace))
    if (not events or len(events) != len(graph.scripts) or int(stats['active']) != len(events)
            or int(stats['frames']) != 4 * len(events) or int(stats['unknown'])
            or sum(map(len, events.values())) != int(stats['links']) + int(stats['executions'])):
        raise ValueError(f'{path}: incomplete execution {stats}')
    return dict(events)


def check(cli, path, compare=False, dispatch=None):
    with tempfile.TemporaryDirectory(prefix='nmf-standalone-') as tmp:
        work = Path(tmp)
        lifted, source, built = work / 'lifted.nmf', work / 'standalone.nmf', work / 'standalone.nmo'
        run = lambda *a: subprocess.run([*cli, *map(str, a)], capture_output=True, text=True,
                                        errors='replace', timeout=600)
        result = run('decompile', '--objects', '--lift', path, '-o', lifted)
        if result.returncode:
            return 'lift', first_error(result)
        text = lifted.read_text(encoding='utf-8')
        # Keep this result independent of the unbound compiler. Recompile
        # in an empty directory with neither the original nor a companion.
        detached = work / 'detached'
        detached.mkdir()
        only = detached / 'only.nmf'
        only.write_text(text, encoding='utf-8')
        bound = detached / 'bound.nmo'
        result = run('compile', '--new', only, '-o', bound)
        if result.returncode:
            return 'bound compile', first_error(result)
        if bound.read_bytes() != path.read_bytes():
            return 'bound bytes', 'first rebuild differs'
        if not re.search(r'^script ', text, re.M):
            if re.search(r'^object .*: Behavior ', text, re.M):
                return 'records only', ''
            return 'no scripts', ''
        source.write_text(unbound(text), encoding='utf-8')
        result = run('compile', '--new', source, '-o', built)
        if result.returncode:
            detail = first_error(result)
            if result.returncode == 2 and 'E_FLOW_STATIC' in detail and not built.exists():
                return 'static rejection', detail
            return 'compile', detail
        result = run('decompile', '--objects', '--lift', built, '-o', work / 'again.nmf')
        if result.returncode:
            return 'relift', first_error(result)
        if not compare:
            return 'ok', ''
        views = []
        for document, view in ((path, work / 'original.nmf'), (built, work / 'built.nmf')):
            result = run('decompile', '--objects', document, '-o', view)
            if result.returncode:
                return 'decompile', first_error(result)
            views.append(view.read_text(encoding='utf-8'))
        differences = behavior_graphs.kinds(*behavior_graphs.compare(*views))
        if dispatch and not differences:
            if execution(dispatch, path, views[0]) != execution(dispatch, built, views[1]):
                return 'execution', 'script event traces differ'
        return 'ok', differences


def main():
    args = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    args.add_argument('--cli', type=Path, required=True, help='nemoflow executable')
    args.add_argument('--data-dir', type=Path, required=True)
    args.add_argument('--library', type=Path, default=Path(__file__).resolve().parent.parent / 'library')
    args.add_argument('--root', type=Path, required=True, help='corpus directory')
    args.add_argument('--jobs', type=int, default=2)
    args.add_argument('--compare', action='store_true',
                      help='also compare behavior graphs with the original')
    args.add_argument('--retail', action='store_true',
                      help='require the exact unbound conflict and fixed-slot diagnostics in the retail corpus')
    args.add_argument('--dispatch', type=Path, help='compare script execution after structural checks')
    opts = args.parse_args()
    dispatch = [opts.dispatch.resolve(), opts.data_dir.resolve()] if opts.dispatch else None
    if dispatch:
        opts.compare = True
    root = opts.root.resolve()
    paths = sorted(p for p in root.rglob('*') if p.is_file() and p.suffix.lower() in ('.cmo', '.nmo'))
    if not paths:
        args.error('no documents found')
    cli = [opts.cli.resolve(), '--data-dir', opts.data_dir.resolve(), '--library', opts.library.resolve()]
    with ThreadPoolExecutor(max_workers=opts.jobs) as pool:
        results = list(pool.map(lambda p: check(cli, p, opts.compare, dispatch), paths))
    failures, passed, without, same = [], 0, 0, 0
    totals, documents = collections.Counter(), collections.Counter()
    expected = set(CONFLICTS) | set(FIXED) if opts.retail else set()
    rejected = collections.Counter()
    for path, (stage, why) in zip(paths, results):
        known = expected_rejection(path.name) if path.name in expected else None
        if stage not in ('lift', 'bound compile', 'bound bytes'):
            ran = dispatch and stage == 'ok' and not why
            print(f'{path.relative_to(root)}: bound bytes identical, unbound {stage}, '
                  f'execution {"matched" if ran else "not run"}')
        if stage == 'no scripts' and not known:
            without += 1
        elif stage == 'ok' and not known:
            passed += 1
            if opts.compare and not why:
                same += 1
            elif opts.compare:
                failures.append(f'{path.relative_to(root)}: structure differs: '
                                f'{sum(why.values())} differences')
                totals.update(why)
                documents.update(why.keys())
        elif (known and stage == 'static rejection'
              and re.sub(r'^Error: E_FLOW_STATIC \d+:\d+: ', '', why) == known):
            expected.remove(path.name)
            rejected['conflict' if path.name in CONFLICTS else 'fixed'] += 1
        else:
            failures.append(f'{path.relative_to(root)}: {stage}: {why}')
    if expected:
        failures.append(f'missing retail rejections: {sorted(expected)}')
    print(f'{passed} portable, {rejected["conflict"]} unordered pulse conflicts, '
          f'{rejected["fixed"]} fixed-slot limitations, {without} without scripts')
    if opts.compare:
        print(f'{same} of {passed} match the original graph and link order')
        for kind, count in totals.most_common():
            print(f'{count:7} in {documents[kind]:2} documents: {kind}')
    if failures:
        raise SystemExit('\n'.join(failures))


if __name__ == '__main__':
    main()
