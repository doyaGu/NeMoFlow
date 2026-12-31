"""Convert the canonical output of decompile --objects --lift into standalone NMF."""

import argparse
import json
from collections import defaultdict
from pathlib import Path
import re


PARAMETER = re.compile(r'^object ("[^"]*"|[^ :]+): (ParameterIn|ParameterOut|ParameterLocal|ParameterOperation)\b')
WORD = re.compile(r'("(?:[^"\\]|\\.)*"|[A-Za-z_][A-Za-z0-9_.]*)(?!\s*:)(?![A-Za-z0-9_."])')
BOUND = re.compile(r'^    (storage|script_bindings|object_order|layout|editor|empty_drawings|id_ranges):')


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
        spec = PACKED.sub(r'&\1', m[2])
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


def strip_tables(text):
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
    paths = {key: path for path, key in STORAGE.findall(text)}
    sources = {pin: paths[key] for pin, key in re.findall(
        r'^object (\w+): ParameterIn \{\s+id: \d+;\s+name: bytes"[\da-fA-F]+";\s+'
        r'direct: \{\s*type: guid"[^"]+",\s+source: &(\w+)', text, re.M) if key in paths}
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


def supplied(operand):
    """A compact node's operand as the pin clause it stands for: a constant
    is the pin's value, anything else its live source."""
    constant = re.fullmatch(r'true|false|none|-?\d+(?:\.\d+)?', operand)
    return ('= ' if constant else 'from ') + operand


def retyped(line, kind, actual):
    """Change a slot's declared type, whether it holds a value or names a source."""
    return line.replace(f': {kind} =', f': {actual} =').replace(f': {kind} from ', f': {actual} from ')


def explicit_inputs(body):
    """Give folded node arguments a slot where a local can be referenced.
    These temporary expansions are discarded unless the lane can be rebuilt."""
    lines = []
    for line in body.splitlines():
        head = NODE.match(line)
        if head:
            switch = re.fullmatch(r'"Switch On Parameter"\((&?[\w.]+), \[([0-9, -]+)\]\);', line[head.end():])
            test = re.fullmatch(r'Test\((&?[\w.]+) == (true|false)\);', line[head.end():])
            if switch:
                lines += [head[0] + '"Switch On Parameter" with {', f'        pin Test: int {supplied(switch[1])};']
                for index, value in enumerate(switch[2].split(', '), 1):
                    add = 'add ' if index > 1 else ''
                    lines.append(f'        {add}pin "Pin {index}": int = {value};')
                    if add:
                        lines.append(f'        add out "Out {index}";')
                lines.append('    }')
                continue
            if test:
                lines += [head[0] + 'Test with {', '        pin Test: "Comparison Operator" = "Equal";',
                          f'        pin A: bool {supplied(test[1])};', f'        pin B: bool = {test[2]};', '    }']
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
    # Read the supplier separately from its companion constant. A packed
    # pair contributes exactly one pin to the physical lane.
    constants = {pin: value for pin, value in PACKED.findall(original) if value}
    paths = {key: path for path, key in STORAGE.findall(original)}
    if isinstance(bindings, str):
        bindings = PACKED.sub(r'&\1', bindings)
    settings = bindings if isinstance(bindings, dict) else dict(re.findall(
        r'^            instance: &([\w.]+),\n(?:            layout: none,\n)?'
        r'            settings: \{([^{}]*)\}', bindings, re.M))
    direct = dict(re.findall(
        r'^object (\w+): ParameterIn \{[^{}]*direct: \{[^{}]*source: &(\w+)\}', original, re.M))
    symbols = set(re.findall(r'^object (\w+): ', source, re.M))

    # Cross-graph consumers now name the saved supplier, not its dotted
    # declaration path. Scan the stripped script bodies, excluding strings.
    shared = {paths[m[1]] for m in REFERENCE.finditer(source) if m[1] in paths}

    def recover(script, body):
        lane = re.search(r'locals: \[([^\]]+)\]', settings.get(script, ''))
        if not lane:
            return body
        order = [name.strip('"') for name in re.findall(r'&("[^"]+"|\w+)', lane[1])]
        order = [paths.get(name, name) for name in order]
        named = [key for key in order if key.startswith(script + '.')]
        if named and order[:len(named)] == named and shared.isdisjoint(named):
            return body
        lines = explicit_inputs(body)
        declarations, locations = {}, []
        occupied = set(re.findall(r'\b\w+\b', body)) | symbols

        def capture(pin, kind, value, label):
            key = direct.get(pin, constants.get(pin))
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
                        key = direct.get(pin, constants.get(pin))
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
            slot = re.fullmatch(r'        (?:@\[.*?\] )?(?:add )?(pin|target)(?: [^:]+|\[\d+\]): (\w+|"[^"]+") (=|from) (.+);', line)
            if node and slot:
                index = re.match(r'\[(\d+)\]', line[slot.end(1):])
                if slot[1] == 'target':
                    pin = target[1] if target else None
                elif index:
                    pin = pins[int(index[1])] if int(index[1]) < len(pins) else None
                else:
                    pin = next(pending, None)
                if slot[2].startswith('"') and re.fullmatch(r'-?\d+', slot[4]):
                    # Dynamic enum indices have no standalone named member.
                    continue
                if pin and (slot[4].lstrip('&') in symbols or slot[2] == 'Script' or re.fullmatch(
                        r'true|false|none|-?\d+(?:\.\d+)?(?:ms|s|deg)?|"(?:[^"\\]|\\.)*"|(?:vector[23]|color|message)\(.+\)',
                        slot[4])):
                    words = re.findall(r'[A-Za-z0-9]+', line[slot.end(1):slot.start(2)])
                    suffix = ''.join(word[0].upper() + word[1:] for word in words)
                    label = node + ('Target' if slot[1] == 'target' else suffix)
                    value = capture(pin, slot[2], slot[4], label)
                    # A value moved into a local leaves the pin reading that local.
                    spelled = slot[3] if value == slot[4] else 'from'
                    lines[i] = line[:slot.start(3)] + spelled + ' ' + value + ';'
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
            body = '\n'.join(row[len(indent):] for j in range(start, i + 1) if j not in skip
                             for row in lines[j].split('\n'))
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
        r'^(?:@\[[^\n]*\]\n)*script (\w+) for &(\w+) \{\n.*?^\}', text, re.M | re.S))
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


