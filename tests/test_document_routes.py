"""Bound and independent compilation of the same physical pulse routes."""

from pathlib import Path
import re
import subprocess
import sys
import tempfile

import behavior_graphs
from document_standalone import execution, unbound

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from nmf_unbind import explicit_inputs, order_scripts, shared_storage, standalone, unnamed_inputs  # noqa: E402


def fixture():
    source = (Path(__file__).resolve().parents[1] / 'examples/native-document.nmf').read_text()
    routes = ', '.join(
        f'{{style:1, link:&{name}, from:&relay, out_index:0, out_type:13, points:[[{i},42]], '
        f'to:&relay, in_index:{int(i == 40)}, in_type:12}}'
        for name, i in [('last', 40), ('route', 39), ('first', 31)])
    layout = ('layout:[{node:&relay,style:512,index:1,position:[200,60],start:[20,30],height:100,color:0,'
              'routes:[' + routes + '],operations:[],comments:[],locals:[],local_styles:[],shared:[],'
              'shared_styles:[],shared_sources:[]}];')
    return (source.replace('flags: 2, links:', 'flags: 16402, compatible_class: 23, links:')
            .replace('name: "Pass";', 'name: "Pass"; ' + layout)
            .replace('links: [&route]', 'links: [&last,&route,&first]')
            .replace('outputs: [&finishPort]', 'outputs: [&finishPort,&otherPort]')
            .replace('object route:', """
object otherPort: BehaviorIO { id:27; name:"Other"; flags:2; }
object first: BehaviorLink { id:31; name:"";
    connection:{current_delay:0, initial_delay:0, from:&startPort, to:&finishPort}; }
object route:""")
            .replace('object score:', """
object last: BehaviorLink { id:40; name:"";
    connection:{current_delay:0, initial_delay:0, from:&startPort, to:&otherPort}; }
object score:"""))


