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
        self.invoke('generate', data, self.root)
        self.assertEqual(sorted(p.name for p in original.glob("*.nmf")),
                         sorted(p.name for p in self.root.glob("*.nmf")))
        subprocess.run([TREE, *self.root.glob("*.nmf")], check=True)
        for src in original.glob("*.nmf"):
            # Stronger than comparing declaration counts. All GUIDs, parent
            # types, overloads, slot order and even comments must be intact.
            expected = src.read_bytes().replace(b"\nextern ", b"\nexport extern ")
            self.assertEqual((self.root / src.name).read_bytes(), expected, src.name)

        self.entry.write_text('import operations as O;')
        self.load(error='library')
        result = self.load('--library', self.root)
        self.assertIn('library operations ', result)
        self.assertIn('library types ', result)
        self.assertIn('library standard ', result)
        self.load('--library', original, error='regenerate')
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
    flow start -> save.store;
    flow save.store.Found -> next;
    enqueue proximity.arrival.EnterRange -> proximity.arrival.Off;
    dispatch proximity.arrival.EnterRange -> next;
    flow on save.store.Found as received { emit next; }
}""")
        self.assertIn("flow start -> save.store;", text)
        self.assertIn("flow save.store.Found -> next;", text)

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
    flow sourcePin -> store -> sinkPin;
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
                         'inline block X { on frame as tick {} }', 'inline block X { reg x: int; }',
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
                         'script S { link anchor(Ready.Wait) -> P.pin[0]; }'):
            with self.subTest(fragment=fragment):
                self.reject(fragment, 'main.nmf:')


if __name__ == '__main__':
    unittest.main()
