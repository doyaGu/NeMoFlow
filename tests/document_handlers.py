"""Identify native dispatch groups by their saved graph and immediate link IDs."""

from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path
import csv
import re
import shutil
import subprocess
import tempfile

from document_route_hosts import CASES, CONTROLS, DEPENDENCIES, REASONS, SITES, verify_returns


@dataclass(frozen=True)
class Handler:
    path: str
    line: int
    name: str
    trigger: str
    producers: str
    entries: tuple = ()


# Canonical document output has one physical path per statement, a
# chain of single-port children, or a switch with one arm per line.
PULSE_LINE = re.compile(
    r'^ *(?:case .+?|default|\w+(?:\.out\[(?:\d+|"(?:[^"\\]|\\.)*")\])?) -> .+$', re.M)


def handler_sources(lifted, groups):
    """Join readable physical edges to saved dispatch groups using route
    order, never the spelling of a graph or the traversal order of bindings."""
    source, sep, bindings = lifted.partition('    script_bindings: [')
    if not sep:
        raise ValueError('missing script bindings')
    stack, nodes, physical = [], {}, defaultdict(list)
    lines = source.splitlines()
    for line, text in enumerate(lines, 1):
        m = re.match(r'^( *)(script|graph|node|case|default) (.*)', text)
        if m:
            space, kind, tail = m.groups()
        elif PULSE_LINE.fullmatch(text):
            tail = text.lstrip()
            space, kind = text[:len(text) - len(tail)], 'path'
        else:
            continue
        depth = len(space) // 4
        scope = stack[:depth]
        if kind in ('script', 'graph'):
            stack[depth:] = [tail.split()[0]]
            nodes[tuple(stack)] = kind
            continue
        if kind == 'node':
            name, proto = tail.split(': ', 1)
            nodes[(*scope, name)] = re.split(r' with | \{|;|\(', proto)[0].strip('"')
            continue
        if kind == 'path' and tail.endswith(' {'):
            switch, slot = tail.split()[0], 0
            continue
        if kind in ('case', 'default'):
            scope = stack[:depth - 1]
            slot += 1
            if tail.endswith('-> _;'):
                continue
            trigger = f'{switch}.out[{slot if kind == "case" else 0}]'
        else:
            trigger = tail.split(' -> ', 1)[0]
        rows = physical['.'.join(scope)]
        rows.append((line, trigger))
        # A bare intermediate child has exactly one pulse in each
        # direction. Each step consumes its own physical binding row.
        if kind == 'path':
            for child in re.findall(r' -> (\w+)(?= -> )', tail):
                rows.append((line, f'{child}.out[0]'))

    by_edge = {edge: i for i, group in enumerate(groups) for edge in group}
    result = [None] * len(groups)
    endpoints = {}
    for record in re.split(r'^            instance: &', bindings, flags=re.M)[1:]:
        key = record.split(',', 1)[0]
        routes = re.search(r'^            routes: \[(.*?)\]', record, re.M | re.S)
        if not routes:
            continue
        rows = re.findall(r'\{([^{}]+)\}', routes[1])
        declarations = physical.pop(key, [])
        if len(rows) != len(declarations):
            raise ValueError(f'{key}: {len(rows)} routes for {len(declarations)} edges')
        orders = set()
        for pos, row in enumerate(rows):
            order = re.search(r'\border: (\d+)', row)
            index = int(order[1]) if order else pos
            if index >= len(rows) or index in orders:
                raise ValueError(f'{key}: invalid physical order {index}')
            orders.add(index)
            edge = int(re.search(r'\bid: (\d+)', row)[1])
            idx = by_edge.get(edge)
            if idx is None:
                continue  # delayed link
            # The group head is followed by peers with the same saved
            # destination (fan-in) or source (fan-out), then nested arms.
            pins = dict(re.findall(r'\b(from|to): &(\w+)', row))
            head = endpoints.setdefault(idx, pins)
            if result[idx] and not (head.items() & pins.items()):
                continue
            line, trigger = declarations[index]
            sender = trigger.partition('.out[')
            producer = nodes[(*key.split('.'), sender[0])] if sender[1] else 'input'
            owner = sender[0] if sender[1] else key.split('.')[-1]
            first = result[idx]
            if first:
                result[idx] = Handler(first.path, first.line, first.name, first.trigger + ', ' + trigger,
                                      first.producers + ', ' + producer, first.entries + ((edge, owner),))
            else:
                result[idx] = Handler(key.replace('.', '/'), line, f'edge{edge}', trigger, producer, ((edge, owner),))
    if physical or None in result:
        raise ValueError(f'unmapped routes: {list(physical)[:5]}, {result.count(None)}')
    return result


