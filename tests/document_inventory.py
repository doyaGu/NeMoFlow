"""Audit independent, first-build reconstruction of a local Virtools v8 corpus."""

import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import hashlib
import json
import re
import subprocess
import tempfile

from document_handlers import handler_report, handler_sources, probe_report, trigger_edges
from document_project import project_report, unwired_inputs
from document_replay import (ADVANCE, CLOUDS, DEAD_BACK, DEBUG, DUPLICATE_PROFILE, EARLY_STOP, END_EXIT, EXIT, EXTENDED, FANS,
                             GAME_OVER, GAMEPLAY, HIDDEN_ASSETS, HOST_CASES, INSTALLED, KEY_LINKS, LOW_MEMORY, PAUSED,
                             PROJECT_CASES, PROJECT_WINDOWS, QUIT, REPLAY_CONTROLS, SETTINGS, SLOW, TRIAL,
                             check_controls, check_database, check_links, check_listeners, check_profile, check_windows,
                             initial_database, level_positions, paired_saves, project_pass, reloads)


CLASSES = {
    2: 'ParameterIn', 3: 'ParameterOut', 4: 'ParameterOperation', 6: 'BehaviorLink',
    8: 'Behavior', 9: 'BehaviorIO', 15: 'ObjectAnimation', 18: 'KeyedAnimation',
    21: 'Level', 23: 'Group', 25: 'WaveSound', 27: 'Entity2D', 30: 'Material',
    31: 'Texture', 32: 'Mesh', 33: 'Entity3D', 35: 'TargetCamera', 36: 'CurvePoint',
    37: 'Sprite3D', 39: 'TargetLight', 41: 'Object3D', 43: 'Curve',
    45: 'ParameterLocal', 46: 'Parameter', 52: 'DataArray',
}
DECL = re.compile(r'^object (\w+): (\w+) \{', re.M)
# Exclude quoted names and paths, including escapes, from alpha-renaming.
SYMBOL = re.compile(r'"(?:[^"\\]|\\.)*"|(^object |&)(\w+)', re.M)


def rename(text, path):
    names = {name: f'userObject{i:x}' for i, (name, _) in enumerate(reversed(DECL.findall(text)))}
    if not names or re.search(r'base_sha256|file_id:|records:|chunk:|raw sidecar|^import ', text, re.M):
        raise ValueError(f'{path}: expected standalone declarations')
    if re.search(r'\b(?:values|children): \[[\d, ]+\]', text):
        raise ValueError(f'{path}: embedded serialized fields')
    for token in re.finditer(r'(\w+): bytes"([0-9a-f]*)"', text):
        if token[1] not in ('data', 'name', 'value', 'path', 'text'):
            raise ValueError(f'{path}: unexpected binary field {token[1]}')

    def replacement(match):
        if match[1] is None:
            return match[0]
        return match[1] + names[match[2]]

    return SYMBOL.sub(replacement, text)


COUNTER = Path(__file__).resolve().with_name('document_counter.nmf')


def rename_visibility(lifted):
    """Rename Show/Hide nodes in their owning graph, including binding paths."""
    aliases, stack, lines = {}, [], []
    for line in lifted.splitlines(keepends=True):
        m = re.match(r'^( *)(script|graph|node|flow|link) (\w+)', line)
        if m:
            spaces, kind, name = m.groups()
            depth = len(spaces) // 4
            if kind in ('script', 'graph'):
                stack[depth:] = [name]
            elif kind == 'node' and re.match(r': (Show|Hide)\b', line[m.end():]):
                aliases[(*stack[:depth], name)] = f'visibilityTest{len(aliases)}'
        # Case destinations are indented one level into a switch. Named
        # links may likewise continue on the next line after the equals.
        indent = (len(line) - len(line.lstrip())) // 4
        if re.match(r' *(case |default )', line) or (lines and lines[-1][1].endswith(' =\n')):
            indent -= 1
        lines.append((tuple(stack[:indent]), line))

    token = re.compile(r'"(?:[^"\\]|\\.)*"|instance: &(?:\w+\.)*\w+|\bnode \w+|(?<= -> )\w+(?= -> )|\b\w+(?=\.(?:in|out)\[)')

    def rename_token(match, scope):
        text = match[0]
        if text.startswith('"'):
            return text
        name = re.search(r'\w+$', text)[0]
        key = tuple(text.removeprefix('instance: &').split('.')) if text.startswith('instance: &') else (*scope, name)
        return text[:-len(name)] + aliases.get(key, name)

    changed = ''.join(token.sub(lambda m: rename_token(m, scope), line) for scope, line in lines)
    if any(f'node {name}:' not in changed for name in aliases.values()):
        raise ValueError('visibility nodes not renamed')
    return changed


def handler_routes(typed, lifted, trace, counts):
    # Binding order groups immediate dispatches. The order field maps each
    # member back to its physical position in the source.
    immediate = {int(m[1]) for m in re.finditer(
        r'^object \w+: BehaviorLink \{\s*id: (\d+);[^}]*?connection: \{\s*current_delay: 0,\s*initial_delay: 0,',
        typed, re.M)}
    fired = set(map(int, re.findall(r'^edge (\d+)$', trace, re.M)))
    groups = []
    routes = set()
    for block in re.findall(r'\broutes: \[(\s*\{\s*symbol: &BehaviorLink_.*?)(?=\])', lifted, re.S):
        batch = []
        for record in re.findall(r'\{([^{}]+)\}', block):
            edge = int(re.search(r'\bid: (\d+)', record)[1])
            width = re.search(r'\bwidth: (\d+)', record)
            batch.append((edge, int(width[1]) if width else 1))
        i = 0
        while i < len(batch):
            edge, n = batch[i]
            group = {x for x, _ in batch[i:i+n]}
            if not n or len(group) != n or routes & group:
                raise ValueError('invalid handler route group')
            routes.update(group)
            if edge in immediate:
                if not group <= immediate:
                    raise ValueError('delayed edge in handler')
                groups.append(group)
            i += n
    counts['groups'] = len(groups)
    if len(routes) != counts['routes'] or not immediate <= routes or not fired <= routes:
        raise ValueError(f'handler bindings disagree: {len(groups)} groups, {len(routes)} routes, '
                         f'source {counts["routes"]}, missing {immediate-routes}, extra {fired-routes}')
    return groups, routes, fired


def hits(groups, fired):
    return sum(bool(group & fired) for group in groups)


def check_project_syntax(path, scripts):
    # Byte equality alone would also pass if the printer silently retried
    # the whole document with explicit native slots.
    if re.search(r'^ *node \w+: prototype<', scripts, re.M):
        raise ValueError(f'{path}: unnamed native prototype in project scripts')
    examples = {
        'MenuLevel.nmo': ('Op(O."Get Object By Name"("AllLevel"))',),
        'Menu.nmo': (
            'Op(activeRow + 1) as activeRowOutput2 writes activeRow;',
            'Identity(0) writes activeRow;',
            'Test(activeRow > highestRow)',
            '"Switch On Parameter"(keyboard.activeRow, [0, 1, 2, 3, 4])',
        ),
        'Gameplay.nmo': (
            'Test(distanceOutput < 4.3)',
            '"Switch On Parameter"(resetType, [1, 2])',
            'Op(O."Get Object By Name"("Ball_Paper"))\n                as ballPaperOutput writes ballPaper;',
            'flow getBallMatrix.out[0] -> getBallPaper -> getBallWood.in[0];',
        ),
    }
    for fragment in examples.get(path.name, ()):
        if fragment not in scripts:
            raise ValueError(f'{path}: missing lifted expression {fragment!r}')


