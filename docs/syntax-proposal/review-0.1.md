# NeMoFlow 语法阅读稿 0.1 交叉评审

**建议保留六个词的分工，先修订 4 项 P1，再决定是否采纳。** 另有 6 项 P2。未发现必须推翻整套语法的 P0。最大风险发生在把一段带身份和时序的旧程序拆成多行之后。新源码仍然很好读时，原图的边顺序、替换范围或读写约束也可能已经改变。

评审对象为[阅读稿](0.1/README.md)、[真实源码对照](0.1/examples.md)和[术语表](0.1/CONTEXT.md)。三位 subagent 先分别检查可读性与文法、静态语义、原生往返，再交换反例。我对照实际导出、保存表、现行检查器与已有二进制产物复核。P1 表示会影响接受与拒绝、执行或精确重建的规范决策。P2 表示已有可行表达或回退，仍需改善读法、限定适用范围或补验收。

## 先看读者最容易答错的问题

| 读者想知道什么 | 在真实文件中看到的情况 | 建议 |
| --- | --- | --- |
| 是接线还是运行代码 | 同一个 Go 可以同时转发和给计数处理器派发 | 保留 `flow` 和 `on`。禁止根据一条 `emit` 把后者折成前者 |
| 读到的是快照还是最新输出 | Sound 的三个入口共同写同一个 Selected。Gameplay 两条同文的 `wire` 各自存在 | `let` 只作快照，`as` 命名已有输出，`wire` 仍按需读取。去掉 `via` 前先还原节点身份 |
| 节点会在这一行返回吗 | Menu 的按键出口可能当帧触发，也可能等到以后帧 | 保留 `then out[…]` 的显式出口。后继独立派发，不能据此排除其他写者 |
| `out[1]` 是选择了值 1 吗 | Menu 选值 0，Gameplay 另一处选值 1 | 出口旁就地显示分支含义，详见 P2-1 |

