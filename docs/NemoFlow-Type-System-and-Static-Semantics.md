# NemoFlow Type System & Static Semantics

**NemoFlow 类型系统与静态语义**

> **版本** 0.5 · 参照 2026-12-24 语言修订 · S0 已冻结\
> **依据** 《语言规范》与《语言修订》 §3.13、§3.16、§3.30.6–§3.30.8\
> **Scope:** 类型演算、静态展开、图接口、对象与文档编辑、效果、寿命、精化约束、目标能力与证明义务\
> **Audience:** 语言设计者、编译器实现者、原生库描述作者及形式化验证者

---

## 0. 规范地位

NemoFlow 的类型系统为**值、结构、行为、时间与演化**提供一套统一的静态语义。它的任务不仅是判断表达式的结果类型，还要判断一个程序能否被明确解释、能否合法组合、是否满足资源和时序约束，以及能否在指定目标上保持其规定的可观察行为。

本文与语言、行为及对象模型规范配套。它不重新定义语言的动态行为，也不将目标引擎的实现偶然性当成源语言的类型规则。

本文区分以下三种状态：

| 标记 | 含义 |
|---|---|
| **Baseline** | 现行规范和后续修订。实现行为按入口另列，并标出与设计目标的差距。 |
| **Core** | S0 冻结的静态演算、抽象数据结构及设计决议。各项实现与验证进度单独记录。 |
| **Extension** | D7 冻结扩展的设计与准入条件。只有显式选择相应语言修订才能启用。 |

除明确标为 Extension 的部分外，新增的数学判定、IR 类型与算法属于 Core。所有数学规则是待机械化的规范，不宣称已在 Lean 中证明。示例说明静态规则，不承诺指定 CLI 或 profile 已能编译；NeMoFlow 源文件的扩展名为 `.nmf`。

### 0.1 规范依据与冲突处理

本版统一覆盖行为与结构图、文档创建、锚定记录、对象与管理器编辑。各入口共享名义身份、类型、阶段、效果及证据规则。字段格式与适用版本由《对象模型》§10.8规定，本文 §10 给出如何检查整批编辑、授权和发布。对象字段类型仅在 Schema 指定的位置有效，不能借此扩展运行表达式。

- 表面语言及已有语义变更以 `language.md` 的现行正文为依据。R1 已取代其中保留的历史 EBNF（§3.5）与 §3.9 中的 `exact` 写法；`block` 已取代 `module`，无实参的实例不写括号，连线使用 `link`。
- `language-revisions.md` §3.10、§3.13、§3.16 分别给出积木与原生声明、现行文法和统一积木模型。§3.30.6–§3.30.7 补充批执行、定时槽、整数运算及选择器。3C 源码运算已接通静态检查、行为求值、原生内联和托管重放，实施范围见 `handoff.md` 的 3C 节与 `evidence.md` §6.6.24。
- `semantics.md`约束事件与失败顺序。历史资料见附录 C.1，旧文法、采样或派发规则均不得覆盖现行修订。CK2、libnmo 和其他宿主按各自特定版本核验。

**0.5 的基线。** 以 《语言修订》§3.13.2 的产生式和 §3.13.7–15 的后续决议为一体。遇到同一构造，后续明确修订优先。例如 §3.13.8、12 的匿名转发例子应读作 `flow`，同级读写按 §3.13.15 统一检查。旧正文只列 reg 和 pout 写入的地方，以 §3.13.10 的共享 local 规则为准。以下按入口区分语义，避免把解析器能读入的记录直接当成可新建或可执行的程序。

| 入口 | 用哪套规则检查 | 本版重点 |
|---|---|---|
| 新建脚本、积木、嵌套图 | §2–9、D1–5 | 原生实例形状、共享参数、转发与行为、原生运算和调度 |
| 托管区域 | 图体用普通图规则，编辑边界另用 §10.2 | 外部 `ref` 有限授权，接回原图后重查闭环、角色和外围变化 |
| 锚定脚本 | §10.7–8，逐层判别保存体、控制提升与区域提升 | 记录身份、改名、值差分、侧车和锚点。普通保存体不开放 `flow` |
| 新建文档与 `--objects --lift` | §10.3、§10.9 | 绑定重建与无绑定编译分开验收，核对脚本引用和保存状态 |
| 已有文档批编辑 | §10.4–6 | Schema、引用重定向、删除与授权写集 |

