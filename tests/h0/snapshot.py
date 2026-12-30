"""Build a portable index; retain full diagnostics, graph rows and traces locally."""
import csv
import gzip
import json
import os
import re
from pathlib import Path

import verify as u0
from corpus import sha


def require(condition, evidence):
    if not condition:
        raise ValueError(evidence)


def source_index(a):
    rows = json.loads((a.output / 'sources.json').read_bytes())
    names = u0.run(a.source, 'git', 'ls-files', '*.nmf').splitlines()
    require(sorted(rows) == names, 'tracked NMF coverage')
    for name, row in rows.items():
        folder = a.output / 'sources' / name
        require(row['source'] == sha((a.source / name).read_bytes()), name)
        require(row['dump'] == sha(gzip.decompress((folder / 'ast.gz').read_bytes())), name)
        raw = (folder / 'bindings.tsv').read_bytes()
        require(sha(raw) == row['bindings'], name)
        # U0 removes the checkout prefix but leaves the absolute byte count
        # in unit_link.c's <length>:<path><name> document key. Validate the
        # count before making just that path relative. Keep name, ID and span.
        path = name.encode()
        absolute = os.fsencode(a.source / name)
        key = b'root\t%d:' % len(absolute) + path
        local = b'root\t%d:' % len(path) + path
        lines = raw.splitlines(keepends=True)
        for i, line in enumerate(lines):
            if line.startswith(b'root\t'):
                require(line.startswith(key), (name, line))
                lines[i] = local + line[len(key):]
        row['bindings'] = sha(b''.join(lines))
        require(row['new'][0] == (0 if 'binary' in row else 2), (name, row['new']))
        products = list(folder.glob('first.nm[os]'))
        require(len(products) == int('binary' in row), (name, 'output'))
        if 'binary' in row:
            first, = products
            require(sha(first.read_bytes()) == row['binary'], name)
            for mode in ('plain', 'lift'):
                require((folder / (mode + first.suffix)).read_bytes() == first.read_bytes(), (name, mode))
                require(sha((folder / (mode + '.nmf')).read_bytes()) == row[mode], (name, mode))
    return rows


def graph_index(a, rows):
    from libnmo_roundtrip import inventory
    with (a.source / 'tests/libnmo-corpus.tsv').open() as stream:
        routes = list(csv.DictReader(stream, delimiter='\t'))
    expected = {r['source']: r for r in routes}
    actual = {Path(k).stem: r['engine'] for k, r in rows.items() if 'engine' in r}
    require(actual == expected and len(routes) == len(actual), 'corpus routes')
    for seed in ('first', 'second'):
        lines = (a.output / 'engine' / seed / 'run.log').read_text().splitlines()
        require(sorted(line.partition(':')[0] for line in lines[:-2]) == sorted(expected), seed)
    result = {}
    for category, path in inventory(a.files, routes, True):
        key = path.relative_to(a.files / 'tests').as_posix()
        require(key not in result, key)
        result[key] = [category, sha(path.read_bytes())]
    for stem in ('plain', 'rt'):
        log = (a.output / f'{stem}.log').read_text().splitlines()
        n = len(result) if stem == 'rt' else sum(1 for _ in inventory(a.files, routes, False))
        require(log[-1] == f'{n} graphs, {n*2} byte-identical round trips (plain + lift)', log)
    return result


