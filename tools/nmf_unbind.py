"""Convert the canonical output of decompile --objects --lift into standalone NMF."""

import argparse
import json
from collections import defaultdict
from pathlib import Path
import re


PARAMETER = re.compile(r'^object ("[^"]*"|[^ :]+): (ParameterIn|ParameterOut|ParameterLocal|ParameterOperation)\b')
WORD = re.compile(r'("(?:[^"\\]|\\.)*"|[A-Za-z_][A-Za-z0-9_.]*)(?!\s*:)(?![A-Za-z0-9_."])')
BOUND = re.compile(r'^    (script_bindings|object_order|layout|editor|empty_drawings|id_ranges):')


# Canonical persist attributes occupy their own lines. A nested field
# closes at a deeper indentation than its declaration.
PERSIST = re.compile(r'^( *)@\[persist: (\{(?:[^\n]*|\n.*?^\1)\})\]\n', re.M | re.S)


def interfaces(text):
    """Return declaration paths, saved names, slots and file positions."""
    ranges = re.search(r'^    id_ranges: (\[.*?\]);', text, re.M | re.S)
    spans = json.loads(ranges[1]) if ranges else [1]
    if isinstance(spans[0], int):
        last = int(re.search(r'^    max_id: (\d+);', text, re.M)[1])
        starts = sorted(spans)
        ends = dict(zip(starts, [i - 1 for i in starts[1:]] + [last]))
        spans = [(i, ends[i]) for i in spans]
    runs, start = [], 0
    for first, last in spans:
        runs.append((first, last, start))
        start += last - first + 1
    stack, names, slots, ranks = [], {}, {}, {}
    for m in PERSIST.finditer(text):
        header = re.compile(r'(?: *@\[behavior_state: .*\]\n)* *(script|graph|node) (\w+)').match(text, m.end())
        if not header:
            raise ValueError('expected declaration after persist')
        depth = len(m[1]) // 4
        stack[depth:] = [header[2]]
        path = '.'.join(stack)
        spec = m[2]
        head = re.match(r'\{\s*id: (\d+)(?:,\s*name: ("(?:[^"\\]|\\.)*"))?', spec)
        if not head:
            raise ValueError(f'{path}: missing file ID')
        if head[2]:
            names[path] = head[2]
        lane = re.search(r'\bslots: \{([^{}]*)\}', spec)
        if lane:
            slots[path] = lane[1]
        if header[1] == 'script':
            file_id = int(head[1])
            ranks[path] = next(offset + file_id - lo for lo, hi, offset in runs if lo <= file_id <= hi)
    return names, slots, ranks


def roots(text):
    """Top-level declarations, each as its lines."""
    out, current = [], []
    for line in text.split('\n'):
        if line and not line[0].isspace() and not line.startswith('}') and current:
            out.append(current)
            current = []
        current.append(line)
    if current:
        out.append(current)
    return out


def unbound(text):
    """The source without its bindings and the records only they use."""
    declared = roots(PERSIST.sub("", text))

    def parameter(r):
        m = PARAMETER.match(r[0])
        return m.group(1).strip('"') if m else None

    def names(r):
        return {w.strip('"') for w in WORD.findall('\n'.join(r[1:]))}

    parameters = {parameter(r): r for r in declared if parameter(r)}
    keep, todo = set(), []
    for r in declared:
        if not parameter(r) and not r[0].startswith(('script', 'document')):
            todo += [w for w in names(r) if w in parameters]
    while todo:
        w = todo.pop()
        if w not in keep:
            keep.add(w)
            todo += [x for x in names(parameters[w]) if x in parameters]
    out = []
    for r in declared:
        n = parameter(r)
        if n and n not in keep:
            continue
        if r[0].startswith('document'):
            kept, skip = [], False
            for line in r:
                if re.match(r'^    [a-z_]+:', line):
                    skip = bool(BOUND.match(line))
                if not skip or line == '}':
                    kept.append(line)
            r = kept
        out += r
    return '\n'.join(out)


