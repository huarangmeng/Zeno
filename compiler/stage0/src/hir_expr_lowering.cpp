#include "hir_expr_lowering.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

struct IndexedEdge {
  const ExpressionEdge *edge = nullptr;
  const ExpressionId *child = nullptr;
};

class HirExpressionLowerer {
public:
  HirExpressionLowerer(const ExpressionGraph &expressions,
                       LoweringContext &context,
                       const HirExpressionResolvers &resolvers)
      : expressions_(expressions), context_(context), resolvers_(resolvers) {
    indexGraph();
  }

  HirExpressionLoweringResult lower(const ExpressionId &root) {
    HirExpressionLoweringResult result;
    result.expression = lowerNode(root);
    result.diagnostics = std::move(diagnostics_);
    if (!result.diagnostics.empty())
      result.expression.reset();
    return result;
  }

private:
  void indexGraph() {
    for (const auto &node : expressions_.nodes) {
      const auto [found, inserted] = nodes_.emplace(node.id.value, &node);
      if (!inserted) {
        diagnose(HirExpressionDiagnosticCode::DuplicateNode, node,
                 "duplicate expression id", {}, node.id.value);
        found->second = nullptr;
      }
    }

    for (const auto &edge : expressions_.edges) {
      const auto *child = std::get_if<ExpressionId>(&edge.child);
      edges_[edge.parent.value].push_back({&edge, child});
    }
  }

  void diagnose(HirExpressionDiagnosticCode code, const ExpressionNode &node,
                std::string message, std::string role = {},
                std::string expression = {}) {
    diagnostics_.push_back({code,
                            ExpressionId{expression.empty() ? node.id.value
                                                            : std::move(expression)},
                            node.kind,
                            node.origin,
                            std::move(role),
                            std::move(message)});
  }

  void diagnoseMissing(const ExpressionId &id) {
    diagnostics_.push_back(
        {HirExpressionDiagnosticCode::MissingNode, id, ExpressionKind::Unknown,
         {}, {}, "expression graph does not contain the requested node"});
  }

  template <typename T>
  std::optional<T> resolve(
      const ExpressionNode &node,
      const std::function<std::optional<T>(const ExpressionNode &)> &resolver,
      std::string_view role) {
    if (!resolver) {
      diagnose(HirExpressionDiagnosticCode::MissingResolver, node,
               "required expression resolver is not installed",
               std::string(role));
      return std::nullopt;
    }
    auto value = resolver(node);
    if (!value) {
      diagnose(HirExpressionDiagnosticCode::UnresolvedPayload, node,
               "expression resolver did not produce a semantic value",
               std::string(role));
    }
    return value;
  }

  std::optional<SourceSpan> span(const ExpressionNode &node) {
    return resolve(node, resolvers_.span, "span");
  }

  std::optional<HirTypeId> type(const ExpressionNode &node) {
    return resolve(node, resolvers_.type, "type");
  }

  const std::vector<IndexedEdge> &edgesFor(const ExpressionNode &node) const {
    static const std::vector<IndexedEdge> empty;
    const auto found = edges_.find(node.id.value);
    return found == edges_.end() ? empty : found->second;
  }

