"""Behavior graphs of a `decompile --objects` document in a form that leaves out
what does not change how they run: names, file IDs, record order and editor
data. Two documents whose forms agree run their scripts alike.

A script is placed by its owner and its place in the owner's script list, a
child by its place in the order loading the file runs it (CK's sort by
priority), and a slot by its lane and index. A free local is described by its
value and the outputs that write it; an operation by its function and inputs.
Check the complete physical link sequence, including delayed links, and
keep the per-source immediate order for diagnostics. Values no load reads are left out: a
string's bytes after its end, a raw buffer's and a pointer's.
"""

import collections
import re

GRAPH = {'Behavior', 'BehaviorIO', 'BehaviorLink', 'ParameterIn', 'ParameterOut',
         'ParameterLocal', 'ParameterOperation'}
NONE_TYPE = 'guid"1cb10760-419f50c5"'
VOID_BUFFER = 'guid"4d082c90-0c8339a2"'
POINTER = 'guid"50766059-159d4bde"'

TOKEN = re.compile(r'''
    (?P<ws>\s+|//[^\n]*)
  | (?P<str>(?:guid|bytes)?"(?:[^"\\]|\\.)*")
  | (?P<num>-?(?:0x[0-9A-Fa-f]+|\d+(?:\.\d*)?(?:[eE][-+]?\d+)?)(?:[a-z]+)?)
  | (?P<id>[A-Za-z_][A-Za-z0-9_.#]*)
  | (?P<p>[{}\[\]():;,&@=<>-])
''', re.X)


class Ref:
    __slots__ = ('name',)

    def __init__(self, name):
        self.name = name


class Lit:
    """A literal kept as its text: numbers, words, guids and bytes."""
    __slots__ = ('text',)

    def __init__(self, text):
        self.text = text

    def __str__(self):
        return self.text


ESCAPES = {'n': '\n', 't': '\t', 'r': '\r', '0': '\0', '\n': ''}


def unquote(text):
    """A string literal's text: escapes decoded, a line continuation dropped."""
    return re.sub(r'\\(u[0-9a-fA-F]{4}|[\s\S])',
                  lambda m: chr(int(m.group(1)[1:], 16)) if len(m.group(1)) == 5
                  else ESCAPES.get(m.group(1), m.group(1)),
                  text[text.index('"') + 1:-1])


class Reader:
    def __init__(self, text):
        self.tokens = []
        end = 0
        for m in TOKEN.finditer(text):
            if m.start() != end:
                raise ValueError(f'unexpected text at offset {end}')
            end = m.end()
            if m.lastgroup != 'ws':
                self.tokens.append((m.lastgroup, m.group()))
        if end != len(text):
            raise ValueError(f'unexpected text at offset {end}')
        self.i = 0

    def peek(self, k=0):
        i = self.i + k
        return self.tokens[i] if i < len(self.tokens) else (None, None)

    def take(self):
        token = self.peek()
        self.i += 1
        return token

    def expect(self, text):
        if self.take()[1] != text:
            raise ValueError(f'expected {text!r} at token {self.i}')

    def name(self):
        kind, text = self.take()
        return unquote(text) if kind == 'str' else text

    def items(self, close):
        out = []
        while self.peek()[1] != close:
            out.append(self.value())
            if self.peek()[1] == ',':
                self.take()
        self.take()
        return out

    def value(self):
        kind, text = self.peek()
        if text == '{':
            self.take()
            out = {}
            while self.peek()[1] != '}':
                key = self.name()
                self.expect(':')
                out[key] = self.value()
                if self.peek()[1] in (',', ';'):
                    self.take()
            self.take()
            return out
        if text == '[':
            self.take()
            return self.items(']')
        if text == '&':
            self.take()
            return Ref(self.name())
        if text == '-' and self.peek(1)[0] == 'num':
            self.take()
            return Lit('-' + self.take()[1])
        self.take()
        if kind == 'id' and self.peek()[1] == '(':
            self.take()
            return (text, tuple(self.items(')')))
        if kind == 'str' and text.startswith('"'):
            return unquote(text)
        return Lit(text)


