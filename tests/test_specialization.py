"""Compile closed specializations and check diagnostics against the real frontend."""
from pathlib import Path
from tempfile import TemporaryDirectory
import json
import re
import subprocess
import sys

CLI, LIB, DATA, SCENARIOS, *RUNTIME = sys.argv[1:]


def cli(*args, reject=None):
    proc = subprocess.run([CLI, "--library", LIB, "--data-dir", DATA, *args],
                          text=True, capture_output=True)
    if reject is None:
        assert proc.returncode == 0, (args, proc.stderr)
    else:
        assert proc.returncode and reject in proc.stderr, (reject, proc.stderr)
        if reject != "PRECONDITION":
            assert re.search(r"\d+:\d+", proc.stderr), proc.stderr


def compile_source(folder, name, source, reject=None):
    path = folder / (name + ".nmf")
    graph = path.with_suffix(".nms")
    path.write_text(source)
    cli("compile", "--new", path, "-o", graph, reject=reject)
    return graph


KEEP = """operation Keep<T> { (x:T) -> T = x; }
block Register<T>(initial:T) where CaptureValue<T>, LocalStore<T> {
    in Start; in Stop; in Run;
    pin value:T; pout current:T;
    lifecycle(start:Start, stop:Stop);
    reg saved:T = initial;
    on Run as run { saved = Keep(value); current = saved; }
}
"""

SCORE = """operation Choose<T> { (test:bool, yes:T, no:T) -> T = test ? yes : no; }
operation Larger<T> where Ordered<T> { (a:T,b:T) -> T = a > b ? a : b; }
script Score {
    in Run; pin points:int = 0; pout result:int = 0;
    on Run as run {
        let best = Larger(points,10);
        result = Choose::<int>(best > 20,best,0);
    }
}
"""

NOMINAL = """variant Maybe<T> { Empty(); Some(T); }
refine Percent = int[0..=100];
operation Clamp { (x:int) -> Percent = x < 0 ? 0 : (x > 100 ? 100 : x); }
operation ReadOr {
    (x:Maybe<int>, fallback:int) -> int = match (x) => {Empty()=>fallback; Some(v)=>v;};
}
script Test {
    in Start; in Stop; in Run;
    lifecycle(start:Start, stop:Stop);
    reg result:int = 0;
    on Run as run {
        let v:Percent = Clamp(200);
        let y = make Maybe<int>::Some(v);
        result = ReadOr(y,0);
    }
}
"""


JOINT = """variant Maybe<T> { Empty(); Some(T); }
operation NoneOf<T> { ()->Maybe<T> = make Maybe<T>::Empty(); }
operation Choose<T> { (b:bool,l:T,r:T)->T=b?l:r; }
script Main {
    in Start; in Stop; in Run;
    lifecycle(start:Start,stop:Stop);
    pin flag:bool=false;
    reg result:int=0;
    on Run as run {
        let choice=Choose(flag,NoneOf(),make Maybe<int>::Some(7));
        result=match(choice)=>{Empty()=>5;Some(v)=>v;};
    }
}
"""

PAYLOAD = """variant Maybe<T> { Empty(); Some(T); }
operation Wrap<T> { (x:T)->Maybe<T> = make Maybe<T>::Some(x); }
operation Ignore { (x:int)->int = match (make Maybe<int>::Some(1/x)) => { Empty()=>1; Some(_)=>7; }; }
script Main {
 in Start; in Stop; in Run; in Fail; in Skip; in Direct;
 lifecycle(start:Start, stop:Stop);
 reg result:int=2;
 reg divisor:int=0;
 order run < skip; order skip < fail; order fail < direct;
 on Run as run {
    let a = Wrap(4);
    let b = a;
    result = match (a) => { Some(v)=>v+v; Empty()=>1/divisor; };
 }
 on Skip as skip {
    result = divisor==0 ? 6 : match (make Maybe<int>::Some(1/divisor)) => { Some(_)=>9; Empty()=>4; };
 }
 on Fail as fail { result=Ignore(divisor); }
 on Direct as direct {
    result = match (make Maybe<int>::Some(1/divisor)) => { Some(_)=>9; Empty()=>4; };
 }
}
"""

PAYLOAD_STEPS = """visit 1 0 Start
visit 2 0 Run
expect reg result 8
expect fault no
visit 3 0 Skip
expect reg result 6
expect fault no
visit 4 0 Fail
expect fault yes
expect reg result 6
visit 5 0 Direct
expect fault yes
expect reg result 6
"""


def script(body):
    return "script Main { in Run; pin x:int=0; pout output:int=0; on Run as run {" + body + "} }\n"


