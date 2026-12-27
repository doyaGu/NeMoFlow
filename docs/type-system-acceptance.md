# 类型系统的 20 项验收核对

0.5 · S0 已冻结 · 对照 [静态语义 0.5 §15.7](NemoFlow-Type-System-and-Static-Semantics.md#157-验收矩阵) · 代码和测试参照 `627ac2666fd0566461e7828c30ba9d56f507d22e`。

本版固定 20 个主编号，§4–5 的补充检查点计入对应主项，全部满足方可通过。已逐项核对设计、源码或测试依据，没有运行回归或进行机械证明。**核对到用例只说明已有可复用材料。** 表中最后一列是验收时还需给出的证据，不能据此断言当前实现必然失败。每项只有在目标和输入域明确、正例成立、所有指定反例被检出且证据可重放时才算通过。

[本版逐项核对结论](#5-05-逐项核对结论)列出每个主项的实现依据、待补验证和跨入口判据。0.5 使用现行 R1 及 §3.13.7–15 作为语言依据，另将 Core 规则和 D7 扩展标出。

0.4 时的文档复核覆盖 D7 绑定与区间、锚定源码、数值和证据格式。已独立核算 D2 的舍入向量、D6 的单对记录和 D7.4 的循环包络。循环核算用起点、终点各 −12 至 12，步长取 ±1 至 ±6，分别遍历开、闭终点，共 15,000 组。只检查区间是否覆盖每个实际索引和空循环判定，未据此判定编译器通过 RF-01。

## 1. 类型、存储与图

| ID 与决议 | 核对到的依据 | 应保留的正例 | 仍须验证的反例和判据 |
|---|---|---|---|
| TY-01 · D1–D3、§10 | [类型目录与字节编码](../tests/build_test.c#L291)、[槽位错误](../tests/semantics_test.c#L89) | 规范类型经导入别名归一，组件、结构值与声明顺序及原始字节一致 | 同名异 GUID、同宽 int/bool、time 当 float 均拒绝。把合法构造器换成同布局异身份者，定位类型和使用点，禁止写出。另查 §4 的单位、双舍入、零符号和结构槽值 |
| TY-02 · D2、D6、D7 | [纯运算检查](../tests/core_test.c#L625)、[按值调用](../tests/scenarios/source-operations.nmf)、[当前候选收窄](../src/behavior/check.c#L560) | 同输入不同结果由上下文唯一选择，后续实参也能确定早先调用 | 去掉结果证据须报歧义。核对 D2 的 `Pick(F(),1)`、`Pick(1,F())` 在现行与第一阶段的接受差异。新增联合无解、交换候选和改变目标能力。检查左右实参读取与失败前缀，原生交换标记不得改写源码执行顺序。原生查找、目录变更和 D7.5 绑定稳定性见 §4 |
| TY-03 · D1、D7 | [生成作用域](../tests/semantics_test.c#L33)、[积木参数](../tests/core_test.c#L455)、[封闭性](../tests/core_test.c#L1053) | 嵌套生成使用各自静态索引，入口与默认形参按定义环境绑定 | 用运行 reg 决定形状、跨库递归、生成变量遮蔽、空生成范围中的非法捕获均拒绝。另测仅类型属性捕获外层形参 |
| PL-01 · D4 | [局部捕获](../tests/scenarios/let-shapes.nmf)、[定时快照](../tests/scenarios/timer-captures.nmf) | 记录绑定值，覆盖来源，后续读取仍为旧值，捕获仅一次 | 以会复用缓冲的来源替代独立副本，应检出旧值变化。注入读取或复制失败，检查无绑定、无后续读且旧定时登记不变 |
| PL-02 · D3、D4 | [赋值](../src/behavior/check.c#L912)、[读域](../src/behavior/check.c#L2015)、[结构别名](../src/behavior/check.c#L2166)、[共享与重启](../tests/runtime_test.c#L688)、[输出发布](../tests/runtime_test.c#L732) | 核对四种 reg 默认值、单臂写与零次循环、赋值右值适配。处理器写 int/bool/time local，节点改同一参数后再读，重启保留 local 与 pout，reg 复位 | 写 pin、setting、let、const、节点写 reg 或行为专用输出，读写 expose 别名或 time 输出均拒绝。普通 int 复合赋值各读一次，update 禁复合。检出重复读取、错误通道、失败发布和重启清错槽 |
| PL-03 · D4 | [条件、重复写和除零](../tests/scenarios/update-order.nmf)、[重复目标](../tests/scenarios/update-repeats.nmf)、[托管发布](../tests/file_regions.cmake#L1134) | 交换值读旧版本，重复目标按最后有效写入次序提交 | 逐一变异为提前写回、读取未选分支、捕获失败部分提交、按别名拆分同一目标。比较读写顺序、发布次数和失败后存储，另辨提交阶段宿主违约。混合 reg、可写 local 和本图 pout 时逐次检查有序目的。同图 `pout -> local` 的组内旧值和提交后可见性与 EF-02 联验。除零失败保留组前 `Amount += 1`，组内零写入 |
| GR-01 · D1、D3 | [图端点](../tests/core_test.c#L532)、[事件脉冲](../tests/core_test.c#L988)、[内部中继](../tests/scenarios/internal-pulses.nmf) | 本图输入到子输入、子输出到本图输出及内部脉冲，按同图边界确定极性 | 跨非法层级、方向反转、数据冒充脉冲、遗漏必要出口均拒绝。重载后核对同端点不同具名边各自延迟 |
| GR-02 · D3 | [数据来源往返](../tests/file_data_links.cmake#L130)、[保存图可见性](../tests/file_multiple_roots.cmake#L941)、[共享环与传播环](../tests/semantics_test.c#L108)、[目标槽](../tests/file_targets.cmake) | 独立读回直接来源、共享链的每一跳、按序发布列表，核验 target 同类、派生到基类、空引用和无源输入均可建图 | 将 shared 展平、互换读与发布、构造共享环、求值环、传播环和第二来源。检出类型虽等宽但 GUID 不同或 target 需要隐式窄化的边。另在使用点检查动态类错误、空值和代次变化 |
| GR-03 · D1、D4 | [槽位覆盖](../tests/core_test.c#L1024)、[实例往返](../tests/file_instances.cmake)、[显式来源冲突](../tests/semantics_test.c#L99) | 分开对照省略体、精确体、with。声明默认值遇合法线消失，未覆盖槽保持原样 | 缺槽自动补齐、重排 local/setting、按名和索引重复覆盖、保留输入默认来源并接线均应检出。核对保存后的真实槽表 |
| GR-04 · D1、D3、D4 | [双向槽位暴露及回放](../tests/file_regions.cmake#L1065)、[方向及重复](../tests/semantics_test.c#L103) | 逐层暴露 pin、pout，检查父列表元素等于子参数身份，owner、别名和来源一致 | 将别名换成新建同值参数、shared 或反向端口，独立检查必须失败。回放、重载、删除后重查引用与外围列表 |

## 2. 效果、时间、寿命与精化

| ID 与决议 | 核对到的依据 | 应保留的正例 | 仍须验证的反例和判据 |
|---|---|---|---|
| EF-01 · D2、D6 | [纯运算正文](../tests/core_test.c#L625)、[惰性读取计数](../tests/engine_test.c#L181)、[短路](../tests/scenarios/short-circuit.nmf) | 已知纯签名按规定读取，主动拉取与稳定副本可区分 | 构造两次 Random 拉取并合并为一次、漏记 Structure copier 引发的发布、把未知调用标为纯。单独核验实际效果包含于上界及逐次轨迹等于参考轨迹。即使效果集合相同也要对照调用次数、顺序、值和失败前缀，缺契约拒绝相应优化 |
| EF-02 · D3、D5 | [冲突和别名](../tests/core_test.c#L690)、[数组与实体别名](../tests/core_test.c#L805)、[冲突索引](../src/behavior/conflicts.c) | 独立实例私有资源互不冲突，同一资源有有效偏序时可串行 | 不同名字指同对象、跨实例共享同一管理器、未知别名跨写均按可能重叠处理。移除 order 只留 priority 应失去排序证明。另测 `pout -> local` 的 update 与同批读、已锁存的子节点输出和普通处理器冲突，见 §4 |
| TM-01 · D5 | [偏序检查](../tests/core_test.c#L838)、[消息冻结](../tests/core_test.c#L1102)、[边沿批次](../tests/scenarios/edge-batch-transition.nmf) | 同阶段按偏序计划过滤，传递经过未就绪项仍成立。边沿采样先于所有普通动作 | 拒绝环、反向阶段边、跨批排序证明。变异为写后采样、无显式边时改变消息到达顺序或重入后继承旧激活，轨迹须有差异。多文件展开、采样失败与同帧重入见 §4 |
| TM-02 · D5 | [回调重登记](../tests/scenarios/timer-slots-restart.nmf)、[同帧门控](../tests/scenarios/timer-phase-state.scn#L3)、[墙钟精度](../tests/scenarios/wall-timer-resolution.nmf) | 普通事件迁移的 enter 登记零时长可同批触发，回调迁移的 enter 登记要等下一活动帧，覆盖暂停恢复和同帧二次访问 | 同帧放行新票、旧票清除重登记、取消后投递、墙钟倒退、截止时间回绕均检出。还需票据近上限复用、超域或离格登记失败保旧票，区分超大 dt 的饱和与无效 dt 的故障 |
| LT-01 · D4、D6 | [实体丢失](../tests/scenarios/entity-position.scn)、[作用域与寿命](NemoFlow-Type-System-and-Static-Semantics.md#92-弱身份有效引用与使用前提) | 有效目标可解引用，丢失对象遵守失败协议，不影响已独立捕获的数值 | 同 CK_ID、同名同类重建对象，跨未知调用或跨定时回调后重用旧存活事实。须重验代次，拒绝向替身写入。既有对象消失场景未证明此项 |
| RF-01 · D2、D4、D7 | [正负步长和边界](../tests/scenarios/for-loops.nmf)、[区间分析](../src/behavior/bounds.c) | 有界整数循环按一次采样的上下界执行，最后一项在 int32 边界也不多做一次加法。`for-loops` 中 `unit ? 1 : 2` 合流范围是 [1,2]，可证明正步长。D7 另测 PercentCount 接受 100，拒绝 101 和未知范围，路径与适配见 §4 | 零步长、溢出、浮点舍入误证整数范围、数组改变后沿用旧长度。核对边界算术、失效点、拒绝或原有动态错误后继，超预算单列 |

## 3. 目标、编辑与证明

| ID 与决议 | 核对到的依据 | 应保留的正例 | 仍须验证的反例和判据 |
|---|---|---|---|
| CP-01 · D5、D6 | [原生函数合同](../tests/build_test.c#L780)、[宿主版本变异](../tests/runtime_test.c#L621)、[目标规则](NemoFlow-Type-System-and-Static-Semantics.md#c7-d6--证据信任与失效) | 固定目录、版本及前提，逐依赖验证后才允许选用对应实现 | 删除证据文件、删边后重算全套摘要、改变版本或注册表、撤销对核验器的信任、将单目标实测复制给另一目标，均须阻止发布并报告失效链。按 D5 区分 262144 和 262145 ms、两种离格输入及缺少动态守卫证据。另查 §4 的编码、策略和产物绑定 |
| ED-01 · D1、D6、§10 | [延迟边匹配](../tests/file_regions.cmake#L608)、[外围核验](../tests/managed_verification_test.c#L56)、[区域引用](../tests/region_link_references_test.c) | 锚定改名保持身份，写入只改授权的 Local 值。区域改动限定于拥有的记录与授权边，补丁重放一致，删除区域恢复原边和走线。另按 §4 验证对象、文档和管理器的批编辑与删除 | 越权使用 ref、改变未选区域、删掉预期旧边伪装为已应用。另删外围核验义务后重算摘要。独立重建依赖须检测冲突且保持原件、账本及外围快照不变 |
| ED-02 · D1、D3、D6、§10 | [不透明字段往返](../tests/file_document_model.cmake#L1418)、[插件布局拒绝](../tests/file_document_model.cmake#L1545) | 原样保留允许的不透明记录，首次重建比对字节、身份及引用。另查 §4 中共享对象、插件和版本差异 | 从可保留推导任意复制、创建或执行，或用高级规则重写未知图，均拒绝。另验证未知布局不能静默重映射潜在引用 |
| FV-01 · D2、D4–D6 | [轨迹比对入口](../tests/scenario_test.c#L270)、[先前写入保留](../tests/scenarios/fault-keeps-earlier-writes.nmf)、[证明目标](NemoFlow-Type-System-and-Static-Semantics.md#14-形式化正确性与可信边界) | 以同步 int/bool 子集建立小步语义和可重验的保持、进展、捕获、效果、失败及目标模拟证明，再独立比对解释器和重载产物轨迹 | 漏报 Fault 或已处理的 ResultError 须违反 FailureSoundness。另由轨迹核验检出颠倒实参、吞掉故障、提前发布和伪造等待。现有轨迹不能替代机器证明，本项未取得完整证明证据 |

## 4. S0 补充判据

下表中的链接是核对起点。每行分别给出正向断言和应检出的变异，尚未实现的规则按其目标修订验收。

| 主项与依据 | 须成立 | 必须拒绝或检出 |
|---|---|---|
| TY-01 · [静态整数](../src/language/static.c#L350)、[向量分量](../src/language/expression.c#L169) | 分别对照基线和 D2 新修订。后者在明确 float 位置均接收 `3000000000` 和 uint64 最大量值，`16777217` 舍入为 `16777216`，`-0` 和 `-0.0` 得 `00000000` 和 `80000000` | 量值超 uint64、正 `2147483648` 作 int、运行 int 自动转 float、旧成功样本改位未报迁移 |
| TY-01 · [向量转 float](../src/language/expression.c#L169)、[锚定改值](../adapters/libnmo/export.c#L2724) | 基线[解析器](../src/language/parser.c#L316)先拒绝以下大整数，另用加 `.0` 的实数考察中转。Core D2 直接舍入 `9223373686122217471`（`0x8000017FFFFFFFFF`）得 `5f000001`，中点 `9223373686122217472` 得 `5f000002`。对照 `9223373686112255999`（`0x8000017FFF67FFFF`）两路均得 `5f000001`。结构值、分量和编辑比较须同位 | 先转 binary64 再转 binary32 导致首例误得 `5f000002`。把本应改变一位的编辑当成相同，或将相同值当改动 |
| TY-01、ED-02 · [成员表](../src/model/member_text.c#L27)、[文件用例](../tests/file_cli.cmake#L473)、[管理器](../adapters/libnmo/raw_topology.c#L926) | 单个字符串内组合 flags，查重名首项、重复位、零值和不可逆时的整数回退。`key("Esc")`、枚举与键码重载后值及 GUID 一致。消息和属性在重名时保留索引 | 空段、未知成员、未知键、错用管理器、把两个字符串间的单竖线当运算符、把 `\|\|` 改为按位或。将对象字段裸词枚举与参数成员混用 |
| TY-01、ED-01 · [字段类型](../src/documents/objects.c#L96)、[视角编辑](../tests/file_document_model.cmake#L161) | `fov: 75` 与 `75deg` 均为 75 度，编辑后重载仍以度读回，原生角度参数按弧度合同核对 | 0、180、非有限值、给其他字段加 `deg`、把枚举 `default` 换成字符串、把角度参数当同单位字段 |
| TY-02 · [查找顺序](../src/language/operation.c#L371)、[交换入口](../src/language/operation.c#L408) | 原序多个父链候选取深度优先首项，双输入原序无解才交换。新注册精确命中后重查 | 取末项、先交换、缺位交换、目录扩充后沿用旧 OpBinding、用查询失败授权交换 |
| TY-02、RF-01 · [D7.5 绑定与证明](NemoFlow-Type-System-and-Static-Semantics.md#d75-调用与分支的适配) | 对 `Split(50)`、`Split(101)` 和 `Split(x)`，无期望均歧义。给 `bool` 期望后固定第一个重载，已证区间通过，未知和 101 报范围错误。`int` 期望只选第二个。嵌套调用同验 | 用数值、常量折叠、死臂、路径条件或证明失败剪枝、改选或重试。把两条形参改成不同精化、结果仍异型后，不能因区间包含关系选择重载 |
| PL-02、PL-03 · [只读位置](NemoFlow-Type-System-and-Static-Semantics.md#43-双向类型检查bidirectional-typing) | `p: PercentCount` 写 `n: int` 时，`n = p;`、`update { n = p; }` 和先绑定 `t: int` 的结果一致。核对 RHS 消去一次、原槽类型、写入次数及顺序 | 把派生引用的可写槽当作基类槽，改动目的类型，或把同一规则套在 `link`、泛型等式、原生槽和捕获后的存储协议上 |
| GR-02、ED-01 · [端点别名](../tests/syntax_test.c#L843)、[外层 Local](../tests/file_multiple_roots.cmake#L941)、[原生输入](../tests/syntax_test.c#L893) | 自有和祖先 Local 归原 owner。脚本运算的读、写各核对真实端点。先按最短可见路径核对 `Ready.Total`、`Other.Mark`、`Inner.Delay` 及[跨脚本编辑](../tests/file_multiple_roots.cmake#L1004)的 `Elsewhere.Shared`。无路径时再核对保存参数 ID，无标注和同 GUID 异名可通过。`with` 按投影绑定原 Local | 中间节点同名仍裸读、兄弟图当祖先、换 GUID、重复别名、子图声明 `saved_ref`、跨域捕获、跨层、双读或有写入仍折叠，更换名字与序号、重排或伪造输入 ID |
| PL-03、EF-02 · [发布方向](../src/language/connections.c#L479)、[行为连线](../src/behavior/check.c#L2249)、[资源索引](../src/behavior/conflicts.c#L61) | `link X -> L;` 从本图 pout 发布到 local。A 的 update 同时读 L 并写 X，读到旧值。另一个普通处理器 B 读 L，显式规定 A 先于 B 时，B 读到新值。顺序相反时 B 读到旧值。捕获失败零发布 | 去掉 order 且 A、B 可同批时须拒绝，换成普通赋值同样检查。仅记录 X、合并 L 的读取、把失败值发布到 L 都须检出 |
| EF-02、TM-01 · [子节点输出](../tests/scenarios/beside-structure.nmf#L7)、[拓扑平局](../src/behavior/schedule.c#L178) | 同实例内按展开序打破并列。保持语义不变地移动导入、增删注释、格式化、多次展开同一模板，计划与轨迹一致。子实例单独排程 | 依文件偏移裁决，或对已锁存的 `relay.out[0]` 处理器与同批有冲突的读写免检。用同域可共现端点构造冲突，不能拿不同实例拼成一张偏序图 |
| TM-01 · [边沿协议](NemoFlow-Type-System-and-Static-Semantics.md#c6-d5--普通派发偏序与时钟) | 第一次访问注入采样失败，同激活同帧再访读次数不增加，下一合格帧对照上次成功基线。同帧状态退出重入仅为新激活建基线 | 失败覆盖旧值、同帧重试、重入沿用旧样本或产生虚假边沿 |
| TY-03、RF-01 · [D7 第二阶段文法](NemoFlow-Type-System-and-Static-Semantics.md#d72-第二阶段文法) | `for i in 0..make step 1`、`if match(x) { ... }` 保持原 AST。嵌套限定类型、构造后缀与尾逗号打印重读一致。`for` 三处均测括号匹配式。`let v: Maybe<Maybe<int>>=x;` 和带注释变体核对原记号、子跨度及重读，比较 `x>=0` 不拆分。物理分词变化后重建侧车，核对后续插入位置 | 未加括号的范围头匹配、改变插入坐标仍复用失效映射、试读回退吞注释、诊断错位、构造缺分隔符、声明带属性、同臂重复名或遮蔽、重名构造子、递归、漏臂、多读判别值、执行未选臂 |
| RF-01 · [精化判定](NemoFlow-Type-System-and-Static-Semantics.md#d74-具名精化引入的决定过程) | 验证 Clamp 两层条件、只读非泛型实参与返回、显式泛型和结果期望、两种分支表达式的有无期望结果。全区间只能单向消去，重新引入须证明 | 同界异名直接互换、重复拉取沿用旧事实、`Register<PercentCount>` 或推导绕过、擦除后重复签名、按可选 SMT 能力改变接受结果 |
| RF-01 · [索引包络](../src/behavior/bounds.c#L151)、[迭代上限](../src/behavior/model.h#L387) | `0..=100 step 2` 与反向 `100..=0 step -2` 均为 51 次，索引在 `[0,100]`。`0..101 step 2` 和 `100..-1 step -2` 同验。空循环体入口不可达，仍检查名义类型 | `0..=100` 范围合法但超过 64 次。`0..=102 step 2` 成本可接受但索引越界。重读边界、跨回边累加事实、零步长或错误传播体内条件 |
| RF-01、FV-01 · [正常后继](NemoFlow-Type-System-and-Static-Semantics.md#d74-具名精化引入的决定过程) | `x: PercentCount` 时 `x < 0 \|\| y == 50` 的真边仅剩 `y=50`。`x: int` 则无此证明。必求值的动态零除保留故障且无正常后继。覆盖 `let`、赋值和首实参，后续语句仍检查名字 | 在不可达真边只清空 `x` 而保留 `y`，将无正常值当成成功，或跳过不可达臂的重载歧义检查 |
| TY-02、RF-01 · [重标记](NemoFlow-Type-System-and-Static-Semantics.md#d73-名义身份与使用边界) | `Small` 经 `+s` 保界后可证 `PercentCount`。`Id(flag ? p : 101)`、无期望且同形的 `match` 均推得 `int`。显式 `Choose::<int>(flag,p,x)` 可消去 `p` | 直接将 `Small` 交给 `PercentCount`，由普通 `int` 返回声明偷用内联界，或把独立实参 `Choose(flag,p,x)` 合并推得 `int`。`Choose(true,p,101)` 须报范围错误 |
| TY-02 · [能力表](static-generics.md#31-两类要求) | `p,q: PercentCount` 时 `p > q` 与 `Larger::<int>(p,q)` 按整数比较，捕获协议另验 | 接受 `Larger::<PercentCount>(p,q)`、从单次加法结果未越界推导通用 `Addable`、为 `variant` 自动合成比较能力 |
| CP-01 · [清单](../src/files/artifact.c#L372)、[档案](NemoFlow-Type-System-and-Static-Semantics.md#c7-d6--证据信任与失效) | 两个独立编码器逐字节核对 D6 标签、极值、正负零和无符号排序。`LiveAt` 分别用静态合同、代次 guard 独立核验 | 非法标签、`+1`、`-0`、`01` 整数文本、NaN、无穷、乱序集合、重复键、伪造策略、删依赖重哈希、跨代复用、结构摘要冒充能力档案 |
| CP-01 · [编码边界](NemoFlow-Type-System-and-Static-Semantics.md#c7-d6--证据信任与失效) | 单对记录 `{"a":true}` 与 D6 的 21 字节向量一致。`aa` 排在 `b` 前。根为第 1 层，深度 64 及 16 MiB 总长分别在编码层可接受 | 模式号写成文本、摘要写成十六进制字符串、依赖列表换集合、缺少规则字段表、省略键的 `03`、按长度排序键、深度 65 或多 1 字节、伪造 uint64 最大计数后按声明量直接分配、余留输入 |
| ED-01、ED-02 · [折叠输入](../tests/file_multiple_roots.cmake#L896)、[原始编辑](../tests/file_nested_raw.cmake#L242)、[侧车](../src/files/raw_source.c#L771) | 跨脚本 `local`、`with` 和原始 Integer/Boolean 同批改值。默认侧车和 `--inline-raw` 都改键名及扫描码，包含 token 数变化。核验等位改写零差分及真实写集、owner、前像、重载和其余断言 | 错位重组、相同 ID 重复写、越界、非布尔、缺单位、非有限、改动断言状态、冒用管理器、分量个数错误、改动运算 GUID 或 setting。原始 float 等非公开入口单列基线结果，Core 须拒绝。失败后既有输出不变 |
| TY-01、ED-01 · [等位比较](../adapters/libnmo/export.c#L2862)、[写入验证](../adapters/libnmo/export.c#L2733) | 先查字面量合法性。合法 `0.0` 改 `-0.0` 应改变符号位，等位拼写不产生编辑 | 可改 float 的旧值分别为 `0.0` 和 `1.0`，都改为 `1e-50`。区分基线可能提前判等和 Core 一律拒绝下溢 |
| ED-01 · [批字段](../tests/file_document_model.cmake#L1196)、[管理器](../tests/file_document_model.cmake#L1412) | 互换独立写次序，按最终值核验近远裁剪面。切换单个互斥表示，保留另一场景的成员状态。只改指定管理器整块 | 按名和 ID 指同一位置、父子路径、越界、互斥组逐对同写、摘要错误、管理器重复或与文档表重叠。失败时原件及旧输出不变 |
| ED-01、ED-02 · [删除与引用](../tests/file_document_model.cmake#L1505)、[管理器替换](../tests/file_document_model.cmake#L268) | 先重定向再删除，调换补丁次序仍一致。允许仅被删集合内部互引。v8/v9 重建表索引，保留幸存顺序、ID 和原始整数 | 删除仍被引用者、重复删除、同对象写删、按名删除、隐藏引用不可判定、把共享引用复制成两个对象 |
| ED-02 · [参数列](../tests/file_document_model.cmake#L223)、[场景初始状态](../tests/file_document_model.cmake#L232)、[重定位](../tests/file_document_model.cmake#L1545)、[版本拒绝](../tests/file_document_model.cmake#L1595)、[段布局](../src/documents/private_fields.inc#L67) | 参数列共享同 GUID 对象，`&symbol` 前向引用可解析，顶层 behavior 别名与宿主绑定一致。多段变长字符串和嵌套块更新后三表定位正确，独立首编字节一致 | 列 GUID 错、符号与编辑选择器混用、段首错序、重复标记、错格式、字段遗漏、混写 chunk、重定位越界或指向段头、误改未选成员 |
| FV-01 · [可靠性证明目标](NemoFlow-Type-System-and-Static-Semantics.md#143-效果与失败可靠性) | 追踪正常与失败前缀、处理掉的 Err 以及空失败集情形。绑定只在正常边加入词法环境，分支退出投影局部事实 | 伪造 `F = ∅`、遗漏失败前已经发生的效果、把失效的范围用于后续实参、隐式下转、把只读适配用于目的槽或在同步动作内伪造 `LegitimateWait` |

## 5. 0.5 逐项核对结论

下表逐项说明与上一版的差量和还缺哪一层证据。第 1–3 节的正反例和第 4 节补充向量继续有效。**已核对**指能定位规则和判据。**待验**须另外取得执行、目标或证明证据。每行末栏均为待验，未把目录中的测试文件当作已通过的结果。

| 主项 | 现行语法或实现证据 | 待验及预期差异 |
|---|---|---|
| TY-01 | [单位编辑](../tests/file_cli.cmake#L558)、[换算](../src/model/angle.c#L5)覆盖参数度数与弧度的往返，fov 单独按度 | 裸 0、rad、混单位 Euler、`1e-50deg`、`1e-50ms` 和错误结构成员须拒绝。核对 0deg、0ms、旧目录系数和角度负零。D2 单次舍入另验 |
| TY-02 | [Op 解析](../src/language/parser.c#L2347)、[原生差异](../tests/file_pulse_links.cmake#L2194)与源码候选分开 | 交叉替换 Op 名、源码类型实参和原生签名。首匹配、缺位交换、闭合目录和 D7 单调性分别验，警告不能触发改选 |
| TY-03 | [文件展开](../tests/file_nested_raw.cmake#L362)与 [积木参数](../tests/core_test.c#L455)分阶段 | 缺参、重复、递归包含、模板内再展开应在文件层失败。替换后重名、静态遮蔽在绑定层失败。改变相邻模板须使依赖失效 |
| PL-01 | [输出名等价](../tests/file_pulse_links.cmake#L2086)与普通 let、定时捕获分域 | 同一节点再次计算后，输出名读新值，旧快照不变。拒绝后继读取[已离域的 let](../tests/corpus/reject-then-reads-let.nmf) |
| PL-02 | [宿主局部参数](../tests/runtime_test.c#L688)和[节点读寄存器](../tests/file_pulse_links.cmake#L2290)使用相同存储身份 | 按[共享场景](../tests/scenarios/shared-local.nmf)覆盖三种 local、重启和再次进入。[发布回调](../include/nmf/runtime.h#L77)返回 void。用不保存写入的假宿主在下一次读取时检出合同违约，另验 RHS 失败零回调。外围 reg 须走 pin。不可把外层 local 的端点可见性当成处理器捕获 |
| PL-03 | [组内重复写](../tests/scenarios/update-repeats.nmf)按直接目标取最后有效写入 | 若 X 发布到 L，分别执行 `update { L = 2; X = 1; }` 与逆序，期望 L 为 1 和 2。另把 X 的 RHS 改为 `1 / divisor`，把运行期 int 输入 divisor 置零，捕获失败两者均保旧值且不发布。按直接目标去重后再展开发布 |
| GR-01 | [转发](../tests/corpus/accept-then-forwarding.nmf)、[后继和闭环](../tests/file_pulse_links.cmake#L2133) | 逐对清点 any 的来源和目的。内部 pulse 可 link，不能直接用作 flow 的裸端点。双出口 Test 不写后继出口时普通图取 0，绑定文档拒绝，显式 `then out[0]` 两路对照。Core 均要求明确。拒绝无名 on、all 转发、flow@1 伪造和无回路标记。分别核对延迟环、同帧警告和未标拒绝，接回外围再验 |
| GR-02 | [跨图数据](../tests/file_setting_slots.cmake#L1)、[多个发布者](../src/language/connections.c#L490) | 混合直连、共享和发布，交换两个发布者实际启动次序，Local 应随最后写者变化。拒绝第二输入来源，远端路径不得用于脉冲 |
| GR-03 | [条件槽与删槽](../tests/file_setting_slots.cmake#L108)、[追加检查](../src/language/elaborate.c#L1667)、[原生改型](../tests/corpus/accept-behavior-beside-retyped-node.nmf) | 核对启停设置、末尾脉冲删减、raw_name 重名保存与 add 顺序。普通图手写 add setting 无增长标志，派生设置另验。拒绝漏 add、固定通道追加、已有槽追加、add 下标、用户积木增删、without 与状态属性同写 |
| GR-04 | [同图读取暴露端口](../tests/file_setting_slots.cmake#L121)与[区域回放](../tests/file_regions.cmake#L1065) | 加条件槽或改名后重新按身份比对。父列表与子参数共用身份，父处理器不能凭暴露获得变量 |
| EF-01 | [via 警告](../tests/file_pulse_links.cmake#L2222)和[惰性读取](../tests/engine_test.c#L181)覆盖不同执行域 | [原生调用线](../tests/file_pulse_links.cmake#L1852)与显式 operation 连线应同图，缺库、字面量实参和错误签名单测。比较 2²⁴ 边界、零除、负余数、溢出及未选支路读取。警告按源码位置去重。原生结果对照节点合同，受检结果对照解释器 |
| EF-02 | [直接冲突](../tests/corpus/reject-behavior-local-unordered.nmf)由[参数索引](../src/behavior/conflicts.c#L61)追踪 | 增删 order 比对处理器直接读写。当前索引未闭合间接发布和节点写集，按 Core 另查 §4，拒绝把优先级当证明 |
| TM-01 | [具名后继](../tests/corpus/accept-behavior-then.nmf)与[末句限制](../tests/corpus/reject-then-not-last.nmf)区分行为批次和节点唤醒 | 具名 emit 当批读旧值，节点运行后再访读新值。即使同优先级也拒绝同级读取 via 目的。多文件拓扑平局仍有 §4 所列差异 |
| TM-02 | [重登记](../tests/scenarios/timer-slots-restart.nmf)和[同帧回调](../tests/scenarios/timer-phase-state.scn#L3)继续适用 | 节点触发同帧再访时不重复推进时钟、放行回调中新票。区分时长字面量错误、目标离格、动态登记失败和旧票保留 |
| LT-01 | [位置调用](../tests/scenarios/entity-position.scn)、[脚本引用](../tests/file_script_refs.cmake#L28)分别涉及运行和保存身份 | 保存引用成功不证明跨回调存活。重定向后销毁原对象，再复用同一 ID，旧引用须失效 |
| RF-01 | [循环区间](../src/behavior/bounds.c#L151)仍是当前依据，D7 路径收窄是扩展 | 保留 §4 端点、空环境、单次采样和重载判据。不得从可变 Local 初值或 via 的受检对应式导出稳定范围 |
| CP-01 | [CI 宿主](../.github/workflows/ci.yml#L47)和[产物摘要](../src/files/artifact.c#L372)提供版本与产物入口 | 切换目录、设置回调、模板解析结果或宿主必须重算对应义务。现有摘要不构成 D6 证据。两种 LiveAt 策略各做正反验 |
| ED-01 | [锚定编辑](../tests/file_multiple_roots.cmake#L896)、[侧车重组](../src/files/raw_source.c#L771)、[脚本目标](../tests/file_script_refs.cmake#L93) | 改名后改值、跨脚本引用、回放及删除分别验。拒绝只改引用、变更路径段数、歧义名、错类、错误边界、过期摘要、尝试清空非空对象和越权改 setting |
| ED-02 | [Collection](../tests/file_script_values.cmake#L37)、[独立重建](../tests/document_standalone.py)、[图比较](../tests/behavior_graphs.py) | 顺序及重复成员、保存状态、插件段和 v8/v9 重定位分别验证。绑定模式比字节，无绑定比规范图及声明的观察轨迹，不能互相代计 |
| FV-01 | [场景对照](../tests/scenario_test.c#L270)与[图比较器](../tests/behavior_graphs.py)提供观测入口 | 分别变异为把 flow 合并为批派发、把 via 当同步算术、吞故障或提前写回。检验器须发现差异。机械证明仍待提供 |

**跨入口对照**（计入上表对应主项）

| 主项 | 对照输入 | 验收判据 |
|---|---|---|
| TY-01、ED-01 | [新建值](../tests/file_script_values.cmake#L168)与[已有表](../adapters/libnmo/export.c#L2555)分别用消息名、属性名、重名和表外但仍适合 int32 的编号 | 新建可注册消息，缺少属性类型失败。锚定按名只允许已有唯一条目。编号范围检查不证明存在性，Core 另查有效域 |
| ED-01、ED-02 | 以[子块写入](../adapters/libnmo/plan.c#L655)对照等长与变长合法载荷、空载荷和坏块 | 宿主接收的块须能重载并独立序列化核验，原引用保持。拒绝空块与反序列化失败，不能把任意字节当成有效子块 |
| GR-01、EF-01 | Test、Binary Switch、Switch On Parameter 依次换入相同的 `if` 或 `case`，再把原生 `O.Modulo` 改成中缀 `% via` | 拒绝协议不匹配、同臂多个标签和不支持的中缀。验证默认出口 0、各标签从 1 开始以及节点运行前的旧输出 |
| GR-01、GR-03、ED-02 | [绑定脚本混写](../tests/file_document_model.cmake#L2216)用名字与序号交替指向同一子端口，再作保存脉冲重排或追加 | 普通图空体不建边、单来源 any 与双目的按配对检查。绑定路由拒绝空体，any 至少两个不同来源且只有一条主体语句。比较桥接角色与替换前后路由，拒绝 any/all 重复成员、乱序或超出绑定的脉冲。无绑定再按原型通道能力验收 |
| ED-01、PL-01 | [托管别名](../tests/file_regions.cmake#L958)与[延迟替换](../tests/file_regions.cmake#L583)分别验证参数复制、对象同一身份、平行边恢复 | 拒绝错 GUID、类不匹配、缺原始摘要或删除只读引用。另拒绝重复、缺失或[超 int16](../tests/file_regions.cmake#L611)的延迟。保留 current_delay 为 −2、initial_delay 为 5 的入边，另一条当前值为 6 的边不动，删除恢复走线，补丁回放一致 |
| GR-01、ED-01 | [保存体门槛](../src/language/parser.c#L3125)逐层切换 lift、control_lift 与 region_lift | 带 ID 和不带 ID 的 wire 互换属性应拒绝。普通子图不能继承控制提升，嵌套第二层不能声明提升区域。分别核验保存体拒绝 flow 和直属合法区域接受图条目 |
| ED-01、RF-01 | D7 第二阶段 `let v = make Maybe<int>::Some(1);` 及依赖具名精化的私有运算 | 现行格式仅在有证据地转成自含的具体闭包后可发布，移走原库再回放。仍需名义声明或缺少证明时拒绝，禁止默默擦除、漏依赖或同名替换 |

## 6. 如何判定完成

1. 每项报告绑定测试输入和变异、规则版本、适用入口、目标、预期与实测、证据摘要和剩余范围。独立脚本、托管区域、锚定提升体、新建文档与已有文档批编辑按合法位置分别取样。位置不适用时给出文法依据，不能计成成功。
2. 负例区分语法、静态、宿主、目标、预算及运行失败。静态拒绝须定位主跨度和原因，运行故障核对最早失败点、已发生效果和禁止发生的后续效果。预期失败的样本若因缺少环境而更早退出，不能记为命中反例。
3. 文件与回放检查独立重载后的实际记录。执行用例固定输入、时钟与宿主。行为解释器覆盖的程序对照解释器、目标及重编译产物。纯原生转发或 via 以原节点合同、原件与重编译目标为对照，不能记成解释器覆盖。逐步核对读取、写入、发布、事件、计时和失败。只有重建要求明确无损时才用整文件逐字节一致作额外门槛。
4. 分别报告已核对材料、执行结果、目标范围和形式证明。D7 仅在相应修订启用时适用。第一阶段另跑[泛型验收清单](static-generics.md#10-评审决策与验收清单)，第二阶段加入 §4 的文法和精化反例。未启用项不能记成通过。
