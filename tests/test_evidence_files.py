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
    leaf.write_text("block Relay { in Enter; out Exit; link Enter -> Exit; }\n")
    imported = folder / "imported.nmf"
    imported.write_text('import "leaf.nmf" as inner; script Imported = inner.Relay;\n')
    imports = folder / "imports"
    imports.mkdir()
    target.compile(imports, imported, None)
    imported_policy = target.assess(imports, imported, None)
    leaf.write_text(leaf.read_text() + "// affects source identity, not topology\n")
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


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        exercise(Path(tmp), Target(*map(Path, sys.argv[1:])))
