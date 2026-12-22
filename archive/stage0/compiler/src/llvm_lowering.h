#pragma once

#include "mir.h"

#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

enum class LlvmLoweringDiagnosticCode : std::uint8_t {
  SemanticIrRejected,
  MissingSemanticContext,
  UnsupportedType,
  UnsupportedOperation,
  TypeMismatch,
  InvalidFunctionInterface,
  UnsupportedUnwind,
};

struct LlvmLoweringDiagnostic {
  LlvmLoweringDiagnosticCode code =
      LlvmLoweringDiagnosticCode::UnsupportedOperation;
  SourceSpan span;
  std::optional<HirFunctionId> function;
  std::string message;

  auto operator<=>(const LlvmLoweringDiagnostic &) const = default;
};

struct LlvmLoweringResult {
  std::string ir;
  std::vector<LlvmLoweringDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return diagnostics.empty() && !ir.empty();
  }
};

struct LlvmLoweringOptions {
  // Stage 0 hosted/freestanding binaries use panic = abort; unwind cleanup
  // edges validated by MIR ownership checking are ignored during abort-mode
  // codegen instead of diagnosing UnsupportedUnwind.
  bool abortOnPanic = false;
};

// This is the generating entry point. It re-runs verifySemanticIr and never
// returns partial IR when verification or lowering fails.
[[nodiscard]] LlvmLoweringResult
lowerSemanticMirToLlvmIr(const SemanticIrModule &module);

[[nodiscard]] LlvmLoweringResult
lowerSemanticMirToLlvmIr(const SemanticIrModule &module,
                         const LlvmLoweringOptions &options);

// Convenience spelling for callers that treat MIR lowering as a pipeline
// stage. It has the same verified-only contract as the entry point above.
[[nodiscard]] LlvmLoweringResult
lowerMirToLlvmIr(const SemanticIrModule &module);

// A bare MirModule cannot be verified or typed with the current semantic IR
// contract. This overload always returns MissingSemanticContext.
[[nodiscard]] LlvmLoweringResult lowerMirToLlvmIr(const MirModule &module);

} // namespace zeno::stage0::semantic
