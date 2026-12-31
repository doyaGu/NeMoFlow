# 03　Gameplay 教程

[← 选关界面](level-menu.md) · [总览与语言设计](README.md) · [真实 gameplayTutorial](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2636)

**0.4 · 看完石球演示，下一步等什么？** 关字幕，写进度，推进到木球这一课，再等球到达坡道。到达时已经是木球就跳过演示。此时才检查加分道具是否已拾取。

同一份 Gameplay 还有一个容易误合并的例子。换球逻辑两次读取当前球的名字，第一次查物理参数，第二次在命中后选择形状。[新旧代码及逐路径读取次数](data-dependencies.md)与下面的延迟交接共同检验数据和脉冲能否分别保真。

[带值事件对照](component-examples.md)另列需要冻结章节时的作者版本。

## 先读教程脚本

这是原有 [gameplayTutorial](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2636) 根脚本里的手写片段，保留启动、等待、字幕和演示四张子图。相机消息、背景、箭头和结束动作仍归根脚本。`D`、`Opening`、`Goals`、`Captions`、`Demo` 和 `World` 均由根文件直接导入。`startup`、`stage` 在根脚本逐项装配，接口见末节。片段优先展示控制流，未展示的原生声明仍在原位置。

```nmf
local chapter: int = 0;
local arrowsActive: bool = false;
export inout local freeze: bool = false;
local pointActive: bool = false;
export inout local wasInPauseMenu: bool = false;
local fadeTime: Time = 200ms;

view object session: D.Session = &World.ingameParameter;

node opening: Opening.Begin(
    resources: startup, session: session, chapter: inout chapter,
    arrows: inout arrowsActive, freeze: inout freeze, point: inout pointActive,
);
node goal: Goals.Wait(
    chapter: inout chapter, ball: gameplayIngame.activeBall,
    bonusTaken: gameplayIngame.tutorialTransExtrapoint,
    backdrop: opening.display.backdrop,
);
node caption: Captions.Panel(
    display: opening.display, fadeTime: fadeTime, chapter: inout chapter,
    captions: startup.captions, progress: opening.progress,
);
node demo: Demo.Show(
    sender: self, stage: stage, display: opening.display, fadeTime: fadeTime,
    chapter: chapter, ball: gameplayIngame.activeBall,
    bonusTaken: write gameplayIngame.tutorialTransExtrapoint,
    freeze: inout freeze, wasInPauseMenu: inout wasInPauseMenu,
    arrows: inout arrowsActive, point: inout pointActive,
    session: session, owner: &gameplayTutorial,
);

start -> opening;
opening -> disableCamera -> settle;
settle -> [caption.show, showBackdrop, placeArrows];
activation settle: caption.show < showBackdrop < placeArrows;

caption.shown -> demo.begin delay visits(1) loops;
caption.advanced -> goal.begin delay visits(1) loops;
goal.reached -> caption.show delay visits(1) loops;
demo.finished -> caption.hide delay visits(1) loops;

goal.complete -> clearTutorialFlag;
clearTutorialFlag.Found -> endTutorial;
```

对照[根图原件](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4427)。四次交接在本图各经过一次结算。编译器核对原 owner、循环标记、双延迟、挂起状态及原始交错位置。开场的三条路径表示要启动什么，`activation` 约束它们在同一次相机稳定后按何种顺序收到请求。[删掉契约会得到相反的普通展开序](control-flow.md)。字幕先收到请求，不保证先画完。图结束才结算延迟，下一次合格访问的帧号由宿主决定。展示时把启动步骤放在一起，不能按本页段落重排物理条目。保形源码沿用原件的分行连线、图端口和声明顺序。`opening` 只有一个输入和输出。根脚本原有激活入口及保存状态照旧。