def check(cli, path, dispatch=None, project_file=None, coverage=None):
    with tempfile.TemporaryDirectory(prefix='nmf-detached-') as tmp:
        directory = Path(tmp)
        original = path.read_bytes()

        def run(*args, cwd=directory):
            proc = subprocess.run([*cli, *args], cwd=cwd, capture_output=True,
                                  text=True, errors='replace', timeout=300)
            if proc.returncode:
                raise RuntimeError(f'{path}: {args[0]}: {proc.stderr}')

        def rebuild(lane, content, reference=path):
            detached = directory / lane
            detached.mkdir()
            source = detached / 'document.nmf'
            out = detached / ('result' + path.suffix)
            source.write_text(content, encoding='utf-8')
            if list(detached.iterdir()) != [source]:
                raise ValueError(f'{path}: unexpected companion in {lane}')
            run('compile', '--new', source.name, '-o', out.name, cwd=detached)
            run('compare', reference, out)
            if out.read_bytes() != reference.read_bytes():
                raise ValueError(f'{path}: {lane} first build differs')

        run('decompile', '--objects', '--compact', path, '-o', 'typed.nmf')
        typed = (directory / 'typed.nmf').read_text(encoding='utf-8')
        if len(list(directory.iterdir())) != 1:
            raise ValueError(f'{path}: unexpected companion for --objects')
        renamed = rename(typed, path)
        rebuild('ordinary', typed)
        rebuild('renamed', renamed)

        export = directory / 'projection'
        export.mkdir()
        run('decompile', '--objects', '--lift', path, '-o', 'lifted.nmf', cwd=export)
        lifted = (export / 'lifted.nmf').read_text(encoding='utf-8')
        if len(list(export.iterdir())) != 1 or re.search(
                r'base_sha256|file_id:|records:|chunk:|raw sidecar|^object \w+: Behavior(?:Link|IO)? ',
                lifted, re.M):
            raise ValueError(f'{path}: lifted document has anchors, companions or unlifted behavior objects')
        script_text = lifted.split('\nobject ', 1)[0]
        counts = Counter(re.findall(r'^ *(script|graph|node|flow|link|case|wire) ', script_text, re.M))
        if counts['script']:
            if not '@[persist:' in lifted or re.search(
                    r'^    (?:script_bindings|object_order|layout):|&Behavior(?:IO|Link)?_\d+\b', lifted, re.M):
                raise ValueError(f'{path}: hosted document fell back to native bindings')
        counts['routes'] = counts['link'] + len(re.findall(r'^ *(?:(?:flow|case) .+|default) -> (?!_;)', script_text, re.M))
        counts['intermediates'] = len(re.findall(r' -> (\w+)(?= -> )', script_text))
        counts['routes'] += counts['intermediates']
        counts['choices'] = len(re.findall(r'^ *flow \w+ \{', script_text, re.M))
        rebuild('lifted', lifted)
        # The executable source contains physical links, not edit groups.
        # Ask the separate naming/editing projection for the group ledger
        # only after the independent first compile.
        ledger = lifted
        if '@[persist:' in lifted:
            run('decompile', '--objects', '--lift', '--bindings',
                path, '-o', 'groups.nmf')
            ledger = (directory / 'groups.nmf').read_text(encoding='utf-8')
            if re.findall(r'^ *(?:flow|case|link|default) .+', ledger, re.M) != re.findall(
                    r'^ *(?:flow|case|link|default) .+', lifted, re.M):
                raise ValueError(f'{path}: graph differs from the editing projection')
        counts['ports'] = len(re.findall(r'symbol: &BehaviorIO_\d+,', ledger))
        visibility = re.findall(r'^ *node (\w+): (Show|Hide)\b', script_text, re.M)
        counts['visibility'] = len(visibility)
        counts['visibility_named'] = sum(bool(re.match(verb.lower() + r'[A-Z_]', name))
                                         for name, verb in visibility)
        if visibility:
            changed = rename_visibility(lifted)
            rebuild('renamed-visibility', changed)
            counts['visibility_files'] = 1
        rebuilt = directory / 'lifted' / ('result' + path.suffix)
        if project_file:
            check_project_syntax(path, script_text)
            project_file.parent.mkdir(parents=True, exist_ok=True)
            project_file.write_bytes(rebuilt.read_bytes())
            if path.name in ('Level_02.NMO', 'Level_03.NMO', 'Level_08.NMO', 'Level_12.NMO', 'Tutorial.nmo'):
                coverage['positions'] = level_positions(typed)
            if path.parent.name == 'Level':
                coverage['level_groups'] = set(re.findall(
                    r'^object \w+: Group \{\s*id: \d+;\s*name: "([^"]+)";', typed, re.M))
        if counts['script']:
            if not dispatch:
                handler_routes(typed, ledger, '', counts)
            else:
                result = subprocess.run([*dispatch, path, 'original', rebuilt],
                                        cwd=directory,
                                        capture_output=True, text=True, errors='replace', timeout=300)
                observed = {key: int(value) for key, value in re.findall(r'(\w+)=(\d+)', result.stdout)}
                if (result.returncode or observed.get('scripts') != counts['script'] or
                        observed.get('active') != counts['script'] or observed.get('frames') != 4 * counts['script']):
                    raise ValueError(f'{path}: original scripts: {result.stdout} {result.stderr}')
                counts.update(observed)
                handlers, routes, fired = handler_routes(typed, ledger, result.stdout, counts)
                counts['hits'] = hits(handlers, fired)
                counts['owner'] = result.stdout.count('return 40964 ')
                counts['parameter'] = result.stdout.count('return 40968 ')
                if coverage is not None:
                    failures = re.findall(r'^return (-?\d+) (\d+) (\d+) (\d+) ([\da-f-]+)$', result.stdout, re.M)
                    if len(failures) != counts['errors'] or counts['unknown']:
                        raise ValueError(f'{path}: unclassified isolated error')
                    coverage.update(sources=handler_sources(ledger, handlers), owners=trigger_edges(typed, ledger),
                                    unwired=unwired_inputs(typed, ledger), handlers=handlers, routes=routes, isolated=fired,
                                    failures=failures, project=set(), success=set())
                counts['tt'] = ' terratools' in result.stdout
                counts['physics'] = ' physics' in result.stdout
            # Attach a conditional handler alongside an existing physical
            # route. The bound route keeps its identity and its destination.
            route = re.search(r'^ *flow ((?:(?! -> ).)+?) -> ((?:(?! -> ).)+?);$', lifted, re.M)
            host = re.search(r'^script \w+ for (\w+) \{', lifted, re.M)
            if not host or not route:
                raise ValueError(f'{path}: no editable route or script host')
            counter = COUNTER.read_text(encoding='utf-8').replace('script AuditCounter {', f'script AuditCounter for {host[1]} {{')
            handler = f'on {route[1]} as auditBranch {{ let limit = 4; if limit > 1 {{ emit {route[2]}; }} }}\n'
            changed = lifted[:route.start()] + handler + lifted[route.start():] + '\n' + counter
            edited = directory / 'edited'
            edited.mkdir()
            (edited / 'edit.nmf').write_text(changed, encoding='utf-8')
            run('compile', '--new', 'edit.nmf', '-o', 'edit.nmo', cwd=edited)
            run('decompile', '--objects', '--lift', 'edit.nmo', '-o', 'again.nmf', cwd=edited)
            again = (edited / 'again.nmf').read_text(encoding='utf-8')
            # Both bodies contain a condition. A gate in the new counter
            # alone would mask silently dropping the edit in the old graph.
            scripts = re.findall(r'^script (\w+) for \w+ \{\n(.*?)^\}', again, re.M | re.S)
            counters = [body for name, body in scripts if name.startswith('auditCounter')]
            previous = [body for name, body in scripts if not name.startswith('auditCounter')]
            if (len(previous) != counts['script'] or len(counters) != 1 or
                    'node flowGate' not in counters[0] or
                    sum(body.count('node flowGate') for body in previous) <= lifted.count('node flowGate')):
                raise ValueError(f'{path}: missing counter or original handler edit')
            activation = r'initial: \{\s*activation: (\[[^]]*\])'
            if re.findall(activation, lifted) != re.findall(activation, again):
                raise ValueError(f'{path}: changed level scene activation or priority')
            rebuild('edited-lifted', again, edited / 'edit.nmo')
            if dispatch:
                for graph in (edited / 'edit.nmo', directory / 'edited-lifted' / ('result' + path.suffix)):
                    result = subprocess.run([*dispatch, graph, 'counter', COUNTER],
                                            capture_output=True, text=True, errors='replace', timeout=60)
                    if result.returncode:
                        raise ValueError(f'{path}: counter failed after {graph.name}: {result.stderr}')
                counts['driven'] = 1
            counts['edited'] = 1

        # Keep this separate from the detached proofs. Each assertion pass
        # still saves, reloads and audits the native chunks before preserving
        # the original container encoding for the no-op edit.
        for lane, opts in (('exact', []), ('lift', ['--lift'])):
            source = directory / f'anchor-{lane}.nmf'
            output = directory / f'anchor-{lane}.nmo'
            run('decompile', path, '--import', 'types', '--import', 'operations', '-o', source, *opts)
            run('compile', source, path, '-o', output)
            if output.read_bytes() != original:
                raise ValueError(f'{path}: {lane} anchored rebuild differs from base')

        # Only after all source builds, obtain an independent class inventory.
        run('decompile', '--records', path, '-o', 'records.nmf')
        records = (directory / 'records.nmf').read_text(encoding='utf-8')
        classes = Counter(map(int, re.findall(r'^ *\{index: \d+, id: \d+, class: (\d+),', records, re.M)))
        expected = {CLASSES[k]: n for k, n in classes.items()}
        if expected != Counter(cls for _, cls in DECL.findall(typed)):
            raise ValueError(f'{path}: declaration count or class mismatch')
        if (counts['script'] + counts['graph'] + counts['node'] != classes[8] or
                counts['ports'] != classes[9] or counts['routes'] != classes[6] or
                counts['script'] != sum(line.count('&') for line in
                                        re.findall(r'^    scripts: (\[[^]]*\])', typed, re.M))):
            raise ValueError(f'{path}: lifted pulse graph disagrees with native inventory {counts}')
        managers = re.findall(r'^ *\{guid: guid"([^"]+)", chunk: bytes"([0-9a-f]*)"\}', records, re.M)
        plugins = re.findall(r'^ *\{category: \d+, guids: \[(.*?)\]', records, re.M)
        deps = sum(group.count('guid"') for group in plugins)
        version = int(re.search(r'format: (\d+);', records)[1])
        compression = list(map(int, re.search(r'compression: \[(.*?)\]', records)[1].split(',')))
        compressed = bool(compression[0] or compression[2])
        rebuild('native', records)
        digest = hashlib.sha256(original).hexdigest()
        # Choose at most one live and one unused non-host declaration per file.
        # Ignore ampersands in strings, and never infer identity from a name.
        eligible = {'Texture', 'Material', 'Mesh', 'Group', 'Entity3D', 'Object3D',
                    'TargetLight', 'TargetCamera', 'Parameter', 'DataArray'}
        referenced = {m[2] for m in SYMBOL.finditer(typed) if m[1] == '&'}
        declarations = list(re.finditer(
            r'^object (\w+): (\w+) \{\n    id: (\d+);.*?^\}', typed, re.M | re.S))
        if len(declarations) != sum(classes.values()):
            raise ValueError(f'{path}: missing object boundaries for deletion tests')
        for live in (True, False):
            target = next((m for m in declarations if m[2] in eligible and
                           'scripts:' not in m[0] and (m[1] in referenced) == live), None)
            if not target or len(declarations) < 2:
                continue
            patch = directory / 'delete.nmf'
            patch.write_text(f'@[base_sha256: "{digest}"] overlay Drop for object(file_id: {target[3]}) '
                             '{delete;}', encoding='utf-8')
            if live:
                proc = subprocess.run([*cli, 'check', patch, path], cwd=directory,
                                      capture_output=True, text=True, errors='replace', timeout=300)
                if proc.returncode != 2 or 'E_FLOW_DELETE' not in proc.stderr:
                    raise ValueError(f'{path}: expected live-reference refusal for {target[1]}')
                counts['delete_refused'] += 1
            else:
                result = directory / ('deleted' + path.suffix)
                run('compile', patch, path, '-o', result)
                rebuild('removed', typed[:target.start()] + typed[target.end():], result)
                counts['delete_matched'] += 1

        # Bind by file identity even for duplicate and non-UTF-8 names.
        # Construct an independent expected document by changing only the
        # selected name literals in the original detached source.
        names = re.compile(r'^    id: (\d+);\n    name: (.*);$', re.M)
        selected = list(names.finditer(typed))[:2]
        if not selected:
            raise ValueError(f'{path}: no stored object to edit')
        expected = typed
        changes = []
        for i, match in reversed(list(enumerate(selected))):
            new = f'"NeMoFlow audited object {i}"'
            expected = expected[:match.start(2)] + new + expected[match.end(2):]
            changes.append((match[1], new, match[2]))

        def apply_names(base, index, output):
            sha = hashlib.sha256(base.read_bytes()).hexdigest()
            ops = ''.join(f'@[base_sha256: "{sha}"] overlay Edit{i} for object(file_id: {row[0]}) '
                          f'{{ set name = {row[index]}; }}\n' for i, row in enumerate(changes))
            patch = directory / 'names.nmf'
            patch.write_text(ops, encoding='utf-8')
            run('compile', patch, base, '-o', output)

        changed = directory / 'renamed.nmo'
        restored = directory / 'restored.nmo'
        apply_names(path, 1, changed)
        if changed.read_bytes() == original:
            raise ValueError(f'{path}: object edit was ignored')
        rebuild('expected-names', expected, changed)
        apply_names(changed, 2, restored)
        if restored.read_bytes() != original:
            raise ValueError(f'{path}: reversing object edits changed the original bytes')

        # Compare the native, retained-word writer to the independent v8
        # schema encoder. Choose two materials where available and reverse
        # the entire transaction using the original storage identities.
        surfaces = list(re.finditer(
            r'^object \w+: Material \{\n    id: (\d+);\n(?:    (?!surface:)[^\n]*\n)*'
            r'    surface: \{\s*diffuse: (0x[0-9A-F]+|\d+),\s*[^}]*?power: ([^,]+),', typed, re.M))[:2]
        if surfaces:
            modified = typed
            updates, inverse = [], []

            def material_edit(match, color, power):
                rgba = ', '.join(str(((color >> shift) & 255) / 255) for shift in (16, 8, 0, 24))
                return (f'overlay Material{match[1]} for object(file_id: {match[1]}) '
                        f'{{ set diffuse = [{rgba}]; set specular_power = {power}; }}\n')

            for i, match in enumerate(reversed(surfaces)):
                color, power = int(match[2], 0) ^ 0x00ff00ff, 17 + i
                modified = (modified[:match.start(2)] + str(color) + modified[match.end(2):match.start(3)] +
                            str(power) + modified[match.end(3):])
                updates.append(material_edit(match, color, power))
                inverse.append(material_edit(match, int(match[2], 0), match[3]))

            def apply_materials(base, changes, output):
                sha = hashlib.sha256(base.read_bytes()).hexdigest()
                patch = directory / 'materials.nmf'
                patch.write_text(''.join(f'@[base_sha256: "{sha}"] {op}' for op in changes), encoding='utf-8')
                run('compile', patch, base, '-o', output)

            apply_materials(path, updates, changed)
            rebuild('expected-materials', modified, changed)
            apply_materials(changed, inverse, restored)
            if restored.read_bytes() != original:
                raise ValueError(f'{path}: reversing material edits changed the original bytes')
            counts['material_files'] = 1
            counts['materials'] = len(surfaces)

        edit = directory / 'manager.nmf'
        updated = directory / 'updated.nmo'
        for guid, chunk in managers:
            edit.write_text(f'@[base_sha256: "{digest}"] overlay Update for manager(guid"{guid}") '
                            f'{{ set chunk = bytes"{chunk}"; }}', encoding='utf-8')
            run('compile', edit, path, '-o', updated)
            if updated.read_bytes() != original:
                raise ValueError(f'{path}: manager {guid} changed during identity update')
        return (digest[:12], version, compressed, classes, len(managers), len(plugins), deps, counts)