def trigger_kind(handler):
    """Classify the immediate producer, without inferring reachability."""
    producers = handler.producers.split(', ')
    if any(p in ('Key Event', 'TT PushButton2', 'Mouse Event') for p in producers):
        return '按键与按钮'
    if any(p.startswith('Physics') or 'Proximity' in p for p in producers):
        return '接触与距离'
    if any(p in ('Timer', 'Delayer', 'Interpolator') or 'Progression' in p for p in producers):
        return '计时与插值'
    if any('Message' in p for p in producers):
        return '消息收发'
    if any(p in ('input', 'graph') for p in producers):
        return '图入口与子图出口'
    if any('Switch' in p or p in ('Binary Memory', 'Test', 'Wait For All', 'Parameter Selector')
           for p in producers):
        return '条件与同步'
    if any('Iterator' in p or p in ('Sequencer', 'Counter') for p in producers):
        return '迭代与顺序'
    if all(p in ('Op', 'Identity') for p in producers):
        return '运算与赋值'
    return '其他节点输出'


def handler_report(root, scripts, baseline, evidence, ledger):
    """One row per previously unobserved handler, even for fan-out and any()."""
    rows = [('文档', '脚本', '图路径', '提升源码行', '处理器', '触发条件', '上游类型', '触发类别',
             '保存连线ID', '本轮触发ID', '执行观察', '命中场景')]
    by_script = Counter()
    added = Counter()
    status = Counter()
    for path, info in sorted(scripts.items()):
        fired = info['isolated'] | info['project']
        pairs = list(zip(info['sources'], info['handlers'], strict=True))
        graphs = {h.path for h, edges in pairs if edges & fired}
        active = {g.split('/')[0] for g in graphs}
        for h, edges in sorted(pairs, key=lambda pair: pair[0].line):
            if edges & baseline[path]:
                continue
            script = h.path.split('/')[0]
            key = (path.relative_to(root).as_posix(), script)
            by_script[key] += 1
            observed = sorted(edges & fired)
            cases = set()
            for edge in observed:
                if not evidence.get((path, edge)):
                    raise ValueError(f'{path}: missing replay for link {edge}')
                cases.update(evidence[path, edge])
            if observed:
                added[key] += 1
                result = '新增命中'
            elif h.path in graphs:
                result = '同图仅命中其他处理器'
            elif script in active:
                result = '同脚本仅命中其他图'
            else:
                result = '整个脚本未命中'
            status[result] += 1
            rows.append((*key, h.path, str(h.line), h.name, h.trigger, h.producers, trigger_kind(h),
                         ','.join(map(str, sorted(edges))), ','.join(map(str, observed)), result,
                         '；'.join(sorted(cases))))

    with ledger.open('w', encoding='utf-8', newline='') as stream:
        csv.writer(stream, delimiter='\t', lineterminator='\n').writerows(rows)
    total, new = sum(by_script.values()), sum(added.values())
    lines = ['', '### 原未触发处理器逐项核对', '',
             f'[逐项清单（TSV）]({ledger.name}) 包含原有单文件和跨文件测试均未命中的 {total} 个处理器。'
             f'新增输入触发 {new} 个，仍有 {total-new} 个未触发。'
             '每行列出提升源码中的图、行号、触发条件、上游节点类型、保存连线和实际触发的连线与场景。'
             '同一处理器任一即时连线触发即计一次，不能据此断言所有分支均已执行。', '',
             '、'.join(f'{s} {status[s]} 个' for s in ('同图仅命中其他处理器', '同脚本仅命中其他图', '整个脚本未命中')) +
             '。分类只表示已观察到的执行范围。未命中不代表不可达。', '',
             '| 文档 | 脚本 | 原未触发 | 新增命中 | 仍未触发 |', '|---|---|---:|---:|---:|']
    for key, n in sorted(by_script.items()):
        lines.append(f'| `{key[0]}` | `{key[1]}` | {n} | {added[key]} | {n-added[key]} |')
    return lines