def check_frontend(folder):
    def check(source, why=None):
        compile_source(folder, "case", source, why)

    language = folder / "language.nmf"
    def revision(name, source, reject=None):
        language.write_text(source)
        cli("--language", name, "compile", "--new", language,
            "-o", folder / "language.nms", reject=reject)

    identity = "operation Id<U> { (x:U)->U=x; }\n"
    revision("core", script("output=x;"))
    revision("core", identity + script("output=Id(x);"), "require --language")
    revision("generics", identity + script("output=Id(x);"))
    revision("generics", NOMINAL, "require --language values")
    revision("values", NOMINAL)
    (folder / "external.nmf").write_text("export " + identity)
    imported = 'import "./external.nmf" as Lib;' + script("output=Lib.Id(x);")
    revision("core", imported, "require --language")
    revision("generics", imported)
    chain = "".join(f"operation Depth{i}<T> {{ (x:T)->T=Depth{i-1}(x); }}" for i in range(1, 34))
    check(identity.replace("Id", "Depth0") + chain + script(""), "33 > 32")
    wrappers = identity + """operation Wrap<T> { (x:T)->T=Id(x); }
operation Explicit<T> { (x:T)->T=Id::<T>(x); }
"""
    check(wrappers + script("let flag = Explicit(true); output = flag ? Wrap(x) : 0;"))
    check(wrappers + script("output = Explicit::<bool>(true);"), "Incompatible")
    check(wrappers + script("output = Id::<int,bool>(1);"), "number")
    check(identity + script("output = Id::<>(1);"), "SYNTAX")
    check(identity + script("output = Id:: <int>(1);"), "SYNTAX")
    check("operation Bad<T> { (x:T)->bool=x; }" + script(""), "Incompatible")
    check("operation Bad<T,U> { (x:T,y:U)->T=x+y; }" + script(""), "identical")
    rem = "operation Rem<T> { (x:T,y:T)->T=x%y; }"
    check(rem + script("output = Rem(21,5);"))
    check(rem + script("let r = Rem(true,false);"), "constraint")
    check(SCORE.replace("Larger(points,10)", "Larger(true,false)"), "constraint")
    check(identity.replace("Id<U>", "Id<U> where Missing<U>") + script(""), "constraint")
    check(identity.replace("Id<U>", "Id<U> where Ordered<U>, Ordered<U>") + script(""), "Duplicate")
    check(KEEP.replace("Keep(value)", "true") + script(""), "Incompatible")
    check(identity.replace("=x;", "=Id(x);") + script(""), "Recursive")
    choose = SCORE.split("operation Larger")[0]
    maybe = choose + identity + """variant Maybe<T> { Empty(); Some(T); }
operation NoneOf<T> { ()->Maybe<T> = make Maybe<T>::Empty(); }
operation ReadOr { (v:Maybe<int>)->int = match (v) => { Empty()=>0; Some(k)=>k; }; }
operation Deep { (v:Maybe<Maybe<int>>)->int = match (v) => { Empty()=>1; Some(k)=>ReadOr(k); }; }
"""
    check(maybe + script("output=ReadOr(NoneOf());"))
    check(maybe + script("output=Deep(Id(NoneOf()));"))
    bounded = maybe + """refine Small=int[0..=5];
operation Wrap<T>{(x:T)->Maybe<T>=make Maybe<T>::Some(x);}
operation Use{(x:Maybe<Small>)->int=match(x)=>{Empty()=>0;Some(v)=>v;};}
"""
    check(bounded + script("output=Use(Wrap(5));"))
    check(bounded + script("output=Use(Wrap(6));"), "Cannot prove")
    logical = "operation Logical<T>{(x:T)->bool=!x || (x && true);}"
    check(logical + script("let b=Logical(false);"))
    check(logical + script("let b=Logical(1);"), "constraint")
    check(logical.replace("!x || (x && true)", "x") + script(""), "Incompatible")
    check(logical.replace("x && true", "x%x == x") + script(""), "constraint")
    for a, b in [("NoneOf()", "make Maybe<int>::Some(x)"), ("Id(NoneOf())", "NoneOf::<int>()")]:
        for args in (a + "," + b, b + "," + a):
            check(maybe + script(f"let r=Choose(true,{args}); output=ReadOr(r);"))
    check(maybe + script("let r=Choose(true,NoneOf(),NoneOf());"), "Undetermined")
    check(maybe + script("output=ReadOr(NoneOf::<bool>());"), "Incompatible")
    check(maybe + """operation Inspect {
        (v:Maybe<int>)->int=0; (v:Maybe<bool>)->int=1;
    }""" + script("output=Inspect(NoneOf());"), "Ambiguous")
    joint = choose + """operation L { ()->int=1; ()->bool=true; }
operation R { ()->int=2; ()->time=2ms; }
"""
    for args in ("L(),R()", "R(),L()"):
        check(joint + script(f"let r = Choose(true,{args}); output=r;"))
        check(joint.replace("time=2ms", "bool=true") + script(f"let r = Choose(true,{args});"), "Ambiguous")
    check(joint + script("let r=Choose(true,x,true);"), "Incompatible")
    concrete = """operation L { ()->int=1; ()->bool=true; }
operation Pick { (x:int,y:int)->int=x; (x:bool,y:bool)->bool=y; }
"""
    revision("core", concrete + script("let n=Pick(L(),1);"), "ambiguous")
    for args in ("1,L()", "L(),1"):
        revision("generics", concrete + script(f"let n=Pick({args});"))
    # Pairwise support does not imply a simultaneous assignment on an odd cycle.
    odd = """variant Edge<A,B> { Pair(A,B); }
operation Diff { ()->Edge<int,bool>=make Edge<int,bool>::Pair(1,true);
                 ()->Edge<bool,int>=make Edge<bool,int>::Pair(false,0); }
operation Triangle<A,B,C> { (a:Edge<A,B>,b:Edge<B,C>,c:Edge<C,A>)->int=1; }
"""
    check(odd + script("output=Triangle(Diff(),Diff(),Diff());"), "Conflicting")
    params = [f"T{i}" for i in range(16)]
    # Even the last argument must prune the first overloaded call.
    for order in ("ab", "ba"):
        pairs = [(f"{name}{i}:{ty}", "L()" if name == "a" else "x")
                 for name in order for i, ty in enumerate(params)]
        formals, actual = (",".join(items) for items in zip(*pairs))
        many = concrete + f"operation Many<{','.join(params)}> {{ ({formals})->int=1; }}"
        check(many + script(f"output=Many({actual});"))
    formals = ",".join(f"x{i}:{t}" for i,t in enumerate(params))
    budget = concrete + f"operation Many<{','.join(params)}> {{ ({formals},y:bool)->bool=y; }}"
    check(budget + script("let n=Many(" + "L(),"*16 + "0);"), "65537 > 65536")
    check("operation F<T> { (x:int)->int=x; }" + script("let y=F(x);"), "Unused")
    check("operation F<T> { (x:int)->int=x; (x:T,y:T)->T=x; }" + script("let y=F(x);"), "Unused")
    # Declaration validity is independent of which overload is called.
    for source in (
        "operation F<T> { (x:int)->int=x; (x:T,y:T)->T=x; }",
        "operation F<T> { (x:int)->int=x; (x:T,y:T)->T=x; }" + script("output=F::<Bogus>(1);"),
    ):
        check(source + script("") if "script" not in source else source, "Unused")
    for name in ("int", "float", "str", "bool", "time", "vec3"):
        check(f"block B<{name}>{{pin v:{name};}} script S=B<int>;", "shadowing")
        check(f"operation F<{name}>{{(x:{name})->{name}=x;}}" + script(""), "shadowing")
    for ty in ("Foo.int", "file.Missing", "Unknown"):
        why = "unknown module alias" if ty == "Foo.int" else "no declaration" if ty.startswith("file.") else "Unknown"
        check(identity + script(f"output=Id::<{ty}>(1);"), why)
        check(f"block B<T>{{pin v:T;}} script S=B<{ty}>;", why)
    block = "block B<T>(x:T=0) { pin value:T=x; } script Main = "
    for tail in ("B;", "B<bool>(x:true);", "B(x:true);"):
        check(block + tail)
    check(block + "B<bool>;", "bool")
    sink = "block Sink<T> { pin value:T; } script Main { node s:Sink"
    check(sink + " with { pin value:int=3; } }")
    check(sink + " { pin value:int=3; } }")
    check(sink + " with { pin[0]:int=3; } }")
    check("block Op<T> { pin val:T; } script S {node n:Op<int>;}")
    native = "block Sink<T> {pin value:T;} script S {local x:int;local y:int;node n:Op"
    compact = compile_source(folder, "compact", native + "(x+1) writes y;}")
    expanded = compile_source(folder, "expanded", native +
        "<Addition> with {pin p1:int=x;pin p2:int=1;pout res:int writes y;}}")
    assert compact.read_bytes() == expanded.read_bytes()
    for attribute, external in (("compatible_class:T", "block X {}"), ("derives:T, size:4", "type X;")):
        check('block Bad<T> { @[guid:guid"12345678-12345678", ' + attribute +
              '] extern ' + external + ' }' + script(""), "captures")
    check(sink + "<bool> with { pin value:int=3; } }", "Conflicting")
    check(sink + " with { pin value=3; } }", "Undetermined")
    check(sink + "; pin x:int; link x -> s.pin[0]; }", "Undetermined")
    mix = "block Mix<T>(x:T=0,y:T=1.5) { pin p:T=x; } script Main=Mix"
    for actual in ("", "(x:0,y:1.5)", "(y:1.5,x:0)"):
        check(mix + actual + ";")
    check(mix + "<int>;", "int")
    for default in ("!1", "1&&3", "1?true:false", "true?false:1", "-true"):
        check(block.replace("x:T=0", "x:T=" + default) + "B<bool>(x:true);", "default")
    for statement, why in (("let a=missing;", "Unknown value"), ("call missing();", "Unknown call"),
                           ("let a=Missing(v);", "Unknown operation"), ("call v();", "Unknown call"),
                           ("v=v;", "assignment target"), ("emit Run;", "Unknown emit"),
                           ("after missing(1);", "Unknown timer"), ("cancel missing;", "Unknown timer"),
                           ("emit Missing;", "Unknown emit"), ("missing=1;", "assignment target"),
                           ("let a=1; let a=2;", "Duplicate")):
        check("block B<T>{pin v:T; in Run; on Run as go {" + statement + "}}" + script(""), why)
    check("block B<T>{pin v:T; in Start; in Stop; out Tick; lifecycle(start:Start,stop:Stop); "
          "on frame as go {emit Tick;}} script Main=B<int>;")
    check("block B<T>{pin v:T; in A; on any(A,Missing) as go {}}" + script(""), "Unknown handler")
    check("block B<T>{pin v:T; on Missing as go {}}" + script(""), "Unknown handler")
    # No instance exists to catch these after erasure.
    check("block Unused{wire w:int=true+false;}" + script(""), "signature")
    check("block Unused{wire w:int=missing;}" + script(""), "not declared")
    check("block Unused{wire w:int=1/0;}" + script(""))  # type checking does not run a wire
    template = "block Unused<T>{pin v:T;"
    for item, why in (
        ("in A; in A;", "Duplicate graph"),
        ("in A; flow A -> Missing;", "Unknown graph endpoint"),
        ("in A; out B; flow B -> A;", "correct direction"),
        ("in A; out B; link A -> missing.in[0];", "Unknown graph endpoint"),
        ("pin a:int; pin b:bool; link a -> b;", "Incompatible link"),
        ("in Go; pin a:int; link Go -> a;", "pulse and a data"),
        ("in Go; lifecycle(start:Go,stop:Missing);", "Unknown graph endpoint"),
        ("node n:UnknownPrototype;", "Unknown block"),
        ("node n:Op(missing+1) as result;", "Unknown value"),
        ("block Inner{in A; flow A -> Missing;}", "Unknown graph endpoint"),
        ("generate g for i in 0..missing {in A;}", "Unknown value"),
        ("generate g for i in 0..0 {wire w:int=missing;}", "Unknown value"),
        ("pin bad:int=Missing();", "Unknown constructor"),
        ("in A;on A as a{after t(1);}timer t(x:int):frames{}", "named timer arguments"),
        ("in A;on A as a{after t(1,x:3);}timer t(y:int):frames{}", "Unknown timer parameter"),
        ("in A;on A as a{after t(1,x:3,x:4);}timer t(x:int,y:int):frames{}", "Duplicate timer argument"),
        ("on missing.out[0] as go {}", "Unknown child"),
        ("in Go; on Go as go {let x=missing.foo;}", "Unknown value path"),
        ("wire bad:int=missing+1;", "Unknown value"),
        ("wire bad:int=true+false;", "operator signature"),
        ("pin bad:int=missing;", "Unknown value"),
        ("local bad:int=false;", "Incompatible"),
        ("wire bad:int=Id::<int>(1);", "Only handler values"),
    ):
        check(template + item + "}" + script(""), why)
    check(template + "in A; out B; flow A -> B; wire add:T=v+v;}" + script(""))
    check(template + "in A;on A as a{after t(1,x:v);}timer t(x:T):frames{} }" + script(""))
    check(template + "wire add:T=v+v;} script S=Unused<bool>;", "constraint")
    check(template + "node n:Op(v+v) as sum; wire w:T=sum;}" + script(""))
    check(template + "node n:Op<Addition> with {pin p1:int=2;pin p2:int=3;pout res:int as sum;}"
          "wire w:int=sum;}" + script(""))
    check("block B<T>{pin v:T; node next:B<T>;}" + script(""), "Recursive")
    check("block A<T>{pin v:T; node b:B<T>;} block B<T>{pin v:T; node a:A<T>;}" + script(""), "Recursive")
    check(block.replace("x:T=0", "x:T=missing") + "B(x:true);", "default")
    check(block.replace("x:T=0", "x:T=true+false") + "B(x:true);", "default")
    check("block D<T>(x:T,y:T=x+x){pin value:T=y;} script Main=D<bool>(x:true,y:false);")
    check('block D<T>(x:T,y:T=x+x){pin value:T=y;} script Main=D<str>(x:"a");')
    check("block Bad<T> { extern block X { pin p:T; } }" + script(""), "captures")
    check("block Bad<T> { block Inner { pin p:T; } @[guid:guid\"12345678-12345678\"] block X { node v:Inner; } }" + script(""), "captures")
    check("block Bad<T> { pin p:int; }" + script(""), "Unused")
    check("block Bad<T>(T:T) { pin p:T; }" + script(""), "shadows")
    coverage = """operation Inner { (x:int)->int=x; (x:time)->time=x; }
operation Outer<T> where Ordered<T> { (x:T)->T=Inner(x); }
"""
    check(coverage + script("output=Outer(x);"))
    check(coverage.replace("time", "bool") + script(""), "No matching")
    check(coverage.replace("where Ordered<T>", "") + script(""), "No matching")
    for left, right in (("p", "7"), ("7", "p")):
        repeated = "block B<T>(x:T) {pin v:T=x;} script S { local p:int=7;" + (
            f"node a:B<int>(x:0) with {{pin v={left};}} node b:B<int>(x:0) with {{pin v={right};}} }}")
        graph = compile_source(folder, "shared", repeated)
        plain = repeated.replace("B<T>(x:T) {pin v:T", "B(x:int) {pin v:int").replace("B<int>", "B")
        assert graph.read_bytes() == compile_source(folder, "plain", plain).read_bytes()
    timed = """operation Pick { ()->int=3; ()->bool=true; }
script Timed { in Start; in Stop; in Go; lifecycle(start:Start,stop:Stop);
reg n:int; on Go as go { after job(2,v:Pick()); }
timer job(v:int):frames { n=v; } }"""
    for extension in ("", identity, "variant V { A(); }"):
        check(extension + timed)
    edge = """script Main { in Start; in Stop; lifecycle(start:Start,stop:Stop);
    reg n:int=0; out Done; on rise(Id(n)>0) as go {emit Done;} }"""
    check(identity + edge)
    check(identity + edge.replace("Id(n)>0", "Id::<bool>(n)"), "Incompatible")
    check("variant Extra{ B(); } operation Id{(v:int)->int=v;}" + edge)
    sync = (Path(__file__).parent / "scenarios/sync-calls.nmf").read_text()
    language.write_text(identity + sync.replace("actual: Actual", "actual: Id::<int>(Actual)"))
    cli("compile", "--new", language, "--target", "nmo-ext", "--profile", "libnmo-sync-v3",
        "-o", folder / "sync.nms")
    check(KEEP + "script A=Register<int>(initial:0); script B=Register(initial:false);")
    check("refine P=int[0..=1];" + block + "B<P>;", "Nominal block")
    check("refine P=int[0..=1];" + script("").replace("pin x:int", "pin x:P"), "native storage")


