"""Independent edits must select an edge in its owner and preserve physical state."""
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory

from test_contracts import invoke


def managed(folder, cli):
    def run(*args, **kw):
        return invoke(cli, '--library', Path(__file__).resolve().parents[1] / 'library', *args, **kw)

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
        clean = folder / f'clean{i}.nms'
        clean.write_bytes(signed.read_bytes())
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


if __name__ == '__main__':
    with TemporaryDirectory() as tmp:
        managed(Path(tmp), sys.argv[1])
