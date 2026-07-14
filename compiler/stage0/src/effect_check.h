#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

enum class EffectKind : std::uint8_t {
  MayPanic,
  MayAllocate,
};

struct EffectFacts {
  bool mayPanic = false;
  bool mayAllocate = false;

  [[nodiscard]] bool contains(EffectKind effect) const;
  void add(EffectKind effect);

  auto operator<=>(const EffectFacts &) const = default;
};

struct EffectRequirements {
  bool noPanic = false;
  bool noAlloc = false;

  auto operator<=>(const EffectRequirements &) const = default;
};

enum class EffectFunctionKind : std::uint8_t {
  Definition,
  External,
};

// External effects must never be inferred from spelling. An unknown external is
// conservatively considered both panic-capable and allocating. ProvenNoEffect
// is the explicit escape hatch for a trusted pure/no-effect declaration.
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

  auto operator<=>(const EffectFunction &) const = default;
};

struct EffectCallEdge {
  std::string caller;
  std::string callee;
  EffectSourceLocation location;

  auto operator<=>(const EffectCallEdge &) const = default;
};

struct EffectCheckInput {
  std::vector<EffectFunction> functions;
  std::vector<EffectCallEdge> calls;
};

enum class EffectDiagnosticCode : std::uint8_t {
  NoPanicViolation,
  NoAllocViolation,
  DuplicateFunction,
  UnknownCaller,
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