def port_ids(text, pins):
    """Packed pulse bindings omit both index and id. Join by saved symbol
    to the independently exported compact declarations."""
    for symbol, explicit in re.findall(
            r'symbol: &(BehaviorIO_\d+)\b(?:,\s*index: \d+,\s*id: (\d+))?', text):
        if explicit and symbol in pins and explicit != pins[symbol]:
            raise ValueError(f'inconsistent pulse identity: {symbol}')
        yield explicit or pins[symbol]


def trigger_edges(typed, lifted):
    """Follow each saved from-IO through the typed object and its lifted binding."""
    ios = dict(re.findall(r'^object (\w+): BehaviorIO \{\s*id: (\d+);', typed, re.M))
    edges = re.findall(r'^object \w+: BehaviorLink \{\s*id: (\d+);[^}]*?from: &(\w+)', typed, re.M)
    owners = {}
    for record in re.split(r'^            instance: &', lifted.partition('    script_bindings: [')[2],
                           flags=re.M)[1:]:
        owner = record.split(',', 1)[0]
        for io in port_ids(record, ios):
            if io in owners:
                raise ValueError(f'duplicate saved IO {io}')
            owners[io] = owner.split('.')[-1]
    return {int(edge): owners[ios[pin]] for edge, pin in edges}


def entry_edges(h, group, owners):
    # A width group can include links in a nested arm. Never pick an
    # arbitrary downstream link to exercise the handler.
    if h.entries:
        if any(e not in group or owners[e] != owner for e, owner in h.entries):
            raise ValueError(f'{h.path}/{h.name}: trigger disagrees with saved IO')
        return {e for e, _ in h.entries}
    names = re.findall(r'(\w+)\.out\[', h.trigger) or [h.path.split('/')[-1]]
    if not set(names) <= {owners[e] for e in group}:
        raise ValueError(f'{h.path}/{h.name}: trigger disagrees with saved IO')
    return {e for e in group if owners[e] in names}


def entry_edge(h, group, owners, observed=()):
    entries = entry_edges(h, group, owners)
    if observed and entries.isdisjoint(observed):
        raise ValueError(f'{h.path}/{h.name}: replay hit only nested links')
    return min(entries.intersection(observed) if observed else entries)


METHODS = {
    'input': '图入口', 'producer': '调用上游节点', 'press': '按键按下', 'release': '按下再松开',
    'condition': '布尔条件', 'selector': '选择值', 'sequence': '顺序执行', 'memory': '记忆节点输入',
    'absent': '缺少环境变量', 'delay': '逐帧计时', 'driver': '不可用的显示驱动',
    'interface': '界面模式', 'path': '声音搜索路径', 'group': '非空分组', 'row': '非空数据表',
    'threshold': '低于阈值', 'unphysicalize': '解除物理化输入', 'compare': '比较右值',
    'tutorial': '教程已获得加分道具', 'items': '含当前道具的表', 'extra': '小球位于道具中心',
    'level': '当前关卡与解锁表', 'click': '鼠标移入后按下', 'message': '投递监听消息',
    'distance': '进入范围后移出', 'volume': '声音和两个实体的关闭输入',
    'texture': '加载 atari.bmp', 'impact': '两个无标签球体碰撞，过滤值为 -1',
}


def read_probes(text, expected, document):
    results = {}
    calls = defaultdict(list)
    for line in text.splitlines():
        executed = re.fullmatch(r'executed (\d+) (\d+) (-?\d+)', line)
        if executed:
            edge, node, code = map(int, executed.groups())
            if edge in results or edge not in expected:
                raise ValueError(f'{document}: unexpected execution {line!r}')
            calls[edge].append((node, code))
            continue
        record = re.fullmatch(r'observed (\d+) (\w+) (\d+) (\d+) (\d+) (\d+)', line)
        if not record:
            raise ValueError(f'unexpected graph trace {line!r}')
        edge, mode, key, links, executions, errors = record.groups()
        edge, key, links, executions, errors = map(int, (edge, key, links, executions, errors))
        if (edge in results or mode not in METHODS or not links or not executions or
                bool(key) != (mode in ('press', 'release')) or key > 255):
            raise ValueError(f'{document}: invalid graph observation {line!r}')
        if len(calls[edge]) != executions or errors != sum(c not in (0, 1) for _, c in calls[edge]):
            raise ValueError(f'{document}: inconsistent execution or error count for {edge}')
        results[edge] = mode, key, links, executions, errors
    if len(results) != len(expected) or set(results) != set(expected):
        raise ValueError(f'graph trace mismatch: {sorted(set(results) ^ set(expected))}')
    return results, calls


