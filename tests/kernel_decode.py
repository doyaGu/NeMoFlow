"""Decode the S4 registered harness. Only normalized instructions reach Lean."""
from collections import defaultdict


def require(ok, what):
    if not ok:
        raise ValueError(what)


def records(lines):
    groups = defaultdict(list)
    for line in lines:
        kind, *items = line.split()
        groups[kind].append(items)
    return groups


def wiring(rows, serial, wrapped):
    """Check both levels of forwarding, including real order, versions and delays."""
    nodes, edges, ids = {}, {}, set()

    def fresh(n):
        require(n > 0 and n not in ids, "object identity")
        ids.add(n)
        return n

    for n, name, guid, version, *fields in rows["node"]:
        require(name not in nodes, "duplicate node")
        parts = []
        data = iter(map(int, fields))
        for _ in range(4):
            size = next(data)
            parts.append([next(data) for _ in range(size)])
        require(next(data, None) is None, "node shape")
        nodes[name] = (fresh(int(n)), guid, int(version), *parts)
        for port in parts[0] + parts[1]:
            fresh(port)
    for row in rows["link"]:
        n, a, b, now, initial = map(int, row)
        require(now == initial == 0, "delay")
        edges[fresh(n)] = (a, b)

    graph = ("00000000-00000000", 0)
    block = (f"4e4d4671-{serial:08x}", 1)
    drivers = [f"drive_{i}" for i in range(3)]
    consumed = set()

    def node(name, proto, ni, no, children=()):
        n, guid, version, ins, outs, kids, links = nodes[name]
        require((guid, version) == proto, "prototype")
        require((len(ins), len(outs)) == (ni, no), "port shape")
        require(kids == [nodes[c][0] for c in children], "ownership")
        require(not links or children, "unexpected links")
        consumed.add(name)
        return ins, outs

    def connect(name, pairs):
        require(len(nodes[name][-1]) == len(pairs), "link count")
        for key, pair in zip(nodes[name][-1], pairs):
            require(edges.pop(key, None) == pair, "physical edge")

    top, _ = node("Harness", graph, 1, 0, ("unit", "drivers", "sink_0"))
    go, pulse = node("drivers", graph, 1, 3, drivers)
    pairs = []
    for i, name in enumerate(drivers):
        ins, outs = node(name, ("42530844-257b6053", 131072), 2, 2)
        pairs.extend([(go[0], ins[1]), (outs[1], pulse[i])])
    # Same-source submits enter a LIFO activation stack. H3 reverses
    # these destinations in place, leaving interleaved returns untouched.
    pairs[::2] = reversed(pairs[::2])
    connect("drivers", pairs)
    sink, _ = node("sink_0", ("302561c4-0d282980", 65536), 1, 1)
    if wrapped:
        ins, outs = node("unit", graph, 3, 1, ("registered_unit",))
        start, end = node("registered_unit", block, 3, 1)
        connect("unit", [*zip(ins, start), (end[0], outs[0])])
    else:
        ins, outs = node("unit", block, 3, 1)
    connect("Harness", [(top[0], go[0]), *zip(pulse, ins), (outs[0], sink[0])])
    require(consumed == nodes.keys() and not edges, "extra structure")


OPS = ("add", "sub", "mul", "div", "rem")


def program(rows, initial, array):
    expected = [[name, str(int(i == 2)), str(value)] for i, (name, value) in
                enumerate(zip(("x", "y", "flag"), initial))]
    require(rows["reg"] == expected, "register types and initial values")
    require(rows["column"] == ([["Energy", "Points"]] if array else []), "array contract")
    header, = rows["code"]
    count, cells, start, entry = map(int, header)
    require(0 < count <= 256 and count == len(rows["step"]), "step count")
    steps = {}
    for i, op, nxt, other, fail, mark, *args in rows["step"]:
        i, op, nxt, other = map(int, (i, op, nxt, other))
        require(i == len(steps) and -1 <= nxt < i, "success edge")
        require(int(fail) == -2, "failure exit")
        require(-1 <= other < i if op == 2 else other == 0, "false edge")
        steps[i] = op, nxt, other, mark, tuple(args)
    seen = set()
    for i, value in enumerate(initial):
        op, nxt, _, mark, args = steps[start]
        require(op == 1 and mark == "-" and args == ("0", str(i), f"1:{int(i == 2)}:{value}"),
                "start store")
        seen.add(start)
        start = nxt
    require(start == -1, "start exit")
    return steps, cells, entry, seen


