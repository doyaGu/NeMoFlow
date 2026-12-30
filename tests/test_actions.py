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
