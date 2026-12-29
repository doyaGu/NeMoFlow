"""Regression checks for the retail level audit without any game assets."""

import csv
import struct
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from document_handlers import (Handler, entry_edge, handler_report, handler_sources, probe_report,
                               read_probes, trigger_edges)
from document_project import missing_condition, project_report, unwired_inputs
from document_replay import (APPROACH, CHAPTER_KEYS, CREATE_PROFILE, DUPLICATE_PROFILE, EDITOR, FIRST_DETACH,
                             FORBIDDEN_LINKS, HELD_RETURN, INITIAL_RELEASES, INSTALLED, LIVE_REQUESTS, LOCKED_SCORE, LOW_MEMORY,
                             NO_WRITE, ODD_VOLUME, PROJECT_CASES, PROJECT_LINKS,
                             PROJECT_WINDOWS, REPLAY_CONTROLS, SCORE_WAIT, SECOND_DETACH, SOUND_EVENTS,
                             UNLOAD, check_controls, check_listeners, check_windows)
from document_route_hosts import CASES, CONTROLS, SITES, verify_returns
from document_inventory import (COPY_PATH, GROUP_QUERIES, LEVEL_STEPS, check_fans, check_level_entry,
                                group_controls, level_returns, rename_visibility)
from document_replay import (ADVANCE, CAMERA, CLOUDS, DEBUG, EXIT, EXTENDED, FALL, FINISH, GAMEPLAY, PAUSED,
                             HOST_CASES, HOST_LINKS, LEGACY, PARTIAL, READONLY, RELOAD, SETTINGS, TRIAL,
                             WOOD, ZONE, check_database, check_links, check_profile, database_tables,
                             initial_database, level_positions, paired_saves)


def lookup(group):
    return (f'argument 0 1463 99 {group}\n'
            f'argument 1 1463 99 {group}\n'
            'failure 1 1464 1463 99 40968 6050252f-3aa82d40\n')


class LevelAudit(unittest.TestCase):
    def audit(self, trace, steps=LEVEL_STEPS):
        return level_returns(3, trace, [Path('base.cmo'), Path('Levelinit.nmo')],
                             {'P_Modul_18'}, {'P_Modul_18', 'P_Box', 'P_Dome'}, steps)

    def test_loop_preserves_each_name(self):
        counts = self.audit(lookup('P_Box') + lookup('P_Dome'))
        self.assertEqual({key[-1] for key in counts}, {'P_Box', 'P_Dome'})

    def test_reject_incorrect_lookup(self):
        event = lookup('P_Box')
        for bad in (lookup('P_Modul_18'), lookup('P_Bogus'), event + event,
                    event.replace('P_Box', 'P_Dome', 1),
                    event.replace('1463', '1464', 2),
                    event.replace('40968', '40964'),
                    event.replace('6050252f', '6050252e'),
                    event.splitlines()[-1]):
            with self.subTest(trace=bad), self.assertRaises(ValueError):
                self.audit(bad)

    def test_copy_requires_known_script_and_empty_sound(self):
        trace = ('argument 0 1480 42 empty-sound\nargument 1 1480 42 empty-sound\n'
                 f'copy_failure 1480 42 40968 {COPY_PATH}\n')
        self.assertEqual(sum(self.audit(trace).values()), 1)
        for bad in (trace.replace('PlaySound', 'Other'), trace.replace('empty-sound', 'other'), trace * 3):
            with self.subTest(trace=bad), self.assertRaises(ValueError):
                self.audit(bad)

    def test_idle_or_unfinished_run_fails(self):
        for steps in ((), LEVEL_STEPS[:-1], LEVEL_STEPS[::-1]):
            with self.subTest(steps=steps), self.assertRaises(ValueError):
                self.audit('', steps)


