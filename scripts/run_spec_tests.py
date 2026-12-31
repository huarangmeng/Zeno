#!/usr/bin/env python3
"""跨代统一规格测试驱动（Stage 0 / Stage 1 / Stage 2 共用）。

按 docs/reference/CLI_CONTRACT.md 的退出码、JSON Lines 诊断协议与 tests/spec 标记格式，
通过 `--compiler <path>` 驱动任意一代 `zeno` 驱动执行：

  - tests/spec/compile-pass/*.zn          zeno test   --format json
  - tests/spec/compile-fail/*.zn          zeno check  --format json
  - tests/spec/panic/*.zn                 zeno build + 运行，核对 panic 消息
  - tests/spec/manifest-pass/*.toml       zeno manifest-check
  - tests/spec/manifest-fail/*.toml       zeno manifest-check
  - tests/spec/package-pass/<case>/       zeno package-check
  - tests/spec/package-fail/<case>/       zeno package-check
  - tests/spec/codegen-*/<case>/*.toml     zeno layout-check --format json
  - tests/spec/incremental-*/<case>/*.toml zeno incremental-check --format json
  - compiler/{engine,verify,verifyKernel}/ + lib/zeno/*/  zeno test <pkg> --format json
  - apps/cli/                             zeno test <pkg> --format json
  - examples/*.zn                         zeno test（hello.zn 额外 build + 运行核对）

脚本只依赖 Python 3 标准库。默认从仓库根解析测试路径，也可用
--spec-root / --examples-root 指向临时夹具以测试驱动本身。
"""

from __future__ import annotations

import argparse
import ast
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any, Iterable, Optional, Sequence

ROOT = Path(__file__).resolve().parent.parent
CASE_ENV = threading.local()

EXPECTED_ERROR_RE = re.compile(r"expected-error(?:\[(E\d{4})\])?")
DIAGNOSTIC_COMMAND_KINDS = {
    "test",
    "check",
    "manifest-check",
    "package-check",
    "layout-check",
    "incremental-check",
}
NON_ERROR_SEVERITIES = {"warning", "note", "info", "hint"}

# (分类目录名, 形态, 处理方式)
SPEC_CATEGORIES: tuple[tuple[str, str, str], ...] = (
    ("compile-pass", "zn-file", "pass"),
    ("compile-fail", "zn-file", "fail"),
    ("panic", "zn-file", "pass"),
    ("manifest-pass", "toml-file", "pass"),
    ("manifest-fail", "toml-file", "fail"),
    ("package-pass", "package-dir", "pass"),
    ("package-fail", "package-dir", "fail"),
    ("codegen-pass", "case-dir", "pass"),
    ("codegen-fail", "case-dir", "fail"),
    ("incremental-pass", "case-dir", "pass"),
    ("incremental-fail", "case-dir", "fail"),
    ("context-query", "protocol-dir", "pass"),
    ("patch-preview", "protocol-dir", "pass"),
)

# 包级测试：同时覆盖 src/ 白盒 example 与同级 tests/**/*.zn 黑盒测试。
PACKAGE_TEST_PACKAGES: tuple[tuple[str, str], ...] = (
    ("compiler", "compiler/engine"),
    ("runtime", "lib/zeno/runtime"),
    ("core", "lib/zeno/core"),
    ("alloc", "lib/zeno/alloc"),
    ("std", "lib/zeno/std"),
    ("verifyKernel", "compiler/verifyKernel"),
    ("verify", "compiler/verify"),
    ("cli", "apps/cli"),
)


@dataclass(frozen=True)
class ExpectedMarker:
    file: Path
    line: int
    code: Optional[str]
    text: str


@dataclass
class CommandRecord:
    kind: str
    argv: list[str]
    returncode: Optional[int]
    timed_out: bool
    error: Optional[str]
    stdout_sha256: str
    stderr_tail: str
    duration_ms: int
    diagnostics: list[dict[str, Any]] = field(default_factory=list)
    protocol_errors: list[str] = field(default_factory=list)


@dataclass
class CaseSpec:
    category: str
    name: str
    path: Path
    mode: str  # pass / fail / pending
    shape: str
    skip_reason: Optional[str] = None


@dataclass
class CaseResult:
    category: str
    name: str
    path: str
    status: str  # pass / fail / skip
    reasons: list[str] = field(default_factory=list)
    commands: list[CommandRecord] = field(default_factory=list)


@dataclass
class ProcessResult:
    argv: list[str]
    returncode: Optional[int]
    stdout: bytes = b""
    stderr: bytes = b""
    timed_out: bool = False
    error: Optional[str] = None
    duration_ms: int = 0


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def decode_tail(data: bytes, limit: int = 4000) -> str:
    text = data.decode("utf-8", errors="replace").strip()
    if len(text) <= limit:
        return text
    return "...(truncated)...\n" + text[-limit:]


def read_source(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except UnicodeDecodeError:
        return path.read_text(encoding="utf-8", errors="replace")


def display_path(path: Path, root: Path = ROOT) -> str:
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return str(path)


def compiler_arg(path: Path, root: Path = ROOT) -> str:
    """尽量使用仓库相对路径，保证不同代编译器看到的逻辑路径一致。"""
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return str(path)


def resolve_executable(spec: str) -> tuple[Optional[str], Optional[str]]:
    if not spec:
        return None, "--compiler 不能为空"
    candidate = Path(spec)
    if candidate.exists():
        if not candidate.is_file():
            return None, f"编译器路径不是文件: {spec}"
        resolved = str(candidate.resolve())
        if not os.access(resolved, os.X_OK):
            return None, f"编译器不可执行: {spec}"
        return resolved, None
    has_sep = os.sep in spec or (os.altsep is not None and os.altsep in spec)
    if not has_sep:
        found = shutil.which(spec)
        if found:
            return found, None
    return None, f"找不到编译器: {spec}"


def terminate_process_tree(proc: subprocess.Popen[bytes]) -> None:
    if os.name == "nt":
        try:
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=10,
                check=False,
            )
        except OSError:
            pass
    try:
        proc.kill()
    except OSError:
        pass


