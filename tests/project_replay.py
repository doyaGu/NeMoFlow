"""Compare built BallanceSource trees with the originals and replay both VM lanes."""
import argparse
import os
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

import behavior_graphs as bg
import document_standalone as ds
from document_replay import level_positions
from document_listeners import listener_routes


def replay(bs, cli, tests, data, output, jobs):
    root = Path(bs.game_dir()).resolve()
    dispatch = [tests / 'test_nmf_document_dispatch', data]
    rebuilt, locations, points, listeners = {}, {}, {}, []
    for rel in bs.game_files([]):
        original = root / rel
        ref = Path(bs.OUT) / rel
        game = Path(bs.OUT) / 'game' / rel
        rebuilt[original] = game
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
            views.append(view.read_text())
            traces.append(ds.execution(dispatch, path, views[-1]))
        changes = bg.compare(*views)
        if not ds.check_types(original, *changes) or traces[0] != traces[1]:
            raise ValueError((rel, bg.kinds(*changes), 'trace differs', traces[0] != traces[1]))
        graphs = [bg.Graphs(text) for text in views]
        names = [{pos: g.fields(key)['name'] for pos, key in g.scripts} for g in graphs]
        if names[0] != names[1]:
            raise ValueError(f'{rel}: script names changed')
        if original.name == 'Gameplay.nmo':
            listeners.extend(listener_routes(graphs[0]))
        locations[original] = [ds.positions(g) for g in graphs]

    ds.project(dispatch, root, rebuilt, locations, points, listeners, jobs)
    verify_vm(bs, dispatch, root)


def verify_vm(bs, dispatch, game):
    from document_schedule import CASES, paired_vm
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
            (rebuilt / asset).symlink_to(game / asset)
        for rel in docs:
            (rebuilt / rel).parent.mkdir(parents=True, exist_ok=True)
            (rebuilt / rel).symlink_to(Path(bs.OUT) / 'game' / rel)
        for mode, case, _ in CASES:
            for root in (game, rebuilt):
                paired_vm(dispatch, root, mode, [root / p for p in docs], points, case)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "project", "game", "data"):
        parser.add_argument(name, type=Path)
    parser.add_argument("-j", type=int, default=4)
    args = parser.parse_args()
    sys.path.insert(0, str(args.project.resolve() / "tools"))
    import ballance_source as bs
    build = args.build.resolve()
    data = args.data.resolve()
    os.environ.update(BALLANCE_DIR=str(args.game.resolve()), NMO_DATA_DIR=str(data))
    with TemporaryDirectory() as scratch:
        replay(bs, build / "cli/nemoflow", build / "tests", data, Path(scratch), args.j)


if __name__ == "__main__":
    main()
