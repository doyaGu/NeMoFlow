"""Reproduce H0 on clean private checkouts. No compiler switches are changed.

python3 -B tests/h0/baseline.py FILES CORE LIB PROJECT GAME V9 OUTPUT [--jobs 4]

Use reference.json revisions and the Ninja options in tests/u0/reference.json.
Install LIB privately, configure FILES against that install, and supply the local
corpus before configuring both NeMoFlow builds. PROJECT is a clean BallanceSource checkout
without out/. GAME and V9 are the private original and real v9 directories.
Keep OUTPUT outside the checkouts. Repeat with another checkout and fresh output
to compare index.json by key. Only the portable group digests belong in Git.
"""
import argparse
import gzip
import json
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'u0'))
import verify as u0
from corpus import capture, sha
import probe


def prepare(a, lock):
    lib = u0.cache(a.lib)
    a.source = Path(u0.cache(a.files)['CMAKE_HOME_DIRECTORY'])
    a.prefix = Path(lib['CMAKE_INSTALL_PREFIX'])
    a.data = a.prefix / 'share/libnmo/data'
    a.cli = a.files / 'cli/nemoflow'
    a.unit = a.files / 'nemoflow-unit'
    a.catalog = a.output / 'catalog'
    a.native = Path(lib['CMAKE_HOME_DIRECTORY'])
    for repo, path in [('NeMoFlow', a.source), ('libnmo', a.native), ('BallanceSource', a.project)]:
        u0.check_tree(path, lock['commits'][repo])
    helpers = HERE.parent / 'u0'
    for helper in ('verify.py', 'corpus.py', 'probe.py', 'project.py', 'reference.json'):
        if (helpers / helper).read_bytes() != (a.source / 'tests/u0' / helper).read_bytes():
            raise ValueError(f'U0 helper changed since H0: {helper}')
    for name, expected in json.loads((helpers / 'reference.json').read_text())['cmake'].items():
        options = u0.cache(getattr(a, name))
        root = a.native if name == 'lib' else a.source
        if name != 'lib':
            expected.update(NMF_DEFAULT_LIBRARY_DIR='/nemoflow/library', NMF_LEAN='NMF_LEAN-NOTFOUND')
        for key, value in {**expected, 'CMAKE_HOME_DIRECTORY': str(root)}.items():
            if options.get(key) != value:
                raise ValueError((name, key, value, options.get(key)))
    if Path(u0.cache(a.files)['libnmo_DIR']) != a.prefix / 'lib/cmake/libnmo':
        raise ValueError('wrong libnmo install')
    os.environ.update(BALLANCE_DIR=str(a.game), NEMOFLOW=str(a.cli),
                      NEMOFLOW_UNIT=str(a.unit), NMO_DATA_DIR=str(a.data),
                      NMF_LIBRARY_DIR=str(a.catalog))
    sys.path[:0] = [str(a.project / 'tools'), str(a.source / 'tests')]


def binaries(a):
    paths = [a.cli, a.unit, a.files / 'tests/test_nmf_document_dispatch',
             a.files / 'tests/test_nmf_engine', a.files / 'tests/test_nmf_libnmo_runtime',
             (a.prefix / 'lib/libnmo.dylib').resolve()]
    for cmd in [(a.cli, '--help'), (a.unit, 'format', a.source / 'tests/bound_handler.nmf')]:
        trace = u0.run(a.source, *cmd, DYLD_PRINT_LIBRARIES='1')
        if str(a.prefix / 'lib/libnmo.') not in trace:
            raise ValueError(f'{cmd[0]}: private library not loaded')
    # Absolute install names and rpaths differ across independent builds.
    return {str(p): sha(p.read_bytes()) for p in paths}


