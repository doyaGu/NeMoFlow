"""Replay U0 on private checkouts. See reference.json for revisions and options.

Pass the two NeMoFlow Ninja build directories, libnmo's installed Release
build tree, BallanceSource checkout, game directory, local/v9 and a fresh
output directory, in that order. Configure core with the local corpus/
present. Use a clean files build and point libnmo_DIR at the private install.
Only the old tests, compiler and BallanceSource tools are loaded.
"""
import argparse
from collections import Counter
import json
import os
import platform
from pathlib import Path
import re
import subprocess
import sys

from corpus import capture, sha
from probe import build_probe, documents


def run(cwd, *cmd, **env):
    proc = subprocess.run(cmd, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          env={**os.environ, **env})
    if proc.returncode:
        raise RuntimeError((cmd, proc.returncode, proc.stdout[-2000:]))
    return proc.stdout


def cache(build):
    return dict(re.findall(r'^(\w+):\w+=(.*)$', (build / 'CMakeCache.txt').read_text(), re.M))


def check_tree(root, commit):
    if (run(root, 'git', 'rev-parse', 'HEAD').strip() != commit or
            run(root, 'git', 'status', '--porcelain')):
        raise ValueError(f'{root}: expected clean checkout of {commit}')


def digest(rows):
    return sha(json.dumps(rows, sort_keys=True, separators=(',', ':')).encode())


def files(root, paths):
    return {str(p.relative_to(root)): sha(p.read_bytes()) for p in sorted(paths)}


def inventory(source, core, tests):
    candidates = {}
    pattern = re.compile(r'\.nmf\b|\b(script|block|overlay|operation|behavior|extern|document|'
                         r'object|flow|on|wire|link|graph|node|import|use|include)\s+[\w{"$]')
    for rel in run(source, 'git', 'ls-files', 'tests', 'examples').splitlines():
        p = source / rel
        if p.suffix not in ('.cmake', '.c', '.h', '.cpp', '.py', '.inc') and p.name != 'CMakeLists.txt':
            continue
        hits = [n for n, line in enumerate(p.read_text().splitlines(), 1) if pattern.search(line)]
        if hits:
            candidates[rel] = [sha(p.read_bytes()), hits]
    local = (core / 'tests/corpus-local.list').read_text().splitlines()
    generated = files(tests, tests.rglob('*.nmf'))
    for name, checksum in files(core / 'tests', (core / 'tests').rglob('*.nmf')).items():
        if generated.get(name) != checksum:
            raise ValueError(f'{name}: core output differs from files build')
    return dict(local=files(source, (Path(p) for p in local)),
                generated=generated, embedded_candidates=candidates)


def bindings(root, folder, bs):
    rows, used = {}, set()
    for lane, entry in [('src', bs.source_of), ('game', bs.game_source)]:
        for rel in bs.game_files([]):
            key = f'{lane}/{rel}'
            path = folder / key / 'bindings.tsv'
            src = str(Path(entry(rel)).relative_to(root))
            used.add(src)
            counts = Counter()
            for line in path.read_text().splitlines():
                fields = line.split('\t')
                if not fields[0].endswith('.nmf'):
                    continue
                owner, start, end, kind, target, lo, hi = fields
                used.update((owner, target))
                counts[kind] += 1
                if kind == 'use':
                    p = root / owner
                    name = p.read_bytes()[int(start):int(end)].split(b'"')[1].decode()
                    if (p.parent / name).resolve() != (root / target).resolve():
                        counts['ancestor'] += 1
            rows[key] = [src, counts, sha(path.read_bytes())]
    tracked = set(run(root, 'git', 'ls-files', '*.nmf', '*.bin').splitlines())
    if used != tracked:
        raise ValueError(f'unaccounted inputs: {used ^ tracked}')
    return rows


def scenarios(log):
    lines = log.read_text().splitlines()
    cases = [line for line in lines if line.endswith('player data matched')]
    if len(cases) != 132 or lines[-1] != '424640 paired frames matched':
        raise ValueError(f'{log}: incomplete project replay')
    # Parallel graph discovery changes the order of independent hosts.
    # The pinned dispatcher compares events within each job in strict order.
    return sorted(cases), sorted(line for line in lines if line.startswith('link '))