[只读视图](../README.md#read-behavior-graphs) `--view` 无源码权限。D7 属于独立的语言扩展，文本模板、原生 `Op<Addition>` 和槽位改型都不启用泛型。下文用 **Baseline** 记录可复查的现状，用 **Core** 标明更强的目标，尤其是发布闭包、数值舍入、调度平局和证据协议。

如果两份资料给出了不同语义，不得在类型检查器中用实现顺序悄悄选择其一。应显式记录冲突、版本和需要确认的决议。本版的设计选择以附录 C 的 D1–D7 为准。它们约束后续实现，不自动改变现行文法、目标支持范围或已发布文件。章节中的数学例子不授予新的源码权限。

[20 项验收核对表](type-system-acceptance.md)分别记录当前依据、尚缺证据和判定办法。本版代码与测试行号固定到 NeMoFlow `627ac2666fd0566461e7828c30ba9d56f507d22e`，可用 `git show 627ac26:路径` 复查。其他语言资料按附录 C.1 的文件名与节号查阅。宿主引用以 [CI 固定版本](../.github/workflows/ci.yml#L47) `c7115b7a79842f862fe18dd51501a74568b4c347` 为比较基准，不对其他版本外推。

---

## 阅读路径

| 目的 | 章节 |
|---|---|
| 理解类型系统的核心抽象与数学基础 | §1–§4 |
| 实现值、存储、积木与运算的检查 | §5–§7 |
| 分析效果、时间、寿命与编辑权限 | §8–§10 |
| 建立能力约束、精化与泛型 | §11–§12 |
| 实现检查器、证明正确性并验收 | §13–§16 |
| 核对术语、规范依据与 D1–D7 设计决议 | 附录 A–D |

---

## 1. 设计纲领

### 1.1 一套静态演算，而不是若干互不关联的类型系统

NemoFlow 应采用 **staged, nominal, effect-aware and constraint-based static semantics**：分阶段、以名义身份为基础、效果感知、约束驱动的静态语义。

核心不是把每种性质都塞进 `Type`，而是以少量正交的判断处理不同问题：

| 维度 | 问题 | 基本抽象 |
|---|---|---|
| Type | 值的含义和允许的操作是什么？ | 值类型、名义身份、复合类型 |
| Kind | 该描述符属于哪一个语义空间？ | 值类型、接口、时钟、区域、资源等种类 |
| Place | 从何处读取、向何处写回？ | 槽位、存储、方向、访问模式 |
| Effect | 可能观察到什么变化？ | 资源读写、主动求值、发布、控制、失败 |
| Scope | 身份、绑定及资源在哪些阶段有效？ | 词法作用域、实例、激活、寿命、编辑所有权 |
| Constraint | 何时允许使用、连接和综合？ | 类型约束、精化谓词、能力证据、调度义务 |

所有子判断共享符号、资源和身份表示。不得分别在表达式、`update`、`after`、BB 调用和图编辑中实现相互矛盾的兼容性表。

### 1.2 静态语义定律

| ID | 定律 | 规范要求 |
|---|---|---|
| TS1 | **Identity is not representation** | 相同字节、相同名字、相同接口形状不推出同一类型、原型或实例。 |
| TS2 | **Value is not place** | 读取存储与获取值、别名与复制、声明类型与实际来源必须分开。 |
| TS3 | **Compatibility is contextual** | 可原生连线、可安全转换、可快照、可写回、可保留是不同关系。 |
| TS4 | **Effects are compositional** | 子项的可能效果、失败及未满足前提必须向组合传播，不因包装成积木而消失。 |
| TS5 | **Explicit staging** | 静态展开、运行行为与编辑权限不可隐式互通。 |
| TS6 | **Time is not a scalar** | 图结算次数、活动帧、引擎时间及单调时间不得隐式互换。 |
| TS7 | **Evidence is not assertion** | 用户声明类型或能力需要不等于目标已具备该能力。 |
| TS8 | **Local guarantees are conditional** | 类型、效果、寿命、调度证明必须明确适用域和跨边界前提。 |
| TS9 | **Conservative extension** | 新类型或能力不得静默改变旧程序的解析、绑定、运行语义及保存身份。 |
| TS10 | **No silent weakening** | 证明失败时拒绝新高级综合；不能以旧值、默认成功、近似时间、空 BB 替代。 |

### 1.3 强大而非繁琐

强类型不意味着用户必须写出所有证明参数。用户应继续书写 `pin score: int`、`let next = score + 1`、`link a.pout[0] -> b.pin[0]` 等简单代码。编译器从声明与上下文推导访问、类型、效果及义务；只有真正的歧义、边界接口或未知前提需要显式标注。

核心演算应支持静态泛型、受约束多态、代数值、接口抽象和精化约束的未来组合，但不要求首版具备通用依赖类型、动态类型反射、运行期泛型对象或任意递归类型级计算。

---

## 2. 静态对象、身份与阶段

### 2.1 Kind 与元语言

使用下列分类作为形式模型的种类（kind/sort）。这里的记号是**规范元语言**，不是 NeMoFlow 的新关键字。

```text
κ ::= Val                 -- 值类型
    | Native              -- 原生参数类型描述符
    | Class               -- 带 ClassId 的类契约
    | Object              -- 文档对象实例的分类
    | Document | Manager  -- 容器及管理器记录的分类
    | Field               -- Schema 字段的值域、布局和关系约束
    | Shape               -- 有序积木接口描述符
    | Block               -- 积木定义描述符
    | Endpoint            -- 结构端点描述符
    | Event               -- 事件描述符
    | Clock               -- 时钟域
    | Scope               -- 词法/实例/激活作用域索引
    | Resource            -- 效果资源与别名索引
    | Region              -- 编辑所有权索引
    | Nat | Int           -- 受限静态索引
    | Effect | Pred       -- 效果与约束
```

`Γ ⊢ τ : Val` 表示 `τ` 是良构的值类型；`Γ ⊢ p : Native` 表示 `p` 是良构的原生参数类型描述符。并非所有 `Native` 描述符都能实现高级 `Val` 类型的操作。`Shape`、`Block`、`Endpoint` 等描述符不是默认可在游戏运行时读写的参数值。

若 `C : Class`，则 `Object<C> : Object` 表示文档内具有独立身份的实例类型，`Ref<C> : Val` 表示其逻辑引用类型。`Parameter<T> : Object` 表示绑定原生描述符 `T : Native` 的持值参数对象，`NativeVal(id(T)) : Val` 表示该描述符的值。输入来源槽按 §5 单独判定。`Doc(v) : Document` 和 `ManagerRecord(g,v) : Manager` 分别按格式版本与管理器 GUID 解释。以上沿用《对象模型》§10.3的记号，尖括号在此属于元语言。

能力需求属于谓词 `Pred`，不另造一种可以被任意构造的运行时值。`Result` 等逻辑类型属于 `Val`，但不因此具有原生参数表示。

### 2.2 身份分层

```text
SymbolId       = declaration identity within a lexical environment
ClassId        = class number in a resolved class catalog
ManagerKey     = (DocumentIdentity, ManagerGUID)
NativeTypeId   = parameter type GUID
PrototypeId    = prototype GUID (+ declared/versioned contract)
OperationId    = operation GUID
RoleKey        = stable elaboration / region path and semantic role
FileIdentity   = (Origin, FileId)
RuntimeId      = (Context, CK_ID)
ObjectLifetime = (Context, CK_ID, Lifetime)
ActivationId   = (Instance, Scope, Generation)
RegistrationId = (ActivationId, Slot, Ticket)
```

类型描述符还绑定注册环境、表示信息和契约版本；GUID 相同并不证明在任意注册环境中有相同可用实现。此处把原生类型身份和其实现证据分离，不把 DLL 版本变化普遍解释成新的语言值类型。

`FileIdentity` 只用于编辑、序列化和映射；运行期身份经加载映射获得。`RuntimeId` 不足以证明对象寿命连续。生成角色不使用源码行号或文件物理槽位。`SymbolId` 不等同于原始名称字节，也不因显示名相同而合并不同对象。

### 2.3 阶段判定

令 `p ∈ {Elab, Run, Edit}` 分别表示静态展开、运行、编辑阶段：

| 阶段 | 可访问内容 | 禁止的隐式跨越 |
|---|---|---|
| Elab | 常量、类型、积木、静态参数、生成索引、目录签名 | 读取活跃寄存器、执行世界动作、动态生成运行行为 |
| Run | 已展开的端口、寄存器、局部值、定时与运行期引用 | 任意构造静态角色、访问编辑权限、把 CK_ID 当文件 ID |
| Edit | 原始存档锚点、选择器、所有权、结构前后置条件 | 为完成图编辑而运行游戏逻辑或从运行值猜测文件身份 |

允许的桥接必须显式定义：可嵌入的静态常量进入运行值；已验证文件对象绑定生成运行时引用；已授权的结构描述进入编辑计划。结构中的原始字节不是任意运行指针；类型名只能进入明确接受类型描述符的位置（例如 Registered Parameter）。

现行 `block` 没有原型身份时可带编译期参数；有原型身份时不带编译期参数。`generate` 在 Elab 执行；`for` 在 Run 执行，其范围只在入口采样一次。两个阶段共享常量语义，不共享动态分配语义。

**文件输入在阶段判定之前。** [文件展开](../src/files/raw_source.c#L829)先处理指令，再重组需要的侧车，最后解析。指令须独占一行，跳过注释和字符串。路径为相对路径，禁前导 `/`、冒号和反斜杠。主文件行首 `include "part.nmf";` 只展开一层。字段值 `bytes_file("mesh.bin")` 按所在文件目录读取并展开为字节。主文件和被包含文件可写 `use "lib/Relay.nmf"(Node: a, Next: b);`，从所在目录逐级向上查模板。模板形参与实参一一对应，替换正文中的 `$Node` 等记号，字符串和注释除外。模板内不再递归展开三类指令。错误分 `E_FLOW_INCLUDE`、`E_FLOW_USE`。

文本替换没有独立作用域。展开后才按普通名字规则查重和绑定，不能替代 `import`、积木或泛型。Core 的来源记录同时保留指令、模板和实参跨度，证据依赖实际解析到的各文件内容、查找顺序和展开结果。模板被同名近层文件遮蔽时重算依赖。

### 2.4 名称解析先于类型等价

解析必须产生确定的符号身份，之后才允许进行类型等价、重载或静态求值。原始名称保持字节/字符串规则；不进行大小写折叠、去空格或自动别名推测。带引号的名称中的点不是命名空间分隔符。

[节点名](../src/language/elaborate.c#L2315)同时命中源码积木与原生原型时报告歧义。`file.Name` 限定当前文件，`virtools.Name` 限定原生目录，其他限定名经导入解析。`prototype<guid"…">` 按非零 GUID 选择原型，仍须核验目录和版本。D7 的节点后缀不参与解决头部名字冲突。

保留现行 `self` 的唯一含义：当前根脚本宿主，不是当前积木实例、当前参数 owner 或 BB target；无宿主根中使用它报错。`target` 是目标槽位或具名字段，不是隐式宿主变量。积木定义遵循词法作用域；编译期同类名字不得遮蔽外围同类绑定，不能用泛型或局部定义绕过。

---

## 3. 类型代数

### 3.1 值类型核心

以下为逻辑类型的抽象语法。`α`、用户定义乘积与和、一般精化类型是扩展所需构件；现行语言只接受其已有明确构造的子集。

```text
τ ::= Int32 | Bool | Float32 | String
    | Unit | NativeVal(NativeTypeId)
    | Ref<C>
    | Measure(UnitId, ScalarType)
    | TypeToken(Native)                -- 特定槽位用的静态描述符
    | Result(τ, ErrorType)             -- 已有内建 read/write 结果
    | Delay(Clock)                    -- 内建时长描述，非普通参数
    | α                             -- Extension: 类型变量
    | Product(fields) | Sum(variants) -- Extension: 一般代数值
    | Refined(τ, binder, predicate)    -- Core 内部事实
    | NamedRange(SymbolId, lo, hi)    -- Extension: 具名区间
    | Variant(SymbolId, args)         -- Extension: 具名和类型

δ ::= Scalar(τ, unit, bounds) | uint | bytes | guid
    | Enum(schemaField, alternatives) | Link(C, nullable, relation)
    | StateChunk(layout, version) | ManagerInt
    | List(δ, cardinality) | Record(schema) | Cell(column)
```

`δ : Field` 只在 Elab/Edit 检查。`uint` 为无符号 32 位，`bytes` 为字节序列，`guid` 有两个有序 32 位字，`StateChunk` 另有类、版本、段及重定位合同。裸词枚举由所在字段选择成员集，例如启动策略 `default` 和字符串 `"default"` 不相容。`Link` 存放文件引用，只有经装载映射及使用点校验才能用于运行期 `Ref<C>`。同一字段可有不同保存表示，使用版本化的编码证据核对。`δ` 不自动得到 `Val` 的运算、快照或实参权限。

`Unit` 是无数据结果的逻辑类型，不要求新 GUID；现行 `write` 的 `Result<None, ArrayError>` 可映射到 `Result(Unit, ArrayError)`。这不改变原生 `None` 类型、空对象值或源码 `none` 的上下文规则。`TypeToken` 和 `Delay` 的出现位置受阶段及构造规则限制，不是任意可保存运行值。

`Ref<C>` 描述对类 C 或允许派生类的对象引用。它没有自动的深复制、强所有权或存活保证。表示空值、引用失效以及普通 CK_ID 与带寿命句柄的区别由表示/访问契约记录，不能从类类型直接推断。

同一 ClassId 可以被多个不同的原生参数类型描述符关联。`Ref<C>` 是逻辑引用分类，不是对所有关联 GUID 的规范化等同；原生类型名解析仍保留具体 GUID，原生槽位检查使用该身份。只有明确的语义映射与表示合同才能在 `NativeVal(id)` 与相应逻辑值类型之间建立桥接。内建名 `vec3` 与原生库中的类型名同样仅在声明确认为同一身份时等价。

### 3.2 内建与原生值

| 族 | 现行例子 | 静态要求 |
|---|---|---|
| 标量 | `int`, `float`, `bool`, `str` | int 为有符号 32 位，float 为 binary32；无等宽隐式改型。 |
| 时长 | `time`、`500ms`、`1.5s` | 时长字面量须带单位，保存为毫秒，时钟由使用点确定。 |
| 角度 | `angle`、`90deg`、`-22.5deg` | 脚本以度给出，原生参数以 binary32 弧度保存。 |
| 对象字段 | `Camera.fov`、`75deg` | Schema 为 `float`，有限且严格在 (0, 180) 度内。数字省略后缀也以度计。 |
| 几何/复合原生值 | `vec3`, `vector2`, `T.Quaternion`, `T.Color`, `T.Floor` | 按声明的 components/成员顺序、精确签名和原生类型构造。 |
| 枚举和标志 | `"Less than"`、`"Background Sprites \| Clear ZBuffer"` | 按槽位的原生类型解释单个字符串，允许 int32 原值。 |
| 键盘键 | `key("Esc")` | 由 Keyboard Key 类型和宿主键名表绑定，也可用 int32 扫描码。 |
| 管理器值 | `message("Menu_Click")`、`attribute(3)` | 按相应管理器的名称或索引绑定，保留管理器身份。 |
| 对象值 | `Entity3D`, `DataArray`, `Material` | 名义 class 约束，绑定对象身份；每种使用须满足寿命及目标协议。 |
| 特殊存储 | `Buffer`, `T."2D Curve"`, `Collection` | 结构表示与高级访问能力分别判定，不假定平面内存。 |
| 未知原生类型 | 锚定记录中的类型 GUID | 受保留契约限制。现行 `prototype<guid"…">` 只选择原型。 |

**单位取决于接收位置。** 脚本中的数值写入 `time`、`angle` 时，即使是零也写 `0ms` 或 `0deg`。拒绝裸数、数字字符串和 `rad`。结构成员按自身类型检查，`"Euler Angles"(90deg, 0deg, -45deg)` 逐分量转换。静态角度支持取负、同型加减和比较。不能据此把角度加入处理器可读标量。百分比仍用比例数值，`%` 是取余。对象 [Camera.fov](../src/language/objects_parse.inc#L13) 接受 `75` 或 `75deg`，按度保存并查[字段联合约束](../src/documents/objects.c#L518)。原始数值字段遵循记录 Schema。

[脚本换算](../src/model/angle.c#L5)以 double 系数 `0.017453292519943295` 乘度数再存为 float。反编译选能回读原位的度数。读[原版目录默认文本](../src/model/original_values.c#L96)另按原生协议，旧系数 `0.017453292` 可能产生 `179.99999deg` 等拼写，不能为美观改成 `180deg`。显式单位换算与 D2 的普通 float 字面量舍入分别验收。

**结构槽位值。** 名称形式以已知槽位 GUID 和可核对的目录为前提。`enum` 在[成员表](../src/model/member_text.c#L27)按解码后非空字符串逐字节匹配，取声明序首项。`flags` 把**同一个字符串**按 ASCII `|` 切分，每段只去首尾 ASCII 空格，拒绝空段和未知名，按 32 位位模式求或，重复成员幂等。导出按目录序选能补入新位且不引入额外位的成员，零值查同值成员。名称必须能读回同一值，否则退回整数。`"A" | "B"` 没有对应的[二元运算](../src/language/lexer.c#L189)，`||` 仍为短路逻辑或。字段裸词枚举、宿主默认文本和行为中带引号的槽名各走自己的语境。

[键与枚举编码](../src/build/values.c#L549)要求 `key` 的一个位置实参为宿主已知键名，名称映射须得到正 int32 码。[管理器构造](../src/build/values.c#L235)只接受与槽匹配的单个位置实参，使用非空准确名称或 `0..=2147483647` 的索引。[新建脚本](../src/build/script.c#L223)为 Local、setting 和 pout 绑定名字时，可经宿主回调注册消息，缺回调报 `E_FLOW_CAPABILITY`。属性名须为文档已声明的属性类型，否则报 `E_FLOW_NATIVE`。锚定编辑按名只查已有表，不新增条目。锚定导出仅在文件内该管理器的名称可唯一读回时用名，重名时用索引，见[值投影](../adapters/libnmo/raw_topology.c#L926)。这些存储形式不引入运行期函数、消息发送或枚举到整数的隐式转换。

`extern type` 的规范化描述符可包含 GUID、类别、父类型、对象 class、components/成员声明、存储及注册环境身份。具体源语法取自原生库规范，不由本文补造。存在描述符只意味着能描述类型，不意味着能够构造其每一种表示或执行其回调。

### 3.3 四种必须区分的等价/兼容关系

| 记号 | 名称 | 规则 |
|---|---|---|
| `τ ≡ υ` | 定义等价 | 规范化后是同一逻辑类型；原生类型按声明身份而非布局判断。 |
| `τ <: υ` | 安全子类型 | 仅由源语言明确认可的值替代规则产生；不从原生双向兼容自动推导。 |
| `NativeLinkOK(k,s,d)` | 原生连接合法性 | 按关系类别、精确声明类型、class 与目标的结构契约判断。 |
| `Convert(τ,υ,op)` | 值转换 | 需要明确签名、数值/失败契约与相应目标证据；不是连接的隐藏动作。 |

定义等价是等价关系。源级子类型的传递性只对其已定义的逻辑域成立。原生 ParameterManager 的双向派生兼容谓词不是安全的源级子类型关系，也不能假定一般具有传递性。

例：两个不同 GUID 的类型即使都占四字节，也不能因此互相赋值。类 C 派生自 D 可以为经验证的只读引用上转提供逻辑依据，但可读的 `Ref<C> <: Ref<D>` 不推出可变参数槽协变，也不推出可安全建立任意 `link`。连接必须独立检查。

### 3.4 逻辑类型、表示与使用位置

定义关系：

```text
Rep(T, τ, use, representation, premises)
```

表示目标 T 在给定使用位置及前提下，能够以某种表示承载逻辑类型 `τ`。`use` 至少区分：静态常量、持久 Local、输入参数、输出参数、临时快照、定时捕获、原生调用实参、原生保存、纯控制表示。

同一逻辑类型可以具有不同目标表示。`Result<int, ArrayError>` 可以用控制分支加稳定 payload Local 表达，而不新增原生 Result GUID。反过来，存在某种原生表示不授权执行所有逻辑操作。例如含对象引用的 Collection 容器可独立复制，但不能由此认为引用对象也已快照。

对 `raw` 和 Level 0，允许 `OpaqueNative(id, storage, origin)` 这样的**结构描述**。它不是可随意运算的未知值，不存在到任意高级 `Val` 的强制转换。保留可验证不等于可创建、可运行或可修改。

### 3.5 数值语义与转换

Baseline 已定义 int32、binary32、单位隔离与显式的签名检查。Core 进一步要求所有高级数值运算都绑定明确的求值及失败契约：

- int32 运算在所规定的溢出/除零条件下失败，不能依赖 C 有符号溢出或原生 float 中转的巧合。有限循环的数学上界推导使用宽整数，但必须同时证明实际 int32 操作合法。
- float 的具体舍入、NaN、无穷、符号零、比较和转换规则由操作签名的语义契约规定；未确定的行为不自动标为允许。结构精确字节可保留位模式，而高级数值字面量不一定覆盖所有位模式。
- 隐式数值提升不是默认规则；字面量在需要的精确类型下能否表示、如何舍入，由相应字面量/构造器规则确定。构造器接受数字字面量不等于允许任意运行 int 隐式转换为 float。
- `time`、原生角度和百分比保持不同逻辑类型；一般量纲乘除、用户定义单位或任意隐式单位转换属于扩展，现行单位字面量不要求完整单位代数。

字面量的定型顺序及重载选择见 §12.2 与 D2。已绑定的程序必须保持原有逻辑签名和求值轨迹。

---

## 4. 静态判定与证明义务

### 4.1 环境

```text
Γ : lexical bindings, type descriptors, block interfaces, operation signatures
Ω : current graph, structural identities, places, alias facts, graph/ownership relations
Δ : stage, current instance, active scope, initialization and lifetime facts
Φ : refinement assumptions and verified host premises
```

`Γ` 解决名字和类型；`Ω` 解决身份、端点、资源与别名；`Δ` 表达代码所在的执行/静态位置以及数据流事实；`Φ` 表达可以使用的逻辑前提。前提必须带来源（语言定理、静态分析、运行检查、已绑定宿主契约或目标证据），不允许用户注解直接把任意命题当事实。

统一环境不意味着所有子系统必须接受相同形式的语法。形式模型中通过分种类判断维持边界。

### 4.2 核心判断族

```text
Γ ⊢ τ : κ                              -- kinding
Γ; Ω; Δ ⊢ p : Place(τ, access, resource) -- place resolution
Γ; Ω; Δ; Φ ⊢ e ⇒ τ ! E ▷ F ⊣ R          -- synthesize expression type
Γ; Ω; Δ; Φ ⊢ e ⇐[use] τ ! E ▷ F ⊣ R     -- check against expected type
Γ; Ω; Δ; Φ ⊢ s ⇒ N ! E ▷ F ⊣ R          -- N = (Γ',Δ',Φ') or NoNormal
Γ; Ω; Φ ⊢ d ⇒ Ω' ⊣ R                    -- structure declaration
Γ; Ω; Δ; Φ ⊢ ev : EventDesc ⊣ R          -- event typing
Γ; Ω; Φ ⊢ edit : Footprint ⊣ R          -- edit judgment
Profile(T), Host ⊨ R                    -- target realization check
```

`E` 是效果上界，`F` 是失败描述，`R` 是使用所需的约束/能力/证明义务集合。 以下规则中的 `E₁ ∪ E₂` 是保守效果 join 的简写（精确集合时为并集）；出现未知效果 `⊤` 时按 §8.1 的偏序合并。`N = (Γ′, Δ′, Φ′)` 仅描述正常后继，无正常路径时取 `NoNormal`。顺序组合把整个三元组传给下一句，退出词法块时投影掉本地绑定和依赖事实。合流只在可达正常前驱间进行，词法环境取共同可见绑定，版本和初始化按 D4 合并，`Φ` 保留共同成立的命题及区间包络。`return`、`goto` 与故障走各自控制边并携带该点的事实，不产生本块的正常后继。

表达式判断省略了正常路径上的事实传递。记 `post(Δ,Φ,steps)` 为依次应用已检查动作的正常传递函数。每一步先按写集、发布闭包与失效合同撤销可能过期的版本、范围及寿命事实，再加入这一步证明的后置事实。未知效果按可能触及的全部资源处理，独立不可变快照的值不受影响。顺序子表达式使用上一步的输出，短路和条件分支分别计算再合并。效果集合的并集不足以重建该顺序。

记 `dead(Φ)` 为无可达正常路径，在 D7.4 中对应 `⊥env`。`post` 始终返回一对环境，已知必失败的动作使正常事实变为 `dead`。`post` 和 `bindFacts` 对 `dead` 保持吸收，不再产生正常事实或推进存储版本。令 `normal(Γ,Δ,Φ)` 在 `dead(Φ)` 时为 `NoNormal`，否则为 `(Γ,Δ,Φ)`。失败前缀和其他控制后继独立保留。无法排除失败但仍可能正常完成时仍须计算正常后继。

词法绑定检查独立遍历全部源码。例如 `if y == 0 { let q = 1 / y; n = q; }` 中稳定的 `y` 在真边必为零，后句在词法上仍可引用 `q`，执行中没有成功捕获、写入或正常离开该臂的路径。`APPLY` 也只沿正常后继执行下一实参及函数体。无正常结果时，`result(e)` 在计划中只提供静态结果描述，不能当成已产生的值。

### 4.3 双向类型检查（Bidirectional Typing）

表达式 `⇒` 自身综合类型，`⇐` 在已知预期类型下检查。常量、局部 `let`、字段访问及可唯一解析的运算可推断；显式声明的槽和 reg 给出类型。原生 `with` 省略的类型由已绑定槽契约提供，不能从下游消费者反推。预期类型可帮助结果重载解析，但不能引入未声明的强制转换。

最基本的检查规则：

```text
Γ;Ω;Δ;Φ ⊢ e ⇒ τ ! E ▷ F ⊣ R     τ ≡ υ
--------------------------------------------------- CHECK-EQ
Γ;Ω;Δ;Φ ⊢ e ⇐[use] υ ! E ▷ F ⊣ R
```

```text
Γ;Ω;Δ;Φ ⊢ e ⇒ τ ! E ▷ F ⊣ R      τ ≢ υ
ReadOnlyValue(use)     SafeView(τ,υ,use) = (coercion, Rv)
--------------------------------------------------- CHECK-SUB
Γ;Ω;Δ;Φ ⊢ e ⇐[use] υ ! E ▷ F ⊣ R ∪ Rv
```

检查判断的下标 `use` 由直接使用者提供。无下标的 `⇐` 缩写为 `⇐[Exact]`，只按定义等价检查基础值。仅下列位置满足 `ReadOnlyValue(use)`，没有下标时不能使用 CHECK-SUB。

| 使用位置 | 允许适配的值 |
|---|---|
| `LetInit`、`AssignRHS`、`UpdateRHS` | 带类型的不可变局部量初值、普通赋值右值、更新组中简单赋值右值 |
| `OpArg`、`OpResult`、`Operand` | 源码纯运算按值形参、运算体返回表达式、已选内建值运算的操作数，包括复合赋值的计算部分 |
| `BranchArm`、`Payload` | 有目标值类型的 `?:` 或 `match` 臂（含 D7.5 规定的合流）、已定型的构造字段 |
| `LoopBound`、`CaseValue` | 行为 `for` 的起点、终点和步长，以及整型 `case` 的判别值与标签。常量性、唯一性和预算另验 |

`SafeView` 仅在 `τ <: υ` 且能无副作用、无失败地提供该视图时有定义。允许 D3 的只读引用上转和 D7 第二阶段具名精化消去到 `int`。Typed IR 记录 `coercion`、两端类型、使用点、类链或精化声明及表示义务 `Rv`。读取、复制、转换或存活检查另记相应动作。精化引入仅在 D7 允许接收精化值的只读位置，按 D7.5 唯一绑定后走 §11.2 和 D7.4。同一边界不得串接适配。

赋值左侧、`storePlan` 的目的槽与写入值、可变接口、连线、泛型等式、原生绑定、持久槽初值与定时捕获都不适用 CHECK-SUB。允许适配右值不会改变目的类型或放开该位置的语法、阶段与效果限制。对只允许精确类型的外层边界，子表达式的内部运算仍按自己的使用位置判断。

### 4.4 三个相互独立的结论

```text
LanguageWellTyped(P)          -- 源级判断成立，未决前提显式列出
ElaborationWellFormed(P, G)   -- 展开后的真实身份、槽位和关系满足其结构域
TargetAdmissible(P, G, T, H)  -- 义务在确定目标与宿主 H 下全部满足
```

对于待绑定的外部对象和泛型积木，前两者可形成条件判断，但实际实例及发布必须证明或验证这些条件。对未解析或没有充分前提的构造，不允许跳过 `R`。

Level 0 的保留检查有独立入口：`Preservable(Base, G, Projection)`。它可能接纳带未知、历史或不可安全执行状态的对象；此结论不得标注为 `LanguageWellTyped` 的高级行为安全证明，更不得自动推导 `TargetAdmissible` 的执行保证。

---
## 5. Place、读取、存储与捕获

### 5.1 值与位置是不同的语义范畴

`let x = p;` 中的 `p` 可能是一个位置（place），而 `x` 是一次成功捕获所得的不可变值。原生 `ParameterIn` 也不是独立持值存储；它保存来源关系。不能把所有名字解析为普通变量槽，或者把读取都定义成内存 load。

一个位置由如下描述符表示：

```text
PlaceDesc = {
    identity: SymbolId or NativeObjectIdentity,
    type: LogicalType,
    lane: Pin | Pout | Local | Setting | Target,
    access: Read | Write | ReadWrite | ConfigurationOnly | PreserveOnly,
    initialization: Saved | OnStart | None,
    resource: ResourceId,
    readProtocol: ReadContract,
    writeProtocol: WriteContract,
    owner: InstanceScope,
    lifetime: LifetimeCondition
}
```

`readProtocol` 和 `writeProtocol` 是可查询的语义描述，不是由 lane 单独决定。原生输入可能解析共享链后主动 Update，Local 的类型 copier 可能有资源副作用，Pout 的写入可能发布，未知类型只能保留。`reg` 是 `Local` 与 `OnStart` 初始化策略的组合，而不是第二套底层参数类型。

### 5.2 声明类别

| 声明 | 抽象静态角色 | 访问及初始化 |
|---|---|---|
| `const` | Elab 值 | 不可修改；可在有表示契约时嵌入运行表达式 |
| 普通 `let` | Run 值绑定 | 执行到绑定处捕获一次，只读，词法作用域 |
| `let … via` | 图级输出名 | 直接指向节点输出，依启动更新，见 §7.7 |
| `reg` | Local place | 每次 Start/Restart 初始化，处理器读写，同图节点只读 |
| `local` | Local place | 保存期存储，行为可访问的类型由本图处理器与节点共用，重启保留 |
| `pin` | 输入来源位置 | 读取其解析后的来源；不是一般可赋值变量 |
| `pout` | Output place | 处理器只读写本图声明的 int、bool 输出。发布不激活控制 IO |
| `expose` | 结构列表别名 | 保持子参数的同一身份，未给父处理器增加可读或可写的变量 |
| `setting` | 配置位置 | 按原生存储和编辑契约处理；不默认支持运行赋值/连线 |
| `target` | 目标输入位置 | 单独的 Input 类别，兼容 class 与寿命另行检查 |
| `wire` | 惰性表达式绑定 | 普通计算线或原生参数运算的结果，按 §7.7 判定，不保证每帧缓存或无效果 |
| `in` / `out` / `pulse` | 控制端点/编译期脉冲符号 | 不具有可普通读写的数据值 |

[行为参数登记](../src/behavior/check.c#L2015)只把本图直接声明且类型拼写为未限定 `int`、`bool`、`time` 的 `pin/local/setting` 和 `int/bool` 的 `pout` 放入参数读域。其余槽可保留在结构图中。`time` 输出和仅由 [expose](../src/behavior/check.c#L2166) 登记的结构名都不进入处理器读写域，普通赋值、复合赋值及 `update` 同样受限。

[赋值](../src/behavior/check.c#L912)允许本图 `reg` 和读域内的 [local、pout](../src/behavior/model.h#L321)。复合赋值只接受 int，先读旧值再读 RHS，各一次。数组写入走 `write`。节点可经输入、连线、计算线或 `via` 读本图寄存器，不可写寄存器或处理器专有输出。要双向共享时用 `local`。宿主应让两条访问路径指向同一参数。注册运行时按 `NMF_SLOT_LOCAL` 识别局部参数的读写，不能当作图输出发布。重启须保留该参数的当前值。

### 5.3 读取判定

令 `Rd(p)` 返回 `(τ, E_r, F_r, R_r)`，其含义是读取位置 `p` 的逻辑类型、可能效果、失败及所需证明义务。

```text
Γ;Ω;Δ ⊢ p : Place(τ, access, resource)
Readable(access)      Rd(p) = (τ, Er, Fr, Rr)
--------------------------------------------------- READ
Γ;Ω;Δ;Φ ⊢ read-place(p) ⇒ τ ! Er ▷ Fr ⊣ Rr
```

`read-place` 是核心动作，不是替换现行数组 `read(...)` 的新语法。成功的主动读取与随后取得的稳定值必须按合同区分；底层 getter 返回成功但提供旧 Operation 结果时，不自动满足高级求值成功契约。

读取共享 Input 时，先解析 `direct/shared` 来源，再执行来源读取协议。必须覆盖实际来源类型、求值次数、输出别名及传播；不将 `Resolve` 误定义为一次复制或一次主动求值。

### 5.4 复制能力：不能使用单一 `Copy` 标记

核心要求使用具备上下文的能力谓词：

```text
Capture(τ, from, to, use, semantics)
Store(τ, destination, use)
Publish(τ, destination, propagation)
Dispose(τ, representation, use)
```

其中 `semantics` 需要明确 `ValueSnapshot`、`ReferenceSnapshot` 或其他经证明的协议。`from`、`to` 描述来源/目的参数类别、存储形态及别名条件；`use` 表示 let、普通赋值、update、调用、定时捕获等使用位置。

| 复制协议 | 可承诺的性质 | 不自动承诺 |
|---|---|---|
| ValueSnapshot | 捕获后来源改写不改变快照值 | 无外部副作用、任何目标都可写入 |
| ReferenceSnapshot | 捕获时对象身份固定 | 对象内容不变、延长对象寿命 |
| ManagedCopy | 按具体类型回调和资源协议复制 | 深快照、值隔离、无失败、无发布 |
| PreserveOnly | 保持匹配原始对象的规定数据 | 新建同型对象、运行读取或复制 |

能力合同必须规定实际读取次数、临时存储的独立性、资源释放、失败、类型卸载、回调重入与额外 destinations。原生 Structure 成员逐项复制，可能触发成员发布；Collection 容器副本可能保留同一批对象身份；`CopyValue(update=false)` 不能保证所有类型回调都不主动更新源。这些都是禁止按字节大小推导快照能力的实际原因。

### 5.5 捕获、赋值和初始化规则

`result(e)` 指表达式成功求值一次留下的结果描述符，包含类型、来源身份或临时表示、别名及寿命。直接读取可保留来源协议，`a+b` 指向加法的结果，分支表达式按实际选中路径确定来源。访问描述符不会再次求值。`capturePlan` 与 `storePlan` 据 §5.4 的合同返回动作及其效果、失败、义务，后者包含有序发布闭包。`temp` 是本次求值的新临时位置。

```text
Γ;Ω;Δ;Φ ⊢ e ⇒ τ ! Ee ▷ Fe ⊣ Re       Fresh(Γ,x)
capturePlan(τ,result(e),temp,Let) = (c,Ec,Fc,Rc)
(Δ₁,Φ₁) = post(Δ,Φ,[e,c])
Φ₂ = bindFacts(Φ₁,x,temp)
-------------------------------------------------------- LET
Γ;Ω;Δ;Φ ⊢ let x = e ⇒ normal(Γ[x ↦ Immutable(τ)],Δ₁,Φ₂)
                   ! Ee ∪ Ec ▷ Fe ⊔ Fc ⊣ Re ∪ Rc

Γ;Ω;Δ ⊢ p : Place(τ,access,r)      WritableHere(p,access)
Γ;Ω;Δ;Φ ⊢ e ⇐[AssignRHS] τ ! Ee ▷ Fe ⊣ Re
capturePlan(τ,result(e),temp,Assign) = (c,Ec,Fc,Rc)
storePlan(τ,temp,p,Assign) = (s,Es,Fs,Rs)
(Δ₁,Φ₁) = post(Δ,Φ,[e,c,s])
-------------------------------------------------------- ASSIGN
Γ;Ω;Δ;Φ ⊢ p = e ⇒ normal(Γ,Δ₁,Φ₁)
                ! Ee ∪ Ec ∪ Es ▷ Fe ⊔ Fc ⊔ Fs ⊣ Re ∪ Rc ∪ Rs
```

`result(e)` 取检查判断完成适配后的值。先固定 `p : Place(τ,…)`，右值按 `τ` 检查，捕获的 `temp` 与目的槽类型必须定义等价。D7 下 `p: PercentCount`、`reg n: int` 时，`n = p;` 与 `let x: int = p; n = x;` 都允许，前者在捕获前记录一次消去。把 `Place(Ref<Derived>)` 作为 `Place(Ref<Base>)` 写入仍拒绝。复合赋值只在计算时按 `Operand` 读值，运算结果必须与原槽同型。

`Fresh` 检查同域重复和禁止的遮蔽。`bindFacts` 仅加入已证实的快照事实。带标注的 `let` 按 `LetInit` 检查，`_` 不加入名字或事实。只有捕获成功才建立绑定。赋值仅在写回成功后推进存储版本。失败合并 `⊔` 保留原因、位置、前缀效果及错误后继，不能承诺撤销已发生的效果。复合赋值依次读取固定目标一次、右值一次、计算一次、写回一次。

现行处理器的可写存储在准入时均有 D4 的初值证明。单臂写或零次循环后仍可读原值。过程内检查只需维护版本、可见性、精化和失效事实。若将来引入显式未初始化局部量，才要求所有可达正常路径在读取前完成写入。无默认值的跨事件持久槽还须证明生命周期和状态迁移下的初始化不变量，单处理器 CFG 无法承担该证明。

### 5.6 `update` 的静态规则

`update U` 不引入新的值类型或全局事务类型。它是具有明确读环境和提交义务的行为组合。

对进入该组的值环境 `ρ₀`，类型检查器为每条可达路径计算：

```text
UpdateSummary = {
    reads: snapshot-stable resource set,
    targets: ordered write sites with canonical identities,
    captureEffects: effects before commit,
    commitEffects: effects of surviving last writes,
    failures: capture and commit assumptions,
    requirements: type, alias, snapshot, commit and isolation obligations
}
```

准入条件：

1. 仅允许现行规定的简单赋值和纯条件；`call`、数组读写、emit、after、循环、嵌套 update 等不得进入。
2. 允许本图可写的 int、bool、time 寄存器与 `local`，以及本图可写的 int、bool 输出。排除 vec3 寄存器、子图输出和仅由 `expose` 引入的别名。逐项验证宿主写入协议，输出还须证明全部有序发布目的、失败和回调隔离。
3. 所有条件和 RHS 的依赖闭包只读取稳定快照允许的资源，不能读取 RNG、外部可变世界或隐含发布的原生运算。
4. 每个 RHS 按 `UpdateRHS` 对已固定的目的类型检查，捕获和提交均要求同型。`update { n = p; }` 可按 §5.5 消去精化。未选路径不被动态采样。
5. 别名已解析为规范目标身份，或有足够不相交证明；相同目标最后一次实际赋值生效，不使用语法名称猜测目标是否相同。输出 X 发布给 L 时，X 和 L 仍是两个直接目标。先按直接目标去重，再按保留写入的源码顺序展开每次发布闭包，不能把对 X 的写入吞并为对 L 的写入。
6. 所有提交操作满足已定义的写回、错误和回调隔离前提。静态无法保证的前提不得以“之后恢复”替代。

动态语义仍是先捕获全部选中右值，再按最后有效赋值顺序提交。静态效果摘要必须覆盖捕获失败之前的效果，并区分提交尚未开始和提交中违反宿主契约的错误。**捕获失败零用户目标写入不等于全局原子性或回滚保证。**

---

## 6. Block、接口与结构类型

### 6.1 统一积木描述符

现行 U1 把源码模板和积木纳入同一个概念；U2 允许同一图同时包含结构和行为。因此类型系统采用一个统一的 `BlockDesc`，不用为不同表面构造发明彼此不兼容的 Module、Graph、Prototype 类型。

```text
BlockDesc = {
    symbol: SymbolId,
    nativeIdentity: Optional<PrototypeIdentity>,
    staticParameters: ordered parameter declarations,
    interface: Shape,
    internalState: state / initialization descriptor,
    implementation: source definition | external contract,
    hostRequirement: class / binding predicate,
    summary: EffectAndProtocolSummary,
    requirements: constraints and realization obligations
}
```

无原型身份的源码积木在静态展开时生成实例；有原型身份的积木按已声明的原型契约实例化，不带编译期参数。原生积木是否封闭、哪些实例体允许哪些字段等详细语法与约束仍须服从 U1 的完整规定。

`BlockDesc` 是静态描述符，不是运行时可调用对象。`node n: B;` 创建独立实例，具有独立寄存器、事件资源及内部状态；不存在同类型实例自然共享内部状态的规则。共享世界、RNG、管理器、外部对象则须通过其共同资源进入效果分析。

### 6.2 Shape：有序接口而不是名称字典

```text
Shape = {
    controlIn:  ordered list<ControlSlot>,
    controlOut: ordered list<ControlSlot>,
    pin:        ordered list<DataSlot>,
    pout:       ordered list<DataSlot>,
    storage:    ordered list<StorageSlot>,
    target:     optional<TargetSlot>,
    structuralAttributes: versioned constraints
}
```

`storage` 保留 local 与 setting 在实际有序数组中的相对位置；不能为了实现分类方便而重排。`reg` 由 Local 存储及初始化契约描述。端口名称可重复、为空或非 UTF-8，具体原生身份与列表位置分别保存。

对于图的静态类型，可以从 Shape 生成带方向与作用域的端点类型；接口抽象不包含可变的运行期值。Graph/Behavior 的原生角色与执行方式是不同字段，不能仅根据接口类型断言底层一定执行图或函数。

精确身份匹配比结构接口相等更强。原生积木的同名、同形状乃至同 GUID 都不能跳过保存版本、目录和具体实例形状验证；加载回调可能改变槽位与实际函数绑定。

### 6.3 实例化与默认值

静态实例化检查依次完成：名字绑定、编译期参数类型与默认值、递归实例化检查、宿主 class、真实接口形状、稳定角色、连接及存储能力。

`node n: B;` 取定义或目录的默认形状。精确体列出完整槽表，按签名核对，不能当成局部修补。普通 `with` 以实例为单位，锚定保存体的 `saved_pins` 则按 §10.8 核对既有记录。

| 实例检查 | 允许与拒绝条件 |
|---|---|
| 用户积木 | 在展开的图接口上按名或静态序号覆盖，类型须一致。[拒绝](../src/language/elaborate.c#L2324) `add`、`without` 和原生运算选择器。 |
| 原生基形 | 先绑定原型、目录与设置。`extern block` 的 `pin/pout … when S` 依 bool 设置，`when N >= k` 依 int 设置且 k ≥ 1。依实例设置求实际形状，包含 Create String 等回调派生的设置。未知回调不能凭猜测补槽。 |
| 缺失与追加 | [实例展开](../src/language/elaborate.c#L2426)先形成条件槽和派生设置，再处理 `without`，然后执行覆盖与追加。省略 `target` 用 `without target;`，脉冲只能去掉本通道末尾。删除后按实际顺序重算位置。 |
| 追加 | 语法列出 `add in/out/pin/pout/local/setting`。普通展开按[通道增长能力](../src/language/elaborate.c#L1635)追加在本通道末尾，只有前五类可取得相应标志，手写 `add setting` 在此无可用标志。设置驱动的派生槽单独生成。要求新名字，数据槽给出类型。禁止已有槽、下标、target、固定通道和未命中就自动追加。[检测重名](../src/language/elaborate.c#L1667)按源名与通道。Selector 和 Switch 合成的额外动态槽也标为 `add`。 |
| 覆盖 | 歧义时用本通道序号。名与序号指同槽算重复。[原生改型](../src/language/elaborate.c#L2043)限原型允许改型的槽或实现认可的相关对象类型，之后重验所有连接。无类型无来源可写 `pin p2: none;`，不产生通用 `none` 类型。 |
| 保存名与状态 | `@[raw_name: "Saved"] add pin Alias: int = 1;` 用不同源名保存重名。该属性仅在节点 `with` 中，字符串不得含 NUL。`saved_active: true` 只标脉冲，`disabled: true` 只标 pin 或 target。三者均不能与 `without` 并用。既无增删也无状态或保存名的裸脉冲行非法。 |

最后按真实参数身份汇总来源。声明默认值只在未接线时生效。显式输入值与另一来源冲突。仅标类型的原生 pin 可表示无值并另行接线，显式 `= none` 则由实际 Local 持有空引用。输出的保存值、`as` 名和 `->` 目的可共存。保留每通道次序及 local/setting 的真实交错，不能按名字排序。

### 6.4 图端点类型

端点类型必须包含**身份、关系种类、类型、相对图边界**：

```text
CtrlSrc(g, io)           CtrlDst(g, io)
Input(τ, param)          TargetInput(τ, param, compatibleClass)
HeldValue(τ, param)      Output(τ, param)
WritableDest(τ, param)
```

这些是视图（views），不要求一个对象只具有一种角色。例如 Output 同时可作为主动读取的持值来源与发布来源；图输入在图内部是控制来源，在父图视角可能是控制目的。必须按当前关系所在图 `g` 推导方向，不能把所有 `in` 直接标为 sink。

选择器 `n.pin[0]` 解析为特定 ParameterIn 对象身份，`n.in[0]` 解析为特定控制 IO 身份。二者具有独立的序号空间。按名与按序号选中同一端点时，规范身份相同；不允许因此重复计入 any/all 或创建第二个虚构端口。选择不存在、名称歧义、索引越界、方向错误均须诊断。

### 6.5 `link` 的类型推导

表面语法统一为 `link s -> d;`。静态判断必须生成**唯一确定的关系类别**；若两种解释均可能成立，需要补充上下文/明确规则，而不能依赖后端调用顺序。

| 源视图 | 目的视图 | 生成关系 |
|---|---|---|
| `CtrlSrc(g, s)` | `CtrlDst(g, d)` | ControlLink（独立原生边身份） |
| `HeldValue(τ, s)` / `Output(τ, s)` | `Input(υ, d)` 或允许的 TargetInput | DirectSource |
| `Input(τ, s)` | `Input(υ, d)` 或允许的 TargetInput | SharedSource |
| `Output(τ, s)` | `WritableDest(υ, d)` | PublishDestination（有序列表关系） |

TargetInput 与 shared 等具体组合必须满足现行结构规则及完整的目标能力，不能仅凭表中的抽象类型认为均已实现。其他组合默认非法。不同关系具有不同的类型兼容规则和不变量。

```text
g = currentGraph(Ω)
Ω ⊢ s : CtrlSrc(g, is)      Ω ⊢ d : CtrlDst(g, id)
checkBoundary(Ω,g,is,id) = Rb
authorize(Ω,Φ,g,Control,is,id) = Ra
---------------------------------------------------- LINK-CONTROL
Γ;Ω;Φ ⊢ link s -> d ⇒ Ω + ControlLink(g,is,id) ⊣ Rb ∪ Ra
```

```text
g = currentGraph(Ω)
Ω ⊢ s : HeldValue(τ, ps)    Ω ⊢ d : Input(υ, pd)
checkNativeLink(Ω,g,Direct,ps,pd) = Rn     NoCompetingSource(Ω,pd)
authorize(Ω,Φ,g,Direct,ps,pd) = Ra
---------------------------------------------------- LINK-DIRECT
Γ;Ω;Φ ⊢ link s -> d ⇒ Ω[pd.direct := ps] ⊣ Rn ∪ Ra
```

这些检查在已知违规时无定义，成功时返回仍须核实的义务集。禁止把无授权改动作为可延后的实现选择。端点判断已经按 §6.6 核对可见性。Direct 的原生检查还要核对类型、边界和读取协议。

`LINK-SHARED` 生成另一 Input 的身份引用，要求不存在新的 shared 环，且满足来源模式的互斥条件。`LINK-PUBLISH` 在指定的有序 destinations 序列末尾追加关系，检查目标可写性、Myself、重复目的、传播环与类型契约。保存期检查和高级行为分析必须分别处理共享读取环、运算求值环和写传播环，不能以一个无类型的 DAG 检查替代。

具名 `link` 表示有独立身份的控制边。相同端点的不同具名边各自保留 `current_delay` 与 `initial_delay`。延迟字段依原生图结算，不能默认转成 `FrameCount`。无法无损表达的记录按原始契约保留。

### 6.6 `expose`、跨图引用与别名

`expose` 将直接子节点或子图的同方向 `pin` 或 `pout` 追加到所在图对应列表，建立源码别名，保留原参数身份、owner、类型和原始名称。`ExposeOK` 核验子项可见性、选槽唯一性、同向、目标别名不冲突、同一列表不重复以及编辑权限。跨多层须逐层暴露。所有别名共享来源、传播和冲突检查。

**名称权限依使用点区分。** [普通端点](../src/language/connections.c#L118)先查本图。裸名未命中才向外查，遇最近的同名声明即停，只有 `local` 或 `setting` 可从外围解析，保留原 owner。不能从外围取寄存器，须经本图 pin 引入。行为表达式按 §5.2 自己的参数表绑定。图条目的连接能力不会把外围参数加入处理器词法环境。

显式 `link` 的端口选择与 [节点槽值的路径解析](../src/language/elaborate.c#L2851)分别检查。在 `with`、输出目的和相应 `via` 展开中，限定数据名可经可见图、节点或文档脚本逐段解析，包含兄弟图的槽和输出别名。每段须能解析且末端具备对应读写视图。不能将这条规则推广为任意跨图连控制边。保存图另按 §10.8 投影已有关系。

`Ω` 维护参数身份与其多处列表位置、read source、共享链、目的传播及外部资源映射。不把多个可读路径自动视为不同资源；如果共享来源、引用或类型回调可能产生别名，效果检查必须保守合并。

### 6.7 接口抽象与替代（Core 模型，源码泛型属 Extension）

定义 `ShapeCompatible(A,B)` 与 `BehaviorallySubstitutable(A,B,C)` 两种关系。

第一种只表示接口形状符合规定约束，第二种还要求宿主条件、控制/完成协议、效果/失败上界、生命周期以及所需能力适合上下文 C。两种关系均不允许直接用另一个原生原型替换精确保留对象。

对于真实原生槽位、可变位置和身份保留接口，首版按不变（invariant）检查类型。未来若只对抽象行为接口允许输入逆变/输出协变，必须证明其适配器不会破坏原生槽位身份、复制、发布和失败协议；不能套用普通函数子类型规则直接生成连线。

---

## 7. 原生运算、表达式和控制流的静态语义

### 7.1 原生运算签名是完整的三/四维身份

现行语法使用 `extern operation` 声明一个原生运算的 GUID 与其注册函数签名。例如以下格式示意中 GUID 是元变量，不是可解析的实际 GUID：

```text
@[guid: guid"…"] extern operation Addition {
    (float, float) -> float;
    (int, int) -> int;
}
```

显式结构使用 `operation sum: O.Addition(float, float) -> float;`。结果类型必须给出，缺少输入槽按声明省略，不生成虚构可连的输入。

规范化绑定键：

```text
OpBinding = {
    operationGUID,
    declaredInputTypes, declaredResultType,
    registrationContext, targetFingerprint, closedCatalogDigest,
    orderedSearchPath, selectedFunctionSignature,
    swappedInputs,
    contractRevision
}
```

D2 规定原生运算查找。`closedCatalogDigest` 绑定此次查询涉及的完整注册函数集、父链、None 编码与查找规则版本，包括先前未命中位置的否定证据。新增更特化重载即使不删除原匹配，也会使旧查找证明失效，必须重新查找、比对绑定并重验依赖。必须记录最终注册签名、缺省输入和交换标志。原生函数的实际读取顺序、失败与输出发布走该实现的契约。不能把父类型查找或交换解释成源码的自动转换或重排。

### 7.2 区分两层重载

**结构运算绑定**用于重建或构造原生 operation：明确写出的声明类型、函数查找路径、结果类型和实际绑定都属于结构契约。

**高级表达式重载**用于定义 `a + b`、构造器及源码定义的纯运算：先根据源级声明和双向类型检查选择唯一的逻辑签名，再产生表示、求值与目标实现义务。目标可用性不能用于静默决定源级运算含义。

Core 拟采用的解析纪律：

1. 先确定名字、参数个数、期望结果类型及候选声明。
2. 按源级名义类型、语言约束与指定位置的适配形状筛选。D7.5 仅记录待证引入，不读路径事实、求值结果或证明成败。
3. 唯一候选才可绑定；无匹配或歧义诊断，不能按注册表偶然顺序选择高级签名。
4. 固化整个表达式的绑定、数值规则、效果与失败合同，再证明选定的精化义务。证明失败在原位置拒绝，不重新选解。原生查找只提供该签名的实现证据。

3C 的源码运算声明允许同一组输入类型对应不同结果类型；完整类型签名重复仍拒绝。行为表达式及运算体中的调用都按源码类型等价检查实参，用已确定的期望类型筛选结果；筛选后必须只有一个候选。无期望类型且结果不唯一时报告歧义，不默认选择任一结果。D2 的联合求解从 D7 第一阶段启用，扩展可判定的调用集合，保持现有成功绑定、求值顺序和 §7.1 的原生绑定。

### 7.3 表达式检查

对具名操作的已解析签名 `f : (τ₁,...,τₙ) → τ`，按签名检查每个实参，并合并其效果、失败及能力要求。签名本身亦有 `Ef,Ff,Rf`：

```text
resolveTypes(f, expected, arguments, jointBinding) = σ
σ = (τ1,...,τn) -> τ with Ef, Ff, Rf
(Δ₀,Φ₀) = (Δ,Φ)
for i = 1..n: Γ;Ω;Δᵢ₋₁;Φᵢ₋₁ ⊢ ei ⇐[OpArg] τi ! Ei ▷ Fi ⊣ Ri
    capturePlan(τi,result(ei),tempᵢ,Arg) = (ci,ECi,FCi,RCi)
    (Δᵢ,Φᵢ) = post(Δᵢ₋₁,Φᵢ₋₁,[ei,ci])
-------------------------------------------------- APPLY
Γ;Ω;Δ;Φ ⊢ f(e1,...,en) ⇒ τ
              ! Ef ∪ ⋃(Ei ∪ ECi) ▷ Ff ⊔ ⊔(Fi ⊔ FCi) ⊣ Rf ∪ ⋃(Ri ∪ RCi)
```

`jointBinding` 是 D2、D7.5 固定的唯一联合解。`resolveTypes` 只读取该解。参数检查按各自入口事实履行已记录的证明义务，结果在外层使用点检查。此规则对具有明确高级值返回语义的调用有效，不适用于任意 BB 原型。实参按规定顺序捕获或求值；上述集合合并不是执行顺序。`&&`、`||`、条件表达式有独立的短路展开规则，只在动态路径选中时求值相应分支。所有分支均须通过静态类型检查；经证明不可达的分支可不计入动态效果与成本，但不能用不可达性掩盖语法、作用域或类型错误。

条件表达式的两个正常返回分支在期望类型下检查，或求唯一可接受的共同类型。未定义的通用 least-upper-bound 不自动引入 union 类型、装箱或转换。无控制触发域的惰性 `wire` 选择式仅在可证明具有合格惰性实现时允许，不能插入隐藏时钟。

### 7.4 `call` 的静态调用协议

BB 调用不是表达式重载。声明的 `node` 实例提供完整接口及执行合同，`call instance(named_args);` 要求：

- 绑定具体、已存在的静态实例，具名实参唯一且匹配完整类型；未提供值的槽位具有允许的默认协议。
- 实参按源码顺序采样至调用专属存储；已连接的动态来源、显式输入值或默认来源是否冲突，按现行调用/实例规则处理，不隐藏额外读取。
- 同步完成、控制输入消费、成功/错误出口、结果可见性、发布及 reentrancy 契约已定义且具备目标证据。
- 实例及外部资源的读写效果纳入调用者摘要；不同处理器共享有状态实例时进行干扰检查。

`call` 无普通表达式返回值。异步、多出口或未明确完成协议的 BB 使用原生结构表达；新高级调用能力必须先定义其控制/结果语义。原生 BB 返回 OK 不证明 Out 代表成功；原生 Identity 忽略单次 CopyValue 错误的事实正是典型反例。

### 7.5 分支、结果与数据流

`if` 要求明确 bool 条件；`case` 对测试值采样一次，标签必须是类型一致、无重复的编译期值。非选中分支不执行，静态效果取所有可达分支的保守并集。

内建 `read(Energy[row].Points)` 与 `write(...)` 是控制动作，分别产生 `Result<int, ArrayError>` 与 `Result<Unit, ArrayError>`（逻辑类型）；现行限制其出现在 let/if-let 的顶层动作位置。数组列名、类型及宿主绑定为静态义务，行存在性仍由运行结果决定。`Err(NotFound)` 不等于底层访问协议损坏；硬错误不伪装成普通 Result。

`if let Ok(x) = result { ... }` 的绑定只在成功分支可见，其他分支按现行规则继续或执行 else。名称绑定的 Result 至少满足现行使用规则，显式 `_` 表示丢弃；通用 affine/linear Result 消费是独立候选扩展，不以本文升级既有语义。

正常分支汇合时，只有各正常进入路径都成立的初始化、寿命、范围事实才可保留。`return` 终止当前主体，`goto` 终止当前主体并执行同 FSM 迁移；无正常后继。控制流结束与整个积木 Stop 不是同一件事。

### 7.6 有界循环与成本

`for i in a..b step s` 的 `a,b,s` 按入口顺序各求值/捕获一次，索引为只读 int，步长非零；范围的开闭与正负方向按现行语义处理。其精化与成本约束不依赖运行中后来修改的原始边界来源。

`generate name for i in ...` 则要求静态范围、有限展开、实际有符号索引和稳定生成器路径，静态生成成本与运行图预算独立计算。二者必须复用相同的区间规范，不能共享错误的运行/展开计数算法。

循环的效果上界取所有可能迭代的资源访问；成本使用可验证的迭代上界及 body 上界。不能证明有限成本、存在零步长可能或超出目标预算时，按语言与目标义务拒绝该综合，而不是隐式截断执行。

### 7.7 原生启动与行为求值

同一表面运算须先确定执行者。绑定产生 `(执行域, 签名, 数据源, 触发输入, 结果位置, 后继出口, 失败协议)`。后三项按适用位置记录。不能凭中缀符号或打印出的名字互换下列实现。

| 形式 | 采样和结果 | 检查重点 |
|---|---|---|
| 处理器表达式与源码纯运算 | 到达表达式时求值，参数按值捕获 | §7.3、D2 的受检算术、短路与故障前缀 |
| `wire` | 消费者拉取时计算，无隐式持久槽 | 中缀整型运算须满足该入口的范围和目标证明。显式原生运算调用按实际签名，不能以相同中缀形式代换 |
| `operation sum: Addition(int, int) -> int;` | 参数运算的来源和结果端口 | 按 §7.1 绑定原生重载及交换标志，核对求值环 |
| `node op: Op<Addition>;` 或 `via` | 节点被脉冲启动时取数，输出保持到再次计算 | 尖括号选原生运算。检查实际原型、设置、参数、输出、启动与后继，节点与参数运算的调度不同 |

**两类 wire。** 普通计算线限 int/bool，[检查两臂](../src/language/connections.c#L293)和依赖环，不能从可变初值证明范围。按[构建准入](../src/build/declare.c#L1230)检查未绑定输入、范围和目标惰性合同。最外层若是已声明的[原生运算调用](../src/language/elaborate.c#L3171)，则生成参数运算及数据边，最多两个位置实参，取图参数、有效限定路径或许可的相关对象类型视图。结果可为其他实际签名，如 `wire n: string = O."Get Name"(o);`。拒绝字面量冒充参数和无效签名。源码 3C 定义不走此路径。原生调用须另核验拉取、副作用和失败，不能从 `wire` 推出纯度。

`x = e via n;` 要求可发布到的既有 Local 或合法图输出。不能用复合赋值。`let x = e via n;` 给本图节点输出建名，作用等同相应 `pout … as x`，无快照，无类型标注，不接受 `_`。不得与本图既有声明重名，可遮蔽外围名字。同一 Parameter Selector 多个启动点命名同一输出时须一致。读取该名依赖实际端口的最近一次值。普通 `let` 的作用域和捕获规则保持 §5.5 的定义。

`via` 的操作数和目的按节点真实槽绑定。Identity 复制和 Parameter Selector 选入须匹配实际输入。原生 [Op](../src/language/elaborate.c#L3918) 用中缀 `+ - * /` 或一至两个位置实参的原生调用，运算名必须一致，取模写 `O.Modulo`，不接受 `% via`。[if](../src/language/elaborate.c#L4010) 可用 Binary Switch 的 Condition 或 Test 的六种比较。`case … via` 的 Switch On Parameter 每臂一个标签，默认出口为 0，从零计的第 i 臂使用索引 i+1 的 pin 和出口。判断和选择的分支由原生出口启动，按实际槽序对齐，不能把 `if … via` 当作先在处理器中求一个 bool。节点常量不单独决定 pin 类型。已绑定提升体中的专用节点调用另按绑定记录检查。

原生结果按《语言修订》§3.13.9 的节点语义核对。Test 比整数先转 float，字符串按字节比较且空指针排在前面。原生整数加减乘回绕，标量除零按除数 1 计算并报告，原生 Modulo 对负余数加除数，零除得零。源码 `-1 % 3` 得 −1，原生 `O.Modulo(-1, 3)` 得 2。以上差异必须进入效果、失败和翻译验证。显式原生调用不能借用处理器的 Fault 合同。

[W_FLOW_VIA 用例](../tests/file_pulse_links.cmake#L2194)要求对可静态识别的精度风险、零除数和常量溢出给出警告。要看比较方向，`n > 16777216` 有风险而 `n < 16777216` 无此警告。运行值未知或已显式点名原生运算时不能机械地报警。相同位置多次展开只报一次。无警告不能证明两种运算等价。

---

## 8. 效果、失败和局部推理

### 8.1 效果是集合上界，轨迹是有序事实

核心效果原子采用资源索引：

```text
Read(r)        -- 读取普通存储或外部资源
Write(r)       -- 修改资源
Evaluate(o)    -- 主动执行原生运算/求值协议
Publish(r)     -- 按目的列表复制传播
Invoke(i)      -- 执行具体 BB/原语实例
Activate(p)    -- 控制激活
Subscribe(e)   -- 建立/更新事件登记
Schedule(t)    -- 建立/替换具名定时槽
Cancel(t)      -- 取消登记或作用域资源
Transition(s)  -- 状态迁移及其资源效果
External(x)    -- 其他外部请求或设备效果
```

其中 `r`、`i`、`p` 等均为规范资源身份或其保守集合。`Evaluate`、`Invoke`、`Publish` 必须递归包含实际合同规定的间接资源读写，不能只作为不透明名称掩盖副作用。未知合同取对应资源域的 top；资源域也未知时取全局 top（`⊤`）。

定义效果偏序 `E₁ ⊑ E₂`：前者的每种可能效果均由后者覆盖，允许资源集合的包含关系。`⊥` 是无效果，`⊔` 为最小可用保守合并（精确集合时是并集）；未知效果不得当作空集。

效果集合只回答**可能发生什么**；调用、求值、写回、发布、失败与时间的实际次序由 Core 动态语义和观察协议给出。顺序语句 `s1;s2` 与 `s2;s1` 即使 `E` 相等，也不自动等价。

### 8.2 资源与别名

资源身份可以是私有 Local、原生 Parameter、Output destinations 闭包、对象属性、DataArray 列、管理器表、随机源、消息队列、定时槽或外部 provider。

静态资源精度采用逐步细化：例如 `DataArray(A, column=Points, row=*)` 先作为整列资源，只有在对象身份、列布局、行地址和访问时间均有证明时细化到单元格。对象位置按有效身份与属性区分，不以显示名或当前整数 ID 判定不相交。未知原生调用必须保守覆盖它可触及的外部资源。

对两个资源描述符 `r1,r2`，`MayAlias(r1,r2)` 必须保守；无法排除相交视为可能相交。发布链、类型 copier、原生调用及可能的动态外部关系均可能引入间接写入。静态别名信息须绑定其有效的结构/运行范围；改变结构、绑定或类型可能使原证据失效。

例如 `link X -> L;` 将本图 `pout X` 发布到 `local L`。提交 `update { X = 1; }` 的派发者具有 `Write(X)` 和 `Write(L)`。同批可能读取 L 的另一个处理器须有显式偏序、互斥或已证屏障。缺少排序证据就拒绝，普通赋值同理。若同组 RHS 读取 L，应观察提交前的值。[数据连线](../src/language/connections.c#L479)及[行为检查](../src/behavior/check.c#L2249)允许该发布方向。[当前资源索引](../src/behavior/conflicts.c#L61)通过 `nmf_parameter_written` 追踪处理器直接访问的 local 和输出。同一参数的同阶段读写或写写冲突需要 `order` 或互斥证明。索引尚未据发布边将 X 的写扩展到 L，也没有为节点和处理器之间的全部访问建立偏序。前述间接冲突属于 Core 判据，见 PL-03、EF-02。

节点写入在行为访问之外发生。处理器 `emit n.in[0]` 只请求激活，本次访问结束后节点才运行，下一次访问才可能观察到它的写入。Core 在每个重新进入点按可达节点写集撤销受影响的存储事实。普通 `let` 的快照只在本次词法生存期内不受写入影响，不能跨 `then` 或批次。跨访问的定时参数仅随仍有效的登记显式保留，引用寿命须另验。若没有调度或不相交证据，不能据此跨访问复用读取或断言确定的最终写者。

### 8.3 纯度不是没有读操作

需要区别三个谓词：

```text
StableRead(e, context)    -- 读取受约束、在要求范围内稳定的值
Pure(e, context)          -- 无外部状态修改/发布/控制；读取与求值满足确定性合同
Total(e, context)         -- 不会产生该语义域的运行失败，且有终止保证
```

纯 `a+b` 可以读取寄存器，也可以因为溢出失败；`Pure` 不要求 `E = ∅`，也不推出 `Total`。随机源即使实现无显式写参数，也会改变共享 RNG 状态；世界/时钟读取即使不写，亦不是可随意移动的稳定读。

- 普通 `wire` 要求依赖闭包符合纯惰性读与目标实现合同，不产生隐式控制，每次按规定求值。§7.7 的原生运算线以实际拉取和发布合同计效，不能自动缓存。
- `update` 进一步要求进入组时允许的稳定快照读取，不能用 `Pure` 单独代替捕获、写回和隔离前提。
- CSE、提早求值、跨 handler 移动、分支折叠与死代码消除分别证明观测等价，不能仅看效果集合为空或值数学相等。

### 8.4 失败系统

| 类别 | 静态或动态含义 |
|---|---|
| Rejection | 编译期语法、绑定、类型、约束或目标能力未满足；不得发布产物。 |
| ResultError | 已定义的可恢复领域结果，例如 `Err(NotFound)`，可通过现行分支显式处理。 |
| Fault | 已定义的运行错误，终止对应正常路径；保留此前已发生的效果。 |
| OutsideModel | 语义模型尚未覆盖或宿主违反定义域；不是一个任意合法源码成功后继。 |

`F` 是运行期失败事件的上界，按类别、位置、触发条件、前缀效果及后继协议索引。组合规则中的 `⊔` 在同一入口下取并，未知为顶。顺序组合先把后项的前提沿前项正常后继回代，并把前项已有效果加入后项的失败前缀。分支合并前附上到达该臂的条件。无法精确表达时只能放宽上界。记录 `Fault` 与 `ResultError` 的发生，即使 `Err` 后被分支处理也保留发生记录。另以控制边区分处理与向外传播。`Rejection` 和 `OutsideModel` 单独报告。失败是正交于值类型和效果的判断，不是所有操作自动返回 `Result`。编译器在 lowering 时必须保留对应失败协议。对正常执行保证依赖的宿主前提遭破坏时，应报告明确的模型/契约失败，不从形式证明推导未规定状态的结果。

### 8.5 效果合同与组合

一个积木对外暴露的摘要至少包含：每个可调用/触发入口的效果上界、可能输出、同步/异步完成、异常、状态所有者、作用域资源及生命周期动作。多个独立实例可复用同一摘要模板，实例化时替换私有资源索引，同时保留共享外部资源身份。

对顺序组合，效果可保守并集；对选择，合并可达分支；对静态有限循环，按可能索引展开或取保守资源范围；对 `after`，必须将登记动作的立即效果与回调主体的未来效果分离。注册回调不代表主体已执行，`emit` 也不能把接收者假定为同步调用。

边沿冻结阶段的读取、消息重登记、FSM enter/exit、Start/Stop 及对象析构等均必须进入相应的时序效果摘要。缺少回调合同不能将它从摘要省略。

### 8.6 读写冲突只是非干扰证明的起点

定义两段动作 `A,B` 的可能读写资源集 `R_A,W_A,R_B,W_B`。若存在别名：

```text
W_A ∩alias (R_B ∪ W_B) ≠ ∅  or  W_B ∩alias R_A ≠ ∅
```

则在它们可能相遇的范围内需要顺序或互斥证明。即便读写无交集，仍须考虑控制激活、消息、时间、错误、共享调用实例、生命周期、调度预算和有序发布。效果无冲突不是完整轨迹可交换的充分条件。

Core 将冲突分析结果明确分成 `Disjoint`（已证明不相交）、`Ordered`（有适用域的顺序证明）、`Excluded`（有互斥证明）、`Conflict`（发现违反约束的可能路径）及 `Unknown`（证据不足）。`Unknown` 不能作为安全证书；新高级构造需要证明其必要前提，保留原图的未知影响可按结构编辑规范报告，但不宣称行为保持。

---
## 9. 生命周期、事件、时间与引用寿命

### 9.1 作用域与资源所有者

必须区分以下五种范围：

| 范围 | 决定什么 |
|---|---|
| 词法 scope | 名称是否可见，`let` 的绑定及静态声明解析 |
| 实例 scope | 哪个积木实例拥有 Local、reg、私有 BB 及状态 |
| 激活 scope | 哪次 Start 或状态进入使事件资源有效 |
| 对象 lifetime | 某个 CK_ID 在 Context 中对应哪一次对象寿命 |
| 编辑 region | 哪个 Overlay/根拥有修改、删除和恢复的结构权限 |

它们不是一种通用所有权。一个 `let` 可以在词法范围内保存值；某个定时槽则属于最近的积木或状态，执行离开词法块不必销毁它。对象被引用不意味着被该语言实例拥有；`ref` 绑定结构也不获得编辑权限。

### 9.2 弱身份、有效引用与使用前提

Core 以 `Ref<C>` 表达逻辑对象类型，附带引用来源与寿命义务；不要求用户给每个对象声明写 lifetime 泛型。

```text
RefInfo = {
    class: ClassId,
    identitySource: external binding | captured value | runtime reference,
    representation: bare CK_ID | checked lifetime identity | host-protected reference,
    evidence: none | validated at use | lifetime premise,
    scope: validity conditions
}
```

`Live(r, k)` 是在指定使用点或有效区间 k 中，`r` 仍然表示所捕获对象寿命的证明事实。它不是从一次普通对象查询就永久获得的能力。

```text
Γ;Ω;Δ;Φ ⊢ e ⇒ Ref<C> ! Ee ▷ Fe ⊣ Re
capturePlan(Ref<C>,result(e),temp,Deref) = (c,Ec,Fc,Rc)
(Δ₁,Φ₁) = post(Δ,Φ,[e,c])
memberContract(C,member) = (K,τ,M)     ClassOK(C,K)
livePlan(Ω,Δ₁,Φ₁,temp,M) = (guard,Eg,Fg,Rg)
(Δ₂,Φ₂) = post(Δ₁,Φ₁,[guard])
accessPlan(Ω,Δ₂,Φ₂,temp,M) = (a,Ea,Fa,Ra)
---------------------------------------------------- DEREF
Γ;Ω;Δ;Φ ⊢ access(e,member) ⇒ τ
    ! Ee ∪ Ec ∪ Eg ∪ Ea ▷ Fe ⊔ Fc ⊔ Fg ⊔ Fa ⊣ Re ∪ Rc ∪ Rg ∪ Ra
```

这里给出有返回值的成员读取。`M` 指明所需类 K、使用点、返回和失败协议。只求值 e 一次。`livePlan` 可用有证据的存活前提生成空动作，或按合同检查非空、动态类与对象代次。两种策略均须保证到实际访问为止有效，否则拒绝。只有正常边执行访问，guard 失败按协议计入 F，使用后的事实按 §4.2 对整个动作序列取 `post`。

使用点校验必须区分 Context、CK_ID 和 lifetime；同号同名同 class 的新对象不满足旧捕获身份。`reference_snapshot` 保持原身份而不是对象内容。若宿主保证有效区间内不会销毁或替换对象，该保证可消解部分动态检查，但必须绑定明确宿主契约，且不被期间允许的效果破坏。

控制流分析应使寿命事实失效：跨未知原语、可能销毁对象的调用、跨帧延迟、跨状态迁移或其他改变绑定的事件边界时，不保留未经证明的 `Live`。普通数值 snapshot 可按契约跨时间边界稳定，弱引用只能保留身份并在使用时验证。

允许将 `WeakRef<C>`、`LiveRef<C, scope>` 作为未来源码表示；本版仅定义内部证明事实，避免把 Rust 式静态借用生命周期无条件推广到可被外部宿主修改的世界。当前高级引用失效仍遵守既有 fault 协议，通用 `upgrade` 与可恢复失效结果尚未采纳。

### 9.3 EventDesc：事件作为静态组合描述符

```text
EventDesc = {
    origin: input pulse | internal pulse | sibling output | frame | message | sampled edge | lifecycle,
    delivery: single activation | coalescing | bit-latching | one-shot reregister | sampled,
    owner: activation scope,
    phase: lifecycle | ordinary,
    readsAtFreeze: resource/effect summary,
    registrationEffects: resource/effect summary,
    prerequisites: constraints
}
```

同一个事件描述符类型不表示可任意互换的投递策略。现行 `any`、`all` 接受规定的脉冲路径，不能把任意 `EventDesc` 当作通用操作数。`message` 是特定目标/类型上的一次性等待及重登记协议，不是无限可靠消息队列；`rise/fall/change` 需要符合比较、纯采样和基线协议的表达式。

类型检查需要确定事件成员的规范端点身份、所属图/状态、目标绑定、重复成员、初始资源、重入/取消与证据。`n.out[0]` 与 `n.out["Out 0"]` 若解析到同一个端口，不允许重复列出。生命周期输入不能又作为普通事件成员。事件描述不提供运行期事件对象、任意事件队列或隐式数据变化触发。

### 9.4 批次语义与 `order`（以现行 §3.7 为准）

事件及效果检查必须建立在当前规范的相位模型上，而不是旧版“普通处理器执行后再采样边沿”的规则：

```text
Lifecycle processing
    ↓
Freeze ordinary eligibility and edge samples
    ↓
Dispatch eligible ordinary handlers
    ↓
Freeze ready timer registrations
    ↓
Dispatch eligible timer continuations
```

此图只展示静态分析所需的屏障，不替代完整运行时转换规则。

Baseline 的关键约束：Stop 优先并丢弃同批普通事件，Start 成功初始化后才能准入普通事件；边沿在生命周期之后、普通处理器之前统一采样，首次进入仅建基线。普通处理器的同批写入不能改变已经冻结的边沿。状态迁移（包括自迁移）作废旧激活的剩余资格，新激活的普通事件从下一批准入。定时回调独立按冻结的登记代次判断。模块 frame 与状态 frame 的去重依据分别为活动帧和状态激活内的合格访问；不可用一个全局布尔位替代。

消息冻结时消费待处理的首个匹配投递，派发前同一作用域被该投递唤醒的处理器按现行协议共同重登记；重登记前后的消息不能任意混入同一批。`all` 在冻结时锁存成员并清除已满足的组，退出/重启清空。

`order a < b;` 建立的是**同批已就绪派发端点之间的偏序边**：

```text
OrderEdge = (scope, phase(a), identity(a), identity(b))
```

类型/约束检查必须解析具名 handler 或 timer，允许前向引用及规定的状态限定名，检测环、拒绝反向阶段边和不合法的生命周期端点。阶段屏障已保证的正向约束不需要额外执行节点。默认派发顺序与有约束阶段的线性化规则见 D5。定时器在同阶段受 `order` 约束，其余按声明顺序派发。

顺序证明只能用于其适用域：当 `a,b` 同批且均有效、就绪时，`a` 在 `b` 之前。不能由此推出 `a` 一定就绪、一定成功、其状态代次没有失效、跨不同访问也有相同顺序，或 `a` 的写入会影响本批已冻结的边沿采样。

Core 的 happens-before 证据包括：同一正常执行路径的语句顺序、现行阶段屏障、同批 `order` 的传递闭包、经证明的显式控制因果及受验证的外部调度契约。它们必须携带批次、激活与访问范围；原生 priority 和文件声明顺序不自动获得全局顺序证明。

#### 9.4.1 图转发、后继和闭环

本节以普通图展开为基线。文档绑定中的原生调度恢复另按 §10.9 核对，不可套用普通图对空体、来源数和目的数的准入条件。

1. 先按语法位置分类。`flow (event) { … }` 是图条目，`flow` 在其他名字位置仍可作标识符。`on h(event)` 恒为行为，即使只含 `emit`。旧的无名 `on (Go)` 报语法错误。状态和普通锚定保存体不接受 `flow`。内部 `flow@N` 不可声明为处理器或用作 `order` 端点。
2. [转发](../src/language/elaborate.c#L5012)只接受[本图输入或直接子节点、子图输出](../src/language/elaborate.c#L4987)，或以这些脉冲为位置实参的非空 `any(…)`。目的为本图输出或子节点、子图输入。内部 `pulse` 可经 `link` 中继，不能直接充当这里的裸端点。将 `via` 和 `then` 展开后，主体只剩对合法输出或子输入的 `emit`。每个来源与每个目的配对建边，空体不建边。拒绝 `all`、消息、普通赋值、普通 `let`、裸行为条件、循环和登记定时器。图上存在 `reg`、生命周期或其他行为也不改变分类。转发不做处理器的就绪合并。
3. 对 [via 赋值](../src/language/elaborate.c#L4185)检查后续同级语句对所写名字的读取，包括嵌套表达式。发现即拒绝，要求经 `then` 读取。子节点输出触发且优先级相同也不豁免。该检查不能证明隐式节点读取或不同路径别名无冲突，Core 需另验 §8.2。
4. [then](../src/language/elaborate.c#L4908) 以被启动子节点的指定输出作新触发，启动点须唯一，所跟随的出口不能另有读者，未选出口可另接。[普通展开](../src/language/elaborate.c#L4661)省略出口时构造 `out[0]`，[绑定文档](../src/documents/document_scripts.c#L5191)只在出口唯一时推断。Core 统一要求多出口显式选择，跨入口举例使用 `then out[0] { … }`。不能跟随本图输出、在循环或 `update` 中使用，或捕获前一处理器的词法局部量。普通展开只处理图条目级处理器和转发中的 `via/then`，不扩展到状态内处理器或定时回调。具名处理器中带后继的语句必须结束所在执行路径，后继是另一个行为派发点。转发的后继仍为转发，不能从链路推导同步执行、必达或只触发一次。
5. 同一来源的转发连线跨 `flow` 条目[按末语句先建](../src/language/elaborate.c#L5116)，独立 `link` 保持声明顺序。同优先级、同帧、未在等待的节点由子输出唤醒时，后唤醒者先运行。图输入、不同优先级、跨帧或已经等待的节点不能靠文本顺序串行化。处理器 `order` 不给原生边排序，原生边也不生成处理器 `order`。
6. [loops 标记](../src/language/loops.c#L231)只用于连线或由连线承载的 `emit`。从目的沿可能的控制路径能回到来源才允许，包含延迟边，排除数据边。节点可从任一输入到任一输出，同图行为与定时器合并保守考虑，子图还要检查经外围返回的情况。定义期可假定外围回接，实例期重查。托管已有节点按可能互通处理。标记合法性和同帧有界性分开判断。无回路却标记为错误，已证有界可不标，未证有界的同帧环按现行规则未标报错、有意标记告警。标记不构成终止证明。

### 9.5 时间域与类型

将时长描述符内部建模为 `Delay(c)`，其中 `c` 为不可隐式互换的时钟域：

| 时钟域 | 定时槽声明与登记 | 静态与运行约束 |
|---|---|---|
| ActiveFrames | `timer task: frames { ... }`，`after task(N);` | N 为编译期非负 int；N≥1 计数后续观察到的活动帧，动态帧数未开放。 |
| EngineTime | `timer task: time { ... }`，`after task(250ms);` | 有限非负时长；以规定引擎步长累计，登记帧可贡献 dt。 |
| MonotonicTime | `timer task: wall { ... }`，`after task(250ms);` | 有限非负时长及宿主单调时钟协议。暂停时计时可推进，派发仍需合格访问。原生综合由 libnmo 扩展 profile 启用。 |
| GraphSettlement | 原生控制 Link 的延迟字段 | 属于原生结构，不是高级定时槽的可互换时钟。按所属图结算次数解释。 |

`time` 是带毫秒单位的值类型。槽的时钟决定如何解释时长，不能从相同的 `time` 实参推导引擎时间和单调时间可互换。时长合法性可由精化证明，也可在现行允许的位置执行已定义的运行检查。非法时长走指定错误协议，不自动取绝对值或夹到零。

### 9.6 定时捕获、登记和取消

槽的 `timer name(params): clock { body }` 与各个 `after name(duration, key: value);` 登记点分别检查：

```text
RegistrationSummary = duration evaluation + ordered argument captures
                    + replacement of the named registration
ContinuationSummary = effects/failures/requirements of body at later admission
```

时长先于具名实参采样，实参按登记点的源码顺序捕获，而不是按声明的参数顺序。回调绑定槽参数的只读快照，不隐式捕获登记处理器的 `let`。回调可见的 `reg` 在回调执行时读取；外部对象的绑定和使用仍受寿命前提约束。参考解释器支持 `int`、`bool`、`time`、`vec3` 槽参数。基础原生综合支持前三种，`libnmo-entity-v1` 额外支持 `vec3` 捕获，按实际目标证据核验。

同一静态槽只允许一个当前登记，重触发 restart，不建立队列。登记键至少区分 `(Instance, Scope, Generation, Slot, Ticket)`；所有权由最近的积木或状态确定。同一所有者内名称唯一；`cancel name` 必须绑定到允许的同所有者槽，可按规定前向引用。取消幂等，不取得其他状态的资源。

时长及所有实参均成功捕获后才替换旧登记；失败保留旧登记。触发前消费匹配的当前登记，回调重新登记的新任务不能被旧任务的尾部清除。

**现行时间准入规则：**生命周期或普通事件在到期集合冻结之前登记的零时长回调可以在本批派发，但不能内联执行。定时回调及其同步触发的 enter 新建或替换的登记，最早在下一活动帧执行；同一帧的额外图访问也不能放行。此规则取代上一版草案中“下一次访问即可”的较弱要求。

证明义务 `NoStaleDelivery` 必须覆盖 Stop、restart、cancel、状态退出与重入、同帧多次访问、票据耗尽/复用以及回调重新登记等路径。目标使用有限位宽计数器时须证明不会误匹配；不能将整数代次通过 float 近似比较。暂停不等于 Stop，定时资源保留/推进按具体时钟域处理。

### 9.7 FSM 与生命周期检查

FSM 状态为有限静态标识集合，有且仅有一个初态；状态拥有独立激活代次及事件资源。`goto S` 只在当前 FSM 允许的主体内绑定到已声明状态，并结束当前主体。enter/exit 的允许动作集与现行规则一致：enter 可注册定时器但不能直接 goto；exit 不登记新任务、不 emit、不迁移。exit、enter、Start/Stop 的效果必须与触发它们的控制路径组合分析。

[生命周期检查](../src/behavior/check.c#L2376)覆盖寄存器、FSM、订阅、any/all 行为、frame、边沿、定时器、时间参数和实体等用途。使用 time 的源码运算还在绑定后复查。`flow (any(…))` 的转发本身无此要求。Start/Stop 端点须为当前实例输入脉冲且用途不冲突。初始化与状态准入必须遵守 §3.7 的顺序；失败不得启用未完整初始化作用域。静态互斥证据只在同 FSM 的当前激活状态条件下成立，不保证已经排队的旧事件或任意原生控制激活自然失效。

---

## 10. 结构演化、权限与保真静态语义

### 10.1 编辑不是运行效果

`script`、`overlay`、`ref`、`replace`、`delete` 操作文件结构与生成账本。它们需要独立的编辑 footprint，而不是复用运行 `Write` 取得编辑权限。

```text
Footprint = {
    reads: origin selectors and structural preconditions,
    owns: existing or generated ownership closure,
    writes: exact structural fields / ordered memberships,
    consumes: replaced anchors,
    creates: role keys with compatible shapes,
    restores: origin records and routing,
    dependencies: external references and proof obligations
}
```

结构对象的类/原型类型、所属集合、可修改字段及权限均需验证。`ref name: node<Prototype> = selector;` 是 Edit 阶段的身份与类型断言，不调用该 BB，也不将所引用对象转移到当前所有权范围。

### 10.2 脚本与图区域

普通 `script` 的完整声明仅对指定根的合法所有权闭包求差分；其他根保留。`overlay` 的省略表示保留；只有显式删除、replace 或当前选中的具名生成区域内部差分能够删除对象。具名 generate 的本次索引集合与历史集合差分须遵循现行稳定角色规则，范围收缩不越过区域边界。

新建、删除及 rewire 必须核对外部引用、类型/原型、owner、所有有序关系与 opaque payload 的引用重映射能力。文件 ID 选择器绑定 origin 及摘要；不能依靠名称、当前运行 CK_ID 或任意缺失旧边推断已合法执行替换。

**托管区域按前像绑定。** 《语言修订》§3.30.7 的选择器规则区分根、子项、边和保存值。匹配前先固定原件、摘要和所选根。不能凭后续操作产生的同名条目补足原始身份。

| 选择器 | 结果与权限 |
|---|---|
| `script("Main")`、`script(file_id: N)` | 只在根脚本中唯一命中。与 `script S on …` 的宿主选择分开。 |
| `ref …: node<T>`、`ref …: graph` | `path` 的名字段逐级匹配直接子项。重名用原始兄弟顺序中从零起算的 `occurrence`，`name`、`raw_name` 互斥。按 ID 只选根的直接子行为，再核对种类与原型。 |
| `ref …: link` | `edge(a.out[0], b.in[0], delay: D, current_delay: C)` 在同一父图按两端及两个延迟唯一选中。D 对应保存的 `initial_delay`，C 对应 `current_delay`。两项[各写一次](../src/language/connections.c#L612)，均须为范围 [−32768, 32767] 内的静态整数。 |
| [保存参数](../tests/file_regions.cmake#L958) | `ref seed: parameter<int> = parameter(file_id: N);` 要求选中脚本闭包内 Local 或 Output，精确匹配 GUID。作为结构值复制保存值，不给参数建立可写别名。 |
| 保存对象 | `ref receiver: object<Behavior> = object(file_id: N);` 的类型须为对象引用类型，核对实际类可赋给声明类，保留对象身份。 |

后两种保存别名只读，须显式类型和原始 `base_sha256`。ID 可用编译期整数表达式，值在 1 至 4294967294 内。禁止作为脉冲、写入目标或删除对象。写出闭合区域时分别落为 `saved_value(file_id: N)` 与 `object(file_id: N)`。回放在原件身份下重查类型、归属和引用，禁止借用当前运行 ID。

[替换延迟边](../tests/file_regions.cmake#L583)时，原边身份和两个延迟保留在进入区域的一段，离开区域的一段立即传递。平行边保持原样。账本保存被消费的边及走线，复用须匹配既有区域，删除须恢复原边和原走线。新建区域内部的[具名平行边](../tests/file_regions.cmake#L1314)各自保留身份与两项延迟。分别重验原件、重载产物、删区结果和补丁回放，不能只核对区域源码。

### 10.3 对象、文档和字段判定

下列规则适用于《语言修订》§3.13.2中的 `class_decl`、`object_decl`、`document_decl` 和 `object_edit`。先确定入口、格式与目录，再解析符号和字段，最后检查整张图。把跨字段约束留到最后，避免用源码顺序裁定近远裁剪面或引用是否成立。`D` 表示选定模式下的文档快照，`S` 表示按类、字段和格式绑定的 Schema。

```text
Γ;Ω ⊢ extern class C : Class ⊣ R
Γ;Ω ⊢ object x:C : Object<C> ⊣ R
Γ;Ω;D ⊢ selector ⇝ (identity, schema, permission) ⊣ R
S;D ⊢ path ⇝ (canonicalPath, δ, writeSet) ⊣ R
Γ;Ω;D ⊢ fieldValue ⇐ δ ⊣ R
```

- `extern class` 可重述内置类或按类号声明别名，核对基类、字段类型、可用版本与目录一致性。同号声明须兼容，未知字段、冲突契约及冒用保留类号均拒绝。类名不会注册参数 GUID 或执行插件。[顶层 `behavior`、`extern behavior`](../src/language/parser.c#L3621) 分别按 `block`、`extern block` 绑定，`object b: Behavior` 属于文档对象，`raw behavior` 属于保存记录。
- 普通创建模式先登记文档内唯一的对象及根脚本符号，再解析可前向引用的 `&symbol`，包括引号名。`script` 的宿主符号须指向可绑定的 BeObject，`none` 表示无宿主。按字段核验目标类、可空性、基数、顺序与共享。显示名可重复。两个引用同一纹理的材质共享一个身份。同一实体在两处 Scene 中有两个独立成员描述，按场景、成员和各自保存槽区分。
- `document` 至多一项。普通创建时显式 `objects` 必须恰好覆盖所有对象与根脚本各一次，省略取声明顺序。核对附件、管理器、插件表及外部依赖。v8/v9 索引模式另按格式核对表序、持久 ID、引用编码、版本和字段出现次序。锚定对象断言和 `raw object` 依赖原件摘要。`--records` 的精确容器记录单走布局验证，不能混用这些入口来取得创建或编辑权限。
- 逐字段检查值域、枚举、单位和相应数组或记录结构。`DataArray` 按列顺序检查行宽与单元类型，参数列的非空引用须指向匹配 GUID 的参数对象。参数的文本、字节与引用表示按 GUID 及保存合同选择。关系闭包另查实体父链、组环、Scene 成员与相机、Level 归属、脚本 owner 与子图 parent。未知字段只可按 §10.7 的保留入口处理。

**脚本创建的对象。** 在支持脚本引用的文档字段中，`&s` 可指脚本的 Behavior，`&s.g` 和 `&s.g.wait` 可指相应[子行为](../tests/file_script_refs.cmake#L104)，`&s.g.wait.in["In"]` 指该脚本下相应节点的输入脉冲。先绑定脚本、图路径、端口方向和保存名，记录待解的预期引用类。脚本建好后核验唯一目标、类和所属文档，[重定向](../adapters/libnmo/document_compile.c#L83)临时引用，再验证完整引用图。缺节点、缺端口或用行为参数指脉冲均报错，不能把替身作为最终记录。嵌套状态块中按保存对象 ID 编码的参数 `reference` 仅取相应 ID 或 `none`，不可套用符号语法。参见[正例与拒绝用例](../tests/file_script_refs.cmake#L23)。

**按状态保存的参数。** `Collection` 的 `{objects: [host, object(file_id: 2), host]}` 是有序对象引用列表，允许重复和空列表。只接受文档实际保存的对象，拒绝多余字段、未知名和无效编号。区分[构建期保存编号](../src/build/values.c#L126)、[宿主引用](../adapters/libnmo/storage.c#L124)与文件中的表位置。编译、重排、删除和重载均按对象身份核对，不能把编号数组当无引用的 bytes。移除成员还要符合所用编辑模式的删除契约。2D Curve、Dependencies 等按各自合同编码，不能从同为子块推导可互换。

### 10.4 插件契约与状态块

[私有字段契约](../src/documents/private_fields.inc#L67)要求显式插件类号在 94 到 2147483647 之间，基类为 `Object`。规范 `sections` 和具名段限于 94 到 255。`@[class: 145, section: 8, format: 9]` 只适用于 v9，`format` 须附着于段合同，省略才允许 v8/v9 共用。单一 uint32 标记从首字段开始，多段按各段首字段到标记的有序映射解释，首段覆盖首字段，边界严格递增、标记唯一、无空段。段字段不得冒用固有字段，所有声明的私有字段按保存次序各编码一次，拒绝缺项、多项或与 `chunk`、`sections` 混写。

按《对象模型》中的插件私有字段与状态块契约核对整数范围、有限分量、矩阵、字符串长度和对齐、GUID 字序、引用类与数组。每个嵌套 `StateChunk` 单独校验头、版本、长度、段链、对象/管理器/子块三类重定位。对照契约逐段复算偏移，拒绝重叠、越界、指向段头或目标缺失。改变变长字段后重算后继偏移与重定位。只重映射合同标记的引用，区分表索引与保存 ID，等值整数保持原值。`chunk` 的原始字节保留需校验序列化和类号，不能反推字段或插件运行语义。

### 10.5 对象 Overlay 与批次判定

**绑定。** 以批前快照 `D₀` 一次性解析全部选择器与 RHS。`object("name")` 必须唯一，`object(file_id: n)` 的 n 在 1 到 4294967294 内。文件 ID（包括成员和嵌套 RHS）、`document()`、`manager(guid"…")` 需要匹配的 `base_sha256`。编辑值用 `object(...)`，创建用 `&symbol`，数组与记录递归遵守同一规则。`member(...)` 在选中场景内定位已有描述。下标为从零开始的 uint32 字面量，按原列表查界。选择器绑定不转移所有权。

| 目标 | 可提出的编辑 | 必须拒绝 |
|---|---|---|
| `object(...)` | 一个或多个 `set`，按已绑定类和模式检查字段、成员或合法下标 | 歧义、未知路径、跨入未授权脚本内部记录、类型或版本不合 |
| `document()` | `set` 限 `files`、`managers`、`plugins` 及合同允许的子路径 | 改写对象顺序或任意容器元数据 |
| `manager(guid"…")` | 唯一记录，恰好一次 `set chunk = bytes"…";`，整块验证 | 重复 GUID，或同批还写 `document().managers` 的任一路径 |
| `object(file_id: n)` 删除 | 单独的 `delete;`，同批可有其他对象的赋值或删除 | 按名删除、重复删除、同一对象既写又删、级联删除 |

**重叠。** 将名称、文件 ID、成员和下标规范为同一文档内的真实记录与路径，按[字段互斥组](../adapters/libnmo/object_overlay.c#L126)再求写集。路径相同、任一为另一前缀、不同路径写同一逻辑字段或同一互斥组的不同表示均冲突，值相同也拒绝。组包括 `local_position/world_matrix`、`initial_position/initial_condition`、`value/data/reference`、`texture/textures`、`primitive/obj`、`chunk/sections`。按记录和 Schema 限定组，独立下标互不覆盖。单独选择可替换表示时按合同移除旧表示。不相交的材质位域按掩码合并。未知重叠不能当作不相交。

**整批检查。** 在隔离副本合并所有独立写入，核对联合值域，例如 `0 < near_plane < far_plane`。先重定向引用，再按[批删除规则](../adapters/libnmo/document_edit.c#L289)核对幸存图。允许被删集合内部互引，拒绝幸存引用、受保护的脚本或附件宿主、删除最后一项及无法排除隐藏引用的情况。已识别索引布局须验证幸存插件和管理器的重定位。保持幸存者顺序和持久 ID。整批操作不得与托管区域补丁混用。

**提交。** 按字段选择有证据的原生入口或独立重建。后者先证明原件可精确重建。再分别核对编辑后的全部字段与关系、重映射、依赖及未授权范围快照。只有保存并独立重载通过后才发布。失败保留原件和既有输出。成功只授予已验证的结构结论。`--objects` 的独立导出另须以普通源码脱离原件和侧车首次重编，逐字节比较整个候选文件。

### 10.6 结构判断与运行判断的边界

```text
bindEdit(Γ,Ω,Φ,edit) = (base,scope,plan,Rb)
preimageOK(base,scope,plan)      authorized(scope,plan)
checkDelta(base,plan) = (candidate,footprint,Rd)
frameOK(base,candidate,footprint)
---------------------------------------------------- EDIT
Γ;Ω;Φ ⊢ edit : footprint ⊣ Rb ∪ Rd
```

`bindEdit` 对图区域取锚点、职责范围和账本前像，对文档批次取 §10.5 的快照、Schema 与字段授权，对锚定值编辑取 §10.8 的原始记录、参数身份和旧字节。`checkDelta` 按对应模式检查候选结构、完整写集及依赖。`frameOK` 要求计划外投影保持，发布前还要对重载结果重验。

结构合法并不推出区域外行为保持。插入无状态转发积木仍可能改变已入栈后继、同优先级调度、脉冲合并次数或图预算。因此 `R` 可包含独立的外围调度义务；当请求严格保持行为时，`Unknown` 和已知变化均不能当作通过。

编辑类型系统也不承担磁盘事务实现正确性的全部责任。静态结果进入事务前置条件、独立保存重载 Oracle、权威 generation 清单及恢复协议。成功计划、内存事务成功、产物组逻辑提交、外部导出成功是不同事件。

### 10.7 保留模式的静态安全边界

Level 0 必须可以描述或锚定保留未知类型、未知原型及历史数据，包含有序列表、重复项、原始字节和身份。若结构域不能可靠表示或保留则拒绝，不以高级类型系统自动修复原图。

应分开定义三种检查谓词：

```text
RepresentableRecord(G)   -- 能描述/可靠保留文件结构
WellFormedNative(G,T)   -- 属于目标模型的正常执行结构域
SafeHighLevel(P,T,H)    -- 高级语言静态/运行保证的全部前提成立
```

没有一般蕴含 `RepresentableRecord -> WellFormedNative`，也没有一般蕴含 `WellFormedNative -> SafeHighLevel`。反编译提升需要额外轨迹等价证据，未知对象的保留许可不能作为提升证明。

### 10.8 锚定脚本的名称与就地值编辑

锚定脚本以 `file_id`、`base_sha256` 和原件确定保存图。默认导出按库描述可读节点，`--no-import` 等模式可改变展示。检查时按相同的基图和声明重建投影。只把本节允许的差异加入 §10.6 的写集，未列出的结构和存储均为断言。

**提升入口。** [记录解析](../src/language/parser.c#L3114)逐层检查。根上的 `control_lift` 取 `identity.v2`、`branch.v2` 或 `events.v15` 才可恢复具名 `on`。恢复 `pulse/reg/lifecycle/order/timer/fsm` 或无操作 ID 的 `wire` 须用 `events.v15`。带操作 ID 的 `wire` 须用 `lift: "wire.v5"`。普通保存子图只继承 `lift`，不继承 `control_lift`，保存体一律拒绝 `flow`。唯有脚本直接子图带 `file_id` 和 `region_lift: "events.v15"` 时进入[普通图条目](../src/language/parser.c#L3155)检查。格式正确还须核验提升形状、对应原始记录和外围范围。

**数据端点。** 按[保存图可达性](../adapters/libnmo/raw_topology.c#L534)从使用图向上找拥有图。仅当拥有者为当前图或祖先，且沿途（含当前图、不含拥有图）没有同名声明遮蔽时，已有数据边可以直接使用该 `local` 的名字。声明与初值留在拥有图。脚本体的参数运算可按名读写脚本自身可见的 Local。只有运算写入的嵌套原始记录不因此搬到脚本体。检查保留每条边的方向、原始端点、顺序、owner 及 GUID。

- 已声明的 Local 或 setting 无法通过单名引用时，[按最短可见路径投影](../adapters/libnmo/raw_topology.c#L689)。从拥有图向上依次尝试可见的图或脚本名前缀，再补齐向下路径和末段槽名。图名必须从使用点可见，脚本名须全文件唯一且沿途未被遮蔽。例如 `Ready.Total` 绕开同名子节点，`Other.Mark` 读兄弟图，`Elsewhere.Shared` 读另一脚本，脚本体运算可读 `Inner.Delay`。其他图的节点端口也可投影为 `Ready.Borrow.pout[0]`，参数运算端口可用相应记录符号 `o_4820.pin[0]`。在保存体中，路径只投影已有数据边，按绑定后的真实端点及原件核对。
- 若仍无可用名称或路径，例如脚本名受遮蔽，或端口无法就地指名，可在锚定脚本直属层写 `ref Ball: parameter<"3D Entity"> = parameter(file_id: 91);`。类型标注可省略。名称按脚本唯一且不得与任一保存层级的声明重名。`file_id` 取 1 至 4294967294。[解析与替换](../src/language/parser.c#L3015)覆盖本脚本及嵌套保存图的 `link` 两端，可先使用后声明，按同一 `file_id(N)` 核验。显式单段类型名由[目录回查](../adapters/libnmo/export.c#L1931)且 GUID 必须相等，别名拼写可不同。省略类型不免除端点身份核验。
- 这个 `ref` 只给保存参数起名。Overlay 的 `ref parameter` 依其独立选择器、类型与复制规则检查。`region_lift` 在普通图作用域展开，不能从这些端点别名推导可捕获的值、所有权或模板参数。
- 锚定节点 `@[file_id: 4] node Hide: V.Hide with { @[file_id: 5] pin Hierarchy = true; }` 的两个 ID 分别指向节点与原有 Local。[折叠](../adapters/libnmo/constant_pins.c#L172)要求已确认的直接来源、同 GUID、同名或符合保存输入角色键、只有这一个读取者、无写入且非 setting 或自身引用。Local 声明、唯一引用它的边与节点须在[同一保存图体](../adapters/libnmo/constant_pins.c#L233)。按输入序号排列，能唯一表示的有效输入名优先，否则写序号。[逐项比较](../src/language/compare.c#L780)要求真实槽位与 Local 一一对应，名称与序号不得互换，不可重排。不得同时以显式 `local` 加 `link` 重复表示。此处的 `with` 保留原参数和边，不走新建图的输入覆盖。

**改名。** 重新导出时可以[按身份复用名字](../src/language/rename.c#L789)。锚定验收则按[对应声明与作用域](../src/language/compare.c#L326)分别解析两侧，[比较引用](../src/language/compare.c#L564)时已消费的路径段数、对应声明、后缀总数及剩余选择器都要一致。即使指向同一记录也不能随意缩短路径。两侧均无对应绑定时仍须核对语法。脚本、图、节点、槽、参数运算和可命名 raw 记录均须区分源码符号与保存的名字字段。优先用可见作用域，缺少局部作用域依据时只允许文件内唯一的候选。禁止同域重名、歧义、只改引用或绑定到另一记录。纯改名应保持保存名、GUID、原始 ID、所有端点和文件内容，不能获得修改对象显示名或编辑拓扑的权限。参见[脚本改名](../tests/file_instances.cmake#L195)。[完整计划](../adapters/libnmo/export.c#L2956)按输入中实际折叠的 Local 重建比较投影，因此可核对等价的显式声明及连线，禁止同时保留两种表示。

**侧车。** 文件入口先按 §2.3 展开，再校验配套文件摘要与 `nmf raw map v3`。每个[区段](../src/language/printer.c#L1707)记录已过的语句边界数、最近边界后记号数、可恢复的前置缩进字节数及载荷字节数。边界为词法记号 `;`、`{`、`}`，与字符串、注释里的字符无关。[重组](../src/files/raw_source.c#L771)要求坐标单调且可达，长度和载荷完整。前移缩进只跨连续空格或制表符。可将 `key("Esc")` 改成扫描码，前一完整语句的记号数变化不移动后续插入点。同一语句内仍须能定位插入点，不能容忍跨边界错位。失配或旧版映射须重新导出。基线[查找配套文件](../src/files/raw_source.c#L866)时先按源文件命名，缺失时还会查带摘要的旧文件名。此回退不放宽摘要或映射版本。`--inline-raw` 只免除侧车重组。

**值差分。** 已授权的 Local 可在原声明、折叠的 `with` 或限定的原始 `buffer` 入口编辑。先查 [Local 身份](../adapters/libnmo/export.c#L2337)、保存模式和[可写条件](../adapters/libnmo/export.c#L2396)。排除受保真保护、setting、myself、断言 Op 运算 GUID 的槽和非 Local。节点其余记录及编辑器状态仍为断言。按[结构值分派](../adapters/libnmo/export.c#L2596)核对下表。

| 保存形式 | 可修改内容与约束 |
|---|---|
| 标量和成员 | int32、bool、float、time、angle、枚举、flags、键。按 §3.2 绑定单位与名称。float 和 time 写值须有限、在范围内且非零不能舍入为零。[角度和时间解析](../src/language/parser.c#L399)已检查弧度或毫秒有限且非零不能下溢为零。 |
| 字符串和 GUID | 字符串可改长度，按字节给出时仅末字节为零。Registered Parameter 可写内建类型词或相应宽度的 GUID 字节。 |
| 多分量、其他定长值 | 组件按原生类型逐一核对，位置参数个数精确，Euler 成员要带单位。允许 bytes 的类型须保留宽度。未知回调能力另验。 |
| 对象 | `object("Name")` 唯一命中或 `object(file_id: N)` 指定同文档对象，目标类符合参数要求。原本为空可保持，当前宿主不能把已有非空引用清为 `none`。 |
| 管理器 | 消息和属性按唯一名或编号选择。[数字入口](../adapters/libnmo/export.c#L2555)与其他管理器一样只查非负 int32 范围。Core 另要求有效条目或相应域的宿主证据。保留原管理器 GUID，不能借用此入口修改管理器表。 |
| 子块 | `subchunk(bytes"…")` 依保存模式提交序列化子块，重载核对相应序列化内容。不能据此改动外层模式或断言字段。 |
| 原始 buffer | [公开入口](../README.md#L278)为 Integer、Boolean 的四字节值，布尔小端字只能是 0 或 1。原始位不是结构表达式。 |

**实现和 Core 的边界。** [buffer 路径](../adapters/libnmo/export.c#L2503)复用通用字节写入检查，代码可接触的类型宽于公开的两类。Core 的原始 buffer 编辑按公开范围，结构值仍按上表。多分量值的计划分支检查分量个数与值，Core 另要求构造器身份一致。README 对子块描述为保持尺寸，计划层却走独立的 [subchunk 接口](../adapters/libnmo/plan.c#L655)，不能从定长 bytes 推导其长度限制。固定宿主 `c7115b7a:src/edit/script_edit_parameter.c:897–938` 要求非空、能反序列化，文件编码的引用记号予以保留，没有一般等长前提。Core 仅在宿主合同及重载核对支持时接受大小改变，否则拒绝。

[等位比较](../adapters/libnmo/export.c#L2862)可能先于合法性检查。原值为 `0.0` 时，`1e-50` 可能舍入为相同正零而跳过下溢检查。原值为 `1.0` 时同一改写会进入写入检查并失败。Core 对可改的 float、time 和数值分量先查合法性再比较保存位，拒绝这种下溢。合法 `0.0` 与 `-0.0` 则逐位区分。

差分键为 `(文件身份, owner, 参数 GUID, mode, store)`。字节或子块保存前后长度与内容，对象保存前后文件 ID，管理器保存 GUID 与前后条目编号。只收集真实差分，按文件 ID 排序，拒绝重复目标及不相容的计划混用。核验剩余断言后[应用](../adapters/libnmo/plan.c#L646)，再[独立检查](../adapters/libnmo/delta.c#L38)。失败不得发布，改值后重验使用者的效果和时序，不能沿用原轨迹结论。

### 10.9 文档提升与独立重建

`--objects --lift` 的文档源码可带保存绑定。它与 §10.8 依赖原件的锚定源码分开判定。`behavior_state` 可用于脚本、节点和子图，仅有此属性的脚本仍可新建。核对 flags、priority、compatible_class、version、activity 及其默认值，区分运行位和由优先级、兼容类推导的位。子图默认继承外围兼容类。核对保存激活的脉冲、禁用 pin/target、节点输出初值、真实增删槽和未改变的保存名。对提升的参数还要区分启动重写的寄存器与保留值的 Local。不能证明处理器语义时保留具体原生结构，例如当前直接比较 time pin 或 local 的部分形状。

**混写。** 绑定文档按[保存形状分流](../src/documents/document_scripts.c#L6092)。符合已存形状的 `flow`、原节点和关系走记录恢复。新增具名行为等条目另按普通脚本编译，经 `native_binding` 连接既有脉冲并移除被替换的路由。[桥接](../src/documents/document_scripts.c#L5275)按实际端口建一个角色，名字和序号指同一端口时在 `any/all` 中仍算重复。节点 `with` 中的[脉冲](../src/documents/document_scripts.c#L6969)按保存的输入、输出两列各自顺序匹配，不能用 `add` 凭空增加绑定中没有的脉冲。这条路径不同于 §6.3 中按可增长通道新建节点。

[原生路由恢复](../src/documents/document_scripts.c#L5236)拒绝空体。使用 `any` 表示共享启动时，至少要有两个不同的来源，且只有一条主体语句。允许恢复有绑定依据的激活、赋值、判断与选择。不能把普通图中 `any` 到多个目的的全配对直接作为共享启动记录，也不能把带绑定的专用赋值移到普通图后省略执行节点。

| 验证路径 | 输入及可声称的结果 |
|---|---|
| 绑定重建 | 在无原文档和侧车的目录中，用导出的文档、声明依赖及显式外置资源重建。核对 `script_bindings`、`object_order`、布局、记录和跨界引用。声明无损时首编逐字节比较，不能从原件补缺。 |
| 无绑定重建 | 按[独立用例](../tests/document_standalone.py#L49)移除脚本绑定、对象顺序、布局和只供绑定使用的参数记录，按手写入口重新编译和提升。所有节点、端口、设置与表达式仍须独立成立。 |
| 规范图比较 | 按[图比较器](../tests/behavior_graphs.py)检查宿主和脚本表位置、子节点加载顺序、通道与槽序、即时唤醒顺序及可观察值。允许表述性名字、编号及部分记录顺序变化。未比较的布局、指针、尾随字节和宿主调度差异不能据此宣称相同。 |
| 执行对照 | 另固定目标、目录、宿主状态、输入和时钟，比较可见状态、读写与故障序列。宿主 ID 影响同优先级调度时须恢复顺序或明确限定观察域。规范图相等不能替代执行证据。 |

---

## 11. 约束、精化与证据

### 11.1 约束的种类

类型检查产生的义务集合 `R` 不是一组模糊的字符串标签，而是带类型、参数、适用域与来源的判定：

```text
Obligation ::= Equal(τ, υ)
             | Subtype(τ, υ)
             | SatisfiesShape(block, shape)
             | LegalLink(kind, source, destination)
             | Capture(τ, source, storage, use, semantics)
             | Store(τ, destination, use)
             | Realize(logicalOperation, nativeSignature, use)
             | LiveAt(reference, point)
             | NonAliasing(resourceA, resourceB, scope)
             | Ordered(actionA, actionB, scope)
             | FiniteCost(path, bound, accountingModel)
             | Entails(assumptions, predicate)
             | FieldOK(schema, version, path, value)
             | Relocatable(layout, referenceMap, survivors)
             | AuthorizedEdit(region, footprint)
             | HostSatisfies(contract)
```

其中一些是纯语言的可判定检查，一些需结构展开后求解，一些需宿主/目标证据。首版只允许有限的受控约束语言，不允许用户定义任意不可终止的求解过程。

### 11.2 精化类型（Refinement Types）

Core 在内部使用 `Refined(τ, x, φ)` 表达满足谓词 `φ` 的 τ 值。数学记法：

```text
{x : int | 0 ≤ x < N}
```

它不要求为每个范围类型注册新的原生 GUID。精化只缩小合法逻辑值集合，不自动改变存储表示、对象身份或数值运算语义。

以下 REFINE 规则仅引入内部逻辑事实。具名 `NamedRange` 的引入必须另有 D7.5 已记录的义务，按 D7.4 判定。

```text
Γ;Ω;Δ;Φ ⊢ e ⇐[use] τ ! E ▷ F ⊣ R
Φ entails φ(v) for every normal result v of e
--------------------------------------------------- REFINE
Γ;Ω;Δ;Φ ⊢ e ⇐[use] Refined(τ,x,φ) ! E ▷ F ⊣ R
```

精化消去允许将精化值作为基础类型使用，但不产生额外复制/转换能力。引入必须针对实际成功结果，而不是只证明数学表达式在无限精度下满足谓词；要么证明定义域、位宽及操作成功条件，要么保留已定义的失败边。

若无法静态证明精化前提，仅在语言已定义相应动态检查及错误后继时才允许插入检查，并记录效果及语义。不能把失败的证明自动变成未经规范授权的运行断言，也不能把 `assume` 当作任意证明构造。

### 11.3 数据流事实的有效性

不可变 `let` 的值精化可在其词法生命期保留；可写 place 的范围事实只在支配该处且没有相关写入/未知别名失效的区间内有效。采样的数组长度或对象存活事实不能跨可能修改它的调用或时间边界直接继承。

`if` 成功路径可加入已证明成立的条件事实；在合流处取能覆盖所有正常进入路径的事实。对可变状态采用 flow-sensitive 分析或版本化 SSA 事实（仅分析表示，不改变原生存储身份）。跨事件处理器需要调度/生命周期前提，不能从同批的局部支配关系推导全局不变量。

### 11.4 有限范围与静态预算的例子

对于 `for i in a..b step s`，入口采样后的数学整数 `A,B,S` 满足 `S ≠ 0`。半开区间的迭代次数为：

```text
S > 0: n = max(0, ceil((B - A) / S))
S < 0: n = max(0, ceil((A - B) / (-S)))
```

闭区间在方向有效时采用 `floor(distance / |S|) + 1`，方向不成立则为 0。证明中使用宽整数，并校验实际索引与运行语义中的边界、增量和终止实现不溢出。不能用浮点步进套用这些公式。

若静态推出 `n ≤ N`、每轮目标成本 `bodyCost ≤ K`，仍需考虑循环检查、捕获、控制节点、外围访问及目标计量模型。例如 NeMo2 的默认 8000 参数对应源码循环的 `iterations > max` 检查，合法最大出栈数为 `max + 1`（非负 max 的正常模型域），且计量针对一次 Graph.Execute 的直接子项；嵌套图/重复访问有独立计数，BB 内部循环不由该预算自动保护。实际预算规则及上界必须绑定具体目标。

`for` 有界不意味着整个图在一帧内有界；原生控制回边、未知 BB 内部工作和跨区域激活都须独立分析。任何预算未知都不得误报成已证明满足。

### 11.5 求解器与可信证据

采用分层求解：先执行语法定向的 kind/type 检查、规范化及一阶统一，再处理有限接口/图关系约束、资源别名、数据流范围、可判定整数/位向量逻辑及时间/生命周期前提。

对 SMT 查询 `Φ ⊨ φ`，检查 `Φ ∧ ¬φ`：

| 结果 | 规范解释 |
|---|---|
| SAT | 有模型显示约束未由当前前提推出；若抽象保守，需区分真实反例与潜在反例。 |
| UNSAT | 在正确的逻辑编码、前提有效且求解证据可信时证明该蕴含。 |
| UNKNOWN / timeout | 未取得证明；不得标记已通过。 |

SMT 可用作自动推理引擎，不是运行语义的来源。int32 溢出、IEEE-754 舍入、别名抽象、时间量化及宿主行为必须正确编码；使用数学整数或实数近似时须有独立可靠性论证。`UNSAT` 不能掩盖不一致的宿主前提导致的空证明域，应检查输入域非空及前提来源。

Core 不要求初期所有 SMT 结果都由内核复核，但必须区分 trusted solver 与 checked certificate。长期证明型工具链优先采用可由小型可信内核校验的证据，或经过证明的受限决策过程；未验证编码不得因求解器声称成功而扩大保证。

### 11.6 语言能力与目标能力的证据分离

语言级 `Capture`、`Store`、`Realize`、`LiveAt` 等定义需要满足的语义性质；Target Capability Profile 提供其具体实现证据。普通用户可以声明某个泛型需要能力，却不能仅通过自己写一个 trait implementation 把未知原生 copier 标为安全。

每份目标能力记录必须绑定：

```text
CapabilityEvidence = {
    obligation signature and context of use,
    target/host fingerprint and type/prototype/operation identities,
    preconditions and valid input domain,
    representation, read/write/copy/failure/ordering protocol,
    strategy id and revision, dependency roles and capability keys,
    lowering rule and observation protocol revision,
    status: verified | unverified | unsupported,
    evidence kind and references: proof | checked certificate | trusted solver | structural check | guarded premise | bounded test | audit
}
```

`verified` 必须按项目现有的证据与依赖闭包验收；本文不将所有 `verified` 都解释为数学证明。声明式约束只生成需求，不生产 evidence。宿主前提也必须与当前对象、布局、生命周期、版本和配置匹配，不能跨目标复制。

```text
Profile(T), Host ⊨ R
    iff each required obligation is discharged by
        a valid language derivation, a checked structural fact,
        a verified host precondition, a suitable runtime guard,
        or a matching verified target capability,
    and all transitive dependencies hold within the declared domain.
```

允许的运行 guard 必须自身具备正确的失败/效果语义及实现证据；不得用 guard 替代语言要求必须静态证明的事实。能力缺失、版本变化、规则过期或依赖不匹配时拒绝写入。该原则适用于文本前端、HLS Typed IR 入口、补丁重放与其他编辑适配器。

---
## 12. 多态、复合类型与抽象能力

本节区分现行的 3C 纯运算与拟议扩展。静态泛型的具体规则见[静态泛型设计](static-generics.md)。D7 规定下一阶段可接受的扩展语法及边界。未启用的文法不参与当前文件的解析。

### 12.1 受约束的参数多态（Constrained Parametric Polymorphism）

积木和未来值函数采用编译期特化的一阶、rank-1 多态作为首个目标。类型方案写为：

```text
∀ α₁:κ₁ ... αₙ:κₙ. C ⇒ Signature
```

`C` 为有限约束集合，`Signature` 可以是积木接口和行为摘要，或值函数的参数、返回类型、效果和失败合同。类型参数、静态整数、接口、资源及受限时钟域索引都可以通过同一参数机制表达，但必须有相应 kind；不能把运行时对象值当作类型参数。

实例化规则：

```text
Γ ⊢ B : ∀ α:κ. C ⇒ BlockDesc
Γ ⊢ A : κ
θ = [α ↦ A]
solve or retain obligations θ(C)
------------------------------------------------ INST
Γ ⊢ B<A> : θ(BlockDesc) ⊣ θ(C)
```

约束在积木定义中由使用位置自动生成或显式声明；静态特化时代入实参，并结合实际槽位、资源、宿主和目标证据检查。对于内部定理成立所需的约束，泛型定义检查必须在其声明前提下成立；不能只对当前某个实例测试后声称一般正确。

首版限制：

- 类型与编译期整数参数均为静态已知；不开放运行时类型擦除后动态分派、动态实例化或类型对象的任意计算。
- 无高阶类型构造器推断、隐式多态递归、无界类型级递归或任意通用 trait 搜索。
- 类型特化有限；实例化依赖图无环，静态展开预算明确。无法证明有限时拒绝。
- 类型变量和静态参数服从现有词法查找及不遮蔽规则。用户声明具有原型身份的积木不因引入泛型而获得编译期形状参数。
- 原生调用必须使用已经特化的完整类型/槽位签名；逻辑泛型不新增虚构 GUID。

下例属于静态泛型设计，末行节点位于普通图内。

```flow
block Register<T>(initial: T)
    where CaptureValue<T>, LocalStore<T>
{
    in Start;
    in Stop;
    in Write;
    pin value: T = initial;
    pout current: T = initial;

    lifecycle(start: Start, stop: Stop);
    reg saved: T = initial;

    on write(Write) {
        saved = value;
        current = saved;
    }
}

node counter: Register<int>(initial: 0);
```

示例中的 `CaptureValue`、`LocalStore` 只是可读约束别名。完整推导还必须生成 pin 实际来源读取、捕获、OnStart 初始化、pout 存储/发布及静态实参表示等使用位置义务；示例列出的两个约束不是全部能力证据。泛型不会绕过这些检查。原生 `T` 未知、不能快照或不能发布时，应给出具体失败的义务路径。

静态特化不改变当前稳定身份原则。实例路径及实际展开角色仍决定来源键；值类型、原型或槽位契约变化时，只对相应兼容角色实施现有保留/替换策略，不能简单以类型实参文本或编译器生成函数名代替原生对象身份。格式化或别名重命名在语义不变时不应制造新的身份。

### 12.2 类型推断与歧义控制

NemoFlow 不追求无约束的全程序 Hindley–Milner 风格推断。采用局部双向检查、一阶统一（带 occurs check）和有限约束求解：

| 位置 | 策略 |
|---|---|
| 公共积木端口、原生类型/运算/存储边界 | 保持显式声明；不能从连接反向猜测原生 GUID。 |
| 普通 `let` 与局部表达式 | 推断唯一类型，普通 `let` 可显式标注。`let … via` 由输出定型，禁止另写标注。 |
| 泛型积木实例（扩展） | 静态实参及明确期望接口可提供约束；若无法唯一确定则要求类型实参。 |
| 重载表达式 | 由源级输入及结果约束决定唯一签名；目标缺少能力时拒绝，不改选另一含义。 |
| 数值字面量 | 按现行规则及期望类型检查；按 D2 定型，不从运行值或注册顺序猜测。 |

推导过程按 D2 和[泛型设计 §4](static-generics.md#4-实例推导与重载)统一处理。定义期允许解引用外层刚性形参，封闭实例不得遗留推导变量或自由类型参数。覆盖性证明和目标能力核验分开进行。

不允许无提示 default 到任意原生重载、强制缩窄、自动装箱、从名字推断单位或从可连接性推断类型相同。不同的目标能力集合不能使同一已有源表达式解析为不同的逻辑运算。

### 12.3 代数数据类型（ADTs）

内建 Result 已经展示出高级逻辑类型可以通过原生控制和存储展开。未来可在相同类型代数下增加：

```text
Option<T>       = None | Some(T)
Result<T,E>     = Ok(T) | Err(E)
Product         = ordered fields with explicit logical types
Sum             = named alternatives with typed payloads
```

这里 `None` 是代数构造子，不自动等同于原生 None 参数类型或空对象值。D7 采用具名、封闭、有限的和类型。单构造子携带有序字段表达乘积。首版不引入匿名结构等价、独立 `newtype` 或通用类型别名。

代数值与 Virtools 的原生 Structure 必须区分：后者可能保存独立成员 ParameterOut 的身份、类型回调及 destinations。不能因为字段形状相同就将其当作不可变乘积值、对它执行任意成员复制或忽略发布。

扩展模式匹配 `match` 采用有限构造子集、分支局部绑定、明确穷尽性/不可达性检查；每条路径具有自己的类型、效果和失败。一般 `match` 的引入须保持当前 `case` 与 `if let` 的行为，不能把原先硬故障静默改成可恢复分支。

目标表示可选固定 tag+payload、静态控制分支及 Local、或已验证的扩展容器。逻辑类型存在不要求所有使用位置都有表示；例如某些 Result 能在同一处理器内分支使用，却不能持久保存到 `reg` 或跨时间捕获。只有 `Rep`、复制、存储、保存及寿命能力均成立才开放相应组合。

### 12.4 纯函数与效果多态

一阶纯表达式抽象以已定稿的 3C `operation` 为起点，不引入 `fn` 或原生运行时调用栈。3C 要求非递归，运算体只读形参与定义处可见的编译期常量，可以有规定的算术失败，但不能访问世界状态或调用无纯度契约的原语。D7 保留 `operation` 作为唯一的源码纯函数声明，按实例计算封闭效果。

内部签名可表示为：

```text
∀ T:Val. Constraints(T) ⇒ (T,T) -> T ! E ▷ F
```

对于未来可组合的高阶抽象，效果多态可使用受限开放效果行 `E | ε`。其中 `ε` 是效果变量，实例化必须代入实际效果及资源映射；无法关闭或证明满足界限的 `ε` 视为未决，而不是空效果。仅有 `Pure` 上界还不自动提供 `Total`、确定求值次数或快照能力。

首版可以只实现闭合效果摘要和资源参数化，不急于加入一般高阶函数或开放行推断。后续扩展应保持现有表达式、`call` 和脉冲激活三种语义边界。

### 12.5 接口多态与静态积木参数

未来可使源码积木接受满足某个 Shape/行为合同的静态积木描述符，而不是仅接受某个具体原生原型：

```text
∀ B:Block. ShapeCompatible(B, RelayShape)
         ∧ Protocol(B, relayContract)
         ⇒ Wrapper(B)
```

这是结构组合能力，不是运行时面向对象虚调用。静态参数绑定具体积木定义，实例化仍创建独立原生对象；接口检查不隐藏源端口选择、目标配置、效果和生命周期。不同实现共享形状不推出可观察行为相同，行为合同必须明确限定抽象调用上下文。

这类参数不允许对已有精确原生节点执行任意“同形状换型”；原型身份和版本依然受保真/编辑契约保护。

### 12.6 能力约束与精化类型的统一

泛型约束、接口约束、效果上界与精化谓词共同进入 §11 的义务系统，不需要各自新增一套求解器语言。可组合的方向是：

```text
∀ T:Val, N:Nat, r:Resource.
    Representable(T, storage)
    ∧ Capture(T, source, temp, Assign, ValueSnapshot)
    ∧ N > 0
    ∧ AllowedEffect(body, Read(r) ∪ Write(private))
    ⇒ Interface / Behavior Contract
```

D7 的具名精化只展开为有限谓词，拒绝循环。首版不提供用户定义的能力实例或重叠规则。首版不允许任意类型谓词触发用户代码执行。纯逻辑证明、用户自定义抽象实现、宿主假设和可信原生实现证据有不同来源，不能互相冒充。

**长期目标是用强大的约束表达能力取代专用语法，而非让类型系统成为另一个无限制的运行时语言。**

---

## 13. 静态分析与编译器架构

### 13.1 确定性检查流水线

```text
File expansion + raw map reassembly (file input only)
    ↓ parse by entry and language revision
Current grammar / AST
    ↓ name resolution + staged binding
Resolved declarations and catalog descriptors
    ↓ kind/type inference + explicit semantic signatures
Typed declarations and unresolved obligations
    ↓ static elaboration + identity/shape resolution
Elaborated structure + typed behavior + document and edit footprints
    ↓ distinguish native activations, forwarding links and handler continuations
Resolved control edges, port identities and publication lists
    ↓ alias / effect / flow / temporal analysis
Typed program with scoped proof obligations
    ↓ structural checks + refinement / target discharge
Checked IR + evidence manifest
    ↓ lowering, combined-graph DRC and independent validation
Candidate artifact
    ↓ transactional publication protocol
Committed artifact
```

流水线中的分析可迭代，但不能让后端通过不同 capability 选择反向改变源级名字、类型或逻辑签名。部分前置判断需在展开后重新执行：端点形状、别名、默认值覆盖、跨区域资源及外围调度不能只在孤立模板中检查。

`check` 的输出应区分：源级静态拒绝、展开结构拒绝、目标能力缺失、待绑定宿主约束、已知调度变化及无法证明的影响。只有所有发布所需义务满足才进入写入。Level 0 的保真路径使用独立的结构域判定，不把原生旧图全部当作高级语句重新检查。

### 13.2 Typed IR 的最小信息

以下为检查结果的最小逻辑字段。派生信息可以按稳定身份引用，工具与验证器必须能取回原判定及其依赖。

```text
TypedExpr {
    sourceKey, sourceSpan, fileExpansionOrigins,
    type, stage, executionDomain,
    resolvedOperation, use, explicitCoercions, pendingIntroductions,
    sourcePlaces, evaluationOrder,
    effects, failures,
    requirements
}

TypedAction {
    sourceKey, scope,
    actionKind, operands,
    normalSuccessor, faultSuccessor, otherExit,
    effects, captures, resourceBindings,
    requirements
}

TypedBlock {
    identity, staticArguments, shape,
    stateInitialization, handlerScopes,
    eventDescriptors, expansionOrdinals, orderConstraints, timers,
    nativeBindings, provenance, slotOrigins, savedState,
    orderedForwardingEdges, continuationOutputs, activationSites,
    publicationLists, cycleWitnesses,
    effectSummaries, proofObligations
}

TypedDocumentEdit {
    mode, originDigest, format, schemaBindings,
    selectors, canonicalPaths, writeSets, preimages,
    ownership, referenceMap, survivors, relocationContracts,
    sidecarCoordinates, storageModes, bindingScope, reconstructionMode,
    footprint, proofObligations
}
```

候选形成时保留 `pendingIntroductions` 的位置、源类型和目标类型。提交检查结果时每条义务须已关联证明或诊断，最终可降级的 IR 不得留下未证明的精化引入。具体 C17 布局由实现决定。类型描述符、符号身份与义务索引应为不可变或具有明确版本的值；不得依赖编辑事务后可能失效的 model 指针。序列化 IR、HLS 直接入口及补丁数据均需要重新验证，不能以“已 Typed”为不可信外部数据赋权。

### 13.3 证据记录与诊断

每个被使用的约束都应有可追溯来源：类型规则位置、源码角色、实例路径、原始 file ID、具体签名、资源、目标 profile 摘要、适用前提及验证结果。派生证据的依赖图应可审计；证据失效时仅影响依赖闭包，但不跳过合并外围图重新检查。

诊断应展示“为什么失败”和“如何最小修正”，而不是要求用户理解整个引擎内部结构。示例为建议诊断格式，编号不是现有 CLI 错误码：

```text
error[NF-TYPE-LINK]: data source does not match input contract
  at: link color -> mover.pin[0];
  source: color : T.Color
  target: mover.pin[0] : vec3
  relation: DirectSource
  reason: distinct native type identities
  hint: select a compatible source or use a declared explicit conversion
```

```text
error[NF-CAPTURE]: no evidence for timer capture
  at: after restore(250ms, value: saved);
  binding: saved : T.Structure
  required: Capture(T.Structure, LetValue, TimerSlot, TimerCapture,
                    ValueSnapshot)
  missing: independent member snapshot and disposal contract
  target: <selected profile>
  note: the native type is representable, but this use is not verified
  result: no graph writes
```

```text
error[NF-ORDER]: order constraint does not prove cross-batch dependency
  relation: order sample < apply;
  resources: Local(saved)
  proven: dispatch order when both endpoints are eligible in one batch
  unproven: dependency across repeated visits / activation generations
  hint: express the required causality with a verified control path
```

对 `Unknown` 不制造确定的反例；如有真实反例，应展示最小身份、路径、资源冲突或 trace 见证。诊断建议不能通过更改数值、忽略错误或增加隐藏脉冲自动“修复”程序。

### 13.4 复杂度与可判定性约束

核心检查必须终止。名称与 kind 检查、有限声明/接口匹配、图环检测、有限一阶统一、有限静态展开、有界控制流分析及受限约束求解均有明确输入限额。SMT 可设预算；超时属于 Unknown，不视作成功。

泛型特化数量、结构展开、递归类型/约束、数组静态大小和 proof search 需要独立限额及诊断。不能把固定编译器限额写成语言数学上不存在更大程序的结论。应在报告中区分不合法、目标资源不足及分析预算不足。

### 13.5 扩展与迁移纪律

新类型、新重载、新能力或默认推断规则不得静默改变已合法旧程序的解析及语义。对于无法避免的变更，冻结语言/profile/账本版本，定义迁移规则及结构身份影响。已有补丁按其原规则重放，不因当前类型表更强而自动获得新能力。

引入一种原生类型首先应补充声明、表示及所需使用位置合同，而不是修改 let、update、after 等各语法的意义。引入一个新高级构造首先应证明它可以复用既有值、place、效果、scope 及约束规则；若必须增加新核心机制，应单独进行语言设计审查。

---

## 14. 形式化正确性与可信边界

### 14.1 依赖关系

类型安全定理必须相对于一个已经明确的 Source Core Operational Semantics。目标 lowering 正确性另依赖固定版本的 Formal Behavior Model。附录 C.1 中的历史模型仅供追溯。任何使用特定目标机制的证明均须提供能重检的版本、合同与模型，不能由历史描述推出现有实现符合性。

建议形式工程将以下部分独立组织：

```text
BehaviorKernel       -- 固定目标的对象、关系、调度、读取、发布与原语
SourceCore           -- NemoFlow 核心动态语义
StaticSemantics      -- kind、type、place、effect、scope、constraint
Elaboration          -- 静态展开与稳定角色
Validation           -- 目标产物与证明义务检查
Proofs               -- soundness、refinement、preservation 等
```

先建立 Behavior Kernel 的核心子集与独立参考语义，再证明它与已定义的高级 Core 的实现关系；两者可以并行推进并通过反例迭代。不能把目标语义直接从现有 lowering 复制出来再称其正确。

### 14.2 基础类型安全

令 `C` 为已绑定的语言、原语和宿主契约，`Σ` 为运行状态，`K` 为控制配置，`StateOK_C(Σ,K)` 表示该配置满足定义域与相应静态不变量。对已检查且所有必要义务满足的 Core 子集，证明：

```text
Theorem Preservation:
    StateOK_C(Σ,K)
    ∧ Step_C((Σ,K), label, (Σ',K'))
    → StateOK_C(Σ',K')
```

必须为明确定义的终止、等待、Result 与 fault 配置提供各自状态不变量；不能将任何错误状态都定义为真以逃避证明。违反模型前提的外部状态不由此定理获得保证。

```text
Theorem RelativeProgress:
    StateOK_C(Σ,K)
    → Terminal(Σ,K)
      ∨ DefinedFault(Σ,K)
      ∨ LegitimateWait_C(Σ,K)
      ∨ ∃ label, Σ', K'. Step_C((Σ,K), label, (Σ',K'))
```

`LegitimateWait` 仅在批次静默边界、没有待执行的同步动作且满足明确等待协议（脉冲、活动帧、消息等）时成立。同步处理器内部及其调用、捕获、提交过程中不得等待。登记定时器后当前处理器仍须继续或按规定退出。未知原语/未覆盖状态不得仅以虚构 `DefinedFault` 来通过 Progress。Progress 不等于全局终止或事件最终到达；活性另需公平性、宿主活动和时钟推进前提。

### 14.3 效果与失败可靠性

定义 `Abs_C(ω)` 将动态可观察轨迹 `ω` 映射为效果集合及其资源抽象。证明对一切符合前提的执行前缀（包括失败前缀）：

```text
Theorem EffectSoundness:
    Checked_C(a, E, F, R)
    ∧ Discharged_C(R)
    ∧ InitialOK_C(a, Σ) ∧ RunPrefix_C(a, Σ, ω, Σ')
    → Abs_C(ω) ⊑ E

Theorem FailureSoundness:
    Checked_C(a, E, F, R)
    ∧ Discharged_C(R)
    ∧ InitialOK_C(a, Σ) ∧ RunPrefix_C(a, Σ, ω, Σ')
    → FailureAbs_C(ω) ⊑ F
```

`InitialOK` 要求入口状态、激活、输入域及宿主满足 C。`RunPrefix` 包含最后一步的失败标签。`FailureAbs` 逐一抽取 §8.4 的失败事件，要求每一项在 `F` 有匹配类别、位置、实际成立的触发条件、覆盖已有效果的前缀上界及合法后继。`F = ∅` 时该域内任何执行前缀均无这两类事件。它不蕴含终止，也不约束违反模型前提的宿主。只证明上界不能检出吞错，仍需 §14.7 的有序轨迹模拟。

应另证资源别名抽象的 soundness，以及原语效果摘要对真实模型转换的覆盖。此定理不证明效果相同的两个程序等价；优化/交换需要更强的轨迹及上下文等价证明。

对组合积木，实例化资源替换需保持上述关系：内部资源重命名不改变语义，外部共享资源不得被误当私有资源。原语和目标实现的符合性仍需独立证据。

### 14.4 结构与身份定理

| 定理 | 证明目标及前提 |
|---|---|
| Kind Soundness | 良构项不会将不相容种类（例如 FileIdentity 与运行对象引用）混用。 |
| Resolution Uniqueness | 固定命名/导入环境下，接受的选择器及重载具有唯一规范身份；歧义拒绝。 |
| Connection Soundness | 在已良构图及关系前提下，类型正确的新 link 建立指定的唯一关系，并保持相关类型/边界/来源不变量。 |
| Elaboration Preservation | 静态展开与特化保持源级类型/约束语义，实例私有资源不意外共享，角色分配满足身份合同。 |
| Document Reference Preservation | 对每个已验证的幸存引用，重载后指向经身份映射得到的同一目标，空值、共享、顺序及不涉及引用的字面数据保持。删除后不存在指向被删集合的幸存引用。 |
| Edit Frame Property | 经授权的合法编辑只改变 footprint 及明确允许的派生字段；未选结构投影保持。 |

连接定理应针对每种关系分别证明，不假定保真输入属于正常执行域。原生库中低层 API 返回 OK 不证明所有上述不变量成立。精确保留与新建结构应由不同定理处理。

### 14.5 捕获、精化、寿命与时间定理

- **Snapshot Safety：** 成功 `let` 值快照不因来源改写而变化；引用快照固定的是身份而非对象内容，量化条件服从该类型复制合同。
- **Update Snapshot / No Partial Target Commit：** 每个选中 RHS 按入口快照规则求值；捕获失败时本组不写用户目标；成功提交的顺序与最后有效赋值序列一致。不能把后一性质扩大成全局原子性。
- **Binding Stability** 在 D7 第二阶段固定语法、类型环境、修订、字面量基础定型和期望类型后，改变路径区间不得改变联合候选、歧义或唯一绑定。沿同一控制边收紧稳定绑定的区间时，原已证的区间包含义务仍成立。证明与求解均以资源足够为前提。
- **Refinement Soundness：** 在被证明的前提和真实数值语义下，每个成功构造的精化值满足对应谓词；可变事实失效规则可靠。
- **Lifetime Safety：** 每次受保护的对象使用都作用于捕获的寿命身份，或走规定的失效错误；假设宿主保护或使用点校验符合合同。
- **No Stale Delivery：** 失效 registration token 不能在后续派发中执行；包括同帧重入、重新登记和票据复用的情况。
- **Phase/Order Soundness：** 合法 order 在适用的同批就绪派发集合中成立；边沿采样等阶段观察不因派发约束改变。
- **Budget Soundness：** 对已建模的计量单位与环境输入，静态成本界保守覆盖实际消耗；不是对任意宿主帧累计或未知 BB 内循环的保证。

定时器的条件活性需要额外前提：足够合格活动帧、相应时钟正常推进、登记未被取消/替换、状态仍有效且派发不会饥饿。在无此条件时，只证明 safety，不声称最终会触发。

### 14.6 健全性与完备性不应混淆

静态检查器应优先保证 soundness：接受意味着所声称的前提或保证确实成立；它可以保守拒绝某些实际上安全的程序。对于具体有限核心，可以证明算法相对于宣告式类型规则的 soundness 与 completeness；但不要求效果非干扰、任意运行成本和全程序等价均可判定。

例如使用整列 DataArray 资源可能拒绝两个实际上操作不同行的处理器；这是可接受的精度限制，直到证明更精确的索引及别名不变量。拒绝不等于确定程序错误；工具应区分 `Conflict`、`Unknown` 与确切语言类型错误。

### 14.7 Lowering 与 Translation Validation

静态类型检查成功不能单独推出目标执行正确。定义 `Realizes_C(G,P)` 表示目标图 G 满足 Core P 的结构映射、状态模拟、可观察轨迹及其终止/等待协议。

```text
Theorem CheckedLowering:
    CheckedCore(P, R)
    ∧ Discharged_C(R)
    ∧ ValidatedLowering_C(P, G, certificate)
    → Realizes_C(G, P)
```

`Realizes` 至少要求目标轨迹投影不超出源允许的轨迹集合；确定性输入域下需要规定的精确观察一致，并排除用无限不可观察步或提前卡住伪造 refinement。若允许非确定性及需要完整行为等价，须定义是否要求反向包含，以及环境耦合、公平性与可观察终止。

推荐先证明独立验证器的 soundness：`Validate(P,G,C,cert) = Accept → Realizes_C(G,P)`。现有 C17 编译器可生成候选结构和证书，验证器必须读取独立重载的目标结构并校验来源、实际边、类型、存储和原语前提。若只检查编译器自报的 Typed IR，则不能保护最终制品。

### 14.8 可信计算基与真实符合性

必须列出每项证明的信任边界：证明内核、语义定义、输入解析/规范化、原语合同、宿主假设、求解器或证书验证器、实际 `.nmo` 解码、独立观察器，以及具体引擎是否精化其模型。数学证明不证明这些未建模环节自动正确。

不同验证方式承担不同职责：

| 方法 | 用途 |
|---|---|
| Lean 4 / Rocq | 机械化语义、静态判断、类型/效果定理、结构不变量和 refinement。 |
| SMT / checked certificates | 有限约束求解、范围、别名、代次比较及资源/成本上界。 |
| TLA+ 等模型检查 | 对有限生命周期、取消、批次和事务协议搜索反例；不宣称任意规模定理。 |
| Property-based / mutation testing | 生成接受/拒绝实例，测试规则边界、反编译保真及观察器检出力。 |
| Differential / conformance testing | 将模型和真实 NeMo2/libnmo/历史 CK2 的规定轨迹比较，核对目标合同。 |

Profile 中的测试或审计证据与机器证明必须分别标注。有限测试通过不等于形式化验证了全部输入空间；源模型定理也不等于直接验证原版 DLL。

---

## 15. 规范性案例与验收矩阵

下列片段用于检查静态语义与反例。除明确标为候选外，采用可见 `language.md` 的现行拼写；片段处于合法积木/脚本上下文，并假设所引用的原生目录与端口确实存在。它们不是本次已运行的 CLI 测试。

### 15.1 结构与行为混合（U2）

```flow
in Start;
out Done;
node relay: Nop;

on begin(Start) {
    emit relay.in[0];
}

on finish(relay.out[0]) {
    emit Done;
}
```

静态分析应绑定 `relay` 为具体实例，`relay.in[0]` 为当前图可激活的控制输入，`relay.out[0]` 为可监听的兄弟输出。两个 handler 的主体效果分别包含对应控制激活；不能将第一个 `emit` 解释为等待 Nop 同步完成，也不能仅凭语法声明 finish 一定执行一次。真正完成次数及顺序还依赖运行调度与原语合同。

再看有两个独立启动来源的转发图。下面片段用 `then` 把第二个节点的启动绑到第一个节点的出口。

```nmf
script Route on none {
    in Go;
    in Alt;
    out Done;
    node first: Nop;
    node second: Nop;

    flow (any(Go, Alt)) {
        emit first.in[0] then second.in[0] then Done;
    }
}
```

按[独立语料](../tests/corpus/accept-then-forwarding.nmf)的普通图规则，Go 和 Alt 各给 first 一条入边，后面再接两条边，共[四条控制边](../tests/file_pulse_links.cmake#L1794)。没有具名派发点。不能把两个来源先合并成一次行为事件再综合，否则会改变激活语义。

### 15.2 同一数据类型，不同关系

```flow
pin amount: int;
local saved: int = 0;
node relay: Identity {
    in Activate;
    out Done;
    pin Value: int;
    pout Result: int;
}
link amount -> relay.pin[0];
link relay.pout[0] -> saved;
```

第一条 link 建立 shared Input 来源；第二条建立有序 destination 写传播。不能因为两者数据均为 int 而生成同一种边，也不能把第一条误作持值对象复制。原生 Identity 的实际精确签名和运行能力必须核对；本片段的结构合法不等于已证明其高级赋值语义。

另一个应拒绝的变化：将 `relay.pin[0]` 同时连接另一来源而未遵守默认值/显式来源规则。诊断应指向真实冲突端口身份，而非仅报告名字重复。

### 15.3 顺序赋值与快照更新

```flow
in Start;
in Stop;
in Swap;
out Done;
lifecycle(start: Start, stop: Stop);

reg a: int = 1;
reg b: int = 2;

on swap(Swap) {
    update {
        a = b;
        b = a;
    }
    emit Done;
}
```

在初次成功 Start 后，快照组分别读取入口旧值 2、1，成功捕获后依次提交 a、b；最终 `a=2,b=1`。静态 `Read/Write` 摘要覆盖 a、b，但摘要本身不能表达交换和顺序赋值的区别。将 update 删除而保留两条顺序赋值，最终值为 2、2。

将第二条 RHS 替换为在执行路径上确定失败的算术表达式：若目标与源级失败契约已定义，则该组不得有任何用户目标写入，不发 Done。能力无法实现该错误门控时，应拒绝该目标综合；不能依赖旧 Output 的值继续。

### 15.4 同批派发顺序不改变冻结采样

```flow
in Start;
in Stop;
in Work;
out Changed;
lifecycle(start: Start, stop: Stop);
reg flag: bool = false;

on toggle(Work) {
    flag = !flag;
}

on rising(rise(flag)) {
    emit Changed;
}

order toggle < rising;
```

该片段的 `order` 仅约束同批已就绪派发；`rise(flag)` 的采样发生在普通处理器之前。如果首次合格采样时 flag 仍为 false，本批 toggle 后变 true 也不会使已冻结的 rising 取得资格。后续合格活动帧是否观察到上升取决于中间写入与采样。不能将 order 当成重新采样指令；静态分析还须考虑跨批读写及目标能力。

### 15.5 时间与身份捕获

以下是同一行为中的定时槽和一个处理器内的登记语句；结构中的 `restore_position` 与 `actor` 需另行声明。基础原生档案只覆盖 §9.6 中的三种标量。`libnmo-entity-v1` 另支持 `vec3` 定时捕获和受约束的 `Translate`、`Set Position` 调用，见[实例检查](../src/behavior/check.c#L2191)和[实体场景](../tests/scenarios/entity-position.nmf#L13)。本例须把 `restore_position` 绑定到匹配的 `Set Position` 实例。

```flow
timer restore(value: vec3): frames {
    call restore_position(target: actor, Position: value);
}
```

```flow
after restore(2, value: origin_pos);
```

`origin_pos` 的值在登记时捕获；`actor` 的类兼容性与所绑定身份的寿命另查。销毁后同号复用不得调用新对象。登记时若捕获失败，保留旧登记。调用还必须具备同步完成/错误、实参复制和外部效果合同。

当 `after` 位于另一个定时回调或其同步 enter 中，即使 duration=0 也只能从下一活动帧准入；同帧重复图访问不是新时钟域。验证应覆盖此现行边界。

### 15.6 精化与动态数组

对 `read(Energy[row].Points)`，即使有 `row ≥ 0` 与静态上界，也不能仅据此消除运行行存在性判断。若数组行数由宿主动态修改，必须证明索引在实际访问时有效，或按规定返回 `Err(NotFound)`。

若同一处理器先检查数组长度，再经过可能改变数组布局的原生调用，旧事实应失效。分析器不得以 SMT 对旧长度的 UNSAT 结果批准动态读写。

### 15.7 验收矩阵

| ID | 正例 | 反例/变异必须被检出 |
|---|---|---|
| TY-01 | 同一规范类型、成员和键名、构造器与字段单位 | 同名异 GUID、等宽异型、误读 flags、混用单位、越界、双舍入或零符号错误 |
| TY-02 | 先绑定后证明、闭合目录中的原生首匹配 | 结果歧义、区间剪枝、目标改选、交换单输入、目录更新后沿用旧绑定、实参副作用乱序 |
| TY-03 | Elab 静态参数及合法 generate | 读取运行 reg 计算形状、递归展开、静态遮蔽冲突 |
| PL-01 | 稳定值 let，来源随后改写 | 将借用缓冲当 snapshot、捕获失败仍创建绑定 |
| PL-02 | 入口全初始化、共享 local、重启保留、单臂写后可读、右值适配 | 可写槽协变、非法赋值、读写 expose 别名或 time 输出、复合赋值重复读取、重启误清输出 |
| PL-03 | update 捕获旧值、最后写入及有序发布 | 提前 store、采样未选路径、失败部分提交、漏掉 pout 到 local 的写入 |
| GR-01 | 控制极性、flow 配对、then 独占与 loops 回路 | 旧匿名 on、混入行为、共享后继出口、无环标记、跨非法图边界 |
| GR-02 | 单源输入、多发布者、外围与锚定端点身份 | 越过遮蔽、合并三种关系、共享环、写传播环、同一输入接受第二来源 |
| GR-03 | 精确体、条件槽、add、without、raw_name 与原生改型 | 静默补槽、重排有序列表、同时保留默认与显式来源 |
| GR-04 | 同身份的合法 expose | 将其生成新 Parameter 或 shared source |
| EF-01 | 纯签名、惰性读取、原生 via 的节点语义 | Random 合并抽样、Structure copier 隐含发布、未知效果作 pure、把节点输出名当快照 |
| EF-02 | 私有资源独立、可证明序列化 | 漏报共享对象、管理器、同图发布与读冲突，单凭 priority 或脉冲因果解除冲突 |
| TM-01 | 同批 order、规范展开序、图唤醒与后继批次 | 逆序或环、跨批推论、排版改变计划、失败重试、重入沿用基线 |
| TM-02 | 有效定时登记/取消 | 同帧重入旧票据、重登记被旧回调清除、错误准入同帧新任务 |
| LT-01 | 正常对象绑定及受验证解引用 | 销毁后同 CK_ID/同名同类复用、跨未知调用错误保持寿命事实 |
| RF-01 | 有界整型 for、D7 路径精化与只读适配 | 保留不可达边、零步长、溢出、浮点误证、旧事实、同界冒名、将精化引入可接线槽 |
| CP-01 | 规范编码、按所选策略验证证据闭包 | 非规范字节、漏边或拼接策略、档案与产物错配、单目标实测冒充普遍证明 |
| ED-01 | 区域授权、锚定改名与改值、文档批编辑、重定向后删除 | ref 越权、外围变化、漏边、重叠或互斥字段、管理器冲突及悬空引用 |
| ED-02 | 保留未知记录，按 Schema 重建对象与插件段，分别验证绑定与无绑定提升 | 私有布局或版本错配、重定位错误、以可保留推导复制/创建/运行权限 |
| FV-01 | 效果、失败、类型证明及参考轨迹相容 | 低报失败上界、吞错、重排求值、伪造等待 |

逐项核对结果见 [§15.7 验收证据与缺口](type-system-acceptance.md)。每行同时要求正例和反例。解析、静态检查、独立图检查、动态轨迹、形式证明与真实目标符合性分别计证。

---

## 16. 实施顺序与准入门槛

### 16.1 0.5 设计核对

**S0 已冻结。** 本文、[验收表](type-system-acceptance.md)与 [D7 第一阶段设计](static-generics.md)以同一提交为 0.5 基准。已核对 §15.7 的 20 个主项、附加反例及下表的决议映射。冻结只确认设计范围和判据。每项运行、目标和证明结果仍须按[验收表 §6](type-system-acceptance.md#6-如何判定完成)独立取得。

后续改变类型裁决、可观察行为、适用入口或通过条件时，另列修订和受影响的编号，保留 0.5 的判据与反例供对照。实现进度、临时豁免和单个宿主的结果不改写冻结基准。

| 决议 | 对齐后的判断 | 主要验收编号 |
|---|---|---|
| D1 声明与形状 | 文件展开、词法边界、设置与真实槽位、原生后继、区域保存身份 | TY-03、GR-01 至 GR-04、ED-01 |
| D2 值与运算 | 单位、成员及管理器、源码求值与原生计算分域、重载选择与舍入 | TY-01、TY-02、EF-01、RF-01 |
| D3 兼容关系 | 输入单源、多发布者、跨图端点、只读适配和可写位置不变性 | PL-02、GR-02、GR-04、EF-02 |
| D4 初始化 | local 保留、reg 复位、输出发布、快照与失败 | PL-01 至 PL-03、LT-01 |
| D5 执行顺序 | 区分转发边、行为批次和后继，守住定时票据和同帧屏障 | EF-02、TM-01、TM-02 |
| D6 证据 | 纳入实际模板、目录、绑定模式和宿主版本，区分图比较、字节与轨迹 | CP-01、ED-01、ED-02、FV-01 |
| D7 扩展 | 节点头先绑定声明再解释尖括号，精化不选重载，区域发布要求自含 | TY-02、TY-03、RF-01、ED-01、FV-01 |

### 16.2 里程碑

| 里程碑 | 交付物 | 完成标准 |
|---|---|---|
| S0 · 规范冻结 | 对齐 R1/U1/U2、§3.7、§3.13.7–15、对象模型 §10.8 与现行文法 | 术语、语法与语义版本一致，D1–D7 决议可追溯至验收条目。 |
| S1 · Unified Static Kernel | kind/type/place、原生签名、BlockDesc、端点、Schema、文档编辑与义务接口 | 当前可见语法与 Typed IR 共享一套判断；拒绝用例覆盖，Level 0 不丢失信息。 |
| S2 · Semantic Evidence | 捕获/写回/发布、效果摘要、宿主与目标能力闭包 | 原语合同逐项绑定；独立检查能发现错误效果与失败协议。 |
| S3 · Temporal & Refinement | 数据流、批次、order、寿命、时间域、范围和预算 | 现行生命周期/调度反例可检出；约束来源及 Unknown 明确。 |
| S4 · Mechanized Core | Formal Behavior Kernel 与 Source Core 静态定理 | 指定 int/bool 同步子集具有可机器检查的类型、效果、失败、快照和目标精化证明；运行符合性独立验证。 |
| S5 · Abstraction Extensions | 静态泛型、ADTs、纯函数、接口及受限效果多态 | 各新构造复用 Core，具有完整的静态/动态规则、表示合同、证明义务与兼容性策略。 |

S0 核对设计覆盖与判据是否确定。20 项的运行结果和证明分属后续里程碑，不能将文档核对计入通过数。S1–S4 可以交错推进。尤其 Formal Behavior Kernel 与目标合同应在第一批规则设计时开始验证，不必等整个类型检查器完工。S5 不应以牺牲当前结构保真和行为正确性为代价。

任何新特性进入稳定标准至少需要明确：kind、名称与阶段、定义等价/兼容关系、值与 place 规则、效果及失败、寿命与资源归属、展开与表示、目标证据、静态算法及反例。若某项不适用，说明原因；不能以“底层引擎处理”代替规范。

---

## 附录 A · 静态判定速查

| 问题 | 权威判定 |
|---|---|
| 两个名称是否同一对象？ | 名称解析 + SymbolId/原生身份映射 |
| 两种值能否互换？ | `≡` / 已定义的 `<:` / 显式 `Convert` |
| 两端能否建立关系？ | `NativeLinkOK` + 关系类别不变量 + 权限 |
| 一个值能否赋给某存储？ | 类型检查 + `Capture` + `Store` + 发布/失败合同 |
| 一个值能否跨时间保存？ | `Capture(..., TimerCapture, ...)` + 作用域/寿命合同 |
| 两个处理器是否能安全组合？ | 效果与别名上界 + 批次、顺序、互斥及外围证明 |
| 某约束能否在编译期成立？ | `Φ ⊨ φ` + 正确数值、数据流和模型前提 |
| 一个逻辑值是否可放入原生槽？ | `Rep` + 该使用位置的目标能力 |
| 一个原生对象能否无损保留？ | `Preservable` + 结构 oracle，而非高级类型安全 |
| 文档字段和引用是否合法？ | 版本化 Schema、字段值域、关系闭包及重定位合同 |
| 一个编辑是否越权？ | Footprint、origin、所有权与前置条件 |
| 编译是否保证正确运行？ | Static check + target discharge + validated lowering + runtime conformance domain |

## 附录 B · 与旧提案的语法和语义兼容

| 旧提案/草案 | 现行 `language.md` 的基准 |
|---|---|
| `module` 与独立模板体系 | `block` 统一积木；定义的身份决定语义类别 |
| `complete script` | `script` |
| `node n: B()`（无实参） | `node n: B;` |
| `in X: pulse` / `in x: int` | `in X` / `pin x: int` |
| `out X: pulse` / `out x: int` | `out X` / `pout x: int` |
| `connect` | `link` |
| `node n: B exact { ... }` | `node n: B { ... }`，带体为精确体 |
| `ref node<B> n = ...` | `ref n: node<B> = ...` |
| `@[key = value]` | `@[key: value]` |
| `lifecycle { start: Start; stop: Stop; }` | `lifecycle(start: Start, stop: Stop);` |
| `self` 可被参数遮蔽 | `self` 保留且只指根脚本宿主 |
| 普通动作后采样边沿 | 生命周期之后、普通处理器之前冻结采样 |
| `after restore(frames(2)) { ... }`，从登记处隐式捕获 `let` | 声明 `timer restore(params): frames { ... }`，用 `after restore(2, key: value);` 显式捕获实参 |
| 回调中新任务下一次访问可执行 | 回调及其同步 enter 登记的任务最早下一活动帧准入 |

本表只列已从现行资料确认的差异，不代表完整迁移指南。`graph`、`ref graph` 等仍在可见规范中出现；不得据“统一积木”直接推断其全部语法已删除。完整文法需以 revision 文档为准。

## 附录 C · 规范依据与设计决议

### C.1 依据索引

下表中的《语言规范》《语言修订》《对象模型》分别指 `language.md`、`language-revisions.md`、`object-model.md`。除 §16.1 列明的三份冻结文件外，其他 `docs/` 资料保留在本地，按文件名和章节引述。源码、测试及 CI 链接对应 §0.1 的代码基线。

| 来源 | 本文引用范围 |
|---|---|
| `language.md`，现行规范 | §3.1–§3.4 类型、积木、槽位、名字、调用与关系；§3.6 编辑所有权；§3.7 事件与时序；§3.8 核心展开。§3.5 的 EBNF 是历史文法。 |
| `language-revisions.md` | §3.10、§3.13、§3.16 的声明、文法与积木模型；§3.30.6–§3.30.7 的决议及 §3.30.8 的条目位置矩阵。后者按本文核实的入口适用。 |
| 《对象模型》§10.8、[类与对象检查](../src/documents/objects.c)、[文档编辑](../adapters/libnmo/document_edit.c) | 普通创建、版本化布局、插件契约、对象 Overlay 与引用重映射。 |
| `overview.md`、`semantics.md`、`compiler.md` | 身份和阶段、时序、效果、复制及寿命、结构与轨迹核验。 |
| `targets.md` §5.3、`evidence.md`、[场景](../tests/scenarios) | 目标合同、适用范围、经验性证据与反例。 |
| [静态泛型设计](static-generics.md) | D7 第一阶段的文法、约束、联合推导、特化和反编译要求。 |

**归档来源。** 早稿引用的 `NemoFlow-Language-Design-Principles-and-Core-Semantics.md`（Draft 0.1）、`2026-11-15-nemoflow-behavior-design(1).md` 和 Behavior 模型 v1.2（`01-state-model.md` 至 `08-scenarios.md`）均未随本次两个工作区提供。它们只标识历史来源，不作为可复核的规范依赖。设计原则、行为和验证分别以上表的总纲、行为语义、编译器和目标文档为准。尚无可复核目标合同的机制保留为待证前提。

### C.2 D1 · 声明、实例与槽位

**判断顺序** 先按 §2.3 完成文件展开和侧车重组，再按现行 §3.13.2、§3.13.7–15 和 §3.30.8 判定源码容器及合法条目，再登记名字和签名，解析引用并检查封闭性及递归，最后按实例展开、核对形状、汇总来源和分配角色。导入身份采用解析后的声明，定义处绑定正文和默认式，使用处绑定显式实参。禁止遮蔽现行规则保护的名字。未使用的定义和空 `generate` 同样做与实参无关的检查，依赖范围或宿主的条件带到实例。

- 有原型身份的定义及原生契约不得捕获外层静态值、文档资源或自由类型。穿透类型属性、局部辅助声明及依赖检查，`self` 仅按宿主语义使用。无身份积木只捕获合法的定义处词法环境。实例化不能把任意调用图中同名的动态量带进定义。实际嵌套图在 §6.6 的连接位置可以引用外围数据，不能据此跨图捕获处理器局部量。实例依赖按声明身份判环，换名、换参或经库互调不能规避。
- 具名实参按键唯一绑定，拒绝未知、重复和漏掉的必填项。省略才启用默认值，按形参顺序在定义环境读取前序绑定。每个生成索引、实例、作用域有独立存储、状态和派发资源。规范角色键使用展开路径和具体契约，不用指针或别名拼写。
- 省略体取默认形状，精确体核对完整有序槽表，普通 `with` 依 §6.3 区分用户积木、原生设置、缺槽、追加、覆盖及改型。每个槽保存原型位置、实际位置、源名、原始名、类型、设置依赖和角色。形状改变后重算端口、别名及 `then` 出口，不能复用旧下标。
- 在图作用域登记 `pout … as` 和 `let … via` 名，检查 `via`、后继独占和图级转发，按 §9.4.1 还原实际连线和行为派发点。保留原始条目和生成关系的对应，实例化及接回外围后再查环。
- 先将暴露别名归并到真实槽，再收集全部关系。声明的 `pin` 默认值仅作后备，接线时去掉后备。精确体或 `with` 写出的输入值与显式来源冲突。输出初值和目的列表可以共存。普通锚定记录保持具体身份，按 §10.8 投影外层 Local、参数别名及已折叠的 `with`，仅合法提升体另建临时图作用域。展开不授予覆盖原件的权限。

### C.3 D2 · 字面量、转换和两个重载域

1. 在各候选内先收集显式类型、期望结果、非字面量和槽位的等式。同一变量的字面量一起定型。整数字面量的无符号量值上限是 `18446744073709551615`，超出即拒绝。无期望时整数默认 int32，负号与量值共同判界，`-2147483648` 合法，正的 `2147483648` 非法。实数默认有限 binary32。无其他证据的整实混合组只有每个位置都允许时才取 float。
2. Core 在已确定且允许数字字面量的 float 槽、静态绑定和组件位置，将不超过上述上限的整数连同直接作用于数字的可选正负号按数学整数舍入到 binary32，允许超出 int32。实数字面量从有符号十进制值舍入。均取最近值、正中取偶，只舍入一次，非有限结果拒绝。整数 `-0` 的结果是正零，实数 `-0.0` 保留负零。已定型的表达式和运行一元运算另按签名处理。文档字段仍遵循 §10。`time` 和原生单位按 §3.2 分域检查。
3. 源码重载以所有位置实参和期望结果联合求解。对共享变量传播并对剩余关联候选有限回溯。判据包含每个调用的声明、重载和规范代换。无解、变量未定、多解、超预算分报。约束不能补空，宿主缺能力不能改选。`L()` 返回 int/bool，`R()` 返回 int/time 时，同型二元形参的唯一公共解为 int。选择过程不读运行输入。D7.5 在候选阶段仅考虑适配形状，任何区间引入证明均推迟到联合解唯一之后。执行时按源码顺序逐个捕获，失败跳过余项，未使用的形参照常求值。`?:`、`&&`、`||` 仅求需要的操作数。
4. 显式原生图条目固定运算 GUID、结果与两个输入身份。缺位为无父类型的 None。按[注册查找](../src/language/operation.c#L371)先查当前三元组，未命中才依次沿结果 R、第一输入 A、第二输入 B 的父链按 RAB、AB、RA、A、RB、B、R 深度优先递归。每项把指定维度各上移一级，不存在则跳过，同一轮已查三元组不重复。**命中首个注册函数立即停止。** 只有 A、B 均非 None 且原顺序穷尽无匹配时才交换一次，从交换后的根重新搜索。单输入 `(T,None)` 不接受仅有 `(None,T)` 的插件。目录不完整、父链环或查询失败均不得当成无匹配。按 §7.1 固定实际函数和交换标志，保留原端口及源级求值顺序。
5. 数字在 time、angle、Euler Angles、百分比和文档字段中依 §3.2 分域。不从目标可存四字节倒推接受裸数。结构值中的成员字符串、`key`、`message`、`attribute` 按 §3.2 在已绑定的槽类型下解释。不得拿成员是否存在、宿主是否认识键名或某一管理器条目是否可用来选择源码重载。保存图的编辑按 §10.8 再检查存储和权限。

`none` 依所在位置分别表示无宿主、允许的空对象或原生缺省，不提供类推导证据，不等于 0、空字符串或代数构造子。转换只允许已有构造器或明确签名的运算，逐项检查定义域、精度与失败边。禁止用浮点中间值替代受检 int32。显式原生运算和 `via` 依 §7.7 保留节点合同。受检整数除法向零截断，余数与被除数同号或为零，零除及最小整数除以或取余 `-1` 均失败。

**基线差异与迁移。**

- 基线[整数读取](../src/language/parser.c#L316)限制非负量值不超过 `4294967295`，直接负字面量[下限](../src/language/parser.c#L355)为 `-2147483648`。`integer_value` [归一整数零](../src/language/parser.c#L365)。[静态字面量](../src/language/static.c#L350)进一步检查 int32，`const f: float = 3000000000;` 因而失败。[向量分量](../src/language/expression.c#L169)从 AST 的 uint64 字段取值，`vec3(3000000000,0,0)` 可通过。Core 在 float 上下文对两处均允许 uint64 量值，不扩大保存 ID、下标等字段的范围。
- **单次舍入向量。** `9223373686122217471`（`0x8000017FFFFFFFFF`）比相邻两个 binary32 的中点小 1。直接舍入得 `0x5f000001`，经过 binary64 恰好落在中点，取偶得 `0x5f000002`。此整数源码在基线解析时已被拒绝。用 `9223373686122217471.0` 可另查[实数解析](../src/language/parser.c#L435)、向量分量和[锚定值](../adapters/libnmo/export.c#L2724)经 double 中转的路径。Core 要求两种写法均直接舍入，等位判断与写入须使用同一规则。
- [当前查找入口](../src/language/operation.c#L408)在无匹配时也交换缺位，但[声明收集](../src/language/operation.c#L61)按前缀填入形参。上述统一规则随显式修订启用。逐例比较新接受项、已接受项的实际绑定和符号位。若旧成功程序发生差异，要求显式迁移或拒绝升级，禁止静默改变旧修订或重解释保存记录。

### C.4 D3 · 关系兼容矩阵

以下为新建高级图的准入上界。先按当前图与声明角色定向，再按表判断，最后要求实际后端支持该位置。未列组合拒绝。保存图允许按精确契约保留更宽的原生关系，不能据此为新增边授权。

| 源 | 目的 | 关系与条件 |
|---|---|---|
| 本图输入、子项输出或内部脉冲 | 本图输出、子项输入或内部脉冲 | 控制边。限定同图可见性。匿名重复拒绝，具名按独立身份验证。数据端点不得参与 |
| 可见的 local、reg、setting、pout | pin | DirectSource。相同规范 GUID，源须可按所需协议读取。reg 按其 Local 存储解析 |
| pin | pin | SharedSource。相同 GUID，保留共享输入身份，解析到最终来源，不生成值副本 |
| 上两行的持值源或 pin | target | 分别为 DirectSource 或 SharedSource。按槽身份、对象参数类型、目录兼容性及下述类方向判断。target 无出边 |
| pout | 可写 local 或 pout | PublishDestination。相同 GUID，按序追加，核对复制与发布。不得借此覆盖处理器专有的写入角色 |
| 普通 wire | pin | 按需计算的只读来源，结果类型精确相同。核对短路、读次数和失败路径，不给它建立赋值目的 |
| 直接子项 pin 或 pout | 父图同向列表 | 仅 `expose`，保留同一参数身份，按 §6.6 验证 |

原生调用线经 §7.7 展开后按[参数运算的输出](../src/language/connections.c#L188)检查，不能由普通 wire 一行推断其全部权限。

**单源只约束输入。** 同一 pin 或 target 只许一个有效来源。按[连接检查](../src/language/connections.c#L479)，不同 pout 可发布到同一个 Local 或合法图输出，各保留自己的有序目的表。发布者独立，后执行者覆盖前值，不能据声明顺序指定赢家。拒绝自连、同一发布列表的重复目的、共享环、求值环和传播环。禁止把 Local 的写入当作拉取依赖。处理器拥有的 reg 与可写 pout 另受 §5.2 保护。

[限定数据路径](../src/language/connections.c#L431)在展开标记为远端时，读端只可向 pin 或 target 供值，写端只接受 pout 发布，交构建器核实最终对象、方向和类型。这不豁免普通连接检查。Baseline 在部分数据边接受目录相关类型，表中同 GUID 条件是 Core 无额外兼容证据时的保守上界，不能将这些现有结构一概记为静态拒绝。

结构建图只核验槽绑定，不要求已经持有活对象。允许 `CK3dEntity = none` 的持值源和无源的同类 pin 连接允许的 target。新建高级图对不同 GUID 要求目录兼容且来源声明类等于或派生自接收类。例如 `CK3dEntity → CKBeObject` 可成立，反向不能用双向兼容代替安全性证明。首版不提供隐式向下窄化。现有原生图中更宽的合法关系仍可保真。使用时按具体读取或调用协议另验缺源、空值、动态类和对象代次，不能因建图成功推导可解引用。

处理器写回时，目的槽保持声明类型，按 §4.3 适配并捕获后的值须与其定义等价。普通赋值和 `update` 均禁止对目的位置做协变适配。只读值位置按 §4.3 允许已证明的对象引用从派生类上转到祖先类，且须保持来源、寿命与访问权限。读写槽、可变接口和泛型实参不变。原生双向兼容不产生向下转换、不同单位可替换或跨多个连接传递的子类型事实。现行行为图不能因为结构图允许 `target` 而增加目标槽。

### C.5 D4 · 启动、保存与确定初始化

| 位置 | 建立初值的时机和内容 | 失效与限制 |
|---|---|---|
| `reg` | 每次 Start 和重启，先写显式编译期值。省略时 int 为 0、bool 为 false、time 为 0ms、vec3 为三个正零 | 声明 reg 需要生命周期。Stop 不代替启动，保存的运行值不能覆盖下次启动值。其他类型须先定义初始化合同 |
| 行为图可读 pin、local、setting | 先解析来源或保存值。新建无值 int 和 bool 使用其标量默认值。time 须有合法时长默认值并有生命周期 | Local 和配置不随 Start 重置。缺失宿主来源按既有读取协议处理，不能把读取失败统一替成零 |
| 行为图 pout | int、bool 由保存值、声明初值或新建标量默认值建立。成功写入才发布 | 失败不发布未提交结果。重启不隐式重置输出，显式实例 reset 依目标重置协议。time 输出在处理器中既不可读也不可写 |
| `expose` 引入的名字 | 结构端口别名，共用原参数的保存身份 | 不产生父图处理器的值绑定或写权限，普通读写及 `update` 均拒绝 |
| 原生槽及其他类型 | 按精确保存值、显式构造或已核验的目录默认协议建立，引用可空性另验 | 缺值、旧输出和未知表示允许按原样保留，不能凭宽度或全零字节授予读取、复制或创建 |
| let、定时参数、数组和对象 | 仅成功捕获、登记或绑定后产生对应事实 | let 离开作用域失效，回调核验票据和激活，数组布局与对象代次在每次可能失效后重验 |

**入口不变量。** 每个获准派发的处理器，其 `reg`、本图可写 `local` 与 int、bool `pout` 均已建立初值。普通 `let` 必有 RHS，`pin/setting` 只读。节点和处理器共享 Local 存储，重启保留 local 与 pout，只重新初始化 reg。缺省 `reg` 在单臂写和零次循环后仍可读取，未写路径观察入口值。保存的 `pout` 同样可读。缺少合法初始化协议的类型在声明或目标准入时拒绝。不得构造现行文法没有的“未初始化可写槽”反例。

**过程内事实。** 以实际存储身份、激活和版本为键。先将正常前驱的当前版本映射到同一合流版本，再保留共同事实。分别写入的不同值可合流，互斥的具体值事实丢弃。循环包含可达的零次路径与回边，失败及提前退出独立传播。`update` 按旧状态捕获全部选中项，成功后按最后有效写入顺序提交。未知调用让可能受影响的事实失效，已独立捕获的值保留。初始化、可读、可写、可发布分别证明。

**扩展边界。** 仅未来显式未初始化的局部声明需要以“必经成功写”判定，正常前驱取交集，循环按可达边求不动点。若开放无默认值的持久槽，必须另建跨 Start、状态、处理器、定时回调、重启及失败路径的状态不变量，证明所有准入点均可读。在此之前不开放该扩展。

### C.6 D5 · 普通派发、偏序与时钟

**一批是一个行为实例的一次合格访问。** 派发表只收行为端点。图级 `flow`、显式连线和原生节点唤醒遵循 §9.4.1。具名行为的后继按展开后的新端点核验，外围节点写入不在旧批中回填。 同一帧的第二次访问是新批次。按 §9.4 的屏障执行，Stop 胜过 Start。重启先撤销旧激活和票据并完成允许的退出动作，再初始化、派发启动钩子、进入初态和建立订阅。启动失败保持未激活。成功后方可处理本批输入。状态迁移撤销旧资格，新激活的普通事件下一批才可参与。普通事件 `goto` 触发的同步 `enter` 可在到期冻结前登记零时长槽，由仍有效的新所有者当批派发。回调 `goto` 触发的 `enter` 则处于定时阶段，最早下一活动帧才可派发。脉冲返回引起的后续访问不属于当前偏序。

| 阶段 | 无本阶段显式边 | 存在本阶段显式边 |
|---|---|---|
| 普通事件 | 依次为实例单脉冲、状态单脉冲、any/all、消息、frame、边沿。前两组各按输入序号升序，同序号依展开声明顺序。消息按已冻结投递先后，其余同组按声明顺序 | 对完整阶段的端点静态拓扑排序。每步取入度为零且规范展开序号最小的端点。已冻结的消息也按这个计划派发 |
| 定时回调 | 槽声明顺序 | 独立使用同样的拓扑排序。普通事件的偏序不改变本阶段并列规则 |

本节的声明顺序统一指**同一实例展开后的规范条目序**。按图体条目从前到后遍历，在原位置展开模板，生成体按实际生成迭代顺序展开，FSM 按状态及其条目顺序深度优先访问。图条目级具名 `then` 的合成后继在本图原条目后依创建顺序追加，父先于子。[内部名](../src/language/elaborate.c#L4622) `parent@N` 避开已有声明和 `order` 两端的名字，不能靠猜测内部编号对它排序。逐个端点分配唯一递增序号，保留各阶段在此序列中的相对次序。子实例单独编号。导入遍历顺序、字节偏移、文件名、注释与排版不参与比较。[基线实现](../src/behavior/schedule.c#L178)仍按 `span.begin` 及内部序号比较。迁移须对照多文件模板、同一声明多次展开和格式化前后的派发轨迹，禁止静默改变已绑定计划。

先排整个阶段再按本批资格过滤。跳过未就绪中间项仍保留传递次序。生命周期内部和独立 enter/exit 不能加边，跨阶段只接受已有屏障方向，反向与环均拒绝。冲突分析只采信同域内显式偏序的传递闭包、互斥性和已证屏障。默认次序和 `priority` 均不能解除源码资源冲突。`on h(relay.out[0])` 的输入可能在本批前已锁存，须与其他可能同批的普通处理器检查冲突。不能从某次 `emit` 的因果路径推导同阶段互斥。

冻结先锁存输入与消息、合并 any/all、采样当前帧有资格的边沿。边沿采样（`semantics.md` §2.2 第 7 条）按作用域激活和活动帧去重。失败保留旧基线并耗掉该激活的当帧机会，同帧再访不重试。若尚无成功样本，下一次成功只建立基线。同帧退出并重入会产生新激活，独立重建基线，不沿用旧样本或采样标记，也不补发边沿。派发前逐项复查所有者与激活代次。一个投递在该作用域内首次派发前共同重订阅，之后的新投递留到下一批。普通动作的故障结束该动作路径，保留已完成效果，不得产生本路径后续写入或伪造另一个就绪事件。其他端点仍按其资格和既有失败协议处理。

- `frames` 的非负 int 常量按后续不同活动帧计数，登记所在帧不减。`time` 按观察到的活动帧各取一次有限非负 dt，登记时取该访问可用的 dt，同帧额外访问不重复累加。达到阈值用大于等于，暂停不推进活动时钟。
- 以上 `time` 规则描述语言语义。参考解释器与使用同一计时语义的注册实现按各自合同核验，不继承内联图的量化限额。[当前原生内联](../src/synthesis/timers.c#L132)的登记时长须在闭区间 [0, 2¹⁸] ms 且为 2⁻²⁸ ms 的整数倍。dt 须有限非负，低于上界时须为 2⁻²⁹ ms 的整数倍，达到或超过上界仅对计时累加按上界饱和。不得把过大的登记时长也截到上界。常量超域在目标预检拒绝，动态值只有在目标域及错误合同明确允许时才用 guard，登记失败保留旧票。无法保证输入域或守卫语义时拒绝该目标，不得声称域外等价。
- `wall` 将有限非负 binary32 毫秒精确放大后向上取整到纳秒，超出 uint64 的时长拒绝。时钟缺失、读取失败或倒退走失败边。截止时刻加法溢出标为不可达，不回绕。暂停可推进墙钟，恢复后的合格访问才派发。到期冻结共用一次本阶段所需的墙钟样本。
- 到期冻结记录槽和票据。派发前重验当前票据并先消费再执行，取消、重登记和状态退出使旧票据失效。回调阶段同步创建的登记最早下一活动帧准入，零时长也一样。图边两个延迟字段只参与原生结算。验收需区分同批、同帧不同批、下一活动帧和暂停恢复。

### C.7 D6 · 证据、信任与失效

**核验单位** 每条 §11.6 记录仅证明指定判断在指定输入域和环境中成立。文件输入依赖 §2.3 的实际解析及展开结果。涉及保存源码时还要绑定侧车版本及摘要、锚定或独立重建模式、对象和槽位绑定。涉及图行为时绑定设置回调、实际槽序、执行域、转发次序、后继端口及发布合同。依赖发生变化时重算受影响的判断。绑定重建的证据不能转授给移除绑定的源码。

下面固定逻辑交换格式，面向未来的独立验证器。它不改变现有补丁、侧车或文件编码。

| 必填字段 | 规范值 |
|---|---|
| `schema, rule, subject` | 模式版本 1、规则及修订号、义务种类、规范类型、实际实例与槽位、来源、权限、阶段和用途 |
| `environment, domain` | 语言版本、特性集、目标及 profile 摘要、宿主和插件版本、目录实际类型与原型映射、输入范围、存活及布局前提、运行检查与失败后继 |
| `semantics, artifacts` | 读写、快照、发布、顺序、失败合同摘要，降级规则、观测协议、源码或输入图、目标记录与验证器版本摘要。无关项携带按规则允许的不适用原因 |
| `dependencies, witness` | 依赖角色及内容摘要、策略标识和修订、证据种类、见证内容摘要、生成及核验工具身份、核验结果、适用范围和可信假设。有限测试另存输入、期望、实测及观察器摘要 |
| `status, reason` | `verified`、`unverified`、`unsupported` 及原因。外部声称的状态必须重算，不能直接赋权 |

**根记录的字段类型。** v1 恰含上表列出的 11 个键，键名为表中分别列出的 ASCII 文本。`schema` 为整数 1。`rule` 为仅含 `id: text` 与 `revision: int` 的记录，修订号为正。`subject`、`environment`、`domain`、`semantics`、`artifacts`、`witness` 均为记录。`status` 和 `reason` 为文本，前者限定为表中枚举，已验证且无附加说明时后者为空串，未通过时必须给出规则定义的原因码。诊断译文放在记录之外。

`dependencies` 是按角色索引的记录，每个键对应一个非空、有序的内容键列表。单值角色的列表长度必须为 1，多值角色的顺序由规则定义，空依赖为零键记录。所有 SHA-256 摘要一律是 32 字节的 `bytes`，从外部十六进制清单读入后先解码。`(schema, rule.id, rule.revision)` 唯一指定可信规则目录中的递归字段表，包括键、种类、枚举、单位、顺序、不适用表示及可选性。缺表、类型不符或同版本异表均拒绝，不能由证据自选。改变字段表须变更修订号。

**规范编码 v1。** 每个值先写一个字节的标签。下表标签为十六进制。长度和计数均用无符号 64 位大端，按字节或项计，不含自身。每个嵌套值都带标签，固定宽度载荷无长度前缀。

| 标签 | 类型 | 载荷 |
|---|---|---|
| `01` | record | 键值对数，再按键的原始 UTF-8 无符号字节字典序逐对写 `encode(text(k)) \|\| encode(v)`。每个键都带 `03` 和八字节长度，排序时不计标签和长度 |
| `02` | list | 项数及按原顺序编码的项，保留重复 |
| `03` | text | 字节长度及合法最短 UTF-8，无大小写或 Unicode 归并 |
| `04` | bytes | 字节长度及原字节，非文本名称另需编码身份 |
| `05` | int | 字节长度及 ASCII 十进制。仅 `0` 或可选负号后跟非零首位及任意个十进制数字。禁止 `+`、`-0`、前导零和空白 |
| `06` | bool | 单字节 `00` 或 `01` |
| `07`、`08` | f32、f64 | 4 或 8 字节大端 IEEE 754 有限值原始位，区分正负零。先按指数位拒绝所有 NaN 和无穷。需保存任意位模式时使用带布局的 bytes |
| `09` | set | 对元素完整规范编码按无符号字节字典序排序并去重，写去重后项数及依序编码的项。前缀较短者在前 |

**v1 边界。** 单个 `encode(record)` 最多 16 MiB（16,777,216 字节，含全部标签及长度，不计散列域前缀）。根深度 1，容器的每个子值和每个记录键深度加 1，最大深度 64，边界可取。编码和解码使用相同限制。读入长度或计数后先用剩余字节和元素最小编码长度校验可行性，检查加法、乘法及平台长度转换，再分配或下降一层。越界拒绝，不截断。大文件和见证存放在外部，记录只引用其摘要。此处只约束证据记录。

单对记录 `{"a": true}` 的编码恰为 21 字节，`01 0000000000000001 03 0000000000000001 61 06 01`。这是编码层向量，完整证据还须满足上表必填字段。键 `"aa"` 排在 `"b"` 前，不能按带长度的整段编码对键排序。

记录键与依赖角色的唯一性在集合规范化前检查。重复角色有语义时用带位置的列表。解码须消费整个输入，拒绝未知模式、未知字段或标签、缺字段、重复键、非规范顺序、集合重复、长度溢出与截断。不得在校验时自动修复。示例，整数零编码为 `05 0000000000000001 30`，负零 f32 为 `07 80000000`。空列表与空集合分别以 `02` 和 `09` 起始。

内容键为 `SHA-256(ASCII("NMF-TYPE-EVIDENCE-v1") || 00 || encode(record))`，其中 `00` 是单个零字节，自身键不参与散列。摘要只核对内容，授权取决于本地策略、验证器、前提和证据种类。

**存储与产物绑定。** S2 将记录和见证作为验证工具管理的不可变内容寻址证据库，归入目标档案（`targets.md` §5.3）的外部证据索引。索引的查找键包含输入及目标产物摘要、使用域、规则修订、环境与能力档案摘要，值为按根义务列出的证据键。能力档案摘要只覆盖固定的规则和环境输入，排除证据索引、裁决和自身摘要，避免循环。独立产物绑定实际输入和输出字节摘要。不得依赖源码路径、工作机缓存或文件名选择证据。

对托管产物，另从[提交清单与映射](../src/files/artifact.c#L372)读取并交叉核对 `generation`、`rules_sha256`、`structure_profile_sha256`、基图、源码和各实际产物摘要。两项[协议摘要](../src/files/artifact.c#L76)标识结构规则与结构合同，不能充当完整能力档案或宿主摘要。先对暂存候选的这些值及重载产物核验，再持久化外部索引及证据，最后按现有协议提交同一代清单。忽略未提交代。重放时按权威清单重新匹配，拒绝借用另一代结果。当前格式不嵌入新字段，也不赋予索引发布权。缺证据时可从输入重新生成并独立验证，在证据门控的发布入口不能仅凭清单放行。现行保留入口仍按 §10.7 判断。

| 证据种类 | 授权边界 |
|---|---|
| 机器证明、已检查证书 | 重验定理、上下文、证书及检查内核。仅覆盖已编码的语义和已满足的假设 |
| 受信求解器 | 记录编码、版本、参数和精确理论。只有策略允许且前提域非空、编码适当时才接受对应结论。超时或 Unknown 不通过 |
| 结构核验、受守卫的宿主前提 | 独立重载实际产物或在使用点核验实例代次。静态必证事实禁止转成运行 guard |
| 有限测试、人工审计 | 只支持指定目标、版本和观察范围内策略明确允许的经验性结论。不能代替类型推导、普遍定理、缺失的依赖或其他宿主的证据 |

**独立重算与重放**

1. 验证器从选定规则、实际用途、来源和重载产物独立推导根义务、各义务的必需依赖和所有许可策略的依赖模板。再核对见证所选策略的标识、修订、适用前提与实际实现，用该模板实例化有角色的必需边。对所选证明逐项比对，拒绝缺根、漏边、跨策略拼接、无授权附加边、悬空引用与循环。每条边都要覆盖实际输入域、作用域、版本、语义、环境及用途。证据库中无关的其他策略记录不属于本次闭包。
   - 例如 `LiveAt` 可由覆盖使用点的宿主存活合同消解，也可在语言允许时由使用点代次检查消解。前者验证宿主、身份和保护期限，后者验证实际检查、支配关系、检查后无失效窗口及规定的失败边。两者均须证明同一根义务，无须同时提交。不能仅改策略名绕过必需前提。
   - 若 A 依赖 B，选定的 B 复制协议要求 C，删除 B 到 C 的边后重算全部摘要仍须失败。改选另一合法协议须同步重验实现与新依赖。
2. 外部记录连同声明的状态和原因保持不可变。验证器以内容键、所选策略及模板修订、可信策略及核验器修订、当前环境快照摘要、实际使用域和重算依赖裁决键作为本地缓存键，不把本地状态或翻译后的诊断写回外部记录。涉及可变对象的运行检查须在使用点重做。依赖变化沿反向边使所有使用者失效。
3. 先拒绝格式错误和伪造的闭包。对结构合法的记录按依赖顺序裁决。可信证据已否定该能力或确认目标不支持时为 `unsupported`。其余缺证据、环境变化、Unknown 或核验器不可用为 `unverified`。只有本项及所有依赖满足当前策略才为 `verified`。合并优先级为 unsupported、unverified、verified。并列时先报最短路径，再按规范记录键的字节序排序，保留其他路径与反例。
4. 重放先验证基图、所有权、选择器、当前目录与策略，再在隔离副本执行并独立重载，重新导出根义务、许可模板及产物指纹并重复上述核验。只有成功后才可发布。曾通过的缓存、补丁状态或相同文件名均不能替代重验。

### C.8 D7 · 语言扩展的语法和准入边界

**分阶段采用。** 现行文法仍只允许现行 3C 源码运算等已采纳构造。下列为设计决定，不是可运行示例。后续编译单元由显式选择的语言修订决定可用产生式，导入记录声明方修订。禁止依据解析失败、插件或目标自动切换。旧文件在原修订下保持原 AST、角色和语义。提升结果只能使用请求输出的修订，无法表示时保留具体形式并报告原因。

#### D7.1 静态泛型和纯运算

采用[静态泛型设计](static-generics.md)的完整文法、推导算法、预算及验收项。积木用 `B<T>`，表达式显式调用用 `F::<T>(x)`，允许省略全部类型实参。节点尖括号保留中性语法，先独立绑定节点声明身份，再按[泛型设计 §2.1](static-generics.md#21-声明实例与表达式)区分原生运算选择器与积木实参。不得先查类型名吞掉 `Op<Addition>`，也不能借目录缺失回退。纯函数只用顶层 `operation`，位置参数按值从左到右各求值一次，封闭效果允许算术失败。无递归、隐式世界读取、函数值、运行时字典或动态派发。泛型不开放 `wire`、静态表达式或行为 `call` 中原本非法的运算。静态接口约束由 §6.7 的有序形状、阶段、资源、失败及生命周期合同逐实例核对，实际效果须包含于允许上界。开放效果行、以积木为实参及用户能力实现均不进入此版源码，未闭合效果不得按纯处理。

第一阶段统一启用 D2 的联合求解，包括无类型形参的源码运算。现行检查器按实参顺序收窄。例如 `F()` 可返回 int 或 bool，`Pick` 接受两个 int 或两个 bool，结果类型对应输入且外部无期望。`Pick(F(),1)` 目前可能先报歧义，`Pick(1,F())` 可选 int。第一阶段两者均选 int。这是有意扩大接受范围，不能据此放宽已有成功绑定、改变读序或回退到另一语义。迁移测试单列这种由拒绝变为接受的样本，原修订作为对照，不要求保留双套编译实现。

#### D7.2 第二阶段文法

第二阶段单独启用封闭代数值和具名精化。复用 §3.13.2 的 `IDENT`、`binding`、`type_ref`、`expr`、`arguments` 和[泛型 §2.1](static-generics.md#21-声明实例与表达式)的 `type_params`。下列 `value_args` 只出现在值类型内部。`op_call` 替换第一阶段的 `explicit_call`，仍只接受位置实参。

```ebnf
variant_decl := "variant" IDENT [ type_params ] "{" constructor { constructor } "}" ;
constructor  := IDENT "(" [ value_list ] ")" ";" ;
value_list   := value_type { "," value_type } [ "," ] ;
value_args   := "<" value_list ">" ;
value_type   := type_ref [ value_args ] ;
op_call      := [ IDENT "." ] decl_name "::<" value_list ">" arguments ;
construct    := "make" value_type "::" IDENT "(" [ expr { "," expr } [ "," ] ] ")" ;
match_expr   := "match" "(" expr ")" "=>" "{" arm { arm } "}" ;
arm          := IDENT "(" [ binding { "," binding } [ "," ] ] ")" "=>" expr ";" ;
refine_decl  := "refine" IDENT "=" "int" "[" signed_int "..=" signed_int "]" ";" ;
signed_int   := [ "-" ] INT ;
```

```nmf
variant Maybe<T> { Empty(); Some(T); }
refine PercentCount = int[0..=100];

operation ReadOr {
    (x: Maybe<int>, fallback: int) -> int =
        match (x) => { Empty() => fallback; Some(v) => v; };
}
operation Clamp {
    (x: int) -> PercentCount = x < 0 ? 0 : (x > 100 ? 100 : x);
}
```

**词法与提交点。** 四个新词都是上下文关键字，引号名、限定名中的同名成员和其他位置仍按原规则解析。`::<` 优先于 `::`，再读单个冒号。`=>` 为连续记号。只在类型实参的闭合位置逐个消费 `>`。若词法记号 `>=` 横跨类型末尾和赋值，如 `let a: Maybe<int>=v;`，则将原半开字节跨度 `[b,b+2)` 分为 `>` 的 `[b,b+1)` 与 `=` 的 `[b+1,b+2)`。两者共用原记号序号，记下子偏移，前置注释只跟 `>`，后续注释仍跟下一个原记号。试读失败同时恢复记号、子偏移和注释位置。格式化可写为 `> =`，重读保持 AST、注释次序和诊断所指字符。逻辑拆分不改变原词法序号。原位格式化时须维持 §10.8 中所有插入坐标。若重新分词改变了坐标，必须用[新输出重建记号映射](../src/language/printer.c#L1695)和侧车摘要，或使用完整内联源码，不能复用旧映射。嵌套 `>>=` 依次闭合两层后读 `=`，表达式中的 `>=` 始终是比较。复合记号内不许插入空白或注释。

1. `variant` 和 `refine` 只在顶层声明起点识别。两者不接收 `@[...]`，进入类型名空间并遵守 D1。类型形参不可遮蔽已有绑定。构造子在所属类型内唯一。
2. 只在允许源码运算的值表达式 `primary` 起点，看到裸 `make` 后，按类型语法试读一个完整的 `value_type` 和紧随的 `::`。两者齐备才提交，之后缺构造子、括号或实参时就地报错。否则恢复到 `make`，走普通名字分支，不查询符号表。`for i in 0..make step 1 { ... }` 使用变量，`make(x)` 使用原运算。`make Maybe::Some(3)`、`make Lib.Maybe<Lib.Inner>::Some(3)` 语法上均有唯一边界，类型实参数量与载荷另查。后缀从构造右括号后开始，`make Maybe.Some(3)` 不属于构造语法。
3. 裸 `match` 后的平衡括号紧随 `=>` 才提交到匹配表达式，不能回退为同名调用。`if match(x) { emit Done; }` 保持原解析。在 `if` 条件、`if let` 右侧、`case` 判别式和行为 `for` 的 `range` 三个表达式（起点、终点、`step`）中，`match` 处在头部未被括号隔开的层级时，须将整个匹配式加括号。例如 `for i in 0..(match (x) => { Empty() => 0; Some(n) => n; }) { ... }`。这条规则不向静态 `generate` 开放匹配。普通 `case`、`if let` 和内建 Result 的错误协议不变。打印器保留消歧所需的括号和引号。

#### D7.3 名义身份与使用边界

- `value_type` 只用于源码运算的形参和结果类型、`F::<…>` 的显式类型实参、处理器 `let` 标注、构造目标及构造字段类型。仅带形参的 `variant` 可接受嵌套类型实参，须一次给全。类型按定义符号与有序实参比较，实参不变。拒绝直接、间接的载荷递归、空和类型和未闭合特化。类型参数只能绑定合法的值类型。
- 脚本等号右端 `block_instance` 和绑定为泛型积木的 `node_suffix` 继续用第一阶段 `type_args` 的形状。原生 Op 名始终不进入类型推导。具名精化和代数值均不得用作积木实参，即使经别名、推导、默认值、转发或特化才显露也拒绝。对展开后的 `pin/pout/local/setting/target/reg`、定时参数、`wire`、原生签名与文档字段再检查一次。不得把外部 `int` 来源当成已证精化。`Register<Maybe<int>>` 在第一阶段积木文法中就不成立。`Register<PercentCount>`、`pin x: PercentCount` 在绑定用途时拒绝。编译器私有临时表示不能成为可接线或跨帧的源级槽。
- `make Maybe<int>::Some(3)` 按声明检查载荷并从左到右各捕获一次，失败不构成值。匹配只读判别值一次，每个构造子恰有一臂，字段数量精确一致。绑定为只读臂局部名或可重复的 `_`。禁止 `Pair(x,x)`、遮蔽外围绑定、遗漏或重复分支。只执行选中臂，静态合并所有可达臂的效果与失败。非法判别码按表示合同失败。
- 仅允许处理器内不可变临时值和纯运算间的传值。特化后判别码按声明从零编号，只能观察活动载荷。核验每个载荷的表示、复制、寿命和失败协议。反编译需要可验证的声明身份与合同，不能从相同布局或数值范围杜撰类型。
- `refine` 以声明符号为名义身份，端点为 D2 的 int32 非空闭区间。令 `P`、`H` 为同界不同声明，则 `P ≢ H`，全区间类型也 `≢ int`。只读消去 `P <: int` 不改位、不改变存储。不同精化之间无隐式适配，即使区间相同或包含也拒绝。相同声明经导入别名仍等价。内建整数算术与比较按 `Operand` 消去精化，算术结果为 `int`。期望精化作用于整个算术结果，不反向要求操作数带该精化。
- 显式重新标记分两步。处理器可写 `let t: int = s; let p: PercentCount = t;`。纯运算体只有单表达式，采用已有一元正号 `+s` 显式取得基础 `int`，保留正常区间和失败边，只读一次，不生成额外加法。例如 `Small = int[0..=10]` 时，`operation Widen { (s: Small) -> PercentCount = +s; }` 可证，直接返回 `s` 拒绝。`+` 本身不引入目标精化，逆向没有足够的界仍拒绝。返回普通 `int` 的 `AsInt(s)` 只提供声明界，不能靠内联恢复精化。

**泛型能力。** 第二阶段沿用[泛型 §3.1](static-generics.md#31-两类要求)的精确运算签名表。具名精化和 `variant` 不自动得到 `Ordered`、`Equatable`、`Addable` 等约束实例。适配是值使用点的动作，不能充当能力证据。`p,q: PercentCount` 时 `p > q` 可使用内建整数比较，`Larger::<int>(p,q)` 可用，`Larger::<PercentCount>(p,q)` 缺少精确的 `Ordered` 实例。即便证明某次加法结果在界内，也不能据此满足 `Addable<PercentCount>`。纯运算的按值捕获须按 D7.3 独立核验。

**区域持久化准入。** [当前区域回读](../src/build/region_source.c#L260)只接受首根 overlay 和连续编号的单重载私有运算。第二阶段允许在合法表达式位置做名义类型检查，不自动允许把这类程序写入现行区域。发布到现行格式须先独立证明具体化结果能用上述闭包完整重建，保留构造子选择、求值顺序、失败与精化证明的有效性。不能直接擦掉名义边界，也不能依赖回放机上的原库。若仍需 `variant` 或 `refine` 声明，现行格式拒绝发布。未来要保留名义源码须另定格式修订，并核验声明身份、全部传递依赖和证明，不能按同名重绑。

#### D7.4 具名精化引入的决定过程

仅对 D7.5 **已唯一绑定**的 `NeedRange(e,P,site)` 运行本节。`P = int[l..=h]`，`e` 已定型为基础 `int`。证明所有正常结果都在 `[l,h]` 内，生成 `Introduce(P,proof)`。证明失败在 `site` 报告需要的区间、实际界及来源，保留既定绑定，不插入运行断言。已有同名精化的值直接通过同型检查。

**两个域。** 记 `I32 = [-2147483648,2147483647]`。下列环境是 `Φ` 中的整数区间分量。键是作用域内的稳定绑定身份。

```text
Interval    = { [a,b] | a,b ∈ I32, a ≤ b }
Env         = ⊥env | (StableId → Interval)
ValInterval = ⊥val | Interval

narrow(ρ,x,S) = ⊥env                     if ρ = ⊥env or ρ(x) ∩ S = ∅
              = ρ[x ↦ hull(ρ(x) ∩ S)]   otherwise
introduce(e,P) succeeds iff bound(e) = ⊥val or bound(e) ⊆ [l,h]
```

`⊥env` 表示整条路径不可达，不能在可达环境中只把一个名字标成空集。`⊥val` 表示表达式没有正常结果。不可达入口给出 `⊥val`，必须求值的子式得到 `⊥val` 时该路径无正常后继，后续环境为 `⊥env`，对应 §4.2 的 `NoNormal`。不把未选分支的故障传播给选中分支。合并环境先丢弃整条不可达边，再投影到共同可见的绑定，逐个取最小闭区间包络。合并值只对正常结果取包络。没有正常输入各取本域的底。真空包含不得消去已有故障或前缀效果，所有路径都要检查名字、类型、重载唯一性、常量合法性等非区间规则。

1. **取界。** 整数常量取单点。按值形参和 `match` 臂绑定初始取声明界，普通 `int` 的声明界为 `I32`。不可变 `let` 保存 RHS 正常结果界，消去精化不丢界。稳定名字读取当前环境中收紧后的界。未捕获的可变读取取全域。调用只用声明的结果界，不凭内联或宿主行为缩窄。跨事件不继承上一处理器的路径事实。
2. **条件。** 只识别布尔常量、括号、`!`、`&&`、`||` 和稳定名字与单个带符号整数常量的六种比较。真边按满足集 `S` 做 `narrow`，假边按 `I32 ∖ S` 做同一操作，交换左右时反转关系。端点在数学整数域运算。常量的另一条边为 `⊥env`。其他条件在正常返回后两边使用相同的后继环境。`!` 交换真假边。`&&` 仅在左真边分析右式，假边合并左假与左真右假。`||` 对偶。`if`、`?:` 各用对应环境，`match` 给每臂加入字段声明界。先按求值顺序传递效果和失效，再使用有效事实。
3. **算术。** 一元正负、加减乘在数学整数上取端点组合极值，交 `I32` 得正常界，交空取 `⊥val`。除数确定为零时除、余均为 `⊥val`。两个单点按 D2 精算，包括最小整数与 `-1` 的溢出。其他除余保守取全域。可能失败均保留失败边。其余合法 `int` 表达式取全域。证明预算耗尽须单独报告。
4. **循环。** 对行为 `for` 按入口顺序一次采样得到 `A=[a₀,a₁]`、`B=[b₀,b₁]` 和已证明严格同号的步长界 `S`，省略步长为 1。闭区间取 `d=0`，半开取 `d=1`。正向循环体入口用 `i ↦ [a₀,b₁−d]`，反向用 `i ↦ [b₀+d,a₁]`。宽整数计算后与 `I32` 相交，空则整个循环体入口为 `⊥env`。每轮只读索引都使用这条包络，不把上轮条件带回。退出时移除索引，不向外传播只在体内成立的界。零次与入口采样失败分开。索引事实不免除 §11.4 的次数、溢出及目标成本检查。

**判例。** 在 `x: PercentCount`、`y: int` 下，`if x < 0 || y == 50 { let p: PercentCount = y; }` 的左真边整体不可达，合流后 `y` 为 `[50,50]`。换成普通 `x: int` 则左真边可能到达，不能引入。`Clamp` 的最后一个 `x` 受两次假边约束为 `[0,100]`，把上界和返回常量改成 101 则拒绝。对三次独立的可变 `pin` 读取不得套用该证明，处理器可先用 `let` 捕获。

[基线区间分析](../src/behavior/bounds.c#L87)尚未提供这套路径规则。[循环检查](../src/behavior/bounds.c#L151)已有入口包络和[每个循环 64 次的限制](../src/behavior/model.h#L387)。`0..=100 step 2` 与 `100..=0 step -2` 至多 51 次，索引均可引入 `PercentCount`。`0..=100` 同样满足区间条件，但 101 次超限。额外 SMT 结论可以独立验算，不得改变本片段的接受集合。

#### D7.5 调用与分支的适配

**先确定绑定，再证明范围。** 适用于整个相互依赖的表达式，包括嵌套调用、分支、实参和期望结果。没有待选调用或类型变量时，满足基础类型规则的表达式有唯一的空绑定，仍须履行引入义务。候选阶段不接收 `Φ`、常量求值结果、路径可达性或范围证明。D2 对字面量的基础类型、表示范围和语法检查照常执行。`int` 候选与精化候选对整数字面量都只查同一 int32 边界。

1. **推导。** 在每个候选内，显式类型实参和确切结果期望依次固定对应变量。已经固定的变量不被期望改写。其余变量用非字面量的规范身份联合求等式，再按 D2 为字面量定型。自由变量处不允许用适配猜测共同上界。仅由实参求出的变量，其所有非字面量证据必须同型，不能先挑一个实参固定变量再适配其他实参。刚性变量按[泛型 §3.3](static-generics.md#33-每个重载的有效条件)在全部允许代入上验证。
2. **形成候选。** 对已定型的每条只读值边界，按下表记录动作。不串接，不按适配次数或精度排序。声明时递归擦除形参和结果中的精化为 `int` 后，按完整签名拒绝重复。擦除只用于查重，不改写名义类型或代换。

| 来源到期望 | 候选阶段 | 唯一绑定后 |
|---|---|---|
| 定义等价 | 保留 | 同型 |
| D3 只读上转或 `P → int` | 保留并记录视图 | 按 §4.3 核验该视图 |
| `int → P`，且该位置允许 `P` | 保留并记录 `NeedRange(e,P,site)`，包括字面量、调用结果及分支 | 按 D7.4 履行义务 |
| 其余，包括 `P → H` 且 `P ≢ H` | 淘汰 | 不适用 |

3. **分支。** `?:` 和 `match` 有已固定的具体结果期望时，把期望分发到每臂，各自记录动作。无期望或只面对待推导变量时，先综合各臂，整数字面量默认 `int`。全部同型则保留。仅混合一种精化与 `int` 时统一消去为 `int`。其他异型组合拒绝。显式期望 `int` 时不同精化可分别消去。即使条件恒真也不能丢弃另一臂的类型候选。各臂的候选组合参与联合裁决，不能按访问顺序决定类型。合流后表达式的**整体类型**可以建立泛型等式，多个独立实参之间不能借用分支合流。
4. **唯一性。** 按泛型 §4.1 的声明、重载、规范代换和全部子调用绑定去重。无解、歧义、类型未定与预算耗尽按该节分别报告。任何 `NeedRange` 均不参与剪枝、覆盖分区、排序或去重。只有完整解唯一后才按求值位置的有效事实检查义务，包括各臂及返回处。定义期覆盖证明中的每个选定分区都必须履行相应义务。失败报告原绑定及范围错误，禁止回溯、改变代换或改选。运行时仍按源码顺序捕获，失败终止后续求值。

```nmf
operation Split {
    (x: PercentCount) -> bool = x > 50;
    (x: int) -> int = x + 1;
}
```

下表中 `flag: bool`、`p: PercentCount`、`x: int`。`Id<T>` 的签名为 `(T) → T`，`Choose<T>` 为 `(bool,T,T) → T`。表中的赋值与标注分别放在独立作用域。

| 上下文 | 类型裁决 | 区间裁决 |
|---|---|---|
| 无期望的 `Split(50)`、`Split(101)`、`Split(x)`，`x: int` | 两解，均报歧义。添加 `0 ≤ x ≤ 100` 路径事实后仍然如此 | 不执行 |
| `let r: bool = Split(x);` | 唯一选择第一条 | 已证 `[0,100]` 通过，界未知或 `x` 为 101 则报范围错误 |
| `let r: int = Split(50);` | 唯一选择第二条 | 无引入义务 |
| `Inc(int)` 接收 `p: PercentCount`，或 `Measure(1)` 返回 `PercentCount` 用于 `int` | 记录消去 | 无引入义务 |
| `Id(flag ? p : 101)` 无期望 | 分支整体为 `int`，推得 `T=int` | 无引入义务 |
| `Choose(flag,p,x)` 无期望，`x: int` | 非字面量等式冲突，交换实参仍无解 | 不执行 |
| `Choose(true,p,101)` 无期望 | 从 `p` 得 `T=PercentCount` | 101 越界。按值调用不能省略第三个实参的检查 |
| `let n: int = Choose(true,p,101);` 或 `Choose::<int>(true,p,101)` | 先固定 `T=int`，消去 `p` | 无引入义务 |

---

## 附录 D · 术语

- **Place**：具有类型、身份、访问及读取/写回协议的存储或来源位置；不是其当前值。
- **Shape**：积木有序接口描述，保留端口类别、类型、顺序和必要属性。
- **Effect**：可能发生的可观察操作上界；与实际有序轨迹不同。
- **Refinement**（类型精化）：用谓词限制逻辑类型的值集合；区别于编译器的行为精化关系。
- **Obligation**：静态使用必须满足的类型、结构、宿主、能力或证明要求。
- **Evidence**：消解特定义务的、绑定有效域和来源的证据；不是用户对原生行为的任意断言。
- **Activation / Registration**：实例或状态的特定激活、该激活中一次具有票据的事件/定时登记。
- **Translation Validation**：对实际候选产物验证源语义到目标语义的实现关系，而不要求先信任整个生成器实现。

---

**最终设计准则：在源码中，开发者主要表达值、积木、连接、动作与意图；在静态演算中，每种表达都具有可推导的身份、类型、资源、效果、作用域和证明义务。语言不通过增加隐式行为来获得强大，而通过少量正交抽象的可验证组合来获得强大。**