class GameplayEntry(unittest.TestCase):
    def test_first_member_must_come_from_a_declared_group_on_both_sides(self):
        docs = [Path('Levelinit.nmo'), Path('Menu.nmo')]
        groups = {'P_Ball_Stone'}
        pair = ''.join(f'group_hit {side} 1461 0 1464 25 P_Ball_Stone\n' for side in (0, 1))
        self.assertEqual(group_controls(pair, docs, groups), {(1464, 'P_Ball_Stone')})
        for bad in (pair.replace('25 ', '26 ', 1), pair.replace('25 ', '0 '),
                    pair.replace(' 0 1464', ' 1 1464'), pair.replace('Stone', 'Wood')):
            with self.assertRaises(ValueError):
                group_controls(bad, docs, groups)

    def test_scheduled_sky_shutdown_and_both_stone_queries(self):
        trace = ''.join(f'sky_tick {side} {frame} 92 1 1\n' for side in (0, 1) for frame in range(721, 1453))
        stop = ''.join(f'sky_tick {side} 1453 92 40968 0\n' for side in (0, 1))
        rows = [(1453, 'MenuLevel.nmo', 404, 'inactive-owner', '92')]
        rows.extend((at, 'Levelinit.nmo', node, name, str(node)) for at, node, name in GROUP_QUERIES)
        check_level_entry(trace + stop, rows)
        for bad in (trace, trace + stop * 2, trace + stop.replace('40968 0', '40968 1'),
                    trace.replace('1452 92', '1452 93') + stop):
            with self.assertRaises(ValueError):
                check_level_entry(bad, rows)
        for bad in (rows[:-1], rows[:1] + rows[2:], rows[:-1] + rows[1:2]):
            with self.assertRaises(ValueError):
                check_level_entry(trace + stop, bad)

    def test_portable_activation_order_is_not_normalized(self):
        from document_standalone import project_stream

        docs = [Path('PH/P_Extra_Life.nmo')]
        paths = {docs[0]: [{7: 'life', 8: 'particle'}, {19: 'life', 15: 'particle'}]}
        expected = list(project_stream('active 1466 0 7 1\nactive 1466 0 8 1', docs, paths, 0))
        events = ['active 1466 0 19 1', 'active 1466 0 15 1']
        self.assertEqual(expected, list(project_stream('\n'.join(events), docs, paths, 1)))
        for bad in (events[::-1], events[:1], events + events[:1]):
            self.assertNotEqual(expected, list(project_stream('\n'.join(bad), docs, paths, 1)))

    def test_hidden_media_does_not_hide_rebuilt_music_document(self):
        from document_inventory import run_project
        from document_replay import NO_MEDIA

        with TemporaryDirectory() as tmp, patch('document_inventory.subprocess.run') as run:
            root = Path(tmp)
            document = root / '3D Entities/Musicfiles.nmo'
            rebuilt = root / 'fresh/Musicfiles.nmo'
            music = root / 'Sounds/Music.wav'
            music.parent.mkdir()
            music.touch()
            run.return_value.returncode = 1  # inspect the host map without running an engine
            run_project(['runner'], root, {document: rebuilt}, 'portable-finale', [document], {},
                        NO_MEDIA, saved=(b'database',), portable=True)
            args = run.call_args.args[0]
            self.assertEqual(args[4:6], [rebuilt, rebuilt])
            hidden = args.index(music.relative_to(root))
            self.assertEqual([p.parent.name for p in args[hidden + 1:hidden + 3]], ['missing'] * 2)

    def test_portable_gain_comparison_keeps_wave_and_instance_identity(self):
        from document_standalone import project_stream

        def samples(first, second, wave, reused):
            rows = (f'fan_gain 0 1 -1 {first} {wave} 0x1p+0 Misc_Ventilator_01\n'
                    f'fan_gain 0 2 -1 {second} 77 0x1p+0 Misc_Ventilator_02\n'
                    f'fan_gain 0 3 -1 {first} {reused} 0x1p-1 Misc_Ventilator_01\n')
            return list(project_stream(rows, [], {}, 0))

        expected = samples(1, 2, 22, 22)
        self.assertEqual(expected, samples(3, 4, 44, 44))
        self.assertNotEqual(expected, samples(3, 3, 44, 44))
        self.assertNotEqual(expected, samples(3, 4, 44, 77))

    def test_fan_recovery_is_per_instance_and_requires_gain_writes(self):
        failures = [(frame, 'P_Modul_18.nmo' if i == 3 else 'copy', 652 if i == 3 else 0,
                     'empty-sound', str(i + 1)) for i, frame in enumerate([1484, 1485, 1485] + [1492] * 6)]
        stops = [f'{at} {obj} 2 40968 0 0 0x0p+0 -' for at, _, _, _, obj in failures]
        runs = [f'{2000 + i * 3 + j} {i} {pulse} {code} 12 1 {gain} Misc_Ventilator_01'
                for i in range(1, 10) for j, (pulse, code, gain) in enumerate(
                    [(1, 1, '0x1p+0'), (0, 1, '0x1p+0'), (2, 0, '0x1.47ae14p-6')])]

        def paired(rows):
            return ''.join(f'fan_tick {side} {row}\n' for row in rows for side in (0, 1))

        check_fans(paired(stops), failures, False)
        trace = paired(stops + runs)
        check_fans(trace, failures, True)
        for bad in (trace.replace('2 40968', '1 40968'), trace.replace('12 1 0x', '12 0 0x'),
                    trace.replace('2004 1', '2005 1'), trace.replace('2004 1 0 1 12', '2004 1 0 1 13'),
                    trace.replace('0x1p+0', '0x1p-1', 1), trace.replace('0x1p+0', '0x1p-1'),
                    paired(stops + runs[:-3]), paired(stops + runs[:-1])):
            with self.assertRaises(ValueError):
                check_fans(bad, failures, True)
        with self.assertRaises(ValueError):
            check_fans(trace, failures[:-1] + failures[-2:-1], True)


class SkyLifecycle(unittest.TestCase):
    startup = 'sky_lookup 0 717 0\nsky_lookup 1 717 0\n'
    cloud = ('argument 0 1571 9 SkyLayer\nargument 1 1571 9 SkyLayer\n'
             'failure 3 12015 1571 9 40964 31d97d82-78d54d98\n')
    sky = ('argument 0 4604 7 inactive-script\nargument 1 4604 7 inactive-script\n'
           'failure 2 3728 4604 7 40968 36691920-3b261630\n')
    hide = ('argument 0 4610 8 unbound-SkyLayer\nargument 1 4610 8 unbound-SkyLayer\n'
            'failure 0 2741 4610 8 40964 31d97d82-78d54d98\n')

    def audit(self, case, trace):
        docs = [Path(name) for name in ('base.cmo', 'Levelinit.nmo', 'Gameplay.nmo', 'Menu.nmo')]
        return level_returns(0 if case == CLOUDS else 2, trace, docs, {'P_Box'}, {'P_Box'},
                             LEVEL_STEPS, case, set())

    def test_only_first_missing_trafo_material_has_an_empty_target(self):
        def audit(case, frames):
            trace = self.startup + ''.join(
                f'argument 0 {f} 11 missing-shadow\nargument 1 {f} 11 missing-shadow\n'
                f'failure 1 376 {f} 11 40964 e1e1e1e1-1e1e1e1e\n' for f in frames)
            return level_returns(2, trace, [Path('base.cmo'), Path('AnimTrafo.nmo')],
                                 set(), set(), LEVEL_STEPS, case)

        audit(FIRST_DETACH, range(3825, 3951))
        with self.assertRaisesRegex(ValueError, 'missing native return'):
            audit(FIRST_DETACH, range(3825, 3950))
        with self.assertRaisesRegex(ValueError, 'unexpected return'):
            audit(SECOND_DETACH, [5525])

    def test_debug_requires_font_and_both_info_panels(self):
        fired = {'base.cmo': {1369, 6123, 5584, 5592, 5625}, 'Gameplay.nmo': {4813, 4814, 4816, 4809}}
        check_links(DEBUG, fired)
        for name, links in fired.items():
            for link in links:
                with self.assertRaisesRegex(ValueError, 'missing'):
                    check_links(DEBUG, {**fired, name: links - {link}})
        delayed = self.startup.replace('717', '718')
        self.assertFalse(self.audit(DEBUG, delayed))
        for case, trace in ((DEBUG, self.startup), (ADVANCE, delayed), (DEBUG, delayed.replace('0 718', '0 717'))):
            with self.assertRaisesRegex(ValueError, 'SkyLayer'):
                self.audit(case, trace)

    def test_menu_without_level(self):
        trace = self.startup + self.cloud
        self.assertEqual(sum(self.audit(CLOUDS, trace).values()), 1)
        for bad in (self.startup, self.cloud, trace + self.cloud, trace.replace('717 0', '717 1'),
                    trace.replace('SkyLayer', 'Other'), trace.replace('1571', '1572'),
                    trace.replace('failure 3', 'failure 2'), trace + lookup('P_Box')):
            with self.subTest(trace=bad), self.assertRaises(ValueError):
                self.audit(CLOUDS, bad)

    def test_exit_requires_both_returns_in_order(self):
        trace = self.startup + self.sky + self.hide
        self.assertEqual(sum(self.audit(EXIT, trace).values()), 2)
        for bad in (self.startup + self.sky, self.startup + self.hide + self.sky,
                    trace.replace('inactive-script', 'inactive-owner'), trace.replace('2741', '3325'),
                    trace.replace('unbound-SkyLayer', 'SkyLayer'), trace.replace('40964', '40968'),
                    trace.replace('31d97d82', '00000000'), trace + self.hide):
            with self.subTest(trace=bad), self.assertRaises(ValueError):
                self.audit(EXIT, bad)

    def test_cross_level_queries_belong_to_the_loaded_level(self):
        trace = self.startup + self.sky + self.hide
        later = lookup('P_Box').replace('1463', '4629')
        self.assertEqual(sum(self.audit(ADVANCE, trace + later).values()), 3)
        for bad in (trace + later + later, trace + later.replace('4629', '4623'), lookup('P_Box') + trace):
            with self.subTest(trace=bad), self.assertRaises(ValueError):
                self.audit(ADVANCE, bad)