| 根动作 | 使用的身份和执行时机 |
|---|---|
| [disableCamera](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2908) | 根脚本宿主发送 CamNav deactivate，单播给 `&World.allGameplay`。收件组和相机独立。保留无 target 的 Send Message |
| settle、showBackdrop、[placeArrows](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4344) | 100ms 原生 Delayer 到达后同时保留字幕、背景与箭头三路。背景取 opening.display.backdrop。箭头读当前球、opening.arrowFrame、stage.camera 和 arrowsActive 的原位置 |
| clearTutorialFlag、endTutorial | 写 session 第 0 行的 tutorialActive 为 false。只有 Found 才停用 `&gameplayTutorial`。保留参数发布和未命中时的状态 |

## 首屏的外部协议

读教程时要同时看到两个出口。**可以进入下一课**由提示组件的正常输出表示。**可以放行外层游戏流程**由独立消息 `Tutorial Ready` 表示。启动完成、消息和演示完成发生在不同位置。

[外层调用者](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L983)在激活教程后才注册等待。收到消息后将第 0 行 rollSoundActive 写为 true，命中才放行。未激活教程的外层旁路保持原样。发送不是确认，不把恢复声音挪入教程结束处理器。

| 提示路径 | 发起的动作 | 交接 |
|---|---|---|
| 继续 | 排入停止继续监听、发送 Tutorial Ready、停止退出监听，派发接受选择 | acceptChoice.enabled 才触发正常输出 |
| 退出 | 排入恢复物理与同一发送节点，派发停止退出监听的请求 | 恢复控制、清教程标记，命中才停用，不走正常演示后继 |
| 等待超时 | 保留 25000ms 计时、按 accepted 决定是否继续循环。到期排入恢复物理和停止两个监听，派发发送节点 | 与退出共享恢复路径，不伪造正常完成 |

下段按触发列出请求。三条触发都指向同一个发送节点。它们只要求提出停止、恢复或接受的请求。若有效果依赖，先把它写成可确认的完成事件。若原生路径必须保持特定交错，则不能用普通扇出替代。继续路径的[第一条边](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3856)与[其他三条](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4087)相隔两百多行。编译器必须核对全图，不能只扫描相邻条目。

`Demo.Show` 把 `host sender`、`stage.actors`、`stage.sounds`、`script owner` 和 session 分别转交给首屏组件。`actors` 是固定组身份，`sounds` 是组引用位置。`sender` 来自根脚本的 self，只限定默认宿主，不额外创建目标槽。

```nmf
node notifyGame: "Send Message" with {
    pin Message: Message = message("Tutorial Ready");
    pin Dest: CKBeObject = actors;
    without target;
}
node playClick: "Send Message" with {
    pin Message: Message = message("Menu_Click");
    pin Dest: CKBeObject = sounds;
    without target;
}

continueTutorial.chosen -> [
    continueTutorial.stopListening, notifyGame,
    quitTutorial.stopListening, acceptChoice.enable,
];
quitTutorial.chosen -> [
    resumePhysics."Set Values", notifyGame, quitTutorial.stopListening,
];
waitForContinue -> [
    resumePhysics."Set Values", continueTutorial.stopListening,
    quitTutorial.stopListening, notifyGame,
];
activation continueTutorial.chosen: continueTutorial.stopListening < notifyGame
    < quitTutorial.stopListening < acceptChoice.enable;
activation quitTutorial.chosen: resumePhysics."Set Values" < notifyGame
    < quitTutorial.stopListening;
activation waitForContinue: resumePhysics."Set Values" < continueTutorial.stopListening
    < quitTutorial.stopListening < notifyGame;

notifyGame -> playClick;
acceptChoice.enabled -> output;
```

三项约束分别覆盖对应的即时请求，不承诺完成顺序。保形写回把每个箭头放回原位，契约本身不占用物理位置。不能从正常出口或发送节点已经置位推断两个监听都已停完。三条路径单独发生时各请求一次发送，保留其 Out 到播放点击音的连接。若同轮就绪，共用节点仍按原有栈与输入位处理，不能依路径数承诺三次消息。恢复物理后还有 CamNav activate 单播、背景隐藏与文字淡出。[原恢复路径](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3854)在隐藏背景后解冻，再写标记。不能从消息发送成功推出已经完成这些动作。