def project_index(a):
    import ballance_source as bs
    from document_standalone import check_types
    docs = json.loads((a.output / 'documents.json').read_bytes())
    require(sorted(bs.game_files([])) == sorted(docs), 'document coverage')
    tests = (a.output / 'source-tests.log').read_text().strip()
    require(tests.endswith('\nOK') and re.search(r'Ran [1-9]\d* tests', tests), 'project tools')
    for mode in ('build', 'game', 'check'):
        log = (a.output / f'source-{mode}.log').read_text().splitlines()
        require(sorted(log) == sorted(f'{mode} {rel}' for rel in docs), mode)
    tracked = u0.run(a.project, 'git', 'ls-files', '*.nmf', '*.bin').splitlines()
    files = u0.files(a.project, (a.project / name for name in tracked))
    bindings, used = {}, set()
    for rel, row in docs.items():
        require(row['original'] == row['src'] == sha((a.game / rel).read_bytes()), rel)
        if bs.source_of(rel) == bs.game_source(rel):
            require(row['src'] == row['game'], rel)
        else:
            views = a.output / 'graphs' / rel
            changes = json.loads((views / 'changes.json').read_bytes())
            require(check_types(Path(rel), *changes), (rel, 'unexpected graph edit'))
            row['changes'] = u0.digest(changes)
            for lane in ('src', 'game'):
                view = (views / (lane + '.nmf')).read_bytes()
                require(sha(view) == row[lane + '_objects'], (lane, rel))
        for lane, entry in [('src', bs.source_of(rel)), ('game', bs.game_source(rel))]:
            built = Path(bs.OUT) / ('game' if lane == 'game' else '') / rel
            require(sha(built.read_bytes()) == row[lane], (lane, rel))
            records, owners = {}, set()
            for action in ('load', 'link', 'effects'):
                text = u0.run(a.project, a.unit, action, '--root', a.project, '--library', a.catalog, entry)
                rows = text.splitlines()
                records[action] = [len(rows), sha(text.encode())]
                target = a.output / 'units' / lane / rel / (action + '.gz')
                target.parent.mkdir(exist_ok=True, parents=True)
                target.write_bytes(gzip.compress(text.encode(), mtime=0))
                if action == 'link':
                    require(len(rows) == len(set(rows)), (rel, 'duplicate identity'))
                if action != 'load':
                    continue
                for line in rows:
                    kind, rest = line.split(' ', 1)
                    if kind in ('import', 'mount'):
                        continue
                    name, digest = rest.rsplit(' ', 1)
                    if kind == 'library':
                        require(sha((a.catalog / (name + '.nmf')).read_bytes()) == digest, name)
                        continue
                    if kind == 'resource':
                        owner, = [p for p in owners if name.startswith(p + ' ')]
                        name = name[len(owner) + 1:]
                    else:
                        require(kind == 'file' and name not in owners, line)
                        owners.add(name)
                    require(files[name] == digest, name)
                    used.add(name)
            src = str(Path(entry).relative_to(a.project))
            require(src in owners, src)
            bindings[lane + '/' + rel] = [src, records]
    require(used == set(files), ('unaccounted project files', used ^ set(files)))
    return dict(documents=docs, bindings=bindings, project_files=files)


def runtime(a):
    # Use the saved CTest log. Even listing tests again overwrites LastTest.log.
    text = (a.output / 'runtime.log').read_text()
    for path, alias in [(a.files, '$BUILD'), (a.source, '$SRC'), (a.data, '$DATA')]:
        text = text.replace(str(path), alias)
    out = {}
    for name in ('engine', 'dispatch_engine', 'registered', 'managed_scenarios', 'managed_messages',
                 'structural_corpus', 'detached_sources', 'message_lift', 'protocol_lift',
                 'engine_corpus_first', 'engine_corpus_second', 'corpus_controls_first', 'corpus_controls_second'):
        section = text.split(f'Test: nmf_file_{name}\n')
        require(len(section) == 2, name)
        body, end, _ = section[1].split('Output:\n', 1)[1].partition('<end of output>')
        out[name] = body.strip().splitlines()[1:]
        require(end and out[name], name)
    return out


def vm_index(a):
    """Compare live key observations by structural path, keeping raw dispatch evidence per build."""
    import ballance_source as bs
    from behavior_graphs import Graphs
    from document_schedule import CASES
    from document_standalone import positions
    docs = [Path('base.cmo')] + sorted(Path(name) for name in bs.game_files([]) if name.startswith('3D Entities/'))
    folder = a.output / 'vm'
    result, paths = {}, {}

    def identity(lane, file, node):
        if (lane, file) not in paths:
            graph = a.output / 'graphs' / docs[int(file)] / ('src.nmf' if lane == 'original' else 'game.nmf')
            paths[lane, file] = positions(Graphs(graph.read_text()))
        return paths[lane, file][int(node)]

    for i, (_, case, _) in enumerate(CASES):
        inputs = folder / f'{i}.inputs'
        result[inputs.name] = [case.title, case.frames, sha(inputs.read_bytes())]
        for lane in ('original', 'game'):
            samples, probes = [[], []], []
            for path in ('schedule', 'physical'):
                target = folder / f'{i}-{lane}-{path}.gz'
                data = gzip.decompress(target.read_bytes())
                result[target.name] = sha(data)
                for line in re.findall(rb'^(?:key_sample|vm_code) .+$', data, re.M):
                    kind, *fields = line.decode().split()
                    if kind == 'key_sample':
                        side, frame, file, node, rc, code, down, held, active, mask = fields
                        samples[int(side)].append((frame, file, node, code, down, rc, held, active, mask))
                    else:
                        # document_original.c emits the pre-dispatch state here.
                        frame, file, graph, node, op, *words = fields
                        require(len(words) == 39 and words[19:23] == words[23:27], (target, line))
                        code, before, down = words[-3:]
                        probes.append((frame, file, node, code, down, graph, op, before))
            require(samples[0] and samples[0] == samples[1], (case.title, lane, 'ordinary/VM'))
            rows = []
            for post, pre in zip(samples[0], probes, strict=True):
                require(post[:5] == pre[:5], (case.title, lane, post, pre))
                frame, file, node, *state = post
                graph, op, before = pre[5:]
                rows.append((frame, file, identity(lane, file, graph), identity(lane, file, node),
                             op, before, *state))
            if lane == 'original':
                reference = rows
            else:
                require(rows == reference, (case.title, 'rebuilt key trace'))
        result[f'{i}.keys'] = [len(reference), u0.digest(reference)]
    return result


