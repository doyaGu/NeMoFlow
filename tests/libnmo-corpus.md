# libnmo 语料执行对照

[逐份清单](libnmo-corpus.tsv)按 `corpus-tracked.list` 的顺序记录 595 份语料。行为驱动已执行 166 份，另有 48 份在结构驱动中执行。合计 214 份。需要补写正文的 9 份和需要改动原文的 7 份单列，避免把对照版算成原文通过。

| 行为驱动的初始结果 | 行为对照 | 结构对照 | 预期拒绝 | 缺少宿主 | 无事件入口 | 补全后执行 | 残片 | 合计 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 未降级 | 0 | 0 | 6 | 1 | 0 | 0 | 0 | 7 |
| 未驱动 | 0 | 48 | 331 | 10 | 21 | 9 | 3 | 422 |
| 已执行 | 166 | 0 | 0 | 0 | 0 | 0 | 0 | 166 |
| 合计 | 166 | 48 | 337 | 11 | 21 | 9 | 3 | 595 |

`baseline` 选择 `not-lowered` 或 `not-driven` 即可查看本轮 429 份。前三列约束行为驱动的文件名、阶段与结果。最后两列解释最终分类与原因。原文的语法树和分析结果另用黄金文件核对。`accept-*` 有些只验证前端，连接实际宿主时仍可能报错。

## 7 份未降级

[行为驱动](engine_test.c)核对每份原文的诊断码和具体原因。[对照版](libnmo_controls.cmake)只生成到构建目录。以下顺序是测试选择，编译器不会替作者决定调度顺序或替换 GUID。

| 原文 | 拒绝原因 | 可执行对照版 |
|---|---|---|
| `accept-block-declarations` | `hits` 无序访问 | `hit < heard` |
| `design-028` | `seenMessage` 无序访问 | `hit < pong` |
| `design-029` | `stage` 等寄存器无序访问 | Listening 状态按 advance、pair、heard、timed、ticked 排序 |
| `scratch-043` | `duration` 无序访问 | `toggle < up` |
| `scratch-045` | `flag` 无序访问 | Cold 和 Hot 状态分别指定 `toggle < down` |
| `reject-behavior-beside-node-type` | Identity 的精确端口类型与目录不符 | 输入、输出由 int 改为 float |
| `accept-operation-beside-behavior` | 宿主没有操作 `6DF3B5E2-4EE45A4B` | 用本地目录 Not 的 `0E5C02E8-3AAD7BB8` |

## 422 份未驱动

- **331 份预期拒绝**。325 份 `reject` 含 131 份语法、161 份静态语义、16 份行为、9 份导入诊断和 8 份须由宿主检查的契约。另有 6 份 `import-reject`，补齐依赖后验证符号链接、两种循环、库大小上限、库语法和不允许导入的覆盖声明。符号链接用例仅在 UNIX 上运行。`cli-imports-009` 孤立执行时缺库，补库后另验重复别名。
- **10 份缺少宿主**。7 份 `host-base` 需要绑定指定对象和摘要的基图，另 3 份 `host` 需要未注册的原型或类型。分别验证 `--new` 拒绝基图绑定及实际目录缺失的 GUID。
- **21 份没有事件入口**。14 份 `passive` 逐份建图、保存、重载。7 份 `declaration` 只有声明或内容为空，验证缺少脚本的诊断。
- **48 份结构对照**。原有 42 份，另为 `cli-imports-007/008/020/021/022` 配置模块和触发入口，为 `cli-patch-004` 配置 Listener 和具名接收者。对 020 至 022 另验证私有命名空间、缺失成员和未限定名称的拒绝。
- **9 份可补全片段**。7 份 `completed` 从配套样例补入处理器，2 份 `structural-fragment` 分别恢复 Counter 模板和两分支基图上的覆盖声明。来源逐份列在清单中。
- **3 份残片**。`cli-storage-000` 只有 Stored 头，缺少外部种子数据。`scratch-017` 只有 Invalid 脚本开头。`unit-010` 是反编译文本的子串断言。三者均保留原文测试。

