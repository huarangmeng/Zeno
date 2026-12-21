#pragma once

// Frozen Stage 0 Wave 2 integration contract between:
//   - Agent 1: module_loader / name_resolver  -> produces ResolvedPackage
//   - Agent 2: source_lowering / mir_builder  -> produces FrontendCompileResult
//   - Agent 3: runtime_symbol_registry / llvm_lowering -> lowers SemanticIrModule
//   - Agent 4: api_summary / cli_main         -> drives check / build / test / api
//
// Wave 2 agents must NOT modify this header. Direct frontend::SourceFile ->
// ResolvedPackage -> semantic::HirModule -> semantic::MirModule lowering
// intentionally bypasses the legacy v0.2 typed_ast.h fixture graph.

#include "hir.h"
#include "manifest.h"
#include "mir.h"
#include "package_graph.h"
#include "runtime_call_lowering.h"
#include "runtime_symbol_registry.h"
#include "source_ast.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0 {

// =========================================================================
// Span Conversion Helpers (shared across frontend, manifest/CLI, semantic IR)
// =========================================================================

[[nodiscard]] inline TextSpan
toTextSpan(const frontend::SourceSpan &span) {
  TextSpan result;
  result.file = span.file;
  result.begin = {span.begin.offset, span.begin.line, span.begin.column};
  result.end = {span.end.offset, span.end.line, span.end.column};
  if (result.end.byte < result.begin.byte ||
      result.end.line < result.begin.line) {
    result.end = result.begin;
  }
  return result;
}

[[nodiscard]] inline semantic::SourceSpan
toSemanticSpan(const frontend::SourceSpan &span) {
  semantic::SourceSpan result;
  result.file = span.file;
  result.begin = {span.begin.offset, span.begin.line, span.begin.column};
  result.end = {span.end.offset, span.end.line, span.end.column};
  if (result.end.offset < result.begin.offset ||
      result.end.line < result.begin.line) {
    result.end = result.begin;
  }
  return result;
}

[[nodiscard]] inline TextSpan
toTextSpan(const semantic::SourceSpan &span) {
  TextSpan result;
  result.file = span.file;
  result.begin = {span.begin.offset, span.begin.line, span.begin.column};
  result.end = {span.end.offset, span.end.line, span.end.column};
  if (result.end.byte < result.begin.byte ||
      result.end.line < result.begin.line) {
    result.end = result.begin;
  }
  return result;
}

// =========================================================================
// Contract 1: Module Loading & Name Resolution (Agent 1 -> Agent 2)
// =========================================================================

struct SourceCompileRequest {
  bool singleFile = false;
  // Single `.zn` file when `singleFile` is true; otherwise package root dir.
  std::filesystem::path inputPath;
  // Optional explicit path to `lib/zeno`. When empty, Agent 1 auto-discovers
  // `lib/zeno` relative to `programPath`, CWD, or repository root.
  std::filesystem::path builtinLibRoot;
  std::filesystem::path programPath;
  Manifest manifest;
  std::optional<PackageGraph> packageGraph;
  bool includeExamples = false;
  bool allowIncomplete = false;
};

struct LoadedModule {
  std::uint32_t id = 0;
  std::string packageName;
  std::string modulePath;
  std::filesystem::path filePath;
  std::string displayPath;
  bool builtin = false;
  frontend::SourceFile ast;
  // Module IDs directly imported via `use`, in deterministic order.
  std::vector<std::uint32_t> importedModules;
};

enum class ResolvedSymbolKind : std::uint8_t {
  Module,
  Function,
  Record,
  Enum,
  EnumVariant,
  Interface,
  TypeAlias,
  Constant,
  Static,
  Method,
  AssociatedType,
  Composition,
};

struct ResolvedSymbol {
  std::uint32_t id = 0;
  ResolvedSymbolKind kind = ResolvedSymbolKind::Function;
  std::uint32_t moduleId = 0;
  // Index into LoadedModule::ast.items for the owning top-level item.
  std::size_t itemIndex = 0;
  // Index into members/variants/methods for nested symbols (if applicable).
  std::optional<std::size_t> memberIndex;
  std::string packageName;
  std::string qualifiedName;
  std::string name;
  frontend::Visibility visibility = frontend::Visibility::Private;
  semantic::HirBuiltinTypeRole builtinRole = semantic::HirBuiltinTypeRole::None;
  TextSpan span;
};

