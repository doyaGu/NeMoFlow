"""Codec vectors and independent type-evidence verification."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from evidence.codec import encode, decode, Decimal, Set, Float32, LIMIT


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


if __name__ == "__main__":
    unittest.main()