def read(text):
    """The document's fields and its objects, by name, as (class, fields)."""
    r, document, objects = Reader(text), {}, {}
    while r.peek()[0] is not None:
        word = r.take()[1]
        if word == 'document':
            document = r.value()
        elif word == 'object':
            name = r.name()
            r.expect(':')
            cls = r.name()
            objects[name] = (cls, r.value())
        else:
            raise ValueError(f'unexpected {word!r} at token {r.i}')
    return document, objects


def number(v, default=0):
    if not isinstance(v, Lit):
        return default
    try:
        return int(v.text, 0)
    except ValueError:
        try:
            return int(float(v.text))
        except ValueError:
            return default


def ck_sort(items, key):
    """XArray::Sort as CKBehavior::SortSubs calls it: highest key first, in
    the Windows CRT's quicksort, which moves equal keys."""
    a = list(items)

    def after(i, j):
        x, y = key(a[i]), key(a[j])
        return (x < y) - (x > y)

    def swap(i, j):
        a[i], a[j] = a[j], a[i]

    def sort(lo, hi):
        while hi - lo >= 8:
            mid = lo + (hi - lo + 1) // 2
            if after(lo, mid) > 0:
                swap(lo, mid)
            if after(lo, hi) > 0:
                swap(lo, hi)
            if after(mid, hi) > 0:
                swap(mid, hi)
            left, right = lo, hi
            while True:
                left += 1
                while left <= hi and (left == mid or after(left, mid) <= 0):
                    left += 1
                right -= 1
                while right > mid and after(right, mid) > 0:
                    right -= 1
                if right < left:
                    break
                swap(left, right)
                if mid == right:
                    mid = left
            while right > lo and (right == mid or after(right, mid) == 0):
                right -= 1
            if left > hi or right - lo >= hi - left:
                if left < hi:
                    sort(left, hi)
                hi = right
            else:
                if lo < right:
                    sort(lo, right)
                lo = left
        while hi > lo:
            last = lo
            for i in range(lo + 1, hi + 1):
                if after(i, last) > 0:
                    last = i
            if last != hi:
                swap(last, hi)
            hi -= 1

    if len(a) > 1:
        sort(0, len(a) - 1)
    return a