# In the retail project these five graph entries distinguish a playable
# level from an idle menu. Check their order for every run independently.
LEVEL_STEPS = (('base.cmo', 4666), ('Gameplay.nmo', 3206), ('base.cmo', 4113),
               ('Menu.nmo', 5084), ('base.cmo', 2441))
COPY_PATH = 'P_Modul_18_MF Script/PlaySound/TT ProximityVolumeControl'
# Maximum paired returns observed from copies on each original level.
COPY_LIMITS = (0, 8, 2, 2, 1, 7, 3, 1, 4, 4, 4, 10, 8)


# Level 2 omits these replacement rows. DepthTestGroups visits Stone again.
ABSENT_ROWS = ('P_Ball_Stone', 'P_Dome', 'P_Modul_03', 'P_Modul_08', 'P_Modul_17',
               'P_Modul_19', 'P_Modul_26', 'P_Modul_34', 'P_Modul_37', 'P_Modul_41')
GROUP_QUERIES = [(1461, 1464, name) for name in ABSENT_ROWS] + [(1473, 3303, 'P_Ball_Stone')]


def paired_samples(trace, kind):
    sides = [re.findall(rf'^{kind} {side} (.+)$', trace, re.M) for side in (0, 1)]
    if sides[0] != sides[1]:
        raise ValueError(f'{kind}: original and rebuilt samples differ')
    return [line.split() for line in sides[0]]


