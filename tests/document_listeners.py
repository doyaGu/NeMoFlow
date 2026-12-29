"""Check why the first retail Key Event cannot own the subsequent key-up."""

from collections import Counter
from dataclasses import dataclass
import re

from behavior_graphs import number
from document_replay import INITIAL_RELEASES


@dataclass(frozen=True)
class Listener:
    node: int
    release: int
    on: tuple
    shutdown: tuple

    @property
    def rearm(self):
        # The other listener's Released output is wired to this one's On.
        return self.release - 2 if self.release in (2147, 2192) else self.release + 5


def listener_routes(graph, releases=INITIAL_RELEASES):
    """Follow saved ports, including both graph boundaries in Secure Key."""
    parents = {}
    links = {}
    for name in graph.path:
        body = graph.body(name)
        for child in body.get('nodes', []):
            parents[child.name] = name
        for ref in body.get('links', []):
            fields = graph.fields(ref.name)
            links[number(fields['id'])] = (name, fields['connection'])

    def immediate(edge, scope, source, target):
        owner, link = links[edge]
        if (owner != scope or link['from'].name != source or link['to'].name != target
                or any(number(link[k]) for k in ('initial_delay', 'current_delay'))):
            raise ValueError(f'link {edge}: expected immediate {source} -> {target}')

    routes = []
    for release in releases:
        scope, link = links[release]
        node, lane, index = graph.owner[link['from'].name]
        body = graph.body(node)
        on, off = (p.name for p in body['inputs'])
        pressed, released = (p.name for p in body['outputs'])
        state, = (p.name for p in body['pouts'])
        # No saved pending activation or external writer can seed a held key.
        if (str(body['prototype']) != 'guid"1af2274b-6b8c1524"' or parents[node] != scope
                or (lane, index) != ('outputs', 1) or number(body['flags']) & 1
                or any(number(graph.fields(p)['flags']) & 0x40000000 or graph.owner[p][0] != node
                       for p in (on, off, pressed, released))
                or str(graph.fields(state)['parameter']['value']) != 'false'
                or state in graph.writers or state in graph.results):
            raise ValueError(f'{release}: expected inactive Key Event with private false state')

        incoming = tuple(e for e, (_, c) in links.items() if c['to'].name == on)
        destination = graph.body(scope)['outputs'][1].name if release in (2147, 2192) else off
        immediate(release, scope, released, destination)
        target = links[release - 1][1]['to'].name
        immediate(release - 1, scope, pressed, target)
        if release in (2147, 2192):
            # The camera reports Pressed to its parent. That parent feeds
            # Off back into the very same child, as well as its sibling.
            feedback = 2236 if release == 2147 else 2237
            entry = links[release + 1][1]['from'].name
            if graph.owner[target] != (scope, 'outputs', 0) or graph.owner[entry] != (scope, 'inputs', 2):
                raise ValueError(f'{release}: incorrect camera graph boundary')
            immediate(feedback, parents[scope], target, entry)
            immediate(release + 1, scope, entry, off)
            shutdown = (feedback, release + 1)
        else:
            immediate(release + 1, scope, pressed, off)
            shutdown = (release + 1,)
        route = Listener(number(graph.fields(node)['id']), release, incoming, shutdown)
        other = links[route.rearm][1]['from'].name
        peer, output, slot = graph.owner[other]
        if (peer == node or (output, slot) != ('outputs', 1) or parents[peer] != scope
                or str(graph.body(peer)['prototype']) != str(body['prototype'])):
            raise ValueError(f'{release}: expected a different release listener')
        immediate(route.rearm, scope, other, on)
        routes.append(route)
    return routes


def check_listener_steps(trace, file, routes):
    """An Off link alone doesn't prove that the scheduled block consumed it.

    Key Event checks Off first (OK, no future polling). On resets the old
    state before sampling. Only an uninterrupted poll with previous=true
    could produce Released. Check the intervening executions in trace order.
    """
    hits = Counter()
    by_id = {obj: r for r in routes for obj in (r.node, r.release - 1, r.release, *r.on, *r.shutdown)}
    pending, stopped, polled = {}, {r.release for r in routes}, {}
    # Saved object IDs are unique within one document. Exclude delayed
    # enqueue events: only EXECUTE, LINK and LINK_ARRIVED can be evidence.
    events = rf'step (\d+) ([346]) {file} ({"|".join(map(str, by_id))}) (-?\d+) '
    for event in re.finditer(events, trace):
        frame, kind, obj, result = event.groups()
        obj = int(obj)
        route = by_id[obj]
        release = route.release
        if obj == release:
            raise ValueError(f'{release}: initial listener released at {frame}')
        if obj in route.on:
            if obj == route.rearm:
                hits[obj] += 1
            stopped.discard(release)
        elif obj == route.node:
            if kind != '3' or result not in ('0', '1'):
                raise ValueError(f'{release}: unexpected listener result at {frame}')
            if release in pending:
                if pending.pop(release) != (frame, ()) or result != '0':
                    raise ValueError(f'{release}: Off did not stop polling in the press frame')
                hits[release - 1] += 1
            if result == '0':
                stopped.add(release)
                polled.pop(release, None)
            elif release in stopped:
                raise ValueError(f'{release}: polled without a new On at {frame}')
            else:
                polled[release] = frame
        elif obj == release - 1:
            if release in pending or polled.pop(release, None) != frame:
                raise ValueError(f'{release}: press without a poll at {frame}')
            pending[release] = frame, route.shutdown
        elif release in pending:
            start, path = pending[release]
            if start == frame and path and path[0] == obj:
                pending[release] = frame, path[1:]
    if pending:
        raise ValueError(f'press without completed Off: {pending}')
    return hits
