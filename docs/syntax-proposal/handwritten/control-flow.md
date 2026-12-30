# 高层行为 0.4　事件与连接

[总览](README.md) · [显示模式](screen-modes.md) · [选关](level-menu.md) · [教程](tutorial.md)

**方案 B。程序什么时候运行，写 `on`。脉冲接到哪里，写 `->`。** 处理器可匿名。把几次读取放在哪个节点、如何排入原生激活栈、怎样保存交错的边，均由编译器负责。本页规定高层行为 0.4 对[冻结文法](../README.md)的增量。标为原件的代码只用于对照。

```nmf
on list.playLevel {
    let row = list.activeRow;
    if row < Level.normalCount {
        emit toLevelNumber;
    } else {
        emit enterBonusZone;
    }
}

toLevelNumber -> storeLevel;
storeLevel.Found -> loadLevel;
```

第一段决定玩家选择了什么。最后两行说明只有写入命中才请求加载。给第一段加上 `as chooseDestination`，取行的时刻、派发次数和失败去向都相同。

下文的位合并、同源激活契约、单倒计时和订阅资格针对无值脉冲。0.4 的[带值脉冲](components.md)沿用方向、显式中继、真实出口和访问边界，另有逐次捕获及交付规则。`on` 仍是唯一处理器头。

## 1　作者只需要做两种判断

| 意图 | 作者写法 | 保证 |
|---|---|---|
| 收到事件后执行逻辑 | `on start { … }` | 事件合格后执行一次处理器正文 |
| 需要引用该处理器 | `on start as refresh { … }` | 给同一声明一个可引用的名字 |
| 转发脉冲 | `start -> refreshList;` | 一条静态路径，没有语句、采样或处理器 |
| 接多个独立目的 | `ready -> [show, log];` | 普通扇出。各目的都要通过冲突检查 |
| 需要观察同源请求的送达先后 | `activation ready: show < log;` | 约束已有两条连接，不能据此读到 show 的完成结果 |
| 使用内部中继 | `pulse retry;` 和 `again -> retry; retry -> run;` | 一个有独立激活点的中继 |
| 等到真实出口 | `store.Found -> load;` | 单靠启动 store 不会触发这一条边 |
| 接已有选择出口 | `choice -> { case 0 -> show; default -> _; }` | 只接线。标签来自已有节点，`_` 明示不接这个出口 |
| 保留有意的时间间隔 | `shown -> beginDemo delay visits(1) loops;` | 交接经过所属图一次延迟结算。此例有意闭环 |

`case` 在 `on` 中对表达式求值，在出口表中选择已存在的端口。只接某一个出口可直接写 `store.Found -> load;`。高层移除 `link`。[数据依赖](data-dependencies.md)在组件具名实参处绑定。`pulse` 显式声明内部脉冲。`on`、`emit` 和连接均可引用它。不能用未声明的名字隐式创建中继。作者层移除 `flow` 关键字、`enqueue` 和 `dispatch` 语句，也不增加提交队列的替代拼法。

### 文法与类型边界

```ebnf
handler       = "on", event, [ "as", decl_name ], block | on_value ;
graph_item   += route | outlets | activation ;
route         = ends, "->", ends, { "->", ends }, [ interval ], [ "loops" ], [ "as", decl_name ], ";" ;
activation    = "activation", endpoint, ":", endpoint, "<", endpoint, { "<", endpoint }, ";" ;
interval      = "delay", "visits", "(", UINT, ")" ;
outlets       = switch_ref, "->", "{", choice, { choice }, "default", "->", branch_path, ";", "}" ;
choice        = "case", [ "-" ], INT, "->", branch_path, ";" ;
branch_path   = "_" | ends, { "->", ends } ;
ends          = endpoint | "[", endpoint, ",", endpoint, { ",", endpoint }, [ "," ], "]" ;
```

