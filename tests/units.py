"""The module frontend runs without the released compiler or any installed library."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

CLI = Path(sys.argv.pop(1)).resolve()
TREE = Path(sys.argv.pop(1)).resolve()


class Units(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.entry = self.root / 'main.nmf'

    def invoke(self, *args, error=None):
        result = subprocess.run([CLI, *args], cwd=self.root, capture_output=True, text=True)
        self.assertEqual(result.returncode, 2 if error else 0, result.stderr)
        if error:
            self.assertIn(error, result.stderr)
            return result.stderr
        return result.stdout

    def roundtrip(self, source):
        self.entry.write_text(source)
        subprocess.run([TREE, self.entry], check=True)
        canonical = self.invoke('format', self.entry)
        self.entry.write_text(canonical)
        self.assertEqual(canonical, self.invoke('format', self.entry))
        return canonical

    def reject(self, source, reason):
        self.entry.write_text(source)
        return self.invoke('format', self.entry, error=reason)

    def put(self, path, source):
        dest = self.root / path
        dest.parent.mkdir(exist_ok=True, parents=True)
        dest.write_text(source)
        return dest

    def load(self, *opts, error=None):
        return self.invoke('load', *opts, self.entry, error=error)

    def link(self, text, error=None):
        self.entry.write_text(text)
        return self.invoke('link', self.entry, error=error)

    def test_effects_across_cycle_and_reexport(self):
        self.put('read.nmf', '''import "./main.nmf" as Entry;
export bundle State { read before: int; inout score: int; }
export inline block Change(bundle data: State, source tick, sink done) {
    node choose: Test(data.before > 0);
    node high: Identity(3) writes data.score;
    node low: Identity(2) writes data.score;
    tick -> choose;
    choose.True -> high -> done;
    choose.False -> low -> done;
}''')
        text = '''import "./read.nmf" as R;
script Main {
    in tick; out done;
    graph reader(bundle data: R.State = store.shared) {
        in start; out end;
        inline change: R.Change(data: data, tick: start, done: end);
    }
    graph store {
        export bundle shared: R.State = mem.grouped;
        graph mem {
            local value: int = 4;
            export bundle grouped: R.State = {score: inout value, before: value};
        }
    }
}'''
        self.entry.write_text(text)
        result = self.invoke('effects', self.entry)
        self.assertEqual(result, self.invoke('effects', self.entry))
        rows = [r.split('\t') for r in result.splitlines()[1:]]
        reads = [r for r in rows if r[0] == 'main.nmf#Main' and r[2] in ('read', 'publish')]
        self.assertEqual([r[2] for r in reads], ['read', 'publish', 'publish'])
        self.assertEqual(len({r[6] for r in reads}), 3)
        self.assertEqual({r[5] for r in reads}, {'main.nmf#Main.store.mem.value'})
        self.assertIn('publish\tdata.score\tinout\tdata.score', result)
        self.assertIn('read\tdata.before\tread\tdata.before', result)

    def test_effect_targets_preserve_quoted_components(self):
        self.entry.write_text('''script Main {
    graph "a.b" { local value: int = 1; node first: Identity(value); }
    graph a { graph b {local value: int = 2; node second: Identity(value);} }
}''')
        output = self.invoke('effects', self.entry)
        rows = [line.split('\t') for line in output.splitlines()[1:]]
        self.assertEqual([row[5] for row in rows if row[2] == 'read'],
                         ['main.nmf#Main."a.b".value', 'main.nmf#Main.a.b.value'])

    def test_effects_do_not_trust_a_display_name(self):
        definition = '''@[guid: guid"33b99f51-07d95c45", version: 65536]
extern block Identity {}
export block Probe(read refSlot: CKDataArray) {
    node lookup: Identity with {target Target: CKDataArray from refSlot;}
}'''
        self.entry.write_text(definition)
        result = self.invoke('effects', self.entry)
        self.assertIn('resource-read\trefSlot\tdynamic\trefSlot', result)
        self.assertIn('33b99f51-07d95c45/v65536/catalog-1', result)
        self.assertNotIn('unknown', result)
        for source in (definition.replace('65536', '65537'), definition.replace('33b99f51', '12345678')):
            self.entry.write_text(source)
            output = self.invoke('effects', self.entry)
            self.assertIn('unknown\trefSlot\tdynamic\trefSlot', output)
            self.assertIn('unverified', output)
        self.link('''export bundle State { read size: int; }
export inline block Invalid(bundle values: State) {
    node reset: Identity(0) writes values.size;
}''', 'read-only view')

    def test_plan_includes_only_direct_instances_in_entry_order(self):
        self.put('hidden.nmf', 'export object notMounted: Scene {}')
        self.put('boot.nmf', 'import "./world.nmf" as W; export script start for &W.level {}')
        self.put('world.nmf', '''import "./boot.nmf" as B;
import "./hidden.nmf" as H;
object "private.room": Scene { members: [{object: &B.start}]; }
export object level: Level { scene: &"private.room"; }''')
        boot = 'mount "./boot.nmf" as Boot;'
        world = 'mount "./world.nmf" as World;'
        here = 'object here: Group {}'
        scripts = ['script boot.nmf start']
        objects = ['object world.nmf private.room', 'object world.nmf level']
        self.assertEqual(self.link(boot + here + world).splitlines(),
                         scripts + ['object main.nmf here'] + objects)
        self.assertEqual(self.link(world + boot).splitlines(), objects + scripts)
        msg = self.link(world.replace('mount', 'import') + boot + 'document {}', 'E_FLOW_LINK')
        self.assertIn('boot.nmf:1:', msg)
        self.assertIn('not mounted by entry main.nmf', msg)
        self.link(boot.replace('mount', 'import') + world, 'not mounted')
        self.put('empty.nmf', 'import "./world.nmf" as W; export block Helper {}')
        self.link('mount "./empty.nmf" as E;', 'no direct instances')
        self.link('document {} document {}', 'duplicate document')
        self.link('object a: Group { id: 2; } object b: Level { id: 2; }', 'duplicate persistent ID')
        self.put('only.nmf', 'script S {}')
        self.link('mount "./only.nmf" as A;', 'standalone scripts')

    def test_interface_and_kind(self):
        self.put('a.nmf', '''block Hidden {}
export block Visible { node helper: Hidden; }
operation Convert { (x: int) -> int = x; }
export const count: int = 3;
object hidden: DataArray {}
export script Tick { export local visible: int = 0; local secret: int = 1; }''')
        start = 'mount "./a.nmf" as A;'
        self.link(start + 'script S { node x: A.Visible; local n: int = A.count; }')
        for body, error in [
            ('node x: A.Hidden;', 'private module member'),
            ('node x: A.count;', 'required kind'),
            ('wire y: int = A.Convert(x);', 'private module member'),
            ('wire y: int = A.Missing(x);', 'required kind'),
            ('local t: CKDataArray = &A.hidden;', 'private module member'),
            ('local t: CKDataArray = &A.count;', 'required kind'),
            ('local t: CKDataArray = &missing;', 'required kind'),
            ('local n: int = A.Tick.secret;', 'private script member'),
            ('local n: int = A.Tick.absent;', 'missing script member'),
            ('node x: B.Visible;', 'unknown module alias')]:
            with self.subTest(body=body):
                msg = self.link(start + '\nscript S {\n' + body + '\n}', error)
                self.assertIn('main.nmf:3:', msg)
        self.put('b.nmf', 'import "./a.nmf" as A;')
        self.link('import "./b.nmf" as B; script S { node x: B.A.Visible; }', 'cannot follow')
        self.link('export const x = 1;', 'explicit type')
        self.link('export object x: Group {} block B { local t: CKGroup = &x; }', 'captures')
        self.link('script Z {} script T for &Z {}', 'not a host')

    def test_dependency_definition_rights(self):
        # These definitions have no callers. Their contracts alone rule out each use.
        for definition, reason in [
            ('block Copy<T>(read src: T, read dst: T) { node cp: Identity(src) writes dst; }',
             "read-only 'dst'"),
            ('block Bad(read input: int) { in start; on start as reset { input = 7; } }',
             "read-only 'input'"),
            ('block Bad(read input: int) { graph nested(inout data: int = input) {} }',
             "read-only 'input'"),
            ('block Bad(host owner: BeObject) { graph nested { local me: CKBeObject = self; } }',
             'pass a host explicitly'),
            ('block Bad(read x: int) { local x: int = 0; }', 'shadows a dependency'),
            ('block Bad(read x: int, inout x: int) {}', 'duplicate block parameter'),
            ('block Bad(read x: int) { graph g(read a: int = x, read a: int = x) {} }',
             'duplicate graph dependency'),
            ('block Bad(host h: BeObject) { graph g(host a: BeObject = h, host b: BeObject = h) {} }',
             'duplicate host dependency')]:
            with self.subTest(definition=definition):
                msg = self.link('script Main {}\n' + definition, reason)
                self.assertIn('main.nmf:2:', msg)
        self.link('block Copy<T>(read src: T, inout dst: T) { node cp: Identity(src) writes dst; }'
                  'script Main {}')

    def test_private_signatures_and_shadowing(self):
        secret = 'refine Secret = int[1..=5]; '
        for signature in ('export operation F { (x: Secret) -> int = x; }',
                          'export variant V { Some(Secret); None(); }',
                          'export block Read { pin v: Secret; }',
                          'export bundle B { read x: Secret; }'):
            with self.subTest(signature=signature):
                self.link(secret + signature, 'private type')
                self.link('export ' + secret + signature)
        self.put('other.nmf', 'export block Public {}')
        for decl in ('block Mod {}', 'block B<Mod> {}', 'block B(Mod: int) {}',
                     'script S { local Mod: int = 1; }', 'script S { in go; on go as run { let Mod = 1; } }',
                     'script S { graph Mod {} }', 'block B(virtools: int) {}'):
            with self.subTest(decl=decl):
                self.link('import "./other.nmf" as Mod; ' + decl, 'shadows')
        self.link('script Tick {} script S { local Tick: int = 0; }', 'script root')
        self.link('object x: Group {} script S { local x: int = 0; local g: CKGroup = &x; }')

    def test_order_and_aliases(self):
        self.put('d/unit.nmf', 'export object table: DataArray {}')
        self.put('unit.nmf', 'not a module;')
        self.put('d/nested.nmf', 'import "./unit.nmf" as Local; export block B {}')
        self.put('other.nmf', 'export block C {}')
        imports = ['import "./d/nested.nmf" as A;', 'import "./other.nmf" as B;']
        def dependencies(lines):
            self.entry.write_text('\n'.join(lines))
            return sorted(row for row in self.load().splitlines() if not row.startswith('file main.nmf '))
        expected = dependencies(imports)
        self.assertEqual(dependencies(reversed(imports)), expected)
        self.assertIn('import d/nested.nmf Local d/unit.nmf', expected)
        self.assertFalse(any('main.nmf Local' in x for x in expected))
        renamed = dependencies([imports[1], 'mount "./d/nested.nmf" as Alias;'])
        self.assertEqual(sorted(s.replace('mount main.nmf Alias ', 'import main.nmf A ')
                                for s in renamed), expected)
        self.put('d/unit.nmf', 'invalid')
        self.load(error='d/unit.nmf:1:')
        self.entry.write_text('import "./d/unit.nmf" as A;')
        self.put('d/unit.nmf', 'import "../main.nmf" as Back;')
        self.assertIn('import d/unit.nmf Back main.nmf', self.load())
        self.entry.write_text('mount "./d/unit.nmf" as A;')
        self.load(error='entry only')

    def test_diamond(self):
        self.put('shared.nmf', 'export object modes: DataArray {}')
        self.put('sub dir/a.nmf', 'import "../shared.nmf" as S; export block A {}')
        self.put('b.nmf', 'import "./shared.nmf" as Private; export block B {}')
        self.entry.write_text('import "./sub dir/a.nmf" as A; mount "./b.nmf" as B;')
        result = self.load()
        self.assertEqual(result.count('file shared.nmf '), 1)
        self.assertIn('import sub dir/a.nmf S shared.nmf', result)
        self.assertIn('mount main.nmf B b.nmf', result)
        self.put('shared.nmf', 'import "./b.nmf" as Back;')
        self.assertIn('import shared.nmf Back b.nmf', self.load())

    def test_path_and_alias_errors(self):
        self.put('real.nmf', 'block X {}')
        (self.root / 'alias.nmf').hardlink_to(self.root / 'real.nmf')
        for path, alias, reason in [('./REAL.nmf', 'T', 'file'), ('../absent.nmf', 'T', 'root'),
                                    ('././real.nmf', 'T', 'already bound'),
                                    ('./alias.nmf', 'T', 'physical file'),
                                    ('./other.nmf', 'S', 'duplicate alias'),
                                    ('./other.nmf', 'file', 'reserved')]:
            with self.subTest(path=path):
                self.entry.write_text(f'import "./real.nmf" as S;\nmount "{path}" as {alias};')
                self.assertIn('main.nmf:2:', self.load(error=reason))
        self.entry.write_text('import "./real.nmf" as X;')
        self.put('real.nmf', '// standalone coordinates\nexport block X {\n    read "bad": int;\n}')
        self.load(error='real.nmf:3:')
        self.put('real.nmf', 'document {}')
        self.load(error='entry only')

    def test_resource(self):
        import hashlib
        self.entry = self.put('game/base/main.nmf', 'import "./world.nmf" as World;')
        source = 'export object mesh: Mesh { geometry: bytes_file("%s"); }'
        raw = b'include "bad.nmf";\x00\xff'
        resource = self.put('src/base/meshes/planeMesh.bin', '')
        resource.write_bytes(raw)
        world = self.put('game/base/world.nmf', source % '../../src/base/meshes/planeMesh.bin')
        self.load(error='root')
        expected = 'src/base/meshes/planeMesh.bin ' + hashlib.sha256(raw).hexdigest()
        self.assertIn(expected, self.load('--root', self.root))
        self.put('src/base/world.nmf', source % 'meshes/planeMesh.bin')
        self.entry.write_text('import "../../src/base/world.nmf" as World;')
        self.assertIn(expected, self.load('--root', self.root))
        self.entry.write_text('import "./world.nmf" as World;')
        world.write_text(source % 'meshes/planeMesh.bin')
        self.load('--root', self.root, error='world.nmf:1:')
        with tempfile.TemporaryDirectory() as outside:
            (Path(outside) / 'planeMesh.bin').write_bytes(raw)
            (world.parent / 'meshes').symlink_to(outside, target_is_directory=True)
            self.load('--root', self.root, error='root')

    def test_generated(self):
        import os
        data = os.environ.get("NMO_DATA_DIR")
        if not data:
            self.skipTest("requires NMO_DATA_DIR")
        original = Path(__file__).resolve().parents[1] / "library"
        marker = b"// Generated by `nemoflow library generate`"
        generated_in_repo = [p for p in original.glob("*.nmf") if p.read_bytes().startswith(marker)]
        contracts_in_repo = sorted(p.name for p in original.glob("*.nmf")
                                   if not p.read_bytes().startswith(marker))
        self.assertEqual(contracts_in_repo,
                         ['Float32.nmf', 'Input.nmf', 'Log.nmf', 'Rows.nmf', 'Text.nmf', 'Video.nmf', 'native.nmf'])
        self.invoke('generate', data, self.root)
        self.assertEqual(sorted(p.name for p in generated_in_repo),
                         sorted(p.name for p in self.root.glob("*.nmf")))
        subprocess.run([TREE, *original.glob("*.nmf")], check=True)
        for src in generated_in_repo:
            # Stronger than comparing declaration counts. All GUIDs, parent
            # types, overloads, slot order and even comments must be intact.
            expected = src.read_bytes()
            self.assertEqual((self.root / src.name).read_bytes(), expected, src.name)

        self.entry.write_text('import operations as O;')
        self.load(error='library')
        result = self.load('--library', self.root)
        self.assertIn('library operations ', result)
        self.assertIn('library types ', result)
        self.assertIn('library standard ', result)
        self.load('--library', original)
        self.put('stale/standard.nmf', (original / 'standard.nmf').read_text().replace('export extern ', 'extern '))
        self.load('--library', self.root / 'stale', error='regenerate')
        self.put('duplicate/operations.nmf', 'export const other = 0;')
        self.load('--library', self.root, '--library', self.root / 'duplicate', error='ambiguous library')
        self.entry.write_text('import standard as Std;')
        self.load('--library', self.root, error='standard is implicit')
        self.entry.write_text('import operations as O; import "./types.nmf" as T;')
        self.load('--library', self.root, error='physical file')

    def test_file(self):
        for fragment in ('include "x.nmf";', 'use "x.nmf";', 'template T {}',
                         'graph Lone {}', 'script S {', '@[id: 7]', 'script S for old {}',
                         'import "x.nmf" as X;', 'mount lib as Lib;', 'export document {}',
                         'const x = 1; import operations as O;', 'export import types as T;'):
            with self.subTest(fragment=fragment):
                self.reject(fragment, 'main.nmf:1:')
        source = """// entry