def unnamed_inputs(text, bindings):
    """An undecodable input label may have hidden a direct graph-local source.
    Recover its ordinal from the prototype lane, never from file IDs."""
    sources = dict(re.findall(
        r'^object (\w+): ParameterIn \{\n    id: \d+;\n    name: bytes"[\da-fA-F]+";\n'
        r'    direct: \{\s+type: guid"[^"]+",\s+source: &"([\w.]+)"', text, re.M))
    missing = defaultdict(list)
    if sources:
        lanes = ((key, lane[1]) for key, body in bindings.items()
                 if (lane := re.search(r"pins: \[([^\]]*)\]", body))) if isinstance(bindings, dict) else re.findall(
                r'^            instance: &([\w.]+),\n(?:            layout: none,\n)?'
                r'            settings: \{\s+pins: \[([^\]]*)\]', bindings, re.M)
        for owner, pins in lanes:
            for i, ref in enumerate(re.findall(r'&("[^"]+"|\w+)', pins)):
                if ref in sources:
                    missing[owner].append((i, sources[ref]))
    return missing


NODE = re.compile(r'    (?:@\[.*?\] )?node (\w+): ')


def explicit_inputs(body):
    """Give folded node arguments a slot where a local can be referenced.
    These temporary expansions are discarded unless the lane can be rebuilt."""
    lines = []
    for line in body.splitlines():
        head = NODE.match(line)
        if head:
            switch = re.fullmatch(r'"Switch On Parameter"\(([\w.]+), \[([0-9, -]+)\]\);', line[head.end():])
            test = re.fullmatch(r'Test\(([\w.]+) == (true|false)\);', line[head.end():])
            if switch:
                lines += [head[0] + '"Switch On Parameter" with {', f'        pin Test: int = {switch[1]};']
                for index, value in enumerate(switch[2].split(', '), 1):
                    add = 'add ' if index > 1 else ''
                    lines.append(f'        {add}pin "Pin {index}": int = {value};')
                    if add:
                        lines.append(f'        add out "Out {index}";')
                lines.append('    }')
                continue
            if test:
                lines += [head[0] + 'Test with {', '        pin Test: "Comparison Operator" = "Equal";',
                          f'        pin A: bool = {test[1]};', f'        pin B: bool = {test[2]};', '    }']
                continue
            inline = re.fullmatch(r'(.+? with \{) (.+;) \}', line)
            if inline:
                # A short body may also contain a specialized output or
                # "without target". Never split at a quoted semicolon.
                items = re.findall(r'(?:[^";]|"(?:[^"\\]|\\.)*")+;', inline[2])
                if ''.join(items) == inline[2]:
                    lines.append(inline[1])
                    lines.extend('        ' + item.strip() for item in items)
                    lines.append('    }')
                    continue
        lines.append(line)
    return lines


