# 从真实 .nmf 读新语法

[回到设计稿](README.md) · **现行** 一栏从文件逐行摘取，只去掉各段公共缩进，非连续段之间留空行。**提案** 一栏是手写设计稿，尚不能交给当前编译器。片段之外的原生节点、保存值、绑定、走线和其他分支都保留。对照时按分段看同一组角色，不按展示顺序重排原图。

前七组来自当前工具对 Ballance 的 `Menu.nmo`、`Sound.nmo`、`base.cmo`、`Gameplay.nmo` 执行 `--objects --lift` 的结果，行号指整份单文件导出。独立行为取自仓库现有源码，避免把原生转发冒充手写处理器。托管和锚定片段来自 [delayed-bridge 文件回归](../../../tests/file_regions.cmake#L561) 的实际产物。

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

**提案**

```nmf
node add: Op(activeRow + 1) as activeRowOutput2 writes activeRow;
node onKeyDown: "Key Event" with {
    pin "Key Waited": "Keyboard Key" = key("Down");
}
node setActiveRow: Identity(0) writes activeRow;
node test2: Test(activeRow > highestRow);

flow subtract2 -> onKeyDown.in["On"];
flow onKeyDown.out["Pressed"] -> add -> test2;
flow test2.out["True"] -> setActiveRow -> getMenuMainShowHide2;
flow test2.out["False"] -> getMenuMainShowHide2;
```

按键监听的启动与按下后的响应是两个时刻。旧片段外层的来源是第 334 行的 subtract2。上面只展开其四个目的中的第三个，前后仍有其他分支。add 的输出有独立身份，发布给 activeRow 后还可以被另一个节点覆盖。保真打印如果不能推回 int 槽，必须带回 with 的类型行。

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

**提案**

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

原节点 333 的出口 0 名为 None，没有连接。标签 0 走出口 1。紧凑声明要求六个输入参数、六个出口和动态槽的次序、原名与保存状态都能唯一恢复。若有跳号或改名就打印完整槽表。这里保留了原生选择节点，不会执行五次普通相等比较。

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

**提案**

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

**提案**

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

三行 let 都指向同一个 Selected。提案把三个输入来源写回原节点，只保留一个输出名。输出名可以从其他路径读取。第三个脉冲输出的保存名确实是 output2，不能依据末尾数字猜槽号。Test 仍比较声音对象，未把 none 当作整数 0。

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

**提案**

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

**提案**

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

**提案**

```nmf
wire testOutput: str = O."Get Name"(activeBall);
wire keyValueOutput: str = O."Get Name"(activeBall);
```

这两行保持原样。消费者不同，原生参数运算也有独立身份。合成一个公共值可能改变读取次数、失败位置和保存图。

<a id="mixed"></a>

## 8　独立图 · 同一脉冲接线并运行行为

[tests/corpus/accept-unnamed-handler-beside.nmf · 4–12 行](../../../tests/corpus/accept-unnamed-handler-beside.nmf#L4)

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

**提案**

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

[tests/scenarios/source-operations.nmf · 38–43 行](../../../tests/scenarios/source-operations.nmf#L38)

**现行**

```nmf
on calculate(Calculate) {
    let left_value: int = Measure(left);
    let Bias: int = 100;
    result = Mix(Square(left_value), right, 5);
    if Measure(left) { emit Done; }
}
```

**提案**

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

[tests/corpus/accept-behavior-then.nmf · 4–10 行](../../../tests/corpus/accept-behavior-then.nmf#L4)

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

**提案**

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

[tests/scenarios/edge-sampling-state.nmf · 7–12 行](../../../tests/scenarios/edge-sampling-state.nmf#L7)

**现行**

```nmf
state Cold {
  enter { emit ColdIn; }
  on toggle(Work) { flag = !flag; }
  on down(fall(flag)) { emit Moved; goto Hot; }
  on old(change(flag)) { emit Stale; }
}
```

**提案**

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

**提案**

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

边选择器中的 delay 统一拼成 initial_delay。两条候选的初始值都是 5，当前值分别为 -2 和 6。只有前者进入 bridge，后者保持原状。跨区域和精确槽表保留，不能把两个同端点的边合并。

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

**提案**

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

[examples/document.nmf · 14–21 行](../../../examples/document.nmf#L14)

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

**提案**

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

既有[原件执行对照](../../../tests/document_original.c#L188)运行 16 个脚本，每个 4 帧。双路事件和逐帧状态一致。原件自比与改名回编对照均记录 1,144 次执行、766 次边事件、10 次异常返回和 0 个未知节点。两次日志完全相同。该输入只有空格键按下与释放，菜单样例的六条边中只触发了启动按键监听的 622。其余五条按原件记录核对，不能据此声称按下向下键的分支已在引擎里执行。