class HandlerLedger(unittest.TestCase):
    def test_visibility_node_can_share_an_enclosing_graph_name(self):
        before = """script game for &host {
    graph showVersion {
        node showVersion: Show with {}
        flow input -> showVersion.in[0];
    }
    flow start -> showVersion.in[0];
}
            instance: &game.showVersion,
            instance: &game.showVersion.showVersion,
"""
        after = rename_visibility(before)
        self.assertIn('node visibilityTest0: Show', after)
        self.assertIn('flow input -> visibilityTest0.in[0]', after)
        self.assertIn('flow start -> showVersion.in[0]', after)
        self.assertIn('instance: &game.showVersion,', after)
        self.assertIn('instance: &game.showVersion.visibilityTest0,', after)

    def test_chain_preserves_each_physical_edge(self):
        source = """script game for &host {
    node show: Show;
    node save: Save;
    flow start -> show -> save -> done;
}
    script_bindings: [
            instance: &game,
            routes: [{id: 32, order: 1}, {id: 31, order: 0}, {id: 33}]
            instance: &game.show,
"""
        renamed = rename_visibility(source)
        self.assertIn('flow start -> visibilityTest0 -> save -> done;', renamed)
        handlers = handler_sources(renamed, [{31}, {32}, {33}])
        self.assertEqual([h.trigger for h in handlers], ['start', 'visibilityTest0.out[0]', 'save.out[0]'])
        self.assertEqual([h.producers for h in handlers], ['input', 'Show', 'Save'])

    def test_binding_order_and_fanout(self):
        source = """script game for &host {
    graph rotate {
        node turn: "Key Event" with {}
        flow turn {
            case 1 -> _;
            case 2 -> output;
            default -> done;
        }
    }
    flow start -> rotate.in[0];
    link later =
        start -> rotate.in[0] { current_delay: 1, initial_delay: 1 };
}
    script_bindings: [
            instance: &game,
            routes: [{id: 91, order: 1}, {id: 11, order: 0}]
            instance: &game.rotate,
            routes: [{id: 12, order: 1}, {id: 13, order: 0}]
"""
        first, second = handler_sources(source, [{11}, {12, 13}])
        self.assertEqual((first.path, first.line, first.trigger), ('game', 10, 'start'))
        self.assertEqual((second.path, second.line, second.producers), ('game/rotate', 7, 'Key Event'))
        self.assertEqual(second.trigger, 'turn.out[0]')
        for invalid in (source.replace('&game.rotate', '&missing'), source.replace('order: 0', 'order: 1'),
                        source.replace('case 1 -> _;', 'case 1 -> done;')):
            with self.assertRaises(ValueError):
                handler_sources(invalid, [{11}, {12, 13}])

    def test_fan_in_accepts_second_source_but_not_a_nested_arm(self):
        source = """script game {
    node save: Save;
    node check: Check;
    node next: Activate;
    flow check.out[0] -> next.in[0];
    flow next.out[0] -> done;
    flow save.out[0] -> next.in[0];
}
    script_bindings: [
            instance: &game,
            routes: [{id: 40, from: &a, to: &shared, order: 2},
                     {id: 43, from: &b, to: &shared, order: 0},
                     {id: 44, from: &out, to: &done, order: 1}]
"""
        group = {40, 43, 44}
        h, = handler_sources(source, [group])
        owners = {40: 'save', 43: 'check', 44: 'next'}
        self.assertEqual(h.trigger, 'save.out[0], check.out[0]')
        self.assertEqual(entry_edge(h, group, owners, {43}), 43)
        with self.assertRaisesRegex(ValueError, 'only nested'):
            entry_edge(h, group, owners, {44})

    def test_distinct_saved_links_and_negative_evidence(self):
        path = Path('demo/Game.nmo')
        handlers = [Handler(graph, i, f'on{i}', 'start', 'input') for i, graph in enumerate(
            ('game', 'game/sub', 'game/sub', 'game/other', 'unseen'), 1)]
        scripts = {path: dict(sources=handlers, handlers=[{1}, {2, 3}, {4}, {5}, {6}],
                              isolated={1}, project={2, 3})}
        with TemporaryDirectory() as tmp:
            ledger = Path(tmp) / 'test.tsv'
            args = (path.parent, scripts, {path: {1}})
            with self.assertRaisesRegex(ValueError, 'missing replay'):
                handler_report(*args, {(path, 2): {'A'}}, ledger)
            handler_report(*args, {(path, 2): {'A'}, (path, 3): {'A', 'B'}}, ledger)
            with ledger.open(encoding='utf-8') as stream:
                rows = list(csv.DictReader(stream, delimiter='\t'))
        self.assertEqual([row['执行观察'] for row in rows], [
            '新增命中', '同图仅命中其他处理器', '同脚本仅命中其他图', '整个脚本未命中'])
        self.assertEqual(rows[0]['本轮触发ID'], '2,3')
        self.assertEqual(rows[0]['命中场景'], 'A；B')

    def test_packed_port_uses_saved_symbol_not_ordinal_as_file_id(self):
        typed = """object BehaviorIO_7: BehaviorIO { id: 243; }
object BehaviorLink_9: BehaviorLink { id: 247; from: &BehaviorIO_7; }
"""
        lifted = """    script_bindings: [
            instance: &game.branch.key,
            inputs: [{symbol: &BehaviorIO_7, name: "Key"}]
"""
        self.assertEqual(trigger_edges(typed, lifted), {247: 'key'})
        self.assertEqual(unwired_inputs(typed, lifted), {'key': [243]})
        with self.assertRaisesRegex(ValueError, 'inconsistent'):
            trigger_edges(typed, lifted.replace('_7,', '_7, index: 6, id: 7,'))

    def test_trigger_uses_source_binding_and_skips_nested_arm(self):
        typed = """object pin: BehaviorIO { id: 39; }
object link: BehaviorLink { id: 87; from: &pin; }
"""
        lifted = """    script_bindings: [
            instance: &key,
            outputs: [{symbol: &BehaviorIO_39, index: 1, id: 39}]
"""
        owners = trigger_edges(typed, lifted)
        self.assertEqual(owners, {87: 'key'})
        owners[2] = 'nested'
        handler = Handler('game/sub', 5, 'released', 'key.out[release]', 'Key Event')
        self.assertEqual(entry_edge(handler, {2, 87}, owners), 87)
        with self.assertRaisesRegex(ValueError, 'disagrees'):
            entry_edge(handler, {2}, owners)
        with self.assertRaisesRegex(ValueError, 'only nested'):
            entry_edge(handler, {2, 87}, owners, [2])
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            trigger_edges(typed, lifted + lifted)

    def test_probe_requires_real_observation_and_rejects_output_injection(self):
        line = ('executed 87 24 0\nexecuted 87 24 1\nexecuted 87 25 0\n'
                'observed 87 release 203 2 3 0\n')
        results, calls = read_probes(line, [87], 'demo')
        self.assertEqual(results[87], ('release', 203, 2, 3, 0))
        self.assertEqual(calls[87], [(24, 0), (24, 1), (25, 0)])
        for bad in ('', line * 2, line.replace('87', '88'), line.replace('203', '0'),
                    line.replace('203', '256'), line.replace('release', 'missing'),
                    line.replace('2 3', '0 3'), line.replace('2 3', '2 0'), line.replace('2 3', '2 4'),
                    line.replace('25 0', '25 40968'), line.replace('2 3 0', '2 3 1'), 'junk'):
            with self.assertRaises(ValueError):
                read_probes(bad, [87], 'demo')
        boundary = 'observed 905 boundary 0 1 1 0'
        with self.assertRaisesRegex(ValueError, 'invalid graph observation'):
            read_probes(boundary, [905], 'base.cmo')

    @patch.dict(CASES, {'demo.nmo': {21: ('absent', 851)}})
    @patch('document_handlers.dispatch_routes')
    def test_grouped_arm_retains_cold_probe_after_entry_coverage(self, dispatch):
        root = Path('assets')
        path = root / 'demo.nmo'
        h = Handler('main', 1, 'edge20', 'start', 'graph')
        info = dict(sources=[h], handlers=[{20, 21}], owners={20: 'main', 21: 'child'}, project={20})
        dispatch.side_effect = [({21: ('producer', 0, 1, 1, 1)}, {21: [(851, 40968)]}),
                                ({}, {902: [(851, 0)]})]
        with TemporaryDirectory() as tmp:
            ledger = Path(tmp) / 'coverage.tsv'
            args = (root, {path: info}, {path: {20}}, {}, ledger, [], {})
            probe_report(*args)
            self.assertEqual(dispatch.call_args_list[0].args[4], {21: ''})
            self.assertEqual(len((Path(tmp) / 'coverage-probes.tsv').read_text().splitlines()), 1)
            self.assertIn('edge20\t21\t1\t851', (Path(tmp) / 'coverage-returns.tsv').read_text())
            info['handlers'] = [{20}]
            with self.assertRaisesRegex(ValueError, 'missing isolated'):
                probe_report(*args)

    @patch('document_handlers.subprocess.run')
    def test_probe_report_separates_replays_and_calls_only_pending_graphs(self, run):
        root = Path('assets')
        path = root / 'demo.nmo'
        sources = [Handler('main', line, f'on{line}', 'start', 'graph') for line in (1, 2, 3)]
        scripts = {path: dict(sources=sources, handlers=[{10}, {20, 21}, {30}],
                              owners={20: 'main', 21: 'main', 30: 'main'}, project={10, 21})}
        result = run.return_value
        result.returncode = 0
        result.stdout = 'executed 30 31 0\nobserved 30 input 0 4 1 0\n'
        with TemporaryDirectory() as tmp:
            ledger = Path(tmp) / 'coverage.tsv'
            args = (root, scripts, {path: {10}}, {(path, 21): {'A'}}, ledger, ['dispatch'], {path: 'new.nmo'})
            probe_report(*args)
            self.assertEqual(run.call_args.args[0], ['dispatch', path, 'routes', 'new.nmo'])
            self.assertEqual(run.call_args.kwargs['input'], '30\n')
            with (Path(tmp) / 'coverage-probes.tsv').open(encoding='utf-8') as stream:
                rows = list(csv.DictReader(stream, delimiter='\t'))
            self.assertEqual([(r['验证方式'], r['实测连线ID'], r['配对异常数']) for r in rows],
                             [('工程回放', '21', ''), ('独立图', '30', '0')])
            result.stdout = 'executed 30 31 40964\nobserved 30 input 0 4 1 1\n'
            with self.assertRaisesRegex(ValueError, 'expected'):
                probe_report(*args)
            result.stdout = ''
            with self.assertRaisesRegex(ValueError, 'trace mismatch'):
                probe_report(*args)
            result.returncode = 1
            result.stderr = 'events differ'
            with self.assertRaisesRegex(ValueError, 'events differ'):
                probe_report(*args)


