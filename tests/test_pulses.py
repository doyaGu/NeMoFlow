"""Pulse and event contracts. Compare files, physical edges and per-visit engine traces."""
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory

from test_contracts import invoke


def pulses(folder, cli, engine, data, runtime, events):
    library = Path(__file__).resolve().parents[1] / "library"

    def build(name, body, error=None, prelude=""):
        source = folder / (name + ".nmf")
        graph = source.with_suffix(".nms")
        source.write_text(prelude + "script Forward { " + body + " }")
        log = invoke(cli, "--library", library, "compile", "--new", source, "-o", graph, success=not error)
        if error:
            assert error in log and "E_FLOW_SYNTAX" not in log and not graph.exists(), (name, log)
            assert re.search(r":\d+:\d+", log), (name, log)
        return graph

    def reload(graph):
        source = graph.with_suffix(".anchor.nmf")
        invoke(cli, "decompile", "--inline-raw", "--lift", graph, "-o", source)
        rebuilt = graph.with_suffix(".copy.nms")
        invoke(cli, "compile", source, graph, "-o", rebuilt)
        assert graph.read_bytes() == rebuilt.read_bytes()
        return source.read_text()

    def visits(graph, *steps, saved=None, require_vm=False):
        # The first visit activates input zero (engine reset). Later digits
        # activate public inputs by ordinal. +/- are real Enter transitions.
        def trace(mode):
            return invoke(engine, data, "--visits", graph, mode, *steps).splitlines()

        normal, vm = trace("normal"), trace("vm")
        assert normal[-1] == "vm\t0" and vm[-1].startswith("vm\t")
        assert not require_vm or int(vm[-1].split()[1]) > 0
        assert normal[:-1] == vm[:-1], graph
        ids, frames = {}, []
        for row in normal[:-1]:
            if row == "visit":
                frames.append([])
                continue
            kind, *fields = row.split("\t")
            if kind == "edge":
                if saved and not ids:
                    assert tuple(map(int, fields[1:])) == saved
                assert fields[0] not in ids
                ids[fields[0]] = len(ids)
            elif kind in ("send", "wait", "due"):
                frames[-1].append((kind, ids.get(fields[0]), fields[1]))
            else:
                frames[-1].append((kind, *fields))
        assert len(frames) == len(steps)
        return frames

    def runs(frame):
        return [e[1] for e in frame if e[0] == "run" and not e[1].startswith("$flow.") and e[1] != "Forward"]

    def edges(frame):
        return [(e[0], e[1]) for e in frame if e[0] in ("send", "wait", "due")]

    def sent(frame, *ports):
        return [e[2] for e in frame if e[0] == "send" and e[2] in ports]

    # The snapshot must survive the sender's subsequent write. Check a
    # reloaded native graph on both engine paths, including a failed capture.
    lesson = """in go;out good;out bad; pulse p:Reading;
        pout chapter:int=0;
        on go {chapter=3;emit p(make Reading(chapter:chapter,show:true));chapter=7;}
        on p(let {chapter:frozen,show}) {
            if show && frozen==3 && chapter==7 {emit good;} else {emit bad;}
        }"""
    decl = "record Reading { chapter:int; show:bool; } "
    # The two accesses to the published position still require an order.
    build("unorderedLesson", lesson, "without ordering", decl)
    lesson = lesson.replace("on go {", "on go as choose {").replace("show}) {", "show}) as display {")
    lesson += " order choose < display;"
    for name, text, ok in [("lesson", lesson, True),
                           ("captureFault", lesson.replace("chapter:chapter", "chapter:chapter/0"), False)]:
        graph = build(name, text, prelude=decl)
        observations = invoke(events, graph.with_suffix(".nmf").read_text()).splitlines()
        assert observations == (["write 3", "read 3", "emit 2", "write 7", "read 7", "emit 0"]
                                if ok else ["write 3", "read 3", "fault /"]), observations
        frames = visits(graph, "", "0", require_vm=True)
        for frame in frames:
            assert runs(frame).count("p") == int(ok), frame
            assert sent(frame, "good", "bad") == (["good"] if ok else []), frame

    root = "in go; out done; "
    pair = root + "pulse q; go -> q delay visits(2) as fast; go -> q delay visits(4) as slow; q -> done;"
    graph = build("parallel", pair)
    # A contextual keyword may be a real child. Reparse physical path
    # order, delay periods and independent names in an empty directory.
    saved = build("saved", pair.replace("pulse q;", "node timer: Nop;")
                  .replace("-> q ", "-> timer.in[0] ").replace("q ->", "timer.out[0] ->"))
    with TemporaryDirectory() as private:
        source = Path(private) / "main.nmf"
        invoke(cli, "--library", library, "decompile", "--objects", "--lift", saved, "-o", source)
        view = source.read_text()
        assert "timer.out[0] -> done;" in view and "flow " not in view
        assert "script_bindings" not in view and "@[file_id:" not in view
        assert re.findall(r"delay visits\((\d+)\) as \w+;", view) == ["2", "4"]
        assert list(Path(private).iterdir()) == [source]
        out = source.with_suffix(".nms")
        invoke(cli, "--library", library, "compile", "--new", source, "-o", out)
        assert out.read_bytes() == saved.read_bytes()
    # Host-owned script projections also go through the public pulse printer.
    hosted = folder / "host.nmf"
    hosted.write_text("""object platform: Entity3D { name: "Platform"; }
script Motion for &platform {
    in Start; out Done;
    node relay: Nop;
    Start -> relay.in[0];
    relay.out[0] -> Done;
}""")
    doc = folder / "host.nmo"
    invoke(cli, "--library", library, "compile", "--new", hosted, "-o", doc)
    with TemporaryDirectory() as private:
        projection = Path(private) / "hosted.nmf"
        invoke(cli, "--library", library, "decompile", "--objects", "--lift", doc, "-o", projection)
        view = projection.read_text()
        assert "script Motion for &" in view and "Start -> relay.in[0];" in view, view[:420]
        copy = folder / "hosted-copy.nmo"
        invoke(cli, "--library", library, "compile", "--new", projection, "-o", copy)
        assert copy.read_bytes() == doc.read_bytes()
    text = reload(graph)
    delayed = visits(graph, "", "0", "", "", "0", "", "", "", "")
    assert list(map(runs, delayed)) == [[], [], ["q"], [], ["q"], [], ["q"], [], ["q"]]
    assert edges(delayed[0]) == [("wait", 0), ("wait", 1)]
    assert edges(delayed[1]) == [("due", 0)] and edges(delayed[3]) == [("due", 1)]
    assert edges(delayed[4]) == [("wait", 0), ("wait", 1), ("send", 2)]
    assert edges(delayed[5]) == edges(delayed[1]) and edges(delayed[7]) == edges(delayed[3])
    parallel = build("coalesced", pair.replace("visits(2)", "visits(1)").replace("visits(4)", "visits(1)"))
    first, second = visits(parallel, "", "")
    assert edges(first) == [("wait", 0), ("wait", 1), ("due", 0), ("due", 1)]
    assert runs(second) == ["q"] and sent(second, "done") == ["done"]
    assert text.count("node q: Nop") == 1
    ids = re.findall(r"file_id: (\d+)\] link \w+ = go -> q.in\[0\]", text)
    assert len(ids) == len(set(ids)) == 2
    assert re.findall(r"current_delay: (-?\d+), initial_delay: (-?\d+)", text) == [("2", "2"), ("4", "4")]
    assert build("paths", pair.replace(" as fast", "").replace(" as slow", "")).read_bytes() == graph.read_bytes()
    equal = build("equal", root + "go -> done as go; go -> done as done;")
    assert reload(equal).count(" = go -> done ") == 2
    build("mixed", root + "go -> done; go -> done delay visits(1);")
    build("repeated", root + "go -> done as one; go -> done;", "Parallel paths")
    build("ambiguous", pair.replace("visits(4) as slow", "visits(2)"), "Parallel paths")
    build("duplicate", pair.replace("as slow", "as fast"), "Duplicate pulse path")
    build("relayChain", root + "pulse middle; go -> middle -> done;", "direct child")
    build("feedback", root + "go -> done delay visits(2) loops;", "loops marks a loop")

    children = "in go; in other; out finish; node a: Nop; node b: Nop; "
    routes = "go -> b; other -> a; go -> finish delay visits(1); go -> a; other -> b; "
    order = 'activation go: a.in["In 0"] < b; activation other: b < a.in[0];'
    inter = build("interleaved", children + order + routes)
    assert re.findall(r"link (?:wait1 = )?(\w+) -> (\w+)", reload(inter)) == [
        ("go", "a"), ("other", "b"), ("go", "finish"), ("go", "b"), ("other", "a")]
    assert build("ordinary", children + routes).read_bytes() == inter.read_bytes()
    moved = "go -> [a,b]; other -> [b,a]; go -> finish delay visits(1); "
    assert build("moved", children + moved + order).read_bytes() != inter.read_bytes()
    build("aliased", children + 'go -> a; a -> [b,finish]; activation a.out["Out 0"]: finish < b;')
    build("duplicateGroup", children + routes + order + "activation go: b < a;", "Duplicate activation")
    build("sameSlot", children + routes + "activation go: a < a.in[0];", "distinct destinations")
    build("missing", children + "activation go: a < b;", "existing immediate paths")
    build("delayedMember", children + routes + "activation go: b < finish;", "No immediate path")
    build("omitted", children + routes + order + "go -> finish;", "omitted")
    build("parallelGroup", children + "go -> a as left; go -> a as right; go -> b;" + order,
          "distinct destinations")
    build("internal", children + "pulse q; go -> [q,a]; activation go: q < a;", "not relays")
    build("aliasedInput", children + "go -> [a,a.in[0]];", "Repeated pulse")
    inline = "inline block Pair(source e,sink a,sink b) { activation e: a < b; e -> [b,a]; }"
    outputs = "in go; out one; out two; "
    call = "inline t: Pair(e: go, a: one, b: two); "
    assert build("inline", outputs + call, prelude=inline).read_bytes() == build(
        "flat", outputs + "go -> [two,one];").read_bytes()
    build("outside", outputs + "out three; " + call + "go -> three;", "omitted", inline)
    io = "in go; in alt; local x:int=7; local y:int; node copy:Identity(2) writes x; node peek:Identity(x) writes y; "
    fork = "go -> [copy,peek]; "
    ordered = "activation go: copy < peek; "
    build("unordered", io + fork, "access 'x'")
    build("causal", io + "go -> copy -> peek;")
    build("closed", io + fork + ordered)
    build("notClosed", io + fork + ordered + "on alt {}", "access 'x'")
    build("notCompletion", io + "on go { emit copy.in[0]; emit peek.in[0]; }", "access 'x'")

    one = root + "node a:Nop; "
    plain = build("short", one + "on go {emit a;} on a {emit done;}")
    explicit = build("ordinal", one + "on go as send {emit a.in[0];} on a.out[0] as receive {emit done;}")
    follow = build("follow", one + "on go {emit a then out[0] {emit done;}}")
    relay = build("relay", root + "pulse a; on go {emit a;} on a {emit done;}")
    assert plain.read_bytes() == explicit.read_bytes() == follow.read_bytes() == relay.read_bytes()
    for graph in (plain, relay, follow,
                  build("projection", root + "graph c {in fire; out end; fire -> end;} "
                        "on go {emit c.fire;} on c.end {emit done;}"),
                  build("inlined", one + "inline t: H(e:go,b:a); a -> done;",
                        prelude="inline block H(source e,sink b) {on e as notify { emit b; }}"),
                  build("generated", root + "generate group for i in 0..1 {node n:Nop;} "
                        "on go {emit group[0].n;} on group[0].n {emit done;}")):
        invoke(engine, data, "--forward", graph)
    build("startTwice", one + "go -> a -> done; on go {emit a;}", "exclusive start")
    build("secondReader", one + "on go {emit a then out[0] {emit done;}} on a {}", "no other reader")
    build("ambiguousChild", root + "node t:Test; go -> t; on t {emit done;}", "one pulse output")
    build("duplicateEvent", one + "on a {} on a.out[0] {}", "already takes")
    build("hidden", one + "on go {let x = true; emit a then out[0] {if x {emit done;}}}", "cannot read")
    build("anonymousOrder", root + "on go {} order go < missing;", "Unknown handler")
    build("cycle", root + "in right; on go as a {} on right as b {} order a < b; order b < a;", "cycle")

    build("pending", io + "go -> peek; go -> copy delay visits(2);", "next owner visit")
    build("differentSources", io + "go -> copy delay visits(1); alt -> peek delay visits(3);",
          "Pulse conflict on delayed")
    build("pendingOrder", io + fork + ordered + "alt -> peek delay visits(3);", "multiple visits then due")
    build("outer", io + "node relay:Nop; node right:Identity(x) writes y; go -> [relay,right]; "
          "relay -> [copy,peek]; activation relay: copy < peek;", "access 'x'")
    child = "graph c { in start; out first; out second; start -> first; start -> second delay visits(1); }"
    build("sameReturn", io + child + "go -> c; c.first -> copy; c.second -> peek;", "owner return")
    build("priority", io.replace("node copy", "@[priority:100] node copy") + fork, "access 'x'")
    build("cross", io + "graph c(read z:int=x){in run;on run {let a=z;}} go -> [c,copy];", "access 'x'")
    build("outputAlias", io.replace("writes x", "as stored writes x") +
          "go -> copy; on go {let a=stored;}", "access 'pOut 0'")
    build("disjoint", io + "node branch:Test; go -> branch; branch.out[0] -> copy; branch.out[1] -> peek;")
    build("dead", io + "go -> copy; on go {let a=false && x > 0;}")

    saved = build("countdown", root + "go -> done delay visits(2);")
    for i, delays in enumerate([(0, 1), (1, 0), (-3, 2), (2, -1), (0, -32768), (32767, 0)]):
        file = folder / f"saved{i}.nms"
        invoke(engine, data, "--saved-delays", saved, file, *map(str, delays))
        initial = delays[1]
        # Script reset restores the initial delay, including a negative value.
        first, second, reset, again = visits(file, "", "", "R", "", saved=delays)
        assert edges(first) == edges(reset) and edges(second) == edges(again)
        assert edges(first) == ([("send", 0)] if not initial else [("wait", 0)] +
                                ([("due", 0)] if initial <= 1 else []))
        assert edges(second) == ([("due", 0)] if initial == 2 else [])
        reload(file)

    loop = build("loop", root + "node a:Nop; go -> a; a -> done; a -> a delay visits(1) loops;")
    for frame in visits(loop, "", "", ""):
        assert runs(frame) == ["a"] and edges(frame)[-2:] == [("wait", 2), ("due", 2)]
    # A child output is observed on this return even if set by a delayed edge.
    owner = build("owner", root + "graph c{in go;out done;go -> done delay visits(1);} "
                  "node a:Nop; go -> c -> a -> done;")
    visit, = visits(owner, "")
    assert runs(visit) == ["c", "a"] and ("due", None, "done") in visit
    assert edges(visits(inter, "", "01")[1]) == [
        ("send", 0), ("send", 1), ("wait", 2), ("send", 3), ("send", 4), ("due", 2)]

    build("thenOutput", root + "on go { emit done then out[0] {} }", "starts a child node")

    # A waiting dispatcher participates once at priority zero. A later
    # output may push another sibling above it before the first dequeue.
    outer = "in go; out chosen; out home; "
    split = outer + """graph picker {in select; out play; out back; select -> [play,back];}
        node leave:Nop; go -> picker; picker.back -> leave; leave -> home;
        on picker.play {emit chosen;}"""
    common = outer + """node picker:Nop; node leave:Nop;
        go -> picker; picker -> leave; leave -> home; on picker {emit chosen;}"""
    for name, body, expected in (
        ("differentSlots", split, ["home", "chosen"]),
        ("swapped", split.replace("out play; out back;", "out back; out play;"), ["chosen", "home"]),
        ("common", common, ["chosen", "home"]),
        ("urgent", common.replace("node leave", "@[priority:100] node leave"), ["home", "chosen"]),
    ):
        frame, = visits(build(name, body), "", require_vm=True)
        assert sent(frame, "home", "chosen") == expected
        assert sum(e[0] == "run" and e[1].startswith("$flow.batch.") for e in frame) == 1

    # The engine's unstable child sort changes algorithms above eight nodes.
    # Adding handlers must preserve the entire original structural subsequence.
    for count in (2, 8, 9, 16):
        nodes = [f"n{i}" for i in range(count)]
        direct = root + "".join(f"node {n}:Nop; " for n in nodes) + "go -> [" + ",".join(nodes) + "];"
        alone, = visits(build(f"stack{count}", direct), "")
        together = direct + "on go {emit done;} on n0 {emit done;} on n1 {emit done;}"
        mixed, = visits(build(f"together{count}", together), "")
        assert runs(alone) == runs(mixed) and sorted(runs(mixed)) == sorted(nodes)
        assert mixed.index(("run", runs(mixed)[-1], "0")) < next(
            i for i, e in enumerate(mixed) if e[0] == "run" and e[1].startswith("$flow.batch."))
        assert len(sent(mixed, "done")) == 3
        assert sum(e[0] == "run" and e[1].startswith("$flow.batch.") for e in mixed) == 1
    build("overflow", common.replace("node leave", "@[priority:2147483647] node leave"), "no room")

    requests = root + "node a:Nop; node b:Nop; on go {emit a; emit b; emit a;} a -> done; b -> done;"
    frame, = visits(build("requests", requests), "")
    assert sum(e[0] == "run" and e[1].startswith("$flow.emit.") for e in frame) == 3
    assert runs(frame) == ["b", "a"] and len(sent(frame, "done")) == 2
    again = root + "node s:Nop; node a:Nop; node b:Nop; go -> s; s -> [a,b]; b -> a; on a {emit done;}"
    frame, = visits(build("again", again), "")
    assert runs(frame) == ["s", "a", "b", "a"] and len(sent(frame, "done")) == 2
    early, = visits(build("stacked", again.replace("node b", "@[priority:1] node b")), "")
    assert runs(early) == ["s", "b", "a"] and len(sent(early, "done")) == 1

    lifecycle = """in start; in stop; in tick; in also; out direct; out before; out later; out another;
        pin divisor:int=0; lifecycle(start:start, stop:stop);
        tick -> direct;
        on tick {emit before; let x=42 / divisor; if x==1 {emit later;} }
        on also {emit another;}"""
    active = build("failed", lifecycle)
    steps = visits(active, "", "23", "123", "23", "0", "23")
    assert [sent(s, "direct", "before", "later", "another") for s in steps] == [
        [], ["direct", "before", "another"], ["direct"], ["direct"], [], ["direct", "before", "another"]]
    assert [int(e[1]) for step in steps for e in step if e[0] == "fault"] == [0, 1, 0, 0, 0, 1]
    ok = build("success", lifecycle.replace("divisor:int=0", "divisor:int=42"))
    assert sent(visits(ok, "", "23")[1], "before", "later", "another") == ["before", "later", "another"]

    keys = """
    in input;
    out output;
    expose sample.pin["Key Waited"] as pin selectedKey;

    @[behavior_state: {flags: 0x0000820C, priority: 100}]
    node sample: "Key Event" with {
        pin "Key Waited": "Keyboard Key" = key("Enter");
        pout "Key State": bool as isHeld;
    }
    node alreadyDown: "Binary Switch"(isHeld);
    node watchPress: "Key Event" with {
        pin "Key Waited": "Keyboard Key" from selectedKey;
    }
    node waitForRelease: "Key Event" with {
        pin "Key Waited": "Keyboard Key" from selectedKey;
    }

    alreadyDown.True -> waitForRelease.On;
    alreadyDown.False -> watchPress.On;
    waitForRelease.Released -> [waitForRelease.Off, watchPress.On];
    watchPress.Pressed -> output;
    input -> [sample.On, alreadyDown];
    input -> sample.Off delay visits(1) as stopSampling;

    activation waitForRelease.Released: waitForRelease.Off < watchPress.On;
    activation input: sample.On < alreadyDown;
    """

    # One real key is shared by the sampler and both watchers. A held key
    # is not a fresh press. Lowering sampler priority exposes the old value.
    fresh = build("key", keys)
    repeated = visits(fresh, "+", "+0", "-", "+")
    assert ("run", "sample", "0") in repeated[1]
    assert runs(repeated[1]).count("waitForRelease") == 2
    assert [sent(f, "output") for f in repeated] == [[], [], [], ["output"]]
    held = visits(fresh, "+", "+", "-", "+", require_vm=True)
    assert list(map(runs, held)) == [
        ["sample", "alreadyDown", "waitForRelease"], ["sample", "waitForRelease"],
        ["waitForRelease", "watchPress", "waitForRelease"], ["watchPress"]]
    assert edges(held[0]) == [("send", 5), ("send", 6), ("wait", 7), ("send", 0), ("due", 7)]
    assert edges(held[2]) == [("send", 2), ("send", 3)] and edges(held[3]) == [("send", 4)]
    assert ("run", "sample", "0") in held[1] and ("run", "waitForRelease", "0") in held[2]
    released, pressed = visits(fresh, "-", "+")
    assert runs(released)[-1] == "watchPress" and sent(pressed, "output") == ["output"]
    stale = build("stale", keys.replace("priority: 100", "priority: -100"))
    assert sent(visits(stale, "+")[0], "output") == ["output"]
    build("noContract", keys.replace("activation input: sample.On < alreadyDown;", ""), "Key State")

    # Caption owns the choice of arm/draw. The parent owns the listener.
    button = """in go; out home; out armed;
        graph caption {
            in draw; out arm; out drawn;
            node locked: "Binary Switch"(false);
            node render:Nop;
            draw -> locked; locked.False -> render; render -> drawn;
            locked.False -> arm; activation locked.False: render < arm;
        }
        node click:Nop; node advance:Nop;
        go -> caption; caption.arm -> click; caption.drawn -> advance;
        click -> armed; advance -> home;"""
    for name, body, order in (
        ("enabled", button, ["advance", "click"]),
        ("disabled", button.replace("false", "true"), []),
        ("reversed", button.replace("out arm; out drawn;", "out drawn; out arm;"), ["click", "advance"]),
    ):
        step, = visits(build(name, body), "")
        assert [n for n in runs(step) if n in ("advance", "click")] == order

    material = """in go; out arrived; out skip; local ball:int=3; local wood:int=3; local id:int=0;
        node checkMaterial:Test(ball != wood);
        node advance:Op(id + 1) writes id;
        go -> checkMaterial; checkMaterial.True -> arrived;
        checkMaterial.False -> advance; advance -> skip;"""
    match, = visits(build("same", material), "")
    other, = visits(build("different", material.replace("ball:int=3", "ball:int=2")), "")
    assert runs(match) == ["checkMaterial", "advance"] and sent(match, "skip", "arrived") == ["skip"]
    assert runs(other) == ["checkMaterial"] and sent(other, "skip", "arrived") == ["arrived"]
    build("handlerExit", root + "on go as choose {} choose.False -> done;", "direct child")

    # Both branches in the caption hand off through a full cycle, once
    # per owner visit. Request order and execution order are different.
    lesson = """in go; out finished;
        node settle:Nop;
        graph caption {in show;in hide;out shown;out advanced; show -> shown; hide -> advanced;}
        node showBackdrop:Nop; node placeArrows:Nop; node demo:Nop; node goal:Nop;
        go -> settle; settle -> [caption.show,showBackdrop,placeArrows];
        activation settle: caption.show < showBackdrop < placeArrows;
        caption.shown -> demo delay visits(1) loops;
        caption.advanced -> goal delay visits(1) loops;
        goal -> caption.show delay visits(1) loops;
        demo -> caption.hide delay visits(1) loops; goal -> finished;"""
    tutorial = build("tutorial", lesson)
    timeline = visits(tutorial, *[""] * 6, require_vm=True)
    assert list(map(runs, timeline)) == [["settle", "placeArrows", "showBackdrop", "caption"],
                                        ["demo"], ["caption"], ["goal"], ["caption"], ["demo"]]
    assert edges(timeline[0])[:4] == [("send", i) for i in range(4)]
    assert [edges(step)[-1] for step in timeline] == [("due", i) for i in (4, 7, 5, 6, 4, 7)]
    reload(tutorial)


    join = """in start; in stop; in a; in b; out merged; out joined;
        lifecycle(start:start, stop:stop);
        on any(a,b) {emit merged;} on all(a,b) {emit joined;}"""
    hits = visits(build("join", join), "", "2", "2", "3", "23", "2", "1", "0", "3")
    assert [sent(step, "merged", "joined") for step in hits] == [
        [], ["merged"], ["merged"], ["merged", "joined"], ["merged", "joined"],
        ["merged"], [], [], ["merged"]]

    siblings = """in go; out left; out right; out queued;
        graph both {in fire; out a; out b; fire -> [a,b];}
        go -> both;
        on both.b as second {emit right;}
        on both.a as first {emit left;}
        on go {emit queued;}"""
    # Default order is by real slot. A partial order orders the full
    # eligible phase, breaking ties by expanded declaration occurrence.
    for name, clause, expected in (
        ("natural", "", ["queued", "left", "right"]),
        ("partial", "order second < first;", ["right", "left", "queued"]),
    ):
        frame, = visits(build(name, siblings + clause), "")
        assert sent(frame, "queued", "left", "right") == expected
    build("guessed", siblings + 'order "<on #3>" < first;', "Unknown handler")
    build("phase", root + "in start; in stop; lifecycle(start:start,stop:stop);"
          "timer later:frames {emit done;} on go as h {} order later < h;",
          "cannot reverse")
    group = """in go; out first; out second;
        generate row for i in 0..2 {
            node q:Nop; node s:Nop; go -> [q,s];
            on q as left {emit first;} on s as right {emit second;} order right < left;
        }
        on go {}"""
    group_visit, = visits(build("expanded", group), "")
    assert sent(group_visit, "first", "second") == ["second", "first"] * 2


    # A structural input alone cannot admit a batch. Simultaneous Start
    # and Go must consume the relay even if the dispatcher was already queued.
    def scenario(name, body, visits):
        path = folder / (name + ".scn")
        path.with_suffix(".nmf").write_text("script Forward { " + body + " }")
        path.write_text(visits)
        return str(path)

    host = """in Start; in Stop; in Go; out Done; lifecycle(start:Start,stop:Stop);
              reg lit:bool=false;"""
    drive = "visit 1 0 Start\nvisit 2 0 Go\nvisit 3 0 Stop\nvisit 4 0 Start Go\n"
    peer = scenario("peer", host + """
        node relay:Nop {in "In 0"; out "Out 0";}
        node back:Nop {in "In 0"; out "Out 0";}
        Go -> relay.in[0]; back.out[0] -> Done;
        on relay.out[0] {lit = !lit; emit back.in[0];}
        on lifecycle.stop {emit Done;}""", drive)
    chain = scenario("hops", host + """
        pulse sent; pulse received; pulse unused;
        Go -> sent; on sent {emit received;} on received {lit = !lit; emit Done;}""", drive)
    # The reference interpreter consumes an independent pin fixture.
    # Both native implementations must instead evaluate the actual wire.
    sample = "visit 1 0 Start\nvisit 2 0 Go\nexpect emits Done\n"
    read = "on Go {if ready {emit Done;}}"
    computed = scenario("pull", host + "pin ready:bool from ok; wire ok:bool=1 < 2;" + read, sample)
    reference = scenario("fixture", host + "pin ready:bool=true;" + read, sample)
    manifest = folder / "dual.list"
    manifest.write_text(f"{peer}\n{chain}\n{computed}\t{reference}\n")
    scratch = folder / "dual"
    scratch.mkdir()
    assert "3 inline+registered dual" in invoke(runtime, data, scratch, manifest)


if __name__ == "__main__":
    with TemporaryDirectory() as temp:
        pulses(Path(temp), *sys.argv[1:])