def group_controls(trace, docs, groups):
    hits = set()
    for _, index, node, group, name in paired_samples(trace, 'group_hit'):
        if docs[int(index)].name != 'Levelinit.nmo' or name not in groups or not int(group):
            raise ValueError(f'iterator {node}: invalid level group {name}')
        hits.add((int(node), name))
    return hits


def check_level_entry(trace, failures):
    # A successful next-frame request while MenuLevel is still active
    # accounts for exactly one final tick after the owner is deactivated.
    prefix = [(1453, 'MenuLevel.nmo', 404, 'inactive-owner')]
    prefix.extend((at, 'Levelinit.nmo', node, name) for at, node, name in GROUP_QUERIES)
    if [row[:4] for row in failures[:len(prefix)]] != prefix:
        raise ValueError('unexpected sky shutdown or missing group sequence')
    sky = failures[0][-1]
    ticks = [[str(frame), sky, '1', '1'] for frame in range(721, 1453)]
    ticks.append(['1453', sky, '40968', '0'])
    if paired_samples(trace, 'sky_tick') != ticks:
        raise ValueError('expected active sky updates followed by one inactive tick')


def check_fans(trace, failures, approach):
    # Before any sound is allocated all nine instances exit range. Keep
    # the saved node distinct from its eight runtime copies.
    starts = [(1484, 'copy', 0), (1485, 'copy', 0), (1485, 'copy', 0),
              (1492, 'P_Modul_18.nmo', 652)] + [(1492, 'copy', 0)] * 5
    if [row[:3] for row in failures] != starts or len({row[-1] for row in failures}) != len(starts):
        raise ValueError('expected nine distinct initial fan stops')
    ticks = paired_samples(trace, 'fan_tick')
    # Pulse mask 1 = On, 2 = Off. No gain effect on an unassigned Off.
    initial = [[str(at), obj, '2', '40968', '0', '0', '0x0p+0', '-'] for at, _, _, _, obj in failures]
    if ticks[:len(initial)] != initial:
        raise ValueError('fan failed outside its first unassigned Off')
    runs = defaultdict(list)
    for frame, obj, pulse, result, sound, effects, gain, name in ticks[len(initial):]:
        if not int(sound) or effects != '1' or not re.fullmatch(r'Misc_Ventilator_0[1-4]', name):
            raise ValueError(f'fan {obj}: missing sound or gain effect at {frame}')
        runs[obj].append((int(frame), pulse, result, sound, name, float.fromhex(gain)))
    if set(runs) != ({row[-1] for row in failures} if approach else set()):
        raise ValueError('successful fan controls do not match the original instances')
    for obj, run in runs.items():
        # Enter, uninterrupted next-frame updates, then a successful Off
        # on the same wave. Each route reaches full gain before leaving.
        if (len(run) < 3 or run[0][0] <= starts[-1][0] or max(t[-1] for t in run) != 1
                or run[-1][-1] != float.fromhex('0x1.47ae14p-6')):  # binary32 0.02
            raise ValueError(f'fan {obj}: incomplete gain envelope')
        for i, (frame, pulse, result, sound, name, gain) in enumerate(run):
            expected = ('1', '1') if not i else ('2', '0') if i == len(run) - 1 else ('0', '1')
            if (frame != run[0][0] + i or (pulse, result) != expected
                    or (sound, name) != run[0][3:5] or not 0 < gain <= 1):
                raise ValueError(f'fan {obj}: invalid update at {frame}')


def level_budget(number, groups, placeholders):
    # Return budgets are per site and argument. An absent group is only
    # expected if the level has no declaration for that exact name.
    allowed = Counter()
    iterator = '6050252f-3aa82d40'
    for node, names in ((1464, placeholders), (3303, {'P_Ball_Paper', 'P_Ball_Wood', 'P_Ball_Stone', 'P_Box'})):
        for name in names - groups:
            allowed['Levelinit.nmo', node, 40968, iterator, name] = 1
    if 'Phys_FloorStopper' not in groups:
        allowed['Levelinit.nmo', 3699, 40968, iterator, 'Phys_FloorStopper'] = 1
        allowed['Sound.nmo', 1184, 40968, iterator, 'Phys_FloorStopper'] = 2
    allowed['MenuLevel.nmo', 404, 40968, '36691920-3b261630', 'inactive-owner'] = 1
    if number == 1:
        allowed['Gameplay.nmo', 6945, 40964, 'aaaa213a-eaa8d52a', 'Interface_Bonus'] = 1
    if number == 13:
        allowed['Sound.nmo', 1256, 40968, '5bde0e45-2e2107d5', 'Music_thunder'] = 2
    if 'P_Modul_18' in groups:
        allowed['P_Modul_18.nmo', 652, 40968, '38571b61-64cd2174', 'empty-sound'] = 1
        allowed['copy', 0, 40968, COPY_PATH, 'empty-sound'] = COPY_LIMITS[number-1]

    return allowed


