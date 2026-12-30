"""Nominal table providers through assembly, action specialization and checked access."""
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

from test_contracts import invoke


def fixed(body="", declarations="", items=""):
    return f"""schema Table for DataArray {{ points:int at 0; }}
{declarations}
object scores:DataArray {{
    name:"Score"; columns:[{{name:"physical", type:int}}]; rows:[[9]];
}}
object lvl:Level {{ name:"Level"; }}
script Demo for &lvl {{
    in start; in stop; in go; out ok; out missed; reg total:int=0;
    lifecycle(start:start, stop:stop);
    view object data:Table=&scores;
    {items}
    on go {{ {body} emit ok; }}
}}"""


def contracts(directory, cli):
    def build(key, source, error=None, *options):
        path = directory / (key + ".nmf")
        path.write_text(source)
        out = path.with_suffix(".nms")
        result = invoke(cli, *options, "compile", "--new", path, "-o", out, success=not error)
        if error:
            assert error in result and ".nmf:" in result and not out.exists(), (key, result)
        else:
            assert out.stat().st_size
        return out

    build("fixed", fixed("call A(t:data);", "action A(object t:Table) {}"))
    build("assembled", fixed("", "block B(object t:Table) {}", "node a:B(t:data);"))
    live = """schema S for DataArray {x:int at 0;}
block C(read t:S){}
script G {local v:CKDataArray=none; export view read a:S=v; node b:C(t:a);}"""
    build("live", live)
    build("wrongRaw", live.replace("t:a", "t:v"), "same resource schema")
    build("leak", live.replace("local v:", "export local v:"), "raw storage")
    build("alias", live.replace("a:S=v", "a:S=a"), "owned CKDataArray")
    build("wrongRole", fixed("", "action A(inout t:Table){}"), "object or read")
    build("mixed", fixed("call A(t:data);", """
schema Other for DataArray {points:int at 0;}
action A(object t:Other) {}"""), "same resource schema")
    build("raw", fixed("", "block B(object t:Table) {}", "node a:B(t:&scores);"), "same resource schema")
    build("noValue", fixed("let x=data;"), "resource view cannot be used as a value")
    build("wrongClass", fixed().replace("for DataArray", "for Level"), "requires DataArray")
    build("column", fixed().replace("at 0", "at 1"), "missing physical column")
    build("type", fixed().replace("points:int", "points:Parameter<int>"), "physical representation")
    build("index", fixed().replace("at 0;", "at 0; y:int at 0;"), "duplicate physical")
    build("field", fixed().replace("at 0;", "at 0; points:int at 1;"), "duplicate schema")
    build("bundle", fixed("", "bundle Pack {object t: Table;}", "bundle a:Pack={t:data};"))
    build("bundleRaw", fixed("", "bundle Pack {object t: Table;}", "bundle a:Pack={t:&scores};"),
          "same resource schema")


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
