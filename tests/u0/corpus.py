"""Index the old compiler's decisions, including unsuccessful --new attempts."""
import csv
import gzip
import hashlib
import json
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from probe import observe


def sha(data):
    return hashlib.sha256(data).hexdigest()


def capture(source, build, data, probe, out, jobs):
    tests = build / 'tests'
    inputs = sorted(map(Path, (tests / "extensions.list").read_text().splitlines()), key=str)
    names = [str(p.relative_to(source)) for p in inputs]
    if names != subprocess.check_output(['git', 'ls-files', '*.nmf'], cwd=source, text=True).splitlines():
        raise ValueError('CTest input list differs from pinned tree')
    with (source / 'tests/libnmo-corpus.tsv').open() as stream:
        routes = {r['source']: r for r in csv.DictReader(stream, delimiter='\t')}
    if set(routes) != {p.stem for p in inputs if p.parent.name in ('scenarios', 'corpus')}:
        raise ValueError('engine inventory differs')
    flags = ['--library', source / 'library', '--data-dir', data,
             '--target', 'nmo-ext', '--profile', 'libnmo-message-v1']
    cli = [build / 'cli/nemoflow', *flags]

    def capture_one(path):
        name = str(path.relative_to(source))
        folder = out / 'sources' / name
        folder.mkdir(parents=True)
        row = dict(source=sha(path.read_bytes()), role=path.parent.name)
        if path.parent.name in ('scenarios', 'corpus'):
            row['engine'] = routes[path.stem]

        def clean(msg):
            for prefix, alias in [(folder, '$CASE'), (source, '$SRC'), (build, '$BUILD'), (data, '$DATA')]:
                msg = msg.replace(str(prefix), alias)
            return msg.strip()

        dump = subprocess.check_output([tests / 'test_nmf_corpus', 'dump', path], cwd=folder)
        (folder / 'ast.gz').write_bytes(gzip.compress(dump, mtime=0))
        row['dump'] = sha(dump)
        static = subprocess.run([tests / 'test_nmf_semantics', 'analyze', path], cwd=folder,
                                text=True, capture_output=True)
        if static.returncode not in (0, 1, 2, 3):
            raise ValueError((name, static.returncode))
        row['static'] = [static.returncode, clean(static.stderr + static.stdout)]
        suffix = '.nmo' if name in ('examples/document.nmf', 'examples/native-document.nmf',
                                    'tests/bound_handler.nmf') else '.nms'
        target = folder / ('first' + suffix)
        args = ['compile', '--new', path, '-o', target]
        run = subprocess.run([*cli, *args], cwd=folder, capture_output=True, text=True)
        binary = target.read_bytes() if not run.returncode else None
        target.unlink(missing_ok=True)
        bindings = folder / 'bindings.tsv'
        rc, error, _ = observe([probe, *flags, *args], folder, source, bindings)
        if (rc, error) != (run.returncode, run.stderr.strip()):
            raise ValueError((name, rc, error, run.stderr))
        row['bindings'] = sha(bindings.read_bytes())
        row['new'] = [rc, clean(run.stderr + run.stdout)]
        if binary is not None:
            if target.read_bytes() != binary:
                raise ValueError(f'{name}: observer changed output')
            row['binary'] = sha(binary)
            for mode in ('plain', 'lift'):
                src, rebuilt = folder / (mode + '.nmf'), folder / (mode + suffix)
                opts = ['--lift'] if mode == 'lift' else []
                for command in (['decompile', *opts, target, '-o', src],
                                ['check', src, target], ['compile', src, target, '-o', rebuilt]):
                    subprocess.run([*cli, *command], cwd=folder, check=True, stdout=subprocess.DEVNULL)
                if rebuilt.read_bytes() != binary:
                    raise ValueError((name, mode))
                row[mode] = sha(src.read_bytes())
        return row

    with ThreadPoolExecutor(jobs) as pool:
        rows = dict(zip(names, pool.map(capture_one, inputs), strict=True))
    (out / 'sources.json').write_text(json.dumps(rows, indent=2, ensure_ascii=False))
