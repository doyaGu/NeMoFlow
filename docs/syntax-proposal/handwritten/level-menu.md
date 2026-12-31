# 02　选关页

[← 显示模式](screen-modes.md) · [总览](README.md) · [教程 →](tutorial.md) · [原脚本 menuStart，1366–2667](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1366)

**0.4 · 页面的决策只有三种。** 返回主菜单、进入奖励区、写入关卡号并请求加载。玩家按下鼠标或确认键时先播放点击音，再判断是否返回。悬停只改变焦点。

## 手写版　从开页读到离页

以下是维护者阅读的路由片段。保留 [menuStart 的根脚本](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1366)和已有的三个子图，不在外层再套一个页面实例。`Picker`、`Level`、`Refresh`、`Close`、`Messages` 均为本文件直接导入的项目模块。`controls`、`titles`、`style` 在根脚本里逐名绑定，见末节。其他已命名节点对应下表所列的原生动作。

```nmf
view object rows: Level.ChoiceRows = &World.menuStartShowHide;

node refresh: Refresh.Unlocks(rows: rows, progress: menuInit.progress);
node list: Picker.List(
    sender: self, sounds: menuInit.allSoundGroup, rows: rows,
    controls: controls, titles: titles, style: style, backRow: menuInit.lastRow,
);
node close: Close.Picker(rows: list.visibleRows, back: &World.mStartButBack, page: &menuStart);

start -> refresh -> list.activate;
list.backToMenu -> returnHome -> close;

on list.playLevel {
    let selectedRow = list.activeRow;
    if selectedRow < Level.normalCount {
        emit toLevelNumber;
    } else {
        emit enterBonusZone;
    }
}

enterBonusZone -> close;
toLevelNumber -> storeLevel;
storeLevel.Found -> loadLevel;
loadLevel -> hideCurtain;
hideCurtain -> loading.send -> close;
```