def decode(rows, initial, array):
    """Alpha-rename *defined* cells on each path. An unknown operand, alias,
    invalid failure exit or backwards edge never becomes a model assumption."""
    steps, cells, entry, seen = program(rows, initial, array)
    budget = 1024

    def walk(pc, env):
        nonlocal budget
        if pc == -1:
            return ".stop"
        budget -= 1
        require(budget >= 0, "expanded graph budget")
        seen.add(pc)
        op, nxt, other, mark, args = steps[pc]
        if op == 2:
            require(mark == "-" and args == ("3:1:2",), "branch type")
            return f"(.test {walk(nxt, env.copy())} {walk(other, env.copy())})"
        if op == 0:
            dst, fn, a, b, c = args
            require(c == "0:0:0", "unexpected operand")
            require(0 <= int(dst) < cells and dst not in env, "capture storage")
            if fn == "0" and b == "0:0:0":
                table = {("3:0:0", "-"): "readX", ("3:0:1", "-"): "readY",
                         ("3:0:0", f"1:0:5:0:{dst}:0"): "remember",
                         ("3:0:1", f"1:0:8:0:{dst}:0"): "pendingX",
                         ("3:0:0", f"1:0:8:1:{dst}:0"): "pendingY"}
                require((a, mark) in table, "read or snapshot")
                ins = role = table[a, mark]
            elif fn == "12":
                require(mark == "-" and (a, b) == ("3:1:2", "0:0:0"), "negation type")
                ins = role = "invert"
            else:
                require(1 <= int(fn) <= 5, "arithmetic")
                for src, use in [(a, "readX"), (b, "readY")]:
                    kind, ty, index = src.split(":")
                    require((kind, ty) == ("2", "0") and env.pop(index, None) == use, "operand order")
                if mark == "-":
                    ins, role = f"(Instruction.compute .{OPS[int(fn)-1]})", "result"
                else:
                    require(fn == "4" and mark == f"1:0:8:1:{dst}:0", "staged result")
                    ins, role = "quotient", "pendingY"
            env[dst] = role
        elif op == 1:
            param, dst, src = args
            kind, ty, index = src.split(":")
            require(param == "0" and kind == "2" and mark == "-", "writable place")
            role = env.get(index)
            uses = {("0", "0", "result"): "putX", ("2", "1", "invert"): "putFlag",
                    ("0", "0", "pendingX"): "commitX", ("1", "0", "pendingY"): "commitY",
                    ("1", "0", "remember"): "restore"}
            require((dst, ty, role) in uses, "store type or source")
            ins = uses[dst, ty, role]
            if ins != "restore":
                del env[index]
        elif op == 3:
            kind, col, dst, row = args
            require(array and (kind, col, row, mark) == ("0", "0", "1:0:0", "-"), "read contract")
            for j in [int(dst), int(dst) + 1]:
                require(0 <= j < cells and str(j) not in env, "result storage")
                env[str(j)] = "discarded"
            ins = "probe"
        else:
            require(op == 4 and args == ("0",) and mark == "-", "unsupported instruction")
            ins = "emit"
        token = ins if ins.startswith("(") else "." + ins
        return f"(.next {token} {walk(nxt, env)})"

    graph = walk(entry, {})
    require(seen == steps.keys(), "unreachable steps")
    return graph
