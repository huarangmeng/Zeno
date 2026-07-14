#include "type_check.h"

#include <algorithm>
#include <functional>
#include <set>
#include <sstream>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace zeno::stage0::semantic {

struct TypeCheckAccess {
  static std::vector<TypeCheckSymbol> &symbols(TypeCheckSymbolTable &table) {
    return table.symbols_;
  }
};

const std::vector<TypeCheckSymbol> &TypeCheckSymbolTable::symbols() const {
  return symbols_;
}

const TypeCheckSymbol *TypeCheckSymbolTable::resolve(std::string_view name) const {
  const TypeCheckSymbol *result = nullptr;
  for (const auto &symbol : symbols_) {
    if (symbol.name != name)
      continue;
    if (result != nullptr)
      return nullptr;
    result = &symbol;
  }
  return result;
}

const TypeCheckSymbol *
TypeCheckSymbolTable::find(HirDeclarationId declaration) const {
  const auto found = std::find_if(symbols_.begin(), symbols_.end(),
                                  [&](const TypeCheckSymbol &symbol) {
                                    return symbol.declaration == declaration;
                                  });
  return found == symbols_.end() ? nullptr : &*found;
}

const TypeCheckSymbol *TypeCheckSymbolTable::find(HirFunctionId function) const {
  const auto found = std::find_if(symbols_.begin(), symbols_.end(),
                                  [&](const TypeCheckSymbol &symbol) {
                                    return symbol.function == function;
                                  });
  return found == symbols_.end() ? nullptr : &*found;
}

const TypeCheckSymbol *
TypeCheckSymbolTable::findLocal(std::uint32_t local) const {
  const auto found = std::find_if(symbols_.begin(), symbols_.end(),
                                  [&](const TypeCheckSymbol &symbol) {
                                    return symbol.local == local;
                                  });
  return found == symbols_.end() ? nullptr : &*found;
}

namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

class ModuleIndex {
public:
  explicit ModuleIndex(const HirModule &module) {
    index(module.types, types_);
    index(module.patterns, patterns_);
    index(module.expressions, expressions_);
    index(module.bodies, bodies_);
    index(module.functions, functions_);
    index(module.declarations, declarations_);
  }

  [[nodiscard]] const HirType *find(HirTypeId id) const {
    return findIn(types_, id);
  }
  [[nodiscard]] const HirPattern *find(HirPatternId id) const {
    return findIn(patterns_, id);
  }
  [[nodiscard]] const HirExpression *find(HirExpressionId id) const {
    return findIn(expressions_, id);
  }
  [[nodiscard]] const HirBody *find(HirBodyId id) const {
    return findIn(bodies_, id);
  }
  [[nodiscard]] const HirFunction *find(HirFunctionId id) const {
    return findIn(functions_, id);
  }
  [[nodiscard]] const HirDeclaration *find(HirDeclarationId id) const {
    return findIn(declarations_, id);
  }

private:
  template <typename Node, typename Map>
  static void index(const std::vector<Node> &nodes, Map &result) {
    for (const auto &node : nodes)
      if (node.id.valid())
        result.emplace(node.id.value, &node);
  }

  template <typename Map, typename Id>
  static typename Map::mapped_type findIn(const Map &map, Id id) {
    if (!id.valid())
      return nullptr;
    const auto found = map.find(id.value);
    return found == map.end() ? nullptr : found->second;
  }

  std::unordered_map<std::uint32_t, const HirType *> types_;
  std::unordered_map<std::uint32_t, const HirPattern *> patterns_;
  std::unordered_map<std::uint32_t, const HirExpression *> expressions_;
  std::unordered_map<std::uint32_t, const HirBody *> bodies_;
  std::unordered_map<std::uint32_t, const HirFunction *> functions_;
  std::unordered_map<std::uint32_t, const HirDeclaration *> declarations_;
};

bool sameConstValue(const HirConstValue &left, const HirConstValue &right) {
  return left == right;
}

class Unifier {
public:
  Unifier(const HirModule &module, std::map<std::uint32_t, HirTypeId> initial)
      : index_(module), substitutions_(std::move(initial)) {}

  bool unify(HirTypeId left, HirTypeId right) {
    reason_.clear();
    const auto saved = substitutions_;
    std::set<std::pair<std::uint32_t, std::uint32_t>> visiting;
    if (unify(left, right, visiting))
      return true;
    substitutions_ = saved;
    return false;
  }

  [[nodiscard]] HirTypeId resolve(HirTypeId type) const {
    std::unordered_set<std::uint32_t> seen;
    while (const auto *node = index_.find(type)) {
      const auto *inferred = std::get_if<HirInferredType>(&node->payload);
      if (inferred == nullptr || !seen.insert(inferred->variable).second)
        break;
      const auto found = substitutions_.find(inferred->variable);
      if (found == substitutions_.end())
        break;
      type = found->second;
    }
    return type;
  }

  [[nodiscard]] const std::map<std::uint32_t, HirTypeId> &substitutions() const {
    return substitutions_;
  }
  [[nodiscard]] const std::string &reason() const { return reason_; }

private:
  bool occurs(std::uint32_t variable, HirTypeId type,
              std::unordered_set<std::uint32_t> &seen) const {
    type = resolve(type);
    if (!type.valid() || !seen.insert(type.value).second)
      return false;
    const auto *node = index_.find(type);
    if (node == nullptr)
      return false;
    if (const auto *inferred = std::get_if<HirInferredType>(&node->payload))
      return inferred->variable == variable;
    return std::visit(
        Overloaded{
            [&](const HirPrimitiveType &) { return false; },
            [&](const HirNamedType &value) {
              for (const auto &argument : value.arguments) {
                if (const auto *typeArgument =
                        std::get_if<HirTypeGenericArgument>(&argument);
                    typeArgument != nullptr &&
                    occurs(variable, typeArgument->type, seen))
                  return true;
                if (const auto *constant =
                        std::get_if<HirConstGenericArgument>(&argument);
                    constant != nullptr && occurs(variable, constant->type, seen))
                  return true;
              }
              return false;
            },
            [&](const HirTupleType &value) {
              return std::any_of(value.elements.begin(), value.elements.end(),
                                 [&](HirTypeId element) {
                                   return occurs(variable, element, seen);
                                 });
            },
            [&](const HirArrayType &value) {
              return occurs(variable, value.element, seen);
            },
            [&](const HirSliceType &value) {
              return occurs(variable, value.element, seen);
            },
            [&](const HirReferenceType &value) {
              return occurs(variable, value.referent, seen);
            },
            [&](const HirFunctionType &value) {
              for (const auto parameter : value.parameters)
                if (occurs(variable, parameter, seen))
                  return true;
              return occurs(variable, value.result, seen);
            },
            [&](const HirInferredType &value) {
              return value.variable == variable;
            }},
        node->payload);
  }

  bool bind(std::uint32_t variable, HirTypeId type) {
    type = resolve(type);
    if (const auto *node = index_.find(type)) {
      if (const auto *other = std::get_if<HirInferredType>(&node->payload);
          other != nullptr && other->variable == variable)
        return true;
    }
    std::unordered_set<std::uint32_t> seen;
    if (occurs(variable, type, seen)) {
      reason_ = "inferred type would be recursive";
      return false;
    }
    substitutions_[variable] = type;
    return true;
  }

  bool unifyArguments(const std::vector<HirGenericArgument> &left,
                      const std::vector<HirGenericArgument> &right,
                      std::set<std::pair<std::uint32_t, std::uint32_t>> &visiting) {
    if (left.size() != right.size()) {
      reason_ = "generic argument counts differ";
      return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
      if (left[index].index() != right[index].index()) {
        reason_ = "generic argument kinds differ";
        return false;
      }
      const bool compatible = std::visit(
          Overloaded{
              [&](const HirTypeGenericArgument &l,
                  const HirTypeGenericArgument &r) {
                return unify(l.type, r.type, visiting);
              },
              [&](const HirConstGenericArgument &l,
                  const HirConstGenericArgument &r) {
                return sameConstValue(l.value, r.value) &&
                       unify(l.type, r.type, visiting);
              },
              [&](const HirLifetimeGenericArgument &l,
                  const HirLifetimeGenericArgument &r) { return l == r; },
              [&](const auto &, const auto &) { return false; }},
          left[index], right[index]);
      if (!compatible) {
        if (reason_.empty())
          reason_ = "generic arguments differ";
        return false;
      }
    }
    return true;
  }

  bool unify(HirTypeId left, HirTypeId right,
             std::set<std::pair<std::uint32_t, std::uint32_t>> &visiting) {
    left = resolve(left);
    right = resolve(right);
    if (left == right)
      return true;
    const auto *leftNode = index_.find(left);
    const auto *rightNode = index_.find(right);
    if (leftNode == nullptr || rightNode == nullptr) {
      reason_ = "type id is dangling";
      return false;
    }
    if (const auto *inferred =
            std::get_if<HirInferredType>(&leftNode->payload))
      return bind(inferred->variable, right);
    if (const auto *inferred =
            std::get_if<HirInferredType>(&rightNode->payload))
      return bind(inferred->variable, left);

    const auto *leftPrimitive =
        std::get_if<HirPrimitiveType>(&leftNode->payload);
    const auto *rightPrimitive =
        std::get_if<HirPrimitiveType>(&rightNode->payload);
    if ((leftPrimitive != nullptr &&
         leftPrimitive->kind == HirPrimitiveKind::Never) ||
        (rightPrimitive != nullptr &&
         rightPrimitive->kind == HirPrimitiveKind::Never))
      return true;

    const auto pair = std::minmax(left.value, right.value);
    if (!visiting.emplace(pair.first, pair.second).second)
      return true;
    const bool result = std::visit(
        Overloaded{
            [&](const HirPrimitiveType &l, const HirPrimitiveType &r) {
              return l.kind == r.kind;
            },
            [&](const HirNamedType &l, const HirNamedType &r) {
              return l.declaration == r.declaration &&
                     unifyArguments(l.arguments, r.arguments, visiting);
            },
            [&](const HirTupleType &l, const HirTupleType &r) {
              if (l.elements.size() != r.elements.size())
                return false;
              for (std::size_t i = 0; i < l.elements.size(); ++i)
                if (!unify(l.elements[i], r.elements[i], visiting))
                  return false;
              return true;
            },
            [&](const HirArrayType &l, const HirArrayType &r) {
              return l.length == r.length &&
                     unify(l.element, r.element, visiting);
            },
            [&](const HirSliceType &l, const HirSliceType &r) {
              return unify(l.element, r.element, visiting);
            },
            [&](const HirReferenceType &l, const HirReferenceType &r) {
              return l.access == r.access &&
                     unify(l.referent, r.referent, visiting);
            },
            [&](const HirFunctionType &l, const HirFunctionType &r) {
              if (l.parameters.size() != r.parameters.size() ||
                  l.variadic != r.variadic)
                return false;
              for (std::size_t i = 0; i < l.parameters.size(); ++i)
                if (!unify(l.parameters[i], r.parameters[i], visiting))
                  return false;
              return unify(l.result, r.result, visiting);
            },
            [&](const auto &, const auto &) { return false; }},
        leftNode->payload, rightNode->payload);
    visiting.erase({pair.first, pair.second});
    if (!result && reason_.empty())
      reason_ = "type structures differ";
    return result;
  }

