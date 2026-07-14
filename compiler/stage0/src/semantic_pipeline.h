#pragma once

#include "hir_decl_lowering.h"
#include "hir_expr_lowering.h"
#include "mir_value_lowering.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

enum class SemanticPipelineNodeKind : std::uint8_t {
  Declaration,
  Type,
  Pattern,
  Expression,
  Statement,
  Source,
};

enum class SemanticCoverageStatus : std::uint8_t { Lowered, Diagnostic };

struct SemanticCoverageEntry {
  SemanticPipelineNodeKind kind = SemanticPipelineNodeKind::Declaration;
  std::string sourceId;
  std::size_t occurrence = 0;
  SemanticCoverageStatus status = SemanticCoverageStatus::Diagnostic;
  std::vector<std::size_t> diagnosticIndexes;

  auto operator<=>(const SemanticCoverageEntry &) const = default;
};

struct SemanticCoverageMatrix {
  std::vector<SemanticCoverageEntry> entries;

  [[nodiscard]] bool complete() const;
  [[nodiscard]] const SemanticCoverageEntry *
  find(SemanticPipelineNodeKind kind, std::string_view sourceId,
       std::size_t occurrence = 0) const;
};

enum class SemanticPipelineDiagnosticSeverity : std::uint8_t {
  Warning,
  Error,
};

enum class SemanticPipelineStage : std::uint8_t {
  TypedGraphs,
  HirDeclarations,
  HirExpressions,
  HirGate,
  MirValues,
  ControlFlow,
  SourceLinks,
  Completeness,
  SemanticIr,
};

enum class SemanticPipelineDiagnosticCode : std::uint8_t {
  InvalidTypedGraph,
  DeclarationLowering,
  ExpressionLowering,
  HirGateRejected,
  MirValueLowering,
  MissingMirCallSite,
  MissingControlLowerer,
  ControlLowering,
  InvalidControlResult,
  InvalidSourceLink,
  MissingCoverage,
  SemanticIrVerification,
};

struct SemanticPipelineDiagnostic {
  SemanticPipelineDiagnosticCode code =
      SemanticPipelineDiagnosticCode::InvalidTypedGraph;
  SemanticPipelineDiagnosticSeverity severity =
      SemanticPipelineDiagnosticSeverity::Error;
  SemanticPipelineStage stage = SemanticPipelineStage::TypedGraphs;
  std::optional<SemanticPipelineNodeKind> nodeKind;
  std::string sourceId;
  SourceSpan span;
  std::string message;

  auto operator<=>(const SemanticPipelineDiagnostic &) const = default;
};

struct SemanticPipelineMappings {
  std::unordered_map<std::string, HirDeclarationId> declarations;
  std::unordered_map<std::string, HirFunctionId> functions;
  std::unordered_map<std::string, HirTypeId> types;
  std::unordered_map<std::string, HirPatternId> patterns;
  std::unordered_map<std::string, HirExpressionId> expressions;
};

struct SemanticHirGateResult {
  bool accepted = true;
  std::vector<SemanticPipelineDiagnostic> diagnostics;
};

using SemanticHirGate = std::function<SemanticHirGateResult(
    HirModule &, const SemanticPipelineMappings &)>;

using SemanticMirFragmentPayload =
    std::variant<MirRvalue, MirAssignStatement, MirCallTerminator>;

struct SemanticMirFragment {
  ExpressionId source;
  HirExpressionId expression;
  SemanticMirFragmentPayload payload;

  auto operator<=>(const SemanticMirFragment &) const = default;
};

enum class SemanticControlDiagnosticCode : std::uint8_t {
  UnsupportedExpression,
  UnsupportedStatement,
  InvalidControlFlow,
  ResolverFailure,
  InternalInvariant,
};

struct SemanticControlDiagnostic {
  SemanticControlDiagnosticCode code =
      SemanticControlDiagnosticCode::InternalInvariant;
  std::optional<ExpressionId> expression;
  std::optional<StatementId> statement;
  SourceSpan span;
  std::string message;

  auto operator<=>(const SemanticControlDiagnostic &) const = default;
};

struct SemanticControlLoweringRequest {
  const StatementGraph &statements;
  const ExpressionGraph &expressions;
  const SourceGraph &sources;
  HirModule &hir;
  LoweringContext &context;
  const SemanticPipelineMappings &mappings;
  const std::vector<SemanticMirFragment> &mirFragments;
};

struct SemanticControlLoweringResult {
  MirModule mir;
  std::vector<ExpressionId> loweredExpressions;
  std::vector<StatementId> loweredStatements;
  std::vector<StatementBodyId> loweredBodies;
  std::vector<SemanticControlDiagnostic> diagnostics;
};

using SemanticControlLowerer = std::function<SemanticControlLoweringResult(
    const SemanticControlLoweringRequest &)>;

using SemanticMirCallSiteResolver = std::function<std::optional<MirCallSite>(
    const ExpressionNode &, HirExpressionId)>;

struct SemanticPipelineOptions {
  // Runs after all typed declarations and expressions have become HIR, and
  // before any MIR fragment or CFG is constructed. A rejected gate stops the
  // pipeline, so type checking and inferred-type materialization can be an
  // authoritative boundary rather than a post-lowering audit.
  SemanticHirGate hirGate;
  MirValueResolvers mirValueResolvers;
  SemanticMirCallSiteResolver mirCallSite;
  SemanticControlLowerer controlLowerer;
};

struct SemanticCoverageSummary {
  std::size_t expected = 0;
  std::size_t lowered = 0;
  std::size_t diagnostic = 0;
  std::size_t missing = 0;
  std::size_t duplicate = 0;

  [[nodiscard]] bool accepted() const {
    return expected == lowered + diagnostic && missing == 0 && duplicate == 0;
  }
};

struct SemanticPipelineVerification {
  std::array<SemanticCoverageSummary, 6> coverage;
  std::size_t invalidDiagnosticReferences = 0;
  std::size_t errors = 0;
  bool typedGraphsAccepted = false;
  SemanticIrVerification semanticIr;

  [[nodiscard]] bool accepted() const;
};

struct SemanticPipelineResult {
  SemanticIrModule module;
  SemanticPipelineMappings mappings;
  std::vector<SemanticMirFragment> mirFragments;
  std::vector<SemanticPipelineDiagnostic> diagnostics;
  SemanticCoverageMatrix coverage;
  SemanticPipelineVerification verification;

  [[nodiscard]] bool accepted() const;
};

[[nodiscard]] SemanticPipelineResult lowerSemanticPipeline(
    const DeclarationGraph &declarations, const TypeGraph &types,
    const PatternGraph &patterns, const ExpressionGraph &expressions,
    const StatementGraph &statements, const SourceGraph &sources,
    const HirDeclPackageContext &package,
    const HirExpressionResolvers &expressionResolvers,
    const SemanticPipelineOptions &options = {});

[[nodiscard]] SemanticPipelineVerification verifySemanticPipeline(
    const SemanticPipelineResult &result, const DeclarationGraph &declarations,
    const TypeGraph &types, const PatternGraph &patterns,
    const ExpressionGraph &expressions, const StatementGraph &statements,
    const SourceGraph &sources);

} // namespace zeno::stage0::semantic