# A saved reference selects storage by document identity. An authored graph
# reaches that same storage through an export on each upward boundary and
# a dependency on each downward boundary. Never look a parameter up by label.
STORAGE = re.compile(r'\{\s*(?:pin|pout|local|wire): &([\w.]+),\s*parameter: &(\w+)\s*\}')
PACKED = re.compile(r'\{\s*packed: &(\w+)(?:,\s*constant: &(\w+))?\s*\}')
STRING = r'"(?:[^"\\]|\\.)*"'
REFERENCE = re.compile(STRING + r'|//.*|&(\w+)|\b(self)\b')


class Scope:
    def __init__(self, path, parent, index):
        self.path, self.parent, self.index = path, parent, index
        self.names = set()
        self.exports, self.inputs = {}, {}

    def fresh(self, label):
        name, serial = label, 1
        while name in self.names:
            serial += 1
            name = label + str(serial)
        self.names.add(name)
        return name

    def forward(self, bindings, target, name, role, kind):
        if target not in bindings:
            bindings[target] = [self.fresh(name), role, kind]
        elif role == 'inout':
            bindings[target][1] = role
        return bindings[target][0]

    def use(self, owner, name, role, kind):
        if self is owner:
            return name
        if owner and owner.parent and (owner.parent is self or
                                       owner.path.startswith(self.path + '.') or not self.parent):
            # Publish one hop. Further uses of this route share the alias.
            graph = owner.path.split('.')[-1]
            target = graph + '.' + name
            if owner.parent is self:
                return target
            outer = owner.parent
            alias = outer.forward(outer.exports, target, name, role, kind)
            return self.use(outer, alias, role, kind)
        if not self.parent:
            return owner.path + '.' + name if owner else name
        target = self.parent.use(owner, name, role, kind)
        label = 'owner' if role == 'host' else name.lstrip('&')
        return self.forward(self.inputs, target, label, role, kind)

    def render(self, line):
        indent = line[:len(line) - len(line.lstrip())]
        if self.inputs:
            args = [f'{role} {key}' + (f': {kind}' if kind else '') + f' = {target}'
                    for target, (key, role, kind) in self.inputs.items()]
            line = line[:-2] + '(\n' + ''.join(indent + '    ' + a + ',\n' for a in args) + indent + ') {'
        for target, (key, role, kind) in self.exports.items():
            line += f'\n{indent}    export {role} {key}: {kind} = {target};'
        return line


