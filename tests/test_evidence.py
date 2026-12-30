"""Codec vectors and independent type-evidence verification."""
from pathlib import Path
import struct
import sys
import unittest
from dataclasses import replace
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from evidence.codec import encode, decode, Decimal, Set, Float32, LIMIT, digest, key
from evidence.contracts import live_at, inline_time, structure_capture
from evidence.host import obligations
from evidence.proof import Policy, Rule, Store, produce, verify, authorize, Rejected


def counted(tag, n):
    return bytes([tag]) + n.to_bytes(8, "big")


def reference(item):
    # Independent recursive encoder. Python's scalar ordering on Unicode
    # agrees with UTF-8 byte order (surrogates are not encodable).
    if isinstance(item, dict):
        return counted(1, len(item)) + b"".join(reference(k) + reference(item[k]) for k in sorted(item))
    if isinstance(item, list):
        return counted(2, len(item)) + b"".join(map(reference, item))
    if isinstance(item, Set):
        fields = sorted(set(map(reference, item)))
        return counted(9, len(fields)) + b"".join(fields)
    if isinstance(item, bool):
        return b"\6\1" if item else b"\6\0"
    if isinstance(item, Float32):
        return b"\7" + struct.pack("!f", item)
    if isinstance(item, float):
        return b"\10" + struct.pack("!d", item)
    tag = 3 if type(item) is str else 4 if type(item) is bytes else 5
    data = item if isinstance(item, bytes) else str(item).encode("utf8")
    return counted(tag, len(data)) + data


class Codec(unittest.TestCase):
    def check(self, obj):
        wire = encode(obj)
        self.assertEqual(wire, reference(obj))
        self.assertEqual(encode(decode(wire)), wire)
        return wire

    def test_vectors(self):
        self.assertEqual(self.check({"a": True}),
                         bytes.fromhex("01 0000000000000001 03 0000000000000001 61 06 01"))
        self.assertEqual(self.check(Float32(-0.)), bytes.fromhex("07 80000000"))
        self.check({"b": [False, -0., 0., -sys.float_info.max, Float32(2**-149), Float32(0.),
                          0, -1, 2**64-1, Decimal(b"9"*5000), [], Set(), {}, b"\xff"],
                    "aa": Set((True, 1, -0., 0., [2], [2], "é", "e\u0301", b"\xff", b"\x00"))})

    def test_invalid(self):
        for wire in [b"", b"\0", b"\6\2", encode(0)+b"0", b"\7\x7f\x80\0\1",
                     b"\10"+struct.pack(">d", -float("inf")), counted(3, 1)+b"\xff",
                     counted(1, 1)+encode("abc")[1:]+encode(True),
                     counted(1, 2)+encode("b")+encode([])+encode("aa")+encode(True),
                     counted(1, 2)+(encode("a")+encode(1))*2,
                     counted(9, 2)+encode(2)+encode(1), counted(9, 2)+encode(1)*2,
                     *[counted(tag, 2**64-1) for tag in (1, 2, 3, 4, 5, 9)],
                     *[counted(5, len(s))+s for s in (b"-0", b"+1", b"01", b"", b"1\n")]]:
            with self.subTest(wire=wire), self.assertRaises(ValueError):
                decode(wire)
        for obj in (Float32(float("nan")), float("inf"), float("-inf"), {0: True}):
            self.assertRaises(ValueError, encode, obj)

    def test_limits(self):
        obj = {}
        for _ in range(63):
            obj = [obj]
        wire = self.check(obj)
        self.assertRaises(ValueError, encode, [obj])
        self.assertRaises(ValueError, decode, counted(2, 1)+wire)
        blob = bytes(LIMIT - 27)
        wire = self.check({"": blob})
        self.assertEqual(len(wire), LIMIT)
        self.assertRaises(ValueError, encode, {"": blob+b"x"})
        self.assertRaises(ValueError, decode, wire+b"x")