def check_values(folder):
    def check(source, why=None):
        compile_source(folder, "value", source, why)

    types = "refine P=int[0..=100]; refine H=int[0..=100];\n"
    split = types + "operation Split { (x:P)->bool=x>50; (x:int)->int=x+1; }\n"
    for value in ("101", "50", "x"):
        check(split + script(f"let r=Split({value});"), "Ambiguous")
    check(split + script("let y=x; if y>=0 && y<=100 { let r=Split(y); }"), "Ambiguous")
    check(split + script("let r:bool=Split(101);"), "Cannot prove")
    check(split + script("output=Split(101);"))
    check(types + script("let p:P=20; let h:H=p;"), "Incompatible")
    check(types + script("let p:P=20; let h:H=+p; output=h;"))
    check(types + script("let p:P=x<0?0:(x>100?100:x);"), "Cannot prove")
    check(types + script("let y=x; let p:P=y<0?0:(y>100?100:y); output=p;"))
    for loop in ("0..=100 step 2", "100..=0 step -2"):
        check(types + script(f"for i in {loop} {{ let p:P=i; output=p; }}"))
    check(types + script("for i in 0..=101 step 2 { let p:P=i; }"), "Cannot prove")
    # A guaranteed failure has no normal successor in every evaluation use.
    for action in ("output=x/z;", "if x/z==3 { let p:P=x; }",
                   "let _=true && x/z==3;", "let _=false || x/z==3;"):
        check(types + script("let z=0;" + action + "let p:P=x;"))
    # Unreachable code still resolves names and checks nominal identities.
    check(types + script("let z=0; output=x/z; let p:P=missing;"), "Incompatible")
    for escape in ("return;", "output=x/z;", "if x>0 {return;} else {output=x/z;}"):
        check(types + script("let z=0; let y=x; if y<0 || y>100 {" + escape + "} let p:P=y; output=p;"))
    check(types + script("let y=x; if y<0 || y>100 {if x>0{return;}} let p:P=y;"), "Cannot prove")
    check(types + script("let z=0; case x/z {1:{output=1;} default:{output=2;}} let p:P=x;"))
    for fallback, why in (("default:{return;}", None), ("", "Cannot prove")):
        check(types + script("let y=x; if y<0||y>100 {case x {1:{return;} " + fallback + "}} let p:P=y;"), why)
    for value, why in (("5", None), ("10*10", None), ("101", "Cannot prove")):
        check(types + script("let p:P=k;output=p;").replace("on Run", f"const k:int={value}; on Run"), why)
    for short in ("false && x/z==3", "true || x/z==3"):
        check(types + script(f"let z=0; let _={short}; let p:P=x;"), "Cannot prove")
    check(types + "operation Narrow { (x:P,y:int)->P=x<0 || y==50 ? y : 0; }" + script(""))
    check(types + "operation Bad { (x:int,y:int)->P=x<0 || y==50 ? y : 0; }" + script(""), "Cannot prove")
    check(types + "operation Dup { (x:P)->int=x; (x:H)->int=x; }" + script(""), "Duplicate erased")
    for statement in ("let v=2;output=v;", "for v in 0..1 {output=v;}"):
        check("variant Box { B(int); }" + script("let v=make Box::B(3);" + statement), "shadowed")
    check('variant Box { B(int); }' + script('let v=make "Box"::B(x); output=match(v)=>{B(n)=>n;};'))
    check(NOMINAL.replace("100 : x", "101 : x"), "Cannot prove")
    check(NOMINAL.replace("Empty()=>fallback;", ""), "Non-exhaustive")
    check(NOMINAL.replace("Some(v)=>v", "Some(x)=>x"), "shadowing")
    check(NOMINAL.replace("Some(v)=>v", "Empty()=>1"), "duplicate constructor")
    check(NOMINAL.replace("Some(v)=>v", "Some()=>0"), "arity")
    check(NOMINAL.replace("::Some(v)", "::Other(v)"), "constructor")
    check(NOMINAL.replace("::Some(v)", "::Some(value:v)"), "positional")
    check("refine int=int[1..=3];" + script(""), "built-in")
    for static in ("wire w:int", "pin p:int", "const c"):
        check("variant V { A(int); } script S {" + static +
              "=match(make V::A(1))=>{ A(x)=>x; };}", "Only handler values")
    check(NOMINAL.replace("Some(T);", "Some(Maybe<T>);"), "Recursive")
    check(NOMINAL.replace("0..=100", "100..=0"), "Empty")
    check(NOMINAL.replace("Some(T);", "Some(T); Some();"), "Duplicate constructor")


