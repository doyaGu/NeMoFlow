"""Deterministic host inputs and behavioral checks for the retail Ballance project."""

from dataclasses import dataclass
import re
import struct


def level_positions(source):
    """Read the exported level transforms, without consulting the binary or sidecar."""
    positions = {}
    for body in re.findall(r'^(?:export )?object \w+: (?:Object3D|Entity3D) \{\n(.*?)^\}', source, re.M | re.S):
        name = re.search(r'^    name: "([^"]+)";', body, re.M)
        matrix = re.search(r'\bmatrix: \[([^]]+)\]', body)
        if name and matrix:
            values = tuple(map(float, matrix[1].split(',')))
            if len(values) == 12:
                positions[name[1]] = values[-3:]
    return positions


@dataclass(frozen=True)
class Replay:
    title: str
    frames: int
    inputs: tuple
    menus: tuple
    saves: tuple = ()
    messages: tuple = ()
    returns: tuple = ()
    chapters: tuple = ()

    def schedule(self, positions):
        lines = [str(self.frames)]
        for frame, action in self.inputs:
            if isinstance(action, int):
                lines.append(f'{frame} key {action}')
            elif isinstance(action, tuple):
                name, height, dx = (*action, 0) if len(action) == 2 else action
                x, y, z = positions[name]
                lines.append(f'{frame} ball {x + dx},{y + height},{z}')
            elif action.startswith(('hover ', 'down ', 'up ', 'touch ', 'hit ', 'separate ', 'fall ', 'sound ', 'drop ',
                                    'unload ', 'detach ', 'restart ', 'host ')):
                lines.append(f'{frame} {action}')
            else:
                # Simulate a pointer arriving before the button goes down.
                lines.extend((f'{frame - 10} hover {action}', f'{frame} click {action}'))
        return '\n'.join(lines) + '\n'

    def check(self, trace, menu_index):
        # Saved script IDs, independent of load order and engine-assigned IDs.
        menus = tuple(int(node) for frame, node in re.findall(
            rf'^active (\d+) {menu_index} (\d+) 1$', trace, re.M) if int(frame) > 1200)
        if menus != self.menus:
            raise ValueError(f'{self.title}: unexpected menu sequence {menus}')
        chapters = tuple((int(frame), int(chapter)) for frame, chapter in re.findall(
            r'^chapter (\d+) (\d+)$', trace, re.M))
        if chapters != self.chapters:
            raise ValueError(f'{self.title}: unexpected tutorial progression {chapters}')
        writes = [(int(f), int(i)) for f, i in re.findall(r'^save (\d+) (\d+)$', trace, re.M)]
        if writes != list(zip(self.saves, range(1, len(self.saves) + 1))):
            raise ValueError(f'{self.title}: unexpected saves {writes}')
        # A message can have several recipients. Count distinct emissions by
        # frame here. The engine trace comparison checks every delivery.
        events = dict.fromkeys((int(f), name) for f, name in re.findall(r'^message (\d+) (.+)$', trace, re.M)
                               if (int(f) > 2300 and name in WATCHED)
                               or name in ('Tutorial Ready', 'EnterZone', 'ExitZone', 'Exit Game', 'Deleted_All'))
        if tuple(events) != self.messages:
            raise ValueError(f'{self.title}: unexpected game messages {list(events)}')


ESC, ENTER = 1, 28
START, PAUSE, CONFIRM, DEAD, END, SCORE = 4158, 5084, 5448, 5719, 6688, 8324
MAIN, CREDITS, RANKING, OPTIONS, ENTRY, GRAPHICS, KEYS, SOUND = 929, 9044, 10319, 11034, 11359, 12929, 14652, 15442

SETTINGS = Replay('设置、排行榜、制作人员与取消退出', 2750, (
    (1300, 'M_Main_But_3'), (1390, 'M_Options_But_1'),
    (1440, 'M_Opt_Gra_ResButRight'), (1470, 'M_Opt_Gra_ResButLeft'),
    (1485, 'hover M_Opt_Graph_SynchField'), (1500, 'M_Opt_Gra_SynchYes'), (1570, 'M_Opt_Gra_Back'),
    (1650, 'M_Options_But_2'), (1700, 'M_Opt_Keys_Field1'), (1730, 17),
    (1750, 'hover M_Opt_Keys_Inv_Field'), (1770, 'M_Opt_Keys_Inv_Yes'), (1810, 'M_Opt_Keys_But_Back'),
    (1890, 'M_Options_But_3'), (1950, 'M_Opt_Sound_VolButLeft'), (1980, 'M_Opt_Sound_VolButLeft'),
    (2020, 'M_Opt_Sound_But_Back'), (2100, 'M_Options_But_Back'),
    (2190, 'M_Main_But_2'), (2240, 'M_Highscore_But_2'), (2280, 'M_Highscore_But_1'),
    (2320, 'M_Highscore_But_Back'), (2400, 'M_Main_But_4'), (2500, 'M_Credits_But_Back'),
    (2600, 'M_Main_But_5'), (2670, 'M_YesNo_But_No')),
    (OPTIONS, GRAPHICS, OPTIONS, KEYS, OPTIONS, SOUND, OPTIONS, MAIN, RANKING, MAIN, CREDITS,
     MAIN, CONFIRM, MAIN), (1571, 1811, 2020))

PAUSED = Replay('暂停、关闭云层、取消重开和退出、恢复', 3170, (
    (2050, ESC), (2130, 'M_Pause_But_2'), (2220, ESC), (2300, 'M_Pause_But_3'),
    (2370, 'M_Options_But_1'), (2440, 'hover M_Opt_Gra_CloudsField'), (2460, 'M_Opt_Gra_CloudsNo'),
    (2520, 'M_Opt_Gra_Back'), (2610, ESC), (2700, 'M_Pause_But_1'), (2780, 'M_YesNo_But_No'),
    (2860, 'M_Pause_But_4'), (2940, 'M_YesNo_But_No'), (3020, ESC)),
    (START, PAUSE, RANKING, PAUSE, OPTIONS, GRAPHICS, OPTIONS, PAUSE, CONFIRM, PAUSE, CONFIRM, PAUSE),
    (2520,), ((3021, 'BallNav activate'), (3022, 'Refresh')))

# The M0 host (libnmo c7115b7) schedules owners by activation bucket and
# priority. Keep exact delivery frames, including repeat hits and respawns.
FINISH = Replay('加命、加分、变身、四个检查点、结算与录入成绩', 4670, (
    (2050, ESC), (2200, ESC), (2320, ('P_Extra_Life_04', 0)), (2400, ('P_Extra_Point_01', 0)),
    (2480, ('PC_TwoFlames_01', 2)), (2590, ('P_Trafo_Stone_02', 1)), (2750, ('PC_TwoFlames_02', 2)),
    (2900, ('PC_TwoFlames_03', 2)), (3050, ('PC_TwoFlames_04', 2)), (3200, ('PE_Balloon_01', 0.35)),
    (3610, ENTER), (3680, ENTER), (3760, ENTER), (3910, 49), (3920, 50), (3930, 33), (3980, ENTER),
    (4100, 'M_Highscore_But_Back'), (4250, 'M_End_But_2'), (4350, ESC), (4500, 'M_End_But_3'), (4570, ESC)),
    (START, PAUSE, SCORE, ENTRY, RANKING, END, RANKING, END, OPTIONS, END), (3981,), (
        (2322, 'Life_Up'), (2404, 'Extrapoint_Hit'), (2404, 'Extrapoint'), (2486, 'Checkpoint reached'),
        (2590, 'Trafo'), (2748, 'BallNav activate'), (2748, 'Refresh'), (2781, 'Checkpoint reached'), (2902, 'Checkpoint reached'),
        (3123, 'Checkpoint reached'), (3132, 'last Checkpoint reached'), (3239, 'Level_Finish'),
        (3610, 'End Level')))

FALL = Replay('四次坠落、三次复活与游戏结束', 3650, (
    (2050, ESC), (2200, ESC), *((frame, ('Quader01', 0)) for frame in (2340, 2680, 3020, 3360))),
    (START, PAUSE, DEAD), (), (
        (2342, 'Ball Off'), (2413, 'Ball_Lightning'), (2601, 'BallNav activate'),
        (2681, 'Ball Off'), (2752, 'Ball_Lightning'), (2940, 'BallNav activate'),
        (3020, 'Ball Off'), (3091, 'Ball_Lightning'), (3279, 'BallNav activate'), (3363, 'Ball Off'), (3365, 'Game Over'), (3492, 'Dead')))

# Reference returns are scoped to one saved site, frame and observed input.
# The menu lookup runs before level objects exist. The two reset graphs use
# the empty reference cached by base.cmo even when SkyLayer is now present.
HIDE_GUID = '31d97d82-78d54d98'
SKY_GUID = '36691920-3b261630'


def teardown(sky_frame, hide_frame, node):
    return ((sky_frame, 'Gameplay.nmo', 3728, 40968, SKY_GUID, 'inactive-script'),
            (hide_frame, 'base.cmo', node, 40964, HIDE_GUID, 'unbound-SkyLayer'))


