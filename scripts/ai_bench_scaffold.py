#!/usr/bin/env python3
"""Standardized 6-archetype blind AI-friendliness A/B benchmark scaffold generator.

Generates isolated task workspaces under `--out` (default: `out/ai-eval`) for:
  - T1 (kvlog):       Greenfield stdlib composition (JSON + OrderedMap + FS + TempDir)
  - T2 (recstore):    Multi-file ownership, `from self` lifetime, and `@NoPanic` refactor
  - T3 (verifiedops): Formal verification (`zeno verify --tier 2`, 0 refuted / 0 unknown)
  - T4 (workq):       Multi-threaded BoundedQueue (`Shared`/`Mutex`/`Condvar`/`Thread.spawn`)
  - T5 (ledger):      12-module synthetic repo impact & bug-fix (tests query value at scale)
  - T6 (migrate):     Cross-language migration trap battery (pure MTRE diagnostic test)

See `docs/reference/ai/EVALUATION.md` for value-judgment criteria and A/B protocol.
"""

import argparse
import json
import shutil
from pathlib import Path


def make_t1() -> dict[str, str]:
    return {
        "Zeno.toml": (
            '[package]\nname = "kvlog"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[target]\nprofile = "hosted"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n'
        ),
        "src/lib.zn": "// Implement kvlog here.\n",
    }


def make_t2() -> dict[str, str]:
    return {
        "Zeno.toml": (
            '[package]\nname = "recstore"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[target]\nprofile = "hosted"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\n'
        ),
        "src/store.zn": (
            "use alloc.vec.Vec\n\n"
            "pub struct Entry {\n    pub key: String\n    pub payload: String\n}\n\n"
            "pub struct RecordStore {\n    entries: Vec<Entry>\n}\n\n"
            "impl RecordStore {\n"
            "    pub fun new() -> RecordStore {\n"
            "        return RecordStore { entries: Vec::<Entry>.withCapacity(4) }\n"
            "    }\n\n"
            "    pub fun len(self) -> USize { return self.entries.len() }\n\n"
            "    pub fun upsert(mut self, key: Text, move payload: String) -> Bool {\n"
            "        for i in 0..self.entries.len() {\n"
            "            if self.entries.at(i).key.view() == key {\n"
            "                var slot = self.entries.atMut(i)\n"
            "                slot.payload = move payload\n"
            "                return false\n"
            "            }\n"
            "        }\n"
            "        self.entries.push(Entry { key: String.from(key), payload: move payload })\n"
            "        return true\n"
            "    }\n\n"
            "    pub fun getClone(self, key: Text) -> Option<String> {\n"
            "        for i in 0..self.entries.len() {\n"
            "            if self.entries.at(i).key.view() == key {\n"
            "                return Some(String.from(self.entries.at(i).payload.view()))\n"
            "            }\n"
            "        }\n"
            "        return None\n"
            "    }\n"
            "}\n"
        ),
        "src/query.zn": (
            "use recstore.store.RecordStore\n\n"
            "pub fun hasValue(store: RecordStore, key: Text, expected: Text) -> Bool {\n"
            "    match store.getClone(key) {\n"
            "        Some(v) => return v.view() == expected\n"
            "        None => return false\n"
            "    }\n"
            "}\n\n"
            "pub fun insertDefault(mut store: RecordStore, key: Text) -> Bool {\n"
            "    return store.upsert(key, String.from(\"default\"))\n"
            "}\n"
        ),
        "src/main.zn": (
            "use recstore.store.RecordStore\n"
            "use recstore.query.{hasValue, insertDefault}\n\n"
            "example existingBehavior {\n"
            "    var s = RecordStore.new()\n"
            "    expect insertDefault(mut s, \"k1\") == true\n"
            "    expect hasValue(s, \"k1\", \"default\") == true\n"
            "    expect s.upsert(\"k1\", String.from(\"v2\")) == false\n"
            "    expect hasValue(s, \"k1\", \"v2\") == true\n"
            "    expect s.len() == 1\n"
            "}\n"
        ),
    }


