"""Source contracts through the public compiler and both runtime paths."""
from pathlib import Path
from tempfile import TemporaryDirectory
import sys

from test_contracts import invoke


def contracts(directory, cli, engine, data, registered):
    runs = []

    def script(body, declarations="", items=""):
        return f"""{declarations}
script Example {{
    in start; in stop; in go; out done; out missed;
    lifecycle(start:start, stop:stop);
    reg n:int=3; reg other:int=9;
    {items}
    on go {{ {body} emit done; }}
}}
"""

    def build(name, text, error=None, scenario=None):
        src = directory / (name + ".nmf")
        src.write_text(text)
        dst = src.with_suffix(".nms")
        log = invoke(cli, "compile", "--new", src, "-o", dst, success=not error)
        if error:
            assert error in log and "E_FLOW_SYNTAX" not in log and not dst.exists(), (name, log)
            assert ".nmf:" in log, log
            return
        if scenario:
            drive(src, scenario)
        return dst

    def drive(src, scenario):
        scn = src.with_suffix(".scn")
        scn.write_text("visit 1 0 start\nvisit 2 0 go\n" + scenario + "\n")
        runs.append(scn)

    record = "record Pair<T> { first:T; second:int; } "
    product = "make Pair<int>(second:other,first:n)"
    build("snapshot", script(f"let {{first,second:s}}={product}; n=s; other=first;", record),
          scenario="expect emits done\nexpect reg n 9\nexpect reg other 3")
    build("nested", script(f"n=First({product});", record +
          "operation First<T> { (p:Pair<T>)->T=p.first; }"), scenario="expect reg n 3")
    build("projection", script(f"n={product}.second;", record), scenario="expect reg n 9")
    build("ignoredFault", script("n=make Pair<int>(second:n/0,first:1).first;", record),
          scenario="expect fault yes\nexpect emits\nexpect reg n 3")
    build("payload", script(f"""n=match(make Maybe::Some({product}))=>{{
        Some({{second,first:_}})=>second; Empty()=>1/0; }};""",
          record + "variant Maybe { Some(Pair<int>); Empty(); }"), scenario="expect reg n 9")
    for key, body, diagnostic in [
        ("duplicate", "let a=make Pair<int>(first:n,first:n);", "Duplicate record field"),
        ("missing", "let a=make Pair<int>(second:n);", "Missing record field"),
        ("unknown", f"let p={product}; n=p.absent;", "Unknown record field"),
        ("partial", f"let {{first}}={product};", "Missing field"),
        ("shadow", f"let {{first:n,second:_}}={product};", "shadowing"),
        ("nominal", f"let a:Other={product};", "Incompatible nominal"),
        ("range", "let p=make Pair<P>(first:11,second:0);", "Cannot prove refinement"),
    ]:
        build(key, script(body, record+"record Other {first:int;second:int;} refine P=int[0..=10];"),
              diagnostic)
    build("cycle", script("", "record R { next:R; }"), "Recursive")
    build("persist", script("", record, "reg p:Pair;"), "type arguments")

    change = record + """
action bump(inout v:int, read live:int, old:int) -> Pair<int> rejects {
    v = old+4;
    if live>10 { reject; }
    return make Pair<int>(second:live,first:old);
}
action forward(inout counter:int) -> Pair<int> rejects {
    let pair=call bump(old:counter,live:counter,v:inout counter) else {reject;};
    return pair;
}
"""
    call = "call forward(counter:inout n)"
    build("commit", script(f"let {{first,second}}={call} else {{return;}}; n=first; other=second;", change),
          scenario="expect emits done\nexpect reg n 3\nexpect reg other 7")
    build("rejected", script(f"n=7; let result={call}; match(result){{ "
          "Err(_) => {emit missed; return;} Ok({second,first:_}) => {other=second;} }", change),
          scenario="expect emits missed\nexpect fault no\nexpect reg n 11\nexpect reg other 9")
    build("chosen", script(f"let result={call}; other=match(result)=>{{"
          "Err(_)=>1/0; Ok({second,first:_})=>second;};", change),
          scenario="expect emits done\nexpect reg n 7\nexpect reg other 7")
    build("scalar", script("let n2=call sum(y:other,x:n); n=n2;",
          "action sum(x:int,y:int)->int{return x+y;}"), scenario="expect reg n 12")
    build("ignored", script("call zero(dst:write n);", "action zero(write dst:int){dst=0;}"),
          scenario="expect reg n 0")
    build("unhandled", script("call fails(dst:write n,x:n) else {emit missed;return;};",
          "action fails(write dst:int,x:int) rejects {dst=x+1; dst=x/(x-x);}"),
          scenario="expect fault yes\nexpect emits\nexpect reg n 4")
    build("conditional", script(f"if let Ok(p)={call} {{other=p.second;}}", change),
          scenario="expect reg other 7")
    build("variant", script("let q=make M::A(n); match(q){B()=>{other=1/0;} A(x)=>{other=x;}}",
          "variant M { A(int); B(); }"), scenario="expect reg other 3")
    for key, decl, body, error in [
        ("noReturn", "action A(x:int)->int{if x>0 {return x;}}", "", "Missing action return"),
        ("cell", "action A(){let x=read(Missing[0].Id) else {return;};}", "", "Unknown extern array"),
        ("update", "action A(write x:int){x=0;}", "update {call A(x:write n);}", "assignments and if"),
        ("cycleCall", "action A(){call B();} action B(){call A();}", "", "Recursive"),
        ("lost", change, f"let r={call};", "must be matched"),
        ("unsafe", change, f"let r={call} else {{n=3;}};", "must terminate"),
        ("missingMode", change, "let r=call forward(counter:n);", "exact parameter mode"),
        ("missingArm", change, f"let r={call}; match(r){{Err(_)=>{{}}}}", "exhaustive"),
        ("duplicateArm", change, f"let r={call}; match(r){{Err(_)=>{{}} Err(_)=>{{}}}}", "one Ok"),
        ("hidden", change, f"let r={call}; let x=make Pair<int>(first:r,second:0);", "complete Result"),
        ("readonly", "action A(read x:int){x=1;}", "", "writable action position"),
        ("writeonly", "action A(write x:int){x=x+1;}", "", "write-only"),
        ("forwardRead", "action A(read x:int){call B(y:write x);} action B(write y:int){}",
         "", "exceeds the available"),
        ("copy", "action A(write x:int){}", "let a=n; call A(x:write a);", "requires a position"),
        ("capture", "action A()->int{return n;}", "", "Unknown value"),
        ("unit", "action A() rejects {}", "let r=call A(); match(r){Ok(x)=>{}Err(_)=>{}}", "Ok(_)"),
        ("badReject", "action A(){reject;}", "", "rejects signature"),
    ]:
        build(key, script(body, decl), error)

    array = directory / "cells.nmf"
    array.write_text(script("let value=call fetch(index:0) else {emit missed; return;}; n=value;", """
extern array Energy = object("Energy") { column Points:int; }
action fetch(index:int)->int rejects {
    let points=read(Energy[index].Points) else {reject;};
    write(Energy[index].Points,points+1) else {reject;};
    return points;
}"""))
    scn = array.with_suffix(".scn")
    scn.write_text("""rows Energy 1
cell Energy Points 0 8
visit 1 0 start
visit 2 0 go
expect saw read Energy.Points[0] -> Ok(8)
expect saw store Energy.Points[0] = 9 -> Ok
expect emits done
expect reg n 8
rows Energy 0
visit 3 0 go
expect emits missed
expect fault no
array Energy gone
visit 4 0 go
expect emits
expect fault yes
""")
    runs.append(scn)

    scratch = directory / "engine"
    scratch.mkdir()
    listing = directory / "run.list"
    listing.write_text("".join(str(p) + "\n" for p in runs))
    required = directory / "required"
    required.write_text("".join(p.stem + "\n" for p in runs))
    out = invoke(engine, data, scratch, listing, required, "")
    assert f"{len(runs)} agreed, 0 not lowered, 0 not driven, 0 failed" in out, out
    invoke(registered, data, scratch, listing)


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
