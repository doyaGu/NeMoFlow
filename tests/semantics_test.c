/* Public analysis, with no native catalog, original document or sidecar. */
#include "nmf/core.h"
#include "libraries.h"
#include "script.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HASH "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\""
#define SAVED "@[file_id: 1, base_sha256: " HASH "] "
#define SCRIPT "script S {\n"
#define EDIT "overlay E for script(\"Main\") {\n"
#define BASE "@[base_sha256: " HASH "] "
#define EVENTS SAVED "@[control_lift:\"events.v15\"] " SCRIPT
#define REGION SAVED SCRIPT "@[file_id:2,region_lift:\"events.v15\"] graph G {\n"
#define REFS "ref a:graph=path(\"A\"); ref b:node<Nop>=path(\"B\");\n"
#define OP "@[guid:guid\"6df3b5e2-4ee45a4b\"] extern operation Not { (bool)->bool; }\n"
#define INV "operation inv:Not(bool)->bool; "
#define BAD(source, reason) {source, "E_FLOW_STATIC", reason}
#define RTL(source, reason) {source, "E_FLOW_RTL", reason}
#define OK(source) {source, NULL, NULL}

typedef struct {
    const char *source, *code, *reason;
} sample_t;

#define OVERLOADS "operation F { ()->int=1; ()->bool=true; }" \
                  "operation Pick { (a:int,b:int)->int=a; (a:bool,b:bool)->bool=b; }"
