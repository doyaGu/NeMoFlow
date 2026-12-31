"""Independent edits must select an edge in its owner and preserve physical state."""
import hashlib
import json
import os
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory

from test_contracts import invoke

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from nmf_unbind import standalone  # noqa: E402


def activation_order():
    # The generated activation contract must not reorder source lines or
    # fold a path that is delayed into an immediate fan-out.
    text = """script Example for &level {
    in start;
    in other;
    out done;
    start -> a.in["Enable"] -> done;
    other -> x;
    start -> y delay visits(2);
    start -> b.in[0] as last;
}
document {
    script_bindings: [
    ];
}
"""
    view = standalone(text)
    assert view.splitlines()[:8] == text.splitlines()[:8]
    assert view.count('activation ') == 1
    assert 'activation start: a.in["Enable"] < b.in[0];' in view
    for bad, reason in [
            (text.replace('b.in[0]', 'a.in["Enable"]'), 'repeated activation target'),
            (text.replace('script_bindings: [', 'script_bindings: [{current_delay: -1, initial_delay: 2},'),
             'saved countdown')]:
        try:
            standalone(bad)
        except ValueError as exc:
            assert reason in str(exc), exc
        else:
            raise AssertionError('lost a physical edge dependency')


def managed(folder, cli, unit, data):
    os.environ['NMO_DATA_DIR'] = data
    library = Path(__file__).resolve().parents[1] / 'library'

    def run(*args, **kw):
        return invoke(cli, '--library', library, *args, **kw)

    def raw(doc):
        out = folder / 'inspect.nmf'
        run('decompile', '--objects', doc, '-o', out)
        return out.read_text()

    source = folder / 'base.nmf'
    source.write_text("""script Main {
        in Start; out End;
        node Source: Nop;
        graph Target { in a; out b; a -> b; }
        Start -> Source;
        Source -> Target delay visits(2) as fast;
        Source -> Target delay visits(2) as slow;
        Target -> End;
    }""")
    base = folder / 'base.nms'
    run('compile', '--new', source, '-o', base)
    original = raw(base)
    # Both physical edges have the same end points and period, not the same ID.
    ids = re.findall(r'BehaviorLink \{\s+id: (\d+);\s+name: "";\s+connection: \{current_delay: 2,', original)
    assert len(set(ids)) == 2
    edit = folder / 'bridge.nmf'
    bridge = """overlay Edit for script("Main") {
        ref src: node<Nop> = path("Source");
        ref dst: graph = path("Target");
        ref old: edge = edge(src.out[0], dst.in[0]ASSERT); delete old;
        graph bridge {
            in Activate; out Done; node relay: Nop;
            Activate -> relay.in[0]; relay.out[0] -> Done;
        }
        src.out[0] -> bridge.in[0]; bridge.out[0] -> dst.in[0];
    }"""
    for assertion, reason in [('', 'ambiguous edge'), (', initial_delay:2', 'ambiguous edge'),
                              (', file_id:4294967295', 'no edge matches'),
                              (f', file_id:{ids[0]}, current_delay:-2', 'no edge matches')]:
        edit.write_text(bridge.replace('ASSERT', assertion))
        bad = folder / 'bad.nms'
        assert reason in run('compile', edit, base, '--managed', '-o', bad, success=False)
        assert not bad.exists()
    source.write_text(original.replace('current_delay: 2', 'current_delay: 65534', 1))
    signed = folder / 'signed.nms'
    run('compile', '--new', source, '-o', signed)
    # Recreate the preimage from a relocated package in a different
    # compiler entry point. No edit source or original map travels with it.
    sealed = folder / 'preimage.nmfp'
    run('decompile', '--objects', '--lift', signed, '-o', sealed)
    isolated = folder / 'replay-base'
    isolated.mkdir()
    moved = sealed.rename(isolated / 'moved.nmfp')
    for i, assertion in enumerate([f', initial_delay:2, file_id:{ids[0]}, current_delay:-2',
                                   ', current_delay:-2', f', file_id:{ids[1]}']):
        edit.write_text(bridge.replace('ASSERT', assertion))
        patch = folder / f'edit{i}.patch.json'
        out = folder / f'new{i}.nms'
        run('compile', edit, signed, '--managed', '-o', out, '--emit-patch', patch)
        assert 'current_delay: 65534, initial_delay: 2' in raw(out)
        again = folder / f'again{i}.nms'
        assert 'region reused' in run('compile', edit, out, '--managed', '-o', again)
        assert again.read_bytes() == out.read_bytes()
        edit.unlink()
        replay = folder / f'replay{i}.nms'
        clean = isolated / f'clean{i}.nms'
        invoke(unit, 'compile', '--library', library, '-o', clean, moved)
        assert clean.read_bytes() == signed.read_bytes()
        run('apply-patch', patch, clean, '-o', replay)
        assert replay.read_bytes() == out.read_bytes()
        for wrong in (base, replay):
            assert 'E_FLOW_PATCH' in run('apply-patch', patch, wrong, '-o', bad, success=False)
            assert not bad.exists()
        edit.write_text('overlay Edit for script("Main") { delete region "bridge"; }')
        restored = folder / f'restored{i}.nms'
        run('compile', edit, replay, '--managed', '-o', restored)
        assert restored.read_bytes() == signed.read_bytes()
    assert (folder / 'new0.nms').read_bytes() == (folder / 'new1.nms').read_bytes()
    assert (folder / 'new0.nms').read_bytes() != (folder / 'new2.nms').read_bytes()

    # Binding the original input and output is distinct from adding a
    # second delay. Never silently overwrite the boundary with its preimage.
    anchored = bridge.replace('ASSERT', ', current_delay:-2')
    edit.write_text(anchored.replace('bridge.in[0];', 'bridge.in[0] delay visits(3);'))
    assert 'boundar' in run('compile', edit, signed, '--managed', '-o', bad, success=False)
    assert not bad.exists()

    # Private ledger reopens resolved pulse *and data* connections. Change
    # one of two parallel paths and replay that exact delta without sources.
    body = anchored.replace('node relay: Nop;', 'local x:int=1; local y:int=0; node relay:Identity(x) writes y;')
    body = body.replace('Activate -> relay.in[0];',
                        'Activate -> relay.in[0] delay visits(3) as fast; '
                        'Activate -> relay.in[0] delay visits(5) as slow;')
    edit.write_text(body)
    prior = folder / 'prior.nms'
    run('compile', edit, signed, '--managed', '-o', prior)
    edit.write_text(body.replace('visits(3)', 'visits(6)'))
    patch = folder / 'change.patch.json'
    updated = folder / 'updated.nms'
    log = run('compile', edit, prior, '--managed', '--emit-patch', patch, '-o', updated)
    assert '1 changed, 0 created, 0 deleted' in log, log
    edit.unlink()
    replay = folder / 'changed.nms'
    run('apply-patch', patch, prior, '-o', replay)
    assert replay.read_bytes() == updated.read_bytes()
    exact = raw(replay)
    for n in (5, 6):
        assert f'current_delay: {n}, initial_delay: {n}' in exact
    assert 'current_delay: 65534, initial_delay: 2' in exact


