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
    in go; out ok; out missed;
    view object data:Table=&scores;
    {items}
    on go {{ {body} emit ok; }}
}}"""


def contracts(directory, cli, engine, data, video_reference=None):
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
    forwarded = """schema Table for DataArray {n:int at 0;}
script G {
    local v:CKDataArray=none;
    export view read t:Table=v;
    graph sub(read src:Table=t) {export read w:Table=src;}
    export read bare:Table=sub.w;
}"""
    build("forward", forwarded)
    raw_child = forwarded.replace("read src:Table=t", "read src:CKDataArray=v").replace(
        "w:Table=src", "w:CKDataArray=src")
    build("rawChild", raw_child.replace("bare:Table", "bare:CKDataArray"), "Cannot export raw storage")
    build("rawPack", "bundle Pack {read table:CKDataArray;} " + raw_child.replace(
        "export read w:CKDataArray=src;", "export bundle p:Pack={table:src};").replace(
        "export read bare:Table=sub.w;", ""), "raw storage through bundle")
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

    ext = ("--target", "nmo-ext", "--profile", "libnmo-sync-v3")

    def execute(name, source, expected):
        file = build(name, source, None, *ext)
        for mode in ("normal", "vm"):
            log = invoke(engine, data, "--resources", file, mode)
            assert log.splitlines() == expected, (name, mode, log)

    (directory / "tables.nmf").write_text("""export schema Current for DataArray {number:int at 0; points:int at 5;}
export schema Progress for DataArray {enabledFlag:int at 0;}
""")
    score = """import "./tables.nmf" as T;
object scores:DataArray {name:"Score";columns:[{name:"level",type:int},{name:"1",type:int},{name:"2",type:int},{name:"3",type:int},{name:"4",type:int},{name:"points",type:int}]; rows:[[9,1,2,3,4,34]];}
object lvl:Level{name:"Level";}
action score(read current:T.Current)->int rejects {
 let level=fetch(current[0].number) else {reject;}
 let old=fetch(current[0].points) else {reject;}
 store(current[0].points,old+level) else {reject;}
 let total=fetch(current[0].points) else {reject;}
 return total;
}
script Demo for &lvl {
 in go;
 local active:CKDataArray=&scores;
 view read current:T.Current=active;
 on go {
   let result=call score(current:current);
   match result {Err(_)=>{return;} Ok(total)=>{
   store(current[0].number,total) else {return;}
   }}
 }
}"""
    execute("score", score, ["pass 0 43 3 2 0 0", "pass 1 43 2 1 0 1"])
    execute("noScore", score.replace("old=fetch(current[0]", "old=fetch(current[5]"),
            ["pass 0 9 2 0 0 0", "pass 1 9 2 0 0 0"])
    build("pointsRole", score.replace("current:T.Current=active", "current:T.Progress=active"),
          "same resource schema", *ext)
    choice = """schema ChoiceRows for DataArray {widget:Parameter<CK2dEntity> at 0;}
object choices:DataArray {name:"Buttons";columns:[{name:"button",type:Parameter,guid:guid"181671e3-1bdc1503"}];}
object lvl:Level {name:"Level";}
script Demo for &lvl {view object buttons:ChoiceRows=&choices;}"""
    build("choiceWidget", choice)
    build("importedWidget", 'import types as T; ' + choice.replace('CK2dEntity', 'T."2D Entity"'))
    build("spoofWidget", '@[guid: guid"1ad52a8e-5e741920", size: 4] extern type CK2dEntity; ' + choice,
          "Parameter GUID disagrees")
    build("wrongWidget", choice.replace("181671e3-1bdc1503", "1ad52a8e-5e741920"),
          "Incompatible parameter representation")
    build("missingWidget", choice.replace("CK2dEntity", "Unregistered"),
          "No parameter representation evidence")
    build("noCatalog", fixed("let n=fetch(data[0].points) else {return;}"), "libnmo-sync-v3")
    build("badColumn", fixed("let n=fetch(data[0].missing) else {return;}"), "Unknown resource column")
    build("badWrite", fixed("store(data[0].points,true) else {return;}"), "Incompatible nominal")
    execute("actions", """
