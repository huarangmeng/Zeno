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
  MissingMethodOwner,
  InvalidMethodReceiver,
  MethodOwnerMismatch,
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

// HIR keeps an impl method's receiver type, but the enclosing Impl declaration
// is intentionally not part of HirModule. Call resolution therefore supplies
// the generic type declaration implemented by the method and its concrete
// arguments. The receiver parameter is the structural link that proves the
// association; monomorphization never infers an owner from names.
struct MonomorphizationMethodOwner {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> genericArguments;
  std::size_t receiverParameter = 0;

  auto operator<=>(const MonomorphizationMethodOwner &) const = default;
};

struct MonomorphizationRequest {
  HirFunctionId function;
  std::vector<HirGenericArgument> genericArguments;
  MonomorphizationLimits limits;
  std::optional<MonomorphizationMethodOwner> methodOwner;
};

struct MonomorphizedFunction {
  std::string key;
  HirFunctionId genericFunction;
  HirFunctionId function;
  std::vector<HirGenericArgument> genericArguments;
  std::optional<MonomorphizationMethodOwner> methodOwner;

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

[[nodiscard]] std::string
makeMonomorphizationInstanceKey(const SemanticIrModule &module,
                                const MonomorphizationRequest &request);

[[nodiscard]] MonomorphizationResult
monomorphize(const SemanticIrModule &module,
             const MonomorphizationRequest &request);

[[nodiscard]] MonomorphizationResult
monomorphize(const SemanticIrModule &module, HirFunctionId function,
             std::vector<HirGenericArgument> genericArguments,
             MonomorphizationLimits limits = {});

} // namespace zeno::stage0::semantic