  ModuleIndex index_;
  std::map<std::uint32_t, HirTypeId> substitutions_;
  std::string reason_;
};

bool isInteger(HirPrimitiveKind kind) {
  switch (kind) {
  case HirPrimitiveKind::I8:
  case HirPrimitiveKind::I16:
  case HirPrimitiveKind::I32:
  case HirPrimitiveKind::I64:
  case HirPrimitiveKind::I128:
  case HirPrimitiveKind::U8:
  case HirPrimitiveKind::U16:
  case HirPrimitiveKind::U32:
  case HirPrimitiveKind::U64:
  case HirPrimitiveKind::U128:
    return true;
  default:
    return false;
  }
}

bool isNumeric(HirPrimitiveKind kind) {
  return isInteger(kind) || kind == HirPrimitiveKind::F32 ||
         kind == HirPrimitiveKind::F64;
}

bool supportsTypedExpression(ExpressionKind kind) {
  switch (kind) {
  case ExpressionKind::Assignment:
  case ExpressionKind::Binary:
  case ExpressionKind::Compare:
  case ExpressionKind::Name:
  case ExpressionKind::LiteralInt:
  case ExpressionKind::LiteralFloat:
  case ExpressionKind::LiteralBool:
  case ExpressionKind::LiteralChar:
  case ExpressionKind::LiteralString:
  case ExpressionKind::Call:
  case ExpressionKind::MethodCall:
  case ExpressionKind::TypeStaticCall:
  case ExpressionKind::VariantValue:
  case ExpressionKind::VariantLiteral:
  case ExpressionKind::Field:
  case ExpressionKind::Index:
  case ExpressionKind::Tuple:
  case ExpressionKind::Unit:
  case ExpressionKind::Paren:
  case ExpressionKind::Block:
  case ExpressionKind::Return:
  case ExpressionKind::Range:
  case ExpressionKind::Cast:
  case ExpressionKind::Prefix:
  case ExpressionKind::Move:
  case ExpressionKind::Mut:
  case ExpressionKind::If:
  case ExpressionKind::Match:
  case ExpressionKind::StructLiteral:
    return true;
  case ExpressionKind::Unknown:
  case ExpressionKind::Closure:
  case ExpressionKind::AsyncBlock:
  case ExpressionKind::TrustBlock:
  case ExpressionKind::Await:
  case ExpressionKind::Try:
  case ExpressionKind::While:
  case ExpressionKind::For:
    return false;
  }
  return false;
}

bool typedExpressionMatches(ExpressionKind kind,
                            const HirExpressionPayload &payload) {
  switch (kind) {
  case ExpressionKind::Assignment:
    return std::holds_alternative<HirAssignmentExpression>(payload);
  case ExpressionKind::Binary:
  case ExpressionKind::Compare:
    return std::holds_alternative<HirBinaryExpression>(payload);
  case ExpressionKind::Name:
    return std::holds_alternative<HirLocalExpression>(payload) ||
           std::holds_alternative<HirDeclarationExpression>(payload);
  case ExpressionKind::LiteralInt:
  case ExpressionKind::LiteralFloat:
  case ExpressionKind::LiteralBool:
  case ExpressionKind::LiteralChar:
  case ExpressionKind::LiteralString:
    return std::holds_alternative<HirLiteralExpression>(payload);
  case ExpressionKind::Call:
  case ExpressionKind::MethodCall:
  case ExpressionKind::TypeStaticCall:
  case ExpressionKind::VariantValue:
  case ExpressionKind::VariantLiteral:
  case ExpressionKind::Range:
  case ExpressionKind::StructLiteral:
    return std::holds_alternative<HirCallExpression>(payload);
  case ExpressionKind::Field:
    return std::holds_alternative<HirFieldExpression>(payload);
  case ExpressionKind::Index:
    return std::holds_alternative<HirIndexExpression>(payload);
  case ExpressionKind::Tuple:
    return std::holds_alternative<HirTupleExpression>(payload);
  case ExpressionKind::Unit:
    return std::holds_alternative<HirLiteralExpression>(payload);
  case ExpressionKind::Paren:
  case ExpressionKind::Move:
    return true;
  case ExpressionKind::Block:
    return std::holds_alternative<HirBlockExpression>(payload);
  case ExpressionKind::Return:
    return std::holds_alternative<HirReturnExpression>(payload);
  case ExpressionKind::Cast:
    return std::holds_alternative<HirCastExpression>(payload);
  case ExpressionKind::Prefix:
    return std::holds_alternative<HirUnaryExpression>(payload);
  case ExpressionKind::Mut:
    return std::holds_alternative<HirBorrowExpression>(payload);
  case ExpressionKind::If:
    return std::holds_alternative<HirIfExpression>(payload);
  case ExpressionKind::Match:
    return std::holds_alternative<HirMatchExpression>(payload);
  case ExpressionKind::Unknown:
  case ExpressionKind::Closure:
  case ExpressionKind::AsyncBlock:
  case ExpressionKind::TrustBlock:
  case ExpressionKind::Await:
  case ExpressionKind::Try:
  case ExpressionKind::While:
  case ExpressionKind::For:
    return false;
  }
  return false;
}

bool typedTypeMatches(TypeKind kind, const HirTypePayload &payload) {
  switch (kind) {
  case TypeKind::Unknown:
    return false;
  case TypeKind::Path:
    return std::holds_alternative<HirPrimitiveType>(payload) ||
           std::holds_alternative<HirNamedType>(payload);
  case TypeKind::Generic:
    return std::holds_alternative<HirInferredType>(payload);
  case TypeKind::Tuple:
    return std::holds_alternative<HirTupleType>(payload);
  case TypeKind::Array:
    return std::holds_alternative<HirArrayType>(payload);
  case TypeKind::Reference:
    return std::holds_alternative<HirReferenceType>(payload);
  case TypeKind::Self:
    return std::holds_alternative<HirNamedType>(payload);
  case TypeKind::Unit:
    return std::holds_alternative<HirPrimitiveType>(payload) &&
           std::get<HirPrimitiveType>(payload).kind == HirPrimitiveKind::Unit;
  }
  return false;
}

class Checker {
public:
  Checker(const DeclarationGraph *declarations, const TypeGraph *types,
          const ExpressionGraph *expressions, const StatementGraph *statements,
          const HirModule &module, const TypeCheckBindings &bindings,
          TypeCheckOptions options)
      : declarations_(declarations), types_(types), expressions_(expressions),
        statements_(statements), module_(module), bindings_(bindings),
        options_(options), index_(module), unifier_(module, {}) {}

  TypeCheckResult run() {
    validateTypedGraphs();
    buildSymbols();
    validateHirTypes();
    validateDeclarations();
    validatePatterns();
    validateFunctions();
    validateDetachedBodiesAndExpressions();
    result_.inferredTypes = unifier_.substitutions();
    return std::move(result_);
  }

private:
  struct Context {
    std::unordered_map<std::uint32_t, HirTypeId> locals;
    std::optional<HirTypeId> returnType;
  };

  void diagnose(TypeCheckDiagnosticCode code, const SourceSpan &span,
                std::string message,
                std::optional<HirDeclarationId> declaration = std::nullopt,
                std::optional<HirTypeId> type = std::nullopt,
                std::optional<HirExpressionId> expression = std::nullopt) {
    result_.diagnostics.push_back(
        {code, TypeCheckDiagnosticSeverity::Error, span, std::nullopt,
         std::nullopt, std::nullopt, std::nullopt, declaration, type,
         expression, std::move(message)});
  }

  void diagnoseTyped(TypeCheckDiagnosticCode code, const AstOrigin &origin,
                     std::string message,
                     std::optional<DeclarationId> declaration = std::nullopt,
                     std::optional<TypeId> type = std::nullopt,
                     std::optional<ExpressionId> expression = std::nullopt,
                     std::optional<StatementId> statement = std::nullopt) {
    SourceSpan span{origin.file,
                    {0, static_cast<std::uint32_t>(std::max(origin.line, 1)),
                     static_cast<std::uint32_t>(std::max(origin.column, 1))},
                    {0, static_cast<std::uint32_t>(std::max(origin.line, 1)),
                     static_cast<std::uint32_t>(std::max(origin.column, 1))}};
    result_.diagnostics.push_back(
        {code, TypeCheckDiagnosticSeverity::Error, std::move(span),
         std::move(declaration), std::move(type), std::move(expression),
         std::move(statement), std::nullopt, std::nullopt, std::nullopt,
         std::move(message)});
  }