## 项目如何组织章节

**一次改动任务。** 在木球和加分之间插入一课，应该能同时指出下一课、读哪段文字、写哪行进度、哪些跳转需要改变。下面是项目模块 `Book` 的完整映射契约。表格是手写模块的接口说明，不是编译器内建的章节语法。键以模块内公开的常量声明为身份，序号是旧文件的整数位置。增删或重排不能改变已分配的业务键。两个模块分别显式导入 Book。

| 键 | 原序号 | 字幕列 | 进度行 | 成功关闭后的后继 | 演示入口 | 等待该课时的动作 |
|---|---:|---:|---:|---|---|---|
| welcome | 0 | 0 | 0 | rotate | 选择提示 | 直接到达 |
| rotate | 1 | 1 | 1 | lookUp | 旋转 | 直接到达 |
| lookUp | 2 | 2 | 2 | move | 抬头 | 直接到达 |
| move | 3 | 3 | 3 | life | 移动 | 直接到达 |
| life | 4 | 4 | 4 | stone | 生命 | 监听生命道具 |
| stone | 5 | 5 | 5 | wood | 石球 | 监听石球转换点 |
| wood | 6 | 6 | 6 | bonus | 木球 | 监听坡道，已经是木球就跳过 |
| bonus | 7 | 7 | 7 | checkpoint | 加分 | 已拾取就跳过，否则监听加分道具 |
| checkpoint | 8 | 8 | 8 | finish | 检查点 | 监听检查点 |
| finish | 9 | 9 | 9 | 结束 | 恢复物理 | 等待 4000ms |

`Book.keyAt(cursor)` 从已保存的序号得到稳定 int 键，保留一个不与业务键冲突的未知值。`Book.next(cursor)` 查后继并返回其原生序号，末页返回结束位置 10。`Book.captionColumn(cursor)` 和 `Book.progressRow(cursor)` 对无效序号均返回 −1，`Book.next` 对无效序号返回同一结束位置。`Book.valid(cursor)` 等价于序号在表内。以上均为对所有 int 定义的项目纯运算，不能访问表或设备。未匹配的演示仍直接完成，等待阶段未匹配才退出。空表、无效索引或读失败不能推断为演示成功。

**项目级核对。** 对每个可达键检查唯一序号、演示入口、等待入口、正常与跳过后继、列和行。跳过使用同一个后继映射，更新序号后在等待阶段转到对应目标，既不读字幕也不写被跳过的进度。目标连线若直接连到子图，必须和该映射一致。检查跳过链终止并计入同访预算。修改示例为 wood → 新课 → bonus，新课可用新的稳定键和独立列行。wood 的正常关闭与跳过都必须指向新课。旧边仍指向 bonus 或继续用旧终止序号均不通过。

