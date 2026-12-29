"""Check that lifted scripts stand on their own: lift each document of a local
Virtools corpus, drop what only its bindings use, and compile the rest as a
new document.

The lift retains object identities, file order and editor drawings so a
bound rebuild is byte-identical. Dropping the bindings subjects each graph to
ordinary pulse conflict and prototype checks. Verify the exact retail refusals
separately from portable scripts. With --compare verify physical order, and
with --dispatch also compare the four-frame execution of each script.
With --project replace every document at once, including the tutorial dependencies.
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
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from nmf_unbind import standalone, unbound  # noqa: E402

# Removing native scheduling evidence must not authorize unordered writers.
# Each tuple pins the actual source, both consumers and their shared place.
CONFLICTS = {
    # ringOpen and ringClose both write animTrafoRingpart1.
    'AnimTrafo.nmo': ('Out', 'setPositionAnimTrafoFrame01', 'setPositionAnimTrafoFrame01', 'entity transform'),
    'Levelinit.nmo': ('output', 'sendPartLoaded5', 'sendPartLoaded', 'message queue'),
    'PC_TwoFlames.nmo': ('Out', 'activateScript', 'deactivateScript3', 'script activation'),
    'P_Extra_Life.nmo': ('start', 'scalePExtraLifeSphere', 'setPositionPExtraLifeMf', 'entity transform'),
    'Balls.nmo': ('input', 'physicsCollDetectionBallWoodPiece01', 'physicsCollDetectionBallWoodPiece07', 'speed0_1_2'),
    'Gameplay.nmo': ('Out', 'setCamRotActive', 'binaryMemoryCamRotActive', 'camRotActive2'),
    'Intro.nmo': ('nop', 'linearProgression', 'interpolator', 'Value'),
    'MenuLevel.nmo': ('Out', 'parameterSelector', 'ttSky', 'Selected'),
    'PE_Balloon.nmo': ('True', 'playMusicFinal', 'playMiscUfoAnim', 'sound playback'),
    'Menu.nmo': ('Exit On', 'setActiveRow2', 'getMenuMainShowHide', 'activeRow'),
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


def expected_rejection(name):
    if name in CONFLICTS:
        return "Pulse conflict on '{}': '{}' and '{}' access '{}' without ordering".format(*CONFLICTS[name])


def first_error(result):
    lines = (result.stderr or result.stdout).split('\n')
    line = next((l for l in lines if l.startswith('Error')), lines[0] if lines else '')
    return re.sub(r'\s*\(in [^)]*\)', '', line).strip()


def execution(dispatch, path, text):
    """Join file IDs to owner/script position, child path and physical link index."""
    graph = behavior_graphs.Graphs(text)
    locations = positions(graph)
    trace = subprocess.check_output([*dispatch, path, 'trace'], text=True, timeout=300)
    events = collections.defaultdict(list)
    for line in trace.splitlines():
        if line.startswith('step '):
            _, root, frame, kind, target, result, depth = line.split()
            events[locations[int(root)]].append((frame, kind, locations[int(target)], result, depth))
    stats = dict(re.findall(r'(\w+)=(\d+)', trace))
    if (not events or len(events) != len(graph.scripts) or int(stats['active']) != len(events)
            or int(stats['frames']) != 4 * len(events) or int(stats['unknown'])
            or sum(map(len, events.values())) != int(stats['links']) + int(stats['executions'])):
        raise ValueError(f'{path}: incomplete execution {stats}')
    return dict(events)


# Only these concrete type changes are allowed. Compare every other byte
# of every graph fact, including the path, the value and its writers.
TYPE_EDITS = {
    'Menu.nmo': {('71d80779-402f42f3', '181671e3-1bdc1503'): 88,  # CKBeObject -> CK2dEntity
                 ('54b4422b-730f0f4f', '47884c3f-432c2c20'): 1},  # Time -> float
    'Sound.nmo': {('40194410-3a773f80', '4bf74e5e-45f409ef'): 16,  # CKSound -> CKWaveSound
                  ('362e4df8-17443539', '5b8a05d5-31ea28d4'): 2},  # CK3dObject -> CK3dEntity
}


def check_types(path, missing, extra):
    if len(missing) != len(extra):
        return False
    changes = collections.Counter()
    for (place, field, a), (other, key, b) in zip(missing, extra):
        if (place, field) != (other, key):
            return False
        parts = r'guid"([\da-f]{8}-[\da-f]{8})"'
        left, right = re.split(parts, a), re.split(parts, b)
        if left[::2] != right[::2]:
            return False
        changes.update((x, y) for x, y in zip(left[1::2], right[1::2]) if x != y)
    return changes == TYPE_EDITS.get(path.name, {})


def positions(graph):
    result = {}
    for node, where in graph.path.items():
        result[behavior_graphs.number(graph.fields(node)['id'])] = where
        for i, link in enumerate(graph.body(node).get('links') or []):
            result[behavior_graphs.number(graph.fields(link.name)['id'])] = f'{where}.links[{i}]'
    return result


def project_stream(text, docs, paths, side):
    """Join saved events by structural path, each fresh copy by first use."""
    dynamic = {}
    waves = {}

    def identity(index, obj):
        if index == '-1':
            return dynamic.setdefault(obj, len(dynamic))
        return paths[docs[int(index)]][side][int(obj)]

    for line in text.splitlines():
        parts = line.split()
        if not parts:
            continue
        if parts[0] == 'step':
            _, frame, kind, index, obj, result, depth = parts
            yield frame, kind, index, identity(index, obj), result, depth
        elif parts[0] == 'fan_gain':
            # Keep the identity and reuse of each sound through the
            # entire approach, independently of rebuilt object IDs.
            _, engine, frame, index, obj, sound, gain, name = parts
            wave = waves.setdefault(sound, len(waves))
            yield frame, 'fan', engine, index, identity(index, obj), wave, gain, name
        elif parts[0] == 'active':
            _, frame, index, obj, active = parts
            yield frame, 'active', index, identity(index, obj), active
        elif parts[0] == 'failure':
            _, index, obj, frame, _, code, guid = parts
            yield frame, 'failure', index, identity(index, obj), code, guid
        elif parts[0] == 'copy_failure':
            yield parts[1], 'copy_failure', identity('-1', parts[2]), parts[3]
        elif parts[0] not in ('pulse', 'success'):  # already in step
            yield line


def replay_pair(dispatch, root, rebuilt, paths, points, listeners, job):
    from itertools import zip_longest
    from document_inventory import paired_samples, run_project
    from document_listeners import check_listener_steps
    from document_replay import FANS, LOW_MEMORY, TRIAL, reloads
    mode, replay, docs = job
    label = f'{mode} ({replay.title if replay else docs[0].name})'
    level = {'physics-3': 'Level_03', 'physics-8': 'Level_08', 'finale': 'Level_12'}.get(mode)
    positions = points[level] if level else points['default']
    frames = replay.frames if replay else (16 if mode == 'hosted' else 1600 if mode == 'boot' else 2300)
    count = 0
    keys = collections.Counter()
    saved = None
    for action in (replay, *reloads(replay)):
        if saved is not None:
            mode = 'menu'
            frames += action.frames
        unresolved = 5 if action in (TRIAL, LOW_MEMORY) else 0
        runs = [run_project(dispatch, root, files, 'portable-' + mode, docs, positions, action, saved, portable=True)
                for files in ({p: p for p in docs}, rebuilt)]
        for side, (result, _) in zip(('original', 'standalone'), runs):
            expected = action.frames if action else frames
            if (result.returncode or f'missing=0 unresolved={unresolved}\n' not in result.stdout
                    or f'frames={expected} executions=' not in result.stdout):
                raise ValueError(f'{label} {side} status {result.returncode}: '
                                 f'{result.stderr[-500:]} {result.stdout[-250:]}')
            if action == FANS:
                # Nine successful On/Off pairs and 3,233 intervening ticks.
                samples = len(paired_samples(result.stdout, 'fan_gain'))
                if samples != 3251:
                    raise ValueError(f'portable fan gain samples: expected 3251, found {samples}')
        # Only the original stream has the saved IDs. The structural join
        # below requires every corresponding rebuilt event in identical order.
        gameplay = root / '3D Entities/Gameplay.nmo'
        if gameplay in docs:
            keys.update(check_listener_steps(runs[0][0].stdout, docs.index(gameplay), listeners))
        if runs[0][1] != runs[1][1]:
            raise ValueError(f'{label}: player database differs')
        saved = (runs[0][1],)
        streams = [project_stream(r.stdout, docs, paths, i) for i, (r, _) in enumerate(runs)]
        for i, (a, b) in enumerate(zip_longest(*streams)):
            if a != b:
                raise ValueError(f'{label} event {i}: {a} != {b}')
        steps = runs[0][0].stdout.count('\nstep ')
        if not steps:
            raise ValueError(f'{label}: empty event stream')
        count += steps
    return label, frames, count, keys


def project(dispatch, root, rebuilt, paths, points, listeners, workers):
    from concurrent.futures import ProcessPoolExecutor
    from functools import partial
    from document_inventory import hosted_documents
    from document_replay import CLOUDS, EXTENDED, GAMEPLAY, HOST_CASES, PROJECT_CASES, SETTINGS
    entities = root / '3D Entities'
    docs = [root / 'base.cmo'] + sorted(p for p in rebuilt if entities in p.parents)
    points['default'] = dict(points['Level_02'])
    points['default'].update((k, v) for k, v in points['Tutorial'].items() if k.startswith('Tut_'))
    jobs = [('boot', None, docs)] + [(f'level-{n}', None, docs) for n in range(1, 14)]
    jobs.extend(('hosted', None, group) for group in hosted_documents(entities, paths))
    for suite in ({'menu': (SETTINGS, CLOUDS), 'gameplay': GAMEPLAY}, EXTENDED, HOST_CASES, PROJECT_CASES):
        jobs.extend((mode, case, docs) for mode, cases in suite.items() for case in cases)
    if not listeners:
        raise ValueError('missing Gameplay listener routes')
    run = partial(replay_pair, dispatch, root, rebuilt, paths, points, listeners)
    with ProcessPoolExecutor(max_workers=workers) as pool:
        total = 0
        keys = collections.Counter()
        for label, frames, count, observed in pool.map(run, jobs):
            keys.update(observed)
            total += frames
            print(f'{label}: {count} execution and link events, activations, messages and player data matched')
        for route in listeners:
            presses, rearms = keys[route.release - 1], keys[route.rearm]
            if not presses or not rearms:
                raise ValueError(f'link {route.release}: no observed shutdown or rearm')
            print(f'link {route.release}: {presses} same-frame stops, {rearms} rearms via {route.rearm}')
        print(f'{total} paired frames matched')


def check(cli, path, compare, dispatch, retail, root, project_dir, paths, points, listeners):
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
        scripts = re.search(r'^script ', text, re.M)
        if not scripts and re.search(r'^object .*: Behavior ', text, re.M):
            return 'records only', ''
        if retail and path.name in CONFLICTS:
            # Plain deletion still fails. Never grant an exemption to an
            # unbound graph or retry with an unchecked native binding.
            source.write_text(unbound(text), encoding='utf-8')
            result = run('compile', '--new', source, '-o', built)
            detail = first_error(result)
            if (result.returncode != 2 or built.exists() or not detail.startswith('Error: E_FLOW_STATIC ')
                    or re.sub(r'^Error: E_FLOW_STATIC \d+:\d+: ', '', detail) != expected_rejection(path.name)):
                return 'wrong rejection', detail
        isolated = work / 'portable'
        isolated.mkdir()
        source = isolated / 'only.nmf'
        built = isolated / 'only.nmo'
        free = standalone(text)
        if re.search(r'^(?:    (?:script_bindings|object_order|layout|records|id_ranges|empty_drawings|editor):| *@\[persist:| +order )', free, re.M):
            return 'native tables retained', ''
        source.write_text(free, encoding='utf-8')
        result = run('compile', '--new', source, '-o', built)
        if result.returncode:
            return 'compile', first_error(result)
        if not scripts:
            if built.read_bytes() != path.read_bytes():
                return 'data document', 'standalone bytes differ'
            if project_dir:
                target = project_dir / path.relative_to(root)
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(built.read_bytes())
                if path.stem in ('Tutorial', 'Level_02', 'Level_03', 'Level_08', 'Level_12'):
                    from document_replay import level_positions
                    points[path.stem] = level_positions(free)
            return 'no scripts', ''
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
        changes = behavior_graphs.compare(*views)
        if retail and path.name in TYPE_EDITS:
            if not check_types(path, *changes):
                return 'unexpected types or topology', behavior_graphs.kinds(*changes)
        elif any(changes):
            return 'structure', behavior_graphs.kinds(*changes)
        if dispatch and execution(dispatch, path, views[0]) != execution(dispatch, built, views[1]):
            return 'execution', 'script event traces differ'
        if project_dir:
            graphs = [behavior_graphs.Graphs(v) for v in views]
            before, after = [{where: g.fields(name)['name'] for where, name in g.scripts} for g in graphs]
            if before != after:
                return 'public names', 'host lookup differs'
            if path == root / '3D Entities/Gameplay.nmo':
                from document_listeners import listener_routes
                listeners.extend(listener_routes(graphs[0]))
            paths[path] = [positions(g) for g in graphs]
            target = project_dir / path.relative_to(root)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(built.read_bytes())
        return 'ok', free.count(' dispatch ')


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
                      help='require the exact unbound conflict diagnostics in the retail corpus')
    args.add_argument('--dispatch', type=Path, help='compare script execution after structural checks')
    args.add_argument('--project', action='store_true', help='compare full project runs with all replacements')
    opts = args.parse_args()
    if opts.project and not (opts.retail and opts.dispatch):
        args.error('--project requires --retail and --dispatch')
    dispatch = [opts.dispatch.resolve(), opts.data_dir.resolve()] if opts.dispatch else None
    if dispatch:
        opts.compare = True
    root = opts.root.resolve()
    paths = sorted(p for p in root.rglob('*') if p.is_file() and p.suffix.lower() in ('.cmo', '.nmo'))
    if not paths:
        args.error('no documents found')
    cli = [opts.cli.resolve(), '--data-dir', opts.data_dir.resolve(), '--library', opts.library.resolve()]
    locations, points, listeners = {}, {}, []
    with tempfile.TemporaryDirectory(prefix='nmf-standalone-project-') as tmp:
        directory = Path(tmp) if opts.project else None
        with ThreadPoolExecutor(max_workers=opts.jobs) as pool:
            results = list(pool.map(lambda p: check(cli, p, opts.compare, dispatch, opts.retail,
                                                    root, directory, locations, points, listeners), paths))
        failures, passed, without, rejected = [], 0, 0, set()
        for path, (stage, why) in zip(paths, results):
            if stage == 'no scripts':
                without += 1
            elif stage == 'ok':
                passed += 1
                if opts.retail and path.name in CONFLICTS:
                    rejected.add(path.name)
            else:
                failures.append(f'{path.relative_to(root)}: {stage}: {why}')
            print(f'{path.relative_to(root)}: {stage}' + (f', {why} queues' if stage == 'ok' and opts.compare else ''))
        print(f'{passed} portable, {len(rejected)} unordered negative tests, {without} without scripts')
        if opts.retail and (rejected != CONFLICTS.keys() or passed != 27 or without != 25):
            failures.append(f'incomplete retail coverage, missing {sorted(CONFLICTS.keys() - rejected)}')
        if failures:
            raise SystemExit('\n'.join(failures))
        if opts.project:
            rebuilt = {p: directory / p.relative_to(root) for p in paths}
            project(dispatch, root, rebuilt, locations, points, listeners, opts.jobs)


if __name__ == '__main__':
    main()
