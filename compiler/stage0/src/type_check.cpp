#include "type_check.h"

#include "effect_check.h"
#include "hir_semantics.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <set>
#include <sstream>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace zeno::stage0::semantic {

std::string_view typeCheckDiagnosticErrorCode(TypeCheckDiagnosticCode code) {
  switch (code) {
  case TypeCheckDiagnosticCode::InvalidGraph:
  case TypeCheckDiagnosticCode::UnsupportedExpressionKind:
  case TypeCheckDiagnosticCode::UnsupportedTypeKind:
  case TypeCheckDiagnosticCode::UnsupportedHir:
  case TypeCheckDiagnosticCode::InternalInvariant:
    return "E0301";
  case TypeCheckDiagnosticCode::DuplicateSymbol:
    return "E0203";
  case TypeCheckDiagnosticCode::UnresolvedSymbol:
    return "E0201";
  case TypeCheckDiagnosticCode::DanglingReference:
    return "E0201";
  case TypeCheckDiagnosticCode::TypeMismatch:
    return "E0301";
  case TypeCheckDiagnosticCode::CannotInfer:
    return "E0301";
  case TypeCheckDiagnosticCode::InvalidOperand:
    return "E0304";
  case TypeCheckDiagnosticCode::InvalidCall:
    return "E0301";
  case TypeCheckDiagnosticCode::ArityMismatch:
    return "E0301";
  case TypeCheckDiagnosticCode::InvalidGenericArgument:
    return "E0301";
  case TypeCheckDiagnosticCode::InvalidMember:
    return "E0201";
  case TypeCheckDiagnosticCode::InvalidLiteral:
    return "E0301";
  case TypeCheckDiagnosticCode::InvalidReturn:
    return "E0301";
  case TypeCheckDiagnosticCode::InvalidViewPlacement:
    return "E0503";
  case TypeCheckDiagnosticCode::ExclusiveViewInSharedView:
    return "E0502";
  case TypeCheckDiagnosticCode::ViewInEscapableField:
    return "E0503";
  case TypeCheckDiagnosticCode::InvalidFromSource:
    return "E0506";
  case TypeCheckDiagnosticCode::MissingFrom:
    return "E0506";
  case TypeCheckDiagnosticCode::ReturnSourceOutOfBounds:
    return "E0505";
  case TypeCheckDiagnosticCode::LocalViewEscape:
    return "E0502";
  case TypeCheckDiagnosticCode::GuardViewEscape:
    return "E0502";
  case TypeCheckDiagnosticCode::InvalidReturnMode:
    return "E0506";
  case TypeCheckDiagnosticCode::InvalidBorrowBinding:
    return "E0504";
  case TypeCheckDiagnosticCode::MissingWritableAccess:
    return "E0504";
  case TypeCheckDiagnosticCode::MissingMove:
    return "E0402";
  case TypeCheckDiagnosticCode::InvalidAwait:
    return "E0507";
  case TypeCheckDiagnosticCode::GuardAcrossSuspend:
    return "E0507";
  case TypeCheckDiagnosticCode::LocalViewAcrossSuspend:
    return "E0507";
  case TypeCheckDiagnosticCode::InvalidAnnotation:
    return "E0310";
  case TypeCheckDiagnosticCode::MisplacedMay:
    return "E0310";
  case TypeCheckDiagnosticCode::DuplicateAnnotation:
    return "E0310";
  case TypeCheckDiagnosticCode::ConflictingAnnotation:
    return "E0310";
  }
  return "E0301";
}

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
  case ExpressionKind::Await:
  case ExpressionKind::Try:
  case ExpressionKind::While:
  case ExpressionKind::For:
    return true;
  case ExpressionKind::Unknown:
  case ExpressionKind::Closure:
  case ExpressionKind::AsyncBlock:
  case ExpressionKind::TrustBlock:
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
  case ExpressionKind::Await:
    return std::holds_alternative<HirAwaitExpression>(payload);
  case ExpressionKind::Try:
  case ExpressionKind::While:
  case ExpressionKind::For:
    return std::holds_alternative<HirControlExpression>(payload);
  case ExpressionKind::Unknown:
  case ExpressionKind::Closure:
  case ExpressionKind::AsyncBlock:
  case ExpressionKind::TrustBlock:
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
  enum class BindingKind : std::uint8_t {
    Parameter,
    Let,
    Var,
    LetBorrow,
    VarBorrow,
  };

  enum class SourceRootKind : std::uint8_t { Parameter, Local, Static, Barrier };

  struct SourceAtom {
    SourceRootKind root = SourceRootKind::Parameter;
    std::uint32_t index = 0;
    std::vector<HirSourceSegment> fields;
    bool barrier = false;

    auto operator<=>(const SourceAtom &) const = default;
  };

  using SourceSet = std::vector<SourceAtom>;

  struct LocalInfo {
    HirTypeId type;
    BindingKind binding = BindingKind::Let;
    HirViewKind view = HirViewKind::None;
    bool mutableAccess = false;
    bool borrowPosition = false;
    SourceSet sources;
    bool declared = false;
  };

  struct Context {
    std::unordered_map<std::uint32_t, LocalInfo> locals;
    std::optional<HirTypeId> returnType;
    const HirFunction *function = nullptr;
    HirReturnMode returnMode = HirReturnMode::Owned;
    bool explicitFrom = false;
    SourceSet allowedReturnSources;
    bool inAsync = false;
  };

  static void normalizeSources(SourceSet &sources) {
    std::sort(sources.begin(), sources.end());
    sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
  }

  static void mergeSources(SourceSet &destination, const SourceSet &source) {
    destination.insert(destination.end(), source.begin(), source.end());
    normalizeSources(destination);
  }

  static SourceSet appendSourceFields(const SourceSet &sources,
                                      const std::vector<HirSourceSegment> &fields) {
    SourceSet result = sources;
    for (auto &atom : result) {
      if (atom.root == SourceRootKind::Static)
        continue;
      atom.fields.insert(atom.fields.end(), fields.begin(), fields.end());
    }
    normalizeSources(result);
    return result;
  }

  static bool isPrefixFields(const std::vector<HirSourceSegment> &prefix,
                             const std::vector<HirSourceSegment> &fields) {
    if (prefix.size() > fields.size())
      return false;
    return std::equal(prefix.begin(), prefix.end(), fields.begin());
  }

  const SourceSet &sourcesOf(HirExpressionId id) const {
    static const SourceSet empty;
    const auto found = expressionSources_.find(id.value);
    return found == expressionSources_.end() ? empty : found->second;
  }

  void recordSources(HirExpressionId id, SourceSet sources) {
    normalizeSources(sources);
    expressionSources_[id.value] = std::move(sources);
  }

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

  static std::optional<HirAnnotationKind>
  annotationKind(const HirAnnotation &annotation) {
    if (annotation.kind != HirAnnotationKind::Unknown)
      return annotation.kind;
    const auto &name = annotation.name;
    if (name == "Pure") return HirAnnotationKind::Pure;
    if (name == "NoAlloc") return HirAnnotationKind::NoAlloc;
    if (name == "NoBlock") return HirAnnotationKind::NoBlock;
    if (name == "NoPanic") return HirAnnotationKind::NoPanic;
    if (name == "Total") return HirAnnotationKind::Total;
    if (name == "May") return HirAnnotationKind::May;
    if (name == "Requires") return HirAnnotationKind::Requires;
    if (name == "Ensures") return HirAnnotationKind::Ensures;
    if (name == "Derive") return HirAnnotationKind::Derive;
    if (name == "Inline") return HirAnnotationKind::Inline;
    if (name == "Cold") return HirAnnotationKind::Cold;
    if (name == "Layout") return HirAnnotationKind::Layout;
    if (name == "Export") return HirAnnotationKind::Export;
    if (name == "Abi") return HirAnnotationKind::Abi;
    if (name == "Deprecated") return HirAnnotationKind::Deprecated;
    return std::nullopt;
  }

  enum class AnnotationTarget : std::uint8_t {
    Function,
    InterfaceMethod,
    ExternFunction,
    Struct,
    Enum,
  };

  void validateAnnotations(const std::vector<HirAnnotation> &annotations,
                           AnnotationTarget target, const SourceSpan &ownerSpan,
                           std::optional<HirDeclarationId> declaration) {
    std::set<HirAnnotationKind> seen;
    bool noPanic = false;
    bool pure = false;
    std::optional<EffectFacts> may;
    for (const auto &annotation : annotations) {
      const SourceSpan &span =
          annotation.span.valid() ? annotation.span : ownerSpan;
      const auto kind = annotationKind(annotation);
      if (!kind) {
        diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                 "unknown annotation: " +
                     (annotation.name.empty() ? std::string("<unnamed>")
                                              : annotation.name),
                 declaration);
        continue;
      }
      if (!seen.insert(*kind).second) {
        diagnose(TypeCheckDiagnosticCode::DuplicateAnnotation, span,
                 "duplicate annotation: " + annotation.name, declaration);
        continue;
      }
      const bool functionTarget =
          target == AnnotationTarget::Function ||
          target == AnnotationTarget::InterfaceMethod ||
          target == AnnotationTarget::ExternFunction;
      switch (*kind) {
      case HirAnnotationKind::May:
        if (target != AnnotationTarget::InterfaceMethod &&
            target != AnnotationTarget::ExternFunction) {
          diagnose(TypeCheckDiagnosticCode::MisplacedMay, span,
                   "@May is only allowed on interface methods and external "
                   "functions",
                   declaration);
          continue;
        }
        {
          EffectFacts bound;
          std::set<EffectKind> effectNames;
          for (const auto &argument : annotation.arguments) {
            const auto effect = parseEffectKind(argument);
            if (!effect) {
              diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                       "unknown effect in @May: " + argument, declaration);
              continue;
            }
            if (!effectNames.insert(*effect).second) {
              diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                       "duplicate effect in @May: " + argument, declaration);
              continue;
            }
            bound.add(*effect);
          }
          may = bound;
        }
        break;
      case HirAnnotationKind::Derive:
        if (target != AnnotationTarget::Struct &&
            target != AnnotationTarget::Enum) {
          diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                   "@Derive is only allowed on structs and enums", declaration);
        }
        break;
      case HirAnnotationKind::Pure:
      case HirAnnotationKind::NoAlloc:
      case HirAnnotationKind::NoBlock:
      case HirAnnotationKind::NoPanic:
      case HirAnnotationKind::Total:
      case HirAnnotationKind::Inline:
      case HirAnnotationKind::Cold:
      case HirAnnotationKind::Export:
      case HirAnnotationKind::Abi:
      case HirAnnotationKind::Deprecated:
        if (!functionTarget) {
          diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                   "annotation is only allowed on functions", declaration);
        }
        if (*kind == HirAnnotationKind::Pure)
          pure = true;
        if (*kind == HirAnnotationKind::NoPanic)
          noPanic = true;
        break;
      case HirAnnotationKind::Requires:
      case HirAnnotationKind::Ensures:
        if (!functionTarget) {
          diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                   "contract annotations require a function", declaration);
        }
        break;
      case HirAnnotationKind::Layout:
        if (!functionTarget && target != AnnotationTarget::Struct &&
            target != AnnotationTarget::Enum) {
          diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                   "layout annotation target is invalid", declaration);
        }
        break;
      case HirAnnotationKind::Unknown:
        diagnose(TypeCheckDiagnosticCode::InvalidAnnotation, span,
                 "unknown annotation", declaration);
        break;
      }
    }
    if (noPanic && may && may->mayPanic) {
      const SourceSpan &span = ownerSpan;
      diagnose(TypeCheckDiagnosticCode::ConflictingAnnotation, span,
               "@May(Panic) conflicts with @NoPanic", declaration);
    }
    if (pure && may && (may->mayIo || may->mayState || may->maySync)) {
      diagnose(TypeCheckDiagnosticCode::ConflictingAnnotation, ownerSpan,
               "@Pure conflicts with @May(IO/State/Sync)", declaration);
    }
  }

  void validateStructViewPlacement(const SourceSpan &span,
                                   const HirStructDeclaration &structure,
                                   std::optional<HirDeclarationId> declaration) {
    if (structure.viewKind == HirViewKind::Shared) {
      for (const auto &field : structure.fields) {
        const auto facts = queryHirTypeFacts(module_, field.type);
        if (facts.view == HirViewKind::Exclusive ||
            facts.view == HirViewKind::Guard) {
          diagnose(TypeCheckDiagnosticCode::ExclusiveViewInSharedView,
                   field.span,
                   "view struct cannot contain exclusive or guard view fields; "
                   "use mut view struct",
                   declaration, field.type);
        } else if (structure.isCopy && !facts.copy) {
          diagnose(TypeCheckDiagnosticCode::InvalidViewPlacement, field.span,
                   "copy view struct requires copyable fields", declaration,
                   field.type);
        }
      }
    } else if (structure.viewKind == HirViewKind::None) {
      for (const auto &field : structure.fields) {
        if (hirTypeContainsView(module_, field.type))
          diagnose(TypeCheckDiagnosticCode::ViewInEscapableField, field.span,
                   "view field cannot appear in an escapable struct; declare "
                   "the struct as view struct",
                   declaration, field.type);
      }
    } else if (structure.viewKind == HirViewKind::Exclusive) {
      if (structure.isCopy)
        diagnose(TypeCheckDiagnosticCode::InvalidViewPlacement, span,
                 "mut view struct cannot be copy", declaration);
    } else if (structure.viewKind == HirViewKind::Guard &&
               structure.isCopy) {
      diagnose(TypeCheckDiagnosticCode::InvalidViewPlacement, span,
               "guard view cannot be copy", declaration);
    }
  }

  void validateEnumViewPlacement(const HirEnumDeclaration &enumeration,
                                 std::optional<HirDeclarationId> declaration) {
    for (const auto &variant : enumeration.variants)
      for (const auto &field : variant.fields)
        if (hirTypeContainsView(module_, field.type))
          diagnose(TypeCheckDiagnosticCode::ViewInEscapableField, field.span,
                   "view field cannot appear in an enum payload", declaration,
                   field.type);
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
                validateStructViewPlacement(declaration.span, value,
                                            declaration.id);
                validateAnnotations(value.annotations, AnnotationTarget::Struct,
                                    declaration.span, declaration.id);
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
                validateEnumViewPlacement(value, declaration.id);
                validateAnnotations(value.annotations, AnnotationTarget::Enum,
                                    declaration.span, declaration.id);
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
                           declaration.span, "use path is empty",
                           declaration.id);
              }},
          declaration.payload);
    }
  }

  void validatePatterns() {
    // Patterns are keyed by per-function local slots, so detached validation
    // must not merge local namespaces across unrelated patterns.
    for (const auto &pattern : module_.patterns) {
      Context context;
      checkPattern(pattern.id, pattern.type, context);
    }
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
      auto found = context.locals.find(*binding->local);
      if (found == context.locals.end()) {
        LocalInfo info;
        info.type = pattern->type;
        info.view = hirViewKind(module_, pattern->type);
        context.locals.emplace(*binding->local, info);
      } else {
        expect(found->second.type, pattern->type, pattern->span,
               "binding local type does not match an existing local");
      }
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

  std::optional<std::uint32_t>
  selfParameterIndex(const HirFunction &function) const {
    for (std::uint32_t index = 0; index < function.parameters.size(); ++index)
      if (function.parameters[index].isSelf)
        return index;
    return std::nullopt;
  }

  std::optional<std::uint32_t>
  sourceRootIndex(const HirFunction &function,
                  const HirSourcePath &path) const {
    if (path.self)
      return selfParameterIndex(function);
    return path.parameter;
  }

  static std::string sourceDescription(const HirSourcePath &path) {
    std::string text = path.self ? "self" : "parameter";
    if (!path.self && path.parameter)
      text += "#" + std::to_string(*path.parameter);
    for (const auto &segment : path.fields)
      text += "." + segment.name;
    return text;
  }

  void validateReturnSources(const HirFunction &function, Context &context) {
    const bool returnsView = hirFunctionReturnsView(module_, function);
    if (function.returnMode != HirReturnMode::Owned &&
        !function.hasExplicitFrom) {
      diagnose(TypeCheckDiagnosticCode::MissingFrom, function.span,
               "borrow return mode requires explicit from sources");
    }
    SourceSet allowed;
    if (function.hasExplicitFrom) {
      std::set<std::tuple<std::uint32_t, std::vector<std::uint32_t>>> seen;
      bool hasMutableSource = false;
      for (const auto &source : function.returnSources) {
        const auto root = sourceRootIndex(function, source);
        if (!root) {
          diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                   source.span.valid() ? source.span : function.span,
                   "from source has no parameter or self root");
          continue;
        }
        if (source.self && source.parameter &&
            *source.parameter != *root) {
          diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                   source.span.valid() ? source.span : function.span,
                   "from source self and parameter roots disagree");
          continue;
        }
        if (*root >= function.parameters.size()) {
          diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                   source.span.valid() ? source.span : function.span,
                   "from source parameter index is out of range");
          continue;
        }
        const auto &parameter = function.parameters[*root];
        const auto parameterFacts =
            queryHirTypeFacts(module_, parameter.type);
        if (parameterFacts.scalar) {
          diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                   source.span.valid() ? source.span : function.span,
                   "scalar parameter cannot be a from source: " +
                       sourceDescription(source));
          continue;
        }
        if (parameter.access == AccessMode::Move) {
          if (parameterFacts.view == HirViewKind::None) {
            diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                     source.span.valid() ? source.span : function.span,
                     "move owner parameter cannot be a from source: " +
                         sourceDescription(source));
            continue;
          }
          if (parameterFacts.view == HirViewKind::Guard) {
            diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                     source.span.valid() ? source.span : function.span,
                     "move guard view cannot be a from source: " +
                         sourceDescription(source));
            continue;
          }
        }
        bool fieldsValid = true;
        HirTypeId currentType = parameter.type;
        std::vector<std::uint32_t> fieldIndexes;
        for (const auto &segment : source.fields) {
          const auto *typeNode =
              index_.find(unifier_.resolve(currentType));
          const auto *named =
              typeNode == nullptr
                  ? nullptr
                  : std::get_if<HirNamedType>(&typeNode->payload);
          const auto *declaration =
              named == nullptr ? nullptr : index_.find(named->declaration);
          const auto *structure =
              declaration == nullptr
                  ? nullptr
                  : std::get_if<HirStructDeclaration>(&declaration->payload);
          if (structure == nullptr) {
            diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                     source.span.valid() ? source.span : function.span,
                     "from field path requires a struct type: " +
                         sourceDescription(source));
            fieldsValid = false;
            break;
          }
          const auto found = std::find_if(
              structure->fields.begin(), structure->fields.end(),
              [&](const HirFieldDeclaration &field) {
                return field.name == segment.name &&
                       field.index == segment.declarationIndex;
              });
          if (found == structure->fields.end()) {
            diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                     source.span.valid() ? source.span : function.span,
                     "from field path is not visible or does not exist: " +
                         sourceDescription(source));
            fieldsValid = false;
            break;
          }
          fieldIndexes.push_back(found->index);
          currentType = found->type;
        }
        if (!fieldsValid)
          continue;
        if (!seen.emplace(*root, fieldIndexes).second) {
          diagnose(TypeCheckDiagnosticCode::InvalidFromSource,
                   source.span.valid() ? source.span : function.span,
                   "duplicate from source: " + sourceDescription(source));
          continue;
        }
        if (parameter.access == AccessMode::Write ||
            parameter.access == AccessMode::ReadWrite ||
            (parameter.access == AccessMode::Move &&
             parameterFacts.view == HirViewKind::Exclusive) ||
            (parameterFacts.view == HirViewKind::Exclusive &&
             parameter.access != AccessMode::Read))
          hasMutableSource = true;
        SourceAtom atom;
        atom.root = SourceRootKind::Parameter;
        atom.index = *root;
        atom.fields = source.fields;
        atom.barrier = parameterFacts.view == HirViewKind::Guard;
        allowed.push_back(std::move(atom));
      }
      if (function.returnMode == HirReturnMode::MutableBorrow &&
          !hasMutableSource) {
        diagnose(TypeCheckDiagnosticCode::InvalidFromSource, function.span,
                 "mutable borrow return requires at least one mutable source "
                 "or writable view source");
      }
    } else if (function.returnMode == HirReturnMode::Owned) {
      for (const auto &source :
           defaultHirReturnSources(module_, function)) {
        const auto root = sourceRootIndex(function, source);
        if (!root || *root >= function.parameters.size())
          continue;
        const auto facts =
            queryHirTypeFacts(module_, function.parameters[*root].type);
        SourceAtom atom;
        atom.root = SourceRootKind::Parameter;
        atom.index = *root;
        atom.fields = source.fields;
        atom.barrier = facts.view == HirViewKind::Guard;
        allowed.push_back(std::move(atom));
      }
    }
    static_cast<void>(returnsView);
    normalizeSources(allowed);
    context.allowedReturnSources = std::move(allowed);
  }

  void validateFunctionAnnotations(const HirFunction &function) {
    AnnotationTarget target = AnnotationTarget::Function;
    if (function.isInterfaceMethod)
      target = AnnotationTarget::InterfaceMethod;
    else if (function.isExtern)
      target = AnnotationTarget::ExternFunction;
    validateAnnotations(function.annotations, target, function.span,
                        std::nullopt);
  }

  void analyzePositions(const HirFunction &function) {
    localDeclPositions_.clear();
    localLastUsePositions_.clear();
    localConsumedPositions_.clear();
    awaitPositions_.clear();
    if (!function.body)
      return;
    std::uint64_t counter = 0;
    std::unordered_set<std::uint32_t> activeExpressions;
    std::unordered_set<std::uint32_t> activeBodies;

    std::function<void(HirPatternId, std::uint64_t)> declarePattern;
    std::function<void(HirBodyId)> visitBody;
    std::function<void(HirExpressionId)> visitExpression;

    declarePattern = [&](HirPatternId patternId, std::uint64_t position) {
      const auto *pattern = index_.find(patternId);
      if (pattern == nullptr)
        return;
      if (const auto *binding =
              std::get_if<HirBindingPattern>(&pattern->payload)) {
        if (binding->local)
          localDeclPositions_.try_emplace(*binding->local, position);
        if (binding->subpattern)
          declarePattern(*binding->subpattern, position);
        return;
      }
      if (const auto *tuple =
              std::get_if<HirTuplePattern>(&pattern->payload)) {
        for (const auto element : tuple->elements)
          declarePattern(element, position);
        return;
      }
      if (const auto *structure =
              std::get_if<HirStructPattern>(&pattern->payload)) {
        for (const auto &field : structure->fields)
          declarePattern(field.pattern, position);
        return;
      }
      if (const auto *variant =
              std::get_if<HirVariantPattern>(&pattern->payload)) {
        for (const auto element : variant->positional)
          declarePattern(element, position);
        for (const auto &field : variant->fields)
          declarePattern(field.pattern, position);
        return;
      }
      if (const auto *alternatives =
              std::get_if<HirOrPattern>(&pattern->payload)) {
        for (const auto alternative : alternatives->alternatives)
          declarePattern(alternative, position);
      }
    };

    visitBody = [&](HirBodyId bodyId) {
      if (!activeBodies.insert(bodyId.value).second)
        return;
      const auto *body = index_.find(bodyId);
      if (body != nullptr) {
        for (const auto &statement : body->statements) {
          if (const auto *let =
                  std::get_if<HirLetStatement>(&statement.payload)) {
            visitExpression(let->initializer);
            const std::uint64_t position = ++counter;
            declarePattern(let->pattern, position);
          } else if (const auto *expressionStatement =
                         std::get_if<HirExpressionStatement>(
                             &statement.payload)) {
            visitExpression(expressionStatement->expression);
          }
        }
        if (body->tail)
          visitExpression(*body->tail);
      }
      activeBodies.erase(bodyId.value);
    };

    visitExpression = [&](HirExpressionId expressionId) {
      if (!activeExpressions.insert(expressionId.value).second)
        return;
      const auto *expression = index_.find(expressionId);
      if (expression != nullptr) {
        const std::uint64_t position = ++counter;
        std::visit(
            Overloaded{
                [&](const HirLocalExpression &value) {
                  localLastUsePositions_[value.local] = position;
                  if (expression->access == AccessMode::Move)
                    localConsumedPositions_[value.local] = position;
                },
                [&](const HirLiteralExpression &) {},
                [&](const HirDeclarationExpression &) {},
                [&](const HirUnaryExpression &value) {
                  visitExpression(value.operand);
                },
                [&](const HirBinaryExpression &value) {
                  visitExpression(value.left);
                  visitExpression(value.right);
                },
                [&](const HirAssignmentExpression &value) {
                  visitExpression(value.target);
                  visitExpression(value.value);
                },
                [&](const HirCallExpression &value) {
                  if (const auto *indirect =
                          std::get_if<HirIndirectCallTarget>(&value.target))
                    visitExpression(indirect->callee);
                  for (const auto argument : value.arguments)
                    visitExpression(argument);
                },
                [&](const HirFieldExpression &value) {
                  visitExpression(value.base);
                },
                [&](const HirIndexExpression &value) {
                  visitExpression(value.base);
                  visitExpression(value.index);
                },
                [&](const HirTupleExpression &value) {
                  for (const auto element : value.elements)
                    visitExpression(element);
                },
                [&](const HirBorrowExpression &value) {
                  visitExpression(value.value);
                },
                [&](const HirCastExpression &value) {
                  visitExpression(value.value);
                },
                [&](const HirBlockExpression &value) {
                  visitBody(value.body);
                },
                [&](const HirIfExpression &value) {
                  visitExpression(value.condition);
                  visitBody(value.thenBody);
                  if (value.elseBody)
                    visitBody(*value.elseBody);
                },
                [&](const HirMatchExpression &value) {
                  visitExpression(value.scrutinee);
                  for (const auto &arm : value.arms) {
                    declarePattern(arm.pattern, ++counter);
                    if (arm.guard)
                      visitExpression(*arm.guard);
                    visitBody(arm.body);
                  }
                },
                [&](const HirControlExpression &value) {
                  if (value.value)
                    visitExpression(*value.value);
                  std::visit(
                      Overloaded{
                          [&](const std::monostate &) {},
                          [&](const HirWhileExpression &control) {
                            visitExpression(control.condition);
                            visitBody(control.body);
                          },
                          [&](const HirForExpression &control) {
                            visitExpression(control.iterator.initialize);
                            declarePattern(
                                control.iterator.iteratorPattern, ++counter);
                            visitExpression(control.iterator.hasNext);
                            visitExpression(control.iterator.next);
                            declarePattern(control.itemPattern, ++counter);
                            visitBody(control.body);
                          },
                          [&](const HirTryExpression &control) {
                            visitExpression(control.source);
                            visitExpression(control.isSuccess);
                            declarePattern(control.success.pattern, ++counter);
                            visitExpression(control.success.value);
                            visitBody(control.success.body);
                            std::visit(
                                Overloaded{
                                    [&](const HirTryBranch &branch) {
                                      declarePattern(branch.pattern, ++counter);
                                      visitExpression(branch.value);
                                      visitBody(branch.body);
                                    },
                                    [&](const HirTryPropagation &propagation) {
                                      visitExpression(propagation.value);
                                    }},
                                control.error);
                          },
                          [&](const auto &) {}},
                      value.control);
                },
                [&](const HirAwaitExpression &value) {
                  awaitPositions_[expressionId.value] = position;
                  visitExpression(value.value);
                }},
            expression->payload);
      }
      activeExpressions.erase(expressionId.value);
    };

    visitBody(*function.body);
  }

  std::vector<std::uint32_t> patternLocalIds(HirPatternId id) const {
    std::vector<std::uint32_t> result;
    std::unordered_set<std::uint32_t> visited;
    std::function<void(HirPatternId)> collect = [&](HirPatternId patternId) {
      if (!visited.insert(patternId.value).second)
        return;
      const auto *pattern = index_.find(patternId);
      if (pattern == nullptr)
        return;
      if (const auto *binding =
              std::get_if<HirBindingPattern>(&pattern->payload)) {
        if (binding->local)
          result.push_back(*binding->local);
        if (binding->subpattern)
          collect(*binding->subpattern);
        return;
      }
      if (const auto *tuple =
              std::get_if<HirTuplePattern>(&pattern->payload)) {
        for (const auto element : tuple->elements)
          collect(element);
        return;
      }
      if (const auto *structure =
              std::get_if<HirStructPattern>(&pattern->payload)) {
        for (const auto &field : structure->fields)
          collect(field.pattern);
        return;
      }
      if (const auto *variant =
              std::get_if<HirVariantPattern>(&pattern->payload)) {
        for (const auto element : variant->positional)
          collect(element);
        for (const auto &field : variant->fields)
          collect(field.pattern);
        return;
      }
      if (const auto *alternatives =
              std::get_if<HirOrPattern>(&pattern->payload))
        for (const auto alternative : alternatives->alternatives)
          collect(alternative);
    };
    collect(id);
    return result;
  }

  std::optional<std::uint32_t>
  rootLocalOf(HirExpressionId id) const {
    const auto *expression = index_.find(id);
    while (expression != nullptr) {
      if (const auto *local =
              std::get_if<HirLocalExpression>(&expression->payload))
        return local->local;
      if (const auto *field =
              std::get_if<HirFieldExpression>(&expression->payload)) {
        expression = index_.find(field->base);
        continue;
      }
      if (const auto *index =
              std::get_if<HirIndexExpression>(&expression->payload)) {
        expression = index_.find(index->base);
        continue;
      }
      if (const auto *borrow =
              std::get_if<HirBorrowExpression>(&expression->payload)) {
        expression = index_.find(borrow->value);
        continue;
      }
      return std::nullopt;
    }
    return std::nullopt;
  }

  bool placeAlwaysReadOnly(HirExpressionId id, const Context &context) const {
    const auto root = rootLocalOf(id);
    if (!root)
      return false;
    const auto found = context.locals.find(*root);
    if (found == context.locals.end())
      return false;
    const auto *node = index_.find(unifier_.resolve(found->second.type));
    const auto *named =
        node == nullptr ? nullptr
                        : std::get_if<HirNamedType>(&node->payload);
    if (named == nullptr)
      return false;
    const auto *declaration = index_.find(named->declaration);
    if (declaration == nullptr)
      return false;
    const auto role = hirBuiltinRoleOfDeclaration(*declaration);
    bool readOnly = false;
    if (auto projected =
            hirProjectedValueType(module_, found->second.type, &readOnly);
        projected && readOnly)
      return true;
    return role == HirBuiltinTypeRole::Shared;
  }

  bool requireWritablePlace(HirExpressionId id, const SourceSpan &span,
                            const Context &context,
                            std::string_view message) {
    const auto root = rootLocalOf(id);
    if (!root)
      return true;
    if (placeAlwaysReadOnly(id, context)) {
      diagnose(TypeCheckDiagnosticCode::MissingWritableAccess, span,
               std::string(message));
      return false;
    }
    const auto found = context.locals.find(*root);
    if (found == context.locals.end())
      return true;
    const auto &info = found->second;
    if (info.binding == BindingKind::Let ||
        info.binding == BindingKind::LetBorrow || !info.mutableAccess) {
      diagnose(TypeCheckDiagnosticCode::MissingWritableAccess, span,
               std::string(message));
      return false;
    }
    return true;
  }

  void requireMoveForNamedValue(HirExpressionId id, HirTypeId type,
                                const SourceSpan &span,
                                std::string_view contextLabel) {
    const auto *expression = index_.find(id);
    if (expression == nullptr || !rootLocalOf(id))
      return;
    const auto facts = queryHirTypeFacts(module_, type);
    if (facts.copy || facts.scalar)
      return;
    if (expression->access == AccessMode::Move)
      return;
    diagnose(TypeCheckDiagnosticCode::MissingMove, span,
             "named non-Copy value requires explicit move in " +
                 std::string(contextLabel),
             std::nullopt, type, id);
  }

  void checkAwaitHazards(const HirExpression &expression, Context &context) {
    const auto positionFound = awaitPositions_.find(expression.id.value);
    const std::uint64_t position =
        positionFound == awaitPositions_.end()
            ? std::numeric_limits<std::uint64_t>::max()
            : positionFound->second;
    for (const auto &[local, info] : context.locals) {
      const auto consumed = localConsumedPositions_.find(local);
      const bool consumedBefore =
          consumed != localConsumedPositions_.end() &&
          consumed->second <= position;
      if (info.view == HirViewKind::Guard) {
        if (consumedBefore)
          continue;
        const bool parameter =
            info.binding == BindingKind::Parameter;
        const auto declared = localDeclPositions_.find(local);
        if (!parameter &&
            (declared == localDeclPositions_.end() ||
             declared->second >= position))
          continue;
        diagnose(TypeCheckDiagnosticCode::GuardAcrossSuspend,
                 expression.span,
                 "MutexGuard and other guard views cannot be held across await");
        continue;
      }
      if (info.binding == BindingKind::Parameter || info.view == HirViewKind::None)
        continue;
      if (!info.borrowPosition &&
          std::none_of(info.sources.begin(), info.sources.end(),
                       [](const SourceAtom &atom) {
                         return atom.root == SourceRootKind::Local ||
                                atom.root == SourceRootKind::Barrier;
                       }))
        continue;
      const auto declared = localDeclPositions_.find(local);
      if (declared == localDeclPositions_.end() ||
          declared->second >= position)
        continue;
      const auto lastUse = localLastUsePositions_.find(local);
      if (lastUse != localLastUsePositions_.end() &&
          lastUse->second > position)
        diagnose(TypeCheckDiagnosticCode::LocalViewAcrossSuspend,
                 expression.span,
                 "view borrowing a local variable cannot be held across await");
    }
  }

  void validateReturnExpression(HirExpressionId id, HirTypeId valueType,
                                const SourceSpan &span, Context &context,
                                bool mutableReturn) {
    if (context.function == nullptr)
      return;
    const auto &function = *context.function;
    const bool returnsView = hirFunctionReturnsView(module_, function);
    const bool borrowedPosition =
        function.returnMode != HirReturnMode::Owned ||
        (function.hasExplicitFrom && !returnsView);
    if (function.returnMode == HirReturnMode::MutableBorrow) {
      if (!mutableReturn) {
        diagnose(TypeCheckDiagnosticCode::InvalidReturnMode, span,
                 "mutable borrow return requires `return mut place`", {}, {},
                 id);
      }
      if (!requireWritablePlace(id, span, context,
                                "mutable borrow return requires a writable place"))
        return;
    } else if (mutableReturn) {
      diagnose(TypeCheckDiagnosticCode::InvalidReturnMode, span,
               "`return mut` requires a mutable borrow return mode", {}, {},
               id);
    }
    if (!borrowedPosition)
      requireMoveForNamedValue(id, valueType, span, "return");
    const bool needsSourceCheck =
        returnsView || function.returnMode != HirReturnMode::Owned ||
        function.hasExplicitFrom;
    if (!needsSourceCheck)
      return;
    const auto facts = queryHirTypeFacts(module_, valueType);
    if (function.returnMode == HirReturnMode::SharedBorrow &&
        facts.copy && facts.view == HirViewKind::None)
      return;
    for (const auto &atom : sourcesOf(id)) {
      if (atom.root == SourceRootKind::Static)
        continue;
      if (atom.root == SourceRootKind::Local ||
          atom.root == SourceRootKind::Barrier) {
        diagnose(atom.barrier ? TypeCheckDiagnosticCode::GuardViewEscape
                              : TypeCheckDiagnosticCode::LocalViewEscape,
                 span,
                 atom.barrier
                     ? "view derived from a guard cannot escape its lexical "
                       "cleanup scope"
                     : "view of a local or temporary cannot escape the "
                       "function",
                 {}, valueType, id);
        continue;
      }
      if (atom.index >= function.parameters.size()) {
        diagnose(TypeCheckDiagnosticCode::ReturnSourceOutOfBounds, span,
                 "returned source refers to a missing parameter", {},
                 valueType, id);
        continue;
      }
      const auto &parameter = function.parameters[atom.index];
      const auto paramFacts = queryHirTypeFacts(module_, parameter.type);
      if (parameter.access == AccessMode::Move &&
          (paramFacts.view == HirViewKind::None ||
           paramFacts.view == HirViewKind::Guard)) {
        diagnose(TypeCheckDiagnosticCode::ReturnSourceOutOfBounds, span,
                 "returned source uses a move owner or move guard parameter",
                 {}, valueType, id);
        continue;
      }
      bool covered = false;
      for (const auto &allowed : context.allowedReturnSources) {
        if (allowed.root != SourceRootKind::Parameter ||
            allowed.index != atom.index || allowed.barrier != atom.barrier)
          continue;
        if (isPrefixFields(allowed.fields, atom.fields)) {
          covered = true;
          break;
        }
      }
      if (!covered)
        diagnose(TypeCheckDiagnosticCode::ReturnSourceOutOfBounds, span,
                 "returned source exceeds declared or default from sources",
                 {}, valueType, id);
    }
  }

  SourceSet computeExpressionSources(const HirExpression &expression,
                                     Context &context) {
    return std::visit(
        Overloaded{
            [&](const HirLiteralExpression &) -> SourceSet {
              if (hirTypeContainsView(module_, expression.type))
                return {SourceAtom{SourceRootKind::Static, 0, {}, false}};
              return {};
            },
            [&](const HirLocalExpression &value) -> SourceSet {
              const auto found = context.locals.find(value.local);
              if (found == context.locals.end())
                return {};
              if (!found->second.sources.empty())
                return found->second.sources;
              const auto facts = queryHirTypeFacts(module_, expression.type);
              if (!facts.scalar && facts.view == HirViewKind::None)
                return {SourceAtom{SourceRootKind::Local, value.local, {}, false}};
              return {};
            },
            [&](const HirDeclarationExpression &) -> SourceSet { return {}; },
            [&](const HirUnaryExpression &value) -> SourceSet {
              if (hirTypeContainsView(module_, expression.type))
                return sourcesOf(value.operand);
              return {};
            },
            [&](const HirBinaryExpression &value) -> SourceSet {
              if (!hirTypeContainsView(module_, expression.type))
                return {};
              SourceSet result = sourcesOf(value.left);
              mergeSources(result, sourcesOf(value.right));
              return result;
            },
            [&](const HirAssignmentExpression &) -> SourceSet { return {}; },
            [&](const HirCallExpression &value) -> SourceSet {
              const auto resultFacts =
                  queryHirTypeFacts(module_, expression.type);
              if (std::holds_alternative<HirConstructorCallTarget>(
                      value.target)) {
                SourceSet result;
                if (resultFacts.view != HirViewKind::None)
                  for (const auto argument : value.arguments)
                    mergeSources(result, sourcesOf(argument));
                return result;
              }
              if (std::holds_alternative<HirBuiltinCallTarget>(value.target))
                return {};
              if (const auto *direct =
                      std::get_if<HirDirectCallTarget>(&value.target)) {
                const auto *callee = index_.find(direct->function);
                if (callee == nullptr)
                  return {};
                HirReturnMode mode = callee->returnMode;
                if (mode == HirReturnMode::Owned && callee->hasExplicitFrom &&
                    !hirFunctionReturnsView(module_, *callee))
                  mode = HirReturnMode::SharedBorrow;
                callBorrowModes_[expression.id.value] = mode;
                if (resultFacts.view == HirViewKind::Guard)
                  return {SourceAtom{SourceRootKind::Barrier,
                                     expression.id.value, {}, true}};
                if (mode == HirReturnMode::SharedBorrow && resultFacts.copy &&
                    resultFacts.view == HirViewKind::None)
                  return {};
                const bool borrowed =
                    mode != HirReturnMode::Owned || callee->hasExplicitFrom ||
                    hirFunctionReturnsView(module_, *callee);
                if (!borrowed)
                  return {};
                SourceSet result;
                for (const auto &path :
                     effectiveHirReturnSources(module_, *callee)) {
                  const auto root = sourceRootIndex(*callee, path);
                  if (!root || *root >= value.arguments.size())
                    continue;
                  SourceSet argumentSources =
                      sourcesOf(value.arguments[*root]);
                  if (!path.fields.empty())
                    argumentSources =
                        appendSourceFields(argumentSources, path.fields);
                  mergeSources(result, argumentSources);
                }
                return result;
              }
              const auto *indirect =
                  std::get_if<HirIndirectCallTarget>(&value.target);
              if (indirect == nullptr)
                return {};
              const auto calleeType = sourcesOf(indirect->callee);
              static_cast<void>(calleeType);
              HirReturnMode mode = HirReturnMode::Owned;
              const SourceSet resultSources = [&]() -> SourceSet {
                const auto *calleeExpression =
                    index_.find(indirect->callee);
                if (calleeExpression == nullptr)
                  return {};
                const auto *typeNode =
                    index_.find(unifier_.resolve(calleeExpression->type));
                const auto *functionType =
                    typeNode == nullptr
                        ? nullptr
                        : std::get_if<HirFunctionType>(&typeNode->payload);
                if (functionType == nullptr)
                  return {};
                mode = functionType->returnMode;
                if (mode == HirReturnMode::Owned &&
                    functionType->hasExplicitFrom &&
                    !hirTypeContainsView(module_, functionType->result))
                  mode = HirReturnMode::SharedBorrow;
                if (resultFacts.view == HirViewKind::Guard)
                  return {SourceAtom{SourceRootKind::Barrier,
                                     expression.id.value, {}, true}};
                if (mode == HirReturnMode::SharedBorrow && resultFacts.copy &&
                    resultFacts.view == HirViewKind::None)
                  return {};
                if (mode == HirReturnMode::Owned &&
                    !functionType->hasExplicitFrom &&
                    !hirTypeContainsView(module_, functionType->result))
                  return {};
                SourceSet result;
                for (const auto &path : functionType->returnSources) {
                  if (!path.parameter || *path.parameter >= value.arguments.size())
                    continue;
                  SourceSet argumentSources =
                      sourcesOf(value.arguments[*path.parameter]);
                  if (!path.fields.empty())
                    argumentSources =
                        appendSourceFields(argumentSources, path.fields);
                  mergeSources(result, argumentSources);
                }
                return result;
              }();
              callBorrowModes_[expression.id.value] = mode;
              return resultSources;
            },
            [&](const HirFieldExpression &value) -> SourceSet {
              SourceSet result = sourcesOf(value.base);
              if (result.empty())
                return {};
              if (hirTypeContainsView(module_, expression.type) ||
                  !queryHirTypeFacts(module_, expression.type).scalar) {
                // Fields of owners remain derivable source paths so a later
                // `.view()` records `from packet.bytes`.
              }
              for (auto &atom : result) {
                if (atom.root == SourceRootKind::Static)
                  continue;
                atom.fields.push_back(
                    HirSourceSegment{value.name, value.declarationIndex});
              }
              normalizeSources(result);
              return result;
            },
            [&](const HirIndexExpression &value) -> SourceSet {
              if (hirTypeContainsView(module_, expression.type))
                return sourcesOf(value.base);
              return {};
            },
            [&](const HirTupleExpression &value) -> SourceSet {
              SourceSet result;
              if (hirTypeContainsView(module_, expression.type))
                for (const auto element : value.elements)
                  mergeSources(result, sourcesOf(element));
              return result;
            },
            [&](const HirBorrowExpression &value) -> SourceSet {
              return sourcesOf(value.value);
            },
            [&](const HirCastExpression &value) -> SourceSet {
              if (hirTypeContainsView(module_, expression.type))
                return sourcesOf(value.value);
              return {};
            },
            [&](const HirBlockExpression &value) -> SourceSet {
              const auto found = bodySources_.find(value.body.value);
              return found == bodySources_.end() ? SourceSet{}
                                                 : found->second;
            },
            [&](const HirIfExpression &value) -> SourceSet {
              if (!hirTypeContainsView(module_, expression.type))
                return {};
              SourceSet result;
              if (const auto thenFound = bodySources_.find(value.thenBody.value);
                  thenFound != bodySources_.end())
                mergeSources(result, thenFound->second);
              if (value.elseBody) {
                if (const auto elseFound =
                        bodySources_.find(value.elseBody->value);
                    elseFound != bodySources_.end())
                  mergeSources(result, elseFound->second);
              }
              return result;
            },
            [&](const HirMatchExpression &value) -> SourceSet {
              if (!hirTypeContainsView(module_, expression.type))
                return {};
              SourceSet result;
              for (const auto &arm : value.arms) {
                if (const auto found = bodySources_.find(arm.body.value);
                    found != bodySources_.end())
                  mergeSources(result, found->second);
              }
              return result;
            },
            [&](const HirControlExpression &) -> SourceSet { return {}; },
            [&](const HirAwaitExpression &value) -> SourceSet {
              if (hirTypeContainsView(module_, expression.type))
                return sourcesOf(value.value);
              return {};
            }},
        expression.payload);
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
      validateFunctionAnnotations(function);
      Context context;
      context.returnType = function.returnType;
      context.function = &function;
      context.returnMode = function.returnMode;
      context.explicitFrom = function.hasExplicitFrom;
      context.inAsync = function.isAsync;
      validateReturnSources(function, context);
      analyzePositions(function);
      for (std::uint32_t index = 0; index < function.parameters.size();
           ++index) {
        const auto &parameter = function.parameters[index];
        requireType(parameter.type, parameter.span,
                    "function parameter type is dangling");
        const auto facts = queryHirTypeFacts(module_, parameter.type);
        LocalInfo info;
        info.type = parameter.type;
        info.binding = BindingKind::Parameter;
        info.view = facts.view;
        info.mutableAccess = parameter.access != AccessMode::Read;
        info.declared = true;
        if (!facts.scalar) {
          SourceAtom atom;
          atom.root = SourceRootKind::Parameter;
          atom.index = index;
          atom.barrier = facts.view == HirViewKind::Guard;
          info.sources.push_back(std::move(atom));
        }
        if (!context.locals.emplace(parameter.local, std::move(info)).second)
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
        const auto *body = index_.find(*function.body);
        if (body != nullptr && body->tail && actual) {
          const auto *tail = index_.find(*body->tail);
          if (tail != nullptr &&
              !std::holds_alternative<HirControlExpression>(tail->payload))
            validateReturnExpression(*body->tail, *actual, body->span, context,
                                     false);
        }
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
                if (!expected.valid())
                  return;
                checkPattern(value.pattern, expected, context);
                const auto facts = queryHirTypeFacts(module_, expected);
                const SourceSet initSources = sourcesOf(value.initializer);
                HirReturnMode borrowMode = HirReturnMode::Owned;
                if (const auto found =
                        callBorrowModes_.find(value.initializer.value);
                    found != callBorrowModes_.end())
                  borrowMode = found->second;
                for (const auto localId : patternLocalIds(value.pattern)) {
                  auto &info = context.locals[localId];
                  info.type = expected;
                  info.view = facts.view;
                  info.declared = true;
                  info.borrowPosition = false;
                  info.sources.clear();
                  if (borrowMode == HirReturnMode::MutableBorrow) {
                    if (!value.mutableBinding)
                      diagnose(TypeCheckDiagnosticCode::InvalidBorrowBinding,
                               statement.span,
                               "let binding cannot receive a mutable borrow "
                               "return; use var");
                    info.binding = BindingKind::VarBorrow;
                    info.mutableAccess = true;
                    info.borrowPosition = true;
                    info.sources = initSources;
                    continue;
                  }
                  if (borrowMode == HirReturnMode::SharedBorrow &&
                      facts.view == HirViewKind::None) {
                    if (facts.copy) {
                      info.binding =
                          value.mutableBinding ? BindingKind::Var
                                               : BindingKind::Let;
                      info.mutableAccess = value.mutableBinding;
                    } else {
                      if (value.mutableBinding)
                        diagnose(TypeCheckDiagnosticCode::InvalidBorrowBinding,
                                 statement.span,
                                 "var binding cannot receive a non-Copy"
                                 " shared borrow return; use let");
                      info.binding = BindingKind::LetBorrow;
                      info.mutableAccess = false;
                      info.borrowPosition = true;
                      info.sources = initSources;
                    }
                    continue;
                  }
                  if (facts.view == HirViewKind::Guard) {
                    info.binding = value.mutableBinding ? BindingKind::Var
                                                        : BindingKind::Let;
                    info.mutableAccess = value.mutableBinding;
                    info.sources.push_back(SourceAtom{
                        SourceRootKind::Local, localId, {}, true});
                    continue;
                  }
                  if (facts.view != HirViewKind::None) {
                    info.binding = value.mutableBinding ? BindingKind::Var
                                                        : BindingKind::Let;
                    info.mutableAccess = value.mutableBinding;
                    info.sources = initSources;
                    continue;
                  }
                  info.binding = value.mutableBinding ? BindingKind::Var
                                                      : BindingKind::Let;
                  info.mutableAccess = value.mutableBinding;
                  if (!facts.scalar)
                    info.sources.push_back(SourceAtom{
                        SourceRootKind::Local, localId, {}, false});
                }
                if (borrowMode == HirReturnMode::Owned)
                  requireMoveForNamedValue(value.initializer, expected,
                                           statement.span, "let binding");
              },
              [&](const HirExpressionStatement &value) {
                checkExpression(value.expression, context);
              }},
          statement.payload);
    }
    if (body->tail) {
      const auto type = checkExpression(*body->tail, context);
      if (type)
        bodySources_[id.value] = sourcesOf(*body->tail);
      return type;
    }
    bodySources_[id.value] = {};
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
              if (found->second.borrowPosition &&
                  expression->access == AccessMode::Move) {
                diagnose(TypeCheckDiagnosticCode::MissingMove, expression->span,
                         "borrow positions cannot be moved", std::nullopt,
                         expression->type, expression->id);
              }
              return std::optional<HirTypeId>(found->second.type);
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
            [&](const HirControlExpression &value) {
              return checkControl(value, *expression, context);
            },
            [&](const HirAwaitExpression &value) {
              return checkAwait(value, *expression, context);
            }},
        expression->payload);
    checkingExpressions_.erase(id.value);
    if (computed) {
      recordSources(expression->id,
                    computeExpressionSources(*expression, context));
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
    const auto root = rootLocalOf(value.target);
    if (root) {
      const auto found = context.locals.find(*root);
      if (found != context.locals.end() &&
          found->second.binding == BindingKind::LetBorrow) {
        diagnose(TypeCheckDiagnosticCode::MissingWritableAccess,
                 expression.span,
                 "read-only borrow position cannot be assigned", std::nullopt,
                 target.value_or(HirTypeId{}), value.target);
      } else if (!requireWritablePlace(value.target, expression.span, context,
                                       "assignment target is not writable")) {
        // Diagnostic already emitted with the spec code.
      }
    }
    const auto *targetExpression = index_.find(value.target);
    if (targetExpression != nullptr &&
        targetExpression->access == AccessMode::Read && !root)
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
                      const SourceSpan &span, Context &context,
                      const std::vector<AccessMode> *accesses = nullptr) {
    if ((!variadic && arguments.size() != parameters.size()) ||
        (variadic && arguments.size() < parameters.size())) {
      diagnose(TypeCheckDiagnosticCode::ArityMismatch, span,
               "call argument count does not match parameters");
      return false;
    }
    bool accepted = true;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
      const auto actual = checkExpression(arguments[i], context);
      if (accesses != nullptr && i < accesses->size()) {
        const auto access = (*accesses)[i];
        if (access == AccessMode::Write || access == AccessMode::ReadWrite)
          accepted &= requireWritablePlace(
              arguments[i], span, context,
              "argument requires mutable access; binding is immutable");
        else if (access == AccessMode::Move && actual)
          requireMoveForNamedValue(arguments[i], *actual, span,
                                   "move argument");
      }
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
              std::vector<AccessMode> accesses;
              for (const auto &parameter : function->parameters) {
                parameters.push_back(parameter.type);
                accesses.push_back(parameter.access);
              }
              checkArguments(value.arguments, parameters, false,
                             expression.span, context, &accesses);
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
              return checkConstructor(target, value, expression, context);
            },
            [&](const HirBuiltinCallTarget &target)
                -> std::optional<HirTypeId> {
              return checkBuiltin(target.builtin, value, expression, context);
            }},
        value.target);
  }

  std::optional<HirTypeId>
  checkConstructor(const HirConstructorCallTarget &target,
                   const HirCallExpression &call,
                   const HirExpression &expression, Context &context) {
    const HirDeclarationId id = target.declaration;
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
              if (target.enumVariantIndex) {
                diagnose(TypeCheckDiagnosticCode::InvalidCall, expression.span,
                         "struct constructor carries an enum variant identity",
                         id);
                return std::nullopt;
              }
              if (structure.builtinRole == HirBuiltinTypeRole::MapSlot) {
                diagnose(TypeCheckDiagnosticCode::InvalidCall, expression.span,
                         "MapSlot is opaque and cannot be constructed directly",
                         id);
                return std::nullopt;
              }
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
              if (!target.enumVariantIndex ||
                  *target.enumVariantIndex >= enumeration.variants.size()) {
                diagnose(TypeCheckDiagnosticCode::InvalidCall, expression.span,
                         "enum constructor has no valid structured variant "
                         "identity",
                         id);
                return std::nullopt;
              }
              const auto &variant =
                  enumeration.variants[*target.enumVariantIndex];
              std::vector<HirTypeId> fields;
              fields.reserve(variant.fields.size());
              for (const auto &field : variant.fields)
                fields.push_back(field.type);
              checkArguments(call.arguments, fields, false, expression.span,
                             context);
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
    if (found != structure->fields.end())
      return found->type;

    bool alwaysReadOnly = false;
    if (auto projected =
            hirProjectedValueType(module_, baseType, &alwaysReadOnly)) {
      if (value.name == "value")
        return *projected;
      HirTypeId innerType = unifier_.resolve(*projected);
      const auto *innerNode = index_.find(innerType);
      const auto *innerNamed =
          innerNode == nullptr ? nullptr
                               : std::get_if<HirNamedType>(&innerNode->payload);
      const auto *innerDeclaration =
          innerNamed == nullptr ? nullptr : index_.find(innerNamed->declaration);
      const auto *innerStructure =
          innerDeclaration == nullptr
              ? nullptr
              : std::get_if<HirStructDeclaration>(&innerDeclaration->payload);
      if (innerStructure != nullptr) {
        const auto innerFound = std::find_if(
            innerStructure->fields.begin(), innerStructure->fields.end(),
            [&](const HirFieldDeclaration &field) {
              return field.name == value.name &&
                     field.index == value.declarationIndex;
            });
        if (innerFound == innerStructure->fields.end()) {
          diagnose(TypeCheckDiagnosticCode::InvalidMember, expression.span,
                   "projected struct field name/index does not exist",
                   innerDeclaration->id);
          return std::nullopt;
        }
        return innerFound->type;
      }
    }
    diagnose(TypeCheckDiagnosticCode::InvalidMember, expression.span,
             "struct field name/index does not exist", declaration->id);
    return std::nullopt;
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

  std::optional<HirTypeId> checkControl(const HirControlExpression &value,
                                        const HirExpression &expression,
                                        Context &context) {
    return std::visit(
        Overloaded{
            [&](const std::monostate &) -> std::optional<HirTypeId> {
              return checkReturn(value, expression, context);
            },
            [&](const HirWhileExpression &control)
                -> std::optional<HirTypeId> {
              const auto condition =
                  checkExpression(control.condition, context);
              if (const auto boolean = primitiveType(HirPrimitiveKind::Bool);
                  boolean && condition)
                expect(*condition, *boolean, expression.span,
                       "while condition must be Bool", control.condition);
              checkBody(control.body, context);
              return primitiveType(HirPrimitiveKind::Unit);
            },
            [&](const HirForExpression &control)
                -> std::optional<HirTypeId> {
              const auto initialized =
                  checkExpression(control.iterator.initialize, context);
              if (initialized)
                checkPattern(control.iterator.iteratorPattern, *initialized,
                             context);
              const auto hasNext =
                  checkExpression(control.iterator.hasNext, context);
              if (const auto boolean = primitiveType(HirPrimitiveKind::Bool);
                  boolean && hasNext)
                expect(*hasNext, *boolean, expression.span,
                       "for iterator hasNext must be Bool",
                       control.iterator.hasNext);
              const auto next = checkExpression(control.iterator.next, context);
              if (next)
                checkPattern(control.itemPattern, *next, context);
              checkBody(control.body, context);
              return primitiveType(HirPrimitiveKind::Unit);
            },
            [&](const HirTryExpression &control)
                -> std::optional<HirTypeId> {
              const auto source = checkExpression(control.source, context);
              const auto isSuccess =
                  checkExpression(control.isSuccess, context);
              if (const auto boolean = primitiveType(HirPrimitiveKind::Bool);
                  boolean && isSuccess)
                expect(*isSuccess, *boolean, expression.span,
                       "try condition must be Bool", control.isSuccess);
              if (source) {
                checkPattern(control.success.pattern, *source, context);
              }
              checkExpression(control.success.value, context);
              checkBody(control.success.body, context);
              std::visit(
                  Overloaded{
                      [&](const HirTryBranch &branch) {
                        if (source)
                          checkPattern(branch.pattern, *source, context);
                        checkExpression(branch.value, context);
                        checkBody(branch.body, context);
                      },
                      [&](const HirTryPropagation &propagation) {
                        checkExpression(propagation.value, context);
                      }},
                  control.error);
              return expression.type;
            },
            [&](const HirBreakExpression &) -> std::optional<HirTypeId> {
              if (value.value)
                diagnose(TypeCheckDiagnosticCode::InvalidOperand,
                         expression.span, "break does not carry a value here");
              return primitiveType(HirPrimitiveKind::Never);
            },
            [&](const HirContinueExpression &) -> std::optional<HirTypeId> {
              if (value.value)
                diagnose(TypeCheckDiagnosticCode::InvalidOperand,
                         expression.span, "continue cannot carry a value");
              return primitiveType(HirPrimitiveKind::Never);
            }},
        value.control);
  }

  std::optional<HirTypeId> checkAwait(const HirAwaitExpression &value,
                                      const HirExpression &expression,
                                      Context &context) {
    checkExpression(value.value, context);
    if (!context.inAsync || context.function == nullptr ||
        !context.function->isAsync) {
      diagnose(TypeCheckDiagnosticCode::InvalidAwait, expression.span,
               "await is only allowed inside an async function");
    } else {
      checkAwaitHazards(expression, context);
    }
    return expression.type;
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
      if (returned) {
        expect(*returned, *context.returnType, expression.span,
               "returned value does not match function return type",
               *value.value);
        validateReturnExpression(*value.value, *returned, expression.span,
                                 context, value.mutableBorrowReturn);
      }
    } else if (value.mutableBorrowReturn) {
      diagnose(TypeCheckDiagnosticCode::InvalidReturnMode, expression.span,
               "`return mut` requires a place expression");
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
  std::unordered_map<std::uint32_t, SourceSet> expressionSources_;
  std::unordered_map<std::uint32_t, SourceSet> bodySources_;
  std::unordered_map<std::uint32_t, HirReturnMode> callBorrowModes_;
  // Per-function lexical positions used for suspend-point hazard checks.
  std::unordered_map<std::uint32_t, std::uint64_t> localDeclPositions_;
  std::unordered_map<std::uint32_t, std::uint64_t> localLastUsePositions_;
  std::unordered_map<std::uint32_t, std::uint64_t> localConsumedPositions_;
  std::unordered_map<std::uint32_t, std::uint64_t> awaitPositions_;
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