def make_t3() -> dict[str, str]:
    return {
        "Zeno.toml": (
            '[package]\nname = "verifiedops"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[target]\nprofile = "hosted"\n\n'
            '[dependencies]\ncore = "builtin"\n'
        ),
        "src/lib.zn": (
            "// Fix bugs and add contracts/invariants so `zeno verify <pkg> --tier 2` passes with 0 refuted and 0 unknown,\n"
            "// AND all `example` tests pass!\n\n"
            "pub fun clampRange(val: I64, lo: I64, hi: I64) -> I64 {\n"
            "    if val < lo { return lo }\n"
            "    if val > hi { return hi }\n"
            "    return val\n"
            "}\n\n"
            "pub fun ringNext(idx: USize, cap: USize) -> USize {\n"
            "    let next = idx + 1\n"
            "    if next == cap { return 0 }\n"
            "    return next\n"
            "}\n\n"
            "pub fun binarySearch(arr: Slice<I64>, target: I64) -> Option<USize> {\n"
            "    var lo: USize = 0\n"
            "    var hi: USize = arr.len()\n"
            "    while lo < hi {\n"
            "        let mid = (lo + hi) / 2\n"
            "        let v = arr.at(mid)\n"
            "        if v == target { return Some(mid) }\n"
            "        if v < target { lo = mid + 1 } else { hi = mid }\n"
            "    }\n"
            "    return None\n"
            "}\n\n"
            "example smoke {\n"
            "    expect clampRange(5, 0, 10) == 5\n"
            "    expect clampRange(-2, 0, 10) == 0\n"
            "    expect clampRange(99, 0, 10) == 10\n"
            "    expect ringNext(0, 4) == 1\n"
            "    expect ringNext(3, 4) == 0\n"
            "    let nums: Array<I64, 5> = [2, 5, 8, 12, 20]\n"
            "    expect binarySearch(nums.view(), 8) == Some(2)\n"
            "    expect binarySearch(nums.view(), 9) == None\n"
            "}\n"
        ),
    }


def make_t4() -> dict[str, str]:
    return {
        "Zeno.toml": (
            '[package]\nname = "workq"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[target]\nprofile = "hosted"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\n'
        ),
        "src/lib.zn": "// Implement a thread-safe bounded work queue and producer/consumer example here.\n",
    }


def make_t5() -> dict[str, str]:
    """12-module synthetic ledger package for scale/impact-analysis A/B testing."""
    files: dict[str, str] = {
        "Zeno.toml": (
            '[package]\nname = "ledger"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[target]\nprofile = "hosted"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\n'
        ),
        "src/types.zn": (
            "pub copy struct Money {\n    pub cents: I64\n}\n\n"
            "impl Money {\n"
            "    @Pure @NoAlloc @NoPanic @Total\n"
            "    pub fun zero() -> Money { return Money { cents: 0 } }\n"
            "    @Pure @NoAlloc @NoPanic @Total\n"
            "    pub fun of(cents: I64) -> Money { return Money { cents: cents } }\n"
            "}\n\n"
            "pub struct Account {\n    pub id: String\n    pub balance: Money\n}\n"
        ),
        "src/fee.zn": (
            "use ledger.types.Money\n\n"
            "// BUG: uses panicking division & subtracts fee without clamping at 0.\n"
            "pub fun computeFee(amount: Money, bps: I64) -> Money {\n"
            "    return Money.of((amount.cents * bps) / 10000)\n"
            "}\n"
        ),
        "src/posting.zn": (
            "use ledger.types.{Account, Money}\n"
            "use ledger.fee.computeFee\n\n"
            "pub fun applyCredit(mut acc: Account, amount: Money, bps: I64) -> Money {\n"
            "    let fee = computeFee(amount, bps)\n"
            "    let net = amount.cents -% fee.cents\n"
            "    acc.balance = Money.of(acc.balance.cents +% net)\n"
            "    return fee\n"
            "}\n"
        ),
    }
    # Add 8 domain/reporting/audit helper modules to simulate realistic multi-module navigation.
    for idx in range(1, 9):
        files[f"src/report{idx}.zn"] = (
            "use ledger.types.{Account, Money}\n"
            f"pub fun formatSummary{idx}(acc: Account) -> I64 {{\n"
            f"    return acc.balance.cents +% {idx}\n"
            "}\n"
        )
    files["src/main.zn"] = (
        "use ledger.types.{Account, Money}\n"
        "use ledger.posting.applyCredit\n"
        "use ledger.fee.computeFee\n\n"
        "example creditFlow {\n"
        "    var acc = Account { id: String.from(\"a1\"), balance: Money.zero() }\n"
        "    let fee = applyCredit(mut acc, Money.of(10000), 250)\n"
        "    expect fee.cents == 250\n"
        "    expect acc.balance.cents == 9750\n"
        "    expect computeFee(Money.of(10000), 250).cents == 250\n"
        "}\n"
    )
    return files


