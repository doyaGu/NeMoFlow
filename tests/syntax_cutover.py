"""Check the complete pre-switch and 0.2 managed publications on private copies.

Run from a clean checkout after both file suites, with the frozen M0 toolchain,
M0 file build, new file build and new libnmo data directory, in that order.
"""
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
import os
import re
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile

from document_migration import digest, ledger


def require(condition, item):
    if not condition:
        raise ValueError(f'inconsistent migration input or replay: {item}')


def verify_tools(tools, data):
    lock = json.loads(Path('docs/syntax-proposal/m0.lock.json').read_text())
    for name, expected in lock['sha256'].items():
        require(digest(tools / name) == expected, name)
        if name.startswith('share/'):
            require(digest(data / Path(name).name) == expected, name)
    tree = subprocess.check_output(['git', 'ls-tree', '-r', lock['NeMoFlow']]).splitlines(True)
    for pattern, spec in lock['source_set'].items():
        records = [r for r in tree if r.endswith((pattern[1:] + '\n').encode())]
        require(len(records) == spec['count'] and
                sha256(b''.join(records)).hexdigest() == spec['git_ls_tree_r_sha256'], pattern)
        names = {r.split(b'\t')[1].strip().decode() for r in records}
        current = subprocess.check_output(['git', 'ls-files', pattern], text=True)
        require(names == set(current.splitlines()), pattern)
    libraries = {p.name: p.read_bytes() for p in (tools / 'library').glob('*.nmf')}
    pinned = subprocess.check_output(['git', 'ls-tree', lock['library_tree']], text=True)
    require(set(libraries) == {r.split('\t')[1] for r in pinned.splitlines()}, 'M0 declarations')
    for name, content in libraries.items():
        require(content == subprocess.check_output(['git', 'show', lock['library_tree'] + ':' + name]), name)
    return lock


def replay(cli, env, folder, name):
    graph = folder / (name + '.nmo')
    patch = folder / (name + '.patch.json')
    source = folder / (name + '.nmf')
    origin = folder / 'origin.nmo'
    manifest = json.loads(Path(str(graph) + '.flow-commit.json').read_text())
    require(manifest['state'] == 'committed' and manifest['logical_name'] == graph.name, graph)
    mapping = Path(str(graph) + '.flow-map.json')
    generation = manifest['generation']
    require(re.fullmatch('[0-9a-f]{64}', generation), graph)
    require(json.loads(mapping.read_text())['generation'] == generation, mapping)
    for role, path in dict(graph=graph, origin=origin, map=mapping, patch=patch).items():
        item = manifest['artifacts'][role]
        stored = folder / item['path']
        require(stored.parent == folder / (graph.name + '.flow-artifacts') / generation and
                stored.stat().st_size == item['length'] and digest(stored) == item['sha256'] == digest(path), path)
    expected = ledger(graph)
    state = json.loads(patch.read_text())['target_state_sha256']
    require(expected['source_sha256'] == state == manifest['source_sha256'], source)
    with tempfile.TemporaryDirectory(prefix='nmf-cutover-') as tmp:
        # Reading a published graph takes a sibling protocol lock. Keep
        # the complete selected generation and both sidecars together.
        root = Path(tmp)
        for path in (graph, mapping, patch, source, origin, Path(str(graph) + '.flow-commit.json')):
            shutil.copyfile(path, root / path.name)
        artifacts = Path(graph.name + '.flow-artifacts') / generation
        shutil.copytree(folder / artifacts, root / artifacts)
        for mode in ('plain', 'lift'):
            for suffix in ('.nmf', '.raw.nmf'):
                file = name + '.' + mode + suffix
                shutil.copyfile(folder / file, root / file)

        def run(*args):
            child = subprocess.run([*cli, *args], cwd=tmp, env=env, capture_output=True, timeout=180)
            if child.returncode:
                raise ValueError((name, args, child.stderr[-500:]))
        run('compile', source.name, origin.name, '--managed', '-o', 'source.nmo', '--emit-patch', 'source.patch.json')
        require(digest(Path(tmp) / 'source.patch.json') == digest(patch), patch)
        run('apply-patch', patch.name, origin.name, '-o', 'replay.nmo')
        for mode in ('plain', 'lift'):
            run('compile', f'{name}.{mode}.nmf', graph.name, '-o', mode + '.nmo')
        for mode in ('source', 'replay', 'plain', 'lift'):
            result = Path(tmp) / (mode + '.nmo')
            require(digest(result) == digest(graph), result)
            if mode in ('source', 'replay'):
                require(ledger(result) == expected, result)
    # Only the spelling and its dependent digests change across grammars.
    del expected['source_sha256']
    for region in expected['regions']:
        del region['region_source'], region['after_sha256']
    return expected


def check(tools, old, new, data):
    lock = verify_tools(tools, data)
    profile = ['--target', lock['target'], '--profile', lock['compile_profile']]
    previous = [tools / 'cli/nemoflow', '--library', tools / 'library',
                '--data-dir', tools / 'share/libnmo/data', *profile]
    current = [new / 'cli/nemoflow', '--library', Path('library').resolve(), '--data-dir', data, *profile]
    env = dict(os.environ, DYLD_LIBRARY_PATH=str(tools / 'lib'), LD_LIBRARY_PATH=str(tools / 'lib'))

    # Exercise rollback, switch and rollback again without a fallback parser.
    example = 'examples/merge.nmf'
    old_source = subprocess.check_output(['git', 'show', lock['NeMoFlow'] + ':' + example])
    new_source = Path(example).read_bytes()
    with tempfile.TemporaryDirectory(prefix='nmf-switch-') as tmp:
        root = Path(tmp)
        for i, (cli, process_env, good, bad) in enumerate((
                (previous, env, old_source, new_source), (current, None, new_source, old_source),
                (previous, env, old_source, new_source))):
            source, target = root / 'input.nmf', root / f'{i}.nms'
            command = [*cli, 'compile', '--new', source, '-o', target]
            source.write_bytes(bad)
            rejected = subprocess.run(command, capture_output=True, env=process_env, timeout=60)
            require(rejected.returncode == 2 and b'E_FLOW_SYNTAX' in rejected.stderr and not target.exists(), cli)
            source.write_bytes(good)
            subprocess.run(command, check=True, capture_output=True, env=process_env, timeout=60)
            require(digest(target) == digest(root / '0.nms'), target)

    def compare(case):
        lane = 'tests/managed-' + case.parent.name
        before = replay(previous, env, old / lane, case.stem)
        after = replay(current, None, new / lane, case.stem)
        require(before == after, case)

    cases = [f for lane in ('scenarios', 'messages') for f in sorted((Path('tests') / lane).glob('*.scn'))]
    require(len(cases) == lock['source_set']['*.scn']['count'], 'managed cases')
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(compare, cases))
    print(f'{len(cases)} matching managed graphs, both toolchains checked source, patch, plain and lift')


if __name__ == '__main__':
    check(*(Path(arg).resolve() for arg in sys.argv[1:]))
