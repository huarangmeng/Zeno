"""Compare installed SDKs on identical, isolated builds of the Zeno compiler."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import statistics
import subprocess
import tempfile
import threading
import time


class HostProbe:
    """An independent sleeper in the parent; a late wakeup isn't compiler CPU time."""

    def __init__(self):
        import resource
        self.usage = lambda: resource.getrusage(resource.RUSAGE_CHILDREN)
        self.stop = threading.Event()
        self.ready = threading.Event()
        self.late_ns = 0
        self.thread = threading.Thread(target=self.watch)

    def watch(self):
        period = 10_000_000
        last = time.perf_counter_ns()
        self.ready.set()
        while True:
            done = self.stop.wait(.01)
            now = time.perf_counter_ns()
            self.late_ns = max(self.late_ns, now - last - period)
            if done:
                return
            last = now

    def start(self):
        self.before = self.usage()
        self.thread.start()
        self.ready.wait()

    def finish(self):
        after = self.usage()
        self.stop.set()
        self.thread.join()
        return dict(parent_max_late_ns=self.late_ns, **{
            k: getattr(after, k) - getattr(self.before, k)
            for k in ("ru_utime", "ru_stime", "ru_majflt", "ru_minflt", "ru_inblock",
                      "ru_oublock", "ru_nvcsw", "ru_nivcsw")})


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--compiler", action="append", type=Path, required=True,
                   help="installed SDK executable; repeat to alternate variants")
    p.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1] / "compiler")
    p.add_argument("--runs", type=int, default=30)
    p.add_argument("--cold-runs", type=int, default=3)
    p.add_argument("--jobs", type=int, default=8)
    p.add_argument("--variant-jobs", type=int, nargs="+",
                   help="one jobs value per --compiler, overriding --jobs for that slot")
    p.add_argument("--variant-emitters", type=int, nargs="+", choices=(1, 2),
                   help="one emitter limit per compiler slot, keeping --jobs fixed")
    p.add_argument("--sample-tree-rss", action="store_true",
                   help="sample summed process-tree RSS with ps; use a separate diagnostic run")
    p.add_argument("--stdlib", choices=("installed", "source"), default="installed")
    p.add_argument("--trace", action="store_true", help="also collect --timings stderr events")
    p.add_argument("--edit-site", choices=("ordinary", "shim-unit"), default="ordinary",
                   help="edit a function body or a static initializer owned by root unit zero")
    p.add_argument("--probe-host", action="store_true",
                   help="sample parent wakeup delay and child CPU/OS counters (Unix only)")
    p.add_argument("--output", type=Path, required=True)
    args = p.parse_args()
    if min(args.runs, args.cold_runs, args.jobs) < 1:
        p.error("runs, cold-runs and jobs must be positive")
    if args.probe_host and os.name != "posix":
        p.error("--probe-host requires Unix child resource accounting")
    exes = [x.resolve(strict=True) for x in args.compiler]
    jobs = args.variant_jobs if args.variant_jobs is not None else [args.jobs] * len(exes)
    if len(jobs) != len(exes) or not all(1 <= j <= 32 for j in jobs):
        p.error("supply one jobs value in 1..32 per compiler")
    if args.variant_emitters and len(args.variant_emitters) != len(exes):
        p.error("supply one emitter count per compiler")
    from_source = args.stdlib == "source"
    env = dict(os.environ, ZENO_STDLIB_FROM_SOURCE="1" if from_source else "0")
    samples = []
    with tempfile.TemporaryDirectory(prefix="zeno-edits-") as tmp:
        root = Path(tmp)
        project = root / "compiler"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("build", "out"))
        source = project / "src/main.zn"
        original = source.read_text()
        marker = "unknown option '"
        if original.count(marker) != 1:
            raise ValueError("expected exactly one diagnostic to edit in src/main.zn")
        if args.edit_site == "shim-unit":
            # A referenced static is owned by root unit zero. All measured
            # edits change just its initializer; the caller body stays fixed.
            original = original.replace('String.from("unknown option \'")',
                'String.from("unknown option ")\n            message.pushFormat(benchRootValue)\n'
                '            message.push(" \'")')
            original += '\nstatic benchRootValue: U64 = 100000\n'
            source.write_text(original)

        def build(slot, phase, iteration, directory, expected=None):
            directory.mkdir(exist_ok=True)
            dest = directory / "program"
            st = directory / "stats.json"
            cmd = [exes[slot], "build", project, "--jobs", str(jobs[slot]), "--cache-dir",
                   directory / "cache", "--stats-json", st, "-o", dest]
            if args.trace:
                cmd.append("--timings")
            probe = HostProbe() if args.probe_host else None
            if probe:
                probe.start()
            child_env = env if not args.variant_emitters else dict(
                env, ZENO_EXPERIMENT_DUAL_EMIT=str(args.variant_emitters[slot] - 1))
            peak_kib = None
            try:
                start = time.perf_counter_ns()
                if args.sample_tree_rss:
                    # Redirect stderr so verbose output cannot block the monitored child.
                    with tempfile.TemporaryFile(mode="w+") as log, subprocess.Popen(
                            cmd, cwd=directory, env=child_env, stdout=log, stderr=log) as child:
                        peak_kib = 0
                        while child.poll() is None:
                            listing = subprocess.check_output(["ps", "-axo", "pid=,ppid=,rss="], text=True)
                            children = {}
                            rss = {}
                            for line in listing.splitlines():
                                pid, ppid, kib = map(int, line.split())
                                children.setdefault(ppid, []).append(pid)
                                rss[pid] = kib
                            todo, total = [child.pid], 0
                            while todo:
                                pid = todo.pop()
                                total += rss.get(pid, 0)
                                todo.extend(children.get(pid, ()))
                            peak_kib = max(peak_kib, total)
                            try:
                                child.wait(timeout=.04)
                            except subprocess.TimeoutExpired:
                                pass
                        log.seek(0)
                        r = subprocess.CompletedProcess(cmd, child.returncode, "", log.read())
                else:
                    r = subprocess.run(cmd, cwd=directory, env=child_env, capture_output=True, text=True)
                wall = time.perf_counter_ns() - start
            finally:
                host = probe.finish() if probe else None
            if r.returncode:
                raise RuntimeError(r.stderr)
            stats = json.loads(st.read_text())
            if phase == "noop":
                if stats["cache_hit_kind"] != "build-hit" or stats["objects_compiled"] or stats["link_time"]:
                    raise RuntimeError("expected a verified no-op build")
            elif phase == "cold" and from_source:
                if stats["packages_compiled"] != 4 or stats["packages_reused"]:
                    raise RuntimeError("source benchmark needs four cold standard packages")
            elif stats["packages_reused"] != 4 or stats["package_objects_compiled"]:
                raise RuntimeError("benchmark needs four matching SDK packages")
            if expected:
                if args.trace and phase == "edit":
                    ids = set(re.findall(r"zeno root-unit id=(\d+) ", r.stderr))
                    if not ids or (("0" in ids) != (args.edit_site == "shim-unit")):
                        raise RuntimeError(f"wrong recompiled units for {args.edit_site}: {ids}")
                diagnostic = subprocess.run([dest, "build", "--bench-invalid"], cwd=directory,
                                       capture_output=True, text=True)
                if diagnostic.returncode == 0 or expected not in diagnostic.stderr + diagnostic.stdout:
                    raise RuntimeError(f"executable did not contain edit {expected}: {diagnostic}")
            samples.append(dict(slot=slot, phase=phase, iteration=iteration, wall_ns=wall,
                                stats=stats, host=host, sampled_tree_peak_kib=peak_kib, trace=[x for x in r.stderr.splitlines()
                                if re.match(r"zeno (root-unit |cache-read |timing unit-|toolchain objects=)", x)]))

        def order(i):
            slots = list(range(len(exes)))
            if len(slots) > 2:
                shift = i % len(slots)
                return slots[shift:] + slots[:shift]
            return slots if i % 2 == 0 else slots[::-1]

        for i in range(args.cold_runs):
            for k in order(i):
                w = root / f"cold-{i}-{k}"
                build(k, "cold", i, w)
                build(k, "noop", i, w)
                if i + 1 < args.cold_runs:
                    shutil.rmtree(w)
        for i in range(args.runs + 1):
            if args.edit_site == "shim-unit":
                number = str(100001 + i)
                label = "unknown option " + number
                source.write_text(original.replace("benchRootValue: U64 = 100000", "benchRootValue: U64 = " + number))
            else:
                label = f"unknown option {i:06d}"
                source.write_text(original.replace(marker, label + " '"))
            for k in order(i):
                build(k, "warmup" if i == 0 else "edit", i,
                      root / f"cold-{args.cold_runs - 1}-{k}", label)
    summary = []
    for slot in range(len(exes)):
        for phase in ("cold", "edit", "noop"):
            times = sorted(r["wall_ns"] for r in samples if r["phase"] == phase and r["slot"] == slot)
            summary.append(dict(slot=slot, phase=phase, count=len(times),
                                median_ns=statistics.median(times), max_ns=times[-1],
                                p95_ns=times[math.ceil(.95 * len(times)) - 1] if len(times) >= 30 else None))
    report = dict(compilers=list(map(str, exes)), jobs=args.jobs, variant_jobs=jobs, system=platform.platform(),
                  host_probe=args.probe_host, variant_emitters=args.variant_emitters,
                  compiler_sha256=[hashlib.sha256(x.read_bytes()).hexdigest() for x in exes],
                  stdlib=args.stdlib, edit_site=args.edit_site, timings=args.trace, summary=summary, samples=samples)
    args.output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
