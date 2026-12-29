# NeMoFlow 同步核心 S4、S5 与原生调度

本目录定义类型系统 0.5 的 FV-01 证明域和重检入口。源语义采用语法 0.2 的具名 `on Run as run` 处理器。目标为 libnmo 注册积木的同步指令，版本由 [Kernel.lean](Kernel.lean) 的指令集、[解码约束](../tests/kernel_decode.py)和下述合同共同固定。

## 重检

使用 Lean 4.19.0 标准库和 Python 3.9 以上版本。从仓库根运行以下命令。测试在空临时目录重编所有模块，不使用仓库中的预编译证明。

```sh
python3 -B tests/test_kernel.py --lean /path/to/lean
```

在已配置 libnmo 的构建目录设置 `-DNMF_LEAN=/path/to/lean` 并构建测试后，用以下命令同时重检证明和实际制品。未配置 Lean 的构建不提供这两项证据。没有 libnmo 时只能运行第一项。

```sh
ctest --test-dir "$BUILD" -R '^nmf_(kernel_proofs|file_kernel_conformance)$' --output-on-failure
```

## 原生调度与按键监听器

[Schedule.lean](Schedule.lean) 以栈首表示下一个执行者。图入口使用加载器排好的子节点序。运行中激活按优先级插入，同级新激活者在前，在栈节点合并，出栈后可再次激活。输入脉冲锁存为位。延迟边只入队一次，图的一次执行结束时倒计时，到期后留待下次执行。首次排队优先使用非零的剩余延迟。

[KeyEvent.lean](KeyEvent.lean) 按 `controllers.c` 的 `bb_key_event` 顺序建模。Off 优先，保留尚未消费的 On 和私有状态。On 在采样前清除旧状态。对任意按键列表，`HostKeyPoll` 证明该过程等价于 [Listener.lean](Listener.lean) 的 `poll`。对单键绑定，`VMKeyPoll` 在空闲快路径没有待消费输入的前提下检查 `vm_exec.c` 的对应规则。状态按真假解释，真实轨迹还核对具体的 0 或 1。

[Frames.lean](Frames.lean) 对应 `schedule.c` 的父、子两层调度。每层用槽 0 代表关注的节点，其他工作可以插入。子图出栈并执行按键节点后，保留活动标志只使它在下次图入口参与排栈。图内再激活必须先收到输入。教程的 Pressed 直接锁存 Off。镜头的 Pressed 置图输出，子图返回时父图的 `eng_find_next` 锁存回送输入并调度同一子图。重入时 `eng_check_ios_activation` 在排栈前将该输入送往 Off。

- `ReturnQueued` 和 `FrameDrained` 保证回送工作仍在栈中时不能结束该帧。`Prefix` 对任意有限执行前缀排除首监听器发出 Released，包括尚未排空的前缀。
- `NestedUnreachable` 从所属图的实际端口、子节点和连线计算反馈，允许任意优先级、任意初始私有键态及每次调用不同的采样。旧的 `RetailUnreachable` 使用固定路径与帧内稳定采样，保留为独立回归。新定理不依赖它。
- [Witness.lean](Witness.lean) 对同一份观察同时执行完整子图与双栈投影。每个保留的转移都携带合法性证明。只有模型预测的回送位、重入及帧边界与记录一致时才接受。

[VM.lean](VM.lean) 将按槽号扫描的位图、动态栈插入、尾跳、单键轮询和延迟到期对应到普通调度。位图按逻辑位建模。`VMVisit` 和 `VMBatch` 覆盖完整子图及镜头父子图的单次调用。[VMRun.lean](VMRun.lean) 将两层调度的任意有限 VM 前缀映射到普通执行，保留信号和两层栈。反方向的 `ExpandRun` 为同一观察构造 VM 步骤。`Resume` 要求回退时从相同状态继续。`VM.Unreachable` 将每份图的反馈证书应用于 VM 前缀。