def positions(source, original):
    paths = {key: path for path, key in STORAGE.findall(original)}
    objects = dict(re.findall(r'^object (\w+): (\w+) ', source, re.M))
    lines = source.splitlines()
    scopes, at, slots, exports = {}, {}, {}, {}
    scope = None
    for i, line in enumerate(lines):
        header = re.match(r'^( *)(script|graph) (\w+).* \{$', line)
        if header:
            path = (scope.path + '.' if scope else '') + header[3]
            if scope:
                scope.names.add(header[3])
            scopes[path] = scope = Scope(path, scope, i)
        elif scope and line == '    ' * scope.path.count('.') + '}':
            scope = scope.parent
        elif scope:
            at[i] = scope
            scope.names.update(re.findall(r'\b(?:graph|node|as|in|out|pin|pout|wire|local) (\w+)', line))
            slot = re.search(r'\b(local|pin|pout|wire) (\w+): (' + STRING + r'|\w+)', line)
            alias = re.search(r'\bpout (?:' + STRING + r'|\w+): (' + STRING + r'|\w+).*? as (\w+)', line)
            if slot and len(line) - len(line.lstrip()) == 4 * (scope.path.count('.') + 1):
                slots[scope.path + '.' + slot[2]] = (scope, slot[2], slot[3], i, slot[1])
            if alias:
                slots[scope.path + '.' + alias[2]] = (scope, alias[2], alias[1], i, 'alias')
            # A compact operation declares the alias on its header, with
            # an optional line break before 'as' and a typed result override.
            compact = re.search(r'\) as (\w+)|^ +as (\w+)', line)
            if compact and line.endswith(' with {'):
                name = compact[1] or compact[2]
                for j in range(i + 1, len(lines)):
                    row = lines[j]
                    out = re.match(r' +pout [^:]+: (' + STRING + r'|\w+)', row)
                    if out:
                        slots[scope.path + '.' + name] = (scope, name, out[1], i, 'alias')
                        break
                    if row.strip() == '}':
                        break

    # Native output aliases are owned by the node, without a separate
    # storage declaration. Match them only in that instance's parent.
    if PERSIST.search(original):
        lanes = [(node, m[1]) for node, fields in interfaces(original)[1].items()
                 if (m := re.search(r'pouts: \[([^\]]*)\]', fields))]
    else:
        lanes = re.findall(r'instance: &([\w.]+),\s*(?:layout: none,\s*)?settings: \{[^{}]*?pouts: \[([^\]]*)\]',
                           PACKED.sub(r'&\1', original))
    for node, lane in lanes:
        for key in re.findall(r'&(\w+)', lane):
            path = node.rpartition('.')[0] + '.' + key
            if path in slots and slots[path][-1] == 'alias':
                paths.setdefault(key, path)

    for scope in scopes.values():
        scope.names.update(name for name in scopes if '.' not in name)
    for i, scope in at.items():
        line = lines[i]

        def reference(m):
            key = m[1]
            if m[2] and re.search(r'=\s*$', line[:m.start()]):
                return scope.use(None, 'self', 'host', 'BeObject')
            if not key:
                return m[0]
            if key in paths:
                owner, name, kind, index, lane = slots[paths[key]]
                write = bool(re.search(r'\bwrites\s*(?:\[[^\]]*)?$', line[:m.start()]))
                if owner != scope and lane == 'local':
                    exports[index] = write or exports.get(index, False)
                return scope.use(owner, name, 'inout' if write else 'read', kind)
            if key in scopes:
                return scope.use(None, '&' + key, 'script', '')
            if key in objects:
                return scope.use(None, '&' + key, 'object', objects[key])
            return m[0]

        lines[i] = REFERENCE.sub(reference, line)
    for i, write in exports.items():
        lines[i] = lines[i].replace('local ', 'export inout local ' if write else 'export local ', 1)
    for scope in scopes.values():
        lines[scope.index] = scope.render(lines[scope.index])
    return '\n'.join(lines) + '\n'


