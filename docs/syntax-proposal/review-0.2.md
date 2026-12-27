# NeMoFlow 语法 0.2 交叉评审记录

**评审结论**　[上一轮](review-0.1.md)的 4 项 P1 和 6 项 P2 已在[冻结设计](README.md#decisions)、[路由约定](routes.md)与[20 组对照](examples.md)中逐项处理。再次交叉评审发现的边界已回写。三位评审分别复读所涉章节，均未报告剩余阻断。此结论限于设计。评审后 0.2 已冻结，S0 保持冻结，S1 尚未启动。

## 先看选择分支

对同一个问题，0.1 要先看标签列表，再回头找到对应的出口编号。0.2 可以直接从 `case` 行回答。

| 原件 | 输入 0 | 输入 1 | 均未命中 |
| --- | --- | --- | --- |
| [Menu 的 333](examples.md#switch) | button1Pressed | button2Pressed | 默认口未接线 |
| [Gameplay 的 6115](examples.md#reset) | hideObject | resetType1 | hideObject |

四份当前导出共有 18 处 `case … via`，Menu 的 14 处中首标签为 0 的有 13 处，为 1 的有 1 处。Gameplay 的 4 处各两处。这里只统计已提升为这种写法的段落。没有宣称已完成读者盲测。

评审特别核对了两种反例。标签顺序是 `[9, -2]` 时，第一条非默认出口仍对应 9。标签来自共享参数时，[原值 3](examples.md#pins)不能替代参数 27，故保留逐口接线。未连接的命中出口不回落到默认口。出口表不会增加运行期比较或读取。

## 复核过程

三位 subagent 先独立检查可读性与文法、静态语义、原生图保真，再交换反例。下表记录需要追加修订的内容和最终检查依据。旧十项的逐项映射见[主稿 §10](README.md#decisions)。

| 交叉提出的问题 | 已写入的裁决 | 验收依据 |
| --- | --- | --- |
| 绑定能保真，去绑定却可能失去安全证据 | 按普通规则重新检查。仅结构保留、静态拒绝、缺宿主和实际执行分列 | [Menu 的 secureKey2 与去绑定判据](routes.md#portable) |
| 同一源码在两种顺序下可能接出不同的即时分支 | 分别展开，默认核对完整位置。示例将 39 明确放在 40、31 之间 | [三条原边](routes.md#binding)及[既有即时顺序比较](../../tests/behavior_graphs.py#L417) |
| 旧参数依赖会随专用对象一同消失 | 移除绑定前后按实际身份检查所有者和共享引用。禁止按短名临时补三个 local | [native.pin_form](examples.md#pins) 和[旧作用域解析](../../src/documents/document_scripts.c#L4844) |
| 读取当前保存值能否解释为读到本次结果 | 单独证明动作已结束与成功发布。Identity 即使失败仍可能发 Out | [主稿 §4.3](README.md#L228)与[冻结的失败反例](../NemoFlow-Type-System-and-Static-Semantics.md#L720) |
| 两条边是否表示两次节点执行 | 分开统计边触发、置位、入栈、执行与发布。出栈后的再次激活另计 | [双入口 Selector](../../tests/file_pulse_links.cmake#L2039)和[时序规则](routes.md#effects) |
| 具名生命周期和状态钩子的排序资格 | 允许已有屏障方向的正向跨阶段约束。禁止生命周期内部排序，状态钩子无派发名 | [调度阶段](../../src/behavior/schedule.c#L60)和[正反向检查](../../src/behavior/schedule.c#L126) |
| frame 在路径和事件中的含义 | 路径只按结构查找。事件区分裸词和引号，同名冲突另诊断 | [文法差量](README.md#grammar)和[现行反例](../../tests/corpus/reject-frame-port.nmf) |
| 紧凑 Identity 仅凭整数拼法能否定型 | 固定槽与显式类型先约束，再查真实来源、目的和签名。多解须显式写槽类型 | [旧 int 别名](../../tests/file_pulse_links.cmake#L2079)与[多输出](examples.md#multi) |
| 具名边能否只凭名字匹配 | 名字、图、两端口和两项延迟均核对。数据 link 不消费脉冲记录 | [原图改线](../../tests/file_document_model.cmake#L447)与[整组替换](routes.md#binding) |

## 本轮检查的证据和限制

- **真实文本**　逐段比对 20 组现行摘录和所列行号。仅去掉各段共同缩进，间隔按对照册说明处理。[双栏阅读版](examples.html)保留全部 20 组现行和 0.2 源码，另有 0.1 的选择片段。每段 0.2 写法都是手写设计示意。
- **既有产物**　按[导出基线与摘要](examples.md#sources)对照现行结果。用 `cmp` 重查 Menu、Gameplay、Sound、base 的原件与原有独立首编产物，四对相同。另查 then-fork 与逐边写法、native.tree 与 pin_form、native.tree 与 readable，三对相同。它们只支持对现行语义和反例的判断。
- **留待实现后**　解析和规范打印、选择臂反例诊断、全语料、逐字节首编、同宿主执行、补丁和双路往返均未在 0.2 上运行。须按[主稿验收表](README.md#decisions)分别验证，不能用这次评审替代。