具备本地工程和测试构建时，运行以下命令重建八份图的具体证明并核对执行顺序。

```sh
python3 -B tests/document_schedule.py --lean /path/to/lean \
  --cli "$BUILD/cli/nemoflow" --library library --data-dir "$NMO_DATA" \
  --dispatch "$BUILD/tests/test_nmf_document_dispatch" --root "$BALLANCE"
```

[轨迹检查](../tests/document_schedule.py) 使用原始工程回放输入计算键态。[引擎探针](../tests/document_original.c) 在 EXECUTE 回调中读取两侧的实际键码、键态、私有字、活动位和四个 IO 位。此时节点已返回，输出仍未清除。[Replay.lean](Replay.lean) 计算全部按键节点和同图调度。[NestedReplay.lean](NestedReplay.lean) 将镜头父图和左右两个子图一起运行，子图入口来自父图锁存位，子图的输出和后续活动由子图执行决定。`ReplaySound` 证明固定点折叠后逐次展开仍然成立。

每组输入分别用三种 VM 配置与显式关闭 VM 的引擎逐帧比较。三组都启用 `NMO_ENGINE_EXEC_VERIFY_VM` 核对规范状态字节。

- 启用 `NMO_ENGINE_EXEC_TRACE_VM` 和只读控制回调时，保留逐节点事件和脉冲，比较完整事件顺序。需要观察参数逐次写入、复制或开启性能分析时仍走普通执行。
- 只订阅 `NMO_ENGINE_EVENT_VM_DISPATCH` 时保留尾跳和休眠。`VM.aligned` 逐次核对图入口、出栈节点、按键指令及实际按下和释放来源。所查小图的整图休眠只接受无输入、无输出、活动且键态未变化的轮询或空访问。关注图内出现回退会使检查失败。
- 关闭跟踪时再对照实际派发模式的累计图调用、内联、尾跳和回退计数。工程其他图可以正常回退。

可信边界包括文件解码、端口和父子归属提取、C 事件观测与其到模型的映射。其他积木的返回位和已发出的端口来自实际事件。模型要求私有状态没有外部改写，节点仅由调度器和输入激活，图结构保持不变。模型覆盖正常执行和复位，不覆盖异常中止后从半途继续的行为。调度证明以逻辑槽位、有效绑定和正确失效的休眠缓存为前提。C 的位运算、代码生成、缓存失效机制和其他积木的宿主实现由差分测试覆盖，未经过端到端形式化验证。

## 同步核心模型与结论