def countdown(folder, cli):
    def run(*args, **kw):
        return invoke(cli, '--library', Path(__file__).resolve().parents[1] / 'library', *args, **kw)

    def dump(doc, *args):
        out = folder / 'view.nmf'
        run('decompile', '--objects', *args, doc, '-o', out)
        return out.read_text()

    source = folder / 'two.nmf'
    source.write_text("""script Choices {
        in x; out y; node timer:Nop;
        x -> timer.in[0] delay visits(2) as fast;
        x -> timer.in[0] delay visits(4) as slow;
        timer.out[0] -> y;
    }""")
    base = folder / 'two.nms'
    run('compile', '--new', source, '-o', base)
    original = dump(base)
    work = folder / 'relocated'
    work.mkdir()
    for current, initial in [(-32768, -1), (32767, 0), (0, 1), (-2, 5), (1, 2)]:
        source.write_text(original.replace('current_delay: 2, initial_delay: 2',
                          f'current_delay: {current & 65535}, initial_delay: {initial & 65535}'))
        old = folder / 'old.nms'
        run('compile', '--new', source, '-o', old)
        lifted = dump(old, '--lift')
        assert 'script choices' in lifted and 'delay visits(4)' in lifted
        expected = old.read_bytes()
        old.unlink()
        edit = work / 'fresh.nmf'
        edit.write_text(lifted)
        out = folder / 'rebuilt.nms'
        run('compile', '--new', edit, '-o', out)
        assert out.read_bytes() == expected
    changed = lifted.replace('visits(2)', 'visits(6)')
    for policy, result in [(None, None), ('guess', None), ('keep', 1), ('reset', 6)]:
        edit.write_text(changed if not policy else changed.replace('current_delay: 1,',
                        f'current_delay: 1, pending: "{policy}",'))
        dest = folder / f'policy-{policy}.nms'
        msg = run('compile', '--new', edit, '-o', dest, success=result is not None)
        if result is None:
            assert 'pending policy' in msg and not dest.exists(), msg
        else:
            raw = dump(dest)
            assert f'current_delay: {result}, initial_delay: 6' in raw
            assert 'current_delay: 4, initial_delay: 4' in raw


