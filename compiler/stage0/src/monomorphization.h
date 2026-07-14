#pragma once

#include "mir.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::semantic {

enum class MonomorphizationDiagnosticCode : std::uint8_t {
  UnknownFunction,
  UnknownDeclaration,
  GenericArgumentCountMismatch,
  GenericArgumentKindMismatch,
  NonGenericTarget,
  DanglingType,
  UnresolvedTypeParameter,
  RecursiveInstantiation,
  InstanceLimitExceeded,
};

struct MonomorphizationDiagnostic {
  MonomorphizationDiagnosticCode code =
      MonomorphizationDiagnosticCode::UnknownFunction;
  SourceSpan span;
  std::string message;
  std::optional<std::string> instanceKey;
  std::vector<std::string> instantiationStack;

  auto operator<=>(const MonomorphizationDiagnostic &) const = default;
};

struct MonomorphizationLimits {
  std::size_t maximumInstances = 1024;
  std::size_t maximumDepth = 128;
};

struct MonomorphizationRequest {
  HirFunctionId function;
  std::vector<HirGenericArgument> genericArguments;
  MonomorphizationLimits limits;
};

struct MonomorphizedFunction {
  std::string key;
  HirFunctionId genericFunction;
  HirFunctionId function;
  std::vector<HirGenericArgument> genericArguments;

  auto operator<=>(const MonomorphizedFunction &) const = default;
};

struct MonomorphizationResult {
  SemanticIrModule module;
  std::vector<MonomorphizedFunction> functions;
  std::vector<MonomorphizationDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
  [[nodiscard]] const MonomorphizedFunction *
  find(std::string_view instanceKey) const;
};

// The key is independent of arena order for all structurally valid type graphs.
// Invalid references are encoded explicitly, making diagnostics reproducible
// too.
[[nodiscard]] std::string makeMonomorphizationInstanceKey(
    const SemanticIrModule &module, HirFunctionId function,
    const std::vector<HirGenericArgument> &genericArguments);

[[nodiscard]] MonomorphizationResult
monomorphize(const SemanticIrModule &module,
             const MonomorphizationRequest &request);

[[nodiscard]] MonomorphizationResult
monomorphize(const SemanticIrModule &module, HirFunctionId function,
             std::vector<HirGenericArgument> genericArguments,
             MonomorphizationLimits limits = {});

} // namespace zeno::stage0::semantic
