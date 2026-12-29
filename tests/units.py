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


if __name__ == '__main__':
    unittest.main()
