"""Expected cold-start failures and the host inputs that exercise the same sites."""

from collections import Counter


# One tuple per isolated entry. Repetitions identify separate calls, in order.
# IDs of both links and blocks are scoped to the source document.
CASES = {
    '3D Entities/AnimTrafo.nmo': {404: ('shadow', 376)},
    '3D Entities/Gameplay.nmo': {
        2006: ('depth', 1961), 2003: ('depth', 1916, 1910), 7420: ('checkpoint', 7278),
        8763: ('arrow', 8663), 8764: ('arrow', 8663), 8750: ('arrow', 8663),
        8752: ('arrow', 8663, 8749), 8751: ('arrow', 8663),
        9004: ('look', 8966), 9002: ('look', 8966), 9630: ('look', 9623), 9629: ('look', 9623),
        9790: ('look', 9723), 9791: ('look', 9723), 9904: ('look', 9866), 9902: ('look', 9866),
    },
    '3D Entities/Levelinit.nmo': {
        228: ('track1', 133), 238: ('track2', 215), 456: ('track3', 289),
        953: ('sky', 834, 823), 940: ('sky', 823),
        1153: ('textures', 1144, 1120, 1104), 1152: ('textures', 1120, 1104),
        1151: ('textures', 1104), 1155: ('textures', 1120, 1104),
        1146: ('materials', 1073, 1097, 1090), 1147: ('materials', 1097, 1090),
        1157: ('materials', 1090), 1149: ('materials', 1097, 1090),
        1804: ('groups', 1724), 2328: ('groups', 2248), 2527: ('groups', 2447),
    },
    '3D Entities/Menu.nmo': {12068: ('settings', 11922), 12665: ('settings', 12589)},
    '3D Entities/PH/P_Extra_Point.nmo': {
        442: ('extra', 441), 516: ('extra', 414, 388, 388), 521: ('extra', 414, 388, 388), 520: ('extra', 388),
    },
    '3D Entities/PH/P_Modul_18.nmo': {711: ('fan', 652, 628, 652)},
    '3D Entities/Sound.nmo': {
        759: ('music', 752), 753: ('music', 752), 754: ('music', 712), 756: ('music', 712),
        1290: ('music', 752), 1495: ('atmo', 1423),
    },
    'base.cmo': {
        146: ('register', 139, 135), 147: ('register', 139, 135), 152: ('register', 116),
        150: ('register', 135), 153: ('register', 116), 149: ('register', 128, 135), 904: ('absent', 851),
    },
}

DEPENDENCIES = {
    'shadow': '3D Entities/PH/P_Trafo_Wood.nmo',
    'look': '3D Entities/Tutorial.nmo', 'arrow': '3D Entities/Tutorial.nmo',
    'checkpoint': '3D Entities/Tutorial.nmo', 'settings': 'base.cmo', 'music': 'base.cmo',
    'extra': '3D Entities/Gameplay.nmo', 'fan': '3D Entities/Sound.nmo', 'atmo': '3D Entities/Musicfiles.nmo',
}

# Positive controls for a second output of the same producer. They never
# count towards the coverage of the original failure handler.
CONTROLS = {
    'track1': (229, 'audio1'), 'track2': (235, 'audio2'), 'track3': (455, 'audio3'),
    'sky': (937, 'bitmap'), 'absent': (902, ''),
}

