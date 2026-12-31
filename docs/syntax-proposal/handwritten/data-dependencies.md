# 数据依赖 0.4　看调用点就能找到来源

[总览](README.md) · [脉冲和处理器](control-flow.md) · [显示模式](screen-modes.md) · [选关](level-menu.md) · [教程](tutorial.md)

**图上的箭头只回答“谁启动谁”。** 组件接收什么数据、共享什么存储、结果发往哪里，在组件调用点看具名实参，在定义内看实际槽声明。作者图没有 `link`。本页在[模块 0.2](../modules/README.md#L145)上补足输入与输出绑定，以下均为设计。

```nmf
node syncDisplay: SyncDisplayModule.SyncDisplay(
    installedDriver: screenModes.installedDriver,
    installedMode: screenModes.installedMode,
    dbOptions: &World.dbOptions,
    gameSettings: &World.gameSettings,
    screenModes2: &World.screenModes2,
);

screenModes.ready -> loadDatabase;
loadDatabase -> syncDisplay;
```

上半段沿用[现有调用](../../../../BallanceSource/game/base/scripts.nmf#L371)。后两行保留[两个实际启动点](../../../../BallanceSource/game/base/scripts.nmf#L417)，其中 `ready` 是手写版的完成出口。只看装配就知道安装值来自哪个实例。装配时没有启动扫描、加载数据库或读取参数。

## 1　具名实参只有一套绑定规则

先解析被调用的模块与组件，收集未特化接口，再按下文的等式和实参角色确定具体接口。标签在被调用方查找，右侧在调用方查找。依赖必须显式给出，禁止按同名全局变量补齐。按声明角色检查每个标签，不能由实参形状反选角色。重排装配项不改变接口槽序、资源身份或激活顺序。动作的按值实参仍按书写顺序求值。

| 接口声明 | 例子 | 在哪里发生观察 |
|---|---|---|
| 静态配置 | `limit: 12` | 实例化时求值，不占运行时位置 |
| `object` | `modes: modes`，其中 modes 已绑定到具体对象 | 固定同一资源身份。内容仍可变化，修改另查权限 |
| `pin` | `width: widthAsFloat` | 为组件已有输入提供来源，消费者实际取用时拉取。输入口保有自己的身份 |
| `read` | `installedMode: screenModes.installedMode` | 逐次读同一原位置。没有新增输入口、复制或重绑权 |
| `inout` | `chapter: inout chapter` | 同一位置，保留实际可授予的读取和发布能力。不能自动升级成处理器赋值 |
| `write` | `score: write scoreSink` | 只转交被允许的写入方式。没有读权，也不保证发生写入 |
| `bundle` | `style: style` | 每个成员逐一保留以上角色、别名与效果 |
| `pout` | `result: writes current` | 仅在那个输出实际发布时传递到目的。结果和目的仍是两个位置 |
| `expose … as pin/pout` | `selectedKey: key("Enter")` | 以公开标签绑定到原端口，始终只有一个端口身份 |

### 哪些名字能当标签

组件依赖和公开参数端口共用一份静态接口。沿用 `block` 中已有的真实 `pin`、`pout` 与 `expose` 声明。公开的物理端口直接提供同名标签，无须再声明一个同名形参。声明顺序决定原有槽序。普通局部、输出读别名、私有节点和脉冲端口不能自动成为参数标签。已有内联组件显式声明的 `source`、`sink` 仍按脉冲形参检查，不进入数据绑定。

声明期拒绝普通形参和作者新建的公开别名重名，也拒绝重复暴露同一真实口。原生原型和保存接口的槽标签可跨方向或在同一方向重复。裸标签须在启用的全部公开口与形式名中唯一。否则要求显式方向及该方向唯一的名称或静态编号。

例如[显示阈值](../../../../BallanceSource/game/base/boot/screenModes.nmf#L35)同时有 pin X 和 pout X，继承此物理接口的组件可以分别写 `pin["X"]: ratio`、`pout["X"]: writes shown`。裸 `X` 歧义时连 `X: writes shown` 也拒绝，不能用右侧反选。原生节点内部的 `with` 已经明确方向。同方向有[两个 Variance 输入](../../../library/TT_ParticleSystems_RT.nmf#L38)时，名称加方向仍不足，必须用真实序号或已声明的唯一别名。引用转交、分组路径和显式公开不增加任何默认实参。

```ebnf
component_arg  = public_name, ":", ( actual | position_arg | source_clause | "writes", destinations ) ;
public_name    = formal_name | port_label | lane, "[", static_selector, "]" ;
lane           = "pin" | "pout" | "target" ;
destinations   = destination | "[", destination, ",", destination, { ",", destination }, [ "," ], "]" ;
destination    = place_path | quoted_name | identity_ref | output_path ;
input_source   = data_path | identity_ref ;
source_clause  = "from", input_source ;
publication    = "writes", destinations ;
write_param    = "write", IDENT, ":", type_ref ;
position_arg   = "write", destination | "inout", place_path ;
dependency    += write_param ;
bundle_member  = field_dep | write_param ;
bundle_type    = "bundle", IDENT, "{", bundle_member, ";", { bundle_member, ";" }, "}" ;
bundle_field  += IDENT, ":", position_arg ;
public_place  += "export", write_param, "=", destination, ";" ;
graph_binding  = existing_dependency, "=", expr | write_param, "=", destination ;
nested_graph   = "graph", name, [ "(", graph_binding, { ",", graph_binding }, [ "," ], ")" ],
                 [ graph_args ], graph_body ;
graph_args     = "with", "(", component_arg, { ",", component_arg }, [ "," ], ")" ;
operation_item = "operation", decl_name, ":", operation_ref, function_signature,
                 ( ";" | "with", "{", op_binding, { op_binding }, "}" ) ;
op_binding     = "pin", "[", static_selector, "]", "from", input_source, ";"
               | "pout", "[", static_selector, "]", publication, ";" ;
```

这是[模块语法](../modules/README.md#L335)的增量。`component_arg` 替换具名装配项。`actual` 沿用各角色原实参并允许真实输入的类型化槽值或来源。`formal_name`、`port_label` 共用一次名称解析，重复的物理标签用槽选择器，不能靠右侧猜。`static_selector` 是原静态编号或唯一槽名。`data_path` 是已有参数路径或已命名计算线，`output_path` 只指向合法图输出，保留限定层、槽选择与引号。`identity_ref` 沿用 `&name`、`&Module.name`。路径交叠时只解析一次再核验角色。

**发布与引号。** 具名装配中的 `writes` 仅在冒号后接一个完整目的或至少两个目的的列表时引导发布。`x: writes` 与 `x: writes[0]` 按普通标识符及已有选择器语法处理，缺发布标记的输出实参报错。`writes "Root local"` 查同图带引号的位置，`writes &"Root local"` 则按参数对象身份查找。单段引号作为普通值仍是字符串，来源歧义处使用 `from`。

**来源与角色。** `write` 在角色位置和冒号后的完整位置标记中按上下文识别。写单元是 `store(a[i].f, v)`，`write dst` 只授权，`writes dst` 只声明输出发布。`inout` 和 `write` 的独立位置实参必须显式标记，分组构造同样检查。图绑定和公开转交已在左侧标明角色。图槽和原生节点参数槽的实时来源写 `pin Name: T from data_path;`，`=` 只给初值或固定身份，`object` 角色形参写 `=` 或 `from` 都可以；`= data_path` 是错误。组件具名输入可用 `label: from data_path` 显式消歧。显式运算的绑定只接来源，写 `pin[n] from input_source`。

**与模块文法合并。** 未加 `+=` 的同名产生式替换原式。`existing_dependency` 和 `field_dep` 保持模块 0.2 原范围。`block_param` 经 `dependency` 接纳 `write`。`destination` 与原有实参、分组字段共享路径或引号前缀，先构造一个有来源范围的语法项，再由唯一的形参角色决定它能否用作发布目的。禁止把同一个引号原子在值语境重试为位置。

`action` 的形参按[总览 §3.3](README.md)显式扩充。`call` 对可写位置接收 `position_arg`，不接受 `writes` 前缀。使用范围见[权限表](components.md)。表达式和紧凑原型的参数文法不变。

### 谁拥有槽，谁声明连接

| 位置 | 在何处给出来源或目的 | 名称在哪一侧解析 |
|---|---|---|
| 根脚本、积木、图自己的槽 | `pin Tap: int from Source;`、`target Actor: CKBeObject from receiver;`、`pout Value: int = 0 writes Sink;` | 声明所在图。`from` 在类型后替代初始化，`writes` 在可选初值后 |
| 具名组件 | `node stage: Stage(value: amount, result: writes sink);` | 标签查组件，来源和目的查调用者 |
| 原地子图 | `graph First with (Input: Tap) { pin Input: int; }` | 可选 `graph_args` 紧跟原依赖绑定表之后、图体之前。只绑定公开物理口，右侧查直接父图。原 `graph G(read x: int = y)` 继续传位置 |
| 暴露 | `expose First.pin[0] as pin Public from bus;`、`expose First.pout[0] as pout Result writes sink;` | 在原公开名后、分号前按方向加可选子句，查本层，沿公开链找到同一个实际槽 |
| 原生节点 | `with { pin Value: int from amount; }` | 保留目录槽、`with`、紧凑输入和 `writes`。槽初值写 `= 值`，实时路径写 `from 来源` |
| 独立原生运算 | 完整签名后的 `with { pin[0] from x; pout[0] writes y; }` | 运算声明所在图。`operation_ref` 与 `function_signature` 沿用图项原生操作及输入、结果类型。按真实槽在完整签名上绑定 |

- **输入唯一。** 先归一 `expose`、编号、名称、`with` 和公开实参。每个真实输入最多一个显式提供者。目录或声明的可替换默认仅在无提供者时生效，接实时来源后不保留备用实参。声明的 `from` 是已接来源。实例指定的值与显式来源不能并存，即使相等也拒绝。原生节点 `with` 的显式键值移到实例后，必须删掉内部指定。目标槽的固定绑定不可当作可覆盖默认。保留原合法未接槽、缺省、可空和闲置运算，只有契约要求必接或实际消费要求有效来源时才拒绝未接。`from` 不能接一般表达式，普通派生值先声明 `wire`。
- **按角色验权。** 可读参数、转接输入、真实输出及许可的参数身份按原生输入协议检查类型、表示、来源和许可的派生关系。目标另验对象类、可空性、目标能力，禁止以 `wire` 供给。`target` 不能反作数据源。`read/inout` 要求真实位置、名义视图和逐跳权限交集。`wire` 不提供存储。`inline` 不增加真实端口。按最终消费者追到每一跳，不能把经两层 pin 转接的未授权原生惰性读当作安全存储。
- **组合检查。** 先检查模板，再按真实实例重算来源、身份、效果、环、读写冲突和预算。原生签名兼容不允许位置协变。禁止从子图穿透读取私有槽。锚定保存体的 `anchor` 只能核验原有关系。托管新图和独立图走同一检查，引用基图须另有有效授权。

### 没有组件调用点的两个例子

[共享输入链](../../../tests/file_data_links.cmake#L135)的最小片段保留第一跳。重绑 Tap 后 First.Input 必须随之改变，不能把两者都折叠成 Source。

```nmf
script SharedPins {
    pin Source: int = 7;
    pin Tap: int from Source;
    pin FromChild: int from First.pin[1];
    graph First with (Input: Tap) {
        pin Input: int;
        pin Alias: int from Input;
    }
}
```

[独立惰性运算与存储反馈](../../../tests/file_data_links.cmake#L177)可直接创建。先解析同图声明，允许前向引用。左边是参数的实际身份，结果没有新增激活点。

```nmf
import operations as O;

script StoredFeedback {
    local Total: int = 0;
    local Increment: int = 1;
    pout Snapshot: int = 0;

    graph Relay with (Value: Snapshot) {
        pin Value: int;
        pin Forward: int from Value;
    }
    expose Relay.pin["Forward"] as pin Feed;

    operation accumulate: O.Addition(int, int) -> int with {
        pin[0] from Total;
        pin[1] from Increment;
        pout[0] writes Total;
    }
    operation publishSnapshot: O.Addition(int, int) -> int with {
        pin[0] from Feed;
        pin[1] from Increment;
        pout[0] writes Snapshot;
    }
}
```

声明与装配均不计算。对运算输出的一次实际拉取触发一次原生求值和相应发布。读取 Total 或 Snapshot 只读已存值。读取依赖从运算输出追到输入，遇真实存储停止。发布依赖从输出沿直接目的追踪。两张图分别拒绝环，不能把一次写回当作递归拉取。把 `Total` 换成 `accumulate.pout[0]` 自读、两个输出互相发布都须拒绝。保留[零、一、二输入与交换查找](../../../tests/corpus/accept-operation-items.nmf#L19)的原始槽序，`None` 侧没有可绑定槽。不得用 `Op` 节点替代惰性运算。未绑定闲置操作保留原签名和分号。

[托管原例](../../../tests/file_regions.cmake#L1829)可在 bridge 内写 `target Actor: CKBeObject from Receiver;` 和 `graph Inner with (Child: Receiver) { target Child: CKBeObject; }`。`pin Sum: int from Add.pout[0];` 配合 `operation Add: O.Addition(int, int) -> int with { pin[0] = Value; pin[1] = Value; }`。原运算别名、两个直接输入和图级目标都要在移走导入文件后的补丁回放中仍能解析。

### 一个输出怎样跨层发布

每个真实输出在每个声明边界至多一份有序目的列表，缺省为空。按真实声明、逐层向外的暴露、相应实例装配依次追加。一次向外跨越先纳入该实例的绑定，再纳入包围它的公开声明。每层在自己的作用域内解析，不能对同一层同一端口同时用两种语法提供列表。可省略 `writes` 仅表示本层没有追加。对[两层公开的原例](../../../tests/file_data_links.cmake#L442)，内部复制后还要向外复制。

```nmf
script Delivery {
    local Sink: int = 0;
    graph Stage {
        graph Leaf {
            pout Result: int = 21 writes Internal;
            local Internal: int = 0;
        }
        expose Leaf.pout[0] as pout StageResult;
    }
    expose Stage.pout[0] as pout PublicResult writes Sink;
}
```

三个输出名只指一个端口，直接目的恰为 `[Internal, Sink]`。如业务需要外部目的排在内部之前，沿每一层传入 `write` 形参，在定义处一次性写出真实顺序。该角色同时可作依赖形参、图绑定、分组成员与同权限转交。此处只使用一个受检目的的发布能力。禁止取值或升为 `inout`，不能凭 `write` 取得重绑和行为赋值许可。具名实参为 `write destination`，多级转交求权限交集。未授权位置、被行为专写的输出和 `read` 位置不能传入。

`export write` 只能收窄或等权转交本图有权公开的合法目的或直接子实例已授予的发布目的，不能穿透私有图。`write` 分组字段使用具体类型，角色不可升为 `read` 或 `inout`，上游 `inout` 可按发布能力收窄。外部提供者不因此获得内部可见性。

```nmf
block EmitResult(write external: int) {
    local Internal: int = 0;
    pout Result: int = 21 writes [external, Internal];
}
script ReversedDelivery {
    local Sink: int = 0;
    node result: EmitResult(external: write Sink);
}
```

另一个独立的装配例中，Stage 的 Result 是允许外部发布的图输出。分组只转交发布权。另测在 Forward 内声明 `in inspect;` 和 `on inspect { let x = targets.score; }`。该正文语法合法，应在 `targets.score` 处报缺少读取权。把该成员传给 `inout` 则应在实参处报权限不足。

```nmf
bundle Targets { write score: int; }

block Forward(bundle targets: Targets) {
    pout result: int = 0 writes targets.score;
}

script Publishing {
    graph Stage { pout Result: int = 0; }
    bundle awards: Targets = { score: write Stage.pout[0] };
    node forward: Forward(targets: awards);
}
```

- `writes` 目的可为获准的 local、图输出或[参数对象身份](../../../tests/file_document_model.cmake#L2274)。对 `&Params.friction` 解析声明、Parameter 类与实际载荷、所有者、装配、存活及发布许可。普通发布要求同型且允许复制，禁止向原生节点的输出、输入、普通对象或只读视图发布。既有原生派生类型关系只有原复制协议明确准入且证明表示安全时才保留。不得把对象可见性当成写权限。`as` 只给读名，`expose` 只给同一端口另一条路径。
- 归一后拒绝相同输出到同一直接目的的重复边，包括本地名和 `&` 指向同一参数的情况。不同输出写同一位置合法性另查可相遇性。发布沿[有序深度优先路径](../../../../libnmo/src/engine/kernel/object/param.c#L582)逐次执行。`A→B→D` 与 `A→C→D` 使 D 收到两次，禁止按闭包集合去重。按此协议复制 B 失败跳过其子树，仍尝试 C。记录同值、回调、重入、旧值、失败及成功前缀。处理器 `update` 的提交规则不因此改变。
- 无法按默认拼接还原的交错顺序，先用只发布形参显式传到共同作用域。仍需保存的物理位置、身份及布局由精确组件记录。不得为排版改变可观察的发布顺序。

### 泛型证据与槽检查分阶段

沿用[静态泛型](../../static-generics.md#L223)及[模块推导](../modules/README.md#L219)。所有拼法先归一到语义角色，不能因移到实参表就把连接改成按值传参。

| 证据 | 推导规则 |
|---|---|
| 显式类型实参、静态形参、显式带类型的槽覆盖 | 沿用原等式和延后字面量定型。`Sink with { pin value: int = 3; }` 固定 T 为 int |
| `read`、`inout` 的已定型位置 | 只取规范声明类型，不读取。前向供给者先用自己的证据求解 |
| `pin` 的来源或无类型值、目标、`pout` 发布、`write` 位置、对象及暴露别名 | 不提供等式。禁止由下游类型反向选择供给者、运算签名或条件槽 |

故只含 `pin value: T` 的 `Sink<T>` 无论写 `Sink(value: amount)` 还是 `Sink(value: 3)` 都缺证据。写 `Sink<int>(value: amount)` 可通过。只含泛型输出的 `Source(result: writes n)` 也要显式定型。绑定阶段先收齐独立等式，再特化并确定条件口、标签、序号和默认，最后检查实际连线。条件未成立的口、无根类型环、未消歧的物理标签或多处矛盾证据在对应使用点报错。重排具名实参、先写消费者和换用槽编号不改变结果。精化与联合仍受类型系统原生槽边界限制。

### 一个独立的小例子

```nmf
export block Increment {
    in step;
    out done;
    pin amount: int;
    pout result: int;

    node plusOne: Op(amount + 1) writes result;
    step -> plusOne;
    plusOne -> done;
}
```

```nmf
wire currentAmount: int = (base % 1024) + (offset % 1024);
node increment: Math.Increment(
    amount: currentAmount,
    result: writes current,
);
request -> increment.step;
```

假设 base、offset 是合法的 int 存储，两个余数各在 −1023 到 1023 之间，和不会溢出。current 是可发布的本图 int 位置，Math 是直接导入的模块。输入引脚拉取派生值，plusOne 发布到 result，再按现有协议传播至 current。把 `amount` 改成 `read` 形参后传这条计算线会报错。把 `result: writes current` 写成 `result: current` 也报错。`done` 只说明原生出口被观察到，单凭出口不能证明复制成功。

## 2　每一次读取都要说得清

```nmf
wire accepted: bool = enabled && (count > 0);
wire choice: int = accepted ? candidate : fallback;
```

- **装配零次。** 声明和绑定不取值。普通线按[现有惰性表达式](../../NemoFlow-Type-System-and-Static-Semantics.md#L813)处理，每次消费者请求都重新从当前来源求值。普通 int、bool 的一元、二元和比较遵循原有次序、范围和失败规则。没有“每帧一次”或“同名只读一次”的默认缓存。
- **选择只取一臂。** 上例每次需要 choice 才读 accepted 一次。enabled 为假时不读 count，只取 fallback。为真时读 count 一次，再只取命中的一臂。`||` 左真跳过右侧。未选表达式仍做静态检查。普通 `wire` 两臂都要静态证明算术安全，不能凭初值或短路删去除零、溢出检查。准入后的读取失败只在实际需求点发生，不执行后续操作数，不产生伪造的新值。已完成的效果不回滚。
- **局部值一次捕获。** `let current = list.activeRow;` 每次执行到声明才取一次，后续两次使用 current 不回读 activeRow。循环两次到达声明就捕获两次。若捕获失败，绑定不成立。引用快照不冻结内容。`let` 只接受合法的值读取，不能借此把受限的原生运算线暴露给处理器。
- **原生运算线单独核验。** [原生参数运算](../../NemoFlow-Type-System-and-Static-Semantics.md#L813)按实际签名、目标目录、读取次数、输出表示和发布协议绑定。float 转换和对象取名不因写成 `wire` 就自动获得普通纯表达式的保证。保留每次拉取、重入、缺值、错误状态和原生旧值行为。若高级调用要求新值却无法证明，拒绝提升。
- **不能凭文本做公共子表达式消除。** 共享同一声明也不能证明两次请求只执行一次。两个独立声明还可能持有不同的原生输出、存储、回调和记录身份。只有对全部可达路径证明实际观察、失败前缀与预算不变，才允许优化。严格比较读取次数或持久身份时，少一次读或少一个实体直接不通过。

**最小读取反例。** 让两个消费者先后请求 choice。第一次 enabled 为假，第二次为真且 count 为 1。排除其他读者时，enabled 共读 2 次，count、fallback、candidate 各 1 次。交换两个请求之间的输入后必须重新计算。若改在第一次请求时捕获一个合法的行为值供两次使用，第二次不再采样，不能替代上面的程序。对普通 `wire`，两个全域可变 int 相加或 `enabled && (total / divisor > 0)` 中 divisor 可能为零都应在构建时拒绝，`false && (8 / 0 == 4)` 同样拒绝。[正反例](../../../tests/file_data_links.cmake#L736)还包括 MIN / −1、不可达臂及多跳未绑定输入。动态零除改在有算术故障契约的处理器表达式里验，左假不取右侧，左真且除数为零时保留读取与故障前缀。

## 3　Gameplay 中两次取球名

[旧图 physicalizeNewBall](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L800) 从父图显式接收两处位置。下面空行隔开的摘录依次是原声明、两个节点输入和两条边。

```nmf
wire testOutput: str = O."Get Name"(activeBall);
wire keyValueOutput: str = O."Get Name"(activeBall);

pin Test: string from testOutput;

add pin "Key Value": string from keyValueOutput;

flow getKeyRowPhysicalizeGameBallArray.Found -> switchOnParameterBallPaper;
flow getMeshname -> getKeyRowPhysicalizeGameBallArray;
```

按职责命名后，直接父图在原来的实例位置传入两个只读来源。`Ball` 指从这个已有子图提取的项目模块。

```nmf
node physicalizeNewBall: Ball.PhysicalizeNewBall(
    activeBall: activeBall,
    materials: physicalizeGameBallArray,
);
```

以下是子图中与取名相关的片段。组件形参为 `read activeBall: CK3dEntity` 和 `read materials: CKDataArray`。保留原图的其他参数及端口。`O` 是该模块直接导入的运算目录。两个原生节点只改名，公开接口由原有槽定义，原有类型、标签、输出发布和顺序见下表。

```nmf
wire nameForShape: str = O."Get Name"(activeBall);
wire nameForLookup: str = O."Get Name"(activeBall);

lookupMaterial.Found -> chooseShape;
getMeshname -> lookupMaterial;
```

| 使用点 | 原来的输入 | 新的槽绑定 |
|---|---|---|
| [chooseShape](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L863) | `testOutput` | `pin Test: string from nameForShape;`。按原顺序比较 Ball_Paper、Ball_Stone、Ball_Wood |
| [lookupMaterial](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L894) | `physicalizeGameBallArray`、`keyValueOutput` | `target Target: CKDataArray from materials;` 与 `add pin "Key Value": string from nameForLookup;`。保留六项物理参数发布 |
| [getMeshname](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L889) | `meshOutput` | 仍由原 Op 取网格名并发布。不能代替上面任一球名 |

声明先后与读取先后相反。先执行[查表](../../../../libnmo/src/bb/virtools/logics/array.c#L229)，通过目标和键列检查后，符合条件的[字符串输入](../../../../libnmo/src/engine/kernel/graph/array_ports.c#L145)才[请求一次数据](../../../../libnmo/src/engine/kernel/graph/block_util.h#L107)。命中后先按原列和目的序写行，再由 Found 请求选择节点。[选择节点](../../../../libnmo/src/bb/virtools/logics/streaming.c#L56)执行时才请求测试值一次。两个输出即使恰好相同，也没有共同采样的承诺。`str` 与 string 按登记的原生槽 GUID 和编码核对，不按文本相似推断。

| 单次入口，无已有锁存、额外调用或重入 | 查表处取名 | 选择处取名 | 需观察 |
|---|---:|---:|---|
| 无目标或没有键列 | 0 | 0 | 原生 owner 或参数错误，不能提前读球 |
| 有匹配的字符串键类型，未命中 | 1 | 0 | 保留未命中出口。没有本路径发出的选择请求 |
| 命中且选择节点正常激活一次 | 1 | 1 | 两次分别读实际的 activeBall 位置及当时名称 |
| 命中后、分支执行前，宿主合法重绑球或修改名称 | 1 | 1 | 允许先按旧名发布物理参数，再按新名选择分支 |

[Get Name](../../../../libnmo/src/engine/services/operations/operations.c#L193)在名称指针为空时尝试写空串。空串、没有执行、读取失败和写字符串失败各自核对。键类型不匹配时还可能不拉取输入而按零值键查找。已有锁存、外部再激活、节点拒绝或重入时以实际访问逐次计数，不能把表内数字当成每帧保证。错误改写 `let name = …` 再供两次使用会移动读点，合并两条 `wire` 为一条即使仍拉取两次也可能破坏输出身份。

### 物理参数由谁接收

[Gameplay 的保存源码](../../../../BallanceSource/src/3D%20Entities/Gameplay/scripts.nmf#L225)写 `add pout Friction: float writes &Params.friction;` 等六项。[维护源码](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L894)对应同图位置。这里有两个不同的装配边界。

**按实际物理图迁移。** [原有六个 local](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L809) 仍由同一个子图拥有。在上文 `Ball.PhysicalizeNewBall` 的两个 `read` 参数内取球和材料表。两条取名线留在[原位置](../../../../BallanceSource/game/3D%20Entities/Gameplay/scripts.nmf#L817)，查表节点仍在后面的实际声明位置。中间的 Physicalize、Get Current、Show 等节点保留。本段替换原查表节点，沿用上表中同一 `lookupMaterial`。

```nmf
node lookupMaterial: "Get Key Row" with {
    target Target: CKDataArray from materials;
    add pin "Key Value": string from nameForLookup;
    add pout Ballname: string = "";
    add pout Friction: float writes friction;
    add pout Elasticity: float writes elasticity;
    add pout Mass: float writes mass;
    add pout CollGroup: string = "" writes collGroup;
    add pout "Linear Damp": float writes linearDamp;
    add pout "Rot Damp": float writes rotDamp;
    add pout Force: float;
}
```

不能把前面的 `wire` 当 `read` 传入，或为抽取同图积木把它移动到查表节点旁。物理图使用本地发布目的，保存映射另核对是否为相应参数对象。没有增加端口、图、初始化或第二份物理参数。

**从零装配相同类型的目的。** [根脚本](../modules/README.md#L162)可直接导入已装配的 `Params`。下面只演示三项位置转交，假设一个新组件已在接口中声明 `write friction: float` 等目的，组件内使用与上文一致的 `writes friction`。若另一个组件已有同名公开物理输出，它接收的是输出列表。两个示例相互独立。

```nmf
inline fill: Physics.PublishCoefficients(
    friction: write &Params.friction, elasticity: write &Params.elasticity,
    mass: write &Params.mass,
);
```

```nmf
node result: Physics.Coefficients(
    friction: writes &Params.friction,
    elasticity: writes &Params.elasticity,
    mass: writes &Params.mass,
);
```

两个项目组件的计算和启动路径由其各自定义提供。`Physics` 由根直接导入。后一接口须有自己的物理图及端口，不能为了套用该拼法给原件增加子图。嵌套图或具名积木禁止自由引用 `&Params`。从根跨层传给组件时，逐层显式传递 `write`，实际有读需求的消费者另传可读位置。直接发布、形参转交和已存在的真正暴露口分别核对授权及实际目的身份。把 friction 和 mass 指向同一位置须合并效果重新检查，不能凭同为 float 通过工程的资源对应验收。

## 4　从可读源码到无损重建

1. **静态对照。** 核对[显示模式](screen-modes.md)的三张表和两个安装值、[菜单](level-menu.md)的共享行与两个按键、上面的球名来源。交换同形资源、给只读形参传发布目的、把 `wire` 当 `inout`、对已暴露口再分配引脚、让同一真实输入获得两条来源都要被拒绝或使迁移核验失败。错误指出实际角色、原声明、绑定点和别名路径。
2. **执行对照。** 给原件、参考模型和每个目标同样的输入、宿主响应、时钟和初态。逐次核对激活、来源与消费者、捕获和短路、算术与回调、每个发布目的和失败前缀。按键释放、查表后改名、宽高阈值、同值再发布、零除和教程同帧重入均单独覆盖。效果摘要相同不足以证明次数和顺序相同。
3. **精确关系。** 对无法从源码唯一推出的事实，在[编译器管理的精确层](control-flow.md)保存实际输入来源、共享参数及其 owner、独立运算及输出、默认数据、发布列表和次序、暴露链、物理 ID、类与原型版本。脉冲边另存真实端点、交错位置、平行身份、两项延迟、反馈和布局。用同一份实例映射核对二者。重绑或编辑使受影响的记录重新验证，禁止沿用旧记录改变新程序的含义。
4. **独立验收。** 移开原件和外部侧车，分别重建纯源码与含显式编译器组件的自包含包。先比首次输出的字节，再重载、回放、编辑、应用补丁并核对对象身份与完整轨迹。能运行且结果相同不推出字节一致。只有包能还原的场景单列，不能计入纯源码通过数。缺失依赖或无法独立核验时报告具体组件，不准自动丢掉数据边或生成占位语句。

这些是验收条件。没有在现有编译器中加入新语法。