## 执行对照的边界

1. `fixed` 中的 `design-000`、`scratch-076` 在带完整出边的基图上绑定 Energy 表，分别覆盖正常扣分、缺行与恢复。每帧比较单元值。 `scratch-050` 向具名接收者投递消息。注册运行时按消息名、接收者种类和名字区分订阅，显式目标查找失败不会回退到脚本所有者。
2. `instance` 的 18 份积木按自身默认参数实例化。`companion` 的 5 份片段使用[同一批语料中的定义](libnmo_corpus.cmake)。对照的是实例化后的处理器，原片段的独立解析和分析结果仍由核心回归验证。
3. [结构驱动](libnmo_structure.cmake)提供观测端口、导入库、托管基图或删除前的区域。重载后记录入口执行和各出口次数，与[独立编写的参考处理器](structural_corpus_test.c)对照。另查条件线的数值、Counter 首次激活时的寄存器和出口、2 个组成员和 3 行数组的迭代次数，以及定向消息发出前后的结果。解释器只模拟这些可观测行为。
4. `NeMoFlow Check Int` 的拼写、歧义的 `Nop` 和未声明的 `bb` 各有单独修正版。另有同名消息在不同状态间切换接收者的对照。注册运行时另有[并发订阅测试](runtime_test.c)，验证所有者和两个具名对象互不串收。

## 多消息专项

[七个定向场景](messages)在 595 份清单之外。内联图和注册积木分别重载后与解释器对照，再逐帧比较两路结果。`expect sinks` 独立检查上一帧实际触发的出口集合与调用总次数，也检查没有输出的帧。每路合计 63 帧、42 次访问、41 次投递。

| 场景 | 需要的消息能力 | 验证行为 |
|---|---|---|
| [arrival](messages/arrival.scn) | `libnmo-message-v1` | 反转发送顺序会改变胜出的转移。两个状态机同时收听，过期事件丢弃。验证管理器投递前停止、同帧先执行后停止、重启和重新登记 |
| [ordered-waits](messages/ordered-waits.scn) | 原生等待 | 两种消息同时到达，显式 `order` 决定转移 |
| [shared-waits](messages/shared-waits.scn) | 原生等待 | 模块和当前状态同时接收相同消息，切换后只唤醒新状态 |
| [concurrent-targets](messages/concurrent-targets.scn) | `libnmo-message-v1` | 所有者与两个具名接收者独立投递，同作用域重复处理器共用一次等待 |
| [mixed-batch](messages/mixed-batch.scn) | `libnmo-message-v1` 和实体绑定 | 三种消息分别发给所有者、两个具名对象和一个实体。逆序投递 12 次，下一批只有一个出口触发 |
| [module-waits](messages/module-waits.scn) | `libnmo-message-v1` | 两个非相邻处理器共享一次等待。反编译时生成的处理器名避开已有端口名和保存的处理器名 |
| [order-data](messages/order-data.scn) | 原生等待 | 两种消息、帧处理器和一个寄存器按偏序调度，重建后逐帧核对寄存器 |

`nmf_file_managed_messages` 要求七个场景都能发布、回放补丁并完成普通和 `--lift` 锚定往返，逐份校验结构及文件哈希。`nmf_file_targets` 还验证默认目录和 wire 档案拒绝无法保证到达顺序的脚本，以及启用消息档案后的独立脚本往返。

[`nmf_file_message_lift`](file_message_lift.cmake) 从七份托管导出中提取处理器，另外从五份无需外部对象的独立图中提取 `events.v8` 代码。全部 12 份去除锚点后重新编译，内联和注册运行时均与解释器对照。五份独立源码重建的文件还要求与原件逐字节相同。篡改消息、接收者、初态、迁移或执行顺序都应触发 `E_FLOW_PRECONDITION`。去掉托管文件组后，普通图仍可导出，不能据此断言托管源码。

## 事件和语句的反编译