def suite(source, build, core, data, v9, out, jobs):
    cli, tests = build / 'cli/nemoflow', build / 'tests'
    for name, tree in [('ctest', build), ('core', core)]:
        (out / f'{name}.log').write_text(run(source, 'ctest', '--test-dir', tree,
                                             '--output-on-failure', '-j', jobs))
    for seed in ('first', 'second'):
        hosts = tests / 'corpus-hosts'
        for lane, listing, required, extra in [
                ('engine', hosts / 'all.list', source / 'tests/corpus/engine.required',
                 [source / 'tests/libnmo-corpus.tsv']),
                ('controls', hosts / 'controls/cases.list', hosts / 'controls/required', [])]:
            folder = out / lane / seed
            folder.mkdir(parents=True)
            log = run(folder, tests / 'test_nmf_engine', data, folder, listing, required, seed, *extra)
            (folder / 'run.log').write_text(log.strip())
    common = ['--cli', cli, '--data-dir', data, '--library', source / 'library']
    docs = [*common, '--root', os.environ['BALLANCE_DIR'], '--dispatch',
            tests / 'test_nmf_document_dispatch', '--project']
    for name, script, args in [
            ('rt', 'libnmo_roundtrip', ['--build', build, '--data-dir', data, '--registered', '--jobs', jobs]),
            ('v9', 'document_v9_inventory', [*common, *sorted(v9.glob('*/*.NMO'))]),
            ('inventory', 'document_inventory', [*docs, '--report', out / 'doc-inventory.md']),
            ('retail', 'document_standalone', [*docs, '--retail', '--jobs', jobs])]:
        (out / f'{name}.log').write_text(run(source, sys.executable, '-B', f'tests/{script}.py', *args))