证据见[同源转发与行为并存](../../tests/corpus/accept-unnamed-handler-beside.nmf#L4)、[Sound 选择器](0.1/examples.md#L159)、[Gameplay 的两个读取](0.1/examples.md#L345)。以上是基于源码的评审，没有进行读者盲测。

## P1　采纳前需要决定的四件事

### P1-1　新处理器怎样指明替换哪一组边

[§8.1 第 285 行](0.1/README.md#L285)要求显式替换整组，但[文法](0.1/README.md#L217)只给 `on` 一个事件和派发名。两端口能匹配仍然存在的边。改成处理器后，原来那组边恰好消失了。表中的 `width` 界定组成员，`order` 恢复物理位置，二者都不能表示作者想新增处理器还是退役特定组。托管区域的 `replace` 作用于另一种编辑对象。

- [Menu 方向键](0.1/README.md#L289)的 6 条边只占组首 ID 637 所辖 18 条的一部分。它还包括向上键等路径。下一组从 626 开始，宽度为 6。见 `Menu.nmf` 332–359、36787–36810 行。删掉向下键片段不能解释为退役全部 18 条。
- `native.lifted.nmf` 5–9、88–106 行中，40 和 31 同组，39 与 31 同端点，但有独立延迟。物理次序为 40、39、31。三个保存名均为空。取连续物理位置会误伤 39。
- [现行消费游标](../../src/documents/document_scripts.c#L5350)及[调用点](../../src/documents/document_scripts.c#L6835)依赖条目顺序。[整组改写用例](../../tests/file_document_model.cmake#L1035)证明这个编辑能力已经存在。只读还原原件并不依赖作者表达替换意图。

**建议**　在同一份源码的绑定表中用所属图和组首保存符号唯一指组，显式关联替换它的具名派发点。无替换关联的新增 `on` 不消费旧边。残留半组、重复消费、跨图引用、缺失成员都定位到组和编辑处。不要从相同事件名或缺边推断删除。

**验收**　交换两行转发、在原组前新增处理器、同源两组仅替换其一、只删除六条、完整替换 40 与 31。分别核对保留边的符号、顺序、走线和两项延迟，特别检查 39 与 626 组。

### P1-2　去掉 via 后，读写冲突必须和写法无关

[§4.3](0.1/README.md#L179)要求保留原检查范围，又把判据写成“同源分支”。[旧检查](../../src/language/elaborate.c#L4216)向后扫描同一语句块，展平后已经没有这个块。下列三行分别构成两种写法，假定 copy 发布到 x，read 读取 x。

```nmf
flow [A, B] -> copy;
flow B -> read;
```

```nmf
flow A -> copy;
flow B -> [copy, read];
```

B 的两条分支相同。按列表相等或按单行扫描会给出不同答案。换成同一端口的名字或编号，或把一条写作精确 `link`，也不能绕过新图的检查。这一结论限于共享读写风险，两份源码的字节等价仍须单独核验。

真实边界见 `Menu.nmf` 281–319 行。`secureKey2` 的 input 同时启动读取 keyStateOutput 的 ifKeyState 和更新该值的 onKeyEsc。另有延迟一帧的 Off。332–358 行中两条方向键路径共用更早的 subtract2，实际读写行号却要经过各自的 Pressed。Key Event（libnmo `c7115b7a` 的 `src/bb/virtools/controllers.c` 第 226–253 行）能在 On 当次或以后帧触发。只看共同祖先无法确定同批或互斥。

**建议**　先展开到真实源端口和存储身份，再按来源交集、激活条件、发布链与时序检查。把新图拒绝、不改动已核对原图的精确保留、已证明行为安全分开报告。`priority`、文本顺序和独占出口均不足以证明读到某次写入的值。[术语表](0.1/CONTEXT.md#L22)的先后保证只适用于本次启动引发的脉冲，先前已锁存的出口仍按[冻结 D5](../NemoFlow-Type-System-and-Static-Semantics.md#L2025)检查。

**验收**　将[现有拒绝样本](../../tests/file_pulse_links.cmake#L1989)分别改成合行、拆行、调序和混合精确边。无因果保证的新图均指明读写两处。另测从 copy 成功出口唯一启动 read、既存 Menu 原图保留、前一轮已锁存出口与本轮 `on` 同批。

### P1-3　普通图不能直接按嵌套路径展开并落盘

[§3.1](0.1/README.md#L93)和[§8.1](0.1/README.md#L287)需要区分后继的收集顺序与最终建边顺序。[真实 then-fork 用例](../../tests/file_pulse_links.cmake#L1799)给出了可直接核对的反例。

```nmf
flow (Go) { emit a.in[0]; }
flow (a.out[0]) { emit b.in[0] then Done; emit t.in[0]; }
flow (a.out["Out 0"]) { emit Other; }
```

若直接把中间一段写成 `flow a -> b -> Done;`，接着写 `flow a -> t;` 和 `flow a -> Other;`，会得到下表第二行。两处 a 的出口写法指向同一端口。

| 物理边序列 | 1 | 2 | 3 | 4 | 5 |
| --- | --- | --- | --- | --- | --- |
| 现行逐边参照 | Go → a | a → Other | a → t | a → b | b → Done |
| 按提案直译推演 | Go → a | a → Other | **b → Done** | a → t | a → b |

[现行展开](../../src/language/elaborate.c#L4982)先保留各原条目，再追加收集到的后继。[后继内部](../../src/language/elaborate.c#L4709)父项先于子项，[同源翻转](../../src/language/elaborate.c#L5155)只交换同一实际来源的转发位置。只说“深度优先”会漏掉第一步。现有 `then-fork.nms` 和 `then-fork.links.nms` 已逐字节比对一致。第二行是推演，未运行提案编译器。

**可保序的候选写法**

```nmf
flow Go -> a;
flow a -> [b, t, Other];
flow b -> Done;
```

**建议与验收**　普通图先求旧图完整物理序列，再尝试压缩。拆行后重证 b 的唯一启动和所选出口独占。压缩不等价时使用逐条 `link`。独立绑定文档按原序恢复，禁止再次翻转。对照原始边表、首编字节和激活轨迹分别验收。这个反例证明顺序差异，尚不能推断本例的运行结果改变。

### P1-4　order 的合法端点还包括定时器和状态内派发点

[文法说明](0.1/README.md#L248)称 `order` 绑定 `as` 后的名字。[timer-slots-cycle](../../tests/scenarios/timer-slots-cycle.nmf#L9) 的两端都是定时器，且引用在声明之前。

```nmf
order first < second;
timer first: frames { emit First; emit relay.in[0]; after second(0); }
timer second: frames { emit Second; emit relay.in[0]; after first(0); }
```

[ordered-dispatch](../../tests/scenarios/ordered-dispatch.nmf#L9) 同时有 `order either < Mode.Running.bump;` 与 `order first < last;`。仅查 `as` 会漏掉合法端点，甚至影响非交换的状态更新。

**建议与验收**　保留现行 `dispatch_name` 和[冻结 §9.4](../NemoFlow-Type-System-and-Static-Semantics.md#L948)。只改变具名处理器声明中名字的位置。覆盖定时器、前向引用、状态限定名、逐段引号和阶段检查。匿名后继、生命周期钩子、反向跨阶段边和环仍拒绝。两份真实场景迁移后应逐次比较派发和状态。

## P2　已有表达方式，仍需补清的六处

### P2-1　把选择值和出口放在一起读

[Menu 对照](0.1/examples.md#L74)把标签放进 `[0, 1, 2, 3, 4]`，把目标放到后面五行。读者要回头查列表，还要记得出口 0 留给默认分支。四份固定导出中，按行查找 `case … via … {`，逐处核对紧随其后的首个标签，得到下表。只统计这种提升写法，未统计未提升的选择节点。

| 文件 | 这种 case 的数量 | 第一个标签为 0 | 第一个标签为 1 |
| --- | ---: | ---: | ---: |
| Menu.nmf | 14 | 13 | 1 |
| Gameplay.nmf | 4 | 2 | 2 |
| Sound.nmf 和 base.nmf | 0 | 0 | 0 |

`Menu.nmf` 436–455 行中 `out[1]` 对应 0，默认口没接线。`Gameplay.nmf` 5147–5156 行中同一编号对应 1，默认口会启动 hideObject。两处物理映射都成立。建议比较下面的阅读形式与现稿。节选用注释展示现有事实，注释不参与绑定。

```nmf
flow switchOnParameterActiveRow.out[1] -> button1Pressed;  // 选中 0
flow switchOnParameterActiveRow.out[2] -> button2Pressed;  // 选中 1
// 默认出口 out[0] 未连接

flow switchOnParameterResetType.out[1] -> resetType1.in["input"];  // 选中 1
flow switchOnParameterResetType.out[0] -> hideObject.in[0];        // 默认
```

**验收**　让读者回答“值为 0、1、未命中时各自去哪”，记录误答与回看次数。另加非连续标签。若采用自动提示，须从已核对的槽表重算，不能把注释当成保存记录或让陈旧注释决定控制流。

### P2-2　无 via 的绑定源码也可能启动节点，case 的数字也可能只作核对

[迁移表](0.1/README.md#L146)仅示范带 `via` 的旧语句。现行绑定文档的 `native.pin_form.nmf` 26–45 行也有如下片段。

```nmf
flow (any(go, alt)) {
    saved = copy.pin["Value"];
}
```

```nmf
let computedOutput = add.pin["Left"] + add.pin["Right"] then yes;
```

[旧绑定展开](../../src/documents/document_scripts.c#L7293)识别原生输出名，[赋值](../../src/documents/document_scripts.c#L5061)和[判断](../../src/documents/document_scripts.c#L5131)还原激活。因此旧 `let` 给 Add 的输出 45 取名，`if check.pin[…]` 和 `case pick.pin[…]` 各有节点。只按字面搜索 `via` 会漏掉它们。新图能表达这些关系，故归为迁移说明缺口。

另一个陷阱在 `native.tree.readable.nmf` 16–22、32–38 行。`case` 中的 3 用来核对标签，实际 `add pin Second: int = right;` 连向[共享参数 27](../../tests/file_document_model.cmake#L860)。[选择节点输入 37](../../tests/file_document_model.cmake#L904)和[加法输入 44](../../tests/file_document_model.cmake#L915)都引用它。改成常量列表 `[-1, 3]` 会丢失共享身份。同时保留两份来源又会重复给值。原件的保存值为 3，不能据此宣称观察到了运行期修改。

**建议与验收**　迁移以旧文档绑定后的节点、槽和激活边为输入。把 `via`、具名 pin、编号 pin 和混写四种来源归一后再打印。只有能独立恢复的常量允许折叠，否则保留来源与完整槽表。核对输出 45、两组共九条边、两个输入仍共享 27，并覆盖[重名标签与延迟分支回退](../../tests/file_document_model.cmake#L1024)及[混用输入](../../tests/file_document_model.cmake#L2173)。无需为新解析器保留旧词法分支。

### P2-3　紧凑头要指定输出槽，保存名也要有明确来源

[§4.2](0.1/README.md#L155)已提供完整槽表回退，但手写简写和反编译省略需要同一判据。

- `base.nmf` 4375–4380 行的 setLoadingCount 是 Identity。它有两对数据槽，分别写入 loadingCount 和 sizefactor。以最终有效槽表为准。建议头部的 `as/writes` 只接受恰有一个可绑定数据输出且输入形状符合原型的声明。零输出 Test 和多输出 Identity 都不能默认选第 0 个。后者可逐槽写成 `pout "pOut 0": float = 9 writes loadingCount;` 与 `add pout "pOut 1": float writes sizefactor;`。[现行原生赋值投影](../../src/documents/document_scripts.c#L5077)也要求单一结果。
- [Menu 简写](0.1/examples.md#L62)的 test2 是节点 504，第三个 pin 503 的保存名为 `iB`，类型为 int。[同版本目录](../../library/Logics.nmf#L1299)给的是 `B: float`。无提升展开 2508–2524 行与 `Menu.nmf` 14392、36963–36966 行能对上。即使由操作数推回 int，也推不回原名。明确允许绑定参数对象提供纯保存名，或像相邻节点那样保留 `@[raw_name: "iB"] pin B: int;`。脱绑定后所需的逻辑类型和来源仍须显式给出或唯一可推。
- 同一输出的头部、`with` 和 `link` 按实际槽与目的身份查重。`writes [x, "x"]` 若命中同一目的应诊断。不同发布者仍可分别写同一个 Local。见[冻结 D3](../NemoFlow-Type-System-and-Static-Semantics.md#L1989)。

**验收**　零、单、双输出，设置增删槽，原名和目录名不同，同一目的多种拼写，别名与保存值并存。按有绑定和去绑定分别检查，不能要求后者恢复所有原始 ID 和保存名。

### P2-4　as 和 then 的词位描述前后不一致

[§5](0.1/README.md#L200)和[§6](0.1/README.md#L248)同时说沿用原词法、在相应位置解释 `as`，又把其位置限定为节点输入或输出字段。现行[文法词表](baseline.md#words)和[解析器](../../src/language/parser.c#L216)把 `as` 列为保留字。`import`、`expose` 和提案 `on` 都用它。`then` 仍可作标识符。

**建议与验收**　列出精确词表差量。保留 `as` 的保留字身份，列全使用位置。`then` 只在未结束的 `emit` 后引入后继。`reg then: int;` 配合 `on Go as h { then += 1; }` 应按普通赋值处理。分别测 `in "as";`、`in as;`、`emit n.in[0] then { … }`、引号事件和引号端口。复核未发现这里有同一串记号对应两棵合法语法树。具名实参与三元式的冒号也已有首键前瞻规则，不能只因两者都含冒号就判歧义。

### P2-5　托管 edge 诊断给出了文法中没有的修复方式

[§6](0.1/README.md#L251)仅将 `delay` 更名为 `initial_delay`，[诊断表](0.1/README.md#L266)却允许“补当前延迟或稳定身份”。[现行选择器](baseline.md#edge)及[适配器](../../adapters/libnmo/plan.c#L360)要求两个端点、两个 int16 延迟，缺任意一项都是选择器不完整。绑定表的保存符号不能直接填进这个选择器。

**建议与验收**　沿用四项选择器，缺字段时只建议补字段，四项全同仍有多条时拒绝并列出候选。若未来增加 ID 选择，需另定文法和原件摘要约束。复用[延迟桥例](0.1/examples.md#L518)的初始值 5、当前值 −2 与 6，另测两项全同的平行边，重放与删除均不能改动未选中边。

### P2-6　去除保存绑定后的独立运行需要说明保留哪些依赖

[§8.3](0.1/README.md#L310)的“同一脚本”容易被理解为抽出单个 script 即能运行。`Sound.nmf` 1041、1065、1160–1164 行中，musicManager 依赖 soundInit.currentLevelArray、musicInit.musicAtmo 系列和宿主 allSound，声明在 998–1001、1600–1609、4899 行。[现有去绑定工具](../../tests/document_standalone.py#L49)保留这些依赖，[比较步骤](../../tests/document_standalone.py#L103)复查反编译图。

**建议与验收**　以保留依赖的源码集合为单位，分别记录去绑定编译、重新提升、结构比较、同宿主实际执行。缺宿主时只给出已验证的层级。对 Sound 额外核对三个入口仍共用一个 Selected，第三个入口继续来自 `randomSwitch.out["output2"]`。

## 交叉复核与证据边界

| 独立发现 | 另一侧的检查 | 最终判定 |
| --- | --- | --- |
| 往返评审提出整组替换缺少身份 | 文法与静态评审分别核对托管 replace 和现行按位置消费 | P1-1 仅影响编辑，未改动的路由仍可核对 |
| 静态评审提出同源冲突 | 往返评审追到 Menu 和 Key Event 的实际触发条件 | P1-2 区分原件保留和新图安全 |
| 普通图展开顺序存疑 | 往返评审核对 then-fork，我独立比较已有产物和建边步骤 | P1-3 要修订转换判据，逐边回退可行 |
| 文法和静态评审独立发现 order 范围 | 对照两份场景和冻结规则 | P1-4 维持原有派发名集合 |
| 无 via 的输出、共享标签、多个输出 | 三方面确认可在绑定后还原，完整写法可以承载 | P2-2、P2-3 补迁移与省略条件，无必然丢失证据 |
| as、then 的词位 | 两人分别检查词表、上下文和语句终止 | P2-4 属于规范表述问题 |

**可复查的基线**　NeMoFlow `77eae26`。四份现行导出使用 libnmo `c7115b7a`，见[导出命令及完整摘要](0.1/examples.md#L642)。本次核对四份导出摘要，并用 `cmp` 比较已有 Menu、Gameplay、Sound、base 的独立重建件与原件，四组相同。另比较已有 then-fork 与逐边参照、native.tree 与 pin_form、native.tree 与 readable 回编件，三对相同。测试生成文件的复现来源见[脉冲回归](../../tests/file_pulse_links.cmake#L1799)和[文档回归](../../tests/file_document_model.cmake#L820)。

**范围**　本次只评审设计。以上比较均针对现行工具已有产物。未修改提案、冻结文档或实现，未启动 S1，未新增或执行回归套件。提案写法均为纸面推演，未验证新语法的可执行性、首次回编字节或运行时轨迹。