schema Table for DataArray {points:int at 0; active:Parameter<bool> at 1;}
object flag:Parameter {name:"Active";guid:guid"1ad52a8e-5e741920";value:"0";}
object scores:DataArray {name:"Score";columns:[{name:"Raw",type:int},{name:"on",type:Parameter,guid:guid"1ad52a8e-5e741920"}];rows:[[9,&flag]];}
object lvl:Level{name:"Level";}
action A(object t:Table)->int rejects {
let n=fetch(t[0].points) else {reject;}
store(t[0].active,true) else {reject;}
let v=fetch(t[0].active) else {reject;}
if v {return n+1;} reject;
}
script Demo for &lvl {in go;out ok;out missed;view object data:Table=&scores; on go {let x=call A(t:data) else {emit missed;return;}store(data[0].points,x) else {return;} emit ok;}}
""", ["pass 0 10 2 2 2 0", "pass 1 10 1 1 0 1"])
    control = fixed("""if let Ok(n)=fetch(data[0].points) {
        store(data[0].points,n+2) else {return;}
    }""")
    success = ["pass 0 11 1 1 0 0", "pass 1 11 1 1 0 1"]
    execute("branch", control, success)
    deleted = invoke(engine, data, "--resources", directory / "branch.nms", "expire")
    assert deleted.splitlines() == [success[0], "pass 1 -1 0 0 0 1"], deleted
    def packed(body):
        return "import Rows as R; " + fixed(
            body, "bundle Pack { object t:Table; }", "bundle crew:Pack={t:data};")

    execute("member", packed("""if let Ok(n)=fetch(crew.t[0].points) {
        store(crew.t[0].points,n+2) else {return;}
    }"""), success)
    execute("memberFlag", packed("""
        let h=call R.appendFlag(table:crew.t,name:"f");
        store(crew.t[0,h],true) else {return;}
        call R.drop(field:h);
    """), ["pass 0 9 0 3 1 0", "pass 1 9 0 1 0 1"])
    execute("memberFilter", packed("call R.removeAbove(field:crew.t.points,value:11);"),
            ["pass 0 9 1 1 0 0", "pass 1 9 0 1 0 1"])
    build("memberColumn", packed("let p=fetch(crew.t[0].other) else {return;}"),
          "Unknown resource column", *ext)

    current = control.replace("view object data:Table=&scores;",
                              "local v:CKDataArray=&scores; view read data:Table=v;")
    execute("current", current, success)
    swapped = current.replace("object lvl:", """
object alternate:DataArray {name:"Replacement";columns:[{name:"i",type:int}];rows:[[21]];}
object lvl:""")
    execute("rebound", swapped, ["pass 0 11 1 1 0 0", "pass 1 21 1 1 0 1"])
    # Reopen the rebound resource identity, independent of the source
    # module, then exercise both native dispatch paths again.
    with TemporaryDirectory() as isolated:
        saved = directory / "rebound.nms"
        projected = Path(isolated) / "main.nmf"
        copy = directory / "reloaded.nms"
        invoke(cli, *ext, "decompile", "--objects", "--lift", saved, "-o", projected)
        assert list(Path(isolated).iterdir()) == [projected]
        invoke(cli, *ext, "compile", "--new", projected, "-o", copy)
        assert copy.read_bytes() == saved.read_bytes()
        for mode in ("normal", "vm"):
            assert invoke(engine, data, "--resources", copy, mode) == invoke(engine, data, "--resources", saved, mode)

        source = projected.read_text()
        assert "level_scene: none, initial: none" in source
        assert source.count("= &score;") == 1
        alternate = build("edited", source.replace("= &score;", "= &replacement;"), None, *ext)
        assert alternate.read_bytes() != saved.read_bytes()
        for mode in ("normal", "vm"):
            assert invoke(engine, data, "--resources", alternate, mode).splitlines() == [
                "pass 0 9 0 0 0 1", "pass 1 21 1 1 0 1"]
        build("badRebind", source.replace("= &score;", "= &level;"),
              "incompatible object class for saved parameter", *ext)
    execute("wrongShape", swapped.replace('type:int}];rows:[[21]]', 'type:str}];rows:[["wrong"]]'),
            ["pass 0 11 1 1 0 0", "pass 1 0 1 0 0 1"])
    fault = ["pass 0 9 0 0 0 1", "pass 1 9 0 0 0 1"]
    execute("null", current.replace("=&scores;", "=none;"), fault)
    execute("missing", fixed("""store(data[2].points,4) else {
        store(data[0].points,77) else {return;}
        return;
    }"""),
            ["pass 0 77 0 2 0 0", "pass 1 77 0 1 0 1"])
    execute("fault", fixed("store(data[2].points,4 / 0) else {emit missed;return;}"), fault)

    native = build("lazyPayload", """import operations as O;
