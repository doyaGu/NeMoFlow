"""The module frontend runs without the released compiler or any installed library."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

CLI = Path(sys.argv.pop(1)).resolve()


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
        canonical = self.invoke('format', self.entry)
        self.entry.write_text(canonical)
        self.assertEqual(canonical, self.invoke('format', self.entry))
        return canonical

    def reject(self, source, reason):
        self.entry.write_text(source)
        return self.invoke('format', self.entry, error=reason)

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
                         'script X { export node y: N; }', 'script X { inline x: B(1); }',
                         'script X { export inout setting x: int = 0; }',
                         'script X { bundle x: Y = {a: 1}; }', 'script X { inline x: B(); }',
                         'script X { graph G() {} }', 'script X { on go { inline x: B; } }'):
            with self.subTest(fragment=fragment):
                self.reject(fragment, 'main.nmf:')


if __name__ == '__main__':
    unittest.main()
