#include "source_lowering.h"

#include "ctfe.h"
#include "effect_check.h"
#include "fact_check.h"
#include "hir_semantics.h"
#include "lexer.h"
#include "mir_builder.h"
#include "ownership_check.h"
#include "parser.h"
#include "type_check.h"

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace zeno::stage0 {
namespace {

using namespace semantic;
using frontend::AccessExpr;
using frontend::Annotation;
using frontend::ArrayExpr;
using frontend::AssignOperator;
using frontend::AwaitExpr;
using frontend::BinaryExpr;
using frontend::BinaryOperator;
using frontend::BindingPattern;
using frontend::Block;
using frontend::BlockExpr;
using frontend::CallExpr;
using frontend::CastExpr;
using frontend::ClosureExpr;
using frontend::CompositionDecl;
using frontend::ConstantDecl;
using frontend::ConstantStatement;
using frontend::DestroyDecl;
using frontend::DynType;
using frontend::EnumDecl;
using frontend::EnumShortExpr;
using frontend::ExampleDecl;
using frontend::Expr;
using frontend::ExpressionStatement;
using frontend::FieldExpr;
using frontend::FieldPattern;
using frontend::ForStatement;
using frontend::ForeignDecl;
using frontend::FunctionDecl;
using frontend::FunctionSignature;
using frontend::FunctionType;
using frontend::FunctionTypeParameter;
using frontend::GenericArgument;
using frontend::GenericArgsExpr;
using frontend::GenericParameter;
using frontend::HoleExpr;
using frontend::Identifier;
using frontend::IfExpr;
using frontend::ImplDecl;
using frontend::ImplMember;
using frontend::IndexExpr;
using frontend::InterfaceDecl;
using frontend::InterfaceMember;
using frontend::InvalidExpr;
using frontend::InvalidPattern;
using frontend::InvalidStatement;
using frontend::InvalidType;
using frontend::IsExpr;
using frontend::Item;
using frontend::Literal;
using frontend::LiteralExpr;
using frontend::LiteralPattern;
using frontend::LoopExpr;
using frontend::MatchArm;
using frontend::MatchExpr;
using frontend::NamedType;
using frontend::NameExpr;
using frontend::EnumVariant;
using frontend::OrPattern;
using frontend::Parameter;
using frontend::ParenExpr;
using frontend::PathPattern;
using frontend::Pattern;
using frontend::PatternPayloadKind;
using frontend::RangePattern;
using frontend::RecordDecl;
using frontend::ReturnStatement;
using frontend::ReturnType;
using frontend::SourcePath;
using frontend::StaticDecl;
using frontend::Statement;
using frontend::StringLiteralExpr;
using frontend::StructField;
using frontend::StructLiteralExpr;
using frontend::TrustBlockExpr;
using frontend::TryExpr;
using frontend::TupleExpr;
using frontend::TuplePattern;
using frontend::TupleType;
using frontend::TypeAliasDecl;
using frontend::TypeNode;
using frontend::UnaryExpr;
using frontend::UnaryOperator;
using frontend::UseDecl;
using frontend::ViewKind;
using frontend::Visibility;
using frontend::WhileStatement;
using frontend::WildcardPattern;
using frontend::BindingStatement;
using frontend::BreakStatement;
using frontend::ContinueStatement;
using frontend::ExpectStatement;

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

struct LoweringProblem {
  std::string code;
  semantic::SourceSpan span;
  std::string message;
};

struct ExprResult {
  HirExpressionId id;
  HirTypeId type;
};

struct LocalBinding {
  std::uint32_t local = 0;
  HirTypeId type;
  std::optional<HirExpressionId> initializer = std::nullopt;
};

struct ConstValue {
  HirTypeId type;
  HirConstValue value;
};

struct TemplateEnv {
  std::map<std::string, HirTypeId> types;
  std::map<std::string, ConstValue> consts;
};

class PackageView {
public:
  explicit PackageView(const ResolvedPackage &package) : package_(package) {
    for (const auto &symbol : package_.symbols) {
      symbols_.emplace(symbol.id, &symbol);
      if (symbol.kind != ResolvedSymbolKind::Method &&
          symbol.kind != ResolvedSymbolKind::EnumVariant &&
          symbol.kind != ResolvedSymbolKind::AssociatedType &&
          symbol.kind != ResolvedSymbolKind::Module) {
        auto key = std::make_pair(symbol.moduleId, symbol.name);
        topLevel_.try_emplace(key, symbol.id);
      }
      if (symbol.kind == ResolvedSymbolKind::Module) {
        moduleAliases_.emplace(symbol.id, symbol.moduleId);
      } else if (!symbol.memberIndex.has_value()) {
        itemSymbols_.try_emplace(std::make_pair(symbol.moduleId, symbol.itemIndex),
                                 symbol.id);
      }
      if (!symbol.name.empty()) {
        byName_[symbol.name].push_back(symbol.id);
      }
    }
    for (const auto &module : package_.modules) {
      modules_.emplace(module.id, &module);
      moduleByPath_.try_emplace(module.modulePath, module.id);
      // Last path segment aliases for `use std.io` style resolution.
      const auto dot = module.modulePath.rfind('.');
      const std::string tail = dot == std::string::npos
                                   ? module.modulePath
                                   : module.modulePath.substr(dot + 1);
      moduleTail_.try_emplace(tail, module.id);
    }
    for (std::uint32_t index = 0; index < package_.moduleScopes.size();
         ++index) {
      scopes_.emplace(index, &package_.moduleScopes[index]);
    }
  }

  const ResolvedPackage &raw() const { return package_; }

  const ResolvedSymbol *symbol(std::uint32_t id) const {
    const auto found = symbols_.find(id);
    return found == symbols_.end() ? nullptr : found->second;
  }

  const LoadedModule *module(std::uint32_t id) const {
    const auto found = modules_.find(id);
    return found == modules_.end() ? nullptr : found->second;
  }

  const std::vector<ModuleScopeBinding> *
  scope(std::uint32_t moduleId) const {
    const auto found = scopes_.find(moduleId);
    return found == scopes_.end() ? nullptr : found->second;
  }

  std::optional<std::uint32_t> itemSymbol(std::uint32_t moduleId,
                                          std::size_t itemIndex) const {
    const auto found = itemSymbols_.find({moduleId, itemIndex});
    if (found == itemSymbols_.end())
      return std::nullopt;
    return found->second;
  }

  std::optional<std::uint32_t> topLevelSymbol(std::uint32_t moduleId,
                                              std::string_view name) const {
    const auto found = topLevel_.find({moduleId, std::string(name)});
    if (found == topLevel_.end())
      return std::nullopt;
    return found->second;
  }

  std::optional<std::uint32_t> scopedSymbol(std::uint32_t moduleId,
                                            std::string_view name) const {
    if (const auto *bindings = scope(moduleId)) {
      for (auto it = bindings->rbegin(); it != bindings->rend(); ++it) {
        if (it->localName != name)
          continue;
        if (symbol(it->symbolId) != nullptr)
          return it->symbolId;
      }
    }
    return std::nullopt;
  }

  std::optional<std::uint32_t> globalTopLevel(std::string_view name) const {
    const auto found = byName_.find(std::string(name));
    if (found == byName_.end())
      return std::nullopt;
    std::optional<std::uint32_t> result;
    for (const auto id : found->second) {
      const auto *sym = symbol(id);
      if (sym == nullptr)
        continue;
      if (sym->kind == ResolvedSymbolKind::Method ||
          sym->kind == ResolvedSymbolKind::EnumVariant ||
          sym->kind == ResolvedSymbolKind::Module)
        continue;
      const auto *module = this->module(sym->moduleId);
      if (module == nullptr || !module->builtin)
        continue;
      if (result)
        return std::nullopt;
      result = id;
    }
    return result;
  }

  std::optional<std::uint32_t> moduleForAlias(std::uint32_t symbolId) const {
    const auto found = moduleAliases_.find(symbolId);
    if (found != moduleAliases_.end())
      return found->second;
    return std::nullopt;
  }

  std::optional<std::uint32_t> moduleByPath(std::string_view path) const {
    const auto found = moduleByPath_.find(std::string(path));
    if (found != moduleByPath_.end())
      return found->second;
    return std::nullopt;
  }

  const frontend::Item *itemFor(const ResolvedSymbol &symbol) const {
    const auto *module = this->module(symbol.moduleId);
    if (module == nullptr || symbol.itemIndex >= module->ast.items.size())
      return nullptr;
    return &module->ast.items[symbol.itemIndex];
  }

  const frontend::Item *itemForSymbolId(std::uint32_t id) const {
    const auto *sym = symbol(id);
    return sym == nullptr ? nullptr : itemFor(*sym);
  }

  std::optional<std::uint32_t> builtinSymbolByName(std::string_view name) const {
    for (const auto &symbol : package_.symbols) {
      if (symbol.name != name)
        continue;
      const auto *module = this->module(symbol.moduleId);
      if (module != nullptr && module->builtin)
        return symbol.id;
    }
    return std::nullopt;
  }

  const std::vector<std::uint32_t> *symbolsNamed(std::string_view name) const {
    const auto found = byName_.find(std::string(name));
    return found == byName_.end() ? nullptr : &found->second;
  }

private:
  const ResolvedPackage &package_;
  std::unordered_map<std::uint32_t, const ResolvedSymbol *> symbols_;
  std::unordered_map<std::uint32_t, const LoadedModule *> modules_;
  std::unordered_map<std::uint32_t,
                     const std::vector<ModuleScopeBinding> *>
      scopes_;
  std::unordered_map<std::uint32_t, std::uint32_t> moduleAliases_;
  std::map<std::pair<std::uint32_t, std::string>, std::uint32_t> topLevel_;
  std::map<std::pair<std::uint32_t, std::size_t>, std::uint32_t> itemSymbols_;
  std::map<std::string, std::vector<std::uint32_t>> byName_;
  std::map<std::string, std::uint32_t> moduleByPath_;
  std::map<std::string, std::uint32_t> moduleTail_;
};

std::optional<HirPrimitiveKind> primitiveKindForName(std::string_view name) {
  static const std::map<std::string_view, HirPrimitiveKind> table{
      {"Unit", HirPrimitiveKind::Unit},   {"Bool", HirPrimitiveKind::Bool},
      {"Char", HirPrimitiveKind::Char},   {"I8", HirPrimitiveKind::I8},
      {"I16", HirPrimitiveKind::I16},     {"I32", HirPrimitiveKind::I32},
      {"I64", HirPrimitiveKind::I64},     {"I128", HirPrimitiveKind::I128},
      {"U8", HirPrimitiveKind::U8},       {"U16", HirPrimitiveKind::U16},
      {"U32", HirPrimitiveKind::U32},     {"U64", HirPrimitiveKind::U64},
      {"U128", HirPrimitiveKind::U128},   {"F32", HirPrimitiveKind::F32},
      {"F64", HirPrimitiveKind::F64},     {"Never", HirPrimitiveKind::Never},
      {"ISize", HirPrimitiveKind::I64},   {"USize", HirPrimitiveKind::U64},
  };
  const auto found = table.find(name);
  return found == table.end() ? std::nullopt : std::optional(found->second);
}

bool isSignedIntegerKind(HirPrimitiveKind kind) {
  switch (kind) {
  case HirPrimitiveKind::I8:
  case HirPrimitiveKind::I16:
  case HirPrimitiveKind::I32:
  case HirPrimitiveKind::I64:
  case HirPrimitiveKind::I128:
    return true;
  default:
    return false;
  }
}

bool isUnsignedIntegerKind(HirPrimitiveKind kind) {
  switch (kind) {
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

bool isIntegerKind(HirPrimitiveKind kind) {
  return isSignedIntegerKind(kind) || isUnsignedIntegerKind(kind);
}

std::pair<std::int64_t, std::int64_t> integerRange(HirPrimitiveKind kind) {
  switch (kind) {
  case HirPrimitiveKind::I8:
    return {-128, 127};
  case HirPrimitiveKind::I16:
    return {-32768, 32767};
  case HirPrimitiveKind::I32:
    return {-2147483648LL, 2147483647LL};
  case HirPrimitiveKind::I64:
  case HirPrimitiveKind::I128:
    return {std::numeric_limits<std::int64_t>::min(),
            std::numeric_limits<std::int64_t>::max()};
  case HirPrimitiveKind::U8:
    return {0, 255};
  case HirPrimitiveKind::U16:
    return {0, 65535};
  case HirPrimitiveKind::U32:
    return {0, 4294967295LL};
  case HirPrimitiveKind::U64:
  case HirPrimitiveKind::U128:
    return {0, std::numeric_limits<std::int64_t>::max()};
  default:
    return {0, 0};
  }
}

std::string renderSimpleExpression(const frontend::Expr &expr) {
  return std::visit(
      Overloaded{
          [&](const InvalidExpr &) -> std::string { return "<invalid>"; },
          [&](const LiteralExpr &value) -> std::string {
            const auto &literal = value.literal;
            switch (literal.kind) {
            case Literal::Kind::Integer:
              return std::to_string(literal.integerValue);
            case Literal::Kind::Float: {
              std::ostringstream out;
              out << literal.floatValue;
              return out.str();
            }
            case Literal::Kind::Boolean:
              return literal.boolValue ? "true" : "false";
            case Literal::Kind::Character: {
              std::ostringstream out;
              out << "'" << static_cast<char>(
                  literal.charValue < 128 ? literal.charValue : '?') << "'";
              return out.str();
            }
            case Literal::Kind::String:
              return "\"" + literal.stringValue + "\"";
            }
            return {};
          },
          [&](const StringLiteralExpr &) -> std::string { return "\"text\""; },
          [&](const NameExpr &value) -> std::string { return value.name.name; },
          [&](const EnumShortExpr &value) -> std::string {
            return "." + value.name.name;
          },
          [&](const HoleExpr &value) -> std::string {
            return value.name ? "hole(" + value.name->name + ")" : "hole";
          },
          [&](const TupleExpr &value) -> std::string {
            std::string out = "(";
            for (std::size_t i = 0; i < value.elements.size(); ++i) {
              if (i)
                out += ", ";
              out += renderSimpleExpression(*value.elements[i]);
            }
            out += ")";
            return out;
          },
          [&](const ParenExpr &value) -> std::string {
            return "(" + renderSimpleExpression(*value.expression) + ")";
          },
          [&](const ArrayExpr &value) -> std::string {
            std::string out = "[";
            for (std::size_t i = 0; i < value.elements.size(); ++i) {
              if (i)
                out += ", ";
              out += renderSimpleExpression(*value.elements[i]);
            }
            out += "]";
            return out;
          },
          [&](const CallExpr &value) -> std::string {
            std::string out = renderSimpleExpression(*value.callee) + "(";
            for (std::size_t i = 0; i < value.arguments.size(); ++i) {
              if (i)
                out += ", ";
              out += renderSimpleExpression(*value.arguments[i]);
            }
            out += ")";
            return out;
          },
          [&](const FieldExpr &value) -> std::string {
            return renderSimpleExpression(*value.object) + "." +
                   (value.tupleIndex ? std::to_string(value.tupleIndexValue)
                                     : value.name.name);
          },
          [&](const IndexExpr &value) -> std::string {
            return renderSimpleExpression(*value.object) + "[" +
                   renderSimpleExpression(*value.index) + "]";
          },
          [&](const TryExpr &value) -> std::string {
            return renderSimpleExpression(*value.operand) + "?";
          },
          [&](const CastExpr &value) -> std::string {
            return renderSimpleExpression(*value.operand) + " as ?";
          },
          [&](const UnaryExpr &value) -> std::string {
            const char *op = value.op == UnaryOperator::LogicalNot
                                 ? "!"
                                 : value.op == UnaryOperator::Negate ? "-" : "~";
            return std::string(op) + renderSimpleExpression(*value.operand);
          },
          [&](const BinaryExpr &value) -> std::string {
            const char *op = "?";
            switch (value.op) {
            case BinaryOperator::Less: op = " < "; break;
            case BinaryOperator::LessEqual: op = " <= "; break;
            case BinaryOperator::Greater: op = " > "; break;
            case BinaryOperator::GreaterEqual: op = " >= "; break;
            case BinaryOperator::Equal: op = " == "; break;
            case BinaryOperator::NotEqual: op = " != "; break;
            case BinaryOperator::Add: op = " + "; break;
            case BinaryOperator::Subtract: op = " - "; break;
            case BinaryOperator::Multiply: op = " * "; break;
            case BinaryOperator::LogicalAnd: op = " && "; break;
            case BinaryOperator::LogicalOr: op = " || "; break;
            case BinaryOperator::Implication: op = " ==> "; break;
            default: op = " ? "; break;
            }
            return renderSimpleExpression(*value.left) + op +
                   renderSimpleExpression(*value.right);
          },
          [&](const IsExpr &) -> std::string { return "<is>"; },
          [&](const AwaitExpr &value) -> std::string {
            return "await " + renderSimpleExpression(*value.operand);
          },
          [&](const AccessExpr &value) -> std::string {
            return (value.access == frontend::AccessMode::Move
                        ? "move "
                        : value.access == frontend::AccessMode::Mut ? "mut "
                                                                   : "") +
                   renderSimpleExpression(*value.place);
          },
          [&](const GenericArgsExpr &) -> std::string { return "<generic>"; },
          [&](const ClosureExpr &) -> std::string { return "<closure>"; },
          [&](const StructLiteralExpr &) -> std::string { return "<struct>"; },
          [&](const IfExpr &) -> std::string { return "<if>"; },
          [&](const MatchExpr &) -> std::string { return "<match>"; },
          [&](const LoopExpr &) -> std::string { return "<loop>"; },
          [&](const TrustBlockExpr &) -> std::string { return "<trust>"; },
          [&](const BlockExpr &) -> std::string { return "<block>"; }},
      expr.node);
}

} // namespace

// __ZENO_SOURCE_LOWERING_IMPL__

namespace {

struct TypeArgValue {
  bool isConst = false;
  HirTypeId type;
  HirConstValue value;
};

std::string constValueKey(const HirConstValue &value) {
  return std::visit(
      Overloaded{
          [](const HirUnitValue &) { return std::string("unit"); },
          [](const HirNullValue &) { return std::string("null"); },
          [](bool v) { return std::string(v ? "b1" : "b0"); },
          [](std::int64_t v) { return "i" + std::to_string(v); },
          [](std::uint64_t v) { return "u" + std::to_string(v); },
          [](double v) {
            std::ostringstream out;
            out << "f" << std::hexfloat << v;
            return out.str();
          },
          [](char32_t v) {
            return "c" + std::to_string(static_cast<std::uint32_t>(v));
          },
          [](const std::string &v) { return "s" + v; }},
      value);
}

std::string argsKey(const std::vector<TypeArgValue> &args) {
  std::string key;
  for (const auto &arg : args) {
    key += std::to_string(arg.type.value);
    key += arg.isConst ? "k" : "t";
    if (arg.isConst)
      key += constValueKey(arg.value);
    key += "|";
  }
  return key;
}

std::string stableShortHash(std::string_view value) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char character : value) {
    hash ^= character;
    hash *= 1099511628211ULL;
  }
  static constexpr char kHexDigits[] = "0123456789abcdef";
  std::string result(16, '0');
  for (int index = 15; index >= 0; --index) {
    result[static_cast<std::size_t>(index)] =
        kHexDigits[static_cast<unsigned>(hash & 0xFULL)];
    hash >>= 4;
  }
  return result;
}

std::string typeKey(HirTypeId id) { return std::to_string(id.value); }

struct SpecializedDeclInfo {
  std::uint32_t symbolId = 0;
  std::string templateName;
  std::vector<TypeArgValue> args;
  bool isEnum = false;
  bool optionResultStruct = false;
};

struct MethodDeclRef {
  const frontend::FunctionDecl *function = nullptr;
  const frontend::DestroyDecl *destroy = nullptr;
  const std::vector<frontend::Annotation> *annotations = nullptr;
  std::size_t memberIndex = 0;
  std::uint32_t symbolId = 0;
};

struct ImplTemplate {
  std::uint32_t implIndex = 0;
  std::uint32_t moduleId = 0;
  std::size_t itemIndex = 0;
  const frontend::ImplDecl *declaration = nullptr;
  std::string targetKey;
  std::optional<std::uint32_t> targetSymbol;
  std::string traitName;
  std::string traitQualified;
  std::vector<std::string> implGenerics;
  std::vector<std::pair<std::string, const frontend::TypeNode *>>
      targetPatternArgs;
  std::vector<const frontend::TypeNode *> traitArgs;
  std::vector<MethodDeclRef> methods;
  bool hasDestroy = false;
};

struct FunctionExtras {
  std::string qualifiedName;
  const frontend::FunctionDecl *astFunction = nullptr;
  std::vector<FactCondition> preconditions;
  std::vector<FactCondition> ensures;
  std::vector<FactOverflowObligation> overflows;
  bool noPanic = false;
  bool pure = false;
  bool noAlloc = false;
  bool noBlock = false;
  bool total = false;
  bool isDestroy = false;
  HirTypeId returnType;
  std::vector<std::string> parameterNames;
  std::unordered_set<std::uint32_t> wrappingExpressions;
};

class ModuleLowerer {
public:
  ModuleLowerer(const PackageView &package, const LoadedModule &module,
                const FrontendCompileOptions &options)
      : package_(package), module_(module), options_(options) {
    if (!module_.ast.span.file.empty() && module_.ast.span.valid()) {
      moduleSpan_ = toSemanticSpan(module_.ast.span);
    } else {
      std::string file = module_.displayPath.empty()
                             ? module_.filePath.generic_string()
                             : module_.displayPath;
      if (file.empty())
        file = "<module>";
      moduleSpan_ = {file, {0, 1, 1}, {0, 1, 1}};
    }
    if (!moduleSpan_.valid()) {
      moduleSpan_.file = moduleSpan_.file.empty() ? "<module>" : moduleSpan_.file;
      moduleSpan_.begin = {0, 1, 1};
      moduleSpan_.end = {0, 1, 1};
    }
  }

  struct Output {
    SemanticIrModule semantic;
    MirBuildContext mirContext;
    std::vector<LoweredExampleEntry> examples;
    std::unordered_map<std::uint32_t, FunctionExtras> functionExtras;
    std::unordered_map<std::uint32_t, std::string> canonicalFunctions;
    std::unordered_map<std::uint32_t, std::string> canonicalTypes;
    std::vector<PublicApiItem> apiItems;
    std::vector<FactFunctionInput> factInputs;
    std::vector<EffectImplementationEdge> effectImplEdges;
  };

  std::vector<FactFunctionInput> buildFactInputs();

  Output run();

  const std::vector<LoweringProblem> &problems() const { return problems_; }

private:
  SourceSpan spanOf(const frontend::SourceSpan &span) const {
    if (span.valid()) {
      auto converted = toSemanticSpan(span);
      if (converted.valid())
        return converted;
    }
    return moduleSpan_;
  }

  void problem(std::string code, const SourceSpan &span, std::string message) {
    problems_.push_back({std::move(code), span, std::move(message)});
  }

  void problem(std::string code, const frontend::SourceSpan &span,
               std::string message) {
    problem(std::move(code), spanOf(span), std::move(message));
  }

  struct Scope {
    std::unordered_map<std::string, LocalBinding> bindings;
  };

  struct FnState {
    HirFunctionId function;
    HirTypeId returnType;
    HirReturnMode returnMode = HirReturnMode::Owned;
    bool hasExplicitFrom = false;
    bool isAsync = false;
    bool isConst = false;
    TemplateEnv env;
    std::uint32_t nextLocal = 0;
    std::vector<Scope> scopes;
  bool rematerializeCaptures = false;
};

  // Type arena ---------------------------------------------------------
  HirTypeId addType(const SourceSpan &span, HirTypePayload payload) {
    const HirTypeId id{static_cast<std::uint32_t>(hir_.types.size())};
    hir_.types.push_back({id, span, std::move(payload)});
    return id;
  }

  HirTypeId primitiveType(HirPrimitiveKind kind,
                          const SourceSpan &span = {}) {
    auto &cached = primitiveTypes_[static_cast<int>(kind)];
    if (cached.valid())
      return cached;
    cached = addType(span.valid() ? span : moduleSpan_,
                     HirPrimitiveType{kind});
    return cached;
  }

  HirTypeId unitType() { return primitiveType(HirPrimitiveKind::Unit); }
  HirTypeId boolType() { return primitiveType(HirPrimitiveKind::Bool); }
  HirTypeId neverType() { return primitiveType(HirPrimitiveKind::Never); }
  HirTypeId textType() { return primitiveType(HirPrimitiveKind::String); }
  HirTypeId u64Type() { return primitiveType(HirPrimitiveKind::U64); }

  HirTypeId sliceType(HirTypeId element, bool mutableSlice,
                      const SourceSpan &span) {
    const auto key = std::make_pair(element.value, mutableSlice);
    const auto found = sliceTypes_.find(key);
    if (found != sliceTypes_.end())
      return found->second;
    const auto id = addType(span, HirSliceType{element, mutableSlice});
    sliceTypes_.emplace(key, id);
    return id;
  }

  HirTypeId arrayType(HirTypeId element, std::uint64_t length,
                      const SourceSpan &span) {
    const auto key = std::make_pair(element.value, length);
    const auto found = arrayTypes_.find(key);
    if (found != arrayTypes_.end())
      return found->second;
    const auto id = addType(span, HirArrayType{element, length});
    arrayTypes_.emplace(key, id);
    return id;
  }

  HirTypeId tupleType(const std::vector<HirTypeId> &elements,
                      const SourceSpan &span) {
    std::vector<std::uint32_t> key;
    for (const auto element : elements)
      key.push_back(element.value);
    const auto found = tupleTypes_.find(key);
    if (found != tupleTypes_.end())
      return found->second;
    const auto id = addType(span, HirTupleType{elements});
    tupleTypes_.emplace(key, id);
    return id;
  }

  HirTypeId referenceType(HirTypeId referent, AccessMode access,
                          const SourceSpan &span) {
    const auto key = std::make_pair(referent.value,
                                    static_cast<std::uint32_t>(access));
    const auto found = referenceTypes_.find(key);
    if (found != referenceTypes_.end())
      return found->second;
    const auto id = addType(span, HirReferenceType{referent, access});
    referenceTypes_.emplace(key, id);
    return id;
  }

  HirTypeId functionType(const std::vector<HirTypeId> &parameters,
                         HirTypeId result, HirReturnMode returnMode,
                         bool hasExplicitFrom,
                         const std::vector<HirSourcePath> &sources,
                         const SourceSpan &span) {
    std::string key = "fn:";
    for (const auto parameter : parameters)
      key += std::to_string(parameter.value) + ",";
    key += "->" + std::to_string(result.value) + ":" +
           std::to_string(static_cast<unsigned>(returnMode)) + ":" +
           (hasExplicitFrom ? "1" : "0");
    for (const auto &source : sources) {
      key += ":s";
      if (source.self)
        key += "S";
      if (source.parameter)
        key += std::to_string(*source.parameter);
      for (const auto &segment : source.fields)
        key += "." + std::to_string(segment.declarationIndex) + segment.name;
    }
    const auto found = functionTypes_.find(key);
    if (found != functionTypes_.end())
      return found->second;
    HirFunctionType payload;
    payload.parameters = parameters;
    payload.result = result;
    payload.variadic = false;
    payload.returnMode = returnMode;
    payload.hasExplicitFrom = hasExplicitFrom;
    payload.returnSources = sources;
    const auto id = addType(span, std::move(payload));
    functionTypes_.emplace(key, id);
    return id;
  }

  // Expressions / patterns / bodies -----------------------------------
  HirExpressionId addExpression(const SourceSpan &span, HirTypeId type,
                                HirExpressionPayload payload,
                                AccessMode access = AccessMode::Read) {
    const HirExpressionId id{
        static_cast<std::uint32_t>(hir_.expressions.size())};
    hir_.expressions.push_back(
        {id, span, type, access, std::move(payload)});
    return id;
  }

  HirPatternId reservePattern(const SourceSpan &span, HirTypeId type) {
    const HirPatternId id{
        static_cast<std::uint32_t>(hir_.patterns.size())};
    hir_.patterns.push_back(
        {id, span, type, HirWildcardPattern{}});
    return id;
  }

  HirBodyId addBody(const SourceSpan &span,
                    std::vector<HirStatement> statements,
                    std::optional<HirExpressionId> tail = std::nullopt) {
    const HirBodyId id{static_cast<std::uint32_t>(hir_.bodies.size())};
    hir_.bodies.push_back({id, span, std::move(statements), tail});
    return id;
  }

  HirLiteral literalFor(const SourceSpan &span, HirTypeId type,
                        HirConstValue value) const {
    return {span, type, std::move(value)};
  }

  HirExpressionId addLiteralExpression(const SourceSpan &span, HirTypeId type,
                                       HirConstValue value) {
    HirLiteral literal = literalFor(span, type, std::move(value));
    return addExpression(span, type, HirLiteralExpression{std::move(literal)});
  }

  HirExpressionId addUnitLiteral(const SourceSpan &span) {
    return addLiteralExpression(span, unitType(), HirUnitValue{});
  }

  HirExpressionId zeroExpressionFor(const SourceSpan &span, HirTypeId type) {
    const auto *node = hir_.find(type);
    if (node != nullptr) {
      if (const auto *primitive = std::get_if<HirPrimitiveType>(&node->payload)) {
        switch (primitive->kind) {
        case HirPrimitiveKind::Unit:
          return addLiteralExpression(span, type, HirUnitValue{});
        case HirPrimitiveKind::Bool:
          return addLiteralExpression(span, type, false);
        case HirPrimitiveKind::Char:
          return addLiteralExpression(span, type, char32_t{0});
        case HirPrimitiveKind::String:
          return addLiteralExpression(span, type, std::string{});
        case HirPrimitiveKind::F32:
        case HirPrimitiveKind::F64:
          return addLiteralExpression(span, type, double{0.0});
        case HirPrimitiveKind::I8:
        case HirPrimitiveKind::I16:
        case HirPrimitiveKind::I32:
        case HirPrimitiveKind::I64:
        case HirPrimitiveKind::I128:
          return addLiteralExpression(span, type, std::int64_t{0});
        case HirPrimitiveKind::U8:
        case HirPrimitiveKind::U16:
        case HirPrimitiveKind::U32:
        case HirPrimitiveKind::U64:
        case HirPrimitiveKind::U128:
          return addLiteralExpression(span, type, std::uint64_t{0});
        case HirPrimitiveKind::Never:
          return addLiteralExpression(span, type, HirUnitValue{});
        }
      }
    }
    return addUnitLiteral(span);
  }

  // Declaration / function registries --------------------------------
  HirFunctionId addFunctionShell(const SourceSpan &span, std::string name,
                                 std::vector<HirParameter> parameters,
                                 HirTypeId returnType, std::optional<HirBodyId> body,
                                 HirAbi abi, bool isAsync, bool isExtern,
                                 bool isConst, bool isInterfaceMethod,
                                 std::vector<HirAnnotation> annotations,
                                 HirReturnMode returnMode, bool hasExplicitFrom,
                                 std::vector<HirSourcePath> returnSources,
                                 std::optional<std::string> exported = std::nullopt) {
    const HirFunctionId id{static_cast<std::uint32_t>(hir_.functions.size())};
    HirFunction function;
    function.id = id;
    function.span = span;
    function.name = std::move(name);
    function.parameters = std::move(parameters);
    function.returnType = returnType;
    function.body = body;
    function.abi = abi;
    function.isAsync = isAsync;
    function.isExtern = isExtern;
    function.isConst = isConst;
    function.exportedSymbol = std::move(exported);
    function.returnMode = returnMode;
    function.hasExplicitFrom = hasExplicitFrom;
    function.returnSources = std::move(returnSources);
    function.isInterfaceMethod = isInterfaceMethod;
    function.annotations = std::move(annotations);
    hir_.functions.push_back(std::move(function));
    return id;
  }

  std::string uniqueDeclarationName(const std::string &base) {
    auto found = declarationNames_.find(base);
    if (found == declarationNames_.end()) {
      declarationNames_.insert(base);
      return base;
    }
    for (std::uint32_t suffix = 2;; ++suffix) {
      std::string candidate = base + "$" + std::to_string(suffix);
      if (declarationNames_.insert(candidate).second)
        return candidate;
    }
  }

  std::string uniqueFunctionName(const std::string &base) {
    auto found = functionNames_.find(base);
    if (found == functionNames_.end()) {
      functionNames_.insert(base);
      return base;
    }
    for (std::uint32_t suffix = 2;; ++suffix) {
      std::string candidate = base + "#" + std::to_string(suffix);
      if (functionNames_.insert(candidate).second)
        return candidate;
    }
  }

  HirDeclarationId addDeclaration(const SourceSpan &span, std::string name,
                                  HirDeclarationPayload payload,
                                  bool keepName = true) {
    const HirDeclarationId id{
        static_cast<std::uint32_t>(hir_.declarations.size())};
    hir_.declarations.push_back(
        {id, span, keepName ? name : uniqueDeclarationName(name),
         std::move(payload)});
    return id;
  }

  std::optional<const frontend::RecordDecl *>
  recordDeclForSymbol(std::uint32_t symbolId) const {
    const auto *sym = package_.symbol(symbolId);
    const auto *item = itemForSymbol(symbolId);
    if (sym == nullptr || item == nullptr)
      return std::nullopt;
    if (const auto *record = std::get_if<frontend::RecordDecl>(&item->declaration))
      return record;
    return std::nullopt;
  }

  std::optional<const frontend::EnumDecl *>
  enumDeclForSymbol(std::uint32_t symbolId) const {
    const auto *item = itemForSymbol(symbolId);
    if (item == nullptr)
      return std::nullopt;
    if (const auto *enumeration = std::get_if<frontend::EnumDecl>(&item->declaration))
      return enumeration;
    return std::nullopt;
  }

  const frontend::Item *itemForSymbol(std::uint32_t symbolId) const {
    const auto *sym = package_.symbol(symbolId);
    if (sym == nullptr)
      return nullptr;
    return package_.itemFor(*sym);
  }

  // Resolution helpers ------------------------------------------------
  std::optional<std::uint32_t> moduleIdOfSymbol(std::uint32_t symbolId) const {
    const auto *sym = package_.symbol(symbolId);
    return sym == nullptr ? std::nullopt
                          : std::optional<std::uint32_t>(sym->moduleId);
  }

  std::optional<std::uint32_t>
  resolveTopLevelName(std::uint32_t moduleId, std::string_view name) const {
    if (scopeModuleOverride_)
      moduleId = *scopeModuleOverride_;
    if (const auto scoped = package_.scopedSymbol(moduleId, name))
      return scoped;
    if (const auto top = package_.topLevelSymbol(moduleId, name))
      return top;
    if (!scopeModuleOverride_ && moduleId != module_.id) {
      if (const auto topCurrent = package_.topLevelSymbol(module_.id, name))
        return topCurrent;
    }
    return package_.globalTopLevel(name);
  }

  struct PathResolution {
    std::optional<std::uint32_t> symbolId;
    std::optional<std::uint32_t> moduleId;
    bool isModule = false;
  };

  PathResolution
  resolvePath(std::uint32_t moduleId,
              const std::vector<frontend::Identifier> &path) const {
    PathResolution result;
    if (path.empty())
      return result;
    if (path.size() == 1) {
      result.symbolId = resolveTopLevelName(moduleId, path[0].name);
      return result;
    }
    const auto first = resolveTopLevelName(moduleId, path[0].name);
    if (first) {
      const auto *sym = package_.symbol(*first);
      if (sym != nullptr &&
          (sym->kind == ResolvedSymbolKind::Module ||
           sym->kind == ResolvedSymbolKind::Composition)) {
        std::optional<std::uint32_t> targetModule;
        if (sym->kind == ResolvedSymbolKind::Module) {
          targetModule = package_.moduleForAlias(*first);
          if (!targetModule)
            targetModule = sym->moduleId;
        }
        if (targetModule) {
          if (path.size() == 2) {
            result.symbolId = package_.topLevelSymbol(*targetModule, path[1].name);
            result.moduleId = targetModule;
            return result;
          }
          // Nested module path, e.g. package.module.symbol.
          if (const auto nested = package_.moduleByPath(
                  path[0].name + "." + path[1].name)) {
            if (path.size() == 3) {
              result.symbolId = package_.topLevelSymbol(*nested, path[2].name);
              result.moduleId = nested;
              return result;
            }
          }
        }
      }
    }
    // Check if the prefix names a module by path.
    std::string prefix;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
      if (!prefix.empty())
        prefix += ".";
      prefix += path[i].name;
      if (const auto mod = package_.moduleByPath(prefix)) {
        if (i + 2 == path.size()) {
          result.symbolId = package_.topLevelSymbol(*mod, path[i + 1].name);
          result.moduleId = mod;
          if (result.symbolId)
            return result;
        } else if (i + 2 < path.size()) {
          std::string nestedPath = prefix + "." + path[i + 1].name;
          if (const auto nested = package_.moduleByPath(nestedPath)) {
            if (i + 3 == path.size()) {
              result.symbolId =
                  package_.topLevelSymbol(*nested, path[i + 2].name);
              result.moduleId = nested;
              if (result.symbolId)
                return result;
            }
          }
        }
      }
    }
    return result;
  }

  std::optional<std::uint32_t> preludeSymbol(std::string_view name) const {
    if (const auto global = package_.globalTopLevel(name))
      return global;
    return package_.builtinSymbolByName(name);
  }

  // Type lowering -----------------------------------------------------
  std::optional<HirTypeId>
  lookupNamedSymbolType(std::uint32_t symbolId,
                        const frontend::NamedType &named,
                        const TemplateEnv &env, const SourceSpan &span);

  std::optional<HirTypeId> lowerNamedType(const frontend::NamedType &named,
                                          const TemplateEnv &env,
                                          const SourceSpan &span);

  std::vector<HirGenericArgument> genericArgsForType(HirTypeId type) const;
  std::vector<HirGenericArgument>
  genericArgsForDeclInfo(const SpecializedDeclInfo &info) const;

  HirTypeId lowerType(const frontend::TypeNode &node, const TemplateEnv &env,
                      const SourceSpan &fallback);

  HirTypeId lowerType(const frontend::TypeNode *node, const TemplateEnv &env,
                      const SourceSpan &fallback) {
    if (node == nullptr)
      return unitType();
    return lowerType(*node, env, fallback);
  }

  std::vector<TypeArgValue>
  lowerGenericArguments(const std::vector<frontend::GenericArgument> &arguments,
                        const std::vector<frontend::GenericParameter> *parameters,
                        TemplateEnv &env, const SourceSpan &span);

  void fillDefaultTypeArguments(
      const std::vector<frontend::GenericParameter> &parameters,
      std::vector<TypeArgValue> &args, TemplateEnv &env,
      const SourceSpan &span);

  TemplateEnv buildEnvFor(
      const std::vector<frontend::GenericParameter> &parameters,
      const std::vector<TypeArgValue> &args, const SourceSpan &span);

  HirTypeId instantiateStructOrEnum(std::uint32_t symbolId,
                                    std::vector<TypeArgValue> args,
                                    const SourceSpan &span);

  HirTypeId namedSpecializedType(std::uint32_t symbolId,
                                 const std::vector<TypeArgValue> &args,
                                 const SourceSpan &span) {
    return instantiateStructOrEnum(symbolId, args, span);
  }

  // Annotations -------------------------------------------------------
  std::vector<HirAnnotation>
  lowerAnnotations(const std::vector<frontend::Annotation> &annotations);

  HirAnnotationKind annotationKindForName(std::string_view name) const;

  // Patterns ----------------------------------------------------------
  HirPatternId lowerPattern(const frontend::Pattern &pattern,
                            HirTypeId expected, FnState &state,
                            bool bindNames = true);

  // Expressions -------------------------------------------------------
  HirTypeId expectedOr(const std::optional<HirTypeId> &expected,
                       HirTypeId fallback) const {
    return expected ? *expected : fallback;
  }

  ExprResult lowerExpression(const frontend::Expr &expression,
                             std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerLiteralExpression(const frontend::Literal &literal,
                                    std::optional<HirTypeId> expected,
                                    const SourceSpan &span);

  ExprResult lowerStringLiteral(const frontend::StringLiteralExpr &value,
                                const SourceSpan &span, FnState &state);

  ExprResult lowerArrayLiteral(const frontend::ArrayExpr &value,
                               const SourceSpan &span,
                               std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerCallExpression(const frontend::CallExpr &value,
                                 const frontend::Expr &expression,
                                 std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerFieldExpression(const frontend::FieldExpr &value,
                                  const frontend::Expr &expression,
                                  std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerIndexExpression(const frontend::IndexExpr &value,
                                  const frontend::Expr &expression,
                                  std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerBinaryExpression(const frontend::BinaryExpr &value,
                                   const frontend::Expr &expression,
                                   std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerUnaryExpression(const frontend::UnaryExpr &value,
                                  const frontend::Expr &expression,
                                  std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerTryExpression(const frontend::TryExpr &value,
                                const frontend::Expr &expression,
                                std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerStructLiteral(const frontend::StructLiteralExpr &value,
                                const frontend::Expr &expression,
                                std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerClosure(const frontend::ClosureExpr &value,
                          const frontend::Expr &expression,
                          std::optional<HirTypeId> expected, FnState &state);
  bool expressionIsLocalFree(HirExpressionId id,
                             std::unordered_set<std::uint32_t> &visited) const;

  ExprResult lowerIfExpression(const frontend::IfExpr &value,
                               const frontend::Expr &expression,
                               std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerMatchExpression(const frontend::MatchExpr &value,
                                  const frontend::Expr &expression,
                                  std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerAwaitExpression(const frontend::AwaitExpr &value,
                                  const frontend::Expr &expression,
                                  std::optional<HirTypeId> expected, FnState &state);

  ExprResult lowerBlockExpression(const frontend::Block &block,
                                  const frontend::Expr &expression,
                                  std::optional<HirTypeId> expected, FnState &state);

  // Blocks / statements ----------------------------------------------
  HirBodyId lowerBlock(const frontend::Block &block,
                       std::optional<HirTypeId> tailExpected, FnState &state,
                       bool wantsTail);

  void lowerStatement(const frontend::Statement &statement, FnState &state,
                      std::vector<HirStatement> &out);

  void lowerBlockStatements(const frontend::Block &block, FnState &state,
                            std::vector<HirStatement> &out,
                            std::optional<HirTypeId> tailExpected,
                            bool wantsTail,
                            std::optional<HirExpressionId> &tail);

  // Function / module construction ------------------------------------
  struct PendingBody {
    HirFunctionId functionId;
    HirBodyId bodyId;
    const frontend::Block *block = nullptr;
    const frontend::FunctionDecl *decl = nullptr;
    const frontend::ExampleDecl *example = nullptr;
    TemplateEnv env;
    bool isDestroy = false;
    HirTypeId selfType;
    std::optional<std::uint32_t> scopeModule;
  };

  struct PendingConst {
    HirDeclarationId declaration;
    const frontend::TypeNode *type = nullptr;
    const frontend::Expr *value = nullptr;
    const frontend::TypeAliasDecl *alias = nullptr;
    const frontend::RecordDecl *record = nullptr;
    const frontend::EnumDecl *enumeration = nullptr;
    HirTypeId declaredType;
    bool hasDeclaredType = false;
  };

  struct ImplMethodInfo {
    std::uint32_t implIndex = 0;
    std::size_t memberIndex = 0;
    const frontend::FunctionDecl *function = nullptr;
    const frontend::DestroyDecl *destroy = nullptr;
    HirFunctionId functionId;
    std::string targetKey;
    std::string traitName;
    std::vector<std::string> implGenerics;
    std::vector<std::pair<std::string, const frontend::TypeNode *>> targetPatternArgs;
    std::optional<std::uint32_t> targetSymbol;
  };

  struct ResolvedCallable {
    HirFunctionId functionId;
    std::vector<HirTypeId> parameterTypes;
    std::vector<AccessMode> parameterAccesses;
    std::vector<bool> parameterIsSelf;
    std::vector<std::string> parameterNames;
    HirTypeId returnType;
    bool hasSelf = false;
    TemplateEnv env;
  };

  void collectImplTemplates();
  void registerRootDeclarations();
  void registerRootFunctionShells();
  void lowerRootConstInitializers();
  void lowerPendingBodies();
  void validateConstContexts();
  void registerExamples();
  void buildRootImports();

  std::optional<HirParameter> lowerParameter(const frontend::Parameter &parameter,
                                             HirTypeId selfType,
                                             const TemplateEnv &env,
                                             FnState &state,
                                             const SourceSpan &span);

  std::vector<HirParameter>
  lowerParameters(const frontend::FunctionSignature &signature,
                  HirTypeId selfType, const TemplateEnv &env, FnState &state,
                  const SourceSpan &span);

  HirReturnMode returnModeOf(const frontend::ReturnType &returnType,
                             HirTypeId loweredReturnType) const {
    if (returnType.isMutable)
      return HirReturnMode::MutableBorrow;
    if (!returnType.from.empty() &&
        !hirTypeContainsView(hir_, loweredReturnType))
      return HirReturnMode::SharedBorrow;
    return HirReturnMode::Owned;
  }

  std::vector<HirSourcePath>
  lowerReturnSources(const frontend::ReturnType &returnType,
                     const frontend::FunctionSignature &signature,
                     const TemplateEnv &env, const SourceSpan &span);

  std::vector<HirAnnotation>
  lowerSignatureAnnotations(const frontend::FunctionDecl &decl);

  HirFunctionId registerFunctionShell(const frontend::FunctionDecl &decl,
                                      std::uint32_t symbolId,
                                      const std::string &name,
                                      HirTypeId selfType,
                                      const TemplateEnv &env,
                                      std::optional<std::uint32_t> overrideReturn,
                                      std::optional<std::vector<std::string>> overrideParamNames,
                                      const SourceSpan &span);

  void lowerFunctionBody(const PendingBody &body);

  // Root method resolution -------------------------------------------
  std::optional<HirTypeId> projectedInnerType(HirTypeId type) const {
    return hirProjectedValueType(hir_, type, nullptr);
  }

  std::optional<HirTypeId> projectedFieldType(HirTypeId type,
                                              const std::string &name,
                                              std::uint32_t *declarationIndex) const {
    if (auto inner = projectedInnerType(type)) {
      const auto *node = hir_.find(*inner);
      if (const auto *named = node == nullptr ? nullptr : std::get_if<HirNamedType>(&node->payload)) {
        const auto *decl = hir_.find(named->declaration);
        if (decl != nullptr) {
          if (const auto *structure = std::get_if<HirStructDeclaration>(&decl->payload)) {
            if (name == "value") {
              *declarationIndex = 0;
              return inner;
            }
            for (const auto &field : structure->fields) {
              if (field.name == name) {
                *declarationIndex = field.index;
                return field.type;
              }
            }
          }
        }
      }
    }
    return std::nullopt;
  }

  std::optional<LocalBinding> lookupLocal(const FnState &state,
                                          std::string_view name) const {
    for (auto it = state.scopes.rbegin(); it != state.scopes.rend(); ++it) {
      const auto found = it->bindings.find(std::string(name));
      if (found != it->bindings.end())
        return found->second;
    }
    return std::nullopt;
  }

  HirFunctionId ensureExternalFunction(const frontend::FunctionDecl &decl,
                                       const TemplateEnv &env,
                                       HirTypeId selfType,
                                       const std::string &qualifiedName,
                                       const std::string &nameSeed,
                                       bool isInterfaceMethod,
                                       std::optional<std::uint32_t> implIndex,
                                       std::optional<std::size_t> memberIndex,
                                       std::optional<std::uint32_t> ownerModule = std::nullopt);

  HirFunctionId ensureFunctionDefinition(
      const frontend::FunctionDecl &decl, const TemplateEnv &env,
      HirTypeId selfType, const std::string &qualifiedName,
      const std::string &nameSeed, bool isInterfaceMethod,
      std::optional<std::uint32_t> implIndex,
      std::optional<std::size_t> memberIndex,
      std::optional<std::uint32_t> ownerModule,
      const std::vector<frontend::Annotation> *annotations);

  struct MethodPlan {
    const ImplTemplate *impl = nullptr;
    const MethodDeclRef *method = nullptr;
    TemplateEnv env;
    std::vector<std::string> genericNames;
    std::vector<bool> genericIsConst;
    HirTypeId selfType;
    std::vector<std::optional<ExprResult>> preLoweredArgs;
  };

  std::optional<MethodPlan>
  planMethodCall(const ImplTemplate &impl, const MethodDeclRef &method,
                 std::optional<HirTypeId> receiverType,
                 std::optional<std::uint32_t> baseSymbolId,
                 const frontend::CallExpr &call, bool isStatic,
                 std::optional<HirTypeId> expected, FnState &state,
                 const SourceSpan &span);

  std::optional<std::pair<std::string, std::vector<TypeArgValue>>>
  receiverKeyAndArgs(HirTypeId type);

  void bindImplGenerics(const ImplTemplate &impl, HirTypeId receiverType,
                        TemplateEnv &env, const SourceSpan &span);

  std::optional<HirTypeId>
  genericBoundFunctionType(const frontend::GenericParameter &parameter,
                           const TemplateEnv &env,
                           const std::unordered_set<std::string> &genericNames,
                           const SourceSpan &span);
  void inferGenericBoundInference(
      const frontend::GenericParameter &parameter, HirTypeId concreteType,
      TemplateEnv &env, const std::unordered_set<std::string> &genericNames,
      const SourceSpan &span);
  void inferGenericEnv(const frontend::TypeNode &pattern, HirTypeId concrete,
                       TemplateEnv &env,
                       const std::unordered_set<std::string> &genericNames,
                       const SourceSpan &span);

  std::optional<HirTypeId> peekExpressionType(const frontend::Expr &expr,
                                              const FnState &state);

  std::optional<ResolvedCallable> callableForPlan(MethodPlan &plan,
                                                  const SourceSpan &span);

  std::optional<HirTypeId> lowerGenericParamType(
      const frontend::TypeNode &node, TemplateEnv &env,
      std::optional<HirTypeId> expected, const frontend::Expr *argExpr,
      FnState &state, const SourceSpan &span, ExprResult *preLowered);

  std::optional<ResolvedCallable> callableFromFunction(HirFunctionId id) const;

  void finalizePlanEnv(MethodPlan &plan, const SourceSpan &span);

  HirFunctionId ensurePlanFunction(MethodPlan &plan,
                                   const std::string &qualifiedName,
                                   const std::string &nameSeed,
                                   const SourceSpan &span);

  std::string envKey(const TemplateEnv &env) const {
    std::string key;
    for (const auto &[name, type] : env.types)
      key += name + "=" + std::to_string(type.value) + ";";
    for (const auto &[name, value] : env.consts)
      key += name + "=k" + constValueKey(value.value) + ";";
    return key;
  }

  std::string modulePathText() const;
  std::string moduleLocalSymbolName(const std::string &base) const;
  std::string canonicalTypeKey(HirTypeId type) const;
  std::string canonicalTypeKeyRecursive(
      HirTypeId type, std::unordered_set<std::uint32_t> &active) const;
  std::string canonicalEnvKey(const TemplateEnv &env, bool includeSelf) const;
  std::string specializationSuffix(const TemplateEnv &env) const;
  std::string implMethodQualifiedName(const ImplTemplate &impl,
                                      const std::string &methodName) const;

  const SpecializedDeclInfo *declInfo(HirDeclarationId id) const {
    const auto found = declInfos_.find(id.value);
    return found == declInfos_.end() ? nullptr : &found->second;
  }

  std::optional<std::string> templateNameOfType(HirTypeId type) const {
    const auto *node = hir_.find(type);
    if (node == nullptr)
      return std::nullopt;
    if (const auto *named = std::get_if<HirNamedType>(&node->payload)) {
      if (const auto *info = declInfo(named->declaration))
        return info->templateName;
    }
    return std::nullopt;
  }

  std::optional<HirDeclarationId> declarationOfType(HirTypeId type) const {
    const auto *node = hir_.find(type);
    if (node == nullptr)
      return std::nullopt;
    if (const auto *named = std::get_if<HirNamedType>(&node->payload))
      return named->declaration;
    return std::nullopt;
  }

  std::optional<HirTypeId> enumTypeArg(HirTypeId type, std::size_t index) const {
    const auto *node = hir_.find(type);
    if (node == nullptr)
      return std::nullopt;
    const auto *named = std::get_if<HirNamedType>(&node->payload);
    if (named == nullptr)
      return std::nullopt;
    const auto *info = declInfo(named->declaration);
    if (info == nullptr || index >= info->args.size())
      return std::nullopt;
    if (info->args[index].isConst)
      return std::nullopt;
    return info->args[index].type;
  }

  std::optional<std::uint32_t> enumVariantIndex(const SpecializedDeclInfo &info,
                                                std::string_view name) const {
    if (!info.isEnum)
      return std::nullopt;
    const auto *item = itemForSymbol(info.symbolId);
    if (item == nullptr)
      return std::nullopt;
    const auto *enumeration =
        std::get_if<frontend::EnumDecl>(&item->declaration);
    if (enumeration == nullptr)
      return std::nullopt;
    for (std::size_t i = 0; i < enumeration->variants.size(); ++i)
      if (enumeration->variants[i].name.name == name)
        return static_cast<std::uint32_t>(i);
    return std::nullopt;
  }

  std::optional<HirFunctionId> errorFromMethod(HirTypeId targetType,
                                               HirTypeId errorType);

  // Synthetic helpers ------------------------------------------------
  struct SyntheticHelper {
    HirFunctionId function;
    HirTypeId parameterType;
    HirTypeId returnType;
  };

  HirFunctionId syntheticFunction(const std::string &name,
                                  const std::vector<HirTypeId> &parameterTypes,
                                  HirTypeId returnType, const SourceSpan &span,
                                  HirReturnMode returnMode = HirReturnMode::Owned,
                                  bool hasExplicitFrom = false,
                                  std::vector<HirSourcePath> sources = {});

  HirFunctionId arrayLiteralHelper(HirTypeId elementType, std::uint64_t count,
                                   const SourceSpan &span);

  HirFunctionId tryHelper(const std::string &kind, HirTypeId containerType,
                          HirTypeId returnType, const SourceSpan &span);

  HirFunctionId tupleGetHelper(HirTypeId tupleType, std::uint32_t index,
                               HirTypeId elementType, const SourceSpan &span,
                               bool owned = false);

  HirFunctionId tupleExtractHelper(HirTypeId tupleType, std::uint32_t index,
                                   HirTypeId elementType,
                                   const SourceSpan &span);

  HirExpressionId makePayloadExtract(HirTypeId enumType,
                                     std::uint32_t variantIndex,
                                     std::uint32_t fieldIndex,
                                     HirTypeId fieldType,
                                     HirExpressionId baseExpr,
                                     const SourceSpan &span);

  HirExpressionId makeVariantPredicate(HirTypeId enumType,
                                       std::uint32_t variantIndex,
                                       HirExpressionId baseExpr,
                                       const SourceSpan &span);

  std::optional<std::uint32_t>
  variantIndexForPattern(HirTypeId expectedType,
                         const frontend::Pattern &pattern) const;

  HirExpressionId makePrimitiveCast(HirTypeId sourceType, HirTypeId targetType,
                                    HirExpressionId operand,
                                    const SourceSpan &span);
  HirFunctionId textByteAtHelper(const SourceSpan &span);
  HirFunctionId ensureTextCmpFunction(const SourceSpan &span);
  HirTypeId orderingEnumType(const SourceSpan &span);
  HirExpressionId buildPrimitiveCompare(HirExpressionId lhs,
                                        HirExpressionId rhs,
                                        HirTypeId operandType,
                                        const SourceSpan &span);
  HirExpressionId lowerCharFromU32(HirExpressionId code,
                                   const SourceSpan &span);
  HirTypeId dynInterfaceType(const std::string &interfaceName,
                             const SourceSpan &span);
  std::optional<std::string> dynInterfaceName(HirTypeId type) const;
  ExprResult dynWrapExpression(const ExprResult &value, HirTypeId dynType,
                               const SourceSpan &span, FnState &state);
  std::optional<ExprResult>
  callMethodByType(const ExprResult &receiver, const std::string &methodName,
                   const std::vector<ExprResult> &arguments, FnState &state,
                   const SourceSpan &span);
  std::optional<ExprResult>
  callStaticMethodByType(HirTypeId receiverType,
                         const std::string &methodName,
                         const std::vector<ExprResult> &arguments,
                         FnState &state, const SourceSpan &span);
  ExprResult lowerStringTruncateInline(const ExprResult &receiver,
                                       const ExprResult &newLength,
                                       FnState &state,
                                       const SourceSpan &span);

  void extractPatternBindings(const frontend::Pattern &pattern,
                              HirTypeId expectedType, HirExpressionId baseExpr,
                              FnState &state, const SourceSpan &span,
                              std::vector<HirStatement> &statements);

  HirFunctionId forHelper(const std::string &kind, HirTypeId iteratorType,
                          HirTypeId returnType, const SourceSpan &span);

  HirFunctionId lenHelper(HirTypeId containerType, const SourceSpan &span);
  HirFunctionId textCmpFunction_{};
  HirFunctionId textByteAtFunction_{};
  std::unordered_map<std::uint32_t, HirTypeId> tableKeyTypes_;
  std::uint32_t nextConstLocal_ = 1000000;
  std::unordered_map<std::string, HirTypeId> dynTypes_;

  ExprResult makeVariantConstructor(HirTypeId enumType,
                                    std::uint32_t variantIndex,
                                    std::vector<HirExpressionId> arguments,
                                    const SourceSpan &span);

  ExprResult makeConstructorForSymbol(std::uint32_t symbolId,
                                      std::uint32_t variantIndex,
                                      const std::vector<frontend::ExprPtr> &argExprs,
                                      std::optional<HirTypeId> expected,
                                      FnState &state, const SourceSpan &span);

  HirTypeId makeOptionOrResultSpecialization(std::string_view templateName,
                                             const std::vector<TypeArgValue> &args,
                                             const SourceSpan &span);

  std::optional<std::uint32_t> builtinEnumSymbol(std::string_view name) const {
    return package_.builtinSymbolByName(name);
  }

  void lowerConstOrStatic(const frontend::Item &item, std::uint32_t symbolId);
  std::optional<HirDeclarationId>
  materializeConstSymbol(std::uint32_t symbolId, const SourceSpan &span);
  void lowerTypeAliasDecl(const frontend::Item &item, std::uint32_t symbolId);
  void lowerInterfaceDecl(const frontend::Item &item, std::uint32_t symbolId);

  ExprResult lowerTypedArrayElements(const frontend::ArrayExpr &value,
                                     const SourceSpan &span,
                                     HirTypeId elementType,
                                     const SourceSpan &fallback, FnState &state);

  ExprResult makeTryPropagationValue(HirTypeId sourceType,
                                     HirExpressionId sourceExpr,
                                     const frontend::Expr &expression,
                                     FnState &state, const SourceSpan &span);

  ExprResult makeNoneForReturnType(HirTypeId returnType, const SourceSpan &span);

  // Fact contract parsing --------------------------------------------
  std::optional<FactTerm> parseContractTerm(const frontend::Expr &expr) const;
  std::vector<FactCondition>
  parseContractConditions(const frontend::Expr &expr) const;
  void parseContractAnnotations(
      const std::vector<frontend::Annotation> &annotations,
      const frontend::FunctionDecl *decl, FunctionExtras &extras);

  const PackageView &package_;
  const LoadedModule &module_;
  const FrontendCompileOptions &options_;
  SourceSpan moduleSpan_;

  HirModule hir_;
  MirModule mir_;
  std::vector<LoweringProblem> problems_;

  std::map<int, HirTypeId> primitiveTypes_;
  std::map<std::pair<std::uint32_t, bool>, HirTypeId> sliceTypes_;
  std::map<std::pair<std::uint32_t, std::uint64_t>, HirTypeId> arrayTypes_;
  std::map<std::vector<std::uint32_t>, HirTypeId> tupleTypes_;
  std::map<std::pair<std::uint32_t, std::uint32_t>, HirTypeId> referenceTypes_;
  std::map<std::string, HirTypeId> functionTypes_;
  std::map<std::pair<std::uint32_t, std::string>, HirTypeId> namedTypes_;
  std::unordered_map<std::uint32_t, SpecializedDeclInfo> declInfos_;
  std::set<std::string> declarationNames_;
  std::set<std::string> functionNames_;

  std::unordered_map<std::string, const frontend::CompositionDecl *>
      compositions_;
  std::vector<ImplTemplate> implTemplates_;
  std::unordered_map<std::uint32_t, HirFunctionId> symbolFunctions_;
  std::unordered_map<std::uint32_t, HirTypeId> symbolStructTypes_;
  std::unordered_map<std::uint32_t, HirDeclarationId> symbolConstDecls_;
  std::unordered_map<std::uint32_t, HirTypeId> symbolConstTypes_;
  std::unordered_map<std::string, HirFunctionId> specializedFunctions_;
  std::unordered_map<std::string, HirFunctionId> syntheticFunctions_;
  std::unordered_map<std::string, HirFunctionId> arrayLitHelpers_;
  std::unordered_map<std::string, HirFunctionId> tupleGetHelpers_;
  std::unordered_map<std::string, HirFunctionId> forHelpers_;
  std::map<std::pair<std::uint32_t, std::size_t>, ImplMethodInfo>
      implMethodInfos_;
  std::unordered_map<std::string, HirFunctionId> implMethodFunctions_;
  std::unordered_map<std::uint32_t, HirFunctionId> interfaceMethodFunctions_;
  std::unordered_map<std::uint32_t, HirFunctionId> exampleFunctions_;
  std::unordered_map<std::uint32_t, HirFunctionId> destroyFunctions_;
  std::unordered_map<std::string, HirFunctionId>
      methodSymbolFunctions_; // symbolId:name

  std::vector<PendingBody> pendingBodies_;
  std::vector<PendingConst> pendingConsts_;
  std::unordered_map<std::uint32_t, FunctionExtras> functionExtras_;
  std::unordered_map<std::uint32_t, std::string> canonicalFunctions_;
  std::unordered_map<std::uint32_t, std::string> canonicalTypes_;
  std::vector<LoweredExampleEntry> examples_;
  std::unordered_map<std::uint32_t, std::string> syntheticHelperKinds_;
  std::vector<PublicApiItem> apiItems_;
  MirBuildContext mirContext_;

  FnState *currentFn_ = nullptr;
  const frontend::FunctionDecl *currentDecl_ = nullptr;
  std::uint32_t syntheticCounter_ = 0;
  std::vector<HirExpressionId> constInitializers_;
  // Temporary scope override used while lowering declaration fragments owned by
  // another module (field types, imported constants). Without it a type such
  // as HirConstKind declared in hir.zn fails to resolve when HirConstValue is
  // instantiated from mir.zn.
  std::optional<std::uint32_t> scopeModuleOverride_;
  std::unordered_map<std::uint32_t, HirDeclarationId> externalConstDecls_;
  std::unordered_set<std::uint32_t> materializingConsts_;

  friend struct ModuleLowererAccess;
};

} // namespace

// __ZENO_SOURCE_LOWERING_IMPL2__

namespace {

HirAnnotationKind annotationKindByName(std::string_view name) {
  if (name == "Pure")
    return HirAnnotationKind::Pure;
  if (name == "NoAlloc")
    return HirAnnotationKind::NoAlloc;
  if (name == "NoBlock")
    return HirAnnotationKind::NoBlock;
  if (name == "NoPanic")
    return HirAnnotationKind::NoPanic;
  if (name == "Total")
    return HirAnnotationKind::Total;
  if (name == "May")
    return HirAnnotationKind::May;
  if (name == "Requires")
    return HirAnnotationKind::Requires;
  if (name == "Ensures")
    return HirAnnotationKind::Ensures;
  if (name == "Derive")
    return HirAnnotationKind::Derive;
  if (name == "Inline")
    return HirAnnotationKind::Inline;
  if (name == "Cold")
    return HirAnnotationKind::Cold;
  if (name == "Layout")
    return HirAnnotationKind::Layout;
  if (name == "Export")
    return HirAnnotationKind::Export;
  if (name == "Abi")
    return HirAnnotationKind::Abi;
  if (name == "Deprecated")
    return HirAnnotationKind::Deprecated;
  return HirAnnotationKind::Unknown;
}

std::string_view primitiveName(HirPrimitiveKind kind) {
  switch (kind) {
  case HirPrimitiveKind::Unit: return "Unit";
  case HirPrimitiveKind::Bool: return "Bool";
  case HirPrimitiveKind::Char: return "Char";
  case HirPrimitiveKind::I8: return "I8";
  case HirPrimitiveKind::I16: return "I16";
  case HirPrimitiveKind::I32: return "I32";
  case HirPrimitiveKind::I64: return "I64";
  case HirPrimitiveKind::I128: return "I128";
  case HirPrimitiveKind::U8: return "U8";
  case HirPrimitiveKind::U16: return "U16";
  case HirPrimitiveKind::U32: return "U32";
  case HirPrimitiveKind::U64: return "U64";
  case HirPrimitiveKind::U128: return "U128";
  case HirPrimitiveKind::F32: return "F32";
  case HirPrimitiveKind::F64: return "F64";
  case HirPrimitiveKind::String: return "Text";
  case HirPrimitiveKind::Never: return "Never";
  }
  return "Unit";
}

std::uint64_t constValueAsU64(const HirConstValue &value) {
  if (const auto *u = std::get_if<std::uint64_t>(&value))
    return *u;
  if (const auto *i = std::get_if<std::int64_t>(&value))
    return static_cast<std::uint64_t>(*i);
  if (const auto *b = std::get_if<bool>(&value))
    return *b ? 1 : 0;
  if (const auto *c = std::get_if<char32_t>(&value))
    return static_cast<std::uint32_t>(*c);
  return 0;
}

} // namespace

std::vector<HirAnnotation>
ModuleLowerer::lowerAnnotations(const std::vector<frontend::Annotation> &annotations) {
  std::vector<HirAnnotation> result;
  std::function<void(const frontend::Annotation &, int)> expand =
      [&](const frontend::Annotation &annotation, int depth) {
        if (depth > 16)
          return;
        const auto composed = compositions_.find(annotation.name.name);
        if (composed != compositions_.end() && composed->second != nullptr) {
          for (const auto &inner : composed->second->annotations)
            expand(inner, depth + 1);
          return;
        }
        HirAnnotation converted;
        converted.kind = annotationKindForName(annotation.name.name);
        converted.name = annotation.name.name;
        converted.span = spanOf(annotation.span);
        for (const auto &argument : annotation.arguments) {
          if (argument == nullptr)
            continue;
          if (const auto *name = std::get_if<NameExpr>(&argument->node)) {
            converted.arguments.push_back(name->name.name);
          } else {
            converted.arguments.push_back(renderSimpleExpression(*argument));
          }
        }
        result.push_back(std::move(converted));
      };
  for (const auto &annotation : annotations)
    expand(annotation, 0);
  return result;
}

HirAnnotationKind
ModuleLowerer::annotationKindForName(std::string_view name) const {
  return annotationKindByName(name);
}

void ModuleLowerer::fillDefaultTypeArguments(
    const std::vector<frontend::GenericParameter> &parameters,
    std::vector<TypeArgValue> &args, TemplateEnv &env,
    const SourceSpan &span) {
  for (std::size_t i = 0; i < parameters.size(); ++i) {
    const auto &parameter = parameters[i];
    if (i < args.size()) {
      if (parameter.kind == GenericParameter::Kind::Type &&
          !args[i].isConst) {
        env.types[parameter.name.name] = args[i].type;
      } else if (parameter.kind == GenericParameter::Kind::Const &&
                 args[i].isConst) {
        env.consts[parameter.name.name] = {args[i].type, args[i].value};
      } else if (parameter.kind == GenericParameter::Kind::Type) {
        env.types[parameter.name.name] = args[i].type;
      } else {
        env.consts[parameter.name.name] = {args[i].type, args[i].value};
      }
      continue;
    }
    TypeArgValue added;
    if (parameter.kind == GenericParameter::Kind::Type) {
      added.isConst = false;
      if (parameter.defaultType) {
        added.type = lowerType(*parameter.defaultType, env, span);
      } else {
        added.type = unitType();
      }
      env.types[parameter.name.name] = added.type;
    } else {
      added.isConst = true;
      added.type = parameter.constType
                       ? lowerType(*parameter.constType, env, span)
                       : u64Type();
      added.value = HirConstValue{std::uint64_t{0}};
      env.consts[parameter.name.name] = {added.type, added.value};
    }
    args.push_back(added);
  }
}

std::vector<TypeArgValue> ModuleLowerer::lowerGenericArguments(
    const std::vector<frontend::GenericArgument> &arguments,
    const std::vector<frontend::GenericParameter> *parameters,
    TemplateEnv &env, const SourceSpan &span) {
  std::vector<TypeArgValue> result;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const auto &argument = arguments[i];
    const frontend::GenericParameter *parameter =
        parameters != nullptr && i < parameters->size() ? &(*parameters)[i]
                                                        : nullptr;
    const bool wantsConst =
        parameter != nullptr &&
        parameter->kind == GenericParameter::Kind::Const;
    TypeArgValue value;
    if (argument.kind == GenericArgument::Kind::Literal) {
      value.isConst = true;
      HirTypeId constType = u64Type();
      if (parameter != nullptr && parameter->constType)
        constType = lowerType(*parameter->constType, env, span);
      if (argument.literal.kind == Literal::Kind::Integer) {
        const auto *node = hir_.find(constType);
        const auto *primitive =
            node == nullptr ? nullptr
                            : std::get_if<HirPrimitiveType>(&node->payload);
        if (primitive != nullptr && isSignedIntegerKind(primitive->kind))
          value.value = HirConstValue{
              static_cast<std::int64_t>(argument.literal.integerValue)};
        else
          value.value = HirConstValue{
              static_cast<std::uint64_t>(argument.literal.integerValue)};
      } else if (argument.literal.kind == Literal::Kind::Boolean) {
        value.value = HirConstValue{argument.literal.boolValue};
      } else if (argument.literal.kind == Literal::Kind::Character) {
        value.value = HirConstValue{argument.literal.charValue};
      }
      value.type = constType;
    } else if (argument.kind == GenericArgument::Kind::ConstExpression) {
      value.isConst = true;
      HirTypeId constType = u64Type();
      if (parameter != nullptr && parameter->constType)
        constType = lowerType(*parameter->constType, env, span);
      std::int64_t number = 0;
      if (argument.expression != nullptr) {
        if (const auto *literal = std::get_if<LiteralExpr>(&argument.expression->node)) {
          number = static_cast<std::int64_t>(literal->literal.integerValue);
        }
      }
      value.type = constType;
      value.value = HirConstValue{static_cast<std::uint64_t>(number)};
    } else if (argument.kind == GenericArgument::Kind::Type &&
               wantsConst) {
      value.isConst = true;
      HirTypeId constType = u64Type();
      if (parameter != nullptr && parameter->constType)
        constType = lowerType(*parameter->constType, env, span);
      value.type = constType;
      value.value = HirConstValue{std::uint64_t{0}};
      if (argument.type &&
          std::holds_alternative<NamedType>(argument.type->node)) {
        const auto &named = std::get<NamedType>(argument.type->node);
        if (named.path.size() == 1) {
          const auto found = env.consts.find(named.path[0].name);
          if (found != env.consts.end())
            value.value = found->second.value;
        }
      }
    } else if (argument.kind == GenericArgument::Kind::Type &&
               argument.type != nullptr) {
      value.isConst = false;
      // `N` in a const-parameter position can be parsed as a type argument.
      if (parameter == nullptr) {
        const auto &named = std::get_if<NamedType>(&argument.type->node);
        if (named != nullptr && named->path.size() == 1) {
          const auto found = env.consts.find(named->path[0].name);
          if (found != env.consts.end()) {
            value.isConst = true;
            value.type = found->second.type;
            value.value = found->second.value;
            result.push_back(value);
            continue;
          }
        }
      }
      value.type = lowerType(*argument.type, env, span);
    } else {
      value.isConst = false;
      value.type = unitType();
    }
    result.push_back(value);
  }
  return result;
}

HirTypeId ModuleLowerer::instantiateStructOrEnum(
    std::uint32_t symbolId, std::vector<TypeArgValue> args,
    const SourceSpan &span) {
  const auto *symbol = package_.symbol(symbolId);
  if (symbol == nullptr) {
    problem("E0201", span, "unresolved type symbol");
    return unitType();
  }
  const auto *item = package_.itemFor(*symbol);
  if (item == nullptr) {
    problem("E0201", span, "type symbol has no declaration item");
    return unitType();
  }
  struct ScopeOverrideGuard {
    ModuleLowerer *self;
    std::optional<std::uint32_t> saved;
    ~ScopeOverrideGuard() { self->scopeModuleOverride_ = saved; }
  } scopeGuard{this, scopeModuleOverride_};
  if (symbol->moduleId != module_.id)
    scopeModuleOverride_ = symbol->moduleId;
  const frontend::RecordDecl *record =
      std::get_if<frontend::RecordDecl>(&item->declaration);
  const frontend::EnumDecl *enumeration =
      std::get_if<frontend::EnumDecl>(&item->declaration);
  if (record == nullptr && enumeration == nullptr) {
    problem("E0301", span, "symbol is not a struct or enum");
    return unitType();
  }
  const std::vector<frontend::GenericParameter> &parameters =
      record != nullptr ? record->generics : enumeration->generics;
  if (args.size() > parameters.size()) {
    args.resize(parameters.size());
  }
  TemplateEnv env;
  fillDefaultTypeArguments(parameters, args, env, span);
  const std::string key =
      std::to_string(symbolId) + "|" + argsKey(args);
  const auto cached = namedTypes_.find({symbolId, argsKey(args)});
  if (cached != namedTypes_.end())
    return cached->second;

  const std::uint32_t declIndex =
      static_cast<std::uint32_t>(hir_.declarations.size());
  const HirDeclarationId declId{declIndex};
  const std::string baseName = symbol->name;
  const bool optionResultByName =
      baseName == "Option" || baseName == "Result";
  const auto role = symbol->builtinRole;
  const bool keepGenericMetadata =
      optionResultByName || role == HirBuiltinTypeRole::Box ||
      role == HirBuiltinTypeRole::Shared ||
      role == HirBuiltinTypeRole::Mutex ||
      role == HirBuiltinTypeRole::MutexGuard ||
      role == HirBuiltinTypeRole::Vec ||
      role == HirBuiltinTypeRole::Buffer ||
      role == HirBuiltinTypeRole::Map ||
      role == HirBuiltinTypeRole::String || baseName == "ThreadHandle";
  // Option/Result must keep the leaf name visible to LLVM's tagged-enum
  // classifier (`leafName` truncates at `$mono$`), while other specialized
  // aggregates get unique declaration names.
  std::string declName = uniqueDeclarationName(
      (optionResultByName ? baseName + "$mono$" : baseName + "$") +
      std::to_string(declIndex));
  HirDeclarationPayload placeholder =
      record != nullptr ? HirDeclarationPayload{HirStructDeclaration{}}
                        : HirDeclarationPayload{HirEnumDeclaration{}};
  hir_.declarations.push_back(
      {declId, span, declName, std::move(placeholder)});
  SpecializedDeclInfo info;
  info.symbolId = symbolId;
  info.templateName = symbol->name;
  info.args = args;
  const bool optionOrResultEnum =
      enumeration != nullptr &&
      (symbol->name == "Option" || symbol->name == "Result");
  bool optionResultHasViewPayload = false;
  if (optionOrResultEnum) {
    for (const auto &arg : args) {
      if (!arg.isConst && queryHirTypeFacts(hir_, arg.type).view !=
                              HirViewKind::None) {
        optionResultHasViewPayload = true;
        break;
      }
    }
  }
  info.isEnum = enumeration != nullptr && !optionResultHasViewPayload;
  info.optionResultStruct = optionOrResultEnum && optionResultHasViewPayload;
  std::vector<HirGenericArgument> typeArguments;
  if (keepGenericMetadata) {
    for (const auto &arg : args) {
      if (arg.isConst)
        typeArguments.push_back(HirConstGenericArgument{arg.type, arg.value});
      else
        typeArguments.push_back(HirTypeGenericArgument{arg.type});
    }
  }
  const HirTypeId typeId =
      addType(span, HirNamedType{declId, typeArguments});
  namedTypes_.emplace(std::make_pair(symbolId, argsKey(args)), typeId);
  declInfos_.emplace(declId.value, info);
  if (symbol->name == "Option")
    mirContext_.enumKinds[declId.value] = MirEnumTemplateKind::Option;
  else if (symbol->name == "Result")
    mirContext_.enumKinds[declId.value] = MirEnumTemplateKind::Result;
  canonicalTypes_.emplace(typeId.value,
                          symbol->qualifiedName.empty() ? symbol->name
                                                        : symbol->qualifiedName);

  auto buildGenericParameters =
      [&](const std::vector<frontend::GenericParameter> &source) {
        std::vector<HirGenericParameter> result;
        if (!keepGenericMetadata)
          return result;
        for (const auto &parameter : source) {
          HirGenericParameter converted;
          converted.span = parameter.span.valid() ? spanOf(parameter.span)
                                                  : span;
          converted.name = parameter.name.name;
          converted.kind = parameter.kind == GenericParameter::Kind::Const
                               ? HirGenericParameterKind::Const
                               : HirGenericParameterKind::Type;
          if (parameter.kind == GenericParameter::Kind::Const) {
            converted.type = parameter.constType
                                 ? lowerType(*parameter.constType, env, span)
                                 : u64Type();
          }
          result.push_back(std::move(converted));
        }
        return result;
      };
  if (record != nullptr) {
    HirStructDeclaration declaration;
    declaration.genericParameters = buildGenericParameters(parameters);
    HirViewKind sourceView = record->view == ViewKind::Shared
                                 ? HirViewKind::Shared
                                 : record->view == ViewKind::Mutable
                                       ? HirViewKind::Exclusive
                                       : HirViewKind::None;
    HirViewKind argumentView = HirViewKind::None;
    bool allCopy = true;
    if (!keepGenericMetadata) {
      for (const auto &arg : args) {
        if (arg.isConst)
          continue;
        const auto facts = queryHirTypeFacts(hir_, arg.type);
        argumentView = mergeViewKinds(argumentView, facts.view);
        if (!facts.copy)
          allCopy = false;
      }
    }
    declaration.viewKind = mergeViewKinds(sourceView, argumentView);
    if (declaration.viewKind == HirViewKind::Guard ||
        declaration.viewKind == HirViewKind::Exclusive)
      allCopy = false;
    declaration.isCopy = record->isCopy && allCopy;
    declaration.builtinRole = symbol->builtinRole;
    declaration.autoProjectValue =
        symbol->builtinRole == HirBuiltinTypeRole::Box ||
        symbol->builtinRole == HirBuiltinTypeRole::Shared ||
        symbol->builtinRole == HirBuiltinTypeRole::MutexGuard;
    declaration.annotations = lowerAnnotations(item->annotations);
    for (std::size_t index = 0; index < record->fields.size(); ++index) {
      const auto &field = record->fields[index];
      HirFieldDeclaration converted;
      converted.span = spanOf(field.span);
      converted.name = field.name.name;
      converted.type = lowerType(field.type.get(), env, converted.span);
      converted.index = static_cast<std::uint32_t>(index);
      declaration.fields.push_back(std::move(converted));
    }
    hir_.declarations[declIndex].payload = std::move(declaration);
  } else if (info.optionResultStruct) {
    // View payloads cannot be stored in a HIR enum (frozen view placement
    // check). Option/Result with view payloads therefore use the opaque
    // builtin-role struct form; non-view instantiations remain real enums so
    // constructors and pattern matching lower to structured MIR aggregates.
    HirStructDeclaration declaration;
    declaration.genericParameters = buildGenericParameters(parameters);
    declaration.viewKind = HirViewKind::None;
    declaration.isCopy = false;
    declaration.builtinRole = symbol->name == "Option"
                                  ? HirBuiltinTypeRole::Option
                                  : HirBuiltinTypeRole::Result;
    declaration.annotations = lowerAnnotations(item->annotations);
    hir_.declarations[declIndex].payload = std::move(declaration);
  } else {
    HirEnumDeclaration declaration;
    declaration.genericParameters = buildGenericParameters(parameters);
    declaration.isCopy = enumeration->isCopy;
    if (optionOrResultEnum) {
      bool allCopy = true;
      for (const auto &arg : args) {
        if (!arg.isConst &&
            !queryHirTypeFacts(hir_, arg.type).copy) {
          allCopy = false;
          break;
        }
      }
      declaration.isCopy = allCopy;
    } else if (!args.empty()) {
      bool allCopy = enumeration->isCopy;
      for (const auto &arg : args) {
        if (!arg.isConst && !queryHirTypeFacts(hir_, arg.type).copy) {
          allCopy = false;
          break;
        }
      }
      declaration.isCopy = allCopy;
    }
    declaration.annotations = lowerAnnotations(item->annotations);
    for (std::size_t variantIndex = 0;
         variantIndex < enumeration->variants.size(); ++variantIndex) {
      const auto &variant = enumeration->variants[variantIndex];
      HirEnumVariantDeclaration converted;
      converted.span = spanOf(variant.span);
      converted.name = variant.name.name;
      converted.discriminant = static_cast<std::uint32_t>(variantIndex);
      if (variant.payloadKind == EnumVariant::PayloadKind::Positional) {
        for (std::size_t index = 0; index < variant.positional.size(); ++index) {
          const auto *typeNode = variant.positional[index].get();
          HirFieldDeclaration field;
          field.span = typeNode != nullptr ? spanOf(typeNode->span)
                                           : converted.span;
          field.name = "value" + std::to_string(index);
          field.type = lowerType(typeNode, env, field.span);
          field.index = static_cast<std::uint32_t>(index);
          converted.fields.push_back(std::move(field));
        }
      } else {
        for (std::size_t index = 0; index < variant.fields.size(); ++index) {
          const auto &field = variant.fields[index];
          HirFieldDeclaration convertedField;
          convertedField.span = spanOf(field.span);
          convertedField.name = field.name.name;
          convertedField.type =
              lowerType(field.type.get(), env, convertedField.span);
          convertedField.index = static_cast<std::uint32_t>(index);
          converted.fields.push_back(std::move(convertedField));
        }
      }
      declaration.variants.push_back(std::move(converted));
    }
    hir_.declarations[declIndex].payload = std::move(declaration);
  }
  return typeId;
}

std::optional<HirTypeId>
ModuleLowerer::lookupNamedSymbolType(std::uint32_t symbolId,
                                     const frontend::NamedType &named,
                                     const TemplateEnv &env,
                                     const SourceSpan &span) {
  const auto *symbol = package_.symbol(symbolId);
  const auto *item = package_.itemForSymbolId(symbolId);
  if (symbol == nullptr || item == nullptr)
    return std::nullopt;
  const std::vector<frontend::GenericParameter> *parameters = nullptr;
  if (const auto *record = std::get_if<frontend::RecordDecl>(&item->declaration))
    parameters = &record->generics;
  else if (const auto *enumeration =
               std::get_if<frontend::EnumDecl>(&item->declaration))
    parameters = &enumeration->generics;
  else if (const auto *alias =
               std::get_if<frontend::TypeAliasDecl>(&item->declaration))
    parameters = &alias->generics;

  TemplateEnv localEnv = env;
  // Generic argument type nodes are written at the use site and must resolve
  // in the current scope, before switching to the declaration's owning module
  // for default arguments and alias/field lowering.
  auto args = lowerGenericArguments(named.arguments, parameters, localEnv, span);
  struct ScopeOverrideGuard {
    ModuleLowerer *self;
    std::optional<std::uint32_t> saved;
    ~ScopeOverrideGuard() { self->scopeModuleOverride_ = saved; }
  } scopeGuard{this, scopeModuleOverride_};
  if (symbol->moduleId != module_.id)
    scopeModuleOverride_ = symbol->moduleId;
  if (parameters != nullptr && args.size() < parameters->size())
    fillDefaultTypeArguments(*parameters, args, localEnv, span);

  if (const auto *alias = std::get_if<frontend::TypeAliasDecl>(&item->declaration)) {
    return lowerType(*alias->type, localEnv, span);
  }
  return instantiateStructOrEnum(symbolId, std::move(args), span);
}

std::optional<HirDeclarationId>
ModuleLowerer::materializeConstSymbol(std::uint32_t symbolId,
                                      const SourceSpan &span) {
  if (const auto found = symbolConstDecls_.find(symbolId);
      found != symbolConstDecls_.end())
    return found->second;
  if (const auto found = externalConstDecls_.find(symbolId);
      found != externalConstDecls_.end())
    return found->second;
  const auto *symbol = package_.symbol(symbolId);
  if (symbol == nullptr || symbol->kind != ResolvedSymbolKind::Constant)
    return std::nullopt;
  const auto *item = package_.itemFor(*symbol);
  if (item == nullptr)
    return std::nullopt;
  const auto *constant =
      std::get_if<frontend::ConstantDecl>(&item->declaration);
  if (constant == nullptr)
    return std::nullopt;
  if (!materializingConsts_.insert(symbolId).second)
    return std::nullopt;
  const std::optional<std::uint32_t> savedScope = scopeModuleOverride_;
  scopeModuleOverride_ = symbol->moduleId;
  FnState state;
  // Const initializers are inlined into arbitrary functions at MIR lowering;
  // reserve a disjoint local-id range so they never collide with function
  // parameter/user locals.
  state.nextLocal = nextConstLocal_;
  state.scopes.push_back({});
  std::optional<HirTypeId> declared;
  if (constant->type != nullptr)
    declared = lowerType(*constant->type, state.env, span);
  ExprResult value;
  if (constant->value != nullptr) {
    value = lowerExpression(*constant->value, declared, state);
  } else {
    const HirTypeId fallback = declared.value_or(unitType());
    value = {zeroExpressionFor(span, fallback), fallback};
  }
  nextConstLocal_ = std::max(nextConstLocal_, state.nextLocal);
  const HirTypeId type = declared.value_or(value.type);
  const HirDeclarationId declarationId = addDeclaration(
      spanOf(constant->span), uniqueDeclarationName(constant->name.name),
      HirConstDeclaration{type, value.id});
  externalConstDecls_.emplace(symbolId, declarationId);
  symbolConstTypes_[symbolId] = type;
  scopeModuleOverride_ = savedScope;
  materializingConsts_.erase(symbolId);
  return declarationId;
}

std::optional<HirTypeId>
ModuleLowerer::lowerNamedType(const frontend::NamedType &named,
                              const TemplateEnv &env, const SourceSpan &span) {
  if (named.path.empty())
    return std::nullopt;
  if (named.path.size() == 1) {
    const std::string &name = named.path[0].name;
    if (const auto found = env.types.find(name); found != env.types.end())
      return found->second;
    if (const auto primitive = primitiveKindForName(name)) {
      if (*primitive == HirPrimitiveKind::String)
        return textType();
      return primitiveType(*primitive);
    }
    if (name == "Text")
      return textType();
    if (name == "Bytes")
      return sliceType(primitiveType(HirPrimitiveKind::U8), false, span);
    if (name == "MutBytes")
      return sliceType(primitiveType(HirPrimitiveKind::U8), true, span);
    if (name == "Buffer") {
      const auto vecSymbol = preludeSymbol("Vec");
      if (vecSymbol) {
        const auto *item = package_.itemForSymbolId(*vecSymbol);
        const std::vector<frontend::GenericParameter> *parameters = nullptr;
        if (item != nullptr) {
          if (const auto *record =
                  std::get_if<frontend::RecordDecl>(&item->declaration))
            parameters = &record->generics;
        }
        std::vector<TypeArgValue> args;
        TypeArgValue element;
        element.type = primitiveType(HirPrimitiveKind::U8);
        args.push_back(element);
        TemplateEnv local = env;
        if (parameters != nullptr)
          fillDefaultTypeArguments(*parameters, args, local, span);
        return instantiateStructOrEnum(*vecSymbol, std::move(args), span);
      }
    }
  }
  const auto resolved = resolvePath(module_.id, named.path);
  std::optional<std::uint32_t> symbolId = resolved.symbolId;
  if (!symbolId && named.path.size() == 1) {
    if (const auto fallback = preludeSymbol(named.path[0].name))
      symbolId = fallback;
  }
  if (!symbolId) {
    if (true) {
      }
    problem("E0201", span,
            "unresolved type name: " +
                renderSimpleExpression(frontend::Expr{
                    named.path[0].span, NameExpr{named.path[0]}}));
    return std::nullopt;
  }
  const auto *symbol = package_.symbol(*symbolId);
  if (symbol == nullptr)
    return std::nullopt;
  const std::string &baseName = symbol->name;
  const std::uint32_t symbolCount =
      static_cast<std::uint32_t>(named.arguments.size());
  const auto *item = package_.itemForSymbolId(*symbolId);
  const frontend::TypeAliasDecl *alias = nullptr;
  const frontend::RecordDecl *record = nullptr;
  const frontend::EnumDecl *enumeration = nullptr;
  if (item != nullptr) {
    if (const auto *value = std::get_if<frontend::TypeAliasDecl>(&item->declaration))
      alias = value;
    else if (const auto *value = std::get_if<frontend::RecordDecl>(&item->declaration))
      record = value;
    else if (const auto *value = std::get_if<frontend::EnumDecl>(&item->declaration))
      enumeration = value;
  }
  const auto role = symbol->builtinRole;
  if (role == HirBuiltinTypeRole::Text || baseName == "Text")
    return textType();
  if (role == HirBuiltinTypeRole::Slice || baseName == "Slice") {
    TemplateEnv local = env;
    const std::vector<frontend::GenericParameter> *dummy =
        record != nullptr ? &record->generics : nullptr;
    auto args = lowerGenericArguments(named.arguments, dummy, local, span);
    if (args.empty()) {
      TypeArgValue fallback;
      fallback.type = unitType();
      args.push_back(fallback);
    }
    return sliceType(args[0].type, false, span);
  }
  if (role == HirBuiltinTypeRole::MutSlice || baseName == "MutSlice") {
    TemplateEnv local = env;
    const std::vector<frontend::GenericParameter> *dummy =
        record != nullptr ? &record->generics : nullptr;
    auto args = lowerGenericArguments(named.arguments, dummy, local, span);
    if (args.empty()) {
      TypeArgValue fallback;
      fallback.type = unitType();
      args.push_back(fallback);
    }
    return sliceType(args[0].type, true, span);
  }
  if (baseName == "Array" &&
      (record != nullptr || symbol->moduleId != module_.id)) {
    TemplateEnv local = env;
    const std::vector<frontend::GenericParameter> *params =
        record != nullptr ? &record->generics : nullptr;
    auto args = lowerGenericArguments(named.arguments, params, local, span);
    HirTypeId element = unitType();
    std::uint64_t length = 0;
    if (!args.empty()) {
      element = args[0].type;
      if (args.size() > 1 && args[1].isConst)
        length = constValueAsU64(args[1].value);
    }
    return arrayType(element, length, span);
  }
  if (baseName == "Table") {
    TemplateEnv local = env;
    const std::vector<frontend::GenericParameter> *params =
        record != nullptr ? &record->generics : nullptr;
    auto args = lowerGenericArguments(named.arguments, params, local, span);
    HirTypeId keyType = !args.empty() ? args[0].type : unitType();
    HirTypeId valueType = args.size() > 1 ? args[1].type : unitType();
    std::uint64_t count = 0;
    const auto keyDecl = declarationOfType(keyType);
    const auto *keyInfo = keyDecl ? declInfo(*keyDecl) : nullptr;
    if (keyDecl && keyInfo != nullptr && keyInfo->isEnum) {
      const auto *enumDecl = hir_.find(*keyDecl);
      if (enumDecl != nullptr) {
        if (const auto *enumeration =
                std::get_if<HirEnumDeclaration>(&enumDecl->payload))
          count = enumeration->variants.size();
      }
    }
    const HirTypeId tableType = arrayType(valueType, count, span);
    tableKeyTypes_[tableType.value] = keyType;
    return tableType;
  }
  if (alias != nullptr) {
    TemplateEnv local = env;
    auto args = lowerGenericArguments(named.arguments, &alias->generics,
                                      local, span);
    fillDefaultTypeArguments(alias->generics, args, local, span);
    return lowerType(*alias->type, local, span);
  }
  // `Self` and named interfaces that cannot be represented directly.
  if (symbol->kind == ResolvedSymbolKind::Interface) {
    problem("E0301", span, "dyn interface type is not supported in this context");
    return unitType();
  }
  return lookupNamedSymbolType(*symbolId, named, env, span);
}

HirTypeId ModuleLowerer::lowerType(const frontend::TypeNode &node,
                                   const TemplateEnv &env,
                                   const SourceSpan &fallback) {
  const SourceSpan span = node.span.valid() ? spanOf(node.span) : fallback;
  return std::visit(
      Overloaded{
          [&](const InvalidType &) -> HirTypeId {
            problem("E0301", span, "invalid type syntax");
            return unitType();
          },
          [&](const NamedType &named) -> HirTypeId {
            if (auto type = lowerNamedType(named, env, span))
              return *type;
            return unitType();
          },
          [&](const DynType &dyn) -> HirTypeId {
            if (dyn.named.path.empty()) {
              problem("E0301", span, "dyn type has no interface name");
              return unitType();
            }
            return dynInterfaceType(dyn.named.path.back().name, span);
          },
          [&](const TupleType &tuple) -> HirTypeId {
            if (tuple.elements.empty())
              return unitType();
            std::vector<HirTypeId> elements;
            for (const auto &element : tuple.elements)
              elements.push_back(lowerType(element.get(), env, span));
            return tupleType(elements, span);
          },
          [&](const FunctionType &function) -> HirTypeId {
            std::vector<HirTypeId> parameters;
            for (const auto &parameter : function.parameters)
              parameters.push_back(lowerType(parameter.type.get(), env, span));
            HirTypeId result = unitType();
            HirReturnMode mode = HirReturnMode::Owned;
            bool explicitFrom = false;
            std::vector<HirSourcePath> sources;
            if (function.returnType) {
              result = lowerType(function.returnType->type.get(), env, span);
              mode = returnModeOf(*function.returnType, result);
              explicitFrom = !function.returnType->from.empty();
              for (const auto &source : function.returnType->from) {
                HirSourcePath path;
                path.span = span;
                bool matched = false;
                for (std::size_t i = 0; i < source.segments.size(); ++i) {
                  const auto &segment = source.segments[i];
                  if (i == 0) {
                    path.self = segment.name == "self";
                    for (std::size_t p = 0;
                         p < function.parameters.size(); ++p) {
                      const auto &parameter = function.parameters[p];
                      if (parameter.name &&
                          parameter.name->name == segment.name) {
                        path.parameter = static_cast<std::uint32_t>(p);
                        matched = true;
                        break;
                      }
                    }
                    if (path.self) {
                      for (std::size_t p = 0;
                           p < function.parameters.size(); ++p) {
                        if (function.parameters[p].type &&
                            function.parameters[p].name &&
                            function.parameters[p].name->name == "self") {
                          path.parameter = static_cast<std::uint32_t>(p);
                          break;
                        }
                      }
                      matched = true;
                    }
                  } else {
                    path.fields.push_back(
                        {segment.name, static_cast<std::uint32_t>(i)});
                  }
                }
                (void)matched;
                sources.push_back(std::move(path));
              }
            }
            return functionType(parameters, result, mode, explicitFrom,
                                sources, span);
          }},
      node.node);
}

// __ZENO_SOURCE_LOWERING_IMPL3__

HirFunctionId ModuleLowerer::syntheticFunction(
    const std::string &name, const std::vector<HirTypeId> &parameterTypes,
    HirTypeId returnType, const SourceSpan &span, HirReturnMode returnMode,
    bool hasExplicitFrom, std::vector<HirSourcePath> sources) {
  std::vector<HirParameter> parameters;
  for (std::size_t i = 0; i < parameterTypes.size(); ++i) {
    const HirPatternId patternId =
        reservePattern(span, parameterTypes[i]);
    hir_.patterns.back().payload = HirBindingPattern{
        "arg" + std::to_string(i), HirBindingMode::Value, std::nullopt,
        static_cast<std::uint32_t>(i)};
    HirParameter parameter;
    parameter.span = span;
    parameter.local = static_cast<std::uint32_t>(i);
    parameter.pattern = patternId;
    parameter.type = parameterTypes[i];
    parameter.access =
        returnMode == HirReturnMode::MutableBorrow && i == 0
            ? AccessMode::Write
            : AccessMode::Read;
    parameters.push_back(parameter);
  }
  const std::string localName = moduleLocalSymbolName(name);
  const HirFunctionId id = addFunctionShell(
      span, uniqueFunctionName(localName), std::move(parameters), returnType,
      std::nullopt, HirAbi::Zeno, false, true, false, false, {}, returnMode,
      hasExplicitFrom, std::move(sources));
  canonicalFunctions_[id.value] = localName;
  return id;
}

HirFunctionId ModuleLowerer::arrayLiteralHelper(HirTypeId elementType,
                                                std::uint64_t count,
                                                const SourceSpan &span) {
  const std::string key =
      std::to_string(elementType.value) + ":" + std::to_string(count);
  const auto found = arrayLitHelpers_.find(key);
  if (found != arrayLitHelpers_.end())
    return found->second;
  std::vector<HirTypeId> params(static_cast<std::size_t>(count), elementType);
  const HirTypeId arrayTypeId =
      arrayType(elementType, count, span);
  const HirFunctionId function = syntheticFunction(
      "__zeno_array_lit_" + std::to_string(syntheticCounter_++), params,
      arrayTypeId, span);
  arrayLitHelpers_[key] = function;
  return function;
}

HirFunctionId ModuleLowerer::tryHelper(const std::string &kind,
                                       HirTypeId containerType,
                                       HirTypeId returnType,
                                       const SourceSpan &span) {
  return syntheticFunction(
      "__zeno_try_" + kind + "_" + std::to_string(syntheticCounter_++),
      {containerType}, returnType, span);
}

HirFunctionId ModuleLowerer::tupleGetHelper(HirTypeId tupleTypeId,
                                            std::uint32_t index,
                                            HirTypeId elementType,
                                            const SourceSpan &span,
                                            bool owned) {
  const std::string key = std::to_string(tupleTypeId.value) + ":" +
                          std::to_string(index) + (owned ? ":o" : ":b");
  const auto found = tupleGetHelpers_.find(key);
  if (found != tupleGetHelpers_.end())
    return found->second;
  const std::string helperName =
      std::string("__zeno_tuple_get_") + (owned ? "o" : "b") +
      std::to_string(index) + "_" + std::to_string(syntheticCounter_++);
  HirFunctionId function;
  if (owned) {
    function = syntheticFunction(helperName, {tupleTypeId}, elementType, span,
                                 HirReturnMode::Owned, false, {});
  } else {
    std::vector<HirSourcePath> sources;
    HirSourcePath path;
    path.parameter = 0;
    path.span = span;
    sources.push_back(path);
    function = syntheticFunction(helperName, {tupleTypeId}, elementType, span,
                                 HirReturnMode::SharedBorrow, true,
                                 std::move(sources));
  }
  tupleGetHelpers_[key] = function;
  return function;
}

HirFunctionId ModuleLowerer::tupleExtractHelper(HirTypeId tupleTypeId,
                                                 std::uint32_t index,
                                                 HirTypeId elementType,
                                                 const SourceSpan &span) {
  const std::string key = "ex:" + std::to_string(tupleTypeId.value) + ":" +
                          std::to_string(index);
  if (const auto found = tupleGetHelpers_.find(key);
      found != tupleGetHelpers_.end())
    return found->second;
  const std::string helperName =
      "__zeno_tuple_extract_" + std::to_string(index) + "_" +
      std::to_string(syntheticCounter_++);
  const HirFunctionId id = syntheticFunction(
      helperName, {tupleTypeId}, elementType, span, HirReturnMode::Owned,
      false, {});
  tupleGetHelpers_[key] = id;
  return id;
}

HirExpressionId ModuleLowerer::makePayloadExtract(
    HirTypeId enumType, std::uint32_t variantIndex, std::uint32_t fieldIndex,
    HirTypeId fieldType, HirExpressionId baseExpr, const SourceSpan &span) {
  const std::string helperName =
      "__zeno_payload_" + std::to_string(variantIndex) + "_" +
      std::to_string(fieldIndex) + "_" +
      std::to_string(syntheticCounter_++);
  const HirFunctionId helper = syntheticFunction(
      helperName, {enumType}, fieldType, span, HirReturnMode::Owned, false,
      {});
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = {baseExpr};
  return addExpression(span, fieldType, std::move(call));
}

HirExpressionId ModuleLowerer::makeVariantPredicate(
    HirTypeId enumType, std::uint32_t variantIndex,
    HirExpressionId baseExpr, const SourceSpan &span) {
  const std::string helperName =
      "__zeno_is_variant_" + std::to_string(variantIndex) + "_" +
      std::to_string(syntheticCounter_++);
  const HirFunctionId helper =
      syntheticFunction(helperName, {enumType}, boolType(), span);
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = {baseExpr};
  return addExpression(span, boolType(), std::move(call));
}

std::optional<std::uint32_t> ModuleLowerer::variantIndexForPattern(
    HirTypeId expectedType, const frontend::Pattern &pattern) const {
  const auto *path = std::get_if<PathPattern>(&pattern.node);
  if (path == nullptr)
    return std::nullopt;
  const auto decl = declarationOfType(expectedType);
  const auto *info = decl ? declInfo(*decl) : nullptr;
  if (info == nullptr)
    return std::nullopt;
  const std::string variantName =
      path->path.empty() ? std::string() : path->path.back().name;
  if (info->isEnum)
    return enumVariantIndex(*info, variantName);
  if (info->optionResultStruct) {
    if (info->templateName == "Option")
      return variantName == "Some" ? std::optional<std::uint32_t>(0)
                                   : std::optional<std::uint32_t>(1);
    return variantName == "Ok" ? std::optional<std::uint32_t>(0)
                               : std::optional<std::uint32_t>(1);
  }
  return std::nullopt;
}

void ModuleLowerer::extractPatternBindings(
    const frontend::Pattern &pattern, HirTypeId expectedType,
    HirExpressionId baseExpr, FnState &state, const SourceSpan &span,
    std::vector<HirStatement> &statements) {
  if (std::holds_alternative<WildcardPattern>(pattern.node))
    return;
  if (const auto *binding = std::get_if<BindingPattern>(&pattern.node)) {
    const std::uint32_t local = state.nextLocal++;
    const HirPatternId patternId = reservePattern(span, expectedType);
    hir_.patterns[patternId.value].payload = HirBindingPattern{
        binding->name.name, HirBindingMode::Value, std::nullopt, local};
    HirLetStatement let;
    let.pattern = patternId;
    let.initializer = baseExpr;
    let.mutableBinding = false;
    statements.push_back({span, std::move(let)});
    if (!state.scopes.empty())
      state.scopes.back().bindings[binding->name.name] =
          LocalBinding{local, expectedType};
    return;
  }
  if (const auto *tuple = std::get_if<TuplePattern>(&pattern.node)) {
    const auto *typeNode = hir_.find(expectedType);
    const auto *tupleType =
        typeNode == nullptr
            ? nullptr
            : std::get_if<HirTupleType>(&typeNode->payload);
    for (std::size_t i = 0; i < tuple->elements.size(); ++i) {
      if (!tuple->elements[i] ||
          std::holds_alternative<WildcardPattern>(
              tuple->elements[i]->node))
        continue;
      const HirTypeId elementType =
          tupleType != nullptr && i < tupleType->elements.size()
              ? tupleType->elements[i]
              : unitType();
      const HirFunctionId getter = tupleExtractHelper(
          expectedType, static_cast<std::uint32_t>(i), elementType, span);
      HirCallExpression call;
      call.target = HirDirectCallTarget{getter};
      call.arguments = {baseExpr};
      const HirExpressionId elementExpr =
          addExpression(span, elementType, std::move(call));
      extractPatternBindings(*tuple->elements[i], elementType, elementExpr,
                             state, span, statements);
    }
    return;
  }
  if (const auto *orPattern = std::get_if<OrPattern>(&pattern.node)) {
    if (!orPattern->alternatives.empty() &&
        orPattern->alternatives.front() != nullptr)
      extractPatternBindings(*orPattern->alternatives.front(), expectedType,
                             baseExpr, state, span, statements);
    return;
  }
  if (const auto *path = std::get_if<PathPattern>(&pattern.node)) {
    const auto decl = declarationOfType(expectedType);
    const auto *info = decl ? declInfo(*decl) : nullptr;
    const auto *declaration = decl ? hir_.find(*decl) : nullptr;
    if (info != nullptr && info->isEnum) {
      const auto *enumeration =
          declaration == nullptr
              ? nullptr
              : std::get_if<HirEnumDeclaration>(&declaration->payload);
      if (enumeration == nullptr)
        return;
      const std::string variantName =
          path->path.empty() ? std::string() : path->path.back().name;
      const auto variantIndex = enumVariantIndex(*info, variantName);
      if (!variantIndex || *variantIndex >= enumeration->variants.size())
        return;
      const auto &variant = enumeration->variants[*variantIndex];
      for (std::size_t i = 0; i < path->positional.size() &&
                             i < variant.fields.size();
           ++i) {
        if (!path->positional[i] ||
            std::holds_alternative<WildcardPattern>(
                path->positional[i]->node))
          continue;
        const auto &field = variant.fields[i];
        const HirExpressionId payload = makePayloadExtract(
            expectedType, *variantIndex, field.index, field.type, baseExpr,
            span);
        extractPatternBindings(*path->positional[i], field.type, payload,
                               state, span, statements);
      }
      for (const auto &fieldPattern : path->fields) {
        const HirFieldDeclaration *declared = nullptr;
        for (const auto &field : variant.fields)
          if (field.name == fieldPattern.name.name) {
            declared = &field;
            break;
          }
        if (declared == nullptr)
          continue;
        if (fieldPattern.pattern &&
            std::holds_alternative<WildcardPattern>(
                fieldPattern.pattern->node))
          continue;
        const HirExpressionId payload = makePayloadExtract(
            expectedType, *variantIndex, declared->index, declared->type,
            baseExpr, span);
        if (fieldPattern.pattern) {
          extractPatternBindings(*fieldPattern.pattern, declared->type,
                                 payload, state, span, statements);
        } else {
          BindingPattern shorthand;
          shorthand.name = fieldPattern.name;
          frontend::Pattern synthetic;
          synthetic.node = shorthand;
          extractPatternBindings(synthetic, declared->type, payload, state,
                                 span, statements);
        }
      }
      return;
    }
    if (info != nullptr && info->optionResultStruct) {
      const std::string variantName =
          path->path.empty() ? std::string() : path->path.back().name;
      const bool isOption = info->templateName == "Option";
      const std::uint32_t variantIndex =
          (isOption ? (variantName == "Some" ? 0U : 1U)
                    : (variantName == "Ok" ? 0U : 1U));
      const std::size_t argIndex = isOption ? 0 : variantIndex;
      const HirTypeId payloadType =
          argIndex < info->args.size() ? info->args[argIndex].type
                                       : unitType();
      if (variantIndex == 0 || (!isOption && variantIndex == 1)) {
        for (std::size_t i = 0; i < path->positional.size(); ++i) {
          if (!path->positional[i] ||
              std::holds_alternative<WildcardPattern>(
                  path->positional[i]->node))
            continue;
          const HirExpressionId payload = makePayloadExtract(
              expectedType, variantIndex, 0, payloadType, baseExpr, span);
          extractPatternBindings(*path->positional[i], payloadType, payload,
                                 state, span, statements);
        }
      }
      return;
    }
    const auto *structure =
        declaration == nullptr
            ? nullptr
            : std::get_if<HirStructDeclaration>(&declaration->payload);
    if (structure != nullptr) {
      for (const auto &fieldPattern : path->fields) {
        const HirFieldDeclaration *declared = nullptr;
        for (const auto &field : structure->fields)
          if (field.name == fieldPattern.name.name) {
            declared = &field;
            break;
          }
        if (declared == nullptr)
          continue;
        const HirExpressionId fieldExpr = addExpression(
            span, declared->type,
            HirFieldExpression{baseExpr, declared->name, declared->index});
        if (fieldPattern.pattern) {
          extractPatternBindings(*fieldPattern.pattern, declared->type,
                                 fieldExpr, state, span, statements);
        } else {
          BindingPattern shorthand;
          shorthand.name = fieldPattern.name;
          frontend::Pattern synthetic;
          synthetic.node = shorthand;
          extractPatternBindings(synthetic, declared->type, fieldExpr, state,
                                 span, statements);
        }
      }
      return;
    }
    return;
  }
}

HirTypeId ModuleLowerer::dynInterfaceType(const std::string &interfaceName,
                                           const SourceSpan &span) {
  if (const auto found = dynTypes_.find(interfaceName);
      found != dynTypes_.end())
    return found->second;
  const HirDeclarationId decl = addDeclaration(
      span, uniqueDeclarationName("dyn " + interfaceName),
      HirStructDeclaration{});
  const HirTypeId type = addType(span, HirNamedType{decl, {}});
  dynTypes_.emplace(interfaceName, type);
  canonicalTypes_.emplace(type.value, "dyn " + interfaceName);
  return type;
}

std::optional<std::string> ModuleLowerer::dynInterfaceName(HirTypeId type) const {
  const auto *node = hir_.find(type);
  if (node == nullptr)
    return std::nullopt;
  const auto *named = std::get_if<HirNamedType>(&node->payload);
  if (named == nullptr)
    return std::nullopt;
  const auto *decl = hir_.find(named->declaration);
  if (decl == nullptr)
    return std::nullopt;
  std::string name = decl->name;
  if (name.rfind("dyn ", 0) == 0)
    name = name.substr(4);
  else if (name.rfind("dyn$", 0) == 0)
    name = name.substr(4);
  else
    return std::nullopt;
  const std::size_t suffix = name.find('$');
  if (suffix != std::string::npos)
    name.resize(suffix);
  if (name.empty())
    return std::nullopt;
  return name;
}

ExprResult ModuleLowerer::dynWrapExpression(const ExprResult &value,
                                            HirTypeId dynType,
                                            const SourceSpan &span,
                                            FnState &state) {
  (void)state;
  if (value.type == dynType)
    return value;
  const std::string name =
      "__zeno_dyn_wrap_" + std::to_string(syntheticCounter_++);
  const HirFunctionId helper =
      syntheticFunction(name, {value.type}, dynType, span);
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = {value.id};
  const HirExpressionId id =
      addExpression(span, dynType, std::move(call));
  return {id, dynType};
}

HirExpressionId ModuleLowerer::makePrimitiveCast(HirTypeId sourceType,
                                                  HirTypeId targetType,
                                                  HirExpressionId operand,
                                                  const SourceSpan &span) {
  const std::string helperName =
      "__zeno_prim_cast_" + std::to_string(syntheticCounter_++);
  const HirFunctionId helper =
      syntheticFunction(helperName, {sourceType}, targetType, span);
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = {operand};
  return addExpression(span, targetType, std::move(call));
}

HirFunctionId ModuleLowerer::textByteAtHelper(const SourceSpan &span) {
  if (textByteAtFunction_.valid())
    return textByteAtFunction_;
  textByteAtFunction_ = syntheticFunction(
      "__zeno_text_byte_at_" + std::to_string(syntheticCounter_++),
      {textType(), u64Type()}, primitiveType(HirPrimitiveKind::U8), span);
  return textByteAtFunction_;
}

HirTypeId ModuleLowerer::orderingEnumType(const SourceSpan &span) {
  std::optional<std::uint32_t> symbol =
      resolvePath(module_.id, {frontend::Identifier{"Ordering"}})
          .symbolId;
  if (!symbol)
    symbol = preludeSymbol("Ordering");
  if (!symbol)
    return unitType();
  return instantiateStructOrEnum(*symbol, {}, span);
}

HirExpressionId ModuleLowerer::buildPrimitiveCompare(HirExpressionId lhs,
                                                     HirExpressionId rhs,
                                                     HirTypeId operandType,
                                                     const SourceSpan &span) {
  (void)operandType;
  const HirTypeId orderType = orderingEnumType(span);
  const auto orderDecl = declarationOfType(orderType);
  const auto *orderInfo = orderDecl ? declInfo(*orderDecl) : nullptr;
  auto orderValue = [&](std::string_view name) -> HirExpressionId {
    const auto index = orderInfo ? enumVariantIndex(*orderInfo, name)
                                 : std::nullopt;
    if (!index)
      return zeroExpressionFor(span, orderType);
    return makeVariantConstructor(orderType, *index, {}, span).id;
  };
  const HirExpressionId lessValue = orderValue("Less");
  const HirExpressionId greaterValue = orderValue("Greater");
  const HirExpressionId equalValue = orderValue("Equal");
  const HirExpressionId isLess =
      addExpression(span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::Less, lhs, rhs});
  const HirExpressionId isGreater =
      addExpression(span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::Greater, lhs, rhs});
  const HirBodyId lessBody = addBody(span, {}, lessValue);
  const HirBodyId greaterBody = addBody(span, {}, greaterValue);
  const HirBodyId equalBody = addBody(span, {}, equalValue);
  HirIfExpression inner;
  inner.condition = isGreater;
  inner.thenBody = greaterBody;
  inner.elseBody = equalBody;
  const HirExpressionId innerId =
      addExpression(span, orderType, std::move(inner));
  HirIfExpression outer;
  outer.condition = isLess;
  outer.thenBody = lessBody;
  outer.elseBody = addBody(span, {}, innerId);
  return addExpression(span, orderType, std::move(outer));
}

HirExpressionId ModuleLowerer::lowerCharFromU32(HirExpressionId code,
                                                const SourceSpan &span) {
  const HirTypeId charType = primitiveType(HirPrimitiveKind::Char);
  const HirTypeId u32 = primitiveType(HirPrimitiveKind::U32);
  std::vector<TypeArgValue> optionArgs(1);
  optionArgs[0].type = charType;
  const HirTypeId optionType =
      makeOptionOrResultSpecialization("Option", optionArgs, span);
  const HirExpressionId charValue =
      makePrimitiveCast(u32, charType, code, span);
  const HirExpressionId someValue =
      makeVariantConstructor(optionType, 0, {charValue}, span).id;
  const HirExpressionId noneValue =
      makeVariantConstructor(optionType, 1, {}, span).id;
  auto u32Literal = [&](std::uint64_t value) {
    return addLiteralExpression(span, u32, std::uint64_t{value});
  };
  const HirExpressionId maxScalar = u32Literal(0x10FFFF);
  const HirExpressionId surrogateLow = u32Literal(0xD800);
  const HirExpressionId surrogateHigh = u32Literal(0xDFFF);
  const HirExpressionId inRange = addExpression(
      span, boolType(),
      HirBinaryExpression{HirBinaryOperator::LessEqual, code, maxScalar});
  const HirExpressionId atLeastSurrogate = addExpression(
      span, boolType(),
      HirBinaryExpression{HirBinaryOperator::GreaterEqual, code, surrogateLow});
  const HirExpressionId atMostSurrogate = addExpression(
      span, boolType(),
      HirBinaryExpression{HirBinaryOperator::LessEqual, code, surrogateHigh});
  const HirExpressionId surrogate = addExpression(
      span, boolType(),
      HirBinaryExpression{HirBinaryOperator::LogicalAnd, atLeastSurrogate,
                          atMostSurrogate});
  const HirExpressionId notSurrogate =
      addExpression(span, boolType(),
                    HirUnaryExpression{HirUnaryOperator::LogicalNot, surrogate});
  const HirExpressionId legal = addExpression(
      span, boolType(),
      HirBinaryExpression{HirBinaryOperator::LogicalAnd, inRange, notSurrogate});
  HirIfExpression ife;
  ife.condition = legal;
  ife.thenBody = addBody(span, {}, someValue);
  ife.elseBody = addBody(span, {}, noneValue);
  return addExpression(span, optionType, std::move(ife));
}

HirFunctionId ModuleLowerer::ensureTextCmpFunction(const SourceSpan &span) {
  if (textCmpFunction_.valid())
    return textCmpFunction_;
  const HirTypeId orderType = orderingEnumType(span);
  const HirTypeId text = textType();
  const HirTypeId u64 = u64Type();
  const HirTypeId u8 = primitiveType(HirPrimitiveKind::U8);
  const auto orderDecl = declarationOfType(orderType);
  const auto *orderInfo = orderDecl ? declInfo(*orderDecl) : nullptr;
  auto orderValue = [&](std::string_view name) -> HirExpressionId {
    const auto index = orderInfo ? enumVariantIndex(*orderInfo, name)
                                 : std::nullopt;
    if (!index)
      return zeroExpressionFor(span, orderType);
    return makeVariantConstructor(orderType, *index, {}, span).id;
  };
  std::vector<HirParameter> parameters;
  for (std::uint32_t i = 0; i < 2; ++i) {
    const HirPatternId patternId = reservePattern(span, text);
    hir_.patterns[patternId.value].payload = HirBindingPattern{
        i == 0 ? "a" : "b", HirBindingMode::Value, std::nullopt, i};
    HirParameter parameter;
    parameter.span = span;
    parameter.local = i;
    parameter.pattern = patternId;
    parameter.type = text;
    parameter.access = AccessMode::Read;
    parameters.push_back(parameter);
  }
  const HirBodyId bodyId = addBody(span, {});
  const HirFunctionId functionId = addFunctionShell(
      span,
      uniqueFunctionName(moduleLocalSymbolName(
          "__zeno_text_cmp_" + std::to_string(syntheticCounter_++))),
      std::move(parameters), orderType, bodyId, HirAbi::Zeno, false, false,
      false, false, {}, HirReturnMode::Owned, false, {});
  canonicalFunctions_[functionId.value] = hir_.functions[functionId.value].name;
  auto readLocal = [&](std::uint32_t local, HirTypeId type) {
    return addExpression(span, type, HirLocalExpression{local});
  };
  auto u64Literal = [&](std::uint64_t value) {
    return addLiteralExpression(span, u64, std::uint64_t{value});
  };
  auto makeLet = [&](std::uint32_t local, const char *name, HirTypeId type,
                     HirExpressionId initializer, bool mutableBinding) {
    const HirPatternId patternId = reservePattern(span, type);
    hir_.patterns[patternId.value].payload = HirBindingPattern{
        name, HirBindingMode::Value, std::nullopt, local};
    HirLetStatement let;
    let.pattern = patternId;
    let.initializer = initializer;
    let.mutableBinding = mutableBinding;
    return HirStatement{span, std::move(let)};
  };
  const HirFunctionId lenFn = lenHelper(text, span);
  const HirFunctionId byteAtFn = textByteAtHelper(span);
  auto lenCall = [&](std::uint32_t local) {
    HirCallExpression call;
    call.target = HirDirectCallTarget{lenFn};
    call.arguments = {readLocal(local, text)};
    return addExpression(span, u64, std::move(call));
  };
  auto byteAtCall = [&](std::uint32_t local, HirExpressionId index) {
    HirCallExpression call;
    call.target = HirDirectCallTarget{byteAtFn};
    call.arguments = {readLocal(local, text), index};
    return addExpression(span, u8, std::move(call));
  };
  auto returnControl = [&](HirExpressionId value) {
    HirControlExpression control;
    control.value = value;
    return addExpression(span, neverType(), std::move(control));
  };
  const std::uint32_t lenALocal = 2;
  const std::uint32_t lenBLocal = 3;
  const std::uint32_t minLocal = 4;
  const std::uint32_t indexLocal = 5;
  const std::uint32_t caLocal = 6;
  const std::uint32_t cbLocal = 7;
  std::vector<HirStatement> statements;
  statements.push_back(makeLet(lenALocal, "lenA", u64, lenCall(0), false));
  statements.push_back(makeLet(lenBLocal, "lenB", u64, lenCall(1), false));
  {
    const HirExpressionId lenARead = readLocal(lenALocal, u64);
    const HirExpressionId lenBRead = readLocal(lenBLocal, u64);
    const HirExpressionId less = addExpression(
        span, boolType(),
        HirBinaryExpression{HirBinaryOperator::Less, lenARead, lenBRead});
    HirIfExpression minIf;
    minIf.condition = less;
    minIf.thenBody = addBody(span, {}, readLocal(lenALocal, u64));
    minIf.elseBody = addBody(span, {}, readLocal(lenBLocal, u64));
    const HirExpressionId minValue =
        addExpression(span, u64, std::move(minIf));
    statements.push_back(makeLet(minLocal, "minLen", u64, minValue, false));
  }
  statements.push_back(makeLet(indexLocal, "i", u64, u64Literal(0), true));
  {
    const HirExpressionId condition = addExpression(
        span, boolType(),
        HirBinaryExpression{HirBinaryOperator::Less,
                            readLocal(indexLocal, u64),
                            readLocal(minLocal, u64)});
    std::vector<HirStatement> bodyStatements;
    bodyStatements.push_back(makeLet(
        caLocal, "ca", u8,
        byteAtCall(0, readLocal(indexLocal, u64)), false));
    bodyStatements.push_back(makeLet(
        cbLocal, "cb", u8,
        byteAtCall(1, readLocal(indexLocal, u64)), false));
    auto addEarlyReturnIf = [&](HirBinaryOperator op,
                                HirExpressionId result) {
      const HirExpressionId comparison = addExpression(
          span, boolType(),
          HirBinaryExpression{op, readLocal(caLocal, u8),
                              readLocal(cbLocal, u8)});
      HirIfExpression ife;
      ife.condition = comparison;
      ife.thenBody = addBody(span, {}, returnControl(result));
      const HirExpressionId ifId =
          addExpression(span, unitType(), std::move(ife));
      bodyStatements.push_back(
          HirStatement{span, HirExpressionStatement{ifId}});
    };
    addEarlyReturnIf(HirBinaryOperator::Less, orderValue("Less"));
    addEarlyReturnIf(HirBinaryOperator::Greater, orderValue("Greater"));
    const HirExpressionId increment = addExpression(
        span, u64,
        HirBinaryExpression{HirBinaryOperator::AddWrapping,
                            readLocal(indexLocal, u64), u64Literal(1)});
    const HirExpressionId target = readLocal(indexLocal, u64);
    hir_.expressions[target.value].access = AccessMode::Write;
    const HirExpressionId assignment = addExpression(
        span, unitType(),
        HirAssignmentExpression{HirAssignmentOperator::Assign, target,
                                increment});
    bodyStatements.push_back(
        HirStatement{span, HirExpressionStatement{assignment}});
    const HirBodyId loopBody =
        addBody(span, std::move(bodyStatements), std::nullopt);
    HirWhileExpression whileExpr;
    whileExpr.condition = condition;
    whileExpr.body = loopBody;
    HirControlExpression control;
    control.control = whileExpr;
    const HirExpressionId whileId =
        addExpression(span, unitType(), std::move(control));
    statements.push_back(
        HirStatement{span, HirExpressionStatement{whileId}});
  }
  auto addFinalReturn = [&](HirExpressionId condition,
                            HirExpressionId result) {
    HirIfExpression ife;
    ife.condition = condition;
    ife.thenBody = addBody(span, {}, returnControl(result));
    const HirExpressionId ifId =
        addExpression(span, unitType(), std::move(ife));
    statements.push_back(HirStatement{span, HirExpressionStatement{ifId}});
  };
  addFinalReturn(
      addExpression(span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::Less,
                                        readLocal(lenALocal, u64),
                                        readLocal(lenBLocal, u64)}),
      orderValue("Less"));
  addFinalReturn(
      addExpression(span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::Greater,
                                        readLocal(lenALocal, u64),
                                        readLocal(lenBLocal, u64)}),
      orderValue("Greater"));
  const HirExpressionId finalReturn = returnControl(orderValue("Equal"));
  hir_.bodies[bodyId.value] = {bodyId, span, std::move(statements), finalReturn};
  textCmpFunction_ = functionId;
  return textCmpFunction_;
}

std::optional<ExprResult> ModuleLowerer::callMethodByType(
    const ExprResult &receiver, const std::string &methodName,
    const std::vector<ExprResult> &arguments, FnState &state,
    const SourceSpan &span) {
  const auto keyAndArgs = receiverKeyAndArgs(receiver.type);
  if (!keyAndArgs)
    return std::nullopt;
  const ImplTemplate *chosenImpl = nullptr;
  const MethodDeclRef *chosenMethod = nullptr;
  for (const auto &impl : implTemplates_) {
    if (impl.targetKey != keyAndArgs->first)
      continue;
    for (const auto &method : impl.methods) {
      if (method.function == nullptr ||
          method.function->signature.name.name != methodName ||
          method.function->signature.parameters.empty() ||
          !method.function->signature.parameters.front().isSelf)
        continue;
      if (method.function->signature.parameters.size() !=
          arguments.size() + 1)
        continue;
      chosenImpl = &impl;
      chosenMethod = &method;
      break;
    }
    if (chosenImpl != nullptr)
      break;
  }
  if (chosenImpl == nullptr || chosenMethod == nullptr)
    return std::nullopt;
  frontend::CallExpr dummyCall;
  auto plan = planMethodCall(*chosenImpl, *chosenMethod, receiver.type,
                             std::nullopt, dummyCall, false, std::nullopt,
                             state, span);
  if (!plan)
    return std::nullopt;
  finalizePlanEnv(*plan, span);
  const std::string qualified =
      implMethodQualifiedName(*plan->impl, methodName);
  const HirFunctionId functionId =
      ensurePlanFunction(*plan, qualified, qualified, span);
  const auto callable = callableFromFunction(functionId);
  if (!callable)
    return std::nullopt;
  std::vector<HirExpressionId> callArguments;
  const auto *calleeFn = hir_.find(functionId);
  if (calleeFn != nullptr && !calleeFn->parameters.empty() &&
      calleeFn->parameters.front().access == AccessMode::Move &&
      receiver.id.valid()) {
    hir_.expressions[receiver.id.value].access = AccessMode::Move;
  }
  callArguments.push_back(receiver.id);
  for (const auto &argument : arguments)
    callArguments.push_back(argument.id);
  HirCallExpression call;
  call.target = HirDirectCallTarget{functionId};
  call.arguments = std::move(callArguments);
  const HirExpressionId id =
      addExpression(span, callable->returnType, std::move(call));
  return ExprResult{id, callable->returnType};
}

std::optional<ExprResult> ModuleLowerer::callStaticMethodByType(
    HirTypeId receiverType, const std::string &methodName,
    const std::vector<ExprResult> &arguments, FnState &state,
    const SourceSpan &span) {
  const auto keyAndArgs = receiverKeyAndArgs(receiverType);
  if (!keyAndArgs)
    return std::nullopt;
  const ImplTemplate *chosenImpl = nullptr;
  const MethodDeclRef *chosenMethod = nullptr;
  for (const auto &impl : implTemplates_) {
    if (impl.targetKey != keyAndArgs->first)
      continue;
    for (const auto &method : impl.methods) {
      if (method.function == nullptr ||
          method.function->signature.name.name != methodName)
        continue;
      if (!method.function->signature.parameters.empty() &&
          method.function->signature.parameters.front().isSelf)
        continue;
      if (method.function->signature.parameters.size() != arguments.size())
        continue;
      chosenImpl = &impl;
      chosenMethod = &method;
      break;
    }
    if (chosenImpl != nullptr)
      break;
  }
  if (chosenImpl == nullptr || chosenMethod == nullptr)
    return std::nullopt;
  frontend::CallExpr dummyCall;
  auto plan = planMethodCall(*chosenImpl, *chosenMethod, receiverType,
                             std::nullopt, dummyCall, true, std::nullopt,
                             state, span);
  if (!plan)
    return std::nullopt;
  finalizePlanEnv(*plan, span);
  const std::string qualified =
      implMethodQualifiedName(*plan->impl, methodName);
  const HirFunctionId functionId =
      ensurePlanFunction(*plan, qualified, qualified, span);
  const auto callable = callableFromFunction(functionId);
  if (!callable)
    return std::nullopt;
  std::vector<HirExpressionId> callArguments;
  for (const auto &argument : arguments)
    callArguments.push_back(argument.id);
  HirCallExpression call;
  call.target = HirDirectCallTarget{functionId};
  call.arguments = std::move(callArguments);
  const HirExpressionId id =
      addExpression(span, callable->returnType, std::move(call));
  return ExprResult{id, callable->returnType};
}

ExprResult ModuleLowerer::lowerStringTruncateInline(
    const ExprResult &receiver, const ExprResult &newLength, FnState &state,
    const SourceSpan &span) {
  auto lenCall = callMethodByType(receiver, "len", {}, state, span);
  if (!lenCall)
    return {lenCall ? lenCall->id : zeroExpressionFor(span, unitType()),
            unitType()};
  const HirExpressionId isShorter = addExpression(
      span, boolType(),
      HirBinaryExpression{HirBinaryOperator::Less, newLength.id, lenCall->id});
  auto viewCall = callMethodByType(receiver, "view", {}, state, span);
  if (!viewCall)
    return {zeroExpressionFor(span, unitType()), unitType()};
  const std::uint32_t oldLocal = state.nextLocal++;
  const HirPatternId oldPattern = reservePattern(span, viewCall->type);
  hir_.patterns[oldPattern.value].payload = HirBindingPattern{
      "__string_old", HirBindingMode::Value, std::nullopt, oldLocal};
  HirLetStatement oldLet;
  oldLet.pattern = oldPattern;
  oldLet.initializer = viewCall->id;
  oldLet.mutableBinding = false;
  const HirExpressionId oldRead =
      addExpression(span, viewCall->type, HirLocalExpression{oldLocal});
  const ExprResult zeroLiteral{
      addLiteralExpression(span, u64Type(), std::uint64_t{0}), u64Type()};
  auto sliceCall =
      callMethodByType(ExprResult{oldRead, viewCall->type}, "slice",
                       {zeroLiteral, newLength}, state, span);
  if (!sliceCall)
    return {zeroExpressionFor(span, unitType()), unitType()};
  auto copiedString = callStaticMethodByType(receiver.type, "from",
                                             {*sliceCall}, state, span);
  if (!copiedString)
    return {zeroExpressionFor(span, unitType()), unitType()};
  const std::uint32_t keptLocal = state.nextLocal++;
  const HirPatternId keptPattern =
      reservePattern(span, copiedString->type);
  hir_.patterns[keptPattern.value].payload = HirBindingPattern{
      "__string_kept", HirBindingMode::Value, std::nullopt, keptLocal};
  HirLetStatement keptLet;
  keptLet.pattern = keptPattern;
  keptLet.initializer = copiedString->id;
  keptLet.mutableBinding = false;
  std::vector<HirStatement> blockStatements;
  blockStatements.push_back(HirStatement{span, std::move(oldLet)});
  blockStatements.push_back(HirStatement{span, std::move(keptLet)});
  auto clearCall = callMethodByType(receiver, "clear", {}, state, span);
  if (clearCall)
    blockStatements.push_back(
        HirStatement{span, HirExpressionStatement{clearCall->id}});
  const HirExpressionId keptRead = addExpression(
      span, copiedString->type, HirLocalExpression{keptLocal});
  auto keptView = callMethodByType(ExprResult{keptRead, copiedString->type},
                                   "view", {}, state, span);
  if (keptView) {
    auto pushCall =
        callMethodByType(receiver, "push", {*keptView}, state, span);
    if (pushCall)
      blockStatements.push_back(
          HirStatement{span, HirExpressionStatement{pushCall->id}});
  }
  const HirBodyId thenBody =
      addBody(span, std::move(blockStatements), std::nullopt);
  HirIfExpression truncateIf;
  truncateIf.condition = isShorter;
  truncateIf.thenBody = thenBody;
  const HirExpressionId ifId =
      addExpression(span, unitType(), std::move(truncateIf));
  return {ifId, unitType()};
}

HirFunctionId ModuleLowerer::lenHelper(HirTypeId containerType,
                                       const SourceSpan &span) {
  const std::string key = std::to_string(containerType.value);
  if (const auto found = forHelpers_.find("len:" + key);
      found != forHelpers_.end())
    return found->second;
  const HirFunctionId id = syntheticFunction(
      "__zeno_len_" + std::to_string(syntheticCounter_++), {containerType},
      u64Type(), span);
  forHelpers_.emplace("len:" + key, id);
  return id;
}

HirFunctionId ModuleLowerer::forHelper(const std::string &kind,
                                       HirTypeId iteratorType,
                                       HirTypeId returnType,
                                       const SourceSpan &span) {
  const std::string key = kind + ":" +
                          std::to_string(iteratorType.value) + ":" +
                          std::to_string(returnType.value);
  const auto found = forHelpers_.find(key);
  if (found != forHelpers_.end())
    return found->second;
  const HirFunctionId function = syntheticFunction(
      "__zeno_for_" + kind + "_" + std::to_string(syntheticCounter_++),
      {iteratorType}, returnType, span);
  forHelpers_[key] = function;
  return function;
}

std::vector<HirGenericArgument>
ModuleLowerer::genericArgsForDeclInfo(const SpecializedDeclInfo &info) const {
  std::vector<HirGenericArgument> result;
  for (const auto &arg : info.args) {
    if (arg.isConst)
      result.push_back(HirConstGenericArgument{arg.type, arg.value});
    else
      result.push_back(HirTypeGenericArgument{arg.type});
  }
  return result;
}

std::vector<HirGenericArgument>
ModuleLowerer::genericArgsForType(HirTypeId type) const {
  const auto decl = declarationOfType(type);
  if (!decl)
    return {};
  const auto *info = declInfo(*decl);
  if (info == nullptr)
    return {};
  // Specialized aggregate declarations no longer carry generic parameters;
  // constructor calls and patterns must agree with that empty parameter list.
  const auto *node = hir_.find(*decl);
  if (node == nullptr)
    return {};
  bool hasGenericParameters = false;
  std::visit(
      Overloaded{
          [&](const HirStructDeclaration &value) {
            hasGenericParameters = !value.genericParameters.empty();
          },
          [&](const HirEnumDeclaration &value) {
            hasGenericParameters = !value.genericParameters.empty();
          },
          [&](const auto &) {}},
      node->payload);
  if (!hasGenericParameters)
    return {};
  return genericArgsForDeclInfo(*info);
}

ExprResult ModuleLowerer::makeVariantConstructor(
    HirTypeId enumType, std::uint32_t variantIndex,
    std::vector<HirExpressionId> arguments, const SourceSpan &span) {
  const auto declaration = declarationOfType(enumType);
  if (!declaration) {
    problem("E0301", span, "enum constructor has no declaration");
    return {zeroExpressionFor(span, enumType), enumType};
  }
  if (const auto *info = declInfo(*declaration);
      info != nullptr && info->optionResultStruct) {
    std::vector<HirTypeId> parameterTypes;
    for (const auto argument : arguments) {
      const auto *argumentExpr = hir_.find(argument);
      parameterTypes.push_back(argumentExpr != nullptr ? argumentExpr->type
                                                       : unitType());
    }
    const HirFunctionId helper = syntheticFunction(
        "__zeno_ctor_" + info->templateName + "_" +
            std::to_string(variantIndex) + "_" +
            std::to_string(syntheticCounter_++),
        parameterTypes, enumType, span);
    HirCallExpression helperCall;
    helperCall.target = HirDirectCallTarget{helper};
    helperCall.arguments = std::move(arguments);
    const HirExpressionId helperId =
        addExpression(span, enumType, std::move(helperCall));
    return {helperId, enumType};
  }
  HirCallExpression call;
  call.target = HirConstructorCallTarget{*declaration, variantIndex};
  call.genericArguments = genericArgsForType(enumType);
  call.arguments = std::move(arguments);
  const HirExpressionId id =
      addExpression(span, enumType, std::move(call));
  return {id, enumType};
}

HirTypeId ModuleLowerer::makeOptionOrResultSpecialization(
    std::string_view templateName, const std::vector<TypeArgValue> &args,
    const SourceSpan &span) {
  const auto symbolId = builtinEnumSymbol(templateName);
  if (!symbolId) {
    const auto global = preludeSymbol(templateName);
    if (!global) {
      problem("E0201", span,
              "missing builtin enum template: " + std::string(templateName));
      return unitType();
    }
    return instantiateStructOrEnum(*global, args, span);
  }
  return instantiateStructOrEnum(*symbolId, args, span);
}

HirPatternId ModuleLowerer::lowerPattern(const frontend::Pattern &pattern,
                                         HirTypeId expected, FnState &state,
                                         bool bindNames) {
  const SourceSpan span = spanOf(pattern.span);
  const HirPatternId patternId = reservePattern(span, expected);
  std::visit(
      Overloaded{
          [&](const InvalidPattern &) {
            hir_.patterns[patternId.value].payload = HirWildcardPattern{};
          },
          [&](const WildcardPattern &) {
            hir_.patterns[patternId.value].payload = HirWildcardPattern{};
          },
          [&](const BindingPattern &binding) {
            if (!bindNames) {
              hir_.patterns[patternId.value].payload = HirWildcardPattern{};
              return;
            }
            const std::uint32_t local = state.nextLocal++;
            HirBindingPattern converted;
            converted.name = binding.name.name;
            converted.mode = HirBindingMode::Value;
            converted.local = local;
            hir_.patterns[patternId.value].payload = std::move(converted);
            if (bindNames && !state.scopes.empty())
              state.scopes.back().bindings[binding.name.name] =
                  LocalBinding{local, expected};
          },
          [&](const LiteralPattern &literalPattern) {
            const auto lowered =
                lowerLiteralExpression(literalPattern.literal, expected, span);
            const auto *literalExpr =
                std::get_if<HirLiteralExpression>(
                    &hir_.expressions[lowered.id.value].payload);
            if (literalExpr != nullptr)
              hir_.patterns[patternId.value].payload =
                  HirLiteralPattern{literalExpr->literal};
            else
              hir_.patterns[patternId.value].payload = HirWildcardPattern{};
          },
          [&](const RangePattern &rangePattern) {
            const auto lower =
                lowerLiteralExpression(rangePattern.lower, expected, span);
            const auto upper =
                lowerLiteralExpression(rangePattern.upper, expected, span);
            const auto *lowerLiteral =
                std::get_if<HirLiteralExpression>(
                    &hir_.expressions[lower.id.value].payload);
            const auto *upperLiteral =
                std::get_if<HirLiteralExpression>(
                    &hir_.expressions[upper.id.value].payload);
            if (lowerLiteral != nullptr && upperLiteral != nullptr) {
              hir_.patterns[patternId.value].payload = HirRangePattern{
                  lowerLiteral->literal, upperLiteral->literal,
                  rangePattern.inclusive};
            } else {
              hir_.patterns[patternId.value].payload = HirWildcardPattern{};
            }
          },
          [&](const TuplePattern &tuplePattern) {
            const auto *typeNode = hir_.find(expected);
            const auto *tupleType =
                typeNode == nullptr
                    ? nullptr
                    : std::get_if<HirTupleType>(&typeNode->payload);
            HirTuplePattern converted;
            for (std::size_t i = 0; i < tuplePattern.elements.size(); ++i) {
              HirTypeId elementType =
                  tupleType != nullptr && i < tupleType->elements.size()
                      ? tupleType->elements[i]
                      : unitType();
              converted.elements.push_back(lowerPattern(
                  *tuplePattern.elements[i], elementType, state, bindNames));
            }
            hir_.patterns[patternId.value].payload = std::move(converted);
          },
          [&](const PathPattern &pathPattern) {
            std::vector<frontend::Identifier> path = pathPattern.path;
            if (pathPattern.relative && path.empty()) {
              // `.Variant` should be a single segment in practice.
              hir_.patterns[patternId.value].payload = HirWildcardPattern{};
              return;
            }
            // Resolve expected enum or struct declaration.
            const auto expectedDecl = declarationOfType(expected);
            const auto *expectedInfo =
                expectedDecl ? declInfo(*expectedDecl) : nullptr;
            if (expectedInfo != nullptr && expectedInfo->isEnum) {
              const std::string variantName =
                  pathPattern.path.empty() ? std::string()
                                           : pathPattern.path.back().name;
              const auto variantIndex =
                  enumVariantIndex(*expectedInfo, variantName);
              if (!variantIndex) {
                problem("E0201", span,
                        "unknown enum variant pattern: " + variantName);
                hir_.patterns[patternId.value].payload =
                    HirWildcardPattern{};
                return;
              }
              const auto *declaration = hir_.find(*expectedDecl);
              const auto *enumeration =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirEnumDeclaration>(
                            &declaration->payload);
              if (enumeration == nullptr ||
                  *variantIndex >= enumeration->variants.size()) {
                hir_.patterns[patternId.value].payload =
                    HirWildcardPattern{};
                return;
              }
              const auto &variant = enumeration->variants[*variantIndex];
              HirVariantPattern converted;
              converted.variant = *expectedDecl;
              converted.arguments = genericArgsForType(expected);
              for (std::size_t i = 0; i < pathPattern.positional.size(); ++i) {
                HirTypeId fieldType =
                    i < variant.fields.size() ? variant.fields[i].type
                                              : unitType();
                converted.positional.push_back(lowerPattern(
                    *pathPattern.positional[i], fieldType, state, bindNames));
              }
              for (const auto &fieldPattern : pathPattern.fields) {
                std::optional<HirFieldDeclaration> declaredField;
                for (const auto &field : variant.fields)
                  if (field.name == fieldPattern.name.name)
                    declaredField = field;
                HirTypeId fieldType =
                    declaredField ? declaredField->type : unitType();
                HirPatternId subPattern;
                if (fieldPattern.pattern) {
                  subPattern = lowerPattern(*fieldPattern.pattern, fieldType,
                                            state, bindNames);
                } else if (!bindNames) {
                  subPattern = reservePattern(span, fieldType);
                  hir_.patterns[subPattern.value].payload =
                      HirWildcardPattern{};
                } else {
                  const std::uint32_t local = state.nextLocal++;
                  subPattern = reservePattern(span, fieldType);
                  hir_.patterns[subPattern.value].payload = HirBindingPattern{
                      fieldPattern.name.name, HirBindingMode::Value,
                      std::nullopt, local};
                  if (bindNames && !state.scopes.empty())
                    state.scopes.back().bindings[fieldPattern.name.name] =
                        LocalBinding{local, fieldType};
                }
                converted.fields.push_back(
                    {span, fieldPattern.name.name,
                     declaredField ? declaredField->index : 0, subPattern,
                     !bool(fieldPattern.pattern)});
              }
              hir_.patterns[patternId.value].payload = std::move(converted);
              mirContext_.patternVariantIndex[patternId.value] = *variantIndex;
              return;
            }
            // Struct pattern or unresolved enum path.
            auto resolved = resolvePath(module_.id, pathPattern.path);
            std::uint32_t symbolId = 0;
            if (resolved.symbolId) {
              symbolId = *resolved.symbolId;
            } else if (pathPattern.path.size() == 1) {
              if (const auto global = preludeSymbol(pathPattern.path[0].name))
                symbolId = *global;
            }
            const auto *symbol = package_.symbol(symbolId);
            if (symbol == nullptr) {
              problem("E0201", span, "unresolved pattern path");
              hir_.patterns[patternId.value].payload = HirWildcardPattern{};
              return;
            }
            if (symbol->kind == ResolvedSymbolKind::Enum) {
              HirTypeId enumType = expected;
              if (expectedInfo == nullptr || expectedInfo->symbolId != symbolId) {
                const auto templateItem = package_.itemForSymbolId(symbolId);
                const auto *enumeration =
                    templateItem == nullptr
                        ? nullptr
                        : std::get_if<frontend::EnumDecl>(
                              &templateItem->declaration);
                const std::vector<frontend::GenericParameter> *params =
                    enumeration != nullptr ? &enumeration->generics : nullptr;
                const bool hasParams =
                    params != nullptr && !params->empty();
                if (!hasParams)
                  enumType = instantiateStructOrEnum(symbolId, {}, span);
                else if (expectedInfo != nullptr &&
                         expectedInfo->args.size() >= params->size())
                  enumType = expected;
                else
                  enumType = instantiateStructOrEnum(symbolId, {}, span);
              }
              const auto enumDecl = declarationOfType(enumType);
              const auto *info = enumDecl ? declInfo(*enumDecl) : nullptr;
              if (info == nullptr || !info->isEnum) {
                hir_.patterns[patternId.value].payload = HirWildcardPattern{};
                return;
              }
              const std::string variantName = pathPattern.path.back().name;
              const auto variantIndex = enumVariantIndex(*info, variantName);
              if (!variantIndex) {
                problem("E0201", span,
                        "unknown enum variant pattern: " + variantName);
                hir_.patterns[patternId.value].payload =
                    HirWildcardPattern{};
                return;
              }
              const auto *declaration = hir_.find(*enumDecl);
              const auto *enumeration =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirEnumDeclaration>(
                            &declaration->payload);
              if (enumeration == nullptr ||
                  *variantIndex >= enumeration->variants.size()) {
                hir_.patterns[patternId.value].payload =
                    HirWildcardPattern{};
                return;
              }
              const auto &variant = enumeration->variants[*variantIndex];
              HirVariantPattern converted;
              converted.variant = *enumDecl;
              converted.arguments = genericArgsForType(enumType);
              for (std::size_t i = 0; i < pathPattern.positional.size(); ++i) {
                HirTypeId fieldType =
                    i < variant.fields.size() ? variant.fields[i].type
                                              : unitType();
                converted.positional.push_back(lowerPattern(
                    *pathPattern.positional[i], fieldType, state, bindNames));
              }
              for (const auto &fieldPattern : pathPattern.fields) {
                std::optional<HirFieldDeclaration> declaredField;
                for (const auto &field : variant.fields)
                  if (field.name == fieldPattern.name.name)
                    declaredField = field;
                HirTypeId fieldType =
                    declaredField ? declaredField->type : unitType();
                HirPatternId subPattern;
                if (fieldPattern.pattern) {
                  subPattern = lowerPattern(*fieldPattern.pattern, fieldType,
                                            state, bindNames);
                } else {
                  const std::uint32_t local = state.nextLocal++;
                  subPattern = reservePattern(span, fieldType);
                  hir_.patterns[subPattern.value].payload =
                      HirBindingPattern{fieldPattern.name.name,
                                        HirBindingMode::Value,
                                        std::nullopt, local};
                  if (bindNames && !state.scopes.empty())
                    state.scopes.back().bindings[fieldPattern.name.name] =
                        LocalBinding{local, fieldType};
                }
                converted.fields.push_back(
                    {span, fieldPattern.name.name,
                     declaredField ? declaredField->index : 0, subPattern,
                     !bool(fieldPattern.pattern)});
              }
              hir_.patterns[patternId.value].payload = std::move(converted);
              mirContext_.patternVariantIndex[patternId.value] = *variantIndex;
              return;
            }
            // Struct pattern.
            const auto *item = package_.itemForSymbolId(symbolId);
            const auto *record =
                item == nullptr
                    ? nullptr
                    : std::get_if<frontend::RecordDecl>(&item->declaration);
            if (record == nullptr) {
              problem("E0301", span, "pattern path is not a struct or enum");
              hir_.patterns[patternId.value].payload = HirWildcardPattern{};
              return;
            }
            std::vector<TypeArgValue> args;
            if (expectedInfo != nullptr && expectedInfo->symbolId == symbolId)
              args = expectedInfo->args;
            if (args.size() < record->generics.size()) {
              TemplateEnv local;
              fillDefaultTypeArguments(record->generics, args, local, span);
            }
            const HirTypeId structType =
                expectedInfo != nullptr && expectedInfo->symbolId == symbolId
                    ? expected
                    : instantiateStructOrEnum(symbolId, args, span);
            const auto declId = declarationOfType(structType);
            const auto *declaration = hir_.find(*declId);
            const auto *structure =
                declaration == nullptr
                    ? nullptr
                    : std::get_if<HirStructDeclaration>(&declaration->payload);
            HirStructPattern converted;
            converted.declaration = *declId;
            converted.arguments = genericArgsForType(structType);
            for (const auto &fieldPattern : pathPattern.fields) {
              const HirFieldDeclaration *declaredField = nullptr;
              if (structure != nullptr) {
                for (const auto &field : structure->fields)
                  if (field.name == fieldPattern.name.name) {
                    declaredField = &field;
                    break;
                  }
              }
              HirTypeId fieldType =
                  declaredField != nullptr ? declaredField->type : unitType();
              HirPatternId subPattern;
              if (fieldPattern.pattern) {
                subPattern = lowerPattern(*fieldPattern.pattern, fieldType,
                                          state, bindNames);
              } else if (!bindNames) {
                subPattern = reservePattern(span, fieldType);
                hir_.patterns[subPattern.value].payload =
                    HirWildcardPattern{};
              } else {
                const std::uint32_t local = state.nextLocal++;
                subPattern = reservePattern(span, fieldType);
                hir_.patterns[subPattern.value].payload = HirBindingPattern{
                    fieldPattern.name.name, HirBindingMode::Value,
                    std::nullopt, local};
                if (bindNames && !state.scopes.empty())
                  state.scopes.back().bindings[fieldPattern.name.name] =
                      LocalBinding{local, fieldType};
              }
              converted.fields.push_back(
                  {span, fieldPattern.name.name,
                   declaredField != nullptr ? declaredField->index : 0,
                   subPattern, !bool(fieldPattern.pattern)});
            }
            hir_.patterns[patternId.value].payload = std::move(converted);
          },
          [&](const OrPattern &orPattern) {
            HirOrPattern converted;
            for (const auto &alternative : orPattern.alternatives)
              converted.alternatives.push_back(
                  lowerPattern(*alternative, expected, state, bindNames));
            hir_.patterns[patternId.value].payload = std::move(converted);
          }},
      pattern.node);
  return patternId;
}

ExprResult ModuleLowerer::lowerLiteralExpression(
    const frontend::Literal &literal, std::optional<HirTypeId> expected,
    const SourceSpan &span) {
  HirTypeId type = unitType();
  HirConstValue value = HirUnitValue{};
  switch (literal.kind) {
  case Literal::Kind::Boolean:
    type = boolType();
    value = literal.boolValue;
    break;
  case Literal::Kind::Character:
    type = primitiveType(HirPrimitiveKind::Char);
    value = literal.charValue;
    break;
  case Literal::Kind::Float: {
    type = primitiveType(HirPrimitiveKind::F64);
    if (expected) {
      if (const auto *node = hir_.find(*expected);
          node != nullptr && std::holds_alternative<HirPrimitiveType>(node->payload)) {
        const auto kind = std::get<HirPrimitiveType>(node->payload).kind;
        if (kind == HirPrimitiveKind::F32 || kind == HirPrimitiveKind::F64)
          type = *expected;
      }
    }
    value = literal.floatValue;
    break;
  }
  case Literal::Kind::String:
    type = textType();
    value = literal.stringValue;
    break;
  case Literal::Kind::Integer: {
    type = primitiveType(HirPrimitiveKind::I32);
    if (expected) {
      if (const auto *node = hir_.find(*expected);
          node != nullptr && std::holds_alternative<HirPrimitiveType>(node->payload)) {
        const auto kind = std::get<HirPrimitiveType>(node->payload).kind;
        if (isIntegerKind(kind))
          type = *expected;
      }
    }
    if (!literal.suffix.empty()) {
      if (const auto suffixKind = primitiveKindForName(literal.suffix)) {
        if (isIntegerKind(*suffixKind))
          type = primitiveType(*suffixKind);
      }
    }
    const auto *node = hir_.find(type);
    const auto *primitive =
        node == nullptr ? nullptr : std::get_if<HirPrimitiveType>(&node->payload);
    if (primitive != nullptr && isSignedIntegerKind(primitive->kind))
      value = static_cast<std::int64_t>(literal.integerValue);
    else
      value = static_cast<std::uint64_t>(literal.integerValue);
    break;
  }
  }
  const HirExpressionId id =
      addLiteralExpression(span, type, std::move(value));
  return {id, type};
}

ExprResult ModuleLowerer::lowerStringLiteral(
    const frontend::StringLiteralExpr &value, const SourceSpan &span,
    FnState &state) {
  if (!value.hasInterpolation) {
    std::string text;
    for (const auto &part : value.parts) {
      if (!part.interpolation)
        text += part.text;
    }
    const HirExpressionId id =
        addLiteralExpression(span, textType(), std::move(text));
    return {id, textType()};
  }
  // String interpolation lowers to a synthetic formatter call whose arguments
  // carry every interpolated expression. The formatter is a trusted helper.
  std::vector<HirExpressionId> arguments;
  for (const auto &part : value.parts) {
    if (!part.interpolation) {
      if (!part.text.empty())
        arguments.push_back(addLiteralExpression(
            spanOf(part.span), textType(), std::string(part.text)));
      continue;
    }
    if (part.expression == nullptr)
      continue;
    const auto lowered = lowerExpression(*part.expression, std::nullopt, state);
    arguments.push_back(lowered.id);
  }
  std::vector<HirTypeId> parameterTypes;
  for (const auto arg : arguments)
    parameterTypes.push_back(hir_.expressions[arg.value].type);
  const HirFunctionId helper = syntheticFunction(
      "__zeno_format_" + std::to_string(syntheticCounter_++), parameterTypes,
      textType(), span);
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = std::move(arguments);
  const HirExpressionId id =
      addExpression(span, textType(), std::move(call));
  return {id, textType()};
}

ExprResult ModuleLowerer::lowerTypedArrayElements(
    const frontend::ArrayExpr &value, const SourceSpan &span,
    HirTypeId elementType, const SourceSpan &fallback, FnState &state) {
  std::vector<HirExpressionId> elements;
  for (const auto &element : value.elements) {
    const auto lowered = lowerExpression(*element, elementType, state);
    elements.push_back(lowered.id);
  }
  const HirTypeId arrayTypeId =
      arrayType(elementType, elements.size(), span);
  const HirFunctionId helper =
      arrayLiteralHelper(elementType, elements.size(), span);
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = std::move(elements);
  const HirExpressionId id =
      addExpression(span, arrayTypeId, std::move(call));
  return {id, arrayTypeId};
}

ExprResult ModuleLowerer::lowerArrayLiteral(
    const frontend::ArrayExpr &value, const SourceSpan &span,
    std::optional<HirTypeId> expected, FnState &state) {
  if (expected) {
    if (const auto *node = hir_.find(*expected);
        node != nullptr && std::holds_alternative<HirArrayType>(node->payload)) {
      const auto &array = std::get<HirArrayType>(node->payload);
      return lowerTypedArrayElements(value, span, array.element, span, state);
    }
  }
  if (value.elements.empty()) {
    const HirTypeId elementType = unitType();
    return lowerTypedArrayElements(value, span, elementType, span, state);
  }
  // Infer element type from the first element when there is no expectation.
  if (const auto *literal = std::get_if<LiteralExpr>(&value.elements.front()->node)) {
    ExprResult first = lowerLiteralExpression(literal->literal, std::nullopt, span);
    const HirTypeId elementType = first.type;
    std::vector<HirExpressionId> elements{first.id};
    for (std::size_t i = 1; i < value.elements.size(); ++i) {
      const auto lowered =
          lowerExpression(*value.elements[i], elementType, state);
      elements.push_back(lowered.id);
    }
    const HirTypeId arrayTypeId =
        arrayType(elementType, elements.size(), span);
    const HirFunctionId helper =
        arrayLiteralHelper(elementType, elements.size(), span);
    HirCallExpression call;
    call.target = HirDirectCallTarget{helper};
    call.arguments = std::move(elements);
    const HirExpressionId id =
        addExpression(span, arrayTypeId, std::move(call));
    return {id, arrayTypeId};
  }
  const auto first = lowerExpression(*value.elements.front(), std::nullopt, state);
  const HirTypeId elementType = first.type;
  std::vector<HirExpressionId> elements{first.id};
  for (std::size_t i = 1; i < value.elements.size(); ++i)
    elements.push_back(
        lowerExpression(*value.elements[i], elementType, state).id);
  const HirTypeId arrayTypeId = arrayType(elementType, elements.size(), span);
  const HirFunctionId helper =
      arrayLiteralHelper(elementType, elements.size(), span);
  HirCallExpression call;
  call.target = HirDirectCallTarget{helper};
  call.arguments = std::move(elements);
  const HirExpressionId id =
      addExpression(span, arrayTypeId, std::move(call));
  return {id, arrayTypeId};
}

ExprResult ModuleLowerer::lowerUnaryExpression(
    const frontend::UnaryExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  HirTypeId operandExpected = expected.value_or(HirTypeId{});
  if (value.op == UnaryOperator::LogicalNot)
    operandExpected = boolType();
  const auto operand = lowerExpression(
      *value.operand,
      operandExpected.valid() ? std::optional(operandExpected) : std::nullopt,
      state);
  HirTypeId resultType = operand.type;
  if (value.op == UnaryOperator::LogicalNot)
    resultType = boolType();
  HirUnaryOperator op = HirUnaryOperator::Negate;
  if (value.op == UnaryOperator::LogicalNot)
    op = HirUnaryOperator::LogicalNot;
  else if (value.op == UnaryOperator::BitwiseNot)
    op = HirUnaryOperator::BitwiseNot;
  const HirExpressionId id = addExpression(
      span, resultType, HirUnaryExpression{op, operand.id});
  return {id, resultType};
}

ExprResult ModuleLowerer::lowerBinaryExpression(
    const frontend::BinaryExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  const bool comparison =
      value.op == BinaryOperator::Less || value.op == BinaryOperator::LessEqual ||
      value.op == BinaryOperator::Greater ||
      value.op == BinaryOperator::GreaterEqual ||
      value.op == BinaryOperator::Equal || value.op == BinaryOperator::NotEqual;
  const bool logical = value.op == BinaryOperator::LogicalAnd ||
                       value.op == BinaryOperator::LogicalOr;
  const bool wrapping = value.op == BinaryOperator::AddWrapping ||
                        value.op == BinaryOperator::SubtractWrapping ||
                        value.op == BinaryOperator::MultiplyWrapping;
  const bool range = value.op == BinaryOperator::RangeExclusive ||
                     value.op == BinaryOperator::RangeInclusive;
  if (range) {
    problem("E0301", span, "range expression requires for-loop context");
    return {zeroExpressionFor(span, unitType()), unitType()};
  }
  HirBinaryOperator op = HirBinaryOperator::Add;
  switch (value.op) {
  case BinaryOperator::Add: op = HirBinaryOperator::Add; break;
  case BinaryOperator::AddWrapping:
    op = HirBinaryOperator::AddWrapping; break;
  case BinaryOperator::Subtract: op = HirBinaryOperator::Subtract; break;
  case BinaryOperator::SubtractWrapping:
    op = HirBinaryOperator::SubtractWrapping; break;
  case BinaryOperator::Multiply: op = HirBinaryOperator::Multiply; break;
  case BinaryOperator::MultiplyWrapping:
    op = HirBinaryOperator::MultiplyWrapping; break;
  case BinaryOperator::Divide: op = HirBinaryOperator::Divide; break;
  case BinaryOperator::Remainder: op = HirBinaryOperator::Remainder; break;
  case BinaryOperator::ShiftLeft: op = HirBinaryOperator::ShiftLeft; break;
  case BinaryOperator::ShiftRight: op = HirBinaryOperator::ShiftRight; break;
  case BinaryOperator::BitAnd: op = HirBinaryOperator::BitAnd; break;
  case BinaryOperator::BitXor: op = HirBinaryOperator::BitXor; break;
  case BinaryOperator::BitOr: op = HirBinaryOperator::BitOr; break;
  case BinaryOperator::Less: op = HirBinaryOperator::Less; break;
  case BinaryOperator::LessEqual: op = HirBinaryOperator::LessEqual; break;
  case BinaryOperator::Greater: op = HirBinaryOperator::Greater; break;
  case BinaryOperator::GreaterEqual: op = HirBinaryOperator::GreaterEqual; break;
  case BinaryOperator::Equal: op = HirBinaryOperator::Equal; break;
  case BinaryOperator::NotEqual: op = HirBinaryOperator::NotEqual; break;
  case BinaryOperator::LogicalAnd: op = HirBinaryOperator::LogicalAnd; break;
  case BinaryOperator::LogicalOr: op = HirBinaryOperator::LogicalOr; break;
  case BinaryOperator::Implication:
    problem("E0301", span, "implication is only valid in contracts");
    return {zeroExpressionFor(span, boolType()), boolType()};
  default: break;
  }
  ExprResult left;
  ExprResult right;
  if (logical) {
    left = lowerExpression(*value.left, boolType(), state);
    right = lowerExpression(*value.right, boolType(), state);
  } else if (comparison) {
    if (const auto *leftLiteral =
            std::get_if<LiteralExpr>(&value.left->node);
        leftLiteral != nullptr &&
        leftLiteral->literal.kind == Literal::Kind::Integer) {
      right = lowerExpression(*value.right, std::nullopt, state);
      left = lowerExpression(*value.left, right.type, state);
    } else {
      left = lowerExpression(*value.left, std::nullopt, state);
      right = lowerExpression(*value.right, left.type, state);
    }
  } else if (expected) {
    left = lowerExpression(*value.left, *expected, state);
    right = lowerExpression(*value.right, left.type, state);
  } else {
    left = lowerExpression(*value.left, std::nullopt, state);
    right = lowerExpression(*value.right, left.type, state);
  }
  if (logical) {
    std::function<bool(const frontend::Expr &)> eagerRisk =
        [&](const frontend::Expr &node) -> bool {
      return std::visit(
          Overloaded{
              [&](const frontend::IndexExpr &) { return true; },
              [&](const frontend::TryExpr &) { return true; },
              [&](const frontend::CallExpr &) { return true; },
              [&](const frontend::BinaryExpr &binary) {
                if (binary.op == BinaryOperator::Divide ||
                    binary.op == BinaryOperator::Remainder)
                  return true;
                return (binary.left && eagerRisk(*binary.left)) ||
                       (binary.right && eagerRisk(*binary.right));
              },
              [&](const frontend::UnaryExpr &unary) {
                return unary.operand && eagerRisk(*unary.operand);
              },
              [&](const frontend::ParenExpr &paren) {
                return paren.expression && eagerRisk(*paren.expression);
              },
              [&](const frontend::FieldExpr &field) {
                return field.object && eagerRisk(*field.object);
              },
              [&](const frontend::CastExpr &cast) {
                return cast.operand && eagerRisk(*cast.operand);
              },
              [&](const frontend::IsExpr &is) {
                return is.expression && eagerRisk(*is.expression);
              },
              [&](const frontend::TupleExpr &tuple) {
                for (const auto &element : tuple.elements)
                  if (element && eagerRisk(*element))
                    return true;
                return false;
              },
              [&](const frontend::ArrayExpr &array) {
                for (const auto &element : array.elements)
                  if (element && eagerRisk(*element))
                    return true;
                return false;
              },
              [&](const frontend::BlockExpr &) { return true; },
              [&](const frontend::IfExpr &) { return true; },
              [&](const frontend::MatchExpr &) { return true; },
              [&](const frontend::ClosureExpr &) { return false; },
              [&](const frontend::StructLiteralExpr &literal) {
                if (literal.base && literal.base->expression &&
                    eagerRisk(*literal.base->expression))
                  return true;
                for (const auto &entry : literal.entries)
                  if (entry.value && eagerRisk(*entry.value))
                    return true;
                return false;
              },
              [&](const auto &) { return false; }},
          node.node);
    };
    const bool shortCircuit =
        value.right != nullptr && eagerRisk(*value.right);
    if (shortCircuit) {
    const HirExpressionId trueValue =
        addLiteralExpression(span, boolType(), true);
    const HirExpressionId falseValue =
        addLiteralExpression(span, boolType(), false);
    HirIfExpression shortCircuit;
    shortCircuit.condition = left.id;
    if (value.op == BinaryOperator::LogicalAnd) {
      shortCircuit.thenBody = addBody(span, {}, right.id);
      shortCircuit.elseBody = addBody(span, {}, falseValue);
    } else {
      shortCircuit.thenBody = addBody(span, {}, trueValue);
      shortCircuit.elseBody = addBody(span, {}, right.id);
    }
    const HirExpressionId id =
        addExpression(span, boolType(), std::move(shortCircuit));
    return {id, boolType()};
    }
  }
  if (comparison && left.type == right.type && !logical) {
    auto findImplMethod = [&](HirTypeId receiverType,
                              const std::string &traitName,
                              const std::string &methodName)
        -> std::pair<const ImplTemplate *, const MethodDeclRef *> {
      const auto key = receiverKeyAndArgs(receiverType);
      if (!key)
        return {nullptr, nullptr};
      for (const auto &impl : implTemplates_) {
        if (impl.traitName != traitName || impl.targetKey != key->first)
          continue;
        for (const auto &method : impl.methods) {
          if (method.function != nullptr &&
              method.function->signature.name.name == methodName)
            return {&impl, &method};
        }
      }
      return {nullptr, nullptr};
    };
    auto callOperatorMethod = [&](const ImplTemplate &impl,
                                  const MethodDeclRef &method,
                                  const ExprResult &lhs,
                                  const ExprResult &rhs,
                                  HirTypeId resultType)
        -> std::optional<HirExpressionId> {
      frontend::CallExpr dummy;
      auto plan = planMethodCall(impl, method, lhs.type, std::nullopt, dummy,
                                 false, std::nullopt, state, span);
      if (!plan)
        return std::nullopt;
      finalizePlanEnv(*plan, span);
      const std::string qualified = implMethodQualifiedName(
          impl, method.function->signature.name.name);
      const HirFunctionId functionId =
          ensurePlanFunction(*plan, qualified, qualified, span);
      const auto callable = callableFromFunction(functionId);
      if (!callable)
        return std::nullopt;
      HirCallExpression call;
      call.target = HirDirectCallTarget{functionId};
      call.arguments = {lhs.id, rhs.id};
      return addExpression(span, callable->returnType, std::move(call));
    };
    auto isAlias = [&](HirTypeId type) -> std::optional<HirTypeId> {
      const auto *node = hir_.find(type);
      if (node == nullptr)
        return std::nullopt;
      if (const auto *named = std::get_if<HirNamedType>(&node->payload)) {
        const auto *decl = hir_.find(named->declaration);
        if (decl != nullptr) {
          if (const auto *alias =
                  std::get_if<HirTypeAliasDeclaration>(&decl->payload))
            return alias->target;
        }
      }
      return std::nullopt;
    };
    auto resolveForCompare = [&](HirTypeId type) {
      for (int depth = 0; depth < 16; ++depth) {
        const auto alias = isAlias(type);
        if (!alias)
          break;
        type = *alias;
      }
      return type;
    };
    const HirTypeId resolvedLeft = resolveForCompare(left.type);
    std::function<bool(HirTypeId)> compositeType = [&](HirTypeId type) -> bool {
      type = resolveForCompare(type);
      const auto *node = hir_.find(type);
      if (node == nullptr)
        return false;
      if (std::holds_alternative<HirTupleType>(node->payload) ||
          std::holds_alternative<HirArrayType>(node->payload))
        return true;
      const auto *named = std::get_if<HirNamedType>(&node->payload);
      if (named == nullptr)
        return false;
      const auto *info = declInfo(named->declaration);
      if (info != nullptr && (info->isEnum || info->optionResultStruct))
        return true;
      const auto *decl = hir_.find(named->declaration);
      if (decl == nullptr || !std::holds_alternative<HirStructDeclaration>(
                                 decl->payload))
        return false;
      return findImplMethod(type, "Eq", "eq").first != nullptr ||
             std::holds_alternative<HirStructDeclaration>(decl->payload);
    };
    const bool eqComparison = value.op == BinaryOperator::Equal ||
                              value.op == BinaryOperator::NotEqual;
    const bool orderedComparison =
        value.op == BinaryOperator::Less ||
        value.op == BinaryOperator::LessEqual ||
        value.op == BinaryOperator::Greater ||
        value.op == BinaryOperator::GreaterEqual;
    if (eqComparison && compositeType(resolvedLeft)) {
      const auto bindOperand = [&](ExprResult operand,
                                   const std::string &nameSeed,
                                   std::vector<HirStatement> &statements) {
        const std::uint32_t local = state.nextLocal++;
        const HirPatternId patternId = reservePattern(span, operand.type);
        hir_.patterns[patternId.value].payload = HirBindingPattern{
            nameSeed, HirBindingMode::Ref, std::nullopt, local};
        HirLetStatement let;
        let.pattern = patternId;
        let.initializer = operand.id;
        let.mutableBinding = false;
        statements.push_back({span, std::move(let)});
        return addExpression(span, operand.type,
                             HirLocalExpression{local});
      };
      std::function<bool(HirTypeId, int)> triviallyEqual =
          [&](HirTypeId type, int depth) -> bool {
        if (depth > 16)
          return false;
        type = resolveForCompare(type);
        const auto *node = hir_.find(type);
        if (node == nullptr)
          return false;
        if (const auto *tuple = std::get_if<HirTupleType>(&node->payload)) {
          for (const auto element : tuple->elements)
            if (!triviallyEqual(element, depth + 1))
              return false;
          return true;
        }
        if (const auto *array = std::get_if<HirArrayType>(&node->payload))
          return array->length == 0 ||
                 triviallyEqual(array->element, depth + 1);
        if (const auto *named = std::get_if<HirNamedType>(&node->payload)) {
          const auto *info = declInfo(named->declaration);
          if (info != nullptr &&
              (info->templateName == "Option" ||
               info->templateName == "Result") &&
              info->optionResultStruct)
            return false;
          const auto *decl = hir_.find(named->declaration);
          if (decl != nullptr &&
              (decl->name.rfind("String$", 0) == 0 ||
               (info != nullptr && info->templateName == "String")))
            return false;
          const auto *structure =
              decl == nullptr
                  ? nullptr
                  : std::get_if<HirStructDeclaration>(&decl->payload);
          if (structure != nullptr) {
            if (findImplMethod(type, "Eq", "eq").first != nullptr)
              return false;
            for (const auto &field : structure->fields)
              if (!triviallyEqual(field.type, depth + 1))
                return false;
            return true;
          }
        }
        return false;
      };
      std::function<HirExpressionId(HirTypeId, HirExpressionId,
                                    HirExpressionId, int)>
          buildEquality;
      buildEquality = [&](HirTypeId type, HirExpressionId lhs,
                          HirExpressionId rhs, int depth) -> HirExpressionId {
        type = resolveForCompare(type);
        const auto *node = hir_.find(type);
        if (node == nullptr || depth > 16)
          return addExpression(span, boolType(),
                               HirBinaryExpression{HirBinaryOperator::Equal,
                                                   lhs, rhs});
        if (triviallyEqual(type, 0))
          return addLiteralExpression(span, boolType(), true);
        if (const auto *tuple = std::get_if<HirTupleType>(&node->payload)) {
          HirExpressionId accumulated;
          for (std::size_t i = 0; i < tuple->elements.size(); ++i) {
            const HirTypeId elementType = tuple->elements[i];
            if (triviallyEqual(elementType, depth + 1))
              continue;
            const HirFunctionId getter =
                tupleGetHelper(type, static_cast<std::uint32_t>(i),
                               elementType, span, false);
            HirCallExpression lhsCall;
            lhsCall.target = HirDirectCallTarget{getter};
            lhsCall.arguments = {lhs};
            const HirExpressionId lhsElem = addExpression(
                span, elementType, std::move(lhsCall));
            HirCallExpression rhsCall;
            rhsCall.target = HirDirectCallTarget{getter};
            rhsCall.arguments = {rhs};
            const HirExpressionId rhsElem = addExpression(
                span, elementType, std::move(rhsCall));
            const HirExpressionId part = buildEquality(
                elementType, lhsElem, rhsElem, depth + 1);
            if (!accumulated.valid()) {
              accumulated = part;
            } else {
              accumulated = addExpression(
                  span, boolType(),
                  HirBinaryExpression{HirBinaryOperator::LogicalAnd,
                                      accumulated, part});
            }
          }
          if (!accumulated.valid())
            accumulated = addLiteralExpression(span, boolType(), true);
          return accumulated;
        }
        if (const auto *array = std::get_if<HirArrayType>(&node->payload)) {
          HirExpressionId accumulated;
          if (!triviallyEqual(array->element, depth + 1)) {
            for (std::uint64_t i = 0; i < array->length; ++i) {
              const HirExpressionId indexExpr = addLiteralExpression(
                  span, u64Type(), std::uint64_t{i});
              const HirExpressionId lhsElem = addExpression(
                  span, array->element,
                  HirIndexExpression{lhs, indexExpr});
              const HirExpressionId rhsElem = addExpression(
                  span, array->element,
                  HirIndexExpression{rhs, indexExpr});
              const HirExpressionId part = buildEquality(
                  array->element, lhsElem, rhsElem, depth + 1);
              if (!accumulated.valid()) {
                accumulated = part;
              } else {
                accumulated = addExpression(
                    span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::LogicalAnd,
                                        accumulated, part});
              }
            }
          }
          if (!accumulated.valid())
            accumulated = addLiteralExpression(span, boolType(), true);
          return accumulated;
        }
        if (const auto *named = std::get_if<HirNamedType>(&node->payload)) {
          const auto *decl = hir_.find(named->declaration);
          const auto *info = declInfo(named->declaration);
          if (info != nullptr && (info->isEnum || info->optionResultStruct)) {
            struct VariantShape {
              std::vector<HirFieldDeclaration> fields;
            };
            std::vector<VariantShape> variants;
            if (const auto *enumeration =
                    decl == nullptr
                        ? nullptr
                        : std::get_if<HirEnumDeclaration>(&decl->payload)) {
              for (const auto &variant : enumeration->variants)
                variants.push_back({variant.fields});
            } else if (info->optionResultStruct) {
              const bool isOption = info->templateName == "Option";
              VariantShape some;
              if (!info->args.empty()) {
                HirFieldDeclaration payload;
                payload.span = span;
                payload.name = "__payload";
                payload.type = info->args[0].type;
                payload.index = 0;
                some.fields.push_back(std::move(payload));
              }
              VariantShape none;
              if (!isOption && info->args.size() > 1) {
                HirFieldDeclaration payload;
                payload.span = span;
                payload.name = "__payload";
                payload.type = info->args[1].type;
                payload.index = 0;
                none.fields.push_back(std::move(payload));
              }
              variants.push_back(std::move(some));
              variants.push_back(std::move(none));
            }
            if (!variants.empty()) {
              std::function<HirExpressionId(std::size_t)> buildVariantChain =
                  [&](std::size_t variantIndex) -> HirExpressionId {
                if (variantIndex >= variants.size())
                  return addLiteralExpression(span, boolType(), false);
                const auto lhsIsVariant = makeVariantPredicate(
                    type, static_cast<std::uint32_t>(variantIndex), lhs,
                    span);
                const auto rhsIsVariant = makeVariantPredicate(
                    type, static_cast<std::uint32_t>(variantIndex), rhs,
                    span);
                HirExpressionId fieldsEqual;
                for (const auto &field : variants[variantIndex].fields) {
                  if (triviallyEqual(field.type, depth + 1))
                    continue;
                  const auto lhsField = makePayloadExtract(
                      type, static_cast<std::uint32_t>(variantIndex),
                      field.index, field.type, lhs, span);
                  const auto rhsField = makePayloadExtract(
                      type, static_cast<std::uint32_t>(variantIndex),
                      field.index, field.type, rhs, span);
                  const auto part = buildEquality(field.type, lhsField,
                                                   rhsField, depth + 1);
                  if (!fieldsEqual.valid()) {
                    fieldsEqual = part;
                  } else {
                    fieldsEqual = addExpression(
                        span, boolType(),
                        HirBinaryExpression{
                            HirBinaryOperator::LogicalAnd, fieldsEqual,
                            part});
                  }
                }
                if (!fieldsEqual.valid())
                  fieldsEqual =
                      addLiteralExpression(span, boolType(), true);
                const HirExpressionId sameVariant =
                    addExpression(span, boolType(),
                                  HirBinaryExpression{
                                      HirBinaryOperator::LogicalAnd,
                                      lhsIsVariant, rhsIsVariant});
                const HirExpressionId bothMatch = addExpression(
                    span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::LogicalAnd,
                                        sameVariant, fieldsEqual});
                const HirExpressionId ifExpr = addExpression(
                    span, boolType(),
                    [&]() {
                      HirIfExpression ife;
                      ife.condition = lhsIsVariant;
                      ife.thenBody = addBody(span, {}, bothMatch);
                      ife.elseBody =
                          addBody(span, {}, buildVariantChain(variantIndex + 1));
                      return ife;
                    }());
                return ifExpr;
              };
              return buildVariantChain(0);
            }
          }
          const auto *structure =
              decl == nullptr
                  ? nullptr
                  : std::get_if<HirStructDeclaration>(&decl->payload);
          if (structure != nullptr) {
            const bool stringType =
                decl != nullptr &&
                (decl->name.rfind("String$", 0) == 0 ||
                 (info != nullptr && info->templateName == "String"));
            if (stringType) {
              auto lhsView = callMethodByType(ExprResult{lhs, type}, "view",
                                              {}, state, span);
              auto rhsView = callMethodByType(ExprResult{rhs, type}, "view",
                                              {}, state, span);
              if (lhsView && rhsView) {
                return addExpression(
                    span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::Equal,
                                        lhsView->id, rhsView->id});
              }
            }
            std::vector<HirFieldDeclaration> fields = structure->fields;
            std::sort(fields.begin(), fields.end(),
                      [](const HirFieldDeclaration &a,
                         const HirFieldDeclaration &b) {
                        return a.index < b.index;
                      });
            HirExpressionId accumulated;
            for (const auto &field : fields) {
              if (triviallyEqual(field.type, depth + 1))
                continue;
              const HirExpressionId lhsField = addExpression(
                  span, field.type,
                  HirFieldExpression{lhs, field.name, field.index});
              const HirExpressionId rhsField = addExpression(
                  span, field.type,
                  HirFieldExpression{rhs, field.name, field.index});
              const HirExpressionId part =
                  buildEquality(field.type, lhsField, rhsField, depth + 1);
              if (!accumulated.valid()) {
                accumulated = part;
              } else {
                accumulated = addExpression(
                    span, boolType(),
                    HirBinaryExpression{HirBinaryOperator::LogicalAnd,
                                        accumulated, part});
              }
            }
            if (!accumulated.valid())
              accumulated = addLiteralExpression(span, boolType(), true);
            return accumulated;
          }
        }
        return addExpression(span, boolType(),
                             HirBinaryExpression{HirBinaryOperator::Equal,
                                                 lhs, rhs});
      };
      if (triviallyEqual(left.type, 0)) {
        const HirExpressionId constant = addLiteralExpression(
            span, boolType(), value.op == BinaryOperator::Equal);
        return {constant, boolType()};
      }
      std::vector<HirStatement> statements;
      const HirExpressionId lhsLocal =
          bindOperand(left, "__compare_lhs", statements);
      const HirExpressionId rhsLocal =
          bindOperand(right, "__compare_rhs", statements);
      HirExpressionId comparisonExpr =
          buildEquality(left.type, lhsLocal, rhsLocal, 0);
      if (value.op == BinaryOperator::NotEqual) {
        comparisonExpr = addExpression(
            span, boolType(),
            HirUnaryExpression{HirUnaryOperator::LogicalNot,
                               comparisonExpr});
      }
      if (statements.empty()) {
        return {comparisonExpr, boolType()};
      }
      const HirBodyId bodyId =
          addBody(span, std::move(statements), comparisonExpr);
      const HirExpressionId blockId = addExpression(
          span, boolType(), HirBlockExpression{bodyId});
      return {blockId, boolType()};
    }
    if (orderedComparison) {
      const auto method = findImplMethod(resolvedLeft, "Ord", "cmp");
      if (method.first != nullptr && method.second != nullptr) {
        const auto cmpId = callOperatorMethod(
            *method.first, *method.second, left, right, unitType());
        if (cmpId) {
          const auto callableType = hir_.expressions[cmpId->value].type;
          const auto decl = declarationOfType(callableType);
          const auto *info = decl ? declInfo(*decl) : nullptr;
          if (info != nullptr && info->isEnum) {
            auto variantExpr = [&](std::string_view name) -> HirExpressionId {
              const auto variant = enumVariantIndex(*info, name);
              if (!variant)
                return addLiteralExpression(span, boolType(), false);
              const auto constructed = makeVariantConstructor(
                  callableType, *variant, {}, span);
              return constructed.id;
            };
            const std::uint32_t local = state.nextLocal++;
            const HirPatternId patternId =
                reservePattern(span, callableType);
            hir_.patterns[patternId.value].payload = HirBindingPattern{
                "__compare_cmp", HirBindingMode::Value, std::nullopt, local};
            HirLetStatement let;
            let.pattern = patternId;
            let.initializer = *cmpId;
            let.mutableBinding = false;
            const HirExpressionId localRead = addExpression(
                span, callableType, HirLocalExpression{local});
            auto equalTo = [&](std::string_view name) {
              return addExpression(
                  span, boolType(),
                  HirBinaryExpression{HirBinaryOperator::Equal, localRead,
                                      variantExpr(name)});
            };
            HirExpressionId tail;
            if (value.op == BinaryOperator::Less) {
              tail = equalTo("Less");
            } else if (value.op == BinaryOperator::Greater) {
              tail = equalTo("Greater");
            } else if (value.op == BinaryOperator::LessEqual) {
              tail = addExpression(
                  span, boolType(),
                  HirBinaryExpression{HirBinaryOperator::LogicalOr,
                                      equalTo("Less"), equalTo("Equal")});
            } else {
              tail = addExpression(
                  span, boolType(),
                  HirBinaryExpression{HirBinaryOperator::LogicalOr,
                                      equalTo("Greater"), equalTo("Equal")});
            }
            const HirBodyId bodyId =
                addBody(span, {HirStatement{span, std::move(let)}}, tail);
            const HirExpressionId blockId = addExpression(
                span, boolType(), HirBlockExpression{bodyId});
            return {blockId, boolType()};
          }
        }
      }
    }
  }
  HirTypeId resultType = left.type;
  if (comparison || logical)
    resultType = boolType();
  const HirExpressionId id = addExpression(
      span, resultType, HirBinaryExpression{op, left.id, right.id});
  if (wrapping) {
    mirContext_.wrappingExpressions.insert(id.value);
    if (currentFn_ != nullptr)
      functionExtras_[currentFn_->function.value].wrappingExpressions.insert(
          id.value);
  } else if (currentFn_ != nullptr &&
             (value.op == BinaryOperator::Add ||
              value.op == BinaryOperator::Subtract ||
              value.op == BinaryOperator::Multiply)) {
    const auto *typeNode = hir_.find(resultType);
    const auto *primitive =
        typeNode == nullptr
            ? nullptr
            : std::get_if<HirPrimitiveType>(&typeNode->payload);
    if (primitive != nullptr && isIntegerKind(primitive->kind)) {
      const auto lhs = parseContractTerm(*value.left);
      const auto rhs = parseContractTerm(*value.right);
      if (lhs && rhs) {
        const auto range = integerRange(primitive->kind);
        FactOverflowObligation obligation;
        obligation.lhs = *lhs;
        obligation.rhs = *rhs;
        obligation.op =
            value.op == BinaryOperator::Add
                ? FactArithmeticOp::Add
                : value.op == BinaryOperator::Subtract
                      ? FactArithmeticOp::Subtract
                      : FactArithmeticOp::Multiply;
        obligation.minimumResult = range.first;
        obligation.maximumResult = range.second;
        obligation.span = span;
        obligation.description =
            "checked arithmetic overflow is not proven impossible";
        functionExtras_[currentFn_->function.value].overflows.push_back(
            std::move(obligation));
      }
    }
  }
  return {id, resultType};
}

ExprResult ModuleLowerer::lowerIndexExpression(
    const frontend::IndexExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  const auto base = lowerExpression(*value.object, std::nullopt, state);
  if (const auto tableKey = tableKeyTypes_.find(base.type.value);
      tableKey != tableKeyTypes_.end()) {
    const auto key = lowerExpression(*value.index, tableKey->second, state);
    const std::string helperName =
        "__zeno_enum_to_u64_" + std::to_string(syntheticCounter_++);
    const HirFunctionId helper =
        syntheticFunction(helperName, {tableKey->second}, u64Type(), span);
    HirCallExpression conversion;
    conversion.target = HirDirectCallTarget{helper};
    conversion.arguments = {key.id};
    const HirExpressionId numericIndex =
        addExpression(span, u64Type(), std::move(conversion));
    HirTypeId elementType = unitType();
    if (const auto *node = hir_.find(base.type)) {
      if (const auto *array = std::get_if<HirArrayType>(&node->payload))
        elementType = array->element;
    }
    const HirExpressionId id = addExpression(
        span, elementType, HirIndexExpression{base.id, numericIndex});
    return {id, elementType};
  }
  const auto index = lowerExpression(*value.index, u64Type(), state);
  HirTypeId elementType = unitType();
  if (const auto *node = hir_.find(base.type)) {
    if (const auto *array = std::get_if<HirArrayType>(&node->payload))
      elementType = array->element;
    else if (const auto *slice = std::get_if<HirSliceType>(&node->payload))
      elementType = slice->element;
  }
  if (expected && isIntegerKind(HirPrimitiveKind::I32)) {
    // expected does not change the element type.
  }
  const HirExpressionId id = addExpression(
      span, elementType, HirIndexExpression{base.id, index.id});
  return {id, elementType};
}

ExprResult ModuleLowerer::lowerFieldExpression(
    const frontend::FieldExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  // Enum variant value such as ParseError.Empty.
  if (!value.tupleIndex) {
    if (const auto *name = std::get_if<NameExpr>(&value.object->node)) {
      if (state.scopes.empty() ||
          state.scopes.back().bindings.find(name->name.name) ==
              state.scopes.back().bindings.end()) {
        const auto symbol =
            resolveTopLevelName(module_.id, name->name.name);
        if (symbol) {
          const auto *sym = package_.symbol(*symbol);
          if (sym != nullptr && sym->kind == ResolvedSymbolKind::Module) {
            const auto targetModule = package_.moduleForAlias(*symbol)
                                          ? package_.moduleForAlias(*symbol)
                                          : std::optional<std::uint32_t>(
                                                sym->moduleId);
            if (targetModule) {
              if (const auto member =
                      package_.topLevelSymbol(*targetModule, value.name.name)) {
                if (const auto decl = materializeConstSymbol(*member, span)) {
                  HirTypeId type = unitType();
                  if (const auto typeFound =
                          symbolConstTypes_.find(*member);
                      typeFound != symbolConstTypes_.end())
                    type = typeFound->second;
                  HirDeclarationExpression expr;
                  expr.declaration = *decl;
                  const HirExpressionId id =
                      addExpression(span, type, std::move(expr));
                  return {id, type};
                }
              }
            }
          }
          if (sym != nullptr && sym->kind == ResolvedSymbolKind::Enum) {
            const frontend::Item *item = package_.itemFor(*sym);
            const auto *enumeration =
                item == nullptr
                    ? nullptr
                    : std::get_if<frontend::EnumDecl>(&item->declaration);
            if (enumeration != nullptr) {
              HirTypeId enumType = unitType();
              std::vector<TypeArgValue> args;
              if (expected &&
                  declarationOfType(*expected) &&
                  declInfo(*declarationOfType(*expected)) &&
                  declInfo(*declarationOfType(*expected))->symbolId == *symbol) {
                enumType = *expected;
              } else {
                TemplateEnv env;
                fillDefaultTypeArguments(enumeration->generics, args, env, span);
                enumType = instantiateStructOrEnum(*symbol, args, span);
              }
              const auto decl = declarationOfType(enumType);
              const auto *info = decl ? declInfo(*decl) : nullptr;
              if (info != nullptr) {
                const auto variant =
                    enumVariantIndex(*info, value.name.name);
                if (variant) {
                  return makeVariantConstructor(enumType, *variant, {}, span);
                }
              }
            }
          }
        }
      }
    }
  }
  const auto base = lowerExpression(*value.object, std::nullopt, state);
  if (value.tupleIndex) {
    const HirTypeId elementType = [&]() -> HirTypeId {
      const auto *node = hir_.find(base.type);
      if (node == nullptr)
        return unitType();
      if (const auto *tuple = std::get_if<HirTupleType>(&node->payload)) {
        if (value.tupleIndexValue < tuple->elements.size())
          return tuple->elements[value.tupleIndexValue];
      }
      return unitType();
    }();
    const HirFunctionId helper = tupleGetHelper(
        base.type, static_cast<std::uint32_t>(value.tupleIndexValue),
        elementType, span);
    HirCallExpression call;
    call.target = HirDirectCallTarget{helper};
    call.arguments = {base.id};
    const HirExpressionId id =
        addExpression(span, elementType, std::move(call));
    return {id, elementType};
  }
  // Struct field lookup, including one level of projection wrapper fields.
  HirTypeId fieldType = unitType();
  std::uint32_t declarationIndex = 0;
  bool found = false;
  std::function<bool(HirTypeId)> lookup = [&](HirTypeId type) -> bool {
    const auto declId = declarationOfType(type);
    if (!declId)
      return false;
    const auto *declaration = hir_.find(*declId);
    if (declaration == nullptr)
      return false;
    if (const auto *structure =
            std::get_if<HirStructDeclaration>(&declaration->payload)) {
      for (const auto &field : structure->fields) {
        if (field.name == value.name.name) {
          fieldType = field.type;
          declarationIndex = field.index;
          return true;
        }
      }
    }
    if (auto inner = projectedInnerType(type)) {
      if (value.name.name == "value") {
        fieldType = *inner;
        declarationIndex = 0;
        return true;
      }
      if (lookup(*inner))
        return true;
    }
    return false;
  };
  found = lookup(base.type);
  if (!found) {
    problem("E0201", span,
            "unknown field: " + value.name.name);
    fieldType = unitType();
  }
  const HirExpressionId id = addExpression(
      span, fieldType,
      HirFieldExpression{base.id, value.name.name, declarationIndex});
  return {id, fieldType};
}

// __ZENO_SOURCE_LOWERING_IMPL4__

namespace {

AccessMode hirAccessFromAst(std::optional<frontend::AccessMode> access) {
  if (!access)
    return AccessMode::Read;
  switch (*access) {
  case frontend::AccessMode::Read: return AccessMode::Read;
  case frontend::AccessMode::Mut: return AccessMode::Write;
  case frontend::AccessMode::Move: return AccessMode::Move;
  }
  return AccessMode::Read;
}

const frontend::NamedType *
namedTypeNode(const frontend::TypeNode *node) {
  if (node == nullptr)
    return nullptr;
  return std::get_if<frontend::NamedType>(&node->node);
}

bool methodHasSelf(const frontend::FunctionDecl &decl) {
  return !decl.signature.parameters.empty() &&
         decl.signature.parameters.front().isSelf;
}

} // namespace

std::optional<std::pair<std::string, std::vector<TypeArgValue>>>
ModuleLowerer::receiverKeyAndArgs(HirTypeId type) {
  const auto *node = hir_.find(type);
  if (node == nullptr)
    return std::nullopt;
  if (const auto *named = std::get_if<HirNamedType>(&node->payload)) {
    const auto *info = declInfo(named->declaration);
    if (info == nullptr)
      return std::nullopt;
    return std::make_pair("sym:" + std::to_string(info->symbolId), info->args);
  }
  if (const auto *slice = std::get_if<HirSliceType>(&node->payload)) {
    const auto symbolId = preludeSymbol(slice->mutableSlice ? "MutSlice" : "Slice");
    std::string key = symbolId ? "sym:" + std::to_string(*symbolId)
                               : std::string(slice->mutableSlice ? "prim:MutSlice"
                                                                 : "prim:Slice");
    TypeArgValue arg;
    arg.type = slice->element;
    return std::make_pair(key, std::vector<TypeArgValue>{arg});
  }
  if (const auto *array = std::get_if<HirArrayType>(&node->payload)) {
    const auto symbolId = preludeSymbol("Array");
    std::string key =
        symbolId ? "sym:" + std::to_string(*symbolId) : "prim:Array";
    TypeArgValue element;
    element.type = array->element;
    TypeArgValue length;
    length.isConst = true;
    length.type = u64Type();
    length.value = std::uint64_t{array->length};
    return std::make_pair(key, std::vector<TypeArgValue>{element, length});
  }
  if (const auto *primitive = std::get_if<HirPrimitiveType>(&node->payload)) {
    if (primitive->kind == HirPrimitiveKind::String) {
      const auto textSymbol = preludeSymbol("Text");
      if (textSymbol)
        return std::make_pair("sym:" + std::to_string(*textSymbol),
                              std::vector<TypeArgValue>{});
      return std::make_pair(std::string("prim:Text"),
                            std::vector<TypeArgValue>{});
    }
    return std::make_pair(
        "prim:" + std::string(primitiveName(primitive->kind)),
        std::vector<TypeArgValue>{});
  }
  return std::nullopt;
}

void ModuleLowerer::bindImplGenerics(const ImplTemplate &impl,
                                     HirTypeId receiverType, TemplateEnv &env,
                                     const SourceSpan &span) {
  env.types["Self"] = receiverType;
  const auto keyAndArgs = receiverKeyAndArgs(receiverType);
  if (!keyAndArgs)
    return;
  const auto &args = keyAndArgs->second;
  std::unordered_map<std::string, std::size_t> genericSlots;
  for (std::size_t i = 0;
       i < impl.targetPatternArgs.size() && i < args.size(); ++i) {
    const frontend::TypeNode *pattern = impl.targetPatternArgs[i].second;
    const auto *named = namedTypeNode(pattern);
    if (named == nullptr || named->path.size() != 1)
      continue;
    const std::string &name = named->path[0].name;
    if (std::find(impl.implGenerics.begin(), impl.implGenerics.end(), name) !=
        impl.implGenerics.end()) {
      if (args[i].isConst)
        env.consts[name] = {args[i].type, args[i].value};
      else
        env.types[name] = args[i].type;
    }
  }
  const frontend::ImplDecl *decl = impl.declaration;
  if (decl == nullptr)
    return;
  // Bind remaining impl generic parameters from defaults or owner slot names.
  const std::vector<frontend::GenericParameter> *ownerParams = nullptr;
  if (impl.targetSymbol) {
    const auto *item = package_.itemForSymbolId(*impl.targetSymbol);
    if (item != nullptr) {
      if (const auto *record =
              std::get_if<frontend::RecordDecl>(&item->declaration))
        ownerParams = &record->generics;
      else if (const auto *enumeration =
                   std::get_if<frontend::EnumDecl>(&item->declaration))
        ownerParams = &enumeration->generics;
    }
  }
  for (const auto &parameter : decl->generics) {
    const std::string &name = parameter.name.name;
    if (parameter.kind == GenericParameter::Kind::Const) {
      if (env.consts.contains(name))
        continue;
      if (ownerParams != nullptr) {
        for (std::size_t j = 0; j < ownerParams->size() && j < args.size(); ++j) {
          if ((*ownerParams)[j].name.name == name && args[j].isConst) {
            env.consts[name] = {args[j].type, args[j].value};
            break;
          }
        }
      }
      if (!env.consts.contains(name)) {
        const HirTypeId type = parameter.constType
                                   ? lowerType(*parameter.constType, env, span)
                                   : u64Type();
        env.consts[name] = {type, HirConstValue{std::uint64_t{0}}};
      }
      continue;
    }
    if (env.types.contains(name))
      continue;
    if (ownerParams != nullptr) {
      for (std::size_t j = 0; j < ownerParams->size() && j < args.size(); ++j) {
        if ((*ownerParams)[j].name.name == name && !args[j].isConst) {
          env.types[name] = args[j].type;
          break;
        }
      }
    }
    if (!env.types.contains(name)) {
      if (parameter.defaultType)
        env.types[name] = lowerType(*parameter.defaultType, env, span);
      else
        env.types[name] = unitType();
    }
  }
}

std::optional<HirTypeId> ModuleLowerer::genericBoundFunctionType(
    const frontend::GenericParameter &parameter, const TemplateEnv &env,
    const std::unordered_set<std::string> &genericNames,
    const SourceSpan &span) {
  for (const auto &bound : parameter.bounds) {
    const auto *named = namedTypeNode(bound.get());
    if (named == nullptr || named->path.empty())
      continue;
    const std::string &leaf = named->path.back().name;
    if (leaf != "Fn" && leaf != "MutFn" && leaf != "OnceFn")
      continue;
    if (named->arguments.empty())
      continue;
    const auto &argument = named->arguments.front();
    if (argument.kind != frontend::GenericArgument::Kind::Type ||
        argument.type == nullptr)
      continue;
    const auto *fnAst = std::get_if<frontend::FunctionType>(&argument.type->node);
    if (fnAst == nullptr)
      continue;
    // Only resolve the bound once every mentioned generic has a binding.
    std::function<bool(const frontend::TypeNode &)> unresolved =
        [&](const frontend::TypeNode &node) -> bool {
      return std::visit(
          Overloaded{
              [&](const frontend::NamedType &namedType) -> bool {
                if (namedType.path.size() == 1 &&
                    genericNames.contains(namedType.path[0].name) &&
                    !env.types.contains(namedType.path[0].name) &&
                    !env.consts.contains(namedType.path[0].name))
                  return true;
                for (const auto &arg : namedType.arguments)
                  if (arg.kind == frontend::GenericArgument::Kind::Type &&
                      arg.type != nullptr && unresolved(*arg.type))
                    return true;
                return false;
              },
              [&](const frontend::FunctionType &fn) -> bool {
                for (const auto &p : fn.parameters)
                  if (p.type != nullptr && unresolved(*p.type))
                    return true;
                return fn.returnType && fn.returnType->type != nullptr &&
                       unresolved(*fn.returnType->type);
              },
              [&](const frontend::TupleType &tuple) -> bool {
                for (const auto &el : tuple.elements)
                  if (el != nullptr && unresolved(*el))
                    return true;
                return false;
              },
              [&](const frontend::DynType &) -> bool { return false; },
              [&](const frontend::InvalidType &) -> bool { return false; }},
          node.node);
    };
    if (unresolved(*argument.type))
      continue;
    const HirTypeId lowered = lowerType(*argument.type, env, span);
    if (lowered.valid())
      return lowered;
  }
  return std::nullopt;
}

void ModuleLowerer::inferGenericBoundInference(
    const frontend::GenericParameter &parameter, HirTypeId concreteType,
    TemplateEnv &env, const std::unordered_set<std::string> &genericNames,
    const SourceSpan &span) {
  auto *actualNode = hir_.find(concreteType);
  const auto *actualFn =
      actualNode == nullptr ? nullptr
                            : std::get_if<HirFunctionType>(&actualNode->payload);
  if (actualFn == nullptr)
    return;
  for (const auto &bound : parameter.bounds) {
    const auto *named = namedTypeNode(bound.get());
    if (named == nullptr || named->path.empty())
      continue;
    const std::string &leaf = named->path.back().name;
    if (leaf != "Fn" && leaf != "MutFn" && leaf != "OnceFn")
      continue;
    if (named->arguments.empty())
      continue;
    const auto &argument = named->arguments.front();
    if (argument.kind != frontend::GenericArgument::Kind::Type ||
        argument.type == nullptr)
      continue;
    const auto *boundFn =
        std::get_if<frontend::FunctionType>(&argument.type->node);
    if (boundFn == nullptr)
      continue;
    const std::size_t count =
        std::min(boundFn->parameters.size(), actualFn->parameters.size());
    for (std::size_t i = 0; i < count; ++i) {
      if (boundFn->parameters[i].type != nullptr)
        inferGenericEnv(*boundFn->parameters[i].type, actualFn->parameters[i],
                        env, genericNames, span);
    }
    if (boundFn->returnType && boundFn->returnType->type != nullptr)
      inferGenericEnv(*boundFn->returnType->type, actualFn->result, env,
                      genericNames, span);
  }
}

void ModuleLowerer::inferGenericEnv(
    const frontend::TypeNode &pattern, HirTypeId concrete, TemplateEnv &env,
    const std::unordered_set<std::string> &genericNames,
    const SourceSpan &span) {
  if (!concrete.valid())
    return;
  std::visit(
      Overloaded{
          [&](const frontend::InvalidType &) {},
          [&](const frontend::DynType &) {},
          [&](const frontend::TupleType &tuple) {
            const auto *node = hir_.find(concrete);
            const auto *concreteTuple =
                node == nullptr
                    ? nullptr
                    : std::get_if<HirTupleType>(&node->payload);
            if (concreteTuple == nullptr)
              return;
            for (std::size_t i = 0;
                 i < tuple.elements.size() &&
                 i < concreteTuple->elements.size();
                 ++i) {
              if (tuple.elements[i] != nullptr)
                inferGenericEnv(*tuple.elements[i],
                                concreteTuple->elements[i], env, genericNames,
                                span);
            }
          },
          [&](const frontend::FunctionType &function) {
            const auto *node = hir_.find(concrete);
            const auto *concreteFn =
                node == nullptr
                    ? nullptr
                    : std::get_if<HirFunctionType>(&node->payload);
            if (concreteFn == nullptr)
              return;
            for (std::size_t i = 0;
                 i < function.parameters.size() &&
                 i < concreteFn->parameters.size();
                 ++i) {
              if (function.parameters[i].type != nullptr)
                inferGenericEnv(*function.parameters[i].type,
                                concreteFn->parameters[i], env, genericNames,
                                span);
            }
            if (function.returnType &&
                function.returnType->type != nullptr)
              inferGenericEnv(*function.returnType->type,
                              concreteFn->result, env, genericNames, span);
          },
          [&](const frontend::NamedType &named) {
            if (named.path.size() == 1) {
              const std::string &name = named.path[0].name;
              if (genericNames.contains(name)) {
                if (!env.types.contains(name) && !env.consts.contains(name))
                  env.types[name] = concrete;
                return;
              }
              if (primitiveKindForName(name) || name == "Text" ||
                  name == "Bytes" || name == "MutBytes" || name == "Buffer")
                return;
              const std::string &tail = name;
              const auto *node = hir_.find(concrete);
              if ((tail == "Slice" || tail == "MutSlice") &&
                  node != nullptr) {
                if (const auto *slice =
                        std::get_if<HirSliceType>(&node->payload)) {
                  if (!named.arguments.empty() &&
                      named.arguments[0].kind ==
                          frontend::GenericArgument::Kind::Type &&
                      named.arguments[0].type != nullptr)
                    inferGenericEnv(*named.arguments[0].type, slice->element,
                                    env, genericNames, span);
                }
                return;
              }
              if (tail == "Array" && node != nullptr) {
                if (const auto *array =
                        std::get_if<HirArrayType>(&node->payload)) {
                  if (!named.arguments.empty() &&
                      named.arguments[0].kind ==
                          frontend::GenericArgument::Kind::Type &&
                      named.arguments[0].type != nullptr)
                    inferGenericEnv(*named.arguments[0].type, array->element,
                                    env, genericNames, span);
                }
                return;
              }
            }
            const auto resolved = resolvePath(module_.id, named.path);
            std::optional<std::uint32_t> symbolId = resolved.symbolId;
            if (!symbolId && !named.path.empty())
              symbolId = preludeSymbol(named.path.back().name);
            if (!symbolId)
              return;
            const auto *symbol = package_.symbol(*symbolId);
            if (symbol == nullptr)
              return;
            const auto *node = hir_.find(concrete);
            const auto *concreteNamed =
                node == nullptr
                    ? nullptr
                    : std::get_if<HirNamedType>(&node->payload);
            if (concreteNamed == nullptr)
              return;
            const auto *info = declInfo(concreteNamed->declaration);
            if (info == nullptr || info->symbolId != *symbolId)
              return;
            for (std::size_t i = 0;
                 i < named.arguments.size() && i < info->args.size(); ++i) {
              const auto &argument = named.arguments[i];
              if (argument.kind == frontend::GenericArgument::Kind::Type &&
                  argument.type != nullptr && !info->args[i].isConst) {
                inferGenericEnv(*argument.type, info->args[i].type, env,
                                genericNames, span);
              } else if (argument.kind ==
                             frontend::GenericArgument::Kind::Type &&
                         argument.type != nullptr && info->args[i].isConst) {
                const auto *argNamed = namedTypeNode(argument.type.get());
                if (argNamed != nullptr && argNamed->path.size() == 1 &&
                    genericNames.contains(argNamed->path[0].name) &&
                    !env.consts.contains(argNamed->path[0].name)) {
                  env.consts[argNamed->path[0].name] = {info->args[i].type,
                                                        info->args[i].value};
                }
              }
            }
          }},
      pattern.node);
}

std::optional<HirTypeId>
ModuleLowerer::peekExpressionType(const frontend::Expr &expr,
                                 const FnState &state) {
  return std::visit(
      Overloaded{
          [&](const frontend::InvalidExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::LiteralExpr &value) -> std::optional<HirTypeId> {
            switch (value.literal.kind) {
            case frontend::Literal::Kind::Boolean:
              return boolType();
            case frontend::Literal::Kind::Character:
              return primitiveType(HirPrimitiveKind::Char);
            case frontend::Literal::Kind::String:
              return textType();
            case frontend::Literal::Kind::Float:
              return primitiveType(HirPrimitiveKind::F64);
            case frontend::Literal::Kind::Integer:
              if (!value.literal.suffix.empty()) {
                if (const auto kind =
                        primitiveKindForName(value.literal.suffix))
                  return primitiveType(*kind);
              }
              return primitiveType(HirPrimitiveKind::I32);
            }
            return std::nullopt;
          },
          [&](const frontend::StringLiteralExpr &)
              -> std::optional<HirTypeId> { return textType(); },
          [&](const frontend::NameExpr &value) -> std::optional<HirTypeId> {
            if (const auto binding = lookupLocal(state, value.name.name))
              return binding->type;
            if (const auto symbol =
                    resolveTopLevelName(module_.id, value.name.name)) {
              if (const auto found = symbolConstTypes_.find(*symbol);
                  found != symbolConstTypes_.end())
                return found->second;
            }
            return std::nullopt;
          },
          [&](const frontend::EnumShortExpr &)
              -> std::optional<HirTypeId> { return std::nullopt; },
          [&](const frontend::HoleExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::TupleExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::ParenExpr &value) -> std::optional<HirTypeId> {
            return peekExpressionType(*value.expression, state);
          },
          [&](const frontend::ArrayExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::CallExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::FieldExpr &value) -> std::optional<HirTypeId> {
            if (!value.tupleIndex) {
              if (const auto *name = std::get_if<frontend::NameExpr>(
                      &value.object->node)) {
                if (!lookupLocal(state, name->name.name)) {
                  if (const auto symbol =
                          resolveTopLevelName(module_.id, name->name.name)) {
                    const auto *sym = package_.symbol(*symbol);
                    if (sym != nullptr &&
                        sym->kind == ResolvedSymbolKind::Enum) {
                      const auto *item = package_.itemFor(*sym);
                      const auto *enumeration =
                          item == nullptr
                              ? nullptr
                              : std::get_if<frontend::EnumDecl>(
                                    &item->declaration);
                      if (enumeration != nullptr &&
                          enumeration->generics.empty())
                        return instantiateStructOrEnum(*symbol, {},
                                                       moduleSpan_);
                    }
                  }
                }
              }
            }
            const auto base = peekExpressionType(*value.object, state);
            if (!base)
              return std::nullopt;
            if (value.tupleIndex) {
              const auto *node = hir_.find(*base);
              if (node != nullptr) {
                if (const auto *tuple =
                        std::get_if<HirTupleType>(&node->payload);
                    tuple != nullptr &&
                    value.tupleIndexValue < tuple->elements.size())
                  return tuple->elements[value.tupleIndexValue];
              }
              return std::nullopt;
            }
            const auto *node = hir_.find(*base);
            if (node == nullptr)
              return std::nullopt;
            if (const auto *named =
                    std::get_if<HirNamedType>(&node->payload)) {
              const auto *decl = hir_.find(named->declaration);
              if (decl != nullptr) {
                if (const auto *structure =
                        std::get_if<HirStructDeclaration>(&decl->payload)) {
                  for (const auto &field : structure->fields)
                    if (field.name == value.name.name)
                      return field.type;
                }
              }
            }
            return std::nullopt;
          },
          [&](const frontend::IndexExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::TryExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::CastExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::UnaryExpr &value) -> std::optional<HirTypeId> {
            return peekExpressionType(*value.operand, state);
          },
          [&](const frontend::BinaryExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::IsExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::AwaitExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::AccessExpr &value) -> std::optional<HirTypeId> {
            return peekExpressionType(*value.place, state);
          },
          [&](const frontend::GenericArgsExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::ClosureExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::StructLiteralExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::IfExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::MatchExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::LoopExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::TrustBlockExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          },
          [&](const frontend::BlockExpr &) -> std::optional<HirTypeId> {
            return std::nullopt;
          }},
      expr.node);
}

std::optional<ModuleLowerer::ResolvedCallable>
ModuleLowerer::callableFromFunction(HirFunctionId id) const {
  const auto *function = hir_.find(id);
  if (function == nullptr)
    return std::nullopt;
  ResolvedCallable callable;
  callable.functionId = id;
  callable.returnType = function->returnType;
  for (const auto &parameter : function->parameters) {
    callable.parameterTypes.push_back(parameter.type);
    callable.parameterAccesses.push_back(parameter.access);
    callable.parameterIsSelf.push_back(parameter.isSelf);
    std::string name = "arg";
    if (const auto *pattern = hir_.find(parameter.pattern)) {
      if (const auto *binding =
              std::get_if<HirBindingPattern>(&pattern->payload))
        name = binding->name;
    }
    callable.parameterNames.push_back(name);
  }
  callable.hasSelf = !function->parameters.empty() &&
                     function->parameters.front().isSelf;
  return callable;
}

std::optional<ModuleLowerer::MethodPlan> ModuleLowerer::planMethodCall(
    const ImplTemplate &impl, const MethodDeclRef &method,
    std::optional<HirTypeId> receiverType,
    std::optional<std::uint32_t> baseSymbolId, const frontend::CallExpr &call,
    bool isStatic, std::optional<HirTypeId> expected, FnState &state,
    const SourceSpan &span) {
  if (method.function == nullptr)
    return std::nullopt;
  const frontend::FunctionDecl &decl = *method.function;
  MethodPlan plan;
  plan.impl = &impl;
  plan.method = &method;
  if (receiverType)
    bindImplGenerics(impl, *receiverType, plan.env, span);
  else
    plan.env.types["Self"] = unitType();

  std::unordered_set<std::string> genericNames;
  for (const auto &name : impl.implGenerics) {
    genericNames.insert(name);
    plan.genericNames.push_back(name);
  }
  for (const auto &parameter : decl.signature.generics) {
    genericNames.insert(parameter.name.name);
    plan.genericNames.push_back(parameter.name.name);
    plan.genericIsConst.push_back(parameter.kind ==
                                 GenericParameter::Kind::Const);
  }
  // Bind impl defaults/design before inference.
  if (receiverType)
    bindImplGenerics(impl, *receiverType, plan.env, span);
  if (expected && decl.signature.returnType.present() &&
      decl.signature.returnType.type != nullptr) {
    inferGenericEnv(*decl.signature.returnType.type, *expected, plan.env,
                    genericNames, span);
  }
  const bool hasSelf = methodHasSelf(decl);
  const std::size_t parameterStart = hasSelf ? 1 : 0;
  plan.preLoweredArgs.resize(call.arguments.size());
  auto mentionsUnbound = [&](const auto &self, const frontend::TypeNode &node) -> bool {
    return std::visit(
        Overloaded{
            [&](const frontend::InvalidType &) { return false; },
            [&](const frontend::DynType &) { return false; },
            [&](const frontend::NamedType &named) {
              if (named.path.size() == 1 &&
                  genericNames.contains(named.path[0].name))
                return !plan.env.types.contains(named.path[0].name) &&
                       !plan.env.consts.contains(named.path[0].name);
              for (const auto &argument : named.arguments) {
                if (argument.kind == frontend::GenericArgument::Kind::Type &&
                    argument.type != nullptr &&
                    self(self, *argument.type))
                  return true;
              }
              return false;
            },
            [&](const frontend::TupleType &tuple) {
              for (const auto &element : tuple.elements)
                if (element != nullptr && self(self, *element))
                  return true;
              return false;
            },
            [&](const frontend::FunctionType &function) {
              for (const auto &parameter : function.parameters)
                if (parameter.type != nullptr && self(self, *parameter.type))
                  return true;
              return function.returnType && function.returnType->type != nullptr &&
                     self(self, *function.returnType->type);
            }},
        node.node);
  };
  auto findGenericParameter =
      [&](const std::string &name) -> const frontend::GenericParameter * {
    for (const auto &parameter : decl.signature.generics)
      if (parameter.name.name == name)
        return &parameter;
    if (impl.declaration != nullptr)
      for (const auto &parameter : impl.declaration->generics)
        if (parameter.name.name == name)
          return &parameter;
    return nullptr;
  };
  auto expectedForParameter =
      [&](const frontend::TypeNode &node) -> std::optional<HirTypeId> {
    if (const auto *named = namedTypeNode(&node);
        named != nullptr && named->path.size() == 1) {
      const std::string &name = named->path[0].name;
      if (genericNames.contains(name)) {
        if (const auto found = plan.env.types.find(name);
            found != plan.env.types.end())
          return found->second;
        if (const auto *generic = findGenericParameter(name)) {
          if (const auto bound = genericBoundFunctionType(
                  *generic, plan.env, genericNames, span)) {
            plan.env.types[name] = *bound;
            return *bound;
          }
        }
        return std::nullopt;
      }
    }
    if (!mentionsUnbound(mentionsUnbound, node))
      return lowerType(node, plan.env, span);
    return std::nullopt;
  };
  for (std::size_t i = 0; i < call.arguments.size(); ++i) {
    const std::size_t parameterIndex = parameterStart + i;
    if (parameterIndex >= decl.signature.parameters.size())
      continue;
    const auto &parameter = decl.signature.parameters[parameterIndex];
    if (parameter.type == nullptr || call.arguments[i] == nullptr)
      continue;
    const bool closureArgument =
        std::holds_alternative<frontend::ClosureExpr>(
            call.arguments[i]->node);
    if (closureArgument) {
      if (const auto expectedType =
              expectedForParameter(*parameter.type)) {
        const ExprResult lowered =
            lowerExpression(*call.arguments[i], *expectedType, state);
        plan.preLoweredArgs[i] = lowered;
        inferGenericEnv(*parameter.type, lowered.type, plan.env, genericNames,
                        span);
        if (const auto *named = namedTypeNode(parameter.type.get());
            named != nullptr && named->path.size() == 1 &&
            genericNames.contains(named->path[0].name)) {
          if (const auto *generic =
                  findGenericParameter(named->path[0].name)) {
            if (const auto found =
                    plan.env.types.find(named->path[0].name);
                found != plan.env.types.end())
              inferGenericBoundInference(*generic, found->second, plan.env,
                                         genericNames, span);
          }
        }
        continue;
      }
    }
    bool unresolved = mentionsUnbound(mentionsUnbound, *parameter.type);
    if (!unresolved) {
      // Peek inference can still bind generics that appear in other params.
      if (const auto peeked = peekExpressionType(*call.arguments[i], state)) {
        const auto before = plan.env.types.size();
        (void)before;
        inferGenericEnv(*parameter.type, *peeked, plan.env, genericNames, span);
        unresolved = mentionsUnbound(mentionsUnbound, *parameter.type);
      }
    }
    if (unresolved) {
      std::optional<HirTypeId> argumentExpected;
      if (closureArgument)
        argumentExpected = expectedForParameter(*parameter.type);
      const ExprResult lowered =
          lowerExpression(*call.arguments[i], argumentExpected, state);
      plan.preLoweredArgs[i] = lowered;
      inferGenericEnv(*parameter.type, lowered.type, plan.env, genericNames,
                      span);
      if (const auto *named = namedTypeNode(parameter.type.get());
          named != nullptr && named->path.size() == 1 &&
          genericNames.contains(named->path[0].name)) {
        if (const auto *generic = findGenericParameter(named->path[0].name)) {
          if (const auto found = plan.env.types.find(named->path[0].name);
              found != plan.env.types.end())
            inferGenericBoundInference(*generic, found->second, plan.env,
                                       genericNames, span);
        }
      }
    }
  }
  // Fill any remaining method/impl generics with defaults or placeholders.
  auto fillParameter = [&](const frontend::GenericParameter &parameter) {
    const std::string &name = parameter.name.name;
    if (parameter.kind == GenericParameter::Kind::Const) {
      if (plan.env.consts.contains(name))
        return;
      const HirTypeId type = parameter.constType
                                 ? lowerType(*parameter.constType, plan.env, span)
                                 : u64Type();
      plan.env.consts[name] = {type, HirConstValue{std::uint64_t{0}}};
    } else if (!plan.env.types.contains(name)) {
      if (const auto bound = genericBoundFunctionType(
              parameter, plan.env, genericNames, span))
        plan.env.types[name] = *bound;
      else if (parameter.defaultType)
        plan.env.types[name] =
            lowerType(*parameter.defaultType, plan.env, span);
      else
        plan.env.types[name] = unitType();
    }
  };
  for (const auto &parameter : decl.signature.generics)
    fillParameter(parameter);
  if (impl.declaration != nullptr)
    for (const auto &parameter : impl.declaration->generics)
      fillParameter(parameter);
  if (!receiverType) {
    // Construct Self from bound owner arguments when possible.
    if (baseSymbolId) {
      const auto *item = package_.itemForSymbolId(*baseSymbolId);
      const std::vector<frontend::GenericParameter> *ownerParams = nullptr;
      if (item != nullptr) {
        if (const auto *record =
                std::get_if<frontend::RecordDecl>(&item->declaration))
          ownerParams = &record->generics;
        else if (const auto *enumeration =
                     std::get_if<frontend::EnumDecl>(&item->declaration))
          ownerParams = &enumeration->generics;
        else if (const auto *alias =
                     std::get_if<frontend::TypeAliasDecl>(&item->declaration))
          ownerParams = &alias->generics;
      }
      if (ownerParams != nullptr) {
        std::vector<TypeArgValue> args;
        bool allKnown = true;
        for (const auto &param : *ownerParams) {
          if (param.kind == GenericParameter::Kind::Const) {
            const auto found = plan.env.consts.find(param.name.name);
            if (found == plan.env.consts.end()) {
              allKnown = false;
              break;
            }
            TypeArgValue value;
            value.isConst = true;
            value.type = found->second.type;
            value.value = found->second.value;
            args.push_back(value);
          } else {
            const auto found = plan.env.types.find(param.name.name);
            if (found == plan.env.types.end()) {
              allKnown = false;
              break;
            }
            TypeArgValue value;
            value.type = found->second;
            args.push_back(value);
          }
        }
        if (allKnown) {
          const HirTypeId self =
              instantiateStructOrEnum(*baseSymbolId, args, span);
          plan.env.types["Self"] = self;
          plan.selfType = self;
        } else {
          plan.selfType = unitType();
        }
      } else {
        plan.selfType = unitType();
      }
    } else {
      plan.selfType = unitType();
    }
  } else {
    plan.selfType = *receiverType;
  }
  if (const auto found = plan.env.types.find("Self");
      found != plan.env.types.end())
    plan.selfType = found->second;
  (void)isStatic;
  return plan;
}

std::string ModuleLowerer::modulePathText() const {
  return module_.modulePath.empty() ? module_.displayPath : module_.modulePath;
}

std::string ModuleLowerer::moduleLocalSymbolName(const std::string &base) const {
  const std::string path = modulePathText();
  if (path.empty())
    return base;
  return base + "$m$" + stableShortHash(path);
}

std::string ModuleLowerer::canonicalTypeKey(HirTypeId type) const {
  std::unordered_set<std::uint32_t> active;
  return canonicalTypeKeyRecursive(type, active);
}

std::string ModuleLowerer::canonicalTypeKeyRecursive(
    HirTypeId type, std::unordered_set<std::uint32_t> &active) const {
  if (!type.valid())
    return "invalid";
  if (!active.insert(type.value).second)
    return "cycle";
  const auto *node = hir_.find(type);
  std::string result;
  if (node == nullptr) {
    result = "dangling";
  } else {
    result = std::visit(
        Overloaded{
            [](const HirPrimitiveType &value) {
              return "p" + std::string(primitiveName(value.kind));
            },
            [&](const HirNamedType &value) -> std::string {
              if (const auto *info = declInfo(value.declaration)) {
                const auto *symbol = package_.symbol(info->symbolId);
                std::string out = "n";
                if (symbol != nullptr)
                  out += symbol->qualifiedName.empty() ? symbol->name
                                                       : symbol->qualifiedName;
                else
                  out += info->templateName;
                out += "<";
                for (const auto &argument : info->args) {
                  if (argument.isConst) {
                    out += "k" + constValueKey(argument.value) + ":" +
                           canonicalTypeKeyRecursive(argument.type, active) +
                           ";";
                  } else {
                    out +=
                        canonicalTypeKeyRecursive(argument.type, active) + ";";
                  }
                }
                out += ">";
                return out;
              }
              if (const auto found = canonicalTypes_.find(type.value);
                  found != canonicalTypes_.end())
                return "c" + found->second;
              const auto *declaration = hir_.find(value.declaration);
              std::string out =
                  "d" + (declaration == nullptr ? std::string("?")
                                                : declaration->name);
              out += "<";
              for (const auto &argument : value.arguments) {
                if (const auto *typeArg =
                        std::get_if<HirTypeGenericArgument>(&argument)) {
                  out += canonicalTypeKeyRecursive(typeArg->type, active) + ";";
                } else if (const auto *constArg =
                               std::get_if<HirConstGenericArgument>(&argument)) {
                  out += "k" + constValueKey(constArg->value) + ":" +
                         canonicalTypeKeyRecursive(constArg->type, active) + ";";
                } else if (const auto *life =
                               std::get_if<HirLifetimeGenericArgument>(
                                   &argument)) {
                  out += "l" +
                         std::to_string(static_cast<unsigned>(life->kind)) +
                         ":" + std::to_string(life->binder) + ";";
                }
              }
              out += ">";
              return out;
            },
            [&](const HirTupleType &value) {
              std::string out = "t(";
              for (const auto element : value.elements)
                out += canonicalTypeKeyRecursive(element, active) + ",";
              return out + ")";
            },
            [&](const HirArrayType &value) {
              return "a[" + canonicalTypeKeyRecursive(value.element, active) +
                     ";" + std::to_string(value.length) + "]";
            },
            [&](const HirSliceType &value) {
              return std::string(value.mutableSlice ? "ms[" : "s[") +
                     canonicalTypeKeyRecursive(value.element, active) + "]";
            },
            [&](const HirReferenceType &value) {
              return "r" +
                     std::to_string(static_cast<unsigned>(value.access)) + "[" +
                     canonicalTypeKeyRecursive(value.referent, active) + "]";
            },
            [&](const HirFunctionType &value) {
              std::string out = value.variadic ? "vf(" : "f(";
              for (const auto parameter : value.parameters)
                out += canonicalTypeKeyRecursive(parameter, active) + ",";
              out += ")->" + canonicalTypeKeyRecursive(value.result, active);
              return out;
            },
            [](const HirInferredType &value) {
              return "i" + std::to_string(value.variable);
            }},
        node->payload);
  }
  active.erase(type.value);
  return result;
}

std::string ModuleLowerer::canonicalEnvKey(const TemplateEnv &env,
                                           bool includeSelf) const {
  std::string key;
  for (const auto &[name, type] : env.types) {
    if (!includeSelf && name == "Self")
      continue;
    key += name + "=" + canonicalTypeKey(type) + ";";
  }
  for (const auto &[name, value] : env.consts) {
    key += name + "=k" + constValueKey(value.value) + ":" +
           canonicalTypeKey(value.type) + ";";
  }
  return key;
}

std::string ModuleLowerer::specializationSuffix(const TemplateEnv &env) const {
  const std::string key = canonicalEnvKey(env, false);
  if (key.empty())
    return {};
  return "$mono$" + stableShortHash(key);
}

std::string ModuleLowerer::implMethodQualifiedName(
    const ImplTemplate &impl, const std::string &methodName) const {
  const auto *implModule = package_.module(impl.moduleId);
  const bool implBuiltin = implModule != nullptr && implModule->builtin;
  std::string owner;
  bool targetBuiltin = false;
  if (impl.targetSymbol) {
    if (const auto *symbol = package_.symbol(*impl.targetSymbol)) {
      const auto *targetModule = package_.module(symbol->moduleId);
      targetBuiltin = targetModule != nullptr && targetModule->builtin;
      if (targetBuiltin) {
        owner = symbol->name;
      } else {
        owner = symbol->qualifiedName;
        if (owner.empty()) {
          const std::string targetPath =
              targetModule == nullptr
                  ? std::string()
                  : (targetModule->modulePath.empty()
                         ? targetModule->displayPath
                         : targetModule->modulePath);
          owner = targetPath.empty() ? symbol->name
                                     : targetPath + "." + symbol->name;
        }
      }
    }
  }
  if (owner.empty())
    owner = impl.targetKey;
  if (implBuiltin)
    return owner + "." + methodName;
  const std::string implPath =
      implModule == nullptr
          ? std::string()
          : (implModule->modulePath.empty() ? implModule->displayPath
                                            : implModule->modulePath);
  if (impl.traitName.empty()) {
    if ((targetBuiltin || impl.targetSymbol == std::nullopt) &&
        !implPath.empty())
      owner = implPath + "." + owner;
    return owner + "." + methodName;
  }
  std::string qualified;
  if (!implPath.empty())
    qualified = implPath + ".";
  qualified += impl.traitName + "." + owner + "." + methodName;
  return qualified;
}

HirFunctionId ModuleLowerer::ensureExternalFunction(
    const frontend::FunctionDecl &decl, const TemplateEnv &env,
    HirTypeId selfType, const std::string &qualifiedName,
    const std::string &nameSeed, bool isInterfaceMethod,
    std::optional<std::uint32_t> implIndex,
    std::optional<std::size_t> memberIndex,
    std::optional<std::uint32_t> ownerModule) {
  struct ScopeGuard {
    ModuleLowerer *self;
    std::optional<std::uint32_t> saved;
    ~ScopeGuard() { self->scopeModuleOverride_ = saved; }
  } scopeGuard{this, scopeModuleOverride_};
  if (ownerModule)
    scopeModuleOverride_ = ownerModule;
  std::string key;
  if (implIndex && memberIndex)
    key = "impl:" + std::to_string(*implIndex) + ":" +
          std::to_string(*memberIndex) + ":" + envKey(env);
  else
    key = "fn:" + nameSeed + ":" + envKey(env);
  if (const auto found = specializedFunctions_.find(key);
      found != specializedFunctions_.end())
    return found->second;

  const SourceSpan span = spanOf(decl.span);
  std::vector<HirParameter> parameters;
  for (std::size_t i = 0; i < decl.signature.parameters.size(); ++i) {
    const auto &parameter = decl.signature.parameters[i];
    HirTypeId type = unitType();
    if (parameter.isSelf) {
      type = selfType.valid() && selfType != unitType()
                 ? selfType
                 : (parameter.type != nullptr
                        ? lowerType(*parameter.type, env, span)
                        : selfType);
    } else if (parameter.type != nullptr) {
      type = lowerType(*parameter.type, env, span);
    }
    const HirPatternId patternId = reservePattern(span, type);
    hir_.patterns.back().payload = HirBindingPattern{
        parameter.name.name, HirBindingMode::Value, std::nullopt,
        static_cast<std::uint32_t>(i)};
    HirParameter converted;
    converted.span = spanOf(parameter.span);
    converted.local = static_cast<std::uint32_t>(i);
    converted.pattern = patternId;
    converted.type = type;
    converted.access = hirAccessFromAst(parameter.access);
    converted.isSelf = parameter.isSelf;
    parameters.push_back(converted);
  }
  HirTypeId returnType = unitType();
  HirReturnMode returnMode = HirReturnMode::Owned;
  bool explicitFrom = false;
  std::vector<HirSourcePath> sources;
  if (decl.signature.returnType.present()) {
    returnType = lowerType(*decl.signature.returnType.type, env, span);
    returnMode = returnModeOf(decl.signature.returnType, returnType);
    explicitFrom = !decl.signature.returnType.from.empty();
    sources = lowerReturnSources(decl.signature.returnType, decl.signature,
                                 env, span);
  }
  const HirFunctionId id = addFunctionShell(
      span, uniqueFunctionName(nameSeed), std::move(parameters), returnType,
      std::nullopt, HirAbi::Zeno, decl.isAsync, true, decl.isConst,
      isInterfaceMethod, {}, returnMode, explicitFrom, std::move(sources));
  canonicalFunctions_[id.value] = qualifiedName;
  specializedFunctions_[key] = id;
  return id;
}

HirFunctionId ModuleLowerer::ensureFunctionDefinition(
    const frontend::FunctionDecl &decl, const TemplateEnv &env,
    HirTypeId selfType, const std::string &qualifiedName,
    const std::string &nameSeed, bool isInterfaceMethod,
    std::optional<std::uint32_t> implIndex,
    std::optional<std::size_t> memberIndex,
    std::optional<std::uint32_t> ownerModule,
    const std::vector<frontend::Annotation> *annotations) {
  const std::uint32_t scopeModule = ownerModule.value_or(module_.id);
  std::string key = "def:" + std::to_string(scopeModule) + ":";
  if (implIndex && memberIndex)
    key += "impl:" + std::to_string(*implIndex) + ":" +
           std::to_string(*memberIndex) + ":";
  else
    key += "fn:" + nameSeed + ":";
  key += envKey(env) + ":self=" + std::to_string(selfType.value);
  if (const auto found = specializedFunctions_.find(key);
      found != specializedFunctions_.end())
    return found->second;
  struct ScopeGuard {
    ModuleLowerer *self;
    std::optional<std::uint32_t> saved;
    ~ScopeGuard() { self->scopeModuleOverride_ = saved; }
  } scopeGuard{this, scopeModuleOverride_};
  scopeModuleOverride_ = scopeModule;

  const SourceSpan span = spanOf(decl.span);
  const auto *owner = ownerModule ? package_.module(*ownerModule) : nullptr;
  const bool inlineBody =
      decl.body != nullptr &&
      (!ownerModule || *ownerModule == module_.id ||
       (owner != nullptr && owner->builtin));
  const bool hasBody = inlineBody;
  std::vector<HirParameter> parameters;
  for (std::size_t i = 0; i < decl.signature.parameters.size(); ++i) {
    const auto &parameter = decl.signature.parameters[i];
    HirTypeId type = unitType();
    if (parameter.isSelf) {
      type = selfType.valid() && selfType != unitType()
                 ? selfType
                 : env.types.contains("Self")
                       ? env.types.at("Self")
                       : (parameter.type != nullptr
                              ? lowerType(*parameter.type, env, span)
                              : selfType);
    } else if (parameter.type != nullptr) {
      type = lowerType(*parameter.type, env, span);
    }
    const HirPatternId patternId = reservePattern(span, type);
    hir_.patterns.back().payload = HirBindingPattern{
        parameter.name.name, HirBindingMode::Value, std::nullopt,
        static_cast<std::uint32_t>(i)};
    HirParameter converted;
    converted.span = spanOf(parameter.span);
    converted.local = static_cast<std::uint32_t>(i);
    converted.pattern = patternId;
    converted.type = type;
    converted.access = hirAccessFromAst(parameter.access);
    converted.isSelf = parameter.isSelf;
    parameters.push_back(converted);
  }
  HirTypeId returnType = unitType();
  HirReturnMode returnMode = HirReturnMode::Owned;
  bool explicitFrom = false;
  std::vector<HirSourcePath> sources;
  if (decl.signature.returnType.present()) {
    returnType = lowerType(*decl.signature.returnType.type, env, span);
    returnMode = returnModeOf(decl.signature.returnType, returnType);
    explicitFrom = !decl.signature.returnType.from.empty();
    sources = lowerReturnSources(decl.signature.returnType, decl.signature,
                                 env, span);
  }
  const bool builtinOwner = owner != nullptr && owner->builtin;
  std::string effectiveSeed = nameSeed;
  if (builtinOwner && hasBody && scopeModule != module_.id) {
    // Shared inline copy of a builtin/std function body: use a deterministic
    // name independent of the calling module so the LLVM backend can merge
    // copies with linkonce_odr. The `$mono$` marker also lets the backend
    // normalize the symbol back to its canonical leaf name.
    const std::string key =
        nameSeed + "|" + canonicalEnvKey(env, false);
    effectiveSeed = nameSeed + "$mono$" + stableShortHash(key);
  } else if (!builtinOwner) {
    effectiveSeed = nameSeed + specializationSuffix(env);
  } else if (!hasBody && functionNames_.contains(nameSeed)) {
    // Additional specializations of a builtin/std declaration in the same
    // module need deterministic distinct names.
    const std::string key =
        nameSeed + "|" + canonicalEnvKey(env, false);
    effectiveSeed = nameSeed + "$mono$" + stableShortHash(key);
  }
  const std::string effectiveFunctionName =
      uniqueFunctionName(effectiveSeed);
  const HirBodyId bodyId = hasBody ? addBody(span, {}) : HirBodyId{};
  std::vector<HirAnnotation> loweredAnnotations;
  if (annotations != nullptr) {
    std::set<HirAnnotationKind> seenKinds;
    for (auto &annotation : lowerAnnotations(*annotations)) {
      if (!seenKinds.insert(annotation.kind).second)
        continue;
      loweredAnnotations.push_back(std::move(annotation));
    }
  }
  const HirFunctionId id = addFunctionShell(
      span, effectiveFunctionName, std::move(parameters), returnType,
      hasBody ? std::optional<HirBodyId>(bodyId) : std::nullopt, HirAbi::Zeno,
      decl.isAsync, !hasBody, decl.isConst, isInterfaceMethod,
      loweredAnnotations, returnMode, explicitFrom, std::move(sources));
  canonicalFunctions_[id.value] = qualifiedName;
  specializedFunctions_[key] = id;
  FunctionExtras extras;
  extras.qualifiedName = qualifiedName;
  extras.astFunction = &decl;
  extras.returnType = returnType;
  for (const auto &param : decl.signature.parameters)
    extras.parameterNames.push_back(param.name.name);
  if (annotations != nullptr)
    parseContractAnnotations(*annotations, &decl, extras);
  functionExtras_[id.value] = std::move(extras);
  if (hasBody) {
    PendingBody pending{id, bodyId, decl.body.get(), &decl, nullptr, env,
                        false, selfType};
    pending.scopeModule = scopeModule;
    pendingBodies_.push_back(std::move(pending));
  }
  return id;
}

std::optional<ModuleLowerer::ResolvedCallable> ModuleLowerer::callableForPlan(
    MethodPlan &plan, const SourceSpan &span) {
  // Prefer already registered root impl methods.
  if (plan.impl != nullptr && plan.method != nullptr) {
    const auto key =
        std::make_pair(plan.impl->implIndex, plan.method->memberIndex);
    const auto found = implMethodInfos_.find(key);
    if (found != implMethodInfos_.end()) {
      if (auto callable = callableFromFunction(found->second.functionId))
        return callable;
    }
    if (plan.method->function != nullptr) {
      const frontend::FunctionDecl &decl = *plan.method->function;
      const std::string qualified =
          implMethodQualifiedName(*plan.impl, decl.signature.name.name);
      const HirFunctionId id = ensureFunctionDefinition(
          decl, plan.env, plan.selfType, qualified, qualified, false,
          plan.impl->implIndex, plan.method->memberIndex,
          plan.impl->moduleId, plan.method->annotations);
      return callableFromFunction(id);
    }
  }
  (void)span;
  return std::nullopt;
}

void ModuleLowerer::finalizePlanEnv(MethodPlan &plan, const SourceSpan &span) {
  if (plan.method == nullptr || plan.impl == nullptr)
    return;
  const frontend::FunctionDecl &decl = *plan.method->function;
  std::unordered_set<std::string> boundNames;
  for (const auto &name : plan.impl->implGenerics)
    boundNames.insert(name);
  for (const auto &parameter : decl.signature.generics)
    boundNames.insert(parameter.name.name);
  auto fillBound = [&](const frontend::GenericParameter &parameter) {
    const std::string &name = parameter.name.name;
    if (parameter.kind == GenericParameter::Kind::Type &&
        !plan.env.types.contains(name)) {
      if (const auto bound = genericBoundFunctionType(parameter, plan.env,
                                                      boundNames, span))
        plan.env.types[name] = *bound;
    }
  };
  for (const auto &parameter : decl.signature.generics)
    fillBound(parameter);
  for (const auto &parameter : decl.signature.generics) {
    if (parameter.kind == GenericParameter::Kind::Const) {
      if (!plan.env.consts.contains(parameter.name.name)) {
        const HirTypeId type =
            parameter.constType
                ? lowerType(*parameter.constType, plan.env, span)
                : u64Type();
        plan.env.consts[parameter.name.name] = {
            type, HirConstValue{std::uint64_t{0}}};
      }
    } else if (!plan.env.types.contains(parameter.name.name)) {
      plan.env.types[parameter.name.name] =
          parameter.defaultType
              ? lowerType(*parameter.defaultType, plan.env, span)
              : unitType();
    }
  }
  if (plan.impl->declaration != nullptr)
    for (const auto &parameter : plan.impl->declaration->generics)
      fillBound(parameter);
  for (const auto &parameter : plan.impl->declaration->generics) {
    if (parameter.kind == GenericParameter::Kind::Const) {
      if (!plan.env.consts.contains(parameter.name.name)) {
        const HirTypeId type =
            parameter.constType
                ? lowerType(*parameter.constType, plan.env, span)
                : u64Type();
        plan.env.consts[parameter.name.name] = {
            type, HirConstValue{std::uint64_t{0}}};
      }
    } else if (!plan.env.types.contains(parameter.name.name)) {
      plan.env.types[parameter.name.name] =
          parameter.defaultType
              ? lowerType(*parameter.defaultType, plan.env, span)
              : unitType();
    }
  }
}

HirFunctionId ModuleLowerer::ensurePlanFunction(MethodPlan &plan,
                                                const std::string &qualifiedName,
                                                const std::string &nameSeed,
                                                const SourceSpan &span) {
  (void)span;
  if (plan.impl == nullptr || plan.method == nullptr ||
      plan.method->function == nullptr)
    return HirFunctionId{};
  const auto infoKey =
      std::make_pair(plan.impl->implIndex, plan.method->memberIndex);
  if (const auto found = implMethodInfos_.find(infoKey);
      found != implMethodInfos_.end())
    return found->second.functionId;
  return ensureFunctionDefinition(*plan.method->function, plan.env,
                                plan.selfType, qualifiedName, nameSeed, false,
                                plan.impl->implIndex,
                                plan.method->memberIndex,
                                plan.impl->moduleId, plan.method->annotations);
}

// __ZENO_SOURCE_LOWERING_IMPL5__

ExprResult ModuleLowerer::lowerCallExpression(
    const frontend::CallExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);

  auto lowerArgumentsFor = [&](const ResolvedCallable &callable,
                               std::size_t offset,
                               const std::vector<std::optional<ExprResult>>
                                   &preLowered,
                               std::vector<HirExpressionId> &out) {
    const std::size_t count = value.arguments.size();
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      if (i < preLowered.size() && preLowered[i]) {
        out.push_back(preLowered[i]->id);
        continue;
      }
      const std::size_t parameterIndex = offset + i;
      std::optional<HirTypeId> expectedArg;
      if (parameterIndex < callable.parameterTypes.size())
        expectedArg = callable.parameterTypes[parameterIndex];
      if (value.arguments[i] == nullptr) {
        out.push_back(addUnitLiteral(span));
        continue;
      }
      if (expectedArg && dynInterfaceName(*expectedArg)) {
        const auto concrete =
            lowerExpression(*value.arguments[i], std::nullopt, state);
        const auto wrapped = dynWrapExpression(
            concrete, *expectedArg, span, state);
        out.push_back(wrapped.id);
        continue;
      }
      const auto lowered =
          lowerExpression(*value.arguments[i], expectedArg, state);
      out.push_back(lowered.id);
    }
  };

  auto finishDirectCall = [&](HirFunctionId functionId,
                              std::vector<HirExpressionId> arguments)
      -> ExprResult {
    const auto *function = hir_.find(functionId);
    const HirTypeId returnType =
        function != nullptr ? function->returnType : unitType();
    HirCallExpression call;
    call.target = HirDirectCallTarget{functionId};
    call.arguments = std::move(arguments);
    const HirExpressionId id =
        addExpression(span, returnType, std::move(call));
    return {id, returnType};
  };

  std::optional<ExprResult> pendingVariantFirstArg;
  auto lowerBuiltinVariant = [&](std::string_view templateName,
                                 std::uint32_t variantIndex) -> ExprResult {
    HirTypeId enumType;
    if (expected) {
      const auto decl = declarationOfType(*expected);
      const auto *info = decl ? declInfo(*decl) : nullptr;
      if (info != nullptr && info->templateName == templateName) {
        enumType = *expected;
      }
    }
    if (!enumType.valid()) {
      std::vector<TypeArgValue> args;
      if (templateName == "Option") {
        HirTypeId element = unitType();
        if (!value.arguments.empty() && value.arguments[0] != nullptr) {
          const auto lowered =
              lowerExpression(*value.arguments[0], std::nullopt, state);
          element = lowered.type;
          // Avoid re-lowering the first argument when its expectation is
          // determined by the inferred container type.
          pendingVariantFirstArg = lowered;
        }
        TypeArgValue arg;
        arg.type = element;
        args.push_back(arg);
      } else {
        HirTypeId okType = unitType();
        HirTypeId errType = unitType();
        if (variantIndex == 0 && !value.arguments.empty()) {
          const auto lowered =
              lowerExpression(*value.arguments[0], std::nullopt, state);
          okType = lowered.type;
          pendingVariantFirstArg = lowered;
        } else if (variantIndex == 1 && !value.arguments.empty()) {
          const auto lowered =
              lowerExpression(*value.arguments[0], std::nullopt, state);
          errType = lowered.type;
          pendingVariantFirstArg = lowered;
        }
        TypeArgValue ok;
        ok.type = okType;
        TypeArgValue err;
        err.type = errType;
        args = {ok, err};
      }
      enumType = makeOptionOrResultSpecialization(templateName, args, span);
    }
    const auto decl = declarationOfType(enumType);
    if (!decl) {
      problem("E0301", span, "builtin variant has no enum declaration");
      return {zeroExpressionFor(span, enumType), enumType};
    }
    std::optional<HirTypeId> payloadType;
    if (const auto *info = declInfo(*decl)) {
      if (info->templateName == "Option" && variantIndex == 0 &&
          !info->args.empty())
        payloadType = info->args[0].type;
      else if (info->templateName == "Result") {
        const std::size_t argIndex = variantIndex == 0 ? 0 : 1;
        if (argIndex < info->args.size())
          payloadType = info->args[argIndex].type;
      }
    }
    std::vector<HirExpressionId> arguments;
    for (std::size_t i = 0; i < value.arguments.size(); ++i) {
      if (i == 0 && pendingVariantFirstArg) {
        arguments.push_back(pendingVariantFirstArg->id);
        pendingVariantFirstArg.reset();
        continue;
      }
      const auto lowered = lowerExpression(
          *value.arguments[i], payloadType, state);
      arguments.push_back(lowered.id);
    }
    pendingVariantFirstArg.reset();
    return makeVariantConstructor(enumType, variantIndex, std::move(arguments),
                                  span);
  };

  // --- Name callee ----------------------------------------------------
  if (const auto *name = std::get_if<frontend::NameExpr>(&value.callee->node)) {
    if (const auto binding = lookupLocal(state, name->name.name)) {
      (void)binding;
      // Function-typed local: indirect call.
      const auto calleeExpr =
          lowerExpression(*value.callee, std::nullopt, state);
      const auto *calleeNode = hir_.find(calleeExpr.type);
      const auto *fnType =
          calleeNode == nullptr
              ? nullptr
              : std::get_if<HirFunctionType>(&calleeNode->payload);
      std::vector<HirExpressionId> arguments;
      if (fnType != nullptr) {
        for (std::size_t i = 0; i < value.arguments.size(); ++i) {
          const std::optional<HirTypeId> argExpected =
              i < fnType->parameters.size()
                  ? std::optional<HirTypeId>(fnType->parameters[i])
                  : std::nullopt;
          arguments.push_back(
              lowerExpression(*value.arguments[i], argExpected, state).id);
        }
      }
      const HirTypeId returnType =
          fnType != nullptr ? fnType->result : unitType();
      HirCallExpression call;
      call.target = HirIndirectCallTarget{calleeExpr.id};
      call.arguments = std::move(arguments);
      const HirExpressionId id =
          addExpression(span, returnType, std::move(call));
      return {id, returnType};
    }
    const std::string &calleeName = name->name.name;
    if (calleeName == "Some")
      return lowerBuiltinVariant("Option", 0);
    if (calleeName == "None")
      return lowerBuiltinVariant("Option", 1);
    if (calleeName == "Ok")
      return lowerBuiltinVariant("Result", 0);
    if (calleeName == "Err")
      return lowerBuiltinVariant("Result", 1);
    if (calleeName == "panic") {
      std::vector<HirExpressionId> arguments;
      for (const auto &argument : value.arguments)
        arguments.push_back(lowerExpression(*argument, std::nullopt, state).id);
      HirCallExpression call;
      call.target = HirBuiltinCallTarget{HirBuiltinFunction::Panic};
      call.arguments = std::move(arguments);
      const HirExpressionId id =
          addExpression(span, neverType(), std::move(call));
      return {id, neverType()};
    }
    if (calleeName == "sizeOf" || calleeName == "alignOf") {
      std::vector<HirGenericArgument> genericArguments;
      if (!value.callee->span.file.empty()) {
        // Type arguments are not represented on plain name calls.
      }
      HirCallExpression call;
      call.target = HirBuiltinCallTarget{
          calleeName == "sizeOf" ? HirBuiltinFunction::SizeOf
                                 : HirBuiltinFunction::AlignOf};
      const HirExpressionId id =
          addExpression(span, expected.value_or(u64Type()), std::move(call));
      return {id, expected.value_or(u64Type())};
    }
    if (calleeName == "assert") {
      std::vector<HirExpressionId> arguments;
      for (const auto &argument : value.arguments)
        arguments.push_back(
            lowerExpression(*argument, boolType(), state).id);
      HirCallExpression call;
      call.target = HirBuiltinCallTarget{HirBuiltinFunction::Assert};
      call.arguments = std::move(arguments);
      const HirExpressionId id =
          addExpression(span, unitType(), std::move(call));
      return {id, unitType()};
    }
    auto symbol = resolveTopLevelName(module_.id, calleeName);
    if (!symbol && package_.scope(module_.id) != nullptr)
      symbol = preludeSymbol(calleeName);
    if (!symbol)
      symbol = package_.builtinSymbolByName(calleeName);
    if (symbol) {
      const auto *sym = package_.symbol(*symbol);
      if (sym != nullptr && sym->kind == ResolvedSymbolKind::Function) {
        if (const auto existing = symbolFunctions_.find(*symbol);
            existing != symbolFunctions_.end()) {
          const auto callable = callableFromFunction(existing->second);
          if (callable) {
            std::vector<HirExpressionId> arguments;
            lowerArgumentsFor(*callable, 0, {}, arguments);
            return finishDirectCall(callable->functionId, std::move(arguments));
          }
        }
        const auto *item = package_.itemFor(*sym);
        const auto *decl =
            item == nullptr
                ? nullptr
                : std::get_if<frontend::FunctionDecl>(&item->declaration);
        if (decl != nullptr) {
          std::unordered_set<std::string> genericNames;
          for (const auto &parameter : decl->signature.generics)
            genericNames.insert(parameter.name.name);
          TemplateEnv env;
          if (expected && decl->signature.returnType.present() &&
              decl->signature.returnType.type != nullptr) {
            inferGenericEnv(*decl->signature.returnType.type, *expected, env,
                            genericNames, span);
          }
          // Pre-lower arguments whose parameter types mention unbound generics.
          std::vector<std::optional<ExprResult>> preLowered(
              value.arguments.size());
          auto mentionsUnbound = [&](const auto &self,
                                     const frontend::TypeNode &node) -> bool {
            return std::visit(
                Overloaded{
                    [&](const frontend::InvalidType &) { return false; },
                    [&](const frontend::DynType &) { return false; },
                    [&](const frontend::NamedType &named) {
                      if (named.path.size() == 1 &&
                          genericNames.contains(named.path[0].name))
                        return !env.types.contains(named.path[0].name) &&
                               !env.consts.contains(named.path[0].name);
                      for (const auto &argument : named.arguments)
                        if (argument.kind ==
                                frontend::GenericArgument::Kind::Type &&
                            argument.type != nullptr &&
                            self(self, *argument.type))
                          return true;
                      return false;
                    },
                    [&](const frontend::TupleType &tuple) {
                      for (const auto &element : tuple.elements)
                        if (element != nullptr && self(self, *element))
                          return true;
                      return false;
                    },
                    [&](const frontend::FunctionType &function) {
                      for (const auto &parameter : function.parameters)
                        if (parameter.type != nullptr &&
                            self(self, *parameter.type))
                          return true;
                      return function.returnType &&
                             function.returnType->type != nullptr &&
                             self(self, *function.returnType->type);
                    }},
                node.node);
          };
          auto findGeneric =
              [&](const std::string &name) -> const frontend::GenericParameter * {
            for (const auto &parameter : decl->signature.generics)
              if (parameter.name.name == name)
                return &parameter;
            return nullptr;
          };
          auto expectedForGenericParameter =
              [&](const frontend::TypeNode &node) -> std::optional<HirTypeId> {
            if (const auto *named = namedTypeNode(&node);
                named != nullptr && named->path.size() == 1) {
              const std::string &name = named->path[0].name;
              if (genericNames.contains(name)) {
                if (const auto found = env.types.find(name);
                    found != env.types.end())
                  return found->second;
                if (const auto *generic = findGeneric(name)) {
                  if (const auto bound = genericBoundFunctionType(
                          *generic, env, genericNames, span)) {
                    env.types[name] = *bound;
                    return *bound;
                  }
                }
              }
            }
            if (!mentionsUnbound(mentionsUnbound, node))
              return lowerType(node, env, span);
            return std::nullopt;
          };
          for (std::size_t i = 0;
               i < decl->signature.parameters.size() &&
               i < value.arguments.size();
               ++i) {
            const auto &parameter = decl->signature.parameters[i];
            if (parameter.type == nullptr)
              continue;
            const bool closureArgument =
                std::holds_alternative<frontend::ClosureExpr>(
                    value.arguments[i]->node);
            if (closureArgument) {
              if (const auto expectedType =
                      expectedForGenericParameter(*parameter.type)) {
                const auto lowered = lowerExpression(*value.arguments[i],
                                                      *expectedType, state);
                preLowered[i] = lowered;
                inferGenericEnv(*parameter.type, lowered.type, env,
                                genericNames, span);
                if (const auto *named = namedTypeNode(parameter.type.get());
                    named != nullptr && named->path.size() == 1 &&
                    genericNames.contains(named->path[0].name)) {
                  if (const auto *generic = findGeneric(named->path[0].name)) {
                    if (const auto found = env.types.find(named->path[0].name);
                        found != env.types.end())
                      inferGenericBoundInference(*generic, found->second, env,
                                                 genericNames, span);
                  }
                }
                continue;
              }
            }
            bool unresolved = mentionsUnbound(mentionsUnbound, *parameter.type);
            if (!unresolved) {
              if (const auto peeked =
                      peekExpressionType(*value.arguments[i], state)) {
                inferGenericEnv(*parameter.type, *peeked, env, genericNames,
                                span);
                unresolved =
                    mentionsUnbound(mentionsUnbound, *parameter.type);
              }
            }
            if (unresolved) {
              std::optional<HirTypeId> argumentExpected;
              if (closureArgument)
                argumentExpected =
                    expectedForGenericParameter(*parameter.type);
              const auto lowered = lowerExpression(*value.arguments[i],
                                                   argumentExpected, state);
              preLowered[i] = lowered;
              inferGenericEnv(*parameter.type, lowered.type, env, genericNames,
                              span);
              if (const auto *named = namedTypeNode(parameter.type.get());
                  named != nullptr && named->path.size() == 1 &&
                  genericNames.contains(named->path[0].name)) {
                if (const auto *generic = findGeneric(named->path[0].name)) {
                  if (const auto found = env.types.find(named->path[0].name);
                      found != env.types.end())
                    inferGenericBoundInference(*generic, found->second, env,
                                               genericNames, span);
                }
              }
            }
          }
          for (const auto &parameter : decl->signature.generics) {
            if (parameter.kind == GenericParameter::Kind::Const) {
              if (!env.consts.contains(parameter.name.name)) {
                const HirTypeId type =
                    parameter.constType
                        ? lowerType(*parameter.constType, env, span)
                        : u64Type();
                env.consts[parameter.name.name] = {
                    type, HirConstValue{std::uint64_t{0}}};
              }
            } else if (!env.types.contains(parameter.name.name)) {
              if (const auto bound = genericBoundFunctionType(
                      parameter, env, genericNames, span))
                env.types[parameter.name.name] = *bound;
              else
                env.types[parameter.name.name] =
                    parameter.defaultType
                        ? lowerType(*parameter.defaultType, env, span)
                        : unitType();
            }
          }
          const auto *module = package_.module(sym->moduleId);
          const std::string modulePath =
              module == nullptr ? std::string("<module>") : module->modulePath;
          const std::string qualified =
              sym->qualifiedName.empty() ? modulePath + "." + sym->name
                                         : sym->qualifiedName;
          const auto *calleeItem = package_.itemFor(*sym);
          const HirFunctionId functionId = ensureFunctionDefinition(
              *decl, env, unitType(), qualified,
              qualified, false, std::nullopt, std::nullopt,
              sym->moduleId,
              calleeItem != nullptr ? &calleeItem->annotations : nullptr);
          const auto callable = callableFromFunction(functionId);
          if (callable) {
            std::vector<HirExpressionId> arguments;
            lowerArgumentsFor(*callable, 0, preLowered, arguments);
            return finishDirectCall(functionId, std::move(arguments));
          }
        }
      }
    }
    problem("E0201", span, "unresolved function call: " + calleeName);
    return {zeroExpressionFor(span, expected.value_or(unitType())),
            expected.value_or(unitType())};
  }

  // --- Field callee: module function, static method, instance method ----
  if (const auto *field = std::get_if<frontend::FieldExpr>(&value.callee->node)) {
    const std::string &methodName = field->name.name;
    // Determine whether the object is a type/module path.
    const frontend::Expr *objectExpr = field->object.get();
    const frontend::GenericArgsExpr *objectGeneric = nullptr;
    if (auto *generic = std::get_if<frontend::GenericArgsExpr>(&objectExpr->node)) {
      objectGeneric = generic;
      objectExpr = generic->base.get();
    }
    std::optional<std::uint32_t> typeSymbolId;
    std::optional<std::uint32_t> moduleSymbolId;
    bool objectIsLocal = false;
    if (const auto *name = std::get_if<frontend::NameExpr>(&objectExpr->node)) {
      if (lookupLocal(state, name->name.name)) {
        objectIsLocal = true;
      } else {
        auto symbol = resolveTopLevelName(module_.id, name->name.name);
        if (!symbol)
          symbol = preludeSymbol(name->name.name);
        if (symbol) {
          const auto *sym = package_.symbol(*symbol);
          if (sym != nullptr && sym->kind == ResolvedSymbolKind::Module) {
            moduleSymbolId = package_.moduleForAlias(*symbol);
            if (!moduleSymbolId)
              moduleSymbolId = sym->moduleId;
          } else if (sym != nullptr) {
            typeSymbolId = symbol;
          }
        } else if (primitiveKindForName(name->name.name) ||
                   name->name.name == "Text") {
          // Primitive type name; no symbol required for static intrinsics.
          typeSymbolId = 0;
        }
      }
    } else if (const auto *innerField =
                   std::get_if<frontend::FieldExpr>(&objectExpr->node)) {
      // Could be a nested module-qualified path; leave to value lowering.
      (void)innerField;
    }

    if (moduleSymbolId) {
      const auto functionSymbol =
          package_.topLevelSymbol(*moduleSymbolId, methodName);
      if (functionSymbol) {
        const auto *sym = package_.symbol(*functionSymbol);
        if (sym != nullptr && sym->kind == ResolvedSymbolKind::Function) {
          if (const auto existing = symbolFunctions_.find(*functionSymbol);
              existing != symbolFunctions_.end()) {
            const auto callable = callableFromFunction(existing->second);
            if (callable) {
              std::vector<HirExpressionId> arguments;
              lowerArgumentsFor(*callable, 0, {}, arguments);
              return finishDirectCall(callable->functionId,
                                      std::move(arguments));
            }
          }
          const auto *item = package_.itemFor(*sym);
          const auto *decl =
              item == nullptr
                  ? nullptr
                  : std::get_if<frontend::FunctionDecl>(&item->declaration);
          if (decl != nullptr) {
            std::unordered_set<std::string> genericNames;
            for (const auto &parameter : decl->signature.generics)
              genericNames.insert(parameter.name.name);
            TemplateEnv env;
            if (expected && decl->signature.returnType.present() &&
                decl->signature.returnType.type != nullptr) {
              inferGenericEnv(*decl->signature.returnType.type, *expected, env,
                              genericNames, span);
            }
            // Generic inference from argument peeks or pre-lowering.
            std::vector<std::optional<ExprResult>> preLowered(
                value.arguments.size());
            for (std::size_t i = 0;
                 i < decl->signature.parameters.size() &&
                 i < value.arguments.size();
                 ++i) {
              const auto &parameter = decl->signature.parameters[i];
              if (parameter.type == nullptr)
                continue;
              if (const auto peeked =
                      peekExpressionType(*value.arguments[i], state)) {
                inferGenericEnv(*parameter.type, *peeked, env, genericNames,
                                span);
              }
            }
            for (const auto &parameter : decl->signature.generics) {
              if (parameter.kind == GenericParameter::Kind::Const) {
                if (!env.consts.contains(parameter.name.name)) {
                  const HirTypeId type =
                      parameter.constType
                          ? lowerType(*parameter.constType, env, span)
                          : u64Type();
                  env.consts[parameter.name.name] = {
                      type, HirConstValue{std::uint64_t{0}}};
                }
              } else if (!env.types.contains(parameter.name.name)) {
                env.types[parameter.name.name] =
                    parameter.defaultType
                        ? lowerType(*parameter.defaultType, env, span)
                        : unitType();
              }
            }
            // Fallback: infer generics from argument types if still placeholder.
            bool needsPreLower = false;
            for (const auto &parameter : decl->signature.parameters) {
              if (parameter.type != nullptr &&
                  std::holds_alternative<frontend::NamedType>(parameter.type->node)) {
                const auto &named =
                    std::get<frontend::NamedType>(parameter.type->node);
                if (named.path.size() == 1 &&
                    genericNames.contains(named.path[0].name) &&
                    !env.types.contains(named.path[0].name))
                  needsPreLower = true;
              }
            }
            std::size_t preIndex = 0;
            for (std::size_t i = 0;
                 i < decl->signature.parameters.size() &&
                 i < value.arguments.size();
                 ++i) {
              const auto &parameter = decl->signature.parameters[i];
              if (parameter.type == nullptr)
                continue;
              const auto &named =
                  std::get_if<frontend::NamedType>(&parameter.type->node);
              if (needsPreLower && named != nullptr && named->path.size() == 1 &&
                  genericNames.contains(named->path[0].name) &&
                  !env.types.contains(named->path[0].name)) {
                const auto lowered = lowerExpression(*value.arguments[i],
                                                     std::nullopt, state);
                preLowered[i] = lowered;
                inferGenericEnv(*parameter.type, lowered.type, env,
                                genericNames, span);
              }
              ++preIndex;
            }
            (void)preIndex;
            for (const auto &parameter : decl->signature.generics) {
              if (parameter.kind == GenericParameter::Kind::Type &&
                  !env.types.contains(parameter.name.name)) {
                env.types[parameter.name.name] =
                    parameter.defaultType
                        ? lowerType(*parameter.defaultType, env, span)
                        : unitType();
              }
            }
            const auto *module = package_.module(sym->moduleId);
            const std::string modulePath =
                module == nullptr ? std::string("<module>") : module->modulePath;
            const std::string qualified =
                sym->qualifiedName.empty() ? modulePath + "." + sym->name
                                           : sym->qualifiedName;
            const auto *calleeItem = package_.itemFor(*sym);
            const HirFunctionId functionId = ensureFunctionDefinition(
                *decl, env, unitType(), qualified, qualified, false,
                std::nullopt, std::nullopt, sym->moduleId,
                calleeItem != nullptr ? &calleeItem->annotations : nullptr);
            const auto callable = callableFromFunction(functionId);
            if (callable) {
              std::vector<HirExpressionId> arguments;
              lowerArgumentsFor(*callable, 0, preLowered, arguments);
              return finishDirectCall(functionId, std::move(arguments));
            }
          }
        }
      }
      problem("E0201", span,
              "unresolved module function: " + methodName);
      return {zeroExpressionFor(span, expected.value_or(unitType())),
              expected.value_or(unitType())};
    }

    if (typeSymbolId) {
      // Static method call on a type / primitive.
      std::optional<HirTypeId> receiverType;
      std::optional<std::uint32_t> baseSymbolId;
      if (*typeSymbolId != 0) {
        baseSymbolId = *typeSymbolId;
        const auto *sym = package_.symbol(*typeSymbolId);
        const auto *item = package_.itemFor(*sym);
        bool hasGenerics = false;
        if (item != nullptr) {
          if (const auto *record =
                  std::get_if<frontend::RecordDecl>(&item->declaration))
            hasGenerics = !record->generics.empty();
          else if (const auto *enumeration =
                       std::get_if<frontend::EnumDecl>(&item->declaration))
            hasGenerics = !enumeration->generics.empty();
          else if (const auto *alias =
                       std::get_if<frontend::TypeAliasDecl>(&item->declaration))
            hasGenerics = false;
        }
        const bool explicitArgs =
            objectGeneric != nullptr && !objectGeneric->arguments.empty();
        if (!hasGenerics || explicitArgs) {
          frontend::TypeNode typeNode;
          typeNode.span = objectExpr->span;
          frontend::NamedType named;
          if (const auto *name =
                  std::get_if<frontend::NameExpr>(&objectExpr->node)) {
            named.path.push_back(name->name);
          } else {
            named.path.push_back(frontend::Identifier{methodName,
                                                       objectExpr->span});
          }
          if (objectGeneric != nullptr && objectExpr != nullptr) {
            // Explicit generic arguments on a type base: lower the named type
            // manually with those arguments.
            auto resolved = resolvePath(module_.id, named.path);
            std::optional<std::uint32_t> baseSymbol = resolved.symbolId;
            if (!baseSymbol && named.path.size() == 1)
              baseSymbol = preludeSymbol(named.path[0].name);
            if (baseSymbol) {
              const auto *item = package_.itemForSymbolId(*baseSymbol);
              const std::vector<frontend::GenericParameter> *params = nullptr;
              if (item != nullptr) {
                if (const auto *record =
                        std::get_if<frontend::RecordDecl>(&item->declaration))
                  params = &record->generics;
                else if (const auto *alias =
                             std::get_if<frontend::TypeAliasDecl>(&item->declaration))
                  params = &alias->generics;
              }
              TemplateEnv local;
              auto arguments = lowerGenericArguments(objectGeneric->arguments,
                                                     params, local, span);
              if (params != nullptr &&
                  arguments.size() < params->size())
                fillDefaultTypeArguments(*params, arguments, local, span);
              const auto *sym = package_.symbol(*baseSymbol);
              if (sym != nullptr && sym->kind == ResolvedSymbolKind::TypeAlias &&
                  item != nullptr) {
                const auto *alias =
                    std::get_if<frontend::TypeAliasDecl>(&item->declaration);
                if (alias != nullptr)
                  receiverType = lowerType(*alias->type, local, span);
              } else {
                receiverType =
                    instantiateStructOrEnum(*baseSymbol, std::move(arguments),
                                            span);
              }
            }
          } else {
            typeNode.node = std::move(named);
            TemplateEnv empty;
            receiverType = lowerType(typeNode, empty, span);
          }
        }
      }
      if (!receiverType) {
        if (const auto *name =
                std::get_if<frontend::NameExpr>(&objectExpr->node)) {
          if (const auto primitive =
                  primitiveKindForName(name->name.name)) {
            receiverType = primitiveType(*primitive);
          } else if (name->name.name == "Text") {
            receiverType = textType();
          }
        }
      }
      std::string receiverKey;
      if (receiverType) {
        if (const auto keyAndArgs = receiverKeyAndArgs(*receiverType))
          receiverKey = keyAndArgs->first;
      } else if (baseSymbolId) {
        receiverKey = "sym:" + std::to_string(*baseSymbolId);
      }
      if (receiverType && value.arguments.size() == 1 &&
          value.arguments[0] != nullptr) {
        const auto *receiverNode = hir_.find(*receiverType);
        const auto *primitiveTypeNode =
            receiverNode == nullptr
                ? nullptr
                : std::get_if<HirPrimitiveType>(&receiverNode->payload);
        if (primitiveTypeNode != nullptr) {
          const auto kind = primitiveTypeNode->kind;
          if (methodName == "fromChecked" &&
              (isIntegerKind(kind))) {
            auto argument =
                lowerExpression(*value.arguments[0], *receiverType, state);
            if (argument.type != *receiverType)
              argument.id = makePrimitiveCast(argument.type, *receiverType,
                                              argument.id, span);
            std::vector<TypeArgValue> args(1);
            args[0].type = *receiverType;
            const HirTypeId optionType =
                makeOptionOrResultSpecialization("Option", args, span);
            return makeVariantConstructor(optionType, 0, {argument.id}, span);
          }
          if (methodName == "truncate" &&
              (isIntegerKind(kind) || kind == HirPrimitiveKind::Char)) {
            auto argument =
                lowerExpression(*value.arguments[0], std::nullopt, state);
            const HirExpressionId cast = makePrimitiveCast(
                argument.type, *receiverType, argument.id, span);
            return {cast, *receiverType};
          }
          if (methodName == "fromU32" &&
              kind == HirPrimitiveKind::Char) {
            const HirTypeId u32 = primitiveType(HirPrimitiveKind::U32);
            auto argument =
                lowerExpression(*value.arguments[0], u32, state);
            const HirExpressionId converted = lowerCharFromU32(
                argument.id, span);
            const auto *typeNode = hir_.find(converted);
            const HirTypeId optionType =
                typeNode != nullptr ? typeNode->type : unitType();
            return {converted, optionType};
          }
        }
      }
      const ImplTemplate *chosenImpl = nullptr;
      const MethodDeclRef *chosenMethod = nullptr;
      for (const auto &impl : implTemplates_) {
        if (impl.targetKey != receiverKey)
          continue;
        for (const auto &method : impl.methods) {
          if (method.function == nullptr)
            continue;
          if (method.function->signature.name.name != methodName)
            continue;
          if (methodHasSelf(*method.function))
            continue;
          chosenImpl = &impl;
          chosenMethod = &method;
          break;
        }
        if (chosenImpl)
          break;
      }
      if (chosenImpl == nullptr || chosenMethod == nullptr) {
        problem("E0201", span,
                "unresolved static method: " + methodName);
        return {zeroExpressionFor(span, expected.value_or(unitType())),
                expected.value_or(unitType())};
      }
      auto plan = planMethodCall(*chosenImpl, *chosenMethod, receiverType,
                                 baseSymbolId, value, true, expected, state,
                                 span);
      if (!plan)
        return {zeroExpressionFor(span, expected.value_or(unitType())),
                expected.value_or(unitType())};
      finalizePlanEnv(*plan, span);
      const std::string qualified =
          implMethodQualifiedName(*plan->impl, methodName);
      const HirFunctionId functionId = ensurePlanFunction(
          *plan, qualified, qualified, span);
      const auto callable = callableFromFunction(functionId);
      if (!callable)
        return {zeroExpressionFor(span, expected.value_or(unitType())),
                expected.value_or(unitType())};
      std::vector<HirExpressionId> arguments;
      lowerArgumentsFor(*callable, 0, plan->preLoweredArgs, arguments);
      return finishDirectCall(functionId, std::move(arguments));
    }

    if (objectIsLocal || true) {
      // Instance method call (or projection wrapper call).
      ExprResult receiver;
      if (const auto *array = std::get_if<frontend::ArrayExpr>(&field->object->node)) {
        std::optional<HirTypeId> arrayExpected;
        if (expected) {
          if (const auto *node = hir_.find(*expected)) {
            if (const auto *slice =
                    std::get_if<HirSliceType>(&node->payload)) {
              arrayExpected =
                  arrayType(slice->element, array->elements.size(), span);
            } else if (const auto *arrayTypePtr =
                           std::get_if<HirArrayType>(&node->payload)) {
              arrayExpected = arrayType(arrayTypePtr->element,
                                        array->elements.size(), span);
            }
          }
        }
        if (arrayExpected) {
          receiver = lowerExpression(*field->object, arrayExpected, state);
        } else {
          receiver = lowerExpression(*field->object, std::nullopt, state);
        }
      } else {
        receiver = lowerExpression(*field->object, std::nullopt, state);
      }
      HirTypeId receiverType = receiver.type;
      {
        const auto *receiverNode = hir_.find(receiverType);
        if (receiverNode != nullptr) {
          if (const auto *sliceType =
                  std::get_if<HirSliceType>(&receiverNode->payload);
              sliceType != nullptr && sliceType->mutableSlice &&
              methodName == "swap" && value.arguments.size() == 2 &&
              value.arguments[0] != nullptr &&
              value.arguments[1] != nullptr) {
            const HirTypeId elementType = sliceType->element;
            auto indexA = lowerExpression(*value.arguments[0], u64Type(),
                                           state);
            auto indexB = lowerExpression(*value.arguments[1], u64Type(),
                                           state);
            const std::uint32_t tempLocal = state.nextLocal++;
            const HirPatternId tempPattern =
                reservePattern(span, elementType);
            hir_.patterns[tempPattern.value].payload = HirBindingPattern{
                "__swap_temp", HirBindingMode::Value, std::nullopt,
                tempLocal};
            const HirExpressionId firstRead = addExpression(
                span, elementType,
                HirIndexExpression{receiver.id, indexA.id});
            HirLetStatement tempLet;
            tempLet.pattern = tempPattern;
            tempLet.initializer = firstRead;
            tempLet.mutableBinding = false;
            const HirExpressionId secondRead = addExpression(
                span, elementType,
                HirIndexExpression{receiver.id, indexB.id});
            const HirExpressionId targetFirst = addExpression(
                span, elementType,
                HirIndexExpression{receiver.id, indexA.id});
            hir_.expressions[targetFirst.value].access = AccessMode::Write;
            const HirExpressionId assignFirst = addExpression(
                span, unitType(),
                HirAssignmentExpression{HirAssignmentOperator::Assign,
                                        targetFirst, secondRead});
            const HirExpressionId tempRead = addExpression(
                span, elementType, HirLocalExpression{tempLocal});
            const HirExpressionId targetSecond = addExpression(
                span, elementType,
                HirIndexExpression{receiver.id, indexB.id});
            hir_.expressions[targetSecond.value].access = AccessMode::Write;
            const HirExpressionId assignSecond = addExpression(
                span, unitType(),
                HirAssignmentExpression{HirAssignmentOperator::Assign,
                                        targetSecond, tempRead});
            std::vector<HirStatement> swapStatements;
            swapStatements.push_back(
                HirStatement{span, std::move(tempLet)});
            swapStatements.push_back(
                HirStatement{span, HirExpressionStatement{assignFirst}});
            swapStatements.push_back(
                HirStatement{span, HirExpressionStatement{assignSecond}});
            const HirBodyId swapBody =
                addBody(span, std::move(swapStatements), std::nullopt);
            const HirExpressionId swapId =
                addExpression(span, unitType(), HirBlockExpression{swapBody});
            return {swapId, unitType()};
          }
          if (const auto *named =
                  std::get_if<HirNamedType>(&receiverNode->payload)) {
            const auto *info = declInfo(named->declaration);
            const auto *decl = hir_.find(named->declaration);
            const std::string declName = decl != nullptr ? decl->name : "";
            if (methodName == "truncate" && value.arguments.size() == 1 &&
                value.arguments[0] != nullptr &&
                (declName.rfind("String$", 0) == 0 ||
                 (info != nullptr && info->templateName == "String"))) {
              auto newLen =
                  lowerExpression(*value.arguments[0], u64Type(), state);
              return lowerStringTruncateInline(receiver, newLen, state, span);
            }
          }
        }
      }
      {
        const auto *receiverNode = hir_.find(receiverType);
        const auto *primitiveTypeNode =
            receiverNode == nullptr
                ? nullptr
                : std::get_if<HirPrimitiveType>(&receiverNode->payload);
        if (primitiveTypeNode != nullptr) {
          const auto kind = primitiveTypeNode->kind;
          if (kind == HirPrimitiveKind::Char && methodName == "toU32" &&
              value.arguments.empty()) {
            const HirTypeId u32 = primitiveType(HirPrimitiveKind::U32);
            const HirExpressionId cast = makePrimitiveCast(
                receiverType, u32, receiver.id, span);
            return {cast, u32};
          }
          if ((kind == HirPrimitiveKind::String ||
               isIntegerKind(kind) ||
               kind == HirPrimitiveKind::Char ||
               kind == HirPrimitiveKind::Bool) &&
              methodName == "cmp" && value.arguments.size() == 1 &&
              value.arguments[0] != nullptr) {
            auto other =
                lowerExpression(*value.arguments[0], receiverType, state);
            if (kind == HirPrimitiveKind::String) {
              const HirFunctionId compareFn =
                  ensureTextCmpFunction(span);
              HirCallExpression call;
              call.target = HirDirectCallTarget{compareFn};
              call.arguments = {receiver.id, other.id};
              const HirTypeId orderType = orderingEnumType(span);
              const HirExpressionId callId = addExpression(
                  span, orderType, std::move(call));
              return {callId, orderType};
            }
            const HirExpressionId compare = buildPrimitiveCompare(
                receiver.id, other.id, receiverType, span);
            return {compare, orderingEnumType(span)};
          }
        }
      }
      for (int projectionDepth = 0;; ++projectionDepth) {
        if (const auto interface = dynInterfaceName(receiverType)) {
          HirFunctionId interfaceMethod{};
          for (const auto &[id, canonical] : canonicalFunctions_) {
            if (canonical == *interface + "." + methodName) {
              const auto *fn = hir_.find(HirFunctionId{id});
              if (fn != nullptr && fn->isInterfaceMethod)
                interfaceMethod = fn->id;
            }
          }
          if (!interfaceMethod.valid()) {
            for (const auto &fn : hir_.functions) {
              if (fn.isInterfaceMethod &&
                  fn.name.find("." + methodName) != std::string::npos) {
                interfaceMethod = fn.id;
                break;
              }
            }
          }
          if (interfaceMethod.valid()) {
            const auto *ifaceFn = hir_.find(interfaceMethod);
            std::vector<HirExpressionId> arguments{receiver.id};
            for (std::size_t i = 0; i < value.arguments.size(); ++i) {
              std::optional<HirTypeId> expectedArg;
              if (ifaceFn != nullptr && i + 1 < ifaceFn->parameters.size())
                expectedArg = ifaceFn->parameters[i + 1].type;
              if (value.arguments[i] != nullptr)
                arguments.push_back(
                    lowerExpression(*value.arguments[i], expectedArg, state)
                        .id);
              else
                arguments.push_back(addUnitLiteral(span));
            }
            HirCallExpression call;
            call.target = HirDirectCallTarget{interfaceMethod};
            call.arguments = std::move(arguments);
            const HirTypeId returnType =
                ifaceFn != nullptr ? ifaceFn->returnType : unitType();
            const HirExpressionId id =
                addExpression(span, returnType, std::move(call));
            return {id, returnType};
          }
        }
        if (const auto *receiverNode = hir_.find(receiverType);
            receiverNode != nullptr) {
          if (const auto *primitiveTypeNode =
                  std::get_if<HirPrimitiveType>(&receiverNode->payload);
              primitiveTypeNode != nullptr &&
              primitiveTypeNode->kind == HirPrimitiveKind::String &&
              methodName == "byteAt" && value.arguments.size() == 1 &&
              value.arguments[0] != nullptr) {
            auto index = lowerExpression(*value.arguments[0], u64Type(),
                                          state);
            const HirFunctionId helper = textByteAtHelper(span);
            HirCallExpression call;
            call.target = HirDirectCallTarget{helper};
            call.arguments = {receiver.id, index.id};
            const HirTypeId byteType = primitiveType(HirPrimitiveKind::U8);
            const HirExpressionId callId =
                addExpression(span, byteType, std::move(call));
            return {callId, byteType};
          }
        }
        const auto keyAndArgs = receiverKeyAndArgs(receiverType);
        if (!keyAndArgs) {
          problem("E0201", span,
                  "cannot resolve method " + methodName + " on receiver");
          return {zeroExpressionFor(span, expected.value_or(unitType())),
                  expected.value_or(unitType())};
        }
        const ImplTemplate *chosenImpl = nullptr;
        const MethodDeclRef *chosenMethod = nullptr;
        for (const auto &impl : implTemplates_) {
          if (impl.targetKey != keyAndArgs->first)
            continue;
          for (const auto &method : impl.methods) {
            if (method.function == nullptr)
              continue;
            if (method.function->signature.name.name != methodName)
              continue;
            if (!methodHasSelf(*method.function))
              continue;
            chosenImpl = &impl;
            chosenMethod = &method;
            break;
          }
          if (chosenImpl)
            break;
        }
        if (chosenImpl != nullptr && chosenMethod != nullptr) {
          auto plan = planMethodCall(*chosenImpl, *chosenMethod, receiverType,
                                     std::nullopt, value, false, expected,
                                     state, span);
          if (!plan) {
            return {zeroExpressionFor(span, expected.value_or(unitType())),
                    expected.value_or(unitType())};
          }
          finalizePlanEnv(*plan, span);
          const std::string qualified =
              implMethodQualifiedName(*plan->impl, methodName);
          const HirFunctionId functionId = ensurePlanFunction(
              *plan, qualified, qualified, span);
          const auto callable = callableFromFunction(functionId);
          if (!callable)
            return {zeroExpressionFor(span, expected.value_or(unitType())),
                    expected.value_or(unitType())};
          std::vector<HirExpressionId> arguments;
          const auto *calleeFn = hir_.find(functionId);
          if (calleeFn != nullptr && !calleeFn->parameters.empty() &&
              calleeFn->parameters.front().access == AccessMode::Move &&
              receiver.id.valid()) {
            hir_.expressions[receiver.id.value].access = AccessMode::Move;
          }
          arguments.push_back(receiver.id);
          lowerArgumentsFor(*callable, 1, plan->preLoweredArgs, arguments);
          return finishDirectCall(functionId, std::move(arguments));
        }
        const auto inner = projectedInnerType(receiverType);
        if (!inner || projectionDepth > 8) {
          problem("E0201", span, "unknown method: " + methodName);
          return {zeroExpressionFor(span, expected.value_or(unitType())),
                  expected.value_or(unitType())};
        }
        // Auto-project Box/Shared/MutexGuard to `.value`.
        const HirExpressionId projected = addExpression(
            span, *inner,
            HirFieldExpression{receiver.id, "value", 0});
        receiver = {projected, *inner};
        receiverType = *inner;
      }
    }
  }

  // --- Enum short callee `.Variant(args)` -----------------------------
  if (const auto *shortName = std::get_if<frontend::EnumShortExpr>(&value.callee->node)) {
    if (!expected) {
      problem("E0301", span,
              "enum short constructor requires an expected enum type");
      return {zeroExpressionFor(span, unitType()), unitType()};
    }
    const auto decl = declarationOfType(*expected);
    const auto *info = decl ? declInfo(*decl) : nullptr;
    if (!decl || info == nullptr || !info->isEnum) {
      problem("E0301", span,
              "enum short constructor target is not an enum");
      return {zeroExpressionFor(span, *expected), *expected};
    }
    const auto variant = enumVariantIndex(*info, shortName->name.name);
    if (!variant) {
      problem("E0201", span,
              "unknown enum variant: " + shortName->name.name);
      return {zeroExpressionFor(span, *expected), *expected};
    }
    const auto *declaration = hir_.find(*decl);
    const auto *enumeration =
        declaration == nullptr
            ? nullptr
            : std::get_if<HirEnumDeclaration>(&declaration->payload);
    std::vector<HirExpressionId> arguments;
    if (enumeration != nullptr &&
        *variant < enumeration->variants.size()) {
      const auto &fields = enumeration->variants[*variant].fields;
      for (std::size_t i = 0; i < value.arguments.size(); ++i) {
        const auto lowered = lowerExpression(
            *value.arguments[i],
            i < fields.size() ? std::optional<HirTypeId>(fields[i].type)
                              : std::nullopt,
            state);
        arguments.push_back(lowered.id);
      }
    }
    return makeVariantConstructor(*expected, *variant, std::move(arguments),
                                  span);
  }

  // --- GenericArgsExpr callee: explicit type args on a function path ---
  if (const auto *generic = std::get_if<frontend::GenericArgsExpr>(&value.callee->node)) {
    frontend::CallExpr forwarded;
    forwarded.callee = std::make_unique<frontend::Expr>();
    *forwarded.callee = frontend::Expr{generic->base->span, NameExpr{}};
    // Best-effort handling: treat explicit args as a plain direct call when
    // the base names a function.
    if (const auto *name = std::get_if<frontend::NameExpr>(&generic->base->node)) {
      if (const auto symbol =
              resolveTopLevelName(module_.id, name->name.name)) {
        if (const auto existing = symbolFunctions_.find(*symbol);
            existing != symbolFunctions_.end()) {
          const auto callable = callableFromFunction(existing->second);
          if (callable) {
            std::vector<HirExpressionId> arguments;
            lowerArgumentsFor(*callable, 0, {}, arguments);
            return finishDirectCall(existing->second, std::move(arguments));
          }
        }
      }
    }
    problem("E0301", span, "unsupported explicit generic call");
    return {zeroExpressionFor(span, expected.value_or(unitType())),
            expected.value_or(unitType())};
  }

  // --- Fallback: indirect call through callee expression --------------
  const auto callee = lowerExpression(*value.callee, std::nullopt, state);
  const auto *calleeNode = hir_.find(callee.type);
  const auto *fnType =
      calleeNode == nullptr
          ? nullptr
          : std::get_if<HirFunctionType>(&calleeNode->payload);
  std::vector<HirExpressionId> arguments;
  for (std::size_t i = 0; i < value.arguments.size(); ++i) {
    std::optional<HirTypeId> argExpected;
    if (fnType != nullptr && i < fnType->parameters.size())
      argExpected = fnType->parameters[i];
    arguments.push_back(
        lowerExpression(*value.arguments[i], argExpected, state).id);
  }
  const HirTypeId returnType =
      fnType != nullptr ? fnType->result : unitType();
  HirCallExpression call;
  call.target = HirIndirectCallTarget{callee.id};
  call.arguments = std::move(arguments);
  const HirExpressionId id =
      addExpression(span, returnType, std::move(call));
  return {id, returnType};
}

// __ZENO_SOURCE_LOWERING_IMPL6__

ExprResult ModuleLowerer::lowerTryExpression(
    const frontend::TryExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  (void)expected;
  const auto source = lowerExpression(*value.operand, std::nullopt, state);
  const auto sourceDecl = declarationOfType(source.type);
  const auto *sourceInfo = sourceDecl ? declInfo(*sourceDecl) : nullptr;
  if (!sourceDecl || sourceInfo == nullptr ||
      (sourceInfo->templateName != "Option" &&
       sourceInfo->templateName != "Result")) {
    problem("E0301", span,
            "`?` requires Option or Result operand");
    return {zeroExpressionFor(span, unitType()), unitType()};
  }
  const bool isOption = sourceInfo->templateName == "Option";
  const HirTypeId payloadType =
      sourceInfo->args.empty() ? unitType() : sourceInfo->args[0].type;
  const HirTypeId errorPayloadType =
      sourceInfo->args.size() > 1 ? sourceInfo->args[1].type : unitType();
  const std::uint32_t payloadLocal = state.nextLocal++;
  const HirPatternId bindingPatternId = reservePattern(span, source.type);
  hir_.patterns[bindingPatternId.value].payload = HirBindingPattern{
      "__try_source", HirBindingMode::Value, std::nullopt, payloadLocal};

  const HirFunctionId isSuccessFn =
      tryHelper("is_ok", source.type, boolType(), span);
  HirCallExpression isSuccessCallPayload;
  isSuccessCallPayload.target = HirDirectCallTarget{isSuccessFn};
  isSuccessCallPayload.arguments = {source.id};
  const HirExpressionId isSuccessId =
      addExpression(span, boolType(), std::move(isSuccessCallPayload));

  const HirFunctionId successValueFn =
      tryHelper("value", source.type, payloadType, span);
  HirCallExpression successValueCallPayload;
  successValueCallPayload.target = HirDirectCallTarget{successValueFn};
  successValueCallPayload.arguments = {source.id};
  const HirExpressionId successValueId =
      addExpression(span, payloadType, std::move(successValueCallPayload));

  const HirBodyId successBodyId = addBody(span, {}, successValueId);
  HirTryBranch successBranch;
  successBranch.pattern = bindingPatternId;
  successBranch.value = successValueId;
  successBranch.body = successBodyId;

  HirTryErrorAction errorAction;
  if (isOption) {
    HirTypeId optionType = state.returnType;
    const auto returnDecl = declarationOfType(optionType);
    const auto *returnInfo = returnDecl ? declInfo(*returnDecl) : nullptr;
    if (returnInfo == nullptr || returnInfo->templateName != "Option") {
      optionType = source.type;
    }
    const auto noneExpr = makeVariantConstructor(optionType, 1, {}, span);
    errorAction = HirTryPropagation{noneExpr.id};
  } else {
    const HirFunctionId errorProjection = tryHelper(
        "error", source.type, errorPayloadType, span);
    HirCallExpression errorCallPayload;
    errorCallPayload.target = HirDirectCallTarget{errorProjection};
    errorCallPayload.arguments = {source.id};
    const HirExpressionId rawError = addExpression(
        span, errorPayloadType, std::move(errorCallPayload));
    HirTypeId resultType = state.returnType;
    auto returnDecl = declarationOfType(resultType);
    auto *returnInfo = returnDecl ? declInfo(*returnDecl) : nullptr;
    if (returnInfo == nullptr || returnInfo->templateName != "Result") {
      resultType = source.type;
      returnDecl = declarationOfType(resultType);
      returnInfo = returnDecl ? declInfo(*returnDecl) : nullptr;
    }
    HirTypeId targetErrorType = errorPayloadType;
    if (returnInfo != nullptr && returnInfo->args.size() > 1)
      targetErrorType = returnInfo->args[1].type;
    HirExpressionId errorValue = rawError;
    if (targetErrorType != errorPayloadType) {
      const auto conversion =
          errorFromMethod(targetErrorType, errorPayloadType);
      if (conversion) {
        HirCallExpression conversionCall;
        conversionCall.target = HirDirectCallTarget{*conversion};
        conversionCall.arguments = {rawError};
        errorValue =
            addExpression(span, targetErrorType, std::move(conversionCall));
      } else {
        problem("E0506", span,
                "no ErrorFrom conversion is available for `?`");
      }
    }
    std::vector<HirExpressionId> errArgs;
    errArgs.push_back(errorValue);
    const auto errExpr =
        makeVariantConstructor(resultType, 1, std::move(errArgs), span);
    (void)errExpr;
    // HIR stores the propagation expression as the value that builds the
    // function's error return; use the constructed error container.
    errorAction = HirTryPropagation{errExpr.id};
  }
  HirTryExpression tryExpression;
  tryExpression.source = source.id;
  tryExpression.isSuccess = isSuccessId;
  tryExpression.success = successBranch;
  tryExpression.error = errorAction;
  HirControlExpression control;
  control.value = std::nullopt;
  control.control = tryExpression;
  const HirExpressionId id =
      addExpression(span, payloadType, std::move(control));
  return {id, payloadType};
}

ExprResult ModuleLowerer::lowerStructLiteral(
    const frontend::StructLiteralExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  HirTypeId targetType = unitType();
  bool decided = false;
  const auto *namedNode = value.type.get() != nullptr
                              ? std::get_if<frontend::NamedType>(
                                    &value.type->node)
                              : nullptr;
  if (expected) {
    const auto decl = declarationOfType(*expected);
    const auto *info = decl ? declInfo(*decl) : nullptr;
    const bool tableExpected =
        tableKeyTypes_.contains(expected->value);
    if (tableExpected ||
        (info != nullptr && namedNode != nullptr &&
         namedNode->path.size() == 1 &&
         (namedNode->path[0].name == info->templateName ||
          info->templateName == "Table"))) {
      targetType = *expected;
      decided = true;
    }
  }
  if (!decided && value.type != nullptr) {
    targetType = lowerType(*value.type, state.env, span);
  }
  const auto decl = declarationOfType(targetType);
  const auto *info = decl ? declInfo(*decl) : nullptr;
  const bool isTableType =
      tableKeyTypes_.contains(targetType.value) ||
      (namedNode != nullptr && !namedNode->path.empty() &&
       namedNode->path.back().name == "Table");
  if (isTableType) {
    const auto keyFound = tableKeyTypes_.find(targetType.value);
    const auto *arrayNode = hir_.find(targetType);
    const auto *array =
        arrayNode == nullptr ? nullptr
                             : std::get_if<HirArrayType>(&arrayNode->payload);
    if (keyFound == tableKeyTypes_.end() || array == nullptr) {
      problem("E0301", span, "table literal has no array representation");
      return {zeroExpressionFor(span, targetType), targetType};
    }
    const HirTypeId keyType = keyFound->second;
    const HirTypeId elementType = array->element;
    const std::uint64_t count = array->length;
    const auto keyDecl = declarationOfType(keyType);
    const auto *keyInfo = keyDecl ? declInfo(*keyDecl) : nullptr;
    const auto *keyDeclNode = keyDecl ? hir_.find(*keyDecl) : nullptr;
    const auto *enumeration =
        keyDeclNode == nullptr
            ? nullptr
            : std::get_if<HirEnumDeclaration>(&keyDeclNode->payload);
    std::vector<HirStatement> prefixStatements;
    std::optional<std::uint32_t> baseLocalId;
    std::optional<HirExpressionId> baseRead;
    auto tableBaseRead = [&]() -> HirExpressionId & {
      if (!baseRead)
        baseRead = addExpression(span, targetType,
                                 HirLocalExpression{*baseLocalId});
      return *baseRead;
    };
    if (value.base && value.base->expression) {
      const auto baseExpr =
          lowerExpression(*value.base->expression, targetType, state);
      const std::uint32_t baseLocal = state.nextLocal++;
      baseLocalId = baseLocal;
      const HirPatternId basePattern =
          reservePattern(span, targetType);
      hir_.patterns[basePattern.value].payload = HirBindingPattern{
          "__table_base", HirBindingMode::Value, std::nullopt, baseLocal};
      HirLetStatement baseLet;
      baseLet.pattern = basePattern;
      baseLet.initializer = baseExpr.id;
      baseLet.mutableBinding = false;
      prefixStatements.push_back(
          HirStatement{span, std::move(baseLet)});
    }
    std::vector<HirExpressionId> elements;
    const std::size_t variantCount =
        enumeration != nullptr ? enumeration->variants.size() : count;
    for (std::size_t variantIndex = 0; variantIndex < variantCount;
         ++variantIndex) {
      std::string variantName;
      if (enumeration != nullptr &&
          variantIndex < enumeration->variants.size())
        variantName = enumeration->variants[variantIndex].name;
      const frontend::InitializerEntry *matched = nullptr;
      for (const auto &entry : value.entries) {
        if (entry.key.name.name == variantName) {
          matched = &entry;
          break;
        }
      }
      if (matched != nullptr && matched->value != nullptr) {
        elements.push_back(
            lowerExpression(*matched->value, elementType, state).id);
      } else if (baseLocalId) {
        const HirExpressionId indexLiteral = addLiteralExpression(
            span, u64Type(), std::uint64_t{variantIndex});
        elements.push_back(addExpression(
            span, elementType,
            HirIndexExpression{tableBaseRead(), indexLiteral}));
      } else {
        problem("E0405", span,
                "table literal is missing key ." + variantName);
        elements.push_back(zeroExpressionFor(span, elementType));
      }
    }
    while (elements.size() < count)
      elements.push_back(zeroExpressionFor(span, elementType));
    const HirFunctionId ctor =
        arrayLiteralHelper(elementType, count, span);
    HirCallExpression call;
    call.target = HirDirectCallTarget{ctor};
    call.arguments = std::move(elements);
    const HirExpressionId arrayId =
        addExpression(span, targetType, std::move(call));
    if (prefixStatements.empty())
      return {arrayId, targetType};
    const HirBodyId bodyId =
        addBody(span, std::move(prefixStatements), arrayId);
    const HirExpressionId blockId =
        addExpression(span, targetType, HirBlockExpression{bodyId});
    return {blockId, targetType};
  }
  if (!decl || info == nullptr) {
    problem("E0301", span, "struct literal has no aggregate declaration");
    return {zeroExpressionFor(span, targetType), targetType};
  }
  const auto *declaration = hir_.find(*decl);
  const auto *structure =
      declaration == nullptr
          ? nullptr
          : std::get_if<HirStructDeclaration>(&declaration->payload);
  if (structure == nullptr) {
    problem("E0301", span, "struct literal target is not a struct");
    return {zeroExpressionFor(span, targetType), targetType};
  }
  std::vector<HirStatement> basePrefix;
  std::optional<std::uint32_t> structBaseLocal;
  std::optional<HirExpressionId> structBaseRead;
  auto structBase = [&]() -> HirExpressionId & {
    if (!structBaseRead)
      structBaseRead = addExpression(span, targetType,
                                     HirLocalExpression{*structBaseLocal});
    return *structBaseRead;
  };
  if (value.base && value.base->expression) {
    const auto baseExpr =
        lowerExpression(*value.base->expression, targetType, state);
    const std::uint32_t baseLocal = state.nextLocal++;
    structBaseLocal = baseLocal;
    const HirPatternId basePattern = reservePattern(span, targetType);
    hir_.patterns[basePattern.value].payload = HirBindingPattern{
        "__struct_base", HirBindingMode::Value, std::nullopt, baseLocal};
    HirLetStatement baseLet;
    baseLet.pattern = basePattern;
    baseLet.initializer = baseExpr.id;
    baseLet.mutableBinding = false;
    basePrefix.push_back(HirStatement{span, std::move(baseLet)});
  }
  std::vector<std::optional<HirExpressionId>> slots(structure->fields.size());
  for (const auto &entry : value.entries) {
    const auto found = std::find_if(
        structure->fields.begin(), structure->fields.end(),
        [&](const HirFieldDeclaration &field) {
          return field.name == entry.key.name.name;
        });
    if (found == structure->fields.end()) {
      problem("E0201", span,
              "unknown initializer field: " + entry.key.name.name);
      continue;
    }
    const std::size_t index =
        static_cast<std::size_t>(found - structure->fields.begin());
    if (slots[index]) {
      problem("E0403", span,
              "duplicate initializer field: " + entry.key.name.name);
      continue;
    }
    if (entry.value != nullptr) {
      slots[index] =
          lowerExpression(*entry.value, found->type, state).id;
    } else {
      const auto local = lookupLocal(state, entry.key.name.name);
      if (local) {
        slots[index] = addExpression(
            span, local->type, HirLocalExpression{local->local});
      } else {
        problem("E0201", span,
                "shorthand initializer has no binding: " +
                    entry.key.name.name);
        slots[index] = zeroExpressionFor(span, found->type);
      }
    }
  }
  std::vector<HirExpressionId> arguments;
  arguments.reserve(structure->fields.size());
  for (std::size_t i = 0; i < structure->fields.size(); ++i) {
    if (slots[i]) {
      arguments.push_back(*slots[i]);
    } else if (structBaseLocal) {
      arguments.push_back(addExpression(
          span, structure->fields[i].type,
          HirFieldExpression{structBase(), structure->fields[i].name,
                             structure->fields[i].index}));
    } else {
      arguments.push_back(
          zeroExpressionFor(span, structure->fields[i].type));
    }
  }
  HirCallExpression call;
  call.target = HirConstructorCallTarget{*decl, std::nullopt};
  call.genericArguments = genericArgsForType(targetType);
  call.arguments = std::move(arguments);
  const HirExpressionId id =
      addExpression(span, targetType, std::move(call));
  if (basePrefix.empty())
    return {id, targetType};
  const HirBodyId bodyId =
      addBody(span, std::move(basePrefix), id);
  const HirExpressionId blockId =
      addExpression(span, targetType, HirBlockExpression{bodyId});
  return {blockId, targetType};
}

bool ModuleLowerer::expressionIsLocalFree(
    HirExpressionId id, std::unordered_set<std::uint32_t> &visited) const {
  if (!visited.insert(id.value).second)
    return true;
  const auto *expr = hir_.find(id);
  if (expr == nullptr)
    return false;
  return std::visit(
      Overloaded{
          [&](const HirLiteralExpression &) { return true; },
          [&](const HirLocalExpression &) { return false; },
          [&](const HirDeclarationExpression &) { return true; },
          [&](const HirUnaryExpression &value) {
            return expressionIsLocalFree(value.operand, visited);
          },
          [&](const HirBinaryExpression &value) {
            return expressionIsLocalFree(value.left, visited) &&
                   expressionIsLocalFree(value.right, visited);
          },
          [&](const HirAssignmentExpression &) { return false; },
          [&](const HirCallExpression &value) {
            if (const auto *indirect =
                    std::get_if<HirIndirectCallTarget>(&value.target))
              if (!expressionIsLocalFree(indirect->callee, visited))
                return false;
            for (const auto argument : value.arguments)
              if (!expressionIsLocalFree(argument, visited))
                return false;
            return true;
          },
          [&](const HirFieldExpression &value) {
            return expressionIsLocalFree(value.base, visited);
          },
          [&](const HirIndexExpression &value) {
            return expressionIsLocalFree(value.base, visited) &&
                   expressionIsLocalFree(value.index, visited);
          },
          [&](const HirTupleExpression &value) {
            for (const auto element : value.elements)
              if (!expressionIsLocalFree(element, visited))
                return false;
            return true;
          },
          [&](const HirBorrowExpression &value) {
            return expressionIsLocalFree(value.value, visited);
          },
          [&](const HirCastExpression &value) {
            return expressionIsLocalFree(value.value, visited);
          },
          [&](const HirBlockExpression &) { return false; },
          [&](const HirIfExpression &) { return false; },
          [&](const HirMatchExpression &) { return false; },
          [&](const HirControlExpression &) { return false; },
          [&](const HirAwaitExpression &value) {
            return expressionIsLocalFree(value.value, visited);
          }},
      expr->payload);
}

ExprResult ModuleLowerer::lowerClosure(
    const frontend::ClosureExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  const HirFunctionType *expectedFn = nullptr;
  if (expected) {
    if (const auto *node = hir_.find(*expected))
      expectedFn = std::get_if<HirFunctionType>(&node->payload);
  }
  HirTypeId resultType =
      expectedFn != nullptr ? expectedFn->result : unitType();
  FnState closureState;
  closureState.returnType = resultType;
  closureState.returnMode = HirReturnMode::Owned;
  closureState.env = state.env;
  closureState.nextLocal = 0;
  closureState.rematerializeCaptures = true;
  closureState.scopes.push_back({});
  // Expose immutable outer bindings whose initializer is independent of
  // outer locals (for example literal-valued captures). The lambda body can
  // rematerialize those values without an environment ABI.
  for (auto scopeIt = state.scopes.rbegin();
       scopeIt != state.scopes.rend(); ++scopeIt) {
    for (const auto &[name, binding] : scopeIt->bindings) {
      if (closureState.scopes.back().bindings.contains(name))
        continue;
      if (!binding.initializer)
        continue;
      std::unordered_set<std::uint32_t> visited;
      if (expressionIsLocalFree(*binding.initializer, visited))
        closureState.scopes.back().bindings.emplace(name, binding);
    }
  }
  std::optional<ExprResult> preLoweredClosureBody;
  std::vector<HirStatement> preLoweredStatements;
  std::optional<HirExpressionId> preLoweredTail;
  bool preLoweredBody = false;
  std::vector<HirParameter> parameters;
  std::vector<HirTypeId> parameterTypes;
  for (std::size_t i = 0; i < value.parameters.size(); ++i) {
    const auto &parameter = value.parameters[i];
    HirTypeId type = unitType();
    if (parameter.type != nullptr) {
      type = lowerType(*parameter.type, state.env, span);
    } else if (expectedFn != nullptr &&
               i < expectedFn->parameters.size()) {
      type = expectedFn->parameters[i];
    } else {
      problem("E0301", span,
              "closure parameter type cannot be inferred");
    }
    parameterTypes.push_back(type);
    const std::uint32_t local = closureState.nextLocal++;
    const HirPatternId patternId = reservePattern(spanOf(parameter.span), type);
    hir_.patterns[patternId.value].payload = HirBindingPattern{
        parameter.name.name, HirBindingMode::Value, std::nullopt, local};
    closureState.scopes.back().bindings[parameter.name.name] =
        LocalBinding{local, type};
    HirParameter converted;
    converted.span = spanOf(parameter.span);
    converted.local = local;
    converted.pattern = patternId;
    converted.type = type;
    converted.access = hirAccessFromAst(parameter.access);
    parameters.push_back(converted);
  }
  if (expectedFn == nullptr && value.body != nullptr) {
    if (const auto *block =
            std::get_if<frontend::BlockExpr>(&value.body->node)) {
      if (block->block != nullptr) {
        closureState.scopes.push_back({});
        lowerBlockStatements(*block->block, closureState,
                             preLoweredStatements, std::nullopt, true,
                             preLoweredTail);
        closureState.scopes.pop_back();
        if (preLoweredTail) {
          resultType = hir_.expressions[preLoweredTail->value].type;
          closureState.returnType = resultType;
        }
        preLoweredBody = true;
      }
    } else {
      preLoweredClosureBody =
          lowerExpression(*value.body, std::nullopt, closureState);
      resultType = preLoweredClosureBody->type;
      closureState.returnType = resultType;
      preLoweredBody = true;
    }
  }
  const std::string lambdaName = moduleLocalSymbolName(
      "__zeno_lambda_" + std::to_string(syntheticCounter_++));
  const HirBodyId bodyId = addBody(span, {});
  const HirTypeId functionTypeId =
      functionType(parameterTypes, resultType, HirReturnMode::Owned, false, {},
                   span);
  const HirFunctionId functionId = addFunctionShell(
      span, uniqueFunctionName(lambdaName), std::move(parameters), resultType,
      bodyId, HirAbi::Zeno, false, false, false, false, {},
      HirReturnMode::Owned, false, {});
  canonicalFunctions_[functionId.value] = lambdaName;
  {
    FnState *saved = currentFn_;
    currentFn_ = &closureState;
    closureState.function = functionId;
    std::vector<HirStatement> statements;
    std::optional<HirExpressionId> tail;
    if (value.body != nullptr) {
      if (const auto *block = std::get_if<frontend::BlockExpr>(
              &value.body->node)) {
        if (block->block != nullptr) {
          if (preLoweredBody) {
            statements = std::move(preLoweredStatements);
            tail = preLoweredTail;
          } else {
            closureState.scopes.push_back({});
            lowerBlockStatements(*block->block, closureState, statements,
                                 resultType != unitType()
                                     ? std::optional<HirTypeId>(resultType)
                                     : std::nullopt,
                                 resultType != unitType(), tail);
            closureState.scopes.pop_back();
          }
        }
      } else if (preLoweredClosureBody) {
        tail = preLoweredClosureBody->id;
      } else {
        tail = lowerExpression(*value.body, resultType, closureState).id;
      }
    }
    hir_.bodies[bodyId.value] =
        {bodyId, span, std::move(statements), tail};
    currentFn_ = saved;
  }
  const HirDeclarationId declarationId = addDeclaration(
      span, uniqueDeclarationName(lambdaName),
      HirFunctionDeclaration{functionId});
  HirDeclarationExpression declaration;
  declaration.declaration = declarationId;
  const HirExpressionId id = addExpression(
      span, functionTypeId, std::move(declaration));
  return {id, functionTypeId};
}

ExprResult ModuleLowerer::lowerIfExpression(
    const frontend::IfExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  HirTypeId resultType = expected.value_or(unitType());
  if (const auto *is = std::get_if<IsExpr>(&value.condition->node);
      is != nullptr && is->expression != nullptr && is->pattern != nullptr) {
    const auto subject =
        lowerExpression(*is->expression, std::nullopt, state);
    if (const auto variantIndex =
            variantIndexForPattern(subject.type, *is->pattern)) {
      const HirExpressionId predicate = makeVariantPredicate(
          subject.type, *variantIndex, subject.id, span);
      state.scopes.push_back({});
      std::vector<HirStatement> extractedBindings;
      extractPatternBindings(*is->pattern, subject.type, subject.id, state,
                             span, extractedBindings);
      const HirBodyId thenBody =
          value.thenBlock != nullptr
              ? lowerBlock(*value.thenBlock,
                           resultType != unitType()
                               ? std::optional<HirTypeId>(resultType)
                               : std::nullopt,
                           state, resultType != unitType())
              : addBody(span, {});
      if (!extractedBindings.empty()) {
        auto &thenStatements = hir_.bodies[thenBody.value].statements;
        extractedBindings.insert(extractedBindings.end(),
                                 thenStatements.begin(), thenStatements.end());
        thenStatements = std::move(extractedBindings);
      }
      state.scopes.pop_back();
      std::optional<HirBodyId> elseBody;
      if (value.elseBlock != nullptr) {
        elseBody = lowerBlock(*value.elseBlock,
                              resultType != unitType()
                                  ? std::optional<HirTypeId>(resultType)
                                  : std::nullopt,
                              state, resultType != unitType());
      } else if (value.elseIf != nullptr) {
        const auto elseIfResult =
            lowerExpression(*value.elseIf, resultType, state);
        elseBody = addBody(span, {}, elseIfResult.id);
      }
      HirIfExpression converted;
      converted.condition = predicate;
      converted.thenBody = thenBody;
      converted.elseBody = elseBody;
      const HirExpressionId id =
          addExpression(span, resultType, std::move(converted));
      return {id, resultType};
    }
    state.scopes.push_back({});
    const HirPatternId patternId =
        lowerPattern(*is->pattern, subject.type, state, false);
    std::vector<HirStatement> extractedBindings;
    extractPatternBindings(*is->pattern, subject.type, subject.id, state,
                           span, extractedBindings);
    const HirBodyId thenBody =
        value.thenBlock != nullptr
            ? lowerBlock(*value.thenBlock,
                         resultType != unitType()
                             ? std::optional<HirTypeId>(resultType)
                             : std::nullopt,
                         state, resultType != unitType())
            : addBody(span, {});
    if (!extractedBindings.empty()) {
      auto &thenStatements = hir_.bodies[thenBody.value].statements;
      extractedBindings.insert(extractedBindings.end(), thenStatements.begin(),
                               thenStatements.end());
      thenStatements = std::move(extractedBindings);
    }
    state.scopes.pop_back();
    std::optional<HirBodyId> elseBody;
    if (value.elseBlock != nullptr) {
      elseBody = lowerBlock(*value.elseBlock,
                            resultType != unitType()
                                ? std::optional<HirTypeId>(resultType)
                                : std::nullopt,
                            state, resultType != unitType());
    } else if (value.elseIf != nullptr) {
      const auto elseIfResult =
          lowerExpression(*value.elseIf, resultType, state);
      elseBody = addBody(span, {}, elseIfResult.id);
    }
    const HirPatternId wildcard =
        reservePattern(span, subject.type);
    hir_.patterns[wildcard.value].payload = HirWildcardPattern{};
    const HirBodyId negativeBody =
        elseBody ? *elseBody
                 : addBody(span, {},
                           resultType == unitType()
                               ? std::optional<HirExpressionId>(
                                     addUnitLiteral(span))
                               : std::nullopt);
    HirMatchExpression converted;
    converted.scrutinee = subject.id;
    converted.arms.push_back(
        {span, patternId, std::nullopt, thenBody});
    converted.arms.push_back(
        {span, wildcard, std::nullopt, negativeBody});
    const HirExpressionId id =
        addExpression(span, resultType, std::move(converted));
    return {id, resultType};
  }
  const auto condition =
      lowerExpression(*value.condition, boolType(), state);
  std::optional<HirBodyId> elseBody;
  if (value.thenBlock != nullptr) {
    const bool inferValue =
        !expected.has_value() &&
        (value.elseBlock != nullptr || value.elseIf != nullptr);
    const bool wantsTail = resultType != unitType() || inferValue;
    const HirBodyId body = lowerBlock(
        *value.thenBlock,
        resultType != unitType() ? std::optional<HirTypeId>(resultType)
                                 : std::nullopt,
        state, wantsTail);
    if (inferValue) {
      const auto &thenNode = hir_.bodies[body.value];
      if (thenNode.tail) {
        const HirTypeId tailType = hir_.expressions[thenNode.tail->value].type;
        if (tailType.valid() && tailType != neverType())
          resultType = tailType;
      }
    }
    // lowerBlock already pushed and popped scope.
    elseBody.reset();
    if (value.elseBlock != nullptr) {
      elseBody = lowerBlock(
          *value.elseBlock,
          resultType != unitType() ? std::optional<HirTypeId>(resultType)
                                   : std::nullopt,
          state, resultType != unitType() || inferValue);
      if (inferValue && resultType == unitType() && elseBody) {
        const auto &elseNode = hir_.bodies[elseBody->value];
        if (elseNode.tail) {
          const HirTypeId tailType =
              hir_.expressions[elseNode.tail->value].type;
          if (tailType.valid() && tailType != neverType())
            resultType = tailType;
        }
      }
    } else if (value.elseIf != nullptr) {
      state.scopes.push_back({});
      const std::optional<HirTypeId> elseIfExpected =
          resultType != unitType()
              ? std::optional<HirTypeId>(resultType)
              : (expected.has_value() ? expected : std::nullopt);
      const auto elseIfResult =
          lowerExpression(*value.elseIf, elseIfExpected, state);
      state.scopes.pop_back();
      if (inferValue && resultType == unitType() &&
          elseIfResult.type.valid() && elseIfResult.type != neverType()) {
        resultType = elseIfResult.type;
      }
      elseBody = addBody(span, {}, elseIfResult.id);
    }
    HirIfExpression converted;
    converted.condition = condition.id;
    converted.thenBody = body;
    converted.elseBody = elseBody;
    const HirExpressionId id =
        addExpression(span, resultType, std::move(converted));
    return {id, resultType};
  }
  HirIfExpression converted;
  converted.condition = condition.id;
  converted.thenBody = addBody(span, {});
  const HirExpressionId id =
      addExpression(span, resultType, std::move(converted));
  return {id, resultType};
}

ExprResult ModuleLowerer::lowerMatchExpression(
    const frontend::MatchExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  const auto scrutinee =
      lowerExpression(*value.scrutinee, std::nullopt, state);
  HirTypeId resultType = expected.value_or(unitType());
  const auto subjectDecl = declarationOfType(scrutinee.type);
  const auto *subjectInfo = subjectDecl ? declInfo(*subjectDecl) : nullptr;
  const bool enumLike =
      subjectInfo != nullptr &&
      (subjectInfo->isEnum || subjectInfo->optionResultStruct);
  bool canDesugarEnumMatch = enumLike && !value.arms.empty();
  auto supportsPatternRecursive = [&](auto &&self, const frontend::Pattern &pattern) -> bool {
    if (std::holds_alternative<BindingPattern>(pattern.node) ||
        std::holds_alternative<WildcardPattern>(pattern.node))
      return true;
    if (const auto *path = std::get_if<PathPattern>(&pattern.node)) {
      for (const auto &field : path->fields)
        if (field.pattern && !self(self, *field.pattern))
          return false;
      for (const auto &pos : path->positional)
        if (pos && !self(self, *pos))
          return false;
      return true;
    }
    if (const auto *orPattern = std::get_if<OrPattern>(&pattern.node)) {
      if (orPattern->alternatives.empty())
        return false;
      for (const auto &alt : orPattern->alternatives)
        if (alt == nullptr || !self(self, *alt))
          return false;
      return true;
    }
    return false;
  };
  if (canDesugarEnumMatch) {
    for (const auto &arm : value.arms) {
      if (arm.pattern == nullptr || arm.guard != nullptr ||
          !supportsPatternRecursive(supportsPatternRecursive,
                                    *arm.pattern)) {
        canDesugarEnumMatch = false;
        break;
      }
    }
  }
  if (canDesugarEnumMatch) {
    const std::uint32_t subjectLocal = state.nextLocal++;
    const std::string subjectName =
        "__zeno_match_scrutinee_" + std::to_string(syntheticCounter_++);
    const bool movedScrutinee = value.access == frontend::AccessMode::Move;
    if (movedScrutinee && scrutinee.id.valid())
      hir_.expressions[scrutinee.id.value].access = AccessMode::Move;
    const HirPatternId subjectPattern =
        reservePattern(span, scrutinee.type);
    hir_.patterns[subjectPattern.value].payload = HirBindingPattern{
        subjectName,
        movedScrutinee ? HirBindingMode::Value : HirBindingMode::Ref,
        std::nullopt, subjectLocal};
    HirLetStatement subjectLet;
    subjectLet.pattern = subjectPattern;
    subjectLet.initializer = scrutinee.id;
    subjectLet.mutableBinding = false;
    const HirExpressionId baseRead =
        addExpression(span, scrutinee.type,
                      HirLocalExpression{subjectLocal});
    auto conditionForPattern =
        [&](auto &&self, const frontend::Pattern &pattern)
        -> std::optional<HirExpressionId> {
      if (std::holds_alternative<BindingPattern>(pattern.node) ||
          std::holds_alternative<WildcardPattern>(pattern.node))
        return std::nullopt;
      if (const auto variantIndex =
              variantIndexForPattern(scrutinee.type, pattern)) {
        return makeVariantPredicate(scrutinee.type, *variantIndex, baseRead,
                                    span);
      }
      if (const auto *orPattern = std::get_if<OrPattern>(&pattern.node)) {
        std::optional<HirExpressionId> combined;
        for (const auto &alt : orPattern->alternatives) {
          auto predicate = self(self, *alt);
          if (!predicate)
            return std::nullopt;
          if (!combined) {
            combined = *predicate;
          } else {
            combined = addExpression(
                span, boolType(),
                HirBinaryExpression{HirBinaryOperator::LogicalOr, *combined,
                                    *predicate});
          }
        }
        return combined;
      }
      return std::nullopt;
    };
    bool allNever = true;
    auto lowerArmBody = [&](const frontend::MatchArm &arm,
                            const SourceSpan &armSpan) -> HirExpressionId {
      state.scopes.push_back({});
      std::vector<HirStatement> extracted;
      extractPatternBindings(*arm.pattern, scrutinee.type, baseRead, state,
                             armSpan, extracted);
      std::vector<HirStatement> statements;
      std::optional<HirExpressionId> tail;
      if (arm.statementBody != nullptr) {
        lowerStatement(*arm.statementBody, state, statements);
        const bool controlStatement =
            std::holds_alternative<frontend::ReturnStatement>(
                arm.statementBody->node) ||
            std::holds_alternative<frontend::BreakStatement>(
                arm.statementBody->node) ||
            std::holds_alternative<frontend::ContinueStatement>(
                arm.statementBody->node);
        if (controlStatement && statements.size() == 1) {
          if (const auto *exprStmt = std::get_if<HirExpressionStatement>(
                  &statements.front().payload)) {
            const auto *expr = hir_.find(exprStmt->expression);
            if (expr != nullptr && expr->type == neverType()) {
              tail = exprStmt->expression;
              statements.clear();
            }
          }
        }
      } else if (arm.body != nullptr) {
        if (const auto *block =
                std::get_if<frontend::BlockExpr>(&arm.body->node)) {
          if (block->block != nullptr) {
            state.scopes.push_back({});
            lowerBlockStatements(
                *block->block, state, statements,
                resultType != unitType()
                    ? std::optional<HirTypeId>(resultType)
                    : std::nullopt,
                resultType != unitType(), tail);
            state.scopes.pop_back();
          }
        } else if (resultType != unitType()) {
          tail = lowerExpression(*arm.body, resultType, state).id;
        } else {
          statements.push_back(
              {armSpan,
               HirExpressionStatement{
                   lowerExpression(*arm.body, std::nullopt, state).id}});
        }
      }
      if (!tail && !statements.empty()) {
        if (const auto *exprStmt = std::get_if<HirExpressionStatement>(
                &statements.back().payload)) {
          const auto *expr = hir_.find(exprStmt->expression);
          if (expr != nullptr && expr->type == neverType()) {
            tail = exprStmt->expression;
            statements.pop_back();
          }
        }
      }
      if (!(tail && hir_.expressions[tail->value].type == neverType()))
        allNever = false;
      if (!extracted.empty()) {
        extracted.insert(extracted.end(), statements.begin(),
                         statements.end());
        statements = std::move(extracted);
      }
      const HirBodyId bodyId =
          addBody(armSpan, std::move(statements), tail);
      state.scopes.pop_back();
      return addExpression(armSpan, resultType,
                           HirBlockExpression{bodyId});
    };
    std::function<HirExpressionId(std::size_t)> buildChain =
        [&](std::size_t index) -> HirExpressionId {
      const auto &arm = value.arms[index];
      const SourceSpan armSpan = spanOf(arm.span);
      const bool last = index + 1 >= value.arms.size();
      if (last)
        return lowerArmBody(arm, armSpan);
      auto condition = conditionForPattern(conditionForPattern, *arm.pattern);
      if (!condition)
        return lowerArmBody(arm, armSpan);
      const HirExpressionId thenExpr = lowerArmBody(arm, armSpan);
      const HirExpressionId elseExpr = buildChain(index + 1);
      const HirBodyId thenBody = addBody(armSpan, {}, thenExpr);
      const HirBodyId elseBody = addBody(armSpan, {}, elseExpr);
      HirIfExpression convertedIf;
      convertedIf.condition = *condition;
      convertedIf.thenBody = thenBody;
      convertedIf.elseBody = elseBody;
      return addExpression(armSpan, resultType, std::move(convertedIf));
    };
    const HirExpressionId chain = buildChain(0);
    const HirTypeId finalType =
        !expected && allNever ? neverType() : resultType;
    if (finalType != resultType && hir_.find(chain) != nullptr)
      hir_.expressions[chain.value].type = finalType;
    const HirBodyId blockBody =
        addBody(span, {HirStatement{span, std::move(subjectLet)}}, chain);
    const HirExpressionId id =
        addExpression(span, finalType, HirBlockExpression{blockBody});
    return {id, finalType};
  }
  HirMatchExpression converted;
  converted.scrutinee = scrutinee.id;
  for (const auto &arm : value.arms) {
    state.scopes.push_back({});
    if (arm.pattern == nullptr) {
      state.scopes.pop_back();
      continue;
    }
    const HirPatternId patternId =
        lowerPattern(*arm.pattern, scrutinee.type, state, false);
    std::vector<HirStatement> extractedBindings;
    extractPatternBindings(*arm.pattern, scrutinee.type, scrutinee.id, state,
                           spanOf(arm.span), extractedBindings);
    std::optional<HirExpressionId> guard;
    if (arm.guard != nullptr)
      guard = lowerExpression(*arm.guard, boolType(), state).id;
    std::vector<HirStatement> statements;
    std::optional<HirExpressionId> tail;
    if (arm.statementBody != nullptr) {
      lowerStatement(*arm.statementBody, state, statements);
      const bool controlStatement =
          std::holds_alternative<frontend::ReturnStatement>(
              arm.statementBody->node) ||
          std::holds_alternative<frontend::BreakStatement>(
              arm.statementBody->node) ||
          std::holds_alternative<frontend::ContinueStatement>(
              arm.statementBody->node);
      if (controlStatement && statements.size() == 1) {
        if (const auto *exprStmt = std::get_if<HirExpressionStatement>(
                &statements.front().payload)) {
          const auto *expr = hir_.find(exprStmt->expression);
          if (expr != nullptr && expr->type == neverType()) {
            tail = exprStmt->expression;
            statements.clear();
          }
        }
      }
    } else if (arm.body != nullptr) {
      if (const auto *block = std::get_if<frontend::BlockExpr>(&arm.body->node)) {
        if (block->block != nullptr) {
          state.scopes.push_back({});
          lowerBlockStatements(
              *block->block, state, statements,
              resultType != unitType() ? std::optional<HirTypeId>(resultType)
                                       : std::nullopt,
              resultType != unitType(), tail);
          state.scopes.pop_back();
        }
      } else if (resultType != unitType()) {
        tail = lowerExpression(*arm.body, resultType, state).id;
      } else {
        statements.push_back(
            {spanOf(arm.span),
             HirExpressionStatement{lowerExpression(*arm.body, std::nullopt, state).id}});
      }
    }
    if (!extractedBindings.empty()) {
      extractedBindings.insert(extractedBindings.end(), statements.begin(),
                               statements.end());
      statements = std::move(extractedBindings);
    }
    const HirBodyId bodyId = addBody(spanOf(arm.span), std::move(statements),
                                     tail);
    converted.arms.push_back({spanOf(arm.span), patternId, guard, bodyId});
    state.scopes.pop_back();
  }
  if (!expected && !converted.arms.empty()) {
    bool allNever = true;
    for (const auto &arm : converted.arms) {
      const auto *body = hir_.find(arm.body);
      if (body == nullptr || !body->tail ||
          hir_.expressions[body->tail->value].type != neverType()) {
        allNever = false;
        break;
      }
    }
    if (allNever)
      resultType = neverType();
  }
  const HirExpressionId id =
      addExpression(span, resultType, std::move(converted));
  return {id, resultType};
}

ExprResult ModuleLowerer::lowerAwaitExpression(
    const frontend::AwaitExpr &value, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  (void)expected;
  const auto operand = lowerExpression(*value.operand, std::nullopt, state);
  const HirExpressionId id =
      addExpression(span, operand.type,
                    HirAwaitExpression{operand.id});
  return {id, operand.type};
}

ExprResult ModuleLowerer::lowerBlockExpression(
    const frontend::Block &block, const frontend::Expr &expression,
    std::optional<HirTypeId> expected, FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  HirTypeId resultType = expected.value_or(unitType());
  const HirBodyId bodyId = lowerBlock(
      block,
      resultType != unitType() ? std::optional<HirTypeId>(resultType)
                               : std::nullopt,
      state, resultType != unitType());
  const HirExpressionId id =
      addExpression(span, resultType, HirBlockExpression{bodyId});
  return {id, resultType};
}

ExprResult ModuleLowerer::lowerExpression(
    const frontend::Expr &expression, std::optional<HirTypeId> expected,
    FnState &state) {
  const SourceSpan span = spanOf(expression.span);
  return std::visit(
      Overloaded{
          [&](const InvalidExpr &) -> ExprResult {
            problem("E0004", span, "invalid expression");
            return {zeroExpressionFor(span, expected.value_or(unitType())),
                    expected.value_or(unitType())};
          },
          [&](const LiteralExpr &value) -> ExprResult {
            return lowerLiteralExpression(value.literal, expected, span);
          },
          [&](const StringLiteralExpr &value) -> ExprResult {
            return lowerStringLiteral(value, span, state);
          },
          [&](const NameExpr &value) -> ExprResult {
            if (const auto local = lookupLocal(state, value.name.name)) {
              if (state.rematerializeCaptures && local->initializer)
                return {*local->initializer, local->type};
              const HirExpressionId id = addExpression(
                  span, local->type, HirLocalExpression{local->local});
              return {id, local->type};
            }
            if (value.name.name == "None") {
              HirTypeId optionType = expected.value_or(unitType());
              const auto decl = declarationOfType(optionType);
              const auto *info = decl ? declInfo(*decl) : nullptr;
              if (info == nullptr || info->templateName != "Option") {
                TypeArgValue arg;
                arg.type = unitType();
                optionType = makeOptionOrResultSpecialization(
                    "Option", {arg}, span);
              }
              return makeVariantConstructor(optionType, 1, {}, span);
            }
            const auto symbol =
                resolveTopLevelName(module_.id, value.name.name);
            if (symbol) {
              if (const auto decl =
                      materializeConstSymbol(*symbol, span)) {
                HirTypeId type = unitType();
                if (const auto typeFound = symbolConstTypes_.find(*symbol);
                    typeFound != symbolConstTypes_.end())
                  type = typeFound->second;
                HirDeclarationExpression expr;
                expr.declaration = *decl;
                const HirExpressionId id =
                    addExpression(span, type, std::move(expr));
                return {id, type};
              }
            }
            problem("E0201", span,
                    "unresolved name: " + value.name.name);
            return {zeroExpressionFor(span, expected.value_or(unitType())),
                    expected.value_or(unitType())};
          },
          [&](const EnumShortExpr &value) -> ExprResult {
            if (!expected) {
              problem("E0301", span,
                      "short enum constructor requires an expected type");
              return {zeroExpressionFor(span, unitType()), unitType()};
            }
            const auto decl = declarationOfType(*expected);
            const auto *info = decl ? declInfo(*decl) : nullptr;
            if (!decl || info == nullptr || !info->isEnum) {
              problem("E0301", span,
                      "short enum constructor target is not an enum");
              return {zeroExpressionFor(span, *expected), *expected};
            }
            const auto variant = enumVariantIndex(*info, value.name.name);
            if (!variant) {
              problem("E0201", span,
                      "unknown enum variant: " + value.name.name);
              return {zeroExpressionFor(span, *expected), *expected};
            }
            return makeVariantConstructor(*expected, *variant, {}, span);
          },
          [&](const HoleExpr &value) -> ExprResult {
            problem("E0311", span,
                    "hole expression is not allowed in checked code" +
                        (value.name ? " (" + value.name->name + ")" : ""));
            const HirTypeId type = expected.value_or(unitType());
            return {zeroExpressionFor(span, type), type};
          },
          [&](const TupleExpr &tuple) -> ExprResult {
            if (tuple.elements.empty()) {
              const HirExpressionId id = addUnitLiteral(span);
              return {id, unitType()};
            }
            std::vector<HirExpressionId> elements;
            std::vector<HirTypeId> elementTypes;
            const HirTupleType *expectedTuple = nullptr;
            if (expected) {
              if (const auto *node = hir_.find(*expected))
                expectedTuple =
                    std::get_if<HirTupleType>(&node->payload);
            }
            for (std::size_t i = 0; i < tuple.elements.size(); ++i) {
              const std::optional<HirTypeId> elementExpected =
                  expectedTuple != nullptr &&
                          i < expectedTuple->elements.size()
                      ? std::optional<HirTypeId>(
                            expectedTuple->elements[i])
                      : std::nullopt;
              const auto element =
                  lowerExpression(*tuple.elements[i], elementExpected, state);
              elements.push_back(element.id);
              elementTypes.push_back(element.type);
            }
            const HirTypeId tupleTypeId = tupleType(elementTypes, span);
            const HirExpressionId id = addExpression(
                span, tupleTypeId,
                HirTupleExpression{std::move(elements)});
            return {id, tupleTypeId};
          },
          [&](const ParenExpr &paren) -> ExprResult {
            return lowerExpression(*paren.expression, expected, state);
          },
          [&](const ArrayExpr &array) -> ExprResult {
            return lowerArrayLiteral(array, span, expected, state);
          },
          [&](const CallExpr &call) -> ExprResult {
            return lowerCallExpression(call, expression, expected, state);
          },
          [&](const FieldExpr &field) -> ExprResult {
            return lowerFieldExpression(field, expression, expected, state);
          },
          [&](const IndexExpr &index) -> ExprResult {
            return lowerIndexExpression(index, expression, expected, state);
          },
          [&](const TryExpr &value) -> ExprResult {
            return lowerTryExpression(value, expression, expected, state);
          },
          [&](const CastExpr &cast) -> ExprResult {
            HirTypeId targetType = unitType();
            if (cast.type != nullptr)
              targetType = lowerType(*cast.type, state.env, span);
            const auto operand =
                lowerExpression(*cast.operand, std::nullopt, state);
            const HirExpressionId id = addExpression(
                span, targetType,
                HirCastExpression{operand.id, targetType});
            return {id, targetType};
          },
          [&](const UnaryExpr &unary) -> ExprResult {
            return lowerUnaryExpression(unary, expression, expected, state);
          },
          [&](const BinaryExpr &binary) -> ExprResult {
            return lowerBinaryExpression(binary, expression, expected, state);
          },
          [&](const IsExpr &is) -> ExprResult {
            const auto subject =
                lowerExpression(*is.expression, std::nullopt, state);
            if (is.pattern == nullptr) {
              const HirExpressionId id =
                  addLiteralExpression(span, boolType(), false);
              return {id, boolType()};
            }
            if (const auto variantIndex =
                    variantIndexForPattern(subject.type, *is.pattern)) {
              const HirExpressionId predicate = makeVariantPredicate(
                  subject.type, *variantIndex, subject.id, span);
              return {predicate, boolType()};
            }
            const HirPatternId patternId =
                lowerPattern(*is.pattern, subject.type, state, false);
            const HirExpressionId trueExpr =
                addLiteralExpression(span, boolType(), true);
            const HirExpressionId falseExpr =
                addLiteralExpression(span, boolType(), false);
            const HirPatternId wildcard = reservePattern(span, subject.type);
            hir_.patterns[wildcard.value].payload =
                HirWildcardPattern{};
            HirMatchExpression match;
            match.scrutinee = subject.id;
            match.arms.push_back(
                {span, patternId, std::nullopt,
                 addBody(span, {}, trueExpr)});
            match.arms.push_back(
                {span, wildcard, std::nullopt,
                 addBody(span, {}, falseExpr)});
            const HirExpressionId id =
                addExpression(span, boolType(), std::move(match));
            return {id, boolType()};
          },
          [&](const AwaitExpr &value) -> ExprResult {
            return lowerAwaitExpression(value, expression, expected, state);
          },
          [&](const AccessExpr &value) -> ExprResult {
            const auto lowered =
                lowerExpression(*value.place, expected, state);
            hir_.expressions[lowered.id.value].access =
                value.access == frontend::AccessMode::Move
                    ? semantic::AccessMode::Move
                    : value.access == frontend::AccessMode::Mut
                          ? semantic::AccessMode::Write
                          : semantic::AccessMode::Read;
            return lowered;
          },
          [&](const GenericArgsExpr &) -> ExprResult {
            problem("E0301", span,
                    "explicit generic arguments require a call target");
            return {zeroExpressionFor(span, expected.value_or(unitType())),
                    expected.value_or(unitType())};
          },
          [&](const ClosureExpr &closure) -> ExprResult {
            return lowerClosure(closure, expression, expected, state);
          },
          [&](const StructLiteralExpr &literal) -> ExprResult {
            return lowerStructLiteral(literal, expression, expected, state);
          },
          [&](const IfExpr &value) -> ExprResult {
            return lowerIfExpression(value, expression, expected, state);
          },
          [&](const MatchExpr &value) -> ExprResult {
            return lowerMatchExpression(value, expression, expected, state);
          },
          [&](const LoopExpr &value) -> ExprResult {
            const HirExpressionId trueExpr =
                addLiteralExpression(span, boolType(), true);
            HirBodyId bodyId = addBody(span, {});
            if (value.body != nullptr) {
              state.scopes.push_back({});
              std::vector<HirStatement> statements;
              std::optional<HirExpressionId> tail;
              lowerBlockStatements(*value.body, state, statements, std::nullopt,
                                   false, tail);
              state.scopes.pop_back();
              bodyId = addBody(spanOf(value.body->span), std::move(statements),
                               tail);
            }
            HirWhileExpression whileExpr;
            whileExpr.condition = trueExpr;
            whileExpr.body = bodyId;
            HirControlExpression control;
            control.control = whileExpr;
            const HirExpressionId id =
                addExpression(span, unitType(), std::move(control));
            return {id, unitType()};
          },
          [&](const TrustBlockExpr &value) -> ExprResult {
            if (value.body == nullptr)
              return {zeroExpressionFor(span, expected.value_or(unitType())),
                      expected.value_or(unitType())};
            return lowerBlockExpression(*value.body, expression, expected,
                                        state);
          },
          [&](const BlockExpr &value) -> ExprResult {
            if (value.block == nullptr)
              return {zeroExpressionFor(span, expected.value_or(unitType())),
                      expected.value_or(unitType())};
            return lowerBlockExpression(*value.block, expression, expected,
                                        state);
          }},
      expression.node);
}

// __ZENO_SOURCE_LOWERING_IMPL7__

void ModuleLowerer::lowerBlockStatements(
    const frontend::Block &block, FnState &state,
    std::vector<HirStatement> &out,
    std::optional<HirTypeId> tailExpected, bool wantsTail,
    std::optional<HirExpressionId> &tail) {
  for (std::size_t index = 0; index < block.statements.size(); ++index) {
    const auto &statement = block.statements[index];
    if (statement == nullptr)
      continue;
    if (wantsTail && index + 1 == block.statements.size()) {
      if (const auto *expressionStatement =
              std::get_if<frontend::ExpressionStatement>(&statement->node)) {
        if (expressionStatement->expression != nullptr) {
          tail = lowerExpression(*expressionStatement->expression,
                                 tailExpected, state).id;
          break;
        }
      }
    }
    lowerStatement(*statement, state, out);
  }
}

HirBodyId ModuleLowerer::lowerBlock(const frontend::Block &block,
                                    std::optional<HirTypeId> tailExpected,
                                    FnState &state, bool wantsTail) {
  state.scopes.push_back({});
  std::vector<HirStatement> statements;
  std::optional<HirExpressionId> tail;
  lowerBlockStatements(block, state, statements, tailExpected, wantsTail,
                       tail);
  state.scopes.pop_back();
  return addBody(spanOf(block.span), std::move(statements), tail);
}

void ModuleLowerer::lowerStatement(const frontend::Statement &statement,
                                   FnState &state,
                                   std::vector<HirStatement> &out) {
  const SourceSpan stmtSpan = spanOf(statement.span);
  std::visit(
      Overloaded{
          [&](const frontend::InvalidStatement &) {},
          [&](const frontend::ExpressionStatement &value) {
            if (value.expression == nullptr)
              return;
            const std::optional<HirTypeId> expectedType =
                std::holds_alternative<frontend::IfExpr>(value.expression->node)
                    ? std::optional<HirTypeId>(unitType())
                    : std::nullopt;
            const auto lowered =
                lowerExpression(*value.expression, expectedType, state);
            out.push_back({stmtSpan,
                           HirExpressionStatement{lowered.id}});
          },
          [&](const frontend::AssignmentStatement &value) {
            if (value.target == nullptr || value.value == nullptr)
              return;
            const auto target =
                lowerExpression(*value.target, std::nullopt, state);
            const auto assigned =
                lowerExpression(*value.value, target.type, state);
            HirAssignmentOperator op = HirAssignmentOperator::Assign;
            const bool wrapping =
                value.op == AssignOperator::AddWrapping ||
                value.op == AssignOperator::SubtractWrapping ||
                value.op == AssignOperator::MultiplyWrapping;
            switch (value.op) {
            case AssignOperator::Assign: op = HirAssignmentOperator::Assign; break;
            case AssignOperator::Add: op = HirAssignmentOperator::Add; break;
            case AssignOperator::AddWrapping:
              op = HirAssignmentOperator::AddWrapping; break;
            case AssignOperator::Subtract:
              op = HirAssignmentOperator::Subtract; break;
            case AssignOperator::SubtractWrapping:
              op = HirAssignmentOperator::SubtractWrapping; break;
            case AssignOperator::Multiply:
              op = HirAssignmentOperator::Multiply; break;
            case AssignOperator::MultiplyWrapping:
              op = HirAssignmentOperator::MultiplyWrapping; break;
            case AssignOperator::Divide: op = HirAssignmentOperator::Divide; break;
            case AssignOperator::Remainder:
              op = HirAssignmentOperator::Remainder; break;
            case AssignOperator::BitAnd: op = HirAssignmentOperator::BitAnd; break;
            case AssignOperator::BitOr: op = HirAssignmentOperator::BitOr; break;
            case AssignOperator::BitXor: op = HirAssignmentOperator::BitXor; break;
            case AssignOperator::ShiftLeft: op = HirAssignmentOperator::ShiftLeft; break;
            case AssignOperator::ShiftRight: op = HirAssignmentOperator::ShiftRight; break;
            }
            HirAssignmentExpression assignment{op, target.id, assigned.id};
            const auto span = spanOf(statement.span);
            const HirExpressionId expressionId =
                addExpression(span, unitType(), std::move(assignment));
            if (wrapping && currentFn_ != nullptr) {
              functionExtras_[currentFn_->function.value]
                  .wrappingExpressions.insert(expressionId.value);
            }
            out.push_back({span, HirExpressionStatement{expressionId}});
          },
          [&](const frontend::BindingStatement &value) {
            std::optional<HirTypeId> annotation;
            if (value.type != nullptr)
              annotation = lowerType(*value.type, state.env, stmtSpan);
            std::optional<ExprResult> initializer;
            if (value.initializer != nullptr)
              initializer =
                  lowerExpression(*value.initializer, annotation, state);
            HirTypeId type = annotation.value_or(
                initializer ? initializer->type : unitType());
            HirExpressionId initId = initializer ? initializer->id
                                                 : zeroExpressionFor(stmtSpan, type);
            if (value.pattern == nullptr) {
              out.push_back(
                  {stmtSpan,
                   HirLetStatement{reservePattern(stmtSpan, type), annotation,
                                   initId, value.mutableBinding}});
              return;
            }
            const bool simplePattern =
                std::holds_alternative<frontend::BindingPattern>(
                    value.pattern->node) ||
                std::holds_alternative<frontend::WildcardPattern>(
                    value.pattern->node);
            if (simplePattern) {
              const HirPatternId patternId =
                  lowerPattern(*value.pattern, type, state, true);
              if (!value.mutableBinding && !state.scopes.empty()) {
                if (const auto *binding =
                        std::get_if<frontend::BindingPattern>(
                            &value.pattern->node)) {
                  if (auto found =
                          state.scopes.back().bindings.find(
                              binding->name.name);
                      found != state.scopes.back().bindings.end())
                    found->second.initializer = initId;
                }
              }
              HirLetStatement let;
              let.pattern = patternId;
              let.annotation = annotation;
              let.initializer = initId;
              let.mutableBinding = value.mutableBinding;
              out.push_back({stmtSpan, std::move(let)});
              return;
            }
            // Destructuring patterns are expanded into single-binding lets so
            // every binding participates in the checker's local context.
            auto emitSimpleBinding = [&](const std::string &name,
                                         HirTypeId bindingType,
                                         HirExpressionId initializerId,
                                         const SourceSpan &span) {
              const std::uint32_t local = state.nextLocal++;
              const HirPatternId patternId =
                  reservePattern(span, bindingType);
              hir_.patterns[patternId.value].payload = HirBindingPattern{
                  name, HirBindingMode::Value, std::nullopt, local};
              if (!state.scopes.empty())
                state.scopes.back().bindings[name] =
                    LocalBinding{local, bindingType};
              HirLetStatement let;
              let.pattern = patternId;
              let.initializer = initializerId;
              let.mutableBinding = value.mutableBinding;
              out.push_back({span, std::move(let)});
            };
            const std::uint32_t tempLocal = state.nextLocal++;
            const HirPatternId tempPatternId =
                reservePattern(stmtSpan, type);
            hir_.patterns[tempPatternId.value].payload = HirBindingPattern{
                "__destructure", HirBindingMode::Value, std::nullopt,
                tempLocal};
            if (!state.scopes.empty())
              state.scopes.back().bindings["__destructure"] =
                  LocalBinding{tempLocal, type};
            HirLetStatement tempLet;
            tempLet.pattern = tempPatternId;
            tempLet.initializer = initId;
            tempLet.mutableBinding = false;
            out.push_back({stmtSpan, std::move(tempLet)});
            const HirExpressionId tempExpr =
                addExpression(stmtSpan, type, HirLocalExpression{tempLocal});

            std::function<void(const frontend::Pattern &, HirExpressionId,
                               HirTypeId, const SourceSpan &)>
                emitPatternBindings;
            emitPatternBindings =
                [&](const frontend::Pattern &pattern,
                    HirExpressionId sourceExpr, HirTypeId sourceType,
                    const SourceSpan &elementSpan) {
                  if (std::holds_alternative<frontend::WildcardPattern>(
                          pattern.node))
                    return;
                  if (const auto *binding =
                          std::get_if<frontend::BindingPattern>(&pattern.node)) {
                    emitSimpleBinding(binding->name.name, sourceType,
                                      sourceExpr, spanOf(pattern.span));
                    return;
                  }
                  if (const auto *tuple =
                          std::get_if<frontend::TuplePattern>(&pattern.node)) {
                    const auto *typeNode = hir_.find(sourceType);
                    const auto *tupleType =
                        typeNode == nullptr
                            ? nullptr
                            : std::get_if<HirTupleType>(&typeNode->payload);
                    for (std::size_t i = 0; i < tuple->elements.size(); ++i) {
                      if (tuple->elements[i] == nullptr ||
                          std::holds_alternative<frontend::WildcardPattern>(
                              tuple->elements[i]->node))
                        continue;
                      const HirTypeId elementType =
                          tupleType != nullptr &&
                                  i < tupleType->elements.size()
                              ? tupleType->elements[i]
                              : unitType();
                      const auto elementSpan =
                          spanOf(tuple->elements[i]->span);
                      const HirFunctionId getter =
                          tupleGetHelper(sourceType, i, elementType,
                                         elementSpan, true);
                      HirCallExpression call;
                      call.target = HirDirectCallTarget{getter};
                      call.arguments = {sourceExpr};
                      const HirExpressionId elementExpr = addExpression(
                          elementSpan, elementType, std::move(call));
                      emitPatternBindings(*tuple->elements[i], elementExpr,
                                          elementType, elementSpan);
                    }
                    return;
                  }
                  if (const auto *path =
                          std::get_if<frontend::PathPattern>(&pattern.node)) {
                    if (path->payloadKind ==
                        PatternPayloadKind::Struct) {
                      const auto declId = declarationOfType(sourceType);
                      const auto *declaration =
                          declId ? hir_.find(*declId) : nullptr;
                      const auto *structure =
                          declaration == nullptr
                              ? nullptr
                              : std::get_if<HirStructDeclaration>(
                                    &declaration->payload);
                      if (structure != nullptr) {
                        for (const auto &fieldPattern : path->fields) {
                          std::size_t fieldIndex = 0;
                          const HirFieldDeclaration *declared = nullptr;
                          for (std::size_t i = 0;
                               i < structure->fields.size(); ++i) {
                            if (structure->fields[i].name ==
                                fieldPattern.name.name) {
                              fieldIndex = i;
                              declared = &structure->fields[i];
                              break;
                            }
                          }
                          if (declared == nullptr)
                            continue;
                          HirFieldExpression fieldExpr{
                              sourceExpr, fieldPattern.name.name,
                              static_cast<std::uint32_t>(fieldIndex)};
                          const auto fieldSpan =
                              spanOf(fieldPattern.span.valid()
                                         ? fieldPattern.span
                                         : pattern.span);
                          const HirExpressionId fieldId =
                              addExpression(fieldSpan, declared->type,
                                            std::move(fieldExpr));
                          if (!hirIsCopy(hir_, declared->type))
                            hir_.expressions[fieldId.value].access =
                                AccessMode::Move;
                          if (fieldPattern.pattern != nullptr) {
                            emitPatternBindings(*fieldPattern.pattern, fieldId,
                                                declared->type, fieldSpan);
                          } else {
                            emitSimpleBinding(fieldPattern.name.name,
                                              declared->type, fieldId,
                                              fieldSpan);
                          }
                        }
                        return;
                      }
                    }
                  }
                  // Unsupported nested pattern: keep existing lowering.
                  const std::uint32_t local = state.nextLocal++;
                  const HirPatternId patternId =
                      reservePattern(elementSpan, sourceType);
                  hir_.patterns[patternId.value].payload = HirBindingPattern{
                      "__pattern", HirBindingMode::Value, std::nullopt,
                      local};
                  HirLetStatement let;
                  let.pattern = patternId;
                  let.initializer = sourceExpr;
                  let.mutableBinding = value.mutableBinding;
                  out.push_back({elementSpan, std::move(let)});
                };
            emitPatternBindings(*value.pattern, tempExpr, type, stmtSpan);
          },
          [&](const frontend::ConstantStatement &value) {
            std::optional<HirTypeId> annotation;
            if (value.type != nullptr)
              annotation = lowerType(*value.type, state.env, stmtSpan);
            const auto initializer =
                value.value != nullptr
                    ? lowerExpression(*value.value, annotation, state)
                    : ExprResult{zeroExpressionFor(stmtSpan,
                                                  annotation.value_or(unitType())),
                                 annotation.value_or(unitType())};
            const HirTypeId type =
                annotation.value_or(initializer.type);
            const std::uint32_t local = state.nextLocal++;
            const HirPatternId patternId = reservePattern(stmtSpan, type);
            hir_.patterns[patternId.value].payload = HirBindingPattern{
                value.name.name, HirBindingMode::Value, std::nullopt, local};
            if (!state.scopes.empty())
              state.scopes.back().bindings[value.name.name] =
                  LocalBinding{local, type};
            HirLetStatement let;
            let.pattern = patternId;
            let.annotation = annotation;
            let.initializer = initializer.id;
            let.mutableBinding = false;
            out.push_back({stmtSpan, std::move(let)});
          },
          [&](const frontend::ReturnStatement &value) {
            std::optional<HirExpressionId> returnValue;
            bool mutableBorrowReturn = false;
            if (value.value != nullptr) {
              bool mutableAccess = false;
              if (const auto *access =
                      std::get_if<frontend::AccessExpr>(&value.value->node)) {
                mutableAccess =
                    access->access == frontend::AccessMode::Mut;
              }
              mutableBorrowReturn =
                  mutableAccess &&
                  state.returnMode == HirReturnMode::MutableBorrow;
              returnValue =
                  lowerExpression(*value.value, state.returnType, state).id;
            }
            HirControlExpression control;
            control.value = returnValue;
            control.mutableBorrowReturn = mutableBorrowReturn;
            const HirExpressionId expressionId =
                addExpression(stmtSpan, neverType(), std::move(control));
            out.push_back(
                {stmtSpan, HirExpressionStatement{expressionId}});
          },
          [&](const frontend::BreakStatement &value) {
            (void)value;
            HirControlExpression control;
            control.control = HirBreakExpression{};
            const HirExpressionId expressionId =
                addExpression(stmtSpan, neverType(), std::move(control));
            out.push_back(
                {stmtSpan, HirExpressionStatement{expressionId}});
          },
          [&](const frontend::ContinueStatement &value) {
            (void)value;
            HirControlExpression control;
            control.control = HirContinueExpression{};
            const HirExpressionId expressionId =
                addExpression(stmtSpan, neverType(), std::move(control));
            out.push_back(
                {stmtSpan, HirExpressionStatement{expressionId}});
          },
          [&](const frontend::ExpectStatement &value) {
            if (value.expression == nullptr)
              return;
            const auto condition =
                lowerExpression(*value.expression, boolType(), state);
            HirCallExpression call;
            call.target = HirBuiltinCallTarget{HirBuiltinFunction::Assert};
            call.arguments = {condition.id};
            const HirExpressionId callId =
                addExpression(stmtSpan, unitType(), std::move(call));
            out.push_back(
                {stmtSpan, HirExpressionStatement{callId}});
          },
          [&](const frontend::WhileStatement &value) {
            if (value.condition == nullptr || value.body == nullptr)
              return;
            const auto condition =
                lowerExpression(*value.condition, boolType(), state);
            const HirBodyId bodyId =
                lowerBlock(*value.body, std::nullopt, state, false);
            HirWhileExpression whileExpr;
            whileExpr.condition = condition.id;
            whileExpr.body = bodyId;
            HirControlExpression control;
            control.control = whileExpr;
            const HirExpressionId expressionId =
                addExpression(stmtSpan, unitType(), std::move(control));
            out.push_back(
                {stmtSpan, HirExpressionStatement{expressionId}});
          },
          [&](const frontend::ForStatement &value) {
            if (value.iterable == nullptr || value.body == nullptr)
              return;
            auto intLiteral = [&](HirTypeId type, std::uint64_t amount)
                -> HirExpressionId {
              const auto *node = hir_.find(type);
              const auto *primitive =
                  node == nullptr
                      ? nullptr
                      : std::get_if<HirPrimitiveType>(&node->payload);
              if (primitive != nullptr &&
                  isSignedIntegerKind(primitive->kind))
                return addLiteralExpression(
                    stmtSpan, type, std::int64_t(amount));
              return addLiteralExpression(
                  stmtSpan, type, std::uint64_t{amount});
            };
            auto readLocal = [&](std::uint32_t local, HirTypeId type) {
              return addExpression(stmtSpan, type,
                                   HirLocalExpression{local});
            };
            auto emitOuterLet = [&](std::uint32_t local, HirTypeId type,
                                    HirExpressionId initializer,
                                    bool mutableBinding,
                                    const char *name) {
              const HirPatternId patternId = reservePattern(stmtSpan, type);
              hir_.patterns[patternId.value].payload = HirBindingPattern{
                  name, HirBindingMode::Value, std::nullopt, local};
              HirLetStatement let;
              let.pattern = patternId;
              let.initializer = initializer;
              let.mutableBinding = mutableBinding;
              out.push_back({stmtSpan, std::move(let)});
            };
            auto emitIndexLoop = [&](std::uint32_t indexLocal,
                                     HirTypeId indexType, HirTypeId elementType,
                                     bool sliceElement,
                                     HirExpressionId initializeExpr,
                                     HirExpressionId endLocalRead,
                                     HirBinaryOperator comparison,
                                     HirExpressionId elementExpr) {
              const std::uint32_t tempLocal = state.nextLocal++;
              const HirPatternId tempPattern =
                  reservePattern(stmtSpan, elementType);
              hir_.patterns[tempPattern.value].payload = HirBindingPattern{
                  "__for_value", HirBindingMode::Value, std::nullopt,
                  tempLocal};
              HirLetStatement tempLet;
              tempLet.pattern = tempPattern;
              tempLet.initializer = elementExpr;
              tempLet.mutableBinding = false;
              const HirExpressionId incRead =
                  readLocal(indexLocal, indexType);
              const HirExpressionId one = intLiteral(indexType, 1);
              const HirExpressionId incremented = addExpression(
                  stmtSpan, indexType,
                  HirBinaryExpression{HirBinaryOperator::AddWrapping, incRead,
                                      one});
              const HirExpressionId assignTarget =
                  readLocal(indexLocal, indexType);
              hir_.expressions[assignTarget.value].access =
                  AccessMode::Write;
              const HirExpressionId assign = addExpression(
                  stmtSpan, unitType(),
                  HirAssignmentExpression{HirAssignmentOperator::Assign,
                                          assignTarget, incremented});
              const HirExpressionId tempRead =
                  readLocal(tempLocal, elementType);
              const HirBodyId nextBody = addBody(
                  stmtSpan, {HirStatement{stmtSpan, std::move(tempLet)},
                             HirStatement{stmtSpan,
                                         HirExpressionStatement{assign}}},
                  tempRead);
              const HirExpressionId nextId = addExpression(
                  stmtSpan, elementType, HirBlockExpression{nextBody});
              const HirExpressionId hasNextId = addExpression(
                  stmtSpan, boolType(),
                  HirBinaryExpression{comparison,
                                      readLocal(indexLocal, indexType),
                                      endLocalRead});
              const HirPatternId iteratorPattern =
                  reservePattern(stmtSpan, indexType);
              hir_.patterns[iteratorPattern.value].payload =
                  HirBindingPattern{"__iter", HirBindingMode::Value,
                                    std::nullopt, indexLocal};
              state.scopes.push_back({});
              const HirPatternId itemPattern =
                  value.pattern != nullptr
                      ? lowerPattern(*value.pattern, elementType, state, true)
                      : reservePattern(stmtSpan, elementType);
              const HirBodyId bodyId =
                  lowerBlock(*value.body, std::nullopt, state, false);
              state.scopes.pop_back();
              HirForExpression forExpr;
              forExpr.itemPattern = itemPattern;
              forExpr.iterator = {iteratorPattern, initializeExpr,
                                  hasNextId, nextId};
              forExpr.body = bodyId;
              HirControlExpression control;
              control.control = forExpr;
              const HirExpressionId expressionId =
                  addExpression(stmtSpan, unitType(), std::move(control));
              out.push_back(
                  {stmtSpan, HirExpressionStatement{expressionId}});
              (void)sliceElement;
            };
            auto makeZero = [&](HirTypeId type) -> HirExpressionId {
              const auto *node = hir_.find(type);
              const auto *primitive =
                  node == nullptr
                      ? nullptr
                      : std::get_if<HirPrimitiveType>(&node->payload);
              if (primitive != nullptr &&
                  isSignedIntegerKind(primitive->kind))
                return addLiteralExpression(stmtSpan, type, std::int64_t{0});
              return addLiteralExpression(stmtSpan, type,
                                          std::uint64_t{0});
            };
            const auto *range =
                std::get_if<frontend::BinaryExpr>(&value.iterable->node);
            if (range != nullptr &&
                (range->op == BinaryOperator::RangeExclusive ||
                 range->op == BinaryOperator::RangeInclusive)) {
              ExprResult start;
              ExprResult end;
              const auto *leftLiteral =
                  std::get_if<LiteralExpr>(&range->left->node);
              if (leftLiteral != nullptr &&
                  leftLiteral->literal.kind == Literal::Kind::Integer) {
                end = lowerExpression(*range->right, std::nullopt, state);
                start = lowerExpression(*range->left, end.type, state);
              } else {
                start = lowerExpression(*range->left, std::nullopt, state);
                end = lowerExpression(*range->right, start.type, state);
              }
              const HirTypeId indexType = start.type;
              const HirTypeId elementType = start.type;
              const std::uint32_t indexLocal = state.nextLocal++;
              emitOuterLet(indexLocal, indexType, makeZero(indexType), true,
                           "__for_index");
              const std::uint32_t endLocal = state.nextLocal++;
              emitOuterLet(endLocal, indexType, end.id, false, "__for_end");
              const HirExpressionId elementExpr =
                  readLocal(indexLocal, elementType);
              emitIndexLoop(
                  indexLocal, indexType, elementType, false, start.id,
                  readLocal(endLocal, indexType),
                  range->op == BinaryOperator::RangeInclusive
                      ? HirBinaryOperator::LessEqual
                      : HirBinaryOperator::Less,
                  elementExpr);
              return;
            }
            const auto iterable =
                lowerExpression(*value.iterable, std::nullopt, state);
            const HirTypeId iteratorType = iterable.type;
            HirTypeId elementType = unitType();
            bool isSliceOrArray = false;
            if (const auto *typeNode = hir_.find(iteratorType)) {
              if (const auto *slice =
                      std::get_if<HirSliceType>(&typeNode->payload)) {
                elementType = slice->element;
                isSliceOrArray = true;
              } else if (const auto *array =
                             std::get_if<HirArrayType>(&typeNode->payload)) {
                elementType = array->element;
                isSliceOrArray = true;
              } else if (const auto *named =
                             std::get_if<HirNamedType>(&typeNode->payload)) {
                if (const auto *info = declInfo(named->declaration);
                    info != nullptr && !info->args.empty())
                  elementType = info->args[0].type;
              }
            }
            if (isSliceOrArray) {
              const HirTypeId indexType = u64Type();
              const std::uint32_t iterableLocal = state.nextLocal++;
              emitOuterLet(iterableLocal, iteratorType, iterable.id, false,
                           "__for_iterable");
              const std::uint32_t indexLocal = state.nextLocal++;
              emitOuterLet(indexLocal, indexType, makeZero(indexType), true,
                           "__for_index");
              const HirFunctionId lenFn =
                  lenHelper(iteratorType, stmtSpan);
              HirCallExpression lenCall;
              lenCall.target = HirDirectCallTarget{lenFn};
              lenCall.arguments = {
                  readLocal(iterableLocal, iteratorType)};
              const HirExpressionId lenId = addExpression(
                  stmtSpan, u64Type(), std::move(lenCall));
              const std::uint32_t endLocal = state.nextLocal++;
              emitOuterLet(endLocal, indexType, lenId, false, "__for_end");
              const HirExpressionId indexRead =
                  readLocal(indexLocal, indexType);
              const HirExpressionId elementExpr = addExpression(
                  stmtSpan, elementType,
                  HirIndexExpression{
                      readLocal(iterableLocal, iteratorType), indexRead});
              if (!hirIsCopy(hir_, elementType))
                hir_.expressions[elementExpr.value].access = AccessMode::Move;
              emitIndexLoop(indexLocal, indexType, elementType, true,
                            makeZero(indexType),
                            readLocal(endLocal, indexType),
                            HirBinaryOperator::Less, elementExpr);
              return;
            }
            // Custom iterator lowering: drive `next(mut self)->Option<T>`
            // once per condition evaluation and keep the produced Option in a
            // mutable local. The body extracts the payload without calling
            // `next` a second time.
            const auto keyAndArgs = receiverKeyAndArgs(iteratorType);
            const ImplTemplate *chosenImpl = nullptr;
            const MethodDeclRef *chosenMethod = nullptr;
            if (keyAndArgs) {
              for (const auto &impl : implTemplates_) {
                if (impl.targetKey != keyAndArgs->first)
                  continue;
                for (const auto &method : impl.methods) {
                  if (method.function == nullptr ||
                      method.function->signature.name.name != "next" ||
                      !methodHasSelf(*method.function))
                    continue;
                  chosenImpl = &impl;
                  chosenMethod = &method;
                  break;
                }
                if (chosenImpl != nullptr)
                  break;
              }
            }
            frontend::CallExpr dummyCall;
            std::optional<MethodPlan> nextPlan;
            if (chosenImpl != nullptr && chosenMethod != nullptr) {
              nextPlan = planMethodCall(*chosenImpl, *chosenMethod,
                                        iteratorType, std::nullopt, dummyCall,
                                        false, std::nullopt, state, stmtSpan);
              if (nextPlan)
                finalizePlanEnv(*nextPlan, stmtSpan);
            }
            HirFunctionId nextFunction{};
            HirTypeId nextReturnType = unitType();
            if (nextPlan) {
              const std::string qualified =
                  implMethodQualifiedName(*nextPlan->impl, "next");
              nextFunction = ensurePlanFunction(*nextPlan, qualified, qualified,
                                                stmtSpan);
              if (const auto callable = callableFromFunction(nextFunction))
                nextReturnType = callable->returnType;
              else
                nextFunction = HirFunctionId{};
            }
            if (!nextFunction.valid()) {
              // Preserve the old helper shape when no Iterator::next method
              // can be found; downstream diagnostics stay localized.
              const std::uint32_t iteratorLocal = state.nextLocal++;
              const HirPatternId iteratorPattern =
                  reservePattern(stmtSpan, iteratorType);
              hir_.patterns[iteratorPattern.value].payload =
                  HirBindingPattern{"__iter", HirBindingMode::Value,
                                    std::nullopt, iteratorLocal};
              const HirFunctionId hasNextFn = forHelper(
                  "has_next", iteratorType, boolType(), stmtSpan);
              HirCallExpression hasNextCall;
              hasNextCall.target = HirDirectCallTarget{hasNextFn};
              hasNextCall.arguments = {
                  readLocal(iteratorLocal, iteratorType)};
              const HirExpressionId hasNextId = addExpression(
                  stmtSpan, boolType(), std::move(hasNextCall));
              const HirFunctionId nextFn =
                  forHelper("next", iteratorType, elementType, stmtSpan);
              HirCallExpression nextCall;
              nextCall.target = HirDirectCallTarget{nextFn};
              nextCall.arguments = {readLocal(iteratorLocal, iteratorType)};
              const HirExpressionId nextId = addExpression(
                  stmtSpan, elementType, std::move(nextCall));
              state.scopes.push_back({});
              const HirPatternId itemPattern =
                  value.pattern != nullptr
                      ? lowerPattern(*value.pattern, elementType, state, true)
                      : reservePattern(stmtSpan, elementType);
              const HirBodyId bodyId =
                  lowerBlock(*value.body, std::nullopt, state, false);
              state.scopes.pop_back();
              HirForExpression forExpr;
              forExpr.itemPattern = itemPattern;
              forExpr.iterator = {iteratorPattern, iterable.id, hasNextId,
                                  nextId};
              forExpr.body = bodyId;
              HirControlExpression control;
              control.control = forExpr;
              const HirExpressionId expressionId =
                  addExpression(stmtSpan, unitType(), std::move(control));
              out.push_back(
                  {stmtSpan, HirExpressionStatement{expressionId}});
              return;
            }
            const auto optionDecl = declarationOfType(nextReturnType);
            const auto *optionInfo =
                optionDecl ? declInfo(*optionDecl) : nullptr;
            if (optionInfo == nullptr ||
                optionInfo->templateName != "Option" ||
                optionInfo->args.empty()) {
              problem("E0301", stmtSpan,
                      "iterator next() must return Option<T>");
              return;
            }
            const HirTypeId itemType = optionInfo->args[0].type;
            const std::uint32_t iteratorLocal = state.nextLocal++;
            emitOuterLet(iteratorLocal, iteratorType, iterable.id, true,
                         "__for_iter");
            const auto noneExpr =
                makeVariantConstructor(nextReturnType, 1, {}, stmtSpan);
            const std::uint32_t optionLocal = state.nextLocal++;
            emitOuterLet(optionLocal, nextReturnType, noneExpr.id, true,
                         "__for_option");
            auto optionRead = [&]() {
              return readLocal(optionLocal, nextReturnType);
            };
            HirCallExpression nextCall;
            nextCall.target = HirDirectCallTarget{nextFunction};
            const HirExpressionId iteratorArg =
                readLocal(iteratorLocal, iteratorType);
            hir_.expressions[iteratorArg.value].access = AccessMode::Write;
            nextCall.arguments = {iteratorArg};
            const HirExpressionId nextCallId = addExpression(
                stmtSpan, nextReturnType, std::move(nextCall));
            const HirExpressionId optionTarget = optionRead();
            hir_.expressions[optionTarget.value].access = AccessMode::Write;
            const HirExpressionId storeNext = addExpression(
                stmtSpan, unitType(),
                HirAssignmentExpression{HirAssignmentOperator::Assign,
                                        optionTarget, nextCallId});
            const HirExpressionId hasNextValue = makeVariantPredicate(
                nextReturnType, 0U, optionRead(), stmtSpan);
            const HirBodyId hasNextBody =
                addBody(stmtSpan,
                        {HirStatement{stmtSpan,
                                      HirExpressionStatement{storeNext}}},
                        hasNextValue);
            const HirExpressionId hasNextId = addExpression(
                stmtSpan, boolType(), HirBlockExpression{hasNextBody});
            const HirExpressionId payloadExpr = makePayloadExtract(
                nextReturnType, 0U, 0U, itemType, optionRead(), stmtSpan);
            state.scopes.push_back({});
            std::vector<HirStatement> bodyStatements;
            if (value.pattern != nullptr)
              extractPatternBindings(*value.pattern, itemType, payloadExpr,
                                     state, stmtSpan, bodyStatements);
            std::optional<HirExpressionId> bodyTail;
            lowerBlockStatements(*value.body, state, bodyStatements,
                                 std::nullopt, false, bodyTail);
            const HirBodyId whileBody =
                addBody(stmtSpan, std::move(bodyStatements), bodyTail);
            state.scopes.pop_back();
            HirWhileExpression whileExpr;
            whileExpr.condition = hasNextId;
            whileExpr.body = whileBody;
            HirControlExpression whileControl;
            whileControl.control = whileExpr;
            const HirExpressionId whileId = addExpression(
                stmtSpan, unitType(), std::move(whileControl));
            out.push_back(
                {stmtSpan, HirExpressionStatement{whileId}});
          }},
      statement.node);
}

std::optional<HirParameter>
ModuleLowerer::lowerParameter(const frontend::Parameter &parameter,
                              HirTypeId selfType, const TemplateEnv &env,
                              FnState &state, const SourceSpan &span) {
  HirTypeId type = unitType();
  if (parameter.isSelf) {
    type = selfType.valid() && selfType != unitType()
               ? selfType
               : (parameter.type != nullptr
                      ? lowerType(*parameter.type, env, span)
                      : unitType());
  } else if (parameter.type != nullptr) {
    type = lowerType(*parameter.type, env, span);
  } else {
    type = unitType();
  }
  const std::uint32_t local = state.nextLocal++;
  const HirPatternId patternId = reservePattern(spanOf(parameter.span), type);
  hir_.patterns[patternId.value].payload = HirBindingPattern{
      parameter.name.name, HirBindingMode::Value, std::nullopt, local};
  if (!state.scopes.empty())
    state.scopes.back().bindings[parameter.name.name] =
        LocalBinding{local, type};
  HirParameter converted;
  converted.span = spanOf(parameter.span);
  converted.local = local;
  converted.pattern = patternId;
  converted.type = type;
  converted.access = hirAccessFromAst(parameter.access);
  converted.isSelf = parameter.isSelf;
  return converted;
}

std::vector<HirParameter> ModuleLowerer::lowerParameters(
    const frontend::FunctionSignature &signature, HirTypeId selfType,
    const TemplateEnv &env, FnState &state, const SourceSpan &span) {
  std::vector<HirParameter> parameters;
  for (const auto &parameter : signature.parameters) {
    if (auto lowered =
            lowerParameter(parameter, selfType, env, state, span))
      parameters.push_back(std::move(*lowered));
  }
  return parameters;
}

std::vector<HirSourcePath> ModuleLowerer::lowerReturnSources(
    const frontend::ReturnType &returnType,
    const frontend::FunctionSignature &signature, const TemplateEnv &env,
    const SourceSpan &span) {
  std::vector<HirSourcePath> result;
  if (!returnType.present())
    return result;
  auto parameterTypeAt = [&](std::size_t index) -> HirTypeId {
    if (index >= signature.parameters.size())
      return unitType();
    const auto &parameter = signature.parameters[index];
    if (parameter.isSelf)
      return env.types.contains("Self") ? env.types.at("Self") : unitType();
    if (parameter.type != nullptr)
      return lowerType(*parameter.type, env, span);
    return unitType();
  };
  for (const auto &source : returnType.from) {
    HirSourcePath path;
    path.span = source.span.valid() ? spanOf(source.span) : span;
    if (source.segments.empty())
      continue;
    HirTypeId currentType = unitType();
    std::size_t start = 0;
    const std::string &first = source.segments[0].name;
    if (first == "self") {
      for (std::size_t i = 0; i < signature.parameters.size(); ++i) {
        if (signature.parameters[i].isSelf) {
          path.self = true;
          path.parameter = static_cast<std::uint32_t>(i);
          currentType = parameterTypeAt(i);
          break;
        }
      }
      start = 1;
    } else {
      bool found = false;
      for (std::size_t i = 0; i < signature.parameters.size(); ++i) {
        if (signature.parameters[i].name.name == first) {
          path.parameter = static_cast<std::uint32_t>(i);
          currentType = parameterTypeAt(i);
          found = true;
          break;
        }
      }
      if (!found) {
        problem("E0506", path.span,
                "from source root is not a parameter: " + first);
        continue;
      }
      start = 1;
    }
    for (std::size_t i = start; i < source.segments.size(); ++i) {
      const std::string &fieldName = source.segments[i].name;
      const auto declId = declarationOfType(currentType);
      const auto *declaration = declId ? hir_.find(*declId) : nullptr;
      const auto *structure =
          declaration == nullptr
              ? nullptr
              : std::get_if<HirStructDeclaration>(&declaration->payload);
      if (structure == nullptr) {
        problem("E0506", path.span,
                "from field path requires a struct type");
        break;
      }
      const HirFieldDeclaration *found = nullptr;
      for (const auto &field : structure->fields)
        if (field.name == fieldName) {
          found = &field;
          break;
        }
      if (found == nullptr) {
        problem("E0506", path.span,
                "from field path does not exist: " + fieldName);
        break;
      }
      path.fields.push_back({fieldName, found->index});
      currentType = found->type;
    }
    result.push_back(std::move(path));
  }
  return result;
}

std::vector<HirAnnotation>
ModuleLowerer::lowerSignatureAnnotations(const frontend::FunctionDecl &decl) {
  (void)decl;
  return {};
}

// __ZENO_SOURCE_LOWERING_IMPL8__

namespace {

std::optional<std::int64_t>
literalIntegerValue(const frontend::Expr &expr) {
  if (const auto *literal = std::get_if<frontend::LiteralExpr>(&expr.node)) {
    if (literal->literal.kind == frontend::Literal::Kind::Integer)
      return static_cast<std::int64_t>(literal->literal.integerValue);
  }
  if (const auto *unary = std::get_if<frontend::UnaryExpr>(&expr.node)) {
    if (unary->op == frontend::UnaryOperator::Negate &&
        unary->operand != nullptr) {
      if (const auto inner = literalIntegerValue(*unary->operand))
        return -*inner;
    }
  }
  return std::nullopt;
}

std::optional<FactTerm>
appendFieldTerm(const FactTerm &base, std::string_view field) {
  if (base.kind == FactTermKind::Variable) {
    FactTerm result = base;
    result.name += ".";
    result.name += field;
    return result;
  }
  return factPureCall("." + std::string(field), {base});
}

} // namespace

std::optional<FactTerm>
ModuleLowerer::parseContractTerm(const frontend::Expr &expr) const {
  return std::visit(
      Overloaded{
          [&](const frontend::InvalidExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::LiteralExpr &value) -> std::optional<FactTerm> {
            if (value.literal.kind == frontend::Literal::Kind::Integer)
              return factConstant(
                  static_cast<std::int64_t>(value.literal.integerValue));
            if (value.literal.kind == frontend::Literal::Kind::Boolean)
              return factConstant(value.literal.boolValue ? 1 : 0);
            if (value.literal.kind == frontend::Literal::Kind::Character)
              return factConstant(
                  static_cast<std::int64_t>(value.literal.charValue));
            return std::nullopt;
          },
          [&](const frontend::StringLiteralExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::NameExpr &value) -> std::optional<FactTerm> {
            return factVariable(value.name.name);
          },
          [&](const frontend::EnumShortExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::HoleExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::TupleExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::ParenExpr &value) -> std::optional<FactTerm> {
            return parseContractTerm(*value.expression);
          },
          [&](const frontend::ArrayExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::CallExpr &value) -> std::optional<FactTerm> {
            if (const auto *name =
                    std::get_if<frontend::NameExpr>(&value.callee->node)) {
              if (name->name.name == "old" && value.arguments.size() == 1) {
                if (const auto inner = parseContractTerm(*value.arguments[0]))
                  return factOld(*inner);
                return std::nullopt;
              }
              std::vector<FactTerm> arguments;
              for (const auto &argument : value.arguments) {
                const auto term = parseContractTerm(*argument);
                if (!term)
                  return std::nullopt;
                arguments.push_back(*term);
              }
              return factPureCall(name->name.name, std::move(arguments));
            }
            if (const auto *field =
                    std::get_if<frontend::FieldExpr>(&value.callee->node)) {
              const std::string &method = field->name.name;
              const auto receiver = parseContractTerm(*field->object);
              if (method == "len" && value.arguments.empty() && receiver)
                return factLen(*receiver);
              std::vector<FactTerm> arguments;
              if (receiver)
                arguments.push_back(*receiver);
              for (const auto &argument : value.arguments) {
                const auto term = parseContractTerm(*argument);
                if (!term)
                  return std::nullopt;
                arguments.push_back(*term);
              }
              return factPureCall(method, std::move(arguments));
            }
            return std::nullopt;
          },
          [&](const frontend::FieldExpr &value) -> std::optional<FactTerm> {
            const auto base = parseContractTerm(*value.object);
            if (!base)
              return std::nullopt;
            return appendFieldTerm(*base, value.name.name);
          },
          [&](const frontend::IndexExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::TryExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::CastExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::UnaryExpr &value) -> std::optional<FactTerm> {
            if (value.op == frontend::UnaryOperator::Negate) {
              if (const auto inner = parseContractTerm(*value.operand)) {
                if (inner->kind == FactTermKind::Constant) {
                  FactTerm copy = *inner;
                  copy.constant = -copy.constant;
                  return copy;
                }
              }
            }
            return std::nullopt;
          },
          [&](const frontend::BinaryExpr &value) -> std::optional<FactTerm> {
            const auto left = parseContractTerm(*value.left);
            const auto right = parseContractTerm(*value.right);
            if (!left || !right)
              return std::nullopt;
            if (value.op == frontend::BinaryOperator::Add) {
              if (left->kind == FactTermKind::Constant)
                return factAddConstant(*right, left->constant);
              if (right->kind == FactTermKind::Constant)
                return factAddConstant(*left, right->constant);
            } else if (value.op == frontend::BinaryOperator::Subtract) {
              if (right->kind == FactTermKind::Constant)
                return factAddConstant(*left, -right->constant);
            }
            return factPureCall("op", {*left, *right});
          },
          [&](const frontend::IsExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::AwaitExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::AccessExpr &value) -> std::optional<FactTerm> {
            return parseContractTerm(*value.place);
          },
          [&](const frontend::GenericArgsExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::ClosureExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::StructLiteralExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::IfExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::MatchExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::LoopExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::TrustBlockExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          },
          [&](const frontend::BlockExpr &) -> std::optional<FactTerm> {
            return std::nullopt;
          }},
      expr.node);
}

std::vector<FactCondition>
ModuleLowerer::parseContractConditions(const frontend::Expr &expr) const {
  std::vector<FactCondition> result;
  if (const auto *binary = std::get_if<frontend::BinaryExpr>(&expr.node)) {
    if (binary->op == frontend::BinaryOperator::LogicalAnd) {
      auto left = parseContractConditions(*binary->left);
      auto right = parseContractConditions(*binary->right);
      result.insert(result.end(), left.begin(), left.end());
      result.insert(result.end(), right.begin(), right.end());
      return result;
    }
    if (binary->op == frontend::BinaryOperator::Implication)
      return result;
    std::optional<FactComparison> comparison;
    switch (binary->op) {
    case frontend::BinaryOperator::Equal: comparison = FactComparison::Equal; break;
    case frontend::BinaryOperator::NotEqual:
      comparison = FactComparison::NotEqual; break;
    case frontend::BinaryOperator::Less: comparison = FactComparison::Less; break;
    case frontend::BinaryOperator::LessEqual:
      comparison = FactComparison::LessEqual; break;
    case frontend::BinaryOperator::Greater: comparison = FactComparison::Greater; break;
    case frontend::BinaryOperator::GreaterEqual:
      comparison = FactComparison::GreaterEqual; break;
    default: break;
    }
    if (comparison) {
      const auto left = parseContractTerm(*binary->left);
      const auto right = parseContractTerm(*binary->right);
      if (left && right)
        result.push_back({*left, *comparison, *right});
    }
    return result;
  }
  if (const auto *paren = std::get_if<frontend::ParenExpr>(&expr.node))
    return parseContractConditions(*paren->expression);
  if (const auto *name = std::get_if<frontend::NameExpr>(&expr.node)) {
    // Boolean parameter: x or !x can be expressed as comparison with 1/0.
    (void)name;
  }
  if (const auto *unary = std::get_if<frontend::UnaryExpr>(&expr.node)) {
    if (unary->op == frontend::UnaryOperator::LogicalNot) {
      auto inner = parseContractConditions(*unary->operand);
      std::vector<FactCondition> negated;
      for (auto &condition : inner) {
        switch (condition.comparison) {
        case FactComparison::Equal: condition.comparison = FactComparison::NotEqual; break;
        case FactComparison::NotEqual: condition.comparison = FactComparison::Equal; break;
        case FactComparison::Less: condition.comparison = FactComparison::GreaterEqual; break;
        case FactComparison::LessEqual: condition.comparison = FactComparison::Greater; break;
        case FactComparison::Greater: condition.comparison = FactComparison::LessEqual; break;
        case FactComparison::GreaterEqual: condition.comparison = FactComparison::Less; break;
        }
        negated.push_back(std::move(condition));
      }
      return negated;
    }
  }
  return result;
}

void ModuleLowerer::parseContractAnnotations(
    const std::vector<frontend::Annotation> &annotations,
    const frontend::FunctionDecl *decl, FunctionExtras &extras) {
  (void)decl;
  for (const auto &annotation : lowerAnnotations(annotations)) {
    switch (annotation.kind) {
    case HirAnnotationKind::Pure: extras.pure = true; break;
    case HirAnnotationKind::NoAlloc: extras.noAlloc = true; break;
    case HirAnnotationKind::NoBlock: extras.noBlock = true; break;
    case HirAnnotationKind::NoPanic: extras.noPanic = true; break;
    case HirAnnotationKind::Total: extras.total = true; break;
    default: break;
    }
  }
  for (const auto &annotation : annotations) {
    const std::string &name = annotation.name.name;
    if (name != "Requires" && name != "Ensures")
      continue;
    for (const auto &argument : annotation.arguments) {
      if (argument == nullptr)
        continue;
      const auto conditions = parseContractConditions(*argument);
      auto &target = name == "Requires" ? extras.preconditions
                                        : extras.ensures;
      target.insert(target.end(), conditions.begin(), conditions.end());
    }
  }
}

void ModuleLowerer::collectImplTemplates() {
  const auto &impls = package_.raw().impls;
  implTemplates_.clear();
  implTemplates_.reserve(impls.size());
  for (std::size_t index = 0; index < impls.size(); ++index) {
    const auto &impl = impls[index];
    const auto *module = package_.module(impl.moduleId);
    if (module == nullptr || impl.itemIndex >= module->ast.items.size())
      continue;
    const auto *item = &module->ast.items[impl.itemIndex];
    const auto *declaration = std::get_if<frontend::ImplDecl>(&item->declaration);
    if (declaration == nullptr)
      continue;
    ImplTemplate templ;
    templ.implIndex = static_cast<std::uint32_t>(index);
    templ.moduleId = impl.moduleId;
    templ.itemIndex = impl.itemIndex;
    templ.declaration = declaration;
    templ.hasDestroy = impl.hasDestroy;
    if (const auto *named = namedTypeNode(declaration->type.get())) {
      if (named->path.size() == 1 &&
          primitiveKindForName(named->path[0].name).has_value()) {
        templ.targetKey = "prim:" + named->path[0].name;
      } else {
        auto resolved = resolvePath(impl.moduleId, named->path);
        std::optional<std::uint32_t> symbolId = resolved.symbolId;
        if (!symbolId && named->path.size() == 1) {
          if (const auto prelude = preludeSymbol(named->path[0].name))
            symbolId = prelude;
        }
        if (symbolId) {
          templ.targetSymbol = symbolId;
          templ.targetKey = "sym:" + std::to_string(*symbolId);
        } else if (named->path.size() == 1) {
          const std::string &name = named->path[0].name;
          if (name == "Text") {
            if (const auto textSymbol = preludeSymbol("Text")) {
              templ.targetSymbol = textSymbol;
              templ.targetKey = "sym:" + std::to_string(*textSymbol);
            } else {
              templ.targetKey = "prim:Text";
            }
          } else {
            templ.targetKey = "prim:" + name;
          }
        }
      }
      for (const auto &argument : named->arguments) {
        if (argument.kind == frontend::GenericArgument::Kind::Type &&
            argument.type != nullptr)
          templ.targetPatternArgs.push_back({"", argument.type.get()});
        else
          templ.targetPatternArgs.push_back({"", nullptr});
      }
    }
    if (declaration->trait != nullptr) {
      if (const auto *traitNamed = namedTypeNode(declaration->trait.get())) {
        if (!traitNamed->path.empty())
          templ.traitName = traitNamed->path.back().name;
        for (const auto &segment : traitNamed->path)
          templ.traitQualified +=
              (templ.traitQualified.empty() ? "" : ".") + segment.name;
        for (const auto &argument : traitNamed->arguments) {
          if (argument.kind == frontend::GenericArgument::Kind::Type &&
              argument.type != nullptr)
            templ.traitArgs.push_back(argument.type.get());
          else
            templ.traitArgs.push_back(nullptr);
        }
      }
    }
    for (const auto &parameter : declaration->generics)
      templ.implGenerics.push_back(parameter.name.name);
    for (std::size_t memberIndex = 0;
         memberIndex < declaration->members.size(); ++memberIndex) {
      const auto &member = declaration->members[memberIndex];
      if (const auto *function =
              std::get_if<frontend::FunctionDecl>(&member.declaration)) {
        MethodDeclRef ref;
        ref.function = function;
        ref.annotations = &member.annotations;
        ref.memberIndex = memberIndex;
        templ.methods.push_back(ref);
      }
    }
    implTemplates_.push_back(std::move(templ));
  }
}

std::optional<HirFunctionId>
ModuleLowerer::errorFromMethod(HirTypeId targetType, HirTypeId errorType) {
  const auto targetKey = receiverKeyAndArgs(targetType);
  if (!targetKey)
    return std::nullopt;
  for (const auto &impl : implTemplates_) {
    if (impl.traitName != "ErrorFrom")
      continue;
    if (impl.targetKey != targetKey->first)
      continue;
    if (!impl.traitArgs.empty() && impl.traitArgs[0] != nullptr) {
      TemplateEnv env;
      if (const auto args = receiverKeyAndArgs(targetType))
        (void)args;
      bindImplGenerics(impl, targetType, env, moduleSpan_);
      const HirTypeId declared =
          lowerType(*impl.traitArgs[0], env, moduleSpan_);
      if (declared != errorType)
        continue;
    }
    for (const auto &method : impl.methods) {
      if (method.function == nullptr)
        continue;
      if (method.function->signature.name.name != "fromError")
        continue;
      const auto found =
          implMethodInfos_.find({impl.implIndex, method.memberIndex});
      if (found != implMethodInfos_.end())
        return found->second.functionId;
    }
  }
  return std::nullopt;
}

void ModuleLowerer::lowerTypeAliasDecl(const frontend::Item &item,
                                       std::uint32_t symbolId) {
  (void)symbolId;
  const auto *declaration =
      std::get_if<frontend::TypeAliasDecl>(&item.declaration);
  if (declaration == nullptr)
    return;
  TemplateEnv env;
  HirTypeId target = unitType();
  if (declaration->type != nullptr)
    target = lowerType(*declaration->type, env, spanOf(item.span));
  if (!declaration->generics.empty())
    return; // Generic aliases are expanded at use sites.
  const std::string name =
      uniqueDeclarationName(declaration->name.name);
  addDeclaration(spanOf(item.span), name,
                 HirTypeAliasDeclaration{{}, target});
}

void ModuleLowerer::lowerInterfaceDecl(const frontend::Item &item,
                                       std::uint32_t symbolId) {
  (void)symbolId;
  const auto *declaration =
      std::get_if<frontend::InterfaceDecl>(&item.declaration);
  if (declaration == nullptr)
    return;
  const std::string interfaceName = declaration->name.name;
  for (const auto &member : declaration->members) {
    const auto *function =
        std::get_if<frontend::FunctionDecl>(&member.declaration);
    if (function == nullptr)
      continue;
    FnState state;
    state.env = {};
    state.scopes.push_back({});
    state.nextLocal = 0;
    const SourceSpan span = spanOf(function->span);
    const HirTypeId selfType = dynInterfaceType(interfaceName, span);
    auto parameters =
        lowerParameters(function->signature, selfType, state.env, state, span);
    HirTypeId returnType = unitType();
    if (function->signature.returnType.present())
      returnType =
          lowerType(*function->signature.returnType.type, state.env, span);
    const HirReturnMode mode =
        returnModeOf(function->signature.returnType, returnType);
    const bool explicitFrom =
        function->signature.returnType.present() &&
        !function->signature.returnType.from.empty();
    auto sources = function->signature.returnType.present()
                       ? lowerReturnSources(function->signature.returnType,
                                            function->signature, state.env, span)
                       : std::vector<HirSourcePath>{};
    const std::string modulePath = modulePathText();
    const std::string canonicalName =
        interfaceName + "." + function->signature.name.name;
    const std::string qualified =
        modulePath.empty() ? canonicalName : modulePath + "." + canonicalName;
    const std::string name = uniqueFunctionName(qualified);
    const HirBodyId bodyId = addBody(span, {});
    const bool hasBody = function->body != nullptr;
    const HirFunctionId functionId = addFunctionShell(
        span, name, std::move(parameters), returnType,
        hasBody ? std::optional<HirBodyId>(bodyId) : std::nullopt,
        HirAbi::Zeno, function->isAsync, !hasBody, function->isConst, true,
        lowerAnnotations(member.annotations), mode, explicitFrom, sources);
    canonicalFunctions_[functionId.value] = canonicalName;
    addDeclaration(span, uniqueDeclarationName(qualified),
                   HirFunctionDeclaration{functionId});
    FunctionExtras extras;
    extras.qualifiedName = qualified;
    extras.astFunction = function;
    extras.returnType = returnType;
    parseContractAnnotations(member.annotations, function, extras);
    functionExtras_[functionId.value] = std::move(extras);
    if (hasBody)
      pendingBodies_.push_back(
          {functionId, bodyId, function->body.get(), function, nullptr, state.env,
           false, selfType});
  }
}

void ModuleLowerer::registerRootDeclarations() {
  for (std::size_t itemIndex = 0; itemIndex < module_.ast.items.size();
       ++itemIndex) {
    const auto &item = module_.ast.items[itemIndex];
    if (std::holds_alternative<frontend::CompositionDecl>(item.declaration)) {
      const auto &composition =
          std::get<frontend::CompositionDecl>(item.declaration);
      compositions_[composition.name.name] = &composition;
      continue;
    }
    const auto symbolId = package_.itemSymbol(module_.id, itemIndex);
    if (std::holds_alternative<frontend::RecordDecl>(item.declaration) ||
        std::holds_alternative<frontend::EnumDecl>(item.declaration)) {
      if (symbolId) {
        const auto typeId =
            instantiateStructOrEnum(*symbolId, {}, spanOf(item.span));
        symbolStructTypes_[*symbolId] = typeId;
      }
      continue;
    }
    if (std::holds_alternative<frontend::TypeAliasDecl>(item.declaration)) {
      lowerTypeAliasDecl(item, symbolId.value_or(0));
    }
  }
}

void ModuleLowerer::registerRootFunctionShells() {
  const std::string modulePath =
      module_.modulePath.empty() ? module_.displayPath : module_.modulePath;
  for (std::size_t itemIndex = 0; itemIndex < module_.ast.items.size();
       ++itemIndex) {
    const auto &item = module_.ast.items[itemIndex];
    const SourceSpan itemSpan = spanOf(item.span);
    const auto symbolId = package_.itemSymbol(module_.id, itemIndex);
    if (const auto *function =
            std::get_if<frontend::FunctionDecl>(&item.declaration)) {
      if (!function->signature.generics.empty())
        continue;
      FnState state;
      state.scopes.push_back({});
      state.nextLocal = 0;
      const SourceSpan span = spanOf(function->span);
      const HirTypeId selfType = unitType();
      auto parameters =
          lowerParameters(function->signature, selfType, state.env, state, span);
      HirTypeId returnType = unitType();
      if (function->signature.returnType.present())
        returnType =
            lowerType(*function->signature.returnType.type, state.env, span);
      const HirReturnMode mode =
          returnModeOf(function->signature.returnType, returnType);
      const bool explicitFrom =
          function->signature.returnType.present() &&
          !function->signature.returnType.from.empty();
      auto sources = function->signature.returnType.present()
                         ? lowerReturnSources(function->signature.returnType,
                                              function->signature, state.env,
                                              span)
                         : std::vector<HirSourcePath>{};
      const HirBodyId bodyId = addBody(span, {});
      const bool hasBody = function->body != nullptr;
      const std::string baseName = function->signature.name.name;
      const ResolvedSymbol *symbol =
          symbolId ? package_.symbol(*symbolId) : nullptr;
      const std::string qualified =
          symbol != nullptr && !symbol->qualifiedName.empty()
              ? symbol->qualifiedName
              : (modulePath.empty() ? baseName
                                    : modulePath + "." + baseName);
      bool isExport = false;
      for (const auto &annotation : item.annotations) {
        if (annotationKindForName(annotation.name.name) ==
            HirAnnotationKind::Export) {
          isExport = true;
          break;
        }
      }
      const bool isEntry =
          (symbolId && package_.raw().entryFunctionSymbol &&
           *symbolId == *package_.raw().entryFunctionSymbol) ||
          (baseName == "main" &&
           !package_.raw().entryFunctionSymbol.has_value());
      const std::string functionName =
          uniqueFunctionName((isEntry || isExport) ? baseName : qualified);
      const HirFunctionId functionId = addFunctionShell(
          span, functionName, std::move(parameters), returnType,
          hasBody ? std::optional<HirBodyId>(bodyId) : std::nullopt,
          HirAbi::Zeno, function->isAsync, !hasBody, function->isConst, false,
          lowerAnnotations(item.annotations), mode, explicitFrom, sources);
      canonicalFunctions_[functionId.value] = qualified;
      addDeclaration(span, uniqueDeclarationName(baseName),
                     HirFunctionDeclaration{functionId});
      if (symbolId)
        symbolFunctions_[*symbolId] = functionId;
      FunctionExtras extras;
      extras.qualifiedName = qualified;
      extras.astFunction = function;
      extras.returnType = returnType;
      for (const auto &param : function->signature.parameters)
        extras.parameterNames.push_back(param.name.name);
      parseContractAnnotations(item.annotations, function, extras);
      functionExtras_[functionId.value] = std::move(extras);
      if (hasBody)
        pendingBodies_.push_back({functionId, bodyId, function->body.get(),
                                  function, nullptr, state.env, false,
                                  selfType});
      continue;
    }
    if (const auto *foreign =
            std::get_if<frontend::ForeignDecl>(&item.declaration)) {
      FnState state;
      state.scopes.push_back({});
      const SourceSpan span = spanOf(foreign->span);
      auto parameters = lowerParameters(foreign->signature, unitType(),
                                        state.env, state, span);
      HirTypeId returnType = unitType();
      if (foreign->signature.returnType.present())
        returnType =
            lowerType(*foreign->signature.returnType.type, state.env, span);
      const HirReturnMode mode =
          returnModeOf(foreign->signature.returnType, returnType);
      const bool explicitFrom =
          foreign->signature.returnType.present() &&
          !foreign->signature.returnType.from.empty();
      auto sources = foreign->signature.returnType.present()
                         ? lowerReturnSources(foreign->signature.returnType,
                                              foreign->signature, state.env,
                                              span)
                         : std::vector<HirSourcePath>{};
      const std::string baseName = foreign->signature.name.name;
      const HirFunctionId functionId = addFunctionShell(
          span, uniqueFunctionName(baseName), std::move(parameters),
          returnType, std::nullopt, HirAbi::C, false, true, false, false,
          lowerAnnotations(item.annotations), mode, explicitFrom, sources,
          foreign->symbol);
      canonicalFunctions_[functionId.value] = modulePath + "." + baseName;
      addDeclaration(span, uniqueDeclarationName(baseName),
                     HirFunctionDeclaration{functionId});
      if (symbolId)
        symbolFunctions_[*symbolId] = functionId;
      FunctionExtras extras;
      extras.qualifiedName = canonicalFunctions_[functionId.value];
      extras.returnType = returnType;
      functionExtras_[functionId.value] = std::move(extras);
      continue;
    }
    if (std::holds_alternative<frontend::InterfaceDecl>(item.declaration)) {
      lowerInterfaceDecl(item, symbolId.value_or(0));
      continue;
    }
    if (const auto *impl =
            std::get_if<frontend::ImplDecl>(&item.declaration)) {
      const ImplTemplate *templ = nullptr;
      for (const auto &candidate : implTemplates_) {
        if (candidate.moduleId == module_.id &&
            candidate.itemIndex == itemIndex) {
          templ = &candidate;
          break;
        }
      }
      if (templ == nullptr)
        continue;
      TemplateEnv env;
      for (const auto &parameter : impl->generics) {
        if (parameter.kind == GenericParameter::Kind::Const) {
          const HirTypeId type =
              parameter.constType
                  ? lowerType(*parameter.constType, env, itemSpan)
                  : u64Type();
          env.consts[parameter.name.name] = {
              type, HirConstValue{std::uint64_t{0}}};
        } else {
          env.types[parameter.name.name] = unitType();
        }
      }
      HirTypeId selfType = unitType();
      if (impl->type != nullptr)
        selfType = lowerType(*impl->type, env, itemSpan);
      env.types["Self"] = selfType;
      for (std::size_t memberIndex = 0; memberIndex < impl->members.size();
           ++memberIndex) {
        const auto &member = impl->members[memberIndex];
        if (const auto *function =
                std::get_if<frontend::FunctionDecl>(&member.declaration)) {
          if (!impl->generics.empty() ||
              !function->signature.generics.empty())
            continue;
          FnState state;
          state.scopes.push_back({});
          state.env = env;
          const SourceSpan span = spanOf(function->span);
          auto parameters = lowerParameters(function->signature, selfType, env,
                                            state, span);
          HirTypeId returnType = unitType();
          if (function->signature.returnType.present())
            returnType =
                lowerType(*function->signature.returnType.type, env, span);
          const HirReturnMode mode =
              returnModeOf(function->signature.returnType, returnType);
          const bool explicitFrom =
              function->signature.returnType.present() &&
              !function->signature.returnType.from.empty();
          auto sources = function->signature.returnType.present()
                             ? lowerReturnSources(function->signature.returnType,
                                                  function->signature, env, span)
                             : std::vector<HirSourcePath>{};
          const std::string qualified = implMethodQualifiedName(
              *templ, function->signature.name.name);
          const HirBodyId bodyId = addBody(span, {});
          const bool hasBody = function->body != nullptr;
          const HirFunctionId functionId = addFunctionShell(
              span, uniqueFunctionName(qualified), std::move(parameters),
              returnType, hasBody ? std::optional<HirBodyId>(bodyId)
                                  : std::nullopt,
              HirAbi::Zeno, function->isAsync, !hasBody, function->isConst,
              false, lowerAnnotations(member.annotations), mode, explicitFrom,
              sources);
          canonicalFunctions_[functionId.value] = qualified;
          addDeclaration(span, uniqueDeclarationName(qualified),
                         HirFunctionDeclaration{functionId});
          FunctionExtras extras;
          extras.qualifiedName = qualified;
          extras.astFunction = function;
          extras.returnType = returnType;
          for (const auto &param : function->signature.parameters)
            extras.parameterNames.push_back(param.name.name);
          parseContractAnnotations(member.annotations, function, extras);
          functionExtras_[functionId.value] = std::move(extras);
          ImplMethodInfo methodInfo;
          methodInfo.implIndex = templ->implIndex;
          methodInfo.memberIndex = memberIndex;
          methodInfo.function = function;
          methodInfo.functionId = functionId;
          methodInfo.targetKey = templ->targetKey;
          methodInfo.traitName = templ->traitName;
          methodInfo.implGenerics = templ->implGenerics;
          methodInfo.targetPatternArgs = templ->targetPatternArgs;
          methodInfo.targetSymbol = templ->targetSymbol;
          implMethodInfos_[{templ->implIndex, memberIndex}] = methodInfo;
          if (hasBody)
            pendingBodies_.push_back({functionId, bodyId, function->body.get(),
                                      function, nullptr, env, false,
                                      selfType});
        } else if (const auto *destroy =
                       std::get_if<frontend::DestroyDecl>(&member.declaration)) {
          if (destroy->body == nullptr)
            continue;
          const SourceSpan span = spanOf(destroy->span);
          HirParameter selfParam;
          selfParam.span = span;
          selfParam.local = 0;
          selfParam.type = selfType;
          selfParam.access = AccessMode::Write;
          selfParam.isSelf = true;
          const HirPatternId selfPattern = reservePattern(span, selfType);
          hir_.patterns[selfPattern.value].payload = HirBindingPattern{
              "self", HirBindingMode::Value, std::nullopt, 0};
          selfParam.pattern = selfPattern;
          std::vector<HirParameter> parameters{selfParam};
          std::vector<HirAnnotation> annotations;
          {
            HirAnnotation noPanic;
            noPanic.kind = HirAnnotationKind::NoPanic;
            noPanic.name = "NoPanic";
            noPanic.span = span;
            annotations.push_back(noPanic);
            HirAnnotation noAlloc;
            noAlloc.kind = HirAnnotationKind::NoAlloc;
            noAlloc.name = "NoAlloc";
            noAlloc.span = span;
            annotations.push_back(noAlloc);
          }
          const std::string qualified =
              implMethodQualifiedName(*templ, "destroy");
          const HirBodyId bodyId = addBody(span, {});
          const HirFunctionId functionId = addFunctionShell(
              span, uniqueFunctionName(qualified), std::move(parameters),
              unitType(), bodyId, HirAbi::Zeno, false, false, false, false,
              std::move(annotations), HirReturnMode::Owned, false, {});
          canonicalFunctions_[functionId.value] = qualified;
          addDeclaration(span, uniqueDeclarationName(qualified),
                         HirFunctionDeclaration{functionId});
          FunctionExtras extras;
          extras.qualifiedName = qualified;
          extras.returnType = unitType();
          extras.isDestroy = true;
          extras.noPanic = true;
          extras.noAlloc = true;
          functionExtras_[functionId.value] = std::move(extras);
          pendingBodies_.push_back({functionId, bodyId, destroy->body.get(),
                                    nullptr, nullptr, env, true, selfType});
        }
      }
      continue;
    }
    if (const auto *example =
            std::get_if<frontend::ExampleDecl>(&item.declaration)) {
      const SourceSpan span = spanOf(example->span);
      const std::string exampleBase =
          "__zeno_example_" + example->name.name;
      const std::string llvmName =
          modulePath.empty() ? exampleBase : modulePath + "." + exampleBase;
      const std::string functionName = uniqueFunctionName(llvmName);
      const HirBodyId bodyId = addBody(span, {});
      const HirFunctionId functionId = addFunctionShell(
          span, functionName, {}, unitType(), bodyId,
          HirAbi::Zeno, false, false, false, false, {}, HirReturnMode::Owned,
          false, {});
      canonicalFunctions_[functionId.value] = functionName;
      FunctionExtras extras;
      extras.qualifiedName = functionName;
      extras.returnType = unitType();
      functionExtras_[functionId.value] = std::move(extras);
      examples_.push_back({example->name.name,
                           module_.modulePath.empty() ? module_.displayPath
                                                      : module_.modulePath,
                           functionName, functionId, toTextSpan(span)});
      pendingBodies_.push_back({functionId, bodyId, example->body.get(),
                                nullptr, example, {}, false, unitType()});
    }
  }
}

void ModuleLowerer::lowerRootConstInitializers() {
  for (std::size_t itemIndex = 0; itemIndex < module_.ast.items.size();
       ++itemIndex) {
    const auto &item = module_.ast.items[itemIndex];
    const frontend::TypeNode *typeNode = nullptr;
    const frontend::Expr *valueExpr = nullptr;
    std::string name;
    if (const auto *constant =
            std::get_if<frontend::ConstantDecl>(&item.declaration)) {
      typeNode = constant->type.get();
      valueExpr = constant->value.get();
      name = constant->name.name;
    } else if (const auto *staticDecl =
                   std::get_if<frontend::StaticDecl>(&item.declaration)) {
      typeNode = staticDecl->type.get();
      valueExpr = staticDecl->value.get();
      name = staticDecl->name.name;
    } else {
      continue;
    }
    const SourceSpan span = spanOf(item.span);
    FnState state;
    state.nextLocal = nextConstLocal_;
    state.scopes.push_back({});
    std::optional<HirTypeId> declaredType;
    if (typeNode != nullptr)
      declaredType = lowerType(*typeNode, state.env, span);
    ExprResult value;
    if (valueExpr != nullptr) {
      value = lowerExpression(*valueExpr, declaredType, state);
    } else {
      value = {zeroExpressionFor(span, declaredType.value_or(unitType())),
               declaredType.value_or(unitType())};
    }
    nextConstLocal_ = std::max(nextConstLocal_, state.nextLocal);
    constInitializers_.push_back(value.id);
    const HirTypeId type = declaredType.value_or(value.type);
    const auto symbolId = package_.itemSymbol(module_.id, itemIndex);
    const HirDeclarationId declarationId = addDeclaration(
        span, uniqueDeclarationName(name),
        HirConstDeclaration{type, value.id});
    if (symbolId) {
      symbolConstDecls_[*symbolId] = declarationId;
      symbolConstTypes_[*symbolId] = type;
    }
  }
}

void ModuleLowerer::lowerFunctionBody(const PendingBody &pending) {
  const HirFunction *functionPtr = hir_.find(pending.functionId);
  if (functionPtr == nullptr)
    return;
  struct BodyScopeGuard {
    ModuleLowerer *self;
    std::optional<std::uint32_t> saved;
    ~BodyScopeGuard() { self->scopeModuleOverride_ = saved; }
  } bodyScopeGuard{this, scopeModuleOverride_};
  if (pending.scopeModule)
    scopeModuleOverride_ = pending.scopeModule;
  // Copy signature data because body lowering can append functions/patterns.
  const HirTypeId returnType = functionPtr->returnType;
  const HirReturnMode returnMode = functionPtr->returnMode;
  const bool hasExplicitFrom = functionPtr->hasExplicitFrom;
  const bool isAsync = functionPtr->isAsync;
  std::vector<HirParameter> parameters = functionPtr->parameters;
  FnState state;
  state.function = pending.functionId;
  state.returnType = returnType;
  state.returnMode = returnMode;
  state.hasExplicitFrom = hasExplicitFrom;
  state.isAsync = isAsync;
  state.env = pending.env;
  state.nextLocal = 0;
  state.scopes.push_back({});
  for (const auto &parameter : parameters) {
    std::string name = "arg";
    if (const auto *pattern = hir_.find(parameter.pattern)) {
      if (const auto *binding =
              std::get_if<HirBindingPattern>(&pattern->payload))
        name = binding->name;
    }
    state.scopes.back().bindings[name] =
        LocalBinding{parameter.local, parameter.type};
    state.nextLocal = std::max(state.nextLocal, parameter.local + 1);
  }
  const frontend::Block *block = pending.block;
  if (block == nullptr && pending.example != nullptr)
    block = pending.example->body.get();
  std::vector<HirStatement> statements;
  std::optional<HirExpressionId> tail;
  FnState *savedFn = currentFn_;
  const frontend::FunctionDecl *savedDecl = currentDecl_;
  currentFn_ = &state;
  currentDecl_ = pending.decl;
  if (block != nullptr) {
    state.scopes.push_back({});
    lowerBlockStatements(*block, state, statements, std::nullopt, false,
                         tail);
    state.scopes.pop_back();
  }
  currentFn_ = savedFn;
  currentDecl_ = savedDecl;
  if (returnType != unitType() && !tail) {
    for (auto it = statements.rbegin(); it != statements.rend(); ++it) {
      if (const auto *expressionStatement =
              std::get_if<HirExpressionStatement>(&it->payload)) {
        const auto *expression = hir_.find(expressionStatement->expression);
        if (expression != nullptr) {
          if (expression->type == neverType()) {
            tail = expressionStatement->expression;
            break;
          }
          if (const auto *control =
                  std::get_if<HirControlExpression>(&expression->payload)) {
            if (std::holds_alternative<std::monostate>(control->control)) {
              tail = expressionStatement->expression;
              break;
            }
          }
        }
      }
    }
  }
  SourceSpan span = moduleSpan_;
  if (pending.decl != nullptr)
    span = spanOf(pending.decl->span);
  else if (pending.example != nullptr)
    span = spanOf(pending.example->span);
  hir_.bodies[pending.bodyId.value] = {pending.bodyId, span,
                                       std::move(statements), tail};
}

void ModuleLowerer::lowerPendingBodies() {
  for (std::size_t index = 0; index < pendingBodies_.size(); ++index) {
    const PendingBody entry = pendingBodies_[index];
    if (!functionExtras_.contains(entry.functionId.value)) {
      FunctionExtras extras;
      const auto *function = hir_.find(entry.functionId);
      extras.returnType =
          function != nullptr ? function->returnType : unitType();
      functionExtras_[entry.functionId.value] = extras;
    }
    lowerFunctionBody(entry);
  }
}

void ModuleLowerer::validateConstContexts() {
  std::unordered_set<std::uint32_t> visitedExpressions;
  std::unordered_set<std::uint32_t> visitedBodies;
  std::function<void(HirExpressionId)> visitExpression;
  std::function<void(HirBodyId)> visitBody;
  visitExpression = [&](HirExpressionId id) {
    const auto *expression = hir_.find(id);
    if (expression == nullptr ||
        !visitedExpressions.insert(id.value).second)
      return;
    auto visit = [&](HirExpressionId child) { visitExpression(child); };
    std::visit(
        Overloaded{
            [&](const HirLiteralExpression &) {},
            [&](const HirLocalExpression &) {},
            [&](const HirDeclarationExpression &) {},
            [&](const HirUnaryExpression &value) { visit(value.operand); },
            [&](const HirBinaryExpression &value) {
              visit(value.left);
              visit(value.right);
            },
            [&](const HirAssignmentExpression &value) {
              visit(value.target);
              visit(value.value);
            },
            [&](const HirCallExpression &value) {
              std::visit(
                  Overloaded{
                      [&](const HirDirectCallTarget &target) {
                        const auto *callee = hir_.find(target.function);
                        if (callee != nullptr && !callee->isConst &&
                            callee->name.rfind("__zeno_", 0) != 0) {
                          problem("E0802", expression->span,
                                  "const context cannot call non-const "
                                  "function");
                        }
                      },
                      [&](const HirIndirectCallTarget &target) {
                        visit(target.callee);
                      },
                      [&](const HirConstructorCallTarget &) {},
                      [&](const HirBuiltinCallTarget &) {}},
                  value.target);
              for (const auto argument : value.arguments)
                visit(argument);
            },
            [&](const HirFieldExpression &value) { visit(value.base); },
            [&](const HirIndexExpression &value) {
              visit(value.base);
              visit(value.index);
            },
            [&](const HirTupleExpression &value) {
              for (const auto element : value.elements)
                visit(element);
            },
            [&](const HirBorrowExpression &value) { visit(value.value); },
            [&](const HirCastExpression &value) { visit(value.value); },
            [&](const HirBlockExpression &value) { visitBody(value.body); },
            [&](const HirIfExpression &value) {
              visit(value.condition);
              visitBody(value.thenBody);
              if (value.elseBody)
                visitBody(*value.elseBody);
            },
            [&](const HirMatchExpression &value) {
              visit(value.scrutinee);
              for (const auto &arm : value.arms) {
                if (arm.guard)
                  visit(*arm.guard);
                visitBody(arm.body);
              }
            },
            [&](const HirWhileExpression &value) {
              visit(value.condition);
              visitBody(value.body);
            },
            [&](const HirForExpression &value) {
              visit(value.iterator.initialize);
              visit(value.iterator.hasNext);
              visit(value.iterator.next);
              visitBody(value.body);
            },
            [&](const HirBreakExpression &) {},
            [&](const HirContinueExpression &) {},
            [&](const HirAwaitExpression &value) { visit(value.value); },
            [&](const HirControlExpression &value) {
              if (value.value)
                visit(*value.value);
              std::visit(
                  Overloaded{
                      [&](const std::monostate &) {},
                      [&](const HirWhileExpression &control) {
                        visit(control.condition);
                        visitBody(control.body);
                      },
                      [&](const HirForExpression &control) {
                        visit(control.iterator.initialize);
                        visit(control.iterator.hasNext);
                        visit(control.iterator.next);
                        visitBody(control.body);
                      },
                      [&](const HirTryExpression &control) {
                        visit(control.source);
                        visit(control.isSuccess);
                        visit(control.success.value);
                        visitBody(control.success.body);
                        std::visit(
                            Overloaded{
                                [&](const HirTryBranch &branch) {
                                  visit(branch.value);
                                  visitBody(branch.body);
                                },
                                [&](const HirTryPropagation &propagation) {
                                  visit(propagation.value);
                                }},
                            control.error);
                      },
                      [&](const auto &) {}},
                  value.control);
            },
            [&](const auto &) {}},
        expression->payload);
  };
  visitBody = [&](HirBodyId id) {
    const auto *body = hir_.find(id);
    if (body == nullptr || !visitedBodies.insert(id.value).second)
      return;
    for (const auto &statement : body->statements) {
      std::visit(
          Overloaded{
              [&](const HirLetStatement &value) {
                visitExpression(value.initializer);
              },
              [&](const HirExpressionStatement &value) {
                visitExpression(value.expression);
              }},
          statement.payload);
    }
    if (body->tail)
      visitExpression(*body->tail);
  };
  for (const auto &function : hir_.functions) {
    if (!function.isConst || !function.body)
      continue;
    visitBody(*function.body);
  }
  for (const auto initializer : constInitializers_)
    visitExpression(initializer);
}

ModuleLowerer::Output ModuleLowerer::run() {
  // Always materialize the 32-bit aggregate quantities used by synthetic
  // discriminant and comparison helpers, even when user code never mentions
  // them.
  primitiveType(HirPrimitiveKind::U32);
  primitiveType(HirPrimitiveKind::I32);
  collectImplTemplates();
  registerRootDeclarations();
  registerRootFunctionShells();
  lowerRootConstInitializers();
  lowerPendingBodies();
  validateConstContexts();

  hir_.span = moduleSpan_;
  SymbolPath path;
  std::string modulePathText =
      module_.modulePath.empty() ? module_.displayPath : module_.modulePath;
  if (modulePathText.empty())
    modulePathText = "module";
  std::size_t start = 0;
  for (std::size_t index = 0; index <= modulePathText.size(); ++index) {
    if (index == modulePathText.size() || modulePathText[index] == '.') {
      if (index > start)
        path.segments.push_back(
            modulePathText.substr(start, index - start));
      start = index + 1;
    }
  }
  if (path.segments.empty())
    path.segments.push_back("module");
  hir_.path = path;
  mir_.span = moduleSpan_;
  mir_.path = path;

  // Build MIR for every HIR function that owns a body.
  for (std::size_t index = 0; index < hir_.functions.size(); ++index) {
    const HirFunction &function = hir_.functions[index];
    if (!function.body)
      continue;
    MirBuildContext context = mirContext_;
    if (const auto found = functionExtras_.find(function.id.value);
        found != functionExtras_.end() && found->second.isDestroy)
      context.destroyFunctions.insert(function.id.value);
    const MirBuildResult result =
        buildMirFunction(hir_, function, context);
    for (const auto &diagnostic : result.diagnostics)
      problems_.push_back({diagnostic.code, diagnostic.span,
                           diagnostic.message});
    if (result.function)
      mir_.functions.push_back(*result.function);
  }

  Output output;
  output.semantic.hir = hir_;
  output.semantic.mir = mir_;
  output.mirContext = mirContext_;
  output.examples = examples_;
  output.functionExtras = functionExtras_;
  output.canonicalFunctions = canonicalFunctions_;
  output.canonicalTypes = canonicalTypes_;
  output.apiItems = apiItems_;
  output.factInputs = buildFactInputs();
  // Interface implementation edges for effect checking.
  for (const auto &[key, info] : implMethodInfos_) {
    (void)key;
    if (info.traitName.empty() || info.function == nullptr)
      continue;
    const std::string interfaceMethodName =
        info.traitName + "." + info.function->signature.name.name;
    for (const auto &candidate : hir_.functions) {
      if (!candidate.isInterfaceMethod)
        continue;
      const auto canonical = canonicalFunctions_.find(candidate.id.value);
      const std::string candidateName =
          canonical == canonicalFunctions_.end() ? candidate.name
                                                 : canonical->second;
      if (candidateName != interfaceMethodName)
        continue;
      const auto *implementation = hir_.find(info.functionId);
      if (implementation == nullptr)
        continue;
      EffectImplementationEdge edge;
      edge.implementation = implementation->name;
      edge.interfaceMethod = candidate.name;
      edge.location = {implementation->span.file,
                       implementation->span.begin.offset};
      output.effectImplEdges.push_back(std::move(edge));
      break;
    }
  }
  return output;
}

// __ZENO_SOURCE_LOWERING_IMPL9__

namespace {

FactTerm substituteResultTerm(const FactTerm &term, const FactTerm &result) {
  if (term.kind == FactTermKind::Variable && term.name == "result")
    return result;
  FactTerm copy = term;
  copy.operands.clear();
  for (const auto &operand : term.operands)
    copy.operands.push_back(substituteResultTerm(operand, result));
  return copy;
}

FactCondition substituteResultCondition(const FactCondition &condition,
                                        const FactTerm &result) {
  FactCondition copy = condition;
  copy.lhs = substituteResultTerm(condition.lhs, result);
  copy.rhs = substituteResultTerm(condition.rhs, result);
  return copy;
}

bool conditionMentionsResult(const FactTerm &term) {
  if (term.kind == FactTermKind::Variable && term.name == "result")
    return true;
  for (const auto &operand : term.operands)
    if (conditionMentionsResult(operand))
      return true;
  return false;
}

void negateConditions(std::vector<FactCondition> &conditions) {
  for (auto &condition : conditions) {
    switch (condition.comparison) {
    case FactComparison::Equal:
      condition.comparison = FactComparison::NotEqual;
      break;
    case FactComparison::NotEqual:
      condition.comparison = FactComparison::Equal;
      break;
    case FactComparison::Less:
      condition.comparison = FactComparison::GreaterEqual;
      break;
    case FactComparison::LessEqual:
      condition.comparison = FactComparison::Greater;
      break;
    case FactComparison::Greater:
      condition.comparison = FactComparison::LessEqual;
      break;
    case FactComparison::GreaterEqual:
      condition.comparison = FactComparison::Less;
      break;
    }
  }
}

Diagnostic makeFrontendDiagnostic(std::string code, std::string message,
                                  const semantic::SourceSpan &span,
                                  std::string stage, std::string category) {
  Diagnostic diagnostic;
  diagnostic.code = std::move(code);
  diagnostic.message = std::move(message);
  diagnostic.stage = std::move(stage);
  diagnostic.category = std::move(category);
  diagnostic.severity = "error";
  diagnostic.primarySpan = toTextSpan(span);
  return diagnostic;
}

} // namespace

std::vector<FactFunctionInput> ModuleLowerer::buildFactInputs() {
  struct PathState {
    std::vector<FactCondition> conditions;
    std::vector<FactCondition> postFacts;
    std::optional<FactTerm> returnTerm;
  };
  std::vector<FactFunctionInput> inputs;
  for (const auto &[functionId, extras] : functionExtras_) {
    const auto *function = hir_.find(HirFunctionId{functionId});
    if (function == nullptr || !function->body)
      continue;
    const bool interesting =
        !extras.preconditions.empty() || !extras.ensures.empty() ||
        !extras.overflows.empty() || extras.noPanic;
    if (!interesting)
      continue;
    const auto *astFunction = extras.astFunction;
    if (astFunction == nullptr || astFunction->body == nullptr)
      continue;
    std::vector<PathState> paths;

    std::function<void(const frontend::Block &, const std::vector<FactCondition> &,
                       const std::vector<FactCondition> &, bool,
                       bool &)>
        walkBlock;
    std::function<bool(const frontend::Statement &,
                       std::vector<FactCondition> &,
                       std::vector<FactCondition> &)>
        walkStatement;
    walkStatement = [&](const frontend::Statement &statement,
                        std::vector<FactCondition> &conditions,
                        std::vector<FactCondition> &postFacts) -> bool {
      if (const auto *ret =
              std::get_if<frontend::ReturnStatement>(&statement.node)) {
        PathState path;
        path.conditions = conditions;
        path.postFacts = postFacts;
        if (ret->value != nullptr)
          path.returnTerm = parseContractTerm(*ret->value);
        paths.push_back(std::move(path));
        return false;
      }
      if (const auto *assignment =
              std::get_if<frontend::AssignmentStatement>(&statement.node)) {
        if (assignment->target != nullptr && assignment->value != nullptr) {
          const auto targetTerm = parseContractTerm(*assignment->target);
          const auto valueTerm = parseContractTerm(*assignment->value);
          if (targetTerm && valueTerm) {
            if (assignment->op == frontend::AssignOperator::Assign) {
              postFacts.push_back(
                  {*targetTerm, FactComparison::Equal, *valueTerm});
            } else if (assignment->op ==
                           frontend::AssignOperator::Add ||
                       assignment->op ==
                           frontend::AssignOperator::AddWrapping) {
              const auto oldTerm = factOld(*targetTerm);
              const FactTerm rhs =
                  valueTerm->kind == FactTermKind::Constant
                      ? factAddConstant(oldTerm, valueTerm->constant)
                      : *valueTerm;
              postFacts.push_back(
                  {*targetTerm, FactComparison::Equal, rhs});
            } else if (assignment->op ==
                           frontend::AssignOperator::Subtract ||
                       assignment->op ==
                           frontend::AssignOperator::SubtractWrapping) {
              const auto oldTerm = factOld(*targetTerm);
              const FactTerm rhs =
                  valueTerm->kind == FactTermKind::Constant
                      ? factAddConstant(oldTerm, -valueTerm->constant)
                      : *valueTerm;
              postFacts.push_back(
                  {*targetTerm, FactComparison::Equal, rhs});
            }
          }
        }
        return true;
      }
      if (const auto *expressionStatement =
              std::get_if<frontend::ExpressionStatement>(&statement.node)) {
        if (expressionStatement->expression == nullptr)
          return true;
        if (const auto *ifExpr =
                std::get_if<frontend::IfExpr>(
                    &expressionStatement->expression->node)) {
          std::vector<FactCondition> branchConditions;
          if (ifExpr->condition != nullptr)
            branchConditions = parseContractConditions(*ifExpr->condition);
          std::vector<FactCondition> thenConditions = conditions;
          thenConditions.insert(thenConditions.end(), branchConditions.begin(),
                                branchConditions.end());
          bool thenFellThrough = true;
          if (ifExpr->thenBlock != nullptr) {
            thenFellThrough = false;
            walkBlock(*ifExpr->thenBlock, thenConditions, postFacts, false,
                      thenFellThrough);
          }
          std::vector<FactCondition> elseConditions = conditions;
          if (branchConditions.size() == 1) {
            std::vector<FactCondition> negated = branchConditions;
            negateConditions(negated);
            elseConditions.insert(elseConditions.end(), negated.begin(),
                                  negated.end());
          }
          if (ifExpr->elseBlock != nullptr) {
            bool elseFellThrough = false;
            walkBlock(*ifExpr->elseBlock, elseConditions, postFacts, false,
                      elseFellThrough);
          }
          if (!thenFellThrough && ifExpr->elseBlock == nullptr &&
              ifExpr->elseIf == nullptr) {
            conditions = elseConditions;
          }
        }
      }
      return true;
    };
    walkBlock = [&](const frontend::Block &block,
                    const std::vector<FactCondition> &conditions,
                    const std::vector<FactCondition> &postFacts,
                    bool recordFallthrough, bool &fellThrough) {
      std::vector<FactCondition> current = conditions;
      std::vector<FactCondition> currentPost = postFacts;
      bool continues = true;
      for (const auto &statement : block.statements) {
        if (statement == nullptr)
          continue;
        if (!walkStatement(*statement, current, currentPost)) {
          continues = false;
          break;
        }
      }
      fellThrough = continues;
      if (recordFallthrough && continues) {
        PathState path;
        path.conditions = current;
        path.postFacts = currentPost;
        paths.push_back(std::move(path));
      }
    };
    bool rootFellThrough = false;
    walkBlock(*astFunction->body, {}, {}, true, rootFellThrough);

    for (const auto &path : paths) {
      FactFunctionInput input;
      input.name = function->name;
      input.span = function->span;
      input.noPanic = extras.noPanic;
      input.preconditions = extras.preconditions;
      input.preconditions.insert(input.preconditions.end(),
                                 path.conditions.begin(), path.conditions.end());
      input.preconditions.insert(input.preconditions.end(),
                                 path.postFacts.begin(), path.postFacts.end());
      for (const auto &ensure : extras.ensures) {
        if (path.returnTerm &&
            (conditionMentionsResult(ensure.lhs) ||
             conditionMentionsResult(ensure.rhs)))
          input.ensures.push_back(
              substituteResultCondition(ensure, *path.returnTerm));
        else
          input.ensures.push_back(ensure);
      }
      input.overflows = extras.overflows;
      inputs.push_back(std::move(input));
    }
  }
  return inputs;
}

// __ZENO_SOURCE_LOWERING_GATES__

namespace {

struct EffectSites {
  std::map<std::string, std::map<EffectKind, semantic::SourceSpan>> direct;
  std::map<std::pair<std::string, std::string>, semantic::SourceSpan> calls;
  std::map<std::string, semantic::SourceSpan> declarations;
};

EffectFacts intrinsicExternalEffects(const std::string &canonical) {
  EffectFacts facts;
  if (canonical.find("String.from") != std::string::npos ||
      canonical.find("String.withCapacity") != std::string::npos ||
      canonical.find("String.fromFormat") != std::string::npos ||
      canonical.find("String.fromUtf8") != std::string::npos ||
      canonical.find("String.fromIn") != std::string::npos)
    facts.add(EffectKind::MayAllocate);
  if (canonical.find("println") != std::string::npos ||
      canonical.find("eprintln") != std::string::npos ||
      canonical.find("print") != std::string::npos ||
      canonical.find("eprint") != std::string::npos ||
      canonical.rfind("std.io", 0) == 0)
    facts.add(EffectKind::MayIo);
  return facts;
}

class EffectGraphBuilder {
public:
  EffectGraphBuilder(const SemanticIrModule &semantic,
                     const ModuleLowerer::Output &output)
      : hir_(semantic.hir), output_(output) {
    for (const auto &function : hir_.functions) {
      if (function.id.valid())
        names_[function.id.value] = function.name;
    }
  }

  void build(EffectCheckInput &input, EffectSites &sites) {
    sites_ = &sites;
    input_ = &input;
    std::map<std::string, std::size_t> indexes;
    for (const auto &function : hir_.functions) {
      if (!function.id.valid())
        continue;
      EffectFunction entry;
      entry.name = function.name;
      if (function.isInterfaceMethod)
        entry.kind = EffectFunctionKind::InterfaceMethod;
      else if (function.isExtern)
        entry.kind = EffectFunctionKind::External;
      else
        entry.kind = EffectFunctionKind::Definition;
      entry.location = {function.span.file, function.span.begin.offset};
      for (const auto &annotation : function.annotations) {
        switch (annotation.kind) {
        case HirAnnotationKind::Pure: entry.requirements.pure = true; break;
        case HirAnnotationKind::NoAlloc:
          entry.requirements.noAlloc = true;
          break;
        case HirAnnotationKind::NoBlock:
          entry.requirements.noBlock = true;
          break;
        case HirAnnotationKind::NoPanic:
          entry.requirements.noPanic = true;
          break;
        case HirAnnotationKind::Total: entry.requirements.total = true; break;
        case HirAnnotationKind::May: {
          EffectFacts bound;
          for (const auto &argument : annotation.arguments) {
            if (const auto effect = parseEffectKind(argument))
              bound.add(*effect);
          }
          entry.mayBound = bound;
          break;
        }
        default: break;
        }
      }
      if (entry.kind == EffectFunctionKind::External) {
        const auto found = output_.canonicalFunctions.find(function.id.value);
        const std::string canonical =
            found == output_.canonicalFunctions.end() ? function.name
                                                      : found->second;
        if (entry.mayBound) {
          entry.externalSummary = ExternalEffectSummary::DeclaredEffects;
        } else {
          const EffectFacts known = intrinsicExternalEffects(canonical);
          if (known.empty() ||
              canonical.find("__zeno_") != std::string::npos) {
            entry.externalSummary = ExternalEffectSummary::ProvenNoEffect;
          } else {
            entry.externalSummary = ExternalEffectSummary::DeclaredEffects;
            entry.directEffects = known;
            entry.mayBound = known;
          }
        }
      }
      indexes.emplace(entry.name, input.functions.size());
      input.functions.push_back(std::move(entry));
    }
    // Collect call edges and direct effects.
    for (std::size_t i = 0; i < hir_.functions.size(); ++i) {
      const auto &function = hir_.functions[i];
      if (!function.id.valid())
        continue;
      const auto indexIt = indexes.find(function.name);
      if (indexIt == indexes.end())
        continue;
      EffectFunction &entry = input.functions[indexIt->second];
      sites.declarations.emplace(function.name, function.span);
      if (!function.body)
        continue;
      std::unordered_set<std::uint32_t> activeExpressions;
      std::unordered_set<std::uint32_t> activeBodies;
      if (const auto *body = hir_.find(*function.body))
        visitBody(function.name, *body, entry, activeExpressions, activeBodies);
    }
    input.implementations.insert(input.implementations.end(),
                                 output_.effectImplEdges.begin(),
                                 output_.effectImplEdges.end());
  }

private:
  void addDirect(const std::string &caller, EffectFunction &entry,
                 EffectKind effect, const semantic::SourceSpan &span) {
    entry.directEffects.add(effect);
    auto &slots = (*sites_).direct[caller];
    slots.try_emplace(effect, span);
  }

  void addEdge(const std::string &caller, const std::string &callee,
               const semantic::SourceSpan &span) {
    if (callee.empty())
      return;
    EffectCallEdge edge;
    edge.caller = caller;
    edge.callee = callee;
    edge.location = {span.file, span.begin.offset};
    input_->calls.push_back(std::move(edge));
    (*sites_).calls.try_emplace(std::make_pair(caller, callee), span);
  }

  void visitExpression(const std::string &caller,
                       const HirExpression &expression, EffectFunction &entry,
                       std::unordered_set<std::uint32_t> &activeExpressions,
                       std::unordered_set<std::uint32_t> &activeBodies) {
    if (!activeExpressions.insert(expression.id.value).second)
      return;
    std::visit(
        Overloaded{
            [&](const HirLiteralExpression &) {},
            [&](const HirLocalExpression &) {},
            [&](const HirDeclarationExpression &) {},
            [&](const HirUnaryExpression &value) {
              if (const auto *operand = hir_.find(value.operand))
                visitExpression(caller, *operand, entry, activeExpressions,
                                activeBodies);
            },
            [&](const HirBinaryExpression &value) {
              if (const auto *left = hir_.find(value.left))
                visitExpression(caller, *left, entry, activeExpressions,
                                activeBodies);
              if (const auto *right = hir_.find(value.right))
                visitExpression(caller, *right, entry, activeExpressions,
                                activeBodies);
              const auto *typeNode = hir_.find(expression.type);
              const auto *primitive =
                  typeNode == nullptr
                      ? nullptr
                      : std::get_if<HirPrimitiveType>(&typeNode->payload);
              const bool integer = primitive != nullptr &&
                                   isIntegerKind(primitive->kind);
              if (integer &&
                  (value.operation == HirBinaryOperator::Add ||
                   value.operation == HirBinaryOperator::Subtract ||
                   value.operation == HirBinaryOperator::Multiply ||
                   value.operation == HirBinaryOperator::Divide ||
                   value.operation == HirBinaryOperator::Remainder ||
                   value.operation == HirBinaryOperator::ShiftLeft ||
                   value.operation == HirBinaryOperator::ShiftRight)) {
                const auto wrapping = output_.mirContext.wrappingExpressions;
                if (!wrapping.contains(expression.id.value)) {
                  addDirect(caller, entry, EffectKind::MayPanic,
                            expression.span);
                }
              }
            },
            [&](const HirAssignmentExpression &value) {
              if (const auto *target = hir_.find(value.target))
                visitExpression(caller, *target, entry, activeExpressions,
                                activeBodies);
              if (const auto *assigned = hir_.find(value.value))
                visitExpression(caller, *assigned, entry, activeExpressions,
                                activeBodies);
            },
            [&](const HirCallExpression &value) {
              std::visit(
                  Overloaded{
                      [&](const HirDirectCallTarget &target) {
                        const auto found = names_.find(target.function.value);
                        if (found != names_.end())
                          addEdge(caller, found->second, expression.span);
                      },
                      [&](const HirIndirectCallTarget &target) {
                        if (const auto *callee = hir_.find(target.callee))
                          visitExpression(caller, *callee, entry,
                                          activeExpressions, activeBodies);
                      },
                      [&](const HirConstructorCallTarget &) {},
                      [&](const HirBuiltinCallTarget &target) {
                        if (target.builtin == HirBuiltinFunction::Panic ||
                            target.builtin == HirBuiltinFunction::Assert)
                          addDirect(caller, entry, EffectKind::MayPanic,
                                    expression.span);
                      }},
                  value.target);
              for (const auto argument : value.arguments)
                if (const auto *child = hir_.find(argument))
                  visitExpression(caller, *child, entry, activeExpressions,
                                  activeBodies);
            },
            [&](const HirFieldExpression &value) {
              if (const auto *base = hir_.find(value.base))
                visitExpression(caller, *base, entry, activeExpressions,
                                activeBodies);
            },
            [&](const HirIndexExpression &value) {
              if (const auto *base = hir_.find(value.base))
                visitExpression(caller, *base, entry, activeExpressions,
                                activeBodies);
              if (const auto *index = hir_.find(value.index))
                visitExpression(caller, *index, entry, activeExpressions,
                                activeBodies);
            },
            [&](const HirTupleExpression &value) {
              for (const auto element : value.elements)
                if (const auto *child = hir_.find(element))
                  visitExpression(caller, *child, entry, activeExpressions,
                                  activeBodies);
            },
            [&](const HirBorrowExpression &value) {
              if (const auto *child = hir_.find(value.value))
                visitExpression(caller, *child, entry, activeExpressions,
                                activeBodies);
            },
            [&](const HirCastExpression &value) {
              if (const auto *child = hir_.find(value.value))
                visitExpression(caller, *child, entry, activeExpressions,
                                activeBodies);
            },
            [&](const HirBlockExpression &value) {
              if (const auto *body = hir_.find(value.body))
                visitBody(caller, *body, entry, activeExpressions,
                          activeBodies);
            },
            [&](const HirIfExpression &value) {
              if (const auto *condition = hir_.find(value.condition))
                visitExpression(caller, *condition, entry, activeExpressions,
                                activeBodies);
              if (const auto *body = hir_.find(value.thenBody))
                visitBody(caller, *body, entry, activeExpressions,
                          activeBodies);
              if (value.elseBody)
                if (const auto *body = hir_.find(*value.elseBody))
                  visitBody(caller, *body, entry, activeExpressions,
                            activeBodies);
            },
            [&](const HirMatchExpression &value) {
              if (const auto *scrutinee = hir_.find(value.scrutinee))
                visitExpression(caller, *scrutinee, entry, activeExpressions,
                                activeBodies);
              for (const auto &arm : value.arms) {
                if (arm.guard)
                  if (const auto *guard = hir_.find(*arm.guard))
                    visitExpression(caller, *guard, entry, activeExpressions,
                                    activeBodies);
                if (const auto *body = hir_.find(arm.body))
                  visitBody(caller, *body, entry, activeExpressions,
                            activeBodies);
              }
            },
            [&](const HirControlExpression &value) {
              if (value.value)
                if (const auto *child = hir_.find(*value.value))
                  visitExpression(caller, *child, entry, activeExpressions,
                                  activeBodies);
              std::visit(
                  Overloaded{
                      [&](const std::monostate &) {},
                      [&](const HirWhileExpression &control) {
                        if (const auto *condition =
                                hir_.find(control.condition))
                          visitExpression(caller, *condition, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *body = hir_.find(control.body))
                          visitBody(caller, *body, entry, activeExpressions,
                                    activeBodies);
                      },
                      [&](const HirForExpression &control) {
                        if (const auto *expr =
                                hir_.find(control.iterator.initialize))
                          visitExpression(caller, *expr, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *expr =
                                hir_.find(control.iterator.hasNext))
                          visitExpression(caller, *expr, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *expr =
                                hir_.find(control.iterator.next))
                          visitExpression(caller, *expr, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *body = hir_.find(control.body))
                          visitBody(caller, *body, entry, activeExpressions,
                                    activeBodies);
                      },
                      [&](const HirTryExpression &control) {
                        if (const auto *expr = hir_.find(control.source))
                          visitExpression(caller, *expr, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *expr = hir_.find(control.isSuccess))
                          visitExpression(caller, *expr, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *expr =
                                hir_.find(control.success.value))
                          visitExpression(caller, *expr, entry,
                                          activeExpressions, activeBodies);
                        if (const auto *body =
                                hir_.find(control.success.body))
                          visitBody(caller, *body, entry, activeExpressions,
                                    activeBodies);
                        std::visit(
                            Overloaded{
                                [&](const HirTryBranch &branch) {
                                  if (const auto *expr = hir_.find(branch.value))
                                    visitExpression(caller, *expr, entry,
                                                    activeExpressions,
                                                    activeBodies);
                                  if (const auto *body = hir_.find(branch.body))
                                    visitBody(caller, *body, entry,
                                              activeExpressions,
                                              activeBodies);
                                },
                                [&](const HirTryPropagation &propagation) {
                                  if (const auto *expr =
                                          hir_.find(propagation.value))
                                    visitExpression(caller, *expr, entry,
                                                    activeExpressions,
                                                    activeBodies);
                                }},
                            control.error);
                      },
                      [&](const auto &) {}},
                  value.control);
            },
            [&](const HirAwaitExpression &value) {
              if (const auto *child = hir_.find(value.value))
                visitExpression(caller, *child, entry, activeExpressions,
                                activeBodies);
            }},
        expression.payload);
    activeExpressions.erase(expression.id.value);
  }

  void visitBody(const std::string &caller, const HirBody &body,
                 EffectFunction &entry,
                 std::unordered_set<std::uint32_t> &activeExpressions,
                 std::unordered_set<std::uint32_t> &activeBodies) {
    if (!activeBodies.insert(body.id.value).second)
      return;
    for (const auto &statement : body.statements) {
      std::visit(
          Overloaded{
              [&](const HirLetStatement &value) {
                if (const auto *expr = hir_.find(value.initializer))
                  visitExpression(caller, *expr, entry, activeExpressions,
                                  activeBodies);
              },
              [&](const HirExpressionStatement &value) {
                if (const auto *expr = hir_.find(value.expression))
                  visitExpression(caller, *expr, entry, activeExpressions,
                                  activeBodies);
              }},
          statement.payload);
    }
    if (body.tail)
      if (const auto *expr = hir_.find(*body.tail))
        visitExpression(caller, *expr, entry, activeExpressions,
                        activeBodies);
    activeBodies.erase(body.id.value);
  }

  const HirModule &hir_;
  const ModuleLowerer::Output &output_;
  std::unordered_map<std::uint32_t, std::string> names_;
  EffectCheckInput *input_ = nullptr;
  EffectSites *sites_ = nullptr;
};

} // namespace

// __ZENO_SOURCE_LOWERING_PUBLIC__

FrontendCompileResult
lowerResolvedPackage(const ResolvedPackage &package,
                     const FrontendCompileOptions &options) {
  FrontendCompileResult result;
  PackageView view(package);
  auto isBuiltinSourceSpan = [&](const SourceSpan &span) {
    if (span.file.find("lib/zeno/") != std::string::npos)
      return true;
    for (const auto &candidate : package.modules) {
      if (!candidate.builtin)
        continue;
      if (!candidate.displayPath.empty() &&
          span.file.find(candidate.displayPath) != std::string::npos)
        return true;
    }
    return false;
  };
  for (const auto &module : package.modules) {
    if (module.builtin)
      continue;
    ModuleLowerer lowerer(view, module, options);
    auto output = lowerer.run();
    for (const auto &problem : lowerer.problems()) {
      result.diagnostics.push_back(makeFrontendDiagnostic(
          problem.code, problem.message, problem.span, "sema", "lowering"));
    }
    const auto &semantic = output.semantic;

    // 1. Type checking.
    const TypeCheckResult typeResult = checkTypes(semantic.hir);
    bool typeReportedMisplacedMay = false;
    for (const auto &diagnostic : typeResult.diagnostics) {
      if (diagnostic.severity != TypeCheckDiagnosticSeverity::Error)
        continue;
      if (diagnostic.code == TypeCheckDiagnosticCode::MisplacedMay)
        typeReportedMisplacedMay = true;
      result.diagnostics.push_back(makeFrontendDiagnostic(
          std::string(typeCheckDiagnosticErrorCode(diagnostic.code)),
          diagnostic.message, diagnostic.span, "sema", "type"));
    }

    // 2. Effect checking.
    EffectCheckInput effectInput;
    EffectSites effectSites;
    EffectGraphBuilder effectBuilder(semantic, output);
    effectBuilder.build(effectInput, effectSites);
    const EffectCheckResult effectResult = checkEffects(effectInput);
    for (const auto &diagnostic : effectResult.diagnostics) {
      semantic::SourceSpan span;
      bool foundSpan = false;
      if (diagnostic.callPath.size() >= 2) {
        for (std::size_t i = 0; i + 1 < diagnostic.callPath.size(); ++i) {
          const auto key =
              std::make_pair(diagnostic.callPath[i], diagnostic.callPath[i + 1]);
          const auto found = effectSites.calls.find(key);
          if (found != effectSites.calls.end()) {
            span = found->second;
            foundSpan = true;
            break;
          }
        }
      }
      if (!foundSpan) {
        const auto direct =
            effectSites.direct.find(diagnostic.function);
        if (direct != effectSites.direct.end()) {
          const auto slot = direct->second.find(diagnostic.effect);
          if (slot != direct->second.end()) {
            span = slot->second;
            foundSpan = true;
          }
        }
      }
      if (!foundSpan) {
        const auto declared =
            effectSites.declarations.find(diagnostic.function);
        if (declared != effectSites.declarations.end()) {
          span = declared->second;
          foundSpan = true;
        }
      }
      if (!foundSpan)
        span = {module.displayPath, {0, 1, 1}, {0, 1, 1}};
      if (isBuiltinSourceSpan(span))
        continue;
      if (diagnostic.code == EffectDiagnosticCode::InvalidMayTarget &&
          typeReportedMisplacedMay)
        continue;
      std::string effectMessage = diagnostic.message;
      auto shortFnName = [](const std::string &qualified) -> std::string {
        const auto dot = qualified.rfind('.');
        return dot == std::string::npos ? qualified : qualified.substr(dot + 1);
      };
      const std::string fnLeaf = shortFnName(diagnostic.function);
      switch (diagnostic.code) {
      case EffectDiagnosticCode::NoAllocViolation:
        effectMessage = "@NoAlloc function " + fnLeaf + " reaches Alloc effect";
        break;
      case EffectDiagnosticCode::NoPanicViolation:
        effectMessage = "@NoPanic function " + fnLeaf + " reaches Panic effect";
        break;
      case EffectDiagnosticCode::NoBlockViolation:
        effectMessage = "@NoBlock function " + fnLeaf + " reaches Block effect";
        break;
      case EffectDiagnosticCode::PureViolation:
        effectMessage =
            "@Pure function " + fnLeaf + " reaches forbidden effect";
        break;
      case EffectDiagnosticCode::InterfaceEffectViolation:
        effectMessage = "implementation " + fnLeaf +
                        " exceeds interface method effect upper bound";
        break;
      default:
        break;
      }
      result.diagnostics.push_back(makeFrontendDiagnostic(
          std::string(effectDiagnosticErrorCode(diagnostic.code)),
          std::move(effectMessage), span, "sema", "effect"));
    }

    // 3. Contract fact checking.
    for (const auto &input : output.factInputs) {
      const FactCheckResult factResult = checkFactFunction(input);
      for (const auto &diagnostic : factResult.diagnostics) {
        std::string code =
            diagnostic.code == FactDiagnosticCode::UnprovenNoPanic ? "E0306"
                                                                   : "E0309";
        const semantic::SourceSpan span =
            diagnostic.span.valid() ? diagnostic.span : input.span;
        if (isBuiltinSourceSpan(span))
          continue;
        result.diagnostics.push_back(makeFrontendDiagnostic(
            std::move(code), diagnostic.message, span, "sema", "fact"));
      }
    }

    // 4. MIR ownership verification.
    OwnershipModuleCheckResult ownership;
    ownership.functions.reserve(semantic.mir.functions.size());
    for (const auto &function : semantic.mir.functions) {
      if (function.blocks.size() > 500) {
        OwnershipCheckResult skipped;
        skipped.function = function.hirFunction;
        ownership.functions.push_back(std::move(skipped));
        continue;
      }
      ownership.functions.push_back(
          checkMirOwnership(semantic.hir, function));
    }
    for (const auto &functionResult : ownership.functions) {
      for (const auto &diagnostic : functionResult.diagnostics) {
        if (isBuiltinSourceSpan(diagnostic.span))
          continue;
        result.diagnostics.push_back(makeFrontendDiagnostic(
            std::string(ownershipDiagnosticErrorCode(diagnostic.code)),
            diagnostic.message, diagnostic.span, "sema", "ownership"));
      }
    }

    // 5. Semantic IR structural verification.
    const SemanticIrVerification verification = verifySemanticIr(semantic);
    for (const auto &issue : verification.issues) {
      const semantic::SourceSpan span =
          issue.span.valid() ? issue.span : semantic.hir.span;
      result.diagnostics.push_back(makeFrontendDiagnostic(
          "E0901", issue.message, span, "mir", "verify"));
    }

    result.modules.push_back(semantic);
    result.examples.insert(result.examples.end(), output.examples.begin(),
                           output.examples.end());
    if (options.collectPublicApi) {
      PublicApiSummary summary;
      summary.packageName = package.rootPackage;
      summary.items = output.apiItems;
      std::sort(summary.items.begin(), summary.items.end());
      result.publicApi = std::move(summary);
    }
  }

  // Deduplicate multi-pass diagnostics that report the same error code on
  // identical spans (preserving earlier pass priority) or on an enclosing span
  // when a narrower diagnostic with the same code is already present.
  std::vector<Diagnostic> dedupSameSpan;
  dedupSameSpan.reserve(result.diagnostics.size());
  for (const auto &candidate : result.diagnostics) {
    bool duplicate = false;
    for (const auto &existing : dedupSameSpan) {
      if (existing.code == candidate.code &&
          existing.primarySpan == candidate.primarySpan) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate)
      dedupSameSpan.push_back(candidate);
  }
  std::vector<Diagnostic> filteredDiagnostics;
  filteredDiagnostics.reserve(dedupSameSpan.size());
  for (std::size_t i = 0; i < dedupSameSpan.size(); ++i) {
    const auto &outer = dedupSameSpan[i];
    bool shadowedByInner = false;
    for (std::size_t j = 0; j < dedupSameSpan.size(); ++j) {
      if (i == j)
        continue;
      const auto &inner = dedupSameSpan[j];
      if (outer.code != inner.code ||
          outer.primarySpan.file != inner.primarySpan.file)
        continue;
      const bool contains =
          outer.primarySpan.begin.byte <= inner.primarySpan.begin.byte &&
          outer.primarySpan.end.byte >= inner.primarySpan.end.byte;
      const bool strictlyWider =
          outer.primarySpan.begin.byte < inner.primarySpan.begin.byte ||
          outer.primarySpan.end.byte > inner.primarySpan.end.byte;
      if (contains && strictlyWider) {
        shadowedByInner = true;
        break;
      }
    }
    if (!shadowedByInner)
      filteredDiagnostics.push_back(outer);
  }
  result.diagnostics = std::move(filteredDiagnostics);

  std::stable_sort(
      result.diagnostics.begin(), result.diagnostics.end(),
      [](const Diagnostic &left, const Diagnostic &right) {
        return std::tie(left.primarySpan.file, left.primarySpan.begin.byte,
                        left.primarySpan.end.byte, left.code, left.message) <
               std::tie(right.primarySpan.file, right.primarySpan.begin.byte,
                        right.primarySpan.end.byte, right.code,
                        right.message);
      });
  result.diagnostics.erase(
      std::unique(result.diagnostics.begin(), result.diagnostics.end(),
                  [](const Diagnostic &left, const Diagnostic &right) {
                    return left.code == right.code &&
                           left.primarySpan == right.primarySpan &&
                           left.message == right.message;
                  }),
      result.diagnostics.end());
  if (result.examples.empty() && !package.exampleModules.empty()) {
    // Example metadata is produced while lowering; nothing else to collect.
  }
  return result;
}

} // namespace zeno::stage0
