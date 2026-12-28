"""Closed S2 witness templates. Inputs come from the local checker, never a certificate."""
import math

from .codec import encode, require
from .proof import Rule


def checked(strategy, observation, valid):
    if valid is None:
        return Rule(strategy, (), observation, "unverified", "unknown")
    if not valid:
        return Rule(strategy, (), observation, "unsupported", "denied")
    return Rule(strategy, (), observation)


def live_at(host, identity, generation, use, *, contract=None, steps=None):
    """Two independent proofs for a fixed, straight-line host access.

    The guard template accepts only an immediate checked access. No call,
    invalidation, branch or second read can intervene. This does not model
    liveness across events or callbacks.
    """
    require(type(host) is bytes and len(host) == 32 and type(identity) is int and identity > 0
            and type(generation) is int and generation > 0 and type(use) is int and use >= 0,
            "LiveAt domain")
    scope = dict(host=host, identity=identity, generation=generation, use=use)
    valid = None
    if contract is not None:
        end = contract.get("through")
        valid = type(end) is int and end >= use and encode(contract) == encode(
            dict(host=host, identity=identity, generation=generation, through=end))
    static = checked("host", contract if contract is not None else {}, valid)
    guard = [dict(check=identity, generation=generation, mismatch="fault-before-use"),
             dict(access=identity, point=use)]
    dynamic = checked("use-site", dict(steps=steps if steps is not None else []),
                      None if steps is None else encode(steps) == encode(guard))
    return {"LiveAt": (Rule("static", (("contract", "Lifetime"),), scope),
                       Rule("guard", (("dominates", "Generation"),), scope)),
            "Lifetime": (static,), "Generation": (dynamic,)}


def inline_time(duration_ms, delta_ms, *, dynamic=False, guard=None):
    """Check target-domain evidence, not the source timer's time semantics."""
    ceiling = 2**18

    def on_grid(x, bits):
        return (type(x) in (int, float) and 0 <= x <= ceiling
                and math.isfinite(x) and x.as_integer_ratio()[1] <= 2**bits)

    valid = (on_grid(duration_ms, 28) and type(delta_ms) in (int, float) and math.isfinite(delta_ms)
             and (delta_ms >= ceiling or on_grid(delta_ms, 29)))
    domain = checked("inline", dict(duration=duration_ms, delta=delta_ms), valid)
    edges = (("domain", "NativeTime"),)
    rules = {"NativeTime": (domain,)}
    if dynamic:
        edges += (("guard", "TimeGuard"),)
        required = ["check-duration-before-arm", "fault-keep-old-ticket", "saturate-delta"]
        rules["TimeGuard"] = (checked("before-arm", dict(steps=guard or []),
                                      None if guard is None else guard == required),)
    rules["Timer"] = (Rule("checked-domain", edges, dict(dynamic=dynamic)),)
    return rules


def structure_capture(members, inputs, observed, retained, observer):
    """Finite host witness for a Structure copier, including member publications.

    members is the locally resolved ordered list of (member, destinations).
    retained is read after the source buffer has been overwritten. None of
    these inputs are recovered from a certificate or inferred from byte size.
    """
    require(members and len(members) == len(inputs) and type(observer) is bytes
            and len(observer) == 32, "Structure capture domain")
    expected = []
    layout = []
    for (member, outputs), value in zip(members, inputs):
        layout.append(dict(member=member, destinations=outputs))
        expected.append(["copy", member, value])
        for output in outputs:
            expected.append(["publish", member, output, value])
    valid = None if observed is None else encode(expected) == encode(observed)
    stable = None if retained is None else encode(inputs) == encode(retained)
    return {
        "Capture": (Rule("memberwise", (("copy", "Copy"), ("snapshot", "ReadBack")),
                         dict(scope="finite", observer=observer, inputs=inputs)),),
        "Copy": (Rule("structure", (("effects", "Publication"),), dict(layout=layout)),),
        "Publication": (checked("ordered", dict(expected=expected, actual=observed or []), valid),),
        "ReadBack": (checked("after-overwrite", dict(expected=inputs, actual=retained or []), stable),),
    }