struct ResolvedImpl {
  std::uint32_t moduleId = 0;
  std::size_t itemIndex = 0;
  // Nullopt for inherent `impl Target`; symbol ID for `impl Interface for Target`.
  std::optional<std::uint32_t> interfaceSymbol;
  std::uint32_t targetSymbol = 0;
  bool trusted = false;
  std::vector<std::uint32_t> methods;
  std::vector<std::uint32_t> associatedTypes;
  bool hasDestroy = false;
};

struct ModuleScopeBinding {
  std::string localName;
  std::uint32_t symbolId = 0;
  bool viaPrelude = false;
};

struct ResolvedPackage {
  std::string rootPackage;
  Manifest rootManifest;
  // Topologically sorted (builtins -> dependencies -> root modules).
  std::vector<LoadedModule> modules;
  // Indexed by ResolvedSymbol::id.
  std::vector<ResolvedSymbol> symbols;
  std::vector<ResolvedImpl> impls;
  // Indexed by LoadedModule::id; visible bindings (prelude + use + local).
  std::vector<std::vector<ModuleScopeBinding>> moduleScopes;
  // Resolved application entry symbol (default `main.main`), if applicable.
  std::optional<std::uint32_t> entryFunctionSymbol;
  // Module IDs containing one or more `example` declarations.
  std::vector<std::uint32_t> exampleModules;
};

struct ResolvePackageResult {
  std::optional<ResolvedPackage> package;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return package.has_value() && !hasErrorDiagnostic(diagnostics);
  }
};

// Implemented by Agent 1 (module_loader.cpp / name_resolver.cpp).
[[nodiscard]] ResolvePackageResult
loadAndResolvePackage(const SourceCompileRequest &request);

// =========================================================================
// Contract 2: Source Lowering & Semantic Gate (Agent 2 -> Agent 4)
// =========================================================================

struct PublicApiItem {
  std::string symbol;
  std::string kind;
  std::string signature;
  std::vector<std::string> effects;
  std::vector<std::string> contracts;
  std::string viewKind;
  TextSpan span;

  auto operator<=>(const PublicApiItem &) const = default;
};

struct PublicApiSummary {
  std::string packageName;
  // Deterministically sorted by PublicApiItem::symbol.
  std::vector<PublicApiItem> items;

  auto operator<=>(const PublicApiSummary &) const = default;
};

struct LoweredExampleEntry {
  std::string name;
  std::string modulePath;
  std::string llvmSymbol;
  semantic::HirFunctionId function;
  TextSpan span;
};

struct FrontendCompileOptions {
  // When true (`zeno check`), run full semantic/borrow/effect/fact/ownership
  // checks without requiring runnable entry-point lowering.
  bool checkOnly = false;
  // When true (`zeno test`), lower `example` blocks and emit a runnable test
  // harness entry point invoking all collected examples in deterministic order.
  bool buildTestHarness = false;
  // When true (`zeno api` or `zeno check` with Zeno.api), populate `publicApi`.
  bool collectPublicApi = false;
  runtime::RuntimeProfile profile = runtime::RuntimeProfile::Hosted;
};

struct FrontendCompileResult {
  std::vector<semantic::SemanticIrModule> modules;
  std::vector<semantic::RuntimeCallSite> runtimeCalls;
  std::vector<runtime::RuntimeNeed> runtimeNeeds;
  std::vector<LoweredExampleEntry> examples;
  std::optional<PublicApiSummary> publicApi;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return !hasErrorDiagnostic(diagnostics);
  }
};

// Implemented by Agent 2 (source_lowering.cpp / mir_builder.cpp).
[[nodiscard]] FrontendCompileResult
lowerResolvedPackage(const ResolvedPackage &package,
                     const FrontendCompileOptions &options = {});

// =========================================================================
// Contract 3: Zeno.api Serialization & Comparison (Agent 4)
// =========================================================================

// Implemented by Agent 4 (api_summary.cpp).
[[nodiscard]] std::string formatPublicApi(const PublicApiSummary &summary);

[[nodiscard]] std::vector<Diagnostic>
comparePublicApiFile(const std::filesystem::path &apiFile,
                     const PublicApiSummary &actual);

[[nodiscard]] std::vector<Diagnostic>
writePublicApiFile(const std::filesystem::path &apiFile,
                   const PublicApiSummary &summary);

} // namespace zeno::stage0