class RouteReturns(unittest.TestCase):
    def test_original_and_repaired_returns(self):
        cases = calls = negative = 0
        for document, expected in CASES.items():
            for edge, (profile, *nodes) in expected.items():
                cases += 1
                calls += len(nodes)
                original = [(node, SITES[node][1]) for node in nodes]
                verify_returns(document, edge, original, cold=True)
                if profile == 'absent':
                    negative += 1
                    verify_returns(document, edge, original, cold=False)
                    with self.assertRaises(ValueError):
                        verify_returns(document, edge, [(851, 0)], cold=False)
                else:
                    restored = [(node, 0) for node in nodes]
                    if edge in (7420, 711):
                        with self.assertRaisesRegex(ValueError, 'expected replay'):
                            verify_returns(document, edge, restored, cold=False)
                        restored[0] = (nodes[0], 1)
                    verify_returns(document, edge, restored, cold=False)
                    with self.assertRaises(ValueError):
                        verify_returns(document, edge, original, cold=False)
        self.assertEqual((cases, calls, negative, len(CONTROLS)), (53, 73, 1, 5))

    def test_reject_reordered_missing_and_wrong_site(self):
        document = '3D Entities/PH/P_Extra_Point.nmo'
        errors = [(414, 40964), (388, 40964), (388, 40964)]
        for bad in (errors[:-1], errors[::-1], [(441, 40964), *errors[1:]],
                    [(414, 40968), *errors[1:]], errors + errors):
            with self.assertRaises(ValueError):
                verify_returns(document, 516, bad, cold=True)
        with self.assertRaisesRegex(ValueError, 'expected replay'):
            verify_returns(document, 516, [(388, 0), (414, 0), (388, 0)], cold=False)
        with self.assertRaisesRegex(ValueError, 'skipped'):
            verify_returns(document, 516, [(414, 0), (388, 0), (441, 0)], cold=False)
        with self.assertRaises(ValueError):
            verify_returns('other.nmo', 516, errors, cold=True)

    @patch('document_handlers.dispatch_routes')
    def test_control_must_reach_the_same_producer(self, dispatch):
        from document_handlers import check_routes
        root = Path('demo')
        path = root / 'base.cmo'
        cases = CASES['base.cmo']
        results = {edge: ('producer', 0, 1, 1, 0) for edge in cases}
        initial = {edge: [(node, SITES[node][1]) for node in nodes] for edge, (_, *nodes) in cases.items()}
        repaired = {edge: [(node, 0) for node, _ in rows] for edge, rows in initial.items() if edge != 904}
        for node in (851, 852):
            dispatch.side_effect = [(dict(results), initial),
                                    ({edge: results[edge] for edge in repaired}, repaired),
                                    ({902: ('producer', 0, 1, 1, 0)}, {902: [(node, 0)]})]
            audit = {}
            if node == 851:
                check_routes(root, path, {}, [], list(cases), audit)
                self.assertEqual(audit[904][0][-2:], (40968, 902))
                self.assertEqual(len(audit[146]), 2)
            else:
                with self.assertRaisesRegex(ValueError, 'positive control'):
                    check_routes(root, path, {}, [], list(cases), audit)


