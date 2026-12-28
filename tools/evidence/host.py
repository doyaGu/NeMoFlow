"""Locally derived host obligations for specific, reloaded use sites.

The observations cover a finite access to this artifact. Future callbacks,
unknown copiers and dynamic timing domains retain an unverified obligation.
"""
from .codec import require
from .contracts import live_at, inline_time, structure_capture
from .proof import Rule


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
        if kind == "entity":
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