def check_scenario_extensions(folder):
    # Cover real catalog types, time arithmetic, native calls and profiles.
    scenarios = Path(__file__).parent / "scenarios"
    entry = folder / "scenario.nmf"
    graph = entry.with_suffix(".nms")
    for path in sorted(scenarios.glob("*.nmf")):
        profile = ("libnmo-wall-v1" if path.name.startswith("wall-") else
                   "libnmo-sync-v3" if path.stem == "sync-calls" else None)
        flags = ("--target", "nmo-ext", "--profile", profile) if profile else ()
        bound = path.stem in ("array-results", "early-exits", "entity-position")
        expected = None
        for suffix in ("", "variant ExtraBox { V(int); }", "operation ExtraId<T>{(v:T)->T=v;}"):
            entry.write_text(path.read_text() + "\n" + suffix)
            cli("compile", "--new", entry, "-o", graph, *flags,
                reject="without base bindings" if bound else None)
            if not bound:
                if expected is None:
                    expected = graph.read_bytes()
                assert graph.read_bytes() == expected, (path, suffix)


def independent_graph(graph):
    with TemporaryDirectory() as stage, TemporaryDirectory() as empty:
        exported = Path(stage) / "export.nmf"
        cli("decompile", "--objects", "--lift", graph, "-o", exported)
        text = exported.read_text()
        assert re.search(r"(?m)^script ", text)
        assert not re.search(r"(?m)^\s*(?:records\s*:|raw\s|// nmf raw sidecar)", text)
        assert not exported.with_suffix(".raw.nmf").exists()
        rebuilt = compile_source(Path(empty), "detached", text)
        assert rebuilt.read_bytes() == graph.read_bytes()


