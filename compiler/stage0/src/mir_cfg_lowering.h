#pragma once

#include "mir_value_lowering.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

enum class MirCfgDiagnosticCode : std::uint8_t {
  MissingFunction,
  MissingBody,
  BodyMismatch,
  DanglingReference,
  DuplicateLocal,
  UnsupportedExpression,
  UnsupportedStatement,
  UnsupportedPattern,
  UnsupportedSchemaControlFlow,
  InvalidValue,
  InvalidCall,
  InvalidControlFlow,
  OutsideLoop,
  ResolverFailure,
  InternalInvariant,
};

enum class MirUnsupportedHirControl : std::uint8_t {
  While,
  For,
  Try,
  Break,
  Continue,
};

enum class MirLoopTransferKind : std::uint8_t { Break, Continue };

struct MirCfgDiagnostic {
  MirCfgDiagnosticCode code = MirCfgDiagnosticCode::InternalInvariant;
  SourceSpan span;
  std::optional<HirFunctionId> function;
  std::optional<HirBodyId> body;
  std::optional<HirExpressionId> expression;
  std::optional<HirPatternId> pattern;
  std::optional<MirUnsupportedHirControl> unsupportedControl;
  std::string message;

  auto operator<=>(const MirCfgDiagnostic &) const = default;
};

struct MirLoopScope {
  MirBasicBlockId breakTarget;
  MirBasicBlockId continueTarget;
  std::size_t cleanupDepth = 0;

  auto operator<=>(const MirLoopScope &) const = default;
};

struct MirLoopTargetResult {
  std::optional<MirBasicBlockId> target;
  std::optional<MirCfgDiagnostic> diagnostic;

  [[nodiscard]] bool accepted() const {
    return target.has_value() && !diagnostic.has_value();
  }
};

class MirLoopContext {
public:
  void push(MirLoopScope scope);
  [[nodiscard]] bool pop();
  [[nodiscard]] bool empty() const;
  [[nodiscard]] std::size_t size() const;
  [[nodiscard]] const MirLoopScope *current() const;
  [[nodiscard]] MirLoopTargetResult
  target(MirLoopTransferKind transfer, const SourceSpan &span) const;

private:
  std::vector<MirLoopScope> scopes_;
};

class MirCleanupContext {
public:
  void push(MirBasicBlockId target);
  [[nodiscard]] bool pop();
  [[nodiscard]] bool empty() const;
  [[nodiscard]] std::size_t size() const;
  [[nodiscard]] std::optional<MirBasicBlockId> currentTarget() const;
  [[nodiscard]] std::optional<MirEdge> currentEdge() const;

private:
  std::vector<MirBasicBlockId> targets_;
};

struct MirCfgResolvers {
  // Required when a let or match binding's HIR local number cannot be inferred
  // from declaration order.
  std::function<std::optional<std::uint32_t>(HirPatternId)> patternLocal;
  std::function<std::optional<HirFunctionId>(HirDeclarationId)> function;
  std::function<std::optional<MirAggregateKind>(HirDeclarationId)>
      aggregateKind;
  std::function<std::string(std::uint32_t, HirPatternId)> localName;
  std::function<OwnershipKind(HirTypeId)> ownership;
  std::function<bool(HirTypeId)> mutableStorage;
};

struct MirCfgLoweringOptions {
  MirCfgResolvers resolvers;
  bool emitCleanupEdges = true;
};

struct MirCfgLoweringResult {
  std::optional<MirFunction> function;
  std::vector<MirCfgDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return function.has_value() && diagnostics.empty();
  }
};

[[nodiscard]] MirCfgDiagnostic makeUnsupportedHirControlDiagnostic(
    MirUnsupportedHirControl control, const SourceSpan &span,
    std::optional<HirFunctionId> function = std::nullopt,
    std::optional<HirBodyId> body = std::nullopt);

[[nodiscard]] MirCfgLoweringResult lowerMirCfg(
    const HirModule &module, const HirFunction &function, const HirBody &body,
    const MirCfgLoweringOptions &options = {});

[[nodiscard]] MirCfgLoweringResult lowerMirCfg(
    const HirModule &module, const HirFunction &function,
    const MirCfgLoweringOptions &options = {});

[[nodiscard]] MirCfgLoweringResult lowerMirCfg(
    const HirModule &module, HirFunctionId function,
    const MirCfgLoweringOptions &options = {});

} // namespace zeno::stage0::semantic