def dispatch_routes(root, path, rebuilt, dispatch, requests, dependency=None):
    """Each side gets its own host module. Only read-only media are shared."""
    document = path.relative_to(root).as_posix()
    with tempfile.TemporaryDirectory(prefix='nmf-graph-') as directory:
        work = Path(directory)
        if dependency:
            module = root / dependency
            shutil.copyfile(module, work / 'original.nmo')
            shutil.copyfile(rebuilt[module], work / 'rebuilt.nmo')
        if path.name == 'Intro.nmo' or 'bitmap' in requests.values():
            shutil.copyfile(root / 'Textures/atari.bmp', work / 'atari.bmp')
        if any(profile.startswith('audio') for profile in requests.values()):
            shutil.copyfile(root / 'Sounds/Extra_Hit.wav', work / 'Extra_Hit.wav')
        proc = subprocess.run([*dispatch, path, 'routes', rebuilt[path]], cwd=work,
                              input=''.join(f'{edge} {profile}'.rstrip() + '\n' for edge, profile in requests.items()),
                              capture_output=True, text=True, timeout=300)
    if proc.returncode:
        raise ValueError(f'{path}: isolated route comparison: {proc.stderr[-650:]}')
    return read_probes(proc.stdout, requests, document)


def check_routes(root, path, rebuilt, dispatch, planned, audit):
    document = path.relative_to(root).as_posix()
    cases = CASES.get(document, {})
    if len(set(planned)) != len(planned) or set(cases) - set(planned):
        raise ValueError(f'{document}: duplicate or missing isolated entries {set(cases) - set(planned)}')
    results, cold = dispatch_routes(root, path, rebuilt, dispatch, dict.fromkeys(planned, ''))
    batches = defaultdict(dict)
    controls = {}
    for edge in planned:
        verify_returns(document, edge, cold[edge], cold=True)
        if edge in cases:
            profile = cases[edge][0]
            if profile != 'absent':
                batches[DEPENDENCIES.get(profile)][edge] = profile
            if profile in CONTROLS:
                link, control = CONTROLS[profile]
                controls[link] = control

    live = dict(cold)
    for dependency, batch in batches.items():
        updated, calls = dispatch_routes(root, path, rebuilt, dispatch, batch, dependency)
        for edge, result in updated.items():
            if results[edge][:2] != result[:2]:
                raise ValueError(f'{document}: stimulus changed for {edge}')
        results.update(updated)
        live.update(calls)
    if controls:
        _, positive = dispatch_routes(root, path, rebuilt, dispatch, controls)
        for edge in controls:
            verify_returns(document, edge, positive[edge], cold=False)

    for edge in planned:
        verify_returns(document, edge, live[edge], cold=False)
        if edge not in cases:
            continue
        profile, *sites = cases[edge]
        control = CONTROLS.get(profile, ('', ''))[0]
        if control:
            # Sky has a second handler downstream of its loader.
            producer = 834 if profile == 'sky' else sites[0]
            if (producer, 0) not in positive[control]:
                raise ValueError(f'{document}: missing positive control {producer} on link {control}')
        outcomes = defaultdict(list)
        for node, code in live[edge]:
            outcomes[node].append(code)
        seen = Counter()
        rows = []
        for index, node in enumerate(sites, 1):
            name, code = SITES[node]
            result = outcomes[node][seen[node]]
            seen[node] += 1
            category = '预期失败' if profile == 'absent' else '缺少宿主环境'
            rows.append((index, node, name, code, category, REASONS[profile], result, control))
        audit[edge] = rows
    return results


