"""Check that lifted scripts stand on their own: lift each document of a local
Virtools corpus, drop what only its bindings use, and compile the rest as a
new document.

The lift keeps `document.script_bindings`, `object_order` and `layout` so a
bound rebuild is byte-identical. Without them a script must still be a legal
source: this removes them, and the parameter records that only bound scripts
own, then runs `compile --new` and lifts the result again. Documents listed in
KNOWN must still fail with the reason given there, so a gap that closes or
changes is noticed.

With --compare it also checks the physical link sequence and data graph.
This is a structural check only. Both documents are compared in the form
behavior_graphs.py describes, which leaves out names, IDs and editor data.
"""

import argparse
import collections
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import behavior_graphs  # noqa: E402

# Documents whose objects refer to records their scripts create.
KNOWN = {}
PARAMETER = re.compile(r'^object ("[^"]*"|[^ :]+): (ParameterIn|ParameterOut|ParameterLocal|ParameterOperation)\b')
WORD = re.compile(r'("(?:[^"\\]|\\.)*"|[A-Za-z_][A-Za-z0-9_.]*)(?!\s*:)(?![A-Za-z0-9_."])')
BOUND = re.compile(r'^    (script_bindings|object_order|layout):')


def roots(text):
    """Top-level declarations, each as its lines."""
    out, current = [], []
    for line in text.split('\n'):
        if line and not line[0].isspace() and not line.startswith('}') and current:
            out.append(current)
            current = []
        current.append(line)
    if current:
        out.append(current)
    return out


def unbound(text):
    """The source without its bindings and the records only they use."""
    declared = roots(text)

    def parameter(r):
        m = PARAMETER.match(r[0])
        return m.group(1).strip('"') if m else None

    def names(r):
        return {w.strip('"') for w in WORD.findall('\n'.join(r[1:]))}

    parameters = {parameter(r): r for r in declared if parameter(r)}
    keep, todo = set(), []
    for r in declared:
        if not parameter(r) and not r[0].startswith(('script', 'document')):
            todo += [w for w in names(r) if w in parameters]
    while todo:
        w = todo.pop()
        if w not in keep:
            keep.add(w)
            todo += [x for x in names(parameters[w]) if x in parameters]
    out = []
    for r in declared:
        n = parameter(r)
        if n and n not in keep:
            continue
        if r[0].startswith('document'):
            kept, skip = [], False
            for line in r:
                if re.match(r'^    [a-z_]+:', line):
                    skip = bool(BOUND.match(line))
                if not skip or line == '}':
                    kept.append(line)
            r = kept
        out += r
    return '\n'.join(out)


def first_error(result):
    lines = (result.stderr or result.stdout).split('\n')
    line = next((l for l in lines if l.startswith('Error')), lines[0] if lines else '')
    return re.sub(r'\s*\(in [^)]*\)', '', line).strip()


def check(cli, path, compare=False):
    with tempfile.TemporaryDirectory(prefix='nmf-standalone-') as tmp:
        work = Path(tmp)
        lifted, source, built = work / 'lifted.nmf', work / 'standalone.nmf', work / 'standalone.nmo'
        run = lambda *a: subprocess.run([*cli, *map(str, a)], capture_output=True, text=True,
                                        errors='replace', timeout=600)
        result = run('decompile', '--objects', '--lift', path, '-o', lifted)
        if result.returncode:
            return 'lift', first_error(result)
        text = lifted.read_text(encoding='utf-8')
        # Keep this result independent of the unbound compiler. Recompile
        # in an empty directory with neither the original nor a companion.
        detached = work / 'detached'
        detached.mkdir()
        only = detached / 'only.nmf'
        only.write_text(text, encoding='utf-8')
        bound = detached / 'bound.nmo'
        result = run('compile', '--new', only, '-o', bound)
        if result.returncode:
            return 'bound compile', first_error(result)
        if bound.read_bytes() != path.read_bytes():
            return 'bound bytes', 'first rebuild differs'
        if not re.search(r'^script ', text, re.M):
            if re.search(r'^object .*: Behavior ', text, re.M):
                return 'records only', ''
            return 'no scripts', ''
        source.write_text(unbound(text), encoding='utf-8')
        result = run('compile', '--new', source, '-o', built)
        if result.returncode:
            detail = first_error(result)
            return ('static rejection' if 'E_FLOW_STATIC' in detail else 'compile'), detail
        result = run('decompile', '--objects', '--lift', built, '-o', work / 'again.nmf')
        if result.returncode:
            return 'relift', first_error(result)
        if not compare:
            return 'ok', ''
        views = []
        for document, view in ((path, work / 'original.nmf'), (built, work / 'built.nmf')):
            result = run('decompile', '--objects', document, '-o', view)
            if result.returncode:
                return 'decompile', first_error(result)
            views.append(view.read_text(encoding='utf-8'))
        return 'ok', behavior_graphs.kinds(*behavior_graphs.compare(*views))


def main():
    args = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    args.add_argument('--cli', type=Path, required=True, help='nemoflow executable')
    args.add_argument('--data-dir', type=Path, required=True)
    args.add_argument('--library', type=Path, default=Path(__file__).resolve().parent.parent / 'library')
    args.add_argument('--root', type=Path, required=True, help='corpus directory')
    args.add_argument('--jobs', type=int, default=2)
    args.add_argument('--compare', action='store_true',
                      help='also compare behavior graphs with the original')
    opts = args.parse_args()
    root = opts.root.resolve()
    paths = sorted(p for p in root.rglob('*') if p.is_file() and p.suffix.lower() in ('.cmo', '.nmo'))
    if not paths:
        args.error('no documents found')
    cli = [opts.cli.resolve(), '--data-dir', opts.data_dir.resolve(), '--library', opts.library.resolve()]
    with ThreadPoolExecutor(max_workers=opts.jobs) as pool:
        results = list(pool.map(lambda p: check(cli, p, opts.compare), paths))
    failures, passed, without, same = [], 0, 0, 0
    totals, documents = collections.Counter(), collections.Counter()
    for path, (stage, why) in zip(paths, results):
        known = KNOWN.get(path.name)
        if stage not in ('lift', 'bound compile', 'bound bytes'):
            print(f'{path.relative_to(root)}: bound bytes identical, unbound {stage}, execution not run')
        if stage == 'no scripts':
            without += 1
        elif stage == 'ok' and not known:
            passed += 1
            if opts.compare and not why:
                same += 1
            elif opts.compare:
                failures.append(f'{path.relative_to(root)}: structure differs: '
                                f'{sum(why.values())} differences')
                totals.update(why)
                documents.update(why.keys())
        elif stage == 'ok':
            failures.append(f'{path.relative_to(root)}: now compiles; remove it from KNOWN')
        elif not known or known not in why:
            failures.append(f'{path.relative_to(root)}: {stage}: {why}')
    print(f'{passed} documents with scripts compile standalone, {len(KNOWN)} known gaps, '
          f'{without} without scripts')
    if opts.compare:
        print(f'{same} of {passed} match the original graph and link order')
        for kind, count in totals.most_common():
            print(f'{count:7} in {documents[kind]:2} documents: {kind}')
    if failures:
        raise SystemExit('\n'.join(failures))


if __name__ == '__main__':
    main()