def unbound(text):
    return positions(strip_tables(text), text)


# Canonical pulse endpoints may select a repeated or quoted port. A chain
# contributes its first target to the fork. Interior nodes have one successor.
END = r'\w+(?:\.(?:in|out)\[(?:\d+|"(?:[^"\\]|\\.)*")\])?'
IMMEDIATE = re.compile(rf'({END}) -> ({END})(?: -> {END})*(?: loops)?(?: as \w+)?;')


def standalone(text):
    """Read semantic names and data sources before discarding native bindings."""
    if not re.search(r'^script ', text, re.M):
        return text
    _, marker, bindings = text.partition('\n    script_bindings: [')
    if not (marker or PERSIST.search(text)) or not re.search(r'^script \w+ for &\w+ \{', text, re.M):
        raise ValueError('expected a canonical lifted document with script bindings')
    # These fields are adjacent in the canonical writer. A visit count
    # cannot encode a partially elapsed or negative native period.
    records = [bindings] if marker else (m[2] for m in PERSIST.finditer(text))
    for record in records:
        for current, initial in re.findall(r'\bcurrent_delay: (-?\d+),\s+initial_delay: (-?\d+)', record):
            if int(current) != int(initial) or int(initial) < 0:
                raise ValueError('saved countdown needs the exact edge binding')
    names = {path: literal for literal, path in re.findall(
        r'^            name: ("(?:[^"\\]|\\.)*"),\n            instance: &([\w.]+),', bindings, re.M)}
    ranks = bindings
    if not marker:
        names, bindings, ranks = interfaces(text)
    if isinstance(bindings, str):
        bindings = PACKED.sub(r'&\1', bindings)
    missing = unnamed_inputs(text, bindings)
    entities = set(re.findall(r'^object (\w+): Entity2D \{', text, re.M))
    lines = strip_tables(text).split('\n')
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
        target = re.fullmatch(r'target [^:]+: (\w+) (?:=|from) (&?[\w.]+);', s)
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
        # A lift lists immediate edges in physical submission order.
        link = IMMEDIATE.fullmatch(s)
        if link:
            forks[scope, link[1]].append((i, link[2]))
        slot = re.fullmatch(r'(pin|pout|local) (\w+): (\w+) (?:=|from) (&?[\w.]+);', s)
        if slot:
            slots[scope + '.' + slot[2]] = (i, scope, slot[1], slot[3], slot[4])

    # A physical fork may be interleaved with other sources. Never move
    # path or turn a delayed edge into immediate work.
    for (_, source), members in forks.items():
        if len(members) > 1:
            i = members[-1][0]
            prefix = lines[i][:len(lines[i]) - len(lines[i].lstrip())]
            destinations = [target for _, target in members]
            if len(set(destinations)) != len(destinations):
                raise ValueError(f'{source}: repeated activation target needs the exact edge binding')
            order = ' < '.join(destinations)
            lines[i] += f'\n{prefix}activation {source}: {order};'

    storage = {key: path for path, key in STORAGE.findall(text)}

    def lookup(scope, ref):
        if ref.startswith('&'):
            return storage.get(ref[1:], ref[1:])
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
            lines[i] = retyped(lines[i], kind, actual)
        if (kind == actual == 'CKSound' and origin == 'local' and value == 'none'
                and (path, 'CKWaveSound') in targets):
            for k in (i, j):
                lines[k] = retyped(lines[k], 'CKSound', 'CKWaveSound')

    for path, entries in missing.items():
        start = nodes[path]
        scope = path.rpartition('.')[0]
        for index, source in entries:
            _, _, lane, kind, _ = slots[source]
            if lane != 'local' or source.rpartition('.')[0] != scope:
                raise ValueError(f'cannot recover {path}.pin[{index}] from {source}')
            name = source.rpartition('.')[2]
            lines[start] += '\n' + ' ' * (4 * len(path.split('.'))) + f'pin[{index}]: {kind} from {name};'
    ordered = order_scripts(shared_storage('\n'.join(lines), text, bindings), ranks)
    return positions(ordered, text)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('-o', '--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.write_text(standalone(args.source.read_text(encoding='utf-8')), encoding='utf-8')
