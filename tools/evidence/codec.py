"""Canonical NMF type evidence v1. No file-format or host dependencies."""
import hashlib
import re
import struct


LIMIT = 1 << 24
DEPTH = 64
PREFIX = b"NMF-TYPE-EVIDENCE-v1\0"
INTEGER = re.compile(rb"0|-?[1-9][0-9]*")


class Float32(float):
    pass


class Set(tuple):
    """May contain records and other unhashable values, deduplicated by bytes."""


class Decimal(bytes):
    """Canonical integer too long for a platform's decimal conversion limit."""


def require(ok, reason="noncanonical encoding"):
    if not ok:
        raise ValueError("E_FLOW_EVIDENCE: " + reason)


def digest(data):
    return hashlib.sha256(data).digest()


def key(record):
    require(type(record) is dict, "record expected")
    return digest(PREFIX + encode(record))


def encode(obj):
    def emit(value, depth, out):
        require(depth <= DEPTH, "depth")
        kind = type(value)
        if kind in (dict, list, Set):
            tag = {dict: 1, list: 2, Set: 9}[kind]
            out.append(tag)
            pos = len(out)
            out.extend(b"\0" * 8)
            require(len(out) <= LIMIT, "size")
            count = len(value)
            if kind == Set:
                unique = set()
                size = len(out)
                for item in value:
                    buf = bytearray()
                    emit(item, depth + 1, buf)
                    item = bytes(buf)
                    if item not in unique:
                        size += len(item)
                        require(size <= LIMIT, "size")
                        unique.add(item)
                count = len(unique)
                for item in sorted(unique):
                    out.extend(item)
            elif kind == dict:
                require(count <= (LIMIT - len(out)) // 11 and all(type(k) is str for k in value))
                for name in sorted(value, key=str.encode):
                    emit(name, depth + 1, out)
                    emit(value[name], depth + 1, out)
            else:
                require(count <= (LIMIT - len(out)) // 2)
                for item in value:
                    emit(item, depth + 1, out)
            struct.pack_into(">Q", out, pos, count)
        elif kind == bool:
            out.extend((6, int(value)))
        elif kind in (Float32, float):
            single = kind == Float32
            try:
                raw = struct.pack(">f" if single else ">d", value)
            except OverflowError as exc:
                raise ValueError("E_FLOW_EVIDENCE: nonfinite") from exc
            finite(raw)
            out.append(7 if single else 8)
            out.extend(raw)
        else:
            require(kind in (str, bytes, int, Decimal), "type")
            tag = 3 if kind == str else 4 if kind == bytes else 5
            raw = str(value).encode() if kind == int else value.encode() if kind == str else value
            require(len(out) + 9 + len(raw) <= LIMIT, "size")
            if tag == 5:
                require(INTEGER.fullmatch(raw))
            out.extend(struct.pack(">BQ", tag, len(raw)))
            out.extend(raw)
        require(len(out) <= LIMIT, "size")

    buf = bytearray()
    emit(obj, 1, buf)
    return bytes(buf)


def finite(raw):
    mask = 0x7f80 if len(raw) == 4 else 0x7ff0
    require(int.from_bytes(raw[:2], "big") & mask != mask, "nonfinite")


def decode(data):
    require(type(data) is bytes and len(data) <= LIMIT, "size")
    cursor = 0

    def read(n):
        nonlocal cursor
        require(n <= len(data) - cursor, "truncated")
        cursor += n
        return data[cursor-n:cursor]

    def one(depth):
        require(depth <= DEPTH, "depth")
        tag = read(1)[0]
        if tag == 6:
            v = read(1)[0]
            require(v < 2)
            return bool(v)
        if tag in (7, 8):
            raw = read(4 if tag == 7 else 8)
            finite(raw)
            if tag == 7:
                return Float32(struct.unpack(">f", raw)[0])
            return struct.unpack(">d", raw)[0]
        require(tag in (1, 2, 3, 4, 5, 9), "tag")
        n = int.from_bytes(read(8), "big")
        if 3 <= tag <= 5:
            raw = read(n)
            if tag == 5:
                require(INTEGER.fullmatch(raw), "integer")
                return int(raw) if n <= 600 else Decimal(raw)
            return raw.decode() if tag == 3 else raw
        require(n <= (len(data) - cursor) // (11 if tag == 1 else 2), "count")
        if tag == 1:
            result = {}
            last = None
            for _ in range(n):
                require(data[cursor:cursor+1] == b"\x03", "key")
                name = one(depth + 1)
                require(last is None or last < name.encode(), "key order")
                last = name.encode()
                result[name] = one(depth + 1)
            return result
        items = []
        prior = None
        for _ in range(n):
            start = cursor
            items.append(one(depth + 1))
            if tag == 9:
                raw = data[start:cursor]
                require(prior is None or prior < raw, "set order")
                prior = raw
        return Set(items) if tag == 9 else items

    result = one(1)
    require(cursor == len(data), "trailing data")
    return result