实际[文本装载](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2743)拆十段语言文本写[十列 str](../../../../BallanceSource/src/3D%20Entities/Gameplay/objects.nmf#L99)，而[进度表](../../../../BallanceSource/src/3D%20Entities/Tutorial/objects.nmf#L75)有十一行。额外行原样保留，不能推断成额外章节。增加一课须同时核验每种语言的输入段数、写入布局、实际可用的列行和结束位置。检查依据是项目提供的映射和装配来源，不能从按钮名称、整数连续性或表宽猜测。

## 作者版　等待阶段

以下是读者修改目标选择时看到的处理器，省略现有子图声明。普通 `on` 的合并规则适用于新建图。保形迁移保留[原有 Switch](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3020)、其标签和出口。未证明相同派发、读取与预算时不能自动换成普通处理器。

```nmf
on begin {
    let lesson = Book.keyAt(chapter);
    case lesson {
        Book.welcome, Book.rotate, Book.lookUp, Book.move => { emit advance; }
        Book.life =>       { emit extraLife.watch; }
        Book.stone =>      { emit stonePad.watch; }
        Book.wood =>       { emit ramp.watch; }
        Book.bonus =>      { emit bonus.watch; }
        Book.checkpoint => { emit checkpoint.watch; }
        Book.finish =>     { emit finishDelay; }
        default =>         { emit complete; }
    }
}

ramp.skip -> bonus.watch;
bonus.skip -> checkpoint.watch;
```

这里两条边是本版映射的直接实现。起点和终点都是已有子图端口。没有引入 `checkBonus` 内部脉冲。若改用内部 `pulse` 及事件处理器，需要重验中继多出来的激活和锁存。

坡道和加分组件都持有 `inout chapter: int`，各自推进再发 skip。坡道在进入范围并完成木球查找后才读球。加分只在其 watch 到达时读已拾取标记。以下是两个子图的作者版片段，分别位于各自文件。

```nmf
on findWood {
    let current = ball;
    if current != woodBall {
        emit arrived;
    } else {
        emit advanceChapter;
    }
}

node advanceChapter: Op(chapter + 1) writes chapter;
advanceChapter -> skip;
```

```nmf
on watch {
    let taken = bonusTaken;
    if taken {
        emit advanceChapter;
    } else {
        emit findBonus;
    }
}

node advanceChapter: Op(chapter + 1) writes chapter;
advanceChapter -> skip;
```

两处 `advanceChapter` 分属不同实例，使用同一章节位置。普通处理器不能凭 `inout` 向父图 local 直接赋值。加一和发布仍在原节点激活时发生。`findBonus` 是加分子图原来的按名查询节点。原件的[坡道假出口](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3006)和[加分真出口](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3123)可以被独立引用。新版 `as` 无此能力，另有读者时保留[显式 Test 或编译器保留的组件](control-flow.md)。换成 `if/else` 必须另证未改变激活、读取和失败。

**共享写入检查。** 两个跳过节点和字幕关闭时的推进都可能写同一个章节位置。对每个读写点追踪进入代次、已经锁存的 watch、尚未返回的旧监听、重入、挂起延迟和传递发布。反例是上一次坡道监听仍有待处理出口，此时新一轮字幕也刚好关闭。两次各自合法的加一可能跳过一课。不能从章节表、图上前后关系或一次 `on` 的互斥分支推断三个发布者互斥。`order` 不能排序跨图原生发布。新程序需要证明旧监听已经失效、用明确完成事件串接或拒绝冲突。迁移无法证明时保留包含全部发布者与消费者的原区域。

本表对原有十个序号逐个满足 `Book.next(i) = i + 1`，故原来的加一和[两条直接边](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3273)可留在原位。这个等式不授权换成其他处理器或延后读取。普通到达的背景、日志和 reached 各自保留[原有排队次序](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3252)。

## 字幕如何读取与推进

作者可以把按列读取放到同步动作中。`Rows`、`Book` 由字幕模块直接导入。以下是一次读取的独立接口，输出必须在本次成功后才能用于绘制。

```nmf
export action captionFor(object captions: DataArray, cursor: int) -> string rejects {
    if !Book.valid(cursor) { reject; }
    let index = Book.captionColumn(cursor);
    let text = call Rows.textAt(table: captions, row: 0, index: index) else { reject; }
    return text;
}
```

[原件](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3384)在 show 读第 0 行的动态列。按[表契约](README.md)核验类型、行列范围、文本捕获和空值。对外动作先拒绝未知页，避免访问资源。原生路径若仍能在未知页发起 Get Cell，则两者不能合并。缺行、缺列均不得重放旧输出。原生空文本读取为空串，但存档仍保留原表示。关闭时确认当前序号有效才取 `Book.progressRow(chapter)` 对应的行，写 `progress.pending` 为 false。只有成功才推进。首屏并不保存跨阶段的章节快照。

[原来的推进顺序](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3392)非常重要。

```nmf
flow markComplete.Found -> advanceChapter -> hidden;
flow nextText -> readCaption;
flow readCaption.Found -> caption.On;
enqueue caption."Exit On" -> fadeIn;
dispatch caption."Exit On" -> shown;
flow caption."Exit Off" -> markComplete;
flow fadeout -> caption.Off;
```

保形版只更换连接与送达约束，沿用原有节点名和端口。

```nmf
markComplete.Found -> advanceChapter -> hidden;
nextText -> readCaption;
readCaption.Found -> caption.On;
caption."Exit On" -> [fadeIn, shown];
caption."Exit Off" -> markComplete;
fadeout -> caption.Off;
activation caption."Exit On": fadeIn < shown;
```

这里保留原生 Set Cell 和推进节点。原版行、列映射恰好都等于当前序号，两个访问仍在各自原始执行点。按[原生参数写入](../../../../libnmo/src/engine/kernel/graph/array_ports.c#L197)的实际出口决定是否触发后继。没有复制及发布成功证据时不能提升为高级 `write`。

## 演示阶段　完成之后还可能发生什么

[演示路由](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4289)用同一映射选择入口。普通演示经过 finishDemo 和 510ms 相机稳定时间才发 finished。启动、继续、静默三个时刻不能互相替代。以下展示作者要启动哪些屏障。原件的实际边交错和检查点输入见[逐条对照](control-flow.md)。原件保形实现把 [fadeIn 的八条路径](control-flow.md)按原相对位置展开。下段集中展示同一组请求，只有在跨源交错不影响轨迹时才能这样排版。

```nmf
fadeIn -> [
    rotationReady.visible, lookUpReady.visible, movementReady.visible,
    lifeReady.visible, stoneReady.visible, woodReady.visible,
    bonusReady.visible, checkpointReady.visible,
];

activation fadeIn: rotationReady.visible < lookUpReady.visible < movementReady.visible
    < lifeReady.visible < stoneReady.visible < woodReady.visible
    < bonusReady.visible < checkpointReady.visible;

lesson.Bonus -> showBonus;
locateBonus -> [showDownArrow, fadeIn, bonusReady.located, physicOnOff];
activation locateBonus: showDownArrow < fadeIn < bonusReady.located < physicOnOff;
bonusReady -> extrapoint;
extrapoint -> fadeOut;
```

`locateBonus` 经 [showBonus、pointArrow](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4298) 启动。每个 [Wait For All](../../../../libnmo/src/bb/virtools/logics/streaming.c#L176) 都有自己的输入位。部分满足时继续活动，全部满足才清位并发出。即使当前没有选中某一课也不能删掉其 visible 输入，更不能把每次淡入假想为一组全新屏障。

**只写权要逐层收窄。** 根图将 `bonusTaken: write gameplayIngame.tutorialTransExtrapoint` 交给 Demo.Show。沿[原装配](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4120)再交给 Extrapoint 时写 `tutorialTransExtrapoint: write bonusTaken`，另一个可写成员写 `pointminActiv: inout point`，对应根图的 `pointActive`。将[末端形参](../../../../BallanceSource/game/3D%20Entities/Gameplay/tutorial/lessons/extrapoint.nmf#L6)同步改为 `write tutorialTransExtrapoint: bool`，它只接收[原输出发布](../../../../BallanceSource/game/3D%20Entities/Gameplay/tutorial/lessons/extrapoint.nmf#L77)。若保留末端 `inout`，第二跳必须报缺少读权。监视器从根图独立获得读权，不能从演示组件反借。

[加分演示](../../../../BallanceSource/game/3D%20Entities/Gameplay/tutorial/lessons/extrapoint.nmf#L87)中有两条不同的出口路径。`tracking` 指原 Binary Memory。原件两组边相互穿插。这里按实际位置分别写出两组请求，开头与中间的延迟使用所属图的活动检查。`startTracking` 是原 setPointminActiv，`checkState` 是 ifState。`tracking.enable` 是原 binaryMemory 的启用口。原来的同一条 `delayIfState2` 和 `delayTtScaleableProximity2` 只各建一次。

```nmf
startTracking -> tracking.enable;
startTracking -> checkState delay visits(1);
input -> startTracking;
pickup.EnterRange -> tracking.disable;
outside.ExitRange -> outside.Off;
pickup.EnterRange -> outside.Off;
outside.ExitRange -> tracking.disable;
startTracking -> outside.In delay visits(1);
outside.ExitRange -> output;
pickup.EnterRange -> output;
delayReward -> moveMarker;
pickup.EnterRange -> delayReward;
moveMarker -> markTaken;

activation outside.ExitRange: outside.Off < tracking.disable < output;
activation pickup.EnterRange: tracking.disable < outside.Off < output < delayReward;
```

保持两项契约的成员位置交错。最后一个送达请求是 delayReward，是否先获得执行机会取决于已有激活和优先级。若删契约改成普通扇出，须检出倒计时开始点、停用、已置位出口与重复激活的差异。

| 触发 | 调用方得到的事实 | 仍在运行的工作 |
|---|---|---|
| 进入 3 单位范围 | 可启动 fadeOut | 同轮启动 600ms Delayer。到期执行 Set Position，沿实际出口发布 bonusTaken |
| 离开 40 单位范围 | 也可启动 fadeOut | 本路径不新建延迟写。不能据此取消另一路已经启动的动作 |
| 相邻或同时就绪 | 按两路 Off、disable、出口和 Delayer 的原生顺序处理 | 重复请求遵循原节点计时和合并协议，不复制计时器或再建一个标记槽 |

该输出没有静默保证。等待阶段的读取和仍未结束的写入必须指向同一位置，按真实派发点比较。暂停期间按原生节点的实际访问推进。停用不等价于取消，重启是否清除计时和输入以节点复位契约为准。卸载后不可用旧身份写入新对象。没有证据时保留原图及原生弱引用协议，不自动授予高级跨帧存活保证。

## 传感器只负责采样

[原坡道图](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2976)在启动时查找地标，在到达后才查找木球。下段沿用两个 Op 和传感器的接口，是作者候选。原件先提交 Off 再提交木球查询。下面直接保留这项契约。若删去约束，普通扇出的实际边序反过来。两个目标同优先级且先前都不在栈时，原件先查木球，删约束后先停止监听。`O` 是 operations，`Names` 是直接导入的字符串常量模块。`Sensors` 是同图定义模块。`EnterXZ` 的 `moving` 和 `anchor` 为只读 CK3dEntity 位置，其他配置是编译期实参。它在原位展开一个 `TT Scaleable Proximity`，仅公开原节点 `probe`。端口名称按原件投影，保留原有配置、私有状态、输出别名与计时。

```nmf
watch -> findRamp -> proximity.probe.In;
proximity.probe.EnterRange -> [proximity.probe.Off, findWood];
activation proximity.probe.EnterRange: proximity.probe.Off < findWood;

inline proximity: Sensors.EnterXZ(
    moving: ball, anchor: landmark,
    distance: 4.5, near: 5, far: 10, minFrames: 1, maxFrames: 10,
);
node findWood: Op(O."Get Object By Name"(Names.woodBall)) as woodBall with {
    pout res: CK3dEntity;
}
node findRamp: Op(O."Get Object By Name"(Names.ramp)) as landmark with {
    pout res: CK3dEntity;
}
```

作者版由上文 `on findWood` 消费完成。保形版改用下面一段，替换该处理器与推进节点，不能叠加两次。它保留[原来可被独立引用的 False](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3006)。

```nmf
node checkMaterial: Test(ball != woodBall);
node advanceChapter: Op(chapter + 1) writes chapter;
findWood -> checkMaterial;
checkMaterial.True -> arrived;
checkMaterial.False -> advanceChapter;
advanceChapter -> skip;
```

原图顺序仍需核对，测试节点在 probe 之前，跳过节点在 probe 和 findWood 之间。查找行为保留空引用仍发完成的协议，查询和传感器错误各自独立观察。

| 监听点 | 请求名称 | 进入距离 | 近 / 远 | EnterRange 的两条边 |
|---|---|---:|---|---|
| [生命](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2939) | Tut_ExtraLife | 16 | 23 / 40 | 排入 arrived，派发 stop |
| [石球](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3051) | Tut_SteinTrafo | 14 | 25 / 35 | 排入 arrived，派发 stop |
| [坡道](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2988) | Tut_Rampe | 4.5 | 5 / 10 | 排入 stop，派发木球查询 |
| [加分](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3105) | Tut_ExtraPoint | 18 | 40 / 60 | 排入 stop，派发 arrived |
| [检查点](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3137) | Tut_Checkpoint | 20 | 35 / 50 | 排入 stop，派发 arrived |

五个实例均使用 X/Z、非平方距离、非重心、1–10 帧采样间隔。共用传感器定义，独立保存监听状态。表里的最后一列由调用方连接，不能硬编码进传感器。演示加分道具另有 [3 单位距离和 600ms 延迟写标志](../../../../BallanceSource/game/3D%20Entities/Gameplay/tutorial/lessons/extrapoint.nmf#L76)，与等待阶段 18 单位的监听不是同一次采样。

按[原生传感器](../../../../libnmo/src/bb/terratools/toolbox/geometry.c#L31)规定以下统一测试，独立于地标、玩家和关卡。

1. 同时锁存启动和 Off，先消费 Off 并返回。本次不采样，不能自行清除另一个输入。对照两条路径。若已退栈且不再激活，遗留的 In 位不自动构成新任务。若同访另一子实例再请求 In，即使位仍为真也要重新激活。若此时已经出栈则重新入栈。核对[常规调度](../../../../libnmo/src/engine/kernel/graph/schedule.c#L332)与[虚拟机路径](../../../../libnmo/src/engine/kernel/graph/vm_exec.c#L253)。真正处理启动时先取设置、初始化先前状态，再看原有剩余计数。剩余大于 1 时只递减并请求下次访问。
2. 到采样点才读移动对象和地标。任一为空按参数错误返回。初次有效采样已在范围内也能进入。严格小于阈值为内，等于阈值属于外，是否发 Exit 由历史状态和已启用输出决定。
3. 按原轴、平方设置、舍入和距离计算方式更新输出、下次间隔及先前状态。停用、重启和恢复分开核验。近、远边界和中间距离比较实测间隔，不把访问次数直接等同于渲染帧数。

## 数据与装配

下面是 `dependencies.nmf` 中与进度和显示有关的完整接口。显示文字和显示背景是两个不同的实体。进度表另传给字幕组件，演示组件无需取得它。

```nmf
export schema Session for DataArray {
    tutorialActive: Parameter<bool> at 3;
    rollSoundActive: Parameter<bool> at 4;
}
export schema Progress for DataArray {
    pending: Parameter<bool> at 2;
}
export bundle Display {
    read label: CK2dEntity;
    read backdrop: CK2dEntity;
    read font: "Font Type";
    read spacing: vector2;
    read scale: vector2;
}
```

以下是启动组件在[现有五个显示位置和进度表](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2668)上的公开接口。装配时只连位置，初始化完成后才取值。

```nmf
local tutorialArray: CKDataArray = none;
export view read progress: D.Progress = tutorialArray;
export read arrowFrame: CK3dEntity = tutPfeileFrame;
export bundle display: D.Display = {
    label: tutorialInterface2dEntity, backdrop: tutorialInterfaceBack2dEntity,
    font: fontTutorial, spacing: space, scale: scale2,
};
```

`progress` 绑定 [init 的原位置和实际查询路径](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2759)，初值 none，按名取得 TutorialArray 后才具备访问条件。移除原槽的裸导出，所有外部消费者统一改用 `progress`，原生查询仍向同一位置发布。session 是根脚本对固定对象的显式视图。两者的列都按实际参数身份和传递目的检查。

下面是两个分组的实际展开清单。表内并列字段逐个绑定，字段均保持来源位置和类型。其他参数在首段逐项给出。脚本实际导入 World 的对象文件，按装配规则取得文档实例。

| 分组 | 角色及字段 | 来源 |
|---|---|---|
| startup | `object captions: DataArray`、`object energy: DataArray` | `&World.tutorialtext`、`&World.energy2` |
| startup | `read gameSettingsArray`、`read mFontData01Array`，均为 CKDataArray | gameplayInit 的同名位置 |
| startup | `read font1Texture`、`read anzahlBallTexture`，均为 CKTexture | gameplayInit 的同名位置 |
| startup | `inout bonusCount`、`inout pointsLeft`，均为 int | gameplayEnergy 的同名位置，保留初始化的原生发布 |
| stage | `object actors: Group`、`read sounds: CKGroup` | `&World.allGameplay`、`gameplayInit.allSoundGroup` |
| stage | `read camera: CKCamera`、`read hitStoneKuppel: CKSound` | `gameplayInit.inGameCam`、`gameplayInit.hitStoneKuppel` |
| stage | 只读 `camRotation2`、`up2`、`down2`、`left2`、`right2`，均为 `"Keyboard Key"` | gameplayRefresh 的五个同名位置 |

| 装配项 | 实际来源与权限 |
|---|---|
| startup | [初始化](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2650)所需的游戏设置、字体、能量和 HUD。captions 绑定 `&World.tutorialtext`，按原有动态列号访问，必须验证当次所读列为 str |
| freeze、wasInPauseMenu | [教程脚本](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2641)对外公开的两个可写位置。[init](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2761) 将 chapter 设为 0，将 arrowsActive、pointActive 和 freeze 设为 true，演示与启动共用原位置 |
| stage | [演示依赖](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3402)中的输入、相机、声音、物理开关和演示资源。`camera`、`sounds` 分别为 gameplayInit.inGameCam 和 gameplayInit.allSoundGroup 的位置，`actors` 绑定 `&World.allGameplay`。每个子组件只取所需成员 |
| ball、bonusTaken | `gameplayIngame.activeBall` 只读，`gameplayIngame.tutorialTransExtrapoint` 对演示开放已有发布权限，对监视器收窄为只读 |
| session、owner、sender | `&World.ingameParameter` 与 `&gameplayTutorial`，sender 为根脚本宿主，三者独立。[启动](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2903)先关闭第 0 行的滚动声音，再打开教程标志。正常结束只清除[教程标志](../../../../BallanceSource/src/3D%20Entities/Gameplay/objects.nmf#L43)，不顺带恢复声音 |

组名是对现有字段的分工说明，具体模块要逐项声明和装配。不能凭名字从调用方自动捕获。现行分组不嵌套，必要时将各组并列传入。

## 手工推演

- **连续跳过**　演示 5 完成 → 关闭字幕 → 写进度第 5 行成功 → 编号 6 → 下次合格访问开始等坡道 → 已是木球，编号 7 → 此时才读已拾取标志 → 为真，编号 8 → 直接监听检查点 → 抵达后下次合格访问读第 8 列。第 6、7 页的字幕、演示和进度写入都没有执行。
- **末页退出**　关闭第 8 页后编号 9 → 下次合格访问进入等待 → 4000ms 到达 → 下次合格访问读第 9 列并演示 → 关字幕成功后编号 10 → 下次合格访问目标选择未命中 → 清除教程标记 → 成功才停用。没有读第 10 列的动作。
- **退出首屏**　核对请求 Tutorial Ready、点击音、恢复控制及外层收到消息后的声音写入，提示不发正常完成。移除消息或在 opening 完成时提前发送都改变轨迹。
- **交接后重载**　拾取产生 output 后立即换场景，检查残留 600ms 动作、目标和参数的代次。离开远范围的路径单独运行时不产生这次迟到的写入。