CLOUDS = Replay('主菜单关闭云层并保存设置', SETTINGS.frames,
                SETTINGS.inputs[:6] + ((1515, 'hover M_Opt_Gra_CloudsField'),
                                       (1530, 'M_Opt_Gra_CloudsNo')) + SETTINGS.inputs[6:],
                SETTINGS.menus, SETTINGS.saves,
                returns=((1571, 'Menu.nmo', 12015, 40964, HIDE_GUID, 'SkyLayer'),))

PAUSE_AGAIN = ((2050, ESC), (2200, ESC), (2450, ESC))
CONFIRMED = (START, PAUSE, PAUSE, CONFIRM, PAUSE)
RESTART = Replay('暂停后确认重开', 3400,
                 PAUSE_AGAIN + ((2530, 'M_Pause_But_1'), (2650, 'M_YesNo_But_Yes')), CONFIRMED,
                 messages=((2651, 'Reset Level'), (2693, 'Start Level'), (2694, 'Start Level'),
                           (2698, 'Refresh'), (2703, 'Ball_Lightning'), (2891, 'BallNav activate')),
                 returns=teardown(2683, 2693, 3325))
QUIT = Replay('暂停后确认退出并回到主菜单', 3200,
              PAUSE_AGAIN + ((2530, 'M_Pause_But_4'), (2650, 'M_YesNo_But_Yes')), CONFIRMED + (MAIN,),
              messages=((2651, 'Exit Level'), (2683, 'Exit Level'), (2704, 'Deleted_LoadID'),
                        (2705, 'Start Menu')), returns=teardown(2685, 2691, 2741))
RETRY = Replay('游戏结束后重试', 4700, FALL.inputs + ((3600, 'M_Dead_But_1'),), FALL.menus,
               messages=FALL.messages + ((3600, 'Reset Level'), (3642, 'Start Level'),
                                         (3643, 'Start Level'), (3647, 'Refresh'),
                                         (3652, 'Ball_Lightning'), (3840, 'BallNav activate')),
               returns=teardown(3632, 3642, 3325))

# Return directly from the ranking screen after the score has been saved.
RANKED = tuple(event for event in FINISH.inputs if event[0] <= 3980) + ((4350, ESC),)
RESULT = (START, PAUSE, SCORE, ENTRY, RANKING, END)
EXIT = Replay('结算后按 Esc 回到主菜单', 5200, RANKED + ((4570, ESC),), RESULT + (MAIN,), FINISH.saves,
              FINISH.messages + ((4570, 'Exit Level'), (4602, 'Exit Level'), (4623, 'Deleted_LoadID'),
                                 (4624, 'Start Menu')), teardown(4604, 4610, 2741))
ADVANCE = Replay('结算后进入第三关', 5500, RANKED + ((4570, 'M_End_But_5'),), RESULT, FINISH.saves,
                 FINISH.messages + ((4570, 'Next Level'), (4602, 'Exit Level'), (4623, 'Deleted_LoadID'),
                                    (4727, 'Start Level'), (4728, 'Start Level'), (4732, 'Refresh'),
                                    (4737, 'Ball_Lightning'), (4925, 'BallNav activate')),
                 teardown(4604, 4610, 2741))

GAMEPLAY = (PAUSED, FINISH, FALL, RETRY, RESTART, QUIT, EXIT, ADVANCE)
WATCHED = {name for case in GAMEPLAY for _, name in case.messages}

RELOAD = Replay('存档重读', 1370, ((1300, 'M_Main_But_3'),), (OPTIONS,))


UP, DOWN, LEFT, RIGHT = 200, 208, 203, 205


def taps(frame, *keys):
    return tuple((frame + 30 * offset, key) for offset, key in enumerate(keys))


RESUME = PAUSE_AGAIN[:2]
READY = ((2370, 'Tutorial Ready'), (2371, 'Ball_Lightning'), (2559, 'BallNav activate'))
INTRO = RESUME + ((2370, ENTER), (2520, ENTER), (2670, ENTER))
FIRST_CHAPTERS = ((570, 0), (2402, 1), (2552, 2), (2702, 3))
TUTORIAL = Replay('教程逐章操作、两次变身、加分与检查点', 9200, INTRO + (
    *taps(2880, 57, UP, DOWN, LEFT, RIGHT, 16, 42), *taps(3220, UP, DOWN, LEFT, RIGHT),
    (3480, ('Tut_KeyEnd', 0)), (3700, ENTER), (3830, ('Tut_ExtraLife', 0)), (4020, ENTER),
    (4300, ENTER), (4430, ('Tut_SteinTrafo', 0)), (4620, ENTER), (5050, ('Tut_Rampe', 0)),
    (5250, ENTER), (5500, ('Tut_HolzTrafo', 0)), (5800, ENTER), (6200, ('Tut_ExtraPoint', 0)),
    (6500, ENTER), (6900, ('Tut_Checkpoint', 0)), (7300, ENTER), (7890, ENTER), (8470, ENTER)),
    (START, PAUSE), messages=READY + (
        (3841, 'Life_Up'), (4430, 'Trafo'), (4588, 'BallNav activate'), (4588, 'Refresh'),
        (5500, 'Trafo'), (5658, 'BallNav activate'), (5658, 'Refresh'), (6223, 'Extrapoint_Hit'),
        *((f, 'Extrapoint') for f in (6223, 6332, 6334, 6336, 6340, 6346, 6349)),
        (6965, 'Checkpoint reached')),
    chapters=FIRST_CHAPTERS + ((3087, 4), (3872, 5), (4467, 6), (5532, 7), (6237, 8), (6942, 9), (7332, 10)))
CAMERA = Replay('教程按住修饰键并向左右旋转', 4050, INTRO + (
    (2830, 'down 42'), (2850, LEFT), (2930, RIGHT), (3000, 'up 42'),
    (3030, 'down 57'), (3060, LEFT), (3160, RIGHT), (3220, 'up 57'),
    (3270, ('Tut_KeyEnd', 0)), (3490, 16)), (START, PAUSE), messages=READY,
    chapters=FIRST_CHAPTERS + ((3347, 4),))
SKIP = Replay('按 Q 退出教程', 3150, RESUME + ((2370, 16),), (START, PAUSE),
              messages=READY, chapters=((570, 0),))
TIMEOUT = Replay('等待教程超时', 6700, RESUME, (START, PAUSE),
                 messages=((3283, 'Tutorial Ready'), (3284, 'Ball_Lightning'), (3472, 'BallNav activate')),
                 chapters=((570, 0),))

NAV = Replay('键盘选关、图像设置与退出确认', 4650, (
    *taps(1300, DOWN, UP, ENTER), *taps(1550, DOWN, UP, ESC), *taps(1800, DOWN, DOWN, ENTER),
    *taps(2050, DOWN, UP, ENTER), *taps(2300, RIGHT, LEFT, DOWN, UP, ESC),
    *taps(2600, ESC, ESC, LEFT, RIGHT, ESC), (2880, 'M_Main_But_4'), (4460, ENTER)),
    (START, MAIN, OPTIONS, GRAPHICS, OPTIONS, MAIN, CONFIRM, MAIN, CREDITS, MAIN))
AUDIO = Replay('按键、音量与排行榜键盘导航', 3400, (
    (1300, 'M_Main_But_3'), (1390, 'M_Options_But_2'),
    *taps(1500, DOWN, UP, *([DOWN] * 7), LEFT, RIGHT, *([UP] * 6), ESC),
    (2220, 'M_Options_But_3'), *taps(2320, LEFT, RIGHT, RIGHT, RIGHT, LEFT, LEFT, RIGHT, DOWN, UP, ESC),
    (2750, ESC), (2900, 'M_Main_But_2'), *taps(3050, RIGHT, LEFT, ENTER, ESC)),
    (OPTIONS, KEYS, OPTIONS, SOUND, OPTIONS, MAIN, RANKING, MAIN, CONFIRM))
CANCEL = Replay('取消按键设置', 2600, (
    (1300, 'M_Main_But_3'), (1430, 'M_Options_But_2'), *taps(1560, *([DOWN] * 8), *([UP] * 8), ENTER),
    (2160, ESC), (2250, ESC), (2390, ESC)), (OPTIONS, KEYS, OPTIONS, MAIN))
DEFAULTS = Replay('选择原有同步、云层与反转设置', 2200, (
    (1300, 'M_Main_But_3'), (1400, 'M_Options_But_1'), (1450, 'hover M_Opt_Graph_SynchField'),
    (1470, 'M_Opt_Gra_SynchNo'), (1520, 'hover M_Opt_Gra_CloudsField'), (1540, 'M_Opt_Gra_CloudsYes'),
    (1600, 'M_Opt_Gra_Back'), (1700, 'M_Options_But_2'), (1810, 'hover M_Opt_Keys_Inv_Field'),
    (1850, 'M_Opt_Keys_Inv_No'), (1900, 'M_Opt_Keys_But_Back'), (2000, ESC)),
    (OPTIONS, GRAPHICS, OPTIONS, KEYS, OPTIONS, MAIN))