class HostProfiles(unittest.TestCase):
    @staticmethod
    def table(name, value=b'v'):
        plain = name.encode() + b'\0' + len(value).to_bytes(4, 'little') + value
        encoded = [(-v & 255) ^ 0xaf for v in plain]
        return bytes((v >> 3) | ((v & 7) << 5) for v in encoded)

    def test_custom_player_profiles_edit_only_the_intended_fields(self):
        settings = b'CloudLayer?\0\x01\0\0\0' + struct.pack('<f', 1.) + b'other options'
        scores = b'Points\0\x01\0\0\0' + bytes(40)
        original = self.table('DB_Options', settings) + self.table('DB_Highscore_Lv02', scores)
        changed = settings[:16] + struct.pack('<f', .53) + settings[20:]
        self.assertEqual(initial_database(ODD_VOLUME, original),
                         self.table('DB_Options', changed) + self.table('DB_Highscore_Lv02', scores))
        ranked = scores[:-40] + struct.pack('<10i', *range(6000, 5000, -100))
        self.assertEqual(initial_database(LOCKED_SCORE, original),
                         self.table('DB_Options', settings) + self.table('DB_Highscore_Lv02', ranked))
        with self.assertRaisesRegex(ValueError, 'volume'):
            initial_database(ODD_VOLUME, self.table('DB_Options', changed))

    def test_create_profile_requires_an_empty_file_and_registration_order(self):
        tables = [self.table(f'DB_Highscore_Lv{i:02}') for i in range(1, 13)]
        tables.extend((self.table('DB_Levelfreischaltung'), self.table('DB_Options')))
        saved = b''.join(tables)
        self.assertEqual(initial_database(CREATE_PROFILE, saved), b'')
        check_profile(CREATE_PROFILE, '', b'', saved)
        for initial, data in ((saved, saved), (b'', b''.join(reversed(tables))), (b'', b''.join(tables[:-1]))):
            with self.assertRaisesRegex(ValueError, 'fourteen tables'):
                check_profile(CREATE_PROFILE, '', initial, data)
        with self.assertRaisesRegex(ValueError, 'duplicate registration'):
            check_links(DUPLICATE_PROFILE, PROJECT_LINKS[CREATE_PROFILE])

    def test_upgrade_and_partial_database(self):
        original = self.table('Settings') + b''.join(self.table(f'DB_Highscore_Lv{i:02}') for i in range(1, 21))
        legacy = initial_database(LEGACY, original)
        self.assertEqual(legacy, initial_database(READONLY, original))
        self.assertEqual(legacy + self.table('DB_Highscore_Lv13'), initial_database(PARTIAL, original))
        check_profile(LEGACY, '', legacy, original)
        for bad in (original[:-1], original + self.table('Settings'), original + self.table('other'),
                    self.table('Settings', b'x') + original[len(self.table('Settings')):], legacy):
            with self.assertRaises(ValueError):
                check_profile(LEGACY, '', legacy, bad)
        with self.assertRaises(ValueError):
            initial_database(LEGACY, legacy)
        with self.assertRaises(ValueError):
            database_tables(original[:2])

    def test_expected_failures_are_paired_and_profile_specific(self):
        denied = 'denied 0 580 4730\ndenied 1 580 4730\n'
        sky = ''.join(rf'absent {side} Textures\sky\Sky_C_{face}.jpg' + '\n'
                      for side in (0, 1) for face in ('Back', 'Right', 'Front', 'Left', 'Down'))
        low = sky.replace('sky\\', 'sky_low\\').replace('.jpg', '.bmp')
        for case, trace in ((READONLY, denied), (TRIAL, sky), (LOW_MEMORY, low),
                            (NO_WRITE, denied.replace('580', '1571')),
                            (LOCKED_SCORE, denied.replace('580', '4263'))):
            check_profile(case, trace, b'', b'')
            for bad in ('', trace.split('\n', 1)[1], trace + trace):
                with self.assertRaises(ValueError):
                    check_profile(case, bad, b'', b'')
            with self.assertRaises(ValueError):
                check_profile(PARTIAL, trace, b'', b'')

    def test_each_host_schedule_requires_specific_links(self):
        self.assertEqual(set(HOST_LINKS), {case for cases in HOST_CASES.values() for case in cases})
        for case, required in HOST_LINKS.items():
            check_links(case, required)
            with self.assertRaisesRegex(ValueError, 'missing'):
                check_links(case, {})
        schedule = WOOD.schedule({})
        for event in ('touch', 'hit', 'separate'):
            self.assertIn(f'{event} Ball_Wood,A01_Floor_01', schedule)