[14 行选择表](../../../../BallanceSource/src/3D%20Entities/Menu/objects.nmf#L522)里，0–11 进入 1–12 关，12 打开奖励区，13 返回。普通关卡的上界由项目常量决定，返回行来自[实际行数减一](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1167)。匿名处理器只表达一次选择。给它加 `as chooseDestination` 不改变调度。`list.activeRow` 在列表内、选择目的时和计算关卡号时分别读取。只有普通关卡走完三处。

| 根脚本已有节点 | 作用和明确依赖 |
|---|---|
| `returnHome`、`enterBonusZone` | 分别激活 `&menuMain`、`&menuZone`，均带 reset。原生出口只表示请求步骤已走到出口 |
| `toLevelNumber`、`storeLevel` | [重新取行并加一](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1457)，将独立输出命名为 `levelNumber`。Set Cell 先核验 `menuInit.current[0].number`，命中才从 Value 引脚按需拉取。未命中不请求加载、不发 Menu_Load、不收尾。前面的 Menu_Click 发送尝试已发生 |
| `loadLevel` | [单播 Load Level](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1414)给 `menuInit.level`。发送者为脚本宿主 `&World.allMenu`，保留无 target 的节点。后继不等加载结束 |
| `hideCurtain`、`loading.send` | 仅隐藏 `&World.mBlackScreen` 本身。再向声音组对象单播 Menu_Load |
| `close` | 读取 `list.visibleRows`，[原延迟边](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1408)留在 close 内部。下次合格访问开始逐行隐藏、清零高亮，恢复第 0 行。成功才停用本页脚本 |

`loading` 在根脚本中按下面的方式声明。`Messages.SendOne` 是[同图积木](README.md)，展开一个 Send Message，未增加图或确认事件。发送尝试、消息入队和接收处理器分别观察。

```nmf
inline loading: Messages.SendOne(
    sender: self, recipient: menuInit.allSoundGroup, notice: "Menu_Load",
);
```

上面的路由按阅读顺序展示。保形写回须保留原件的逐节点、逐边顺序。若链式短写不满足独占条件，保留原有分行连接。模块提取只替换各自原位置的图，不能把展示顺序用作分配顺序。

### 谁在什么时候读取关卡号

[原件](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1419)在 `toLevelNumber` 上用 `as levelNumber`，在 Set Cell 上写 `pin Value: int = levelNumber;`。把连线去掉以后仍保留这两处职责。此处用视图授权的原生槽，行列由 `Level.Current.number` 核验。

```nmf
node toLevelNumber: Op(list.activeRow + 1) as levelNumber with {
    pout res: int;
}
node storeLevel: "Set Cell" with {
    target Target: CKDataArray = menuInit.current;
    pin "Row Index": int = 0;
    pin "Column Index": int = 0;
    pin Value: int from levelNumber;
}
toLevelNumber -> storeLevel;
storeLevel.Found -> loadLevel;
```

先激活计算，再尝试存储。缺行时[宿主先检查单元](../../../../libnmo/src/engine/kernel/graph/array_ports.c#L168)，Value 拉取零次，已发生的加一与点击消息仍保留。普通 int 单元命中并走到取值时拉取一次。这里没有从计算节点到输入的 `writes`，也不能把两个节点压到一个提前取行的表达式里。若目标无法证明视图列与槽的对应，保留原接口及原节点。

另见[选中行快照与结算清零](component-examples.md)。

## List 拥有提交行为

这是 [levelPicker](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1465) 内的手写骨架。省略逐个按钮的重复声明、渲染迭代和原生选择器槽表。`keyboard` 是已有键盘图，`hoverRow`、`selectActiveRow` 是两个已有选择器。`Level` 和 `Messages` 由本模块直接导入。

```nmf
export block List(
    host sender: BeObject,
    read sounds: CKGroup,
    object rows: Level.ChoiceRows,
    bundle controls: Level.Controls,
    bundle titles: Level.Titles,
    bundle style: Level.Style,
    read backRow: int,
) {
    in activate;
    out playLevel;
    out backToMenu;

    local targetArray: CKDataArray = rows;
    export view read visibleRows: Level.ChoiceRows = targetArray;
    export read activeRow: int = keyboard.activeRow;

    inline click: Messages.SendOne(
        sender: sender, recipient: sounds, notice: "Menu_Click",
    );
    node isLevel: Test(keyboard.activeRow < backRow);

    hoverRow -> keyboard.Update;
    isLevel.False -> backToMenu;
    isLevel.True -> playLevel;
    keyboard.keyPressed -> click.send;
    click.send -> isLevel;
    selectActiveRow -> click.send;
}
```

**保留每一次提交。** 原件[两条路径](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2616)都在列表内启动同一发送节点。即使点击音尚未送达，节点出口也可以触发测试。鼠标按下先通过选择器写 `keyboard.activeRow`，Enter 沿用当前行，Esc 先写返回行。不新增统一的 `submitted` 出口，也不把点击与测试挪到父图。

在同一次列表访问中，先让键盘提交，再让鼠标选择另一行并提交。若发送节点在第二次启动前已出栈，两次发送和测试都可以发生。若尚在栈内，按实际输入位和栈规则合并。两个路径先写同一个子图出口再在父图发送，会失去前一种可能。验收要比较各次读取、发送尝试、所选出口、返回后的合并和执行次数，不能硬规定一个宿主帧一定提交一次或两次。

### 哪些表、行和控件可以变化

| 所有者 | 持有的资源和操作 | 边界条件 |
|---|---|---|
| [Refresh.Unlocks](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1430) | 读动态 `progress`，按原迭代顺序写固定 `rows.enabled`。保留 `unlocked` | 第 0 列 int 供给布尔槽，目的为 Parameter 列。未证明表示转换、复制和传递发布时保留原生 Iterator 和 Set Cell。未命中停止 |
| List | [已有 targetArray 位置](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1510)初始指向 rows。绘制、材质、鼠标监听和选择器均在 List 所有权下 | [Get Highest](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1839) 的行号发布到 `keyboard.oldRow`。空表先写 −1，再走未命中，停止绘制。有排序标记时遵循[原查询语义](../../../../libnmo/src/engine/kernel/object/array_ops.c#L125) |
| [keyboard](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1590) | 接收 `read rows: Level.ChoiceRows = visibleRows`，拥有并公开可发布的 activeRow、oldRow，保留 hoveredIndex 的原位置。绘完才启动键盘 | [恢复光标的延迟](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1761)留在此图。方向键按原方向跳过未启用或未解锁行。越界后直接选另一端，不再检查端点 |
| [Close.Picker](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1369) | 接收 `read rows: Level.ChoiceRows` 和原脚本身份。收尾时读取和 List 相同的位置 | 刷新仍写固定表，改指位置只影响随后按位置读取的消费者。无授权的重绑不能使用旧视图证据 |

列表里各次使用 `visibleRows` 均指向原位置，包括迭代器、读行、最高行和键盘。视图不多读一次引用。保留 `targetArray` 的原始位置、保存名与持久身份。原件公开的裸位置在拟议接口中收为私有，对外只开放指向同一位置的 `visibleRows`，所有已知外部读者同时迁移。若仍有未迁移的外部消费者要求原接口，先保留整段原图，不能同时开放两种接口绕过契约。允许重绑的测试夹具中，把这个槽改指另一张有资格的表，刷新仍命中旧固定表，之后的绘制、键盘和收尾应读新表。

## 谁能改选中的行

[键盘子图](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1590)拥有存储。下面是原件中相隔数处的声明，最后一行在列表的[鼠标选择器](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1806)内。

```nmf
export inout local activeRow: int = 0;

node nextRow: Op(activeRow + 1) writes activeRow;

node followMouse: Identity(hoveredRow) writes activeRow;
node restoreRow: Identity(oldRow) writes activeRow;
node rememberRow: Identity(activeRow) writes oldRow;
node chooseBack: Identity(lastRow) writes activeRow;

pout Selected: int writes keyboard.activeRow;
```

抽取已有的键盘图后，List 只传已有的依赖。`Navigation` 由 List 直接导入。`visibleRows` 是上面的实时位置，`hoveredIndex` 是本图[悬停选择器输出](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1575)的读名。键盘组件内部保留 `export inout local activeRow: int = 0;`，继续用 `pin hoveredRow: int = hoveredIndex;` 接收来源。只改了模块边界和接口标签。

```nmf
node keyboard: Navigation.Levels(
    hoveredIndex: hoveredIndex,
    normal: style.normal,
    rows: visibleRows,
    hover: style.hover,
    lastRow: backRow,
);
export read activeRow: int = keyboard.activeRow;
```

上面的公开行即 List 骨架中同一条声明。键盘接口依次要求 `read hoveredIndex: int`、`object normal: Material`、`read rows: Level.ChoiceRows`、`object hover: Material` 和 `read lastRow: int`。鼠标选择器保留 `pout Selected: int writes keyboard.activeRow;`，父页面只会读取 `list.activeRow`。没有在父图再造一个 currentRow 通过赋值追平。

| 实际发布者 | 启动条件 | 发布到哪里 |
|---|---|---|
| nextRow、previousRow | 上下键或继续跳过不可选行 | activeRow 加一或减一 |
| wrapToLast、wrapToFirst | 越过上下界 | 最高行或 0 |
| followMouse、restoreRow、chooseBack | 悬停更新、延迟恢复、返回键 | hoveredRow、oldRow 或 lastRow 当时的值 |
| selectActiveRow.Selected | 鼠标按下的实际选项 | 从父图写同一 activeRow |

这是八个真实发布来源。`rememberRow` 反向读取 activeRow、写 oldRow，不能算第九个。公开给父图的可写位置与页面的只读路径必须解析到同一身份。事件冲突按这个身份计算。若键盘与鼠标同访，比较首次读取、各次中间值、回调、重复发布及两个提交出口，禁止按声明顺序选一个“最后写者”。共享位置还不等于共享输出。选择器刚发布 4，键盘又前进到 5，选择器自己的输出仍可能为 4。

## 打开页面时已经按住按键

[Enter 和 Esc](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1691) 各持有自己的监听状态。[原件](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1696)为既有采样引脚提供对外名字。下列两段来自同一实例。

```nmf
expose sample.pin["Key Waited"] as pin selectedKey;

enqueue waitForRelease.Released -> waitForRelease.Off;
dispatch waitForRelease.Released -> watchPress.On;
```

提取原图时，对外只暴露这一个引脚。组件仍保留 `expose`，原生采样槽的键初值移到实例的具名实参。两个监听器继续以 `selectedKey` 为来源，既不复制键值也不共享两实例的状态。`key(…)` 在这里由[真实公开 pin](data-dependencies.md)给出期望类型。

```nmf
node confirm: Keys.FreshPress(selectedKey: key("Enter"));
node goBack: Keys.FreshPress(selectedKey: key("Esc"));
```

下面是可以从空白组件写出的监听逻辑。`sample` 仍有自己的输入与状态。原先写在引脚上的 `key("Enter")` 或 `key("Esc")` 已经移到上面的装配处，内部不留第二份指定。

```nmf
export block FreshPress {
    in input;
    out output;
    expose sample.pin["Key Waited"] as pin selectedKey;

    @[behavior_state: {flags: 0x0000820C, priority: 100}]
    node sample: "Key Event" with {
        pin "Key Waited": "Keyboard Key";
        pout "Key State": bool as isHeld;
    }
    node alreadyDown: "Binary Switch"(isHeld);
    node watchPress: "Key Event" with {
        pin "Key Waited": "Keyboard Key" from selectedKey;
    }
    node waitForRelease: "Key Event" with {
        pin "Key Waited": "Keyboard Key" from selectedKey;
    }

    alreadyDown.True -> waitForRelease.On;
    alreadyDown.False -> watchPress.On;
    waitForRelease.Released -> [waitForRelease.Off, watchPress.On];
    watchPress.Pressed -> output;
    input -> [sample.On, alreadyDown];
    input -> sample.Off delay visits(1) as stopSampling;

    activation waitForRelease.Released: waitForRelease.Off < watchPress.On;
    activation input: sample.On < alreadyDown;
}
```

组件外只要选择键。组件内部，进入时已经按住就先听释放，否则直接听按下。保持原来两个独立实例、原端口身份、采样优先级和监听状态。`behavior_state` 沿用实际节点的初始契约，仅在这个需要保持原生行为的定义中列出。两个 `activation` 在展开后分别约束原来两组请求的接收顺序，自身不产生边。图输入处先收集全部请求，再按真实优先级和子序访问，不能把采样先收到请求当成已经成功读键。释放从子节点返回时，两个目标同优先级且都未入栈，后收到请求的 watchPress 先获得执行机会。

完整保形装配走[闭合结构图检查](control-flow.md)。如果外层已改成普通 `on`，不能继续借用闭合脚本的组内冲突规则。需另证可相遇读写安全，无法证明则不能拼接两种改写。只要求一次同步查询的新项目可以另定义一个键组件，直接声明 `pin selectedKey: "Keyboard Key";`，用下段替换采样、检测和停采，保留两名监听器与释放路径。`Input` 是显式导入的契约库。

```nmf
on input {
    let held = call Input.isHeld(binding: selectedKey);
    if held {
        emit waitForRelease.On;
    } else {
        emit watchPress.On;
    }
}
```

该查询只在调用处读取一次实际键和宿主状态，失败走 Fault。`expose` 名本身不能授予处理器读取权。对照按住进页、释放、再按、同访 On 与 Off、同帧重复、读失败和键重绑。若少掉一次原生监听、旧状态观察或持久身份，查询版本不计作原件的等价提升。两个版本不得在同一组件里叠加。重绑 confirm 只能影响本实例的三个节点。内部和值实参同时指定、经别名再接一条输入都要拒绝。

## 绘制组件只决定何时启用按钮

[原有 ArmButton](../../../../BallanceSource/game/ui/LevelButton.nmf#L2)接收 11 个端点。完整图可抽取时，调用者只需传递控件、标题和样式。下面均为 List 内的原位置片段，`UI` 由 List 导入。`drawRow`、`continueList` 和 `buttonInactive` 保留原定义。

```nmf
local secondButton: CK2dEntity = controls.level02;
node clickLevel02: "TT PushButton2" with {
    target Target: CK2dEntity from secondButton;
}
node second: UI.ChoiceCaption(
    widget: secondButton, title: titles.level02, inactive: buttonInactive,
    regular: style.regular, dimmed: style.dimmed,
);
clickLevel02."Mouse Down" -> selectActiveRow.level2;
clickLevel02."Roll Over" -> hoverRow.level2;
second.drawn -> continueList;
second.arm -> clickLevel02.On;
drawRow.out[2] -> second.draw;
```

```nmf
export block ChoiceCaption(
    read widget: CK2dEntity,
    read title: string,
    read inactive: bool,
    read regular: "Font Type",
    read dimmed: "Font Type",
) {
    in draw;
    out arm;
    out drawn;

    pin button: CK2dEntity from widget;
    pin caption: string from title;
    node locked: "Binary Switch"(inactive);
    node font: "Parameter Selector" with {
        in "In 0" as disabled; in "In 1" as enabled;
        pin "pIn 0": "Font Type" from dimmed;
        pin "pIn 1": "Font Type" from regular;
        pout Selected: "Font Type" = 0 as selected;
    }
    node label: "2D Text" with {
        target Target: CK2dEntity from button;
        pin Font: "Font Type" from selected;
        pin Text: string from caption;
        // 对齐、边距、禁用槽、设置和已保存输出见原件
    }

    locked.False -> font.enabled;
    locked.True -> font.disabled;
    draw -> locked;
    font -> label.On;
    label."Exit On" -> drawn;
    locked.False -> arm;
    activation locked.False: font.enabled < arm;
}
```

[旧按钮路由](../../../../BallanceSource/game/ui/LevelButton.nmf#L7)用两个分开的派发成员。这里原位写两条路径并单独约束可观察的送达顺序。还原时必须核对两者之间的其他路径。把 arm 直接接到绘制完成口会令启用依赖绘制成功，改变原意。

[原 02 按钮](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1857)和其他 13 个绘制图都先声明 arm，再声明 drawn。可选项一次返回能同时置位。父图先处理 arm、再处理 drawn。两个目的同优先级且先前均不在栈时，后入栈的 continueList 先执行。调换两个出口，即使每个出口只有一条边，也可能让鼠标监听提前。图内路由顺序和出口槽顺序要分别核验。

[原件的显示设置](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1878)仍须保留。不可见行跳过，禁用项照常绘制但不启用监听。奖励区使用原有 caption 位置与两处前导空格 `"  Twilight Zone"`。返回按钮使用固定字体，先绘制，再检查启用和解锁，[出口槽序](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2339)同样是 arm、drawn。[触发条件与请求来源](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2364)不同，不能套用普通标题的激活契约。

```nmf
ifActivate.True -> ifUnlocked;
textGameFont01."Exit On" -> ifActivate;
ifUnlocked.True -> arm;
ifUnlocked.False -> drawn;
ifActivate.False -> drawn;
ifUnlocked.True -> drawn;
draw -> textGameFont01.On;

activation ifUnlocked.True: arm < drawn;
```

只有两个条件均成立才请求 arm。两个未通过分支都仍然请求 drawn。复用资格由图、槽、初值及路径比较决定。

## 资源模块与装配

```nmf
export const normalCount: int = 12;

export schema ChoiceRows for DataArray {
    widget: Parameter<CK2dEntity> at 0;
    visible: Parameter<bool> at 1;
    enabled: Parameter<bool> at 2;
    unlocked: Parameter<bool> at 3;
    highlight: int at 4;
}

export schema Current for DataArray {
    number: int at 0;
    points: int at 5;
}
export schema Progress for DataArray { enabledFlag: int at 0; }

export bundle Style {
    object normal: Material;
    object hover: Material;
    object locked: Material;
    read regular: "Font Type";
    read dimmed: "Font Type";
    read back: "Font Type";
}
```

完整接口可以按下表机械展开为逐名字段。表中范围是文档缩写，语言中没有通配注入。三个表视图分别对照选关表、[CurrentLevel](../../../../BallanceSource/src/3D%20Entities/Gameplay/objects.nmf#L16) 和 [DB_Levelfreischaltung](../../../../BallanceSource/game/base/objects.nmf#L829)。后两者由其他文档提供，必须在运行时查到的对象上再次核验。

| 公开分组 | 字段 | 装配处的具名来源 |
|---|---|---|
| Controls | `object level01` … `level12`、`bonus`、`back` 均为 Entity2D | 逐个指向 `&World.mStartBut01` … `12`、`13`、`Back`。先声明 02 再声明 01 不改变配对 |
| Titles | `read level01` … `level12` 和 `back` 均为 string | `menuInit.mStartBut1Text` … `12Text` 和 `menuInit.back2` |
| Style | 三个材质、三种字体 | `&World.mButtonUpMaterial`、`mButtonOverMaterial`、`mButtonInactiveMaterial` 和 `menuInit.gameFont03`、`gameFont03a`、`gameFont01` |

`Level` 是资源模块别名。固定 rows 已单独传入，不放到 Controls 里。每一行的业务键与按钮身份、文字位置、绘制分支、悬停行、提交行由工程装配逐项核对，不能按控件声明顺序连线。例为键 level02，使用 mStartBut02 和 mStartBut2Text，绘制出口 2，对应零基行 1，悬停和提交都选 level2。表中用于换材质的实体从行里读取，独立核验，不能因当前相等就替代控件位置。

### 同一布局上的不同资源身份

`menuInit` 拥有[两个现有 CKDataArray 位置](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L198)，在此处从原始位置建立视图。保留位置、初值、持久身份及[两次原生查找](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L563)。两个槽改为私有，原有消费者同步改用对应的公开视图。以下片段按接口集中展示，原位置仍按原声明顺序保存。

```nmf
local currentLevelArray: CKDataArray = none;
local dbLevelfreischaltung: CKDataArray = &World.dummyFreischalt;
export view read current: Level.Current = currentLevelArray;
export view read progress: Level.Progress = dbLevelfreischaltung;
```

| 绑定 | 允许的来源 | 使用限制 |
|---|---|---|
| current | 初始 none，随后是 getCurrentLevelArray 向该位置发布的 CurrentLevel 查询结果 | 必须实际存在才可写关卡号，原生空目标故障不得伪造为缺行 |
| progress | 初始 [`&World.dummyFreischalt`](../../../../BallanceSource/src/3D%20Entities/Menu/objects.nmf#L1845)，随后是 getDbLevelfreischaltung 的 DB_Levelfreischaltung 查询结果 | 每次读取实际来源，核验占位表或已装载表。不能自动把初值认作已加载数据库 |

**先沿同一位置核对整张菜单图。** [CurrentLevel 的第 5 列](../../../../BallanceSource/src/3D%20Entities/Gameplay/objects.nmf#L25)是直接 int 积分。仅列出第 0 列时，封闭接口必须失败。

| 位置和字段 | 读取点 | 写入点 |
|---|---|---|
| current.number | [4040](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L4040)、[4085](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L4085)、[4155](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L4155)、[6088](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L6088) | [选关](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1420)及[写入 13](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L10615) |
| current.points | [读取 levelPoints](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L7422) | [写入 total](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L4866) |
| progress.enabledFlag | [刷新解锁](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1444)及[逐行遍历](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L5442) | [Set Row 写入 1](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L5450) |

分别在计分和读取组件里接收 `read current: Level.Current`。两次装配都传 `current: menuInit.current`。下列为有独立同步与失败证据时的正文片段。两个处理点不能共享一次读取。

```nmf
on scoreReady {
    store(current[0].points, total) else { return; }
    emit stored;
}
```

```nmf
on showScore {
    let points = fetch(current[0].points) else { return; }
    call Score.show(value: points);
}
```

`Score` 为读分组件直接导入的显示动作。`scoreReady`、`stored`、`showScore` 是拟议组件的脉冲口。只有前者获积分写权，后者只有读权，两者都无权重绑 current。两段是新建策略示例。原生保形仍用上表的实际 Get Cell、Set Cell、目标与读点，不能用这些新入口代替旧出口或丢失未命中分支。另核验 Progress 的逐行写权限，不能把首列只读假设带到 Set Row。移除第 5 列、换成 Parameter 列、换提供者或在重绑后复用旧证据都要拒绝。

两个视图首列虽都为 int，仍有不同的名义身份。交换 `current` 和 `progress` 应在实参处报名义不匹配。改写建立处的底层槽应在来源核验处报错。缺少实际加载或提供者证据时保留原查询和原生访问协议。为验证行为与持久身份，检查未命中首行、同名资源替换、目标重绑、错误提供者、形同但互换的按钮及占位表进入真实业务路径。

## 新旧对照与折返条件

[原版](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2653)已有一段很好的手写代码，应该保留其意图。

```nmf
flow on levelPicker.playLevel as chooseDestination {
    let selectedRow = levelPicker.activeRow;
    if selectedRow < 12 {
        emit toLevelNumber;
    } else {
        emit enterBonusZone;
    }
}
```

列表的两个出口可能在同一次返回同时置位。先按槽序传播，再由统一的[混合图派发规则](control-flow.md)选择下一项。不能在遍历 playLevel 时立即执行判断，或假定它总在返回主菜单之前执行。

页首把旧结构动作改写为 `on list.playLevel`。它是提升候选。必须证明原测试的读点、已锁存输入、失败和下一次访问等价，并保留[原生计算关号](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1457)、[写入后继](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2645)及两处不同的延迟归属。若无法证明静态常量特化与旧判断完全一致，保留原判断。

**不能把去重当等价证明。** 当前 10 处共用六条路由，03、04、08 的边序不同，返回按钮另有行为。见[三种节点次序和路由](../modules/examples.md#L684)。新建页面能直接用业务组件。迁移原页必须分别证明节点、边、并发监听顺序及激活次数。不满足就只复用数据接口和原位等价的片段。移动 `closePicker`、`keyboard` 等原图边界也同样需要证明。