class Graphs:
    def __init__(self, text):
        self.document, self.objects = read(text)
        self.path, self.owner, self.memo, self.busy = {}, {}, {}, set()
        self.scripts, self.writers, self.results = [], collections.defaultdict(set), {}
        for name, (cls, f) in self.objects.items():
            if cls in GRAPH:
                continue
            for i, s in enumerate(f.get('scripts') or []):
                if isinstance(s, Ref):
                    where = f'{cls}:{f.get("name", name)}#{i}'
                    self.scripts.append((where, s.name))
                    self.place_behavior(s.name, where)
        for name, (cls, f) in self.objects.items():
            if cls == 'ParameterOut':
                for d in f.get('destinations') or []:
                    if isinstance(d, Ref):
                        self.writers[d.name].add(self.ref(Ref(name)))
            elif cls == 'ParameterOperation':
                result = f.get('operation', {}).get('result')
                if isinstance(result, Ref):
                    self.results[result.name] = name

    def fields(self, name):
        return self.objects[name][1]

    def body(self, name):
        return self.fields(name).get('behavior', {})

    def is_behavior(self, name):
        return name in self.objects and self.objects[name][0] == 'Behavior'

    def place_behavior(self, name, where):
        if name in self.path or not self.is_behavior(name):
            return
        self.path[name] = where
        b = self.body(name)
        for lane in ('inputs', 'outputs', 'pins', 'pouts', 'locals', 'operations'):
            for i, r in enumerate(b.get(lane) or []):
                if isinstance(r, Ref):
                    self.owner.setdefault(r.name, (name, lane, i))
        if isinstance(b.get('target'), Ref):
            self.owner.setdefault(b['target'].name, (name, 'target', 0))
        nodes = [r.name for r in b.get('nodes') or [] if isinstance(r, Ref)]
        priority = lambda c: number(self.body(c).get('priority')) if self.is_behavior(c) else 0
        for i, c in enumerate(ck_sort(nodes, priority)):
            self.place_behavior(c, f'{where}/{i}')

    def place(self, name):
        """Where a behavior or one of its slots sits; None for a graph's own
        local, which has no place of its own."""
        if name in self.path:
            return self.path[name]
        if name not in self.owner:
            return None
        b, lane, i = self.owner[name]
        if lane == 'operations' or (lane == 'locals' and not self.body(b).get('prototype')):
            return None
        return f'{self.path[b]}.{lane}[{i}]'

    def ref(self, v):
        if not isinstance(v, Ref):
            return self.value(v)
        name = v.name
        if name not in self.objects:
            return 'missing'
        cls, f = self.objects[name]
        if cls == 'ParameterOut' and name in self.results:
            return self.operation(self.results[name])
        where = self.place(name)
        if where is not None:
            return where
        if cls == 'ParameterLocal':
            return 'local(' + self.local(name) + ')'
        if cls in GRAPH:
            return f'{cls}?'
        return f'{cls}:{f.get("name", name)}'

    def guarded(self, key, make):
        if key in self.memo:
            return self.memo[key]
        if key in self.busy:
            return 'cycle'
        self.busy.add(key)
        out = make()
        self.busy.discard(key)
        self.memo[key] = out
        return out

    def operation(self, name):
        def make():
            o = self.fields(name).get('operation', {})
            args = [self.pin(o[k].name) if isinstance(o.get(k), Ref) else 'none'
                    for k in ('left', 'right')]
            return f'op({o.get("guid")},{o.get("arity")},{",".join(args)})'
        return self.guarded(('operation', name), make)

    def pin(self, name):
        """An input: its type, how it reads, whether it is off, its source."""
        f = self.fields(name)
        kind = 'shared' if 'shared' in f else 'direct'
        link = f.get(kind) or {}
        off = 'off' if str(f.get('disabled', '')) == 'true' else 'on'
        return f'in({link.get("type")},{kind},{off},{self.ref(link.get("source"))})'

    def managed(self, guid, index):
        """A manager's value, by its name in the file's manager data."""
        for m in self.document.get('managers') or []:
            if isinstance(m, dict) and str(m.get('guid')) == str(guid):
                for table in ('attributes', 'categories'):
                    rows = m.get(table) or []
                    i = number(index, -1)
                    if 0 <= i < len(rows) and isinstance(rows[i], dict):
                        return f'{table}:{rows[i].get("name")}'
        return f'index {index}'

    def parameter(self, p):
        if not isinstance(p, dict):
            return self.value(p)
        p = dict(p)
        # Bytes after a string's end, and a raw buffer's bytes, which hold
        # addresses from the session that saved them, are never read.
        p.pop('padding', None)
        if isinstance(p.get('value'), str):
            p['value'] = p['value'].split('\0')[0]
        if str(p.get('type')) == VOID_BUFFER:
            p.pop('data', None)
        # Nor is a pointer's: a block sets it when it runs (libnmo's object
        # diff leaves pointers out too).
        if str(p.get('type')) == POINTER:
            for k in ('value', 'state', 'data'):
                p.pop(k, None)
        if 'manager' in p and 'index' in p:
            p['index'] = Lit(self.managed(p['manager'], p.pop('index')))
        return '{' + ','.join(f'{k}:{self.ref(v) if k == "reference" else self.value(v)}'
                              for k, v in sorted(p.items())) + '}'

    def local(self, name):
        """A local's value, and the outputs that write it. Whether an editor
        shows it as a setting changes nothing."""
        def make():
            f = self.fields(name)
            writers = sorted(str(w) for w in self.writers.get(name, ()))
            own = ',self' if str(f.get('self', '')) == 'true' else ''
            return f'{self.parameter(f.get("parameter"))}{own},writers={writers}'
        return self.guarded(('local', name), make)

    def value(self, v):
        if isinstance(v, dict):
            return '{' + ','.join(f'{k}:{self.value(x)}' for k, x in sorted(v.items())) + '}'
        if isinstance(v, list):
            return '[' + ','.join(self.value(x) for x in v) + ']'
        if isinstance(v, Ref):
            return self.ref(v)
        if isinstance(v, tuple):
            return f'{v[0]}(' + ','.join(self.value(x) for x in v[1]) + ')'
        if isinstance(v, str):
            return repr(v)
        return str(v)

    def facts(self):
        """Every fact as (place, field, value)."""
        out = []
        for name, where in self.path.items():
            f = self.fields(name)
            b = f.get('behavior', {})
            for k in ('flags', 'prototype', 'version', 'compatible_class', 'priority'):
                out.append((where, k, str(b.get(k, ''))))
            out.append((where, 'activity', str(f.get('activity', ''))))
            for lane in ('inputs', 'outputs', 'pins', 'pouts'):
                refs = b.get(lane) or []
                out.append((where, lane, str(len(refs))))
                for i, r in enumerate(refs):
                    at = f'{where}.{lane}[{i}]'
                    if lane in ('inputs', 'outputs'):
                        out.append((at, 'flags', str(self.fields(r.name).get('flags'))))
                    elif lane == 'pins':
                        out.append((at, 'input', self.pin(r.name)))
                    else:
                        p = self.fields(r.name)
                        out.append((at, 'value', self.parameter(p.get('parameter'))))
                        dest = [self.ref(d) for d in p.get('destinations') or []]
                        out.append((at, 'destinations', str(dest)))
            if isinstance(b.get('target'), Ref):
                out.append((f'{where}.target', 'input', self.pin(b['target'].name)))
            if b.get('prototype'):
                refs = b.get('locals') or []
                out.append((where, 'locals', str(len(refs))))
                for i, r in enumerate(refs):
                    out.append((f'{where}.locals[{i}]', 'value', self.local(r.name)))
            if not b.get('prototype'):
                out.append((where, 'nodes', str(len(b.get('nodes') or []))))
                fans = collections.defaultdict(list)
                for index, r in enumerate(b.get('links') or []):
                    c = self.fields(r.name).get('connection', {})
                    source, to = self.ref(c.get('from')), self.ref(c.get('to'))
                    out.append((f'{where}.links[{index}]', 'link', f'{source} -> {to} '
                                               f'delay {c.get("current_delay")}/{c.get("initial_delay")}'))
                    if number(c.get('initial_delay')) == 0:
                        fans[source].append(to)
                # A pulse wakes what its immediate links reach in their
                # order, and of children of equal priority the last one woken
                # runs first. A delayed link only marks its end when it runs
                # out.
                for source, ends in fans.items():
                    if len(ends) > 1:
                        out.append((where, 'link order', f'{source} -> {" | ".join(ends)}'))
                for r in b.get('operations') or []:
                    out.append((where, 'operation', self.operation(r.name)))
        for where, script in self.scripts:
            out.append(('scripts', where, str(self.path.get(script))))
        return out