object scores:DataArray {name:"Score";columns:[{name:"i",type:int}];rows:[[9]];}
object lvl:Level {name:"Level";}
script Demo for &lvl {
 in go;
 local numerator:int=4;
 local divisor:int=0;
 local targetRow:int=2;
 wire payload:int=O.Division(numerator,divisor);
 node store:"Set Cell" with {
   pin "Row Index":int from targetRow;
   pin "Column Index":int=0;
   pin Value:int from payload;
   target Target:CKDataArray=&scores;
 }
 go -> store;
}""")
    for mode in ("normal", "vm"):
        invoke(engine, data, "--native-set", native, mode)

    def rows(body, items=""):
        return "import Rows as R; " + fixed(body, items=items)

    append = 'let h=call R.appendFlag(table:data,name:"excluded");'
    build("expired", rows(append + "call R.drop(field:h);call R.drop(field:h);"), "Expired column handle")
    build("copy", rows(append + "let x=h;"), "cannot be copied")
    use = "store(data[0,h],true) else {return;}"
    build("join", rows(append + "if true {call R.drop(field:h);}" + use), "live column handle")
    build("loop", rows(append + "for i in 0..1 {call R.drop(field:h);}"), "outer column")
    build("alien", rows(append + use.replace("data", "alias"), "view object alias:Table=&scores;"),
          "live column handle")
    build("replaced", rows(append + append.replace("let h", "let newer") + use), "live column handle")
    build("forged", rows("let h=0;" + use), "live column handle")
    build("badType", rows(append + use.replace("true", "1")), "Incompatible nominal")
    execute("count", rows("""let n=call R.count(table:data);
        store(data[0].points,n) else {return;}"""), ["pass 0 1 1 1 0 0", "pass 1 1 1 1 0 1"])
    flag = rows(append + use + """let b=fetch(data[0,h]) else {return;}
        if b {store(data[0].points,32) else {return;}}
        call R.drop(field:h);""")
    execute("flag", flag, ["pass 0 32 1 4 2 0", "pass 1 32 0 1 0 1"])
    expired = invoke(engine, data, "--resources", directory / "flag.nms", "expire")
    assert expired.splitlines()[0] == "pass 0 9 0 1 0 1", expired
    execute("remove", rows(append + """
        for i in 0..1 {store(data[i,h],true) else {return;}}
        call R.removeEqual(field:h,value:true);
        call R.drop(field:h);""").replace("[[9]]", "[[9],[12]]"),
        ["pass 0 12 1 4 3 0", "pass 1 12 0 1 0 1"])
    # The same scan as an action called with a guard and written in the handler:
    # a branch around a checked store rejoins in both, with the same accesses.
    scan = """let h=call R.appendFlag(table:TABLE,name:"excluded");
        for i in 0..2 {
            let p=fetch(TABLE[i].points) else {LEAVE;}
            if p<10 {store(TABLE[i,h],true) else {LEAVE;}}
        }
        call R.removeEqual(field:h,value:true);
        call R.drop(field:h);"""
    called = "import Rows as R; " + fixed("call mark(t:data) else {return;}",
        "action mark(object t:Table) rejects {" + scan.replace("TABLE", "t").replace("LEAVE", "reject") + "}")
    inline = rows(scan.replace("TABLE", "data").replace("LEAVE", "return"))
    for key, source in (("markCalled", called), ("markInline", inline)):
        execute(key, source.replace("[[9]]", "[[9],[12]]"), ["pass 0 12 3 4 3 0", "pass 1 12 0 1 0 1"])
    # A range is one body that returns to its bound test, so a scan may be
    # written for more rows than the table has and guarded by the count. The
    # graph does not grow with the bound; rows past the count cost a test each.
    guarded = rows("""let n=call R.count(table:data);
        let h=call R.appendFlag(table:data,name:"excluded");
        for i in 0..BOUND {
            if i<n {
                let p=fetch(data[i].points) else {return;}
                if p<10 {store(data[i,h],true) else {return;}}
            }
        }
        call R.removeEqual(field:h,value:true);
        call R.drop(field:h);""").replace("[[9]]", "[[9],[12],[3],[30]]")
    sizes = set()
    for bound in (4, 48):
        key = f"scan{bound}"
        execute(key, guarded.replace("BOUND", str(bound)), ["pass 0 12 6 5 6 0", "pass 1 12 1 1 0 1"])
        sizes.add((directory / (key + ".nms")).stat().st_size)
    assert len(sizes) == 1, sizes
    build("branchDrop", "import Rows as R; " + fixed("call A(t:data) else {return;}", """