- [Source.lean](Source.lean) 中每次调用使用两个 `int32` 寄存器 `x,y` 和一个 `bool` 寄存器 `flag`。输入覆盖这些类型的全部取值。程序是有限的顺序与分支树。整数计算将 `x op y` 写回 `x`，支持五种受检算术。除法向零截断，余数随被除数，最小整数与负一的除法和余数均故障。布尔值可取反并控制分支。另有 `emit Done`、读取并消费单行结果、每路径一次尾作用域 `let saved = x`、读取该快照至 `y`，以及交换和带除法的双目的 `update`。目的类型由构造子固定。入口无快照，`scope` 检查绑定和遮蔽。
- [Effects.lean](Effects.lean) 的步标签是有序事件列表，前缀可止于标签内部。合法配置能前进一步或处于正常或受检故障终点。每步降低秩。完成轨迹对应实际小步路径。失败位置由前缀长度标识，能定位触发该次故障或已消费 `Err` 的原语、操作数、先前效果和后继。失败上界为空排除这两类事件。
- [Kernel.lean](Kernel.lean) 将成功边、真假边和统一故障出口解释为无环目标。读取、运算、暂存和提交分别执行。`validate` 要求两臂均符合布局。`SmallStepSimulation` 对任意临时槽初值保证有相同轨迹、内存及故障结果的源执行。同步内部无等待，批次边界由宿主驱动。
- [Generic.lean](Generic.lean) 与 [Inference.lean](Inference.lean) 从已解析的名义类型出发。联合收集的等式成立当且仅当代入后类型相等。两组解在有证据的参数上必然一致。满足约束的替换保持类型和积木接口的槽位限制。具体重载先按类型和结果期望唯一选择，再检查区间义务。加强证明不会改选已接受的绑定。
- [Values.lean](Values.lean) 与 [Lowering.lean](Lowering.lean) 分别解释带标记的源值和扁平私有槽。实参从左到右按值绑定，忽略结果仍保留求值和故障。对满足约束的替换、相关的局部环境及通过布局校验的目标，`CheckedSpecialization` 保证返回值表示对应、公共轨迹和故障一致。表达式归纳处理二构造子。对任意长的构造子表，[Variants.lean](Variants.lean) 单独证明有符号序号分派、跳过未选载荷和选中分支的模拟，前提是序号对应声明次序且选中分支类型正确。
- [Range.lean](Range.lean) 区分不可达环境与无正常结果，证明窄化、合流和依据正常结果上界引入名义精化的可靠性。引入精化不插入运行时检查。[ValueEffects.lean](ValueEffects.lean) 约束每个轨迹前缀和故障，接回 S4 的写回及后续动作。
- [Folded.lean](Folded.lean) 解释重载后的标量指令。每个候选的 `Implements` 等式对任意寄存器和私有槽初值量化。通过后，`RegisteredSimulation` 将取值、分支、暂存、最终写入 `x` 和 `emit Done` 与源执行联系起来。
- [Check.lean](Check.lean) 固定边界反例并打印定理依赖。重检器只接受 `propext` 和 `Quot.sound`，警告视为失败。候选图和观察的具体等式通过 Lean 内核规约检查。

## 同步核心可信边界

1. 信任 Lean 内核、标准库的整数定义、上述公理和对源语言及目标原语的数学解释。证明以类型确定、作用域合法的程序为起点。信任 NMF 文本与模型项的对应关系、声明身份、构造子穷尽性和提供给精化引入的区间上界。模型包含规范化的整数截断表达式和具体候选的单个值边界。证明未覆盖 C 前端、求解器的全部搜索路径、完整的区间计算或优化器实现。
2. 宿主固定为一个活动实例，先 `Start` 后单次 `Run`，无并发写入、待派发兄弟、重入或中途替换。标量复制成功。可选 `Energy.Points` 的第零行在访问期间保持稳定，缺行返回 `Err(NotFound)`。缺对象、宿主拒绝复制、任意插件和外部回调不在本合同内。
3. 注册文件保存端口和原型引用。执行体由同次注册的库提供。[探针](../tests/kernel_probe.c) 独立重载文件并按实际 GUID 读取运行时折叠指令。信任 libnmo 文件解码、目录和绑定查询、测试探针及 Python 对端口、版本、初值、延迟、边序、存储、失败出口及临时槽定义和使用的核验。解码器限于 256 步、展开后 1024 节点。超限拒绝，不据此判定其他程序错误。
4. [符合性用例](../tests/test_kernel.py) 从同一输入分别生成 NMF 和 Lean 源项，读取真实候选构造独立目标项。解释器和注册引擎各自与对应模型比较。内联图按帧比较输出、寄存器及故障。[S5 用例](../tests/kernel_values.py) 对实际私有捕获的序号、类型、值及其相对公共事件的位置另行核对，再投影到公共轨迹。多构造子用例使用可达分支化简后的源项。信任实际事件观察器和事件到模型的投影。检查覆盖指定访问，无法推出任意宿主执行均符合模型。
5. `flow`、主动 `wire`、原生节点、参数发布和调用参数顺序另由真实引擎及效果变异回归验证。内联图、CK2、定时器、循环、状态机、管理器、对象编辑和宿主调度没有纳入本同步定理。
