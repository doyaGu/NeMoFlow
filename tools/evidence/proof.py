"""Local policy and replay. Only the caller supplies rules and observations."""
from dataclasses import dataclass
import os
from pathlib import Path
import tempfile

from .codec import LIMIT, decode, digest, encode, key, require


class Store:
    """Install only complete immutable blobs, never replace a previous judgment."""
    def __init__(self, path):
        self.path = Path(path)

    def put(self, kind, address, data):
        folder = self.path / kind
        folder.mkdir(parents=True, exist_ok=True)
        dest = folder / address.hex()
        with tempfile.NamedTemporaryFile(dir=folder) as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
            try:
                os.link(stream.name, dest)
            except FileExistsError:
                require(self.get(kind, address) == data, "conflicting " + kind)
        if os.name == "posix":
            fd = os.open(folder, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)

    def get(self, kind, address):
        require(type(address) is bytes and len(address) == 32, "address")
        with (self.path / kind / address.hex()).open("rb") as stream:
            data = stream.read(LIMIT + 1)
        require(len(data) <= LIMIT, "size")
        return data

    def record(self, address):
        obj = decode(self.get("records", address))
        require(key(obj) == address, "content key")
        return obj


@dataclass(frozen=True)
class Rule:
    # Closed local schema. Dependencies are ordered (role, rule id) pairs.
    strategy: str
    dependencies: tuple
    observation: dict
    verdict: str = "verified"
    reason: str = ""


@dataclass(frozen=True)
class Policy:
    subject: dict
    environment: dict
    domain: dict
    semantics: dict
    artifacts: dict
    rules: dict
    roots: tuple

    def binding(self):
        return dict(subject=self.subject, environment=self.environment, domain=self.domain,
                    semantics=self.semantics, artifacts=self.artifacts)

    def index(self):
        return key(dict(schema=1, revisions={name: 1 for name in self.rules},
                        roots=list(self.roots), **self.binding()))

    def select(self, name, strategy):
        choices = self.rules.get(name, ())
        matches = [r for r in choices if r.strategy == strategy]
        require(len(matches) == 1, name + " unknown or ambiguous strategy")
        return matches[0]


def produce(store, policy, choices=None):
    """Produce a candidate. The caller still has to verify it before indexing."""
    def build(name, path):
        require(name not in path and name in policy.rules, "cyclic or missing rule")
        rule = policy.select(name, (choices or {}).get(name, policy.rules[name][0].strategy))
        edges = {}
        for role, target in rule.dependencies:
            edges.setdefault(role, []).append(build(target, path + [name]))
        data = encode(rule.observation)
        store.put("witnesses", digest(data), data)
        obj = dict(schema=1, rule=dict(id=name, revision=1), dependencies=edges,
                   witness=dict(strategy=rule.strategy, revision=1, digest=digest(data)),
                   status=rule.verdict, reason=rule.reason, **policy.binding())
        store.put("records", key(obj), encode(obj))
        return key(obj)

    return {name: build(name, []) for name in policy.roots}


class Rejected(ValueError):
    def __init__(self, failures):
        priority = {"unsupported": 0, "unverified": 1}
        self.failures = sorted(failures, key=lambda f: (priority[f[0]], len(f[1]), f[2], f[1]))
        verdict, path, _, reason = self.failures[0]
        super().__init__("E_FLOW_EVIDENCE: " + verdict + " " + " -> ".join(path) + ": " + reason)


def verify(store, policy, roots):
    """Recompute the full closure on every use. No cached positive verdicts."""
    require(type(roots) is dict and set(roots) == set(policy.roots), "root obligations")
    failures = []

    def visit(name, address, ancestors, path):
        path = path + (name,)
        require(type(address) is bytes and len(address) == 32 and address not in ancestors,
                " -> ".join(path) + " cycle or invalid address")
        try:
            record = store.record(address)
        except FileNotFoundError as exc:
            raise ValueError("E_FLOW_EVIDENCE: dangling " + " -> ".join(path)) from exc
        binding = policy.binding()
        require(set(record) == set(binding) | {"schema", "rule", "dependencies", "witness", "status", "reason"}
                and type(record["schema"]) is int and record["schema"] == 1
                and encode(record["rule"]) == encode({"id": name, "revision": 1}), name + " schema")
        status, reason = record["status"], record["reason"]
        require(status in ("verified", "unsupported", "unverified") and type(reason) is str
                and (reason == "" if status == "verified" else reason in ("unknown", "denied")),
                name + " status")
        witness = record["witness"]
        require(type(witness) is dict and set(witness) == {"strategy", "revision", "digest"}
                and type(witness["revision"]) is int and witness["revision"] == 1
                and type(witness["digest"]) is bytes and len(witness["digest"]) == 32, name + " witness")
        rule = policy.select(name, witness["strategy"])
        roles = {}
        for role, dependency in rule.dependencies:
            roles.setdefault(role, []).append(dependency)
        edges = record["dependencies"]
        require(type(edges) is dict and set(edges) == set(roles), " -> ".join(path) + " dependencies")
        for role, children in roles.items():
            require(type(edges[role]) is list and len(edges[role]) == len(children), name + " " + role)
            for child, addr in zip(children, edges[role]):
                visit(child, addr, ancestors + (address,), path)

        # Compare against local observations, including their exact field types.
        # Never use issuer status, an executable or a field table from the store.
        for field, expected in binding.items():
            require(type(record[field]) is dict, name + " " + field)
            if encode(record[field]) != encode(expected):
                failures.append(("unverified", path, address, field))
        try:
            data = store.get("witnesses", witness["digest"])
            require(digest(data) == witness["digest"], name + " witness digest")
            if data != encode(rule.observation):
                failures.append(("unverified", path, address, "observation"))
        except FileNotFoundError:
            failures.append(("unverified", path, address, "missing witness"))
        if rule.verdict != "verified":
            failures.append((rule.verdict, path, address, rule.reason))

    for name in policy.roots:
        visit(name, roots[name], (), ())
    if failures:
        raise Rejected(failures)


def authorize(store, policy, candidate=None):
    address = policy.index()
    if candidate is not None:
        verify(store, policy, candidate)
        store.put("index", address, encode(candidate))
    try:
        roots = decode(store.get("index", address))
    except FileNotFoundError as exc:
        raise ValueError("E_FLOW_EVIDENCE: unverified input, artifact or capability profile") from exc
    verify(store, policy, roots)
    return address.hex()
