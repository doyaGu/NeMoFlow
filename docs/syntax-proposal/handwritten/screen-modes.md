# 01　启动时选择显示模式

[总览](README.md) · [选关界面 →](level-menu.md) · [原文件，166 行](../../../../BallanceSource/game/base/boot/screenModes.nmf)

**0.4 · 修改显示策略从这里开始。** 当前安装的驱动和模式会分别发布。只有尚未激活玩家时才尝试选取过滤后的首行。空列表不会自动填入编号 0。

另见[安装结果的结构化返回与原输出的区别](component-examples.md)。本页保留只需要安装编号的单值接口。

## 作者版　什么时候可以继续启动

下列是目标能证明同步调用时的拟议源码。末尾另列从现有文件迁移所需的证据。

```nmf
import "./displayTables.nmf" as Tables;
import "./supportedModes.nmf" as Filter;
import Video as Video;
import Log as Log;

export block ScanModes(
    object drivers: Tables.Drivers,
    object modes: Tables.Modes,
    object settings: Tables.Settings,
) {
    in scan;
    out ready;

    export local installedDriver: int = 0;
    export local installedMode: int = 0;

    on scan {
        let driver = call Video.listDrivers(
            into: drivers, installed: write installedDriver,
        ) else { return; }
        store(settings[0].driver, driver) else {
            call Log.error(text: "TT List Driver ERROR");
            return;
        }

        let mode = call Video.listModes(
            driver: driver, into: modes, installed: write installedMode,
        ) else {
            call Log.error(text: "TT List ScreenModes ERROR");
            return;
        }
        store(settings[0].mode, mode) else { return; }
        call Filter.keepSupported(modes: modes) else { return; }

        let active = fetch(settings[0].playerActive) else { return; }
        if !active {
            call Filter.chooseFirst(modes: modes, settings: settings) else { return; }
        }
        emit ready;
    }
}
```

### 装配时明确传哪三张表

