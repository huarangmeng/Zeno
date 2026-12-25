"""Publish a relocatable source-free package closure, using the compiler's package producer."""
import hashlib
import json
import os
import shutil
import tempfile
from pathlib import Path


def literal(value):
    if isinstance(value, dict):
        return "{ " + ", ".join(f"{json.dumps(k)} = {literal(v)}" for k, v in value.items()) + " }"
    if isinstance(value, list):
        return "[" + ", ".join(literal(i) for i in value) + "]"
    return json.dumps(value, ensure_ascii=False)


def publish(args, build):
    try:
        import tomllib
    except ModuleNotFoundError:
        raise SystemExit("publishing a .zpkg requires Python 3.11 or later") from None
    source, dest = args.project.resolve(), args.dest.resolve()
    if dest.suffix != ".zpkg" or dest.exists():
        raise SystemExit("destination must be a new .zpkg directory")
    exe = args.compiler.resolve()
    nodes, names, active = {}, {}, set()

    def visit(path):
        if path in active:
            raise ValueError(f"dependency cycle: {path}")
        if path in nodes:
            return
        active.add(path)
        manifest = tomllib.loads((path / "Zeno.toml").read_text())
        info = manifest["package"]
        name = info["name"]
        if name in names or name in ("core", "runtime", "alloc", "std"):
            raise ValueError(f"duplicate or reserved package: {name}")
        if info.get("kind", "application") != "library":
            raise ValueError(f"expected library, got {name}")
        names[name] = path
        deps = {}
        for alias, dep in manifest.get("dependencies", {}).items():
            if dep == "builtin":
                continue
            if not isinstance(dep, dict) or "path" not in dep:
                raise ValueError(f"{name}.{alias}: dependency must be available offline")
            target = (path / dep["path"]).resolve()
            visit(target)
            deps[alias] = target
        nodes[path] = (name, manifest, deps)
        active.remove(path)

    visit(source)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        work = Path(tmp)
        package = work / dest.name
        probe = work / "consumer"
        (probe / "src").mkdir(parents=True)
        (probe / "src/main.zn").write_text("pub fun main() {}\n")
        probe_name = "zpkgConsumer"
        while probe_name in names:
            probe_name += "X"
        def use_subject(path):
            (probe / "Zeno.toml").write_text(
                f'[package]\nname = "{probe_name}"\nversion = "0.0.0"\nkind = "application"\n'
                f'[dependencies]\nsubject = {{ path = {literal(os.path.relpath(path, probe))} }}\n')

        use_subject(source)
        outputs = {p: package if p == source else package / "deps" / (n + ".zpkg")
                   for p, (n, _, _) in nodes.items()}
        for release in (False, True):
            run = work / ("release" if release else "dev")
            build(exe, probe, run, release, False, export=True)
            for p, (name, manifest, deps) in nodes.items():
                out = outputs[p]
                store = p if p.suffix == ".zpkg" else run / "cache/build/deps" / name
                for section in ("artifact", "objects"):
                    if section == "objects" and not (store / section).exists():
                        continue
                    shutil.copytree(store / section, out / section, dirs_exist_ok=True)
                shutil.copy2(store / "source.id", out / "source.id")
        for p, (name, manifest, deps) in nodes.items():
            out = outputs[p]
            for alias, target in deps.items():
                manifest["dependencies"][alias] = {"path": os.path.relpath(outputs[target], out)}
            lines = []
            for table, values in manifest.items():
                if table in ("workspace", "tests", "benchmark"):
                    continue
                lines.append(f"[{table}]")
                lines.extend(f"{k} = {literal(v)}" for k, v in values.items())
                lines.append("")
            (out / "Zeno.toml").write_text("\n".join(lines))
            digest = hashlib.sha256()
            for f in sorted(out.rglob("*")):
                rel = f.relative_to(out)
                if not f.is_file() or rel.parts[0] == "deps":
                    continue
                digest.update(rel.as_posix().encode() + b"\0")
                digest.update(hashlib.sha256(f.read_bytes()).digest())
                f.chmod(0o644)
            (out / "package.id").write_text(digest.hexdigest() + "\n")
        for p in package.rglob("*"):
            p.chmod(0o755 if p.is_dir() else 0o644)
        # Probe the distributed graph itself, with new caches and rewritten paths.
        use_subject(package)
        for release in (False, True):
            _, stats, _ = build(exe, probe, work / ("verify-release" if release else "verify-dev"),
                                release, False)
            if stats["packages_reused"] < len(nodes):
                raise RuntimeError("published dependency closure was not reusable")
        package.rename(dest)
    print(dest)