action A(object t:Table) rejects {
    let h=call R.appendFlag(table:t,name:"excluded");
    if true {call R.drop(field:h);}
    store(t[0,h],true) else {reject;}
}"""), "live column handle", *ext)
    execute("filter", rows("call R.removeBelow(field:data.points,value:10);").replace("[[9]]", "[[9],[12]]"),
            ["pass 0 12 1 1 0 0", "pass 1 12 0 1 0 1"])
    video = "import Video as V; " + fixed("""
        let selected=call V.listModes(driver:0,into:data,installed:write installed) else {return;}
        """, items="pout installed:int=8;")
    build("badLayout", video.replace("points:int", "points:str").replace("type:int", "type:str").replace(
        "[[9]]", '[["str"]]'), "Incompatible video result layout")
    build("badPermission", video.replace("pout installed", "pin installed"), "read/write permission")
    execute("modes", video, ["shape 6 4 published 2", "pass 0 0 0 1 0 0",
                             "shape 6 4 published 2", "pass 1 0 0 1 0 1"])
    execute("rejection", video.replace("driver:0", "driver:2"),
            ["shape 0 4 published 8", "pass 0 -1 0 1 0 0", "shape 0 4 published 8", "pass 1 -1 0 1 0 1"])

    scan = """import Video as V;
