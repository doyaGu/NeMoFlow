# 0.2 引用的基线文法

[冻结设计 §6](README.md#grammar)采用文法差量。此页保留迁移前的产生式、词表及相关修订，便于在独立检出中复查。先用 §6 替换同名规则并删除已取消的形式，再应用正文的上下文限制和[路由约定](routes.md)。旧 `flow (…)`、`on name(…)` 和 `via` 等只用于识别基线输入。

摘录自冻结时的 `language-revisions.md` §3.13.2、§3.13.4 和 §3.13.15，保留原节号及 EBNF。原文的其他章节号只标明来源。实现参照为 NeMoFlow `77eae265f98268380101d9d95da3037ccd022ed9` 下的[解析器](../../src/language/parser.c)、[图展开](../../src/language/elaborate.c)和[文档绑定](../../src/documents/document_scripts.c)。

<a id="grammar"></a>

## 3.13.2 文法

2A 的选择器位置契约见 §3.30.7；下表之外的能力不因解析成功而开放。同一声明的多组 `@[...]` 按书写顺序合并，键在整条声明上唯一；canonical print 输出一组。打印时保留字段顺序和各字段的注释。属性的适用范围由声明种类决定。

即使花括号为空，也按以下上下文选择产生式。缺少必需的锚点或使用非法属性时直接报错。

- `script` 的保存断言须同时有 `file_id` 和 `base_sha256`，正文使用 `raw_body`，宿主为 `none` 或 `object(file_id: N)`。普通脚本使用 `graph_body` 或积木实例语法。
- `object` 和 `document` 无属性时使用 `object_body`。有属性时，前者要求 `file_id` 和 `base_sha256` 并读取记录，后者要求 `base_sha256` 并读取 `raw object` 序列。
- `overlay` 选择器的裸路径头为 `object`、`document` 或 `manager` 时使用 `object_edit`。带引号的路径头保留引号，按普通表达式处理。

```ebnf
program      := { top_item } ;
top_item     := attrs ( import_decl | script_decl | overlay_decl
                      | const_decl | extern_decl | block_decl | type_decl
                      | operation_decl | operation_definition | class_decl | object_decl | document_decl ) ;
attrs        := { "@[" attr_field { "," attr_field } [ "," ] "]" } ;
attr_field   := WORD ":" ( attr_value | type_ref ) ;  (* 值的种类由属性键决定 *)
attr_value   := literal | "-" ( INT | FLOAT | TIME | ANGLE ) | "[" [ attr_value { "," attr_value } [ "," ] ] "]" ;
field        := key ":" expr ;
key          := WORD | STRING ;                   (* WORD：任何形如标识符的词，保留字也可 *)
arguments    := "(" [ argument { "," argument } [ "," ] ] ")" ;
argument     := [ key ":" ] expr ;
block_args   := "(" field { "," field } [ "," ] ")" ;  (* 调用积木只接受具名实参 *)

import_decl  := "import" ( STRING | IDENT ) "as" IDENT ";" ;   (* 字符串是文件的路径，名字是库的名字（§3.10.14） *)
param        := IDENT ":" type_atom [ "=" expr ] ;
script_decl  := "script" decl_name "on" owner
                ( graph_body | "=" type_name [ block_args ] ";" | raw_body ) ;
owner        := "none" | IDENT | "object" "(" "file_id" ":" UINT32_NONZERO ")" ;
                                                           (* IDENT 引用新文档的对象符号 *)
raw_body     := "{" { saved_ref | saved_item } "}" ;  (* 仅锚定脚本根 *)
saved_body   := "{" { saved_item } "}" ;
saved_ref    := "ref" decl_name ":" "parameter" [ "<" type_atom ">" ] "="
                "parameter" "(" "file_id" ":" INT ")" ";" ;
saved_pins   := "with" "{" saved_pin { saved_pin } "}" ;
saved_pin    := attrs "pin" ( decl_name | "[" INT "]" ) "=" expr ";" ;
                  (* 每个 saved_pin 的属性合并后恰有一项 file_id，指向原 Local *)
saved_item   := "raw" ( "self" | raw_kind decl_name ) "=" record ";"
              | attrs ( slot_decl | "graph" decl_name saved_body
                      | "node" decl_name ":" type_name ( ";" | saved_pins )
                      | operation_item | link_decl | expose_decl | wire_decl
                      | handler_decl | lifecycle_decl | order_decl | reg_decl
                      | fsm_decl | timer_decl | pulse_decl | "graph" decl_name graph_body ) ;
                  (* 普通锚定子图使用 saved_body。只有带 region_lift 的脚本直接子图使用 graph_body。 *)
                  (* 锚点属性及 lift 格式决定哪些条目可用，见 §3.30.8 *)
raw_kind     := "behavior" | "io" | "parameter" | "operation" | "link" ;
class_decl   := "extern" "class" IDENT [ ":" type_ref ] "{" [ class_field { sep class_field } [ sep ] ] "}" ;
class_field  := WORD ":" type_ref ;
object_decl  := "object" decl_name ":" type_ref object_body
              | "object" decl_name ":" type_ref record ;    (* 有 file_id 和 base_sha256 的保存断言 *)
document_decl := "document" object_body
               | "document" "{" { "raw" "object" IDENT "=" record ";" } "}" ; (* 有 base_sha256 *)
object_body  := "{" [ body_field { sep body_field } [ sep ] ] "}" ;
body_field   := WORD ":" object_value [ "deg" ] ;         (* deg 只跟在 fov 的数字后，见 §10.8 *)
sep          := ";" | "," ;
number       := [ "-" ] ( INT | FLOAT ) ;
object_atom  := number | [ "-" ] TIME | STRING | WORD | GUID | BYTES ;
object_value := object_atom | script_ref
              | "vec3" "(" number "," number "," number [ "," ] ")"
              | "[" [ object_value { "," object_value } [ "," ] ] "]"
              | "{" [ object_field { sep object_field } [ sep ] ] "}" ;
object_field := key ":" object_value ;
script_ref   := "&" decl_name { "." decl_name } [ "." ( "in" | "out" ) "[" STRING "]" ] ;
                  (* 单个名字引用文档对象或脚本；路径引用脚本里的节点，末段引用它的一个脉冲（§3.13.7） *)
overlay_decl := "overlay" IDENT "on" ( expr graph_body | object_edit ) ;
object_edit  := ( object_ref | "document" "(" ")" ) "{" assignment { assignment } "}"
              | "object" "(" stored_id ")" "{" "delete" ";" "}"
              | "manager" "(" GUID ")" "{" "set" "chunk" "=" BYTES ";" "}" ;
stored_id    := "file_id" ":" INT ;                         (* 1..=4294967294 *)
object_ref   := "object" "(" ( STRING | stored_id ) ")" ;
assignment   := "set" field_path "=" edit_value [ "deg" ] ";" ;   (* deg 只跟在 fov 的数字后 *)
field_path   := ( WORD | "member" "(" ( STRING | stored_id ) ")" "." key )
                { "." key | "[" INT "]" } ;                 (* 下标不带符号，范围为 uint32 *)
edit_value   := object_atom | object_ref
              | "vec3" "(" number "," number "," number [ "," ] ")"
              | "[" [ edit_value { "," edit_value } [ "," ] ] "]"
              | edit_record ;
edit_record  := "{" [ edit_field { sep edit_field } [ sep ] ] "}" ;
edit_field   := key ":" edit_value ;
                  (* 对象编辑见 §10.8。下标是从零开始的无符号整数字面量。
                     object(...) 在同一原件中绑定，document() 允许修改附件、管理器和依赖。
                     manager(guid"...") 单独执行一次 set chunk。无参数 delete 单独用于
                     object(file_id: INT)。文件 ID、document() 和 manager 都要求 base_sha256。 *)
const_decl   := "const" IDENT [ ":" type_atom ] "=" expr ";" ;
extern_decl  := "extern" ( "object" IDENT ":" type_atom "=" expr ";"
                         | "array" IDENT "=" expr "{" { column } "}" ) ;
column       := "column" decl_name ":" type_atom ";" ;
block_decl   := "extern" block_word external_body | block_word template_body ;
local_block_decl := "extern" "block" external_body | "block" template_body ;
block_word   := "block" | "behavior" ;             (* behavior 只在顶层作为别名 *)
external_body := decl_name "{" { slot_decl } "}" ;
template_body := decl_name [ "(" param { "," param } [ "," ] ")" ] graph_body ;
                                                  (* 参数至少一个；没有参数时不写括号 *)
type_decl    := "extern" "type" decl_name                   (* §3.10.13 *)
                [ "=" ( "enum" | "flags" ) "{" [ member_value { "," member_value } ] "}"
                | "=" "struct" "{" [ member_type { "," member_type } ] "}" ] ";" ;
member_value := ( IDENT | STRING ) ":" expr ;          (* 名字可以是空串 *)
member_type  := ( IDENT | STRING ) ":" type_ref ;
operation_decl := "extern" "operation" decl_name "{" { function ";" } "}" ;   (* §3.10.18 *)
function     := "(" [ type_ref [ "," type_ref ] ] ")" "->" type_ref ;
                                                  (* 至多两个输入，不取的输入省略。原生签名不接受尾逗号，箭头必须连续。 *)
operation_definition := "operation" decl_name "{" overload { overload } "}" ;
overload     := "(" [ formal { "," formal } [ "," ] ] ")" "->" type_ref "=" expr ";" ;
formal       := IDENT ":" type_ref ;              (* 3C 表达式体；声明仅限文件顶层 *)

graph_body   := "{" { graph_item } "}" ;
graph_item   := slot_decl | reg_decl | const_decl | graph_decl | node_decl | operation_item
              | pulse_decl | wire_decl | link_decl | expose_decl | ref_decl | delete_decl | replace_decl
              | lifecycle_decl | handler_decl | flow_decl | timer_decl | order_decl | fsm_decl
              | generate_decl | extern_decl
              | attrs ( local_block_decl | type_decl | operation_decl ) ;
                                                  (* 就地的声明；overlay 顶层不许 *)
slot_decl    := { slot_attrs } ( ( "in" | "out" ) slot_name ";"
              | data_lane slot_name ":" type_ref [ "=" slot_value ] [ "->" expr ]
                [ "when" decl_name [ ">=" INT ] ] ";" ) ;
                                                  (* -> 只用于 pout：它的值写到哪里。
                                                     when 只用于 extern block 的 pin 和 pout：
                                                     名字是同一声明里的 setting。只写名字时，它是 bool，
                                                     为 true 才有这个槽位；写 >= N（N 至少为 1）时，
                                                     它是整数，不小于 N 才有 *)
slot_attrs   := "@[" slot_attr { "," slot_attr } [ "," ] "]" ;
slot_attr    := ( "saved_active" | "disabled" ) ":" "true"
              | "raw_name" ":" STRING ;
                                                  (* 保存时的状态与名字：saved_active 用于 in、out，
                                                     disabled 用于 pin、target，raw_name 仅用于 node 的 with 块内
                                                     槽位（不含 NUL 字符串），§3.13.7、§3.13.15 *)
slot_value   := expr | edit_record ;              (* 按状态保存的类型（2D Curve、Collection）写成记录 *)
slot_name    := IDENT | STRING ;   (* 原生槽位标签可写空字符串；不含 NUL *)
reg_decl     := "reg" decl_name ":" type_atom [ "=" expr ] ";" ;
pulse_decl   := "pulse" decl_name ";" ;
wire_decl    := "wire" decl_name ":" type_ref "=" expr ";" ;
graph_decl   := { item_attrs } "graph" decl_name graph_body ;
node_decl    := { item_attrs }
                "node" decl_name ":" ( prototype_ref | type_name "<" decl_name ">" ) [ block_args ]
                ( ";" | "{" { slot_decl } "}" | "with" "{" { slot_override } "}" ) ;
                                                  (* 实参至少一个；没有实参时不写括号。
                                                     尖括号里是 Op 的运算名：Op<Addition>、Op<"Get Row"> *)
prototype_ref := type_name | "prototype" "<" GUID ">" ;
item_attrs   := "@[" item_attr { "," item_attr } [ "," ] "]" ;
item_attr    := "priority" ":" [ "-" ] INT | "layout" ":" record | "behavior_state" ":" record ;
                                                  (* priority 只用于 node；位置和字段约束见 §3.3，
                                                     behavior_state 见 §3.13.7 *)
slot_override := { slot_attrs } [ "add" ] data_lane ( slot_name | "[" expr "]" ) given ";"
              | { slot_attrs } [ "add" ] data_lane slot_name ";"
              | { slot_attrs } "add" ( "in" | "out" ) slot_name ";"
              | { slot_attrs } ( "in" | "out" ) slot_name ";"
              | "without" ( ( "in" | "out" | "pin" | "pout" | "local" | "setting" ) slot_name | "target" ) ";" ;
given        := ":" ( type_ref | "none" )
              | [ ":" type_ref ] ( "=" slot_value [ "->" expr ] | "->" expr ) [ "as" decl_name ]
              | [ ":" type_ref ] "as" decl_name ;
                                                  (* 至少写出类型、值、-> 和 as 中的一项，或带有 @[raw_name: "..."]。
                                                     -> 和 as 只用于 pout；类型 none 只用于 pin，它没有类型也没有值；
                                                     只写类型表示没有东西给它值（§3.13.7）。
                                                     add 显式在原生节点可增长通道追加动态槽位（不能与 [expr] 或 target 共用）；
                                                     无 add 的 in/out 须带 @[saved_active: true] 或 @[raw_name: "..."] 修饰既有脉冲；
                                                     without 表示节点没有积木的这个槽位，不能带 slot_attrs；target 不写名字（§3.13.15） *)
data_lane    := "pin" | "pout" | "local" | "setting" | "target" ;
link_decl    := "link" ( expr "->" expr | decl_name "=" expr "->" expr record ) ";" ;
                                                  (* 具名脉冲边必须给出 current_delay 和 initial_delay；
                                                     有意成环的边再写 loops: true，不在环上报错（§3.13.14） *)
expose_decl  := "expose" expr "as" ( "pin" | "pout" ) decl_name ";" ;
                                                  (* 图里列出的子节点槽位（CK 的导出参数）；
                                                     同图其他节点的 with 按这个名字读它 *)
operation_item := "operation" decl_name ":" type_ref function ";" ;
                                                  (* 端口 pin[0]、pin[1]、pout[0]（§3.10.18） *)
ref_decl     := "ref" decl_name ":" ref_kind [ "<" prototype_ref ">" ] "=" expr ";" ;
                                                  (* prototype<GUID> 仅用于 node 引用 *)
ref_kind     := "node" | "graph" | "link" | "parameter" | "object" ;
delete_decl  := "delete" ( "region" STRING | decl_name ) ";" ;
replace_decl := "replace" IDENT "with" IDENT block ;
lifecycle_decl := "lifecycle" arguments ";" ;      (* start 与 stop 各一次，值为 decl_name *)
fsm_decl     := "fsm" decl_name arguments "{" { state_decl } "}" ;   (* initial 恰好一次，值为 decl_name *)
state_decl   := "state" decl_name "{" { graph_item | "enter" block | "exit" block } "}" ;
handler_decl := "on" decl_name "(" event ")" block ;      (* 具名行为处理器，见 §3.13.8 *)
flow_decl    := "flow" "(" event ")" block ;              (* 脉冲转发连线，不构成行为，见 §3.13.15 *)
timer_decl   := "timer" decl_name [ "(" [ timer_param { "," timer_param } [ "," ] ] ")" ]
                ":" ( "frames" | "time" | "wall" ) block ;  (* 最近的行为或状态为所有者 *)
timer_param  := IDENT ":" type_atom ;                        (* 无默认值 *)
order_decl   := "order" dispatch_name "<" dispatch_name ";" ;
dispatch_name := decl_name [ "." decl_name "." decl_name ] ;          (* name 或 Machine.State.name *)
(* event 的调用名和 lifecycle 成员路径两段均按解码后的名称匹配，可用等值 STRING，
   规范输出为裸词。独立的 STRING 按脉冲名解析，例如 "any"、"frame"。 *)
event        := pulse_input | "frame" | "lifecycle" "." ( "start" | "stop" )
              | ( "any" | "all" ) "(" pulse_input { "," pulse_input } ")"
              | "message" arguments | ( "rise" | "fall" | "change" ) "(" expr ")" ;
pulse_input  := decl_name | generated_pulse | sibling_path "." "out" "[" expr "]" ;
pulse_output := decl_name | generated_pulse | sibling_path "." "in" "[" expr "]" ;
generated_pulse := IDENT "[" expr "]" "." { IDENT "[" expr "]" "." } decl_name ;
sibling_path := decl_name { "." member | "[" expr "]" } ;  (* 生成作用域中的直接子项也可引用 *)
generate_decl := "generate" IDENT "for" IDENT "in" range graph_body ;

type_atom    := IDENT | STRING ;                      (* 单段类型 *)
type_ref     := [ IDENT "." ] type_atom ;
type_name    := { IDENT "." } type_atom ;             (* 积木/原型路径；限定范围由解析检查 *)
decl_name    := IDENT | STRING ;                       (* 非空、不含 NUL *)

block        := "{" { stmt } "}" ;
stmt         := if_stmt | "update" block
              | "case" head [ "via" head ] "{" { expr { "," expr } ":" block } [ "default" ":" block ] "}"
              | "for" IDENT "in" range block
              | "emit" pulse_output [ "loops" ] follow | "call" expr ";"
              | "after" decl_name "(" expr { "," field } [ "," ] ")" ";"
              | ( "goto" | "cancel" ) decl_name ";" | "return" ";"
              | "let" binding [ ":" type_atom ] "=" expr ";"
              | node_value follow
              | decl_name assign_op expr ";" ;
node_value   := ( "let" IDENT | decl_name { "." decl_name } ) "=" expr "via" sibling_path [ "." "in" "[" expr "]" ] ;
follow       := ";" | "then" link_step | then_block { then_block } ;
link_step    := pulse_output [ "loops" ] follow | node_value follow ;
then_block   := "then" [ "out" "[" expr "]" ] block ;   (* 不写 out 时只能有一个 *)
if_stmt      := "if" ( "let" pattern "=" expr | head [ "via" head ] ) block [ "else" ( block | if_stmt ) ] ;
head         := expr ;                    (* 头部里的记录字面量须加括号：'{' 结束头部 *)
pattern      := ( "Ok" | "Err" ) "(" binding ")" ;
binding      := IDENT | "_" ;
assign_op    := "=" | "+=" | "-=" | "*=" | "/=" | "%=" ;
range        := expr ( ".." | "..=" ) expr [ "step" expr ] ;

expr         := binary [ "?" expr ":" expr ] ;
binary       := unary { binop unary } ;   (* 优先级与结合性见 §3.5.4 *)
binop        := "||" | "&&" | "==" | "!=" | "<" | "<=" | ">" | ">="
              | "+" | "-" | "*" | "/" | "%" ;
unary        := ( "!" | "+" | "-" ) unary | postfix ;
postfix      := primary { arguments | "[" expr "]" | "." lane "[" expr "]" | "." member } ;
lane         := "in" | "out" | "pin" | "pout" | "local" | "setting" | "target" ;
member       := WORD | STRING ;
primary      := "(" expr ")" | "[" [ expr { "," expr } [ "," ] ] "]" | literal | WORD ;
literal      := INT | FLOAT | TIME | ANGLE | STRING | "true" | "false" | "none" | GUID | BYTES | record ;
record       := "{" [ field { "," field } [ "," ] ] "}" ;
```

**锚定脚本补充（`18df329`）。** `saved_ref` 的 ID 是 1 至 4294967294 的整数字面量。类型只写单段名，标注可省略，`parameter<int>=` 中的 `>=` 在此处读作类型结束与赋值。脚本内别名唯一且不能与任何保存层级的声明重名，可在声明前使用。解析完脚本后将保存图各层 `link` 中命中别名的单名端点还原为对应 `file_id(N)`，核对保存身份和显式类型的 GUID。`saved_pins` 只跟在具有 `file_id` 的原生节点后。每个 `pin` 标注原 Local 的非零 uint32 ID，序号为 uint32。禁止空体、重复 ID、重复输入及其他属性。普通节点实例仍用 `slot_override`。

结构槽位的枚举、flags 名称沿用 `STRING`。例如 `"Background Sprites | Clear ZBuffer"` 只有一个记号。`"A" | "B"` 不符合 `binop`。`key("Esc")`、`message("Menu_Click")`、`attribute(3)` 用已有调用文法，按目标槽类型和目录检查单个位置实参。对象字段的裸词枚举和事件订阅另按各自语境处理。成员绑定见语言规范 §3.1，锚定值编辑见§3.3。

表达式优先识别字面量，包括 `true`、`false` 和 `none`。`WORD` 容纳 `self`、`script(...)`、`object(...)`、`parameter(...)` 和 `lifecycle.start` 等专用形式。声明、类型和结构端点引用遵守各自的名字规则，引用保留字名字时须加引号。具名实参与记录字段按解码后的键匹配和查重。

字符串直接接点号时作为路径头，`("x").field` 则从字符串值取成员。点号后若为裸槽位词且后接 `[`，优先读作端口步骤。`.pin[0]` 选择端口，`."pin"[0]` 选择普通成员再取下标。在脉冲位置，引号表示一个声明名。`bank[1].P` 选择生成实例，`"bank[1].P"` 只匹配字面同名声明。

运行期行为的值表达式可以用引号指明寄存器或可读数据槽，例如 `"count total" = "input value" + 1;`。此处引号名不查找局部变量。编译期字符串、消息名称和对象选择器保留字符串语义。调度名逐段引用，`"bank[0].F"."idle 0"."do it"` 有三段，`"bank[0].h"` 只有一段。

路径里至多一次调用。记号与字面量见 language.md §3.5.1（保留字以本节 §3.13.4 为准）。拼写满足产生式不等于通过语义检查，例如定时参数必须匹配声明，`after` 必须登记同一所有者的槽。

本节的文法描述展开之后的源码。`include`、`use` 和 `bytes_file` 三种行在此之前按文本处理，见 §3.13.11。

**属性一览。** 不在表里的键、写在别处的键都报错。

| 键 | 值 | 写在哪里 | 说明 |
| --- | --- | --- | --- |
| `guid` | GUID | `block`、`extern block`、`extern type`、`extern operation` | 身份，非零 |
| `version` | 无符号 32 位整数 | `block`、`extern block` | 与 `guid` 一起写 |
| `compatible_class` | 对象类型 | `block`、`extern block` | §3.10.5 |
| `variable`、`creates`、`messages`、`editor` | 字符串列表 | `extern block` | §3.10.4 |
| `active` | `true` | `extern block` | 积木新建时就处于激活状态 |
| `name` | 字符串 | `extern block` | 宿主里的名字，与声明名不同时才写 |
| `size`、`derives`、`class`、`saved_by`、`variable_size`、`no_endian_conversion` | 见 §3.10.13 | `extern type` | `variable_size`、`no_endian_conversion` 只写 `true` |
| `components` | 1 到 16 | `extern type` | 分量个数，值写成同名构造 |
| `class`、`section`、`format` | 见 object-model.md §10.8 | `extern class` | 写 `format` 须同时写 `section` |
| `file_id`、`raw_name` | 正整数；字符串、`none` 或 `bytes"…"` | 锚定的 `script`、`object` 及锚定脚本的条目；`raw_name`（字符串）亦可用于节点 `with` 块内槽位 | 保存断言与槽位保存名，§3.3、§3.13.15 |
| `base_sha256` | 64 位十六进制字符串 | 锚定的 `script`、`object`、`document`，`overlay` | 原件的摘要 |
| `lift`、`control_lift` | 格式名 | 锚定的 `script` | 由反编译器写出 |
| `region_lift`、`operation`、`cell_type` | 格式名；运算；GUID | 锚定脚本的条目 | 由反编译器写出 |
| `behavior_state` | 记录 | `script`、`node`、`graph` | §3.3、§3.13.7 |
| `priority` | 有符号 32 位整数 | `node` | §3.3 |
| `layout` | 记录 | `node`、`graph` | §3.3 |
| `saved_active` | `true` | `in`、`out` | §3.13.7 |
| `disabled` | `true` | `pin`、`target`；锚定脚本里还有 `expose … as pin` 和数据连线 | §3.3、§3.13.7 |

<a id="words"></a>

## 3.13.4 词的地位

| 类 | 词 |
|---|---|
| 保留字 | script、overlay、on、extern、object、parameter、column、in、out、pin、pout、const、reg、local、setting、target、pulse、wire、graph、node、operation、raw、io、behavior、link、expose、as、ref、delete、region、replace、with、lifecycle、generate、for、let、update、if、else、case、default、call、emit、after、cancel、goto、return、fsm、state、enter、exit、true、false、none、self、`_` |
| `step` | 仅在范围终点表达式之后引入步长；在起点、终点、步长表达式及其他位置可作普通标识符。`this` 和 `module` 也是普通标识符，不引入任何语法。 |
| 预定义的命名空间 | `file`（当前文件顶层声明的积木）、`virtools`（宿主目录）；不能用作 import 别名，写在限定名的首段 |
| 上下文关键字 | `import`、`document`、`block`、`class`、`type`、`enum`、`flags`、`struct`（声明）；`array`（`extern` 声明）；`flow`（图条目）；`timer`、`order`（行为条目）；`via`、`then`、`loops`（语句）；`add`、`without`（`with` 体）、`when`（`extern block` 的槽位）；`set`（对象编辑）、`deg`（对象字段 `fov`）；`prototype`（紧跟 `<` 时）；`frame`、`any`、`all`、`message`、`rise`、`fall`、`change`（事件位置）；`Ok`、`Err`（模式）；`guid`、`bytes`（紧跟字符串时） |
| 结构存储构造 | `key`、`message`、`attribute` 仅在相应槽位按构造调用绑定，不增加全局保留字。事件中的 `message` 仍按订阅处理 |
| 不再是关键词 | `complete`、`exact`、`connect`；`start`、`stop`、`initial` 在对应上下文用作键或事件名段 |

## 3.13.15 `flow` 拆分、`via` 顺序收敛与 `with` 语法收紧（2026-12-24，已决定并实施）

**转发连线拆分为 `flow (event) { ... }`，`on` 恒为具名行为。**

- 脉冲转发连线不再写作无名 `on (Go) { ... }`，改写作上下文关键字 `flow (Go) { ... }`。`on` 现始终要求处理器名并始终构成行为；写 `on (Go) { ... }` 报错并提示改用 `flow (event) { ... }`。
- `flow` 仅在图条目位置生效，可继续用作普通标识符（如 `in flow;`、`node flow: Nop;`、`flow (flow) { ... }`）。`state` 与锚定脚本不接受 `flow`。
- 合成内部名由 `on@N` 改为 `flow@N`，手写 `on "flow@1"(...)` 与 `order "flow@1" < ...` 均报错。
- **执行顺序收敛**：移除了此前在子节点输出事件下凭同优先级特判放行 `via` 同级读写的特例。任意 `flow (...)` 块内，若后续同级语句读取前一条 `via` 赋值所写变量，一律报错要求写入 `then`；链接仍保持末语句先建以维持默认唤醒次序。

**`with` 槽位改用 `@[raw_name: "..."]` 与显式 `add`。**

- **统一保存名写法**：移除空白并置保存名 `pin Block "Saved": T = x;` 与 `pout Block "Saved";`，统一复用属性语法 `@[raw_name: "Saved"] pin Block: T = x;`、`@[raw_name: "Saved"] pout Block;`（仅允许出现在节点 `with` 块内的槽位上，值为不含 NUL 的字符串）。与 `disabled` 或 `saved_active` 同现时规范打印合并为单组 `@[disabled: true, raw_name: "Saved"]`。
- **显式 `add` 追加动态槽位**：与 `without` 对称，向原生节点可增长通道追加原型之外的槽位必须显式写 `add`（`add in`、`add out`、`add pin`、`add pout`、`add local`、`add setting`）。
  - 无 `add` 的槽位仅覆盖既有原型槽位，不再因拼写未命中而静默追加（在可增长通道上未命中时提示写 `add ...`）。
  - 无 `add`、`without`、`@[saved_active: true]` 或 `@[raw_name: "..."]` 的裸脉冲条目（如 `in "In 2";`）直接报语法错并提示写 `add in ...`。
  - `add` 不能用于用户自定义 `block`、已存在的原型槽位、`target` 或位置下标（`add pin[0]`）；`without` 不能与 `raw_name`/`disabled`/`saved_active` 并用。
  - 支持 `@[raw_name: "..."] add pin Name_2: T = x;` 组合，以保留反编译提升出的重名动态槽位；`via` 为 `Parameter Selector` / `Switch On Parameter` 合成的超额动态槽位自动标记 `add`。
- `decompile --objects --lift` 与文档绑定降低同步产出和接受上述新语法。

<a id="edge"></a>

## 托管原边选择器

基线 §3.30.7 的 `edge(from.out[...], to.in[...], delay: D, current_delay: C)` 以同一父图内的两个端点及两项 int16 延迟选择唯一旧边。见[基线适配器](../../adapters/libnmo/plan.c#L360)。[0.2](README.md#grammar) 将初始延迟键改名为 `initial_delay`。
