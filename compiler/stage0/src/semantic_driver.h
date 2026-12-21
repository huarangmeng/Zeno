#pragma once

#include "effect_check.h"
#include "llvm_lowering.h"
#include "monomorphization.h"
#include "ownership_check.h"
#include "package_ctfe.h"
#include "runtime_call_lowering.h"
#include "semantic_pipeline.h"
#include "type_check.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

enum class SemanticDriverStage : std::uint8_t {
  TypeCheck,
  EffectCheck,
  SemanticPipeline,
  RuntimeCallLowering,
  Ownership,
  Monomorphization,
  Ctfe,
  LlvmLowering,
};

enum class SemanticDriverDiagnosticCode : std::uint8_t {
  TypeMaterialization,
  EffectNoPanicViolation,
  EffectNoAllocViolation,
  EffectNoBlockViolation,
  EffectPureViolation,
  EffectTotalViolation,
  EffectInterfaceEffectViolation,
  EffectInvalidMayTarget,
  EffectDuplicateFunction,
  EffectUnknownCaller,
  EffectUnknownImplementation,
  MissingMonomorphizationRoot,
  MissingMonomorphizer,
};

struct SemanticDriverDiagnostic {
  SemanticDriverStage stage = SemanticDriverStage::TypeCheck;
  SemanticDriverDiagnosticCode code =
      SemanticDriverDiagnosticCode::TypeMaterialization;
  SourceSpan span;
  std::string message;

  auto operator<=>(const SemanticDriverDiagnostic &) const = default;
};

enum class SemanticEffectPolicy : std::uint8_t {
  Disabled,
  Enforce,
};

struct SemanticEffectOptions {
  SemanticEffectPolicy policy = SemanticEffectPolicy::Disabled;
  EffectCheckInput graph;
};

struct SemanticDriverOptions {
  TypeCheckOptions typeCheck;
  SemanticPipelineOptions semanticPipeline;
  SemanticEffectOptions effects;
  RuntimeCallLoweringOptions runtimeCallLowering;
  PackageCtfePlan packageCtfePlan;
  PackageCtfeOptions packageCtfe;
  std::vector<MonomorphizationRequest> monomorphizationRoots;
  std::function<MonomorphizationResult(const SemanticIrModule &,
                                       const MonomorphizationRequest &)>
      monomorphizer;
};

struct SemanticMonomorphizationResult {
  SemanticIrModule module;
  std::vector<MonomorphizedFunction> functions;
  std::vector<MonomorphizationDiagnostic> diagnostics;
  std::vector<HirFunctionId> identityFunctions;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

struct SemanticDriverRequest {
  const DeclarationGraph &declarations;
  const TypeGraph &types;
  const PatternGraph &patterns;
  const ExpressionGraph &expressions;
  const StatementGraph &statements;
  const SourceGraph &sources;
  const HirDeclPackageContext &package;
  const HirExpressionResolvers &expressionResolvers;
  SemanticDriverOptions options;
  std::vector<RuntimeCallSite> runtimeCalls;
};

struct SemanticDriverResult {
  std::optional<SemanticDriverStage> failedStage;
  std::optional<TypeCheckResult> typeCheck;
  std::optional<EffectCheckResult> effectCheck;
  std::optional<SemanticPipelineResult> semanticPipeline;
  std::optional<RuntimeCallLoweringResult> runtimeCallLowering;
  std::optional<OwnershipModuleCheckResult> ownership;
  std::optional<SemanticMonomorphizationResult> monomorphization;
  std::optional<PackageCtfeResult> packageCtfe;
  std::optional<LlvmLoweringResult> llvmLowering;
  std::vector<SemanticDriverDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const;
};

// Authoritative fail-closed entry point. No later-stage result is exposed after
// a rejected gate.
[[nodiscard]] SemanticDriverResult
runSemanticDriver(const SemanticDriverRequest &request);

} // namespace zeno::stage0::semantic