def check_execution(folder):
    manifest = []
    for name, program, action in (
        ("integer", KEEP+"script Main=Register<int>(initial:0);", "input value 7\nvisit 2 0 Run\nexpect reg saved 7"),
        ("boolean", KEEP+"script Main=Register(initial:false);", "input value 1\nvisit 2 0 Run\nexpect reg saved 1"),
        ("score", SCORE, "input points 31\nvisit 1 0 Run\nexpect saw publish result = 31\ninput points 5\nvisit 2 0 Run\nexpect saw publish result = 0"),
        ("nominal", NOMINAL, "visit 2 0 Run\nexpect reg result 100"),
        ("joint", JOINT, "visit 2 0 Run\nexpect reg result 7\ninput flag 1\nvisit 3 0 Run\nexpect reg result 5"),
    ):
        graph = compile_source(folder, name, program)
        scenario = folder / (name+".scn")
        start = "" if name == "score" else "visit 1 0 Start\n"
        scenario.write_text(start+action+"\nexpect fault no\n")
        manifest.append(str(scenario))
        if name in ("nominal", "joint"):
            independent_graph(graph)
            continue
        lifted = folder / (name+".lift.nmf")
        cli("decompile", "--lift", graph, "-o", lifted)
        text = lifted.read_text().split("\n", 1)[1]
        assert "on Run as" in text and "operation " in text and "$flow" not in text, text
        for suffix in ("plain", "renamed"):
            if suffix == "renamed":
                text = text.replace("arg_", "param_").replace("saved_", "temp_").replace("evaluate_", "apply_")
            target = name+suffix
            rebuilt = compile_source(folder, target, text)
            assert rebuilt.read_bytes() == graph.read_bytes(), text
            scn = rebuilt.with_suffix(".scn")
            scn.write_text(scenario.read_text())
            manifest.append(f"{scn}\t{scenario}")
    # Drive specialized subexpressions through the real host fixtures.
    scenarios = Path(__file__).parent / "scenarios"
    for name, replacements in (
        ("edge-batch-transition", (("fall(flag)", "fall(Id::<bool>(flag))"),)),
        ("sync-calls", (("actual: Actual", "actual: Id(Actual)"), ("expected: Expected", "expected: Id(Expected)"))),
        ("array-results", (("Energy[0]", "Energy[Id::<int>(0)]"),
                           ("points - 200", "Id(points) - 200"),
                           ("Points / Divisor", "Id(Points) / Id(Divisor)"))),
    ):
        original = scenarios / (name + ".scn")
        text = original.with_suffix(".nmf").read_text()
        for old, new in replacements:
            assert old in text
            text = text.replace(old, new)
        changed = folder / original.name
        changed.write_text(original.read_text())
        changed.with_suffix(".nmf").write_text("operation Id<T>{(v:T)->T=v;}\n" + text)
        manifest.append(str(changed))
    independent_graph(compile_source(folder, "payload", PAYLOAD))
    payload = folder / "payload.scn"
    payload.write_text(PAYLOAD_STEPS)
    manifest.append(str(payload))
    # Check hand-written expectations as well as leading and simplified steps.
    cases = folder / "models.list"
    cases.write_text("\n".join(row.split("\t")[0] for row in manifest)+"\n")
    subprocess.run([SCENARIOS, "update", cases], check=True)
    for row in manifest:
        if "\t" in row:
            lifted, original = row.split("\t")
            assert Path(lifted).with_suffix(".trace").read_bytes() == Path(original).with_suffix(".trace").read_bytes()
    if RUNTIME:
        cases = folder / "scenarios.list"
        cases.write_text("\n".join(manifest)+"\n")
        subprocess.run([RUNTIME[0], DATA, folder, cases], check=True)


def check_detached_update(graph, scenario):
    # Replaying an anchored assertion alone can pass even for a raw export.
    source = graph.with_suffix(".lift.nmf")
    cli("decompile", graph, "--lift", "-o", source)
    anchored = graph.with_suffix(".replay.nms")
    cli("compile", source, graph, "-o", anchored)
    assert anchored.read_bytes() == graph.read_bytes()
    header, text = source.read_text().split("\n", 1)
    assert header.startswith("// nmf raw sidecar sha256:")
    assert all(word not in text for word in ("$flow", "raw ", "file_id", "ref ", "@[")), text
    assert "update {" in text and "on Run as " in text, text
    assert "if true" not in text and "if false" not in text and not re.search(r"if [^{}]+\{\s*\}", text), text
    names = set(re.findall(r"\blet (\w+) =", text))
    names.update(re.findall(r"\b(arg_\d+):", text))
    assert names, text
    renamed = re.sub(r"\b\w+\b", lambda m: "renamed_" + m[0] if m[0] in names else m[0], text)
    assert text != renamed
    with TemporaryDirectory() as tmp:
        isolated = Path(tmp)
        cases = []
        for label, program in (("plain", text), ("renamed", renamed)):
            rebuilt = compile_source(isolated, label, program)
            run = rebuilt.with_suffix(".scn")
            run.write_text(scenario.read_text())
            cases.append(run)
        assert cases[0].with_suffix(".nms").read_bytes() == cases[1].with_suffix(".nms").read_bytes()
        # A second lift must also work after folded lanes have disappeared.
        again = isolated / "again.nmf"
        cli("decompile", "--lift", cases[0].with_suffix(".nms"), "-o", again)
        second = again.read_text().split("\n", 1)[1]
        assert "on Run as " in second and "$flow" not in second and "raw " not in second, second
        manifest = isolated / "update.list"
        manifest.write_text("".join(f"{run}\n" for run in cases))
        subprocess.run([SCENARIOS, "update", manifest], check=True)
        if RUNTIME:
            manifest.write_text("".join(f"{run}\t{scenario}\n" for run in cases))
            subprocess.run([RUNTIME[0], DATA, isolated, manifest], check=True)
    return text