def probe_report(root, scripts, previous, evidence, ledger, dispatch, rebuilt):
    """Count each handler once, preferring project evidence over isolated execution."""
    rows = [('文档', '图路径', '提升源码行', '处理器', '触发条件', '上游类型', '保存连线ID', '验证方式',
             '场景或刺激', '实测连线ID', '键码', '独立图连线次数', '独立图执行次数', '配对异常数')]
    failures = [('文档', '图路径', '处理器', '实测连线ID', '异常序号', '节点ID', '积木', '原返回码',
                 '分类', '原因及验证条件', '复测返回码', '成功对照连线ID')]
    counts = Counter()
    by_file = defaultdict(Counter)
    for path, info in sorted(scripts.items()):
        cases = []
        planned = []
        name = path.relative_to(root).as_posix()
        # A single dispatch can now cover several saved links, including
        # nested arms. Exercise each cold-start site even if its dispatch
        # already fired, without counting those probes as extra handlers.
        sites = CASES.get(name, {})
        owners = {}
        for h, group in zip(info['sources'], info['handlers'], strict=True):
            for edge in group & sites.keys():
                if edge in owners:
                    raise ValueError(f'{path}: duplicate saved link {edge}')
                owners[edge] = h
            if group & previous[path]:
                continue
            observed = sorted(group & info['project'])
            edge = entry_edge(h, group, info['owners'], observed)
            if not observed:
                planned.append(edge)
            cases.append((h, group, edge, observed))
        audit = {}
        planned.extend(sorted(owners.keys() - set(planned)))
        results = check_routes(root, path, rebuilt, dispatch, planned, audit) if planned or sites else {}
        for edge, entries in audit.items():
            h = owners[edge]
            counts['rechecked'] += 1
            failures.extend((name, h.path, h.name, edge, *entry) for entry in entries)
        for _, _, links, executions, errors in results.values():
            counts.update(links=links, executions=executions, errors=errors)
        for h, group, edge, observed in sorted(cases, key=lambda case: case[0].line):
            if observed:
                title = '；'.join(sorted(set().union(*(evidence[path, e] for e in observed))))
                if not title:
                    raise ValueError(f'{path}: replay missing for {observed}')
                kind = '工程回放'
                detail = (title, ','.join(map(str, observed)), '', '', '', '')
            else:
                mode, key, links, executions, errors = results[edge]
                kind = '独立图'
                detail = (METHODS[mode], edge, key or '', links, executions, errors)
            rows.append((name, h.path, h.line, h.name, h.trigger, h.producers,
                         ','.join(map(str, sorted(group))), kind, *detail))
            counts[kind] += 1
            by_file[name][kind] += 1
    output = ledger.with_name(ledger.stem + '-probes.tsv')
    with output.open('w', encoding='utf-8', newline='') as stream:
        csv.writer(stream, delimiter='\t', lineterminator='\n').writerows(rows)
    audit_path = ledger.with_name(ledger.stem + '-returns.tsv')
    with audit_path.open('w', encoding='utf-8', newline='') as stream:
        csv.writer(stream, delimiter='\t', lineterminator='\n').writerows(failures)
    classes = Counter(r[8] for r in failures[1:])
    lines = ['', '### 剩余处理器的分层执行验证', '',
             f'[逐项证据（TSV）]({output.name}) 覆盖上轮未触发的 {len(rows)-1} 个处理器。'
             f'新增工程回放命中 {counts["工程回放"]} 个。另外 {counts["独立图"]} 个在独立引擎中从图入口或上游节点运行，'
             '单独统计。', '',
             '每条独立图用例各建两套引擎，按文档内保存 ID 找到同一条触发连线。'
             '只向图入口或上游节点输入端提供刺激。输出脉冲由引擎生成。'
             '每条用例都要求指定连线真实触发，并比较事件、返回码、'
             '端口、参数、实体和数据表。'
             f'合计 {counts["executions"]} 次执行，{counts["links"]} 次连线触发，{counts["errors"]} 次配对异常。'
             '独立图使用临时宿主值和实体。依赖文档分别从原件和独立首编件加载。', '',
             f'[异常逐次核对（TSV）]({audit_path.name}) 记录 {counts["rechecked"]} 个用例中的 {len(failures)-1} 次原始异常。'
             f'缺少宿主环境 {classes["缺少宿主环境"]} 次，预期失败 {classes["预期失败"]} 次。'
             '先按节点、顺序和返回码复现，再在新引擎中验证相同入口及原节点的执行次数。'
             '声音和贴图文件缺失时仍需走失败出口，有效目标让加载积木正常返回。'
             '仅 Gravity 缺失时预期返回 40968。另用真实媒体和存在的环境变量验证成功出口。', '',
             '| 文档 | 上轮未触发 | 工程回放 | 独立图 |',
             '|---|---:|---:|---:|']
    for name, c in by_file.items():
        lines.append(f'| `{name}` | {sum(c.values())} | {c["工程回放"]} | {c["独立图"]} |')
    return lines
