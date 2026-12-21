#include "semantic_driver.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <variant>

namespace zeno::stage0::semantic {
namespace {

TypeCheckBindings bindingsFor(const SemanticPipelineMappings &mappings) {
  TypeCheckBindings bindings;
  bindings.declarations = mappings.declarations;
  bindings.types = mappings.types;
  bindings.expressions = mappings.expressions;
  return bindings;
}

const HirType *findType(const HirModule &module, HirTypeId id) {
  return module.find(id);
}

std::optional<HirTypeId>
resolvedInferredType(const HirModule &module,
                     const std::map<std::uint32_t, HirTypeId> &inferred,
                     HirTypeId id) {
  std::set<std::uint32_t> visited;
  while (true) {
    if (!visited.insert(id.value).second)
      return std::nullopt;
    const auto *type = findType(module, id);
    if (type == nullptr)
      return std::nullopt;
    const auto *variable = std::get_if<HirInferredType>(&type->payload);
    if (variable == nullptr)
      return id;
    const auto replacement = inferred.find(variable->variable);
    if (replacement == inferred.end())
      return std::nullopt;
    id = replacement->second;
  }
}

bool materializeInferredTypes(
    HirModule &module, const TypeCheckResult &types,
    std::vector<SemanticDriverDiagnostic> &diagnostics) {
  bool accepted = true;
  for (auto &type : module.types) {
    if (!std::holds_alternative<HirInferredType>(type.payload))
      continue;
    const auto replacement =
        resolvedInferredType(module, types.inferredTypes, type.id);
    const auto *resolved =
        replacement ? findType(module, *replacement) : nullptr;
    if (resolved == nullptr ||
        std::holds_alternative<HirInferredType>(resolved->payload)) {
      diagnostics.push_back(
          {SemanticDriverStage::TypeCheck,
           SemanticDriverDiagnosticCode::TypeMaterialization, type.span,
           "accepted type check left an unresolved inferred HIR type"});
      accepted = false;
      continue;
    }
    type.payload = resolved->payload;
  }
  for (auto &expression : module.expressions) {
    const auto found = types.expressionTypes.find(expression.id.value);
    if (found != types.expressionTypes.end())
      expression.type = found->second;
  }
  return accepted;
}

SemanticDriverDiagnosticCode
driverCode(EffectDiagnosticCode code) {
  switch (code) {
  case EffectDiagnosticCode::NoPanicViolation:
    return SemanticDriverDiagnosticCode::EffectNoPanicViolation;
  case EffectDiagnosticCode::NoAllocViolation:
    return SemanticDriverDiagnosticCode::EffectNoAllocViolation;
  case EffectDiagnosticCode::NoBlockViolation:
    return SemanticDriverDiagnosticCode::EffectNoBlockViolation;
  case EffectDiagnosticCode::PureViolation:
    return SemanticDriverDiagnosticCode::EffectPureViolation;
  case EffectDiagnosticCode::TotalViolation:
    return SemanticDriverDiagnosticCode::EffectTotalViolation;
  case EffectDiagnosticCode::InterfaceEffectViolation:
    return SemanticDriverDiagnosticCode::EffectInterfaceEffectViolation;
  case EffectDiagnosticCode::InvalidMayTarget:
    return SemanticDriverDiagnosticCode::EffectInvalidMayTarget;
  case EffectDiagnosticCode::DuplicateFunction:
    return SemanticDriverDiagnosticCode::EffectDuplicateFunction;
  case EffectDiagnosticCode::UnknownCaller:
    return SemanticDriverDiagnosticCode::EffectUnknownCaller;
  case EffectDiagnosticCode::UnknownImplementation:
    return SemanticDriverDiagnosticCode::EffectUnknownImplementation;
  }
  return SemanticDriverDiagnosticCode::EffectUnknownCaller;
}

SourceSpan driverSpan(const EffectSourceLocation &location) {
  const auto offset = static_cast<std::uint32_t>(std::min<std::uint64_t>(
      location.offset, std::numeric_limits<std::uint32_t>::max()));
  const SourcePosition position{offset, 1, 1};
  return {location.file, position, position};
}

void appendEffectDiagnostics(
    const EffectCheckResult &effects,
    std::vector<SemanticDriverDiagnostic> &diagnostics) {
  for (const auto &diagnostic : effects.diagnostics) {
    diagnostics.push_back({SemanticDriverStage::EffectCheck,
                           driverCode(diagnostic.code),
                           driverSpan(diagnostic.location),
                           diagnostic.message});
  }
}

const HirFunction *findFunction(const HirModule &module, HirFunctionId id) {
  return module.find(id);
}

SemanticMonomorphizationResult
monomorphizeModule(const SemanticIrModule &module,
                   const SemanticDriverOptions &options,
                   std::vector<SemanticDriverDiagnostic> &driverDiagnostics) {
  SemanticMonomorphizationResult result;
  result.module = module;

  std::map<std::uint32_t, const MonomorphizationRequest *> roots;
  for (const auto &root : options.monomorphizationRoots)
    roots.insert_or_assign(root.function.value, &root);

  for (const auto &mirFunction : module.mir.functions) {
    const auto *function =
        findFunction(result.module.hir, mirFunction.hirFunction);
    if (function == nullptr)
      continue;
    if (function->genericParameters.empty()) {
      result.identityFunctions.push_back(function->id);
      result.functions.push_back(
          {"identity:function:" + std::to_string(function->id.value),
           function->id,
           function->id,
           {}});
      continue;
    }

    const auto root = roots.find(function->id.value);
    if (root == roots.end()) {
      driverDiagnostics.push_back(
          {SemanticDriverStage::Monomorphization,
           SemanticDriverDiagnosticCode::MissingMonomorphizationRoot,
           function->span,
           "generic MIR function has no concrete monomorphization root"});
      continue;
    }
    if (!options.monomorphizer) {
      driverDiagnostics.push_back(
          {SemanticDriverStage::Monomorphization,
           SemanticDriverDiagnosticCode::MissingMonomorphizer, function->span,
           "generic MIR function requires an installed monomorphizer"});
      continue;
    }
    auto instance = options.monomorphizer(result.module, *root->second);
    result.functions.insert(result.functions.end(), instance.functions.begin(),
                            instance.functions.end());
    result.diagnostics.insert(result.diagnostics.end(),
                              instance.diagnostics.begin(),
                              instance.diagnostics.end());
    if (instance.accepted())
      result.module = std::move(instance.module);
  }

  if (driverDiagnostics.empty() && result.diagnostics.empty()) {
    std::set<std::uint32_t> genericTemplates;
    for (const auto &function : result.module.hir.functions) {
      if (!function.genericParameters.empty())
        genericTemplates.insert(function.id.value);
    }
    std::erase_if(
        result.module.mir.functions, [&](const MirFunction &function) {
          return genericTemplates.contains(function.hirFunction.value);
        });
    std::erase_if(
        result.module.hir.declarations, [&](const HirDeclaration &declaration) {
          const auto *function =
              std::get_if<HirFunctionDeclaration>(&declaration.payload);
          return function != nullptr &&
                 genericTemplates.contains(function->function.value);
        });
    std::erase_if(result.module.hir.functions,
                  [&](const HirFunction &function) {
                    return genericTemplates.contains(function.id.value);
                  });
  }
  return result;
}

} // namespace

bool SemanticDriverResult::accepted() const {
  return !failedStage && diagnostics.empty() && typeCheck &&
         typeCheck->accepted() && (!effectCheck || effectCheck->accepted()) &&
         semanticPipeline && semanticPipeline->accepted() &&
         runtimeCallLowering && runtimeCallLowering->accepted() && ownership &&
         ownership->accepted() && monomorphization &&
         monomorphization->accepted() && packageCtfe &&
         packageCtfe->accepted() && llvmLowering &&
         llvmLowering->accepted();
}

SemanticDriverResult runSemanticDriver(const SemanticDriverRequest &request) {
  SemanticDriverResult result;

  auto pipelineOptions = request.options.semanticPipeline;
  const auto callerHirGate = pipelineOptions.hirGate;
  bool typeGateRan = false;
  bool typeGateAccepted = false;
  bool effectGateRan = false;
  bool effectGateAccepted = false;
  pipelineOptions.hirGate = [&](HirModule &hir,
                                const SemanticPipelineMappings &mappings) {
    SemanticHirGateResult gate;
    if (callerHirGate) {
      gate = callerHirGate(hir, mappings);
      if (!gate.accepted)
        return gate;
    }
    typeGateRan = true;
    result.typeCheck =
        checkTypes(request.declarations, request.types, request.expressions,
                   request.statements, hir, bindingsFor(mappings),
                   request.options.typeCheck);
    if (!result.typeCheck->accepted()) {
      gate.accepted = false;
      return gate;
    }
    if (!materializeInferredTypes(hir, *result.typeCheck, result.diagnostics)) {
      gate.accepted = false;
      return gate;
    }
    typeGateAccepted = true;
    if (request.options.effects.policy == SemanticEffectPolicy::Enforce) {
      effectGateRan = true;
      result.effectCheck = checkEffects(request.options.effects.graph);
      if (!result.effectCheck->accepted()) {
        appendEffectDiagnostics(*result.effectCheck, result.diagnostics);
        gate.accepted = false;
        return gate;
      }
      effectGateAccepted = true;
    }
    return gate;
  };

  auto pipeline = lowerSemanticPipeline(
      request.declarations, request.types, request.patterns,
      request.expressions, request.statements, request.sources, request.package,
      request.expressionResolvers, pipelineOptions);
  if (!pipeline.accepted()) {
    if (typeGateRan && !typeGateAccepted) {
      result.failedStage = SemanticDriverStage::TypeCheck;
    } else if (effectGateRan && !effectGateAccepted) {
      result.failedStage = SemanticDriverStage::EffectCheck;
    } else {
      result.semanticPipeline = std::move(pipeline);
      result.failedStage = SemanticDriverStage::SemanticPipeline;
    }
    return result;
  }

  result.semanticPipeline = std::move(pipeline);
  const auto runtimeRegistry = runtime::createDefaultRuntimeSymbolRegistry();
  result.runtimeCallLowering =
      lowerRuntimeCalls(result.semanticPipeline->module, request.runtimeCalls,
                        runtimeRegistry, request.options.runtimeCallLowering);
  if (!result.runtimeCallLowering->accepted()) {
    result.failedStage = SemanticDriverStage::RuntimeCallLowering;
    return result;
  }

  const auto &loweredModule = *result.runtimeCallLowering->module;
  result.ownership = checkMirOwnership(loweredModule);
  if (!result.ownership->accepted()) {
    result.failedStage = SemanticDriverStage::Ownership;
    return result;
  }

  result.monomorphization =
      monomorphizeModule(loweredModule, request.options, result.diagnostics);
  if (!result.monomorphization->accepted() || !result.diagnostics.empty()) {
    result.failedStage = SemanticDriverStage::Monomorphization;
    return result;
  }

  result.packageCtfe = materializePackageCtfe(
      result.monomorphization->module, request.options.packageCtfePlan,
      request.options.packageCtfe);
  if (!result.packageCtfe->accepted()) {
    result.failedStage = SemanticDriverStage::Ctfe;
    return result;
  }

  result.llvmLowering =
      lowerSemanticMirToLlvmIr(result.monomorphization->module);
  if (!result.llvmLowering->accepted())
    result.failedStage = SemanticDriverStage::LlvmLowering;
  return result;
}

} // namespace zeno::stage0::semantic
