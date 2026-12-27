# 从真实 .nmf 读 0.2 语法

[冻结设计](README.md) · [双栏阅读版](examples.html) · **现行** 一栏从文件逐行摘取，只去掉各段公共缩进，非连续段之间留空行。**0.2** 一栏按冻结设计手写，基线编译器不接受新语法。片段之外的原生节点、保存值、绑定、走线和其他分支都保留。对照时按分段看同一组角色，不按展示顺序重排原图。

第 1–7、15、16 组来自当前工具对 Ballance 的 `Menu.nmo`、`Sound.nmo`、`base.cmo`、`Gameplay.nmo` 执行 `--objects --lift` 的结果，行号指整份单文件导出。独立行为取自仓库现有源码，避免把原生转发冒充手写处理器。托管和锚定片段来自 [delayed-bridge 文件回归](../../tests/file_regions.cmake#L561) 的实际产物。

**建议先读**　[Menu 按钮](#switch)、[Gameplay 重置](#reset)、[共享标签](#pins)。先看三者如何处理值 0、1 与未命中，再看端口记录。除特别标明的 0.1 摘录外，新写法均按冻结的 0.2 展示。

1. [Menu · 按下方向键，必要时回到首行](#menu)
2. [Menu · 五个按钮与默认出口](#switch)
3. [Sound · 两次只在指定出口继续](#sound)
4. [Sound · 三个启动入口共享一个参数](#select)
5. [base · 先算一次，随后重复读取](#base)
6. [Gameplay · 同一来源的两条路径](#sky)
7. [Gameplay · 两次写法相同的原生读取](#wire)
8. [独立图 · 同一脉冲接线并运行行为](#mixed)
9. [纯运算 · 局部快照与重载](#let)
10. [行为 · 重新派发的后继](#then)
11. [状态机 · 进入、边沿与退出](#time)
12. [托管区域 · 区分同端点的两条延迟边](#managed)
13. [锚定源码 · 原边的身份和走线](#anchor)
14. [对象文档 · 挂载一个可复用积木](#objects)
15. [Gameplay · 选择重置方式，未命中就隐藏](#reset)
16. [base · 两对输入输出逐槽发布](#multi)
17. [普通图 · 保住 b 到 Done 的原位置](#fork)
18. [绑定图 · 没写 via 的原生调用和共享标签](#pins)
19. [派发 · 定时器在声明前参与排序](#order)
20. [派发 · 跨状态限定名和定时器排序](#qualified)

<a id="menu"></a>

## 1　Menu · 按下方向键，必要时回到首行

Menu.nmf · 177–181、210–211、218、338–347 行

**现行**

```nmf
node add: Op<Addition> with {
    pout res: int -> activeRow;
    pin p1: int;
    pin p2: int;
}

node onKeyDown: "Key Event" with { pin "Key Waited": "Keyboard Key" = key("Down"); }
node setActiveRow: Identity with { pin "pIn 0": int; }

node test2: Test with { pin A: int; }

emit onKeyDown.in["On"] then out["Pressed"] {
    let activeRowOutput2 = activeRow + 1 via add then {
        if activeRow > highestRow via test2 {
            activeRow = 0 via setActiveRow
                then getMenuMainShowHide2.in[0];
        } else {
            emit getMenuMainShowHide2.in[0];
        }
    }
}
```

**0.2 冻结设计**

```nmf
node add: Op(activeRow + 1) as activeRowOutput2 writes activeRow;
node onKeyDown: "Key Event" with {
    pin "Key Waited": "Keyboard Key" = key("Down");
}
node setActiveRow: Identity(0) writes activeRow;
node test2: Test(activeRow > highestRow) with {
    pin A: int;
    @[raw_name: "iB"] pin B: int;
}

flow subtract2 -> onKeyDown.in["On"];
flow onKeyDown.out["Pressed"] -> add -> test2;
flow test2.out["True"] -> setActiveRow -> getMenuMainShowHide2;
flow test2.out["False"] -> getMenuMainShowHide2;
```

按键监听的启动与按下后的响应是两个时刻。旧片段外层的来源是第 334 行的 subtract2。上面只展开其四个目的中的第三个，前后仍有其他分支。add 的输出有独立身份，发布给 activeRow 后还可以被另一个节点覆盖。节点 504 的第三个输入 503 在目录中为 B，原件保存名为 iB。现行导出第 14392、36963–36966 行有记录。0.2 直接写回原名和类型，两个 pin 的值仍只来自比较式。 这是按键子路径，完整 Menu 的 secureKey2 同源读写还要独立核查。

<a id="switch"></a>

## 2　Menu · 五个按钮与默认出口

Menu.nmf · 131–137、435–455 行

**现行**

```nmf
node switchOnParameterActiveRow: "Switch On Parameter" with {
    add out "Out 2";
    add out "Out 3";
    add out "Out 4";
    add out "Out 5";
    pin Test: int;
}

flow (sendMenuClick.out[0]) {
    case keyboard.activeRow via switchOnParameterActiveRow {
        0: {
            emit button1Pressed;
        }
        1: {
            emit button2Pressed;
        }
        2: {
            emit button3Pressed;
        }
        3: {
            emit button4Pressed;
        }
        4: {
            emit button5Pressed;
        }
        default: {
        }
    }
}
```

**0.1 草案的接线**

```nmf
node switchOnParameterActiveRow: "Switch On Parameter"(
    keyboard.activeRow, [0, 1, 2, 3, 4]
);

flow sendMenuClick -> switchOnParameterActiveRow;
flow switchOnParameterActiveRow.out[1] -> button1Pressed;
flow switchOnParameterActiveRow.out[2] -> button2Pressed;
flow switchOnParameterActiveRow.out[3] -> button3Pressed;
flow switchOnParameterActiveRow.out[4] -> button4Pressed;
flow switchOnParameterActiveRow.out[5] -> button5Pressed;
```

**0.2 冻结设计**

```nmf
node switchOnParameterActiveRow: "Switch On Parameter"(
    keyboard.activeRow, [0, 1, 2, 3, 4]
);

flow sendMenuClick -> switchOnParameterActiveRow;
flow switchOnParameterActiveRow {
    case 0 -> button1Pressed;
    case 1 -> button2Pressed;
    case 2 -> button3Pressed;
    case 3 -> button4Pressed;
    case 4 -> button5Pressed;
    default -> _;
}
```

查看 case 0 即可找到第一个按钮。没有命中时，默认口保留但没有连接。菜单节点 333 的物理出口 0 是 None（314），标签 0…4 分别选择出口 1…5（315…319）。证据见 Menu.nmf 36676–36692 行及无提升导出 1267–1382 行。列表决定标签参数的顺序，case 只选已有出口。原件的 Float epsilon 设置 332 仍在。 若某个标签本身未接线，命中它也不会继续走默认口。

<a id="sound"></a>

## 3　Sound · 两次只在指定出口继续

Sound.nmf · 1071–1077 行

**现行**

```nmf
flow (input) {
    emit getCurrentLevelArray.in[0] then out["Found"] {
        emit iteratorIfPeLevelende.in[0] then out["Loop Out"] {
            emit output;
        }
    }
}
```

**0.2 冻结设计**

```nmf
flow input -> getCurrentLevelArray;
flow getCurrentLevelArray.out["Found"] -> iteratorIfPeLevelende.in["In"];
flow iteratorIfPeLevelende.out["Loop Out"] -> output;
```

第一步只有一个输入，允许省略。迭代器同时有 In 和 Loop In，必须明确选 In。Not Found 和普通 Out 没有被这三条边订阅。

<a id="select"></a>

## 4　Sound · 三个启动入口共享一个参数

Sound.nmf · 1105–1111、1114、1158–1174 行

**现行**

```nmf
node selectMusicAtmo1Sound: "Parameter Selector" with {
    add in "In 2";
    pin "pIn 0": CKWaveSound;
    pin "pIn 1": CKWaveSound;
    add pin "pIn 2": CKWaveSound;
    pout Selected: CKWaveSound;
}

node test: Test with { pin A: CKWaveSound; pin B: CKWaveSound; }

flow (binaryMemory2.out[1]) {
    emit randomSwitch.in[0] then out[0] {
        let selectedOutput = musicInit.musicAtmo1Sound via selectMusicAtmo1Sound.in[0];
    } then out[1] {
        let selectedOutput = musicInit.musicAtmo2Sound via selectMusicAtmo1Sound.in[1];
    } then out["output2"] {
        let selectedOutput = musicInit.musicAtmo3Sound via selectMusicAtmo1Sound.in[2];
    }
}

flow (binaryMemory2.out[0]) {
    if selectedOutput != none via test {
        emit playSelected.in["Stop"];
    }
}

flow (selectMusicAtmo1Sound.out[0]) { emit playSelected.in["Play"]; }
```

**0.2 冻结设计**

```nmf
node selectMusicAtmo1Sound: "Parameter Selector" with {
    add in "In 2";
    pin "pIn 0": CKWaveSound = musicInit.musicAtmo1Sound;
    pin "pIn 1": CKWaveSound = musicInit.musicAtmo2Sound;
    add pin "pIn 2": CKWaveSound = musicInit.musicAtmo3Sound;
    pout Selected: CKWaveSound as selectedOutput;
}
node test: Test(selectedOutput != none) with {
    pin A: CKWaveSound;
    pin B: CKWaveSound;
}

flow binaryMemory2.out[1] -> randomSwitch;
flow randomSwitch.out[0] -> selectMusicAtmo1Sound.in[0];
flow randomSwitch.out[1] -> selectMusicAtmo1Sound.in[1];
flow randomSwitch.out["output2"] -> selectMusicAtmo1Sound.in[2];

flow binaryMemory2.out[0] -> test;
flow test.out["True"] -> playSelected.in["Stop"];
flow selectMusicAtmo1Sound -> playSelected.in["Play"];
```

三行 let 都指向同一个 Selected。0.2 把三个输入来源写回原节点，只保留一个输出名。输出名可以从其他路径读取。第三个脉冲输出的保存名确实是 output2，不能依据末尾数字猜槽号。Test 仍比较声音对象，未把 none 当作整数 0。 脱绑定时仍需保留同份文档中的 soundInit、musicInit 和 allSound。见 Sound.nmf 第 998–1001、1041、1065、1600–1609、4899 行。编译、再提升、图比较和同宿主执行分别记录。

<a id="base"></a>

## 5　base · 先算一次，随后重复读取

base.nmf · 4354、4359–4363、4391–4400 行

**现行**

```nmf
node division: Op<Division> with { pout res: float = 0.11111111; }

node add: Op<Addition> with {
    pin p1: float = sizefactor;
    pin p2: float = resOutput;
    pout res: float = 0.44444445 -> sizefactor;
}

flow (start) {
    emit setLoadingCount.in[0]
        then showLadebalken.in[0]
        then let resOutput = O.Division(1.0, loadingCount) via division then {
            emit add.in[0];
            emit waitForPartLoaded.in[0];
        }
}

flow (waitForPartLoaded.out[0]) { emit add.in[0]; }
```

**0.2 冻结设计**

```nmf
node division: Op(O.Division(1.0, loadingCount)) as resOutput with {
    pout res: float = 0.11111111;
}
node add: Op(sizefactor + resOutput) writes sizefactor with {
    pout res: float = 0.44444445;
}

flow start -> setLoadingCount -> showLadebalken -> division;
flow division -> [add, waitForPartLoaded.in[0]];
flow waitForPartLoaded.out[0] -> add;
```

division 在启动路径上算一次。以后每个 Part_Loaded 都能再次启动同一个 add。两处小数是已保存的输出值。不能把除法挪成每次读取重新计算的 wire，也不能把两个 add 入口分别复制成两个节点。

<a id="sky"></a>

## 6　Gameplay · 同一来源的两条路径

Gameplay.nmf · 3090、3106–3117、3119–3134 行

**现行**

```nmf
node subtract: Op<Subtraction> with { pin p1: int; pin p2: int; pout res: int; }

node test: Test with { pin A: CK3dEntity; pin B: CK3dEntity; }
node getSkyLayerEntity: Op<"Get Object By Name"> with {
    pin p2: none;
    pout res: CK3dEntity -> skyLayerEntity;
    pin p1: string;
}
node nop: Nop;
node getMesh: Op<"Get Current"> with {
    pin p2: none;
    pout res: CKMesh -> mesh;
    pin p1: CK3dEntity;
}

flow (start) {
    let skyLayerEntityOutput = O."Get Object By Name"("SkyLayer") via getSkyLayerEntity then {
        if skyLayerEntity != none via test {
            let meshOutput = O."Get Current"(skyLayerEntity) via getMesh
                then nop.in[0];
        }
    }
    emit getCurrentLevel.in[0] then out["Found"] {
        let rowIndexOutput = cellValueOutput - 1 via subtract
            then getRowAllLevelArray.in[0] then out["Found"] {
                emit setLightColorLightIngame.in[0] then getRowSkytexturesArray.in[0] then out["Found"] {
                    emit ttSky.in["On"];
                }
            }
    }
}
```

**0.2 冻结设计**

```nmf
node subtract: Op(cellValueOutput - 1) as rowIndexOutput;
node test: Test(skyLayerEntity != none) with {
    pin A: CK3dEntity;
    pin B: CK3dEntity;
}
node getSkyLayerEntity: Op(O."Get Object By Name"("SkyLayer"))
    as skyLayerEntityOutput writes skyLayerEntity with {
        pin p2: none;
        pout res: CK3dEntity;
        pin p1: string;
    }
node nop: Nop;
node getMesh: Op(O."Get Current"(skyLayerEntity)) as meshOutput writes mesh with {
    pin p2: none;
    pout res: CKMesh;
    pin p1: CK3dEntity;
}

flow start -> getSkyLayerEntity -> test;
flow test.out["True"] -> getMesh -> nop;

flow start -> getCurrentLevel;
flow getCurrentLevel.out["Found"] -> subtract -> getRowAllLevelArray;
flow getRowAllLevelArray.out["Found"]
    -> setLightColorLightIngame -> getRowSkytexturesArray;
flow getRowSkytexturesArray.out["Found"] -> ttSky.in["On"];
```

start 同时接入两条路径。上路检查天空实体，下路在逐次 Found 后读取关卡数据。一个分支没有输出不阻塞另一个。无类型的 p2 槽仍存在。为了保留原生形状，节点声明在这个例子里略长。代价换来的是可独立追踪的分支和数据来源。

<a id="wire"></a>

## 7　Gameplay · 两次写法相同的原生读取

Gameplay.nmf · 165–166 行

**现行**

```nmf
wire testOutput: str = O."Get Name"(activeBall);
wire keyValueOutput: str = O."Get Name"(activeBall);
```

**0.2 冻结设计**

```nmf
wire testOutput: str = O."Get Name"(activeBall);
wire keyValueOutput: str = O."Get Name"(activeBall);
```

这两行保持原样。消费者不同，原生参数运算也有独立身份。合成一个公共值可能改变读取次数、失败位置和保存图。

<a id="mixed"></a>

## 8　独立图 · 同一脉冲接线并运行行为

[tests/corpus/accept-unnamed-handler-beside.nmf · 4–12 行](../../tests/corpus/accept-unnamed-handler-beside.nmf#L4)

**现行**

```nmf
script S on none {
    in Start; in Stop; in Go; out Counted;
    lifecycle(start: Start, stop: Stop);
    reg count: int = 0;
    node first: Nop;
    node second: Nop;
    flow (Go) { emit first.in[0] then second.in[0]; }
    on count_go(Go) { count += 1; emit Counted; }
}
```

**0.2 冻结设计**

```nmf
script S {
    in Start;
    in Stop;
    in Go;
    out Counted;

    lifecycle(start: Start, stop: Stop);
    reg count: int = 0;
    node first: Nop;
    node second: Nop;

    flow Go -> first -> second;

    on Go as count_go {
        count += 1;
        emit Counted;
    }
}
```

同一 Go 到达时，转发连接已经存在。计数处理器还受所属行为的生命周期约束。删掉其中任何一路都会改变程序。

<a id="let"></a>

## 9　纯运算 · 局部快照与重载

[tests/scenarios/source-operations.nmf · 38–43 行](../../tests/scenarios/source-operations.nmf#L38)

**现行**

```nmf
on calculate(Calculate) {
    let left_value: int = Measure(left);
    let Bias: int = 100;
    result = Mix(Square(left_value), right, 5);
    if Measure(left) { emit Done; }
}
```

**0.2 冻结设计**

```nmf
on Calculate as calculate {
    let left_value: int = Measure(left);
    let Bias: int = 100;
    result = Mix(Square(left_value), right, 5);
    if Measure(left) { emit Done; }
}
```

Measure 有 int 和 bool 两种结果。这里保留局部类型标注，第一次调用得到本次的 int 快照，条件位置的调用选择 bool。处理器内同名 Bias 也不会改变 Mix 定义中捕获的顶层常量。

<a id="then"></a>

## 10　行为 · 重新派发的后继

[tests/corpus/accept-behavior-then.nmf · 4–10 行](../../tests/corpus/accept-behavior-then.nmf#L4)

**现行**

```nmf
script S on none {
    in Start; in Stop; in Go; out Done;
    lifecycle(start: Start, stop: Stop);
    reg count: int = 0;
    node relay: Nop;
    on go(Go) { emit relay.in[0] then { count += 1; emit Done; } }
}
```

**0.2 冻结设计**

```nmf
script S {
    in Start;
    in Stop;
    in Go;
    out Done;

    lifecycle(start: Start, stop: Stop);
    reg count: int = 0;
    node relay: Nop;

    on Go as go {
        emit relay.in[0] then out[0] {
            count += 1;
            emit Done;
        }
    }
}
```

只有 relay 的出口 0 激活后，计数后继才可能运行。count 可以跨派发保持。若把 count 换成前一段的 let 快照，应报错。

<a id="time"></a>

## 11　状态机 · 进入、边沿与退出

[tests/scenarios/edge-sampling-state.nmf · 7–12 行](../../tests/scenarios/edge-sampling-state.nmf#L7)

**现行**

```nmf
state Cold {
  enter { emit ColdIn; }
  on toggle(Work) { flag = !flag; }
  on down(fall(flag)) { emit Moved; goto Hot; }
  on old(change(flag)) { emit Stale; }
}
```

**0.2 冻结设计**

```nmf
state Cold {
    enter { emit ColdIn; }

    on Work as toggle { flag = !flag; }
    on fall(flag) as down {
        emit Moved;
        goto Hot;
    }
    on change(flag) as old { emit Stale; }
}
```

保留三个处理器的声明顺序。边沿先采样，行为后执行。down 退出 Cold 会使旧代次余下的资格失效，不能把两个边沿订阅合并成普通 if。

<a id="managed"></a>

## 12　托管区域 · 区分同端点的两条延迟边

delayed-bridge.nmf · 1–10 行

**现行**

```nmf
overlay Edit on script("Main") {
    ref src: node<Nop> = path("Source"); ref dst: graph = path("Target");
    ref old: link = edge(src.out[0], dst.in[0], delay: 5, current_delay: -2); delete old;
    graph bridge {
        in Activate; out Done;
        node relay: Nop { in In; out Out; }
        link Activate -> relay.in[0]; link relay.out[0] -> Done;
    }
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
}
```

**0.2 冻结设计**

```nmf
overlay Edit for script("Main") {
    ref src: node<Nop> = path("Source");
    ref dst: graph = path("Target");
    ref old: link = edge(
        src.out[0], dst.in[0], initial_delay: 5, current_delay: -2
    );
    delete old;

    graph bridge {
        in Activate;
        out Done;
        node relay: Nop { in In; out Out; }
        link Activate -> relay.in[0];
        link relay.out[0] -> Done;
    }

    link src.out[0] -> bridge.in[0];
    link bridge.out[0] -> dst.in[0];
}
```

边选择器中的 delay 统一拼成 initial_delay。两条候选的初始值都是 5，当前值分别为 -2 和 6。只有前者进入 bridge，后者保持原状。跨区域和精确槽表保留，不能把两个同端点的边合并。 两项都是必填的 int16。若两个候选的两项延迟都相同，选择器必须报歧义，不提供 ID 兜底。

<a id="anchor"></a>

## 13　锚定源码 · 原边的身份和走线

delayed-bridge.back.nmf · 1–3、27–33 行

**现行**

```nmf
@[file_id: 1, base_sha256: "64c7577f0d396ca60bf2f733379ffc6ca31a069c15d24a2a3c16756251291b6e"]
script Main on none {
    in Start;

    link Start -> Source.in[0];
    @[file_id: 26] link wait5 = Source.out[0] -> bridge.in[0] { current_delay: -2, initial_delay: 5 };
    @[file_id: 27] link wait5_2 = Source.out[0] -> Target.in[0] { current_delay: 6, initial_delay: 5 };
    link Start -> Source2.in[0];
    link Source2.out[0] -> Target2.in[0];
    link bridge.out[0] -> Target.in[0];
}
```

**0.2 冻结设计**

```nmf
@[file_id: 1, base_sha256: "64c7577f0d396ca60bf2f733379ffc6ca31a069c15d24a2a3c16756251291b6e"]
script Main {
    in Start;

    // 此处省略的原生节点、子图和布局保持原位
    link Start -> Source.in[0];
    @[file_id: 26] link wait5 = Source.out[0] -> bridge.in[0] {
        current_delay: -2, initial_delay: 5
    };
    @[file_id: 27] link wait5_2 = Source.out[0] -> Target.in[0] {
        current_delay: 6, initial_delay: 5
    };
    link Start -> Source2.in[0];
    link Source2.out[0] -> Target2.in[0];
    link bridge.out[0] -> Target.in[0];
}
```

复用上一例生成的锚定文件。26 与 27 是不同原生边。不能从负数推导为零，也不能把正延迟转成定时器。新修订要从同一原件重导出锚定文本及映射，不能直接改旧文本再沿用旧令牌位置。

<a id="objects"></a>

## 14　对象文档 · 挂载一个可复用积木

[examples/document.nmf · 14–21 行](../../examples/document.nmf#L14)

**现行**

```nmf
behavior Relay {
    in Start;
    out Done;
    node relay: Nop;
    link Start -> relay.in[0];
    link relay.out[0] -> Done;
}
script PlatformMotion on platform = Relay;
```

**0.2 冻结设计**

```nmf
block Relay {
    in Start;
    out Done;
    node relay: Nop;
    link Start -> relay.in[0];
    link relay.out[0] -> Done;
}
script PlatformMotion for platform = Relay;
```

脚本挂载和事件订阅分开读。平台对象仍是原文件第 4 行的 platform，两处场景成员仍通过 &platform 引用它。直接 link 保持原声明顺序。

<a id="reset"></a>

## 15　Gameplay · 选择重置方式，未命中就隐藏

Gameplay.nmf · 5058–5062、5146–5158 行

**现行**

```nmf
node nop: Nop with { add in "In 1"; add in "In 2"; }
node switchOnParameterResetType: "Switch On Parameter" with {
    add out "Out 2";
    pin Test: int;
}

flow (any(getKeyRowPhGroupsArray.out["Found"], setResetType.out[0])) {
    case resetType via switchOnParameterResetType {
        1: {
            emit resetType1.in["input"] then nop.in[1];
        }
        2: {
            emit resetType2.in["input"] then nop.in[2];
        }
        default: {
            emit hideObject.in[0] then nop.in[0];
        }
    }
}
```

**0.2 冻结设计**

```nmf
node nop: Nop with { add in "In 1"; add in "In 2"; }
node switchOnParameterResetType: "Switch On Parameter"(resetType, [1, 2]);

flow [getKeyRowPhGroupsArray.out["Found"], setResetType.out[0]]
    -> switchOnParameterResetType;
flow switchOnParameterResetType {
    case 1 -> resetType1 -> nop.in[1];
    case 2 -> resetType2 -> nop.in[2];
    default -> hideObject -> nop.in[0];
}
```

同样的出口 1，在这里选的是值 1。值为 0 或未命中会启动 hideObject。两个来源直接进入同一节点，后续三条路径各一份，共八条边。两条入边并不承诺节点一定执行两次。resetType1 和 resetType2 各有一入一出，nop 有三个输入，必须指明所接端口。节点 6115 的保存表见第 30976–30986 行。两条来源、三个出口、三条到 nop 的连接仍按原生次序恢复。

<a id="multi"></a>

## 16　base · 两对输入输出逐槽发布

base.nmf · 4375–4380 行

**现行**

```nmf
node setLoadingCount: Identity with {
    pin "pIn 0": float = 9;
    add pin "Pin 1": float = 0;
    pout "pOut 0": float = 9 -> loadingCount;
    add pout "pOut 1": float -> sizefactor;
}
```

**0.2 冻结设计**

```nmf
node setLoadingCount: Identity with {
    pin "pIn 0": float = 9;
    add pin "Pin 1": float = 0;
    pout "pOut 0": float = 9 writes loadingCount;
    add pout "pOut 1": float writes sizefactor;
}
```

两个结果各有目的。第一个还保留保存值 9。不能用头部的 as 或 writes 猜测绑定哪一个输出。

<a id="fork"></a>

## 17　普通图 · 保住 b 到 Done 的原位置

then-fork.nmf · 1–7 行 · [生成用例](../../tests/file_pulse_links.cmake#L1799)

**现行**

```nmf
script S on none {
    in Go; in Alt; out Done; out Other;
    node a: Nop; node b: Nop; node t: Test;
    flow (Go) { emit a.in[0]; }
    flow (a.out[0]) { emit b.in[0] then Done; emit t.in[0]; }
    flow (a.out["Out 0"]) { emit Other; }
}
```

**0.2 冻结设计**

```nmf
script S {
    in Go; in Alt; out Done; out Other;
    node a: Nop; node b: Nop; node t: Test;

    flow Go -> a;
    flow a -> [b, t, Other];
    flow b -> Done;
}
```

a 的两个出口写法命中同一端口。物理顺序为 Go → a、a → Other、a → t、a → b、b → Done。迁移时对 b 重证唯一启动和出口独占。若把第二行直接串到 Done，会让最后一条边提前到第三位。

<a id="pins"></a>

## 18　绑定图 · 没写 via 的原生调用和共享标签

native.pin_form.nmf · 12–24、26–46 行 · [生成用例](../../tests/file_document_model.cmake#L2173)

**现行**

```nmf
@[behavior_state: {flags: 0x00008008}]
node copy: Identity with { pin Value: int = sumOutput; @[raw_name: "Result"] pout "pOut 0"; }
node check: "Binary Switch" with { pin Condition: bool = true; }
@[behavior_state: {flags: 0x00008008}]
node pick: "Switch On Parameter" with { pin Test: int = -1; pin First: int = -1;
    add pin Second: int = right;
    without setting "Float epsilon";
    @[raw_name: "First"] out "Out 1";
    add out Second;
    pin Test: int;
}
@[behavior_state: {flags: 0x00008008}]
node add: Op<Addition> with { pin Left: int = left; pin Right: int = right; @[raw_name: "Computed"] pout res: int; }

flow (any(go, alt)) {
    saved = copy.pin["Value"];
}

flow (copy.out[0]) {
    if check.pin["Condition"] {
        case pick.pin["Test"] {
            -1: {
                let computedOutput = add.pin["Left"] + add.pin["Right"] then yes;
            }
            3: {
                emit yes;
            }
            default: {
                emit no;
            }
        }
    } else {
        emit no;
    }
}
```

**0.2 冻结设计**

```nmf
@[behavior_state: {flags: 0x00008008}]
node copy: Identity with {
    @[raw_name: "Value"] pin "pIn 0": int = sumOutput;
    @[raw_name: "Result"] pout "pOut 0": int writes saved;
}
node check: "Binary Switch" with { pin Condition: bool = true; }
@[behavior_state: {flags: 0x00008008}]
node pick: "Switch On Parameter" with {
    pin Test: int = -1;
    @[raw_name: "First"] pin "Pin 1": int = -1;
    add pin Second: int = right;
    without setting "Float epsilon";
    @[raw_name: "First"] out "Out 1";
    add out Second;
}
@[behavior_state: {flags: 0x00008008}]
node add: Op<Addition> with {
    @[raw_name: "Left"] pin p1: int = left;
    @[raw_name: "Right"] pin p2: int = right;
    @[raw_name: "Computed"] pout res: int as computedOutput;
}

flow [go, alt] -> copy;
flow copy -> check;
flow check.out["True"] -> pick;
flow pick.out[1] -> add -> yes;
flow pick.out["Second"] -> yes;
flow pick.out[0] -> no;
flow check.out["False"] -> no;
```

这里只展开原节点及路由，原有参数、运算线与设置记录仍在。pick 的第二个标签和 add 的右操作数共用参数 right（27）。原 case 写出的 3 只是当时的核对值，不能填进常量表。First 是第一个非默认出口的保存名。原计算输出仍是 45，分组仍为 2 和 7，不能把旧 let 当成局部快照。 本例只验证带绑定的迁移。saved、left、right 依赖有作用域的参数对象。直接删除绑定及专用参数声明会失去三者，不能用新建三个 local 冒充原所有权。

<a id="order"></a>

## 19　派发 · 定时器在声明前参与排序

[tests/scenarios/timer-slots-cycle.nmf · 7–12 行](../../tests/scenarios/timer-slots-cycle.nmf#L7)

**现行**

```nmf
on go(Go) { after beat(0); after first(0); after second(0); }
on returned(relay.out[0]) { emit Returned; }
order first < second;
timer beat: frames { emit Beat; after beat(0); }
timer first: frames { emit First; emit relay.in[0]; after second(0); }
timer second: frames { emit Second; emit relay.in[0]; after first(0); }
```

**0.2 冻结设计**

```nmf
on Go as go { after beat(0); after first(0); after second(0); }
on relay.out[0] as returned { emit Returned; }
order first < second;
timer beat: frames { emit Beat; after beat(0); }
timer first: frames { emit First; emit relay.in[0]; after second(0); }
timer second: frames { emit Second; emit relay.in[0]; after first(0); }
```

只移动具名处理器的名字。定时器的名字、登记顺序、同帧规则和前向引用保留。 具名生命周期处理器也可参与已有屏障方向的约束，同阶段生命周期处理器间禁止排序。

<a id="qualified"></a>

## 20　派发 · 跨状态限定名和定时器排序

[tests/scenarios/ordered-dispatch.nmf · 11–14、30–34 行](../../tests/scenarios/ordered-dispatch.nmf#L11)

**现行**

```nmf
order either < Mode.Running.bump;
order Mode.Running.bump < work;
order work < echoed;
order first < last;

fsm Mode(initial: Running) {
    state Running {
        on bump(Go) { if (score == 23) { score = 24; } else if (score == 13) { score = 14; } }
    }
}
```

**0.2 冻结设计**

```nmf
order either < Mode.Running.bump;
order Mode.Running.bump < work;
order work < echoed;
order first < last;

fsm Mode(initial: Running) {
    state Running {
        on Go as bump {
            if (score == 23) { score = 24; }
            else if (score == 13) { score = 14; }
        }
    }
}
```

Mode、Running 与 bump 逐段解析。first 和 last 是文件第 35、41 行声明的定时器。其他派发点仍在原作用域。

<a id="sources"></a>

## 复查来源

旧栏四份完整导出由 NeMoFlow `77eae265f98268380101d9d95da3037ccd022ed9`、libnmo `c7115b7a79842f862fe18dd51501a74568b4c347` 和该版声明库生成。实际比较了回编结果与原始文件的每个字节，下表同时给出复查用的 SHA-256。哈希针对未经排版的完整文件。

| 原件 | 字节 | 现行独立首编 | 原件 SHA-256 | 导出源码 SHA-256 |
| --- | ---: | --- | --- | --- |
| Menu.nmo | 293850 | 一致 | `775c7d5111a076a1bc87419f30c66af7bcdd70cb615b215ec3c05ef50b00dc9a` | `f618871665a58db9992ece18fd2258ade260b2cfa55e3f7347712096d025176a` |
| Sound.nmo | 36493 | 一致 | `32d6da2e4f7d062d4ce74365c43ccd1bd9f5d14db5af6b20c4de7e2116aed738` | `e6c74c93052d827e8fb60d02ef8f615fd5f29b1957cfc2a2701ec637221821b8` |
| base.cmo | 93020 | 一致 | `4adcf457eab13168a59144c538b146a410208c5f98e3bb8b1c217a638c80177b` | `cdc86f4b146bb5e9545a835c57a60d6e5b3f687d8aa903cc38b54fb36b96f8c7` |
| Gameplay.nmo | 187726 | 一致 | `bcee87dbac63fc30531a4f32028e47630fb939adcec057534fd00a04ab9cecb4` | `943de40d11b1577984e0c7de7421349c04f7a1fe25a0ab0789c30b4ed7ce62e6` |

从空目录分别运行以下命令，路径变量使用绝对路径。`FILE` 指原件，`RESULT` 使用原扩展名。仅把导出源码复制到另一个空目录作为输入。

```sh
"$CLI" --library "$LIB" --data-dir "$DATA" decompile --objects --lift "$FILE" -o "$SOURCE"
cp "$SOURCE" "$EMPTY/only.nmf"
(cd "$EMPTY" && "$CLI" --library "$LIB" --data-dir "$DATA" compile --new only.nmf -o "$RESULT")
cmp "$FILE" "$RESULT"
```

Menu 的物理边符号另用 `decompile --objects` 读取。详见[原图核对与无损条件](README.md#lossless)。对照册没有保存整份游戏资源。新语法的逐字节重建和运行时对照仍是将来的验收条件。

### 单独测试命名的影响

在现行 `Menu.nmf` 第 162–375 行的 keyboard 图中替换[设计稿首例的六个源名](README.md)，同步改变这六个符号的路径引用与输出符号，保留实际原生名。改名后的源码 SHA-256 为 `a7dd5be79c9f947e72aed67815adbd1495d5f883980158620958df8ae9355d22`。独立回编得到的 Menu 与原件逐字节一致。

既有[原件执行对照](../../tests/document_original.c#L188)运行 16 个脚本，每个 4 帧。双路事件和逐帧状态一致。原件自比与改名回编对照均记录 1,144 次执行、766 次边事件、10 次异常返回和 0 个未知节点。两次日志完全相同。该输入只有空格键按下与释放，菜单样例的六条边中只触发了启动按键监听的 622。其余五条按原件记录核对，不能据此声称按下向下键的分支已在引擎里执行。