def level_returns(number, trace, docs, groups, placeholders, successes, replay=None, next_groups=None):
    """Check observed names against saved level contents, including repeated loop iterations."""
    steps = [entry for entry in successes if entry in LEVEL_STEPS]
    if number and tuple(steps) != LEVEL_STEPS:
        raise ValueError(f'level {number}: start, gameplay, pause and resume: {steps}')

    if replay:
        lookups = re.findall(r'^sky_lookup (.+)$', trace, re.M)
        # The debug profile creates a system font before entering the menu.
        frame = 718 if replay == DEBUG else 686 if replay in (INSTALLED, DUPLICATE_PROFILE) else 717
        if lookups != ([] if replay in EARLY_STOP else [f'{side} {frame} 0' for side in (0, 1)]):
            raise ValueError(f'{replay.title}: expected both startup SkyLayer lookups before level load: {lookups}')

    # The frame-end value of an iterator cannot identify every failed row.
    # Match each synchronous sample to its execution event, on both sides.
    arguments = [re.findall(rf'^argument {side} (\d+) (\d+) (\S+)$', trace, re.M) for side in (0, 1)]
    if arguments[0] != arguments[1]:
        raise ValueError(f'level {number}: original and rebuilt input traces differ')
    events = re.findall(r'^(?:failure|copy_failure) .+$', trace, re.M)
    if len(events) != len(arguments[0]):
        raise ValueError(f'level {number}: missing argument sample')

    allowed = level_budget(number, groups, placeholders) if number else Counter()
    # Level three gets a fresh budget only after the previous load ID is
    # deleted. A missing group in one level may exist in the other.
    if replay in (ADVANCE, SLOW):
        next_allowed = level_budget(3, next_groups, placeholders)
        del next_allowed['MenuLevel.nmo', 404, 40968, '36691920-3b261630', 'inactive-owner']
        transition = next(frame for frame, name in replay.messages if name == 'Deleted_LoadID')
    expected = list(replay.returns) if replay else []
    observed = Counter()
    failures = []
    for line, (frame, runtime_id, argument) in zip(events, arguments[0]):
        if line.startswith('copy_failure '):
            _, at, obj, code, path = line.split(' ', 4)
            key = ('copy', 0, int(code), path, argument)
        else:
            _, index, node, at, obj, code, guid = line.split()
            key = (docs[int(index)].name, int(node), int(code), guid, argument)
        observed[key] += 1
        failures.append((int(frame), key[0], key[1], argument, runtime_id))
        if (at, obj) != (frame, runtime_id):
            raise ValueError(f'level {number}: mismatched input sample for {key} at frame {frame}')
        if expected and expected[0] == (int(frame), *key):
            expected.pop(0)
            continue
        budget = next_allowed if replay in (ADVANCE, SLOW) and int(frame) > transition else allowed
        if not budget[key]:
            raise ValueError(f'level {number}, frame {frame}: unexpected return {key} x{observed[key]}')
        budget[key] -= 1
    if expected:
        raise ValueError(f'{replay.title}: missing native return {expected[0]}')
    if replay in (PAUSED, FANS):
        check_level_entry(trace, failures)
        check_fans(trace, failures[1 + len(GROUP_QUERIES):], replay == FANS)
    return observed


def run_project(dispatch, root, rebuilt, mode, docs, points, replay=None, saved=None, portable=False):
    """Run paired engines with private player data and the same host inputs.

    For fresh IDs the caller runs each build separately and joins the
    resulting traces by path. The pair still checks determinism and saves
    within a build, where raw IDs can be compared directly.
    """
    data = None
    args = [*dispatch, 'project', mode]
    for path in docs:
        args.extend((path.relative_to(root), rebuilt[path] if portable else path, rebuilt[path]))
    first_asset = len(args)
    if mode.removeprefix('portable-') != 'hosted':
        # Only non-document assets are shared. Map the relative paths
        # used by the player and the texture search directory explicitly.
        assets = [root / 'Database.tdb']
        for folder in ('Textures', 'Sounds', 'Text'):
            assets.extend(sorted(p for p in (root / folder).rglob('*') if p.is_file() and p not in rebuilt))
        for asset in assets:
            name = asset.relative_to(root)
            args.extend((Path('..') / name, asset, asset, name, asset, asset))
            if asset.parent == root / 'Textures':
                args.extend((asset.name, asset, asset))
    with tempfile.TemporaryDirectory(prefix='nmf-player-') as cwd:
        schedule = None
        if replay:
            schedule = replay.schedule(points)
            database = root / 'Database.tdb'
            initial = saved[0] if saved else initial_database(replay, database.read_bytes())
            copies = [Path(cwd) / f'player-{side}.tdb' for side in (0, 1)]
            for copy in copies:
                copy.write_bytes(initial)
            # Replace both aliases, including the parent-relative request.
            for k in range(first_asset, len(args), 3):
                if args[k + 1] == database:
                    args[k + 1:k + 3] = copies
                elif replay in HIDDEN_ASSETS:
                    asset = args[k + 1]
                    if re.search(HIDDEN_ASSETS[replay], asset.name, re.I):
                        # All aliases resolve to a nonexistent file in this run's private directory.
                        args[k + 1:k + 3] = [Path(cwd) / 'missing' / asset.name] * 2
        result = subprocess.run(args, cwd=cwd, input=schedule, capture_output=True,
                                text=True, errors='replace', timeout=300)
        if replay and not result.returncode:
            if any(copy.read_bytes() != initial for copy in copies):
                raise ValueError(f'{replay.title}: input database was modified')
            data = paired_saves(Path(cwd), len(replay.saves), initial)
            check_profile(replay, result.stdout, initial, data)
    return result, data


def hosted_documents(entities, scripts):
    dependencies = [entities / name for name in (
        'Gameplay.nmo', 'Balls.nmo', 'Level/Level_01.NMO', 'Levelinit.nmo', 'Sound.nmo')]
    hosts = [p for p in scripts if p.parent == entities / 'PH'] + [entities / 'Balls.nmo', entities / 'Sound.nmo']
    for host in hosts:
        others = [p for p in dependencies if p != host]
        yield [host, *others]