- 先识别[带值处理器](components.md)的 `on_value`。在 `on` 后从一个完整端点前瞻到 `( let` 时提交到载荷绑定，验明类型和方向，不把错误的解构回退成普通事件。原组合事件等保留各自引导词，冲突的端点名须加引号。其余情况走原事件。
- [原事件产生式](../../../src/language/parser.c#L1960)完整结束后只看 `as` 或 `{`。图、积木、脚本与状态内的合法事件共用此规则。生命周期、状态进出和定时器各自的入口不新增拼法。出现 `as` 必须跟合法声明名。缺块、缺名、重复名在相应位置诊断。禁止退回旧式 `on name(event)`。
- 路径只在允许结构连线的图体条目起始解析，含脚本、图、积木和允许图条目的区域。状态、处理器、动作、操作正文、对象字段和保存记录不开放这条产生式。`operation`、`action`、`wire`、赋值、`on` 和定时声明先按各自上下文解析，签名中的 `-> T` 仍是返回类型。图级不增加表达式语句。读到合法 `ends` 及顶层箭头才提交为路径，右侧左花括号只引出出口表。遇 `A -> B -> { … }` 或 `A -> { emit B; }` 拒绝，不能回溯为处理器。
- `endpoint` 和 `switch_ref` 继承[现行端点](../README.md#L287)与[总览 §3.1](README.md)的具名投影。按词法和限定路径先解析声明，再核对种类及方向。同图展开层先消去。左侧接受本图输入、直接子实例输出或本图显式 `pulse` 的发出侧，右侧接受本图输出、直接子实例输入或该脉冲的接收侧。省略端口要求该方向只有一个实际端口。显式名字、别名和编号最终绑定同一身份。歧义时列出实际端口，禁止默认零号。
- 事件组合、消息、帧和边沿不能作结构源。`frame -> log;` 只查同名结构端点。`on frame` 仍表示帧事件。与条目首词冲突的结构名加引号，如 `"on" -> next;`。`flow` 不再占用条目首词，已有同名结构可写 `flow -> next;`。旧 `flow A -> B;`、`flow on A as h { … }` 只在旧版本解析，跨版本迁移须先解析旧图。
- `x -> n.pin[0];` 即使类型相同也报端点种类错误，定位到目的和对应的组件实例，提示在该实例用具名实参提供输入来源。`writer.result -> counter;` 也不能推断成写入，应核对输出角色和 `writes` 权限。旧 `link A -> B;` 在作者图报迁移诊断，不尝试把 A、B 当数据或脉冲重载。`on A { B -> C; }` 指出路径只能在图级，建议在正文选择 `emit` 或把常设连接移到图体。`wire x: int = y;` 是按需值，`let x = y;` 是一次取值。两者都不能成为脉冲源。

### 链、共享和选择

`A -> B -> C;` 建立 A→B 和 B→C 两条常设边。B 须是只有一个输入脉冲和一个输出脉冲的直接子实例。除这一组输入和后继外，没有其他启动、监听、回接、外部边或 `then` 读者。必须在展开和别名归一后检查全图。B 可能不发、晚发或多次发。C 仅由 B 的实际输出触发。禁止用 `B.in[0]` 当中段暗选输出。共享 B 时逐条写出所有边，多出口 B 从具体出口另起一行。

列表只在首尾使用，至少两个不重复的真实端点。`[A, B] -> X -> Y;` 共三条边，X→Y 只建一次。单箭头两侧都是列表时普通图按来源再按目的展开笛卡尔积。中段不能含列表。若绑定文档的多源记录不能拆分成这些边，保留原记录。出口表要求一个可恢复的选择节点、真实标签与槽序逐一对应、默认臂最后、所有出口独占。`_` 独占一臂表示不连接。共享出口或原型不匹配就改用逐口路径。出口表不产生比较、激活或汇合。

`delay visits(n)` 与 `loops` 都只允许单来源、单目的、单箭头的路径，不附加到选择臂。`delay` 和 `visits` 只在这个后缀里有语法意义。路径尾部的 `as` 也只命名单条边，不能修饰整组、出口表或链。

`activation` 在图条目首且后接端点和冒号才引出约束，`activation -> B;` 仍可连接同名端点。`<` 在约束内只分隔目的端点，端点内的索引先完整解析。

`visits(n)` 的 `n` 为正整数字面量。零间隔省略后缀。负值、时间单位和零次数拒绝，原生 int16 目标上限为 32767。`loops` 明示有意反馈，仍要核验回路与预算。同一对真实端点允许不同周期的独立路径。端点和周期均相同的多条路径必须逐条命名，未写延迟按立即路径比较。`loops`、引号、槽别名均不能掩盖重复。列表内仍禁重复。调度与保存规则见下文。

### 内部脉冲与独立路径

[托管图原例](../../../tests/engine_test.c#L2186)有两次到达，经同一中继交给同一个处理器图。下段给出复位后从零创建的写法。

```nmf
pulse queued;
input -> queued delay visits(2) as fast;
input -> queued delay visits(4) as slow;
queued -> stage.Run;
stage.Finished -> output;
```

- `as` 绑定到本图的路径名空间，仅用于诊断、显式编辑和身份对应。新路径以拥有者、展开实例与独立声明建立身份。加名或改名不改变顺序、延迟或分配。相同周期也可显式表示两次请求，不得合并。在命名中段、重复命名、匿名歧义处诊断到实际两条路径。
- 每个被箭头、`emit` 或 `on` 使用的 `pulse` 在声明点对应[一个真实中继](../../../src/build/declare.c#L1410)，按单入单出无数据的 Nop 参考语义执行。所有入边和 `emit` 都请求其接收侧，所有出边和 `on` 订阅其发出侧。消费前只置一个输入位，消费后同帧可再激活。返回时按子实例出口规则传播和锁存一次订阅，订阅编号取该中继在展开子实例中的输出位置。禁止再走一次行为内部捷径。回路、外层冲突、预算、暂停、Stop 和保存身份均沿真实路径检查。中继不能作链中段。只在声明且从未使用时不建中继。增删路径不切换事件语义。只有证明激活、预算、状态、读写和身份均不可区分时才可消除中继。
- [纯处理器的现行回归](../../../tests/file_pulse_links.cmake#L256)要求与显式 Nop 首编一致。设 `on go { emit p; emit b; }` 与 `on p { emit c; }`，p 为内部脉冲，b、c 为无冲突子节点。都同优先级且未入栈时，先请求中继再请求 b，b 先执行，中继返回才可使第二个处理器就绪。把 p 直接送回派发点会允许 c 抢先，须检出。
- 只有一次 input、每访均结算、没有额外激活时，两条路径分别在第 2、4 访末置位，第 3、5 访才可消费。原件字段为 1、3，若目标载入后保留当前值、未复位且首次发出时按此计数，则另验第 1、3 访到达及第 2、4 访消费。重置回到 2、4。碰巧同访到期仍观察两次到达，不能推断两次中继执行。把中继改成 `on input` 会增加冻结与 Stop 门控。

## 2　匿名、命名与顺序

```nmf
on reset as clearCount { count = 0; }
on score as countPoint { count += 1; }
order clearCount < countPoint;
on announce { emit showScore; }
```

假设图已声明生命周期，`count` 为已初始化的本图寄存器。前两个事件可能同批写它，必须明确先后。两者都就绪时结果为 1。只就绪一个就只运行一个。第三个处理器仅发独立脉冲。名字无助于消除冲突，缺 `order` 仍拒绝。

1. **声明身份**由编译单元中的定义、拥有者实例路径、生成实例、状态路径与规范展开的处理器出现序唯一确定。两个相同事件甚至相同正文仍是两个声明。匿名只表示没有源级引用名。重复声明的合法性和冲突按原有事件规则逐项检查，不能合并或靠“第几个同名事件”查找。诊断显示文件、范围、实例与事件。
2. **名字**只参与显式引用、诊断和调试。`as` 不定义图节点、出口、存储、公开 ABI 或新的调度阶段。沿用作用域、重名、状态限定和前向引用规则。禁止 `order start < …` 用事件冒充匿名处理器、用生成名排序或写 `clearCount.False -> …`。要加顺序先给两端声明可用的名字。删除仍被引用的名字在引用点报错。
3. **排序**采用[类型系统 0.5 D5](../../NemoFlow-Type-System-and-Static-Semantics.md#L2014)。无约束时依次派发实例无值单脉冲、状态无值单脉冲、[本批一项有值投递](components.md)、any/all、消息、frame、边沿。前两组按输入序号，有值投递先实例后活动状态，消息按冻结投递顺序，其余并列按规范展开序。有同阶段约束就对完整阶段作稳定拓扑排序，每次选入度零且展开序号最小的一项，执行时过滤失效或未就绪项。匿名项同样参与。回调阶段单独排序。`order` 不排序物理边、激活栈或其他批次。
4. **后继**沿用 `emit … then out[…] { … }`。原来要求具名图处理器的位置现在也接受匿名图处理器，其余唯一启动、出口独占与终止条件不变。后继以拥有者声明和后继出现路径取得内部身份，重新建作用域并独立派发。不能捕获上段局部值或猜内部名来排序。
5. **持久身份**与本次展开编号分开。增删未被引用的名字、同步重命名和改排版都不改变规范序、效果、调度或后端选择。重排、插入、复制可能改变规范序。编辑旧文档按已核验的持久映射重定位，重验读写和顺序。出现多个候选时拒绝沿用旧身份，禁止用最近的名字或位置代替证明。

## 3　一份源码只有一条执行规则

编译器先为整个实例建立同一份事件、控制和效果模型，再决定怎样实现。对于固定的输入、宿主响应、时钟和初态，以下规则与目标、是否具名和文件来源无关。

| 时刻 | 源级观察 |
|---|---|
| 进入 | 一次合格访问是一批。锁存输入，先过生命周期屏障，Stop 胜过 Start。启动成功后才准入。状态、激活代次和先前积累的输入都参与判断 |
| 冻结 | 无值单脉冲在消费前的重复激活可合并，有值收件保留尾项。`any` 就绪一次，`all` 集齐后消费。消息、帧和边沿分别按各自资格冻结。冻结资格不提前读取正文 |
| 派发 | 按上节顺序执行仍有效的项。同步正文内兄弟处理器不能插入。迁移撤销旧代次未派发资格。同帧再次访问产生新批次，不能把每一帧当成只能执行一次 |
| 采样 | 执行到 `let` 才按求值次序取一次值并捕获。短路和未选分支不读。普通赋值逐次写回，`update` 先采样后提交，调用按契约观察参数读取、传递发布和回调。不得任意提前、复制或省掉一次读取 |
| 失败 | `Err` 走结果分支，`return` 结束当前正文。Fault 截断当前执行路径，保留已发生的发布、消息、发射和故障位置。`update` 采样失败则整组不写，提交阶段已完成的写不回滚。其余仍有效的事件按原批次规则继续。宿主中止和预算耗尽单独记录，禁止被优化成拒绝或成功 |
| 交接 | `emit` 在语句位置发出请求，不调用接收者。发射尝试、锁存、实际消费和执行次数分别观察。发出后不能假定目标已经发布结果。后继与反馈不得插回本批已经冻结的正文 |
| 到期 | 普通事件后再冻结有效的定时登记。取消或替换撤销旧票据。回调中新登记的零延迟票据仍受下一活动帧门控。边沿失败耗尽该帧机会，退出重入重建基线 |

沿用[批次语义](../../NemoFlow-Type-System-and-Static-Semantics.md#L2016)以及[解释器的发射](../../../src/behavior/interpret.c#L146)和[访问](../../../src/behavior/interpret.c#L639)。同步只约束兄弟处理器的交错。参数回调、共享位置和宿主外部效果仍可观察。可能同批冲突的写、读、别名和发布闭包仍须排序或证明互斥。普通扇出和未完成的发射路径仍做[传播检查](../../../src/language/pulse_effects.inc#L389)。把两条边塞进同一个 `on` 或重复 `emit` 不能绕过检查。

### 同一图里既有直连又有处理器

以下是**混合图的参考执行规则**，补足 [D5](../../NemoFlow-Type-System-and-Static-Semantics.md#L2014) 的批次如何嵌入外围图。实现不必建立真实子图。参考位置不允许被作者命名、连线、赋优先级或用于持久绑定。

1. 每个含行为的物理图实例有一个逻辑派发点，共享该图所有处理器、状态、生命周期和回调。内联展开不另建派发点，真正子图独立。参考优先级为 0，同优先级的初始子序排在本图显式子实例之后。图入口先按原有规则锁存全部输入，再建初始栈。生命周期、活动时钟与宿主订阅按约定的唤醒机会进入同一派发点，不能靠增加访问制造时钟。
2. 图入口在第一次清位前取得同一份来源位快照。先按全图物理边序扫描这份快照，再按输入序把快照中的合格输入交给派发点。禁止扫描完才重读已经清除或被目的激活改写的源位。子实例返回时按子实例公开出口槽序处理，每个出口先按其边序传播结构连接，再向派发点锁存这个来源的一位。仅有订阅的来源才有这一步。一个来源的多个订阅共享输入位。有订阅的真实来源先按本图输入序，再按展开子实例序与输出槽序编号，使用中的内部脉冲按声明处的中继子实例计一次。端口别名不重复编号。图入口的订阅与普通输入一同进入初始栈。子返回期间新就绪的派发点与节点同样入栈，已在栈内不再次压入或移动。全部出口处理完才选下一项。
3. 派发点被取出时才截取并消费这批输入、应用生命周期屏障并冻结事件资格。执行期间后到的输入进入下一份锁存，不修改当前资格。同步正文及本批阶段处理完才交还外围图。发射在执行到 `emit` 时逐次记录请求，先前请求不会因后续故障被撤销。发往同一目的的请求在返回前按目标位合并。返回时按本批各目的**首次发出顺序**提交仍置位的请求，子输入按原规则激活，本图输出锁存后由父图按输出槽序观察，`emit` 到内部脉冲与请求普通子实例一样只激活中继输入。本批期间到达的其他输入先暂存，全部目的提交后统一检查并使派发点至多重新入栈一次。发布数据仍发生在写入点，不等脉冲提交。
4. 本批的结构后继不能插进未结束的处理器。能重入的外部回调必须按契约核对独立激活、写入和故障，缺乏隔离或等价证明时拒绝该降级。只有证明不会改变资格、交错、发布、发射、剩余预算与失败前缀，才允许在实际节点上消去逻辑派发点。参考位置只用来确定执行，不作为无冲突证明。跨结构与行为路径也要检查可相遇的读写及外部效果。不能证明安全的数据依赖必须用真实完成事件表达。

**双出口检验。** [列表声明](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1506)先 playLevel 后 backToMenu。两者同时置位时，前者使处理器就绪，后者通过直连启动 returnHome。若两者优先级同为 0 且先前均不在栈，后入栈的 returnHome 先获得机会，不能在遍历首个出口时内联执行选择正文。若派发点已在栈内，保留原栈位。若返回路径改变活动行、停止页面或再次激活列表，分别比较读点、代次与合并。没有互斥或安全交错证据时，不能宣称页首候选已等价替换原件。

### 处理器何时能读一个位置

这里明确增加[类型系统 0.5 §5.2](../../NemoFlow-Type-System-and-Static-Semantics.md#L406)以外的只读准入。它适用于所有事件处理器，无论是否命名，不能从 `flow on` 的旧行为推定已有支持。

- 候选来源为本实例显式的 `read` 或可读 `inout`、逐层授权的公开成员、已声明的同图原生输出别名。逐跳求交集，解析到唯一实际位置、物理表示、声明类型及合法读取协议。仅对已有行为可读的标量和有身份读取契约的对象引用新增这一入口。原本不可读的时间输出、仅有 `expose` 的名字、未导出子槽、隐藏临时值和未验证的原生类型仍拒绝。未授权不能用 `let` 取得间接读权。
- `list.activeRow` 读取公开位置当前值。读取 `ball` 和 `woodBall` 分别核对跨层来源与查询输出。一次 `let` 只捕获当时的身份，不延长对象寿命。引用比较要求相同逻辑类、世界和有效代次的身份协议。两个合法空引用相等，仅一方为空时不等。过期、不同世界、失效或读取失败走 Fault，不能默认为空、误走另一分支或沿用旧输出。比较时重验有效性，不重复取槽。原生比较或空值规则不同则不能提升。
- `on findWood` 本身不证明输出已更新。需要新鲜结果时，必须证明所有能触发该次读取的路径都已成功写入对应查询结果，且没有后续覆盖或代次改变。普通读存储只保证读当时的值。原生拉取、复制、发布回调、传递目的、次数和失败都纳入冲突与降级证明。
- `Input.isHeld(binding: selectedKey)` 只把已声明的键引脚交给有该表示读取契约的库动作。动作按授权读取一次。调用者不能把原生键或任意槽强转成普通值。权限不足时正向拒绝，迁移保留原组件。上述规则均不授予写权。

### 直连与处理器的最小反例

| 输入与初态 | `A -> B;` | `on A { emit B; }` |
|---|---|---|
| 有效 A，行为实例同批收到 Stop | 图保持活动且 A 已锁存时，按边传播。若宿主已停掉整图，按宿主规则不访问 | 生命周期屏障丢弃本批普通事件，零次发射 |
| 消费前连续两次 A | 观察源位与目标位如何合并 | 仅冻结一次资格，最多一次正文 |
| 第一次消费后同帧再次激活 | 节点出栈后可再入，可能两次到达 | 只有另一次合格访问才可能再派发。上一批未消费的新脉冲不能插入已冻结集合 |
| 目标已锁存或在栈内 | 传播不保证新增执行 | 一次 emit 尝试也不保证新增执行 |
| 同批先有写入、迁移、故障或失效 | 直接边不等处理器正文 | 先检查本处理器资格与代次。若在发射前增加一次可能失败的读取，失败时没有该次发射 |

原始脉冲的两个边界是发出与消费。同步处理器还多出冻结和派发边界。只有在所有可达状态下证明门控、就绪、重复次数、采样、失败、外部效果、预算和后续访问均相同，且不存在额外的 `order`、订阅或持久身份观察，才准直接连线与处理器相互优化。空读取集合本身不构成证明。

### 图上的连接也有唯一语义

普通作者图以[现行路径规则](../README.md#L116)为参考展开。确定真实端口、独占条件与规范声明序后，按来源再按目的展开。先给每条边按规范展开序分配一个位置。只在同一真实来源的普通立即转发位置内反排，包含分行路径。延迟边留在本来的位置，路径命名不影响分类。另有激活契约时按下节填入该来源的立即位置。`A -> [B, C];` 不承诺 B 先完成。冲突要用实际完成出口表达，或在合格处理器中顺序执行有同步契约的动作。禁止将静态检查失败的扇出自动改为原生有序派发。

[图进入](../../../../libnmo/src/engine/kernel/graph/schedule.c#L230)先按边扫描和锁存输入，依子节点序与优先级建栈。[子节点返回](../../../../libnmo/src/engine/kernel/graph/schedule.c#L312)按声明的出口槽序和各自的边序传播。已在栈内不重复压栈，出栈后可重入，同优先级新入栈者靠前。两次尝试可以只产生一个锁存位。对相同的公开图，目标要保持这一参考调度的可观察轨迹。独立的私有计算可合并，前提是顺序、计数、效果和预算都允许。

**必要顺序写成原因。** 若复制节点 `copy` 发布 x，`peek` 读 x，`go -> [copy, peek];` 与分行写两个同源目的都须报告可能读写冲突，指出实际源口、两条可达路径及共享位置。提示改从 `copy` 已确认发布的出口接 `peek`。若没有此出口，就在同一处理器中先完成有契约的同步写再读，或保留独立完成事件。`order` 只约束两个合格处理器。交换列表、调节点名、先后书写两条 `emit` 均不能证明前一个目的已完成。两个独立目的若存在不可交换的可见宿主效果也要检查，无法排除冲突则拒绝无序扇出。比较已绑定的身份、效果和传播闭包，不能靠原型名称猜测。

### 组件怎样约束启动请求

一个组件有时要在同一触发下通知几个接收者。若接收顺序本身可观察，把这一要求写在拥有这些路径的图里。无需为了约束通知顺序增加处理器、完成口或物理子图。

```nmf
input -> [sample.On, alreadyDown];
activation input: sample.On < alreadyDown;
input -> sample.Off delay visits(1) as stopSampling;
```

读作“每次 input 传播时，采样器先收到启动请求，检测器随后收到”。删第一行就没有可约束的路径，单独一条 `activation` 必须报错。删第二行恢复普通扇出，读写冲突仍须报错。要求检测器**看到本次新值**的程序，还须独立证明采样执行、读取、发布成功且中间未被覆盖，或从带此保证的完成口启动。请求先到不保证先执行。

1. **收集。** 在同图展开、选择投影与端口归一后，以真实来源为键。只约束本图一组已有的直接立即路径，源为本图输入或直接子实例输出，目的为本图输出或直接子实例输入。允许 `inline` 的 `source/sink` 代指这些口。在定义处检查方向，装配后全图重验。每源至多一项契约，至少两个不同目的，必须无遗漏、无重复地覆盖全部真实立即目的，每个目的恰好一条立即路径。不能包含派发点、内部中继、订阅、延迟、无法解析的动态选择或多重同目的立即边。额外的同源正延迟路径单独保留。错把端口别名当成两个目的、漏掉一个分行或跨内联实例的立即目的、相反约束均定位到各条路径。不得自动把新目的吸入已有契约。
2. **解释。** 对每一次合格的源传播，按 `<` 从左到右把请求填进该源的立即位置。其他来源及延迟路径的位置不动。契约声明自身不分配边。改写列表顺序不改变契约的接收序。接收指发起目标置位的逻辑请求，区分尝试、实际置位、消费、执行和完成。图入口扫描先收集再激活，子返回按出口序逐个传播。输入已置位不增加位数，每次请求仍按目标种类执行唤醒。子返回向子实例输入送达时，只有已在栈内才不重复入栈，已经出栈但仍有旧输入位的实例可再次入栈。图输出只置位，入口批量建栈与图末到期各走自己的规则。宿主中止时比较已发生的前缀，不能承诺整组原子成功。跨源没有额外的先后承诺。`order` 只排处理器。后端不得把 `<` 编成依次等待完成。
3. **冲突。** 先照常求每条路径的读写、发布、失败与重入闭包。只有[闭合结构脚本](../../../src/language/connections.c#L781)中的完整契约，才可按[同一激活的整体效果](../../../src/language/pulse_effects.inc#L267)检查组内可见冲突。须能从声明和目标契约重建每种可达输入、优先级、旧锁存、回调及失败下的唯一参考轨迹，逐步模拟实际读到的版本。允许读到旧值时也要保留此分支，禁止把送达顺序当作完成证明。证明缺失须指出冲突的两个访问及未定的先后。闭合条件在整个脚本和子图上验，排除处理器、状态机、定时器、寄存器、中继、外部引用、锚定和托管编辑。含行为图可声明送达约束，仍逐路通过普通冲突检查。对外始终暴露整组全部效果。外层再分叉、同访到期或旧请求重入，仍可与任一成员冲突。
4. **正向与迁移共用证明。** 从零按端口、真实优先级、初始子序、固定请求序和上文的锁存规则构造参考轨迹。可以直接绑定原生节点。后端只选择符合该轨迹的实现，禁止根据目标更换读点。旧闭合派发按[完整组检查](../../../src/language/connections.c#L487)后，每个成员原位写一条箭头，每个源补一条约束。这样连非连续的组也可从空白声明重建。目标能力未知时报错，不能要求提供旧图。普通独立通知不需要写约束，禁止把报错的扇出自动加上契约。

[现行回归](../../../tests/file_flow_routes.cmake#L90)中的 copy 与 peek 至少检查四种变化。普通扇出拒绝。闭合组件声明完整接收序时按参考激活核验。增加另一路外部读者仍报冲突。改成 copy 完成后再触发 peek，须检验复制失败仍发出口时能否满足新值要求。

### 时间与物理状态分开

等待 600ms、等下一个活动帧、等界面真正淡出，分别依赖[时长槽、帧槽](../../NemoFlow-Type-System-and-Static-Semantics.md#L971)和业务完成事件。它们有各自的替换、取消和停用语义。优先表达业务意图。只有交接本身就以所属图活动检查为单位时才写 `delay visits(n)`。作者不提供剩余倒计时、物理边编号或重载记录。

`delay visits(n)` 表示本图的 n 次活动检查。首次发出时建立一个倒计时，待处理时重复发出不新建也不重置。所属图末尾结算，其中包括本次符合条件的检查。到期清除待处理标志并锁存目的，下一次新发出重新计满 n。指向本图输出时可在本次返回前可见，指向子节点时看后续合格访问。帧、毫秒和结算次数不能互换。暂停、恢复、重入和重置按[原生倒计时](../../../../libnmo/src/engine/kernel/graph/schedule.c#L209)与[图末结算](../../../../libnmo/src/engine/kernel/graph/schedule.c#L356)核验，不能借重新编译清掉剩余状态。

### 延迟也参与冲突分析

```nmf
graph child {
    in go;
    out first;
    out second;
    go -> first;
    go -> second delay visits(1);
}
start -> child.go;
child.first -> copy;
child.second -> peek;
```

假设 copy 写 x，peek 读 x。两条出口能在一次返回中同时置位，父图必须报告访问 x 的两条路径，哪怕 second 带正延迟。先写出口的槽号不能证明其目的先执行。把 second 改成子节点输入则本次结算只使它就绪，不能因此断定它永不与下一次的其他输入相遇。

- 各图按入口锁存、子返回、图末结算、返给父图四个边界求可能同时出现的位与待办。每条延迟边至少区分未挂起、剩一次、剩多次，保留可同时到期的组合。有已保存状态时加入实际剩余、已挂起顺序和复位后的初值。不可把仅有倒计时字段等同于已入等待表。
- 结算到本图出口的位并入本次返回集合，父层按真实槽序与其他出口、已入栈项、订阅和未消费请求一起检查。结算到子实例或中继的位传给后续合格访问，与旧位及新输入合并。沿反馈、同帧重入、暂停恢复和复位传播到不动点。预算不足向可能相遇放宽，禁止漏掉路径。只有不可同达证明才删除冲突对，不能从两个出口名字不同推断互斥。
- [现有检查](../../../src/language/pulse_effects.inc#L378)跳过双非零延迟的捷径不满足此规则。对照[普通延迟目的](../../../tests/file_flow_routes.cmake#L136)分别验一次触发且后续无新竞争、第二访重触发、异源边同时到期、两个出口同返以及显式互斥。前者没有额外访问时不应仅因跨访读写报同访冲突。承诺不重触发须有可核验证据。诊断列出 owner、触发、剩余分类、合流边界及实际位置。

## 4　用原件检验能否提升

### screenModes　两个不同的出口

[显示模式原件](../../../../BallanceSource/game/base/boot/screenModes.nmf#L162)的逐行对照见[筛选示例](screen-modes.md)。Found 与 Not Found 都启动下一轮筛选。移除连接前缀时一个出口也不能漏。把两条边替换为一次 `on any` 则另外需要证明合并、Stop 和重入等价。

### Menu　按键、读行与重复提交

[按键原件](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1712)在启动时请求采样和检测，在一次图末检查后停采。

```nmf
enqueue waitForRelease.Released -> waitForRelease.Off;
dispatch waitForRelease.Released -> watchPress.On;
flow watchPress.Pressed -> output;
enqueue input -> sample.On;
dispatch input -> alreadyDown;
link stopSampling = input -> sample.Off { current_delay: 1, initial_delay: 1 };
```

[手写组件](level-menu.md)把“已经按住就先等释放”写成一次显式采样。不能机械生成 `input -> [sample.On, alreadyDown];`。检测会读采样写入的状态，原节点还可能同时收到 Off。按键页另给出可从零创作的三节点监听加检测器版本。它显式约束两组请求，保留原引脚、三个监听状态和停采时机。只有进一步证明采样、重绑、停止和激活一致才可收缩成查询。

### Menu　选择目的和共享入口

[原件](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2654)把下列测试展开成一个真实节点。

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

本页开头是拟议写法。`Level.normalCount` 在这次装配为 12。旧 [test_capture](../../../src/language/flow_actions.inc#L113) 可把读取留在 Test 的输入。新版必须证明该输入恰好等于处理器执行到 `let` 时的那一次取值。把 `as` 加回来不能要求使用 Test。[关卡号计算](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L1457)另读一次。两次之间若允许改变活动行，禁止共用快照。

[列表里的共享发送节点](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2617)与[加载入口](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2645)分属两个图。下面空行隔开各自的摘录。

```nmf
flow keyboard.keyPressed -> sendMenuClick;
flow sendMenuClick -> test;
flow selectActiveRow -> sendMenuClick;

flow storeLevel.Found -> loadLevel;
flow levelPicker.backToMenu -> returnToMenu -> closePicker;
flow toLevelNumber -> storeLevel;
```

```nmf
keyboard.keyPressed -> sendMenuClick;
sendMenuClick -> test;
selectActiveRow -> sendMenuClick;

storeLevel.Found -> loadLevel;
levelPicker.backToMenu -> returnToMenu -> closePicker;
toLevelNumber -> storeLevel;
```

`keyboard.keyPressed -> sendMenuClick -> test;` 会对中段提出独占要求，与另一个入口冲突。`toLevelNumber -> storeLevel -> loadLevel;` 隐去了未命中分支，必须指明 Found。

[键盘和鼠标](../../../../BallanceSource/game/3D%20Entities/Menu/scripts.nmf#L2616)都在列表内启动同一发送节点。第二次到来时它可能已出栈，也可能还在栈中。分别比较两次访问和一次合并。把它们变成一个父图 `on any(…)` 可能吞掉一次点击。绘制图同次置位 `arm` 和 `drawn` 时还要核对父图的真实出口顺序。只比较最终选中的行不足以提升。

### Gameplay　处理器没有 False 出口

[原件前段](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L2980)和[独立后段](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3006)中间还有别的节点。

```nmf
flow on getBallWood as checkMaterial {
    let currentBall = activeBall;
    if currentBall != woodBall {
        emit arrived;
    }
}

flow on checkMaterial.False as skipWoodLesson {
    tutorialId = tutorialId + 1;
    emit skip;
}
```

下列候选用 `else` 写出玩家已经是木球时的行为。仍由原生发布节点在自己的激活点读写跨图位置。`tutorialId` 是已授权的 `inout`，处理器没有获得给上层局部槽赋值的权限。

```nmf
on getBallWood {
    let currentBall = activeBall;
    if currentBall != woodBall {
        emit arrived;
    } else {
        emit skipWoodLesson;
    }
}
node skipWoodLesson: Op(tutorialId + 1) writes tutorialId;
skipWoodLesson -> skip;
```

若需要在源码中单独使用判断结果，命名真实节点即可。该结构还可表达测试和加一之间允许的其他激活。独立读者、读取失败、算术边界、对同一位置的别名写入和多次激活都需检查。

```nmf
node checkMaterial: Test(activeBall != woodBall);
node skipWoodLesson: Op(tutorialId + 1) writes tutorialId;
getBallWood -> checkMaterial;
checkMaterial.True -> arrived;
checkMaterial.False -> skipWoodLesson;
skipWoodLesson -> skip;
```

这两段分别是行为候选和显式结构候选。迁移时依次核验。若 Test 的对象比较、激活或持久映射都不能还原，保留该组件的精确实现。另一个[加分判断](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L3097)用了 `!taken`，所以原生 True 接跳过。禁止从 `if` 的源码分支顺序猜物理槽号。

### 教程开场　从派发细节提取业务连接

[原件](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4437)规定了三个目的的提交顺序。

```nmf
enqueue letCameraSettle -> instructions.nextText;
enqueue letCameraSettle -> showInterfaceBack;
dispatch letCameraSettle -> placeArrows;
```

作者表达三个启动请求。实际业务依赖由明确的出口连接表达。

```nmf
letCameraSettle -> [instructions.nextText, showInterfaceBack, placeArrows];
```

这是**反例候选**。在只有这三条同源边时，[普通展开](../../../src/language/forwarding.inc#L445)给出的物理目的序恰好反过来。[原生派发](../../../src/language/connections.c#L487)还有专门的闭合与冲突条件。两段不具备无条件互换资格。共享读写、发射顺序、同优先级或观察激活次数时，必须逐个证明，失败则用下面的激活契约重建，仍不等价才保留原开场组件。不能让作者改写列表顺序来编码栈布局。

[淡入的八个目标](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4259)中最后两个分别位于[另一段](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4313)，中间还穿插其他来源的边。编译器不得为了排版合并交错的物理位置。

同一个原生 Delayer 完成后要发出三次请求。上面的箭头配合下面一条独立声明即可指定所需观察。`placeArrows` 仍可能先执行。

```nmf
activation letCameraSettle: instructions.nextText < showInterfaceBack < placeArrows;
```

以下两段[真实展开序](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4259)之间还有别的节点与边。右侧对照的业务写法见[教程演示阶段](tutorial.md)。

```nmf
enqueue fadeIn -> rotationReady.visible;
enqueue fadeIn -> lookUpReady.visible;
enqueue fadeIn -> movementReady.visible;
enqueue fadeIn -> lifeReady.visible;
enqueue fadeIn -> stoneReady.visible;
enqueue fadeIn -> woodReady.visible;

enqueue fadeIn -> bonusReady.visible;
enqueue locateCheckpoint -> checkpointReady.located;
dispatch fadeIn -> checkpointReady.visible;
```

把中间的 `checkpointReady.located` 移到末尾会改变全图物理边序，已足以破坏无损重建。两个来源分别由子节点返回触发时，运行时只遍历各自出口的边集，不能仅凭跨源交错改变就断言运行差异。要证明执行也变了，须另给出同源相对次序改变、入口同时锁存时的扫描差异或其他实际可达轨迹。外层程序只看到“演示就绪”这类业务接口，不能自行挑选物理边序。

保形编写时也可把正常箭头留在原来的位置。前六条用一个列表，后两条仍分开写。下面空行处保留所有未列条目，`locateCheckpoint` 的完整契约还包括其他位置的三个目的。

```nmf
fadeIn -> [
    rotationReady.visible, lookUpReady.visible, movementReady.visible,
    lifeReady.visible, stoneReady.visible, woodReady.visible,
];

fadeIn -> bonusReady.visible;
locateCheckpoint -> checkpointReady.located;
fadeIn -> checkpointReady.visible;

activation fadeIn: rotationReady.visible < lookUpReady.visible < movementReady.visible
    < lifeReady.visible < stoneReady.visible < woodReady.visible
    < bonusReady.visible < checkpointReady.visible;
activation locateCheckpoint: showDownArrow < fadeIn < checkpointReady.located < physicOnOff;
```

按原位展开得到相同的八个位置和同源顺序。把八项移到一处只可用作阅读版，必须重新验证全图。双源同时锁存时还要比入口扫描。该规则同样适用于任意数量的来源。

### 四条延迟连接

[原始片段](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L4427)中有一条普通启动边穿插其间。下面新写法保留原图名和交错位置，便于逐边核对。

```nmf
link startLesson = instructions.shown -> runLesson.demonstrate { current_delay: 1, initial_delay: 1, loops: true };
flow start -> init;
link startWaiting = instructions.hidden -> waitForGoal.listen { current_delay: 1, initial_delay: 1, loops: true };
link advanceLesson = waitForGoal.reached -> instructions.nextText { current_delay: 1, initial_delay: 1, loops: true };
link dismissInstructions = runLesson.finished -> instructions.fadeout { current_delay: 1, initial_delay: 1, loops: true };
```

```nmf
instructions.shown -> runLesson.demonstrate delay visits(1) loops;
start -> init;
instructions.hidden -> waitForGoal.listen delay visits(1) loops;
waitForGoal.reached -> instructions.nextText delay visits(1) loops;
runLesson.finished -> instructions.fadeout delay visits(1) loops;
```

此处能从意图得到初始延迟，不能从意图恢复边名、原生 ID 和保存时的挂起状态。必须另外验证归属、目标锁存、当前计数、反馈标记、复位与再触发。若原件两条平行边同端点但当前分别剩 1 和 2，重置都为 3，合成一条 `delay visits(3)` 会丢失至少一次到达。保留两个独立身份。

## 5　编译、反编译与无损边界

**精确结构只归编译器。** `link` 在旧文档和底层拓扑记录中指物理关系，不是高层图语句。数据来源、发布和端口共享分别按[组件依赖](data-dependencies.md)核验。不能把已有数据关系还原为裸箭头，也不能在处理器中补赋值模拟它。既有显式物理连接在编译器管理的精确层一边一条，保存 owner、独立身份、端点及槽、位置、原始边序、`current_delay`、`initial_delay`、`loops`、平行关系、布局、重放选择器及实际保存的运行状态。立即派发的分组与交错也保留在该层，不能冒充两个延迟字段。无序列化依据的运行状态不得编造。

原生导入沿用[真实源归一与闭合](../../../src/language/connections.c#L487)、[闭合脚本](../../../src/language/connections.c#L907)和[外层冲突传播](../../../src/language/pulse_effects.inc#L267)检查。不能把无绑定结构脚本的特权泄漏给含处理器的新程序。这里仅继承真实端口、组完整性和脚本闭合等前提。

**延迟判别。** 导入、修改、反推和重放都以 [initial_delay 非零](../../../../libnmo/src/engine/kernel/graph/schedule.c#L326)划分延迟路径，替代[旧检查的双正判断](../../../src/language/connections.c#L495)。`current_delay` 参与实际计时和相遇分析，不决定组成员。例如停采边当前 0、初始 1 仍独立于 input 的两项立即请求。当前 1、初始 0 必须按立即边参加完整性检查。负初值仍是原生延迟协议，不能提升成普通正次数。

1. **正向编译。** 一次解析和静态检查产生唯一的事件资格、顺序、控制路径、读点、失败、激活和资源效果。行为后端按此降级。直接使用 Test、Op、Identity 或其他节点只是候选优化，必须对同一模型逐路径核验。优化失败就使用满足契约的通用路径。目标两者都做不到时报告具体能力缺口。禁止靠文件来源、处理器名字、默认目标或隐藏记录改变 `on` 的行为。
2. **反向提升。** 从原生记录恢复实际端口、所有读者、写者与别名，划出包含交错边、反馈和未完成工作的最小可独立核验区域。先试正常源码，再试显式节点和简单连接。每步同时通过新语义静态检查与原件的轨迹比较。不能只验证新旧图输出相同，也不能把原生派发内部的例外带给源级扇出。
3. **无法提升。** 编译器将原有结构连同精确执行边界保存为具名组件实现，业务层只引用已声明的组件、端口、资源和效果。不得新造物理子图或虚构完成出口。跨边界仍有不可分的交错、存储或监听时扩大保留范围，必要时保留原图。无法给出可靠的独立接口时明确标为未提升。没有一段被编译成另一套语义的占位 `on`。
4. **自包含制品。** 编译器生成并管理的包内保存必要的精确组件、原生身份、槽与物理边序、两项延迟及剩余状态、布局、版本和依赖摘要。组件实现作为显式装配依赖可清点。该包脱离原件和外部侧车后应能独立重建。纯文本验收另做一次，移除所有生成材料后仅凭可读源码仍能首编一致才计入。需要保留组件的文档不得计入纯源码无损通过数。
5. **编辑与失效。** 记录绑定源级语义、实例、目录、宿主与目标版本。改名和排版只重建来源对应。改变类型、目的、权限、顺序、效果、时间或布局时沿依赖闭包重新验证。失效记录不得覆盖新意图。可按新语义重编的编辑应明确提示无损承诺变化。精确组件缺失、过期或引用不匹配时定位到依赖和受影响区域，禁止假报原样恢复。

### 路径编辑与独立重建

图语句只建路径。覆盖编辑中的 `ref` 只选择已有实体。[原有边选择器](../../../tests/engine_test.c#L2318)改用类型名 `edge`，保留精确断言和既有的替换、删除操作。`edge` 仅在编辑引用的类型和选择器头作上下文词。保存体跨根的 [anchor](../modules/README.md#L269) 仍是精确端点断言，不能在正常图获取跨层权限。

```nmf
ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 5, current_delay: -2);
```

编辑层在原 `edge` 选择器的端点后允许任意顺序、不可重复的 `file_id`、`initial_delay`、`current_delay` 具名断言。限定原件版本、拥有图、两端及方向，编号按文档对象身份核验。两项延迟均按原生有符号字段断言，绝不换算成 `visits`。优先使用已验证的持久对应，提供的端点和断言仍须全部满足。无对应时只接受唯一候选，平行同值边需补文件身份或显式重新绑定。改名不据拼写重配，插入不据第几条猜旧边。多解、跨 owner、旧对象已删除或断言过期都在修改前拒绝。

**精确层也能从空白建立。** 对每条新路径先生成稳定的文档内身份和默认记录。立即边双值为 0，`visits(n)` 的双值初始为 n，均未挂起。精确编辑器可在自包含制品上按独立身份建立或修改已声明路径的保存状态。其输入为制品版本、源路径对应、真实边身份、预期旧记录和新记录。记录包含所属图、两端真实槽身份、同图位置、双延迟、反馈、布线、持久引用及该版本确有的挂起状态。若目标格式不保存等待表，不从非零数值捏造它。原生执行按实际 `initial_delay` 决定是否走延迟协议，进入时当前值为零才装入初值，图末剩余值大于 1 才递减，否则本次到达并清零。无高层对应的精确结构只在声明过接口的精确组件内编辑，重新核验其行为，不容旧记录覆盖正常源码。

- **改一条。** 例如 fast 与 slow 分别保存为 (当前 1，初始 2)、(3，4)。将 fast 的源码周期改成 6，明确保存当前 2。两条文件身份、顺序和 slow 状态保持。修改默认策略是从新周期重建该路径的未挂起状态，已挂起时要求显式选择经核验的保留或复位，禁止自动清空。更改来源、周期、反馈或调度必须同步更新源契约或撤销提升并显式转为精确组件。不能用包内记录让同一作者图出现另一套默认执行。
- **事务与回放。** 校验基图、组件、目录版本、旧值与身份映射，先在候选图执行变更，再验权限、所有读写、调度、引用和布局，全部成功才提交。补丁包含新增实体及所需依赖、前后记录和逆向对应，不能靠再次读取源码。替换带延迟原边时保留倒计时归属和一次交付，删除区域恢复原边、原序和走线。对照[平行边独立更新与回放](../../../tests/file_regions.cmake#L1323)及[删除恢复](../../../tests/file_regions.cmake#L372)。对已编辑图重复套旧补丁必须检出前置条件不符，不能再建副本。
- **反向核验。** 先恢复真实边及数据路径，按源分别验证普通反排或激活契约，禁止从与普通结构相同的字节猜出唯一作者意图。若多种拼写等价，优先通过静态检查且无需额外契约者。只有纯文本能同时重建观察和文件事实时才去掉精确组件。相同源码可能对应多种剩余状态或布局，逐字节承诺只能绑定完整的重建输入。

### 实施前的验收判据

| 对照 | 必须发现的差异 |
|---|---|
| `A -> B;` 与 `on A { emit C; }` 共用一次入口激活，两个目的独立 | 无 Stop 时直连请求和处理器发射各一次。加入 Stop 后，若所属图仍访问则直连仍传播，处理器零次。不能因[入口清位](../../../../libnmo/src/engine/kernel/graph/schedule.c#L248)漏掉订阅或把新目的当作旧来源 |
| 匿名、加名、改名、删未引用名，改变文件排版 | 规范序、事件资格、发射、读写、故障与原生优化资格不变。删掉被引用名、引用匿名项或把名字当端口时报错 |
| 同步参考执行、通用降级、原生优化 | 同输入逐次比较条件读取、短路、传播、部分失败、状态代次、消息、完成与未完成工作。测试中插入兄弟激活、重入与发布失败 |
| Menu 正常关、奖励、返回、按住按键进页、同访两次提交 | 检出多读或少读、错误初始采样、丢失点击或错误合并、双出口反序以及缺行时误发加载 |
| Gameplay 木球、连续跳过、同帧重入、超时与退出 | 检出误用 False、跨图写权限扩大、发布前发 skip、屏障提前、失去通知以及延迟归属改变 |
| 旧文件、反编译、独立首编、重新装载、补丁回放 | 分开核验行为与字节。比较出口和边序、重复激活、待处理倒计时、复位重发、图输出同访到达、布局和引用。破坏一项证据必须使对应无损承诺失效 |

以上是设计和反例，未运行新语法。详细的作者界面见[三份手写示例](README.md)。