WRAP = Replay('菜单首尾循环导航', 2360, (
    (1300, UP), (1350, DOWN), (1410, UP), (1460, DOWN), (1550, 'M_Main_But_3'), (1650, UP),
    (1720, DOWN), (1810, 'M_Options_But_1'), (1900, UP), (1980, DOWN), (2060, ENTER),
    (2130, ESC), (2210, ESC)), (OPTIONS, GRAPHICS, OPTIONS, MAIN))
FIELDS = Replay('返回选关并逐个点选六个按键栏', 3300, (
    (1300, 'M_Main_But_1'), (1400, 'M_Start_But_Back'), (1500, 'M_Main_But_3'), (1600, 'M_Options_But_2'),
    *((1700 + 100 * i, f'M_Opt_Keys_Field{1 + i // 2}') for i in range(12)),
    (2900, 'M_Opt_Keys_But_Back'), (3000, 'M_Options_But_Back')), (START, MAIN, OPTIONS, KEYS, OPTIONS, MAIN))
ROLL = Replay('等待制作人员名单滚动后退出', 21900, ((1300, 'M_Main_But_4'), (21600, ESC)), (CREDITS, MAIN))
ZONE = Replay('进入额外关卡选择界面后返回', 2280, ((1650, ESC), (1980, ESC)), (START, 16200, MAIN, CONFIRM),
              messages=((1421, 'EnterZone'), (1656, 'ExitZone')),
              returns=tuple((f, 'Sound.nmo', 1256, 40968, '5bde0e45-2e2107d5', 'Music_thunder')
                            for f in (1422, 1423)))

KEYS_PAUSE = Replay('键盘切换暂停菜单与恢复游戏', 3250, (
    (2050, ESC), *taps(2150, DOWN, UP, ENTER, LEFT, RIGHT, ESC),
    *taps(2450, ESC, UP, DOWN, LEFT, RIGHT, 42, 57, 61, 2, 3, 4)),
    (START, PAUSE, PAUSE), messages=((2451, 'BallNav activate'), (2452, 'Refresh')))
BACK = Replay('点击暂停菜单返回按钮', 2980, RESUME + (
    (2420, ESC), (2480, UP), (2550, DOWN), (2650, 'M_Pause_But_Back')),
    (START, PAUSE, PAUSE), messages=((2651, 'BallNav activate'), (2652, 'Refresh')))
GAME_OVER = Replay('游戏结束后键盘返回主菜单', 4350, FALL.inputs + (
    *taps(3580, DOWN, UP, DOWN, ENTER), (3870, ESC)), FALL.menus + (MAIN, CONFIRM),
    messages=FALL.messages + ((3670, 'Exit Level'), (3702, 'Exit Level'), (3723, 'Deleted_LoadID'),
                              (3724, 'Start Menu')), returns=teardown(3704, 3710, 2741))
TRANSFORM = Replay('第二关纸球变身', 4250, RESUME + (
    *taps(2360, 61, 61, 61, 2, 3, 4), (2600, ('P_Trafo_Paper_01', 1)), (3000, ('P_Trafo_Stone_02', 1)),
    (3400, ('P_Trafo_Wood_01', 1)), (3800, ('P_Trafo_Paper_02', 1))),
    (START, PAUSE), messages=((3800, 'Trafo'), (3958, 'BallNav activate'), (3958, 'Refresh')))

BALLOON = FINISH.inputs[:10]
AUTO_FINISH = FINISH.messages[:-1] + ((3866, 'End Level'),)
SLOW = Replay('完整计分动画、存档并进入第三关', 6150, BALLOON + (
    (4800, ESC), (4900, ENTER), (5100, ESC), *taps(5300, DOWN, UP, ENTER, LEFT, RIGHT, ENTER)),
    RESULT, (4901,), AUTO_FINISH + ((5360, 'Next Level'), (5392, 'Exit Level'), (5413, 'Deleted_LoadID'),
                                   (5517, 'Start Level'), (5518, 'Start Level'), (5522, 'Refresh'),
                                   (5527, 'Ball_Lightning'), (5715, 'BallNav activate')),
    teardown(5394, 5400, 2741))
END_EXIT = Replay('结算后取消重开并点击退出', 4900, RANKED[:-1] + (
    (4140, 'M_Highscore_But_Back'), (4260, 'M_End_But_1'), (4370, 'M_YesNo_But_No'), (4480, 'M_End_But_4')),
    RESULT + (CONFIRM, END, MAIN), FINISH.saves, FINISH.messages + (
        (4480, 'Exit Level'), (4512, 'Exit Level'), (4533, 'Deleted_LoadID'), (4534, 'Start Menu')),
    teardown(4514, 4520, 2741))


def restart_after_score(title, frames, inputs, saved, reset):
    return Replay(title, frames, BALLOON + inputs, RESULT + (CONFIRM, END), (saved,), AUTO_FINISH + (
        (reset, 'Reset Level'), (reset + 42, 'Start Level'), (reset + 43, 'Start Level'),
        (reset + 47, 'Refresh'), (reset + 52, 'Ball_Lightning'), (reset + 240, 'BallNav activate')),
        teardown(reset + 32, reset + 42, 3325))


END_RESTART = restart_after_score('空格跳过计分并重开', 5110, (
    (3900, 57), (3950, ESC), (4020, ENTER), (4090, ENTER), (4140, ESC), (4410, 'M_End_But_1'),
    (4530, 'M_YesNo_But_Yes')), 4091, 4531)
FAST_RESTART = restart_after_score('Esc 跳过计分并重开', 5160, (
    (3900, ESC), (3950, 57), (4070, ENTER), (4160, ENTER), (4240, ESC), (4400, 'M_End_But_1'),
    (4540, 'M_YesNo_But_Yes')), 4161, 4541)

VOLUME_EXIT = Replay('音量调至两端并确认退出游戏', 2990, (
    (1300, 'M_Main_But_3'), (1400, 'M_Options_But_3'),
    *((1500 + 30 * i, 'M_Opt_Sound_VolButLeft') for i in range(12)),
    *((1880 + 30 * i, 'M_Opt_Sound_VolButRight') for i in range(12)),
    (2300, 'M_Opt_Sound_But_Back'), (2420, ESC), (2550, 'M_Main_But_5'), (2700, 'M_YesNo_But_Yes')),
    (OPTIONS, SOUND, OPTIONS, MAIN, CONFIRM, MAIN), messages=((2701, 'Exit Game'),))
PRACTICE = Replay('Godmode 按键施力、加命与直接过关', 3350, RESUME + (
    (2310, 2), (2420, 3), (2600, 4)), (START, PAUSE, SCORE),
    messages=((2420, 'Life_Up'), (2600, 'Level_Finish'), (3227, 'End Level')))
DEBUG = Replay('调试模式切换渲染、系统与关卡信息后按 F12', 3100, RESUME + (
    (2320, 59), (2410, 60), (2500, 61), (2610, 61), (2700, 60), (2800, 59), (2890, 88)), (START, PAUSE))

# Use saved link IDs for paths that leave the same top-level menu active.
# Require both engines to execute these transitions, even if they agree on a no-op.
REQUIRED_LINKS = {
    VOLUME_EXIT: {'Menu.nmo': {14836, 14846}},
    PRACTICE: {'Gameplay.nmo': {1802, 1821, 1822, 5973, 6010}},
    DEBUG: {'base.cmo': {1369, 6123, 5584, 5592, 5625}, 'Gameplay.nmo': {4813, 4814, 4816, 4809}},
    ROLL: {'Menu.nmo': {9011, 9016, 9017, 9003}},
    TIMEOUT: {'Gameplay.nmo': {9534}},
    SKIP: {'Gameplay.nmo': {9548, 9549, 9550}},
    SLOW: {'Menu.nmo': {8077, 8079}},
    TRANSFORM: {'Gameplay.nmo': {235, 405}},
    END_RESTART: {'Menu.nmo': {8026}},
    FAST_RESTART: {'Menu.nmo': {7944}},
}


def check_links(case, fired):
    for name, links, reason in FORBIDDEN_LINKS.get(case, ()):
        if unexpected := links & fired.get(name, set()):
            raise ValueError(f'{case.title}: {reason}: {sorted(unexpected)}')
    for name, required in REQUIRED_LINKS.get(case, HOST_LINKS.get(case, PROJECT_LINKS.get(case, {}))).items():
        absent = required - fired.get(name, set())
        if absent:
            raise ValueError(f'{case.title}: missing {name} links {sorted(absent)}')


EXTENDED = {
    'debug': (DEBUG,),
    'practice': (PRACTICE,),
    'tutorial': (TUTORIAL, CAMERA, SKIP, TIMEOUT),
    'menu': (NAV, AUDIO, CANCEL, DEFAULTS, WRAP, FIELDS, ROLL, VOLUME_EXIT),
    'zone': (ZONE,),
    'gameplay': (KEYS_PAUSE, BACK, GAME_OVER, TRANSFORM, SLOW, END_EXIT, END_RESTART, FAST_RESTART),
}