def project_audit(dispatch, root, rebuilt, coverage, ledger):
    """Resolve every Object Load separately for the two engines."""
    entities = root / '3D Entities'
    base = root / 'base.cmo'
    scripts = {p: info for p, info in coverage.items() if 'handlers' in info}
    totals = Counter()
    loaded = {base}
    ph = {p.stem: p for p in rebuilt if p.parent == entities / 'PH'}
    placeholders = {name for name in ph if name.startswith('P_')}
    level_errors = Counter()
    populated = set()
    evidence = defaultdict(set)
    first_pulses = {}
    level_table = ['| 关卡 | 加载文档 | 执行次数 | 组查询异常 | 其他异常（含副本） | 暂停与恢复 |',
                   '|---|---:|---:|---:|---:|---|']

    replay_table = ['| 交互场景 | 帧数 | 执行次数 | 异常返回 | 数据库写入 |',
                    '|---|---:|---:|---:|---:|']

    def execute(mode, docs, number, replay, saved=None):
        points = (coverage[entities / f'Level/Level_{number:02}.NMO']['positions']
                  if replay and number in (3, 8, 12) else positions)
        return run_project(dispatch, root, rebuilt, mode, docs, points, replay, saved)

    def run(mode, docs, expected, number=0, groups=None, replay=None, saved=None, pending=None):
        result, data = pending.result() if pending else execute(mode, docs, number, replay, saved)
        trace = result.stdout
        stats = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', trace)}
        modules = [docs[int(i)] for i in re.findall(r'^module (\d+)$', trace, re.M)]
        pulses = re.findall(r'^pulse (\d+) (\d+) (\d+)$', trace, re.M)
        success = [(docs[int(i)], int(node)) for i, node in re.findall(r'^success (\d+) (\d+)$', trace, re.M)]
        frames = replay.frames if replay else 2300 if number else 1600 if mode == 'boot' else 16
        if (result.returncode or stats.get('frames') != frames
                or stats.get('missing') != 0 or stats.get('unresolved') != (5 if replay in (TRIAL, LOW_MEMORY) else 0)
                or (not number and not replay and stats.get('errors') != 0)
                or (number and not (stats.get('dynamic_links') and stats.get('dynamic_nodes')))
                or not stats.get('executions') or not pulses or stats.get('links') != len(pulses)
                or not any(i == '0' for i, _, _ in pulses) or Counter(modules) != Counter(expected)):
            failures = re.findall(r'^failure .+$', trace, re.M)
            raise ValueError(f'{docs[0]}: {mode} {stats} {modules} {failures[:10]} {result.stderr}')
        if number or replay:
            next_groups = level_assets(3)[0] if replay in (ADVANCE, SLOW) else None
            returns = level_returns(number, trace, docs, groups, placeholders, [(p.name, n) for p, n in success],
                                    replay, next_groups)
            if stats.get('errors') != sum(returns.values()):
                raise ValueError(f'level {number}: unaccounted errors')
        if number and not replay:
            group_errors = sum(n for key, n in returns.items() if key[3] == '6050252f-3aa82d40')
            level_table.append(f'| {number:02} | {len(modules)} | {stats["executions"]} | {group_errors} | '
                               f'{stats["errors"] - group_errors} | 一致 |')
            loaded.update(modules)
            level_errors.update(returns)
            populated.update(group_controls(trace, docs, groups))
        if replay:
            title = replay.title if not saved else f'重读存档（{saved[2]}）'
        fired = defaultdict(set)
        track = replay and replay in PROJECT_CASES.get(mode, ())
        samples = defaultdict(list)
        controls = defaultdict(set)
        frames_to_check = REPLAY_CONTROLS.get(replay, {})
        watched, windows = PROJECT_WINDOWS.get(replay, (None, {}))
        for index, edge, frame in pulses:
            path, edge, frame = docs[int(index)], int(edge), int(frame)
            if not 1 <= frame <= frames:
                raise ValueError(f'{mode}: invalid frame {frame}')
            fired[path].add(edge)
            if path.name == 'Gameplay.nmo' and (edge in KEY_LINKS or frame in frames_to_check):
                controls[frame].add(edge)
            if edge in windows and path.name == watched:
                samples[edge].append(frame)
            if track:
                first_pulses.setdefault((path, edge), (title, frame))
        for frame, links in controls.items():
            check_listeners(frame, links)
        if frames_to_check:
            check_controls(replay, controls)
        if windows:
            check_windows(replay, samples)
        for path, edges in fired.items():
            if not edges <= scripts[path]['routes']:
                raise ValueError(f'{path}: unbound edges {edges - scripts[path]["routes"]}')
            scripts[path]['project'].update(edges)
            if baseline is not None:
                for edge in edges:
                    evidence[path, edge].add(title)
        if replay:
            check_links(replay, {p.name: links for p, links in fired.items()})
        for path, node in success:
            scripts[path]['success'].add(node)
        totals.update(stats)
        if replay:
            replay.check(trace, docs.index(entities / 'Menu.nmo'))
            state = check_database(replay, trace, saved[1] if saved else None)
            replay_table.append(f'| {title} | {frames} | {stats["executions"]} | {stats["errors"]} | '
                                f'{len(replay.saves)} |')
            return data, state, replay.title

    startup = [entities / (name + '.nmo') for name in (
        'Intro', 'Language', 'Sound', 'Menu', 'Gameplay', 'AnimTrafo', 'Camera', 'Levelinit', 'Balls', 'MenuLevel')]
    docs = [base] + [p for p in rebuilt if p != base]
    positions = dict(coverage[entities / 'Level/Level_02.NMO']['positions'])
    positions.update({k: v for k, v in coverage[entities / 'Tutorial.nmo']['positions'].items()
                      if k.startswith('Tut_')})

    def level_assets(number):
        level = entities / f'Level/Level_{number:02}.NMO'
        groups = coverage[level]['level_groups']
        assets = [level, entities / 'Musicfiles.nmo']
        if number == 1:
            assets.append(entities / 'Tutorial.nmo')
        assets.extend(ph[name] for name in (placeholders & groups) | {'PC_TwoFlames', 'PS_FourFlames', 'PE_Balloon'})
        return groups, assets

    def play(mode, case, number, pending):
        groups, assets = level_assets(number) if number else (None, [])
        expected = [] if case in EARLY_STOP else startup + assets
        if case in (QUIT, EXIT, END_EXIT, GAME_OVER, DEAD_BACK):
            expected.append(entities / 'MenuLevel.nmo')
        if case in (ADVANCE, SLOW):
            expected.extend(level_assets(3)[1])
        saved = run(mode, docs, expected, number, groups, case, pending=pending)
        for action in reloads(case):
            saved = run('menu', docs, startup, replay=action, saved=saved)

    def play_suite(suite, levels):
        # Each replay owns both engines and its database. Bound the live
        # traces and consume them in declaration order for first-hit evidence.
        jobs = [(mode, case, levels.get(mode, 0)) for mode, cases in suite.items() for case in cases]
        workers = 4
        with ThreadPoolExecutor(max_workers=workers) as pool:
            for start in range(0, len(jobs), workers):
                batch = jobs[start:start + workers]
                pending = [pool.submit(execute, mode, docs, n, case) for mode, case, n in batch]
                for args, future in zip(batch, pending, strict=True):
                    play(*args, future)

    baseline = None
    run('boot', docs, startup)
    play_suite({'menu': (SETTINGS, CLOUDS)}, {})
    for number in range(1, 14):
        groups, assets = level_assets(number)
        run(f'level-{number}', docs, startup + assets, number, groups)
    missing = {(node, name) for _, node, name in GROUP_QUERIES} - populated
    if missing:
        raise ValueError(f'no populated group returned a first member for {sorted(missing)}')
    play_suite({'gameplay': GAMEPLAY}, {'gameplay': 2})
    if set(rebuilt) != loaded:
        raise ValueError(f'not reached through the menu: {set(rebuilt) - loaded}')
    hosts = list(hosted_documents(entities, scripts))
    for hosted in hosts:
        run('hosted', hosted, hosted[1:])

    # Freeze the previous suite's coverage before adding new inputs.
    baseline = {p: info['isolated'] | info['project'] for p, info in scripts.items()}
    play_suite(EXTENDED, {'tutorial': 1, 'gameplay': 2, 'debug': 2, 'practice': 2})
    previous = {p: info['isolated'] | info['project'] for p, info in scripts.items()}
    play_suite(HOST_CASES, {'tutorial': 1, 'gameplay': 2, 'physics': 2, 'finale': 12})
    breakdown = handler_report(root, scripts, baseline, evidence, ledger)
    breakdown += probe_report(root, scripts, previous, evidence, ledger, dispatch, rebuilt)

    before = {p: info['isolated'] | info['project'] for p, info in scripts.items()}
    levels = {'tutorial': 1, 'gameplay': 2, 'physics': 2, 'locked-score': 2, 'finale': 12,
              'physics-3': 3, 'physics-8': 8}
    # Preserve the earlier 49 and 25 first hits before explicit host requests.
    for stage in range(3):
        play_suite({mode: tuple(case for case in cases if project_pass(case) == stage)
                    for mode, cases in PROJECT_CASES.items()}, levels)
    breakdown += project_report(root, scripts, before, first_pulses, ledger)

    table = ['| 文档 | 单文件 | 跨文件 | 合并命中 / 总数 | 未触发 |', '|---|---:|---:|---:|---:|']
    failures = Counter()
    remaining = []
    for path, info in scripts.items():
        name = path.relative_to(root)
        handlers, single, project = info['handlers'], info['isolated'], info['project']
        combined = hits(handlers, single | project)
        totals.update(single=hits(handlers, single), project=hits(handlers, project),
                      combined=combined, handlers=len(handlers))
        table.append(f'| `{name}` | {hits(handlers, single)} | {hits(handlers, project)} | '
                     f'{combined}/{len(handlers)} | {len(handlers) - combined} |')
        for code, script, frame, node, guid in info['failures']:
            seen = int(node) in info['success']
            failures[guid, seen] += 1
            if not seen:
                remaining.append((name, script, frame, node, code, guid))
    catalog = json.loads((dispatch[1] / 'virtools_building_blocks.json').read_text(encoding='utf-8'))
    blocks = {b['guid_hex'].lower().replace('0x', ''): b['name'] for b in catalog}
    count = sum(failures.values())
    error_table = ['| 文档 | 节点 | 积木 | 返回码 | 次数 |', '|---|---:|---|---:|---:|']
    sites = Counter()
    for (name, node, code, guid, _), n in level_errors.items():
        sites[name, node, code, guid] += n
    for (name, node, code, guid), n in sorted(sites.items()):
        block = blocks.get(guid, guid)
        if name == 'copy':
            name, node, block = 'P_Modul_18.nmo', '副本', 'TT ProximityVolumeControl'
        error_table.append(f'| `{name}` | {node} | `{block}` | {code} | {n} |')
    lines = ['', '## 跨文件执行对照', '',
             f'原件和提升源码独立首编结果各自解析工程文件，共 {totals["frames"]} 对帧、'
             f'{totals["executions"]} 次执行、{totals["links"] + totals["dynamic_links"]} 次连线触发。'
             '逐帧事件、返回值、资源请求、屏幕模式、渲染相机及已保存对象的世界矩阵、可见性、参数、行为标志、组成员和数据表一致。三关配置和低内存配置各有五个 Sky_C 贴图请求未解析，逐侧核对了名称和顺序。另在指定回放中把片头媒体、音乐、天空贴图或教程文本映射到不可读路径。'
             f'其中运行时副本执行 {totals["dynamic_nodes"]} 次、触发连线 {totals["dynamic_links"]} 次，'
             '只核对事件、对象类别和执行时的行为标志，不计入源码覆盖。', '',
             f'从 `base.cmo` 默认场景启动，运行 1,600 帧，自动加载 {len(startup)} 份文档。'
             '两侧使用相同的只读资源、固定时钟和按键序列。'
             f'另对 {len(hosts)} 份机关、球和声音文档分别运行 16 帧。'
             '宿主加载第一关依赖，绑定木球和位置对象，按组名表创建 DepthTest，先激活初始化脚本，第三帧激活其余脚本。'
             '这些场景未覆盖完整关卡、渲染和物理交互。', '',
             f'默认启动和上述 {len(hosts)} 个宿主场景均无执行错误。另从菜单分别进入 13 关，每关重新启动并运行 2,300 帧。'
             '对后续关卡，在引擎内存中模拟已有进度。第 13 关通过宿主拾取回调选中额外关卡。'
             '按执行顺序确认开始关卡、进入游戏、暂停、打开暂停菜单和恢复，'
             f'合计覆盖 {len(loaded)} 份工程文档（含入口）。表中加载数不含入口。', '', *level_table, '',
             f'13 关合计，原件与重编译侧各有 {sum(level_errors.values())} 次异常返回。逐次核对帧号、节点、返回码和当时的输入。'
             '根据关卡保存的组名核对机关加载列表和空组引用。新的异常位置、参数或超出原件基线的次数都会使测试失败。', '',
             *error_table, '',
             '组迭代器的异常均对应关卡未声明的组。菜单宿主停用后，`TT Sky` 仍执行一次，具名网格还在。'
             '机关音量控制的两个实体有效，声音输入为空。第一关未找到 `Interface_Bonus` 贴图。'
             '第 13 关的 `Music_thunder` 已存在，但播放节点的目标尚未绑定。'
             '这些返回在两侧一致，仍计入异常。', '',
             '### 菜单、关卡重开与跨关交互', '',
             '按脚本激活顺序、消息帧和存档时机检查实际路径。宿主提供鼠标拾取、按键和球的位置。'
             '球的位置取自教程、第二、三、八和第十二关导出的对象变换。物理宿主注入碰撞、接触和分离样本，'
             '声音图按实际材质与接触延时响应。教程坠落由宿主发送 Ball Off。'
             '旧存档从临时副本中去掉整张附加关卡表，分别核对缺表、升级保存后重读和写入拒绝。'
             '其余触发判断、复活、计分与结算由原处理器执行。'
             '每次写入分别比较两侧数据库字节。产生存档的路径各自从新引擎启动，'
             '核对选项与第二关前十名成绩，含新增的 2,057 分。原始数据库保持只读。', '',
             *replay_table, '',
             f'交互场景另有 {totals["errors"] - sum(level_errors.values())} 次配对异常，按当前关卡分开检查。主菜单关闭云层时缺少 SkyLayer。重开或退出时，Gameplay_Sky 已停用，TT Sky 仍执行一次。随后 Hide 收到启动时缓存的空目标，此时 SkyLayer 已存在。对这些返回分别核对场景、帧、节点、原型、返回码与输入。'
             '以上结果不验证图形显示、连续物理模拟或其他输入顺序。', '',
             '### 原处理器覆盖', '',
             f'跨文件触发 {totals["project"]} 个处理器，新增 {totals["combined"]-totals["single"]} 个。'
             f'按文件和原生连线组去重后合计 {totals["combined"]}/{totals["handlers"]} 个。', '', *table, '',
             f'单文件的 {count} 次异常中，有 {count-len(remaining)} 次对应的同一文件、同一节点在跨文件运行中成功返回过。'
             '两种测试的输入和激活顺序不同，此计数不能证明每次异常都已消除。', '',
             '| 积木 | 单文件异常次数 | 对应节点跨文件成功过 | 未观察到成功 |', '|---|---:|---:|---:|']
    for guid in sorted({g for g, _ in failures}):
        yes, no = failures[guid, True], failures[guid, False]
        lines.append(f'| `{blocks.get(guid, guid)}` | {yes+no} | {yes} | {no} |')
    if remaining:
        lines += ['', '未观察到成功的单文件异常按保存 ID 列出。', '',
                  '| 文档 | 脚本 | 帧 | 节点 | 返回码 | 积木 |', '|---|---:|---:|---:|---:|---|']
        for name, script, frame, node, code, guid in remaining:
            lines.append(f'| `{name}` | {script} | {frame} | {node} | {code} | `{blocks.get(guid, guid)}` |')
    return lines + breakdown


