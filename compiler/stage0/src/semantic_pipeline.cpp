#include "semantic_pipeline.h"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

using NodeKey = std::pair<SemanticPipelineNodeKind, std::string>;
using ScopedNodeKey =
    std::tuple<std::string, std::string, std::string, std::string>;
using CrossGraphNodeKey = std::tuple<std::string, std::string, std::string>;

constexpr std::size_t nodeKindCount = 6;

bool validNodeKind(SemanticPipelineNodeKind kind) {
  return static_cast<std::size_t>(kind) < nodeKindCount;
}

std::size_t kindIndex(SemanticPipelineNodeKind kind) {
  return static_cast<std::size_t>(kind);
}

ScopedNodeKey scopedNodeKey(const AstOrigin &origin, std::string_view id) {
  return {origin.file, origin.module, origin.owner, std::string(id)};
}

CrossGraphNodeKey crossGraphNodeKey(const AstOrigin &origin,
                                    std::string_view id) {
  return {origin.file, origin.module, std::string(id)};
}

SourceSpan spanFor(const AstOrigin &origin) {
  const auto line = static_cast<std::uint32_t>(std::max(origin.line, 1));
  const auto column = static_cast<std::uint32_t>(std::max(origin.column, 1));
  return {origin.file, {0, line, column}, {0, line, column + 1}};
}

void addDiagnostic(
    std::vector<SemanticPipelineDiagnostic> &diagnostics,
    SemanticPipelineDiagnosticCode code, SemanticPipelineStage stage,
    std::string message,
    std::optional<SemanticPipelineNodeKind> nodeKind = std::nullopt,
    std::string sourceId = {}, SourceSpan span = {},
    SemanticPipelineDiagnosticSeverity severity =
        SemanticPipelineDiagnosticSeverity::Error) {
  diagnostics.push_back({code, severity, stage, nodeKind, std::move(sourceId),
                         std::move(span), std::move(message)});
}

bool hasNodeDiagnostic(const std::vector<SemanticPipelineDiagnostic> &items,
                       SemanticPipelineNodeKind kind,
                       std::string_view sourceId) {
  return std::any_of(items.begin(), items.end(), [&](const auto &item) {
    return item.nodeKind == kind && item.sourceId == sourceId;
  });
}

bool isControlExpressionKind(ExpressionKind kind) {
  switch (kind) {
  case ExpressionKind::Block:
  case ExpressionKind::Closure:
  case ExpressionKind::AsyncBlock:
  case ExpressionKind::TrustBlock:
  case ExpressionKind::Await:
  case ExpressionKind::Try:
  case ExpressionKind::If:
  case ExpressionKind::While:
  case ExpressionKind::For:
  case ExpressionKind::Match:
    return true;
  default:
    return false;
  }
}

bool isControlHirExpression(const HirExpression &expression) {
  return std::holds_alternative<HirBlockExpression>(expression.payload) ||
         std::holds_alternative<HirIfExpression>(expression.payload) ||
         std::holds_alternative<HirMatchExpression>(expression.payload) ||
         std::holds_alternative<HirReturnExpression>(expression.payload) ||
         std::holds_alternative<HirAwaitExpression>(expression.payload);
}

template <typename Node, typename Id>
std::vector<const Node *> sortedUniqueNodes(const std::vector<Node> &nodes,
                                            Id Node::*idMember) {
  std::vector<const Node *> result;
  result.reserve(nodes.size());
  for (const auto &node : nodes)
    result.push_back(&node);
  std::sort(result.begin(), result.end(),
            [&](const Node *left, const Node *right) {
              return (left->*idMember).value < (right->*idMember).value;
            });
  result.erase(std::unique(result.begin(), result.end(),
                           [&](const Node *left, const Node *right) {
                             return (left->*idMember).value ==
                                    (right->*idMember).value;
                           }),
               result.end());
  return result;
}

template <typename Node, typename Id>
void appendCoverage(std::vector<SemanticCoverageEntry> &entries,
                    SemanticPipelineNodeKind kind,
                    const std::vector<Node> &nodes, Id Node::*idMember) {
  std::map<std::string, std::size_t> occurrences;
  for (const auto &node : nodes) {
    const std::string &id = (node.*idMember).value;
    entries.push_back(
        {kind, id, occurrences[id]++, SemanticCoverageStatus::Diagnostic, {}});
  }
}