class ProjectEvidence(unittest.TestCase):
    def test_delayed_destination_also_connects_an_input(self):
        typed = 'object a: BehaviorIO {\n    id: 5003;\n}\n'
        lifted = ('    script_bindings: [\n            instance: &timerSubpoints,\n'
                  '            layout: [{outward_inputs: [], inward_inputs: []}],\n'
                  '            inputs: [{symbol: &BehaviorIO_10,\n'
                  '                     index: 9,\n                     id: 5003, name: "In 0"}]\n')
        source = Handler('gameplayEnergy/timerSubpoints', 42, 'start', 'input', 'input')
        self.assertEqual(missing_condition('Gameplay', source, 4992, unwired_inputs(typed, lifted))[0],
                         '缺少原始连线')
        typed += ('object link: BehaviorLink {\n    id: 88;\n    connection: {current_delay: 1, '
                  'initial_delay: 1, from: &other, to: &a};\n}\n')
        with self.assertRaisesRegex(ValueError, 'expected disconnected'):
            missing_condition('Gameplay', source, 4992, unwired_inputs(typed, lifted))

    def test_tutorial_fade_uses_owning_path(self):
        path = 'gameplayTutorial/kapitelAktion/moveKeys/fadeOut'
        source = Handler(path, 1, 'edge8750', 'linearProgression2.out[0]', 'Linear Progression')
        self.assertIn('iterateGroup', missing_condition('Gameplay', source, 8750, {})[1])
        other = Handler('gameplayTutorial/other/fadeOut', 1, 'edge1', 'input', 'input')
        with self.assertRaises(KeyError):
            missing_condition('Gameplay', other, 1, {})

    def test_only_entry_pulses_count_with_a_frame_and_a_checked_scenario(self):
        path = Path('root/base.cmo')
        source = Handler('defaultLevel/playerActive', 7, 'active', 'player.out[off]', 'TT Player Active')
        info = dict(sources=[source], handlers=[{905, 900}], owners={905: 'player', 900: 'nested'},
                    project={900, 905})
        first = {(path, 900): (EDITOR.title, 1), (path, 905): (INSTALLED.title, 8)}
        with TemporaryDirectory() as directory:
            ledger = Path(directory) / 'sample.tsv'

            def report(pulses, previous=()):
                project_report(path.parent, {path: info}, {path: set(previous)}, pulses, ledger)
                with (Path(directory) / 'sample-project.tsv').open() as stream:
                    return list(csv.DictReader(stream, delimiter='\t'))

            row, = report(first)
            self.assertEqual((row['实测入口ID'], row['首次帧'], row['验证方式']), ('905', '8', '工程回放'))
            self.assertEqual(report(first, [905]), [])
            with self.assertRaisesRegex(ValueError, 'no saved entry'):
                report({(path, 900): (EDITOR.title, 1)})
            with self.assertRaisesRegex(ValueError, 'unchecked pulse'):
                report({(path, 905): (SCORE_WAIT.title, 8)})
            info['project'] = {900}
            with self.assertRaisesRegex(ValueError, 'no saved entry'):
                report(first)

    def test_follow_up_cannot_reclaim_a_previous_fan_in(self):
        path = Path('root/base.cmo')
        source = Handler('fixture', 1, 'merged', 'a.out[0], b.out[0]', 'a, b')
        info = dict(sources=[source], handlers=[{905, 2075}], owners={905: 'a', 2075: 'b'},
                    project={905, 2075})
        first = {(path, 2075): (LOW_MEMORY.title, 1), (path, 905): (EDITOR.title, 8)}
        with TemporaryDirectory() as directory:
            ledger = Path(directory) / 'entries.tsv'
            project_report(path.parent, {path: info}, {path: set()}, first, ledger)
            with ledger.with_name('entries-project.tsv').open() as stream:
                row, = csv.DictReader(stream, delimiter='\t')
            self.assertEqual(row['实测入口ID'], '905')

    def test_replay_inputs_and_expected_entries_are_complete(self):
        cases = [case for batch in PROJECT_CASES.values() for case in batch]
        self.assertEqual(len(cases), len({case.title for case in cases}))
        self.assertEqual(set(cases), set(PROJECT_LINKS))
        for case, required in PROJECT_LINKS.items():
            check_links(case, required)
            for name, links in required.items():
                with self.subTest(case=case.title, file=name), self.assertRaisesRegex(ValueError, 'missing'):
                    check_links(case, {**required, name: links - {min(links)}})
        entries = {(doc, e) for mapping in PROJECT_LINKS.values() for doc, ids in mapping.items() for e in ids}
        self.assertEqual(len(entries), 204)
        positions = {a[0]: (0, 0, 0) for _, a in SOUND_EVENTS.inputs if isinstance(a, tuple)}
        self.assertIn('3150 sound Ball_Off\n', SOUND_EVENTS.schedule(positions))
        self.assertEqual(len(CHAPTER_KEYS.returns), 3)