def main():
    args = argparse.ArgumentParser(description=__doc__)
    for name in ('cli', 'root', 'report', 'data-dir', 'library'):
        args.add_argument('--' + name, type=Path, required=True)
    args.add_argument('--dispatch', type=Path, help='test_nmf_document_dispatch executable')
    args.add_argument('--project', action='store_true', help='compare Ballance startup and hosted level scripts')
    opts = args.parse_args()
    if opts.project and not opts.dispatch:
        args.error('--project requires --dispatch')
    root = opts.root.resolve()
    paths = sorted(p for p in root.rglob('*') if p.is_file() and
                   p.suffix.lower() in ('.cmo', '.nmo', '.vmo'))
    if not paths:
        args.error('no documents found')
    cli = [opts.cli.resolve(), '--data-dir', opts.data_dir.resolve(), '--library', opts.library.resolve()]
    dispatch = [opts.dispatch.resolve(), opts.data_dir.resolve()] if opts.dispatch else None
    coverage = {p: {} for p in paths}
    with tempfile.TemporaryDirectory(prefix='nmf-project-') as tmp:
        rebuilt = {p: Path(tmp) / p.relative_to(root) for p in paths} if opts.project else {}

        def audit(path):
            return check(cli, path, dispatch, rebuilt.get(path), coverage[path] if opts.project else None)

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(audit, paths))
        ledger = opts.report.with_name(opts.report.stem + '-handlers.tsv')
        project_lines = project_audit(dispatch, root, rebuilt, coverage, ledger) if opts.project else []
    versions = Counter(r[1] for r in results)
    totals = sum((r[3] for r in results), Counter())
    manager_count = sum(r[4] for r in results)
    lifted = sum((r[7] for r in results), Counter())
    lines = [
        '# Ballance 文档独立重建检查', '',
        f'共 {len(paths)} 份，格式分布为 ' +
        '、'.join(f'v{k} 共 {v} 份' for k, v in sorted(versions.items())) +
        f'。其中 {sum(r[2] for r in results)} 份使用压缩，共 {sum(totals.values())} 条对象声明。',
        f'`--objects` 普通源码、全部符号改名后的源码、`--objects --lift` 和 `--records` 分别通过 {len(paths)} 份。',
        f'其中 {sum(bool(r[7]["script"]) for r in results)} 份包含脚本，共 {lifted["script"]} 个脚本、'
        f'{lifted["graph"]} 个子图、{lifted["node"]} 个原生节点、{lifted["groups"]} 个处理器、'
        f'{lifted["flow"]} 条 flow、{lifted["link"]} 条 link、{lifted["wire"]} 条 wire。'
        f'{lifted["choices"]} 张选择表含 {lifted["case"]} 个整数分支。所有图共覆盖 {lifted["routes"]} 条原生边。', '',
        f'共 {lifted["visibility"]} 个 Show / Hide 节点，其中 {lifted["visibility_named"]} 个名称含目标或角色。'
        f'在 {lifted["visibility_files"]} 份文档中重命名这些节点并更新引用，独立首编仍逐字节一致。', '',
        f'含脚本的 {lifted["edited"]} 份还分别在原有脉冲上增加一个处理器并为原宿主增加一个有状态脚本。'
        '编辑结果再次导出后，均可在空目录首次重建，快照和字节与编辑结果一致。', '',
        '先用 `--objects` 独立导出，确认没有侧车和原件锚点。普通源码、改名版与脚本提升版分别在空目录内仅用 '
        '`compile --new` 首编，重载比较快照并逐字节比较原件。三次通过后才生成原生记录版，'
        '核对各类对象数量，再单独重建。任何一步失败都会停止生成本报告。', '',
        '普通声明的数值字段包括文件身份、版本、压缩设置和保存标志。资源及参数自身的二进制值和'
        '无法按 UTF-8 解码的原名可保留字节。不会将完整对象或管理器状态块写入普通声明。', '',
        f'{len(paths)} 份文档还按文件身份修改对象名称，与独立编辑普通源码的首次编译结果逐字节对照。'
        '反向编辑后均逐字节恢复原件。普通和提升两路的锚定无改动重编也均与原件逐字节一致。', '',
        f'对其中 {lifted["material_files"]} 份文档里的 {lifted["materials"]} 个材质，在保留原生数据块的同时批量修改漫反射与高光强度。'
        '结果与独立修改 v8 源码重建的文件逐字节一致，反向编辑后均恢复原件。', '',
        f'按文件各选最多一个不挂脚本的未引用对象和一个被引用对象。'
        f'{lifted["delete_matched"]} 份可删除样本与直接移除源码声明的重建结果逐字节一致，'
        f'{lifted["delete_refused"]} 份引用冲突样本均被拒绝。两组可重叠。', '',
        f'另做了 {manager_count} 次按 GUID 选择管理器的原值写回，文件字节均保持不变。'
        '依赖列按类别数/GUID 数列出，摘要取 SHA-256 的前 12 位。', '',
        '| 相对路径 | SHA-256 | 对象 | Behavior/Link | ParameterOut | Mesh/Group | 管理器 | 依赖 | 普通首编 | 改名首编 | 脚本/处理器 | 提升首编 | 记录首编 |',
        '|---|---|---:|---:|---:|---:|---:|---:|---|---|---:|---|---|']
    for path, (digest, _, _, classes, managers, groups, deps, stats) in zip(paths, results):
        lines.append(f'| `{path.relative_to(root).as_posix()}` | {digest} | {sum(classes.values())} | '
                     f'{classes[8]}/{classes[6]} | {classes[3]} | {classes[32]}/{classes[23]} | '
                     f'{managers} | {groups}/{deps} | 一致 | 一致 | '
                     f'{stats["script"]}/{stats["groups"]} | 一致 | 一致 |')
    if opts.dispatch:
        lines += ['', '## 原有脚本执行对照', '',
                  f'分别从原件和独立提升首编产物创建引擎，逐个激活 {lifted["scripts"]} 个原有脚本。'
                  f'每个入口运行 4 帧，每帧 16 毫秒，第二帧按下空格，第三帧松开。{lifted["active"]} 个入口均有连线触发。'
                  f'{lifted["frames"]} 对帧内共观察到 {lifted["executions"]} 次执行和 {lifted["links"]} 次即时或到达的连线。'
                  '逐事件顺序、返回值、行为标志、参数值和数据表内容全部一致。', '',
                  f'按原生连线身份和绑定宽度去重，实际触发 {lifted["hits"]}/{lifted["groups"]} 个原有处理器。'
                  f'启用 Terratools 的文档有 {lifted["tt"]} 份，启用 Physics 的有 {lifted["physics"]} 份。'
                  f'{lifted["clean"]} 个脚本入口未遇到未注册积木或执行错误。', '',
                  f'单文件环境下，两侧各记录 {lifted["unknown"]} 次未注册积木事件、'
                  f'{lifted["errors"]} 次异常返回或操作错误，其中宿主错误 {lifted["owner"]} 次、参数错误 {lifted["parameter"]} 次。'
                  '这些事件也逐项比较，不能据此认定外部插件或完整游戏已运行。', '',
                  '| 文档 | 触发处理器 / 总数 | 无错误入口 / 总数 | 宿主错误 | 参数错误 | 未注册积木 |',
                  '|---|---:|---:|---:|---:|---:|']
        for path, result in zip(paths, results):
            stats = result[7]
            if stats['script']:
                lines.append(f'| `{path.relative_to(root).as_posix()}` | {stats["hits"]}/{stats["groups"]} | '
                             f'{stats["clean"]}/{stats["script"]} | {stats["owner"]} | '
                             f'{stats["parameter"]} | {stats["unknown"]} |')
        lines += project_lines
        lines += ['', '## 新增脚本执行对照', '',
                  f'{lifted["driven"]} 份文档分别重载编辑产物及再次独立回编的产物，在原有宿主上只启动新增的 '
                  '`AuditCounter`，各跑 4 帧。每帧对照解释器，第二帧触发一次 Done，其他帧均不触发。']
    lines += ['', '## 按类计数', '', '| 类 | 数量 |', '|---|---:|']
    lines += [f'| `{CLASSES[k]}` | {totals[k]} |' for k in sorted(totals)]
    lines += ['', '## 复查', '', '```sh',
              'python3 tests/document_inventory.py --cli "$cli" --root ../Ballance --library library \\',
              ('    --dispatch "$build/tests/test_nmf_document_dispatch" ' if opts.dispatch else '    ') +
              ('--project ' if opts.project else '') + '--data-dir "$NMO_DATA_DIR" --report docs/ballance-document-coverage.md', '```']
    opts.report.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(*lines[2:6])


if __name__ == '__main__':
    main()