schema Table for DataArray { points:int at 0; }
schema Adapters for DataArray {id:int at 1;}
object adapters:DataArray {name:"Drivers"; columns:[{name:"label",type:str},{name:"index",type:int}];}
object scores:DataArray {name:"Score";columns:[{name:"i",type:int}];rows:[[9]];}
object lvl:Level {name:"Level";}
script Demo for &lvl {
 in go;out ok;
 view object data:Table=&scores;
 view object devices:Adapters=&adapters;
 export local installedDriver:int=7;
 export local installedMode:int=8;
 on go {
   let driver=call V.listDrivers(into:devices,installed:write installedDriver) else {return;}
   let n=call V.listModes(driver:driver,into:data,installed:write installedMode) else {return;}
   store(data[0].points,n+10) else {return;}
   emit ok;
 }
}"""
    execute("scan", scan, ["installed 0 2 drivers 1", "pass 0 12 0 3 0 0",
                           "installed 0 2 drivers 1", "pass 1 12 0 1 0 1"])
    # The verifier reads the selectors from the reloaded graph, including
    # both enumerations and the checked write, before authorizing a rebuild.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
    from evidence.artifacts import Target
    from evidence.proof import Store, authorize, produce
    target = Target(Path(cli), Path(__file__).resolve().parents[1] / "library", Path(data), ext[-1])
    source = directory / "scan.nmf"
    target.compile(directory, source, None)
    store = Store(directory / "evidence")
    policy = target.assess(directory, source, None)
    assert sum(k.endswith("/Binding") for k in policy.rules) == 3
    authorize(store, target.assess(directory, source, None), produce(store, policy))

    execute("partial", scan.replace("driver:driver", "driver:driver+1"),
            ["installed 0 8 drivers 1", "pass 0 -1 0 2 0 0",
             "installed 0 8 drivers 1", "pass 1 -1 0 1 0 1"])

    if video_reference == "--terratools":
        reference = scan.split(" on go")[0] + """ node list:"TT List Driver" with {
    pin "Driver List": CKDataArray=&adapters;
    pout "Installed Driver": int writes installedDriver;
 }
 node modes:"TT List ScreenModes" with {
    pin "Driver ID":int from installedDriver;
    pin "Return: Modes":CKDataArray=&scores;
    pout "Installed Mode":int writes installedMode;
 }
 go -> list;
 list.OK -> modes;
 modes.OK -> ok;
}"""
        high = scan.replace("store(data[0].points,n+10) else {return;}", "")
        for driver in (0, 1):
            old = build(f"tt{driver}", reference.replace("int from installedDriver", f"int={driver}"))
            new = build(f"video{driver}", high.replace("driver:driver", f"driver:driver+{driver}"), None, *ext)
            for mode in ("normal", "vm"):
                native_rows = invoke(engine, data, "--video", old, mode)
                rows = invoke(engine, data, "--video", new, mode)
                assert rows == native_rows and "layout 1 3" in rows, (rows, native_rows)

    key = 'import Input as I; ' + fixed("""
        let down=call I.isHeld(binding:selectedKey);
        if down { store(data[0].points,14) else {return;} }
    """, items='pin selectedKey:"Keyboard Key"=key("Enter");')
    build("notKey", key.replace('"Keyboard Key"=key("Enter")', "int=28"), "readable host binding")
    execute("key", key, ["pass 0 14 0 1 0 0", "pass 1 14 0 0 0 0"])
    draw = 'import Text as T; ' + fixed("""
        call T.draw(surface:v,text:"ok") else {return;}
    """, 'object screen:Entity2D{name:"Surface";}', 'pin v:CK2dEntity=&screen;')
    execute("draw", draw, ["draw Surface ok", "pass 0 9 0 0 0 0", "draw Surface ok", "pass 1 9 0 0 0 0"])
    caption = """import Rows as R; import Log as L;
        schema Table for DataArray {points:int at 0; caption:str at 1;}
        action find(object a:Table)->string rejects {
            let t=call R.textAt(table:a,row:0,index:1) else {reject;}
            return t;
        }
        object scores:DataArray {name:"Score";columns:[{name:"i",type:int},{name:"s",type:str}];
            rows:[[9,"old"]];}
        object lvl:Level{name:"Level";}
        script Demo for &lvl { in go;out ok;view object data:Table=&scores;
            on go {
                let t=call find(a:data) else {return;}
                store(data[0].caption,"new") else {return;}
                call L.error(text:t);
                emit ok;
            }
        }"""
    execute("snapshot", caption, ["log old", "pass 0 9 2 1 0 0", "pass 1 9 2 1 0 1"])
    execute("direct", caption.replace("call R.textAt(table:a,row:0,index:1)", "fetch(a[0].caption)"),
            ["log old", "pass 0 9 1 1 0 0", "pass 1 9 1 1 0 1"])
    raw = caption.replace("object a:Table", "object a:DataArray").replace("find(a:data)", "find(a:&scores)")
    execute("fixedCaption", raw, ["log old", "pass 0 9 2 1 0 0", "pass 1 9 2 1 0 1"])
    live_text = raw.replace("object a:DataArray", "read a:CKDataArray").replace(
        "view object data", "local current:CKDataArray=&scores; view object data").replace(
        "find(a:&scores)", "find(a:current)")
    execute("liveCaption", live_text, ["log old", "pass 0 9 2 1 0 0", "pass 1 9 2 1 0 1"])
    build("wrongObject", raw.replace("find(a:&scores)", "find(a:&lvl)"), "assembled DataArray", *ext)
    build("stripSchema", raw.replace("find(a:&scores)", "find(a:data)"), "same table role", *ext)
    build("wrongProvider", live_text.replace("find(a:current)", "find(a:&scores)"), "same table role", *ext)
    execute("columnMiss", caption.replace("index:1", "index:9"), ["pass 0 9 1 0 0 0", "pass 1 9 1 0 0 0"])
    execute("representationFirst", caption.replace("row:0,index:1", "row:8,index:0"),
            ["pass 0 9 2 0 0 1", "pass 1 9 2 0 0 1"])

    def number(body):
        return "import Float32 as F; " + fixed(body)

    divide = number("""
        let u=fetch(data[0].points) else {return;}
        let ratio=F.divide(F.fromInt(u),F.fromInt(3));
        if ratio > 2.99 && ratio < 3.01 {store(data[0].points,18) else {return;}}
    """)
    execute("ratio", divide, ["pass 0 18 1 1 0 0", "pass 1 18 1 0 0 0"])
    execute("nonfinite", divide.replace("fromInt(3)", "fromInt(0)"),
            ["pass 0 9 1 0 0 1", "pass 1 9 1 0 0 1"])
    execute("short", number("if true || F.divide(F.fromInt(2),F.fromInt(0))>1.0 {emit ok;}"),
            ["pass 0 9 0 0 0 0", "pass 1 9 0 0 0 0"])
    floats = fixed("""
        store(data[0].ratio,1.75) else {return;}
        let v=fetch(data[0].ratio) else {return;}
        if v>1.7 {store(data[0].points,42) else {return;}}
    """).replace("at 0;", "at 0; ratio:float at 1;").replace(
        "type:int}", 'type:int},{name:"r",type:float}').replace("[[9]]", "[[9,0.0]]")
    sample = "let v=fetch(data[0].ratio) else {return;}"
    shared = floats.split("on go")[0] + f"in again; on go {{{sample}}} on again {{{sample}}} }}"
    build("sharedReads", shared, None, *ext)
    build("readWrite", shared.replace(sample, "store(data[0].ratio,1.0) else {return;}", 1),
          "E_FLOW_RTL_CONFLICT", *ext)
    execute("floatColumn", floats, ["pass 0 42 1 2 0 0", "pass 1 42 0 1 0 1"])

    query = build("lookup", """import operations as O;