  bool expect(HirTypeId actual, HirTypeId expected, const SourceSpan &span,
              std::string_view message,
              std::optional<HirExpressionId> expression = std::nullopt) {
    if (unifier_.unify(actual, expected))
      return true;
    std::string detail(message);
    if (!unifier_.reason().empty())
      detail += ": " + unifier_.reason();
    diagnose(TypeCheckDiagnosticCode::TypeMismatch, span, std::move(detail),
             std::nullopt, actual, expression);
    return false;
  }

  const HirPrimitiveType *primitive(HirTypeId type) const {
    const auto *node = index_.find(unifier_.resolve(type));
    return node == nullptr ? nullptr
                           : std::get_if<HirPrimitiveType>(&node->payload);
  }

  std::optional<HirTypeId> primitiveType(HirPrimitiveKind kind) const {
    for (const auto &type : module_.types) {
      const auto *value = std::get_if<HirPrimitiveType>(&type.payload);
      if (value != nullptr && value->kind == kind)
        return type.id;
    }
    return std::nullopt;
  }

  void validateTypedGraphs() {
    if (declarations_ != nullptr)
      validateDeclarationGraph();
    if (types_ != nullptr)
      validateTypeGraph();
    if (expressions_ != nullptr)
      validateExpressionGraph();
    if (statements_ != nullptr)
      validateStatementGraph();
  }