def shared_storage(source, original, bindings):
    """Recover shared storage and the release order of graph locals.
    Inlining a local creates a different cell at the consumer. In a copied
    or released graph even the lifetime of an unmodified cell matters.
    A released graph returns its local registrations in lane order. When
    inline constants are interleaved with named storage, restore that
    sequence with ordinary declarations, including structured defaults.
    Only expand a complete lane with unique names."""
    settings = bindings if isinstance(bindings, dict) else dict(re.findall(
        r'^            instance: &([\w.]+),\n(?:            layout: none,\n)?'
        r'            settings: \{([^{}]*)\}', bindings, re.M))
    direct = dict(re.findall(
        r'^object (\w+): ParameterIn \{[^{}]*direct: \{[^{}]*source: &(\w+)\}', original, re.M))
    symbols = set(re.findall(r'^object (\w+): ', source, re.M))

    def recover(script, body):
        lane = re.search(r'locals: \[([^\]]+)\]', settings.get(script, ''))
        if not lane:
            return body
        order = [name.strip('"') for name in re.findall(r'&("[^"]+"|\w+)', lane[1])]
        named = [key for key in order if key.startswith(script + '.')]
        if named and order[:len(named)] == named and not any(
                '.'.join(key.split('.')[-2:]) in source for key in named):
            return body
        lines = explicit_inputs(body)
        declarations, locations = {}, []
        occupied = set(re.findall(r'\b\w+\b', body)) | symbols

        def capture(pin, kind, value, label):
            key = direct.get(pin, pin + '#value')
            if key not in order or key in declarations:
                return value
            name = label
            serial = 1
            while name in occupied:
                serial += 1
                name = label + str(serial)
            occupied.add(name)
            declarations[key] = f'    local {name}: {kind} = {value};'
            return name

        node = None
        insert = None
        implicit = []
        for i, line in enumerate(lines):
            local = re.match(r'    local (\w+): ', line)
            if local:
                end = i
                if line.endswith(' = {'):
                    while end < len(lines) and lines[end] != '    };':
                        end += 1
                if end == len(lines) or not lines[end].endswith(';'):
                    return body
                declarations[script + '.' + local[1]] = '\n'.join(lines[i:end + 1])
                locations.extend(range(i, end + 1))
            head = NODE.match(line)
            if insert is None and (head or line.startswith('    graph ')):
                insert = i
                while insert and lines[insert - 1].startswith('    @['):
                    insert -= 1
            if head:
                node = head[1]
                info = settings.get(script + '.' + node, '')
                inputs = re.search(r'pins: \[([^\]]+)\]', info)
                pins = re.findall(r'&(\w+)', inputs[1]) if inputs else []
                indexed = set()
                if line.endswith(' with {'):
                    for j in range(i + 1, len(lines)):
                        if lines[j] == '    }':
                            break
                        index = re.match(r'        (?:@\[.*?\] )?pin\[(\d+)\]', lines[j])
                        if index:
                            indexed.add(int(index[1]))
                pending = (p for j, p in enumerate(pins) if j not in indexed)
                target = re.search(r'target: &(\w+)', info)
                if ': Test(' in line:
                    # A compact test constructs its predicate and literal operands.
                    for pin in pins:
                        key = direct.get(pin, pin + '#value')
                        if key in order:
                            implicit.append(key)
                # String operands of compact unary calls and binary addition.
                operand = re.search(r': Op\((?:O\.(?:"[^"]+"|\w+)\(|\w+ \+ )?("(?:[^"\\]|\\.)*")', line)
                if operand and pins:
                    index = int(' + ' in line[:operand.start(1)])
                    if index < len(pins):
                        value = capture(pins[index], 'string', operand[1], node + 'Text')
                        lines[i] = line[:operand.start(1)] + value + line[operand.end(1):]
            if line == '    }':
                node = None
            slot = re.fullmatch(r'        (?:@\[.*?\] )?(?:add )?(pin|target)(?: [^:]+|\[\d+\]): (\w+|"[^"]+") = (.+);', line)
            if node and slot:
                index = re.match(r'\[(\d+)\]', line[slot.end(1):])
                if slot[1] == 'target':
                    pin = target[1] if target else None
                elif index:
                    pin = pins[int(index[1])] if int(index[1]) < len(pins) else None
                else:
                    pin = next(pending, None)
                if slot[2].startswith('"') and re.fullmatch(r'-?\d+', slot[3]):
                    # Dynamic enum indices have no standalone named member.
                    continue
                if pin and (slot[3] in symbols or slot[2] == 'Script' or re.fullmatch(
                        r'true|false|none|-?\d+(?:\.\d+)?(?:ms|s|deg)?|"(?:[^"\\]|\\.)*"|(?:vector[23]|color|message)\(.+\)',
                        slot[3])):
                    words = re.findall(r'[A-Za-z0-9]+', line[slot.end(1):slot.start(2)])
                    suffix = ''.join(word[0].upper() + word[1:] for word in words)
                    label = node + ('Target' if slot[1] == 'target' else suffix)
                    value = capture(pin, slot[2], slot[3], label)
                    lines[i] = line[:slot.start(3)] + value + ';'
        if implicit and order[-len(implicit):] == implicit:
            order = order[:-len(implicit)]
        if set(order) != declarations.keys() or len(order) != len(declarations):
            return body
        if locations:
            insert = locations[0]
            if locations != list(range(insert, insert + len(locations))):
                return body
        elif insert is None or list(declarations) == order:
            return body
        restored = [declarations[key] for key in order]
        if not locations:
            restored.append('')
        lines[insert:insert + len(locations)] = restored
        return '\n'.join(lines)

    # Visit nested graphs first. Keep each successful replacement in the
    # same source scope as its writable locals.
    lines, stack = source.split('\n'), []
    skip = set()
    for i, line in enumerate(lines):
        header = re.match(r'^( *)(?:script|graph) (\w+)\b', line)
        if header:
            path = (stack[-1][0] + '.' if stack else '') + header[2]
            stack.append((path, header[1], i))
        elif stack and line == stack[-1][1] + '}':
            path, indent, start = stack.pop()
            body = '\n'.join(lines[j][len(indent):] for j in range(start, i + 1) if j not in skip)
            changed = recover(path, body)
            if changed != body:
                lines[start] = '\n'.join(indent + row if row else '' for row in changed.split('\n'))
                skip.update(range(start + 1, i + 1))
    return '\n'.join(line for i, line in enumerate(lines) if i not in skip)