[原件](../../../../BallanceSource/game/base/scripts.nmf#L299)已经使用了具名实参。

```nmf
node screenModes: Display.ScanModes(
    modes: &World.screenModes2,
    settings: &World.gameSettings,
    drivers: &World.displayDriver,
);
```

手写版只在装配处增加表视图，给原来的对象加上可检查的列契约。调用方仍决定三张表的身份。下面是 `defaultLevel` 的装配片段，`World` 和 `Display` 分别来自显式导入的对象模块和本页模块。保留[原有接续顺序](../../../../BallanceSource/game/base/scripts.nmf#L417)。

```nmf
view object drivers: Tables.Drivers = &World.displayDriver;
view object modes: Tables.Modes = &World.screenModes2;
view object settings: Tables.Settings = &World.gameSettings;

node screenModes: Display.ScanModes(
    modes: modes, settings: settings, drivers: drivers,
);
setLanguage -> screenModes.scan;
screenModes.ready -> loadDatabase;
```

设置与安装值由两个组件分开消费。对照[同步组件的装配](../../../../BallanceSource/game/base/scripts.nmf#L371)和[实际启动边](../../../../BallanceSource/game/base/scripts.nmf#L415)。原 `flow screenModes -> loadDatabase;` 已在上文展开，下面接续它。`SyncDisplayModule` 从项目直接导入。`activateScript` 与 `sendStartMenu` 是根图原有节点。

```nmf
node syncDisplay: SyncDisplayModule.SyncDisplay(
    installedDriver: screenModes.installedDriver,
    installedMode: screenModes.installedMode,
    dbOptions: &World.dbOptions,
    gameSettings: &World.gameSettings,
    screenModes2: &World.screenModes2,
);
loadDatabase -> syncDisplay;
syncDisplay -> introStart;
introStart -> [mainLoading, delayer];
activation introStart: mainLoading < delayer;

activateScript -> sendStartMenu delay visits(2) as delaySendStartMenu;
```

`introStart` 原来的两个请求[相隔十行](../../../../BallanceSource/game/base/scripts.nmf#L421)。这里为阅读集中，保形写回在原 421 和 431 两处各写一条箭头，保留其间的其他路径。`delaySendStartMenu` 仍在原 415 处，两个计数均为 2 的新路径可以直接创建。重载带剩余状态的旧路径另验触发、到达和复位。改变连接只影响启动路径，枚举和发布安装值的读写契约仍须单独验证。

`installedMode` 是刚枚举到的安装值。改写 `settings[0].mode` 不回写这个位置。[SyncDisplay](../../../../BallanceSource/game/base/scripts.nmf#L371) 仍然分别获得安装值和设置表。两个动作的目标接口都声明 `write installed: int`。调用者只转交指定的安装值位置。原生动作按输出协议向这个目的发布，调用返回本次成功输出的值。不能先发布再从可能被其他发布者改写的目的槽取回结果。

`Tables` 由装配文件直接导入，与两个消费者导入的是同一组声明。三个对象来自装配清单中三个不同的声明。此处的角色不允许互相别名，不能让改写结构的枚举覆盖设置表。[SyncDisplay](../../../../BallanceSource/game/base/scripts.nmf#L371) 继续由根脚本独立传入 `gameSettings: &World.gameSettings` 和 `screenModes2: &World.screenModes2`，满足原始 DataArray 接口。此处没有从视图反推裸位置。两条直接装配路径指向相同对象，合并其访问、结构失效和别名证据。同步动作要求新建图的目标具备相应证据，保形迁移保留原公开输入和输出名。

## 读到下一层才看筛选策略

`supportedModes.nmf` 是普通项目模块。下面特意保留两阶段算法和删行顺序。调用者不用知道标记列如何建立。

```nmf
import "./displayTables.nmf" as Tables;
import Rows as Rows;
import Float32 as F;

export action chooseFirst(object modes: Tables.Modes, object settings: Tables.Settings) rejects {
    let first = fetch(modes[0].id) else { reject; }
    store(settings[0].mode, first) else { reject; }
}

export action keepSupported(object modes: Tables.Modes) rejects {
    let excluded = call Rows.appendFlag(table: modes, name: "Not 4:3?");
    let count = call Rows.count(table: modes);

    for i in 0..count {
        let width  = fetch(modes[i].width)  else { reject; }
        let height = fetch(modes[i].height) else { reject; }
        let ratio = F.divide(F.fromInt(width), F.fromInt(height));
        if ratio < 1.333 || ratio > 1.3334 {
            store(modes[i, excluded], true) else { reject; }
        }
    }

    call Rows.removeEqual(field: excluded, value: true);
    call Rows.drop(field: excluded);
    call Rows.removeBelow(field: modes.width, value: 640);
    call Rows.removeAbove(field: modes.width, value: 1600);
    call Rows.removeUnequal(field: modes.depth, value: 16);
}
```

`excluded` 仅属于本次 `keepSupported`。动作入口已经验证表宽为四列。创建成功后可借用，删除后不能再借用。筛选阶段中途 `reject` 只交付“未完成”，保留原始故障位置与已完成的修改。`chooseFirst` 中两处未命中都在原件停止，没有可区分的业务后继。需要区分原因的接口应保留两个路径。

### 库操作的前后条件

| 调用 | 本次需要的证据 | 失败时仍看得见什么 |
|---|---|---|
| `listDrivers`、`listModes` | 目标可独占重建，完成时分别符合 Drivers、精确四列 Modes，行数与设备枚举一致。已安装输出发布到指定位置，返回这一次输出的快照 | 原有列、行及借用全部失效。无 OK 不发布安装值。即使失败也核对实际清空与重建前缀 |
| `appendFlag` | 有改表权，验证追加位置为 4、类型为 Parameter 布尔列、初值全假、原有列和行保持。把已核验的新句柄交给调用者 | 本作者接口没有业务拒绝。未满足后置条件走 Fault，绝不交付伪句柄 |
| `count` 与遍历 | 行数可表示、成本在预算内。结构稳定，无未知重排、重入、并发删行或参数别名改写 | 读行或写标记时未命中立即拒绝，临时列仍在。对五列表再次直接调用违反前提，正常重扫从重新枚举开始 |
| `removeEqual` | 只借用布尔列，按原次序删行。重验行序与幸存的参数，保留列身份 | 零行命中也正常完成。部分故障按实际删行前缀保留 |
| `drop` | 消耗列句柄，验证恢复四列及各自表示，再建立 width、depth 所需证据 | 不能确认删除就 Fault，禁止用原编号继续删行 |
| 三个整数过滤动作 | 依次按宽度下界、上界、色深筛选，均使用直接 int 列 | 删行计数、Found 和 Not Found 及后继分别记录 |

- `Rows` 属于库。四个删除动作都将“本轮没有符合条件的行”和“已删除”列为正常完成，保留各自出口轨迹。引擎错误仍按错误契约传播。删列在正常路径发生，拒绝时不偷偷加清理边。
- 这里要求枚举结果在扫描期间不被其他写者重排，且行数有目标可证明的上界。原迭代器还会取行号、模式和色深。若取这些值可观察，或循环中有其他节点可重入，就不能把原迭代器换成按索引读取。保留带 `row` / `done` 出口的迭代组件。
- `F` 提供目标相符的二进制单精度转换与除法。不能用整数相乘、精确 4:3 或任意容差近似替换。目标不支持非有限中间结果时，须证明输入范围安全或保留原生运算。不得在新写法里擅自补“高度为零就跳过”。

### 宽高比什么时候计算

[原件的转换](../../../../BallanceSource/game/base/boot/screenModes.nmf#L14)与[计算器](../../../../BallanceSource/game/base/boot/screenModes.nmf#L22)摘录如下。

```nmf
wire bOutput: float = O.Convert(heightOutput);
wire aOutput: float = O.Convert(widthOutput);

node miniCalculator: "Mini Calculator" with {
    pin Operator: CK_BINARYOPERATOR = "/";
    pin a: float from aOutput;
    pin b: float from bOutput;
    pout x: float = 1.3333334 as xOutput;
}
```

保留图结构时，调用方只给扫描组件传表。内部给两份原生运算及它们的消费点起可读名字。`O` 由本模块导入，`widthOutput` 和 `heightOutput` 是[同一迭代器的两个实际输出](../../../../BallanceSource/game/base/boot/screenModes.nmf#L65)。阈值输入同步改为 `pin X: float = aspectRatio;`。

```nmf
wire heightAsFloat: float = O.Convert(heightOutput);
wire widthAsFloat: float = O.Convert(widthOutput);

node computeAspect: "Mini Calculator" with {
    pin Operator: CK_BINARYOPERATOR = "/";
    pin a: float from widthAsFloat;
    pin b: float from heightAsFloat;
    pout x: float = 1.3333334 as aspectRatio;
}

computeAspect -> threshold;
iteratorScreenModes."Loop Out" -> computeAspect;
```

- 绑定时两条线都不求值。[原生计算器](../../../../libnmo/src/bb/virtools/logics/calculator.c#L178)一次正常激活取一次 a、一次 b，再取运算符。先声明高度不等于先读取高度。相同行重复激活两次时，不能省掉第二次转换。模拟失败还要核对输入缺失时的原生默认值与输出发布。
- 阈值读已发布的结果。不能把除法直接内联到两次比较而重复拉取宽高。[阈值实现](../../../../libnmo/src/bb/virtools/logics/calculator.c#L391)先取 X 和 MIN，低于 MIN 时不取 MAX。上文 `let ratio` 只计算一次，`||` 在左真时跳过第二次比较。若阈值有动态来源，必须保留实际读点。
- 空枚举不经 Loop Out 激活计算器。高度为零时原生 float 除法与行为算术故障不能按同一规则猜测。原生输入失败、迭代重入或输出另有读者时，不能仅靠替换为同步循环承诺等价。详见[数据依赖与独立验收](data-dependencies.md)。

若需要明确保留原生参数运算的槽与结果身份，可把上面的两条转换线换成[显式签名绑定](data-dependencies.md)。以下假定[目录中的签名](../../../library/operations.nmf#L196) `Convert(int) -> float` 与原件使用同一实现，仍按先高后宽的声明顺序保存。

```nmf
operation heightAsFloat: O.Convert(int) -> float with {
    pin[0] from heightOutput;
}
operation widthAsFloat: O.Convert(int) -> float with {
    pin[0] from widthOutput;
}
```

消费端分别写 `pin a: float = widthAsFloat.pout[0];` 和 `pin b: float = heightAsFloat.pout[0];`。两种拼法二选一。比较单次有效迭代的拉取序为宽、高，两次则为宽、高、宽、高。未迭代时两者都为零。将高度绑定成宽度即使两者同型也应由输入身份对照检出。

## 表的业务名字只写一次

`displayTables.nmf` 对照 [ScreenModes](../../../../BallanceSource/game/base/objects.nmf#L788)、[Display Driver](../../../../BallanceSource/game/base/objects.nmf#L683) 和 [GameSettings](../../../../BallanceSource/game/base/objects.nmf#L619)。`at` 定位物理列，未列出的列继续保留。只有调用明确要求追加到固定尾部时才需要精确宽度。

```nmf
export schema Drivers for DataArray {
    name: str at 0;
    id: int at 1;
    description: str at 2;
}

export schema Modes for DataArray {
    id: int at 0;
    width: int at 1;
    height: int at 2;
    depth: int at 3;
}

export schema Settings for DataArray {
    driver: int at 0;
    mode: int at 1;
    playerActive: Parameter<bool> at 5;
}
```

物理编号只出现在资源定义和目标证据中。普通项目传参不允许用列名把另一张表的临时标记列接过来。即使两表各自的编号都是 4，也必须拒绝跨表使用。

## 对照原件

[原生筛选](../../../../BallanceSource/game/base/boot/screenModes.nmf#L28)的两个片段，省略无关项。

```nmf
node removeRowIfScreenModes: "Remove Row If" with {
    target Target: CKDataArray = modes;
    pin Column: int = 1;
    pin Operation: CK_COMPOPERATOR = "Less than";
    add pin "Reference Value": int = 640;
    pout "Number Removed": int = 8;
}

flow removeRowIfScreenModes.Found -> removeRowIfScreenModes4;
flow removeRowIfScreenModes."Not Found" -> removeRowIfScreenModes4;
```

只迁移连接时，[同一对原生出口](../../../../BallanceSource/game/base/boot/screenModes.nmf#L162)直写成下面两条。任一出口都要继续筛选，不能简写为只接 Found。两条路径分别保留两个启动点，不改为 `on any(…)` 合并触发。

```nmf
removeRowIfScreenModes.Found -> removeRowIfScreenModes4;
removeRowIfScreenModes."Not Found" -> removeRowIfScreenModes4;
```

页首的 `on scan` 进一步把筛选提升为一次同步程序。若原件会在两次删除之间被其他节点观察，或同批独立激活可能被处理器合并，就只能保留原路径。加上 `as selectMode` 不改变这项判定。

| 原件里需要追的路径 | 手写版保留的决策 |
|---|---|
| [两条转换线、计算器和阈值](../../../../BallanceSource/game/base/boot/screenModes.nmf#L14) | 对每行按原精度计算一次宽高比。等于两个边界都保留 |
| [插入标记列，循环标记，删行再删列](../../../../BallanceSource/game/base/boot/screenModes.nmf#L137) | 扫描中不移动行，结构变化集中到扫描前后 |
| [驱动和模式的不同错误出口](../../../../BallanceSource/game/base/boot/screenModes.nmf#L148) | 驱动枚举失败无后继。驱动写入未命中才记录驱动错误。枚举模式失败记录模式错误。两种日志路径都不发 ready |
| [玩家条件与首行读取](../../../../BallanceSource/game/base/boot/screenModes.nmf#L155) | 玩家已激活时即使列表为空也不取首行。未激活且列表为空时无完成脉冲，之前保存的安装值仍在 |

**需要后端证明的地方。** [当前 libnmo 枚举实现](../../../../libnmo/src/bb/terratools/interface_manager/manager.c#L539)会清空并重建列，驱动不匹配甚至可能在修改表后返回失败。因此两个接口都有结构效果，成功后重新验证表视图，拒绝也使旧列证据失效。[计算器](../../../../libnmo/src/bb/virtools/logics/calculator.c#L177)和[阈值节点](../../../../libnmo/src/bb/virtools/logics/calculator.c#L390)决定数值语义。两个比较都为假时走中间出口。

**待办　`Log.error` 与 `TT_Debug` 不等价。** 原件的两个错误出口接 `TT_Debug`。[当前 libnmo 的实现](../../../../libnmo/src/bb/terratools/toolbox/system.c#L12)只在调试模式打开后才动作，届时发出一次效果事件，不写控制台行；调试模式关闭时不产生任何输出，输入保持激活。[`Log.error` 的宿主实现](../../../adapters/libnmo/resource_host.inc#L94)无条件向控制台写一行。

2026-12-31 在 NeMoFlow 54cf556、libnmo 275722d5 上对照过一次。设置表没有行时，原件和改写版都在首次驱动写入未命中处停止，三张表和两个安装值相同，改写版的控制台多出一行 `TT List Driver ERROR`，原件没有。普通执行和 VM 执行结果一致。输入保持激活这一点只读了代码，没有单独观察。

因此页首两处 `call Log.error(…)` 不能算作原日志节点的保形替换。迁移这两条路径之前先定下一种做法：给日志库增加只在调试模式下动作的接口并证明其效果与 `TT_Debug` 相同，或者保留原节点。库和编译器目前都没有为此改动。

**待办　`keepSupported` 的逐行循环要给行数一个上限。** 页首的 `for i in 0..count` 仍然编不出来，`Rows.count` 的结果没有范围。给行数加上限后能编，默认预算下最多 220 行。

1. 区间要能证明至多 [8000 轮](../../../src/language/ast.h#L364)，`for i in 0..count` [直接被拒绝](../../../src/language/synchronous.inc#L497)。有两种写法给出这个证明：
   - 钳制：`for i in 0..(count > 220 ? 220 : count)`。[端点被自己的比较限住](../../../src/behavior/bounds.c#L96)，超出的行不处理。
   - 守卫：循环前写 `if count > 220 { reject; }`。前端沿路径证明出上界后[把端点写成同样的钳制](../../../src/language/synchronous.inc#L516)，行数超出时整个动作拒绝。守卫只对 `let` 出来的名字有效，写在寄存器、引脚或 `count - 1` 这样的表达式上不算。
2. 原生目标保留真正的循环。[循环体只生成一份](../../../src/behavior/desugar.c#L478)，末尾经一条带轮数上界的回边回到边界判断，图的大小不随轮数增长。轮数由出队预算承担：[预算证明把循环里的每个节点按轮数加一计入](../../../src/build/control_budget.c#L343)，嵌套相乘，超过[每次访问允许的出队数](../../../include/nmf/schedule.h#L54)（默认 8001）的图在编译期被拒绝。实际的上限是这个预算，8000 轮的语言规则只在预算之外兜底。
3. 调用方式决定循环是否保持紧凑。调用处带 `else { … }` 守卫、且守卫一路到处理器都以退出结束时，动作里的 `reject` 不会回到任何调用者的后续，[分支之后汇合](../../../src/language/specialize_graph.inc#L837)，循环原样交给目标。用 `let r = call …` 接 `Result` 的调用、含 `return` 的分支和循环、`match` 与 `case` 仍然由前端[把全部后续交给每条路径各展开一遍](../../../src/language/synchronous.inc#L538)，这样的循环[仍限 64 轮](../../../src/language/synchronous.inc#L494)，第 2 条帮不上它们。

2027-01-01 在 `nmo-ext` 目标、`libnmo-sync-v3` 配置下量过。被量的动作只保留追加标记列、循环、按标记删行和删列，循环体是本页的写法，上界是常数，没有循环时是 182 条记录。括号里是证明出的每次访问出队上界。

| 调用方式 | 1 轮 | 4 轮 | 64 轮 | 220 轮 | 能到的轮数 |
|---|---|---|---|---|---|
| `call … else { return; }` | 582（91） | 582（199） | 582（2359） | 582（7975） | 220 |
| `let r = call …;` 之后 `match r` | 601 | 6467 | 编不出 | 编不出 | 4 |

本页完整的扫描按第 1 条改写后，记录数不随上限变化，每行约 36 次出队：

| 写法 | 记录数 | 上限 64 行 | 200 行 | 220 行 | 221 行 |
|---|---|---|---|---|---|
| 钳制 | 799 | 2379 | 7275 | 7995 | 拒绝（需要 8031） |
| 守卫 | 825 | 2382 | 7278 | 7998 | 拒绝（需要 8034） |

上限取 64 行的两种写法在引擎上对照过原件：全新状态、玩家已激活、表里有旧行三种情况下，两种执行模式的逐帧输出与原件完全相同，设置表没有行时只差上一条待办里的日志行。引擎只提供 1 个驱动和 6 个模式，循环只走了 6 轮，更长的表和行数超过上限的情况没有执行过。

本页的循环要覆盖超过 220 行的模式表，需要调高文档保存的出队预算，或者这一段保留原迭代器。预算能否由文档调高没有查。

## 保形迁移　哪些路径还要保留节点

这是[原有改表路径](../../../../BallanceSource/game/base/boot/screenModes.nmf#L137)的具名摘录。`append`、`scan`、`clearMarked`、`dropFlag`、`checkWidth` 分别指原来的插列、迭代、按标记删行、删列和下界检查节点。这里的 `scan` 是迭代器的局部名，和作者版入口分属两份程序。

```nmf
append -> scan.In;
scan.Out -> clearMarked;
clearMarked.Found -> dropFlag;
clearMarked."Not Found" -> dropFlag;
dropFlag -> checkWidth;
```

[原生插列与删列](../../../../libnmo/src/bb/virtools/logics/array.c#L409)先激活 Out，后检查和执行结构操作。插入失败后仍可能返回 BR_OK。以上路由即使没有产生新列也可能继续。缺少独立的结构保证时，不能把这个实现包装成上面的 `appendFlag` 或 `drop`。原件还读取迭代器的四列、发布各个输出、分别走两个删除出口。严格观察这些事件的目标保留完整原片段及边序，禁止把作者版里的提前失败或更少的读取倒推为原件行为。

| 手工核对输入 | 应看到的顺序 |
|---|---|
| 首次驱动写入未命中 | 驱动发布，写入未命中，记录驱动错误，停止 |
| 无效驱动送进模式枚举 | 清空、重建、拒绝，旧借用失效，不改安装模式位置，记录模式错误 |
| 筛选后表空，玩家已激活 | 已保存安装模式，读玩家状态，直接发 ready |
| 同一空表，玩家未激活 | 多一次首行读取，未命中，不发 ready |
| 插列失败仍激活 Out | 原生路由可继续，作者版要求 Fault。缺少证明时禁止相互替换 |