  std::optional<ExpressionId> one(const ExpressionNode &node,
                                  std::string_view role) {
    const ExpressionId *result = nullptr;
    std::size_t count = 0;
    for (const auto &item : edgesFor(node)) {
      if (item.edge->role != role)
        continue;
      ++count;
      if (item.child != nullptr)
        result = item.child;
    }
    if (count == 0) {
      diagnose(HirExpressionDiagnosticCode::MissingChild, node,
               "required expression edge is missing", std::string(role));
      return std::nullopt;
    }
    if (count != 1) {
      diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
               "expression edge role occurs more than once", std::string(role));
      return std::nullopt;
    }
    if (result == nullptr) {
      diagnose(HirExpressionDiagnosticCode::InvalidChild, node,
               "value lowering requires an expression child",
               std::string(role));
      return std::nullopt;
    }
    return *result;
  }

  static std::optional<std::size_t> numberedRole(std::string_view role,
                                                  std::string_view prefix) {
    if (!role.starts_with(prefix) || role.size() == prefix.size())
      return std::nullopt;
    std::size_t index = 0;
    const char *begin = role.data() + prefix.size();
    const char *end = role.data() + role.size();
    const auto parsed = std::from_chars(begin, end, index);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
      return std::nullopt;
    return index;
  }

  std::optional<std::vector<ExpressionId>>
  ordered(const ExpressionNode &node, std::string_view prefix,
          const std::unordered_set<std::string> &fixedRoles = {}) {
    std::vector<std::pair<std::size_t, ExpressionId>> indexed;
    std::unordered_set<std::size_t> seen;
    bool valid = true;
    for (const auto &item : edgesFor(node)) {
      if (fixedRoles.contains(item.edge->role))
        continue;
      const auto index = numberedRole(item.edge->role, prefix);
      if (!index) {
        diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                 "expression edge has an unexpected role", item.edge->role);
        valid = false;
        continue;
      }
      if (item.child == nullptr) {
        diagnose(HirExpressionDiagnosticCode::InvalidChild, node,
                 "ordered value edge must refer to an expression",
                 item.edge->role);
        valid = false;
        continue;
      }
      if (!seen.insert(*index).second) {
        diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                 "ordered expression edge index occurs more than once",
                 item.edge->role);
        valid = false;
        continue;
      }
      indexed.emplace_back(*index, *item.child);
    }
    std::sort(indexed.begin(), indexed.end(),
              [](const auto &left, const auto &right) {
                return left.first < right.first;
              });
    for (std::size_t index = 0; index < indexed.size(); ++index) {
      if (indexed[index].first != index) {
        diagnose(HirExpressionDiagnosticCode::MissingChild, node,
                 "ordered expression edge indexes must be contiguous",
                 std::string(prefix) + std::to_string(index));
        valid = false;
        break;
      }
    }
    if (!valid)
      return std::nullopt;
    std::vector<ExpressionId> result;
    result.reserve(indexed.size());
    for (const auto &[index, child] : indexed) {
      static_cast<void>(index);
      result.push_back(child);
    }
    return result;
  }

  bool noEdges(const ExpressionNode &node) {
    bool valid = true;
    for (const auto &item : edgesFor(node)) {
      diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
               "expression kind does not accept child edges", item.edge->role);
      valid = false;
    }
    return valid;
  }

  bool exactRoles(const ExpressionNode &node,
                  std::initializer_list<std::string_view> roles) {
    std::unordered_set<std::string> allowed;
    for (const auto role : roles)
      allowed.emplace(role);
    bool valid = true;
    for (const auto &item : edgesFor(node)) {
      if (!allowed.contains(item.edge->role)) {
        diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                 "expression edge has an unexpected role", item.edge->role);
        valid = false;
      }
    }
    return valid;
  }

  std::optional<std::vector<ExpressionId>> aggregateFields(
      const ExpressionNode &node, const HirResolvedAggregate &aggregate) {
    std::vector<std::pair<std::string, ExpressionId>> fields;
    bool valid = true;
    for (const auto &item : edgesFor(node)) {
      if (!std::string_view(item.edge->role).starts_with("field")) {
        diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                 "aggregate edge must have a field role", item.edge->role);
        valid = false;
        continue;
      }
      if (item.child == nullptr) {
        diagnose(HirExpressionDiagnosticCode::InvalidChild, node,
                 "aggregate field must refer to an expression",
                 item.edge->role);
        valid = false;
        continue;
      }
      if (std::any_of(fields.begin(), fields.end(), [&](const auto &field) {
            return field.first == item.edge->role;
          })) {
        diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                 "aggregate field role occurs more than once", item.edge->role);
        valid = false;
        continue;
      }
      fields.emplace_back(item.edge->role, *item.child);
    }

    std::vector<ExpressionId> result;
    if (aggregate.fieldOrder.empty()) {
      for (const auto &[role, child] : fields) {
        static_cast<void>(role);
        result.push_back(child);
      }
    } else {
      if (aggregate.fieldOrder.size() != fields.size()) {
        diagnose(HirExpressionDiagnosticCode::MissingChild, node,
                 "aggregate field order does not cover every field", "field");
        valid = false;
      }
      std::unordered_set<std::string> orderedRoles;
      for (const auto &role : aggregate.fieldOrder) {
        if (!orderedRoles.insert(role).second) {
          diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                   "aggregate field order contains a duplicate role", role);
          valid = false;
          continue;
        }
        const auto found = std::find_if(fields.begin(), fields.end(),
                                        [&](const auto &field) {
                                          return field.first == role;
                                        });
        if (found == fields.end()) {
          diagnose(HirExpressionDiagnosticCode::MissingChild, node,
                   "aggregate field order names a missing edge", role);
          valid = false;
          continue;
        }
        result.push_back(found->second);
      }
    }
    return valid ? std::optional<std::vector<ExpressionId>>(std::move(result))
                 : std::nullopt;
  }

  std::optional<std::vector<HirExpressionId>>
  lowerChildren(const std::vector<ExpressionId> &children) {
    std::vector<HirExpressionId> result;
    result.reserve(children.size());
    bool valid = true;
    for (const auto &child : children) {
      const auto lowered = lowerNode(child);
      if (lowered)
        result.push_back(*lowered);
      else
        valid = false;
    }
    return valid ? std::optional<std::vector<HirExpressionId>>(std::move(result))
                 : std::nullopt;
  }

  std::optional<HirCallTarget>
  callTarget(const ExpressionNode &node, const HirResolvedCallTarget &target,
             std::optional<HirExpressionId> callee) {
    return std::visit(
        [&](const auto &value) -> std::optional<HirCallTarget> {
          using Target = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<Target, HirIndirectCall>) {
            if (!callee) {
              diagnose(HirExpressionDiagnosticCode::InvalidChild, node,
                       "indirect call target requires a callee expression",
                       "callee");
              return std::nullopt;
            }
            return HirIndirectCallTarget{*callee};
          } else {
            if (callee) {
              diagnose(HirExpressionDiagnosticCode::UnexpectedChild, node,
                       "resolved call target must not retain a callee value",
                       "callee");
              return std::nullopt;
            }
            return HirCallTarget{value};
          }
        },
        target);
  }

  std::optional<HirExpressionId> emit(const ExpressionNode &source,
                                      SourceSpan sourceSpan, HirTypeId sourceType,
                                      HirExpressionPayload payload,
                                      AccessMode access = AccessMode::Read,
                                      bool bind = true) {
    HirExpression expression{{}, std::move(sourceSpan), sourceType, access,
                             std::move(payload)};
    HirExpression retained = expression;
    const auto id = context_.addExpression(std::move(expression));
    retained.id = id;
    emitted_.insert_or_assign(id.value, std::move(retained));
    if (bind)
      context_.bind(source.id, id);
    return id;
  }

  std::optional<HirExpressionId> cloneWithAccess(const ExpressionNode &source,
                                                 HirExpressionId expression,
                                                 AccessMode access) {
    const auto found = emitted_.find(expression.value);
    if (found == emitted_.end()) {
      diagnose(HirExpressionDiagnosticCode::InvalidPlace, source,
               "access expression cannot rewrite an externally lowered value",
               "operand");
      return std::nullopt;
    }
    auto clone = found->second;
    clone.id = {};
    clone.access = access;
    const auto id = context_.addExpression(clone);
    clone.id = id;
    emitted_.insert_or_assign(id.value, std::move(clone));
    return id;
  }

  std::optional<HirExpressionId> lowerNode(const ExpressionId &id) {
    if (const auto existing = context_.lookup(id))
      return existing;
    const auto found = nodes_.find(id.value);
    if (found == nodes_.end() || found->second == nullptr) {
      if (found == nodes_.end())
        diagnoseMissing(id);
      return std::nullopt;
    }
    const ExpressionNode &node = *found->second;
    const auto state = states_[id.value];
    if (state == 1) {
      diagnose(HirExpressionDiagnosticCode::Cycle, node,
               "expression graph contains a value dependency cycle");
      return std::nullopt;
    }
    if (state == 2)
      return context_.lookup(id);

    states_[id.value] = 1;
    auto result = lowerPayload(node);
    states_[id.value] = 2;
    return result;
  }

  std::optional<HirExpressionId> lowerPayload(const ExpressionNode &node) {
    switch (node.kind) {
    case ExpressionKind::Unknown:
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
      diagnose(HirExpressionDiagnosticCode::Unsupported, node,
               "expression kind is outside value lowering");
      return std::nullopt;
    default:
      break;
    }

    const auto sourceSpan = span(node);
    const auto sourceType = type(node);
    if (!sourceSpan || !sourceType)
      return std::nullopt;

    switch (node.kind) {
    case ExpressionKind::LiteralInt:
    case ExpressionKind::LiteralFloat:
    case ExpressionKind::LiteralBool:
    case ExpressionKind::LiteralChar:
    case ExpressionKind::LiteralString: {
      const auto value = resolve(node, resolvers_.literal, "literal");
      if (!value || !noEdges(node))
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirLiteralExpression{{*sourceSpan, *sourceType, *value}});
    }
    case ExpressionKind::Unit:
      if (!noEdges(node))
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirLiteralExpression{{*sourceSpan, *sourceType,
                                        HirUnitValue{}}});
    case ExpressionKind::Name: {
      const auto resolved = resolve(node, resolvers_.name, "name");
      if (!resolved || !noEdges(node))
        return std::nullopt;
      return std::visit(
          [&](const auto &value) -> std::optional<HirExpressionId> {
            using Name = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Name, HirResolvedLocal>) {
              return emit(node, *sourceSpan, *sourceType,
                          HirLocalExpression{value.local});
            } else {
              return emit(node, *sourceSpan, *sourceType,
                          HirDeclarationExpression{value.declaration,
                                                   value.genericArguments});
            }
          },
          *resolved);
    }
    case ExpressionKind::Prefix: {
      const auto operation = resolve(node, resolvers_.unary, "unary");
      const auto operand = one(node, "operand");
      if (!exactRoles(node, {"operand"}) || !operation || !operand)
        return std::nullopt;
      const auto lowered = lowerNode(*operand);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirUnaryExpression{*operation, *lowered});
    }
    case ExpressionKind::Binary:
    case ExpressionKind::Compare: {
      const auto operation = resolve(node, resolvers_.binary, "binary");
      const auto left = one(node, "left");
      const auto right = one(node, "right");
      if (!exactRoles(node, {"left", "right"}) || !operation || !left ||
          !right)
        return std::nullopt;
      const auto loweredLeft = lowerNode(*left);
      const auto loweredRight = lowerNode(*right);
      if (!loweredLeft || !loweredRight)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirBinaryExpression{*operation, *loweredLeft,
                                      *loweredRight});
    }
    case ExpressionKind::Assignment: {
      const auto operation =
          resolve(node, resolvers_.assignment, "assignment");
      const auto target = one(node, "target");
      const auto value = one(node, "value");
      if (!exactRoles(node, {"target", "value"}) || !operation || !target ||
          !value)
        return std::nullopt;
      const auto loweredTarget = lowerNode(*target);
      const auto loweredValue = lowerNode(*value);
      if (!loweredTarget || !loweredValue)
        return std::nullopt;
      const AccessMode access = *operation == HirAssignmentOperator::Assign
                                    ? AccessMode::Write
                                    : AccessMode::ReadWrite;
      const auto place = cloneWithAccess(node, *loweredTarget, access);
      if (!place)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirAssignmentExpression{*operation, *place, *loweredValue});
    }
    case ExpressionKind::Range: {
      const auto resolved = resolve(node, resolvers_.range, "range");
      const auto left = one(node, "left");
      const auto right = one(node, "right");
      if (!exactRoles(node, {"left", "right"}) || !resolved || !left ||
          !right)
        return std::nullopt;
      const auto arguments = lowerChildren({*left, *right});
      if (!arguments)
        return std::nullopt;
      const auto target = callTarget(node, resolved->target, std::nullopt);
      if (!target)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirCallExpression{*target, resolved->genericArguments,
                                    *arguments});
    }
    case ExpressionKind::Cast: {
      const auto target = resolve(node, resolvers_.castTarget, "cast-target");
      const auto value = one(node, "value");
      if (!exactRoles(node, {"value"}) || !target || !value)
        return std::nullopt;
      const auto lowered = lowerNode(*value);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirCastExpression{*lowered, *target});
    }
    case ExpressionKind::Call:
    case ExpressionKind::MethodCall:
    case ExpressionKind::TypeStaticCall: {
      const auto resolved = resolve(node, resolvers_.call, "call");
      if (!resolved)
        return std::nullopt;
      std::unordered_set<std::string> fixed;
      std::optional<ExpressionId> calleeSource;
      std::optional<ExpressionId> receiverSource;
      if (node.kind == ExpressionKind::Call) {
        fixed.insert("callee");
        calleeSource = one(node, "callee");
      } else if (node.kind == ExpressionKind::MethodCall) {
        fixed.insert("receiver");
        receiverSource = one(node, "receiver");
      }
      const auto arguments = ordered(node, "arg", fixed);
      if (!arguments || (node.kind == ExpressionKind::Call && !calleeSource) ||
          (node.kind == ExpressionKind::MethodCall && !receiverSource))
        return std::nullopt;
      auto loweredArguments = lowerChildren(*arguments);
      if (!loweredArguments)
        return std::nullopt;

      std::optional<HirExpressionId> loweredCallee;
      if (std::holds_alternative<HirIndirectCall>(resolved->target)) {
        if (node.kind != ExpressionKind::Call || !calleeSource) {
          diagnose(HirExpressionDiagnosticCode::InvalidChild, node,
                   "only a call expression can supply an indirect callee",
                   "callee");
          return std::nullopt;
        }
        loweredCallee = lowerNode(*calleeSource);
        if (!loweredCallee)
          return std::nullopt;
      }
      if (node.kind == ExpressionKind::MethodCall && resolved->includeReceiver) {
        const auto receiver = lowerNode(*receiverSource);
        if (!receiver)
          return std::nullopt;
        loweredArguments->insert(loweredArguments->begin(), *receiver);
      }
      const auto target = callTarget(node, resolved->target, loweredCallee);
      if (!target)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirCallExpression{*target, resolved->genericArguments,
                                    *loweredArguments});
    }
    case ExpressionKind::Tuple: {
      const auto elements = ordered(node, "element");
      if (!elements)
        return std::nullopt;
      const auto lowered = lowerChildren(*elements);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirTupleExpression{*lowered});
    }
    case ExpressionKind::StructLiteral:
    case ExpressionKind::VariantLiteral:
    case ExpressionKind::VariantValue: {
      const auto aggregate =
          resolve(node, resolvers_.aggregate, "aggregate");
      if (!aggregate)
        return std::nullopt;
      const auto fields = aggregateFields(node, *aggregate);
      if (!fields)
        return std::nullopt;
      const auto lowered = lowerChildren(*fields);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirCallExpression{HirConstructorCallTarget{
                                        aggregate->declaration,
                                        aggregate->enumVariantIndex},
                                    aggregate->genericArguments, *lowered});
    }
    case ExpressionKind::Field: {
      const auto field = resolve(node, resolvers_.field, "field");
      const auto base = one(node, "base");
      if (!exactRoles(node, {"base"}) || !field || !base)
        return std::nullopt;
      const auto lowered = lowerNode(*base);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirFieldExpression{*lowered, field->name,
                                     field->declarationIndex});
    }
    case ExpressionKind::Index: {
      const auto base = one(node, "base");
      const auto index = one(node, "index");
      if (!exactRoles(node, {"base", "index"}) || !base || !index)
        return std::nullopt;
      const auto loweredBase = lowerNode(*base);
      const auto loweredIndex = lowerNode(*index);
      if (!loweredBase || !loweredIndex)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirIndexExpression{*loweredBase, *loweredIndex});
    }
    case ExpressionKind::Paren: {
      const auto inner = one(node, "inner");
      if (!exactRoles(node, {"inner"}) || !inner)
        return std::nullopt;
      const auto lowered = lowerNode(*inner);
      if (!lowered)
        return std::nullopt;
      context_.bind(node.id, *lowered);
      return lowered;
    }
    case ExpressionKind::Move: {
      const auto operand = one(node, "operand");
      if (!exactRoles(node, {"operand"}) || !operand)
        return std::nullopt;
      const auto lowered = lowerNode(*operand);
      if (!lowered)
        return std::nullopt;
      const auto moved = cloneWithAccess(node, *lowered, AccessMode::Move);
      if (!moved)
        return std::nullopt;
      context_.bind(node.id, *moved);
      return moved;
    }
    case ExpressionKind::Mut: {
      const auto operand = one(node, "operand");
      if (!exactRoles(node, {"operand"}) || !operand)
        return std::nullopt;
      const auto lowered = lowerNode(*operand);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirBorrowExpression{AccessMode::BorrowMutable, *lowered});
    }
    case ExpressionKind::Return: {
      if (edgesFor(node).empty())
        return emit(node, *sourceSpan, *sourceType,
                    HirReturnExpression{std::nullopt});
      const auto value = one(node, "value");
      if (!exactRoles(node, {"value"}) || !value)
        return std::nullopt;
      const auto lowered = lowerNode(*value);
      if (!lowered)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirReturnExpression{*lowered});
    }
    default:
      break;
    }

    diagnose(HirExpressionDiagnosticCode::Unsupported, node,
             "expression kind is outside value lowering");
    return std::nullopt;
  }

  const ExpressionGraph &expressions_;
  LoweringContext &context_;
  const HirExpressionResolvers &resolvers_;
  std::unordered_map<std::string, const ExpressionNode *> nodes_;
  std::unordered_map<std::string, std::vector<IndexedEdge>> edges_;
  std::unordered_map<std::string, std::uint8_t> states_;
  std::unordered_map<std::uint32_t, HirExpression> emitted_;
  std::vector<HirExpressionDiagnostic> diagnostics_;
};

} // namespace