def index(a, source, data, bs):
    out = a.output
    info = inventory(source, a.core, a.files / 'tests')
    assets = [a.game / 'Database.tdb']
    for folder in ('Textures', 'Sounds', 'Text'):
        assets.extend(p for p in (a.game / folder).rglob('*') if p.is_file())
    info['assets'] = files(a.game, assets)
    info['v9'] = files(a.v9, a.v9.glob('*/*.NMO'))
    info['catalog'] = files(data, data.glob('*.json'))
    info['submodules'] = {}
    lib = Path(cache(a.lib)['CMAKE_HOME_DIRECTORY'])
    for line in run(lib, 'git', 'ls-tree', '-r', 'HEAD').splitlines():
        if line.startswith('160000 '):
            _, _, commit, path = line.split()
            check_tree(lib / path, commit)
            info['submodules'][path] = commit
    lua = a.lib / '_deps/lua_upstream-src/src'
    info['lua'] = files(lua, (p for p in lua.iterdir() if p.suffix in ('.c', '.h')))
    info['host'] = dict(platform=platform.system(), arch=platform.machine(), os=platform.mac_ver()[0],
                        cc=run(source, cache(a.lib)['CMAKE_C_COMPILER'], '--version').splitlines()[0],
                        cmake=run(source, 'cmake', '--version').splitlines()[0],
                        ninja=run(source, 'ninja', '--version').strip(),
                        mpg123=sha(Path(cache(a.lib)['NMO_MPG123_LIBRARY']).read_bytes()))
    info['library'] = files(source, (source / 'library').glob('*.nmf'))
    info['bindings'] = bindings(a.project, out / 'probe', bs)
    info['sources'] = json.loads((out / 'sources.json').read_text())
    info['documents'] = json.loads((out / 'documents.json').read_text())
    for name, row in info['sources'].items():
        folder = out / 'sources' / name
        if sha((folder / 'bindings.tsv').read_bytes()) != row['bindings']:
            raise ValueError(f'{name}: binding trace differs')
        if 'binary' in row:
            first, = folder.glob('first.nm[os]')
            if sha(first.read_bytes()) != row['binary']:
                raise ValueError(f'{name}: compiled output differs')
    for rel, row in info['documents'].items():
        for lane, root in [('original', a.game), ('src', Path(bs.OUT)), ('game', Path(bs.OUT) / 'game')]:
            if sha((root / rel).read_bytes()) != row[lane]:
                raise ValueError(f'{rel}: {lane} bytes differ')
    info['project'], info['listeners'] = scenarios(out / 'project.log')
    if (info['project'], info['listeners']) != scenarios(out / 'retail.log'):
        raise ValueError('project runs differ')
    for name in ('core', 'ctest'):
        log = (out / (name + '.log')).read_text()
        passed = sorted(re.findall(r'Test\s+#\d+: (\S+) .*Passed', log))
        if f'100% tests passed out of {len(passed)}' not in log:
            raise ValueError(f'{name}: incomplete CTest run')
        info[name] = passed
    for lane in ('engine', 'controls'):
        for seed in ('first', 'second'):
            info[lane + '_' + seed] = (out / lane / seed / 'run.log').read_text().splitlines()
    info['roundtrip'] = (out / 'rt.log').read_text().splitlines()
    (out / 'index.json').write_text(json.dumps(info, ensure_ascii=False, indent=2) + '\n')
    return {k: v if k in ('host', 'submodules') else [len(v), digest(v)] for k, v in info.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('files', 'core', 'lib', 'project', 'game', 'v9', 'output'):
        parser.add_argument(arg, type=lambda p: Path(p).resolve())
    parser.add_argument('--jobs', default='4')
    parser.add_argument('--index-only', action='store_true',
                        help='verify existing captures and current inputs without rerunning tests')
    a = parser.parse_args()
    lock = json.loads(Path(__file__).with_name('reference.json').read_text())
    source = Path(cache(a.files)['CMAKE_HOME_DIRECTORY'])
    prefix = Path(cache(a.lib)['CMAKE_INSTALL_PREFIX'])
    data = prefix / 'share/libnmo/data'
    lib = Path(cache(a.lib)['CMAKE_HOME_DIRECTORY'])
    for repo, tree in [('NeMoFlow', source), ('libnmo', lib), ('BallanceSource', a.project)]:
        check_tree(tree, lock['commits'][repo])
    for name in ('core', 'files', 'lib'):
        conf = cache(getattr(a, name))
        if Path(conf['CMAKE_HOME_DIRECTORY']) != (lib if name == 'lib' else source):
            raise ValueError(f'{name}: wrong sources')
        for key, expected in lock['cmake'][name].items():
            if conf.get(key) != expected:
                raise ValueError((name, key, conf.get(key), expected))
    cli = a.files / 'cli/nemoflow'
    loaded = run(source, cli, '--help', DYLD_PRINT_LIBRARIES='1')
    if str(prefix / 'lib/libnmo.') not in loaded or Path(cache(a.files)['libnmo_DIR']) != prefix / 'lib/cmake/libnmo':
        raise ValueError('CLI did not load the reference library')
    os.environ.update(NEMOFLOW=str(cli), BALLANCE_DIR=str(a.game), NMO_DATA_DIR=str(data))
    sys.path[:0] = [str(a.project / 'tools'), str(source / 'tests')]
    import ballance_source as bs
    from project import replay
    # Absolute rpaths affect binary hashes. Keep those local to each build.
    binaries = [cli, a.files / 'tests/test_nmf_document_dispatch',
                a.files / 'tests/test_nmf_engine', (prefix / 'lib/libnmo.dylib').resolve()]
    binary_hashes = {str(p): sha(p.read_bytes()) for p in binaries}
    record = a.output / 'binaries.json'
    if a.index_only:
        if json.loads(record.read_text()) != binary_hashes:
            raise ValueError('captured binaries differ from current build')
    else:
        a.output.mkdir(parents=True)
        record.write_text(json.dumps(binary_hashes, indent=2))
        (a.output / 'cli-version.log').write_text(loaded)
        suite(source, a.files, a.core, data, a.v9, a.output, a.jobs)
        for mode in ('game', 'build', 'check'):
            run(a.project, sys.executable, '-B', 'tools/ballance_source.py', mode)
        run(a.project, sys.executable, '-B', 'tools/test_ballance_source.py')
        observer = build_probe(source, a.files, a.files / 'u0')
        capture(source, a.files, data, observer, a.output, int(a.jobs))
        documents(bs, observer, a.output / 'probe')
        replay(cli, a.files / 'tests', data, a.output, int(a.jobs))
    actual = index(a, source, data, bs)
    if actual != lock['groups']:
        raise ValueError({k: actual.get(k) for k in actual.keys() | lock['groups'].keys()
                          if actual.get(k) != lock['groups'].get(k)})
    print('U0 index verified' if a.index_only else 'U0 verified')


if __name__ == '__main__':
    main()
