"""Audit the replay paths that previously needed isolated graph calls."""

from collections import Counter
import csv
import re

from document_handlers import entry_edges, port_ids
from document_replay import EARLY_STOP, LIVE_REQUESTS, PROJECT_CASES, PROJECT_LINKS, SOUND_EVENTS, project_pass


def unwired_inputs(typed, lifted):
    """Map unused graph inputs to saved IO IDs, including inputs of nested graphs."""
    pins = dict(re.findall(r'^object (\w+): BehaviorIO \{\s*id: (\d+);', typed, re.M))
    connected = {pins[p] for p in re.findall(r'^object \w+: BehaviorLink \{[^}]*?\bto: &(\w+)', typed, re.M)}
    result = {}
    for record in re.split(r'^            instance: &', lifted.partition('    script_bindings: [')[2],
                           flags=re.M)[1:]:
        name = record.split(',', 1)[0].split('.')[-1]
        # Layout contains inward_inputs / outward_inputs before the actual ports.
        inputs = record.partition('\n            inputs: [')[2].partition(']')[0]
        for pin in port_ids(inputs, pins):
            if pin not in connected:
                result.setdefault(name, []).append(int(pin))
    return result


# Check these against the saved destinations, including delayed links.
DISCONNECTED = {
    ('base', 'registerSaveDbArrays'): ('registerSaveDbArrays', 1034),
    ('Gameplay', 'timerSubpoints'): ('timerSubpoints', 5003),
    ('Levelinit', 'setMipMap'): ('setMipMap', 1158),
    ('Levelinit', 'copyObjects'): ('add', 1202),
    ('Sound', 'musicAtmo'): ('musicAtmo', 1511),
}


def missing_condition(doc, h, edge, unwired):
    graph = h.path.split('/')[-1]
    if (doc, graph) in DISCONNECTED:
        node, pin = DISCONNECTED[doc, graph]
        if unwired.get(node) != [pin]:
            raise ValueError(f'{doc}/{node}: expected disconnected input {pin}')
        return '缺少原始连线', f'{node} 的入口 IO {pin} 没有入边，需由外部调用'
    if doc == 'Gameplay' and h.path == 'gameplayTutorial/kapitelAktion/moveKeys/fadeOut':
        return '教程状态', ('单对象淡出要求 iterateGroup 为假。移动提示入口先将其置真，'
                        '正常完成和 Ball Off 均走组淡出，需在单对象章节另行请求移动提示')
    if doc == 'Gameplay' and edge in (7663, 9299, 9481, 9980, 10120, 10383):
        key = 'Q' if edge == 9481 else '回车'
        return '教程输入', (f'{key}按下时连线 {edge-1} 和 {edge+1} 同帧触发，关闭首个监听器。'
                        '暂停返回后的松开由第二个监听器接收')
    if doc == 'Gameplay' and edge in (2147, 2192):
        key = '左' if edge == 2147 else '右'
        return '镜头输入', (f'{key}转按下后同帧关闭两个方向的初始监听器，'
                        f'插值后松开走连线 {edge-3}，不会送回初始监听器')
    raise KeyError((doc, h.path, edge))


def project_report(root, scripts, before, first, ledger):
    cases = {case.title: case for batch in PROJECT_CASES.values() for case in batch}
    # project_audit runs the baseline first, preserving declaration order
    # within each pass. A fan-in may have entries in multiple passes.
    titles = sorted(cases, key=lambda title: project_pass(cases[title]))
    order = {title: n for n, title in enumerate(titles)}
    rows = [('文档', '图路径', '提升源码行', '处理器', '触发条件', '上游类型', '保存连线ID',
             '验证方式', '触发条件或缺少的宿主状态', '实测入口ID', '首次帧')]
    counts = Counter()
    requested = 0
    for path, info in sorted(scripts.items()):
        for h, group in zip(info['sources'], info['handlers'], strict=True):
            if group & before[path]:
                continue
            seen = group & info['project']
            owners = info['owners']
            entries = entry_edges(h, group, owners)
            edge = min(entries)
            if seen:
                matched = entries & seen
                # Select the earliest real trigger in scenario order, never a nested arm.
                if not matched or any((path, e) not in first for e in matched):
                    raise ValueError(f'{path}/{h.name}: no saved entry pulse')
                target = min(matched, key=lambda e: (order[first[path, e][0]], first[path, e][1], e))
                detail, frame = first[path, target]
                case = cases[detail]
                if target not in PROJECT_LINKS[case].get(path.name, set()):
                    raise ValueError(f'{path}/{h.name}: unchecked pulse {target}')
                if case in LIVE_REQUESTS:
                    kind = LIVE_REQUESTS[case]
                    # Recheck the original unwired port even after observing its downstream links.
                    _, condition = missing_condition(path.stem, h, edge, info['unwired'])
                    detail += f'（{condition}）'
                    requested += 1
                else:
                    kind = '启动中止' if case in EARLY_STOP else '声音宿主' if case == SOUND_EVENTS else '工程回放'
            else:
                kind, detail = missing_condition(path.stem, h, edge, info['unwired'])
                target = frame = ''
            counts[kind] += 1
            rows.append((path.relative_to(root).as_posix(), h.path, h.line, h.name, h.trigger, h.producers,
                         ','.join(map(str, sorted(group))), kind, detail, target, frame))
    total = len(rows) - 1
    promoted = requested + sum(counts[k] for k in ('工程回放', '启动中止', '声音宿主'))
    output = ledger.with_name(ledger.stem + '-project.tsv')
    with output.open('w', encoding='utf-8', newline='') as stream:
        csv.writer(stream, delimiter='\t', lineterminator='\n').writerows(rows)
    return ['', '### 从独立图回到工程入口', '',
            f'[逐项触发条件与首帧（TSV）]({output.name}) 对照上一阶段的 {total} 项。'
            f'新增 {len(cases)} 条回放，从 base.cmo 启动新增命中 {promoted} 项，仍仅由独立图覆盖 {total-promoted} 项。'
            f'本轮复核 {total-promoted+requested} 项，新增的 {requested} 项依赖显式宿主请求。'
            '表中记录按场景顺序首次命中的保存入口及该场景内的帧号，嵌套连线和运行时副本不计。', '',
            '工程回放包含受控的缺失媒体、只读存档、显示模式失败和离散碰撞输入。'
            '声音宿主把 All_Musicfiles 的原始成员加入临时 Music 组，向 All_Sound 发送恢复及坠落消息。'
            '空档注册后用生成的十二关存档重新启动、升级并再次重读。启动中止只运行到缺少 Gravity 或屏幕模式被拒的错误分支，未进入菜单。'
            '子图请求经过正常工程调度。计时器和占位物诊断还需直接激活内部运算输入，不能据此认定玩家操作可达。'
            '其他输入包括教程暂停与分段移动、宿主重启教程及卸载脚本、变身期间移除对象属性，'
            '另用受控的 TT 查询提供 64 MB 内存和两种非 4:3 分辨率。'
            '独立图结果保留用于验证其他分支，未从工程入口触发不代表源码编译失败。', '',
            '| 触发路径或剩余条件 | 处理器 |', '|---|---:|',
            *(f'| {kind} | {n} |' for kind, n in counts.most_common())]