  template <typename Node>
  std::unordered_set<std::string> typedIds(const std::vector<Node> &nodes,
                                           std::string_view label) {
    std::unordered_set<std::string> result;
    for (const auto &node : nodes) {
      if (node.id.value.empty() || !result.insert(node.id.value).second)
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, node.origin,
                      std::string(label) + " id is empty or duplicated");
    }
    return result;
  }

  void validateDeclarationGraph() {
    const auto ids = typedIds(declarations_->nodes, "declaration");
    std::unordered_set<std::string> typeIds;
    if (types_ != nullptr)
      for (const auto &type : types_->nodes)
        typeIds.insert(type.id.value);
    for (const auto &edge : declarations_->edges)
      if (!ids.contains(edge.parent.value) || !ids.contains(edge.child.value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "declaration edge is dangling");
    for (const auto &edge : declarations_->typeEdges)
      if (!ids.contains(edge.parent.value) ||
          !typeIds.contains(edge.child.value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "declaration type edge is dangling");
    for (const auto &node : declarations_->nodes) {
      if (node.declaredType && !typeIds.contains(node.declaredType->value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, node.origin,
                      "declaration's structured type id is dangling", node.id,
                      *node.declaredType);
      const auto found = bindings_.declarations.find(node.id.value);
      if (found == bindings_.declarations.end()) {
        if (options_.requireCompleteBindings)
          diagnoseTyped(TypeCheckDiagnosticCode::DanglingReference, node.origin,
                        "declaration has no explicit HIR binding", node.id);
      } else if (index_.find(found->second) == nullptr) {
        diagnoseTyped(TypeCheckDiagnosticCode::DanglingReference, node.origin,
                      "declaration binding points to missing HIR declaration",
                      node.id);
      }
    }
  }

  void validateTypeGraph() {
    const auto ids = typedIds(types_->nodes, "type");
    for (const auto &edge : types_->edges)
      if (!ids.contains(edge.parent.value) || !ids.contains(edge.child.value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "type edge is dangling");
    for (const auto &node : types_->nodes) {
      if (node.kind == TypeKind::Unknown &&
          options_.diagnoseUnsupportedTypedKinds)
        diagnoseTyped(TypeCheckDiagnosticCode::UnsupportedTypeKind, node.origin,
                      "unknown typed TypeKind is unsupported", std::nullopt,
                      node.id);
      const auto found = bindings_.types.find(node.id.value);
      if (found == bindings_.types.end()) {
        if (options_.requireCompleteBindings)
          diagnoseTyped(TypeCheckDiagnosticCode::DanglingReference, node.origin,
                        "type has no explicit HIR binding", std::nullopt,
                        node.id);
        continue;
      }
      const auto *hir = index_.find(found->second);
      if (hir == nullptr) {
        diagnoseTyped(TypeCheckDiagnosticCode::DanglingReference, node.origin,
                      "type binding points to missing HIR type", std::nullopt,
                      node.id);
      } else if (!typedTypeMatches(node.kind, hir->payload)) {
        diagnoseTyped(node.kind == TypeKind::Unknown
                          ? TypeCheckDiagnosticCode::UnsupportedTypeKind
                          : TypeCheckDiagnosticCode::TypeMismatch,
                      node.origin,
                      "typed TypeKind does not match bound HIR type payload",
                      std::nullopt, node.id);
      }
    }
  }

  void validateExpressionGraph() {
    const auto ids = typedIds(expressions_->nodes, "expression");
    std::unordered_set<std::string> bodyIds;
    for (const auto &body : expressions_->bodyNodes) {
      if (body.id.value.empty() || !bodyIds.insert(body.id.value).second)
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, body.origin,
                      "expression body id is empty or duplicated");
      if (!ids.contains(body.parent.value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, body.origin,
                      "expression body parent is dangling");
    }
    for (const auto &edge : expressions_->edges) {
      if (!ids.contains(edge.parent.value)) {
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "expression edge parent is dangling");
        continue;
      }
      const bool childExists = std::visit(
          Overloaded{[&](const ExpressionId &id) {
                       return ids.contains(id.value);
                     },
                     [&](const ExpressionBodyId &id) {
                       return bodyIds.contains(id.value);
                     }},
          edge.child);
      if (!childExists)
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "expression edge child is dangling");
    }
    for (const auto &node : expressions_->nodes) {
      if (!supportsTypedExpression(node.kind) &&
          options_.diagnoseUnsupportedTypedKinds)
        diagnoseTyped(TypeCheckDiagnosticCode::UnsupportedExpressionKind,
                      node.origin,
                      "typed ExpressionKind is not represented by semantic HIR",
                      std::nullopt, std::nullopt, node.id);
      const auto found = bindings_.expressions.find(node.id.value);
      if (found == bindings_.expressions.end()) {
        if (options_.requireCompleteBindings)
          diagnoseTyped(TypeCheckDiagnosticCode::DanglingReference, node.origin,
                        "expression has no explicit HIR binding", std::nullopt,
                        std::nullopt, node.id);
        continue;
      }
      const auto *hir = index_.find(found->second);
      if (hir == nullptr) {
        diagnoseTyped(TypeCheckDiagnosticCode::DanglingReference, node.origin,
                      "expression binding points to missing HIR expression",
                      std::nullopt, std::nullopt, node.id);
      } else if (supportsTypedExpression(node.kind) &&
                 !typedExpressionMatches(node.kind, hir->payload)) {
        diagnoseTyped(TypeCheckDiagnosticCode::TypeMismatch, node.origin,
                      "typed ExpressionKind does not match bound HIR payload",
                      std::nullopt, std::nullopt, node.id);
      }
    }
  }

  void validateStatementGraph() {
    const auto ids = typedIds(statements_->nodes, "statement");
    std::unordered_set<std::string> bodyIds;
    for (const auto &body : statements_->bodyNodes)
      if (body.id.value.empty() || !bodyIds.insert(body.id.value).second)
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, body.origin,
                      "statement body id is empty or duplicated");
    for (const auto &edge : statements_->edges)
      if (!bodyIds.contains(edge.parent.value) ||
          !ids.contains(edge.child.value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "statement edge is dangling");
    for (const auto &edge : statements_->expressionEdges)
      if (!ids.contains(edge.parent.value) || expressions_ == nullptr ||
          std::none_of(expressions_->nodes.begin(), expressions_->nodes.end(),
                       [&](const ExpressionNode &node) {
                         return node.id == edge.child;
                       }))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "statement expression edge is dangling");
    for (const auto &edge : statements_->bodyEdges)
      if (!ids.contains(edge.parent.value) ||
          !bodyIds.contains(edge.child.value))
        diagnoseTyped(TypeCheckDiagnosticCode::InvalidGraph, edge.origin,
                      "statement body edge is dangling");
  }

  void buildSymbols() {
    auto &symbols = TypeCheckAccess::symbols(result_.symbols);
    std::unordered_map<std::string, std::size_t> names;
    for (const auto &declaration : module_.declarations) {
      TypeCheckSymbol symbol{declaration.name,
                             TypeCheckSymbolKind::Declaration,
                             declaration.id,
                             std::nullopt,
                             std::nullopt,
                             std::nullopt};
      std::visit(
          Overloaded{
              [&](const HirFunctionDeclaration &value) {
                symbol.kind = TypeCheckSymbolKind::Function;
                symbol.function = value.function;
              },
              [&](const HirConstDeclaration &value) { symbol.type = value.type; },
              [&](const HirTypeAliasDeclaration &value) {
                symbol.type = value.target;
              },
              [&](const auto &) {}},
          declaration.payload);
      ++names[symbol.name];
      symbols.push_back(std::move(symbol));
    }
    for (const auto &function : module_.functions) {
      for (const auto &parameter : function.parameters)
        symbols.push_back({function.name + "::local#" +
                               std::to_string(parameter.local),
                           TypeCheckSymbolKind::Local, std::nullopt,
                           function.id, parameter.local, parameter.type});
    }
    for (const auto &[name, count] : names)
      if (count > 1)
        diagnose(TypeCheckDiagnosticCode::DuplicateSymbol, module_.span,
                 "duplicate HIR symbol: " + name);
  }

  void validateHirTypes() {
    std::unordered_set<std::uint32_t> ids;
    for (const auto &type : module_.types) {
      if (!type.id.valid() || !ids.insert(type.id.value).second) {
        diagnose(TypeCheckDiagnosticCode::DanglingReference, type.span,
                 "HIR type id is invalid or duplicated", std::nullopt,
                 type.id);
        continue;
      }
      std::visit(
          Overloaded{
              [&](const HirPrimitiveType &) {},
              [&](const HirNamedType &value) {
                validateNamedType(type, value);
              },
              [&](const HirTupleType &value) {
                for (const auto element : value.elements)
                  requireType(element, type.span, "tuple element type is dangling");
              },
              [&](const HirArrayType &value) {
                requireType(value.element, type.span,
                            "array element type is dangling");
              },
              [&](const HirSliceType &value) {
                requireType(value.element, type.span,
                            "slice element type is dangling");
              },
              [&](const HirReferenceType &value) {
                requireType(value.referent, type.span,
                            "reference referent type is dangling");
                if (value.access != AccessMode::BorrowShared &&
                    value.access != AccessMode::BorrowMutable)
                  diagnose(TypeCheckDiagnosticCode::InvalidOperand, type.span,
                           "reference type requires a borrow access mode",
                           std::nullopt, type.id);
              },
              [&](const HirFunctionType &value) {
                for (const auto parameter : value.parameters)
                  requireType(parameter, type.span,
                              "function parameter type is dangling");
                requireType(value.result, type.span,
                            "function result type is dangling");
              },
              [&](const HirInferredType &) {}},
          type.payload);
    }
  }

  void requireType(HirTypeId type, const SourceSpan &span,
                   std::string message) {
    if (index_.find(type) == nullptr)
      diagnose(TypeCheckDiagnosticCode::DanglingReference, span,
               std::move(message), std::nullopt, type);
  }

  const std::vector<HirGenericParameter> *
  genericParameters(const HirDeclaration &declaration) const {
    return std::visit(
        Overloaded{
            [](const HirStructDeclaration &value)
                -> const std::vector<HirGenericParameter> * {
              return &value.genericParameters;
            },
            [](const HirEnumDeclaration &value)
                -> const std::vector<HirGenericParameter> * {
              return &value.genericParameters;
            },
            [](const HirTypeAliasDeclaration &value)
                -> const std::vector<HirGenericParameter> * {
              return &value.genericParameters;
            },
            [](const auto &)
                -> const std::vector<HirGenericParameter> * { return nullptr; }},
        declaration.payload);
  }

  bool validateGenericArguments(
      const std::vector<HirGenericParameter> &parameters,
      const std::vector<HirGenericArgument> &arguments, const SourceSpan &span,
      std::string_view owner) {
    if (parameters.size() != arguments.size()) {
      diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument, span,
               std::string(owner) + " generic argument count does not match");
      return false;
    }
    bool accepted = true;
    for (std::size_t index = 0; index < parameters.size(); ++index) {
      const bool matches =
          (parameters[index].kind == HirGenericParameterKind::Type &&
           std::holds_alternative<HirTypeGenericArgument>(arguments[index])) ||
          (parameters[index].kind == HirGenericParameterKind::Const &&
           std::holds_alternative<HirConstGenericArgument>(arguments[index])) ||
          (parameters[index].kind == HirGenericParameterKind::Lifetime &&
           std::holds_alternative<HirLifetimeGenericArgument>(arguments[index]));
      if (!matches) {
        diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument, span,
                 std::string(owner) + " generic argument kind does not match");
        accepted = false;
      }
      std::visit(
          Overloaded{
              [&](const HirTypeGenericArgument &value) {
                requireType(value.type, span, "generic type argument is dangling");
              },
              [&](const HirConstGenericArgument &value) {
                requireType(value.type, span,
                            "const generic argument type is dangling");
                validateConstant(value.type, value.value, span);
              },
              [&](const HirLifetimeGenericArgument &) {}},
          arguments[index]);
    }
    return accepted;
  }

  void validateNamedType(const HirType &type, const HirNamedType &named) {
    const auto *declaration = index_.find(named.declaration);
    if (declaration == nullptr) {
      diagnose(TypeCheckDiagnosticCode::DanglingReference, type.span,
               "named type declaration is dangling", named.declaration,
               type.id);
      return;
    }
    const auto *parameters = genericParameters(*declaration);
    if (parameters == nullptr) {
      diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument, type.span,
               "named type does not refer to a struct, enum, or type alias",
               named.declaration, type.id);
      return;
    }
    validateGenericArguments(*parameters, named.arguments, type.span,
                             declaration->name);
  }

  void validateConstant(HirTypeId type, const HirConstValue &value,
                        const SourceSpan &span) {
    const auto *kind = primitive(type);
    if (kind == nullptr) {
      diagnose(TypeCheckDiagnosticCode::InvalidLiteral, span,
               "constant requires a primitive semantic type", std::nullopt,
               type);
      return;
    }
    const bool matches = std::visit(
        Overloaded{
            [&](const HirUnitValue &) {
              return kind->kind == HirPrimitiveKind::Unit;
            },
            [&](const HirNullValue &) { return false; },
            [&](bool) { return kind->kind == HirPrimitiveKind::Bool; },
            [&](std::int64_t) {
              return kind->kind == HirPrimitiveKind::I8 ||
                     kind->kind == HirPrimitiveKind::I16 ||
                     kind->kind == HirPrimitiveKind::I32 ||
                     kind->kind == HirPrimitiveKind::I64 ||
                     kind->kind == HirPrimitiveKind::I128;
            },
            [&](std::uint64_t) {
              return kind->kind == HirPrimitiveKind::U8 ||
                     kind->kind == HirPrimitiveKind::U16 ||
                     kind->kind == HirPrimitiveKind::U32 ||
                     kind->kind == HirPrimitiveKind::U64 ||
                     kind->kind == HirPrimitiveKind::U128;
            },
            [&](double) {
              return kind->kind == HirPrimitiveKind::F32 ||
                     kind->kind == HirPrimitiveKind::F64;
            },
            [&](char32_t) { return kind->kind == HirPrimitiveKind::Char; },
            [&](const std::string &) {
              return kind->kind == HirPrimitiveKind::String;
            }},
        value);
    if (!matches)
      diagnose(TypeCheckDiagnosticCode::InvalidLiteral, span,
               "constant value does not match its primitive type",
               std::nullopt, type);
  }

  void validateGenericParameters(
      const std::vector<HirGenericParameter> &parameters,
      const SourceSpan &span) {
    std::unordered_set<std::string> names;
    for (const auto &parameter : parameters) {
      if (parameter.name.empty() || !names.insert(parameter.name).second)
        diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument,
                 parameter.span,
                 "generic parameter name is empty or duplicated");
      if (parameter.kind == HirGenericParameterKind::Const) {
        if (!parameter.type)
          diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument,
                   parameter.span, "const generic parameter requires a type");
        else
          requireType(*parameter.type, parameter.span,
                      "const generic parameter type is dangling");
      } else if (parameter.type) {
        requireType(*parameter.type, parameter.span,
                    "generic parameter bound type is dangling");
      }
    }
    static_cast<void>(span);
  }

  void validateFields(const std::vector<HirFieldDeclaration> &fields,
                      const SourceSpan &span, std::string_view owner) {
    std::unordered_set<std::string> names;
    std::unordered_set<std::uint32_t> indexes;
    for (const auto &field : fields) {
      if (field.name.empty() || !names.insert(field.name).second ||
          !indexes.insert(field.index).second)
        diagnose(TypeCheckDiagnosticCode::InvalidMember, field.span,
                 std::string(owner) +
                     " field name/index is empty or duplicated");
      requireType(field.type, field.span, "field type is dangling");
    }
    static_cast<void>(span);
  }

  void validateDeclarations() {
    for (const auto &declaration : module_.declarations) {
      std::visit(
          Overloaded{
              [&](const HirFunctionDeclaration &value) {
                const auto *function = index_.find(value.function);
                if (function == nullptr)
                  diagnose(TypeCheckDiagnosticCode::DanglingReference,
                           declaration.span,
                           "function declaration target is dangling",
                           declaration.id);
              },
              [&](const HirStructDeclaration &value) {
                validateGenericParameters(value.genericParameters,
                                          declaration.span);
                validateFields(value.fields, declaration.span,
                               declaration.name);
              },
              [&](const HirEnumDeclaration &value) {
                validateGenericParameters(value.genericParameters,
                                          declaration.span);
                std::unordered_set<std::string> variants;
                for (const auto &variant : value.variants) {
                  if (variant.name.empty() ||
                      !variants.insert(variant.name).second)
                    diagnose(TypeCheckDiagnosticCode::InvalidMember,
                             variant.span,
                             "enum variant name is empty or duplicated",
                             declaration.id);
                  validateFields(variant.fields, variant.span, variant.name);
                }
              },
              [&](const HirConstDeclaration &value) {
                requireType(value.type, declaration.span,
                            "const declaration type is dangling");
                Context context;
                if (const auto actual =
                        checkExpression(value.initializer, context))
                  expect(*actual, value.type, declaration.span,
                         "const initializer type does not match declaration",
                         value.initializer);
              },
              [&](const HirTypeAliasDeclaration &value) {
                validateGenericParameters(value.genericParameters,
                                          declaration.span);
                requireType(value.target, declaration.span,
                            "type alias target is dangling");
              },
              [&](const HirImportDeclaration &value) {
                if (value.path.segments.empty())
                  diagnose(TypeCheckDiagnosticCode::UnresolvedSymbol,
                           declaration.span, "import path is empty",
                           declaration.id);
              }},
          declaration.payload);
    }
  }

  void validatePatterns() {
    Context context;
    for (const auto &pattern : module_.patterns)
      checkPattern(pattern.id, pattern.type, context);
  }

  bool checkPattern(HirPatternId id, HirTypeId expected, Context &context) {
    const auto *pattern = index_.find(id);
    if (pattern == nullptr) {
      diagnose(TypeCheckDiagnosticCode::DanglingReference, module_.span,
               "pattern id is dangling");
      return false;
    }
    expect(pattern->type, expected, pattern->span,
           "pattern type does not match expected type");
    if (const auto *binding =
            std::get_if<HirBindingPattern>(&pattern->payload);
        binding != nullptr && binding->local) {
      const auto [found, inserted] =
          context.locals.emplace(*binding->local, pattern->type);
      if (!inserted)
        expect(found->second, pattern->type, pattern->span,
               "binding local type does not match an existing local");
    }
    if (!checkedPatterns_.insert(id.value).second)
      return true;
    return std::visit(
        Overloaded{
            [&](const HirWildcardPattern &) { return true; },
            [&](const HirBindingPattern &value) {
              if (value.name.empty())
                diagnose(TypeCheckDiagnosticCode::InvalidOperand,
                         pattern->span, "binding pattern name is empty");
              return !value.subpattern ||
                     checkPattern(*value.subpattern, pattern->type, context);
            },
            [&](const HirLiteralPattern &value) {
              validateConstant(value.literal.type, value.literal.value,
                               value.literal.span);
              return expect(value.literal.type, pattern->type, pattern->span,
                            "literal pattern type does not match");
            },
            [&](const HirTuplePattern &value) {
              const auto *type = index_.find(unifier_.resolve(pattern->type));
              const auto *tuple =
                  type == nullptr ? nullptr
                                  : std::get_if<HirTupleType>(&type->payload);
              if (tuple == nullptr) {
                diagnose(TypeCheckDiagnosticCode::TypeMismatch, pattern->span,
                         "tuple pattern requires a tuple type", std::nullopt,
                         pattern->type);
                return false;
              }
              if (!value.restIndex && value.elements.size() != tuple->elements.size()) {
                diagnose(TypeCheckDiagnosticCode::ArityMismatch, pattern->span,
                         "tuple pattern arity does not match tuple type");
                return false;
              }
              if (value.elements.size() > tuple->elements.size()) {
                diagnose(TypeCheckDiagnosticCode::ArityMismatch, pattern->span,
                         "tuple pattern has too many elements");
                return false;
              }
              for (std::size_t i = 0; i < value.elements.size(); ++i)
                checkPattern(value.elements[i], tuple->elements[i], context);
              return true;
            },
            [&](const HirStructPattern &value) {
              return checkAggregatePattern(value.declaration, value.arguments,
                                           value.fields, pattern->type,
                                           pattern->span, context);
            },
            [&](const HirVariantPattern &value) {
              std::vector<HirPatternField> fields = value.fields;
              const auto *declaration = index_.find(value.variant);
              if (declaration == nullptr) {
                diagnose(TypeCheckDiagnosticCode::DanglingReference,
                         pattern->span,
                         "variant pattern declaration is dangling");
                return false;
              }
              const auto *enumeration =
                  std::get_if<HirEnumDeclaration>(&declaration->payload);
              if (enumeration == nullptr) {
                diagnose(TypeCheckDiagnosticCode::InvalidMember, pattern->span,
                         "variant pattern requires an enum declaration");
                return false;
              }
              const HirEnumVariantDeclaration *candidate = nullptr;
              for (const auto &variant : enumeration->variants)
                if (variant.fields.size() ==
                    value.positional.size() + value.fields.size()) {
                  candidate = &variant;
                  break;
                }
              if (candidate == nullptr) {
                diagnose(TypeCheckDiagnosticCode::ArityMismatch, pattern->span,
                         "no enum variant matches pattern field arity");
                return false;
              }
              for (std::size_t i = 0; i < value.positional.size(); ++i)
                checkPattern(value.positional[i], candidate->fields[i].type,
                             context);
              for (const auto &field : value.fields) {
                const auto found = std::find_if(
                    candidate->fields.begin(), candidate->fields.end(),
                    [&](const HirFieldDeclaration &declared) {
                      return declared.name == field.name &&
                             declared.index == field.declarationIndex;
                    });
                if (found == candidate->fields.end())
                  diagnose(TypeCheckDiagnosticCode::InvalidMember, field.span,
                           "enum pattern field does not exist");
                else
                  checkPattern(field.pattern, found->type, context);
              }
              return expectNamed(pattern->type, value.variant, pattern->span,
                                 value.arguments);
            },
            [&](const HirRangePattern &value) {
              validateConstant(value.lower.type, value.lower.value,
                               value.lower.span);
              validateConstant(value.upper.type, value.upper.value,
                               value.upper.span);
              const auto *kind = primitive(pattern->type);
              if (kind == nullptr ||
                  (!isNumeric(kind->kind) && kind->kind != HirPrimitiveKind::Char))
                diagnose(TypeCheckDiagnosticCode::InvalidOperand,
                         pattern->span,
                         "range pattern requires numeric or char type");
              return expect(value.lower.type, pattern->type, pattern->span,
                            "range lower bound type does not match") &&
                     expect(value.upper.type, pattern->type, pattern->span,
                            "range upper bound type does not match");
            },
            [&](const HirOrPattern &value) {
              if (value.alternatives.empty())
                diagnose(TypeCheckDiagnosticCode::InvalidOperand,
                         pattern->span,
                         "or-pattern requires at least one alternative");
              for (const auto alternative : value.alternatives)
                checkPattern(alternative, pattern->type, context);
              return !value.alternatives.empty();
            }},
        pattern->payload);
  }

  bool expectNamed(HirTypeId type, HirDeclarationId declaration,
                   const SourceSpan &span,
                   const std::vector<HirGenericArgument> &arguments) {
    const auto *node = index_.find(unifier_.resolve(type));
    const auto *named =
        node == nullptr ? nullptr : std::get_if<HirNamedType>(&node->payload);
    if (named == nullptr || named->declaration != declaration) {
      diagnose(TypeCheckDiagnosticCode::TypeMismatch, span,
               "aggregate pattern type does not name its declaration",
               declaration, type);
      return false;
    }
    Unifier temporary(module_, unifier_.substitutions());
    if (!temporary.unify(type, type))
      return false;
    if (named->arguments.size() != arguments.size()) {
      diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument, span,
               "aggregate pattern generic arguments do not match type",
               declaration, type);
      return false;
    }
    return true;
  }

  bool checkAggregatePattern(
      HirDeclarationId declaration,
      const std::vector<HirGenericArgument> &arguments,
      const std::vector<HirPatternField> &fields, HirTypeId type,
      const SourceSpan &span, Context &context) {
    const auto *owner = index_.find(declaration);
    const auto *structure = owner == nullptr
                                ? nullptr
                                : std::get_if<HirStructDeclaration>(
                                      &owner->payload);
    if (structure == nullptr) {
      diagnose(TypeCheckDiagnosticCode::InvalidMember, span,
               "struct pattern requires a struct declaration", declaration,
               type);
      return false;
    }
    validateGenericArguments(structure->genericParameters, arguments, span,
                             owner->name);
    for (const auto &field : fields) {
      const auto found = std::find_if(
          structure->fields.begin(), structure->fields.end(),
          [&](const HirFieldDeclaration &declared) {
            return declared.name == field.name &&
                   declared.index == field.declarationIndex;
          });
      if (found == structure->fields.end())
        diagnose(TypeCheckDiagnosticCode::InvalidMember, field.span,
                 "struct pattern field does not exist", declaration);
      else
        checkPattern(field.pattern, found->type, context);
    }
    return expectNamed(type, declaration, span, arguments);
  }

  void validateFunctions() {
    std::unordered_set<std::uint32_t> functionIds;
    for (const auto &function : module_.functions) {
      if (!function.id.valid() || !functionIds.insert(function.id.value).second) {
        diagnose(TypeCheckDiagnosticCode::DanglingReference, function.span,
                 "function id is invalid or duplicated");
        continue;
      }
      validateGenericParameters(function.genericParameters, function.span);
      requireType(function.returnType, function.span,
                  "function return type is dangling");
      Context context;
      context.returnType = function.returnType;
      for (const auto &parameter : function.parameters) {
        requireType(parameter.type, parameter.span,
                    "function parameter type is dangling");
        if (!context.locals.emplace(parameter.local, parameter.type).second)
          diagnose(TypeCheckDiagnosticCode::DuplicateSymbol, parameter.span,
                   "function local id is duplicated");
        checkPattern(parameter.pattern, parameter.type, context);
      }
      if (function.isExtern && function.body)
        diagnose(TypeCheckDiagnosticCode::InvalidCall, function.span,
                 "extern function cannot have a body");
      if (!function.isExtern && !function.body)
        diagnose(TypeCheckDiagnosticCode::InvalidReturn, function.span,
                 "non-extern function requires a body");
      if (function.body) {
        const auto actual = checkBody(*function.body, context);
        if (actual)
          expect(*actual, function.returnType, function.span,
                 "function body type does not match return type");
      }
    }
  }

  std::optional<HirTypeId> checkBody(HirBodyId id, Context &context) {
    const auto *body = index_.find(id);
    if (body == nullptr) {
      diagnose(TypeCheckDiagnosticCode::DanglingReference, module_.span,
               "body id is dangling");
      return std::nullopt;
    }
    checkedBodies_.insert(id.value);
    for (const auto &statement : body->statements) {
      std::visit(
          Overloaded{
              [&](const HirLetStatement &value) {
                const auto initializer =
                    checkExpression(value.initializer, context);
                HirTypeId expected = initializer.value_or(HirTypeId{});
                if (value.annotation) {
                  requireType(*value.annotation, statement.span,
                              "let annotation type is dangling");
                  if (initializer)
                    expect(*initializer, *value.annotation, statement.span,
                           "let initializer does not match annotation",
                           value.initializer);
                  expected = *value.annotation;
                }
                if (expected.valid())
                  checkPattern(value.pattern, expected, context);
              },
              [&](const HirExpressionStatement &value) {
                const auto type = checkExpression(value.expression, context);
                if (!value.hasSemicolon && type) {
                  const auto unit = primitiveType(HirPrimitiveKind::Unit);
                  if (unit)
                    expect(*type, *unit, statement.span,
                           "non-tail expression statement must produce Unit",
                           value.expression);
                }
              }},
          statement.payload);
    }
    if (body->tail)
      return checkExpression(*body->tail, context);
    if (const auto unit = primitiveType(HirPrimitiveKind::Unit))
      return unit;
    diagnose(TypeCheckDiagnosticCode::CannotInfer, body->span,
             "module has no Unit type for an empty body");
    return std::nullopt;
  }

  std::optional<HirTypeId> checkExpression(HirExpressionId id,
                                           Context &context) {
    const auto *expression = index_.find(id);
    if (expression == nullptr) {
      diagnose(TypeCheckDiagnosticCode::DanglingReference, module_.span,
               "expression id is dangling", std::nullopt, std::nullopt, id);
      return std::nullopt;
    }
    requireType(expression->type, expression->span,
                "expression type is dangling");
    if (!checkingExpressions_.insert(id.value).second) {
      diagnose(TypeCheckDiagnosticCode::InternalInvariant, expression->span,
               "expression graph contains a cycle", std::nullopt,
               expression->type, id);
      return expression->type;
    }
    checkedExpressions_.insert(id.value);
    const auto computed = std::visit(
        Overloaded{
            [&](const HirLiteralExpression &value) {
              validateConstant(value.literal.type, value.literal.value,
                               value.literal.span);
              expect(value.literal.type, expression->type, expression->span,
                     "literal expression type does not match literal",
                     expression->id);
              return std::optional<HirTypeId>(value.literal.type);
            },
            [&](const HirLocalExpression &value) {
              const auto found = context.locals.find(value.local);
              if (found == context.locals.end()) {
                diagnose(TypeCheckDiagnosticCode::UnresolvedSymbol,
                         expression->span, "local expression is unresolved",
                         std::nullopt, expression->type, expression->id);
                return std::optional<HirTypeId>{};
              }
              return std::optional<HirTypeId>(found->second);
            },
            [&](const HirDeclarationExpression &value) {
              return declarationExpressionType(value, *expression);
            },
            [&](const HirUnaryExpression &value) {
              return checkUnary(value, *expression, context);
            },
            [&](const HirBinaryExpression &value) {
              return checkBinary(value, *expression, context);
            },
            [&](const HirAssignmentExpression &value) {
              return checkAssignment(value, *expression, context);
            },
            [&](const HirCallExpression &value) {
              return checkCall(value, *expression, context);
            },
            [&](const HirFieldExpression &value) {
              return checkField(value, *expression, context);
            },
            [&](const HirIndexExpression &value) {
              return checkIndex(value, *expression, context);
            },
            [&](const HirTupleExpression &value) {
              return checkTuple(value, *expression, context);
            },
            [&](const HirBorrowExpression &value) {
              return checkBorrow(value, *expression, context);
            },
            [&](const HirCastExpression &value) {
              return checkCast(value, *expression, context);
            },
            [&](const HirBlockExpression &value) {
              return checkBody(value.body, context);
            },
            [&](const HirIfExpression &value) {
              return checkIf(value, *expression, context);
            },
            [&](const HirMatchExpression &value) {
              return checkMatch(value, *expression, context);
            },
            [&](const HirReturnExpression &value) {
              return checkReturn(value, *expression, context);
            }},
        expression->payload);
    checkingExpressions_.erase(id.value);
    if (computed) {
      expect(*computed, expression->type, expression->span,
             "computed expression type does not match stored HIR type",
             expression->id);
      result_.expressionTypes[id.value] = unifier_.resolve(expression->type);
    }
    return computed ? std::optional<HirTypeId>(expression->type) : std::nullopt;
  }

  std::optional<HirTypeId>
  declarationExpressionType(const HirDeclarationExpression &value,
                            const HirExpression &expression) {
    const auto *declaration = index_.find(value.declaration);
    if (declaration == nullptr) {
      diagnose(TypeCheckDiagnosticCode::UnresolvedSymbol, expression.span,
               "declaration expression is unresolved", value.declaration,
               expression.type, expression.id);
      return std::nullopt;
    }
    return std::visit(
        Overloaded{
            [&](const HirFunctionDeclaration &functionDeclaration)
                -> std::optional<HirTypeId> {
              const auto *function = index_.find(functionDeclaration.function);
              const auto *type = index_.find(unifier_.resolve(expression.type));
              const auto *functionType =
                  type == nullptr
                      ? nullptr
                      : std::get_if<HirFunctionType>(&type->payload);
              if (function == nullptr || functionType == nullptr) {
                diagnose(TypeCheckDiagnosticCode::TypeMismatch,
                         expression.span,
                         "function declaration value requires function type",
                         value.declaration, expression.type, expression.id);
                return std::nullopt;
              }
              validateFunctionSignature(*function, *functionType,
                                        expression.span);
              validateGenericArguments(function->genericParameters,
                                       value.arguments, expression.span,
                                       function->name);
              return expression.type;
            },
            [&](const HirConstDeclaration &constant)
                -> std::optional<HirTypeId> {
              if (!value.arguments.empty())
                diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument,
                         expression.span,
                         "const declaration cannot have generic arguments",
                         value.declaration);
              return constant.type;
            },
            [&](const HirTypeAliasDeclaration &alias)
                -> std::optional<HirTypeId> {
              validateGenericArguments(alias.genericParameters, value.arguments,
                                       expression.span, declaration->name);
              return alias.target;
            },
            [&](const auto &) -> std::optional<HirTypeId> {
              diagnose(TypeCheckDiagnosticCode::UnsupportedHir,
                       expression.span,
                       "declaration is a type, not a runtime value",
                       value.declaration, expression.type, expression.id);
              return std::nullopt;
            }},
        declaration->payload);
  }

  void validateFunctionSignature(const HirFunction &function,
                                 const HirFunctionType &type,
                                 const SourceSpan &span) {
    if ((!type.variadic && type.parameters.size() != function.parameters.size()) ||
        (type.variadic && type.parameters.size() > function.parameters.size())) {
      diagnose(TypeCheckDiagnosticCode::ArityMismatch, span,
               "function value type has the wrong parameter count");
      return;
    }
    for (std::size_t i = 0;
         i < std::min(type.parameters.size(), function.parameters.size()); ++i)
      expect(type.parameters[i], function.parameters[i].type, span,
             "function value parameter type does not match declaration");
    expect(type.result, function.returnType, span,
           "function value return type does not match declaration");
  }

  std::optional<HirTypeId> checkUnary(const HirUnaryExpression &value,
                                      const HirExpression &expression,
                                      Context &context) {
    const auto operand = checkExpression(value.operand, context);
    if (!operand)
      return std::nullopt;
    const auto *kind = primitive(*operand);
    switch (value.operation) {
    case HirUnaryOperator::Negate:
      if (kind == nullptr || !isNumeric(kind->kind) ||
          (isInteger(kind->kind) &&
           (kind->kind == HirPrimitiveKind::U8 ||
            kind->kind == HirPrimitiveKind::U16 ||
            kind->kind == HirPrimitiveKind::U32 ||
            kind->kind == HirPrimitiveKind::U64 ||
            kind->kind == HirPrimitiveKind::U128)))
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "negation requires signed integer or floating operand");
      return operand;
    case HirUnaryOperator::LogicalNot: {
      const auto boolean = primitiveType(HirPrimitiveKind::Bool);
      if (!boolean) {
        diagnose(TypeCheckDiagnosticCode::CannotInfer, expression.span,
                 "module has no Bool type");
        return std::nullopt;
      }
      expect(*operand, *boolean, expression.span,
             "logical not requires Bool", expression.id);
      return boolean;
    }
    case HirUnaryOperator::BitwiseNot:
      if (kind == nullptr || !isInteger(kind->kind))
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "bitwise not requires an integer operand");
      return operand;
    case HirUnaryOperator::Dereference: {
      const auto *node = index_.find(unifier_.resolve(*operand));
      const auto *reference =
          node == nullptr ? nullptr
                          : std::get_if<HirReferenceType>(&node->payload);
      if (reference == nullptr) {
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "dereference requires a reference operand");
        return std::nullopt;
      }
      return reference->referent;
    }
    }
    diagnose(TypeCheckDiagnosticCode::UnsupportedHir, expression.span,
             "unsupported HIR unary operator");
    return std::nullopt;
  }

  std::optional<HirTypeId> checkBinary(const HirBinaryExpression &value,
                                       const HirExpression &expression,
                                       Context &context) {
    const auto left = checkExpression(value.left, context);
    const auto right = checkExpression(value.right, context);
    if (!left || !right)
      return std::nullopt;
    expect(*right, *left, expression.span,
           "binary operands must have the same type", expression.id);
    const auto *kind = primitive(*left);
    switch (value.operation) {
    case HirBinaryOperator::Add:
      if (kind != nullptr && kind->kind == HirPrimitiveKind::String)
        return left;
      [[fallthrough]];
    case HirBinaryOperator::Subtract:
    case HirBinaryOperator::Multiply:
    case HirBinaryOperator::Divide:
    case HirBinaryOperator::Remainder:
      if (kind == nullptr || !isNumeric(kind->kind))
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "arithmetic operator requires numeric operands");
      return left;
    case HirBinaryOperator::LogicalAnd:
    case HirBinaryOperator::LogicalOr: {
      const auto boolean = primitiveType(HirPrimitiveKind::Bool);
      if (!boolean) {
        diagnose(TypeCheckDiagnosticCode::CannotInfer, expression.span,
                 "module has no Bool type");
        return std::nullopt;
      }
      expect(*left, *boolean, expression.span,
             "logical operator requires Bool operands", expression.id);
      return boolean;
    }
    case HirBinaryOperator::BitAnd:
    case HirBinaryOperator::BitOr:
    case HirBinaryOperator::BitXor:
    case HirBinaryOperator::ShiftLeft:
    case HirBinaryOperator::ShiftRight:
      if (kind == nullptr || !isInteger(kind->kind))
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "bitwise operator requires integer operands");
      return left;
    case HirBinaryOperator::Equal:
    case HirBinaryOperator::NotEqual:
    case HirBinaryOperator::Less:
    case HirBinaryOperator::LessEqual:
    case HirBinaryOperator::Greater:
    case HirBinaryOperator::GreaterEqual: {
      const auto *leftNode = index_.find(unifier_.resolve(*left));
      if (kind == nullptr &&
          (leftNode == nullptr ||
           std::get_if<HirNamedType>(&leftNode->payload) == nullptr))
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "comparison operands are not comparable");
      const auto boolean = primitiveType(HirPrimitiveKind::Bool);
      if (!boolean)
        diagnose(TypeCheckDiagnosticCode::CannotInfer, expression.span,
                 "module has no Bool type");
      return boolean;
    }
    }
    diagnose(TypeCheckDiagnosticCode::UnsupportedHir, expression.span,
             "unsupported HIR binary operator");
    return std::nullopt;
  }

  std::optional<HirTypeId>
  checkAssignment(const HirAssignmentExpression &value,
                  const HirExpression &expression, Context &context) {
    const auto target = checkExpression(value.target, context);
    const auto assigned = checkExpression(value.value, context);
    if (target && assigned)
      expect(*assigned, *target, expression.span,
             "assigned value does not match target type", expression.id);
    const auto *targetExpression = index_.find(value.target);
    if (targetExpression != nullptr &&
        targetExpression->access == AccessMode::Read)
      diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
               "assignment target is not writable", std::nullopt,
               targetExpression->type, value.target);
    const auto unit = primitiveType(HirPrimitiveKind::Unit);
    if (!unit)
      diagnose(TypeCheckDiagnosticCode::CannotInfer, expression.span,
               "module has no Unit type");
    return unit;
  }

  bool checkArguments(const std::vector<HirExpressionId> &arguments,
                      const std::vector<HirTypeId> &parameters, bool variadic,
                      const SourceSpan &span, Context &context) {
    if ((!variadic && arguments.size() != parameters.size()) ||
        (variadic && arguments.size() < parameters.size())) {
      diagnose(TypeCheckDiagnosticCode::ArityMismatch, span,
               "call argument count does not match parameters");
      return false;
    }
    bool accepted = true;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
      const auto actual = checkExpression(arguments[i], context);
      if (i < parameters.size() && actual)
        accepted &= expect(*actual, parameters[i], span,
                           "call argument type does not match parameter",
                           arguments[i]);
    }
    return accepted;
  }

  std::optional<HirTypeId> checkCall(const HirCallExpression &value,
                                     const HirExpression &expression,
                                     Context &context) {
    return std::visit(
        Overloaded{
            [&](const HirDirectCallTarget &target)
                -> std::optional<HirTypeId> {
              const auto *function = index_.find(target.function);
              if (function == nullptr) {
                diagnose(TypeCheckDiagnosticCode::UnresolvedSymbol,
                         expression.span, "direct call target is unresolved");
                return std::nullopt;
              }
              validateGenericArguments(function->genericParameters,
                                       value.genericArguments, expression.span,
                                       function->name);
              std::vector<HirTypeId> parameters;
              for (const auto &parameter : function->parameters)
                parameters.push_back(parameter.type);
              checkArguments(value.arguments, parameters, false,
                             expression.span, context);
              return function->returnType;
            },
            [&](const HirIndirectCallTarget &target)
                -> std::optional<HirTypeId> {
              if (!value.genericArguments.empty())
                diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument,
                         expression.span,
                         "indirect call cannot supply generic arguments");
              const auto callee = checkExpression(target.callee, context);
              if (!callee)
                return std::nullopt;
              const auto *node = index_.find(unifier_.resolve(*callee));
              const auto *function =
                  node == nullptr
                      ? nullptr
                      : std::get_if<HirFunctionType>(&node->payload);
              if (function == nullptr) {
                diagnose(TypeCheckDiagnosticCode::InvalidCall,
                         expression.span,
                         "indirect call target does not have function type");
                return std::nullopt;
              }
              checkArguments(value.arguments, function->parameters,
                             function->variadic, expression.span, context);
              return function->result;
            },
            [&](const HirConstructorCallTarget &target)
                -> std::optional<HirTypeId> {
              return checkConstructor(target.declaration, value, expression,
                                      context);
            },
            [&](const HirBuiltinCallTarget &target)
                -> std::optional<HirTypeId> {
              return checkBuiltin(target.builtin, value, expression, context);
            }},
        value.target);
  }

  std::optional<HirTypeId>
  checkConstructor(HirDeclarationId id, const HirCallExpression &call,
                   const HirExpression &expression, Context &context) {
    const auto *declaration = index_.find(id);
    if (declaration == nullptr) {
      diagnose(TypeCheckDiagnosticCode::UnresolvedSymbol, expression.span,
               "constructor declaration is unresolved", id);
      return std::nullopt;
    }
    return std::visit(
        Overloaded{
            [&](const HirStructDeclaration &structure)
                -> std::optional<HirTypeId> {
              validateGenericArguments(structure.genericParameters,
                                       call.genericArguments, expression.span,
                                       declaration->name);
              std::vector<HirTypeId> fields;
              for (const auto &field : structure.fields)
                fields.push_back(field.type);
              checkArguments(call.arguments, fields, false, expression.span,
                             context);
              expectNamed(expression.type, id, expression.span,
                          call.genericArguments);
              return expression.type;
            },
            [&](const HirEnumDeclaration &enumeration)
                -> std::optional<HirTypeId> {
              validateGenericArguments(enumeration.genericParameters,
                                       call.genericArguments, expression.span,
                                       declaration->name);
              bool matched = false;
              for (const auto &variant : enumeration.variants) {
                if (variant.fields.size() != call.arguments.size())
                  continue;
                std::vector<HirTypeId> fields;
                for (const auto &field : variant.fields)
                  fields.push_back(field.type);
                Unifier probe(module_, unifier_.substitutions());
                bool compatible = true;
                for (std::size_t i = 0; i < fields.size(); ++i) {
                  const auto *argument = index_.find(call.arguments[i]);
                  compatible &= argument != nullptr &&
                                probe.unify(argument->type, fields[i]);
                }
                if (compatible) {
                  matched = true;
                  checkArguments(call.arguments, fields, false,
                                 expression.span, context);
                  break;
                }
              }
              if (!matched)
                diagnose(TypeCheckDiagnosticCode::InvalidCall, expression.span,
                         "no enum variant constructor matches arguments", id);
              expectNamed(expression.type, id, expression.span,
                          call.genericArguments);
              return expression.type;
            },
            [&](const auto &) -> std::optional<HirTypeId> {
              diagnose(TypeCheckDiagnosticCode::InvalidCall, expression.span,
                       "constructor target is not a struct or enum", id);
              return std::nullopt;
            }},
        declaration->payload);
  }

  std::optional<HirTypeId>
  checkBuiltin(HirBuiltinFunction builtin, const HirCallExpression &call,
               const HirExpression &expression, Context &context) {
    switch (builtin) {
    case HirBuiltinFunction::SizeOf:
    case HirBuiltinFunction::AlignOf:
      if (call.genericArguments.size() != 1 || !call.arguments.empty() ||
          !std::holds_alternative<HirTypeGenericArgument>(
              call.genericArguments.front()))
        diagnose(TypeCheckDiagnosticCode::InvalidCall, expression.span,
                 "size/align builtin requires one type argument and no values");
      if (const auto *kind = primitive(expression.type);
          kind == nullptr || !isInteger(kind->kind))
        diagnose(TypeCheckDiagnosticCode::TypeMismatch, expression.span,
                 "size/align builtin must return an integer type");
      return expression.type;
    case HirBuiltinFunction::Panic:
      for (const auto argument : call.arguments)
        checkExpression(argument, context);
      if (const auto *kind = primitive(expression.type);
          kind == nullptr || kind->kind != HirPrimitiveKind::Never)
        diagnose(TypeCheckDiagnosticCode::TypeMismatch, expression.span,
                 "panic builtin must return Never");
      return expression.type;
    case HirBuiltinFunction::Assert: {
      if (!call.genericArguments.empty())
        diagnose(TypeCheckDiagnosticCode::InvalidGenericArgument,
                 expression.span, "assert builtin is not generic");
      const auto boolean = primitiveType(HirPrimitiveKind::Bool);
      if (boolean)
        checkArguments(call.arguments, {*boolean}, false, expression.span,
                       context);
      else
        diagnose(TypeCheckDiagnosticCode::CannotInfer, expression.span,
                 "module has no Bool type");
      return primitiveType(HirPrimitiveKind::Unit);
    }
    }
    diagnose(TypeCheckDiagnosticCode::UnsupportedHir, expression.span,
             "unsupported HIR builtin");
    return std::nullopt;
  }

  std::optional<HirTypeId> checkField(const HirFieldExpression &value,
                                      const HirExpression &expression,
                                      Context &context) {
    const auto base = checkExpression(value.base, context);
    if (!base)
      return std::nullopt;
    HirTypeId baseType = unifier_.resolve(*base);
    const auto *node = index_.find(baseType);
    if (const auto *reference =
            node == nullptr ? nullptr
                            : std::get_if<HirReferenceType>(&node->payload)) {
      baseType = unifier_.resolve(reference->referent);
      node = index_.find(baseType);
    }
    const auto *named =
        node == nullptr ? nullptr : std::get_if<HirNamedType>(&node->payload);
    const auto *declaration =
        named == nullptr ? nullptr : index_.find(named->declaration);
    if (declaration == nullptr) {
      diagnose(TypeCheckDiagnosticCode::InvalidMember, expression.span,
               "field access requires a named struct type");
      return std::nullopt;
    }
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration->payload);
    if (structure == nullptr) {
      diagnose(TypeCheckDiagnosticCode::InvalidMember, expression.span,
               "field access base is not a struct", declaration->id);
      return std::nullopt;
    }
    const auto found = std::find_if(
        structure->fields.begin(), structure->fields.end(),
        [&](const HirFieldDeclaration &field) {
          return field.name == value.name &&
                 field.index == value.declarationIndex;
        });
    if (found == structure->fields.end()) {
      diagnose(TypeCheckDiagnosticCode::InvalidMember, expression.span,
               "struct field name/index does not exist", declaration->id);
      return std::nullopt;
    }
    return found->type;
  }

  std::optional<HirTypeId> checkIndex(const HirIndexExpression &value,
                                      const HirExpression &expression,
                                      Context &context) {
    const auto base = checkExpression(value.base, context);
    const auto index = checkExpression(value.index, context);
    if (index) {
      const auto *kind = primitive(*index);
      if (kind == nullptr || !isInteger(kind->kind))
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "index expression requires an integer index");
    }
    if (!base)
      return std::nullopt;
    const auto *node = index_.find(unifier_.resolve(*base));
    return node == nullptr
               ? std::optional<HirTypeId>{}
               : std::visit(
                     Overloaded{
                         [](const HirArrayType &type)
                             -> std::optional<HirTypeId> {
                           return type.element;
                         },
                         [](const HirSliceType &type)
                             -> std::optional<HirTypeId> {
                           return type.element;
                         },
                         [&](const auto &) -> std::optional<HirTypeId> {
                           diagnose(TypeCheckDiagnosticCode::InvalidOperand,
                                    expression.span,
                                    "index base must be an array or slice");
                           return std::nullopt;
                         }},
                     node->payload);
  }

  std::optional<HirTypeId> checkTuple(const HirTupleExpression &value,
                                      const HirExpression &expression,
                                      Context &context) {
    const auto *node = index_.find(unifier_.resolve(expression.type));
    const auto *tuple =
        node == nullptr ? nullptr : std::get_if<HirTupleType>(&node->payload);
    if (tuple == nullptr) {
      diagnose(TypeCheckDiagnosticCode::TypeMismatch, expression.span,
               "tuple expression requires a tuple HIR type");
      return std::nullopt;
    }
    if (tuple->elements.size() != value.elements.size())
      diagnose(TypeCheckDiagnosticCode::ArityMismatch, expression.span,
               "tuple expression arity does not match tuple type");
    for (std::size_t i = 0;
         i < std::min(tuple->elements.size(), value.elements.size()); ++i) {
      const auto element = checkExpression(value.elements[i], context);
      if (element)
        expect(*element, tuple->elements[i], expression.span,
               "tuple element type does not match", value.elements[i]);
    }
    return expression.type;
  }

  std::optional<HirTypeId> checkBorrow(const HirBorrowExpression &value,
                                       const HirExpression &expression,
                                       Context &context) {
    const auto borrowed = checkExpression(value.value, context);
    const auto *node = index_.find(unifier_.resolve(expression.type));
    const auto *reference =
        node == nullptr ? nullptr
                        : std::get_if<HirReferenceType>(&node->payload);
    if (reference == nullptr) {
      diagnose(TypeCheckDiagnosticCode::TypeMismatch, expression.span,
               "borrow expression requires a reference result type");
      return std::nullopt;
    }
    if (value.access != AccessMode::BorrowShared &&
        value.access != AccessMode::BorrowMutable)
      diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
               "borrow expression has a non-borrow access mode");
    if (reference->access != value.access)
      diagnose(TypeCheckDiagnosticCode::TypeMismatch, expression.span,
               "borrow access mode does not match reference type");
    if (borrowed)
      expect(*borrowed, reference->referent, expression.span,
             "borrowed value does not match reference referent", value.value);
    return expression.type;
  }

  std::optional<HirTypeId> checkCast(const HirCastExpression &value,
                                     const HirExpression &expression,
                                     Context &context) {
    const auto source = checkExpression(value.value, context);
    requireType(value.target, expression.span, "cast target type is dangling");
    if (source) {
      const auto *sourceKind = primitive(*source);
      const auto *targetKind = primitive(value.target);
      const bool accepted =
          sourceKind != nullptr && targetKind != nullptr &&
          ((isNumeric(sourceKind->kind) && isNumeric(targetKind->kind)) ||
           (sourceKind->kind == HirPrimitiveKind::Char &&
            isInteger(targetKind->kind)) ||
           (targetKind->kind == HirPrimitiveKind::Char &&
            isInteger(sourceKind->kind)));
      if (!accepted)
        diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
                 "cast requires numeric or integer/char primitive types");
    }
    expect(value.target, expression.type, expression.span,
           "cast target does not match expression type", expression.id);
    return value.target;
  }

  std::optional<HirTypeId> checkIf(const HirIfExpression &value,
                                   const HirExpression &expression,
                                   Context &context) {
    const auto condition = checkExpression(value.condition, context);
    if (const auto boolean = primitiveType(HirPrimitiveKind::Bool);
        boolean && condition)
      expect(*condition, *boolean, expression.span,
             "if condition must be Bool", value.condition);
    else if (!boolean)
      diagnose(TypeCheckDiagnosticCode::CannotInfer, expression.span,
               "module has no Bool type");
    const auto thenType = checkBody(value.thenBody, context);
    std::optional<HirTypeId> elseType;
    if (value.elseBody)
      elseType = checkBody(*value.elseBody, context);
    else
      elseType = primitiveType(HirPrimitiveKind::Unit);
    if (thenType && elseType)
      expect(*elseType, *thenType, expression.span,
             "if branches must have the same type", expression.id);
    return thenType ? thenType : elseType;
  }

  std::optional<HirTypeId> checkMatch(const HirMatchExpression &value,
                                      const HirExpression &expression,
                                      Context &context) {
    const auto scrutinee = checkExpression(value.scrutinee, context);
    if (value.arms.empty())
      diagnose(TypeCheckDiagnosticCode::InvalidOperand, expression.span,
               "match expression requires at least one arm");
    std::optional<HirTypeId> result;
    const auto boolean = primitiveType(HirPrimitiveKind::Bool);
    for (const auto &arm : value.arms) {
      if (scrutinee)
        checkPattern(arm.pattern, *scrutinee, context);
      if (arm.guard) {
        const auto guard = checkExpression(*arm.guard, context);
        if (guard && boolean)
          expect(*guard, *boolean, arm.span,
                 "match guard must be Bool", *arm.guard);
      }
      const auto armType = checkBody(arm.body, context);
      if (!result)
        result = armType;
      else if (armType)
        expect(*armType, *result, arm.span,
               "match arms must have the same type", expression.id);
    }
    return result;
  }

  std::optional<HirTypeId> checkReturn(const HirReturnExpression &value,
                                       const HirExpression &expression,
                                       Context &context) {
    if (!context.returnType) {
      diagnose(TypeCheckDiagnosticCode::InvalidReturn, expression.span,
               "return expression is outside a function", std::nullopt,
               expression.type, expression.id);
      return expression.type;
    }
    if (value.value) {
      const auto returned = checkExpression(*value.value, context);
      if (returned)
        expect(*returned, *context.returnType, expression.span,
               "returned value does not match function return type",
               *value.value);
    } else if (const auto unit = primitiveType(HirPrimitiveKind::Unit)) {
      expect(*unit, *context.returnType, expression.span,
             "empty return requires Unit function return type", expression.id);
    }
    const auto never = primitiveType(HirPrimitiveKind::Never);
    return never ? never : std::optional<HirTypeId>(expression.type);
  }

  void validateDetachedBodiesAndExpressions() {
    Context context;
    for (const auto &body : module_.bodies)
      if (!checkedBodies_.contains(body.id.value))
        checkBody(body.id, context);
    for (const auto &expression : module_.expressions)
      if (!checkedExpressions_.contains(expression.id.value))
        checkExpression(expression.id, context);
    for (const auto &type : module_.types) {
      if (const auto *inferred =
              std::get_if<HirInferredType>(&type.payload);
          inferred != nullptr &&
          !unifier_.substitutions().contains(inferred->variable))
        diagnose(TypeCheckDiagnosticCode::CannotInfer, type.span,
                 "inferred HIR type variable remains unconstrained",
                 std::nullopt, type.id);
    }
  }

  const DeclarationGraph *declarations_;
  const TypeGraph *types_;
  const ExpressionGraph *expressions_;
  const StatementGraph *statements_;
  const HirModule &module_;
  const TypeCheckBindings &bindings_;
  TypeCheckOptions options_;
  ModuleIndex index_;
  Unifier unifier_;
  TypeCheckResult result_;
  std::unordered_set<std::uint32_t> checkedPatterns_;
  std::unordered_set<std::uint32_t> checkedBodies_;
  std::unordered_set<std::uint32_t> checkedExpressions_;
  std::unordered_set<std::uint32_t> checkingExpressions_;
};

} // namespace