def compare(expected, actual):
    """Facts of `expected` missing from `actual`, and facts only `actual` has,
    each as (place, field, value)."""
    a = collections.Counter(Graphs(expected).facts())
    b = collections.Counter(Graphs(actual).facts())
    return sorted((a - b).elements()), sorted((b - a).elements())


def kinds(missing, extra):
    """Differences counted by what they change."""
    sides = collections.defaultdict(lambda: ([], []))
    for side, facts in enumerate((missing, extra)):
        for place, field, value in facts:
            sides[(place, field)][side].append(value)
    out = collections.Counter()
    for (place, field), (a, b) in sides.items():
        lane = re.sub(r'\[\d+\]', '', place.rsplit('.', 1)[1]) if '.' in place else ''
        script = '/' not in place and lane == ''
        if not (a and b):
            what = f'{lane or "behavior"} {field}' if lane else 'child or slot'
            out[f'{what} only in {"original" if a else "rebuild"}'] += 1
            continue
        if field == 'input':
            x, y = a[0][3:-1].split(',', 3), b[0][3:-1].split(',', 3)
            if x[0] != y[0]:
                out[f'{lane} type{" (none in original)" if x[0] == NONE_TYPE else ""}'] += 1
            elif x[2] != y[2]:
                out[f'{lane} disabled'] += 1
            elif y[3] == 'none':
                out[f'{lane} source lost'] += 1
            else:
                out[f'{lane} source'] += 1
        elif lane in ('inputs', 'outputs'):
            out[f'{"script " if "/" not in place else ""}pulse flags'] += 1
        elif lane:
            out[f'{lane} {field}'] += 1
        else:
            out[f'{"script" if script else "node"} {field}'] += 1
    return out