# Extra project runs are separate from EXTENDED so a new run can recover
# the previous coverage set without relying on a checked-in report.
HOLD_NAV = Replay('跨选关、确认和设置菜单松键', 2250, (
    (1300, 'down 28'), (1350, 'up 28'), (1410, 'down 1'), (1460, 'up 1'),
    (1510, 'down 1'), (1560, 'up 1'), (1610, 'down 1'), (1660, 'up 1'),
    (1710, 'M_Main_But_3'), (1790, 'down 28'), (1840, 'up 28'), (1920, 'down 1'),
    (1960, 'up 1'), (2020, 'down 1'), (2070, 'up 1')),
    (START, MAIN, CONFIRM, MAIN, OPTIONS, GRAPHICS, OPTIONS, MAIN))
HOLD_RANK = Replay('排行榜与确认窗口松开回车', 2200, (
    (1300, DOWN), (1350, 'down 28'), (1380, 'up 28'), (1460, 'down 28'), (1510, 'up 28'),
    (1600, DOWN), (1650, DOWN), (1700, DOWN), (1750, 'down 28'), (1790, 'up 28'),
    (1900, 'down 28'), (1940, 'up 28')), (RANKING, MAIN, CONFIRM, MAIN))
HOLD_KEYS = Replay('进入按键设置时松开回车', 2200, (
    (1300, 'M_Main_But_3'), (1400, DOWN), (1450, 'down 28'), (1500, 'up 28'),
    (1600, 'down 1'), (1650, 'up 1'), (1730, ESC), (1850, ESC), (1940, 'down 28'), (1990, 'up 28')),
    (OPTIONS, KEYS, OPTIONS, MAIN, CONFIRM, MAIN))
HOLD_SCORE = Replay('结算界面依次松开回车、Esc 和空格', 4560, BALLOON + (
    (3800, 'down 28'), (3805, 'down 1'), (3810, 'down 57'), (3940, 'up 28'),
    (3945, 'up 1'), (3950, 'up 57'), (4100, ENTER), (4220, ENTER), (4300, ENTER)),
    RESULT[:-1], (4301,), FINISH.messages[:-1] + ((3800, 'End Level'),))

LEGACY = Replay('十二关存档补建第 13 至 20 关', 1550, ((1300, 'M_Main_But_2'),), (RANKING,), (580,))
PARTIAL = Replay('只有第 13 关附加表时读取后续关卡', 1550, LEGACY.inputs, LEGACY.menus)
READONLY = Replay('十二关存档升级时拒绝写入', 1550, LEGACY.inputs, LEGACY.menus)
EVALUATION = Replay('试用标志与版本文字', 1550, ((1300, 'M_Main_But_1'),), (START,))
TRIAL = Replay('三关配置与缺少对应天空贴图', 1550, EVALUATION.inputs, EVALUATION.menus)

TUTORIAL_FALL = Replay('教程移动时收到 Ball Off', 3600, INTRO + ((2920, 'fall Ball_Off'),),
                       (START, PAUSE), messages=READY + ((2920, 'Ball Off'),),
                       chapters=FIRST_CHAPTERS + ((2990, 4),))
RAMP = Replay('教程先变回木球再到坡道', 7350, tuple(e for e in TUTORIAL.inputs if e[0] < 4400) + (
    (4420, ('Tut_Rampe', 0)), (4650, ('Tut_SteinTrafo', 0)), (4940, ENTER),
    (5200, ('Tut_HolzTrafo', 0)), (5490, ('Tut_Rampe', 0)), (5750, ENTER),
    (6040, ('Tut_Checkpoint', 0)), (6240, ('Tut_ExtraPoint', 0)), (6480, ENTER),
    (6730, ('Tut_Checkpoint', 0)), (7000, ENTER)), (START, PAUSE),
    messages=READY + ((3841, 'Life_Up'), (4650, 'Trafo'), (4808, 'BallNav activate'), (4808, 'Refresh'),
                      (5200, 'Trafo'), (5358, 'BallNav activate'), (5358, 'Refresh'), (6065, 'Checkpoint reached')),
    chapters=FIRST_CHAPTERS + ((3087, 4), (3872, 5), (4687, 6), (5498, 7), (6282, 8), (6767, 9)))


def contacts(start, ball):
    surfaces = ('A01_Floor_01', 'A01_Wood_01', 'A03_Rail_01', 'A4_Inv_Coll', 'P_Ball_Wood_MF')
    return tuple((start + 100 * index + offset, f'{event} {ball},{surface}')
                 for index, surface in enumerate(surfaces)
                 for offset, event in ((0, 'touch'), (5, 'hit'), (42, 'separate')))


WOOD = Replay('木球接触、碰撞和分离', 3000, RESUME + contacts(2320, 'Ball_Wood'), (START, PAUSE))
PAPER_START = RESUME + ((2400, ('P_Trafo_Paper_02', 1)),)
PAPER = Replay('纸球接触、碰撞和分离', 3480, PAPER_START + contacts(2790, 'Ball_Paper'),
               (START, PAUSE), messages=((2400, 'Trafo'), (2558, 'BallNav activate'), (2558, 'Refresh')))
RESPAWN = Replay('纸球坠落复活、变石球再变木球', 4000, PAPER_START + (
    (2710, ('Quader01', 0)), (3210, ('P_Trafo_Stone_01', 1)), (3610, ('P_Trafo_Wood_01', 1))),
    (START, PAUSE), messages=PAPER.messages + (
        (2710, 'Ball Off'), (2781, 'Ball_Lightning'), (2969, 'BallNav activate'),
        (3210, 'Trafo'), (3368, 'BallNav activate'), (3368, 'Refresh'),
        (3610, 'Trafo'), (3768, 'BallNav activate'), (3768, 'Refresh')))
FINALE = Replay('第十二关七个检查点、终点动画和结算', 8250, RESUME + (
    *((2350 + 200 * i, (f'PC_TwoFlames_{i+1:02}', 2)) for i in range(7)),
    (3750, ('PE_Balloon_01', 0.35))), (START, PAUSE, SCORE, END),
    messages=(*((f, 'Checkpoint reached') for f in (2403, 2615, 2836, 2957, 3178, 3399, 3620)),
              (3629, 'last Checkpoint reached'), (3783, 'Level_Finish'), (5223, 'End Level')))

HOST_CASES = {
    'menu': (HOLD_NAV, HOLD_RANK, HOLD_KEYS, LEGACY, PARTIAL),
    'readonly': (READONLY,),
    'evaluation': (EVALUATION,),
    'trial': (TRIAL,),
    'tutorial': (TUTORIAL_FALL, RAMP),
    'physics': (WOOD, PAPER, RESPAWN),
    'gameplay': (HOLD_SCORE,),
    'finale': (FINALE,),
}

HOST_LINKS = {
    HOLD_NAV: {'Menu.nmo': {605, 3031, 5233, 10769}},
    HOLD_RANK: {'Menu.nmo': {567, 5195, 10274}},
    HOLD_KEYS: {'Menu.nmo': {14025}},
    HOLD_SCORE: {'Menu.nmo': {6718, 6759, 6800}},
    LEGACY: {'Menu.nmo': {*range(2446, 2455), 2457, 2458}},
    PARTIAL: {'Menu.nmo': {2368}},
    READONLY: {'Menu.nmo': {2459}},
    EVALUATION: {'base.cmo': {2206, 2212}},
    TRIAL: {'Menu.nmo': {2265, 2270}, 'MenuLevel.nmo': {319, 332}},
    TUTORIAL_FALL: {'Gameplay.nmo': {8913}},
    RAMP: {'Gameplay.nmo': {7102, 7408}},
    WOOD: {'Sound.nmo': {168, 213, 303, 354, *range(544, 550)}},
    PAPER: {'Sound.nmo': {474, 477}},
    RESPAWN: {'Gameplay.nmo': {474, 810, 811, 812, 867, 2466}},
    FINALE: {'PE_Balloon.nmo': {1530}, 'Gameplay.nmo': {10769}, 'base.cmo': {3949, 4039, 4043}},
}


# Only use project startup, host events and player data here. Do not call
# individual graphs. Keep the earlier replay suites intact as a baseline.
EDITOR = Replay('编辑器启动，缺少 Gravity', 1600, ((1300, ENTER),), (),
                returns=((1, 'base.cmo', 851, 40968, '4c6513e9-20e11177', 'missing-Gravity'),))
INSTALLED = Replay('编辑器启动，Gravity 指向工程根目录', 1800, EVALUATION.inputs, (START,))
REJECT_FIRST = Replay('启动时拒绝首次屏幕切换', 1600, EDITOR.inputs, ())
REJECT_SECOND = Replay('启动时拒绝第二次屏幕切换', 1600, EDITOR.inputs, ())
# On an empty database Load stops at the first missing table. In parallel
# the editor's registration graph creates the original twelve-level profile.
CREATE_PROFILE = Replay('编辑器空档启动，外部请求注册十二关成绩、解锁表和选项', 1300,
                        ((1, 'host database'),), (), (16,))
DUPLICATE_PROFILE = Replay('编辑器已有存档，自动加载后首表重复注册被拒', 1800,
                           ((1, 'host database'), *INSTALLED.inputs), (START,))