TypeCheckResult checkTypes(const DeclarationGraph &declarations,
                           const TypeGraph &types,
                           const ExpressionGraph &expressions,
                           const StatementGraph &statements,
                           const HirModule &module,
                           const TypeCheckBindings &bindings,
                           const TypeCheckOptions &options) {
  return Checker(&declarations, &types, &expressions, &statements, module,
                 bindings, options)
      .run();
}

TypeCheckResult checkTypes(const HirModule &module,
                           const TypeCheckOptions &options) {
  const TypeCheckBindings bindings;
  return Checker(nullptr, nullptr, nullptr, nullptr, module, bindings, options)
      .run();
}


TypeUnificationResult
unifyHirTypes(const HirModule &module, HirTypeId left, HirTypeId right,
              std::map<std::uint32_t, HirTypeId> initial) {
  Unifier unifier(module, std::move(initial));
  const bool compatible = unifier.unify(left, right);
  return {compatible, left, right, unifier.substitutions(), unifier.reason()};
}

bool TypeCheckResult::accepted() const {
  return std::none_of(diagnostics.begin(), diagnostics.end(),
                      [](const TypeCheckDiagnostic &diagnostic) {
                        return diagnostic.severity ==
                               TypeCheckDiagnosticSeverity::Error;
                      });
}

} // namespace zeno::stage0::semantic