template <typename Node, typename Id>
void diagnoseDuplicateIds(std::vector<SemanticPipelineDiagnostic> &diagnostics,
                          SemanticPipelineNodeKind kind,
                          const std::vector<Node> &nodes, Id Node::*idMember) {
  std::map<std::string, std::vector<const Node *>> grouped;
  for (const auto &node : nodes)
    grouped[(node.*idMember).value].push_back(&node);
  for (const auto &[id, duplicates] : grouped) {
    if (duplicates.size() < 2)
      continue;
    addDiagnostic(diagnostics,
                  SemanticPipelineDiagnosticCode::InvalidTypedGraph,
                  SemanticPipelineStage::TypedGraphs,
                  "typed graph contains duplicate node ids", kind, id,
                  spanFor(duplicates.front()->origin));
  }
}

template <typename Node, typename Id>
std::unordered_set<std::string> nodeIds(const std::vector<Node> &nodes,
                                        Id Node::*idMember) {
  std::unordered_set<std::string> result;
  for (const auto &node : nodes)
    result.insert((node.*idMember).value);
  return result;
}

std::optional<NodeKey>
declarationDiagnosticNode(const HirDeclDiagnostic &diagnostic) {
  if (diagnostic.declaration)
    return NodeKey{SemanticPipelineNodeKind::Declaration,
                   diagnostic.declaration->value};
  if (diagnostic.type)
    return NodeKey{SemanticPipelineNodeKind::Type, diagnostic.type->value};
  if (diagnostic.pattern)
    return NodeKey{SemanticPipelineNodeKind::Pattern,
                   diagnostic.pattern->value};
  return std::nullopt;
}

std::optional<NodeKey>
controlDiagnosticNode(const SemanticControlDiagnostic &diagnostic) {
  if (diagnostic.expression)
    return NodeKey{SemanticPipelineNodeKind::Expression,
                   diagnostic.expression->value};
  if (diagnostic.statement)
    return NodeKey{SemanticPipelineNodeKind::Statement,
                   diagnostic.statement->value};
  return std::nullopt;
}

bool isDirectMirCall(const HirExpression &expression) {
  const auto *call = std::get_if<HirCallExpression>(&expression.payload);
  return call != nullptr &&
         !std::holds_alternative<HirConstructorCallTarget>(call->target);
}

template <typename T>
void appendMirDiagnostics(
    const MirValueLoweringResult<T> &lowering, const ExpressionNode &source,
    std::vector<SemanticPipelineDiagnostic> &diagnostics) {
  for (const auto &item : lowering.diagnostics) {
    addDiagnostic(diagnostics, SemanticPipelineDiagnosticCode::MirValueLowering,
                  SemanticPipelineStage::MirValues, item.message,
                  SemanticPipelineNodeKind::Expression, source.id.value,
                  item.span);
  }
}

std::vector<SemanticCoverageEntry>
expectedCoverage(const DeclarationGraph &declarations, const TypeGraph &types,
                 const PatternGraph &patterns,
                 const ExpressionGraph &expressions,
                 const StatementGraph &statements, const SourceGraph &sources) {
  std::vector<SemanticCoverageEntry> result;
  appendCoverage(result, SemanticPipelineNodeKind::Declaration,
                 declarations.nodes, &DeclarationNode::id);
  appendCoverage(result, SemanticPipelineNodeKind::Type, types.nodes,
                 &TypeNode::id);
  appendCoverage(result, SemanticPipelineNodeKind::Pattern, patterns.nodes,
                 &PatternNode::id);
  appendCoverage(result, SemanticPipelineNodeKind::Expression,
                 expressions.nodes, &ExpressionNode::id);
  appendCoverage(result, SemanticPipelineNodeKind::Statement, statements.nodes,
                 &StatementNode::id);
  appendCoverage(result, SemanticPipelineNodeKind::Source, sources.nodes,
                 &SourceNode::id);
  std::sort(result.begin(), result.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.kind, left.sourceId, left.occurrence) <
                     std::tie(right.kind, right.sourceId, right.occurrence);
            });
  return result;
}

} // namespace

bool SemanticCoverageMatrix::complete() const {
  return std::all_of(entries.begin(), entries.end(), [](const auto &entry) {
    return entry.status == SemanticCoverageStatus::Lowered ||
           (entry.status == SemanticCoverageStatus::Diagnostic &&
            !entry.diagnosticIndexes.empty());
  });
}

