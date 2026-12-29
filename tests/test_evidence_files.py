"""End-to-end D6 gate against a real CLI, catalog and generation store."""
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from evidence.artifacts import Target, file_hash, read
from evidence.codec import decode
from evidence.proof import Store


def exercise(folder, target):
    # Relative file imports must carry their transitive source identity.
    leaf = folder / "leaf.nmf"
    nested = folder / "nested part"
    nested.mkdir()
    child = nested / "inner.nmf"
    child.write_text("export block Relay {in Enter;out Exit;link Enter->Exit;}\n")
    leaf.write_text('import "./nested part/inner.nmf" as dep; export block Relay {'
                    'in Enter;out Exit;node unit:dep.Relay;'
                    'link Enter->unit.in[0];link unit.out[0]->Exit;}\n')
    imported = folder / "imported.nmf"
    imported.write_text('import "./leaf.nmf" as inner; script Imported = inner.Relay;\n')
    imports = folder / "imports"
    imports.mkdir()
    target.compile(imports, imported, None)
    imported_policy = target.assess(imports, imported, None)
    relocated = folder / "relocated"
    relocated.mkdir()
    (relocated / "nested part").mkdir()
    (relocated / "nested part/inner.nmf").write_bytes(child.read_bytes())
    (relocated / "leaf.nmf").write_bytes(leaf.read_bytes())
    moved_entry = relocated / "moved.nmf"
    moved_entry.write_bytes(imported.read_bytes())
    assert target.assess(imports, moved_entry, None).index() == imported_policy.index()
    child.write_text(child.read_text() + "// affects source identity, not topology\n")
    changed_policy = target.assess(imports, imported, None)
    assert imported_policy.index() != changed_policy.index()
    leaf.unlink()
    try:
        target.assess(imports, imported, None)
    except ValueError as exc:
        assert "IMPORT" in str(exc)
    else:
        raise AssertionError("removed dependency was accepted")
    source = folder / "source.nmf"
    source.write_text("""import operations as O;
script Main {
    in Run; out Done;
    local low:int=0; local high:int=99; local result:int=0;
    wire pick:int=O.Random(low,high);
    node take: Identity(pick) writes result;
    node relay: Nop;
    flow Run -> take -> relay -> Done;
}
""")
    entry = Path(__file__).resolve().parents[1] / "tools/nmf_evidence.py"
    store = folder / "evidence"
    bundle = folder / "published"

    def gate(action, src, out, *options, error=None):
        proc = subprocess.run([sys.executable, "-B", entry, action, src, out, "--cli", target.cli,
                               "--library", target.library, "--data-dir", target.data,
                               "--store", store, *options], text=True, capture_output=True)
        if error is None:
            assert proc.returncode == 0, proc.stderr
            return bytes.fromhex(proc.stdout.split()[-1])
        assert proc.returncode and "E_FLOW_EVIDENCE" in proc.stderr and error in proc.stderr, proc.stderr

    address = gate("publish", source, bundle)
    moved = folder / "moved.nmf"
    moved.write_bytes(source.read_bytes())
    assert gate("verify", moved, bundle) == address
    gate("verify", moved, bundle, "--profile", "libnmo-sync-v3", error="unverified")
    moved.write_text(source.read_text().replace("high:int=99", "high:int=98"))
    gate("verify", moved, bundle, error="rebuild bytes")
    base = bundle / "graph.nms"
    before = file_hash(base)
    anchored = folder / "anchored.nmf"
    target.command("decompile", base, "-o", anchored)
    bound = folder / "bound"
    bound_options = ("--base", base, "--bound")
    bound_key = gate("publish", anchored, bound, *bound_options)
    assert bound_key != address and file_hash(bound / "graph.nms") == before
    assert gate("verify", anchored, bound, *bound_options) == bound_key
    companion = folder / "anchored.raw.nmf"
    companion.write_bytes(companion.read_bytes() + b" ")
    gate("verify", anchored, bound, *bound_options, error="")
    gate("publish", moved, bundle, error="already exists")
    assert file_hash(base) == before
    overlay = folder / "edit.nmf"
    overlay.write_text("""overlay Edit for script("Main") {
        ref a: node<Identity> = path("take");
        ref b: node<Nop> = path("relay");
        ref old: link = edge(a.out[0], b.in[0], initial_delay:0, current_delay:0);
        delete old;
        node bridge: Nop;
        link a.out[0] -> bridge.in[0]; link bridge.out[0] -> b.in[0];
    }
""")
    managed = folder / "managed"
    options = ("--base", base)
    address = gate("publish", overlay, managed, *options)
    assert gate("verify", overlay, managed, *options) == address
    index = store / "index" / address.hex()
    roots = decode(index.read_bytes())
    proof = Store(store).record(roots["Replay"])
    manifest = read(managed / "graph.nms.flow-commit.json")
    assert proof["artifacts"]["generation"].hex() == manifest["generation"]
    assert proof["environment"]["profile"].hex() != manifest["structure_profile_sha256"]
    other = folder / "other"
    other.mkdir()
    target.compile(other, overlay, base)
    assert file_hash(other / "graph.nms") == file_hash(managed / "graph.nms")
    gate("verify", overlay, other, *options, error="unverified")
    patch = managed / "change.patch.json"
    saved = patch.read_bytes()
    patch.write_bytes(saved + b" ")
    gate("verify", overlay, managed, *options, error="")
    patch.write_bytes(saved)
    blob = store / "witnesses" / proof["witness"]["digest"].hex()
    blob.unlink()
    gate("verify", overlay, managed, *options, error="Replay: missing witness")
    shutil.rmtree(store)
    # A damaged immutable witness must block installation even for fresh output.
    gate("publish", source, folder / "first")
    witness = next((store / "witnesses").iterdir())
    witness.write_bytes(b"corrupt")
    gate("publish", source, folder / "blocked", error="conflicting witnesses")
    assert not (folder / "blocked").exists() and file_hash(base) == before