def run_command(
    argv: Sequence[str],
    cwd: Path,
    timeout: float,
) -> ProcessResult:
    started = time.monotonic()
    try:
        proc = subprocess.Popen(
            list(argv),
            cwd=str(cwd),
            env=getattr(CASE_ENV, "env", None),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
    except OSError as exc:
        elapsed = int((time.monotonic() - started) * 1000)
        return ProcessResult(
            argv=list(argv),
            returncode=None,
            timed_out=False,
            error=f"无法执行命令: {exc}",
            duration_ms=elapsed,
        )
    try:
        stdout, stderr = proc.communicate(timeout=timeout)
        elapsed = int((time.monotonic() - started) * 1000)
        return ProcessResult(
            argv=list(argv),
            returncode=proc.returncode,
            stdout=stdout or b"",
            stderr=stderr or b"",
            duration_ms=elapsed,
        )
    except subprocess.TimeoutExpired:
        terminate_process_tree(proc)
        try:
            stdout, stderr = proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            stdout, stderr = b"", b""
        elapsed = int((time.monotonic() - started) * 1000)
        return ProcessResult(
            argv=list(argv),
            returncode=None,
            stdout=stdout or b"",
            stderr=stderr or b"",
            timed_out=True,
            error=f"超时（{timeout:g}s）",
            duration_ms=elapsed,
        )


def parse_diagnostics(raw: bytes) -> tuple[list[dict[str, Any]], list[str]]:
    diagnostics: list[dict[str, Any]] = []
    protocol_errors: list[str] = []
    text = raw.decode("utf-8", errors="replace")
    for lineno, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if not stripped:
            continue
        try:
            value = json.loads(stripped)
        except json.JSONDecodeError as exc:
            protocol_errors.append(
                f"stdout 第 {lineno} 行不是合法 JSON 诊断: {exc.msg}: {stripped[:160]}"
            )
            continue
        if not isinstance(value, dict):
            protocol_errors.append(
                f"stdout 第 {lineno} 行不是 JSON 对象: {stripped[:160]}"
            )
            continue
        version = value.get("schemaVersion")
        if version is not None and version != 1:
            protocol_errors.append(
                f"stdout 第 {lineno} 行 schemaVersion={version!r}，期望 1"
            )
        diagnostics.append(value)
    return diagnostics, protocol_errors


def diagnostic_span(diag: dict[str, Any]) -> tuple[Optional[str], Optional[int]]:
    span = diag.get("primarySpan")
    if not isinstance(span, dict):
        span = {}
    raw_file = span.get("file", diag.get("file"))
    raw_line = span.get("startLine", diag.get("line"))
    file_value: Optional[str]
    if raw_file is None:
        file_value = None
    else:
        file_value = str(raw_file)
    line_value: Optional[int]
    try:
        line_value = int(raw_line) if raw_line is not None else None
    except (TypeError, ValueError):
        line_value = None
    return file_value, line_value


def is_error_diagnostic(diag: dict[str, Any]) -> bool:
    severity = str(diag.get("severity", "error")).lower()
    return severity not in NON_ERROR_SEVERITIES


def is_staged_diagnostic(diag: dict[str, Any]) -> bool:
    return bool(diag.get("isStaged", False)) or bool(diag.get("feature"))


def diagnostic_summary(diag: dict[str, Any]) -> str:
    file_value, line_value = diagnostic_span(diag)
    code = diag.get("code", "<no-code>")
    message = diag.get("message", "")
    location = file_value or "<unknown-file>"
    if line_value is not None:
        location += f":{line_value}"
    if message:
        return f"{code} at {location}: {message}"
    return f"{code} at {location}"


def paths_equivalent(
    diag_file: Optional[str],
    expected: Path,
    root: Path,
) -> bool:
    # 契约要求配置错误指向清单；某些最小 driver 可能省略 file，
    # 单文件检查时按目标文件匹配，避免误报协议细节。
    if not diag_file:
        return True
    raw = str(diag_file).strip()
    if not raw:
        return True
    normalized = raw.replace("\\", "/")
    while normalized.startswith("./"):
        normalized = normalized[2:]
    expected_abs = os.path.realpath(str(expected))
    try:
        expected_rel = expected.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        expected_rel = None

    if normalized == expected_abs or normalized == str(expected):
        return True
    if expected_rel is not None and normalized == expected_rel:
        return True

    if os.path.isabs(normalized) or re.match(r"^[A-Za-z]:/", normalized):
        if os.path.realpath(normalized) == expected_abs:
            return True
    else:
        bases = [root, Path.cwd(), expected.parent]
        try:
            bases.append(Path.cwd())
        except OSError:
            pass
        for base in bases:
            try:
                candidate = os.path.realpath(str((base / normalized).resolve()))
            except OSError:
                candidate = os.path.realpath(str(base / normalized))
            if candidate == expected_abs:
                return True

    forms = {normalized}
    if expected_rel is not None:
        forms.add(expected_rel)
    forms.add(str(expected))
    forms.add(expected_abs)
    for form in forms:
        form_norm = form.replace("\\", "/")
        if normalized == form_norm:
            return True
        if form_norm.endswith("/" + normalized):
            return True
        if normalized.endswith("/" + form_norm):
            return True
    # 许多编译器把清单/源码的 primarySpan.file 写成 basename；
    # 若诊断给出了具体目录，则前面必须已通过绝对/相对/后缀路径校验。
    if "/" not in normalized and normalized == expected.name:
        return True
    return False


def extract_markers_from_text(path: Path, text: str) -> list[ExpectedMarker]:
    markers: list[ExpectedMarker] = []
    for lineno, line in enumerate(text.splitlines(), 1):
        for match in EXPECTED_ERROR_RE.finditer(line):
            markers.append(
                ExpectedMarker(
                    file=path,
                    line=lineno,
                    code=match.group(1),
                    text=line.strip(),
                )
            )
    return markers


def extract_markers(path: Path, shape: str) -> list[ExpectedMarker]:
    if shape == "package-dir":
        markers: list[ExpectedMarker] = []
        files = sorted(
            (p for p in path.rglob("*") if p.is_file()),
            key=lambda p: p.relative_to(path).as_posix(),
        )
        for file_path in files:
            try:
                text = read_source(file_path)
            except OSError:
                continue
            markers.extend(extract_markers_from_text(file_path, text))
        return markers
    return extract_markers_from_text(path, read_source(path))


def match_markers(
    markers: Sequence[ExpectedMarker],
    diagnostics: Sequence[dict[str, Any]],
    root: Path,
    *,
    reject_staged: bool = False,
) -> list[ExpectedMarker]:
    error_diags = [
        d
        for d in diagnostics
        if is_error_diagnostic(d)
        and not (reject_staged and is_staged_diagnostic(d))
    ]
    used = [False] * len(error_diags)
    unmatched: list[ExpectedMarker] = []
    # 带错误码的标记优先匹配，避免同行无码标记吃掉唯一诊断。
    indexed = list(enumerate(markers))
    indexed.sort(key=lambda item: (item[1].code is None, item[1].line, item[0]))
    for _, marker in indexed:
        matched = False
        for idx, diag in enumerate(error_diags):
            if used[idx]:
                continue
            file_value, line_value = diagnostic_span(diag)
            if line_value != marker.line:
                continue
            if marker.code is not None and str(diag.get("code", "")) != marker.code:
                continue
            if not paths_equivalent(file_value, marker.file, root):
                continue
            help_lines = diag.get("help", [])
            _, wants_help, fragment = marker.text.partition("expected-help:")
            if wants_help and not any(fragment.strip() in line for line in help_lines):
                continue
            if "expected-no-help" in marker.text and help_lines:
                continue
            used[idx] = True
            matched = True
            break
        if not matched:
            unmatched.append(marker)
    return unmatched


def marker_label(marker: ExpectedMarker, root: Path) -> str:
    code = f" {marker.code}" if marker.code else ""
    return f"{display_path(marker.file, root)}:{marker.line}{code}"


def make_command_record(
    kind: str,
    result: ProcessResult,
    parse_json: bool,
) -> CommandRecord:
    if parse_json:
        diagnostics, protocol_errors = parse_diagnostics(result.stdout)
    else:
        diagnostics, protocol_errors = [], []
    return CommandRecord(
        kind=kind,
        argv=result.argv,
        returncode=result.returncode,
        timed_out=result.timed_out,
        error=result.error,
        stdout_sha256=sha256_hex(result.stdout),
        stderr_tail=decode_tail(result.stderr),
        duration_ms=result.duration_ms,
        diagnostics=diagnostics,
        protocol_errors=protocol_errors,
    )


def make_structured_command_record(
    kind: str,
    result: ProcessResult,
) -> tuple[CommandRecord, Optional[dict[str, Any]]]:
    record = make_command_record(kind, result, parse_json=False)
    text = result.stdout.decode("utf-8", errors="replace").strip()
    if not text:
        record.protocol_errors.append(f"{kind}: stdout 为空，期望 JSON 对象")
        return record, None
    try:
        value = json.loads(text)
    except json.JSONDecodeError as exc:
        record.protocol_errors.append(
            f"{kind}: stdout 不是合法 JSON: {exc.msg}: {text[:160]}"
        )
        return record, None
    if not isinstance(value, dict):
        record.protocol_errors.append(f"{kind}: stdout 顶层不是 JSON 对象")
        return record, None
    version = value.get("schemaVersion")
    if version != 1:
        record.protocol_errors.append(
            f"{kind}: schemaVersion={version!r}，期望 1"
        )
    raw_diagnostics = value.get("diagnostics", [])
    if not isinstance(raw_diagnostics, list):
        record.protocol_errors.append(f"{kind}: diagnostics 不是数组")
        return record, value
    diagnostics: list[dict[str, Any]] = []
    for index, item in enumerate(raw_diagnostics):
        if not isinstance(item, dict):
            record.protocol_errors.append(
                f"{kind}: diagnostics[{index}] 不是 JSON 对象"
            )
            continue
        diag_version = item.get("schemaVersion")
        if diag_version is not None and diag_version != 1:
            record.protocol_errors.append(
                f"{kind}: diagnostics[{index}].schemaVersion={diag_version!r}，期望 1"
            )
        diagnostics.append(item)
    record.diagnostics = diagnostics
    return record, value


def expected_error_texts(path: Path) -> list[str]:
    texts: list[str] = []
    for line in read_source(path).splitlines():
        index = line.find("expected-error")
        if index < 0:
            continue
        rest = line[index + len("expected-error") :].strip()
        if rest.startswith("["):
            close = rest.find("]")
            if close >= 0:
                rest = rest[close + 1 :].strip()
        if rest.startswith(":"):
            rest = rest[1:].strip()
        if rest:
            texts.append(rest)
    return texts


def check_structured_expectations(
    category: str,
    toml_path: Path,
    toml_data: dict[str, Any],
    result_obj: dict[str, Any],
    record: CommandRecord,
    reasons: list[str],
) -> None:
    diagnostics = record.diagnostics
    error_diagnostics = [d for d in diagnostics if is_error_diagnostic(d)]
    expect = toml_data.get("expect", {})
    if category == "codegen-pass":
        layout_lines = [str(line) for line in result_obj.get("layout", [])]
        mir_lines = [str(line) for line in result_obj.get("mir", [])]
        for needle in expect.get("layout", {}).get("contains", []):
            if not any(str(needle) in line for line in layout_lines):
                reasons.append(f"layout-check: 布局输出缺少 '{needle}'")
        for forbidden in expect.get("mir", {}).get("forbid", []):
            if any(str(forbidden) in line for line in mir_lines):
                reasons.append(f"layout-check: MIR 摘要不应包含 '{forbidden}'")
    elif category == "codegen-fail":
        expected_error = expect.get("error")
        if expected_error:
            if not any(
                str(expected_error) in str(d.get("message", ""))
                for d in error_diagnostics
            ):
                reasons.append(
                    f"layout-check: 缺少错误消息 '{expected_error}'"
                )
        layout_lines = [
            str(line)
            for line in list(result_obj.get("layout", []))
            + list(result_obj.get("badLayout", []))
        ]
        for needle in toml_data.get("badLayout", {}).get("contains", []):
            if not any(str(needle) in line for line in layout_lines):
                reasons.append(f"layout-check: badLayout 输出缺少 '{needle}'")
        for marker in expected_error_texts(toml_path):
            if not any(
                marker in str(d.get("message", "")) for d in error_diagnostics
            ):
                reasons.append(
                    f"layout-check: JSON 诊断未匹配 expected-error '{marker}'"
                )
    elif category == "incremental-pass":
        for key in ("recheck", "recodegen", "invalidateDownstream", "keepValid"):
            if key not in expect:
                continue
            expected_values = [str(item) for item in expect.get(key, [])]
            actual_values = [str(item) for item in result_obj.get(key, [])]
            if actual_values != expected_values:
                reasons.append(
                    f"incremental-check: {key}={actual_values!r}，期望 {expected_values!r}"
                )
        if "diagnosticOrderStable" in expect:
            expected_stable = bool(expect["diagnosticOrderStable"])
            actual_stable = bool(result_obj.get("diagnosticOrderStable"))
            if actual_stable != expected_stable:
                reasons.append(
                    "incremental-check: diagnosticOrderStable="
                    f"{actual_stable!r}，期望 {expected_stable!r}"
                )
        if "reason" in expect:
            expected_reason = str(expect["reason"])
            actual_reason = str(result_obj.get("reason", ""))
            if actual_reason != expected_reason:
                reasons.append(
                    f"incremental-check: reason={actual_reason!r}，期望 {expected_reason!r}"
                )
    elif category == "incremental-fail":
        markers = expected_error_texts(toml_path)
        if not markers and not error_diagnostics:
            reasons.append("incremental-check: 未产生 error 诊断")
        for marker in markers:
            if not any(
                marker in str(d.get("message", "")) for d in error_diagnostics
            ):
                reasons.append(
                    f"incremental-check: JSON 诊断未匹配 expected-error '{marker}'"
                )


def run_structured_case(
    compiler: str,
    case: CaseSpec,
    timeout: float,
    root: Path,
) -> CaseResult:
    reasons: list[str] = []
    commands: list[CommandRecord] = []
    subcommand = (
        "layout-check" if case.category.startswith("codegen") else "incremental-check"
    )
    if case.path.is_file():
        toml_path = case.path
    elif case.path.is_dir():
        toml_files = sorted(case.path.glob("*.toml"))
        if not toml_files:
            return CaseResult(
                category=case.category,
                name=case.name,
                path=display_path(case.path, root),
                status="fail",
                reasons=[f"{subcommand}: 目录内没有 .toml 用例文件"],
            )
        toml_path = toml_files[0]
    else:
        return CaseResult(
            category=case.category,
            name=case.name,
            path=display_path(case.path, root),
            status="fail",
            reasons=[f"{subcommand}: 用例路径不存在"],
        )

    argv = [
        compiler,
        subcommand,
        compiler_arg(toml_path, root),
        "--json",
    ]
    result = run_command(argv, root, timeout)
    record, parsed = make_structured_command_record(subcommand, result)
    commands.append(record)

    err = invocation_error(record)
    if err is not None:
        reasons.append(f"{subcommand}: {err}")
    else:
        expected_exit = 0 if case.mode == "pass" else 1
        if record.returncode != expected_exit:
            suffix = f"; stderr: {record.stderr_tail}" if record.stderr_tail else ""
            reasons.append(
                f"{subcommand}: 退出码 {record.returncode}，期望 {expected_exit}{suffix}"
            )
        check_protocol(record, reasons)
        if parsed is None:
            reasons.append(f"{subcommand}: 缺少结构化 JSON 结果")
        else:
            if case.mode == "pass":
                check_zero_errors(record, reasons)
            else:
                errors = [d for d in record.diagnostics if is_error_diagnostic(d)]
                if not errors:
                    reasons.append(f"{subcommand}: 未产生 error 诊断")
            try:
                toml_data = tomllib.loads(read_source(toml_path))
            except tomllib.TOMLDecodeError as exc:
                reasons.append(f"{subcommand}: TOML 解析失败: {exc}")
            else:
                check_structured_expectations(
                    case.category,
                    toml_path,
                    toml_data,
                    parsed,
                    record,
                    reasons,
                )

    return CaseResult(
        category=case.category,
        name=case.name,
        path=display_path(case.path, root),
        status="pass" if not reasons else "fail",
        reasons=reasons,
        commands=commands,
    )


def invocation_error(record: CommandRecord) -> Optional[str]:
    if record.error:
        return record.error
    if record.timed_out:
        return "命令超时"
    if record.returncode is None:
        return "命令未正常退出"
    return None


def check_protocol(record: CommandRecord, reasons: list[str]) -> None:
    for message in record.protocol_errors:
        reasons.append(f"{record.kind}: {message}")


def check_zero_errors(record: CommandRecord, reasons: list[str]) -> None:
    errors = [d for d in record.diagnostics if is_error_diagnostic(d)]
    if errors:
        shown = "; ".join(diagnostic_summary(d) for d in errors[:4])
        if len(errors) > 4:
            shown += f"; ...(+{len(errors) - 4})"
        reasons.append(f"{record.kind}: 出现 {len(errors)} 条 error 诊断: {shown}")


def run_diag_command(
    compiler: str,
    subcommand: str,
    target: Path,
    timeout: float,
    root: Path,
    *,
    parse_json: bool = True,
    extra_args: Sequence[str] = (),
) -> CommandRecord:
    argv = [
        compiler,
        subcommand,
        compiler_arg(target, root),
        *extra_args,
        "--json",
    ]
    result = run_command(argv, root, timeout)
    return make_command_record(subcommand, result, parse_json)


def check_command_success(
    record: CommandRecord,
    reasons: list[str],
    *,
    expected_exit: int = 0,
    check_json: bool = True,
) -> None:
    err = invocation_error(record)
    if err is not None:
        reasons.append(f"{record.kind}: {err}")
        return
    if record.returncode != expected_exit:
        suffix = f"; stderr: {record.stderr_tail}" if record.stderr_tail else ""
        reasons.append(
            f"{record.kind}: 退出码 {record.returncode}，期望 {expected_exit}{suffix}"
        )
    if check_json:
        check_protocol(record, reasons)
        if expected_exit == 0:
            check_zero_errors(record, reasons)


def check_fail_command(
    record: CommandRecord,
    markers: Sequence[ExpectedMarker],
    root: Path,
    reasons: list[str],
    *,
    reject_staged: bool = False,
) -> None:
    err = invocation_error(record)
    if err is not None:
        reasons.append(f"{record.kind}: {err}")
        return
    if record.returncode != 1:
        suffix = f"; stderr: {record.stderr_tail}" if record.stderr_tail else ""
        reasons.append(
            f"{record.kind}: 退出码 {record.returncode}，期望 1（源码/清单/包检查失败）{suffix}"
        )
    check_protocol(record, reasons)
    if not markers:
        reasons.append(f"{record.kind}: 夹具中没有 expected-error 标记")
        return
    unmatched = match_markers(
        markers, record.diagnostics, root, reject_staged=reject_staged
    )
    if unmatched:
        details = ", ".join(marker_label(m, root) for m in unmatched[:6])
        if len(unmatched) > 6:
            details += f", ...(+{len(unmatched) - 6})"
        reasons.append(f"{record.kind}: 缺少同行同码 error 诊断: {details}")
        errors = [d for d in record.diagnostics if is_error_diagnostic(d)]
        staged = [d for d in errors if is_staged_diagnostic(d)]
        if reject_staged and staged:
            reasons.append(
                f"{record.kind}: 不允许用 staged/未实现诊断通过 compile-fail: "
                + "; ".join(diagnostic_summary(d) for d in staged[:3])
            )
        if errors:
            got = "; ".join(diagnostic_summary(d) for d in errors[:4])
            reasons.append(f"{record.kind}: 实际诊断: {got}")
        else:
            reasons.append(f"{record.kind}: 未产生任何 error 诊断")


def hello_expected_stdout(path: Path) -> bytes:
    """从 hello.zn 提取 println 字面量；解析失败时回退到契约固定文本。"""
    source = read_source(path)
    match = re.search(r'io\.println\("((?:[^"\\]|\\.)*)"\)', source)
    if match:
        raw = match.group(1)
        try:
            value = ast.literal_eval('"' + raw + '"')
            if isinstance(value, str):
                return (value + "\n").encode("utf-8")
        except (SyntaxError, ValueError):
            pass
    return b"Hello, Zeno!\n"


def run_example_case(
    compiler: str,
    case: CaseSpec,
    timeout: float,
    root: Path,
) -> CaseResult:
    reasons: list[str] = []
    commands: list[CommandRecord] = []

    staged_markers = extract_markers(case.path, case.shape)
    if staged_markers:
        check_record = run_diag_command(compiler, "check", case.path, timeout, root, parse_json=True)
        commands.append(check_record)
        check_command_success(check_record, reasons)
        test_record = run_diag_command(compiler, "test", case.path, timeout, root, parse_json=True)
        commands.append(test_record)
        check_fail_command(test_record, staged_markers, root, reasons)
        for diagnostic in test_record.diagnostics:
            if is_error_diagnostic(diagnostic) and not is_staged_diagnostic(diagnostic):
                reasons.append(f"test: 预期延期特性诊断，实际 {diagnostic_summary(diagnostic)}")
        return CaseResult(
            category=case.category,
            name=case.name,
            path=display_path(case.path, root),
            status="pass" if not reasons else "fail",
            reasons=reasons,
            commands=commands,
        )

    test_argv = [compiler, "test", compiler_arg(case.path, root)]
    test_result = run_command(test_argv, root, timeout)
    test_record = make_command_record("test", test_result, parse_json=False)
    commands.append(test_record)
    err = invocation_error(test_record)
    if err is not None:
        reasons.append(f"test: {err}")
    elif test_record.returncode != 0:
        suffix = (
            f"; stderr: {test_record.stderr_tail}" if test_record.stderr_tail else ""
        )
        reasons.append(f"test: 退出码 {test_record.returncode}，期望 0{suffix}")

    if case.path.name == "hello.zn":
        expected = hello_expected_stdout(case.path)
        run_outputs: dict[str, bytes] = {}
        with tempfile.TemporaryDirectory(prefix="zeno-spec-hello-") as temp_dir:
            temp_root = Path(temp_dir)
            target_rel = compiler_arg(case.path, root)
            for mode, release in (("debug", False), ("release", True)):
                output_path = temp_root / f"hello-{mode}"
                build_argv = [compiler, "build", target_rel]
                if release:
                    build_argv.append("--release")
                build_argv.extend(["--emit", "bin", "-o", str(output_path)])
                build_result = run_command(build_argv, root, timeout)
                build_record = make_command_record(
                    f"build-{mode}", build_result, parse_json=False
                )
                commands.append(build_record)
                build_err = invocation_error(build_record)
                if build_err is not None:
                    reasons.append(f"build-{mode}: {build_err}")
                    continue
                if build_record.returncode != 0:
                    suffix = (
                        f"; stderr: {build_record.stderr_tail}"
                        if build_record.stderr_tail
                        else ""
                    )
                    reasons.append(
                        f"build-{mode}: 退出码 {build_record.returncode}，期望 0{suffix}"
                    )
                    continue
                actual_output_path = output_path
                if not actual_output_path.is_file():
                    exe_candidate = Path(str(output_path) + ".exe")
                    if exe_candidate.is_file():
                        actual_output_path = exe_candidate
                if not actual_output_path.is_file():
                    reasons.append(f"build-{mode}: 未生成产物 {output_path}")
                    continue
                if os.name != "nt" and not os.access(str(actual_output_path), os.X_OK):
                    reasons.append(f"build-{mode}: 产物不可执行 {actual_output_path}")
                    continue
                run_result = run_command([str(actual_output_path)], temp_root, timeout)
                run_record = make_command_record(
                    f"run-{mode}", run_result, parse_json=False
                )
                commands.append(run_record)
                run_err = invocation_error(run_record)
                if run_err is not None:
                    reasons.append(f"run-{mode}: {run_err}")
                    continue
                if run_record.returncode != 0:
                    reasons.append(
                        f"run-{mode}: 退出码 {run_record.returncode}，期望 0; stderr: {run_record.stderr_tail}"
                    )
                run_outputs[mode] = run_result.stdout
                if run_result.stdout != expected:
                    reasons.append(
                        "run-{}: stdout={!r}，期望 {!r}".format(
                            mode,
                            run_result.stdout.decode("utf-8", errors="replace"),
                            expected.decode("utf-8", errors="replace"),
                        )
                    )
        if "debug" in run_outputs and "release" in run_outputs:
            if run_outputs["debug"] != run_outputs["release"]:
                reasons.append("hello.zn: Debug 与 Release 的运行输出不一致")

    return CaseResult(
        category=case.category,
        name=case.name,
        path=display_path(case.path, root),
        status="pass" if not reasons else "fail",
        reasons=reasons,
        commands=commands,
    )


def run_panic_case(compiler: str, case: CaseSpec, timeout: float, root: Path) -> CaseResult:
    expected = re.search(r"^// expected-panic: (.+)$", read_source(case.path), re.MULTILINE)
    reasons: list[str] = []
    commands: list[CommandRecord] = []
    if expected is None:
        reasons.append("缺少 // expected-panic: 消息")
    else:
        with tempfile.TemporaryDirectory(prefix="zeno-spec-panic-") as temp_dir:
            temp_root = Path(temp_dir)
            output = temp_root / ("panic.exe" if os.name == "nt" else "panic")
            argv = [compiler, "build", compiler_arg(case.path, root), "-o", str(output)]
            build = make_command_record("build", run_command(argv, root, timeout), parse_json=False)
            commands.append(build)
            check_command_success(build, reasons, check_json=False)
            if not reasons:
                run = make_command_record(
                    "run", run_command([str(output)], temp_root, timeout), parse_json=False,
                )
                commands.append(run)
                error = invocation_error(run)
                if error:
                    reasons.append(f"run: {error}")
                elif run.returncode == 0 or expected.group(1) not in run.stderr_tail:
                    reasons.append(f"run: 预期 panic {expected.group(1)!r}，退出码 {run.returncode}；{run.stderr_tail}")
    return CaseResult(
        category=case.category,
        name=case.name,
        path=display_path(case.path, root),
        status="pass" if not reasons else "fail",
        reasons=reasons,
        commands=commands,
    )


def json_field_path(value: Any, field: str) -> Any:
    current = value
    for part in field.split("."):
        if isinstance(current, dict):
            current = current.get(part)
        else:
            return None
    return current


def object_contains(actual: Any, expected: Any) -> bool:
    if isinstance(expected, dict):
        if not isinstance(actual, dict):
            return False
        for key, expected_value in expected.items():
            if key in ("contains", "absent") and isinstance(expected_value, list):
                actual_list = actual.get(key)
                if not isinstance(actual_list, list):
                    return False
                if any(item not in actual_list for item in actual_value):
                    return False
                continue
            if key not in actual:
                return False
            if not object_contains(actual.get(key), expected_value):
                return False
        return True
    if isinstance(expected, list):
        if not isinstance(actual, list) or len(actual) != len(expected):
            return False
        return all(object_contains(a, e) for a, e in zip(actual, expected))
    return actual == expected


def check_protocol_expectations(
    value: dict[str, Any],
    step: dict[str, Any],
    reasons: list[str],
    label: str,
) -> None:
    for field, expected in step.get("expect", {}).items():
        actual = json_field_path(value, field)
        if actual != expected:
            reasons.append(f"{label}: {field}={actual!r}，期望 {expected!r}")
    for field, expected_items in step.get("listContains", {}).items():
        actual = json_field_path(value, field)
        if not isinstance(actual, list):
            reasons.append(f"{label}: {field} 不是数组")
            continue
        for item in expected_items:
            if item not in actual:
                reasons.append(f"{label}: {field} 缺少 {item!r}")
    for field, forbidden_items in step.get("listAbsent", {}).items():
        actual = json_field_path(value, field)
        if isinstance(actual, list):
            for item in forbidden_items:
                if item in actual:
                    reasons.append(f"{label}: {field} 不应包含 {item!r}")
    for field, expected_objects in step.get("containsObjects", {}).items():
        actual = json_field_path(value, field)
        if not isinstance(actual, list):
            reasons.append(f"{label}: {field} 不是数组")
            continue
        for expected_obj in expected_objects:
            if not any(object_contains(obj, expected_obj) for obj in actual):
                reasons.append(f"{label}: {field} 缺少匹配对象 {expected_obj!r}")
    for field, minimum in step.get("minLength", {}).items():
        actual = json_field_path(value, field)
        if not isinstance(actual, list) or len(actual) < minimum:
            reasons.append(f"{label}: {field} 长度不足 {minimum}")
    for field in step.get("nonEmpty", []):
        actual = json_field_path(value, field)
        if not actual:
            reasons.append(f"{label}: {field} 不应为空")
    text = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    for needle in step.get("textContains", []):
        if needle not in text:
            reasons.append(f"{label}: JSON 输出缺少文本 {needle!r}")
    for needle in step.get("textAbsent", []):
        if needle in text:
            reasons.append(f"{label}: JSON 输出不应包含文本 {needle!r}")
    for field in step.get("notPresent", []):
        if field in value:
            reasons.append(f"{label}: JSON 输出不应包含字段 {field}")


def run_protocol_case(
    compiler: str,
    case: CaseSpec,
    timeout: float,
    root: Path,
) -> CaseResult:
    reasons: list[str] = []
    commands: list[CommandRecord] = []
    config_path = case.path / "case.json"
    if not config_path.is_file():
        return CaseResult(
            category=case.category,
            name=case.name,
            path=display_path(case.path, root),
            status="fail",
            reasons=[f"{case.category}: 缺少 case.json"],
        )
    try:
        config = json.loads(read_source(config_path))
    except json.JSONDecodeError as exc:
        return CaseResult(
            category=case.category,
            name=case.name,
            path=display_path(case.path, root),
            status="fail",
            reasons=[f"{case.category}: case.json 非法: {exc.msg}"],
        )
    unchanged_paths = [str(item) for item in config.get("unchanged", [])]
    before_hashes: dict[str, str] = {}
    for rel in unchanged_paths:
        path = case.path / rel
        if path.is_file():
            before_hashes[rel] = sha256_hex(path.read_bytes())
        else:
            reasons.append(f"{case.category}: unchanged 路径不存在: {rel}")
    case_arg = compiler_arg(case.path, root)
    steps = config.get("steps", [])
    if not steps:
        reasons.append(f"{case.category}: case.json 没有 steps")
    captured: dict[str, Any] = {}
    for index, step in enumerate(steps):
        label = f"{case.category}/{case.name}[{index}]"
        args = [str(arg).replace("{case}", case_arg) for arg in step.get("args", [])]
        if not args:
            reasons.append(f"{label}: 缺少 args")
            continue
        argv = [compiler, *args]
        result = run_command(argv, root, timeout)
        record = make_command_record("protocol", result, parse_json=False)
        commands.append(record)
        err = invocation_error(record)
        if err is not None:
            reasons.append(f"{label}: {err}")
            continue
        expected_exit = int(step.get("expectExit", 0))
        if record.returncode != expected_exit:
            suffix = f"; stderr: {record.stderr_tail}" if record.stderr_tail else ""
            reasons.append(f"{label}: 退出码 {record.returncode}，期望 {expected_exit}{suffix}")
        if step.get("json", True):
            text = result.stdout.decode("utf-8", errors="replace").strip()
            if not text:
                reasons.append(f"{label}: stdout 为空，期望 JSON")
                continue
            if text.count("\n") > 0:
                reasons.append(f"{label}: JSON 输出应为单行对象")
            try:
                value = json.loads(text)
            except json.JSONDecodeError as exc:
                reasons.append(f"{label}: stdout 不是合法 JSON: {exc.msg}")
                continue
            if not isinstance(value, dict):
                reasons.append(f"{label}: stdout 顶层不是 JSON 对象")
                continue
            if value.get("schemaVersion") != 1:
                reasons.append(f"{label}: schemaVersion={value.get('schemaVersion')!r}，期望 1")
            for field_path, capture_name in step.get("sameAsCaptured", {}).items():
                if capture_name not in captured:
                    reasons.append(f"{label}: 尚未捕获 {capture_name!r}")
                    continue
                actual = json_field_path(value, field_path)
                if actual != captured[capture_name]:
                    reasons.append(
                        f"{label}: {field_path}={actual!r}，期望与已捕获 {capture_name}={captured[capture_name]!r} 一致"
                    )
            for field_path, capture_name in step.get("notSameAsCaptured", {}).items():
                if capture_name not in captured:
                    reasons.append(f"{label}: 尚未捕获 {capture_name!r}")
                    continue
                actual = json_field_path(value, field_path)
                if actual == captured[capture_name]:
                    reasons.append(
                        f"{label}: {field_path}={actual!r}，期望不同于已捕获 {capture_name}={captured[capture_name]!r}"
                    )
            check_protocol_expectations(value, step, reasons, label)
            for capture_name, field_path in step.get("capture", {}).items():
                captured[capture_name] = json_field_path(value, field_path)
        else:
            text = result.stdout.decode("utf-8", errors="replace")
            for needle in step.get("stdoutContains", []):
                if needle not in text:
                    reasons.append(f"{label}: stdout 缺少 {needle!r}")
            for needle in step.get("stdoutAbsent", []):
                if needle in text:
                    reasons.append(f"{label}: stdout 不应包含 {needle!r}")
    for rel in unchanged_paths:
        if rel not in before_hashes:
            continue
        path = case.path / rel
        if not path.is_file():
            reasons.append(f"{case.category}: unchanged 文件被删除: {rel}")
            continue
        after_hash = sha256_hex(path.read_bytes())
        if after_hash != before_hashes[rel]:
            reasons.append(f"{case.category}: 文件被修改: {rel}")
    return CaseResult(
        category=case.category,
        name=case.name,
        path=display_path(case.path, root),
        status="pass" if not reasons else "fail",
        reasons=reasons,
        commands=commands,
    )


def execute_case(
    compiler: str,
    case: CaseSpec,
    timeout: float,
    root: Path,
    *,
    package_test_jobs: int = 0,
) -> CaseResult:
    if case.skip_reason is not None:
        return CaseResult(
            category=case.category,
            name=case.name,
            path=display_path(case.path, root),
            status="skip",
            reasons=[case.skip_reason],
        )

    if case.category == "examples":
        return run_example_case(compiler, case, timeout, root)
    if case.category == "panic":
        return run_panic_case(compiler, case, timeout, root)
    if case.category in ("context-query", "patch-preview"):
        return run_protocol_case(compiler, case, timeout, root)
    if case.category in (
        "codegen-pass",
        "codegen-fail",
        "incremental-pass",
        "incremental-fail",
    ):
        return run_structured_case(compiler, case, timeout, root)

    reasons: list[str] = []
    commands: list[CommandRecord] = []
    markers: list[ExpectedMarker] = []

    if case.mode == "fail":
        markers = extract_markers(case.path, case.shape)

    if case.category in ("compile-pass", "compile-fail"):
        subcommand = "test" if case.category == "compile-pass" else "check"
        record = run_diag_command(
            compiler, subcommand, case.path, timeout, root, parse_json=True
        )
        commands.append(record)
        if case.mode == "pass":
            check_command_success(record, reasons, expected_exit=0, check_json=True)
        else:
            check_fail_command(
                record,
                markers,
                root,
                reasons,
                reject_staged=(case.category == "compile-fail"),
            )
    elif case.category in ("manifest-pass", "manifest-fail"):
        record = run_diag_command(
            compiler, "manifest-check", case.path, timeout, root, parse_json=True
        )
        commands.append(record)
        if case.mode == "pass":
            check_command_success(record, reasons, expected_exit=0, check_json=True)
        else:
            check_fail_command(record, markers, root, reasons)
    elif case.category in ("package-pass", "package-fail"):
        record = run_diag_command(
            compiler, "package-check", case.path, timeout, root, parse_json=True
        )
        commands.append(record)
        if case.mode == "pass":
            check_command_success(record, reasons, expected_exit=0, check_json=True)
        else:
            check_fail_command(record, markers, root, reasons)
    elif case.category == "package-tests":
        extra_args = ("--jobs", str(package_test_jobs)) if package_test_jobs >= 1 else ()
        record = run_diag_command(
            compiler,
            "test",
            case.path,
            timeout,
            root,
            parse_json=True,
            extra_args=extra_args,
        )
        commands.append(record)
        if case.mode == "pass":
            check_command_success(record, reasons, expected_exit=0, check_json=True)
        else:
            check_fail_command(record, markers, root, reasons)
    else:
        reasons.append(f"未知测试类别: {case.category}")

    return CaseResult(
        category=case.category,
        name=case.name,
        path=display_path(case.path, root),
        status="pass" if not reasons else "fail",
        reasons=reasons,
        commands=commands,
    )


def discover_cases(
    spec_root: Path,
    examples_root: Path,
    include_examples: bool,
    filters: Sequence[str],
    excludes: Sequence[str],
    categories: Sequence[str] = (),
    packages: Sequence[str] = (),
    exclude_packages: Sequence[str] = (),
) -> list[CaseSpec]:
    cases: list[CaseSpec] = []
    for category, shape, mode in SPEC_CATEGORIES:
        category_dir = spec_root / category
        if not category_dir.is_dir():
            continue
        if shape in ("zn-file", "toml-file"):
            pattern = "*.zn" if shape == "zn-file" else "*.toml"
            for file_path in sorted(category_dir.glob(pattern), key=lambda p: p.name):
                cases.append(
                    CaseSpec(
                        category=category,
                        name=file_path.name,
                        path=file_path,
                        mode=mode,
                        shape=shape,
                    )
                )
        elif shape == "protocol-dir":
            for entry in sorted(category_dir.iterdir(), key=lambda p: p.name):
                if not entry.is_dir() or not (entry / "case.json").is_file():
                    continue
                cases.append(
                    CaseSpec(
                        category=category,
                        name=entry.name,
                        path=entry,
                        mode=mode,
                        shape=shape,
                    )
                )
        elif shape == "case-dir":
            for entry in sorted(category_dir.iterdir(), key=lambda p: p.name):
                if entry.is_file() and entry.suffix == ".toml":
                    cases.append(
                        CaseSpec(
                            category=category,
                            name=entry.name,
                            path=entry,
                            mode=mode,
                            shape="toml-file",
                        )
                    )
                    continue
                if not entry.is_dir():
                    continue
                if not list(entry.glob("*.toml")):
                    continue
                cases.append(
                    CaseSpec(
                        category=category,
                        name=entry.name,
                        path=entry,
                        mode=mode,
                        shape="case-dir",
                    )
                )
        elif shape == "package-dir":
            for entry in sorted(category_dir.iterdir(), key=lambda p: p.name):
                if not entry.is_dir():
                    continue
                if not (
                    (entry / "Zeno.toml").exists() or (entry / "Zeno.lock").exists()
                ):
                    continue
                cases.append(
                    CaseSpec(
                        category=category,
                        name=entry.name,
                        path=entry,
                        mode=mode,
                        shape=shape,
                    )
                )
    allowed_packages: set[str] = set()
    for raw_pkg in packages:
        for item in raw_pkg.split(","):
            cleaned = item.strip().lower()
            if cleaned and cleaned != "all":
                allowed_packages.add(cleaned)
    excluded_packages: set[str] = set()
    for raw_pkg in exclude_packages:
        for item in raw_pkg.split(","):
            cleaned = item.strip().lower()
            if cleaned:
                excluded_packages.add(cleaned)
    default_spec_root = (ROOT / "tests" / "spec").resolve()
    if spec_root.resolve() == default_spec_root:
        for package_name, relative_root in PACKAGE_TEST_PACKAGES:
            if allowed_packages and package_name.lower() not in allowed_packages:
                continue
            if package_name.lower() in excluded_packages:
                continue
            package_path = ROOT / relative_root
            if not (package_path / "Zeno.toml").is_file():
                continue
            cases.append(
                CaseSpec(
                    category="package-tests",
                    name=package_name,
                    path=package_path,
                    mode="pass",
                    shape="package-dir",
                )
            )
    if include_examples and examples_root.is_dir():
        for file_path in sorted(examples_root.glob("*.zn"), key=lambda p: p.name):
            cases.append(
                CaseSpec(
                    category="examples",
                    name=file_path.name,
                    path=file_path,
                    mode="pass",
                    shape="example",
                )
            )

    filtered: list[CaseSpec] = []
    allowed_categories: set[str] = set()
    for raw_cat in categories:
        for item in raw_cat.split(","):
            cleaned = item.strip().lower()
            if cleaned:
                allowed_categories.add(cleaned)
    for case in cases:
        if allowed_categories and case.category.lower() not in allowed_categories:
            continue
        label = f"{case.category}/{case.name}"
        haystack = label.lower()
        rel = display_path(case.path)
        if any(term.lower() not in haystack and term.lower() not in rel.lower() for term in filters):
            continue
        if any(term.lower() in haystack or term.lower() in rel.lower() for term in excludes):
            continue
        filtered.append(case)
    return filtered


def run_suite(
    compiler: str,
    cases: Sequence[CaseSpec],
    timeout: float,
    root: Path,
    jobs: int = 1,
) -> list[CaseResult]:
    if jobs == 1:
        return [execute_case(compiler, case, timeout, root) for case in cases]

    # Native package harnesses share <pkg>/build/test/<package>.harness; keep
    # equal package-test names grouped while running single-file compile-pass
    # and example cases fully concurrently (their harnesses are input-hashed).
    groups: dict[tuple[str, str], list[tuple[int, CaseSpec]]] = {}
    unknown_packages: list[tuple[int, CaseSpec]] = []
    package_priority: dict[tuple[str, str], int] = {}
    heavy_order = {"std": 0, "compiler": 1, "alloc": 2, "core": 3, "cli": 4, "bench": 5, "runtime": 6}
    cache_root = (root / os.environ["ZENO_CACHE_DIR"]).resolve()
    cache_root.mkdir(parents=True, exist_ok=True)
    for index, case in enumerate(cases):
        if case.category == "package-tests":
            try:
                with (case.path / "Zeno.toml").open("rb") as manifest:
                    section = tomllib.load(manifest).get("package")
                name = section.get("name") if isinstance(section, dict) else None
            except (OSError, ValueError):
                name = None
            if not isinstance(name, str) or not name:
                unknown_packages.append((index, case))
                continue
            lower_name = name.lower()
            key = ("pkg", lower_name)
            package_priority[key] = heavy_order.get(lower_name, 7)
        else:
            key = ("case", str(index))
        groups.setdefault(key, []).append((index, case))

    # Give large package suites internal harness shard parallelism when multiple
    # workers are available so `std` / `compiler` do not tail-stall on 1 core.
    package_test_jobs = min(4, max(2, jobs // 2)) if jobs >= 2 else 1

    # Categories that test cold-vs-edit incremental state get a clean per-case cache;
    # all other categories reuse one persistent ZENO_CACHE_DIR per worker thread so
    # `core`/`alloc`/`std` summaries and package artifacts are compiled once per worker
    # instead of 150+ times from cold cache.
    isolated_cache_categories = {
        "incremental-pass",
        "incremental-fail",
        "context-query",
        "patch-preview",
    }
    worker_local = threading.local()
    worker_caches: list[str] = []
    worker_caches_lock = threading.Lock()

    def get_worker_cache() -> str:
        cache = getattr(worker_local, "cache_dir", None)
        if cache is None:
            cache = tempfile.mkdtemp(prefix="worker-", dir=cache_root)
            worker_local.cache_dir = cache
            with worker_caches_lock:
                worker_caches.append(cache)
        return cache

    def run_group(group: list[tuple[int, CaseSpec]]) -> list[tuple[int, CaseResult]]:
        results: list[tuple[int, CaseResult]] = []
        for index, case in group:
            ephemeral = case.category in isolated_cache_categories
            cache = tempfile.mkdtemp(prefix="case-", dir=cache_root) if ephemeral else get_worker_cache()
            CASE_ENV.env = {**os.environ, "ZENO_CACHE_DIR": cache}
            try:
                results.append(
                    (
                        index,
                        execute_case(
                            compiler,
                            case,
                            timeout,
                            root,
                            package_test_jobs=package_test_jobs,
                        ),
                    )
                )
            finally:
                del CASE_ENV.env
                if ephemeral:
                    for _ in range(3):
                        try:
                            shutil.rmtree(cache)
                            break
                        except OSError:
                            time.sleep(0.1)
                    else:
                        shutil.rmtree(cache, ignore_errors=True)
        return results

    # Longest-Processing-Time (LPT) scheduling: launch the heaviest package
    # suites (`std`, `compiler`, `alloc`, `core`, ...) first so smaller spec
    # cases backfill the remaining workers while they compile and run.
    ordered = sorted(groups, key=lambda key: package_priority.get(key, 100))
    try:
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            indexed = [result for group in pool.map(run_group, (groups[key] for key in ordered)) for result in group]
        indexed.extend(run_group(unknown_packages))
    finally:
        for wcache in worker_caches:
            for _ in range(3):
                try:
                    shutil.rmtree(wcache)
                    break
                except OSError:
                    time.sleep(0.1)
            else:
                shutil.rmtree(wcache, ignore_errors=True)
    return [result for _, result in sorted(indexed, key=lambda item: item[0])]


def diagnostic_command_sequence(result: CaseResult) -> list[tuple[str, Optional[int], str]]:
    seq: list[tuple[str, Optional[int], str]] = []
    for command in result.commands:
        if command.kind in DIAGNOSTIC_COMMAND_KINDS:
            seq.append((command.kind, command.returncode, command.stdout_sha256))
    return seq


def compare_suites(
    baseline: Sequence[CaseResult],
    candidate: Sequence[CaseResult],
) -> list[str]:
    baseline_map = {(c.category, c.name, c.path): c for c in baseline}
    candidate_map = {(c.category, c.name, c.path): c for c in candidate}
    mismatches: list[str] = []
    for key in sorted(set(baseline_map) | set(candidate_map)):
        label = f"{key[0]}/{key[1]}"
        if key not in baseline_map:
            mismatches.append(f"{label}: 仅后一个编译器发现了该用例")
            continue
        if key not in candidate_map:
            mismatches.append(f"{label}: 后一个编译器缺少该用例")
            continue
        left = baseline_map[key]
        right = candidate_map[key]
        if left.status != right.status:
            mismatches.append(
                f"{label}: 状态不一致（{left.status} != {right.status}）"
            )
        if not left.path.startswith("tests/spec/"):
            continue
        left_seq = diagnostic_command_sequence(left)
        right_seq = diagnostic_command_sequence(right)
        if left_seq != right_seq:
            mismatches.append(
                f"{label}: JSON 诊断输出或退出码不一致（{left_seq} != {right_seq}）"
            )
    return mismatches


def category_stats(results: Sequence[CaseResult]) -> list[dict[str, Any]]:
    order: list[str] = []
    stats: dict[str, dict[str, Any]] = {}
    for result in results:
        if result.category not in stats:
            stats[result.category] = {
                "category": result.category,
                "passed": 0,
                "failed": 0,
                "skipped": 0,
                "total": 0,
            }
            order.append(result.category)
        entry = stats[result.category]
        entry["total"] += 1
        if result.status == "pass":
            entry["passed"] += 1
        elif result.status == "fail":
            entry["failed"] += 1
        else:
            entry["skipped"] += 1
    return [stats[name] for name in order]


def build_report(
    compiler_display: str,
    results: Sequence[CaseResult],
    diff_compiler: Optional[str],
    diff_mismatches: Sequence[str],
) -> dict[str, Any]:
    categories = category_stats(results)
    totals = {
        "passed": sum(item["passed"] for item in categories),
        "failed": sum(item["failed"] for item in categories),
        "skipped": sum(item["skipped"] for item in categories),
        "total": sum(item["total"] for item in categories),
    }
    runnable = totals["passed"] + totals["failed"]
    totals["runnable"] = runnable
    totals["passRate"] = (
        round(totals["passed"] / runnable, 6) if runnable else None
    )
    return {
        "schemaVersion": 1,
        "tool": "zeno-run-spec-tests",
        "compiler": compiler_display,
        "diffCompiler": diff_compiler,
        "categories": categories,
        "totals": totals,
        "cases": [asdict(result) for result in results],
        "diffMismatches": list(diff_mismatches),
    }


def display_name(result: CaseResult) -> str:
    return f"{result.category}/{result.name}"


def print_dashboard(report: dict[str, Any], results: Sequence[CaseResult]) -> None:
    failures = [r for r in results if r.status == "fail"]
    if failures:
        print("失败详情：")
        for result in failures:
            print(f"  FAIL {display_name(result)} ({result.path})")
            for reason in result.reasons:
                for line in reason.splitlines() or [""]:
                    print(f"    - {line}")
        print()

    if report.get("diffMismatches"):
        print("跨代差分不一致：")
        for mismatch in report["diffMismatches"]:
            print(f"  - {mismatch}")
        print()

    print("Zeno 规格与示例测试看板")
    print(f"compiler: {report['compiler']}")
    if report.get("diffCompiler"):
        print(f"diff compiler: {report['diffCompiler']}")
    header = f"{'Category':<24} {'Pass':>5} {'Fail':>5} {'Skip':>5} {'Total':>6} {'Rate':>8}"
    print(header)
    print("-" * len(header))
    for item in report["categories"]:
        runnable = item["passed"] + item["failed"]
        rate = f"{item['passed'] * 100.0 / runnable:.1f}%" if runnable else "-"
        print(
            f"{item['category']:<24} {item['passed']:>5} {item['failed']:>5} "
            f"{item['skipped']:>5} {item['total']:>6} {rate:>8}"
        )
    print("-" * len(header))
    totals = report["totals"]
    overall_rate = (
        f"{totals['passRate'] * 100.0:.1f}%"
        if totals["passRate"] is not None
        else "-"
    )
    print(
        f"{'TOTAL':<24} {totals['passed']:>5} {totals['failed']:>5} "
        f"{totals['skipped']:>5} {totals['total']:>6} {overall_rate:>8}"
    )
    if totals["skipped"]:
        print(
            f"通过率按已执行用例计算：{totals['passed']}/{totals['runnable']} "
            f"= {overall_rate}（另有 {totals['skipped']} 项待 M2–M4 接入）"
        )
    else:
        print(
            f"通过率：{totals['passed']}/{totals['runnable']} = {overall_rate}"
        )


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "跨代统一 Zeno 规格测试驱动：按 CLI_CONTRACT 运行 tests/spec 与 examples，"
            "支持 manifest-*/package-* 直接验收并输出去重后的通过率看板。"
        )
    )
    parser.add_argument(
        "--compiler",
        required=True,
        help="编译器可执行文件路径（zeno1 / zeno2 或任意一代驱动）",
    )
    parser.add_argument(
        "--spec-root",
        default=str(ROOT / "tests" / "spec"),
        help="tests/spec 根目录（默认仓库内 tests/spec，便于夹具自测）",
    )
    parser.add_argument(
        "--examples-root",
        default=str(ROOT / "examples"),
        help="examples 根目录（默认仓库内 examples）",
    )
    parser.add_argument(
        "--no-examples",
        action="store_true",
        help="不运行 examples/*.zn",
    )
    parser.add_argument(
        "--filter",
        action="append",
        default=[],
        metavar="TEXT",
        help="只运行路径/类别包含 TEXT 的用例，可重复指定（AND 关系）",
    )
    parser.add_argument(
        "--exclude",
        action="append",
        default=[],
        metavar="TEXT",
        help="跳过路径/类别包含 TEXT 的用例，可重复指定",
    )
    parser.add_argument(
        "--category",
        action="append",
        default=[],
        metavar="NAME",
        help=(
            "只运行指定类别（compile-pass/compile-fail/manifest-pass/manifest-fail/"
            "package-fail/codegen-*/incremental-*/package-tests/examples），可重复指定或逗号分隔"
        ),
    )
    parser.add_argument(
        "--packages",
        action="append",
        default=[],
        metavar="NAMES",
        help=(
            "过滤 package-tests 的包名（compiler/runtime/core/alloc/std/cli 或 all），"
            "可重复指定或逗号分隔"
        ),
    )
    parser.add_argument(
        "--exclude-packages",
        action="append",
        default=[],
        metavar="NAMES",
        help="从 package-tests 中排除指定包名（例如已单独运行过 compiler 测试时传 compiler）",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=120.0,
        help="单条命令超时秒数（默认 120）",
    )
    default_jobs = max(1, min(8, os.cpu_count() or 1))
    parser.add_argument(
        "--jobs", type=int, default=default_jobs, metavar="N",
        help=f"并行运行互不冲突的规格用例（默认 {default_jobs}，传 1 可强制串行）",
    )
    parser.add_argument(
        "--report",
        metavar="PATH",
        help="将结构化 JSON 报告写入 PATH（供 verify_bootstrap.sh/CI 看板消费）",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="stdout 输出 JSON 报告而不是文本看板",
    )
    parser.add_argument(
        "--diff-compiler",
        metavar="PATH",
        help="额外运行另一个编译器，并逐用例比较测试/检查 JSON 诊断字节（跨代差分）",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="不输出文本看板（默认仍输出；与 --json/--report 配合使用）",
    )
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            try:
                stream.reconfigure(encoding="utf-8", errors="replace")
            except Exception:
                pass
    args = parse_args(argv)
    if args.timeout <= 0:
        print("错误: --timeout 必须大于 0", file=sys.stderr)
        return 2
    if args.jobs < 1:
        print("错误: --jobs 必须大于 0", file=sys.stderr)
        return 2

    compiler_exe, error = resolve_executable(args.compiler)
    if error is not None or compiler_exe is None:
        print(f"参数错误: {error}", file=sys.stderr)
        return 2

    diff_exe: Optional[str] = None
    if args.diff_compiler:
        diff_exe, diff_error = resolve_executable(args.diff_compiler)
        if diff_error is not None or diff_exe is None:
            print(f"参数错误: {diff_error}", file=sys.stderr)
            return 2

    spec_root = Path(args.spec_root)
    if not spec_root.is_absolute():
        spec_root = (Path.cwd() / spec_root).resolve()
    examples_root = Path(args.examples_root)
    if not examples_root.is_absolute():
        examples_root = (Path.cwd() / examples_root).resolve()

    cases = discover_cases(
        spec_root=spec_root,
        examples_root=examples_root,
        include_examples=not args.no_examples,
        filters=args.filter,
        excludes=args.exclude,
        categories=args.category,
        packages=args.packages,
        exclude_packages=args.exclude_packages,
    )
    if not cases:
        print("错误: 没有发现可运行的规格/示例用例（检查 --spec-root/--examples-root/--filter）", file=sys.stderr)
        return 2

    cache_temp: Optional[tempfile.TemporaryDirectory[str]] = None
    previous_cache_dir = os.environ.get("ZENO_CACHE_DIR")
    if previous_cache_dir is None:
        cache_temp = tempfile.TemporaryDirectory(prefix="zeno-spec-cache-")
        os.environ["ZENO_CACHE_DIR"] = cache_temp.name
    try:
        results = run_suite(compiler_exe, cases, args.timeout, ROOT, args.jobs)

        diff_mismatches: list[str] = []
        if diff_exe is not None:
            diff_results = run_suite(diff_exe, cases, args.timeout, ROOT, args.jobs)
            diff_mismatches = compare_suites(results, diff_results)
    finally:
        if cache_temp is not None:
            os.environ.pop("ZENO_CACHE_DIR", None)
            cache_temp.cleanup()
        elif previous_cache_dir is not None:
            os.environ["ZENO_CACHE_DIR"] = previous_cache_dir

    report = build_report(
        compiler_display=args.compiler,
        results=results,
        diff_compiler=args.diff_compiler,
        diff_mismatches=diff_mismatches,
    )

    if args.report:
        report_path = Path(args.report)
        try:
            report_path.parent.mkdir(parents=True, exist_ok=True)
            report_path.write_text(
                json.dumps(report, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
        except OSError as exc:
            print(f"错误: 无法写入报告 {report_path}: {exc}", file=sys.stderr)
            return 2

    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    elif not args.quiet:
        print_dashboard(report, results)

    failed = report["totals"]["failed"]
    if failed or diff_mismatches:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