EARLY_STOP = (EDITOR, REJECT_FIRST, REJECT_SECOND, CREATE_PROFILE)


def reloads(case):
    if case == CREATE_PROFILE:
        return LEGACY, RELOAD
    return (RELOAD,) if case and case.saves else ()


REJECT_CHANGE = Replay('拒绝图像设置中的分辨率切换', 1800,
                       SETTINGS.inputs[:3] + ((1570, 'M_Opt_Gra_Back'),), (OPTIONS, GRAPHICS))
NO_WRITE = Replay('开启同步后拒绝保存设置', 1900, SETTINGS.inputs[:7], (OPTIONS, GRAPHICS))
REOPEN = Replay('保存后重开图像与按键菜单', 2600, CLOUDS.inputs[:15] + (
    (1900, 'M_Options_But_1'), (2020, 'M_Opt_Gra_Back'), (2160, 'M_Options_But_2')),
    (OPTIONS, GRAPHICS, OPTIONS, KEYS) * 2, (1571, 1811), returns=CLOUDS.returns)
ODD_VOLUME = Replay('读入 53% 音量并向两侧调整', 2260, (
    (1300, 'M_Main_But_3'), (1400, 'M_Options_But_3'), (1530, LEFT), (1700, RIGHT), (1810, LEFT)),
    (OPTIONS, SOUND))
NO_MOVIE = Replay('片头视频不可读，改用图片', 1560, EVALUATION.inputs, (START,))
NO_MEDIA = Replay('片头资源、天空贴图和第十二关音乐不可读', 2600, RESUME, (START, PAUSE))
NO_TEXT = Replay('教程文本不可读', 2650, RESUME, (START, PAUSE), chapters=((570, 0),))
HIDDEN_ASSETS = {NO_MOVIE: r'atari\.avi$', NO_MEDIA: r'atari|sky_|music', NO_TEXT: r'Tutorial.*\.txt$'}

MENU_HELD = Replay('进入选关时按住 Esc，进入设置时按住回车', 1960, (
    (1300, ENTER), (1301, 'down 1'), (1380, 'up 1'), (1460, ESC),
    (1620, 'M_Main_But_3'), (1621, 'down 28'), (1680, 'up 28')),
    (START, CONFIRM, MAIN, OPTIONS, OPTIONS))
CREDITS_ESC = Replay('名单启动时按住 Esc', 1700, (
    (1300, 'M_Main_But_4'), (1301, 'down 1'), (1370, 'up 1')), (CREDITS, CONFIRM))
CREDITS_TEXT = Replay('名单启动时松开回车，再输入 gravity', 2350, (
    (1300, 'M_Main_But_4'), (1301, 'down 28'), (1370, 'up 28'),
    *taps(1460, 34, 19, 30, 47, 23, 20, 21), (1950, ESC)), (CREDITS, CREDITS, MAIN))
KEYS_HELD = Replay('进入按键设置后先后松开上下键', 2100, (
    (1300, 'M_Main_But_3'), (1400, 'M_Options_But_2'), (1401, 'down 200'), (1402, 'down 208'),
    (1500, 'up 200'), (1501, 'up 208')), (OPTIONS, KEYS))
ZONE_HELD = Replay('附加关卡选择时松开 Esc', ZONE.frames, (
    (1430, 'down 1'), (1580, 'up 1'), *ZONE.inputs), ZONE.menus, messages=ZONE.messages, returns=ZONE.returns)
ROTATE = Replay('暂停时松开回车和 Esc，恢复后切换镜头方向', 3010, (
    (2045, 'down 28'), (2050, 'down 1'), (2160, 'up 28'), (2165, 'up 1'),
    (2195, 'down 203'), (2196, 'down 205'), (2200, ESC), (2260, 'up 203'), (2261, 'up 205'),
    (2300, 'down 203'), (2301, 'down 205'), (2320, 'down 42'), (2400, 'up 203'),
    (2401, 'up 205'), (2450, 'up 42')), (START, PAUSE))
DEAD_BACK = Replay('死亡时按住回车和 Esc，点击返回主菜单', 4250, FALL.inputs + (
    (3430, 'down 28'), (3431, 'down 1'), (3550, 'up 28'), (3551, 'up 1'), (3670, 'M_Dead_But_2')),
    FALL.menus + (MAIN,), messages=GAME_OVER.messages, returns=GAME_OVER.returns)
END_HELD = Replay('从录入到排行榜和结算菜单松键', 4800, RANKED[:-1] + (
    (3981, 'down 1'), (4050, 'up 1'), (4350, ESC), (4351, 'down 1'), (4352, 'down 28'),
    (4480, 'up 1'), (4481, 'up 28')), RESULT, FINISH.saves, FINISH.messages)
SCORE_SPACE = Replay('计分等待时松开空格', 4650, BALLOON + ((4000, 'down 57'), (4080, 'up 57')),
                     RESULT[:4], messages=AUTO_FINISH)
SCORE_WAIT = Replay('计分与录入时松开回车，等待结算超时', 7100, BALLOON + (
    (4000, 'down 28'), (4080, 'up 28'), (4256, 'down 28'), (4330, 'up 28')),
    RESULT[:4], messages=AUTO_FINISH)
LOCKED_SCORE = Replay('未进前十，计分时松开 Esc，拒绝更新进度', 4660, BALLOON + (
    (4000, 'down 1'), (4080, 'up 1')), RESULT[:3], messages=AUTO_FINISH)

SOUND_EVENTS = Replay('声音宿主恢复播放，末检查点后收到坠落消息', 3850, (
    *RESUME, (2201, 'sound Unpause_Level'), *BALLOON[2:9], (3150, 'sound Ball_Off')),
    (START, PAUSE), messages=FINISH.messages[:-2] + ((3150, 'Ball Off'),))


def impacts(start, material):
    return tuple((start + 31 * i, f'hit Ball_{material}_piece{n:02},A01_Floor_01')
                 for i, n in enumerate((1, 4, 7)))


PIECES = Replay('两次变身后碎片撞地、两次拾取加分和连续撞击', 5300, (
    *RESUME, (2350, ('P_Trafo_Stone_01', 1)), *impacts(2510, 'Wood'),
    (2850, ('P_Trafo_Wood_01', 1)), *impacts(3010, 'Stone'),
    (3400, ('P_Extra_Point_01', 0)), (3900, ('P_Extra_Point_08', 0)),
    *((4200 + 65 * k, 'hit Ball_Wood,' + surface)
      for k, surface in enumerate(('A01_Floor_01', 'A03_Rail_01') * 4))),
    (START, PAUSE), messages=(
        (2350, 'Trafo'), (2508, 'BallNav activate'), (2508, 'Refresh'),
        (2850, 'Trafo'), (3008, 'BallNav activate'), (3008, 'Refresh'),
        (3424, 'Extrapoint_Hit'), *((f, 'Extrapoint') for f in (3424, 3533, 3535, 3536, 3541, 3546, 3550)),
        (3900, 'Extrapoint_Hit'), *((f, 'Extrapoint') for f in (3900, 4009, 4011, 4013, 4016, 4022, 4026))))

PAPER_FLAP = Replay('挡板碰撞、纸球换回木球并等待碎片淡出', 5050, RESUME + (
    (2360, 'hit Floor_Stopper,A01_Floor_01'), (2410, 'hit Floor_Stopper,A03_Rail_01'),
    (2510, 'hit Floor_Stopper,A01_Wood_01'), (2680, ('P_Trafo_Paper_02', 1)),
    (3080, ('P_Trafo_Wood_01', 1))), (START, PAUSE), messages=(
        (2680, 'Trafo'), (2838, 'BallNav activate'), (2838, 'Refresh'),
        (3080, 'Trafo'), (3238, 'BallNav activate'), (3238, 'Refresh')))

CHAPTER_KEYS = Replay('教程四个监听窗口按 Esc 并恢复游戏', 7790, tuple(sorted((
    *TUTORIAL.inputs[:-2], (2450, ESC), (2580, ESC), (2630, ESC), (3900, ESC), (3960, ESC),
    (7220, ESC), (7280, ESC)))), (START, PAUSE, PAUSE, PAUSE, PAUSE), chapters=TUTORIAL.chapters,
    messages=tuple(sorted((*TUTORIAL.messages, (2631, 'BallNav activate'), (2632, 'Refresh'),
                           (3961, 'BallNav activate'), (3962, 'Refresh'), (7281, 'BallNav activate'),
                           (7282, 'Refresh')), key=lambda event: event[0])),
    returns=tuple((frame, 'Sound.nmo', 1184, 40968, '6050252f-3aa82d40', 'Phys_FloorStopper')
                  for frame in (2632, 3962, 7282)))
DOME = Replay('第三关木球与穹顶连续碰撞', 3040, RESUME + (
    (2330, ('P_Dome_01', 0)), *((frame, 'hit Ball_Wood,P_Dome_MF') for frame in (2460, 2550, 2640))),
    (START, PAUSE))