REASONS = {
    'shadow': '未选择变身阴影材质。载入木球变身文档并提供材质名',
    'depth': '深度测试没有当前对象。提供可物理化的三维实体',
    'checkpoint': '缺少活动球和教程检查点。载入教程并绑定木球',
    'arrow': '教程方向箭头或材质为空。绑定箭头、当前网格和第一组材质',
    'look': '教程朝向目标为空。绑定 Tut_Pfeile',
    'track1': '缺少第一首音乐的声音对象。提供有效对象并保留文件缺失',
    'track2': '缺少第二首音乐的声音对象。提供有效对象并保留文件缺失',
    'track3': '缺少主题音乐的声音对象。提供有效对象并保留文件缺失',
    'sky': '天空纹理目标为空。提供纹理和关卡组并保留文件缺失',
    'textures': '纹理临时组未创建。提供组供填充、遍历和删除',
    'materials': '材质临时组未创建。提供组供填充、遍历和删除',
    'groups': '占位对象组查找结果为空。提供可遍历的空组',
    'settings': '缺少 GameSettings 或 DB_Options。绑定启动文档中的表',
    'extra': '缺少道具表、IngameParameter 或 Energy。提供占位行并绑定游戏数据表',
    'fan': '缺少球位置和风扇声音名。绑定位置实体并从声音文档解析风扇声音',
    'music': '缺少音量设置或音乐组。绑定 DB_Options 并提供 Music 组',
    'atmo': '环境音未选择。绑定 Music_Atmo_1',
    'register': '加载表没有有效组。提供注册行、组和成员，分别验证停用与删除',
    'absent': '刻意移除 Gravity。按契约返回参数错误并触发 Not Found',
}

# Block identity, result and occurrence count must all match. Only the
# environment lookup is expected to return an error in the final run.
OWNER, PARAMETER, BEHAVIOR = 0xA004, 0xA008, 0xA002
SITE_GROUPS = (
    ('Set Diffuse', OWNER, (376, 8663)), ('Physicalize', OWNER, (1961,)),
    ('Hide', OWNER, (1916, 8749)), ('Set Position', OWNER, (1910,)),
    ('TT Scaleable Proximity', PARAMETER, (7278,)), ('TT LookAt', OWNER, (8966, 9623, 9723, 9866)),
    ('Sound Load', PARAMETER, (133, 215, 289)), ('Texture Load', PARAMETER, (834,)),
    ('Change Texture Video Format', BEHAVIOR, (823,)), ('Fill Group By Class', PARAMETER, (1073, 1144)),
    ('Group Iterator', PARAMETER, (1097, 1120, 1724, 2248, 2447, 712, 135)),
    ('Object Delete', OWNER, (1090, 1104, 116)), ('Set Cell', OWNER, (11922, 441)),
    ('Get Cell', OWNER, (12589, 414, 388, 752)), ('TT ProximityVolumeControl', PARAMETER, (652,)),
    ('Wave Player', PARAMETER, (628, 1423)), ('Deactivate Object', PARAMETER, (139, 128)),
    ('TT GetEnvironmentVariable', PARAMETER, (851,)),
)
SITES = {node: (name, code) for name, code, ids in SITE_GROUPS for node in ids}


def verify_returns(document, edge, calls, *, cold):
    profile, *sites = CASES.get(document, {}).get(edge, ('',))
    expected = [(node, SITES[node][1]) for node in sites] if cold or profile == 'absent' else []
    errors = [(node, result) for node, result in calls if result not in (0, 1)]
    if errors != expected:
        raise ValueError(f'{document} link {edge}: expected {expected}, got {errors}')
    # A vanished error is insufficient. Each failing call must be reached
    # again, even for two Get Cell calls in the same handler.
    missing = Counter(sites) - Counter(node for node, result in calls)
    if missing:
        raise ValueError(f'{document} link {edge}: skipped calls {missing}')
    if cold or not sites or profile == 'absent':
        return
    # Both proximity listeners remain active on entry. The volume
    # controller then completes when the graph turns it off again.
    first = Counter(sites)
    replay = []
    for node, result in calls:
        if first[node] > 0:
            replay.append((node, result))
            first[node] -= 1
    wanted = [(node, int(i == 0 and profile in ('checkpoint', 'fan'))) for i, node in enumerate(sites)]
    if replay != wanted:
        raise ValueError(f'{document} link {edge}: expected replay {wanted}, got {replay}')