def schedule(folder, cli, unit, data):
    os.environ['NMO_DATA_DIR'] = data
    library = Path(__file__).resolve().parents[1] / 'library'
    assert invoke(cli, '--revision') == invoke(unit, '--revision') == '0.4\n'
    entry = folder / 'order.nmf'
    out = folder / 'order.nms'
    seed = """script Dispatch { in start; out done;
        local amount: int = 4;
        node a: Nop; node b: Nop;
        start -> a; start -> b; a -> done delay visits(2);
    }"""
    entry.write_text(seed)
    cmd = [unit, 'compile', '--library', library, '-o', out]
    invoke(*cmd, entry)
    original = out.read_bytes()
    key = invoke(unit, 'native-order', out).strip()
    assert re.fullmatch('[0-9a-f]{64}', key)
    assert invoke(unit, 'native-order', '--library', library, entry).strip() == key
    build = [*cmd, '--native-order', key]
    invoke(*build, entry)
    assert out.read_bytes() == original
    entry.write_text(seed.replace('= 4', '= 5'))
    invoke(*build, entry)
    edited = out.read_bytes()
    assert edited != original and invoke(unit, 'native-order', out).strip() == key
    for old, new in [('visits(2)', 'visits(3)'), ('int = 4', 'bool = true'),
                     ('start -> a; start -> b;', 'start -> b; start -> a;')]:
        entry.write_text(seed.replace(old, new))
        assert 'E_FLOW_SCHEDULE' in invoke(*build, entry, success=False)
        assert out.read_bytes() == edited
    entry.write_text('script S {in go; local x:int; node a:Identity(1) writes x; '
                     'node b:Identity(2) writes x; go -> [a,b];}')
    for args in (cmd, build):
        assert 'Pulse conflict' in invoke(*args, entry, success=False)
        assert out.read_bytes() == edited


def package(folder, cli, unit, data):
    os.environ['NMO_DATA_DIR'] = data
    library = Path(__file__).resolve().parents[1] / 'library'
    api = [cli, '--library', library]
    old = folder / 'sealed.nmfp'
    graph = folder / 'rebuilt.nms'
    expected = graph.read_bytes()
    invoke(*api, 'decompile', '--objects', '--lift', graph, '-o', old)
    assert {p.name for p in old.iterdir()} == {'component.nmf', 'manifest.json'}
    graph.unlink()
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        moved = old.rename(root / 'different.nmfp')
        out = root / 'result.nms'
        component = moved / 'component.nmf'
        manifest = moved / 'manifest.json'
        source = component.read_text()
        canonical = manifest.read_text()
        snapshot = json.loads(canonical)
        assert snapshot['target'] == hashlib.sha256(expected).hexdigest()
        assert snapshot['instances'] == [{'script': 'choices'}]
        assert snapshot['language'] == '0.4'
        assert snapshot['host'] == 'native'
        invoke(unit, 'check', '--library', library, '--profile', 'libnmo-message-v1', moved, success=False)
        owner = snapshot['owners'][0]
        assert [(e['current_delay'], e['initial_delay']) for e in owner['edges']] == [(1, 2), (4, 4), (0, 0)]
        assert owner['edges'][0]['from'] == owner['inputs'][0]
        assert owner['edges'][0]['to'] == snapshot['owners'][1]['inputs'][0]
        for cmd in [[*api, 'check', moved], [unit, 'check', '--library', library, moved]]:
            invoke(*cmd)
        builds = [[*api, 'compile', moved, '-o', out],
                  [unit, 'compile', '--library', library, '-o', out, moved]]
        for cmd in builds:
            invoke(*cmd)
            assert out.read_bytes() == expected
            out.unlink()

        def reject(reason='E_FLOW_PACKAGE'):
            for cmd in builds:
                error = invoke(*cmd, success=False)
                assert reason in error and not out.exists(), error

        component.unlink()
        reject('missing component')
        component.write_text(source)
        manifest.unlink()
        reject('missing manifest')
        for before, after in [('version":2', 'version":3'), ('exact-v2', 'exact-v3'),
                              (snapshot['rules'], '0' * 64), (snapshot['effects'], '0' * 64),
                              (next(iter(snapshot['catalog'].values())), '0' * 64),
                              ('"current_delay":1', '"current_delay":0'),
                              ('"inputs":[2]', '"inputs":[3]'),
                              ('"id":7,', '"id":8,')]:
            mutated = canonical.replace(before, after, 1)
            assert mutated != canonical, before
            manifest.write_text(mutated)
            reject()
        manifest.write_text(canonical)
        for before, after in [('position: [80, 40]', 'position: [90, 40]'),
                              ('current_delay: 1,', 'current_delay: 0,')]:
            mutated = source.replace(before, after, 1)
            assert mutated != source
            component.write_text(mutated)
            reject()
        component.write_text(source)
        for protected in (manifest, component):
            invoke(*api, 'compile', moved, '-o', protected, success=False)
        assert manifest.read_text() == canonical and component.read_text() == source
        # Editing the module independently does not reuse the stale package seal.
        renamed = root / 'fresh.nmf'
        renamed.write_text(source.replace('timer', 'relay').replace('"relay"', '"timer"'))
        invoke(unit, 'compile', '--library', library, '-o', out, renamed)
        assert out.read_bytes() == expected


if __name__ == '__main__':
    activation_order()
    with TemporaryDirectory() as tmp:
        managed(Path(tmp), *sys.argv[1:])
        countdown(Path(tmp), sys.argv[1])
        schedule(Path(tmp), *sys.argv[1:])
        package(Path(tmp), *sys.argv[1:])