SWING = Replay('第八关依次进入四个区段，等待摆锤往复', 6200, RESUME + tuple(
    (2450 + 600 * i, (f'PC_TwoFlames_{i+1:02}', 2)) for i in range(4)), (START, PAUSE),
    messages=(*((f, 'Checkpoint reached') for f in (2471, 3083, 3704, 4325)),
              (4334, 'last Checkpoint reached')))
HINGE = Replay('第二关变石球后逐段经过吊桥', 4360, BALLOON[:6] + tuple(
    event for i in range(4) for event in ((2730 + i * 355, (f'PC_TwoFlames_{i+1:02}', 2)),
                                          (2880 + i * 355, ('P_Modul_29_01', 0)))),
    (START, PAUSE), messages=FINISH.messages[:7] + (
        (3117, 'Checkpoint reached'), (3538, 'Checkpoint reached'),
        (3859, 'Checkpoint reached'), (3868, 'last Checkpoint reached')))
FANS = Replay('末检查点后经过风扇并移出声音范围', 5340, BALLOON[:9] + (
    *((3250 + 170 * i, (f'P_Modul_18_{i+3:02}', 0)) for i in range(9)),
    (4870, ('PC_TwoFlames_04', 2))), (START, PAUSE), messages=FINISH.messages[:-2])
OBSTACLES = Replay('障碍球跌出场景，过首个检查点后拾取加分', 3350, RESUME + (
    (2320, 'drop P_Ball_Paper_MF'), (2460, 'drop P_Ball_Wood_MF'),
    (2600, ('PC_TwoFlames_01', 2)), (2740, ('P_Extra_Point_06', 0))),
    (START, PAUSE), messages=((2666, 'Checkpoint reached'),
                             (2758, 'Extrapoint_Hit'), (2758, 'Extrapoint'),
                             (2761, 'Extrapoint_Hit'), (2761, 'Extrapoint'),
                             *((f, 'Extrapoint') for f in
                               (2865, 2866, 2867, 2870, 2872, 2873, 2878, 2880, 2883, 2887))))


def held_resume(frame):
    # Keep Esc down through resume. Its release clears Was In Pause Menu.
    return ((frame, 'down 1'), (frame + 50, 'down 28'), (frame + 65, 'up 28'), (frame + 75, 'up 1'))


def tutorial_returns(*frames):
    return tuple((f, 'Sound.nmo', 1184, 40968, '6050252f-3aa82d40', 'Phys_FloorStopper') for f in frames)


# Finish the first physics prompt at 7100, before the second listener
# opens. Otherwise the first listener consumes the shared pause flag.
HELD_RETURN = Replay('教程按住回车恢复、分开两次物理提示', 7780, tuple(sorted((
    *held_resume(2050), *TUTORIAL.inputs[2:-2], *held_resume(2580), *held_resume(3900),
    (7100, ENTER), *held_resume(7220)))), CHAPTER_KEYS.menus, chapters=TUTORIAL.chapters,
    messages=tuple(sorted((*TUTORIAL.messages, *((frame + i, msg) for frame in (2631, 3951, 7271)
                          for i, msg in enumerate(('BallNav activate', 'Refresh')))), key=lambda item: item[0])),
    returns=tutorial_returns(2632, 3952, 7272))
POINTER_RETURN = Replay('教程按住 Q 点击返回、旋转提示恢复后松开回车', 2800, (
    (2050, 'down 1'), (2110, 'down 16'), (2140, 'M_Pause_But_Back'), (2160, 'up 16'), (2170, 'up 1'),
    (2370, ENTER), (2500, 'down 1'), (2560, 'M_Pause_But_Back'), (2600, 'down 28'),
    (2615, 'up 28'), (2625, 'up 1')), (START, PAUSE, PAUSE), chapters=FIRST_CHAPTERS[:2],
    messages=READY + ((2601, 'BallNav activate'), (2602, 'Refresh')), returns=tutorial_returns(2602))


def approach():
    for frame, action in TUTORIAL.inputs:
        if frame >= 7300:
            break
        if frame in (3830, 4430, 6200, 6900):
            # Enter the outer XZ range first, leaving the camera active.
            yield frame, (*action, 12)
            frame += 60
        yield frame, action


APPROACH = Replay('教程分段接近生命、石球、加分与检查点', 7200, tuple(approach()), (START, PAUSE),
    messages=READY + ((3892, 'Life_Up'), (4490, 'Trafo'), (4648, 'BallNav activate'), (4648, 'Refresh'),
                      (5500, 'Trafo'), (5658, 'BallNav activate'), (5658, 'Refresh'), (6260, 'Extrapoint_Hit'),
                      *((f, 'Extrapoint') for f in (6260, 6368, 6370, 6375, 6377, 6378, 6386)),
                      (6965, 'Checkpoint reached')),
    chapters=FIRST_CHAPTERS + ((3087, 4), (3922, 5), (4527, 6), (5532, 7), (6297, 8), (6992, 9)))

# If the very first selection fails, Set Diffuse has no target for the
# entire progression. A previous successful selection retains its material.
FIRST_DETACH = Replay('首次纸球变身途中丢失 TrafoType', TRANSFORM.frames,
    TRANSFORM.inputs + ((3810, 'detach paper'),), TRANSFORM.menus, messages=TRANSFORM.messages,
    returns=tuple((f, 'AnimTrafo.nmo', 376, 40964, 'e1e1e1e1-1e1e1e1e', 'missing-shadow')
                  for f in range(3825, 3951)))
SECOND_DETACH = Replay('石球变身成功后木球丢失 TrafoType', 5870,
    tuple(item for item in TUTORIAL.inputs if item[0] <= 5500) + ((5510, 'detach wood'),),
    TUTORIAL.menus, messages=TUTORIAL.messages[:10], chapters=TUTORIAL.chapters[:8])

# Restart just the tutorial through the host after the 600 ms pickup delay.
# The live level (including TutorialTransExtrapoint) survives this reset.
REVISIT = Replay('拾分后保留关卡，由宿主重新启动教程', 10500,
    tuple(a for a in TUTORIAL.inputs if a[0] <= 6500) + ((6650, 'restart tutorial'),) +
    tuple((f + 4700, a) for f, a in TUTORIAL.inputs if 2370 <= f < 6200), TUTORIAL.menus,
    chapters=TUTORIAL.chapters[:9] + ((6650, 0),) +
             tuple((f + 4700, n) for f, n in TUTORIAL.chapters[1:8]) + ((10233, 8),),
    messages=TUTORIAL.messages[:-1] + ((7070, 'Tutorial Ready'),) +
             tuple((f + 4700, msg) for f, msg in TUTORIAL.messages[4:10]),
    returns=((6650, 'Gameplay.nmo', 6945, 40964, 'aaaa213a-eaa8d52a', 'Interface_Bonus'),))

LOW_MEMORY = Replay('64 MB 主机枚举 5:4 和 16:9 模式并切换低配资源', 1250, ((1230, 57),), ())
UNLOAD = Replay('主菜单宿主请求卸载已加载的全部文档', 1250, ((1240, 'unload all'),), (),
                messages=((1241, 'Deleted_All'),),
                returns=((1240, 'MenuLevel.nmo', 404, 40968, '36691920-3b261630', 'inactive-owner'),))

# Vary only the release frame. At handoff an already-up key cannot arm
# the second watcher. One frame later the same key must release it.
def camera_handoff(delay):
    return Replay(f'镜头插值结束后第 {delay} 帧松开左右键', 2600, RESUME + (
        (2300, 'down 42'), (2320, 'down 203'), (2336 + delay, 'up 203'),
        (2380, 'down 205'), (2396 + delay, 'up 205'), (2450, 'up 42')), (START, PAUSE))


def resume_handoff(delay):
    return Replay(f'教程恢复采样后第 {delay} 帧松开回车并再次按下', 2500, (
        (2050, 'down 1'), (2100, 'down 28'), (2102 + delay, 'up 28'), (2140, 'up 1'), (2370, ENTER)),
        (START, PAUSE), messages=READY[:2], chapters=FIRST_CHAPTERS[:2])


CAMERA_AT, CAMERA_AFTER = camera_handoff(0), camera_handoff(1)
RESUME_AT, RESUME_AFTER = resume_handoff(0), resume_handoff(1)


# Distinguish explicit host requests from player/physics paths. In particular
# an unconnected primitive is stronger intervention than a graph entry.
MIPMAP = Replay('第二关纹理映射前请求生成 MipMap，遍历材质和纹理', 2350,
                ((1460, 'host mipmap'), *RESUME), (START, PAUSE))
ATMO_OFF = Replay('恢复游戏后请求关闭 Music_Atmo', 2350, RESUME + ((2240, 'host atmo'),), (START, PAUSE))
SINGLE_FADE = Replay('教程第二章单对象模式请求移动提示，坠落后淡出', 3000,
                     INTRO[:-1] + ((2630, 'host move'), (2810, 'fall Ball_Off')), (START, PAUSE),
                     messages=READY + ((2810, 'Ball Off'),), chapters=FIRST_CHAPTERS[:3] + ((2880, 3),))