def check_guarded_updates(folder):
    declarations = """variant V { A(int); }
variant Pair { Both(int,int); }
variant Maybe { Empty(); Some(int); }
variant Switch { Set(bool); }
operation Get { (v:V)->int=match(v)=>{A(n)=>n;}; }
script Core {
    in Start; in Stop; in Run; out Done;
    reg x:int=5; reg y:int=2;
    pin flag:bool=false; pin divisor:int=0; pout result:int=0;
    lifecycle(start:Start, stop:Stop);
    on Run as run { update {
"""
    guarded = "x=match(make V::A(x/divisor))=>{A(n)=>n;};"
    # Drive both choices, including a zero divisor on a suppressed path,
    # and re-enter after faults to expose any partial or stale writes.
    steps = ("visit 1 0 Start\nvisit 2 0 Run\ninput flag 1\nvisit 3 0 Run\n"
             "input divisor 2\nvisit 4 0 Run\ninput flag 0\nvisit 5 0 Run\n")
    for label, body in (
        ("operation", "x=Get(make V::A(y)); y=x;"),
        ("short", "if flag && divisor>0 {" + guarded + "} y=x;"),
        ("predicate", "if (match(make Switch::Set(flag))=>{Set(t)=>t;}) {x=y;} y=x;"),
        ("sparse", "if false {" + guarded + "} y=x; result=y;"),
        ("double", guarded + " y=x;} update {" + guarded + " y=x;"),
        ("conditional", "if flag {" + guarded + "} else {y=x;} result=y+1;"),
        ("last", "if flag {" + guarded + "} else {y=x;} y=y+1;"),
        ("compare", "if divisor!=0 {" + guarded + "} y=y+1;"),
        ("nested", "if flag {if divisor>0 {x=match(make V::A(y))=>{A(n)=>n;};}} y=y+1;"),
        ("single", "result=match(make V::A(y))=>{A(n)=>n;};"),
        ("publish", "result=match(make V::A(y))=>{A(n)=>n;}; y=x/divisor;"),
        ("overwrite", guarded + " x=y; y=x;"),
        ("choice", "x=match(make V::A(flag ? y : x/divisor))=>{A(n)=>n;}; y=x;"),
        ("tag", "x=match(flag ? make Maybe::Some(y) : make Maybe::Empty())=>"
                "{Some(n)=>n;Empty()=>x/divisor;}; y=x;"),
        ("pair", "x=match(make Pair::Both(x/divisor,match(make V::A(y))=>{A(n)=>n;}))"
                 "=>{Both(a,b)=>a+b;}; y=x;"),
        ("math", "x=match(make V::A(x/divisor+y*divisor))=>{A(n)=>n;}; y=x;"),
    ):
        graph = compile_source(folder, "sample-" + label, declarations + body + "} emit Done; } }")
        scenario = graph.with_suffix(".scn")
        scenario.write_text(steps)
        lifted = check_detached_update(graph, scenario)
        if label == "operation":
            assert "operation " in lifted
        if label == "short":
            assert lifted.count("flag &&") == 1
        if label == "double":
            assert lifted.count("update {") == 2


def check_update_evidence(graph):
    # The folded skip fixture has only y's assignment, originally number 2.
    # Locate the two private ints by value, independent of record/slot IDs.
    records = graph.with_suffix(".records.nmf")
    cli("decompile", "--records", graph, "-o", records)
    source = records.read_text()
    literals = []
    capture = None
    for record in re.finditer(r'name: bytes"([0-9a-f]+)", chunk: bytes"([0-9a-f]+)"', source):
        name = bytes.fromhex(record[1])
        if name.startswith(b"$flow.literal.") and record[2].endswith("0400000002000000"):
            literals.append(record.end(2) - 8)
        if name.startswith(b"$flow.capture."):
            capture = record
    assert len(literals) == 2 and capture, literals
    mutations = [source[:offset] + "03000000" + source[offset+8:] for offset in literals]
    # A producer cannot claim a different private cell from its destination.
    name = bytes.fromhex(capture[1]).split(b".")
    name[2] = b"4095"
    mutations.append(source[:capture.start(1)] + b".".join(name).hex() + source[capture.end(1):])
    for i, edited in enumerate(mutations):
        changed = compile_source(graph.parent, f"broken-update-{i}", edited)
        projection = changed.with_suffix(".lift.nmf")
        cli("decompile", changed, "--lift", "-o", projection)
        text = projection.read_text()
        assert "on Run as" not in text and "$flow" in text, text


def check_update_values(folder):
    declaration = "variant V { A(int); }"
    compile_source(folder, "update-user-let", declaration + script("update { let a=x; output=a; }"), "assignments and if")
    program = declaration + """script Core {
 in Start; in Stop; in Run; in Fail; in Skip; out Done;
 reg x:int=5; reg y:int=2; reg flag:bool=false; pin divisor:int=0;
 lifecycle(start:Start,stop:Stop); order run < fail; order fail < skip;
 on Run as run { update {x=match(make V::A(y))=>{A(n)=>n;}; y=x;} emit Done; }
 on Fail as fail {update {x=match(make V::A(y))=>{A(n)=>n;}; y=x/divisor;} }
 on Skip as skip { update { if false {x=match(make V::A(x/divisor))=>{A(n)=>n;};} y=y+1;} }
}"""
    graph = compile_source(folder, "nominal-update", program)
    scenario = folder / "nominal-update.scn"
    scenario.write_text("visit 1 0 Start\nvisit 2 0 Run\nexpect reg x 2\nexpect reg y 5\n"
                        "expect fault no\nvisit 3 0 Fail\nexpect fault yes\nexpect reg x 2\nexpect reg y 5\n"
                        "visit 4 0 Skip\nexpect fault no\nexpect reg x 2\nexpect reg y 6\n")
    recovered = check_detached_update(graph, scenario)
    assert not re.search(r"let (\w+) = (\w+);\s+let \w+ = \1;", recovered), recovered
    assert recovered.count("update {") == 3 and recovered.count(" / divisor") == 1, recovered
    manifest = folder / "update.list"
    manifest.write_text(str(scenario)+"\n")
    subprocess.run([SCENARIOS, "update", manifest], check=True)
    if RUNTIME:
        subprocess.run([RUNTIME[0], DATA, folder, manifest], check=True)
        for mode, y, body, expected in (
            ("swap", 2, "x=match(make V::A(y))=>{A(n)=>n;}; y=x;", [1, 0]),
            ("fault", 0, "x=match(make V::A(y))=>{A(n)=>n;}; y=x/y;", [1, 0, 1]),
            ("skip", 0, "if false {x=match(make V::A(x/y))=>{A(n)=>n;};} y=y+1;", [1]),
        ):
            name = "update-" + mode
            text = declaration + f"""script Core {{ in Start; in Stop; in Run; out Done;
reg x:int=5; reg y:int={y}; reg flag:bool=false; lifecycle(start:Start,stop:Stop);
on Run as run {{ update {{ {body} }} emit Done; }} }}"""
            small = compile_source(folder, name, text)
            scenario = folder / (name+".scn")
            scenario.write_text("visit 1 0 Start\nvisit 2 0 Run\n")
            manifest.write_text(str(scenario)+"\n")
            check_detached_update(small, scenario)
            if mode == "skip":
                check_update_evidence(small)
            raw = subprocess.check_output([RUNTIME[0], DATA, folder, manifest, "--kernel"], text=True)
            for side in ("source", "engine"):
                frames = [line.split()[1:] for line in raw.splitlines() if line.startswith(side+" ")]
                assert len(frames) == 2, raw
                reads = [int(t.split(":")[1]) for t in frames[1] if t.startswith("4:")]
                assert reads == expected, (mode, side, expected, reads, raw)
                if mode == "fault":
                    assert not any(t.startswith("10:") for t in frames[1]), raw