[`nmf_file_protocol_lift`](file_protocol_lift.cmake) 对 56 个场景中的全部 53 个独立脚本执行 `compile --new`、`decompile --lift` 和锚定检查。每份导出都必须含有处理器。测试删除侧车摘要行，另存源码，在没有基图、导入或原始记录的情况下重新编译。再用原场景驱动重建的程序，分别核对内联和注册运行时与原脚本解释器的逐帧结果。解释器输出按原脚本的端口名解析，再按槽位比对。例如 `beside-structure` 的 `back.in[0]` 还原为 `pulse back`，仍须在同一次访问中发射。

另从回放验证后的 38 个托管区域提取 `Worker`。只有 `array-results`、`early-exits`、`entity-position` 三个场景只能走托管路径，前两者依赖 DataArray，后者依赖实体。还有 27 个组合变体，覆盖帧处理器早退、嵌套分支、同端点不同延迟、短路故障、内联实参和三元连线等。另两份语料也用原脚本解释器对照。`beside-state` 驱动同级中继、状态切换和重启，`joined-message` 驱动分帧及同帧汇合、消息和定时器到期。在这 82 份独立源码的基础上新增两个整数边界用例。两路各执行 84 份独立源码和 38 份托管源码，共 122 份。

### 原先没有还原出处理器的 11 份独立图

`events.v11` 先尝试原有格式。新候选从已保存的图推导，经打印、解析、绑定和独立建图后核对全部对象。以下 11 份重建文件均与原件逐字节一致。

| 场景 | 图上留下的线索和还原规则 |
|---|---|
| `data-output` | 停止钩子读输出，复合条件按需求值。把读旧输出、条件发布和写寄存器还原到同一次 `update`。 |
| `every-third` | 展开积木留下 `$flow.block`。校验 GUID 和版本，保留字符串局部量，启动时只重置寄存器。 |
| `int32-arithmetic` | 条件右侧的除法有独立检查分支。把它留在 `&&` 右侧，并保留处理器顺序。 |
| `int32-comparison` | 常量故障消去了比较结果。保留左值读取，以 `1 / 0` 表达必然故障，短路时跳过。 |
| `lazy-wire` | 从已连接的 `pin` 追溯运算节点，复用共享结果，重建有符号取余、算术链和输入连线。 |
| `lifecycle-update` | 失败路径保留了更新前的取值，没有留下提交节点。还原局部快照和失败的分组更新，提交目标只能按类型推断。 |
| `linked-pin` | 区分共享输入与局部快照，将布尔输入和整数比较恢复为短路条件。 |
| `short-circuit` | 恢复布尔局部量、三元选择和后续独立求值。后者的值虽未使用，仍可能报错。 |
| `source-operations` | 按捕获次序重建等价的 `operation` 定义，保留未使用实参的求值、受保护的调用和失败时的原子提交。 |
| `static-behavior-values` | 保留展开后的默认值与字符串 `pout`，恢复常量左项、比较和消息处理器。 |
| `update-order` | 通过重建验证末尾的常量提交是否属于前一个更新，保留重复目标及提交顺序。 |

锚定检查还会拒绝对操作体、实参、连线运算、字符串结果或积木标识的改写。原始的作者命名、重载组织和已被消去的语句通常无法唯一确定。

### 折叠后的私有槽编号

全部 84 份（53 份独立场景、27 个变体、2 份附加语料、2 个整数边界用例）只删除侧车摘要行。剩余源码必须直接从 `script` 开始，不含属性、注释、导入、原始记录或占位语句。第一次 `compile --new` 就必须与原件逐字节一致，且每一份都加入内联和注册运行时的解释器对照清单。

[槽位恢复](../adapters/libnmo/lift_slots.inc) 核对 `$flow.cell`、`$flow.capture` 和 `$flow.value` 的编号、引用和序号后缀，再从折叠前的步骤定位到语句。`events.v15` 只[绑定已有的值](../adapters/libnmo/lift_constants.inc)。每个候选都要重新打印、解析、绑定和独立建图，逐条比对原生对象。