def order_scripts(text, bindings):
    """Express cross-owner registration order through script declarations.
    Scripts attached to the same owner must retain their own list order.
    Object parenting does not imply any order between their scripts."""
    scripts = list(re.finditer(
        r'^(?:@\[[^\n]*\]\n)*script (\w+) for (\w+) \{\n.*?^\}', text, re.M | re.S))
    if len(scripts) < 2:
        return text
    ranks = bindings if isinstance(bindings, dict) else {name: int(index) for index, name in re.findall(
        r'^            index: (\d+),\n(?:            (?:id|name): .*,\n)*            instance: &(\w+),',
        bindings, re.M)}
    if any(s[1] not in ranks for s in scripts):
        return text
    by_owner = defaultdict(list)
    for script in reversed(scripts):
        by_owner[script[2]].append(script)
    out, start = [], 0
    for before, position in zip(scripts, sorted(scripts, key=lambda s: ranks[s[1]])):
        after = by_owner[position[2]].pop()
        out += [text[start:before.start()], after[0]]
        start = before.end()
    return ''.join(out) + text[start:]


def standalone(text):
    """Read semantic names and data sources before discarding native bindings."""
    if not re.search(r'^script ', text, re.M):
        return text
    _, marker, bindings = text.partition('\n    script_bindings: [')
    if not (marker or PERSIST.search(text)) or not re.search(r'^script \w+ for \w+ \{', text, re.M):
        raise ValueError('expected a canonical lifted document with script bindings')
    names = {path: literal for literal, path in re.findall(
        r'^            name: ("(?:[^"\\]|\\.)*"),\n            instance: &([\w.]+),', bindings, re.M)}
    ranks = bindings
    if not marker:
        names, bindings, ranks = interfaces(text)
    missing = unnamed_inputs(text, bindings)
    entities = set(re.findall(r'^object (\w+): Entity2D \{', text, re.M))
    lines = unbound(text).split('\n')
    scopes, slots, nodes = {}, {}, {}
    targets = set()
    forks = defaultdict(list)
    for i, line in enumerate(lines):
        indent = len(line) - len(line.lstrip())
        s = line.strip()
        if s.startswith('script '):
            name = s.split()[1]
            scopes = {4: name}
            if name in names and names[name] not in ('""', f'"{name}"'):
                lines[i] = f'@[name: {names[name]}]\n{line}'
            continue
        if s == '}':
            scopes.pop(indent + 4, None)
        target = re.fullmatch(r'target [^:]+: (\w+) = ([\w.]+);', s)
        if target and indent - 4 in scopes:
            targets.add((scopes[indent - 4], target[2], target[1]))
        if not s or indent not in scopes:
            continue
        scope = scopes[indent]
        if s.startswith('graph '):
            scopes[indent + 4] = scope + '.' + s.split()[1]
        node = re.match(r'node (\w+): ("[^"]+"|\w+)', s)
        if node:
            path = scope + '.' + node[1]
            nodes[path] = i
            # Emitter seeds depend on the public block name as well as the script.
            proto = node[2].strip('"')
            if 'particle' in proto.lower() and 'system' in proto.lower():
                public = names.get(path, f'"{proto}"')
                lines[i] = ' ' * indent + f'@[name: {public}] ' + s
        link = re.match(r'link (.+?) -> ', s)
        if link and ' = ' not in link[1] and 'current_delay:' not in s:
            forks[scope, link[1]].append(i)
        slot = re.fullmatch(r'(pin|pout|local) (\w+): (\w+) = ([\w.]+);', s)
        if slot:
            slots[scope + '.' + slot[2]] = (i, scope, slot[1], slot[3], slot[4])

    # A physical fork may be interleaved with other sources. Never move
    # a link or turn a delayed edge into immediate work.
    for indices in forks.values():
        if len(indices) > 1:
            for i in indices:
                lines[i] = lines[i].replace('link ', 'dispatch ' if i == indices[-1] else 'enqueue ', 1)

    def lookup(scope, ref):
        while scope:
            key = scope + '.' + ref
            if key in slots:
                return key
            scope = scope.rpartition('.')[0]
        return ref

    # Use exact source types at graph boundaries. Leave incompatible or
    # unresolved cases to the normal prototype and assignment checks.
    targets = {(lookup(scope, ref), kind) for scope, ref, kind in targets}
    narrowed = {path for path, kind in targets if kind == 'CK2dEntity'}
    narrowed.update(lookup(scope, ref) for _, scope, lane, kind, ref in slots.values()
                    if lane == 'pin' and kind == 'CK2dEntity')
    for path, (i, scope, lane, kind, ref) in slots.items():
        source = lookup(scope, ref)
        if lane == 'local' and kind == 'CKBeObject' and source in entities and path in narrowed:
            lines[i] = lines[i].replace(': CKBeObject =', ': CK2dEntity =')
        if lane != 'pin' or source not in slots:
            continue
        j, _, origin, actual, value = slots[source]
        if (kind, actual) in [('CK3dObject', 'CK3dEntity'), ('Time', 'float')]:
            lines[i] = lines[i].replace(f': {kind} =', f': {actual} =')
        if (kind == actual == 'CKSound' and origin == 'local' and value == 'none'
                and (path, 'CKWaveSound') in targets):
            for k in (i, j):
                lines[k] = lines[k].replace(': CKSound =', ': CKWaveSound =')

    for path, entries in missing.items():
        start = nodes[path]
        scope = path.rpartition('.')[0]
        for index, source in entries:
            _, _, lane, kind, _ = slots[source]
            if lane != 'local' or source.rpartition('.')[0] != scope:
                raise ValueError(f'cannot recover {path}.pin[{index}] from {source}')
            name = source.rpartition('.')[2]
            lines[start] += '\n' + ' ' * (4 * len(path.split('.'))) + f'pin[{index}]: {kind} = {name};'
    return order_scripts(shared_storage('\n'.join(lines), text, bindings), ranks)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('-o', '--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.write_text(standalone(args.source.read_text(encoding='utf-8')), encoding='utf-8')
