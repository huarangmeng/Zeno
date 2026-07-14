#pragma once

#include "lowering_context.h"

#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

enum class HirExpressionDiagnosticCode {
  Unsupported,
  MissingNode,
  DuplicateNode,
  Cycle,
  MissingChild,
  UnexpectedChild,
  InvalidChild,
  MissingResolver,
  UnresolvedPayload,
  InvalidPlace,
};

struct HirExpressionDiagnostic {
  HirExpressionDiagnosticCode code = HirExpressionDiagnosticCode::Unsupported;
  ExpressionId expression;
  ExpressionKind kind = ExpressionKind::Unknown;
  AstOrigin origin;
  std::string role;
  std::string message;

  auto operator<=>(const HirExpressionDiagnostic &) const = default;
};

struct HirResolvedLocal {
  std::uint32_t local = 0;
};

struct HirResolvedDeclaration {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> genericArguments;
};

using HirResolvedName =
    std::variant<HirResolvedLocal, HirResolvedDeclaration>;

struct HirIndirectCall {};

using HirResolvedCallTarget =
    std::variant<HirDirectCallTarget, HirIndirectCall,
                 HirConstructorCallTarget, HirBuiltinCallTarget>;

struct HirResolvedCall {
  HirResolvedCallTarget target;
  std::vector<HirGenericArgument> genericArguments;
  // MethodCall receiver edges are prepended to arguments only when requested
  // by the resolved ABI. Other call kinds ignore this flag.
  bool includeReceiver = false;
};

struct HirResolvedField {
  std::string name;
  std::uint32_t declarationIndex = 0;
};

struct HirResolvedAggregate {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> genericArguments;
  // Empty means graph order. Otherwise every entry names one field edge role.
  std::vector<std::string> fieldOrder;
  // Present only for enum constructors. This is the declaration-order variant
  // identity and must come from structured name resolution.
  std::optional<std::uint32_t> enumVariantIndex;
};

struct HirResolvedRange {
  HirResolvedCallTarget target;
  std::vector<HirGenericArgument> genericArguments;
};

struct HirExpressionResolvers {
  std::function<std::optional<SourceSpan>(const ExpressionNode &)> span;
  std::function<std::optional<HirTypeId>(const ExpressionNode &)> type;
  std::function<std::optional<HirConstValue>(const ExpressionNode &)> literal;
  std::function<std::optional<HirResolvedName>(const ExpressionNode &)> name;
  std::function<std::optional<HirUnaryOperator>(const ExpressionNode &)> unary;
  std::function<std::optional<HirBinaryOperator>(const ExpressionNode &)> binary;
  std::function<std::optional<HirAssignmentOperator>(const ExpressionNode &)>
      assignment;
  std::function<std::optional<HirTypeId>(const ExpressionNode &)> castTarget;
  std::function<std::optional<HirResolvedCall>(const ExpressionNode &)> call;
  std::function<std::optional<HirResolvedField>(const ExpressionNode &)> field;
  std::function<std::optional<HirResolvedAggregate>(const ExpressionNode &)>
      aggregate;
  std::function<std::optional<HirResolvedRange>(const ExpressionNode &)> range;
};

struct HirExpressionLoweringResult {
  std::optional<HirExpressionId> expression;
  std::vector<HirExpressionDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return expression.has_value() && diagnostics.empty();
  }
};

// StatementGraph is intentionally part of the boundary: callers can lower a
// graph root directly or select one of a statement's typed expression edges.
// No callback receives ExpressionNode::fact.
[[nodiscard]] HirExpressionLoweringResult lowerHirExpression(
    const ExpressionGraph &expressions, const StatementGraph &statements,
    const ExpressionId &root, LoweringContext &context,
    const HirExpressionResolvers &resolvers);

[[nodiscard]] HirExpressionLoweringResult lowerHirStatementExpression(
    const ExpressionGraph &expressions, const StatementGraph &statements,
    const StatementId &statement, std::string_view role, std::size_t index,
    LoweringContext &context, const HirExpressionResolvers &resolvers);

} // namespace zeno::stage0::semantic