HirExpressionLoweringResult lowerHirExpression(
    const ExpressionGraph &expressions, const StatementGraph &statements,
    const ExpressionId &root, LoweringContext &context,
    const HirExpressionResolvers &resolvers) {
  static_cast<void>(statements);
  return HirExpressionLowerer(expressions, context, resolvers).lower(root);
}

HirExpressionLoweringResult lowerHirStatementExpression(
    const ExpressionGraph &expressions, const StatementGraph &statements,
    const StatementId &statement, std::string_view role, std::size_t index,
    LoweringContext &context, const HirExpressionResolvers &resolvers) {
  std::size_t statementCount = 0;
  const StatementNode *statementNode = nullptr;
  for (const auto &node : statements.nodes) {
    if (node.id == statement) {
      ++statementCount;
      statementNode = &node;
    }
  }

  HirExpressionLoweringResult result;
  if (statementCount != 1) {
    result.diagnostics.push_back(
        {statementCount == 0 ? HirExpressionDiagnosticCode::MissingNode
                             : HirExpressionDiagnosticCode::DuplicateNode,
         ExpressionId{statement.value}, ExpressionKind::Unknown,
         statementNode == nullptr ? AstOrigin{} : statementNode->origin,
         std::string(role),
         statementCount == 0 ? "statement graph does not contain the statement"
                             : "statement graph contains duplicate statement ids"});
    return result;
  }

  const StatementExpressionEdge *selected = nullptr;
  std::size_t matches = 0;
  for (const auto &edge : statements.expressionEdges) {
    if (edge.parent == statement && edge.role == role && edge.index == index) {
      ++matches;
      selected = &edge;
    }
  }
  if (matches != 1) {
    result.diagnostics.push_back(
        {matches == 0 ? HirExpressionDiagnosticCode::MissingChild
                      : HirExpressionDiagnosticCode::UnexpectedChild,
         ExpressionId{statement.value}, ExpressionKind::Unknown,
         statementNode->origin, std::string(role),
         matches == 0
             ? "statement expression edge is missing"
             : "statement expression role and index occur more than once"});
    return result;
  }
  return lowerHirExpression(expressions, statements, selected->child, context,
                            resolvers);
}

} // namespace zeno::stage0::semantic