def check_capture_order(folder):
    if not RUNTIME:
        return
    for x, y in ((8, 0), (8, 2), (-2147483648, -1)):
        name = f"ordered{x}_{y}"
        program = """variant V { Both(int,int); }
script Core { in Start; in Stop; in Run; out Done;
reg x:int=X; reg y:int=Y; reg flag:bool=true;
lifecycle(start:Start,stop:Stop);
on Run as run {
 let v=make V::Both(x/y, match(make V::Both(y,y))=>{Both(a,b)=>a;});
 x=match(v)=>{Both(a,b)=>a;}; emit Done;
} }""".replace("X", str(x)).replace("Y", str(y))
        compile_source(folder, name, program)
        scenario = folder / (name+".scn")
        scenario.write_text("visit 1 0 Start\nvisit 2 0 Run\n")
        manifest = folder / "capture.list"
        manifest.write_text(str(scenario)+"\n")
        raw = subprocess.check_output([RUNTIME[0], DATA, folder, manifest, "--kernel"], text=True)
        for side in ("source", "engine"):
            frames = [line.split()[1:] for line in raw.splitlines() if line.startswith(side+" ")]
            assert len(frames) == 2, raw
            reads = [int(token.split(":")[1]) for token in frames[1] if token.startswith("4:")]
            expected = [0, 1] if y in (0, -1) else [0, 1, 1, 1]
            assert reads == expected, (side, expected, reads, raw)
    # Pure operation bodies use expression helpers instead of statement
    # prefixes. Their first failure must still be the earliest field.
    for x, y, operands in ((0, -1, [1, 0]), (2, 0, [-2147483648, 0])):
        name = f"pure-order{x}_{y}"
        text = """variant V { Both(int,int); }
operation Build { (a:int,b:int)->int = match(make V::Both(1/a,
 match(make V::Both(-2147483648/b,b))=>{Both(c,d)=>c;}))=>{Both(c,d)=>c;}; }
script Core { in Start; in Stop; in Run; out Done;
reg x:int=X; reg y:int=Y; reg flag:bool=true; lifecycle(start:Start,stop:Stop);
on Run as run { x=Build(x,y); emit Done; } }""".replace("X",str(x)).replace("Y",str(y))
        compile_source(folder, name, text)
        scenario = folder / (name+".scn")
        scenario.write_text("visit 1 0 Start\nvisit 2 0 Run\n")
        manifest = folder / "capture.list"
        manifest.write_text(str(scenario)+"\n")
        raw = subprocess.check_output([RUNTIME[0], DATA, folder, manifest, "--kernel"], text=True)
        for side in ("source", "engine"):
            faults = [list(map(int,line.split()[2:])) for line in raw.splitlines()
                      if line.startswith(side+"_fault ")]
            assert faults == [[ord("/"), *operands]], (side, operands, faults, raw)


def check_restore(folder):
    original = folder / "original.nmf"
    result = folder / "restore.nmf"
    library = folder / "api.nmf"
    library.write_text(KEEP.replace("block Register", "export block Register"))
    for text in (SCORE, NOMINAL, 'import "./api.nmf" as Lib;\n'
                 'script A=Lib.Register<int>(initial:1); script B=Lib.Register(initial:false);'):
        graph = compile_source(folder, original.stem, text)
        args = ("decompile", graph, "--lift", "--restore-source", original)
        cli(*args, "-o", result)
        assert result.read_bytes() == original.read_bytes()
        assert subprocess.check_output([CLI, "--data-dir", DATA, "--library", LIB, *args]) == result.read_bytes()
        saved = result.read_bytes()
        original.unlink()
        rebuilt = folder / "restored.nms"
        cli("compile", "--new", result, "-o", rebuilt)
        assert graph.read_bytes() == rebuilt.read_bytes()
        original.write_text(script("output=x;"))
        cli(*args, "-o", result, reject="PRECONDITION")
        assert result.read_bytes() == saved
    original.write_text(text)
    library.write_text(KEEP.replace("current = saved", "current = initial"))
    cli(*args, "-o", result, reject="PRECONDITION")
    library.write_text(KEEP)
    cli(*args, "-o", library, reject="PRECONDITION")
    assert library.read_text() == KEEP
    subdir = folder / "without-api"
    subdir.mkdir()
    cli(*args, "-o", subdir / result.name, reject="PRECONDITION")
    assert not (subdir / result.name).exists()


def check_inverse(folder):
    path = folder / "Templates.nmf"
    declaration = "export block Entry<T>(tag:int) { pin value:T; pin code:int=tag; }"
    path.write_text(declaration)
    source = folder / "entry.nmf"
    source.write_text("import Templates as T; script Main = T.Entry<int>(tag:7);")
    args = ("--library", folder)
    graph = folder / "entry.nms"
    cli(*args, "compile", "--new", source, "-o", graph)
    source.unlink()
    lifted = folder / "entry-back.nmf"
    cli(*args, "decompile", graph, "--import", "Templates", "--lift", "-o", lifted)
    assert "script Main = Templates.Entry<int>(tag: 7);" in lifted.read_text()
    rebuilt = folder / "entry-back.nms"
    cli(*args, "compile", "--new", lifted, "-o", rebuilt)
    assert rebuilt.read_bytes() == graph.read_bytes()
    command = [CLI, "--data-dir", DATA, "--library", LIB, *args, "decompile", graph, "--import", "Templates", "--lift"]
    for count in (1, 2):
        prefix = "import Templates as T; "
        entries = ["script Main = T.Entry<int>(tag:7);", "script Other = T.Entry<bool>(tag:9);"]
        source.write_text(prefix + " ".join(entries[:count]))
        cli(*args, "compile", "--new", source, "-o", graph)
        source.unlink()
        # A different concrete graph rules out a second fully bound candidate.
        path.write_text(declaration + "\n" + declaration.replace("Entry", "Extra").replace(
            "pin value:T; pin code:int=tag;", "pin code:int=tag; pin value:T;"))
        plain = subprocess.check_output(command, text=True)
        for mode in ((), ("--inline-raw",)):
            cli(*args, "decompile", graph, "--import", "Templates", "--lift", *mode, "-o", lifted)
            assert plain == lifted.read_text()
            assert plain.count("Templates.Entry<") == count and plain.count("import Templates") == 1
            cli(*args, "compile", "--new", lifted, "-o", rebuilt)
            assert graph.read_bytes() == rebuilt.read_bytes()
    for uncertain in (declaration.replace("Entry", "Second"),
                      declaration.replace("Entry", "Unknown").replace("=tag", "=7"),
                      declaration.replace("Entry", "Indirect").replace("=tag", "=tag+1")):
        path.write_text(declaration+"\n"+uncertain)
        cli(*args, "decompile", graph, "--import", "Templates", "--lift", "-o", lifted)
        assert "script Main {" in lifted.read_text() and "Entry<int>" not in lifted.read_text()
        assert "script Other {" in lifted.read_text() and "Entry<bool>" not in lifted.read_text()
    path.write_text("export block Value<T>(x:T) {pin value:T=x;}")
    source.write_text("import Templates as T; script Main=T.Value<bool>(x:true);")
    cli(*args, "compile", "--new", source, "-o", graph)
    source.unlink()
    assert "Templates.Value<bool>(x: true)" in subprocess.check_output(command, text=True)