| 场景 | 还原出的源码 |
|---|---|
| `for-loops` | 降序循环在循环头引用已绑定的起点 `first_index` 和步长 `stride`。 |
| `source-operations` | 用 `argument` 传入字面量，保持实参求值顺序和失败路径。 |
| `step-patterns` 及改名变体 | 直接写入整数 5 或 11。`flag` 同时用于短路条件的左侧和 `update` 中的 `w = flag`。 |
| `folded-locals` | 直接计算 `true && b` 和 `!b`，分别用在条件和赋值中。 |
| `folded-between`、`folded-guards` | 按顺序保留原有条件和可达写入。整数直接使用 4，或依次使用 1、4、3。 |
| `folded-upper-bound`、`folded-lower-bound` | 直接写入相邻的有符号整数，包含 `INT32_MAX` 和 `INT32_MIN`。 |

折叠会抹去部分临时量。对直接交给分支或赋值的短路结果，[降级阶段](../src/behavior/desugar.c) 在折叠前记录各条路径对局部量的写入、连续赋值中的定义和步骤出口。[原生对象命名](../src/synthesis/bodies.c) 据此确定结果位置，已分配的临时量只计一次。编号只影响保存的名称，不增加运行时存储或计算。`let condition = true && b;` 可以连同引用一起改名，编译器不解析变量名中的数字。

[专项测试](file_protocol_lift.cmake) 检查这 7 份样本的运算符及顺序，并对 84 份独立脚本各建一份改名副本。其中 29 份含有可替换的 `let` 绑定、循环变量、定时器形参或操作形参，其余 55 份原样复验。两套源码分别首次编译并与原件逐字节比较，分别在内联与注册运行时对照原脚本解释器。另用顺序相反、过长或带前导零的 `flow_cell_N` 名称验证其没有特殊含义。

84 份均不依赖 `slot_gaps`。其他图在不能复现编号时仍可回退到 `events.v12`。旧版锚定源码沿用对应版本的断言校验，只有 `events.v14` 断言需要核对旧版导出的局部名字。

## 复跑和验收

使用启用 libnmo、Virtools 行为库和测试的构建目录。先执行全套或只选语料测试。

```sh
ctest --test-dir "$build" -j 5 --output-on-failure
ctest --test-dir "$build" -R '^nmf_file_((engine_corpus|corpus_controls)_(first|second)|registered|structural_corpus|managed_scenarios|managed_messages|message_lift|protocol_lift|targets)$' -V
```

两轮内联各驱动 166 份、每份 96 帧。第一轮共 11,631 次访问和 307 次投递，第二轮共 11,417 次访问和 361 次投递。注册测试取第一种子的 64 帧，逐份要求内联和注册两路各自与解释器一致，并比较两路帧记录。56 个手写场景的源码已包含在 595 份内，其手写输入另跑 668 帧。

7 份修正版和 7 份补入处理器的片段各跑两组 96 帧，并进入注册运行时对照。第一组共 1,110 次访问和 85 次投递，第二组共 1,137 次访问和 99 次投递。注册测试另有 2 份专项行为和 7 个并发消息场景，共 23 份附加对照。结构驱动执行 48 份清单样例、2 份补全片段，另外执行 2 份限定名称的变体。35 条宿主拒绝检查与上述分类有重叠。

运行完语料测试后，按清单复跑[锚定往返](libnmo_roundtrip.py)。`data` 指向构建时使用的 libnmo 数据目录。基图目录需要允许创建托管协议锁。

```sh
python3 tests/libnmo_roundtrip.py --build "$build" --data-dir "$data"
```

脚本从 `engine-corpus` 取 166 份，从 `structural-corpus` 取 50 份执行图和 14 份无事件图，从 `corpus-hosts/controls/first` 取 14 份行为对照图。每份图分别运行普通反编译和 `--lift`，检查源码、锚定回编、结构比较，并比较文件字节。244 份图合计 488 次逐字节一致。这里仍提供基图，不能据此推断所有源码都能脱离原文件独立重建。