class ListenerSchedule(unittest.TestCase):
    def test_shutdown_proof_needs_private_state_and_an_immediate_self_off(self):
        from behavior_graphs import Graphs
        from document_listeners import listener_routes
        source = """
            object owner: Group { scripts: [&root] }
            object root: Behavior { behavior: { nodes: [&key, &other], links: [&press, &release, &stop, &arm] } }
            object key: Behavior { id: 9282; behavior: {
                prototype: guid"1af2274b-6b8c1524", flags: 0x8208, pouts: [&state],
                inputs: [&on, &off], outputs: [&down, &up] } }
            object other: Behavior { behavior: {
                prototype: guid"1af2274b-6b8c1524", outputs: [&otherDown, &otherUp] } }
            object on: BehaviorIO { flags: 1 }
            object off: BehaviorIO { flags: 1 }
            object down: BehaviorIO { flags: 2 }
            object up: BehaviorIO { flags: 2 }
            object state: ParameterOut { parameter: { value: false } }
            object press: BehaviorLink { id: 9298; connection: {
                from: &down, to: &action, current_delay: 0, initial_delay: 0 } }
            object release: BehaviorLink { id: 9299; connection: {
                from: &up, to: &off, current_delay: 0, initial_delay: 0 } }
            object stop: BehaviorLink { id: 9300; connection: {
                from: &down, to: &off, current_delay: 0, initial_delay: 0 } }
            object arm: BehaviorLink { id: 9304; connection: {
                from: &otherUp, to: &on, current_delay: 0, initial_delay: 0 } }
        """
        self.assertEqual(listener_routes(Graphs(source), (9299,))[0].shutdown, (9300,))
        for old, new in (('value: false', 'value: true'), ('0x8208', '0x8209'),
                         ('&down, to: &off', '&down, to: &on'), ('&up, to: &off', '&up, to: &on'),
                         ('&otherUp, to:', '&up, to:'), ('initial_delay: 0', 'initial_delay: 1'),
                         ('current_delay: 0', 'current_delay: 1')):
            with self.subTest(old=old), self.assertRaises(ValueError):
                listener_routes(Graphs(source.replace(old, new)), (9299,))

    def test_camera_off_needs_its_own_parent_feedback(self):
        from document_listeners import Listener, check_listener_steps
        routes = [Listener(2141, 2147, (2152, 2145), (2236, 2148))]
        trace = ('step 2830 4 4 2152 0 2\nstep 2850 3 4 2141 1 3\nstep 2850 4 4 2146 0 2\n'
                 'step 2850 4 4 2233 0 1\nstep 2850 4 4 2236 0 1\nstep 2850 4 4 2148 0 2\n'
                 'step 2850 3 4 2141 0 3\n')
        self.assertEqual(check_listener_steps(trace, 4, routes), {2146: 1})
        for bad in (trace.replace('2236', '2233'), trace.replace('2148', '2193'),
                    trace.replace('4 4 2236', '5 4 2236')):
            with self.assertRaisesRegex(ValueError, '2147'):
                check_listener_steps(bad, 4, routes)

    def test_off_must_execute_after_the_press_before_the_frame_ends(self):
        from document_listeners import Listener, check_listener_steps
        routes = [Listener(9282, 9299, (9304, 9305), (9300,))]
        start = 'step 10 4 4 9305 0 3\nstep 10 3 4 9282 1 4\n'
        press = 'step 10 4 4 9298 0 3\n'
        off = 'step 10 4 4 9300 0 3\n'
        stop = 'step 10 3 4 9282 0 4\n'
        poll = 'step 11 3 4 9282 1 4\n'
        with self.assertRaisesRegex(ValueError, 'without a new On'):
            check_listener_steps(poll, 4, routes)
        self.assertEqual(check_listener_steps(start + press + off + stop, 4, routes), {9298: 1})
        rearm = start.replace('10 ', '11 ').replace('9305', '9304')
        self.assertEqual(check_listener_steps(start + press + off + stop + rearm, 4, routes), {9298: 1, 9304: 1})
        for suffix in (off, off + stop.replace('10 ', '11 '), off + poll, off + stop + poll,
                       off + stop.replace(' 4 9282 ', ' 5 9282 '), off + stop + press.replace('9298', '9299')):
            with self.subTest(suffix=suffix), self.assertRaisesRegex(ValueError, '9299'):
                check_listener_steps(start + press + suffix, 4, routes)
        with self.assertRaisesRegex(ValueError, '9299'):
            check_listener_steps(start + off + press + stop, 4, routes)


