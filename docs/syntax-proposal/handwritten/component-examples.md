# 0.4 实际工程对照　值留在哪里，什么时候读

[组件模型](components.md) · [总览](README.md) · [控制流](control-flow.md) · [数据依赖](data-dependencies.md)

原文摘自 BallanceSource `507b29c`，空行可隔开不同位置的节选。手写片段使用项目显式导入的模块和契约，省略部分沿用链接中的所有者与装配。每例区分新项目希望获得的行为和原件确有的保证。以下均为设计验收，未运行新语法。

## 1　显示模式　安装值与设置值是两回事

[原 Driver 输出及写表](../../../../BallanceSource/game/base/boot/screenModes.nmf#L88)与[模式枚举](../../../../BallanceSource/game/base/boot/screenModes.nmf#L17)分别为实际节点片段。

```nmf
pout "Installed Driver": int as installedDriverOutput writes installedDriver;

pin Value: int = installedDriverOutput;

pin "Driver ID": int = installedDriverOutput;
pin "Return: Modes": CKDataArray = modes;
pout "Installed Mode": int as installedModeOutput writes installedMode;
```

新项目希望既拿到安装编号，又知道枚举了多少项。可以将这项策略放在项目动作中。`Video` 和 `Rows` 是显式导入的同步接口。`Tables` 见[列定义](screen-modes.md)。这一版有意增加一次计数观察。

```nmf
export record Enumeration {
    installedId: int;
    count: int;
}

export action scanDrivers(object drivers: Tables.Drivers, write installed: int)
    -> Enumeration rejects
{
    let id = call Video.listDrivers(into: drivers, installed: write installed)
        else { reject; };
    let count = call Rows.count(table: drivers);
    return make Enumeration(installedId: id, count: count);
}
```

```nmf
on scan {
    let { installedId: driver, count } = call Display.scanDrivers(
        drivers: drivers, installed: write installedDriver,
    ) else { return; };

    if count == 0 { return; }
    write(settings[0].driver, driver) else { return; };
    let mode = call Video.listModes(
        driver: driver, into: modes, installed: write installedMode,
    ) else { return; };
    write(settings[0].mode, mode) else { return; };
    emit enumerated;
}
```

`drivers`、`modes`、`settings` 分别来自[根装配](../../../../BallanceSource/game/base/scripts.nmf#L299)。两个安装位置仍独立交给[同步组件](../../../../BallanceSource/game/base/scripts.nmf#L371)。`enumerated` 是本段的新里程碑，完整启动仍要过滤、检查玩家状态和决定是否写首行。

**原件保形。** 两个独立输出各保留原槽、`as` 和 `writes`。成功时可让宿主契约在输出产生处交付不可变的安装值。消费者分别在驱动写表、模式枚举、模式写表的真实节点取值，禁止改读发布目的。表未命中会改变后续请求次数。计数、空表提前退出及省略原错误日志都没有普遍等价性。即使消去 count，若两次消费之间输出可被另一次枚举改写，或者一次输出读取本身可观察，就保留显式节点。注入枚举拒绝、写入失败、计数故障和目的回调，逐步比清表、重建、发布、日志和后继。失败没有返回值并不意味着安装位置未变。

## 2　选关　确认时的行和加载时的行

[原件](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2653)先决定进入哪里，另一个[计算节点](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1457)稍后生成关卡号。

```nmf
flow on levelPicker.playLevel as chooseDestination {
    let selectedRow = levelPicker.activeRow;
    if selectedRow < 12 {
        emit toLevelNumber;
    } else {
        emit enterBonusZone;
    }
}

node toLevelNumber: Op(levelPicker.activeRow + 1) as levelNumber with {
    pout res: int;
}
```

**若产品要求处理确认时锁定选择**，可以在列表内部、原点击声音的后继处产生一次选择。锁定点是 `on click.send` 运行到取行处。若按键时为 2、处理时为 3，这里锁定 3。若要求精确记录每次物理点击对应的行，必须从输入端取得逐次关联的载荷，再经声音完成通知原样传递。消费无值出口无法恢复这些信息。列表与页面直接导入下列值类型所在的模块 `Level`。`backRow` 来自实际行数，`normalCount` 为项目常量 12。这里假定行号属于合法的 14 项。越界行为须另有明确契约。

```nmf
export variant Destination {
    Level(int);
    Bonus();
    Back();
}
```

```nmf
out picked: Level.Destination;

on click.send {
    let row = keyboard.activeRow;
    if row >= backRow {
        emit picked(make Level.Destination::Back());
    } else {
        if row < Level.normalCount {
            emit picked(make Level.Destination::Level(row + 1));
        } else {
            emit picked(make Level.Destination::Bonus());
        }
    }
}
```

```nmf
on list.picked(let choice) {
    match (choice) {
        Level(number) => {
            write(menuInit.current[0].number, number) else { return; };
            emit loadLevel;
        }
        Bonus() => { emit enterBonusZone; }
        Back() => { emit returnHome; }
    }
}
```

**原件保形。** 保留[列表内部点击汇合](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2616)、列表内返回判断、页面选择、关卡号加一三个不同的行读取点。单次无重入时，返回路径读一次，奖励读两次，普通关读三次。Set Cell 的 Value 另读计算结果，缺行时不拉取。以零基行为例，首次为 3，分流时为 4，加一时为 5，原件将写 6，快照版写 4。即使行恒定，严格读数不同仍不能算等价。原来两个入口可在发送前合并，也可能各激活一次。载荷只能保留实际执行过的发射，不会找回此前已合并的点击。

要保留原义，使用[选关页分离写法](level-menu.md)。`on list.playLevel` 只负责当次决策，`toLevelNumber` 另读一次。反编译器不能根据输出名把三个读点推成一次选择。

## 3　结算　一次发布如何清零四项分数

[原图 prepare](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L4551) 对四项分数都申请了读写权，实际由一个整数输出逐项发布。另两个输出分别设置计分标志和退出许可。

```nmf
inout levelBonus: int = display.levelBonus,
inout energyPoints: int = display.energyPoints,
inout lifePoints: int = display.lifePoints,
inout total: int = display.total,

pout "pOut 0": int writes [levelBonus, energyPoints, lifePoints, total];
add pout "pOut 1": bool writes counting;
add pout "pOut 2": bool writes menuExitPossible;
```

在原地子图的接口只保留所需权限。原有对象和两个导出的布尔存储保持各自身份。以下片段省略未改的精灵迭代、显示和定位节点声明。

```nmf
graph prepare(
    object sprites: Group = &World.mScoreSprites,
    write levelBonus: int = display.levelBonus,
    write energyPoints: int = display.energyPoints,
    write lifePoints: int = display.lifePoints,
    write total: int = display.total,
    object highlight: Entity2D = &World.mScoreHighlight,
) {
    in begin;
    out done;
    export inout local counting: bool = false;
    export inout local menuExitPossible: bool = true;

    node resetScore: Identity with {
        pin "pIn 0": int = 0;
        add pin "Pin 1": bool = true;
        add pin "Pin 2": bool = false;
        pout "pOut 0": int writes [levelBonus, energyPoints, lifePoints, total];
        add pout "pOut 1": bool writes counting;
        add pout "pOut 2": bool writes menuExitPossible;
    }

    eachSprite."Loop Out" -> showElement;
    begin -> eachSprite.In;
    eachSprite.Out -> resetScore;
    showElement -> eachSprite."Loop In";
    resetScore -> positionHighlight.On;
    positionHighlight."Exit On" -> done;
}
```

`eachSprite` 与 `positionHighlight` 分别使用 sprites 和 highlight，位于原节点位置。提取整个子图为组件后，调用者改写为 `levelBonus: write display.levelBonus` 等四个具名授权。`writes` 列表始终在真实输出处。若只把这一个节点包装成同图积木，优先传四个只写位置，不能为了导出一个结果凭空增加图接口。

**核验。** [Identity](../../../../libnmo/src/bb/virtools/logics/calculator.c#L34) 先检查输入输出数量，然后按槽复制。正常时先核对整数输出向四个直接目的逐项深度优先发布，再核对 true、false 两次布尔输出和实际出口。第二个目的失败、同值再写、回调改变 total、两个目的经别名重复、两个不同路径在末端汇合分别测试。不能用四条赋值、四个 Identity 或一个原子更新代替。`done` 位于定位节点返回后，不能提前到清零结束。

## 4　掉命　数值从输出读，位置只接收

[原组件](../../../../BallanceSource/game/3D%20Entities/Gameplay/hud/loseLife.nmf#L1)与[实际装配](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L1872)中的关键行如下。

```nmf
inout lives: int,
inout xPos: float,
read offsetLifeBallsX: float,

pout "Cell Value": int as cellValueOutput2 writes lives;

node subtract: Op(xPos - resOutput2)
writes xPos;

node test: Test(cellValueOutput2 >= 0);
```

保留已存在的子图边界。新接口允许直接看出谁能改什么。`Hud` 是装配脚本直接导入的模块，装配点仍有两条独立的入口路径。

```nmf
node loseLife: Hud.LoseLife(
    lifeBalls: &World.lifeBalls,
    energy2: &World.energy2,
    lives: write gameplayIngame.lives,
    xPos: inout drawStartingLives.xPos,
    offsetLifeBallsX: drawStartingLives.offsetLifeBallsX,
);

delayer -> loseLife;
loseLife.removed -> hideLife;
waitForSubLife -> loseLife;
```

`Hud` 指原 loseLife 文件。作者版的 `removed` 对应原 output。下列为公开接口的独立形状约定，落地时定义本身可直接导出该签名，无需重复声明。

```nmf
export interface LifeDisplay(
    object lifeBalls: DataArray,
    object energy2: DataArray,
    write lives: int,
    inout xPos: float,
    read offsetLifeBallsX: float,
) {
    in input;
    out removed;
    export read lifeballEntity: CKBeObject;
}
```

该接口只保证权限与形状。工程依赖的额外行为须核对下表中的每条轨迹。以下为定义中的对应片段，其他声明按原序保留，包含导出的 lifeballEntity、行数、取行、删除与带符号偏移的计算。

```nmf
node readLives: "Get Cell" with {
    target Target: CKDataArray = energy2;
    pin "Row Index": int = 0;
    pin "Column Index": int = 1;
    pout "Cell Value": int as remaining writes lives;
}

node closeGap: Op(xPos - signedOffset) writes xPos;

node hasLife: Test(remaining >= 0);

getRowCount -> lastRow;
hasLife.True -> getRowCount;
removeIcon.Removed -> removed;
lastRow -> getIcon;
closeGap -> removeIcon;
input -> readLives;
readLives.Found -> hasLife;
getIcon.Found -> computeOffset -> closeGap;
```

`lastRow` 是原 subtract2，`computeOffset` 的 `signedOffset` 仍由 offsetLifeBallsX 乘 −1 得到，`getIcon` 仍向同一个 lifeballEntity 发布。与原件逐一建立节点对应。严格保形保留实际端口名、初值、子实例原序和[外部读者](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L1880)。正文的 `readLives` 节点保留原槽名。改变源级读别名不改物理标签。

| 路径 | 必须观察到的事实 |
|---|---|
| 能量表没有目标行 | 不启动 hasLife，不改 xPos，不发 removed。按原协议区分空目标与缺行 |
| 命中，剩余次数为负 | 输出先尝试发布，判断读取该输出。判断失败不撤销发布 |
| 发布回调把 lives 改成 −1，原输出仍为 2 | 判断仍读到 2。改成读 lives 既越权又可能改变分支 |
| 没有最后一行 | 不启动偏移计算。原有剩余次数发布和已发生的部分效果保留 |
| 找到图标，随后删除失败 | 偏移与坐标各在原节点读取，xPos 已可能更新。只有 Removed 才让后续隐藏图标 |
| 两入口同访或重入 | 分别核验输入合并与出栈后再激活、实际判断次数、lifeballEntity 可见时机。不能把两个入口合成一个新事件 |

这个例子同时约束语法和降级。`lives: writes gameplayIngame.lives` 会虚构一个公开输出。`xPos: write …` 则会使减法缺少读取授权。把原乘法和减法换成一次加法还需单独证明单精度、符号零、错误值、读点和激活等价。

## 5　教程与材料　延迟携带数据还是重新读取

[旧交接](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4428)与[演示读取](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3431)属于不同位置。

```nmf
link startLesson = instructions.shown -> runLesson.demonstrate { current_delay: 1, initial_delay: 1, loops: true };

pin lessonNumber: int = tutorialId;
```

原有意图是交接后按实际用到的章节位置读取。保形版为 `instructions.shown -> runLesson.demonstrate delay visits(1) loops;`，`runLesson` 仍从 `read chapter: int` 获取当前位置。不要提前冻结。

若新项目要求演示严格对应这一次字幕，可在项目公共模块定义 `export record Lesson { number: int; }`。字幕与演示直接导入为 `Book`。在[选列](tutorial.md)前只取一次章节号，成功绘制该文本后才发事件。`captionFor` 是字幕模块自己的动作，`captions` 是表对象，`surface` 是此次有权绘制的画面对象。`Text.draw` 是新项目显式导入、同步确认绘制成功或拒绝的动作。以下三段分别属于发送组件、根图和接收组件。

```nmf
in nextText;
out shown: Book.Lesson;

on nextText {
    let page = chapter;
    let text = call captionFor(captions: captions, cursor: page) else { return; };
    call Text.draw(surface: surface, text: text) else { return; };
    emit shown(make Book.Lesson(number: page));
}
```

```nmf
instructions.shown -> runLesson.demonstrate delay visits(1) loops;
```

```nmf
in demonstrate: Book.Lesson;
out play: Book.Lesson;

on demonstrate(let lesson) {
    emit play(lesson);
}
```

**错配反例。** 原件在[读取文字](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3384)时取列号。若此前取到第 6 列，稍后进入 `on caption."Exit On"` 时已经切换到 7，重新读取 `chapter` 就会把第 6 列的文字配给第 7 课。若绘制只能异步完成，需让每个成功通知带回对应请求的页面值，或证明唯一在途、无覆盖且每次完成都可关联。普通无值完成位可能合并，不能用一个共享临时位置补救。同步绘制已成功而发射预算不足时，画面保留，本次没有教学请求。

`play` 是接收组件显式声明的同类型后继。原件同时还要启动 fadeIn，保留它及其与 shown 的送达观察需另证，不能把此段直接替换[原路径](tutorial.md)。若选列时序号为 6、接收前合法跳转到 7，新版得到 6，旧版可读到 7。两次同访发射还会有两份载荷，原生锁存或挂起中的延迟只保留一次。因此同一条箭头的交付协议必须由两端一致确定，不能从等待次数猜测。

### 分组和快照的实际差异

[实际材料分组](../../../../BallanceSource/game/3D%20Entities/Gameplay/play/physics.nmf#L2)中六项均为 `inout`。[出生与换球](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L54)共享同一批位置。

```nmf
bundle material: Ball.Physics = {
    friction: ballLifeCycle.friction,
    elasticity: ballLifeCycle.elasticity,
    mass: ballLifeCycle.mass,
    collGroup: ballLifeCycle.collGroup,
    linearDamp: ballLifeCycle.linearDamp,
    rotDamp: ballLifeCycle.rotDamp,
};
```

[保留完整权限的装配](README.md)在每个字段显式标注 `inout`。只读消费者只需要其中两项时可以另定义以下接口。

```nmf
bundle Surface {
    read friction: float;
    read mass: float;
}

bundle surface: Surface = {
    friction: material.friction,
    mass: material.mass,
};
```

分组创建读取零次，访问两次可能跨过另一次材料发布。改用 `record SurfaceSample { friction: float; mass: float; }` 时须先核验浮点读取与捕获能力，两个字段在构造时各取一次。它没有原生输出身份，也不代表两个字段来自同一次原子更新。查表前后换球时[两次 Get Name](data-dependencies.md)仍各自按需取值，不可用记录冻结两次本应独立的查询。

## 6　交叉验收

| 改动 | 正例和反例 |
|---|---|
| 授权与别名 | 独立位置、同一位置经两路径、跨层只读再请求写权、只写形参回读、未发生写入的合法返回 |
| 发布与读取 | 四个目的的顺序、重复直接边、菱形汇合、第二项失败继续、回调修改目的但原输出不变 |
| 值与分组 | 拆记录不重读，拆分组仍按实际使用读。缺字段、重复字段、跨名义类型、借用逃逸与错误精化必须定位到字段 |
| 结果匹配 | 只执行一臂，错误原因和故障前缀保留。穷尽、漏臂、重复、绑定遮蔽、非法判别码、构造到一半失败 |
| 有值事件 | 单次、同值两次、重入、同时唤醒、延迟途中改源、取消和实例重建。逐条比值、来源、序号、到期与消费 |
| 容量与身份 | 恰好满、差一份、扇出中途、接收前卸载和编号复用。不能丢分支、交错两次载荷或以旧实例写新对象 |
| 接口与替换 | 两实例共用特化但状态独立。改实现造成新写入、新拒绝、弱化成功保证或调度差异均需重新检查 |

每例从空白声明正向建立一次，再从原件反编译验证可提升区域。相同输入、宿主响应、时钟和初态下按每次图访问核对读取、原生操作、写入前缀、出口、发射与失败。凡新增计数、提前截断、减少读取或改成逐次交付的策略均须单列。移开原件与外部侧车，分别重建纯文本和含精确实现的自包含包。首次输出比字节、槽与对象身份、原始边序、双延迟和布局。随后重载、局部改名、重绑、编辑一条平行路径及无源码补丁回放。执行一致不能代替独立字节验证。