# Neither a failed lookup nor Timer_subpoints.input feeds the first Op.
# Stage its input before the enclosing graph runs. Leave the operands,
# iterator and delayed feedback entirely under project control.
LOOKUP_DIAGNOSTIC = Replay('占位物复制前请求未连接的查找诊断运算', 2350,
                           ((1461, 'host lookup-diagnostic'), *RESUME), (START, PAUSE))
TIMER = Replay('先仅启动扣分图，再启动时钟运算和扣分图', 2350, RESUME + (
    (2238, 'host timer'), (2240, 'host seed-clock'), (2241, 'host timer')), (START, PAUSE))
DEBITS = (2241, 2246, 2277, 2309, 2340)
LIVE_REQUESTS = {
    **dict.fromkeys((CREATE_PROFILE, DUPLICATE_PROFILE, MIPMAP, ATMO_OFF, SINGLE_FADE), '宿主请求子图'),
    **dict.fromkeys((LOOKUP_DIAGNOSTIC, TIMER), '宿主启动内部运算'),
}


def project_pass(case):
    return 2 if case in LIVE_REQUESTS else int(case in PROJECT_WINDOWS)


# Require the complete frame sequence for each entry, including multiplicity.
PROJECT_WINDOWS = {
    CAMERA_AT: ('Gameplay.nmo', {2146: (2320,), 2191: (2380,), 2143: (2336, 2396), 2188: (2336, 2396)}),
    CAMERA_AFTER: ('Gameplay.nmo', {2146: (2320,), 2191: (2380,), 2142: (2336,), 2187: (2396,),
                                    2144: (2337,), 2145: (2337,), 2189: (2397,), 2190: (2397,)}),
    RESUME_AT: ('Gameplay.nmo', {9298: (2370,), 9300: (2370,)}),
    RESUME_AFTER: ('Gameplay.nmo', {9298: (2102, 2370), 9300: (2102, 2370), 9304: (2103,), 9306: (2103,)}),
    MIPMAP: ('Levelinit.nmo', {
        **dict.fromkeys((1156, 1145, 1153, 1152, 1146, 1150, 1151, 1147, 1157), (1493,)),
        1154: (1493,) * 84, 1155: (1493,) * 84, 1148: (1493,) * 118, 1149: (1493,) * 118,
    }),
    ATMO_OFF: ('Sound.nmo', {1495: (2240,), 1501: (2240,)}),
    SINGLE_FADE: ('Gameplay.nmo', {
        8754: (2811,), 8769: (2811,), 8750: range(2811, 2848), 8751: range(2811, 2849),
        8752: (2848,), 8770: (2848,), 8771: (2848,),
    }),
    LOOKUP_DIAGNOSTIC: ('Levelinit.nmo', {1297: (1473,), 1298: (1473,)}),
    TIMER: ('Gameplay.nmo', {
        **dict.fromkeys((4992, 4999, 5000), range(2241, 2351)),
        **dict.fromkeys((4995, 4996, 4997, 4998, 5001, 5002), DEBITS),
        4993: tuple(f for f in range(2241, 2351) if f not in DEBITS),
    }),
    DUPLICATE_PROFILE: ('base.cmo', dict.fromkeys((1028, 1030, 1029, 1025, 1027, 1012, 1024), (1,))),
    CREATE_PROFILE: ('base.cmo', {
        **dict.fromkeys((1028, 1030, 1029, 1025, 1027), (1,)),
        **{edge: (frame,) for frame, edge in enumerate((*range(1012, 1024), 1032, 1033), 1)},
        1024: range(1, 15), 1026: range(1, 15), 1031: (15,),
    }),
    REVISIT: ('Gameplay.nmo', {9804: (6242,), 7420: (10233,)}),
    LOW_MEMORY: ('base.cmo', {2075: (1,), 2044: (1,), 2084: (1,), 700: (1,), 701: (1,)}),
    FIRST_DETACH: ('AnimTrafo.nmo', {405: (3825,)}),
    SECOND_DETACH: ('AnimTrafo.nmo', {405: (5525,)}),
    UNLOAD: ('base.cmo', {146: (1240,) * 9, 148: (1240,) * 589, 150: (1240,) * 9, 152: (1241,) * 9}),
    HELD_RETURN: ('Gameplay.nmo', {9301: (2102,), 9304: (2115,), 10385: (2632,),
                                  10388: (2645,), 9982: (3952,), 9985: (3965,),
                                  10122: (7272,), 10125: (7285,)}),
    POINTER_RETURN: ('Gameplay.nmo', {9483: (2142,), 9486: (2160,),
                                     7665: (2602,), 7668: (2615,)}),
    APPROACH: ('Gameplay.nmo', {9004: range(3841, 3891), 9630: range(4436, 4496),
                               9790: range(6206, 6265), 9904: range(6911, 6961)}),
}


# Negative controls: a press and its immediate Off must occur together.
# The later Released outputs belong to other listeners, even on the same key.
INITIAL_RELEASES = (2147, 2192, 7663, 9299, 9481, 9980, 10120, 10383)
KEY_LINKS = frozenset(edge + offset for edge in INITIAL_RELEASES for offset in (-1, 0, 1))


def check_listeners(frame, links):
    for release in INITIAL_RELEASES:
        if release in links:
            raise ValueError(f'frame {frame}: disabled listener emitted Released on {release}')
        if release - 1 in links:
            off = {2148, 2193} if release in (2147, 2192) else {release + 1}
            if missing := off - links:
                raise ValueError(f'frame {frame}: press {release-1} without Off {sorted(missing)}')


REPLAY_CONTROLS = {
    ROTATE: {2320: {2191, 2148, 2193}, 2400: {2144, 2145}, 2401: {2189, 2190}},
    CAMERA: {2850: {2146, 2148, 2193}, 2930: {2191, 2148, 2193}},
    POINTER_RETURN: {2142: {9480, 9482}, 2602: {7662, 7664}},
    HELD_RETURN: {2102: {9298, 9300}, 2632: {10382, 10384}, 3952: {9979, 9981},
                  7272: {10119, 10121}},
    # Both normal completion and Ball Off enter moveKeys.fadeOut, take
    # the group branch, then finish 37 frames later.
    APPROACH: {3018: {8754, 8767}, 3055: {8772}},
    TUTORIAL_FALL: {2921: {8754, 8767}, 2958: {8772}},
}


def check_controls(case, fired):
    for frame, expected in REPLAY_CONTROLS[case].items():
        if missing := expected - fired.get(frame, set()):
            raise ValueError(f'{case.title}: missing control links {sorted(missing)} at frame {frame}')


def check_windows(case, pulses):
    name, windows = PROJECT_WINDOWS[case]
    for edge, frames in windows.items():
        if pulses.get(edge) != list(frames):
            raise ValueError(f'{case.title}: expected {name} link {edge} {len(frames)} times '
                             f'on frames {frames[0]}..{frames[-1]}')


PROJECT_CASES = {
    'low-memory': (LOW_MEMORY,),
    'installed': (INSTALLED, CREATE_PROFILE, DUPLICATE_PROFILE), 'interface': (EDITOR,), 'reject': (REJECT_FIRST,),
    'reject-second': (REJECT_SECOND,), 'reject-change': (REJECT_CHANGE,), 'readonly': (NO_WRITE,),
    'menu': (REOPEN, ODD_VOLUME, NO_MOVIE, MENU_HELD, CREDITS_ESC, CREDITS_TEXT, KEYS_HELD, UNLOAD),
    'zone': (ZONE_HELD,), 'finale': (NO_MEDIA,),
    'tutorial': (NO_TEXT, CHAPTER_KEYS, HELD_RETURN, POINTER_RETURN, APPROACH, SECOND_DETACH, REVISIT, SINGLE_FADE,
                 RESUME_AT, RESUME_AFTER),
    'physics': (PIECES, PAPER_FLAP, HINGE, FANS, OBSTACLES), 'physics-3': (DOME,), 'physics-8': (SWING,),
    'locked-score': (LOCKED_SCORE,),
    'gameplay': (ROTATE, DEAD_BACK, END_HELD, SCORE_SPACE, SCORE_WAIT, SOUND_EVENTS, FIRST_DETACH,
                 MIPMAP, ATMO_OFF, LOOKUP_DIAGNOSTIC, TIMER, CAMERA_AT, CAMERA_AFTER),
}

FORBIDDEN_LINKS = {
    CAMERA_AT: [('Gameplay.nmo', {2142, 2144, 2145, 2187, 2189, 2190}, 'early release armed a watcher')],
    RESUME_AT: [('Gameplay.nmo', {9301, 9304, 9306}, 'early release armed a watcher')],
    DUPLICATE_PROFILE: [('base.cmo', {1026, 1013, 1031}, 'duplicate registration advanced the sequencer')],
    SINGLE_FADE: [('Gameplay.nmo', {8767, 8772}, 'unexpected group fade')],
    TIMER: [('Gameplay.nmo', {4994}, 'unexpected zero energy')],
}


