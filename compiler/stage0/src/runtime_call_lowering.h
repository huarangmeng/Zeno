#pragma once

#include "mir.h"
#include "runtime_symbol_registry.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

// Runtime calls are identified by semantic identity at the call site. The ABI
// snapshot is carried by the frontend marker so lowering can reject a stale or
// incorrectly resolved intrinsic before consulting operand spelling.
struct RuntimeCallSite {
  HirFunctionId caller;
  MirBasicBlockId block;
  runtime::RuntimeSemanticId semanticId;
  runtime::RuntimeFunctionAbi abi;

  auto operator<=>(const RuntimeCallSite &) const = default;
};

struct RuntimeCallLoweringOptions {
  runtime::RuntimeProfile profile = runtime::RuntimeProfile::Hosted;
  std::uint16_t pointerBitWidth = 64;
  bool lowerDefaultAllocatorFailure = true;
  runtime::RuntimeSemanticOperation oomOperation =
      runtime::RuntimeSemanticOperation::Abort;
};

enum class RuntimeCallLoweringDiagnosticCode : std::uint8_t {
  RegistryRejected,
  UnknownCaller,
  UnknownBlock,
  NotCallTerminator,
  DuplicateCallSite,
  AbiMismatch,
  ArgumentCountMismatch,
  OperandTypeMismatch,
  ResultTypeMismatch,
  UnsupportedCallbackAbi,
  InconsistentCallShape,
  InvalidAllocatorFailureContract,
  SemanticIrRejected,
};

struct RuntimeCallLoweringDiagnostic {
  RuntimeCallLoweringDiagnosticCode code =
      RuntimeCallLoweringDiagnosticCode::SemanticIrRejected;
  SourceSpan span;
  std::string subject;
  std::string message;

  auto operator<=>(const RuntimeCallLoweringDiagnostic &) const = default;
};

struct LoweredRuntimeCall {
  HirFunctionId caller;
  MirBasicBlockId block;
  runtime::RuntimeSemanticId semanticId;
  HirFunctionId runtimeFunction;
  std::string symbol;

  auto operator<=>(const LoweredRuntimeCall &) const = default;
};

struct RuntimeCallLoweringResult {
  std::optional<SemanticIrModule> module;
  std::vector<LoweredRuntimeCall> calls;
  std::vector<runtime::RuntimeNeed> runtimeNeeds;
  std::vector<RuntimeCallLoweringDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return module.has_value() && diagnostics.empty();
  }
};

[[nodiscard]] RuntimeCallLoweringResult lowerRuntimeCalls(
    const SemanticIrModule &module, const std::vector<RuntimeCallSite> &calls,
    const runtime::RuntimeSymbolRegistry &registry,
    RuntimeCallLoweringOptions options = {});

} // namespace zeno::stage0::semantic