class ProjectReplay(unittest.TestCase):
    def test_missing_controls_and_wrong_frame_are_not_evidence(self):
        for case, required in REPLAY_CONTROLS.items():
            check_controls(case, required)
            for frame, edges in required.items():
                with self.assertRaisesRegex(ValueError, f'at frame {frame}'):
                    check_controls(case, {**required, frame: edges - {min(edges)}, frame + 1: edges})
        source = Handler('gameplayTutorial/kapitelAktion/tutContinueExit/key2', 1,
                         'edge9481', 'keyEvent2.out["Released"]', 'Key Event')
        self.assertIn('Q', missing_condition('Gameplay', source, 9481, {})[1])
        with self.assertRaises(KeyError):
            missing_condition('Gameplay', source, 9486, {})

    def test_release_boundary_pairs_change_only_key_up_frames(self):
        from document_replay import CAMERA_AT, CAMERA_AFTER, RESUME_AT, RESUME_AFTER
        for early, late, releases in ((CAMERA_AT, CAMERA_AFTER, {2144, 2189}),
                                      (RESUME_AT, RESUME_AFTER, {9304})):
            self.assertEqual(early.frames, late.frames)
            shifted = tuple((f + int(isinstance(a, str) and a in ('up 203', 'up 205', 'up 28')), a)
                            for f, a in early.inputs)
            self.assertEqual(shifted, late.inputs)
            self.assertNotIn('host ', early.schedule({}))
            self.assertLessEqual(releases, PROJECT_LINKS[late]['Gameplay.nmo'])
            with self.assertRaisesRegex(ValueError, 'early release'):
                check_links(early, {'Gameplay.nmo': PROJECT_LINKS[early]['Gameplay.nmo'] | releases})

    def test_initial_listener_requires_same_frame_off_and_cannot_release(self):
        self.assertEqual(len(set(INITIAL_RELEASES)), 8)
        for release in INITIAL_RELEASES:
            off = {2148, 2193} if release in (2147, 2192) else {release + 1}
            press = {release - 1}
            check_listeners(3, press | off)
            check_listeners(4, {release - 3 if release in (2147, 2192) else release + 5})
            for link in off:
                with self.assertRaisesRegex(ValueError, 'without Off'):
                    check_listeners(3, press | (off - {link}))
            with self.assertRaisesRegex(ValueError, f'Released on {release}'):
                check_listeners(4, {release})

    def test_host_requests_cannot_stand_in_for_pulses(self):
        for case in LIVE_REQUESTS:
            self.assertIn(' host ', case.schedule({}))
            with self.assertRaisesRegex(ValueError, 'missing'):
                check_links(case, {})
        for case, controls in FORBIDDEN_LINKS.items():
            for name, forbidden, reason in controls:
                for edge in forbidden:
                    fired = {**PROJECT_LINKS[case], name: PROJECT_LINKS[case][name] | {edge}}
                    with self.subTest(case=case.title, edge=edge), self.assertRaisesRegex(ValueError, reason):
                        check_links(case, fired)

    def test_replay_windows_reject_skips_duplicates_and_early_release(self):
        for case in (APPROACH, HELD_RETURN, UNLOAD, *LIVE_REQUESTS):
            windows = PROJECT_WINDOWS[case][1]
            pulses = {e: list(frames) for e, frames in windows.items()}
            check_windows(case, pulses)
            for edge, frames in pulses.items():
                for bad in (frames[1:], frames + frames[-1:], [f - 1 for f in frames]):
                    with self.assertRaisesRegex(ValueError, f'link {edge} '):
                        check_windows(case, {**pulses, edge: bad})

    def test_held_keys_and_actual_chapter_transitions(self):
        schedule = CAMERA.schedule({'Tut_KeyEnd': (1, 2, 3)})
        self.assertIn('2830 down 42\n2850 key 203\n2930 key 205\n3000 up 42\n', schedule)
        trace = ('active 1301 8 4158 1\nactive 2052 8 5084 1\n'
                 'chapter 570 0\nchapter 2402 1\nchapter 2552 2\nchapter 2702 3\nchapter 3347 4\n'
                 'message 2370 Tutorial Ready\nmessage 2371 Ball_Lightning\nmessage 2559 BallNav activate\n')
        CAMERA.check(trace, 8)
        for bad in (trace.replace('3347 4', '3347 3'), trace.replace('2552', '2553'),
                    trace.replace('chapter 2702 3\n', ''), trace.replace('Tutorial Ready', 'Other')):
            with self.assertRaises(ValueError):
                CAMERA.check(bad, 8)

    def test_zone_messages_before_level_start(self):
        trace = ('active 1301 8 4158 1\nactive 1421 8 16200 1\nactive 1657 8 929 1\nactive 1981 8 5448 1\n'
                 'message 1421 EnterZone\nmessage 1656 ExitZone\n')
        ZONE.check(trace, 8)
        with self.assertRaises(ValueError):
            ZONE.check(trace.replace('1656', '1657'), 8)

    def test_input_uses_exported_translation_and_height(self):
        source = ('object other: Object3D {\n    name: "other";\n}\n'
                  'object point: Object3D {\n    name: "PC_TwoFlames_01";\n'
                  '    transform: {matrix: [1,0,0,0,1,0,0,0,1,3,-4,5]};\n}\n')
        self.assertEqual(level_positions(source), {'PC_TwoFlames_01': (3, -4, 5)})
        with self.assertRaises(KeyError):
            FINISH.schedule(level_positions(source))
        positions = {value[0]: (3, -4, 5) for _, value in FINISH.inputs if isinstance(value, tuple)}
        self.assertIn('2480 ball 3,-2,5\n', FINISH.schedule(positions))
        self.assertEqual(level_positions(source.replace('Object3D', 'Entity3D')), level_positions(source))
        extra = [case for suite in (EXTENDED, HOST_CASES, PROJECT_CASES) for cases in suite.values() for case in cases]
        positions.update({value[0]: (3, -4, 5) for case in extra for _, value in case.inputs
                          if isinstance(value, tuple)})
        for case in (*GAMEPLAY, SETTINGS, CLOUDS, RELOAD, *extra):
            lines = case.schedule(dict(positions, Quader01=(0, 0, 0))).splitlines()
            frames = [int(row.split()[0]) for row in lines[1:]]
            self.assertEqual(frames, sorted(set(frames)))
            self.assertLessEqual(frames[-1], int(lines[0]))

    def test_require_actual_menu_and_game_events(self):
        trace = ('active 1301 8 4158 1\nactive 2052 8 5084 1\nactive 3493 8 5719 1\n'
                 'message 2342 Ball Off\nmessage 2342 Ball Off\nmessage 2413 Ball_Lightning\n'
                 'message 2601 BallNav activate\nmessage 2681 Ball Off\nmessage 2752 Ball_Lightning\n'
                 'message 2940 BallNav activate\nmessage 3020 Ball Off\nmessage 3091 Ball_Lightning\n'
                 'message 3279 BallNav activate\nmessage 3363 Ball Off\nmessage 3365 Game Over\n'
                 'message 3492 Dead\n')
        FALL.check(trace, 8)
        for bad in (trace.replace('8 5719', '9 5719'), trace.replace('5084 1', '5084 0'),
                    trace.replace('message 3020 Ball Off\n', ''), trace.replace('3091', '3092'),
                    trace + 'message 3520 Checkpoint reached\n', trace + 'save 3560 1\n'):
            with self.subTest(trace=bad), self.assertRaises(ValueError):
                FALL.check(bad, 8)

    def test_compare_each_intermediate_save(self):
        with TemporaryDirectory() as cwd:
            directory = Path(cwd)
            for side in (0, 1):
                for serial in (1, 2):
                    (directory / f'save-{side}-{serial}.tdb').write_bytes(bytes([serial]))
            self.assertEqual(paired_saves(directory, 2, b'old'), b'\x02')
            with self.assertRaises(ValueError):
                paired_saves(directory, 2, b'\x01')
            (directory / 'save-1-1.tdb').write_bytes(b'different')
            with self.assertRaises(ValueError):
                paired_saves(directory, 2, b'old')
            with self.assertRaises(ValueError):
                paired_saves(directory, 3, b'old')

    def test_scores_settings_and_restart(self):
        options = '1065353216 0 68 69 70 71 39 53 0 1'
        scores = '5167 4000 3600 3200 2800 2400 2000 1600 1200 800'
        new_scores = '5167 4000 3600 3200 2800 2400 2057 2000 1600 1200'

        def snapshot(frame, opts, values):
            return f'options {frame} {opts}\nscores {frame} {values}\n'

        original = snapshot(1200, options, scores)
        for case, opts, values in ((FINISH, options, new_scores), (PAUSED, options[:-1] + '0', scores),
                                   (CLOUDS, '1061997772 1 15 69 70 71 39 53 1 0', scores),
                                   (SETTINGS, '1061997772 1 15 69 70 71 39 53 1 1', scores)):
            state = check_database(case, original + snapshot(case.frames, opts, values))
            restored = snapshot(1200, opts, values) + snapshot(1370, opts, values)
            check_database(RELOAD, restored, state)
            with self.assertRaises(ValueError):
                check_database(RELOAD, original + snapshot(1370, options, scores), state)
            with self.assertRaises(ValueError):
                check_database(case, original + snapshot(case.frames, options, scores))
        with self.assertRaises(ValueError):
            check_database(FINISH, original + snapshot(4670, options, new_scores.replace('2057', '2058')))


if __name__ == '__main__':
    unittest.main()
