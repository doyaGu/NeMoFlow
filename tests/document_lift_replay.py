"""Rebuild each document from a single relocated lift and compare live project traces."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
import re

import behavior_graphs
import document_standalone as standalone
from nmf_unbind import standalone as unbind
from document_replay import level_positions
from document_listeners import listener_routes


def rebuild(options, directory, path):
    def call(*args, cwd):
        r = run(args, cwd=cwd, capture_output=True, text=True, timeout=300)
        if r.returncode:
            raise ValueError(f'{path.name}: {args[1]}: {r.stderr[-500:]}')

    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        source = work / 'main.nmf'
        cli = [options.cli, '--data-dir', options.data, '--library', options.library]
        call(*cli, 'decompile', '--objects', '--lift', path, '-o', source, cwd=work)
        text = source.read_text()
        scripts = re.findall(r'^script ', text, re.M)
        if re.search(r'^object .*: Behavior ', text, re.M) and not scripts:
            raise ValueError(f'{path}: script projection failed')
    target = directory / path.relative_to(options.root)
    target.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / 'main.nmf').write_text(text)
        call(options.unit, 'compile', '--library', options.library, '-o', target, 'main.nmf', cwd=work)
        if target.read_bytes() != path.read_bytes():
            raise ValueError(f'{path}: first build changed bytes')
        call(*cli, 'decompile', '--objects', '--lift', target, '-o', 'again.nmf', cwd=work)
        if (work / 'again.nmf').read_text() != text:
            raise ValueError(f'{path}: noncanonical second lift')
        if options.packages:
            package = work / 'graph.nmfp'
            call(*cli, 'decompile', '--objects', '--lift', target, '-o', package, cwd=work)
            with TemporaryDirectory() as other:
                moved = Path(other) / 'moved.nmfp'
                package.rename(moved)
                call(*cli, 'check', moved, cwd=other)
                actual = Path(other) / 'first.nmo'
                call(options.unit, 'compile', '--library', options.library, '-o', actual, moved, cwd=other)
                if target.read_bytes() != actual.read_bytes():
                    raise ValueError(f'{path}: relocated package changed bytes')
        if not scripts:
            return path, target, level_positions(text), None, []
        if options.unbind:
            view = work / 'plain.nmf'
            view.write_text(unbind(text))
            plain = work / 'plain.nmo'
            result = run([*cli, 'compile', '--new', view, '-o', plain], cwd=work,
                         capture_output=True, text=True, timeout=300)
            if result.returncode:
                first = result.stderr.partition('\n')[0]
                # Only the two audited reasons for retaining physical order
                # may prevent a plain build. Do not mask a new diagnostic.
                conflict = re.match(r"Error: E_FLOW_STATIC \d+:\d+: Pulse conflict on "
                                    r"(?:delayed .+|.+ access 'unknown host resource') without ordering ", first)
                if result.returncode != 2 or plain.exists() or not conflict:
                    raise ValueError(f'{path}: {result.stderr[:300]}')
                print(f'{path.name}: exact dependency: {first}', flush=True)
            else:
                a = [options.dispatch, options.data]
                call(*cli, 'decompile', '--objects', plain, '-o', 'plain-graph.nmf', cwd=work)
                call(*cli, 'decompile', '--objects', target, '-o', 'original-graph.nmf', cwd=work)
                if standalone.execution(a, plain, (work / 'plain-graph.nmf').read_text()) != \
                        standalone.execution(a, target, (work / 'original-graph.nmf').read_text()):
                    raise ValueError(f'{path}: unbound execution differs')
                print(f'{path.name}: unbound execution matched', flush=True)
        trace = []
        maps = []
        watchers = []
        for doc in (path, target):
            call(*cli, 'decompile', '--objects', doc, '-o', 'graph.nmf', cwd=work)
            view = (work / 'graph.nmf').read_text()
            trace.append(standalone.execution([options.dispatch, options.data], doc, view))
            graph = behavior_graphs.Graphs(view)
            maps.append(standalone.positions(graph))
            if doc == path and doc.name == 'Gameplay.nmo':
                watchers = listener_routes(graph)
        if trace[0] != trace[1]:
            raise ValueError(f'{path}: execution differs')
        return path, target, {}, maps, watchers


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('cli', 'unit', 'dispatch', 'data', 'root', 'library'):
        parser.add_argument('--' + arg, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument('--jobs', type=int, default=3)
    parser.add_argument('--packages', action='store_true')
    parser.add_argument('--unbind', action='store_true')
    options = parser.parse_args()
    docs = sorted(p for p in options.root.rglob('*') if p.suffix.lower() in ('.nmo', '.cmo'))
    rebuilt, paths, points, listeners = {}, {}, {}, []
    with TemporaryDirectory() as tmp:
        with ThreadPoolExecutor(options.jobs) as pool:
            for path, target, positions, maps, subscriptions in pool.map(
                    lambda p: rebuild(options, Path(tmp), p), docs):
                rebuilt[path] = target
                if maps:
                    paths[path] = maps
                if positions:
                    points[path.stem] = positions
                listeners.extend(subscriptions)
        print(f'{len(docs)} independent byte matches, {len(paths)} scripted documents', flush=True)
        standalone.project([options.dispatch, options.data], options.root, rebuilt, paths, points,
                           listeners, options.jobs)


if __name__ == '__main__':
    main()
