#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::semantic {

// Effects are inferred facts, never guessed from spelling.  Panic and Alloc
// keep their historical names so existing structured producers remain source
// compatible; the v0.3 contract adds IO, Block, Sync and State.
enum class EffectKind : std::uint8_t {
  MayPanic,
  MayAllocate,
  MayIo,
  MayBlock,
  MaySync,
  MayState,
};

[[nodiscard]] std::string_view effectKindName(EffectKind effect);
[[nodiscard]] std::optional<EffectKind> parseEffectKind(std::string_view name);

struct EffectFacts {
  bool mayPanic = false;
  bool mayAllocate = false;
  bool mayIo = false;
  bool mayBlock = false;
  bool maySync = false;
  bool mayState = false;

  [[nodiscard]] bool contains(EffectKind effect) const;
  void add(EffectKind effect);
  [[nodiscard]] bool empty() const;
  [[nodiscard]] bool isSubsetOf(const EffectFacts &allowed) const;
  void merge(const EffectFacts &other);

  auto operator<=>(const EffectFacts &) const = default;
};

struct EffectRequirements {
  bool noPanic = false;
  bool noAlloc = false;
  bool noBlock = false;
  bool pure = false;
  bool total = false;

  auto operator<=>(const EffectRequirements &) const = default;
};

enum class EffectFunctionKind : std::uint8_t {
  Definition,
  External,
  // Interface methods and dyn calls use a closed world upper bound.  Without
  // @May they allow Panic only; @May(...) widens the non-panic upper bound.
  InterfaceMethod,
};

// External effects must never be inferred from spelling. An unknown external is
// conservatively considered effectful for every effect. ProvenNoEffect is the
// explicit escape hatch for a trusted pure/no-effect declaration. DeclaredEffects
// carries an explicit @May(...) promise in directEffects.
enum class ExternalEffectSummary : std::uint8_t {
  Unknown,
  ProvenNoEffect,
  DeclaredEffects,
};

struct EffectSourceLocation {
  std::string file;
  std::uint64_t offset = 0;

  auto operator<=>(const EffectSourceLocation &) const = default;
};

struct EffectFunction {
  std::string name;
  EffectFunctionKind kind = EffectFunctionKind::Definition;
  EffectFacts directEffects;
  EffectRequirements requirements;
  ExternalEffectSummary externalSummary = ExternalEffectSummary::Unknown;
  EffectSourceLocation location;
  // Present when @May(...) is written on an interface method or external.
  // For interface methods the bound widens the closed-world non-panic upper
  // bound; for externals it is the trusted effect promise.
  std::optional<EffectFacts> mayBound;

  auto operator<=>(const EffectFunction &) const = default;
};

struct EffectCallEdge {
  std::string caller;
  std::string callee;
  EffectSourceLocation location;

  auto operator<=>(const EffectCallEdge &) const = default;
};

struct EffectImplementationEdge {
  std::string implementation;
  std::string interfaceMethod;
  EffectSourceLocation location;

  auto operator<=>(const EffectImplementationEdge &) const = default;
};

struct EffectCheckInput {
  std::vector<EffectFunction> functions;
  std::vector<EffectCallEdge> calls;
  std::vector<EffectImplementationEdge> implementations;
};

enum class EffectDiagnosticCode : std::uint8_t {
  NoPanicViolation,
  NoAllocViolation,
  NoBlockViolation,
  PureViolation,
  TotalViolation,
  InterfaceEffectViolation,
  InvalidMayTarget,
  DuplicateFunction,
  UnknownCaller,
  UnknownImplementation,
};

struct EffectDiagnostic {
  EffectDiagnosticCode code = EffectDiagnosticCode::NoPanicViolation;
  EffectKind effect = EffectKind::MayPanic;
  std::string function;
  EffectSourceLocation location;
  // Inclusive path from the annotated function to the direct effect source.
  std::vector<std::string> callPath;
  std::string message;

  auto operator<=>(const EffectDiagnostic &) const = default;
};

[[nodiscard]] std::string_view
effectDiagnosticErrorCode(EffectDiagnosticCode code);

struct EffectFunctionSummary {
  std::string function;
  EffectFacts transitiveEffects;
  std::uint32_t stronglyConnectedComponent = 0;

  auto operator<=>(const EffectFunctionSummary &) const = default;
};

struct EffectCheckResult {
  std::vector<EffectFunctionSummary> functions;
  std::vector<EffectDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

// Checks annotations from a structured call graph. Missing callees are modeled
// as unknown externals; missing callers and duplicate function definitions are
// malformed graph diagnostics. Results and witness paths are deterministic.
[[nodiscard]] EffectCheckResult checkEffects(const EffectCheckInput &input);

} // namespace zeno::stage0::semantic