class Verification(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.store = Store(folder.name)
        self.host = digest(b"libnmo-host")
        self.contract = dict(host=self.host, identity=42, generation=7, through=4)
        self.steps = [dict(check=42, generation=7, mismatch="fault-before-use"),
                      dict(access=42, point=4)]
        self.rules = live_at(self.host, 42, 7, 4, contract=self.contract, steps=self.steps)
        self.policy = Policy(dict(slot=42), dict(host=self.host), dict(use=4), dict(read=True),
                             dict(graph=digest(b"graph")), self.rules, ("LiveAt",))
        self.static = produce(self.store, self.policy)
        self.guard = produce(self.store, self.policy, {"LiveAt": "guard"})

    def changed(self, address, **updates):
        obj = dict(self.store.record(address), **updates)
        self.store.put("records", key(obj), encode(obj))
        return key(obj)

    def test_saved_resource_contract(self):
        observer = digest(b"reload")
        site = ["resource", 1, 0x41525204, 65536, 12, 1, 3, 5, 0, 3]
        rules = obligations([site], self.host, observer)
        self.assertEqual(rules["resource:1/Binding"][0].observation["selector"], 3)
        for i, invalid in [(2, 0), (3, 65537), (4, 0), (6, 2), (7, 4), (9, 14)]:
            changed = site.copy()
            changed[i] = invalid
            with self.assertRaises(ValueError):
                obligations([changed], self.host, observer)
        with self.assertRaises(ValueError):
            obligations([site, site], self.host, observer)

    def test_live(self):
        for roots in self.static, self.guard:
            verify(self.store, self.policy, roots)
        for bad in (dict(through=3), dict(generation=6), dict(identity=41), dict(host=digest(b"other"))):
            rules = live_at(self.host, 42, 7, 4, contract=dict(self.contract, **bad))
            with self.assertRaisesRegex(Rejected, "unsupported LiveAt -> Lifetime"):
                verify(self.store, replace(self.policy, rules=rules), self.static)
        for bad in (self.steps[::-1], [self.steps[0], "unknown-call", self.steps[1]],
                    [dict(self.steps[0], mismatch="continue"), self.steps[1]]):
            rules = live_at(self.host, 42, 7, 4, steps=bad)
            with self.assertRaisesRegex(Rejected, "unsupported LiveAt -> Generation"):
                verify(self.store, replace(self.policy, rules=rules), self.guard)

    def test_forged_closure(self):
        a = self.static["LiveAt"]
        obj = self.store.record(a)
        addr = obj["dependencies"]["contract"][0]
        dynamic = self.store.record(self.guard["LiveAt"])
        for change in (dict(schema="1"), dict(schema=True), dict(unexpected=True), dict(rule={}),
                       dict(witness=dict(obj["witness"], strategy="always")),
                       dict(witness=dict(obj["witness"], digest=addr.hex())),
                       dict(witness=dynamic["witness"]), dict(dependencies={}),
                       dict(dependencies=dict(contract=Set([addr]))),
                       dict(dependencies=dict(contract=[addr.hex()])),
                       dict(dependencies=dict(contract=[addr, addr])),
                       dict(dependencies=dict(contract=[addr], extra=[addr])),
                       dict(dependencies=dict(contract=[bytes(32)])),
                       dict(dependencies=dict(contract=[self.guard["LiveAt"]]))):
            with self.subTest(change=change), self.assertRaises(ValueError):
                verify(self.store, self.policy, {"LiveAt": self.changed(a, **change)})
        self.assertRaises(ValueError, verify, self.store, self.policy, {})
        self.assertRaises(ValueError, verify, self.store, replace(self.policy, rules={}), self.static)

    def test_rehash(self):
        rules = dict(self.rules, Capture=(Rule("copy", (("lifetime", "LiveAt"),), {}),))
        policy = replace(self.policy, rules=rules, roots=("Capture",))
        roots = produce(self.store, policy)
        authorize(self.store, policy, roots)
        child = self.changed(self.static["LiveAt"], dependencies={})
        edited = self.changed(roots["Capture"], dependencies={"lifetime": [child]})
        with self.assertRaisesRegex(ValueError, "Capture -> LiveAt dependencies"):
            verify(self.store, policy, {"Capture": edited})
        for name in ("environment", "artifacts", "semantics", "domain", "subject"):
            changed = replace(policy, **{name: dict(host=digest(b"other"))})
            self.assertRaises(Rejected, verify, self.store, changed, roots)
            self.assertRaises(ValueError, authorize, self.store, changed)
        authorize(self.store, policy)
        blob = self.store.record(self.static["LiveAt"])["witness"]["digest"]
        (self.store.path / "witnesses" / blob.hex()).unlink()
        with self.assertRaisesRegex(Rejected, "Capture -> LiveAt: missing witness"):
            authorize(self.store, policy)

    def test_structure_effects(self):
        # A copier publishes member 7 before copying the second member.
        # The destination is visited twice, so a set check cannot catch loss.
        source = [10, 20]
        members = [(7, [42]), (8, [42])]
        events = []
        captured = []
        for (member, outputs), value in zip(members, source):
            captured.append(value)
            events.append(["copy", member, value])
            for output in outputs:
                events.append(["publish", member, output, value])
        source[:] = [0, 0]

        def actual(trace, result):
            rules = structure_capture(members, [10, 20], trace, result, digest(b"test-observer"))
            return replace(self.policy, roots=("Capture",), rules=rules)

        policy = actual(events, captured)
        roots = produce(self.store, policy)
        verify(self.store, policy, roots)
        for trace in (events[:-1], events[::-1], events + [events[-1]], None):
            with self.assertRaisesRegex(Rejected, "Capture -> Copy -> Publication"):
                verify(self.store, actual(trace, captured), roots)
        with self.assertRaisesRegex(Rejected, "Capture -> ReadBack"):
            verify(self.store, actual(events, source), roots)
        # Retain the counterexample even when an unknown result occurs
        # on another path, and prefer the confirmed failure.
        with self.assertRaises(Rejected) as err:
            verify(self.store, actual(None, source), roots)
        self.assertEqual(err.exception.failures[0][0], "unsupported")
        self.assertIn("unverified", [f[0] for f in err.exception.failures])

    def test_time(self):
        for duration, delta, expected in [(262144, 1e9, None), (262145, 1, "unsupported"),
                                          (2**-29, 1, "unsupported"), (1, 2**-30, "unsupported"),
                                          (2**-28, 2**-29, None), (1, -1, "unsupported")]:
            policy = replace(self.policy, rules=inline_time(duration, delta), roots=("Timer",))
            roots = produce(self.store, policy)
            if expected:
                with self.assertRaisesRegex(Rejected, expected):
                    authorize(self.store, policy, roots)
            else:
                verify(self.store, policy, roots)
        guard = ["check-duration-before-arm", "fault-keep-old-ticket", "saturate-delta"]
        policy = replace(self.policy, rules=inline_time(1, 1, dynamic=True, guard=guard), roots=("Timer",))
        roots = produce(self.store, policy)
        verify(self.store, policy, roots)
        for steps, reason in [(None, "unverified"), (guard[::-1], "unsupported")]:
            stale = replace(policy, rules=inline_time(1, 1, dynamic=True, guard=steps))
            with self.assertRaisesRegex(Rejected, reason + " Timer -> TimeGuard"):
                verify(self.store, stale, roots)


if __name__ == "__main__":
    unittest.main()
