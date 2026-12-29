# 从 BallanceSource 读懂模块边界

[模块与对象依赖 0.2 冻结规范](README.md) · NeMoFlow `6cd9205` · BallanceSource `5dba995`

旧写法摘自上述 BallanceSource 版本。新写法按冻结规范展示真实对象、槽位和事件，**尚未编译或回放**。示例有意只展示相关部分，分段摘录不表示把原有声明、边和脉冲重新排序。链接以两个仓库为同级目录。

[启动](#display) · [参数 486](#storage) · [教程](#tutorial) · [六处写回](#physics) · [宿主与脚本](#host) · [按钮](#menu) · [35 项分组](#picker) · [路由](#routes) · [清点](#baseline)

所有新写法示例显式配置同一工程根 `BallanceSource/`，库根为对应版本重新生成的 NeMoFlow 声明库。`game/base/boot/../../data` 和 `game/3D Entities/Menu/../../ui` 分别归一为 `game/data`、`game/ui`。只用入口目录作根应报越界。下列新文件名用于解释迁移后的模块划分，基线仍保留旧文件。

资源按声明处重定位。[原对象表](../../../../BallanceSource/src/base/objects.nmf#L531) 的 `bytes_file("meshes/planeMesh.bin")` 若随声明移至 `game/base/world.nmf`，改写成 `bytes_file("../../src/base/meshes/planeMesh.bin")`。若声明保留在 `src/base/` 则保持原路径。两条路径须指向同一规范文件且内容摘要一致。

<a id="display"></a>

## 1　启动时扫描显示模式

### 旧写法要拼三份文件

[base.nmf 第 10–14 行](../../../../BallanceSource/game/base/base.nmf#L10)在 `defaultLevel` 内包含图，在[第 256 行](../../../../BallanceSource/game/base/base.nmf#L256)才包含文档对象。这里把相隔的行放在一起。

```nmf
script defaultLevel for level {
    @[saved_active: true] in start;
    // …
include "boot/screenModes.nmf";
    // …
include "boot/syncDisplay.nmf";
    // …
}
include "../../src/base/objects.nmf";
include "settings.nmf";
```

[screenModes.nmf](../../../../BallanceSource/game/base/boot/screenModes.nmf#L1) 中的两个输入都是裸名，来源却完全不同。

```nmf
graph screenModes {
    in input;
    out output;

    local installedDriver: int = 0;
    local installedMode: int = 0;

    wire bOutput: float = O.Convert(heightOutput);
    wire aOutput: float = O.Convert(widthOutput);

    node ttListScreenModesScreenModes: "TT List ScreenModes" with {
        pin "Driver ID": int = installedDriverOutput;
        pin "Return: Modes": CKDataArray = screenModes2;
        pout "Installed Mode": int as installedModeOutput writes installedMode;
    }
    // …
}
```

| 原名 | 实际来源 | 该图用它做什么 |
|---|---|---|
| `screenModes2` | [DataArray 6182，原名 ScreenModes](../../../../BallanceSource/src/base/objects.nmf#L786) | 列举、遍历和筛选模式，10 个位置引用同一张表 |
| `displayDriver` | [DataArray 6174](../../../../BallanceSource/src/base/objects.nmf#L681) | 接收驱动列表 |
| `gameSettings` | [DataArray 6170](../../../../BallanceSource/src/base/objects.nmf#L617) | 存储驱动与模式，读取播放器状态 |
| `installedDriverOutput` | [本图稍后声明的原生输出](../../../../BallanceSource/game/base/boot/screenModes.nmf#L77) | 供枚举节点读，另发布到 `installedDriver` |
| `O` | [入口第一行](../../../../BallanceSource/game/base/base.nmf#L1) | 提供数值转换 |
| `data/SetInt.nmf` | [祖先目录下的模板](../../../../BallanceSource/game/data/SetInt.nmf) | 在本图生成写表节点 |

### 新写法把资源选择留给脚本

拟把文档配置直接放在入口。脚本模块和对象模块相互引用，入口各装配一次。示例只列出有关实例，迁移整份文档时保留其他脚本的相对次序。

```nmf
// base.nmf
mount "./scripts.nmf" as Boot;
mount "./world.nmf" as World;

document {
    // 原 settings.nmf 的格式、管理器和存档字段
}
```

```nmf
// world.nmf
import "./scripts.nmf" as Boot;

export object level: Level {
    id: 77;
    name: "Level";
    // 原 scenes.initial.members 中的脚本身份写 &Boot.defaultLevel
    // 原 level 自引用仍写 &level
    // 其余字段省略
}

export object displayModes: DataArray {
    id: 6182;
    name: "ScreenModes";
    scripts: [];
    columns: [
        {name: "Mode", padding: 12272, type: int}, {name: "Width", type: int},
        {name: "Height", type: int}, {name: "Bpp", type: int}
    ];
    rows: [];
    sorting: {order: 0, column: 0, key_column: 0};
}
// 同法公开 displayDrivers、gameSettings、dbOptions，保留各自原名和身份
```

上面是声明摘录。实际对象表中 `dbOptions`、`gameSettings`、`displayDrivers` 先于 `displayModes`。场景成员中的 `&screenModes2` 同时改为 `&displayModes`。对象仍只有一份。显示扫描与同步都由脚本发起，两个调用写在各自原有位置。

```nmf
// scripts.nmf
import "./world.nmf" as World;
import "./boot/screenModes.nmf" as Display;
import "./boot/syncDisplay.nmf" as Video;

@[behavior_state: {flags: 0x00004003}]
@[name: "Default Level"]
export script defaultLevel for &World.level {
    @[saved_active: true] in start;

    // …
    node scan: Display.ScanModes(
        modes: &World.displayModes,
        drivers: &World.displayDrivers,
        settings: &World.gameSettings,
    );

    // …这里仍有其他启动节点
    node applyDisplay: Video.ApplyMode(
        modes: &World.displayModes,
        settings: &World.gameSettings,
        options: &World.dbOptions,
        driver: scan.installedDriver,
        mode: scan.installedMode,
    );

    // 只摘录相关路由，保留各自原位置
    flow scan -> loadDatabase;
    flow loadDatabase -> applyDisplay;
    // …
    flow applyDisplay -> introStart;
    // …
    flow setLanguage -> scan;
}
```

扫描器只知道它需要三张数据表。图内名字由接口提供，`O` 和写表动作由本文件导入。两个编号仍是本图已有的 `local`，不为跨文件访问额外生成两个输出。

```nmf
// boot/screenModes.nmf
import operations as O;
import "../../data/cells.nmf" as Cells;

export block ScanModes(
    object modes: DataArray,
    object drivers: DataArray,
    object settings: DataArray,
) {
    in input;
    out output;
    export local installedDriver: int = 0;
    export local installedMode: int = 0;

    wire height: float = O.Convert(heightOutput);
    wire width: float = O.Convert(widthOutput);

    node listModes: "TT List ScreenModes" with {
        pin "Driver ID": int = detectedDriver;
        pin "Return: Modes": CKDataArray = modes;
        pout "Installed Mode": int as detectedMode writes installedMode;
    }
    // …筛选、遍历和保留原有的失败处理
    inline saveMode: Cells.StoreInt(
        table: settings, row: 0, columnIndex: 1, value: detectedMode,
    );
    // …
    node listDrivers: "TT List Driver" with {
        pin "Driver List": CKDataArray = drivers;
        pout "Installed Driver": int as detectedDriver writes installedDriver;
    }
    // …
    flow listModes.OK -> saveMode.store;
    flow saveMode.store.Found -> insertColumnNot4_3;
    // …
}
```

写表组件原来从 [SetInt.nmf](../../../../BallanceSource/game/data/SetInt.nmf) 替换五个记号。现在由实例名区分调用，表是对象身份，行列是编译期整数，值在节点执行时从原来的输出读。这个版本只覆盖固定表、静态行列和实时整数输入的使用点，不能把动态行列或别的类型强套进来。

```nmf
// data/cells.nmf
export inline block StoreInt(
    object table: DataArray, row: int, columnIndex: int, read value: int,
) {
    export node store: "Set Cell" with {
        target Target: CKDataArray = table;
        pin "Row Index": int = row;
        pin "Column Index": int = columnIndex;
        pin Value: int = value;
    }
}
```

`saveMode` 本身没有运行实例。展开后只有原来的一个 Set Cell。上述例子保留 `detectedMode` 与 `installedMode` 两个不同的参数身份，不能因为二者在正常执行时数值相同就合并。

### 同一张表和别的图的状态如何区分

[原 syncDisplay.nmf](../../../../BallanceSource/game/base/boot/syncDisplay.nmf#L25) 同时写 `screenModes.installedMode` 和 `screenModes2`。前者来自兄弟图，后者来自文档。新文件把来源类别直接写出来。

```nmf
// boot/syncDisplay.nmf
import operations as O;
import "../../data/cells.nmf" as Cells;

export block ApplyMode(
    object modes: DataArray,
    object settings: DataArray,
    object options: DataArray,
    read driver: int,
    read mode: int,
) {
    in input;
    out output;
    // …
    node restoreMode: "TT Change ScreenMode" with {
        pin "Driver ID": int = driver;
        pin "ScreenMode ID": int = mode;
    }
    // …
    node findFallback: "Iterator If" with {
        target Target: CKDataArray = modes;
        pin Column: int = 1;
        pin Operator: CK_COMPOPERATOR = "Equal";
        add pin "Reference Value": int = 640;
        // 其他输出省略
    }
}
```

审阅时先把 `&World.displayModes` 的声明跳转到 DataArray 6182，再把 `scan.installedMode` 跳转到扫描器的公开位置。前者不能因为有同名变量而改变，后者不能在创建 `applyDisplay` 时采样。故意把 `driver` 绑到整张表、删掉 `export` 或忘记挂载 World，必须在不同阶段给出具体诊断。三张表同属 DataArray，仅靠标称类还不能发现两张同类表互换。若需保证列契约，应另外提供可核验的列模式，不能根据名字猜测。

<a id="storage"></a>

### 无损参考版如何保留参数 486

上面是 `game/` 的维护写法。单独看 `src/base/` 的无损参考版。[原声明](../../../../BallanceSource/src/base/scripts/defaultLevel.nmf#L37)内的一个输出同时有自己的名字和写入目的。

```nmf
local installedMode: int = 0;
// 节点 ttListScreenModesScreenModes 内
pout "Installed Mode": int as installedModeOutput writes installedMode;
```

[参数声明](../../../../BallanceSource/src/base/parameters.nmf#L594)和[图的保存列表](../../../../BallanceSource/src/base/document.nmf#L1467)都出现带点的单一名字。[输出列表](../../../../BallanceSource/src/base/document.nmf#L1746)则属于另一个实例。

```nmf
object "defaultLevel.screenModes.installedMode": ParameterLocal {
    id: 486;
    name: "Installed Mode";
}
// document 的不同记录节选
instance: &defaultLevel.screenModes,
locals: [ /* … */ &"defaultLevel.screenModes.installedMode", /* … */ ]
// …
instance: &defaultLevel.screenModes.ttListScreenModesScreenModes,
pouts: [&"defaultLevel.screenModes.installedModeOutput"]
```

新写法把图改名为 `scan`，枚举节点改名为 `listModes`，持久对象改用可读符号 `modeCell`。保留图内 `installedMode` 和输出别名 `detectedMode`。既有保存信息仍放在原文档层，下面摘录相关字段。

```nmf
// src/base/parameters.nmf
export object modeCell: ParameterLocal {
    id: 486;
    name: "Installed Mode";
}
```

```nmf
// src/base/base.nmf，按原先脚本、对象、参数次序组成
mount "./scripts.nmf" as Boot;
mount "./objects.nmf" as World;
mount "./parameters.nmf" as Params;

document {
    // 其余字段省略
    storage: [
        {local: &Boot.defaultLevel.scan.installedMode, parameter: &Params.modeCell}
    ];
    script_bindings: [
        // …
        {
            symbol: &Behavior_660, index: 659, id: 737, name: "Screen Modes",
            instance: &Boot.defaultLevel.scan,
            settings: {
                locals: [ /* 前项 */ &Params.modeCell, /* 后项 */ ]
            }
            // …
        },
        // …
        {
            symbol: &Behavior_411, id: 488,
            instance: &Boot.defaultLevel.scan.listModes,
            settings: {
                pins: [&Params.driverIdInput, &Params.returnModesInput],
                pouts: [{packed: &modeResult}]
            }
            // …
        }
    ];
    // object_order 中原位置也写 &Params.modeCell
}
```

`Params` 也要公开两个已声明的输入。输出 `modeResult` 在原件中没有独立的参数声明。绑定 488 没有 `index`，按[打包槽恢复规则](../../../src/documents/document_scripts.c#L6453)在自己的输出列表中提供身份。`detectedMode` 指向这个槽，不依赖 `modeResult` 的拼写。`writes installedMode` 的目的仍是 486。[同步图](../../../../BallanceSource/src/base/scripts/defaultLevel.nmf#L754)读取后者。两者绝不能按值合并。

也可保持持久对象名不动，写 `&Params."defaultLevel.screenModes.installedMode"`。整段引号只表示单一符号。验收时再把 `scan` 改名、调整导入别名、在另一模块引入同名对象，检查各处仍指向 486，原有名称、输出、边、对象次序和首编字节不变。删掉配对、把目的指向打包输出或把保存路径当普通读取，均应失败。

<a id="shared"></a>

### 打包输出由两个独立输入共享

[第一个输入 424](../../../../BallanceSource/src/base/parameters.nmf#L285) 与 [第二个输入 426](../../../../BallanceSource/src/base/parameters.nmf#L305) 旧写法均为 `source: &"loadingManager.registerActivateInitScript.subStringOutput"`。[节点 400](../../../../BallanceSource/src/base/document.nmf#L855) 按原型提供该输出，[两条运算](../../../../BallanceSource/src/base/scripts/loadingManager.nmf#L16)各读它一次。新的参数文件不需要导入入口。它只声明两个输入依赖同一保存身份。

```nmf
// src/base/parameters.nmf
export saved subString: ParameterOut;
export object subStringInput: ParameterIn {
    id: 424;
    name: "Pin 1";
    direct: {type: guid"6bd010e2-115617ea", source: &subString};
}
export object subStringInput2: ParameterIn {
    id: 426;
    name: "Pin 0";
    direct: {type: guid"6bd010e2-115617ea", source: &subString};
}
```

```nmf
// 入口 script_bindings 中节点 400 的摘录
{
    symbol: &Behavior_192, id: 400,
    instance: &Boot.loadingManager.registerActivateInitScript.getSubString,
    settings: {
        pins: [
            &Params.stringInput,
            {packed: &startInput, constant: &startValue},
            {packed: &lengthInput}
        ],
        pouts: [{packed: &Params.subString}]
    }
    // …
}
```

[String 输入 395](../../../../BallanceSource/src/base/parameters.nmf#L202) 有独立记录。另两个输入按原序打包。[Start 为 0，Length 来自输出](../../../../BallanceSource/src/base/scripts/loadingManager.nmf#L31)，只有前者有配套常量。父图 [locals 原位置](../../../../BallanceSource/src/base/document.nmf#L721) 把 `&"startInput#value"` 换为 `&startValue`，不再解析名字后缀。

验证时沿两个 `direct.source` 回溯，均须到同一个真实输出。不能因有两个使用点就为它生成两份记录。删除打包供给、再声明一个同名对象、把另一槽也绑定为 `&Params.subString` 或把预声明改成 `ParameterIn`，均应拒绝。

<a id="tutorial"></a>

## 2　教程的加分道具已经拾取了吗

[原脚本](<../../../../BallanceSource/game/3D Entities/Gameplay/Gameplay.nmf#L425>)持有 `tutorialId`。[加分分支](<../../../../BallanceSource/game/3D Entities/Gameplay/tutorial/waitForGoal.nmf#L77>)还读取另一个脚本的状态。

```nmf
flow on watch as checkBonus {
    let alreadyCollected = gameplayIngame.tutorialTransExtrapoint;
    if !alreadyCollected {
        emit getTutExtraPoint;
    }
}

use "BallNear.nmf"(Radius: 18, Near: 40, Far: 60);
flow skipBonus -> skip;
flow on checkBonus.True as skipBonus {
    tutorialId = tutorialId + 1;
}
```

[BallNear.nmf](<../../../../BallanceSource/game/3D Entities/Gameplay/tutorial/BallNear.nmf#L1>) 表面上只接收三个数，实际上还要求调用处存在 `gameplayIngame.activeBall` 和 `landmark`。五个不同的到达条件共用这个模板。

主玩法脚本公开当前球和已拾取标志。等待图对两者都只读，[教程演示](<../../../../BallanceSource/game/3D Entities/Gameplay/tutorial/lessons/extrapoint.nmf#L67>)还会写入该标志。教程在创建等待图时明确提供球、已拾取标志和可修改的章节。下例只展示与加分条件有关的接口切片，整图的其他依赖同样要声明。

```nmf
// Gameplay 的脚本模块
import "./world.nmf" as World;
import "./tutorial/goals.nmf" as Goals;

export script gameplayIngame for &World.allGameplay {
    // …
    export local activeBall: CK3dEntity = none;
    // …
    export inout local tutorialTransExtrapoint: bool = false;
}

export script gameplayTutorial for &World.allGameplay {
    // …
    local tutorialId: int = 0;
    // …
    node waitForGoal: Goals.WaitForGoal(
        ball: gameplayIngame.activeBall,
        collected: gameplayIngame.tutorialTransExtrapoint,
        chapter: tutorialId,
    );
    // …instructions 仍在中间
    graph runLesson(inout bonusTaken: bool = gameplayIngame.tutorialTransExtrapoint) {
        // …
        graph extrapoint(inout taken: bool = bonusTaken) {
            // …
            node setTutorialTransExtrapoint: Identity(true) writes taken;
        }
    }
    // …
}
```

```nmf
// tutorial/goals.nmf
import operations as O;
import "./proximity.nmf" as ProximityChecks;

export block WaitForGoal(
    read ball: CK3dEntity,
    read collected: bool,
    inout chapter: int,
) {
    in listen;
    out reached;
    out tutorialOff;
    // …
    graph bonus(
        read currentBall: CK3dEntity = ball,
        read alreadyTaken: bool = collected,
        inout lesson: int = chapter,
    ) {
        in watch;
        out arrived;
        out skip;

        node findBonus: Op(O."Get Object By Name"("Tut_ExtraPoint"))
            as landmark with { pout res: CK3dEntity; }
        flow findBonus -> proximity.arrival.In;
        enqueue proximity.arrival.EnterRange -> proximity.arrival.Off;
        dispatch proximity.arrival.EnterRange -> arrived;

        flow on watch as checkBonus {
            let alreadyCollected = alreadyTaken;
            if !alreadyCollected {
                emit findBonus;
            }
        }

        inline proximity: ProximityChecks.BallNear(
            ball: currentBall, targetEntity: landmark,
            radius: 18, nearDistance: 40, farDistance: 60,
        );
        flow skipBonus -> skip;
        flow on checkBonus.True as skipBonus {
            lesson = lesson + 1;
        }
    }
    // …
}
```

```nmf
// tutorial/proximity.nmf
export inline block BallNear(
    read ball: CK3dEntity, read targetEntity: CK3dEntity,
    radius: float, nearDistance: float, farDistance: float,
) {
    export node arrival: "TT Scaleable Proximity" with {
        pin Distance: float = radius;
        pin ObjectA: CK3dEntity = ball;
        pin ObjectB: CK3dEntity = targetEntity;
        // 原有采样间隔、XZ 轴、阈值和事件标签保持原样
    }
}
```

`ball` 必须在每次检查距离时读取，变球后仍然正确。`let` 保留原分支的一次读取。`lesson`、`chapter` 和 `tutorialId` 指向同一位置，赋值仍是同一次原生发布。查找道具的操作保持运行时执行。原来的 `checkBonus.True` 是检测“已拾取”为真时的原生出口，不能按表面 `!` 自行翻转。将上述内嵌 `bonus` 独立成积木时，可以把它的三项绑定直接写在实例化处，不需要额外的转发图。

<a id="physics"></a>

### 换球时写回另一分支的物理参数

[Gameplay.nmf](<../../../../BallanceSource/game/3D Entities/Gameplay/Gameplay.nmf#L21>) 先放 `transformBall`，后放 `ballLifeCycle`。两边各有一个叫 `physicalizeNewBall` 的图。六个位置归[出生分支](<../../../../BallanceSource/game/3D Entities/Gameplay/play/ballLifeCycle.nmf#L231>)所有。[换球分支](<../../../../BallanceSource/game/3D Entities/Gameplay/play/transformBall.nmf#L131>)在物理化时读取这些参数，又在[查询结果](<../../../../BallanceSource/game/3D Entities/Gameplay/play/transformBall.nmf#L190>)中写回。

```nmf
// 旧，两个节点中的片段
pin Friction: float = ballLifeCycle.newBall.physicalizeNewBall.friction;
add pout Friction: float writes ballLifeCycle.newBall.physicalizeNewBall.friction;
```

新写法在同一脚本模块声明一次物理参数组。下面只展开这六条跨图依赖，其他端口、状态、节点和绑定省略。图的先后次序保持不动。

```nmf
bundle BallPhysics {
    inout friction: float;
    inout elasticity: float;
    inout mass: float;
    inout collisionGroup: string;
    inout linearDamping: float;
    inout angularDamping: float;
}

// gameplayIngame 内，先声明使用者
graph transformBall(bundle physics: BallPhysics = ballLifeCycle.physics) {
    // …
    graph physicalizeNewBall(bundle material: BallPhysics = physics) {
        // physicalizeActiveBall 等节点的各个 pin 原位读取
        // pin Friction: float = material.friction;
        // …
        node getKeyRowPhysicalizeGameBallArray: "Get Key Row" with {
            // 原 target、Key Value 和 Ballname 略
            add pout Friction: float writes material.friction;
            add pout Elasticity: float writes material.elasticity;
            add pout Mass: float writes material.mass;
            add pout CollGroup: string = "" writes material.collisionGroup;
            add pout "Linear Damp": float writes material.linearDamping;
            add pout "Rot Damp": float writes material.angularDamping;
            add pout Force: float;
        }
    }
}
// …中间各项仍在原位置
graph ballLifeCycle {
    // …
    graph newBall {
        // …
        graph physicalizeNewBall {
            // 仍由本图持有六个原 local，保留原顺序和 collGroup 的字节初值
            export bundle physics: BallPhysics = {
                friction: friction, elasticity: elasticity, mass: mass,
                collisionGroup: collGroup,
                linearDamping: linearDamp, angularDamping: rotDamp,
            };
        }
        export bundle physics: BallPhysics = physicalizeNewBall.physics;
    }
    export bundle physics: BallPhysics = newBall.physics;
}
```

以 `material.mass` 为例，写目的逐层回溯到 `transformBall.physics`、`ballLifeCycle.physics`、`newBall.physics`，最后到出生图的 `local mass`。只转交质量时可在拥有图写 `export inout local mass: float = 0;`，父层写 `export inout mass: float = physicalizeNewBall.mass;`，再上一层同理。两种写法只选一种。将任一中间层改为只读视图，必须在重新要求可写或第一次非法写时报告整条链。禁止通过另建六个父图参数解决。

<a id="host"></a>

### 加分道具与页面跳转

[加分道具](<../../../../BallanceSource/game/3D Entities/PH/P_Extra_Point/scripts/pExtraPointMfScript.nmf#L44>)的根图和[更新数组子图](<../../../../BallanceSource/game/3D Entities/PH/P_Extra_Point/scripts/pExtraPointMfScript.nmf#L157>)原来各写一次 `= self`。新写法显式把宿主传到子图。

```nmf
export script pExtraPointMfScript for &World.pExtraPointMf {
    local this: CKBeObject = self;
    // …
    @[behavior_state: {flags: 0x00000000}]
    graph updateArray(host owner: BeObject = self) {
        in input;
        local this2: CKBeObject = owner;
        // …
    }
}
```

重载仍有两份不同所有者的 THIS 参数。替换脚本宿主后两者都随宿主变化。传入 `&World.pExtraPointMf` 或 `this` 应报宿主角色不匹配。

[菜单原调用](<../../../../BallanceSource/game/3D Entities/Menu/Menu.nmf#L12>)只写 `use "ui/OpenOptions.nmf"(Page: showOptions, ReturnTo: menuMain);`。[模板](../../../../BallanceSource/game/ui/OpenOptions.nmf#L6)还使用了全局表和目标脚本。新写法列出三项。

```nmf
// ui/options.nmf
export block OpenOptions(script caller, script page, object params: DataArray) {
    in open;
    out opened;
    node rememberCaller: "Set Cell" with {
        target Target: CKDataArray = params;
        pin "Row Index": int = 0;
        pin "Column Index": int = 1;
        pin Value: Script = caller;
    }
    node openPage: "Activate Script" with {
        pin "Reset ?": bool = true;
        pin Script: Script = page;
    }
    flow openPage -> opened;
    flow open -> rememberCaller;
    flow rememberCaller.Found -> openPage;
}
```

```nmf
// Menu 脚本模块，文件头导入 ../../ui/options.nmf 为 Options，另导入 World
// menuMain 内，menuOptions 是同模块脚本
node showOptions: Options.OpenOptions(
    caller: &menuMain, page: &menuOptions, params: &World.menuScriptParameters,
);
```

[暂停时停止哪个脚本](../../../../BallanceSource/game/base/events/pauseLevel.nmf#L10)则由[运行位置](../../../../BallanceSource/game/base/scripts/levelInit.nmf#L22)提供。使用 `read page: Script`，不能把可能为空的动态值传入 `script page`。

<a id="menu"></a>

## 3　菜单按钮和键盘选择

### 旧写法的零参数模板实际依赖六个名字

[第二关按钮](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L215>)组合了三个文本模板。实际图里 `widget` 和 `caption` 已经是输入，目标开关仍来自外层。

```nmf
graph drawLevel02 {
    in draw;
    out arm;
    out drawn;

    pin widget: CK2dEntity = widgetLevel02;
    pin caption: string = menuInit.stringsStartMenu.mStartBut2Text;

    node ifButtonInactive: "Binary Switch"(buttonInactive);
    use "ui/LevelFont.nmf";
    use "ui/MeasuredLabel.nmf"(Node: textSelected, Widget: widget, Font: selectedOutput2, Text: caption, Align: "Center", Bounds: rect(228.40588, 87.890625, 266.59436, 99.609375));

    use "ui/LevelButton.nmf";
}
```

[LevelButton.nmf](../../../../BallanceSource/game/ui/LevelButton.nmf) 中这段逻辑在选关图里用了十次。

```nmf
template LevelButton() {
    // Disabled levels still draw a caption. Only playable levels arm the mouse listener.
    enqueue ifButtonInactive.False -> selectGameFont03a.normal;
    flow ifButtonInactive.True -> selectGameFont03a.inactive;
    flow draw -> ifButtonInactive;
    flow selectGameFont03a -> textSelected.On;
    flow textSelected."Exit On" -> drawn;
    dispatch ifButtonInactive.False -> arm;
}
```

`draw`、`drawn`、`arm` 属于按钮图，三个节点由三个不同位置提供。[LevelFont.nmf](../../../../BallanceSource/game/ui/LevelFont.nmf) 还直接读取初始化脚本里的两处字体。即使使用点拼对了所有文件名，只要换一个局部名字，也可能把原来的连接弄断。

### 新写法让按钮拥有自己的路由

保留原来已有的按钮图。它公开三个脉冲端口，接收五个已声明的位置。这里给出第二关所用的完整组件形状，保留[文字节点](../../../../BallanceSource/game/ui/MeasuredLabel.nmf)的原生默认值、对象输入和布局值。其他按钮若保存的边界不同，应将该常量提为参数，不能强制统一。

```nmf
// ui/levelChoice.nmf
export block LevelButton(
    read control: CK2dEntity,
    read title: string,
    read disabled: bool,
    read normalFont: "Font Type",
    read disabledFont: "Font Type",
) {
    in draw;
    out arm;
    out drawn;

    pin widget: CK2dEntity = control;
    pin caption: string = title;

    node unavailable: "Binary Switch"(disabled);
    node style: "Parameter Selector" with {
        in "In 0" as inactive;
        in "In 1" as normal;
        pin "pIn 0": "Font Type" = disabledFont;
        pin "pIn 1": "Font Type" = normalFont;
        pout Selected: "Font Type" = 0 as chosenFont;
    }
    node label: "2D Text" with {
        target Target: CK2dEntity = widget;
        pin Font: "Font Type" = chosenFont;
        pin Text: string = caption;
        pin Alignment: Alignment = "Center";
        pin Margins: rect = rect(2, 2, 2, 2);
        pin Offset: vector2 = vector2(0, 0);
        pin "Paragraph Indentation": vector2 = vector2(0, 0);
        @[disabled: true] pin "Background Material": CKMaterial = none;
        @[disabled: true] pin "Caret Size": percentage = 0.099999994;
        @[disabled: true] pin "Caret Material": CKMaterial = none;
        pout "Text Extents": rect = rect(228.40588, 87.890625, 266.59436, 99.609375);
        pout "Line Count": int = 1;
        setting "Text Properties": "Virtools Type 0x4157001D-0x4CC82922" =
            "Screen Proportionnal";
    }

    enqueue unavailable.False -> style.normal;
    flow unavailable.True -> style.inactive;
    flow draw -> unavailable;
    flow style -> label.On;
    flow label."Exit On" -> drawn;
    dispatch unavailable.False -> arm;
}
```

这个组件负责“总要绘制，仅可用时启动鼠标监听”。两条 `False` 边仍按原顺序排队和派发。把它们改成“画完再监听”会改变原生激活时刻。完整组件只适用于第二关和第一关这组，另外八处先保持原图。

| [原图位置](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L215>) | 三个节点的声明顺序 | 标题来源 |
|---|---|---|
| 02、01 | 开关、字体、文字 | 两个不同位置 |
| 05、06 | 文字、开关、字体 | 各自的位置 |
| 07、09、10、11、12 | 字体、文字、开关 | 各自的位置 |
| [Bonus](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L439>) | 字体、文字、开关 | `pin caption: string = "  Twilight Zone";`，前面两个空格保留 |

十处真正相同的是六条路由。03、04、08 和返回按钮不在这十处内。对其他顺序的图，原位保留三个节点及上列标题来源，六条路由直接写在拥有图内或按以下方式在旧 `use` 位置展开。若实参比路由还难读，选直接书写。不得为 Bonus 标题建立临时变量。

```nmf
// ui/levelChoice.nmf 内的另一项定义
export inline block ArmButton(
    source draw, sink testButton, source playable, source locked,
    sink normal, sink inactive, source styled, sink paint,
    source painted, sink drawn, sink arm,
) {
    enqueue playable -> normal;
    flow locked -> inactive;
    flow draw -> testButton;
    flow styled -> paint;
    flow painted -> drawn;
    dispatch playable -> arm;
}

// drawBonus 体内，原三节点之后
inline route: Buttons.ArmButton(
    draw: draw, testButton: ifButtonInactive,
    playable: ifButtonInactive.False, locked: ifButtonInactive.True,
    normal: selectGameFont03a.normal, inactive: selectGameFont03a.inactive,
    styled: selectGameFont03a, paint: textSelected.On,
    painted: textSelected."Exit On", drawn: drawn, arm: arm,
);
```

<a id="picker"></a>

### 选关图的全部 35 项来源

旧图通过[本地参数初值](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L6>)、[键盘分支](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L87>)、[按钮绘制](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L199>)和字体模板使用 18 个文档对象、17 个初始化脚本的位置。下面列出全部这些绑定，省略图内行为和内部连线。每个界面控件仍有自己的身份，标题与控件按业务名称配对，不能按原文件的声明次序配对。

```nmf
// game/3D Entities/Menu/scripts.nmf
import "./world.nmf" as World;
import "../../ui/levelChoice.nmf" as Buttons;
import operations as O;

bundle LevelControls {
    object level01: Entity2D; object level02: Entity2D;
    object level03: Entity2D; object level04: Entity2D;
    object level05: Entity2D; object level06: Entity2D;
    object level07: Entity2D; object level08: Entity2D;
    object level09: Entity2D; object level10: Entity2D;
    object level11: Entity2D; object level12: Entity2D;
    object bonus: Entity2D; object back: Entity2D;
    object normal: Material; object hover: Material; object locked: Material;
    object rows: DataArray;
}

export bundle LevelTitles {
    read level01: string; read level02: string;
    read level03: string; read level04: string;
    read level05: string; read level06: string;
    read level07: string; read level08: string;
    read level09: string; read level10: string;
    read level11: string; read level12: string;
    read back: string;
}

export bundle LevelFonts {
    read back: "Font Type";
    read normal: "Font Type";
    read disabled: "Font Type";
}
```

[menuInit.nmf](<../../../../BallanceSource/game/3D Entities/Menu/scripts/menuInit.nmf#L26>) 的 [stringsStartMenu](<../../../../BallanceSource/game/3D Entities/Menu/scripts/menuInit.nmf#L39>) 与 [fonts](<../../../../BallanceSource/game/3D Entities/Menu/scripts/menuInit.nmf#L389>) 各自决定向外开放哪些位置。脚本层只转交整组。这里按 `export script menuInit` 设计，故公开其签名中的两个接口类型。`LevelControls` 和上文的 `BallPhysics` 只在各自脚本内部传递，保留为模块私有。若拆到别的模块，使用者必须直接导入要拼写的类型。

```nmf
// menuInit 根图
export local lastRow: int = 0;
// …在 stringsStartMenu 内，保留所有原 local
export bundle levels: LevelTitles = {
    level01: mStartBut1Text,  level02: mStartBut2Text,
    level03: mStartBut3Text,  level04: mStartBut4Text,
    level05: mStartBut5Text,  level06: mStartBut6Text,
    level07: mStartBut7Text,  level08: mStartBut8Text,
    level09: mStartBut9Text,  level10: mStartBut10Text,
    level11: mStartBut11Text, level12: mStartBut12Text,
    back: back2,
};
// …在 fonts 内
export bundle picker: LevelFonts = {
    back: gameFont01, normal: gameFont03, disabled: gameFont03a,
};
// …回到 menuInit 根图
export bundle titles: LevelTitles = stringsStartMenu.levels;
export bundle levelFonts: LevelFonts = fonts.picker;
```

`menuStart` 在具体场景中选定控件，`levelPicker` 接口缩为四项。原 [widgetLevel02](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L9>) 也服务于点击检测，仍由选关图保存。`Entity2D` 是对象类，`CK2dEntity` 是参数类型。分组成员只决定原参数的初值来源。字体和文字在原有使用点读取。

```nmf
export script menuStart for &World.allMenu {
    // …
    bundle widgets: LevelControls = {
        level01: &World.mStartBut01, level02: &World.mStartBut02,
        level03: &World.mStartBut03, level04: &World.mStartBut04,
        level05: &World.mStartBut05, level06: &World.mStartBut06,
        level07: &World.mStartBut07, level08: &World.mStartBut08,
        level09: &World.mStartBut09, level10: &World.mStartBut10,
        level11: &World.mStartBut11, level12: &World.mStartBut12,
        bonus: &World.mStartBut13, back: &World.mStartButBack,
        normal: &World.mButtonUpMaterial,
        hover: &World.mButtonOverMaterial,
        locked: &World.mButtonInactiveMaterial,
        rows: &World.menuStartShowHide,
    };

    graph levelPicker(
        bundle controls: LevelControls = widgets,
        bundle labels: LevelTitles = menuInit.titles,
        bundle style: LevelFonts = menuInit.levelFonts,
        read last: int = menuInit.lastRow,
    ) {
        in activate;
        out playLevel;
        out backToMenu;
        local targetArray: CKDataArray = controls.rows;
        // …
        local widgetLevel02: CK2dEntity = controls.level02;
        local widgetLevel01: CK2dEntity = controls.level01;
        // …保留其余 widget 和状态的原始声明位置
        local buttonInactive: bool = false;
        // …
        node drawLevel02: Buttons.LevelButton(
            control: widgetLevel02, title: labels.level02,
            disabled: buttonInactive,
            normalFont: style.normal, disabledFont: style.disabled,
        );
        // …
    }
}
```

### 不把内部导航结构变成公开接口

[键盘图](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L75>)还从选关图内部接收 `hoveredIndex`，保留原来的 `pin hoveredRow`。这条内部依赖不增加 35 个外部输入。表的读取仍经有身份的 `targetArray`。父图[写入 activeRow](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L179>) 和 [oldRow](<../../../../BallanceSource/game/3D Entities/Menu/picker/levelList.nmf#L203>)，而 [menuStart](<../../../../BallanceSource/game/3D Entities/Menu/Menu.nmf#L55>) 原来只读取 `levelPicker.keyboard.activeRow`。

```nmf
// levelPicker 内
graph keyboard(
    read rows: CKDataArray = targetArray,
    read backRow: int = last,
    read hoverIndex: int = hoveredIndex,
    object usual: Material = controls.normal,
    object hover: Material = controls.hover,
) {
    in start;
    in Update;
    out keyPressed;
    pin hoveredRow: int = hoverIndex;
    export inout local activeRow: int = 0;
    local highestRow: int = 0;
    export inout local oldRow: int = 0;
    // …
}
// 父图保留两个原写目的，只向 menuStart 公开读取权限
export read selectedRow: int = keyboard.activeRow;

// menuStart 内
flow on levelPicker.playLevel as chooseDestination {
    let selectedRow = levelPicker.selectedRow;
    if selectedRow < 12 {
        emit toLevelNumber;
    } else {
        emit enterBonusZone;
    }
}
```

源码别名不执行读操作。只有 `let` 在原来的时刻读取一次。行号从零开始，索引 0 到 11 进入普通关卡，索引 12 进入附加关卡。

<a id="routes"></a>

## 4　哪些文件应该合并

[runLesson 的装配位置](<../../../../BallanceSource/game/3D Entities/Gameplay/Gameplay.nmf#L445>)有两处典型边界。

**属性挂在另一个文件的声明上。** 原来主文件写属性，下一行才包含 [showDownArrow](<../../../../BallanceSource/game/3D Entities/Gameplay/tutorial/lessons/showDownArrow.nmf#L1>)。

```nmf
        @[behavior_state: {flags: 0x00000004, priority: 100}]
include "tutorial/lessons/showDownArrow.nmf";
```

新写法把优先级留给实例。所在模块在文件头声明 `import "./tutorial/lessons/showDownArrow.nmf" as Arrows;`，这里假定它与 Gameplay 入口同目录。积木声明在另一个模块内定义，接收当前实体和教程坐标框架。原有两个参数仍归 `runLesson` 所有。

```nmf
@[behavior_state: {flags: 0x00000004, priority: 100}]
node showDownArrow: Arrows.ShowDownArrow(entity: entity, frameEntity: tutFrame);
```

**路由被文件边界截断。** [prepareLesson.nmf](<../../../../BallanceSource/game/3D Entities/Gameplay/tutorial/prepareLesson.nmf>) 只有连接语句，它既使用父图声明的节点，又与后面的连接共同完成派发。把它并回 `runLesson` 的原位置。若需要拆文件，把整个 `runLesson` 作为一个有类型的图移走。

```nmf
// 原来
        flow demonstrate -> lesson;
include "tutorial/prepareLesson.nmf";
        // …
        flow lesson."Out 1" -> tutContinueExit;

// 新写法，runLesson 内原位保留整段，以下只摘录首尾
        flow demonstrate -> lesson;
        flow showRotation -> findOrientationArrows;
        enqueue findOrientationArrows -> fadeIn;
        flow showLookUp -> findUpArrow;
        // …中间各条连接次序不变
        enqueue locateWoodPad -> fadeIn;
        enqueue locateWoodPad -> woodReady.located;
        flow lesson."Out 1" -> tutContinueExit;
```

<a id="baseline"></a>

## 5　基线清点及验证方式

[工程清单](../../../../BallanceSource/files.txt)共 52 份文档，其中 27 份有维护版脚本入口，另 25 份是沿用 `src/` 的纯数据文档。按 `game/` 目录中实际指令行以及当前模板搜索规则清点。数字只描述旧源码，不代表新语法已完成迁移。

| 项目 | 基线 | 设计检查 |
|---|---:|---|
| 维护版 NMF | 340 份 | 27 个脚本入口、250 份目录内的包含文件、63 个实际命中的模板 |
| `include` | 277 处 | 另有 27 份对象文件来自 `src/`。按首个声明粗分，156 份图、62 份脚本、27 份对象、27 份文档，另有 2 份从节点开始，局部声明、模板调用和路由各 1 份 |
| `use` | 1,182 处 | 46 处在所在目录下直接命中，1,136 处需要上溯。迁移按实际命中的文件及声明绑定 |
| 入口内 `include` | base 39、Menu 36、Gameplay 60 | 入口行数可变，完整装配次序、各边身份及参数 owner 不可变 |

### 无损参考版的额外验收样本

单独扫描 `src/` 中的 `parameters.nmf`，从 `source` 引用中排除已独立声明的对象，再与同份 `document.nmf` 中的 `pouts` 逐项相交。按文档和符号去重后，base、Gameplay、Menu、Levelinit 各有 2、4、3、1 个跨文件打包输出，分别被 4、4、4、1 处输入使用。合计 10 个供给、13 个引用。若保持参数模块独立，就对这些输出使用保存预声明。另逐字统计 `document.nmf` 的 `&"…#value"` 共 4,501 处，迁移时逐项按输入和常量角色核验，不能仅因匹配后缀就断定是配套槽。统计不代表已完成迁移。`game/` 的脚本不为此增加保存声明。

### 可复核的反例

- 只把 `screenModes2` 的一次使用换成不存在的名字。当前工具在展开后的入口报“不是常量”。冻结规范要求定位原文件中那个使用点，并提示缺少的对象形参或限定引用。新增同名私有对象不能使错误消失。
- 把对象声明及引用一起改名，保留 ID 6182 和原始名称。当前工具临时副本已验证首编结果相同。新模型还要验证关系图中只有一个对象身份，扫描器和同步器没有各得到一份副本。
- 临时把另一个同名 `LevelFont.nmf` 放在更近的目录。旧查找可能改变，新接口必须稳定解析到原模块。
- 汇合两处相同配置时不可按值去重有身份的参数。专门复查 Intro 卸载、MenuLevel 卸载以及第二关结算进入第三关时的对象激活顺序。以旧工程的逐事件回放作为判据，不能由主要画面相同推定成功。