const SemanticCoverageEntry *
SemanticCoverageMatrix::find(SemanticPipelineNodeKind kind,
                             std::string_view sourceId,
                             std::size_t occurrence) const {
  const auto found =
      std::find_if(entries.begin(), entries.end(), [&](const auto &entry) {
        return entry.kind == kind && entry.sourceId == sourceId &&
               entry.occurrence == occurrence;
      });
  return found == entries.end() ? nullptr : &*found;
}

bool SemanticPipelineVerification::accepted() const {
  return typedGraphsAccepted && invalidDiagnosticReferences == 0 &&
         errors == 0 && semanticIr.accepted() &&
         std::all_of(coverage.begin(), coverage.end(),
                     [](const auto &item) { return item.accepted(); });
}

bool SemanticPipelineResult::accepted() const {
  return verification.accepted() &&
         std::none_of(diagnostics.begin(), diagnostics.end(),
                      [](const auto &diagnostic) {
                        return diagnostic.severity ==
                               SemanticPipelineDiagnosticSeverity::Error;
                      });
}

SemanticPipelineResult lowerSemanticPipeline(
    const DeclarationGraph &declarations, const TypeGraph &types,
    const PatternGraph &patterns, const ExpressionGraph &expressions,
    const StatementGraph &statements, const SourceGraph &sources,
    const HirDeclPackageContext &package,
    const HirExpressionResolvers &expressionResolvers,
    const SemanticPipelineOptions &options) {
  SemanticPipelineResult result;
  result.coverage.entries = expectedCoverage(declarations, types, patterns,
                                             expressions, statements, sources);

  const auto typedVerification = verifyTypedAstGraphs(
      declarations, types, patterns, statements, expressions);
  const auto sourceVerification = verifySourceGraph(
      sources, expressions, statements, declarations, types, patterns);
  if (!typedVerification.accepted()) {
    addDiagnostic(result.diagnostics,
                  SemanticPipelineDiagnosticCode::InvalidTypedGraph,
                  SemanticPipelineStage::TypedGraphs,
                  "typed declaration, type, pattern, expression, or statement "
                  "graph is invalid");
  }
  if (!sourceVerification.accepted()) {
    addDiagnostic(
        result.diagnostics, SemanticPipelineDiagnosticCode::InvalidTypedGraph,
        SemanticPipelineStage::TypedGraphs, "typed source graph is invalid");
  }
  diagnoseDuplicateIds(result.diagnostics,
                       SemanticPipelineNodeKind::Declaration,
                       declarations.nodes, &DeclarationNode::id);
  diagnoseDuplicateIds(result.diagnostics, SemanticPipelineNodeKind::Type,
                       types.nodes, &TypeNode::id);
  diagnoseDuplicateIds(result.diagnostics, SemanticPipelineNodeKind::Pattern,
                       patterns.nodes, &PatternNode::id);
  diagnoseDuplicateIds(result.diagnostics, SemanticPipelineNodeKind::Expression,
                       expressions.nodes, &ExpressionNode::id);
  diagnoseDuplicateIds(result.diagnostics, SemanticPipelineNodeKind::Statement,
                       statements.nodes, &StatementNode::id);
  diagnoseDuplicateIds(result.diagnostics, SemanticPipelineNodeKind::Source,
                       sources.nodes, &SourceNode::id);

  auto declarationLowering =
      lowerHirDeclarations(declarations, types, patterns, package);
  for (const auto &diagnostic : declarationLowering.diagnostics) {
    const auto node = declarationDiagnosticNode(diagnostic);
    addDiagnostic(result.diagnostics,
                  SemanticPipelineDiagnosticCode::DeclarationLowering,
                  SemanticPipelineStage::HirDeclarations, diagnostic.message,
                  node ? std::optional(node->first) : std::nullopt,
                  node ? node->second : std::string{}, diagnostic.span,
                  diagnostic.severity == HirDeclDiagnosticSeverity::Warning
                      ? SemanticPipelineDiagnosticSeverity::Warning
                      : SemanticPipelineDiagnosticSeverity::Error);
  }

  result.mappings.declarations = declarationLowering.declarationIds;
  result.mappings.functions = declarationLowering.functionIds;
  result.mappings.types = declarationLowering.typeIds;
  result.mappings.patterns = declarationLowering.patternIds;
  result.module.hir = std::move(declarationLowering.module);

  LoweringContext context(result.module.hir);
  std::vector<std::pair<std::string, std::string>> packageSources(
      package.sources.begin(), package.sources.end());
  std::sort(packageSources.begin(), packageSources.end());
  for (const auto &[file, source] : packageSources)
    context.registerSource(file, source);
  for (const auto &[source, target] : result.mappings.declarations)
    context.bind(DeclarationId{source}, target);
  for (const auto &[source, target] : result.mappings.types)
    context.bind(TypeId{source}, target);
  for (const auto &[source, target] : result.mappings.patterns)
    context.bind(PatternId{source}, target);

  const auto orderedExpressions =
      sortedUniqueNodes(expressions.nodes, &ExpressionNode::id);
  std::unordered_set<std::string> expressionChildren;
  for (const auto &edge : expressions.edges) {
    if (const auto *child = std::get_if<ExpressionId>(&edge.child))
      expressionChildren.insert(child->value);
  }
  std::vector<const ExpressionNode *> expressionLoweringOrder;
  expressionLoweringOrder.reserve(orderedExpressions.size());
  for (const auto *node : orderedExpressions) {
    if (!expressionChildren.contains(node->id.value))
      expressionLoweringOrder.push_back(node);
  }
  for (const auto *node : orderedExpressions) {
    if (expressionChildren.contains(node->id.value))
      expressionLoweringOrder.push_back(node);
  }
  for (const auto *node : expressionLoweringOrder) {
    if (isControlExpressionKind(node->kind))
      continue;
    const auto lowered = lowerHirExpression(expressions, statements, node->id,
                                            context, expressionResolvers);
    for (const auto &diagnostic : lowered.diagnostics) {
      addDiagnostic(result.diagnostics,
                    SemanticPipelineDiagnosticCode::ExpressionLowering,
                    SemanticPipelineStage::HirExpressions, diagnostic.message,
                    SemanticPipelineNodeKind::Expression,
                    diagnostic.expression.value, spanFor(diagnostic.origin));
    }
  }
  for (const auto *node : orderedExpressions) {
    if (const auto id = context.lookup(node->id))
      result.mappings.expressions.insert_or_assign(node->id.value, *id);
  }

  if (options.hirGate) {
    auto gate = options.hirGate(result.module.hir, result.mappings);
    result.diagnostics.insert(result.diagnostics.end(),
                              std::make_move_iterator(gate.diagnostics.begin()),
                              std::make_move_iterator(gate.diagnostics.end()));
    if (!gate.accepted) {
      if (result.diagnostics.empty()) {
        addDiagnostic(result.diagnostics,
                      SemanticPipelineDiagnosticCode::HirGateRejected,
                      SemanticPipelineStage::HirGate,
                      "HIR gate rejected the module before MIR lowering");
      }
      std::sort(result.diagnostics.begin(), result.diagnostics.end());
      result.diagnostics.erase(
          std::unique(result.diagnostics.begin(), result.diagnostics.end()),
          result.diagnostics.end());
      result.verification =
          verifySemanticPipeline(result, declarations, types, patterns,
                                 expressions, statements, sources);
      return result;
    }
  }

  std::unordered_set<std::string> mirLoweredExpressions;
  std::unordered_set<std::string> expressionsRequiringControl;
  for (const auto *node : orderedExpressions) {
    if (isControlExpressionKind(node->kind)) {
      expressionsRequiringControl.insert(node->id.value);
      continue;
    }
    const auto mapped = result.mappings.expressions.find(node->id.value);
    if (mapped == result.mappings.expressions.end())
      continue;
    const auto *hir = result.module.hir.find(mapped->second);
    if (hir == nullptr)
      continue;
    if (isControlHirExpression(*hir)) {
      expressionsRequiringControl.insert(node->id.value);
      continue;
    }

    if (std::holds_alternative<HirAssignmentExpression>(hir->payload)) {
      const auto lowered = lowerMirAssignment(result.module.hir, hir->id,
                                              options.mirValueResolvers);
      appendMirDiagnostics(lowered, *node, result.diagnostics);
      if (lowered.accepted()) {
        result.mirFragments.push_back(
            {node->id, hir->id, std::move(*lowered.value)});
        mirLoweredExpressions.insert(node->id.value);
      }
      continue;
    }
    if (isDirectMirCall(*hir)) {
      if (!options.mirCallSite) {
        addDiagnostic(result.diagnostics,
                      SemanticPipelineDiagnosticCode::MissingMirCallSite,
                      SemanticPipelineStage::MirValues,
                      "MIR call site resolver is not installed",
                      SemanticPipelineNodeKind::Expression, node->id.value,
                      hir->span);
        continue;
      }
      const auto site = options.mirCallSite(*node, hir->id);
      if (!site) {
        addDiagnostic(result.diagnostics,
                      SemanticPipelineDiagnosticCode::MissingMirCallSite,
                      SemanticPipelineStage::MirValues,
                      "MIR call site resolver did not schedule the call",
                      SemanticPipelineNodeKind::Expression, node->id.value,
                      hir->span);
        continue;
      }
      const auto lowered = lowerMirCallTerminator(
          result.module.hir, hir->id, *site, options.mirValueResolvers);
      appendMirDiagnostics(lowered, *node, result.diagnostics);
      if (lowered.accepted()) {
        result.mirFragments.push_back(
            {node->id, hir->id, std::move(*lowered.value)});
        mirLoweredExpressions.insert(node->id.value);
      }
      continue;
    }

    const auto lowered =
        lowerMirRvalue(result.module.hir, hir->id, options.mirValueResolvers);
    appendMirDiagnostics(lowered, *node, result.diagnostics);
    if (lowered.accepted()) {
      result.mirFragments.push_back(
          {node->id, hir->id, std::move(*lowered.value)});
      mirLoweredExpressions.insert(node->id.value);
    }
  }
  std::sort(result.mirFragments.begin(), result.mirFragments.end(),
            [](const auto &left, const auto &right) {
              return left.source.value < right.source.value;
            });

  std::unordered_set<std::string> controlLoweredExpressions;
  std::unordered_set<std::string> controlLoweredStatements;
  std::unordered_set<std::string> controlLoweredBodies;
  result.module.mir.span = result.module.hir.span;
  result.module.mir.path = result.module.hir.path;
  if (options.controlLowerer) {
    const SemanticControlLoweringRequest request{
        statements,         expressions, sources,
        result.module.hir,  context,     result.mappings,
        result.mirFragments};
    auto control = options.controlLowerer(request);
    result.module.mir = std::move(control.mir);
    const auto expressionIds = nodeIds(expressions.nodes, &ExpressionNode::id);
    const auto statementIds = nodeIds(statements.nodes, &StatementNode::id);
    const auto bodyIds = nodeIds(statements.bodyNodes, &StatementBodyNode::id);
    for (const auto &source : control.loweredExpressions) {
      const auto mapped = context.lookup(source);
      if (!expressionIds.contains(source.value) || !mapped ||
          result.module.hir.find(*mapped) == nullptr) {
        addDiagnostic(result.diagnostics,
                      SemanticPipelineDiagnosticCode::InvalidControlResult,
                      SemanticPipelineStage::ControlFlow,
                      "control lowerer returned an invalid expression binding",
                      SemanticPipelineNodeKind::Expression, source.value);
        continue;
      }
      result.mappings.expressions.insert_or_assign(source.value, *mapped);
      controlLoweredExpressions.insert(source.value);
    }
    for (const auto &source : control.loweredStatements) {
      if (!statementIds.contains(source.value)) {
        addDiagnostic(result.diagnostics,
                      SemanticPipelineDiagnosticCode::InvalidControlResult,
                      SemanticPipelineStage::ControlFlow,
                      "control lowerer returned an unknown statement id",
                      SemanticPipelineNodeKind::Statement, source.value);
        continue;
      }
      controlLoweredStatements.insert(source.value);
    }
    for (const auto &source : control.loweredBodies) {
      if (!bodyIds.contains(source.value)) {
        addDiagnostic(result.diagnostics,
                      SemanticPipelineDiagnosticCode::InvalidControlResult,
                      SemanticPipelineStage::ControlFlow,
                      "control lowerer returned an unknown statement body id");
        continue;
      }
      controlLoweredBodies.insert(source.value);
    }
    for (const auto &diagnostic : control.diagnostics) {
      const auto node = controlDiagnosticNode(diagnostic);
      addDiagnostic(result.diagnostics,
                    SemanticPipelineDiagnosticCode::ControlLowering,
                    SemanticPipelineStage::ControlFlow, diagnostic.message,
                    node ? std::optional(node->first) : std::nullopt,
                    node ? node->second : std::string{}, diagnostic.span);
    }
  } else {
    for (const auto &source : expressionsRequiringControl) {
      const auto found = std::find_if(
          orderedExpressions.begin(), orderedExpressions.end(),
          [&](const auto *node) { return node->id.value == source; });
      addDiagnostic(
          result.diagnostics,
          SemanticPipelineDiagnosticCode::MissingControlLowerer,
          SemanticPipelineStage::ControlFlow,
          "control expression requires an installed control/CFG lowerer",
          SemanticPipelineNodeKind::Expression, source,
          found == orderedExpressions.end() ? SourceSpan{}
                                            : spanFor((*found)->origin));
    }
    for (const auto &statement : statements.nodes) {
      addDiagnostic(result.diagnostics,
                    SemanticPipelineDiagnosticCode::MissingControlLowerer,
                    SemanticPipelineStage::ControlFlow,
                    "statement requires an installed control/CFG lowerer",
                    SemanticPipelineNodeKind::Statement, statement.id.value,
                    spanFor(statement.origin));
    }
  }

  std::set<NodeKey> lowered;
  for (const auto &item : declarationLowering.declarations) {
    if (item.representation != HirDeclarationRepresentation::ErrorPlaceholder)
      lowered.emplace(SemanticPipelineNodeKind::Declaration, item.source.value);
  }
  for (const auto &[source, target] : result.mappings.types) {
    if (result.module.hir.find(target) != nullptr)
      lowered.emplace(SemanticPipelineNodeKind::Type, source);
  }
  for (const auto &[source, target] : result.mappings.patterns) {
    if (result.module.hir.find(target) != nullptr)
      lowered.emplace(SemanticPipelineNodeKind::Pattern, source);
  }
  for (const auto &source : mirLoweredExpressions)
    lowered.emplace(SemanticPipelineNodeKind::Expression, source);
  for (const auto &source : controlLoweredExpressions)
    lowered.emplace(SemanticPipelineNodeKind::Expression, source);
  for (const auto &source : controlLoweredStatements)
    lowered.emplace(SemanticPipelineNodeKind::Statement, source);

  std::set<ScopedNodeKey> sourceIds;
  std::set<ScopedNodeKey> declarationIds;
  std::set<ScopedNodeKey> statementIds;
  std::set<ScopedNodeKey> bodyIds;
  std::set<CrossGraphNodeKey> typeIds;
  std::set<CrossGraphNodeKey> patternIds;
  std::set<CrossGraphNodeKey> expressionIds;
  for (const auto &node : sources.nodes)
    sourceIds.insert(scopedNodeKey(node.origin, node.id.value));
  for (const auto &node : declarations.nodes)
    declarationIds.insert(scopedNodeKey(node.origin, node.id.value));
  for (const auto &node : statements.nodes)
    statementIds.insert(scopedNodeKey(node.origin, node.id.value));
  for (const auto &node : statements.bodyNodes)
    bodyIds.insert(scopedNodeKey(node.origin, node.id.value));
  for (const auto &node : types.nodes)
    typeIds.insert(crossGraphNodeKey(node.origin, node.id.value));
  for (const auto &node : patterns.nodes)
    patternIds.insert(crossGraphNodeKey(node.origin, node.id.value));
  for (const auto &node : expressions.nodes)
    expressionIds.insert(crossGraphNodeKey(node.origin, node.id.value));
  std::unordered_set<std::string> invalidSources;
  std::set<std::tuple<std::string, std::string, std::string, std::string,
                      std::string, std::size_t>>
      sourceEdgeKeys;
  for (const auto &edge : sources.edges) {
    const bool parentExists =
        sourceIds.contains(scopedNodeKey(edge.origin, edge.parent.value));
    const bool childExists =
        sourceIds.contains(scopedNodeKey(edge.origin, edge.child.value));
    if (!parentExists) {
      addDiagnostic(result.diagnostics,
                    SemanticPipelineDiagnosticCode::InvalidSourceLink,
                    SemanticPipelineStage::SourceLinks,
                    "source edge has a dangling parent", std::nullopt, {},
                    spanFor(edge.origin));
    }
    if (!childExists) {
      if (parentExists)
        invalidSources.insert(edge.parent.value);
      addDiagnostic(
          result.diagnostics, SemanticPipelineDiagnosticCode::InvalidSourceLink,
          SemanticPipelineStage::SourceLinks,
          "source edge has a dangling child",
          parentExists ? std::optional(SemanticPipelineNodeKind::Source)
                       : std::nullopt,
          parentExists ? edge.parent.value : std::string{},
          spanFor(edge.origin));
    }
    const auto key =
        std::tuple{edge.origin.file,  edge.origin.module, edge.origin.owner,
                   edge.parent.value, edge.role,          edge.index};
    if (!sourceEdgeKeys.insert(key).second && parentExists) {
      invalidSources.insert(edge.parent.value);
      addDiagnostic(result.diagnostics,
                    SemanticPipelineDiagnosticCode::InvalidSourceLink,
                    SemanticPipelineStage::SourceLinks,
                    "source child role and index occur more than once",
                    SemanticPipelineNodeKind::Source, edge.parent.value,
                    spanFor(edge.origin));
    }
  }

  const auto requireSourceReference = [&](const SourceNode &source,
                                          SemanticPipelineNodeKind kind,
                                          const std::string &id, bool exists) {
    if (!exists || !lowered.contains({kind, id}) ||
        hasNodeDiagnostic(result.diagnostics, kind, id)) {
      invalidSources.insert(source.id.value);
      addDiagnostic(result.diagnostics,
                    SemanticPipelineDiagnosticCode::InvalidSourceLink,
                    SemanticPipelineStage::SourceLinks,
                    "source node refers to a node that was not lowered",
                    SemanticPipelineNodeKind::Source, source.id.value,
                    spanFor(source.origin));
    }
  };
  for (const auto &source : sources.nodes) {
    if (source.declaration)
      requireSourceReference(source, SemanticPipelineNodeKind::Declaration,
                             source.declaration->value,
                             declarationIds.contains(scopedNodeKey(
                                 source.origin, source.declaration->value)));
    if (source.type)
      requireSourceReference(source, SemanticPipelineNodeKind::Type,
                             source.type->value,
                             typeIds.contains(crossGraphNodeKey(
                                 source.origin, source.type->value)));
    if (source.pattern)
      requireSourceReference(source, SemanticPipelineNodeKind::Pattern,
                             source.pattern->value,
                             patternIds.contains(crossGraphNodeKey(
                                 source.origin, source.pattern->value)));
    if (source.expression)
      requireSourceReference(source, SemanticPipelineNodeKind::Expression,
                             source.expression->value,
                             expressionIds.contains(crossGraphNodeKey(
                                 source.origin, source.expression->value)));
    if (source.statement)
      requireSourceReference(source, SemanticPipelineNodeKind::Statement,
                             source.statement->value,
                             statementIds.contains(scopedNodeKey(
                                 source.origin, source.statement->value)));
    if (source.body &&
        (!bodyIds.contains(scopedNodeKey(source.origin, source.body->value)) ||
         !controlLoweredBodies.contains(source.body->value))) {
      invalidSources.insert(source.id.value);
      addDiagnostic(
          result.diagnostics, SemanticPipelineDiagnosticCode::InvalidSourceLink,
          SemanticPipelineStage::SourceLinks,
          "source node refers to a statement body that was not lowered",
          SemanticPipelineNodeKind::Source, source.id.value,
          spanFor(source.origin));
    }
  }
  for (const auto &source : sources.nodes) {
    if (!invalidSources.contains(source.id.value))
      lowered.emplace(SemanticPipelineNodeKind::Source, source.id.value);
  }

  const auto semanticVerification = verifySemanticIr(result.module);
  for (const auto &issue : semanticVerification.issues) {
    addDiagnostic(result.diagnostics,
                  SemanticPipelineDiagnosticCode::SemanticIrVerification,
                  SemanticPipelineStage::SemanticIr, issue.message,
                  std::nullopt, {}, issue.span);
  }

  for (const auto &entry : result.coverage.entries) {
    const NodeKey key{entry.kind, entry.sourceId};
    if (lowered.contains(key) &&
        !hasNodeDiagnostic(result.diagnostics, entry.kind, entry.sourceId))
      continue;
    if (!hasNodeDiagnostic(result.diagnostics, entry.kind, entry.sourceId)) {
      addDiagnostic(
          result.diagnostics, SemanticPipelineDiagnosticCode::MissingCoverage,
          SemanticPipelineStage::Completeness,
          "typed node was neither lowered nor diagnosed by its lowering stage",
          entry.kind, entry.sourceId);
    }
  }

  std::sort(result.diagnostics.begin(), result.diagnostics.end());
  result.diagnostics.erase(
      std::unique(result.diagnostics.begin(), result.diagnostics.end()),
      result.diagnostics.end());
  for (auto &entry : result.coverage.entries) {
    for (std::size_t index = 0; index < result.diagnostics.size(); ++index) {
      const auto &diagnostic = result.diagnostics[index];
      if (diagnostic.nodeKind == entry.kind &&
          diagnostic.sourceId == entry.sourceId)
        entry.diagnosticIndexes.push_back(index);
    }
    entry.status = entry.diagnosticIndexes.empty()
                       ? SemanticCoverageStatus::Lowered
                       : SemanticCoverageStatus::Diagnostic;
  }

  result.verification = verifySemanticPipeline(
      result, declarations, types, patterns, expressions, statements, sources);
  return result;
}