def vm_runs(a):
    """Check traced and untraced VM execution against the ordinary path in each lane."""
    import ballance_source as bs
    from document_schedule import CASES, level_positions, paired_vm
    dispatch = [a.files / 'tests/test_nmf_document_dispatch', a.data]
    docs = [Path(name) for name in bs.game_files([])]
    docs = [Path('base.cmo')] + sorted(p for p in docs if p.parts[0] == '3D Entities')
    points = {}
    for path in docs:
        if path.stem in ('Level_02', 'Tutorial'):
            src = Path(bs.source_of(str(path))).with_name('objects.nmf')
            for name, point in level_positions(src.read_text()).items():
                if path.stem == 'Level_02' or name.startswith('Tut_'):
                    points[name] = point
    with TemporaryDirectory() as tmp:
        # paired_vm takes one project root. Give the maintenance replay only
        # its own documents and the same host assets, never the original graphs.
        rebuilt = Path(tmp)
        for asset in ('Database.tdb', 'Textures', 'Sounds', 'Text'):
            (rebuilt / asset).symlink_to(a.game / asset)
        for rel in docs:
            (rebuilt / rel).parent.mkdir(parents=True, exist_ok=True)
            (rebuilt / rel).symlink_to(Path(bs.OUT) / 'game' / rel)
        folder = a.output / 'vm'
        folder.mkdir()
        for i, (mode, case, _) in enumerate(CASES):
            (folder / f'{i}.inputs').write_text(case.schedule(points))
            for lane, root in [('original', a.game), ('game', rebuilt)]:
                traces = paired_vm(dispatch, root, mode, [root / p for p in docs], points, case)
                for path, trace in zip(('schedule', 'physical'), traces, strict=True):
                    target = folder / f'{i}-{lane}-{path}.gz'
                    target.write_bytes(gzip.compress(trace.encode(), compresslevel=1, mtime=0))


def collect(a):
    import ballance_source as bs
    from project import replay
    if Path(bs.OUT).exists():
        raise ValueError('use a fresh BallanceSource checkout without out/')
    a.output.mkdir(parents=True)
    (a.output / 'binaries.json').write_text(json.dumps(binaries(a), indent=2))
    a.catalog.mkdir()
    u0.run(a.source, a.unit, 'generate', a.data, a.catalog)
    for name, build in [('registered', a.files), ('registered-core', a.core)]:
        (a.output / (name + '.log')).write_text(u0.run(a.source, 'ctest', '--test-dir', build, '-N'))
    u0.suite(a.source, a.files, a.core, a.data, a.v9, a.output, a.jobs)
    shutil.copyfile(a.files / 'Testing/Temporary/LastTest.log', a.output / 'runtime.log')
    plain = u0.run(a.source, sys.executable, '-B', 'tests/libnmo_roundtrip.py',
                   '--build', a.files, '--data-dir', a.data, '--jobs', a.jobs)
    (a.output / 'plain.log').write_text(plain)
    # H0 has no textual expansion. Reuse just the binding and slot observers.
    probe.HOOKS.pop('files/raw_source.c')
    observer = probe.build_probe(a.source, a.files, a.files / 'h0-probe')
    capture(a.source, a.files, a.data, observer, a.output, int(a.jobs))
    tests = u0.run(a.project, sys.executable, '-B', 'tools/test_ballance_source.py')
    (a.output / 'source-tests.log').write_text(tests)
    for mode in ('build', 'game', 'check'):
        env = {} if mode == 'check' else {'BALLANCE_DIR': str(a.output / 'no-originals')}
        log = u0.run(a.project, sys.executable, '-B', 'tools/ballance_source.py', mode, **env)
        (a.output / f'source-{mode}.log').write_text(log)
    replay(a.cli, a.files / 'tests', a.data, a.output, int(a.jobs))
    vm_runs(a)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('files', 'core', 'lib', 'project', 'game', 'v9', 'output'):
        parser.add_argument(arg, type=lambda name: Path(name).resolve())
    parser.add_argument('--jobs', default='4')
    parser.add_argument('--index-only', action='store_true',
                        help='recheck an existing capture, without running the suites')
    a = parser.parse_args()
    lock = json.loads((HERE / 'reference.json').read_text())
    prepare(a, lock)
    if not a.index_only:
        collect(a)
    if binaries(a) != json.loads((a.output / 'binaries.json').read_text()):
        raise ValueError('local tools differ from capture')
    from snapshot import index
    groups = index(a)
    expected = lock['groups']
    if groups != expected:
        raise ValueError({k: (expected.get(k), groups.get(k)) for k in groups.keys() | expected.keys()
                          if groups.get(k) != expected.get(k)})
    print('H0 index verified' if a.index_only else 'H0 verified')


if __name__ == '__main__':
    main()