def exercise_host(folder, target, fixture):
    from copy import deepcopy
    from dataclasses import replace
    from evidence.host import obligations
    from evidence.proof import produce, verify, authorize
    store = Store(folder / "host-evidence")

    def rejected(action):
        try:
            action()
        except ValueError:
            return
        raise AssertionError("invalid host evidence was accepted")

    def check(name, text, changes, selected=target, base=None):
        source = folder / (name + ".nmf")
        source.write_text(text)
        work = folder / name
        work.mkdir()
        selected.compile(work, source, base)
        policy = selected.assess(work, source, base)
        assert "HostContracts" in policy.roots
        assert policy.domain["runtime"] == "unverified"
        roots = produce(store, policy)
        verify(store, selected.assess(work, source, base), roots)
        authorize(store, policy, roots)
        for change in changes:
            rows = deepcopy(policy.semantics["hostUses"])
            change(rows)
            rules = dict(policy.rules)
            rules.update(obligations(rows, policy.environment["host"], file_hash(selected.probe)))
            rejected(lambda: verify(store, replace(policy, rules=rules), roots))
        rejected(lambda: verify(store, policy, {k:v for k,v in roots.items() if k != "HostContracts"}))
        rejected(lambda: verify(store, replace(policy, environment=dict(policy.environment,host=b"\0"*32)), roots))
        return policy

    def modify(kind, column, value):
        def apply(rows):
            row = next(r for r in rows if r[0] == kind)
            row[column] = value
        return apply

    check("time-contract", """script Timed {
        in Start; in Stop; in Run; out Done; lifecycle(start:Start,stop:Stop);
        on Run as run { after later(2ms); }
        timer later:time { emit Done; }
    }""", [modify("timer",-1,"0.00000000001"),modify("timer",-2,"262145")])
    structure = """script Components { in Run;
        local floor:Floor=Floor("Bounding Box",true,2,false,true);
        node take:"Get Component" with { pin Variable:Floor=floor;
            pout "Component 1":Geometry; pout "Component 2":bool; pout "Component 3":int;
            add pout "Component 4":bool; add pout "Component 5":bool; }
        flow Run->take;
    }"""
    def reverse_publications(rows):
        indices=[i for i,r in enumerate(rows) if r[0]=="capture-event"]
        for i,r in zip(indices,[rows[i] for i in indices][::-1]): rows[i]=r
    def remove_publication(rows):
        rows.pop(next(i for i,r in enumerate(rows) if r[0]=="capture-event"))
    check("structure-contract",structure,[reverse_publications,remove_publication,
          modify("capture-event",-1,"13"),modify("capture-readback",-1,"13")])
    unknown = folder / "unknown-copier.nmf"
    unknown.write_text('script Unknown {in Run;local floor:Floor=Floor("Bounding Box",true,2,false,true);'
                       'local saved:Floor=Floor("Bounding Box",false,0,false,false);'
                       'node copy:Identity(floor) writes saved;flow Run->copy;}')
    saved = folder / "unknown-copier"
    saved.mkdir()
    target.compile(saved, unknown, None)
    policy = target.assess(saved, unknown, None)
    assert "HostContracts" in policy.roots
    rejected(lambda: authorize(store, policy, produce(store, policy)))
    plain=folder/"plain-structure.nmf"
    plain.write_text('script Plain {local floor:Floor=Floor("Bounding Box",true,2,false,true);}')
    saved=folder/"plain-structure"
    saved.mkdir()
    target.compile(saved,plain,None)
    assert "HostContracts" not in target.assess(saved,plain,None).roots
    dynamic=folder/"dynamic.nmf"
    dynamic.write_text("""script Dynamic { in Start;in Stop;in Run;pin delay:time=2ms;
        lifecycle(start:Start,stop:Stop);on Run as run {after later(delay);}
        timer later:time {} }""")
    saved=folder/"dynamic"
    saved.mkdir()
    target.compile(saved,dynamic,None)
    policy=target.assess(saved,dynamic,None)
    rejected(lambda: authorize(store,policy,produce(store,policy)))
    base=folder/"entity-base.nms"
    subprocess.run([fixture,target.data,base],check=True)
    entity_target=replace(target,profile="libnmo-entity-v1")
    policy=check("entity-contract", """overlay Observe for script("Main") {
        ref a:node<Nop>=path("take"); ref b:node<Nop>=path("relay");
        ref old:link=edge(a.out[0],b.in[0],initial_delay:0,current_delay:0); delete old;
        graph bridge { extern object actor:Entity3D=object("Ball");
            in Start;in Stop;out Done;lifecycle(start:Start,stop:Stop);reg p:vec3;
            on lifecycle.start as run {let v=position(actor);p=v;emit Done;} }
        link a.out[0]->bridge.in[0];link bridge.out[0]->b.in[0];
    }""",[modify("entity",-3,"2"),modify("entity",-1,"0")],entity_target,base)
    static=produce(store,policy,{"entity:0:0/LiveAt":"static"})
    rejected(lambda: verify(store,policy,static))


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        target = Target(*map(Path, sys.argv[1:4]))
        exercise(Path(tmp), target)
        if len(sys.argv) > 4:
            exercise_host(Path(tmp), target, Path(sys.argv[4]))