SemanticPipelineVerification verifySemanticPipeline(
    const SemanticPipelineResult &result, const DeclarationGraph &declarations,
    const TypeGraph &types, const PatternGraph &patterns,
    const ExpressionGraph &expressions, const StatementGraph &statements,
    const SourceGraph &sources) {
  SemanticPipelineVerification verification;
  verification.typedGraphsAccepted =
      verifyTypedAstGraphs(declarations, types, patterns, statements,
                           expressions)
          .accepted() &&
      verifySourceGraph(sources, expressions, statements, declarations, types,
                        patterns)
          .accepted();
  verification.semanticIr = verifySemanticIr(result.module);

  const auto expected = expectedCoverage(declarations, types, patterns,
                                         expressions, statements, sources);
  for (const auto &entry : expected)
    ++verification.coverage[kindIndex(entry.kind)].expected;

  using CoverageKey =
      std::tuple<SemanticPipelineNodeKind, std::string, std::size_t>;
  std::map<CoverageKey, std::size_t> expectedCounts;
  std::map<CoverageKey, std::size_t> actualCounts;
  for (const auto &entry : expected)
    ++expectedCounts[{entry.kind, entry.sourceId, entry.occurrence}];
  for (const auto &entry : result.coverage.entries) {
    if (!validNodeKind(entry.kind)) {
      ++verification.invalidDiagnosticReferences;
      continue;
    }
    const CoverageKey key{entry.kind, entry.sourceId, entry.occurrence};
    ++actualCounts[key];
    auto &summary = verification.coverage[kindIndex(entry.kind)];
    if (entry.status == SemanticCoverageStatus::Lowered) {
      ++summary.lowered;
    } else if (entry.status == SemanticCoverageStatus::Diagnostic) {
      ++summary.diagnostic;
      if (entry.diagnosticIndexes.empty())
        ++verification.invalidDiagnosticReferences;
    } else {
      ++verification.invalidDiagnosticReferences;
    }
    for (const auto index : entry.diagnosticIndexes) {
      if (index >= result.diagnostics.size() ||
          result.diagnostics[index].nodeKind != entry.kind ||
          result.diagnostics[index].sourceId != entry.sourceId)
        ++verification.invalidDiagnosticReferences;
    }
  }
  for (const auto &[key, count] : expectedCounts) {
    const auto actual = actualCounts[key];
    auto &summary = verification.coverage[kindIndex(std::get<0>(key))];
    if (actual < count)
      summary.missing += count - actual;
    if (actual > count)
      summary.duplicate += actual - count;
  }
  for (const auto &[key, count] : actualCounts) {
    if (!expectedCounts.contains(key) && validNodeKind(std::get<0>(key)))
      verification.coverage[kindIndex(std::get<0>(key))].duplicate += count;
  }

  std::set<NodeKey> expectedNodeIds;
  for (const auto &entry : expected)
    expectedNodeIds.emplace(entry.kind, entry.sourceId);
  for (const auto &diagnostic : result.diagnostics) {
    if (diagnostic.severity == SemanticPipelineDiagnosticSeverity::Error)
      ++verification.errors;
    if (diagnostic.nodeKind &&
        (!validNodeKind(*diagnostic.nodeKind) ||
         !expectedNodeIds.contains(
             {*diagnostic.nodeKind, diagnostic.sourceId})))
      ++verification.invalidDiagnosticReferences;
  }
  return verification;
}

} // namespace zeno::stage0::semantic