object a:DataArray {name:"Find me";}
object b:DataArray {name:"Find me";}
object lvl:Level {name:"Level";}
script Demo for &lvl {
    in go;
    local chosen:CKDataArray=none;
    node lookup:Op(O."Get Object By Name"("Find me")) as found writes chosen with {
        pout res:CKDataArray;
    }
    go -> lookup;
}""")
    for mode in ("normal", "vm"):
        invoke(engine, data, "--lookup", query, mode)

    sender = """inline block SendOne(host sender: BeObject, read recipient: CKGroup, notice: string) {
 export node send: "Send Message" with {
   pin Message: Message = message(notice);
   pin Dest: CKBeObject from recipient;
   without target;
 }
}
object child:Group {name:"Child";members:[];}
object grp:Group {name:"Team";members:[&child];}
object lvl:Level {name:"Level";}
script Demo for &lvl {
 in go; out sent;
 local endpoint:CKGroup=&grp;
 inline m:SendOne(sender:self,recipient:endpoint,notice:"Turn");
 go -> m.send;
 m.send -> sent;
}
script Receive for &grp {
 in listen; in stopNow; out received;
 node wait:"Wait Message" with {pin Message:Message=message("Turn");without target;}
 listen -> wait.In;
 stopNow -> wait.Stop;
 wait -> received;
}"""
    build("wrongSender", sender.replace("sender:self", "sender:&lvl"), "Expected host identity")
    listeners = sender[sender.index("script Receive"):]
    sender += listeners.replace("Receive for &grp", "Listen for &child").replace("wait", "receiveChild")
    sender += listeners.replace("Receive for &grp", "Other for &lvl").replace("wait", "receiveOther")
    group = sender.replace('"Send Message"', '"Send Message To Group"').replace(
        "Dest: CKBeObject", "Group: CKGroup")
    broadcast = sender.replace('"Send Message"', '"Broadcast Message"').replace(
        "pin Dest: CKBeObject from recipient;", "")
    for name, program, mask in [("one", sender, 1), ("members", group, 3), ("all", broadcast, 7)]:
        out = build(name, program)
        for mode in ("normal", "vm"):
            routes = invoke(engine, data, "--routes", out, mode)
            assert routes.splitlines() == [f"route 1 1 {n}" for n in (mask, 0, 0, mask)], (name, mode, routes)

    # Declarative host contracts enforce library authority, reject host_type
    # leakage into user declarations, and run under custom library names.
    build("spoofHostAction",
          '@[host_action: "log.error.v1"] extern action spoof(text: str); ' + fixed("call spoof(text:\"x\");"),
          "requires a library module")
    build("spoofHostOp",
          '@[host_operation: "float32.from_int.v1"] extern operation spoof { (x: int) -> float; } ' +
          fixed("let v = spoof(1);"),
          "requires a library module")
    build("leakHandleLocal", "import Rows as R; " + fixed("", items="local h: R.ColumnHandle;"),
          "only valid in an extern action signature")
    build("leakHandleAction", "import Rows as R; " + fixed("", "action take(h: R.ColumnHandle) {}"),
          "only valid in an extern action signature")
    build("leakHandleRecord", "import Rows as R; " + fixed("", "record Bad { h: R.ColumnHandle; }"),
          "only valid in an extern action signature")
    build("actionWithoutCall", "import Log as L; " + fixed('let x = L.error(text: "oops");'),
          "requires call")

    custom_lib = directory / "custom_lib"
    custom_lib.mkdir()
    base_lib = Path(__file__).resolve().parents[1] / "library"
    (custom_lib / "Diagnostics.nmf").write_text(
        '@[host_action: "log.error.v1"]\nexport extern action report(text: str);\n'
    )
    custom_prog = 'import Diagnostics as D; ' + fixed('call D.report(text: "custom-lib-ok");')
    custom_nms = build("customHostLib", custom_prog, None, "--library", base_lib, "--library", custom_lib, *ext)
    for mode in ("normal", "vm"):
        log = invoke(engine, data, "--resources", custom_nms, mode)
        assert log.splitlines() == ["log custom-lib-ok", "pass 0 9 0 0 0 0",
                                    "log custom-lib-ok", "pass 1 9 0 0 0 0"], (mode, log)

    (custom_lib / "BadContract.nmf").write_text(
        '@[host_action: "log.error.v1"]\nexport extern action bad(count: int);\n'
    )
    bad_src = directory / "mismatchedHostContract.nmf"
    bad_src.write_text('import BadContract as B; ' + fixed("call B.bad(count: 1);"))
    bad_log = invoke(cli, "--library", base_lib, "--library", custom_lib, *ext,
                     "compile", "--new", bad_src, "-o", bad_src.with_suffix(".nms"), success=False)
    assert "Mismatched host action" in bad_log and "BadContract:" in bad_log, bad_log


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        contracts(Path(tmp), *sys.argv[1:])