def regressions(a):
    info = {}
    for label, reg in [('core', 'registered-core'), ('ctest', 'registered')]:
        log = (a.output / (label + '.log')).read_text()
        listing = (a.output / (reg + '.log')).read_text()
        registered = sorted(re.findall(r'Test\s+#\d+: (\S+)', listing))
        passed = sorted(re.findall(r'Test\s+#\d+: (\S+) .*Passed', log))
        require(passed == registered and f'100% tests passed out of {len(passed)}' in log, label)
        info[label] = passed
    cases = runtime(a)
    info['drivers'] = {}
    for lane, suite in [('engine', 'engine_corpus'), ('controls', 'corpus_controls')]:
        for seed in ('first', 'second'):
            folder = a.output / lane / seed
            log = (folder / 'run.log').read_text().splitlines()
            require(log == cases.pop(suite + '_' + seed) and log[-1].endswith(', 0 failed'), (lane, seed))
            info[lane + '_' + seed] = log
            for suffix in ('scn', 'nmf', 'nmo', 'nms'):
                info['drivers'].update(u0.files(a.output, folder.glob('*.' + suffix)))
    info['runtime'] = cases
    info['handlers'] = u0.files(a.output, a.output.glob('doc-inventory-handlers*.tsv'))
    info['vm'] = vm_index(a)
    info['project'], info['listeners'] = u0.scenarios(a.output / 'project.log')
    require((info['project'], info['listeners']) == u0.scenarios(a.output / 'retail.log'),
            'maintenance and detached replay differ')
    for name in ('plain', 'rt', 'inventory', 'v9'):
        log = (a.output / (name + '.log')).read_text().replace(str(a.v9) + '/', '')
        info[name + '_results'] = log.splitlines()
    return info


def environment(a):
    import platform
    cache = u0.cache(a.lib)
    host = dict(platform=platform.system(), os=platform.mac_ver()[0], arch=platform.machine(),
                cc=u0.run(a.native, cache['CMAKE_C_COMPILER'], '--version').splitlines()[0],
                cmake=u0.run(a.source, 'cmake', '--version').splitlines()[0],
                ninja=u0.run(a.source, 'ninja', '--version').strip(),
                mpg123=sha(Path(cache['NMO_MPG123_LIBRARY']).read_bytes()))
    submodules = {}
    for line in u0.run(a.native, 'git', 'ls-tree', '-r', 'HEAD').splitlines():
        if line.startswith('160000 '):
            _, _, rev, path = line.split()
            u0.check_tree(a.native / path, rev)
            submodules[path] = rev
    lua = Path(cache['LUA_RESOLVED_SOURCE_ROOT']) / 'src'
    assets = [a.game / 'Database.tdb']
    for folder in ('Textures', 'Sounds', 'Text'):
        assets.extend(p for p in (a.game / folder).rglob('*') if p.is_file())
    lib = a.source / 'library'
    library = u0.files(lib, lib.glob('*.nmf'))
    require(library == u0.files(a.catalog, a.catalog.glob('*.nmf')), 'declared library drift')
    return dict(host=host, submodules=submodules, library=library,
                lua=u0.files(lua, (p for p in lua.iterdir() if p.suffix in ('.c', '.h'))),
                catalog=u0.files(a.data, a.data.glob('*.json')),
                assets=u0.files(a.game, assets), v9=u0.files(a.v9, a.v9.glob('*/*.NMO')))


def index(a):
    info = environment(a)
    info.update(u0.inventory(a.source, a.core, a.files / 'tests'))
    info['sources'] = source_index(a)
    info['graphs'] = graph_index(a, info['sources'])
    info.update(project_index(a))
    info.update(regressions(a))
    (a.output / 'index.json').write_text(json.dumps(info, indent=2, ensure_ascii=False) + '\n')
    return {k: v if k in ('host', 'submodules') else [len(v), u0.digest(v)]
            for k, v in info.items()}
