"""Regenerate the package codec for fieldless native HIR enums (or check CI drift)."""
import argparse
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "compiler/engine/src"
TYPES = ("ExprKind", "StmtKind", "AccessMode", "ViewKind", "CallKind", "BuiltinOp",
         "UnaryOp", "BinaryOp", "AssignOp", "PatternKind", "GenericArgKind", "ConstKind")


def render(source):
    text = ("//! Tags for fieldless native HIR enums in the package body format.\n"
            "use compiler.cache.codec.{BinReader, BinWriter}\nuse compiler.hir.{" +
            ", ".join("Hir" + n for n in TYPES) + "}\n")
    for name in TYPES:
        typename = "Hir" + name
        body = re.search(r"pub copy enum " + typename + r" \{([^}]+)\}", source)
        if not body:
            raise ValueError(f"missing HIR enum {typename}")
        variants = body[1].split()
        if not all(v.isidentifier() for v in variants):
            raise ValueError(f"{typename} is no longer a fieldless enum")
        text += f"\npub fun put{name}(mut w: BinWriter, value: {typename}) {{\n    match value {{\n"
        text += "".join(f"        .{v} => w.writeU8({i})\n" for i, v in enumerate(variants))
        text += "    }\n}\n"
        text += f"pub fun get{name}(mut r: BinReader) -> Option<{typename}> {{\n    match r.readU8() {{\n"
        text += "".join(f"        {i} => return Some({typename}.{v})\n" for i, v in enumerate(variants))
        text += "        _ => return None\n    }\n}\n"
    return text


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    output = ROOT / "cache/hirTags.zn"
    expected = render((ROOT / "hir.zn").read_text())
    if parser.parse_args().check:
        if output.read_text() != expected:
            raise SystemExit("HIR enum codec is stale; run scripts/generate_hir_tags.py")
    else:
        output.write_text(expected)
