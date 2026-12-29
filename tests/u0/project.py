"""Compare both BallanceSource entry sets using the reference checkout's tests."""
import contextlib
import hashlib
import json
import subprocess
from pathlib import Path

import ballance_source as bs
import behavior_graphs as bg
import document_standalone as ds
from document_replay import level_positions
from document_listeners import listener_routes


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def replay(cli, tests, data, output, jobs):
    root = Path(bs.game_dir()).resolve()
    dispatch = [tests / 'test_nmf_document_dispatch', data]
    rebuilt, locations, points, listeners = {}, {}, {}, []
    results = {}
    for rel in bs.game_files([]):
        original = root / rel
        ref = Path(bs.OUT) / rel
        game = Path(bs.OUT) / 'game' / rel
        rebuilt[original] = game
        stats = results[rel] = dict(original=digest(original), src=digest(ref), game=digest(game))
        if original.read_bytes() != ref.read_bytes():
            raise ValueError(f'{rel}: lossless build changed')
        if bs.source_of(rel) == bs.game_source(rel):
            if ref.read_bytes() != game.read_bytes():
                raise ValueError(f'{rel}: shared input changed')
            if original.stem in ('Tutorial', 'Level_02', 'Level_03', 'Level_08', 'Level_12'):
                objects = Path(bs.source_of(rel)).with_name('objects.nmf')
                points[original.stem] = level_positions(objects.read_text())
            continue

        folder = output / 'graphs' / rel
        folder.mkdir(parents=True, exist_ok=True)
        views, traces = [], []
        for name, path in [('src', ref), ('game', game)]:
            view = folder / (name + '.nmf')
            subprocess.run([cli, 'decompile', '--objects', path, '-o', view],
                           stdout=subprocess.DEVNULL, check=True)
            stats[name + '_objects'] = digest(view)
            views.append(view.read_text())
            traces.append(ds.execution(dispatch, path, views[-1]))
        changes = bg.compare(*views)
        if not ds.check_types(original, *changes) or traces[0] != traces[1]:
            raise ValueError((rel, bg.kinds(*changes), 'trace differs', traces[0] != traces[1]))
        graphs = [bg.Graphs(text) for text in views]
        names = [{pos: g.fields(key)['name'] for pos, key in g.scripts} for g in graphs]
        if names[0] != names[1]:
            raise ValueError(f'{rel}: script names changed')
        (folder / 'changes.json').write_text(json.dumps(changes))
        stats['changed_facts'] = len(changes[0])
        stats['events'] = sum(map(len, traces[0].values()))
        if original.name == 'Gameplay.nmo':
            listeners.extend(listener_routes(graphs[0]))
        locations[original] = [ds.positions(g) for g in graphs]

    (output / 'documents.json').write_text(json.dumps(results, indent=2))
    with (output / 'project.log').open('w') as stream, contextlib.redirect_stdout(stream):
        ds.project(dispatch, root, rebuilt, locations, points, listeners, jobs)
