"""Locally derived host obligations for specific, reloaded use sites.

The observations cover a finite access to this artifact. Future callbacks,
unknown copiers and dynamic timing domains retain an unverified obligation.
"""
from .codec import require
from .contracts import live_at, inline_time, structure_capture
from .proof import Rule


# Closed wire ABI for the checked resource prototypes, independent of
# compiler enum ordering. The saved selector is data, never a provider grant.
_CELL = {1, 2, 3, 6, 16, 17}  # int, parameter int/bool, ticket, str, float
_RESOURCE_ABI = {
    # GUID low word: target, input slots, output slots, legal selectors
    0x41525203: (True, 4, 1, set(range(1, 18))),
    0x41525204: (True, 5, 0, _CELL),
    0x41525205: (False, 4, 1, {18, *range(22, 30)}),  # log and binary32
    0x41525206: (False, 5, 1, {19}),  # key
    0x41525207: (False, 5, 1, {20}),  # text
}


def resource_contract(fields, host, observer):
    node, guid, version, target, inputs, outputs, pins, pouts, op = map(int, fields)
    require(node > 0 and guid in _RESOURCE_ABI, "resource prototype")
    targeted, expected_in, expected_out, selectors = _RESOURCE_ABI[guid]
    require(version == 0x10000 and target >= 0 and bool(target) == targeted and
            (inputs, outputs, pins, pouts) == (1, 3, expected_in, expected_out) and
            op in selectors, "resource ABI or contract selector")
    site = dict(host=host, observer=observer, node=node, prototype=guid, version=version,
                target=target, inputs=pins, outputs=pouts, selector=op)
    return f"resource:{node}", {"Binding": (Rule("saved-contract-v1", (), site),)}


def obligations(rows, host, observer):
    rules, roots, sites = {}, [], set()

    def add(prefix, local, root):
        require(prefix not in sites, "duplicate host use")
        sites.add(prefix)
        for name, choices in local.items():
            rules[prefix + "/" + name] = tuple(
                Rule(r.strategy, tuple((role, prefix + "/" + target) for role, target in r.dependencies),
                     r.observation, r.verdict, r.reason) for r in choices)
        roots.append(prefix + "/" + root)

    captures = {}
    for row in rows:
        kind, *fields = row
        if kind.startswith("capture-"):
            site, *data = map(int, fields)
            captures.setdefault(site, {}).setdefault(kind, []).append(data)

    for row in rows:
        kind, *fields = row
        if kind == "resource":
            prefix, local = resource_contract(fields, host, observer)
            add(prefix, local, "Binding")
        elif kind == "entity":
            behavior, resource, identity, generation, valid, retired = map(int, fields)
            prefix = f"entity:{behavior}:{resource}"
            if identity and generation and valid == 1 and retired == 1:
                steps = [dict(check=identity, generation=generation, mismatch="fault-before-use"),
                         dict(access=identity, point=0)]
                local = live_at(host, identity, generation, 0, steps=steps)
                # The immediate guard supplies no static lifetime promise.
                local["LiveAt"] = tuple(reversed(local["LiveAt"]))
                local["Retirement"] = (Rule("destroyed-generation", (), dict(retired=retired)),)
                local["Access"] = (Rule("finite", (("lifetime", "LiveAt"),
                                                      ("retired", "Retirement")), dict(use=0)),)
            else:
                local = {"Access": (Rule("finite", (), dict(identity=identity, generation=generation),
                                         "unverified", "unknown"),)}
            add(prefix, local, "Access")
        elif kind == "timer":
            behavior, span, timer, clock, literal = map(int, fields[:5])
            duration, delta = map(float, fields[5:])
            prefix = f"timer:{behavior}:{span}:{timer}"
            if clock == 0 and delta >= 0:
                local = {"Timer": (Rule("frame-counter", (), dict(delta=delta)),)}
            elif clock == 1 and literal == 1 and delta >= 0:
                local = inline_time(duration, delta)
            else:
                local = {"Timer": (Rule("runtime-domain", (), dict(clock=clock, literal=literal),
                                        "unverified", "unknown"),)}
            add(prefix, local, "Timer")
        elif kind == "capture":
            site, count, supported = map(int, fields)
            data = captures.get(site, {})
            inputs = data.get("capture-input", [])
            readback = data.get("capture-readback", [])
            events = data.get("capture-event", [])
            if supported:
                require(len(inputs) == len(readback) == count and count > 0
                        and [r[0] for r in inputs] == list(range(count))
                        and [r[0] for r in readback] == list(range(count)), "capture observations")
                members = [(r[0], [r[2]]) for r in inputs]
                trace = [["publish", m, dest, value] if publish else ["copy", m, value]
                         for m, publish, dest, value in events]
                local = structure_capture(members, [r[1] for r in inputs], trace,
                                          [r[1] for r in readback], observer)
            else:
                local = {"Capture": (Rule("memberwise", (), dict(members=count),
                                          "unverified", "unknown"),)}
            add(f"capture:{site}", local, "Capture")
        elif kind.startswith("capture-"):
            continue
        elif kind == "unavailable-timer":
            behavior, timer = map(int, fields)
            add(f"timer:{behavior}:{timer}", {"Timer": (Rule("runtime-domain", (), {},
                                                           "unverified", "unknown"),)}, "Timer")
        else:
            raise ValueError("E_FLOW_EVIDENCE: unknown host observation")
    if roots:
        rules["HostContracts"] = (Rule("finite-use-sites", tuple(("site", r) for r in roots),
                                      dict(scope="finite", uses=list(rows))),)
    return rules