def check(cli, dispatch, data, work):
    def run(*args, error=None):
        r = subprocess.run([*cli, *args], cwd=work, text=True, capture_output=True)
        if error:
            assert r.returncode == 2 and error in r.stderr, (args, error, r.stderr)
        elif r.returncode:
            raise RuntimeError((args, r.stderr))

    def compile_new(source, stem='candidate', error=None):
        (work / 'only.nmf').write_text(source)
        result = work / (stem + '.nmo')
        run('compile', '--new', 'only.nmf', '-o', result, error=error)
        return result

    def export(path, *args):
        run('decompile', '--objects', *args, path, '-o', 'view.nmf')
        return (work / 'view.nmf').read_text()

    # IDs need not be dense or sorted. Source order fixes physical positions,
    # and the declared node body replaces the prototype's default slots.
    root = Path(__file__).resolve().parents[1]
    old = (root / 'tests/bound_handler.nmf').read_text()
    hosted = """@[id: 2]
script Compute for &host {
    @[id: 3] in Run;
    @[id: 4] node n: "Bezier Progression" {
        @[id: 5] in trigger;
    }
    on Run as hit { emit n.in["trigger"]; }
}
""" + old.split('script Compute')[0] + 'document {' + old.split('document {')[1].split('script_bindings:')[0] + '}'
    assert compile_new(hosted).read_bytes() == compile_new(old, 'saved').read_bytes()
    for before, after, error in (
            ('id: 3', 'id: 0', 'positive 32-bit'),
            ('id: 5', 'id: 4', 'duplicate id'),
            ('@[id: 5] ', '', 'expected an id'),
            ('in trigger;', 'in other;', 'invalid child endpoint'),
            ('Bezier Progression', 'Missing Prototype', 'known prototype in the native catalog'),
            ('plugins: [];', 'plugins: []; script_bindings: [];', 'cannot be mixed')):
        compile_new(hosted.replace(before, after), error=error)

    original = (root / 'examples/native-document.nmf').read_text()
    # Physical edge, input, output and graph occupy one consecutive range
    # even though the saved repository visits the graph first.
    sequential = original.replace('id: 23;', 'id: 18;').replace('id: 26;', 'id: 19;').replace('id: 39;', 'id: 17;')
    sequential = sequential.replace('flags: 2, links:', 'flags: 16402, compatible_class: 23, links:')
    graph = compile_new(sequential, 'sequential')
    simple = export(graph, '--lift')
    assert 'in start;\n    out finish;' in simple and 'start -> finish delay visits(7) as delayFinish' in simple and 'edges:' in simple
    assert compile_new(simple).read_bytes() == graph.read_bytes()
    # File order follows the runs, independently of the script owner and
    # the declaration order. The final allocation ends at max_id.
    dense = sequential
    for i, key in enumerate([20, 18, 19, 17, 45, 48, 58, 60], 1):
        dense = dense.replace(f'id: {key};', f'id: {i};')
    dense = dense.replace('max_id: 65;', 'max_id: 8;')
    packed = compile_new(dense, 'dense')
    packed_view = export(packed, '--lift')
    assert '@[persist:' in packed_view and 'id_ranges:' not in packed_view
    assert compile_new(packed_view).read_bytes() == packed.read_bytes()
    reordered = dense.replace('id: 1;', 'id: 9;').replace('id: 4;', 'id: 1;').replace('id: 9;', 'id: 4;')
    split = compile_new(reordered, 'split')
    split_view = export(split, '--lift')
    assert 'id_ranges: [4, 2, 1, 5]' in split_view
    assert compile_new(split_view).read_bytes() == split.read_bytes()
    for view in (split_view, packed_view):
        try:
            standalone(view)
        except ValueError as error:
            assert "saved countdown" in str(error)
        else:
            raise AssertionError("an active countdown lost its exact binding")
    for invalid in ('[4, 2, 2, 5]', '[0]', '[9]', '[4, [1, 3]]'):
        compile_new(split_view.replace('[4, 2, 1, 5]', invalid), error='distinct allocation starts')
    direct = """@[persist: {id: 20, name: "Pass", inputs: [{id: 23, name: "Start"}], outputs: [{id: 26, name: "Finish"}],
    edges: [{id: 39, path: "queued", current_delay: 2, initial_delay: 7}]}]
@[behavior_state: {flags: 0x00000002}]
script Pass for &world {
    in Start;
    out Finish;
    Start -> Finish delay visits(7) as queued;
}
object score:""" + original.split('object score:')[1].replace('scripts: [&relay]', 'scripts: []')
    direct = direct.replace("document {", "document { id_ranges: [[20,20],[23,23],[26,26],[39,39],[45,45],[48,48],[58,58],[60,60]];")
    for current, initial in ((2, 7), (0, 0), (1, 23)):
        def changed(source):
            return source.replace('current_delay: 2', f'current_delay: {current}').replace(
                'initial_delay: 7', f'initial_delay: {initial}').replace(' delay visits(7)', f' delay visits({initial})' if initial else '')
        assert compile_new(changed(direct)).read_bytes() == compile_new(changed(original), 'saved').read_bytes()
    compile_new(direct.replace('id: 39', 'id: 45'), error='duplicate persistent object ID')
    compile_new(direct.replace('Start -> Finish', 'Finish -> Start'), error='unknown pulse, wrong direction')
    compile_new(direct.replace('initial_delay: 7', 'initial_delay: 32768'), error='signed 16-bit')

    # A child's controller may register before the parent. Do not invert
    # the parent's own script list to make the global order fit.
    scripts = ('@[name: "First"]\nscript first for &parent {\n}\n'
               'script second for &parent {\n}\nscript leaf for &child {\n}\n')
    bindings = ''.join(f'            index: {index},\n            instance: &{key},\n'
                       for index, key in enumerate(('leaf', 'second', 'first')))
    ordered = order_scripts(scripts, bindings)
    assert ordered.startswith('script leaf for &child {\n}\n@[name: "First"]\nscript first')
    assert ordered.endswith('script second for &parent {\n}\n')
    assert order_scripts(scripts, '') == scripts
    assert explicit_inputs('    node copy: Identity with { pin A: string = "x;y"; pout B: string; }') == [
        '    node copy: Identity with {', '        pin A: string = "x;y";', '        pout B: string;', '    }']

    # A structured named local can sit between two folded defaults.
    # No partial rewrite if even one saved source is unaccounted for.
    curve = '    local curve: "2D Curve" = {\n        points: []\n    };'
    mixed = ('script fade for &host {\n' + curve + '\n'
             '    node ramp: "Bezier Progression" with {\n'
             '        @[raw_name: "Duration"] pin Time: Time = 200ms;\n'
             '        pin A: float = 0;\n    }\n}')
    storage = ('            instance: &fade,\n'
               '            settings: {locals: [&aDefault, &curveCell, &durationDefault]},\n'
               '            instance: &fade.ramp,\n'
               '            settings: {pins: [{packed: &duration, constant: &durationDefault}, {packed: &a, constant: &aDefault}]}')
    original_slots = '{local: &fade.curve, parameter: &curveCell}' + storage
    restored = shared_storage(mixed, original_slots, storage)
    assert 'local rampA: float = 0;\n' + curve + '\n    local rampTime: Time = 200ms;' in restored
    assert '@[raw_name: "Duration"] pin Time: Time from rampTime;' in restored
    assert shared_storage(mixed, original_slots, storage.replace('&aDefault,', '&unrelated,')) == mixed

    wrapped = storage.replace('packed: &duration, constant:', '\n packed: &duration,\n constant:')
    assert shared_storage(mixed, original_slots.replace(storage, wrapped), wrapped) == restored

    # An undecodable label still occupies a physical pin. Its source is
    # the cell at the saved identity, even if the local uses another name.
    hidden = ('object unreadable: ParameterIn {\n    id: 2;\n    name: bytes"ff";\n'
              '    direct: {type: guid"5a5716fd-44e276d7", source: &cell};\n}\n'
              '{local: &fx.frame,\n parameter: &cell}')
    pins = {'fx.particles': 'pins: [&first, &unreadable, &last]'}
    assert unnamed_inputs(hidden, pins) == {'fx.particles': [(1, 'fx.frame')]}
    assert not unnamed_inputs(hidden.replace('&cell};', '&other};'), pins)

    # Case constants can be interleaved with other ordered storage.
    # Explicit slots let the switch read the original cells in label order.
    select = ('script choose for &host {\n    local n: int = 0;\n'
              '    node sw: "Switch On Parameter"(&selector, [2, 3]);\n}')
    supplies = ('{local: &choose.n, parameter: &number}\n'
                '{packed: &two, constant: &a}, {packed: &three, constant: &b}')
    ordered = shared_storage(select, supplies, {'choose': 'locals: [&b, &number, &a]',
                                                'choose.sw': 'pins: [&testInput, &two, &three]'})
    assert ordered.index('local swPin2: int = 3;') < ordered.index('local n:') < ordered.index('local swPin1: int = 2;')
    assert 'pin "Pin 1": int from swPin1;' in ordered and 'add pin "Pin 2": int from swPin2;' in ordered

    # With dense IDs the group registers after its dependencies. New
    # behaviors get fresh file IDs, independent of the table position.
    dense = compile_new("""document { format: 8; engine: 318906370; mode: 0; max_id: 80; product: 0; build: 0;
    compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 80; name: "Host"; members: []; }
@[name: "Level Controller"] script controller for &host {
    in start;
    out done;
    node forward: Nop;
    start -> forward -> done;
}
""", 'dense')
    dense_view = export(dense)
    graph = behavior_graphs.Graphs(dense_view)
    assert [kind for kind, _ in graph.objects.values()] == [
        'BehaviorIO', 'BehaviorIO', 'Behavior', 'BehaviorLink', 'BehaviorLink',
        'BehaviorIO', 'BehaviorIO', 'Behavior', 'Group']
    assert graph.fields(graph.scripts[0][1])['name'] == 'Level Controller'
    assert compile_new(dense_view, 'indexed').read_bytes() == dense.read_bytes()

    # An interface forwards a local to a nested consumer. Register the
    # value with that first reader, not when the interface is emitted.
    nested = """document { format: 8; engine: 318906370; mode: 0; max_id: 120; product: 0; build: 0;
    compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 120; name: "Host"; members: []; }
script controller for &host {
    in go;
    local initial: int = 7;
    graph nested(read seed: int = initial) {
        in start;
        pin sample: int from seed;
        local hi: float = 1;
        local lo: float = 0;
        local duration: Time = 300ms;
        node copy: Identity(sample);
        node linear: "Linear Progression" with {
            @[raw_name: "Duration"] pin Time: Time from duration;
            pin A: float from lo;
            pin B: float from hi;
        }
        start -> copy -> linear.in[0];
    }
    go -> nested.in[0];
}
"""
    for owner, limit, variant in [(120, 120, 'dense'), (1, 120, 'sparse'), (1, 1, 'grown')]:
        script = nested.replace('id: 120; name:', f'id: {owner}; name:').replace('max_id: 120;', f'max_id: {limit};')
        original = compile_new(script, variant + '-nested')
        graph = behavior_graphs.Graphs(export(original))
        order = list(graph.objects)
        shared, = [name for name in order if 'shared' in graph.fields(name)]
        interface = graph.fields(shared)['shared']['source'].name
        backing = graph.fields(interface)['direct']['source'].name
        assert order.index(backing) < order.index(shared) < order.index(interface)
        assert order.index('host') == (0 if variant != 'dense' else len(order) - 1)
        inner = graph.body('nested')
        links = [order.index(r.name) for r in inner['links']]
        assert links == sorted(links) and links[-1] < order.index(interface)

    lifted = export(original, '--lift')
    assert 'pout "pOut 0": int;' in lifted  # An unconsumed, specialized zero still has a type.
    assert 'pout Progression: percentage;' not in lifted  # Supplied by the prototype.
    assert compile_new(lifted, 'nested-bound').read_bytes() == original.read_bytes()

    # A release walks the owner's local list, not the input pins.
    # The lifted defaults are inlined in Duration/A/B order. Rebuilding
    # must still release B/A/Duration, even without any named local.
    recovered = standalone(lifted)
    assert 'script_bindings:' not in recovered
    free = compile_new(recovered, 'nested-free')
    restored = behavior_graphs.Graphs(export(free))
    pins = restored.body('linear')['pins']
    sources = [restored.fields(pin.name)['direct']['source'].name for pin in pins]
    assert [ref.name for ref in restored.body('nested')['locals']] == sources[::-1]
    assert behavior_graphs.compare(export(original), export(free)) == ([], [])

    # Lift cannot depend on the old script's IDs to authorize the fork.
    source = """document { format: 8; engine: 318906370; mode: 0; max_id: 120; product: 0; build: 0;
    compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 120; name: "Host"; members: []; }
@[name: "Controller_Init"] script controller for &host {
    in go;
    local x: int = 7;
    local y: int = 0;
    node copy: Identity(2) writes x;
    node read: Identity(x) writes y;
    go -> copy.in[0];
    go -> read.in[0];
    activation go: copy < read;
}
"""
    serial = compile_new(source, 'serial')
    lifted = export(serial, '--lift')
    compile_new(unbound(lifted), 'conflict', error='Pulse conflict')
    portable = standalone(lifted)
    assert 'activation ' in portable and 'enqueue ' not in portable and 'dispatch ' not in portable and 'Controller_Init' in portable
    replay = compile_new(portable, 'serial-replay')
    assert behavior_graphs.compare(export(serial), export(replay)) == ([], [])
    assert execution([dispatch, data], serial, export(serial)) == execution([dispatch, data], replay, export(replay))

    original = compile_new(fixture(), 'original')
    baseline = export(original)
    # File order, activation order, and the editor's drawing order are
    # independent. The two parallel links even share the same endpoints.
    view = export(original, '--lift')
    assert 'edges: [40, {id: 39, path: "delayFinish", current_delay: 2, initial_delay: 7}, 31]' in view and 'id_ranges:' in view and 'editor:' in view
    assert not re.search(r'script_bindings:|object_order:|&Behavior(?:Link|IO)?_', view)
    assert view.count('current_delay: 2, initial_delay: 7') == 1
    assert compile_new(view, 'isolated').read_bytes() == original.read_bytes()
    # The original drawing has reversed lane types. Preserve both explicit
    # endpoints, but infer standard ones from physical links after binding.
    assert 'out_type: 13' in view and 'in_type: 12' in view
    standard = fixture().replace('out_type:13', 'out_type:12').replace('in_type:12', 'in_type:13')
    drawn = compile_new(standard, 'standard')
    minimal = export(drawn, '--lift')
    drawing = minimal.split('    editor: ', 1)[1]
    assert 'link: {ref: 39}' in drawing and '[39, 42]' in drawing
    assert not re.search(r'\b(?:from|to|in_index|out_index|style|operations|comments):', drawing)
    assert compile_new(minimal).read_bytes() == drawn.read_bytes()
    # Reconnecting a pulse updates the drawing without a matching edit
    # to its geometry. The two parallel edges stay distinct.
    moved = standard.replace('from:&startPort, to:&otherPort', 'from:&startPort, to:&finishPort')
    moved = moved.replace('in_index:1,', 'in_index:0,')
    expected = compile_new(moved, 'redrawn')
    reconnect = 'start -> finish as reroute;'
    assert compile_new(minimal.replace('start -> other;', reconnect)).read_bytes() == expected.read_bytes()

    for old_value, new_value in [('current_delay: 2', 'current_delay: 8'),
                                 ('initial_delay: 7', 'initial_delay: 3'),
                                 ('[39, 42]', '[67, 18]')]:
        expected = compile_new(fixture().replace(old_value.replace(' ', ''), new_value.replace(' ', ''))
                               if old_value.startswith('[') else fixture().replace(old_value, new_value), 'reference')
        assert expected.read_bytes() != original.read_bytes()
        changed = view.replace(old_value, new_value)
        if old_value == 'initial_delay: 7':
            changed = changed.replace('visits(7)', 'visits(3)')
        assert compile_new(changed).read_bytes() == expected.read_bytes()
    for before, after, reason in (
            ('[20, 20]', '[20, 23]', 'overlapping file ID'),
            ('[20, 20]', '[20, 19]', 'invalid or excessive'),
            ('[20, 20]', '[1, 4294967295]', 'invalid or excessive'),
            ('}, 31]', '}, 39]', 'duplicate or misplaced'),
            ('[20, 20]', '[20, 21]', 'unclaimed file ID'),
            ('link: {ref: 39}', 'link: {ref: 9999}', 'invalid drawing'),
            ('editor: [', 'editor: 7; unused: [', 'invalid drawing'),
            ('    start -> finish as delayFinish2;', '', 'fewer pulse edges'),
            ('    start -> finish as delayFinish2;', '    start -> finish as delayFinish2; start -> other;', 'more pulse edges')):
        assert before in view
        compile_new(view.replace(before, after, 1), error=reason)
    # A live countdown requires exact storage. Exercise unbinding on a fresh edge.
    original = compile_new(fixture().replace('current_delay: 2', 'current_delay: 7'), 'fresh')
    baseline = export(original)
    view = export(original, '--lift')
    free_source = standalone(view)
    assert not re.search(r'^    (script_bindings|object_order|layout):', free_source, re.M)
    free = compile_new(free_source, 'portable')
    assert behavior_graphs.compare(baseline, export(free)) == ([], [])
    assert execution([dispatch, data], original, baseline) == execution([dispatch, data], free, export(free))

    text = export(original, '--compact', '--lift').replace('immediate_3', 'finishNow')
    assert re.findall(r'"id": (\d+)', text.split('"routes":', 1)[1].split('object_order:')[0]) == ['40', '31', '39']
    assert '"width": 2' in text
    rows = [line for line in text.splitlines() if line.startswith('    In_Start_1 -> ')]
    first, later, now = rows
    for permutation in ([first, later, now], [now, first, later], [first, now, later]):
        source = text.replace('\n'.join([first, later, now]), '\n'.join(permutation))
        assert compile_new(source).read_bytes() == original.read_bytes()
        free = compile_new(standalone(source))
        view = export(free)
        missing, extra = behavior_graphs.compare(baseline, view)
        trace_before = execution([dispatch, data], original, baseline)
        trace_after = execution([dispatch, data], free, view)
        assert (trace_before == trace_after) == (permutation == [first, later, now])
        if permutation == [first, later, now]:
            assert not missing and not extra, (missing, extra)
            rebuilt = compile_new(export(free, '--lift'), 'relift')
            assert rebuilt.read_bytes() == free.read_bytes()
            for graph in (original, free):
                # File IDs change without bindings. Compare by physical slot.
                _, objects = behavior_graphs.read(export(graph))
                root = next(f['behavior'] for cls, f in objects.values() if cls == 'Behavior')
                ids = [str(objects[r.name][1]['id']) for r in root['links']]
                trace = subprocess.check_output([dispatch, data, graph, 'original', graph], text=True)
                assert re.findall(r'^edge (\d+)$', trace, re.M) == [ids[0], ids[2]], trace
                assert 'errors=0 active=1 clean=1' in trace
        else:
            assert any(k == 'link' for _, k, _ in missing), missing
            assert any(k == 'link order' for _, k, _ in missing) == (permutation[0] == now)

    def reject(source, before, after, message):
        assert before in source
        compile_new(source.replace(before, after, 1), error=message)

    original = compile_new(fixture(), 'saved')
    text = export(original, '--compact', '--lift').replace('immediate_3', 'finishNow')
    reject(text, first, '', 'Missing active route for s0:BehaviorLink_7')
    reject(text, now, now.replace('Out_Finish_1', 'Out_Other_2'), 'endpoints or delays')
    reject(text, later, later.replace('visits(7)', 'visits(8)'), 'explicit pending policy')
    reject(text, '"order": 2', '"order": 1', 'duplicate physical')
    reject(text, '"width": 2', '"width": 4', 'group width')
    reject(text, '"order": 2', '"width": 1, "order": 2', 'nested route group')
    reject(text, '"link_name": "finishNow",', '', 'parallel routes')
    reject(text, '"from": &BehaviorIO_2', '"from": &BehaviorIO_4', 'wrong direction')
    reject(text, '"current_delay": 2,', '', 'both signed')
    reject(text, '"initial_delay": 7', '"initial_delay": 32768', 'both signed')
    handler = 'on In_Start_1 as forward { let n = 3; if n > 0 { emit Out_Other_2; } }'
    added = text.replace(first, handler + '\n' + first)
    intent = ('replacements:[{group:&BehaviorLink_7, members:[&BehaviorLink_7,&BehaviorLink_5],'
              ' handler:"forward"}], ')
    edited = added.replace(first, '').replace(now, '').replace('"routes":', intent + '"routes":', 1)
    for source, ids in ((added, [40, 39, 31]), (edited, [39])):
        saved = compile_new(source)
        view = export(saved, '--lift')
        assert 'replacements:' not in view
        assert 'current_delay: 2, initial_delay: 7' in view
        assert [int(i) for i in re.findall(r'points: \[\[(\d+), 42\]\]', view)] == ids
        assert compile_new(view, 'again').read_bytes() == saved.read_bytes()
    reject(edited, 'id: 45;', 'id: 40;', 'retired route identity reused')
    reject(edited, handler, handler + '\n' + now, 'already consumed or retired')
    reject(edited, 'group:&BehaviorLink_7', 'group:&BehaviorLink_5', 'complete route group')
    reject(edited, ',&BehaviorLink_5]', ']', 'complete route group')
    reject(edited, '&BehaviorLink_7,&BehaviorLink_5', '&BehaviorLink_5,&BehaviorLink_7', 'member order')
    reject(edited, 'handler:"forward"', 'handler:"other"', 'direct named handler')
    reject(edited, '"from": &BehaviorIO_2', '"from": &BehaviorIO_4', 'wrong direction')


if __name__ == '__main__':
    cli, dispatch, data, library = sys.argv[1:]
    with tempfile.TemporaryDirectory() as tmp:
        check([cli, '--data-dir', data, '--library', library], dispatch, data, Path(tmp))