def check_regions(folder):
    base = compile_source(folder, "base", """script Main {
        in Start;
        node Source: Nop { in In; out Out; }
        graph Target { in In; out Out; node inner:Nop { in In; out Out; }
                       link In -> inner.in[0]; link inner.out[0] -> Out; }
        link Start -> Source.in[0]; link Source.out[0] -> Target.in[0];
    }""")
    library = folder / "helpers.nmf"
    source = folder / "overlay.nmf"
    helpers = """operation Keep<T> { (x:T) -> T=x; }
export operation Copy<T> { (x:T) -> T=Keep(x); }
"""
    nominal = "refine Small=int[0..=9]; variant Maybe<U> { Empty(); Some(U); }"
    for order, body in enumerate((
        "seen=Lib.Copy(!seen); n=Lib.Copy(n);",
        "n=Lib.Copy(n); seen=Lib.Copy(!seen);",
        'let y=seen?10:3; if y>9 {return;} let p:Small=y; let v=make "Maybe"<T>::Some(n); '
        "n=Lib.Copy(match(v)=>{ Empty()=>n; Some(item)=>item; }); seen=Lib.Copy(p>2);",
    )):
        library.write_text(helpers)
        source.write_text("""import "./helpers.nmf" as Lib;
block Worker<T>(initial:T) {
    in Start; in Stop; in Run; out Done;
    reg seen:bool=false; reg n:T=initial;
    lifecycle(start:Start, stop:Stop);
    on Run as run { BODY emit Done; }
}
overlay Edit for script("Main") {
    ref src:node<Nop> = path("Source"); ref dst:graph=path("Target");
    ref old:link=edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0); delete old;
    graph bridge {
        in Activate; out Done;
        node task:Worker<int>(initial:42);
        link Activate -> task.in["Start"]; link Activate -> task.in["Run"];
        link task.out["Done"] -> Done;
    }
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
}
""".replace("BODY", body))
        if order == 2:
            original = source.read_text().replace("block Worker", nominal + " block Worker")
            standalone = original.split("overlay Edit", 1)[0] + "script Main=Worker<int>(initial:42);"
            compile_source(folder, "standalone", standalone)
            for old, new, why in (("y>9", "y>10", "Cannot prove"),
                                  (" n=Lib.Copy", " let v=1; n=Lib.Copy", "shadowed"),
                                  ("if y>9", "if !match(make Maybe<T>::Some(n))=>{"
                                   "Some(_)=>true;Empty()=>false;}", "Parenthesize")):
                compile_source(folder, "standalone-bad", standalone.replace(old, new), why)
                source.write_text(original.replace(old, new))
                cli("compile", source, base, "-o", folder / "invalid.nms", "--managed", reject=why)
            source.write_text(original)
        graph = folder / f"managed{order}.nms"
        patch = folder / f"change{order}.patch.json"
        cli("compile", source, base, "-o", graph, "--managed", "--emit-patch", patch)
        ledger = Path(str(graph)+".flow-map.json").read_bytes()
        closure = json.loads(ledger)["regions"][0]["region_source"]
        assert closure.count("operation NmfRegionOp") == 4 and "Lib." not in closure, closure
        assert all(token not in closure for token in ("Maybe", "Small", "make ", "match("))
        worker = source.read_text().split("block Worker", 1)[1].split("overlay Edit", 1)[0]
        library.unlink()
        source.unlink()
        replay = folder / f"replay{order}.nms"
        cli("apply-patch", patch, base, "-o", replay)
        assert replay.read_bytes() == graph.read_bytes()
        export = folder / f"export{order}.nmf"
        cli("decompile", "--lift", "--inline-raw", replay, "-o", export)
        text = export.read_text()
        assert "region_lift:" in text and "on Run as run" in text and text.count("operation Region") == 4
        export.write_text(text.replace("Region", "Private") + "operation Unused { ()->int=42; }")
        rebuilt = folder / f"anchored{order}.nms"
        cli("compile", export, replay, "-o", rebuilt, "--managed")
        assert rebuilt.read_bytes() == replay.read_bytes()
        assert Path(str(graph)+".flow-map.json").read_bytes() == ledger
        # Replace the lifted graph with an independently supplied generic block.
        # Its imported definition has to re-close to the same four private operations.
        library.write_text(helpers + (nominal if order == 2 else "") +
                           "export block Worker" + worker.replace("Lib.Copy", "Copy"))
        compact, count = re.subn(r"graph task \{.*?\n        \}",
                                 "node task:Lib.Worker<int>(initial:42);", text, flags=re.S)
        assert count == 1
        compact = 'import "./helpers.nmf" as Lib;\n' + compact.split("operation Region", 1)[0]
        export.write_text(compact)
        if order == 2:
            valid = library.read_text()
            for old, new, why in (("y>9", "y>10", "Cannot prove"), (" n=Copy", " let v=1; n=Copy", "shadowed")):
                library.write_text(valid.replace(old, new))
                cli("compile", export, replay, "-o", rebuilt, "--managed", reject=why)
                assert rebuilt.read_bytes() == replay.read_bytes()
            library.write_text(valid)
        cli("compile", export, replay, "-o", rebuilt, "--managed")
        assert rebuilt.read_bytes() == replay.read_bytes()
        export.write_text(compact.replace("initial:42", "initial:43"))
        cli("check", export, replay, reject="PRECONDITION")
        library.unlink()
        export.write_text(text.replace("-> int = x;", "-> int = x+1;"))
        cli("check", export, replay, reject="PRECONDITION")
        source.write_text('overlay Edit for script("Main") { delete region "bridge"; }')
        cli("compile", source, replay, "-o", folder / f"deleted{order}.nms", "--managed")


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        check_frontend(Path(tmp))
        check_values(Path(tmp))
        check_scenario_extensions(Path(tmp))
        check_execution(Path(tmp))
        check_update_values(Path(tmp))
        check_guarded_updates(Path(tmp))
        check_capture_order(Path(tmp))
        check_regions(Path(tmp))
        check_restore(Path(tmp))
        check_inverse(Path(tmp))