import "./with space/a.nmf" as A;
mount "./world.nmf" as World;
export script Boot for &World.level {
    // no capture
    node scan: A.Scan(modes: &World."a.b");
}
"""
        text = self.roundtrip(source)
        for part in ('// entry', '// no capture', 'mount "./world.nmf"', 'for &World.level',
                     '&World."a.b"', 'export script Boot'):
            self.assertIn(part, text)


    def test_member_paths(self):
        text = self.roundtrip("""script S {
    in start;
    out next;
    start -> save.store;
    save.store.Found -> next;
    proximity.arrival.EnterRange -> proximity.arrival.Off;
    proximity.arrival.EnterRange -> next;
    on save.store.Found as received { emit next; }
}""")
        self.assertIn("start -> save.store;", text)
        self.assertIn("save.store.Found -> next;", text)

    def test_interfaces(self):
        text = self.roundtrip("""export bundle Controls {
    object menu: World.Menu;
    read current: int;
    inout line: T.Index;
    script page;
}
export block Display<T>(read: int, object table: DataArray, read v: T, bundle c: Controls,
                        host owner: BeObject, script page,) {
    export local last: int = 0;
    graph nested(inout mass: float = child.mass, bundle c: Controls = c,) {
        export inout local mass: float = 0;
        export bundle controls: Controls = {menu: &World.menu, line: c.line,
            current: c.current, page: &page,};
    }
    export bundle controls: Controls = nested.controls;
    export read selected: int = controls.current;
    export inout mass: float = nested.mass;
    inline save: Cells.Save<T>(sourcePin: trigger, sinkPin: output);
}
export inline block Save<T>(source sourcePin, sink sinkPin) {
    export node store: "Set Cell" with {
        export pout Result: int as result;
    }
    sourcePin -> store -> sinkPin;
}
""")
        for part in ('export bundle Controls', 'source sourcePin', 'export inline block',
                     'export inout local', 'export read selected', 'export pout',
                     'inline save:', 'read: int', 'inout mass: float = child.mass'):
            self.assertIn(part, text)

    def test_context(self):
        for fragment in ('block X(read "Title": str) {}', 'block X(source x) {}',
                         'script X { graph Y(sink x = y) {} }', 'bundle X {}',
                         'bundle X { host x: DataArray; }', 'block X(object t: T = &x) {}',
                         'script X { export read x: int = 1; }',
                         'inline block X { graph Child {} }', 'inline block X { in Go; }',
                         'inline block X { on frame as {} }', 'inline block X { reg x: int; }',
                         'script X { export node y: N; }', 'script X { inline x: B(1); }',
                         'script X { export inout setting x: int = 0; }',
                         'script X { bundle x: Y = {a: 1}; }', 'script X { inline x: B(); }',
                         'script X { graph G() {} }', 'script X { on go { inline x: B; } }'):
            with self.subTest(fragment=fragment):
                self.reject(fragment, 'main.nmf:')


    def test_anchor(self):
        body = '@[file_id: 1, base_sha256: "' + '0' * 64 + '"] script Ready { '
        endpoint = 'anchor(Elsewhere.Borrow.pout[0])'
        self.assertIn(endpoint, self.roundtrip(body + 'link ' + endpoint + ' -> Pause.pin[0]; }'))
        for bad in ('Wait', 'Other.f()', 'Other[1]', 'Other.pout[0].tail'):
            self.reject(body + f'link anchor({bad}) -> Pause.pin[0]; }}', 'main.nmf:')

    def test_saved_interfaces(self):
        self.put('params.nmf', '''export saved subString: ParameterOut;
export object input: ParameterIn { direct: {source: &subString}; }
export object "x.y": ParameterLocal {}''')
        self.put('interface.nmf', 'export saved unused: ParameterIn;')
        entry = '''import "./interface.nmf" as I;
mount "./params.nmf" as P;
document {
    object_order: [&P.input, &P."x.y", &value, &P.subString, &nativeNode];
    script_bindings: [{symbol: &nativeNode, settings: {
        pins: [{packed: &input, constant: &value}], pouts: [{packed: &P.subString}]}}];
}'''
        self.link(entry)
        for old, new, message in [
            ('&P.subString}', '&subString}', 'no supply'),
            ('&P.subString}', '&P.input}', 'requires export saved'),
            ('&P.subString}', '&I.unused}', 'wrong saved role'),
            ('&P.subString}', '&P.subString}, {packed: &P.subString}', 'duplicate supply'),
            ('constant: &value', 'constant: &input', 'duplicate saved identity'),
            ('&P."x.y"', '&P.x.y', 'no declaration'),
            ('&P.subString,', '&P.subString.other,', 'structural path'),
            ('&P.input,', '&I.unused,', 'no supply'),
            ('document', 'script S for &P.subString {} document', 'not a value'),
            ('document', 'object value: ParameterLocal {} document', 'duplicate saved identity'),
        ]:
            with self.subTest(new=new):
                self.link(entry.replace(old, new), message)

    def test_storage(self):
        text = self.roundtrip("""document {
    storage: [{parameter: &Params.modeCell, local: &Boot.run.scan.installedMode}];
    script_bindings: [{symbol: &node1, settings: {
        pins: [{constant: &v, packed: &P.input}], pouts: [{packed: &Params.result}]}}];
}
""")
        self.assertIn('&Boot.run.scan.installedMode', text)
        self.assertIn('&Params.result', text)
        self.roundtrip('export saved value: ParameterOut;')
        for fragment in ('saved x: ParameterOut;', 'export saved x: Group;',
                         'export saved x: Behavior; document {}',
                         'object O: Level { storage: []; }', 'document { storage: []; }',
                         'document { storage: [{pin: &x}]; }',
                         'document { storage: [{pin: &x, pin: &y, parameter: &p}]; }',
                         'document { storage: [{pin: &x, parameter: &a.b.c}]; }',
                         'document { table: [{packed: &p}]; }',
                         'document { script_bindings: [{settings: {pouts: [{packed: &p, constant: &v}]}}]; }',
                         'script S { anchor(Ready.Wait) -> P.pin[0]; }'):
            with self.subTest(fragment=fragment):
                self.reject(fragment, 'main.nmf:')

    def test_audit_activations_formals_and_pout_snapshots(self):
        self.put('widgets.nmf', '''@[guid: guid"15151652-aeefffd5", version: 65536, variable: ["pin"], creates: ["pout"], host_effects: []]
export extern block Identity { in In; out Out; pin "pIn 0": int; pout "pOut 0": int; }
export inline block Fan(source go, sink left, sink right) {
    go -> [left, right];
    activation go: left < right;
}
export block Narrowings(inout onlyWritten: int, inout onlyRead: int, inout both: int) {
    node rd: Identity(onlyRead) writes onlyWritten;
    node inc: Identity(both) writes both;
}''')
        self.entry.write_text('''import "./widgets.nmf" as W;
@[guid: guid"a2a5a63a-e4e7e8e5", version: 65541, host_effects: []]
extern block Timer {
    in In; in "Loop In"; out Out; out "Loop Out";
    pin Duration: time = 1000ms;
    pout "Elapsed Time": time; pout "Delta Time": time;
}
@[guid: guid"1af2274b-6b8c1524", version: 65536,
  host_effects: [{domain: "input", access: "read"}], cancel_inputs: ["Off"]]
extern block KeyWatch { in On; in Off; out Pressed; out Released; pout "Key State": bool; }
@[guid: guid"11111111-22223333", version: 65536]
extern block OpaqueBlock { in In; out Out; }

script Main {
    in start; in alt;
    local a: int = 0; local b: int = 1; local c: int = 2;
    node useFormals: W.Narrowings(onlyWritten: inout a, onlyRead: inout b, both: inout c);

    node w1: W.Identity with { pin "pIn 0": int = 1; pout "pOut 0": int = 99 writes a; }
    node w2: W.Identity with { pin "pIn 0": int = 2; pout "pOut 0": int writes b; }
    start -> [w1.In, w2.In];
    activation start: w1.In < w2.In;

    node opq: OpaqueBlock;
    node key1: KeyWatch;
    alt -> [opq.In, key1.On];
    activation alt: opq.In < key1.On;

    in trig1; in trig2;
    node n1: W.Identity with { pin "pIn 0": int = 3; pout "pOut 0": int writes a; }
    node n2: W.Identity with { pin "pIn 0": int = 4; pout "pOut 0": int writes a; }
    node n3: W.Identity with { pin "pIn 0": int = 5; pout "pOut 0": int writes b; }
    inline safePair: W.Fan(go: trig1, left: n1.In, right: n3.In);
    inline clashPair: W.Fan(go: trig2, left: n1.In, right: n2.In);

    in runTimer;
    node t: Timer with {
        pin Duration: time = 100ms;
        pout "Elapsed Time": time = 42ms;
        pout "Delta Time": time = 5ms as dt;
    }
    node takeDt: W.Identity with { pin "pIn 0": int = 0; pout "pOut 0": int; }
    graph sub(inout forwardedWrite: int = c) {
        in go;
        node setC: W.Identity with { pin "pIn 0": int = 7; pout "pOut 0": int writes forwardedWrite; }
        go -> setC.In;
    }
    runTimer -> t.In;
    t."Loop Out" -> t."Loop In" delay visits(1) loops;
    t.Out -> takeDt.In;
}''')
        out = self.invoke('audit', self.entry)
        header, *lines = out.splitlines()
        self.assertTrue(header.startswith('audit-v1 '), header)
        rows = [line.split('\t') for line in lines]
        by_key = {(r[0], r[3]): (r[1], r[2], r[4]) for r in rows}
        self.assertEqual(by_key[('activation', 'start')][0], 'COMMUTATIVE')
        self.assertEqual(by_key[('activation', 'alt')][0], 'OPAQUE')
        # Shared inline block W.Fan has one COMMUTATIVE instance and one REQUIRED instance -> REQUIRED!
        self.assertEqual(by_key[('activation', 'go')][0], 'REQUIRED')
        self.assertIn("access 'a'", by_key[('activation', 'go')][2])
        self.assertEqual(by_key[('inout', 'Narrowings.onlyWritten')][0], 'NARROW_WRITE')
        self.assertEqual(by_key[('inout', 'Narrowings.onlyRead')][0], 'NARROW_READ')
        self.assertNotIn(('inout', 'Narrowings.both'), by_key)
        self.assertEqual(by_key[('inout', 'Main.sub.forwardedWrite')][0], 'NARROW_WRITE')
        self.assertEqual(by_key[('pout-snapshot', 'w1.pOut 0')][0], 'UNREFERENCED')
        self.assertEqual(by_key[('pout-snapshot', 't.Elapsed Time')][0], 'UNREFERENCED')
        self.assertEqual(by_key[('pout-snapshot', 't.Delta Time')][0], 'UNREFERENCED')

    def test_role_banks_preset_override_and_audit(self):
        self.put('presets.nmf', '''export const WallPreset = {
    mass: 2.0,
    friction: 0.4,
    elasticity: 0.01,
};''')
        self.put('chains.nmf', '''import "./presets.nmf" as P;
@[guid: guid"15151652-aeefffd5", version: 65536, variable: ["pin"], creates: ["pout"], host_effects: []]
export extern block Identity { in In; out Out; pin "pIn 0": int; pout "pOut 0": int; }

export const HeavyPreset = { P.WallPreset with mass: 4.0, elasticity: 0 };

export block FillBank(inout onlyWrittenBank[]: int, inout onlyReadBank[]: int) {
    in go; out done;
    const n: int = len(onlyWrittenBank);
    generate item for i in 0..n {
        node copy: Identity(onlyReadBank[i]) writes onlyWrittenBank[i];
    }
    go -> item[0].copy.In;
    generate links for i in 0..(n - 1) {
        item[i].copy.Out -> item[i + 1].copy.In;
    }
    item[n - 1].copy.Out -> done;
}''')
        self.entry.write_text('''import "./chains.nmf" as C;
script Main {
    in start; out finish;
    local s0: int = 10; local s1: int = 20;
    local d0: int = 0; local d1: int = 0;
    local massCheck: float = C.HeavyPreset.mass;
    node fill: C.FillBank(onlyWrittenBank: [inout d0, inout d1], onlyReadBank: [inout s0, inout s1]);
    start -> fill.go;
    fill.done -> finish;
}''')
        out = self.invoke('audit', self.entry)
        rows = [line.split('\t') for line in out.splitlines()[1:]]
        by_key = {(r[0], r[3]): r[1] for r in rows}
        self.assertEqual(by_key[('inout', 'FillBank.onlyWrittenBank')], 'NARROW_WRITE')
        self.assertEqual(by_key[('inout', 'FillBank.onlyReadBank')], 'NARROW_READ')

    def test_host_contracts_authority_effects_and_audit(self):
        for spoof in (
            '@[host_action: "log.error.v1"] extern action error(text: str);',
            '@[host_operation: "float32.from_int.v1"] extern operation fromInt { (value: int) -> float; }',
            '@[host_type: "rows.table_view.v1"] extern type TableView;',
        ):
            self.link(spoof + ' script Main {}', 'requires a library module')

        original = Path(__file__).resolve().parents[1] / 'library'
        self.entry.write_text('''import Video as V;
import Input as I;
import Float32 as F;
import Log as L;

export schema Drivers for DataArray { name: str at 0; id: int at 1; description: str at 2; }

export block SyncProbe(
    object drivers: Drivers,
    inout onlyWrittenInstalled: int,
    inout onlyReadKey: "Keyboard Key",
) {
    in go; out done;
    on go {
        let held = call I.isHeld(binding: onlyReadKey);
        if held {
            let ratio = F.divide(F.fromInt(4), F.fromInt(3));
            if ratio > 1.0 {
                let d = call V.listDrivers(into: drivers, installed: write onlyWrittenInstalled) else {
                    call L.error(text: "driver error");
                    return;
                }
                if d >= 0 { emit done; }
            }
        }
    }
}
object table: DataArray { name: "Drivers"; columns: [{name: "a", type: str}, {name: "b", type: int}, {name: "c", type: str}]; }
object lvl: Level { name: "Level"; }
script Main for &lvl {
    in go;
    view object drivers: Drivers = &table;
    local installed: int = 0;
    local k: "Keyboard Key" = key("Enter");
    node p: SyncProbe(drivers: drivers, onlyWrittenInstalled: inout installed, onlyReadKey: inout k);
    go -> p.go;
}''')
        effects = self.invoke('effects', '--library', original, self.entry)
        self.assertIn('host-action\tinput.is_held.v1', effects)
        self.assertIn('host-operation\tfloat32.from_int.v1', effects)
        self.assertIn('host-operation\tfloat32.divide.v1', effects)
        self.assertIn('host-action\tvideo.list_drivers.v1', effects)
        self.assertIn('host-action\tlog.error.v1', effects)
        self.assertNotIn('\tunknown\t', effects)

        audit = self.invoke('audit', '--library', original, self.entry)
        rows = [line.split('\t') for line in audit.splitlines()[1:]]
        by_key = {(r[0], r[3]): r[1] for r in rows}
        self.assertEqual(by_key[('inout', 'SyncProbe.onlyWrittenInstalled')], 'NARROW_WRITE')
        self.assertEqual(by_key[('inout', 'SyncProbe.onlyReadKey')], 'NARROW_READ')

    def test_host_effect_isolation_via_default_hierarchy_and_immutable_locals(self):
        original = Path(__file__).resolve().parents[1] / 'library'
        # 1. Omitted `pin Hierarchy: bool = false` default on Show/Hide + unwritten private locals + graph pins commute
        self.entry.write_text('''import Visuals as Vis;
import types as T;
object btnA: Entity2D { name: "BtnA"; }
object btnB: Entity2D { name: "BtnB"; }
object lvl: Level { name: "Level"; }
script Main for &lvl {
    in go;
    local targetA: T."Behavioral Object" = &btnA;
    local hierFalse: bool = false;
    node showA: Vis.Show with {
        target Target from targetA;
        pin Hierarchy: bool from hierFalse;
    }
    graph sub(object b: Entity2D = &btnB) {
        in show;
        node showB: Vis.Show with {
            target Target = b;
        }
        show -> showB.In;
    }
    go -> [showA.In, sub.show];
    activation go: showA.In < sub.show;
}''')
        out1 = self.invoke('audit', '--library', original, self.entry)
        self.assertIn('\tCOMMUTATIVE\t', out1)
        self.assertNotIn('\tREQUIRED\t', out1)

        # 2. Mutating `targetA` via a pout publication invalidates static isolation -> REQUIRED
        self.entry.write_text('''import Visuals as Vis;
import Logics as Log;
import types as T;
object btnA: Entity2D { name: "BtnA"; }
object btnB: Entity2D { name: "BtnB"; }
object lvl: Level { name: "Level"; }
script Main for &lvl {
    in init;
    in go;
    local targetA: T."Behavioral Object" = &btnA;
    node mutate: Log.Identity {
        in In;
        out Out;
        pin "pIn 0": T."Behavioral Object" = &btnB;
        pout "pOut 0": T."Behavioral Object" writes targetA;
    }
    node showA: Vis.Show with { target Target from targetA; }
    node showB: Vis.Show with { target Target = &btnB; }
    init -> mutate.In;
    go -> [showA.In, showB.In];
    activation go: showA.In < showB.In;
}''')
        out2 = self.invoke('audit', '--library', original, self.entry)
        self.assertIn('\tREQUIRED\t', out2)
        self.assertIn('visibility', out2)

        # 3. `Set Position` defaults `pin Hierarchy: bool = true`, so omitting Hierarchy stays REQUIRED
        self.entry.write_text('''import _3DTransfo as Trans;
object entA: Entity3D { name: "EntA"; }
object entB: Entity3D { name: "EntB"; }
object lvl: Level { name: "Level"; }
script Main for &lvl {
    in go;
    node moveA: Trans."Set Position" with { target Target = &entA; }
    node moveB: Trans."Set Position" with { target Target = &entB; }
    go -> [moveA.In, moveB.In];
    activation go: moveA.In < moveB.In;
}''')
        out3 = self.invoke('audit', '--library', original, self.entry)
        self.assertIn('\tREQUIRED\t', out3)
        self.assertIn('transform', out3)


if __name__ == '__main__':
    unittest.main()
