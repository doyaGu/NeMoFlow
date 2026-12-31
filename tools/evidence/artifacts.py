"""Bind evidence to real source expansion, host, native reload and patch replay."""
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from .codec import digest, encode, key, require
from .proof import Policy, Rule
from .host import obligations


def file_hash(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for part in iter(lambda: stream.read(1 << 18), b""):
            h.update(part)
    return h.digest()


def tree(root):
    require(root.is_dir(), "missing catalog")
    return key({p.relative_to(root).as_posix(): file_hash(p)
                for p in root.rglob("*") if p.is_file()})


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON field")
    return obj


def read(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def adjacent(path, suffix):
    return path.with_name(path.name + suffix)


def run(args):
    proc = subprocess.run(args, capture_output=True)
    if proc.returncode:
        raise ValueError("E_FLOW_EVIDENCE: " + (proc.stderr or proc.stdout).decode(errors="replace"))
    return proc.stdout


def sha(value):
    require(type(value) is str and len(value) == 64 and bytes.fromhex(value).hex() == value, "digest")
    return bytes.fromhex(value)


@dataclass(frozen=True)
class Target:
    cli: Path
    library: Path
    data: Path
    profile: str = ""
    bound: bool = False

    @property
    def probe(self):
        return self.cli.with_name("nmf_evidence_probe" + self.cli.suffix)

    def command(self, *args):
        cmd = [self.cli, "--data-dir", self.data, "--library", self.library]
        if self.profile:
            cmd.extend(["--target", "nmo-ext", "--profile", self.profile])
        return run([*cmd, *args])

    def inspect(self, source, graph=None):
        args = [self.probe, self.library, self.data, source]
        if graph is not None:
            args.extend([self.profile or "-", "--observe", graph])
        elif self.profile:
            args.append(self.profile)
        header, sep, facts = run(args).partition(b"\n")
        dependencies, records, observations = {}, [], []
        for line in facts.splitlines(keepends=True):
            if line.startswith(b"dependency "):
                _, fingerprint, path = line.decode().split()
                path = Path(bytes.fromhex(path).decode()).relative_to(source.resolve().parent).as_posix()
                require(path not in dependencies, "duplicate dependency")
                dependencies[path] = sha(fingerprint)
            elif line.startswith(b"observation "):
                observations.append(line.decode().split()[1:])
            else:
                records.append(line)
        facts = b"".join(records)
        source_hash, rules, structure, host, effects, failures = header.decode().split()
        require(sep and facts, "missing expanded identities")
        return dict(source=sha(source_hash), rules=sha(rules), structure=sha(structure), host=sha(host),
                    facts=digest(facts), dependencies=dependencies, observations=observations, effects=int(effects), failures=int(failures))

    def compile(self, directory, source, base):
        graph = directory / "graph.nms"
        if self.bound:
            require(base is not None, "bound rebuild needs a base")
            self.command("compile", source, base, "-o", graph)
        elif base is None:
            self.command("compile", "--new", source, "-o", graph)
        else:
            self.command("compile", source, base, "--managed", "--emit-patch",
                         directory / "change.patch.json", "-o", graph)
        return graph

    def inputs(self, source, base):
        env = dict(language="0.2", target="libnmo", features=self.profile or "native",
                   compiler=file_hash(self.cli), checker=file_hash(self.probe),
                   library=tree(self.library), catalog=tree(self.data),
                   verifier=key({p.name: file_hash(p) for p in Path(__file__).parent.glob("*.py")}))
        inputs = dict(entry=file_hash(source))
        if base is not None:
            inputs["base"] = file_hash(base)
            for name in ("map", "commit"):
                f = adjacent(base, ".flow-" + name + ".json")
                if f.exists():
                    inputs[name] = file_hash(f)
        return env, inputs

    def assess(self, directory, source, base):
        graph = directory / "graph.nms"
        env, inputs = self.inputs(source, base)
        authored = self.inspect(source)
        host = authored["host"]
        env["host"] = host
        env["profile"] = key(env)
        inputs["imports"] = authored["dependencies"]
        artifacts = dict(graph=file_hash(graph), inputs=inputs)
        with TemporaryDirectory() as tmp:
            work = Path(tmp)
            # Re-elaborate from the caller's inputs. The comparison itself
            # reopens both graphs and checks managed ownership and topology.
            check = self.compile(work, source, base)
            require(file_hash(check) == artifacts["graph"], "rebuild bytes")
            self.command("compare", graph, check)
            saved = work / "reload.nmf"
            self.command("decompile", graph, "--inline-raw", "-o", saved)
            loaded = self.inspect(saved)
            require(loaded["host"] == host, "reload host")
            artifacts["reload"] = file_hash(saved)
            if base is not None and not self.bound:
                artifacts.update(self.managed(graph, check, base, authored, inputs))
            else:
                require(not adjacent(graph, ".flow-commit.json").exists(), "unexpected managed generation")
        current, current_inputs = self.inputs(source, base)
        current_inputs["imports"] = self.inspect(source)["dependencies"]
        require(current_inputs == inputs and all(env[k] == v for k, v in current.items())
                and self.inspect(source) == authored and file_hash(graph) == artifacts["graph"],
                "inputs changed during replay")
        use = "bound" if self.bound else "managed" if base else "standalone"
        subject = dict(use=use, source=authored["source"], expansion=authored["facts"],
                       slots=loaded["facts"], phase="post-reload")
        domain = dict(scope="exact-file", authorization="structural-rebuild",
                      runtime="unverified", optimization="none")
        semantics = dict(protocol="ordered-effects-v1", effects=authored["effects"],
                         failures=authored["failures"], native=loaded["effects"],
                         nativeFailures=loaded["failures"])
        rules = {
            "Environment": (Rule("closed-catalog", (), env),),
            "Expansion": (Rule("checked-source", (("target", "Environment"),), authored),),
            "Reload": (Rule("exact-rebuild", (("input", "Expansion"),), loaded),),
            "Effects": (Rule("conservative", (("slots", "Reload"),), semantics),),
        }
        observed = self.inspect(source, graph)
        require(observed["host"] == host and observed["source"] == authored["source"]
                and observed["facts"] == authored["facts"] and file_hash(graph) == artifacts["graph"],
                "host observation binding")
        host_rules = obligations(observed["observations"], host, file_hash(self.probe))
        rules.update(host_rules)
        roots = ["Effects"]
        if host_rules:
            domain["hostContracts"] = "finite-use-sites"
            semantics["hostUses"] = observed["observations"]
            roots.append("HostContracts")
        if use == "managed":
            rules["Replay"] = (Rule("portable-patch", (("graph", "Reload"),), artifacts),)
            roots.append("Replay")
        return Policy(subject, env, domain, semantics, artifacts, rules, tuple(roots))

    def managed(self, graph, check, base, facts, inputs):
        manifest = adjacent(graph, ".flow-commit.json")
        m = read(manifest)
        generation = sha(m["generation"])
        require(m["schema"] == 3 and m["language"] == "0.5" and m["state"] == "committed" and m["logical_name"] == graph.name
                and m["previous_manifest_sha256"] is None and sha(m["base_graph_sha256"]) == inputs["base"]
                and (sha(m["base_map_sha256"]) if m["base_map_sha256"] else None) == inputs.get("map")
                and sha(m["rules_sha256"]) == facts["rules"]
                and sha(m["structure_profile_sha256"]) == facts["structure"], "manifest identity")
        names = dict(graph="graph.nmo", map="graph.flow-map.json", origin="origin.nmo", patch="patch.json")
        exports = dict(graph=graph, map=adjacent(graph, ".flow-map.json"), patch=graph.parent / "change.patch.json")
        require(set(m["artifacts"]) == set(names) and set(m["exports"]) == set(exports), "artifact roles")
        hashes = {}
        for role, name in names.items():
            path = adjacent(graph, ".flow-artifacts") / generation.hex() / name
            hashes[role] = file_hash(path)
            require(m["artifacts"][role] == dict(path=path.relative_to(graph.parent).as_posix(),
                                                sha256=hashes[role].hex(), length=path.stat().st_size),
                    "generation " + role)
            if role in exports:
                require(m["exports"][role] == dict(path=exports[role].name, previous_sha256=None)
                        and file_hash(exports[role]) == hashes[role], "export " + role)
        ledger = read(exports["map"])
        patch = read(exports["patch"])
        require(ledger["kind"] == "regions.v49" and ledger["schema"] == 49
                and ledger["generation"] == m["generation"]
                and sha(ledger["graph_sha256"]) == hashes["graph"]
                and sha(ledger["origin_sha256"]) == hashes["origin"]
                and all(ledger[k] == m[k] for k in ("rules_sha256", "structure_profile_sha256", "source_sha256"))
                and patch["schema"] == 3 and patch["language"] == m["language"]
                and patch["target_state_sha256"] == m["source_sha256"]
                and hashes["patch"] == file_hash(check.parent / "change.patch.json"), "ledger or patch")
        replay = check.parent / "replay.nms"
        self.command("apply-patch", exports["patch"], base, "-o", replay)
        self.command("compare", graph, replay)
        require(file_hash(replay) == hashes["graph"], "replay bytes")
        # Each isolated invocation owns a different generation nonce.
        for copy in (check, replay):
            other = read(adjacent(copy, ".flow-map.json"))
            other["generation"] = m["generation"]
            require(other == ledger, "replayed ownership")
        return dict(generation=generation, manifest=file_hash(manifest), files=hashes,
                    sourceState=sha(m["source_sha256"]), rules=facts["rules"], structure=facts["structure"])