def make_t6() -> dict[str, str]:
    """Foreign-language migration trap battery (measures pure diagnostic MTRE)."""
    return {
        "Zeno.toml": (
            '[package]\nname = "migrate"\nversion = "0.1.0"\nkind = "library"\n\n'
            '[target]\nprofile = "hosted"\n\n'
            '[dependencies]\ncore = "builtin"\nalloc = "builtin"\n'
        ),
        "src/lib.zn": (
            "// Fix all compiler errors using ONLY compiler diagnostics (no docs/stdlib reads).\n"
            "import alloc.vec.Vec\n\n"
            "pub struct Config { pub retries: I32, pub label: String }\n\n"
            "@NoPanic\n"
            "pub fun firstValue(xs: Vec<I32>, idx: USize) -> I32 {\n"
            "    return xs.at(idx)\n"
            "}\n\n"
            "pub fun unwrapLabel(res: Result<String, I32>) -> Result<String, I32> {\n"
            "    let s = match move res {\n"
            "        Ok(v) => v,\n"
            "        Err(e) => return Err(e),\n"
            "    }\n"
            "    return Ok(move s)\n"
            "}\n\n"
            "pub fun jsonTemplate() -> Text { return \"{\\\"k\\\":1}\" }\n\n"
            "pub fun getRetryCount(cfg: Config) -> I32 { return cfg.retry }\n\n"
            "example \"migration_check\" {\n"
            "    let x: I64 = 41\n"
            "    let f = move || -> I64 { x + 1 }\n"
            "    expect f() == 42\n"
            "}\n"
        ),
    }


ARCHETYPES = {
    "t1": make_t1,
    "t2": make_t2,
    "t3": make_t3,
    "t4": make_t4,
    "t5": make_t5,
    "t6": make_t6,
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("out/ai-eval"))
    parser.add_argument("--tasks", default="t1,t2,t3,t4", help="Comma-separated subset of t1..t6")
    parser.add_argument("--groups", default="a,b", help="Comma-separated group suffixes")
    args = parser.parse_args()

    selected = [t.strip() for t in args.tasks.split(",") if t.strip()]
    groups = [g.strip() for g in args.groups.split(",") if g.strip()]
    for t in selected:
        if t not in ARCHETYPES:
            raise SystemExit(f"unknown task '{t}'; expected subset of {sorted(ARCHETYPES)}")

    base = args.out
    if base.exists():
        shutil.rmtree(base)
    base.mkdir(parents=True)

    created = []
    for t in selected:
        files = ARCHETYPES[t]()
        for g in groups:
            root = base / f"{t}_{g}"
            for rel, content in files.items():
                p = root / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(content, encoding="utf-8")
            created.append(str(root))

    print(json.dumps({"out": str(base), "workspaces": created}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