static const sample_t standalone[] = {
    OK("extern array A=object(\"Data\"){column X:int;} operation Id<T>{(v:T)->T=v;}" SCRIPT
       "in Go; pout outValue:int=0; on Go as go { if let Ok(n)=fetch(A[Id::<int>(0)].X) {"
       "outValue=Id(n); let _=store(A[Id(0)].X,Id::<int>(n)); } }}"),
    RTL(SCRIPT "graph G{pout x:int;} expose G.pout[0] as pout p; in A; on A as go{let r=\vp;}}",
        "not a register, local, slot or constant"),
    RTL(SCRIPT "graph G{pout x:int;} expose G.pout[0] as pout p; in A; on A as go{\vp=1;}}",
        "not a register that can be assigned"),
    RTL(SCRIPT "graph G{pout x:int;} expose G.pout[0] as pout p; in A; on A as go{update{\vp=1;}}}",
        "not a register that can be assigned"),
    RTL(SCRIPT "in Start; in Stop; lifecycle(start:Start,stop:Stop); in A; pout outTime:time=0ms;"
               "on A as go{let v=\voutTime;}}", "does not read"),
    OK(OVERLOADS SCRIPT "in A; on A as go{let r=Pick(1,F()); let b:bool=F();}}"),
    RTL(OVERLOADS SCRIPT "in A; on A as go{let r=\vF();}}", "ambiguous"),
    OK(OVERLOADS SCRIPT "in A; on A as go{let r=Pick(F(),1);}}"),
    BAD(OVERLOADS SCRIPT "in A; on A as go{let r=\vPick(F(),F());}}", "Ambiguous operation"),
    OK("operation L{()->int=1;()->bool=true;}operation R{()->int=2;()->time=2ms;}"
       "operation Pick{(a:int,b:int)->int=a;(a:bool,b:bool)->bool=a;}" SCRIPT
       "generate e for i in 0..0{in A;on A as h{let r=Pick(L(),R());}}}"),
    BAD(SCRIPT "generate e for i in 0..0{in A;on A as h{if let Ok(a)=\vfetch(1){}}}}", "takes a cell"),
    OK("extern array A=object(\"Data\"){column X:int;}" SCRIPT
       "generate e for i in 0..0{in Go;on Go as h{let r=fetch(A[i].X);if let Ok(n)=r{let q:int=n;}"
       "if let Err(e)=r{if e==NotFound{return;}}}}}"),
    BAD("extern array A=object(\"Data\"){column X:int;}" SCRIPT
       "generate e for i in 0..0{in Go;on Go as h{if let Ok(\vn)=store(A[i].X,2){}}}}", "no value"),
    OK(SCRIPT "generate e for i in 0..0{in A;on A as h{case i{1=>{}2=>{}}}}}"),
    BAD(SCRIPT "generate e for i in 0..0{in A;on A as h{let n=1;let \vn=2;}}}", "already declared"),
    BAD(SCRIPT "generate e for i in 0..0{in A;on A as h{case i{i=>{}\vi=>{}}}}}", "appears twice"),
    BAD(OVERLOADS SCRIPT "generate e for i in 0..0 {in A;on A as h{let r=\vF();}}}", "Ambiguous operation"),
    OK(OVERLOADS SCRIPT "generate e for i in 0..0 {in A;on A as h{let r:int=F();let b:bool=F();}}}"),
    OK(OVERLOADS SCRIPT "generate e for i in 0..0 {in A;on A as h{let r=Pick(F(),1);let q=Pick(1,F());}}}"),
    BAD(SCRIPT "generate e for i in 0..0 {in A;on A as h{case 1{\vtrue=>{}}}}}", "another type"),
    BAD(SCRIPT "generate e for i in 0..0 {in A;on A as h{case 1{1=>{}\v1=>{}}}}}", "appears twice"),
    BAD(SCRIPT "generate e for i in 0..0 {in A;on A as h{update{\vlet r=1;}}}}", "assignments and if"),
    BAD(SCRIPT "generate e for i in 0..0 {in A;on A as h{update{\vreturn;}}}}", "assignments and if"),
    BAD(SCRIPT "generate e for i in 0..0 {in A;on A as h{if let Ok(a)=\v1{}}}}", "if let matches"),
    OK(SCRIPT "generate e for i in 0..0 {in A;on A as h{case 1{1=>{}2=>{}}return;}}}"),
    RTL(SCRIPT "generate e for i in 0..1 {in A;on A as h{case 1{\vtrue=>{}}}}}", "selector's type"),
    RTL(SCRIPT "generate e for i in 0..1 {in A;on A as h{case 1{1=>{}\v1=>{}}}}}", "appears twice"),
    RTL(SCRIPT "generate e for i in 0..1 {in A;on A as h{update{\vlet r=1;}}}}", "assignments and if"),
    RTL(SCRIPT "generate e for i in 0..1 {in A;on A as h{if let Ok(a)=\v1{}}}}", "if let matches"),
    OK(SCRIPT "generate empty for i in 0..0 {const t=i; local v:int=[1][i+2]; local x:int=1/t;}}"),
    BAD(SCRIPT "generate empty for i in 0..0 {local x:int=\vmissing;}}", "not a constant"),
    BAD("block B(n:int){pin x:int=n;} " SCRIPT
        "generate empty for i in 0..0 {node x:B(\vz:1);}}", "no parameter"),
    BAD("block B(n:int){pin x:int=n;} " SCRIPT
        "generate empty for i in 0..0 {node \vx:B;}}", "has no value"),
    BAD(SCRIPT "generate empty for i in 0..0 {local v:int=\vtrue;}}", "int32"),
    BAD("block B(n:int){} " SCRIPT "generate empty for i in 0..0 {node x:B(n:\vfalse);}}", "must be int"),
    BAD("block B(n:int){} " SCRIPT "generate empty for i in 0..0 {node x:B(n:1,\vn:2);}}", "supplied twice"),
    OK("block B(n:int){} " SCRIPT "generate empty for i in 0..0 {node x:B(\"n\":i+2);}}"),
    BAD(SCRIPT "generate empty for i in 0..0 {wire w:int=\vmissing;}}", "not declared"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{let n=\vmissing;}}}", "not declared"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{let n=\vUnknown();}}}", "Unknown operation"),
    OK(SCRIPT "generate empty for i in 0..0 {in A;pin p:int;on A as h{let n=p;let q=n+i;}}}"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{let n:bool=\v42;}}}", "another type"),
    BAD(SCRIPT "in Start;in Stop;lifecycle(start:Start,stop:Stop);"
               "generate empty for i in 0..0 {reg x:int;in A;on A as h{x=\vfalse;}}}", "another type"),
    BAD(SCRIPT "generate empty for i in 0..0 {wire w:int=\vtrue;}}", "another type"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{if \v42 {}}}}", "another type"),
    BAD("operation F{()->int=1;} " SCRIPT "generate empty for i in 0..0 {in A;on A as h{let b:bool=\vF();}}}", "No matching operation type"),
    OK("operation F{(x:int)->int=x;} " SCRIPT "generate empty for i in 0..0 {in A;on A as h{let b:int=F(i);}}}"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{let b=\vtrue+false;}}}", "no signature"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{let b=!\v1;}}}", "another type"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{let b=\v-true;}}}", "no signature"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on A as h{\vmissing=1;}}}", "not writable"),
    BAD(SCRIPT "generate empty for i in 0..0 {in A;on \vMissing as h{}}}", "Unknown pulse"),
    BAD(SCRIPT "generate empty for i in 0..0 {reg n:int=\vfalse;}}", "Initial value has another type"),
    BAD(SCRIPT "generate empty for i in 0..0 {timer t(v:int):frames{let n:bool=\vv;}}}", "another type"),
    OK(SCRIPT "in Start;in Stop;lifecycle(start:Start,stop:Stop);"
              "generate empty for i in 0..0 {timer t(v:int):frames{let n:int=v;}}}"),
    BAD(SCRIPT "generate empty for i in 0..0 {\von frame as h{}}}", "needs lifecycle"),
    BAD(SCRIPT "generate empty for i in 0..0 {\von lifecycle.start as h{}}}", "needs lifecycle"),
    BAD(SCRIPT "generate empty for i in 0..0 {\vpin t:time=0ms;}}", "needs lifecycle"),
    OK(SCRIPT "in Start;in Stop;lifecycle(start:Start,stop:Stop);"
              "generate empty for i in 0..0 {on frame as h{}}}"),
    BAD(SCRIPT "reg r:int=0; generate empty for i in 0..0 {generate row for j in i..\vr {}}}",
        "not a constant"),
    BAD("block T(k:int){} " SCRIPT "pin p:int; generate empty for i in 1..0 {node n:T(k:\vp);}}",
        "not a constant"),
    OK("operation GetPosition {(x:int)->int=x;} "
       SCRIPT "in A; pout v:int; on A as go{v=GetPosition(3);}}"),
    RTL(SCRIPT "in A; on A as go{let p=\vGetPosition(3);}}", "Unknown operation 'GetPosition'"),
    OK(SCRIPT "in Start; in Stop; lifecycle(start:Start, stop:Stop);"
              "generate bank for i in 0..2 {in I; out O; reg r:int=i; timer t:frames{emit O;}"
              "on I as h{r += i; if r>0 {after t(1);} else {cancel t;}} order h < t;} }"),
    OK(SCRIPT "in A; out B; generate bank for i in 0..2 {pulse P;}"
              "on A as h{emit bank[1].P;} on bank[1].P as g{emit B;} }"),
    OK(SCRIPT "in Start; in Stop; lifecycle(start:Start, stop:Stop);"
              "generate bank for i in 0..2 {in I; out O; timer t:frames{emit O;}"
              "fsm F(initial:X){state X{timer t:frames{emit O;} on I as fire{after t(1); cancel t;}}}}}"),
    OK(SCRIPT "generate bank for i in 0..2 {in I; out O; on I as fire{case i {i=>{emit O;}}}}}"),
    OK(SCRIPT "generate bank for i in 0..2 {generate row for j in 0..2 {pulse \"in\";}}"
              "in A; out B; on A as h{emit bank[1].row[0].\"in\";} on bank[1].row[0].\"in\" as g{emit B;} }"),
    BAD(SCRIPT "generate bank for i in 0..2 {in I; on I as fire{let \vi=7; let x=i;}}}", "already declared"),
    BAD(SCRIPT "generate bank for i in 0..2 {in I; on I as fire{for \vi in 0..2 {}}}}", "already declared"),
    BAD(SCRIPT "generate bank for i in 0..2 {in I; on I as fire{let \vI=7;}}}", "already declared"),
    OK(SCRIPT "in \"in\"; in B; lifecycle(start:\"in\",stop:B); reg \"self\":int=1;"
              "pin \"source pin\":int; pout \"out\":int; on lifecycle.start as h{"
              "\"self\" += \"source pin\"; \"out\" = \"self\";}}"),
    RTL(SCRIPT "in A; pin \"self\":int; on A as h{let z=\vself;}}", "reserved"),
    BAD(SCRIPT "generate bank for i in 0..1 {in I; pin \"self\":int; on I as readIt{let z=\vself;}}}",
        "reserved"),
    OK(SCRIPT "generate bank for i in 0..1 {in I; pin \"self\":int; on I as readIt{let z=\"self\";}}}"),
    OK(SCRIPT "const x:float=1; const y:float=true ? x : 1.0; pin i:float=y;}"),
    BAD(SCRIPT "const x:float=1; const \vy:int=x;}", "another type"),
    OK(SCRIPT "const x:float=1.0; pin p:float=x; const v:vec3=vec3(1,2,3); pin q:vec3=v; }"),
    OK(SCRIPT "const x:bool=true || (1/0==1); const y:int=false ? 1/0 : 3; "
              "const z:int=true ? 1 : [1,false][1-1]; }"),
    BAD(SCRIPT "const x:bool=true || \v3; }", "bool operands"),
    BAD(SCRIPT "const x:bool=false && \vMissing; }", "not a constant"),
    BAD(SCRIPT "const x:int=true ? 1 : \vfalse; }", "same type"),
    OK(SCRIPT "generate bank for i in 0..2 {in I; out O; on I as h{emit O;} } }"),
    OK(SCRIPT "in Go; out Done; generate bank for i in 0..1 {in I; out O; I->O;"
              "on Go as h{emit Done;} } }"),
    OK(SCRIPT "generate bank for i in 0..2 {generate row for j in 0..2 {"
              "in I; out O; on I as h{emit O;} }} }"),
    OK("block T {in A; out B; generate bank for i in 0..2 {pulse P;}"
       "on A as h{emit bank[1].P;} on bank[1].P as g{emit B;} } script S=T;"),
    BAD("block T(k:int=1){in \vk; out B; on k as h{emit B;}} script S=T;", "parameter"),
    BAD(SCRIPT "in Go; const \vGo=\"str\"; on Go as h{} }", "declared twice"),
    {SCRIPT "in A; graph \"self\" {in I;} A->\vself.in[0];}", "E_FLOW_SYNTAX", "pulse in endpoint"},
    OK(SCRIPT "in A; graph \"self\" {in I;} A->\"self\".in[0];}"),
    OK(SCRIPT "in \"self\"; out \"_\"; on \"self\" as h{emit \"_\";} }"),
    OK(SCRIPT "in A; in B; lifecycle(start:A, stop:B); timer t(v:int):frames {} "
              "on message(\"Hi\", \"target\":self) as h{after t(1,\"v\":2);} }"),
    BAD(SCRIPT "in A; graph G {in I;} on A as h{emit \vG.in[7];} }", "out-of-range pulse"),
    BAD(SCRIPT "graph G {out O;} on \vG.out[1] as h{} }", "out-of-range pulse"),
    BAD("block T {in A; on \vframe.out[0] as h{} } script S{}", "Unknown pulse"),
    BAD("block T {local l:int; on \vl as h{} } script S{}", "Unknown pulse"),
    OK(SCRIPT "pin x:int from v; local v:int=2;}"),
    OK(SCRIPT "graph A with (p:v) {pin p:int;} graph B with (p:v) {pin p:int;} local v:int; }"),
    OK(SCRIPT "graph A {graph B {pin p:int;} expose B.pin[0] as pin y;}"
              "expose A.pin[0] as pin z from v; local v:int;}"),
    OK(SCRIPT "node A:HostOnly {pin p:int from v;} local v:int;}"),
    OK(SCRIPT "pout v:int=1 writes x; local x:int; pin p:int from x;}"),
    OK(OP SCRIPT "local x:bool; operation inv:Not(bool)->bool with {pin[0] from x; pout[0] writes x;}}"),
    BAD("block Unused(k:int) {in A; A->\vMissing.in[k];}", "not declared"),
    BAD("block Unused {expose \vMissing.pin[0] as pin p;}", "not declared"),
    BAD("const Bad=true; " SCRIPT "local v:int=\vBad;}", "int32"),
    BAD(SCRIPT "in A; graph G {in I;} A->\vG.in[0]; A->G.in[\"I\"];}", "distinct name"),
    BAD(SCRIPT "pin v:int=\vtrue;}", "int32"),
    BAD(SCRIPT "local v:int=\vmessage(\"Hello\");}", "manager constructor"),
    BAD(SCRIPT "local v:int=\vobject(file_id:1);}", "object reference type"),
    BAD(SCRIPT "pout v:bool=\v1;}", "true/false"),
    BAD(SCRIPT "local v:str=\vfalse;}", "string literal"),
    OK("const huge:float=18446744073709551615;" SCRIPT "local n:float=huge; local z:float=-0.0;}"),
    OK("script S {local n:float=-18446744073709551615; local t:float=+3000000000;}"),
    BAD(SCRIPT "local v:int=\v2147483648;}", "32-bit integer"),
    BAD(SCRIPT "local v:float=\v3000000000+1;}", "32-bit integer"),
    BAD(SCRIPT "local v:float=\v1ms;}", "number"),
    BAD(SCRIPT "local v:int=\vbytes\"00\";}", "exact type width"),
    BAD(SCRIPT "local v:int; graph A with (p:v, \vp:v) {pin p:int;}}", "Duplicate"),
    BAD(SCRIPT "local v:int; \vnode A:Nop(pin[0]:v) {pin p:int=1;}}", "exact body"),
    BAD(SCRIPT "local v:int; graph A with (p:v,\vp:v) {pin p:int;}}", "Duplicate"),
    BAD(SCRIPT "graph A {pin p:int;} expose A.pin[0] as pin x;\n"
               "expose \vA.pin[\"p\"] as pin y;}", "only once"),
    BAD(SCRIPT "graph A {pout p:int;} expose \vA.pout[0] as pin x;}", "same lane"),
    BAD(SCRIPT "graph A {pin p:int;} expose \vA.pin[2] as pin x;}", "missing or ambiguous"),
    BAD(SCRIPT "graph A {pin p:int;} expose A.pin[0] as pin x from \vx;}", "self-reference"),
    BAD(SCRIPT "graph A {pin p:int;} local b:bool; expose A.pin[0] as pin x from \vb;}", "of a type derived from it"),
    BAD(SCRIPT "graph A with (p:\vx) {pin p:int from v; local v:int;} local x:int;}", "explicit source"),
    BAD(SCRIPT "pin p:int from \vq; pin q:int from p;}", "cyclic parameter reference"),
    BAD(SCRIPT "pout a:int writes b; pout b:int writes \va;}", "output propagation"),
    OK(SCRIPT "pout a:int writes b; pout b:int; pout c:int writes b;}"),
    BAD(SCRIPT "pout a:int writes b; pout b:int writes \va; pout c:int writes a;}", "output propagation"),
    BAD(SCRIPT "pout x:int writes p; graph g {pout a:int writes b; pout b:int;}"
               "expose g.pout[0] as pout p; expose g.pout[1] as pout q writes \vp;}", "output propagation"),
    BAD(OP SCRIPT "operation inv:Not(bool)->bool with {pin[\"Pin 0\"] from \vinv.pout[0];}}", "cyclic parameter reference"),
    BAD(OP SCRIPT "pin x:bool; operation inv:Not(bool)->bool with {pin[\v\"Unknown\"] from x;}}", "Unknown operation slot"),
    BAD(SCRIPT "graph A {pin p:int;} expose A.pin[0] as pin x from w; \vwire w:int=x+1;}", "cyclic wire"),
    BAD(SCRIPT "in a; out b; a->b delay visits(1) as L;\n"
               "a->b delay visits(2) as \vL;}", "Duplicate pulse path"),
    BAD("@[\vhost_effects: []] block Defined {} " SCRIPT "}", "only on an extern block"),
    BAD("@[\vcancel_inputs: [\"Off\"]] block Defined {in Off;} " SCRIPT "}", "only on an extern block"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [{domain: \v\"bogus\", access: \"write\"}]]"
        "extern block E {} " SCRIPT "}", "Unknown host effect domain"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [{domain: \"ui\", access: \v\"mutate\"}]]"
        "extern block E {} " SCRIPT "}", "host effect access"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [{domain: \"ui\", access: \"write\", target: \vtrue}]]"
        "extern block E {} " SCRIPT "}", "no target slot"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [{domain: \"ui\", access: \"write\", pin: \v\"Missing\"}]]"
        "extern block E {} " SCRIPT "}", "declared pin"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [\v{domain: \"ui\", access: \"structure\"}]]"
        "extern block E {} " SCRIPT "}", "'structure' access"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, cancel_inputs: [\v\"Missing\"]]"
        "extern block E {in On;} " SCRIPT "}", "declared input pulse"),
    BAD(SCRIPT "graph A { @[guid: guid\"11111111-22223333\", version: 1, host_effects: []] extern block E {} }"
        "graph B { @[guid: \vguid\"11111111-22223333\", version: 1, host_effects: [{domain: \"ui\", access: \"write\"}]]"
        "extern block E {} }}", "their host effects"),
    BAD(SCRIPT "graph A { @[guid: guid\"11111111-22223333\", version: 1, cancel_inputs: [\"Off\"]] extern block E {in On; in Off;} }"
        "graph B { @[guid: \vguid\"11111111-22223333\", version: 1, cancel_inputs: [\"On\"]]"
        "extern block E {in On; in Off;} }}", "their cancel inputs"),
    OK("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [{domain: \"ui\", access: \"write\"}],"
       "cancel_inputs: [\"Stop\"]] extern block Custom {in Run; in Stop;}"
       SCRIPT "in go; node a: Custom; node b: Custom; go -> [a.Stop, b.Run];}"),
    BAD("@[guid: guid\"11111111-22223333\", version: 1, host_effects: [{domain: \"ui\", access: \"write\"}],"
        "cancel_inputs: [\"Stop\"]] extern block Custom {in Run; in Stop;}"
        SCRIPT "in go; node a: Custom; node b: Custom; go -> [a.Run, \vb.Run];}", "interface state"),
    /* Static len() and strict record override { Base with field: val }. */
    OK("const Items=[10,20,30]; const Empty=[];"
       "const Base={mass:2,friction:0.4,surface:\"Wood\",extra:none};"
       "const Heavy={Base with mass:4.5,friction:0,extra:object(\"Box\")};"
       SCRIPT "local n:int=len(Items); local z:int=len(Empty);"
       "local m:float=Heavy.mass; local f:float=Heavy.friction; local s:str=Heavy.surface;}"),
    BAD("const Bad=len(\v42);" SCRIPT "local n:int=Bad;}", "len takes a list"),
    BAD("const Bad=\vlen([1],[2]);" SCRIPT "local n:int=Bad;}", "one unnamed argument"),
    BAD("const Bad={\v42 with a:1};" SCRIPT "local n:int=Bad.a;}", "record value before 'with'"),
    BAD("const Base={mass:2.0}; const Bad={Base with \vfriciton:0.8};"
        SCRIPT "local m:float=Bad.mass;}", "No record field 'friciton'"),
    BAD("const Base={mass:2.0}; const Bad={Base with mass:\v\"heavy\"};"
        SCRIPT "local m:float=Bad.mass;}", "Incompatible override value"),
    /* Role Banks across block, inline block, generic block, graph, and bundle[]. */
    OK("@[guid:guid\"15151652-aeefffd5\",version:65536,variable:[\"pin\"],creates:[\"pin\",\"pout\"],host_effects:[]]"
       "extern block Copy {in In; out Out; pin \"pIn 0\":int; pout \"pOut 0\":int;}"
       "bundle Lane {read src:int; write dst:int;}"
       "inline block PipeLanes(bundle lanes[]:Lane, source go, sink done) {"
       "const n:int=len(lanes);"
       "generate step for i in 0..n {"
       "node c:Copy with {pin \"pIn 0\":int from lanes[i].src; pout \"pOut 0\":int writes lanes[i].dst;}}"
       "go->step[0].c.In;"
       "generate links for i in 0..(n-1) {step[i].c.Out->step[i+1].c.In;}"
       "step[n-1].c.Out->done;}"
       "block ForwardAll<T>(read ins[]:T, write outs[2]:T) {"
       "in go; out done; const outCount:int=len(outs);"
       "node c0:Copy with {pin \"pIn 0\":T from ins[0]; pout \"pOut 0\":T writes outs[0];}"
       "node c1:Copy with {pin \"pIn 0\":T from ins[outCount-1]; pout \"pOut 0\":T writes outs[1];}"
       "go->c0.In; c0.Out->c1.In; c1.Out->done;}"
       "block BumpAll(inout slots[]:int) {"
       "in go; out done;"
       "node fwd:ForwardAll(ins:slots, outs:write slots);"
       "go->fwd.go; fwd.done->done;}"
       SCRIPT "in start; out finish;"
       "local a:int=1; local b:int=2; local x:int=0; local y:int=0;"
       "bundle l0:Lane={src:a,dst:write x};"
       "inline p:PipeLanes(lanes:[l0,{src:b,dst:write y}],go:start,done:mid.go);"
       "node mid:BumpAll(slots:[inout x,inout y]);"
       "mid.done->finish;}"),
    /* Dynamic generate + add pin (expr) inside node ... with { ... }. */
    OK("@[guid:guid\"15151652-aeefffd5\",version:65536,creates:[\"pin\"],host_effects:[]]"
       "extern block MultiPin {in In; out Out; pin \"pIn 0\":int;}"
       "block UseMulti(read vals[]:int) {"
       "in go; out done;"
       "node m:MultiPin with {"
       "pin \"pIn 0\":int from vals[0];"
       "generate extra for i in 1..len(vals) {add pin (\"pIn \"+str(i)):int from vals[i];}}"
       "go->m.In; m.Out->done;}"
       SCRIPT "local v0:int=1; local v1:int=2; local v2:int=3; node u:UseMulti(vals:[v0,v1,v2]);}"),
    /* Role Bank negative invariants. */
    BAD("block B(read ins[]:int) {local x:int=ins[\v2];}"
        SCRIPT "local a:int=1; local b:int=2; node n:B(ins:[a,b]);}", "out of bounds"),
    BAD("block B(read ins[]:int) {local x:int=ins[\v-1];}"
        SCRIPT "local a:int=1; node n:B(ins:[a]);}", "out of bounds"),
    BAD("block B(read ins[]:int) {in go; reg idx:int=0; on go as h {let v=ins[\vidx];}}"
        SCRIPT "local a:int=1; node n:B(ins:[a]);}", "not a constant"),
    BAD("block B(read ins[]:int) {const k:int=\vins;}"
        SCRIPT "local a:int=1; node n:B(ins:[a]);}", "dependency bank"),
    BAD("block B(read ins:int) {local x:int=\vins[0];}"
        SCRIPT "local a:int=1; node n:B(ins:a);}", "single dependency"),
    BAD("@[guid:guid\"15151652-aeefffd5\",version:65536,host_effects:[]]"
        "extern block Copy {in In; out Out; pin \"pIn 0\":int; pout \"pOut 0\":int;}"
        "block B(write outs[]:int) {node c:Copy with {pin \"pIn 0\":int=1; pout \"pOut 0\":int writes outs[0];}}"
        SCRIPT "local a:int=0; local b:int=0; node n:B(outs:[write a,\vb]);}", "requires write binding"),
    {"@[guid:guid\"15151652-aeefffd5\",version:65536,host_effects:[]]"
     "extern block Copy {in In; out Out; pin \"pIn 0\":int; pout \"pOut 0\":int;}"
     "block B(write outs[]:int) {node c:Copy with {pin \"pIn 0\":int=1; pout \"pOut 0\":int writes outs[0];}}"
     SCRIPT "local a:int=0; local b:int=0; node n:B(outs:\vwrite [a,b]);}",
     "E_FLOW_SYNTAX", "on each element of '[...]'"},
    BAD("@[guid:guid\"15151652-aeefffd5\",version:65536,host_effects:[]]"
        "extern block Copy {in In; out Out; pin \"pIn 0\":int; pout \"pOut 0\":int;}"
        "block B(inout slots[]:int) {node c:Copy with {pin \"pIn 0\":int from slots[0]; pout \"pOut 0\":int writes slots[0];}}"
        SCRIPT "local a:int=0; local b:int=0; node n:B(slots:[\va,inout b]);}", "requires inout binding"),
    BAD("block B(read ins[3]:int) {local x:int=ins[0];}"
        SCRIPT "local a:int=1; local b:int=2; \vnode n:B(ins:[a,b]);}", "expects 3 elements, got 2"),
    {"block B(write outs[]:int) {local x:int=\vouts[0];}"
     SCRIPT "local a:int=1; node n:B(outs:[write a]);}",
     "E_FLOW_NAME", "write-only"},
    {"@[guid:guid\"15151652-aeefffd5\",version:65536,host_effects:[]]"
     "extern block Copy {in In; out Out; pin \"pIn 0\":int; pout \"pOut 0\":int;}"
     "block B(read ins[]:int) {node c:Copy with {pin \"pIn 0\":int=1; pout \"pOut 0\":int writes \vins[0];}}"
     SCRIPT "local a:int=1; node n:B(ins:[a]);}",
     "E_FLOW_NAME", "read-only"},
    /* Concurrent writes to aliased elements [write a, write a] trigger pulse conflict checking. */
    BAD("@[guid:guid\"15151652-aeefffd5\",version:65536,host_effects:[]]"
        "extern block Copy {in In; out Out; pin \"pIn 0\":int; pout \"pOut 0\":int;}"
        "block DualWrite(write outs[2]:int) {"
        "in go;"
        "node c0:Copy with {pin \"pIn 0\":int=1; pout \"pOut 0\":int writes outs[0];}"
        "node c1:Copy with {pin \"pIn 0\":int=2; pout \"pOut 0\":int writes outs[1];}"
        "go->[c0.In,\vc1.In];}"
        SCRIPT "in go; local a:int=0; node d:DualWrite(outs:[write a,write a]); go->d.go;}",
        "via outs[0] -> a and 'c1' via outs[1] -> a"),
    /* Structural blocks accept float parameters; behavior blocks still reject unspecialized float. */
    OK("block Scale(gain:float=0.5) {local g:float=gain;}"
       SCRIPT "node s:Scale(gain:1.25); node d:Scale;}"),
    BAD("block BadBehavior(gain:\vfloat=0.5) {in go; reg count:int=0; on go as h {count=count+1;}}"
        SCRIPT "node b:BadBehavior;}", "A block parameter is int, bool, string or time"),
};

static const sample_t managed[] = {
    BAD(EDIT "generate empty for i in 0..0 {graph G{pin x:int=\vunknown;}}}", "not a constant"),
    RTL(EDIT "graph G {in A; on A as go{let p=\vGetPosition(3);}}}", "Unknown operation 'GetPosition'"),
    OK(BASE EDIT "ref p:parameter<int>=parameter(\"file_id\":2); graph G {local v:int=p;}}"),
    OK(EDIT REFS "ref old:edge=edge(a.out[0],b.in[0],current_delay:-32768,initial_delay:32767);"
                 "delete old; graph G {in A; out B; A->B;} a.out[0]->G.in[0];"
                 "G.out[0]->b.in[0];}"),
    OK(BASE EDIT "ref p:parameter<int>=parameter(file_id:2); graph G {local v:int=p;}}"),
    BAD(EDIT "\vref p:parameter<int>=parameter(file_id:2);}", "origin base_sha256"),
    BAD(BASE EDIT "ref p:parameter<int>=parameter(file_id:2); graph G {local v:bool=\vp;}}",
        "exact type GUID"),
    OK(EDIT REFS "ref e:edge=edge(a.out[0],b.in[0]);}"),
    {EDIT REFS "ref e:edge=edge(a.out[0],b.in[0],initial_delay:0,\vinitial_delay:0);}",
     "E_FLOW_SYNTAX", "repeated edge assertion"},
    {EDIT REFS "ref e:edge=edge(a.out[0],b.in[0],initial_delay:\v32768,current_delay:0); delete e;}", "E_FLOW_SYNTAX", "signed 16-bit"},
    {EDIT REFS "ref e:edge=edge(\va.in[0],b.in[0],initial_delay:1,current_delay:2); delete e;}", "E_FLOW_SYNTAX", "pulse out"},
    BAD(EDIT "ref a:graph=path([\"G\",\"A\"]); ref b:graph=path([\"H\",\"B\"]);"
             "ref e:edge=\vedge(a.out[0],b.in[0],initial_delay:0,current_delay:0);}", "same parent"),
    BAD(EDIT REFS "delete a; \vdelete a;}", "deleted twice"),
    BAD(EDIT "graph G {} \vdelete G;}", "saved reference"),
    OK(EDIT REFS "graph G {in A; in B; out C; out D;} a.out[0]->G.in[\"B\"];"
                 "G.out[1]->b.in[0];}"),
    BAD(EDIT REFS "graph G {in A;} a.out[0]->\vG.in[1];}", "out-of-range pulse input"),
    BAD(EDIT REFS "graph G {out B;} \vG.out[\"missing\"]->b.in[0];}", "out-of-range pulse output"),
    BAD(EDIT "graph G {pin a:int from \vb; pin b:int from a;}}", "cyclic parameter"),
    BAD(EDIT "graph G {graph N {pin p:bool;} expose N.pin[0] as pin x from \vw; wire w:int=1;}}", "of a type derived from it"),
};

static const sample_t anchored[] = {
    OK("overlay A for object(\"x\"){set rows[0][0]=1;set rows[0][1]=2;}"),
    OK(BASE "overlay M for document(){set files=[];set plugins=[];}"),
    BAD("overlay A for object(\"x\"){set rows[0][0]=1;set \vrows=[];}", "overlapping"),
    BAD("overlay A for object(\"x\"){set local_position=vec3(0,0,0);}"
        "overlay B for object(\"x\"){set \vworld_matrix[1]=0;}", "overlapping"),
    BAD("overlay A for object(\"x\"){set value=1;set \vreference=none;}", "overlapping"),
    BAD("overlay A for object(\"x\"){set member(\"a\").initial_position=vec3(0,0,0);"
        "set \vmember(\"a\").initial_condition=none;}", "overlapping"),
    BAD("overlay A for object(\"x\"){set \vid=2;}", "immutable"),
    BAD("overlay A for object(\"x\"){set members=\v[object(file_id:2)];}", "base_sha256"),
    BAD("overlay A for \vobject(file_id:2){delete;}", "base_sha256"),
    BAD(BASE "overlay A for object(file_id:2){delete;}" BASE
        "overlay B for object(file_id:2){set \vname=\"x\";}", "edit and delete"),
    BAD(BASE "overlay A for document(){set \vformat=8;}", "writable document fields"),
    BAD(BASE "overlay A for manager(guid\"12345678-12345678\"){set chunk=bytes\"01\";}"
        BASE "overlay B for document(){set \vmanagers=[];}", "overlapping manager"),
    RTL(EVENTS "in A; on A as go{let p=\vGetPosition(3);}}", "Unknown operation 'GetPosition'"),
    OK(SAVED SCRIPT "in A; out B; @[file_id:2] link L=A->B {current_delay:-2, initial_delay:5};}"),
    OK(SAVED SCRIPT "pin a:int; pin b:int; link a->b; link b->a;}"),
    OK(SAVED SCRIPT "raw self={}; raw behavior n={};}"),
    OK(EVENTS "in A; out Done; on A as go{emit Done;}}"),
    OK(EVENTS "in A; pout v:int; on A as go{v=Twice(3);}} operation Twice {(n:int)->int=n+n;}"),
    RTL(EVENTS "in A; pout v:int; on A as go{v=\vTwice(true);}} operation Twice {(n:int)->int=n+n;}",
        "No overload of 'Twice'"),
    OK(REGION "in A; out Done; on A as go{emit Done;}}}"),
    BAD(SAVED SCRIPT "@[file_id:2] graph G { @[file_id:2] in \vA; }}", "file_id 2"),
    BAD(SAVED SCRIPT "in A; out B; \v@[file_id:1] link L=A->B {current_delay:0, initial_delay:5};}",
        "file_id 1"),
    BAD(SAVED SCRIPT "} @[file_id:2,base_sha256:"
        "\v\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"] "
        "script T {}", "base_sha256"),
    BAD(SAVED SCRIPT "graph G {pin p:bool;} local x:int; \vlink x->G.pin[0];}", "of a type derived from it"),
    BAD(SAVED SCRIPT "raw behavior n={}; pin p:int; local x:bool; \vlink x->p;}", "of a type derived from it"),
    BAD(SAVED SCRIPT "in A; out B; \vlink B->A;}", "wrong pulse direction"),
    BAD(SAVED SCRIPT "graph G {pin p:int;} expose \vG.pin[1] as pin x;}", "missing or ambiguous"),
    BAD(REGION "local x:int=\vfalse;}}", "int32"),
    BAD(REGION "\vdelete x;}}", "graph body"),
    RTL(EVENTS "in A; out Done; on A as go{\vx=1;}}", "not a register"),
    RTL(REGION "in A; out Done; on A as go{\vx=1;}}}", "not a register"),
};

/* The marker precedes the first offending token. A syntax failure must
 * never satisfy a semantic negative test. Exercise quiet mode as well. */
static int check(sample_t test)
{
    const char *mark = strchr(test.source, '\v');
    size_t line = 1, column = 1;
    char *text = malloc(strlen(test.source) + 1);
    if (!text)
        return 1;
    strcpy(text, test.source);
    if (mark) {
        for (const char *p = test.source; p < mark; ++p)
            if (*p == '\n') {
                ++line;
                column = 1;
            } else
                ++column;
        strcpy(text + (mark - test.source), mark + 1);
    }
    nmf_source_t source = {"semantic.nmf", text, strlen(text)};
    nmf_diagnostic_t d = {0};
    nmf_ast_t *tree = NULL;
    nmf_program_t *program = NULL;
    bool syntax = test.code && !strcmp(test.code, "E_FLOW_SYNTAX");
    int ok = nmf_ast_parse(text, source.size, &tree, &d) == (syntax ? NMF_INVALID_SOURCE : NMF_OK);
    nmf_diagnostic_release(&d);
    nmf_ast_destroy(tree);
    nmf_status_t expected = test.code ? NMF_INVALID_SOURCE : NMF_OK;
    ok = ok && nmf_program_analyze(&source, 1, test_libraries(), &program, &d) == expected;
    if (test.code)
        ok = ok && mark && !program && d.status == expected && d.path &&
             !strcmp(d.path, source.path) && d.line == line && d.column == column &&
             d.detail && strstr(d.detail, test.code) && strstr(d.detail, test.reason);
    else
        ok = ok && program;
    nmf_program_destroy(program);
    if (!ok)
        fprintf(stderr, "%s\nExpected %s at %zu:%zu, got %s\n", text,
                test.reason ? test.reason : "success", line, column, d.detail ? d.detail : "success");
    nmf_diagnostic_release(&d);
    program = NULL;
    ok = ok && nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == expected;
    nmf_program_destroy(program);
    free(text);
    return !ok;
}

/* Analyze source alone, without the base document or companion mapping. */
static int analyze_file(const char *path)
{
    char *text;
    size_t size;
    if (!read_file(path, &text, &size))
        return 2;
    nmf_source_t source = {"export.nmf", text, size};
    nmf_diagnostic_t d = {0};
    nmf_program_t *program = NULL;
    nmf_status_t status = nmf_program_analyze(&source, 1, test_libraries(), &program, &d);
    if (status != NMF_OK)
        fprintf(stderr, "%s: %s\n", path, d.detail ? d.detail : nmf_status_name(status));
    nmf_diagnostic_release(&d);
    nmf_program_destroy(program);
    free(text);
    return status != NMF_OK;
}

/* Adding an unused declaration switches frontend paths. It may not
 * silently change acceptance, public slots or behavior structure. */
static bool same_behaviors(const nmf_program_t *a, const nmf_program_t *b)
{
    if (nmf_program_behavior_count(a) != nmf_program_behavior_count(b))
        return false;
    for (size_t i = 0; i < nmf_program_behavior_count(a); ++i) {
        nmf_behavior_info_t x, y;
        nmf_behavior_describe(nmf_program_behavior(a, i), &x);
        nmf_behavior_describe(nmf_program_behavior(b, i), &y);
        if (strcmp(x.name ? x.name : "", y.name ? y.name : "") ||
            x.handlers != y.handlers || x.statements != y.statements ||
            x.start != y.start || x.stop != y.stop ||
            memcmp(x.slots, y.slots, sizeof(x.slots)) || memcmp(x.members, y.members, sizeof(x.members)))
            return false;
    }
    return true;
}

static int extensions(const char *list)
{
    static const char suffix[][64] = {
        "\noperation AuditUnused<AuditT>{(v:AuditT)->AuditT=v;}\n", "\nvariant AuditOnlyBox {Value(int);}\n"};
    char *paths;
    size_t length, total = 0, accepted = 0, failed = 0;
    if (!read_file(list, &paths, &length))
        return 2;
    for (char *p = strtok(paths, "\r\n"); p; p = strtok(NULL, "\r\n")) {
        char *text;
        size_t size;
        if (!read_file(p, &text, &size)) {
            free(paths);
            return 2;
        }
        char *combined = malloc(size + sizeof(suffix[0]));
        if (!combined) {
            free(text);
            free(paths);
            return 2;
        }
        memcpy(combined, text, size);
        nmf_source_t source = {"main.nmf", text, size};
        nmf_program_t *base = NULL;
        nmf_status_t status = nmf_program_analyze(&source, 1, test_libraries(), &base, NULL);
        total++;
        accepted += status == NMF_OK;
        for (size_t i = 0; i < sizeof(suffix) / sizeof(*suffix); i++) {
            strcpy(combined + size, suffix[i]);
            nmf_source_t changed = {source.path, combined, size + strlen(suffix[i])};
            nmf_program_t *actual = NULL;
            nmf_diagnostic_t d = {0};
            nmf_status_t result = nmf_program_analyze(&changed, 1, test_libraries(), &actual, &d);
            if (status != result || (status == NMF_OK && !same_behaviors(base, actual))) {
                fprintf(stderr, "%s: %s changed by %s%s\n", p, nmf_status_name(status), suffix[i],
                        d.detail ? d.detail : nmf_status_name(result));
                ++failed;
            }
            nmf_diagnostic_release(&d);
            nmf_program_destroy(actual);
        }
        nmf_program_destroy(base);
        free(combined);
        free(text);
    }
    free(paths);
    printf("%zu sources (%zu accepted), two extensions each, %zu differences\n", total, accepted, failed);
    return !accepted || failed;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "extensions"))
        return extensions(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "analyze"))
        return analyze_file(argv[2]);
    if (argc != 2)
        return 2;
    static const struct {
        const char *name;
        const sample_t *cases;
        size_t count;
    } suites[] = {
        {"standalone", standalone, sizeof(standalone) / sizeof(*standalone)},
        {"managed", managed, sizeof(managed) / sizeof(*managed)},
        {"anchored", anchored, sizeof(anchored) / sizeof(*anchored)},
    };
    for (size_t i = 0; i < sizeof(suites) / sizeof(*suites); ++i) {
        if (strcmp(argv[1], suites[i].name))
            continue;
        int failures = 0;
        for (size_t j = 0; j < suites[i].count; ++j)
            failures += check(suites[i].cases[j]);
        printf("%s: %zu cases, %d failures\n", argv[1], suites[i].count, failures);
        return failures != 0;
    }
    return 2;
}