PROJECT_LINKS = {
    **{case: {name: set(windows)} for case, (name, windows) in PROJECT_WINDOWS.items()},
    CHAPTER_KEYS: {'Gameplay.nmo': {7675, 9992, 10132, 10395}},
    DOME: {'Sound.nmo': {260, 258, 259, 357}},
    SWING: {'P_Modul_08.nmo': {291, 292, 289, 296, 294}},
    HINGE: {'P_Modul_29.nmo': {377}},
    FANS: {'P_Modul_18.nmo': {711, 702}},
    OBSTACLES: {'P_Extra_Point.nmo': {445, 442, 516, 521, 520}, 'Gameplay.nmo': {2006, 2007, 2003}},
    EDITOR: {'base.cmo': {905, 900, 904}}, INSTALLED: {'base.cmo': {905, 900, 902}},
    REJECT_FIRST: {'base.cmo': {1722}}, REJECT_SECOND: {'base.cmo': {1723}},
    REJECT_CHANGE: {'Menu.nmo': {12068, 12072}}, NO_WRITE: {'Menu.nmo': {12060}},
    REOPEN: {'Menu.nmo': {12665, 12674, 13610}}, ODD_VOLUME: {'Menu.nmo': {14981, 15018}},
    NO_MOVIE: {'Intro.nmo': {738, 737, 742, 739, 744}},
    NO_MEDIA: {'Intro.nmo': {738, 737, 742, 739, 741, 740, 743},
               'Levelinit.nmo': {228, 238, 243, 456, 953, 940}},
    NO_TEXT: {'Gameplay.nmo': {6704, 6705}}, MENU_HELD: {'Menu.nmo': {3069, 10731}},
    CREDITS_ESC: {'Menu.nmo': {8395}}, CREDITS_TEXT: {'Menu.nmo': {8433, 8577, 8573}},
    KEYS_HELD: {'Menu.nmo': {14065, 14105}}, ZONE_HELD: {'Menu.nmo': {15962}},
    ROTATE: {'Menu.nmo': {4680, 4718}, 'Gameplay.nmo': {2144, 2189}},
    DEAD_BACK: {'Menu.nmo': {5595, 5666}}, END_HELD: {'Menu.nmo': {6314, 6352, 10236}},
    SCORE_SPACE: {'Menu.nmo': {7942}}, SCORE_WAIT: {'Menu.nmo': {7983, 11145}, 'Gameplay.nmo': {5984, 5986, 5988}},
    LOCKED_SCORE: {'Menu.nmo': {8024}, 'base.cmo': {4041, 4042}},
    SOUND_EVENTS: {'Sound.nmo': {759, 753, 754, 755, 756, 1290, 1894, 1895, 1986}},
    PAPER_FLAP: {'Sound.nmo': {1190, 1191, 1192}, 'Gameplay.nmo': {813, 816, 723}},
    PIECES: {'Balls.nmo': {1809, 1824, 1825, 1826, 1833, 2010, 2025, 2026, 2027, 2034},
             'Sound.nmo': {214, 304, 1239}},
}


def database_tables(data):
    """Read only the encrypted table envelope, retaining the original bytes."""
    plain = bytes(-(((v << 3) | (v >> 5)) ^ 0xaf) & 255 for v in data)
    tables = {}
    start = 0
    while start < len(data):
        end = plain.find(b'\0', start)
        if end <= start or end + 5 > len(data):
            raise ValueError('truncated database table header')
        name = plain[start:end].decode('ascii')
        stop = end + 5 + int.from_bytes(plain[end+1:end+5], 'little')
        if name in tables or stop > len(data):
            raise ValueError(f'invalid database table {name}')
        tables[name] = data[start:stop]
        start = stop
    return tables


def initial_database(case, data):
    if case == CREATE_PROFILE:
        return b''
    if case in (ODD_VOLUME, LOCKED_SCORE):
        # Edit only the player profile copy, before either engine starts.
        def encode(blob):
            return bytes((v >> 3) | ((v << 5) & 255) for v in ((-x & 255) ^ 0xaf for x in blob))

        tables = database_tables(data)
        if case == ODD_VOLUME:
            settings = tables['DB_Options']
            header = encode(b'CloudLayer?\0\x01\0\0\0')
            offset = settings.index(header) + len(header)
            if settings[offset:offset + 4] != encode(struct.pack('<f', 1.0)):
                raise ValueError('unexpected initial volume')
            tables['DB_Options'] = settings[:offset] + encode(struct.pack('<f', .53)) + settings[offset + 4:]
        else:
            key = 'DB_Highscore_Lv02'
            if encode(b'Points\0\x01\0\0\0') not in tables[key]:
                raise ValueError('missing score column')
            tables[key] = tables[key][:-40] + encode(struct.pack('<10i', *range(6000, 5000, -100)))
        return b''.join(tables.values())
    if case not in (LEGACY, PARTIAL, READONLY):
        return data
    tables = database_tables(data)
    for n in range(14 if case == PARTIAL else 13, 21):
        name = f'DB_Highscore_Lv{n:02}'
        if not tables.pop(name, None):
            raise ValueError(f'missing original table {name}')
    return b''.join(tables.values())


def check_profile(case, trace, initial, saved):
    denied = re.findall(r'^denied (.+)$', trace, re.M)
    frame = {READONLY: 580, NO_WRITE: 1571, LOCKED_SCORE: 4263}.get(case)
    if denied != ([f'{i} {frame} 4730' for i in (0, 1)] if frame else []):
        raise ValueError(f'{case.title}: unexpected denied writes {denied}')
    absent = re.findall(r'^absent (.+)$', trace, re.M)
    folder, extension = ('sky_low', 'bmp') if case == LOW_MEMORY else ('sky', 'jpg')
    sky = [rf'{side} Textures\{folder}\Sky_C_{face}.{extension}' for side in (0, 1)
           for face in ('Back', 'Right', 'Front', 'Left', 'Down')]
    if absent != (sky if case in (TRIAL, LOW_MEMORY) else []):
        raise ValueError(f'{case.title}: unexpected missing assets {absent}')
    if case == CREATE_PROFILE:
        names = [f'DB_Highscore_Lv{n:02}' for n in range(1, 13)] + ['DB_Levelfreischaltung', 'DB_Options']
        if initial or list(database_tables(saved)) != names:
            raise ValueError('expected all fourteen tables in registration order from an empty profile')
    if case == LEGACY:
        old, new = database_tables(initial), database_tables(saved)
        extra = {f'DB_Highscore_Lv{n:02}' for n in range(13, 21)}
        if set(new) != set(old) | extra or any(new[name] != blob for name, blob in old.items()):
            raise ValueError('legacy database upgrade lost tables or changed existing data')


def database_state(trace, frame):
    def row(name):
        values = re.findall(rf'^{name} {frame} ((?:\d+ ){{9}}\d+)$', trace, re.M)
        if len(values) != 1:
            raise ValueError(f'frame {frame}: missing or ambiguous {name}')
        return tuple(map(int, values[0].split()))
    return row('options'), row('scores')


def check_database(replay, trace, restored=None):
    before = database_state(trace, 1200)
    after = database_state(trace, replay.frames)
    options, scores = before
    if replay in (SETTINGS, CLOUDS):
        volume = struct.unpack('<f', struct.pack('<I', after[0][0]))[0]
        if abs(volume - 0.8) > 1e-6 or not 0 < volume <= 1:
            raise ValueError(f'unexpected saved volume {volume}')
        options = (after[0][0], 1, 15, *options[3:8], 1, 0 if replay == CLOUDS else options[9])
    elif replay == LOCKED_SCORE:
        scores = tuple(range(6000, 5000, -100))
    elif replay == ODD_VOLUME:
        options = (struct.unpack('<I', struct.pack('<f', .53))[0], *options[1:])
    elif replay == REOPEN:
        options = (options[0], 1, 15, *options[3:8], 1, 0)
    elif replay == NO_WRITE:
        options = (options[0], 1, *options[2:])
    elif replay == PAUSED:
        options = (*options[:-1], 0)
    elif replay in (FINISH, EXIT, ADVANCE, SLOW, END_EXIT, END_RESTART, FAST_RESTART, HOLD_SCORE,
                    END_HELD, SCORE_SPACE, SCORE_WAIT):
        scores = tuple(sorted((*scores, 2057), reverse=True)[:10])
    if ((options, scores) != after or (replay.saves and replay not in (LEGACY, CREATE_PROFILE) and before == after)
            or ((replay == RELOAD or restored is not None) and before != restored)):
        raise ValueError(f'{replay.title}: unexpected database state {before} -> {after}, restored={restored}')
    return after


def paired_saves(directory, count, initial):
    """Require both engines to write each distinct database revision."""
    files = sorted(directory.glob('save-*.tdb'))
    if len(files) != 2 * count:
        raise ValueError(f'expected {count} pairs of database writes, got {len(files)} files')
    previous = initial
    for serial in range(1, count + 1):
        left, right = ((directory / f'save-{side}-{serial}.tdb').read_bytes() for side in (0, 1))
        if not left or left != right or left == previous:
            raise ValueError(f'inconsistent or unchanged database save {serial}')
        previous = left
    return previous
