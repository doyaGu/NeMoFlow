"""Exercise the retail documents with the frozen M0 tools and current build.

Run with the Ballance directory, M0 toolchain directory and candidate build
directory, followed by the libnmo data directory. An optional final path
points to file-document-model from the frozen build. Work on copies only.
No proprietary assets or reports are stored.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from document_inventory import run_project
from document_replay import PAUSED, SETTINGS, check_database, level_positions
from document_standalone import unbound


def run(cmd, *args, error=None, stdin=None):
    result = subprocess.run([*cmd, *args], text=True, input=stdin, capture_output=True, timeout=300)
    if error:
        assert result.returncode == 2 and error in result.stderr, (args, result.stderr[:500])
    elif result.returncode:
        raise RuntimeError((args, result.stderr[:500]))
    return result.stdout


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def ledger(path):
    state = json.loads(Path(str(path) + '.flow-map.json').read_text())
    del state['generation']
    return state


def bridge(cli, base, root, destination, old):
    host, delay, stem = ('on', 'delay', 'baseline') if old else ('for', 'initial_delay', 'current')
    source, patch = Path(stem + '.nmf'), Path(stem + '.patch.json')
    result, replay = Path(stem + '.nmo'), Path(stem + '.again.nmo')
    source.write_text(f'''@[base_sha256: "{digest(base)}"]
overlay Edit {host} script(file_id: {root}) {{
    ref src: graph = path(["Init"]);
    ref dst: graph = path(["{destination}"]);
    ref old: link = edge(src.out[0], dst.in[0], {delay}: 0, current_delay: 0);
    delete old;
    graph bridge {{
        in Activate; out Done;
        node relay: Nop {{ in In; out Out; }}
        link Activate -> relay.in[0]; link relay.out[0] -> Done;
    }}
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
}}
''')
    run(cli, 'compile', source, base, '--managed', '-o', result, '--emit-patch', patch)
    manifest = json.loads(patch.read_text())
    assert manifest['origin_sha256'] == manifest['base_graph_sha256'] == digest(base)
    assert manifest['target_graph_sha256'] == digest(result) != digest(base)
    assert len(manifest['operations']) == 1 and manifest['operations'][0]['action'] == 'upsert'
    run(cli, 'apply-patch', patch, base, '-o', replay)
    assert digest(result) == digest(replay) and ledger(result) == ledger(replay)
    return replay


def anchored(old, cli, base, before, after):
    # Apply pending edits with their own token map. Check against the same
    # edit made independently in a fresh candidate export.
    for cmd, stem in ((old, 'old'), (cli, 'fresh')):
        source = Path(stem + '.nmf')
        run(cmd, 'decompile', base, '-o', source)
        text = source.read_text()
        assert before in text
        source.write_text(text.replace(before, after, 1))
        run(cmd, 'check', source, base)
        run(cmd, 'compile', source, base, '-o', stem + '.nmo')
    assert digest(Path('old.nmo')) == digest(Path('fresh.nmo')) != digest(base)
    run(cli, 'decompile', 'old.nmo', '-o', 'migrated.nmf')
    assert after in Path('migrated.nmf').read_text()
    run(cli, 'compile', 'migrated.nmf', 'old.nmo', '-o', 'migrated.nmo')
    assert digest(Path('migrated.nmo')) == digest(Path('old.nmo'))


def rebuild(cli, src, error=None):
    Path('only.nmf').write_text(src)
    run(cli, 'compile', '--new', 'only.nmf', '-o', 'new.nmo', error=error)
    if not error:
        return digest(Path('new.nmo'))


def choices(cli, source, node, labels, expected):
    # Expand the first emitted choice back to physical ports. Another
    # script can contain a different switch under the same local name.
    match = re.search(r'^        flow ' + node + r' \{\n(.*?)^        \}', source, re.M | re.S)
    assert match, node
    arms = re.findall(r'case (-?\d+) -> (.*?);', match[1])
    assert [int(label) for label, _ in arms] == list(labels)
    default = re.search(r'default -> (.*?);', match[1])[1]
    assert (default == '_') == (node == 'switchOnParameterActiveRow')
    ports = [f'flow {node}.out[{i}] -> {dest};' for i, (_, dest) in enumerate(arms, 1) if dest != '_']
    if default != '_':
        ports.append(f'flow {node}.out[0] -> {default};')
    assert rebuild(cli, source[:match.start()] + '\n'.join(ports) + source[match.end():]) == expected
    broken = re.sub(r'case -?\d+ ->', 'case 88 ->', match[0], count=1)
    rebuild(cli, source.replace(match[0], broken, 1), 'case does not match')


def partial_menu(cli, source):
    instance = 'instance: &menuMain.mainMenu.keyboard,'
    records = source.split(instance, 1)[1].split('routes: [', 1)[1].split(']', 1)[0]
    rows = re.findall(r'\{([^}]+)\}', records)
    start = next(i for i, row in enumerate(rows) if 'id: 637,' in row)
    assert 'width: 18,' in rows[start] and 'id: 626,' in rows[start + 18]
    members = [re.search(r'symbol: (&\w+)', row)[1] for row in rows[start:start + 18]]
    intent = ('replacements: [{group:' + members[0] + ', members:[' + ','.join(members)
              + '], handler:"forward"}],')
    a = source.index('            flow getRowCount.out[0] -> subtract2.in[0];')
    b = source.index('\n        }', a)
    lines = re.split(r'\n(?=            (?:link|flow) )', source[a:b])
    assert len(lines) == len(rows)
    # The six visible down-key connections belong to an eighteen-edge group.
    down = rows[start + 6:start + 12]
    assert [int(re.search(r"id: ([0-9]+)", row)[1]) for row in down] == [622, 639, 623, 629, 628, 633]
    removed = {int(re.search(r"order: ([0-9]+)", row)[1]) for row in down}
    body = '\n'.join(line for i, line in enumerate(lines) if i not in removed)
    edited = source[:a] + 'on input as forward { emit output; }\n' + body + source[b:]
    rebuild(cli, edited, 'Missing active route')
    rebuild(cli, edited.replace(instance, instance + intent, 1), 'already consumed or retired')


def check_pins(old, cli, dispatch, fixtures):
    # Let the old binder, including its via and operand checks, establish
    # the preimage. Never infer an activation from a pin read in 0.2.
    base = fixtures / 'native.tree.nmo'
    named = (fixtures / 'native.pin_form.nmf').read_text()
    numbered = named
    for pin, index in [('Value', 0), ('Condition', 0), ('Test', 0), ('Left', 0), ('Right', 1)]:
        numbered = numbered.replace(f'pin["{pin}"]', f'pin[{index}]')
    for source in ((fixtures / 'native.tree.readable.nmf').read_text(), named, numbered,
                   (fixtures / 'native.mixed_pins.nmf').read_text()):
        assert rebuild(old, source) == digest(base)
        run(cli, 'decompile', '--objects', '--lift', 'new.nmo', '-o', 'pins.nmf')
        text = Path('pins.nmf').read_text()
        assert 'writes saved;' in text and 'as computedOutput;' in text
        assert len(re.findall(r'^    (flow|link) ', text, re.M)) == 9
        assert all(f'object "logic.{slot}"' in text for slot in ('left', 'right', 'saved'))
        assert rebuild(cli, text) == digest(base)
        run(dispatch, 'new.nmo', 'original')
        trace = run(dispatch, base, 'original', 'new.nmo')
        assert 'links=5 executions=5' in trace and 'errors=0' in trace
        rebuild(cli, unbound(text), 'writes requires a Local or graph output')
    rebuild(old, named.replace('add.pin["Right"]', 'add.pin["Left"]'), 'expected operand')


def project(root, work, cli, dispatch):
    entities = root / '3D Entities'
    docs = [root / 'base.cmo'] + sorted(p for p in entities.rglob('*') if p.suffix.lower() in ('.nmo', '.cmo'))
    # Change exactly two modules between the two players.
    rebuilt = {}
    for path in docs:
        rebuilt[path] = work / path.stem / 'new.nmo' if path.name in ('Menu.nmo', 'Gameplay.nmo') else path
    points = {}
    for path in ('Level/Level_02.NMO', 'Tutorial.nmo'):
        run(cli, 'decompile', '--objects', entities / path, '-o', 'points.nmf')
        points.update(level_positions(Path('points.nmf').read_text()))
    for mode, case in (('menu', SETTINGS), ('gameplay', PAUSED)):
        result, _ = run_project(dispatch, root, rebuilt, mode, docs, points, case)
        assert not result.returncode, result.stderr[:500]
        trace = result.stdout
        check_database(case, trace)
        stats = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', trace)}
        assert stats['frames'] == case.frames and stats['missing'] == stats['unresolved'] == 0
        fired = {docs[int(i)].name for i in re.findall(r'^pulse (\d+) ', trace, re.M)}
        assert 'Menu.nmo' in fired and (mode == 'menu' or 'Gameplay.nmo' in fired)
        print(mode, trace.splitlines()[-1], flush=True)


def check(directory, tools, build, data, fixtures=None):
    dispatch = [build / 'tests/test_nmf_document_dispatch', data]
    old = [tools / 'cli/nemoflow', '--library', tools / 'library', '--data-dir', tools / 'share/libnmo/data']
    cli = [build / 'cli/nemoflow', '--library', Path(__file__).resolve().parents[1] / 'library',
           '--data-dir', data]
    if fixtures:
        check_pins(old, cli, dispatch, fixtures)
    work = Path.cwd()
    for name in ('Menu', 'Gameplay', 'Sound'):
        (work / name).mkdir()
        os.chdir(work / name)
        base = directory / '3D Entities' / (name + '.nmo')
        run(cli, 'decompile', '--objects', '--lift', base, '-o', 'lift.nmf')
        text = Path('lift.nmf').read_text()
        assert rebuild(cli, text) == digest(base)
        stats = run(dispatch, base, 'original', 'new.nmo')
        print(name, stats.splitlines()[-1], flush=True)
        free = unbound(text)
        rebuild(cli, free, 'Pulse conflict')
        if name == 'Sound':
            for i in range(1, 4):
                assert f'musicInit.musicAtmo{i}Sound' in free
            continue
        if name == 'Menu':
            graph = free.split('            graph secureKey2 {', 1)[1].split('\n            }', 1)[0]
            rebuild(cli, 'script Test { graph secureKey2 {' + graph + '\n} }', "access 'Key State'")
            partial_menu(cli, text)
            choices(cli, text, 'switchOnParameterActiveRow', range(5), digest(base))
            inputs = 'choice 333 0 1\nchoice 333 4 5\nchoice 333 42 0\n'
            root, dest = 8324, 'Text'
            edit = 'local B: int = 0;', 'local B: int = 1;'
        else:
            choices(cli, text, 'switchOnParameterResetType', (1, 2), digest(base))
            inputs = 'choice 6115 0 0\nchoice 6115 1 1\nchoice 6115 2 2\n'
            root, dest = 5047, 'LevelInfo'
            edit = 'local "StonePieses used?": bool = false;', 'local "StonePieses used?": bool = true;'
        assert rebuild(cli, text) == digest(base)
        assert run(dispatch, base, 'routes', 'new.nmo', stdin=inputs) == inputs
        anchored(old, cli, base, *edit)
        before = bridge(old, base, root, dest, True)
        after = bridge(cli, base, root, dest, False)
        assert digest(before) == digest(after)
        run(dispatch, before, 'original', after)
        drop = f'@[base_sha256: "{digest(base)}"]\noverlay Edit for script(file_id: {root}) {{ delete region "bridge"; }}'
        Path('drop.nmf').write_text(drop)
        run(cli, 'compile', '--managed', 'drop.nmf', after, '-o', 'restored.nmo',
            '--emit-patch', 'drop.patch.json')
        run(cli, 'apply-patch', 'drop.patch.json', after, '-o', 'replayed.nmo')
        assert digest(Path('replayed.nmo')) == digest(Path('restored.nmo')) == digest(base)
        assert ledger(Path('replayed.nmo')) == ledger(Path('restored.nmo'))
    project(directory, work, cli, dispatch)


if __name__ == '__main__':
    args = [Path(path).resolve() for path in sys.argv[1:]]
    cwd = Path.cwd()
    with tempfile.TemporaryDirectory() as temp:
        try:
            os.chdir(temp)
            check(*args)
        finally:
            os.chdir(cwd)
