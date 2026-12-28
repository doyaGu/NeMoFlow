"""Audit the replay paths that previously needed isolated graph calls."""

from collections import Counter
import csv
import re

from document_handlers import entry_edges, port_ids
from document_replay import EARLY_STOP, PROJECT_CASES, PROJECT_LINKS, SOUND_EVENTS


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
        return '教程状态', '移动键提示淡出时 iterateGroup 需为假，改为读取单个对象的当前材质'
    if doc == 'Gameplay' and graph in ('key', 'key2', 'key3', 'key4', 'key5', 'key6'):
        key = 'Q' if graph == 'key3' else '回车'
        if edge in (7668, 9304, 9486, 9985, 10125, 10388):
            return '教程输入', f'需在暂停返回分支仍按住{key}，切到第二个监听器后才松开'
        if 'released' in h.trigger.lower():
            return '教程输入', f'{key}松开前首个监听器必须保持开启，按下分支会关闭它'
        return '教程输入', f'本章收到{key}时需保留 Was In Pause Menu 标志'
    if doc == 'Gameplay' and graph in ('extraLife', 'steinTrafo', 'extrapoint', 'checkpoint'):
        return '教程状态', '提示启动后一帧 Binary Memory 的 State 需为真，才读取目标位置并驱动镜头'
    if doc == 'Gameplay' and graph in ('secureKey', 'secureKey2'):
        return '镜头输入', '旋转初始监听器需收到松键，方向键按下后监听器关闭；插值后的松键走另一条连线'
    if doc == 'Levelinit' and graph in ('loadCheckpointNmo', 'loadLevelstartNmo', 'loadLevelstartNmo2'):
        return '关卡数据', '需让该占位组迭代到结束出口，现有组在取得成员后直接走加载路径'
    if doc == 'base' and graph in ('displayFaces', 'displayFaces2'):
        metric = 'objectsDrawn' if graph == 'displayFaces' else 'facesDrawn'
        return '渲染宿主', f'调试 HUD 启用时 {metric} 需超过历史峰值，当前没有真实绘制统计'
    if doc == 'base' and graph in ('getPath', 'getSystemVersion'):
        return '系统宿主', '总物理内存需不高于系统分支选定的阈值，进入低内存路径；当前宿主固定报告 4096 MB'
    conditions = {
        ('AnimTrafo', 'native'): ('变身对象', '目标缺少所测属性或变身类型未匹配任何选择项'),
        ('Gameplay', 'kapitelWait'): ('教程状态', '进入等待加分章节时 TutorialTransExtrapoint 已置位，跳过距离检测'),
        ('Gameplay', 'waitForExtrapoint'): ('教程状态', '需提前执行教程 setPosition3 并置位 TutorialTransExtrapoint，普通拾分消息未置位'),
        ('Intro', 'atariLogo'): ('片头状态', '启动 atariLogo 时选择值需为 1，视频缺失已触发初始化回退，尚未经过此展示分支'),
        ('Levelinit', 'loadLevelXx'): ('关卡数据', '需使选中的关卡文档本身加载失败；本轮保留了 13 份关卡文档'),
        ('Levelinit', 'groupToArray'): ('关卡数据', '占位组中需有缺少 hasAttribute 所查属性的成员，触发诊断字符串拼接'),
        ('base', 'deleteAllLoadedNmo'): ('脚本生命周期', '需激活 Delete_All_Loaded_NMO 且有待清理对象，正常退出关卡走按加载 ID 删除'),
        ('base', 'screenModes'): ('显示宿主', '枚举驱动失败' if edge == 713 else '枚举到宽高比在 1.333 至 1.3334 之外的显示模式'),
    }
    return conditions[doc, graph]


def project_report(root, scripts, before, first, ledger):
    cases = {case.title: case for batch in PROJECT_CASES.values() for case in batch}
    order = {title: n for n, title in enumerate(cases)}
    rows = [('文档', '图路径', '提升源码行', '处理器', '触发条件', '上游类型', '保存连线ID',
             '验证方式', '触发条件或缺少的宿主状态', '实测入口ID', '首次帧')]
    counts = Counter()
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
                kind = '启动中止' if case in EARLY_STOP else '声音宿主' if case == SOUND_EVENTS else '工程回放'
            else:
                kind, detail = missing_condition(path.stem, h, edge, info['unwired'])
                target = frame = ''
            counts[kind] += 1
            rows.append((path.relative_to(root).as_posix(), h.path, h.line, h.name, h.trigger, h.producers,
                         ','.join(map(str, sorted(group))), kind, detail, target, frame))
    total = len(rows) - 1
    promoted = sum(counts[k] for k in ('工程回放', '启动中止', '声音宿主'))
    output = ledger.with_name(ledger.stem + '-project.tsv')
    with output.open('w', encoding='utf-8', newline='') as stream:
        csv.writer(stream, delimiter='\t', lineterminator='\n').writerows(rows)
    return ['', '### 从独立图回到工程入口', '',
            f'[逐项触发条件与首帧（TSV）]({output.name}) 对照上一阶段的 {total} 项。'
            f'新增 {len(cases)} 条回放，从 base.cmo 启动新增命中 {promoted} 项，仍仅由独立图覆盖 {total-promoted} 项。'
            '表中记录按场景顺序首次命中的保存入口及该场景内的帧号，嵌套连线和运行时副本不计。', '',
            '工程回放包含受控的缺失媒体、只读存档、显示模式失败和离散碰撞输入。'
            '声音宿主把 All_Musicfiles 的原始成员加入临时 Music 组，向 All_Sound 发送恢复及坠落消息。'
            '启动中止只运行到缺少 Gravity 或屏幕模式被拒的错误分支，未进入菜单。'
            '独立图结果保留用于验证其他分支，未从工程入口触发不代表源码编译失败。', '',
            '| 触发路径或剩余条件 | 处理器 |', '|---|---:|',
            *(f'| {kind} | {n} |' for kind, n in counts.most_common())]
