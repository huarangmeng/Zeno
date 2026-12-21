#include "lowering_context.h"
#include "mir.h"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_set>

namespace zeno::stage0::semantic {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

template <typename Id>
bool contains(const std::unordered_set<std::uint32_t> &ids, Id id) {
  return id.valid() && ids.contains(id.value);
}

template <typename Node>
std::unordered_set<std::uint32_t>
collectIds(const std::vector<Node> &nodes, SemanticIrVerification &result,
           const char *kind) {
  std::unordered_set<std::uint32_t> ids;
  for (const auto &node : nodes) {
    if (!node.id.valid()) {
      result.issues.push_back({SemanticIrIssueCode::InvalidId, node.span,
                               std::string(kind) + " has an invalid id"});
    } else if (!ids.insert(node.id.value).second) {
      result.issues.push_back({SemanticIrIssueCode::DuplicateId, node.span,
                               std::string("duplicate ") + kind + " id"});
    }
  }
  return ids;
}

void requireSpan(SemanticIrVerification &result, const SourceSpan &span,
                 std::string message) {
  if (!span.valid())
    result.issues.push_back(
        {SemanticIrIssueCode::InvalidSpan, span, std::move(message)});
}

template <typename Id>
void requireId(SemanticIrVerification &result,
               const std::unordered_set<std::uint32_t> &ids, Id id,
               const SourceSpan &span, std::string message) {
  if (!contains(ids, id))
    result.issues.push_back({SemanticIrIssueCode::DanglingReference, span,
                             std::move(message)});
}

void verifyGenericArgument(
    SemanticIrVerification &result, const HirGenericArgument &argument,
    const SourceSpan &span,
    const std::unordered_set<std::uint32_t> &typeIds) {
  std::visit(
      Overloaded{
          [&](const HirTypeGenericArgument &value) {
            requireId(result, typeIds, value.type, span,
                      "generic type argument is dangling");
          },
          [&](const HirConstGenericArgument &value) {
            requireId(result, typeIds, value.type, span,
                      "const generic argument type is dangling");
          },
          [](const HirLifetimeGenericArgument &) {}},
      argument);
}

void verifyLiteral(SemanticIrVerification &result, const HirLiteral &literal,
                   const std::unordered_set<std::uint32_t> &typeIds) {
  requireSpan(result, literal.span, "literal span is incomplete");
  requireId(result, typeIds, literal.type, literal.span,
            "literal type is dangling");
}

void verifyPatternField(
    SemanticIrVerification &result, const HirPatternField &field,
    const std::unordered_set<std::uint32_t> &patternIds) {
  requireSpan(result, field.span, "pattern field span is incomplete");
  if (field.name.empty())
    result.issues.push_back({SemanticIrIssueCode::InvalidPayload, field.span,
                             "pattern field name is empty"});
  requireId(result, patternIds, field.pattern, field.span,
            "pattern field pattern is dangling");
}

struct HirReferences {
  const std::unordered_set<std::uint32_t> &declarations;
  const std::unordered_set<std::uint32_t> &types;
  const std::unordered_set<std::uint32_t> &patterns;
  const std::unordered_set<std::uint32_t> &expressions;
  const std::unordered_set<std::uint32_t> &bodies;
  const std::unordered_set<std::uint32_t> &functions;
};

void verifyPlace(SemanticIrVerification &result, const MirPlace &place,
                 const std::unordered_set<std::uint32_t> &locals,
                 const HirReferences &hir) {
  requireSpan(result, place.span, "MIR place span is incomplete");
  requireId(result, locals, place.local, place.span,
            "MIR place local is dangling");
  for (const auto &projection : place.projections) {
    std::visit(
        Overloaded{
            [](const MirDerefProjection &) {},
            [&](const MirFieldProjection &field) {
              requireId(result, hir.types, field.type, place.span,
                        "field projection type is dangling");
            },
            [&](const MirIndexProjection &index) {
              requireId(result, locals, index.index, place.span,
                        "index projection local is dangling");
            },
            [](const MirConstantIndexProjection &) {},
            [&](const MirDowncastProjection &downcast) {
              requireId(result, hir.declarations, downcast.variant, place.span,
                        "downcast variant is dangling");
            }},
        projection);
  }
}

void verifyOperand(SemanticIrVerification &result, const MirOperand &operand,
                   const SourceSpan &span,
                   const std::unordered_set<std::uint32_t> &locals,
                   const HirReferences &hir) {
  std::visit(
      Overloaded{
          [&](const MirCopyOperand &value) {
            verifyPlace(result, value.place, locals, hir);
          },
          [&](const MirMoveOperand &value) {
            verifyPlace(result, value.place, locals, hir);
          },
          [&](const MirConstantOperand &value) {
            verifyLiteral(result, value.literal, hir.types);
          },
          [&](const MirFunctionOperand &value) {
            requireId(result, hir.functions, value.function, span,
                      "function operand is dangling");
            for (const auto &argument : value.genericArguments)
              verifyGenericArgument(result, argument, span, hir.types);
          }},
      operand);
}

void verifyRvalue(SemanticIrVerification &result, const MirRvalue &rvalue,
                  const SourceSpan &span,
                  const std::unordered_set<std::uint32_t> &locals,
                  const HirReferences &hir) {
  std::visit(
      Overloaded{
          [&](const MirUseRvalue &value) {
            verifyOperand(result, value.operand, span, locals, hir);
          },
          [&](const MirUnaryRvalue &value) {
            verifyOperand(result, value.operand, span, locals, hir);
          },
          [&](const MirBinaryRvalue &value) {
            verifyOperand(result, value.left, span, locals, hir);
            verifyOperand(result, value.right, span, locals, hir);
          },
          [&](const MirBorrowRvalue &value) {
            if (value.access != AccessMode::BorrowShared &&
                value.access != AccessMode::BorrowMutable) {
              result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                       span, "borrow rvalue has non-borrow access"});
            }
            verifyPlace(result, value.place, locals, hir);
          },
          [&](const MirAggregateRvalue &value) {
            if (value.declaration)
              requireId(result, hir.declarations, *value.declaration, span,
                        "aggregate declaration is dangling");
            if (value.kind == MirAggregateKind::EnumVariant) {
              if (!value.declaration || !value.enumVariant) {
                result.issues.push_back(
                    {SemanticIrIssueCode::InvalidPayload, span,
                     "enum aggregate lacks declaration or variant identity"});
              }
            } else if (value.enumVariant) {
              result.issues.push_back(
                  {SemanticIrIssueCode::InvalidPayload, span,
                   "non-enum aggregate carries a variant identity"});
            }
            for (const auto &argument : value.genericArguments)
              verifyGenericArgument(result, argument, span, hir.types);
            for (const auto &field : value.fields)
              verifyOperand(result, field, span, locals, hir);
          },
          [&](const MirCastRvalue &value) {
            verifyOperand(result, value.operand, span, locals, hir);
            requireId(result, hir.types, value.target, span,
                      "cast target type is dangling");
          },
          [&](const MirLenRvalue &value) {
            verifyPlace(result, value.place, locals, hir);
          },
          [&](const MirDiscriminantRvalue &value) {
            verifyPlace(result, value.place, locals, hir);
          }},
      rvalue);
}

template <typename T, typename IdAccessor>
std::vector<const T *> sortedById(const std::vector<T> &values,
                                  IdAccessor accessor) {
  std::vector<const T *> result;
  result.reserve(values.size());
  for (const auto &value : values)
    result.push_back(&value);
  std::sort(result.begin(), result.end(), [&](const T *left, const T *right) {
    return accessor(*left).value < accessor(*right).value;
  });
  return result;
}

void appendEscaped(std::ostringstream &out, std::string_view value) {
  out << '"';
  for (const unsigned char character : value) {
    switch (character) {
    case '\\': out << "\\\\"; break;
    case '"': out << "\\\""; break;
    case '\n': out << "\\n"; break;
    case '\r': out << "\\r"; break;
    case '\t': out << "\\t"; break;
    default:
      if (character < 0x20U) {
        out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
            << static_cast<unsigned>(character) << std::dec << std::setfill(' ');
      } else {
        out << static_cast<char>(character);
      }
    }
  }
  out << '"';
}

void appendSpan(std::ostringstream &out, const SourceSpan &span) {
  out << "(span ";
  appendEscaped(out, span.file);
  out << ' ' << span.begin.offset << ' ' << span.begin.line << ' '
      << span.begin.column << ' ' << span.end.offset << ' ' << span.end.line
      << ' ' << span.end.column << ')';
}

void appendPath(std::ostringstream &out, const SymbolPath &path) {
  out << "(path";
  for (const auto &segment : path.segments) {
    out << ' ';
    appendEscaped(out, segment);
  }
  out << ')';
}

template <typename Id> void appendId(std::ostringstream &out, Id id) {
  if (id.valid())
    out << id.value;
  else
    out << "invalid";
}

void appendConst(std::ostringstream &out, const HirConstValue &value) {
  std::visit(
      Overloaded{
          [&](const HirUnitValue &) { out << "(unit)"; },
          [&](const HirNullValue &) { out << "(null)"; },
          [&](bool item) { out << "(bool " << (item ? "true" : "false") << ')'; },
          [&](std::int64_t item) { out << "(i " << item << ')'; },
          [&](std::uint64_t item) { out << "(u " << item << ')'; },
          [&](double item) {
            out << "(f " << std::hexfloat << item << std::defaultfloat << ')';
          },
          [&](char32_t item) { out << "(char " << static_cast<std::uint32_t>(item) << ')'; },
          [&](const std::string &item) {
            out << "(string ";
            appendEscaped(out, item);
            out << ')';
          }},
      value);
}

std::string constKey(const HirConstValue &value) {
  std::ostringstream out;
  appendConst(out, value);
  return out.str();
}

void appendGeneric(std::ostringstream &out, const HirGenericArgument &argument) {
  std::visit(
      Overloaded{
          [&](const HirTypeGenericArgument &value) {
            out << "(type "; appendId(out, value.type); out << ')';
          },
          [&](const HirConstGenericArgument &value) {
            out << "(const "; appendId(out, value.type); out << ' ';
            appendConst(out, value.value); out << ')';
          },
          [&](const HirLifetimeGenericArgument &value) {
            out << "(lifetime " << static_cast<unsigned>(value.kind) << ' '
                << value.binder << ')';
          }},
      argument);
}

template <typename Range>
void appendGenerics(std::ostringstream &out, const Range &arguments) {
  out << "(generics";
  for (const auto &argument : arguments) {
    out << ' ';
    appendGeneric(out, argument);
  }
  out << ')';
}

void appendLiteral(std::ostringstream &out, const HirLiteral &literal) {
  out << "(literal "; appendSpan(out, literal.span); out << " type=";
  appendId(out, literal.type); out << ' '; appendConst(out, literal.value);
  out << ')';
}

void appendPlace(std::ostringstream &out, const MirPlace &place) {
  out << "(place "; appendSpan(out, place.span); out << " local=";
  appendId(out, place.local); out << " access=" << static_cast<unsigned>(place.access);
  for (const auto &projection : place.projections) {
    out << ' ';
    std::visit(
        Overloaded{
            [&](const MirDerefProjection &) { out << "(deref)"; },
            [&](const MirFieldProjection &value) {
              out << "(field " << value.index << " type=";
              appendId(out, value.type); out << ')';
            },
            [&](const MirIndexProjection &value) {
              out << "(index "; appendId(out, value.index); out << ')';
            },
            [&](const MirConstantIndexProjection &value) {
              out << "(constant-index " << value.offset << ' '
                  << value.minimumLength << ' ' << value.fromEnd << ')';
            },
            [&](const MirDowncastProjection &value) {
              out << "(downcast "; appendId(out, value.variant);
              out << ' ' << value.variantIndex << ')';
            }},
        projection);
  }
  out << ')';
}

std::string placeKey(const MirPlace &place) {
  std::ostringstream out;
  appendPlace(out, place);
  return out.str();
}

void appendOperand(std::ostringstream &out, const MirOperand &operand) {
  std::visit(
      Overloaded{
          [&](const MirCopyOperand &value) {
            out << "(copy "; appendPlace(out, value.place); out << ')';
          },
          [&](const MirMoveOperand &value) {
            out << "(move "; appendPlace(out, value.place); out << ')';
          },
          [&](const MirConstantOperand &value) {
            out << "(constant "; appendLiteral(out, value.literal); out << ')';
          },
          [&](const MirFunctionOperand &value) {
            out << "(function "; appendId(out, value.function); out << ' ';
            appendGenerics(out, value.genericArguments); out << ')';
          }},
      operand);
}

void appendEdge(std::ostringstream &out, const MirEdge &edge) {
  out << "(edge " << static_cast<unsigned>(edge.kind) << ' ';
  appendId(out, edge.target); out << ')';
}

} // namespace

bool SourceSpan::valid() const {
  if (file.empty() || begin.line == 0 || begin.column == 0 || end.line == 0 ||
      end.column == 0 || begin.offset > end.offset)
    return false;
  if (begin.line > end.line)
    return false;
  return begin.line != end.line || begin.column <= end.column;
}

const HirDeclaration *HirModule::find(HirDeclarationId id) const {
  const auto found = std::find_if(declarations.begin(), declarations.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == declarations.end() ? nullptr : &*found;
}

const HirType *HirModule::find(HirTypeId id) const {
  const auto found = std::find_if(types.begin(), types.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == types.end() ? nullptr : &*found;
}

const HirPattern *HirModule::find(HirPatternId id) const {
  const auto found = std::find_if(patterns.begin(), patterns.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == patterns.end() ? nullptr : &*found;
}

const HirExpression *HirModule::find(HirExpressionId id) const {
  const auto found = std::find_if(expressions.begin(), expressions.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == expressions.end() ? nullptr : &*found;
}

const HirBody *HirModule::find(HirBodyId id) const {
  const auto found = std::find_if(bodies.begin(), bodies.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == bodies.end() ? nullptr : &*found;
}

const HirFunction *HirModule::find(HirFunctionId id) const {
  const auto found = std::find_if(functions.begin(), functions.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == functions.end() ? nullptr : &*found;
}

const MirLocal *MirFunction::find(MirLocalId id) const {
  const auto found = std::find_if(locals.begin(), locals.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == locals.end() ? nullptr : &*found;
}

const MirDropFlag *MirFunction::find(MirDropFlagId id) const {
  const auto found = std::find_if(dropFlags.begin(), dropFlags.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == dropFlags.end() ? nullptr : &*found;
}

const MirBasicBlock *MirFunction::find(MirBasicBlockId id) const {
  const auto found = std::find_if(blocks.begin(), blocks.end(),
                                  [&](const auto &node) { return node.id == id; });
  return found == blocks.end() ? nullptr : &*found;
}

void LoweringContext::registerSource(std::string file, std::string source) {
  if (file.empty())
    throw std::invalid_argument("source file name must not be empty");
  sources_.insert_or_assign(std::move(file), std::move(source));
}

SourceSpan LoweringContext::spanFor(const AstOrigin &origin,
                                    std::size_t byteLength) const {
  const auto found = sources_.find(origin.file);
  if (found == sources_.end())
    throw std::invalid_argument("source text was not registered: " + origin.file);
  if (origin.line <= 0 || origin.column <= 0)
    throw std::invalid_argument("AstOrigin has an invalid source position");

  const std::string &source = found->second;
  std::size_t offset = 0;
  for (int line = 1; line < origin.line; ++line) {
    const auto newline = source.find('\n', offset);
    if (newline == std::string::npos)
      throw std::out_of_range("AstOrigin line is outside source text");
    offset = newline + 1;
  }
  offset += static_cast<std::size_t>(origin.column - 1);
  if (offset > source.size() || byteLength > source.size() - offset)
    throw std::out_of_range("AstOrigin span is outside source text");

  SourcePosition begin{static_cast<std::uint32_t>(offset),
                       static_cast<std::uint32_t>(origin.line),
                       static_cast<std::uint32_t>(origin.column)};
  SourcePosition end = begin;
  for (std::size_t index = 0; index < byteLength; ++index) {
    ++end.offset;
    if (source[offset + index] == '\n') {
      ++end.line;
      end.column = 1;
    } else {
      ++end.column;
    }
  }
  return {origin.file, begin, end};
}

SourceSpan LoweringContext::spanFor(const AstOrigin &origin,
                                    std::uint32_t endLine,
                                    std::uint32_t endColumn) const {
  const auto found = sources_.find(origin.file);
  if (found == sources_.end())
    throw std::invalid_argument("source text was not registered: " + origin.file);
  if (endLine == 0 || endColumn == 0 || origin.line <= 0 || origin.column <= 0)
    throw std::invalid_argument("span endpoint is invalid");

  const auto offsetAt = [&](std::uint32_t line, std::uint32_t column) {
    std::size_t offset = 0;
    for (std::uint32_t current = 1; current < line; ++current) {
      const auto newline = found->second.find('\n', offset);
      if (newline == std::string::npos)
        throw std::out_of_range("span line is outside source text");
      offset = newline + 1;
    }
    offset += column - 1;
    if (offset > found->second.size())
      throw std::out_of_range("span column is outside source text");
    return static_cast<std::uint32_t>(offset);
  };

  SourceSpan result{origin.file,
                    {offsetAt(static_cast<std::uint32_t>(origin.line),
                              static_cast<std::uint32_t>(origin.column)),
                     static_cast<std::uint32_t>(origin.line),
                     static_cast<std::uint32_t>(origin.column)},
                    {offsetAt(endLine, endColumn), endLine, endColumn}};
  if (!result.valid())
    throw std::invalid_argument("span endpoint precedes its origin");
  return result;
}

HirDeclarationId LoweringContext::addDeclaration(HirDeclaration node) {
  node.id = HirDeclarationId{static_cast<std::uint32_t>(module_.declarations.size())};
  module_.declarations.push_back(std::move(node));
  return module_.declarations.back().id;
}

HirTypeId LoweringContext::addType(HirType node) {
  node.id = HirTypeId{static_cast<std::uint32_t>(module_.types.size())};
  module_.types.push_back(std::move(node));
  return module_.types.back().id;
}

HirPatternId LoweringContext::addPattern(HirPattern node) {
  node.id = HirPatternId{static_cast<std::uint32_t>(module_.patterns.size())};
  module_.patterns.push_back(std::move(node));
  return module_.patterns.back().id;
}

HirExpressionId LoweringContext::addExpression(HirExpression node) {
  node.id = HirExpressionId{static_cast<std::uint32_t>(module_.expressions.size())};
  module_.expressions.push_back(std::move(node));
  return module_.expressions.back().id;
}

HirBodyId LoweringContext::addBody(HirBody node) {
  node.id = HirBodyId{static_cast<std::uint32_t>(module_.bodies.size())};
  module_.bodies.push_back(std::move(node));
  return module_.bodies.back().id;
}

HirFunctionId LoweringContext::addFunction(HirFunction node) {
  node.id = HirFunctionId{static_cast<std::uint32_t>(module_.functions.size())};
  module_.functions.push_back(std::move(node));
  return module_.functions.back().id;
}

template <typename Id>
void LoweringContext::bindId(std::unordered_map<std::string, Id> &map,
                             std::string_view source, Id target) {
  if (source.empty() || !target.valid())
    throw std::invalid_argument("lowering id binding is invalid");
  if (!map.emplace(source, target).second)
    throw std::logic_error("typed AST id was bound more than once");
}

void LoweringContext::bind(const DeclarationId &source, HirDeclarationId target) {
  bindId(declarations_, source.value, target);
}
void LoweringContext::bind(const TypeId &source, HirTypeId target) {
  bindId(types_, source.value, target);
}
void LoweringContext::bind(const PatternId &source, HirPatternId target) {
  bindId(patterns_, source.value, target);
}
void LoweringContext::bind(const ExpressionId &source, HirExpressionId target) {
  bindId(expressions_, source.value, target);
}
void LoweringContext::bind(const ExpressionBodyId &source, HirBodyId target) {
  bindId(bodies_, source.value, target);
}

template <typename Id>
std::optional<Id> lookupId(const std::unordered_map<std::string, Id> &map,
                           std::string_view source) {
  const auto found = map.find(std::string(source));
  return found == map.end() ? std::nullopt : std::optional<Id>(found->second);
}

std::optional<HirDeclarationId>
LoweringContext::lookup(const DeclarationId &source) const {
  return lookupId(declarations_, source.value);
}
std::optional<HirTypeId> LoweringContext::lookup(const TypeId &source) const {
  return lookupId(types_, source.value);
}
std::optional<HirPatternId>
LoweringContext::lookup(const PatternId &source) const {
  return lookupId(patterns_, source.value);
}
std::optional<HirExpressionId>
LoweringContext::lookup(const ExpressionId &source) const {
  return lookupId(expressions_, source.value);
}
std::optional<HirBodyId>
LoweringContext::lookup(const ExpressionBodyId &source) const {
  return lookupId(bodies_, source.value);
}

SemanticIrVerification verifySemanticIr(const SemanticIrModule &module) {
  SemanticIrVerification result;
  requireSpan(result, module.hir.span, "HIR module span is incomplete");
  requireSpan(result, module.mir.span, "MIR module span is incomplete");
  if (module.hir.path.segments.empty())
    result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                             module.hir.span, "HIR module path is empty"});
  if (module.hir.path != module.mir.path)
    result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                             module.mir.span,
                             "HIR and MIR module paths do not match"});

  const auto declarationIds =
      collectIds(module.hir.declarations, result, "HIR declaration");
  const auto typeIds = collectIds(module.hir.types, result, "HIR type");
  const auto patternIds =
      collectIds(module.hir.patterns, result, "HIR pattern");
  const auto expressionIds =
      collectIds(module.hir.expressions, result, "HIR expression");
  const auto bodyIds = collectIds(module.hir.bodies, result, "HIR body");
  const auto functionIds =
      collectIds(module.hir.functions, result, "HIR function");
  const HirReferences hir{declarationIds, typeIds, patternIds, expressionIds,
                          bodyIds, functionIds};

  std::unordered_set<std::string> declarationNames;
  for (const auto &declaration : module.hir.declarations) {
    requireSpan(result, declaration.span,
                "HIR declaration span is incomplete");
    if (declaration.name.empty())
      result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                               declaration.span,
                               "HIR declaration name is empty"});
    else if (!declarationNames.insert(declaration.name).second)
      result.issues.push_back({SemanticIrIssueCode::DuplicateSymbol,
                               declaration.span,
                               "duplicate HIR declaration name"});

    const auto verifyGenericParameters = [&](const auto &parameters) {
      std::unordered_set<std::string> names;
      for (const auto &parameter : parameters) {
        requireSpan(result, parameter.span,
                    "generic parameter span is incomplete");
        if (parameter.name.empty() || !names.insert(parameter.name).second)
          result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                   parameter.span,
                                   "generic parameter name is empty or duplicate"});
        if (parameter.type)
          requireId(result, typeIds, *parameter.type, parameter.span,
                    "generic parameter type is dangling");
        if (parameter.kind == HirGenericParameterKind::Const &&
            !parameter.type)
          result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                   parameter.span,
                                   "const generic parameter has no type"});
      }
    };
    const auto verifyFields = [&](const auto &fields) {
      std::unordered_set<std::string> names;
      std::unordered_set<std::uint32_t> indexes;
      for (const auto &field : fields) {
        requireSpan(result, field.span, "declaration field span is incomplete");
        requireId(result, typeIds, field.type, field.span,
                  "declaration field type is dangling");
        if (field.name.empty() || !names.insert(field.name).second ||
            !indexes.insert(field.index).second)
          result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                   field.span,
                                   "declaration field name or index is invalid"});
      }
    };

    std::visit(
        Overloaded{
            [&](const HirFunctionDeclaration &value) {
              requireId(result, functionIds, value.function, declaration.span,
                        "function declaration target is dangling");
            },
            [&](const HirStructDeclaration &value) {
              verifyGenericParameters(value.genericParameters);
              verifyFields(value.fields);
            },
            [&](const HirEnumDeclaration &value) {
              verifyGenericParameters(value.genericParameters);
              std::unordered_set<std::string> names;
              std::unordered_set<std::uint32_t> discriminants;
              for (const auto &variant : value.variants) {
                requireSpan(result, variant.span,
                            "enum variant span is incomplete");
                if (variant.name.empty() || !names.insert(variant.name).second ||
                    !discriminants.insert(variant.discriminant).second)
                  result.issues.push_back(
                      {SemanticIrIssueCode::InvalidPayload, variant.span,
                       "enum variant name or discriminant is invalid"});
                verifyFields(variant.fields);
              }
            },
            [&](const HirConstDeclaration &value) {
              requireId(result, typeIds, value.type, declaration.span,
                        "const declaration type is dangling");
              requireId(result, expressionIds, value.initializer,
                        declaration.span,
                        "const declaration initializer is dangling");
            },
            [&](const HirTypeAliasDeclaration &value) {
              verifyGenericParameters(value.genericParameters);
              requireId(result, typeIds, value.target, declaration.span,
                        "type alias target is dangling");
            },
            [&](const HirImportDeclaration &value) {
              if (value.path.segments.empty())
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         declaration.span,
                                         "use path is empty"});
            }},
        declaration.payload);
  }

  for (const auto &type : module.hir.types) {
    requireSpan(result, type.span, "HIR type span is incomplete");
    std::visit(
        Overloaded{
            [](const HirPrimitiveType &) {},
            [&](const HirNamedType &value) {
              requireId(result, declarationIds, value.declaration, type.span,
                        "named type declaration is dangling");
              for (const auto &argument : value.arguments)
                verifyGenericArgument(result, argument, type.span, typeIds);
            },
            [&](const HirTupleType &value) {
              for (const auto element : value.elements)
                requireId(result, typeIds, element, type.span,
                          "tuple element type is dangling");
            },
            [&](const HirArrayType &value) {
              requireId(result, typeIds, value.element, type.span,
                        "array element type is dangling");
            },
            [&](const HirSliceType &value) {
              requireId(result, typeIds, value.element, type.span,
                        "slice element type is dangling");
            },
            [&](const HirReferenceType &value) {
              requireId(result, typeIds, value.referent, type.span,
                        "reference referent type is dangling");
              if (value.access != AccessMode::BorrowShared &&
                  value.access != AccessMode::BorrowMutable)
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         type.span,
                                         "reference type access is not a borrow"});
            },
            [&](const HirFunctionType &value) {
              for (const auto parameter : value.parameters)
                requireId(result, typeIds, parameter, type.span,
                          "function parameter type is dangling");
              requireId(result, typeIds, value.result, type.span,
                        "function result type is dangling");
            },
            [](const HirInferredType &) {}},
        type.payload);
  }

  for (const auto &pattern : module.hir.patterns) {
    requireSpan(result, pattern.span, "HIR pattern span is incomplete");
    requireId(result, typeIds, pattern.type, pattern.span,
              "HIR pattern type is dangling");
    std::visit(
        Overloaded{
            [](const HirWildcardPattern &) {},
            [&](const HirBindingPattern &value) {
              if (value.name.empty())
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         pattern.span,
                                         "binding pattern name is empty"});
              if (value.subpattern)
                requireId(result, patternIds, *value.subpattern, pattern.span,
                          "binding subpattern is dangling");
            },
            [&](const HirLiteralPattern &value) {
              verifyLiteral(result, value.literal, typeIds);
            },
            [&](const HirTuplePattern &value) {
              for (const auto element : value.elements)
                requireId(result, patternIds, element, pattern.span,
                          "tuple pattern element is dangling");
              if (value.restIndex && *value.restIndex > value.elements.size())
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         pattern.span,
                                         "tuple pattern rest index is invalid"});
            },
            [&](const HirStructPattern &value) {
              requireId(result, declarationIds, value.declaration,
                        pattern.span,
                        "struct pattern declaration is dangling");
              for (const auto &argument : value.arguments)
                verifyGenericArgument(result, argument, pattern.span, typeIds);
              for (const auto &field : value.fields)
                verifyPatternField(result, field, patternIds);
            },
            [&](const HirVariantPattern &value) {
              requireId(result, declarationIds, value.variant, pattern.span,
                        "variant pattern declaration is dangling");
              for (const auto &argument : value.arguments)
                verifyGenericArgument(result, argument, pattern.span, typeIds);
              for (const auto positional : value.positional)
                requireId(result, patternIds, positional, pattern.span,
                          "variant positional pattern is dangling");
              for (const auto &field : value.fields)
                verifyPatternField(result, field, patternIds);
            },
            [&](const HirRangePattern &value) {
              verifyLiteral(result, value.lower, typeIds);
              verifyLiteral(result, value.upper, typeIds);
              if (value.lower.type != value.upper.type)
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         pattern.span,
                                         "range pattern bound types differ"});
            },
            [&](const HirOrPattern &value) {
              if (value.alternatives.size() < 2)
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         pattern.span,
                                         "or pattern requires two alternatives"});
              for (const auto alternative : value.alternatives)
                requireId(result, patternIds, alternative, pattern.span,
                          "or pattern alternative is dangling");
            }},
        pattern.payload);
  }

  for (const auto &expression : module.hir.expressions) {
    requireSpan(result, expression.span, "HIR expression span is incomplete");
    requireId(result, typeIds, expression.type, expression.span,
              "HIR expression type is dangling");
    std::visit(
        Overloaded{
            [&](const HirLiteralExpression &value) {
              verifyLiteral(result, value.literal, typeIds);
              if (value.literal.type != expression.type)
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         expression.span,
                                         "literal expression types differ"});
            },
            [](const HirLocalExpression &) {},
            [&](const HirDeclarationExpression &value) {
              requireId(result, declarationIds, value.declaration,
                        expression.span,
                        "declaration expression is dangling");
              for (const auto &argument : value.arguments)
                verifyGenericArgument(result, argument, expression.span,
                                      typeIds);
            },
            [&](const HirUnaryExpression &value) {
              requireId(result, expressionIds, value.operand, expression.span,
                        "unary operand is dangling");
            },
            [&](const HirBinaryExpression &value) {
              requireId(result, expressionIds, value.left, expression.span,
                        "binary left operand is dangling");
              requireId(result, expressionIds, value.right, expression.span,
                        "binary right operand is dangling");
            },
            [&](const HirAssignmentExpression &value) {
              requireId(result, expressionIds, value.target, expression.span,
                        "assignment target is dangling");
              requireId(result, expressionIds, value.value, expression.span,
                        "assignment value is dangling");
            },
            [&](const HirCallExpression &value) {
              std::visit(
                  Overloaded{
                      [&](const HirDirectCallTarget &target) {
                        requireId(result, functionIds, target.function,
                                  expression.span,
                                  "direct call function is dangling");
                      },
                      [&](const HirIndirectCallTarget &target) {
                        requireId(result, expressionIds, target.callee,
                                  expression.span,
                                  "indirect call callee is dangling");
                      },
                      [&](const HirConstructorCallTarget &target) {
                        requireId(result, declarationIds, target.declaration,
                                  expression.span,
                                  "constructor declaration is dangling");
                        const auto *declaration =
                            module.hir.find(target.declaration);
                        if (declaration != nullptr) {
                          if (const auto *enumeration =
                                  std::get_if<HirEnumDeclaration>(
                                      &declaration->payload)) {
                            if (!target.enumVariantIndex ||
                                *target.enumVariantIndex >=
                                    enumeration->variants.size())
                              result.issues.push_back(
                                  {SemanticIrIssueCode::InvalidPayload,
                                   expression.span,
                                   "enum constructor variant identity is "
                                   "missing or out of range"});
                          } else if (target.enumVariantIndex) {
                            result.issues.push_back(
                                {SemanticIrIssueCode::InvalidPayload,
                                 expression.span,
                                 "non-enum constructor carries a variant "
                                 "identity"});
                          }
                        }
                      },
                      [](const HirBuiltinCallTarget &) {}},
                  value.target);
              for (const auto &argument : value.genericArguments)
                verifyGenericArgument(result, argument, expression.span,
                                      typeIds);
              for (const auto argument : value.arguments)
                requireId(result, expressionIds, argument, expression.span,
                          "call argument is dangling");
            },
            [&](const HirFieldExpression &value) {
              requireId(result, expressionIds, value.base, expression.span,
                        "field base is dangling");
              if (value.name.empty())
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         expression.span,
                                         "field expression name is empty"});
            },
            [&](const HirIndexExpression &value) {
              requireId(result, expressionIds, value.base, expression.span,
                        "index base is dangling");
              requireId(result, expressionIds, value.index, expression.span,
                        "index operand is dangling");
            },
            [&](const HirTupleExpression &value) {
              for (const auto element : value.elements)
                requireId(result, expressionIds, element, expression.span,
                          "tuple expression element is dangling");
            },
            [&](const HirBorrowExpression &value) {
              requireId(result, expressionIds, value.value, expression.span,
                        "borrowed expression is dangling");
              if (value.access != AccessMode::BorrowShared &&
                  value.access != AccessMode::BorrowMutable)
                result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                         expression.span,
                                         "borrow expression access is invalid"});
            },
            [&](const HirCastExpression &value) {
              requireId(result, expressionIds, value.value, expression.span,
                        "cast operand is dangling");
              requireId(result, typeIds, value.target, expression.span,
                        "cast target is dangling");
            },
            [&](const HirBlockExpression &value) {
              requireId(result, bodyIds, value.body, expression.span,
                        "block body is dangling");
            },
            [&](const HirIfExpression &value) {
              requireId(result, expressionIds, value.condition,
                        expression.span, "if condition is dangling");
              requireId(result, bodyIds, value.thenBody, expression.span,
                        "if then body is dangling");
              if (value.elseBody)
                requireId(result, bodyIds, *value.elseBody, expression.span,
                          "if else body is dangling");
            },
            [&](const HirMatchExpression &value) {
              requireId(result, expressionIds, value.scrutinee,
                        expression.span, "match scrutinee is dangling");
              for (const auto &arm : value.arms) {
                requireSpan(result, arm.span, "match arm span is incomplete");
                requireId(result, patternIds, arm.pattern, arm.span,
                          "match arm pattern is dangling");
                if (arm.guard)
                  requireId(result, expressionIds, *arm.guard, arm.span,
                            "match arm guard is dangling");
                requireId(result, bodyIds, arm.body, arm.span,
                          "match arm body is dangling");
              }
            },
            [&](const HirControlExpression &value) {
              if (value.value)
                requireId(result, expressionIds, *value.value,
                          expression.span, "return value is dangling");
              std::visit(
                  Overloaded{
                      [&](std::monostate) {},
                      [&](const HirWhileExpression &control) {
                        requireId(result, expressionIds, control.condition,
                                  expression.span,
                                  "while condition is dangling");
                        requireId(result, bodyIds, control.body,
                                  expression.span, "while body is dangling");
                      },
                      [&](const HirForExpression &control) {
                        requireId(result, patternIds, control.itemPattern,
                                  expression.span,
                                  "for item pattern is dangling");
                        requireId(result, patternIds,
                                  control.iterator.iteratorPattern,
                                  expression.span,
                                  "for iterator pattern is dangling");
                        requireId(result, expressionIds,
                                  control.iterator.initialize, expression.span,
                                  "for initializer is dangling");
                        requireId(result, expressionIds,
                                  control.iterator.hasNext, expression.span,
                                  "for hasNext is dangling");
                        requireId(result, expressionIds, control.iterator.next,
                                  expression.span, "for next is dangling");
                        requireId(result, bodyIds, control.body,
                                  expression.span, "for body is dangling");
                      },
                      [&](const HirTryExpression &control) {
                        requireId(result, expressionIds, control.source,
                                  expression.span,
                                  "try source is dangling");
                        requireId(result, expressionIds, control.isSuccess,
                                  expression.span,
                                  "try condition is dangling");
                        requireId(result, patternIds,
                                  control.success.pattern, expression.span,
                                  "try success pattern is dangling");
                        requireId(result, expressionIds,
                                  control.success.value, expression.span,
                                  "try success value is dangling");
                        requireId(result, bodyIds, control.success.body,
                                  expression.span,
                                  "try success body is dangling");
                        std::visit(
                            Overloaded{
                                [&](const HirTryBranch &branch) {
                                  requireId(result, patternIds, branch.pattern,
                                            expression.span,
                                            "try error pattern is dangling");
                                  requireId(result, expressionIds,
                                            branch.value, expression.span,
                                            "try error value is dangling");
                                  requireId(result, bodyIds, branch.body,
                                            expression.span,
                                            "try error body is dangling");
                                },
                                [&](const HirTryPropagation &propagation) {
                                  requireId(result, expressionIds,
                                            propagation.value, expression.span,
                                            "try propagation value is dangling");
                                }},
                            control.error);
                      },
                      [&](const auto &) {}},
                  value.control);
            },
            [&](const HirAwaitExpression &value) {
              requireId(result, expressionIds, value.value, expression.span,
                        "await operand is dangling");
            }},
        expression.payload);
  }

  for (const auto &body : module.hir.bodies) {
    requireSpan(result, body.span, "HIR body span is incomplete");
    for (const auto &statement : body.statements) {
      requireSpan(result, statement.span, "HIR statement span is incomplete");
      std::visit(
          Overloaded{
              [&](const HirLetStatement &value) {
                requireId(result, patternIds, value.pattern, statement.span,
                          "let pattern is dangling");
                if (value.annotation)
                  requireId(result, typeIds, *value.annotation, statement.span,
                            "let type annotation is dangling");
                requireId(result, expressionIds, value.initializer,
                          statement.span, "let initializer is dangling");
              },
              [&](const HirExpressionStatement &value) {
                requireId(result, expressionIds, value.expression,
                          statement.span, "statement expression is dangling");
              }},
          statement.payload);
    }
    if (body.tail)
      requireId(result, expressionIds, *body.tail, body.span,
                "body tail expression is dangling");
  }

  std::unordered_set<std::string> functionNames;
  for (const auto &function : module.hir.functions) {
    requireSpan(result, function.span, "HIR function span is incomplete");
    if (function.name.empty() || !functionNames.insert(function.name).second)
      result.issues.push_back({SemanticIrIssueCode::DuplicateSymbol,
                               function.span,
                               "HIR function name is empty or duplicate"});
    requireId(result, typeIds, function.returnType, function.span,
              "function return type is dangling");
    std::unordered_set<std::uint32_t> parameterLocals;
    for (const auto &parameter : function.parameters) {
      requireSpan(result, parameter.span, "parameter span is incomplete");
      requireId(result, patternIds, parameter.pattern, parameter.span,
                "parameter pattern is dangling");
      requireId(result, typeIds, parameter.type, parameter.span,
                "parameter type is dangling");
      if (!parameterLocals.insert(parameter.local).second)
        result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                 parameter.span,
                                 "duplicate parameter local"});
    }
    if (function.returnMode == HirReturnMode::MutableBorrow &&
        !function.hasExplicitFrom)
      result.issues.push_back(
          {SemanticIrIssueCode::InvalidPayload, function.span,
           "mutable borrow return requires explicit from sources"});
    for (const auto &source : function.returnSources) {
      if (source.span.file.empty() && !source.span.valid())
        result.issues.push_back(
            {SemanticIrIssueCode::InvalidPayload, function.span,
             "return source path has an incomplete span"});
      if (!source.self && !source.parameter)
        result.issues.push_back(
            {SemanticIrIssueCode::InvalidPayload, function.span,
             "return source path requires a parameter or self root"});
      if (source.parameter && *source.parameter >= function.parameters.size())
        result.issues.push_back(
            {SemanticIrIssueCode::InvalidPayload, function.span,
             "return source parameter index is out of range"});
    }
    if (function.body)
      requireId(result, bodyIds, *function.body, function.span,
                "function body is dangling");
    if (function.isExtern == function.body.has_value())
      result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                               function.span,
                               "extern/body function contract is inconsistent"});
  }

  std::unordered_set<std::uint32_t> loweredFunctions;
  for (const auto &function : module.mir.functions) {
    requireSpan(result, function.span, "MIR function span is incomplete");
    requireId(result, functionIds, function.hirFunction, function.span,
              "MIR function has no HIR function");
    if (function.hirFunction.valid() &&
        !loweredFunctions.insert(function.hirFunction.value).second)
      result.issues.push_back({SemanticIrIssueCode::DuplicateId, function.span,
                               "HIR function has multiple MIR bodies"});
    const auto localIds = collectIds(function.locals, result, "MIR local");
    const auto flagIds =
        collectIds(function.dropFlags, result, "MIR drop flag");
    const auto blockIds =
        collectIds(function.blocks, result, "MIR basic block");
    requireId(result, blockIds, function.entry, function.span,
              "MIR entry block is dangling");
    if (const auto *entry = function.find(function.entry);
        entry != nullptr && entry->isCleanup)
      result.issues.push_back({SemanticIrIssueCode::InvalidControlFlow,
                               entry->span,
                               "MIR entry block cannot be cleanup"});

    std::size_t returnLocals = 0;
    std::unordered_set<std::uint32_t> flaggedLocals;
    for (const auto &local : function.locals) {
      requireSpan(result, local.span, "MIR local span is incomplete");
      requireId(result, typeIds, local.type, local.span,
                "MIR local type is dangling");
      returnLocals += local.kind == MirLocalKind::Return ? 1U : 0U;
      if (local.dropFlag) {
        requireId(result, flagIds, *local.dropFlag, local.span,
                  "MIR local drop flag is dangling");
        const auto *flag = function.find(*local.dropFlag);
        if (flag != nullptr && flag->local != local.id)
          result.issues.push_back({SemanticIrIssueCode::InvalidDropFlag,
                                   local.span,
                                   "MIR local drop flag points at another local"});
      }
    }
    if (returnLocals != 1)
      result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                               function.span,
                               "MIR function requires exactly one return local"});
    for (const auto &flag : function.dropFlags) {
      requireSpan(result, flag.span, "drop flag span is incomplete");
      requireId(result, localIds, flag.local, flag.span,
                "drop flag local is dangling");
      if (!flaggedLocals.insert(flag.local.value).second)
        result.issues.push_back({SemanticIrIssueCode::InvalidDropFlag,
                                 flag.span,
                                 "local has multiple drop flags"});
      const auto *local = function.find(flag.local);
      if (local != nullptr && local->dropFlag != flag.id)
        result.issues.push_back({SemanticIrIssueCode::InvalidDropFlag,
                                 flag.span,
                                 "drop flag is not linked from its local"});
    }

    const auto verifyEdge = [&](const MirEdge &edge, const SourceSpan &span,
                                bool requireCleanup) {
      requireId(result, blockIds, edge.target, span,
                "control-flow edge target is dangling");
      const auto *target = function.find(edge.target);
      if (requireCleanup && edge.kind != MirEdgeKind::Cleanup)
        result.issues.push_back({SemanticIrIssueCode::InvalidCleanupEdge, span,
                                 "unwind edge is not marked cleanup"});
      if (edge.kind == MirEdgeKind::Cleanup && target != nullptr &&
          !target->isCleanup)
        result.issues.push_back({SemanticIrIssueCode::InvalidCleanupEdge, span,
                                 "cleanup edge targets a normal block"});
      if (edge.kind == MirEdgeKind::Normal && target != nullptr &&
          target->isCleanup)
        result.issues.push_back({SemanticIrIssueCode::InvalidCleanupEdge, span,
                                 "normal edge targets a cleanup block"});
    };

    for (const auto &block : function.blocks) {
      requireSpan(result, block.span, "basic block span is incomplete");
      for (const auto &statement : block.statements) {
        requireSpan(result, statement.span, "MIR statement span is incomplete");
        std::visit(
            Overloaded{
                [&](const MirAssignStatement &value) {
                  verifyPlace(result, value.destination, localIds, hir);
                  verifyRvalue(result, value.value, statement.span, localIds,
                               hir);
                },
                [&](const MirStorageLiveStatement &value) {
                  requireId(result, localIds, value.local, statement.span,
                            "storage-live local is dangling");
                },
                [&](const MirStorageDeadStatement &value) {
                  requireId(result, localIds, value.local, statement.span,
                            "storage-dead local is dangling");
                },
                [&](const MirSetDropFlagStatement &value) {
                  requireId(result, flagIds, value.flag, statement.span,
                            "set-drop-flag target is dangling");
                },
                [&](const MirDeinitStatement &value) {
                  verifyPlace(result, value.place, localIds, hir);
                },
                [&](const MirSuspendStatement &) {}},
            statement.payload);
      }
      requireSpan(result, block.terminator.span,
                  "MIR terminator span is incomplete");
      const auto &span = block.terminator.span;
      std::visit(
          Overloaded{
              [&](const MirGotoTerminator &value) {
                verifyEdge(value.target, span,
                           value.target.kind == MirEdgeKind::Cleanup);
              },
              [&](const MirSwitchIntTerminator &value) {
                verifyOperand(result, value.discriminant, span, localIds, hir);
                std::unordered_set<std::string> values;
                for (const auto &target : value.targets) {
                  if (!values.insert(constKey(target.value)).second)
                    result.issues.push_back(
                        {SemanticIrIssueCode::InvalidControlFlow, span,
                         "switch-int has a duplicate case value"});
                  if (target.target.kind != MirEdgeKind::Normal)
                    result.issues.push_back(
                        {SemanticIrIssueCode::InvalidCleanupEdge, span,
                         "switch-int case edge is not normal"});
                  verifyEdge(target.target, span, false);
                }
                if (value.otherwise.kind != MirEdgeKind::Normal)
                  result.issues.push_back(
                      {SemanticIrIssueCode::InvalidCleanupEdge, span,
                       "switch-int otherwise edge is not normal"});
                verifyEdge(value.otherwise, span, false);
              },
              [&](const MirCallTerminator &value) {
                verifyOperand(result, value.callee, span, localIds, hir);
                for (const auto &argument : value.arguments)
                  verifyOperand(result, argument, span, localIds, hir);
                if (value.destination)
                  verifyPlace(result, *value.destination, localIds, hir);
                if (value.next.kind != MirEdgeKind::Normal)
                  result.issues.push_back(
                      {SemanticIrIssueCode::InvalidCleanupEdge, span,
                       "call continuation edge is not normal"});
                verifyEdge(value.next, span, false);
                if (value.cleanup)
                  verifyEdge(*value.cleanup, span, true);
              },
              [](const MirReturnTerminator &) {},
              [&](const MirDropTerminator &value) {
                verifyPlace(result, value.place, localIds, hir);
                if (value.flag)
                  requireId(result, flagIds, *value.flag, span,
                            "drop terminator flag is dangling");
                if (value.next.kind != MirEdgeKind::Normal)
                  result.issues.push_back(
                      {SemanticIrIssueCode::InvalidCleanupEdge, span,
                       "drop continuation edge is not normal"});
                verifyEdge(value.next, span, false);
                if (value.cleanup)
                  verifyEdge(*value.cleanup, span, true);
              },
              [&](const MirPanicTerminator &value) {
                if (!function.facts.effects.contains(Effect::MayPanic))
                  result.issues.push_back({SemanticIrIssueCode::InvalidPayload,
                                           span,
                                           "panic terminator lacks MayPanic effect"});
                if (value.cleanup)
                  verifyEdge(*value.cleanup, span, true);
              },
              [](const MirUnreachableTerminator &) {}},
          block.terminator.payload);
    }

    std::unordered_set<std::uint32_t> movePathIds;
    for (const auto &path : function.facts.movePaths) {
      if (!path.id.valid() || !movePathIds.insert(path.id.value).second)
        result.issues.push_back({SemanticIrIssueCode::InvalidOwnershipFact,
                                 path.place.span,
                                 "move path id is invalid or duplicate"});
      verifyPlace(result, path.place, localIds, hir);
    }
    for (const auto &path : function.facts.movePaths) {
      if (path.parent && (!contains(movePathIds, *path.parent) ||
                          *path.parent == path.id))
        result.issues.push_back({SemanticIrIssueCode::InvalidOwnershipFact,
                                 path.place.span,
                                 "move path parent is invalid"});
    }
    for (const auto &fact : function.facts.ownership) {
      requireSpan(result, fact.span, "ownership fact span is incomplete");
      requireId(result, localIds, fact.local, fact.span,
                "ownership fact local is dangling");
      requireId(result, blockIds, fact.block, fact.span,
                "ownership fact block is dangling");
      const auto *block = function.find(fact.block);
      if (block != nullptr && fact.statementIndex > block->statements.size())
        result.issues.push_back({SemanticIrIssueCode::InvalidOwnershipFact,
                                 fact.span,
                                 "ownership fact statement index is invalid"});
    }
    for (const auto &loan : function.facts.loans) {
      requireSpan(result, loan.span, "loan fact span is incomplete");
      requireId(result, localIds, loan.borrower, loan.span,
                "loan borrower is dangling");
      verifyPlace(result, loan.borrowed, localIds, hir);
      requireId(result, blockIds, loan.issuedAt, loan.span,
                "loan issue block is dangling");
      requireId(result, blockIds, loan.expiresAt, loan.span,
                "loan expiry block is dangling");
      if (loan.access != AccessMode::BorrowShared &&
          loan.access != AccessMode::BorrowMutable)
        result.issues.push_back({SemanticIrIssueCode::InvalidOwnershipFact,
                                 loan.span, "loan access is not a borrow"});
    }
  }

  return result;
}

namespace {

void appendGenericParameter(std::ostringstream &out,
                            const HirGenericParameter &parameter) {
  out << "(generic-parameter ";
  appendSpan(out, parameter.span);
  out << " name=";
  appendEscaped(out, parameter.name);
  out << " kind=" << static_cast<unsigned>(parameter.kind) << " type=";
  if (parameter.type)
    appendId(out, *parameter.type);
  else
    out << "none";
  out << ')';
}

void appendTypePayload(std::ostringstream &out, const HirTypePayload &payload) {
  std::visit(
      Overloaded{
          [&](const HirPrimitiveType &value) {
            out << "(primitive " << static_cast<unsigned>(value.kind) << ')';
          },
          [&](const HirNamedType &value) {
            out << "(named "; appendId(out, value.declaration); out << ' ';
            appendGenerics(out, value.arguments); out << ')';
          },
          [&](const HirTupleType &value) {
            out << "(tuple";
            for (const auto element : value.elements) {
              out << ' '; appendId(out, element);
            }
            out << ')';
          },
          [&](const HirArrayType &value) {
            out << "(array "; appendId(out, value.element);
            out << ' ' << value.length << ')';
          },
          [&](const HirSliceType &value) {
            out << "(slice "; appendId(out, value.element);
            out << " mut=" << value.mutableSlice << ')';
          },
          [&](const HirReferenceType &value) {
            out << "(reference " << static_cast<unsigned>(value.access) << ' ';
            appendId(out, value.referent); out << ')';
          },
          [&](const HirFunctionType &value) {
            out << "(function-type (parameters";
            for (const auto parameter : value.parameters) {
              out << ' '; appendId(out, parameter);
            }
            out << ") result="; appendId(out, value.result);
            out << " variadic=" << value.variadic
                << " return-mode=" << static_cast<unsigned>(value.returnMode)
                << " explicit-from=" << value.hasExplicitFrom
                << " (from";
            for (const auto &source : value.returnSources) {
              out << " (source";
              if (source.self) out << " self";
              if (source.parameter) out << " parameter=" << *source.parameter;
              for (const auto &segment : source.fields)
                out << " field=" << segment.declarationIndex << ':' << segment.name;
              out << ')';
            }
            out << "))";
          },
          [&](const HirInferredType &value) {
            out << "(inferred " << value.variable << ')';
          }},
      payload);
}

void appendPatternPayload(std::ostringstream &out,
                          const HirPatternPayload &payload) {
  const auto appendField = [&](const HirPatternField &field) {
    out << "(pattern-field "; appendSpan(out, field.span); out << " name=";
    appendEscaped(out, field.name);
    out << " index=" << field.declarationIndex << " pattern=";
    appendId(out, field.pattern); out << " shorthand=" << field.shorthand << ')';
  };
  std::visit(
      Overloaded{
          [&](const HirWildcardPattern &) { out << "(wildcard)"; },
          [&](const HirBindingPattern &value) {
            out << "(binding "; appendEscaped(out, value.name);
            out << " mode=" << static_cast<unsigned>(value.mode) << " sub=";
            if (value.subpattern) appendId(out, *value.subpattern); else out << "none";
            out << " local=";
            if (value.local) out << *value.local; else out << "none";
            out << ')';
          },
          [&](const HirLiteralPattern &value) {
            out << "(literal-pattern "; appendLiteral(out, value.literal); out << ')';
          },
          [&](const HirTuplePattern &value) {
            out << "(tuple-pattern (elements";
            for (const auto element : value.elements) { out << ' '; appendId(out, element); }
            out << ") rest=";
            if (value.restIndex) out << *value.restIndex; else out << "none";
            out << ')';
          },
          [&](const HirStructPattern &value) {
            out << "(struct-pattern declaration="; appendId(out, value.declaration);
            out << ' '; appendGenerics(out, value.arguments); out << " (fields";
            for (const auto &field : value.fields) { out << ' '; appendField(field); }
            out << ") rest=" << value.hasRest << ')';
          },
          [&](const HirVariantPattern &value) {
            out << "(variant-pattern variant="; appendId(out, value.variant);
            out << ' '; appendGenerics(out, value.arguments);
            out << " (positional";
            for (const auto item : value.positional) { out << ' '; appendId(out, item); }
            out << ") (fields";
            for (const auto &field : value.fields) { out << ' '; appendField(field); }
            out << "))";
          },
          [&](const HirRangePattern &value) {
            out << "(range-pattern "; appendLiteral(out, value.lower); out << ' ';
            appendLiteral(out, value.upper); out << " inclusive=" << value.inclusive << ')';
          },
          [&](const HirOrPattern &value) {
            out << "(or-pattern";
            for (const auto alternative : value.alternatives) { out << ' '; appendId(out, alternative); }
            out << ')';
          }},
      payload);
}

void appendExpressionPayload(std::ostringstream &out,
                             const HirExpressionPayload &payload) {
  std::visit(
      Overloaded{
          [&](const HirLiteralExpression &value) {
            out << "(literal-expression "; appendLiteral(out, value.literal); out << ')';
          },
          [&](const HirLocalExpression &value) { out << "(local " << value.local << ')'; },
          [&](const HirDeclarationExpression &value) {
            out << "(declaration-expression "; appendId(out, value.declaration);
            out << ' '; appendGenerics(out, value.arguments); out << ')';
          },
          [&](const HirUnaryExpression &value) {
            out << "(unary " << static_cast<unsigned>(value.operation) << ' ';
            appendId(out, value.operand); out << ')';
          },
          [&](const HirBinaryExpression &value) {
            out << "(binary " << static_cast<unsigned>(value.operation) << ' ';
            appendId(out, value.left); out << ' '; appendId(out, value.right); out << ')';
          },
          [&](const HirAssignmentExpression &value) {
            out << "(assignment " << static_cast<unsigned>(value.operation) << ' ';
            appendId(out, value.target); out << ' '; appendId(out, value.value); out << ')';
          },
          [&](const HirCallExpression &value) {
            out << "(call ";
            std::visit(
                Overloaded{
                    [&](const HirDirectCallTarget &target) {
                      out << "(direct "; appendId(out, target.function); out << ')';
                    },
                    [&](const HirIndirectCallTarget &target) {
                      out << "(indirect "; appendId(out, target.callee); out << ')';
                    },
                    [&](const HirConstructorCallTarget &target) {
                      out << "(constructor "; appendId(out, target.declaration);
                      out << " variant=";
                      if (target.enumVariantIndex)
                        out << *target.enumVariantIndex;
                      else
                        out << "none";
                      out << ')';
                    },
                    [&](const HirBuiltinCallTarget &target) {
                      out << "(builtin " << static_cast<unsigned>(target.builtin) << ')';
                    }},
                value.target);
            out << ' '; appendGenerics(out, value.genericArguments); out << " (arguments";
            for (const auto argument : value.arguments) { out << ' '; appendId(out, argument); }
            out << "))";
          },
          [&](const HirFieldExpression &value) {
            out << "(field base="; appendId(out, value.base); out << " name=";
            appendEscaped(out, value.name); out << " index=" << value.declarationIndex << ')';
          },
          [&](const HirIndexExpression &value) {
            out << "(index "; appendId(out, value.base); out << ' ';
            appendId(out, value.index); out << ')';
          },
          [&](const HirTupleExpression &value) {
            out << "(tuple-expression";
            for (const auto element : value.elements) { out << ' '; appendId(out, element); }
            out << ')';
          },
          [&](const HirBorrowExpression &value) {
            out << "(borrow " << static_cast<unsigned>(value.access) << ' ';
            appendId(out, value.value); out << ')';
          },
          [&](const HirCastExpression &value) {
            out << "(cast "; appendId(out, value.value); out << ' ';
            appendId(out, value.target); out << ')';
          },
          [&](const HirBlockExpression &value) {
            out << "(block "; appendId(out, value.body); out << ')';
          },
          [&](const HirIfExpression &value) {
            out << "(if condition="; appendId(out, value.condition); out << " then=";
            appendId(out, value.thenBody); out << " else=";
            if (value.elseBody) appendId(out, *value.elseBody); else out << "none";
            out << ')';
          },
          [&](const HirMatchExpression &value) {
            out << "(match scrutinee="; appendId(out, value.scrutinee); out << " (arms";
            for (const auto &arm : value.arms) {
              out << " (arm "; appendSpan(out, arm.span); out << " pattern=";
              appendId(out, arm.pattern); out << " guard=";
              if (arm.guard) appendId(out, *arm.guard); else out << "none";
              out << " body="; appendId(out, arm.body); out << ')';
            }
            out << "))";
          },
          [&](const HirControlExpression &value) {
            out << "(control ";
            std::visit(
                Overloaded{
                    [&](const std::monostate &) { out << "return"; },
                    [&](const HirWhileExpression &control) {
                      out << "(while condition="; appendId(out, control.condition);
                      out << " body="; appendId(out, control.body); out << ')';
                    },
                    [&](const HirForExpression &control) {
                      out << "(for item="; appendId(out, control.itemPattern);
                      out << " iterator="; appendId(out, control.iterator.iteratorPattern);
                      out << " init="; appendId(out, control.iterator.initialize);
                      out << " has-next="; appendId(out, control.iterator.hasNext);
                      out << " next="; appendId(out, control.iterator.next);
                      out << " body="; appendId(out, control.body); out << ')';
                    },
                    [&](const HirTryExpression &control) {
                      out << "(try source="; appendId(out, control.source);
                      out << " condition="; appendId(out, control.isSuccess);
                      out << " success-body="; appendId(out, control.success.body);
                      out << ')';
                    },
                    [&](const HirBreakExpression &) { out << "break"; },
                    [&](const HirContinueExpression &) { out << "continue"; }},
                value.control);
            out << " value=";
            if (value.value) appendId(out, *value.value); else out << "none";
            out << " mutable-borrow=" << value.mutableBorrowReturn << ')';
          },
          [&](const HirAwaitExpression &value) {
            out << "(await "; appendId(out, value.value); out << ')';
          }},
      payload);
}

void appendFieldDeclaration(std::ostringstream &out,
                            const HirFieldDeclaration &field) {
  out << "(field-declaration "; appendSpan(out, field.span); out << " name=";
  appendEscaped(out, field.name); out << " type="; appendId(out, field.type);
  out << " index=" << field.index << ')';
}

void appendDeclarationPayload(std::ostringstream &out,
                              const HirDeclarationPayload &payload) {
  std::visit(
      Overloaded{
          [&](const HirFunctionDeclaration &value) {
            out << "(function-declaration "; appendId(out, value.function); out << ')';
          },
          [&](const HirStructDeclaration &value) {
            out << "(struct (generic-parameters";
            for (const auto &parameter : value.genericParameters) { out << ' '; appendGenericParameter(out, parameter); }
            out << ") (fields";
            for (const auto &field : value.fields) { out << ' '; appendFieldDeclaration(out, field); }
            out << ") view=" << static_cast<unsigned>(value.viewKind)
                << " copy=" << value.isCopy
                << " role=" << static_cast<unsigned>(value.builtinRole)
                << " auto-project=" << value.autoProjectValue << ')';
          },
          [&](const HirEnumDeclaration &value) {
            out << "(enum (generic-parameters";
            for (const auto &parameter : value.genericParameters) { out << ' '; appendGenericParameter(out, parameter); }
            out << ") (variants";
            for (const auto &variant : value.variants) {
              out << " (variant "; appendSpan(out, variant.span); out << " name=";
              appendEscaped(out, variant.name); out << " discriminant=" << variant.discriminant << " (fields";
              for (const auto &field : variant.fields) { out << ' '; appendFieldDeclaration(out, field); }
              out << "))";
            }
            out << ") copy=" << value.isCopy << ')';
          },
          [&](const HirConstDeclaration &value) {
            out << "(const type="; appendId(out, value.type); out << " initializer=";
            appendId(out, value.initializer); out << ')';
          },
          [&](const HirTypeAliasDeclaration &value) {
            out << "(type-alias (generic-parameters";
            for (const auto &parameter : value.genericParameters) { out << ' '; appendGenericParameter(out, parameter); }
            out << ") target="; appendId(out, value.target); out << ')';
          },
          [&](const HirImportDeclaration &value) {
            out << "(use ";
            appendPath(out, value.path);
            out << ')';
          }},
      payload);
}

void appendRvalue(std::ostringstream &out, const MirRvalue &rvalue) {
  std::visit(
      Overloaded{
          [&](const MirUseRvalue &value) { out << "(use "; appendOperand(out, value.operand); out << ')'; },
          [&](const MirUnaryRvalue &value) {
            out << "(unary " << static_cast<unsigned>(value.operation) << ' ';
            appendOperand(out, value.operand); out << ')';
          },
          [&](const MirBinaryRvalue &value) {
            out << "(binary " << static_cast<unsigned>(value.operation) << ' ';
            appendOperand(out, value.left); out << ' '; appendOperand(out, value.right); out << ')';
          },
          [&](const MirBorrowRvalue &value) {
            out << "(borrow " << static_cast<unsigned>(value.access) << ' ';
            appendPlace(out, value.place); out << ')';
          },
          [&](const MirAggregateRvalue &value) {
            out << "(aggregate " << static_cast<unsigned>(value.kind) << " declaration=";
            if (value.declaration) appendId(out, *value.declaration); else out << "none";
            out << " variant=";
            if (value.enumVariant)
              out << value.enumVariant->variantIndex << ':'
                  << value.enumVariant->discriminant;
            else
              out << "none";
            out << ' '; appendGenerics(out, value.genericArguments); out << " (fields";
            for (const auto &field : value.fields) { out << ' '; appendOperand(out, field); }
            out << "))";
          },
          [&](const MirCastRvalue &value) {
            out << "(cast "; appendOperand(out, value.operand); out << " type=";
            appendId(out, value.target); out << ')';
          },
          [&](const MirLenRvalue &value) { out << "(len "; appendPlace(out, value.place); out << ')'; },
          [&](const MirDiscriminantRvalue &value) { out << "(discriminant "; appendPlace(out, value.place); out << ')'; }},
      rvalue);
}

void appendStatement(std::ostringstream &out, const MirStatement &statement) {
  out << "(statement "; appendSpan(out, statement.span); out << ' ';
  std::visit(
      Overloaded{
          [&](const MirAssignStatement &value) {
            out << "(assign "; appendPlace(out, value.destination); out << ' ';
            appendRvalue(out, value.value); out << ')';
          },
          [&](const MirStorageLiveStatement &value) { out << "(storage-live "; appendId(out, value.local); out << ')'; },
          [&](const MirStorageDeadStatement &value) { out << "(storage-dead "; appendId(out, value.local); out << ')'; },
          [&](const MirSetDropFlagStatement &value) {
            out << "(set-drop-flag "; appendId(out, value.flag); out << ' ' << value.value << ')';
          },
          [&](const MirDeinitStatement &value) { out << "(deinit "; appendPlace(out, value.place); out << ')'; },
          [&](const MirSuspendStatement &value) {
            out << "(suspend " << static_cast<unsigned>(value.kind) << ')';
          }},
      statement.payload);
  out << ')';
}

void appendTerminator(std::ostringstream &out,
                      const MirTerminator &terminator) {
  out << "(terminator "; appendSpan(out, terminator.span); out << ' ';
  std::visit(
      Overloaded{
          [&](const MirGotoTerminator &value) { out << "(goto "; appendEdge(out, value.target); out << ')'; },
          [&](const MirSwitchIntTerminator &value) {
            out << "(switch-int "; appendOperand(out, value.discriminant); out << " (targets";
            std::vector<const MirSwitchTarget *> targets;
            for (const auto &target : value.targets) targets.push_back(&target);
            std::sort(targets.begin(), targets.end(), [](const auto *left, const auto *right) {
              return constKey(left->value) < constKey(right->value);
            });
            for (const auto *target : targets) {
              out << " (case "; appendConst(out, target->value); out << ' ';
              appendEdge(out, target->target); out << ')';
            }
            out << ") otherwise="; appendEdge(out, value.otherwise); out << ')';
          },
          [&](const MirCallTerminator &value) {
            out << "(call "; appendOperand(out, value.callee); out << " (arguments";
            for (const auto &argument : value.arguments) { out << ' '; appendOperand(out, argument); }
            out << ") destination=";
            if (value.destination) appendPlace(out, *value.destination); else out << "none";
            out << " next="; appendEdge(out, value.next); out << " cleanup=";
            if (value.cleanup) appendEdge(out, *value.cleanup); else out << "none";
            out << ')';
          },
          [&](const MirReturnTerminator &) { out << "(return)"; },
          [&](const MirDropTerminator &value) {
            out << "(drop "; appendPlace(out, value.place); out << " flag=";
            if (value.flag) appendId(out, *value.flag); else out << "none";
            out << " next="; appendEdge(out, value.next); out << " cleanup=";
            if (value.cleanup) appendEdge(out, *value.cleanup); else out << "none";
            out << ')';
          },
          [&](const MirPanicTerminator &value) {
            out << "(panic "; appendEscaped(out, value.message); out << " cleanup=";
            if (value.cleanup) appendEdge(out, *value.cleanup); else out << "none";
            out << ')';
          },
          [&](const MirUnreachableTerminator &) { out << "(unreachable)"; }},
      terminator.payload);
  out << ')';
}

} // namespace

std::string serializeSemanticIr(const SemanticIrModule &module) {
  std::ostringstream out;
  out << "(semantic-ir version=1\n (hir-module ";
  appendSpan(out, module.hir.span); out << ' '; appendPath(out, module.hir.path);

  out << "\n  (types";
  for (const auto *type : sortedById(module.hir.types, [](const auto &node) { return node.id; })) {
    out << "\n   (type id="; appendId(out, type->id); out << ' ';
    appendSpan(out, type->span); out << ' '; appendTypePayload(out, type->payload); out << ')';
  }
  out << ")\n  (patterns";
  for (const auto *pattern : sortedById(module.hir.patterns, [](const auto &node) { return node.id; })) {
    out << "\n   (pattern id="; appendId(out, pattern->id); out << ' ';
    appendSpan(out, pattern->span); out << " type="; appendId(out, pattern->type);
    out << ' '; appendPatternPayload(out, pattern->payload); out << ')';
  }
  out << ")\n  (expressions";
  for (const auto *expression : sortedById(module.hir.expressions, [](const auto &node) { return node.id; })) {
    out << "\n   (expression id="; appendId(out, expression->id); out << ' ';
    appendSpan(out, expression->span); out << " type="; appendId(out, expression->type);
    out << " access=" << static_cast<unsigned>(expression->access) << ' ';
    appendExpressionPayload(out, expression->payload); out << ')';
  }
  out << ")\n  (bodies";
  for (const auto *body : sortedById(module.hir.bodies, [](const auto &node) { return node.id; })) {
    out << "\n   (body id="; appendId(out, body->id); out << ' '; appendSpan(out, body->span);
    out << " (statements";
    for (const auto &statement : body->statements) {
      out << " (statement "; appendSpan(out, statement.span); out << ' ';
      std::visit(
          Overloaded{
              [&](const HirLetStatement &value) {
                out << "(let pattern="; appendId(out, value.pattern); out << " annotation=";
                if (value.annotation) appendId(out, *value.annotation); else out << "none";
                out << " initializer="; appendId(out, value.initializer); out << ')';
              },
              [&](const HirExpressionStatement &value) {
                out << "(expression-statement "; appendId(out, value.expression);
                out << ')';
              }},
          statement.payload);
      out << ')';
    }
    out << ") tail="; if (body->tail) appendId(out, *body->tail); else out << "none";
    out << ')';
  }
  out << ")\n  (functions";
  for (const auto *function : sortedById(module.hir.functions, [](const auto &node) { return node.id; })) {
    out << "\n   (function id="; appendId(out, function->id); out << ' ';
    appendSpan(out, function->span); out << " name="; appendEscaped(out, function->name);
    out << " (generic-parameters";
    for (const auto &parameter : function->genericParameters) { out << ' '; appendGenericParameter(out, parameter); }
    out << ") (parameters";
    for (const auto &parameter : function->parameters) {
      out << " (parameter "; appendSpan(out, parameter.span); out << " local=" << parameter.local;
      out << " pattern="; appendId(out, parameter.pattern); out << " type=";
      appendId(out, parameter.type); out << " access=" << static_cast<unsigned>(parameter.access) << ')';
    }
    out << ") return="; appendId(out, function->returnType); out << " body=";
    if (function->body) appendId(out, *function->body); else out << "none";
    out << " abi=" << static_cast<unsigned>(function->abi) << " async=" << function->isAsync
        << " extern=" << function->isExtern << " const=" << function->isConst
        << " return-mode=" << static_cast<unsigned>(function->returnMode)
        << " explicit-from=" << function->hasExplicitFrom
        << " interface-method=" << function->isInterfaceMethod;
    if (function->exportedSymbol) {
      out << " export=";
      appendEscaped(out, *function->exportedSymbol);
    }
    out << " (from";
    for (const auto &source : function->returnSources) {
      out << " (source";
      if (source.self) out << " self";
      if (source.parameter) out << " parameter=" << *source.parameter;
      for (const auto &segment : source.fields)
        out << " field=" << segment.declarationIndex << ':' << segment.name;
      out << ')';
    }
    out << ") (annotations";
    for (const auto &annotation : function->annotations) {
      out << " (annotation " << static_cast<unsigned>(annotation.kind) << ' ';
      appendEscaped(out, annotation.name);
      for (const auto &argument : annotation.arguments) {
        out << ' ';
        appendEscaped(out, argument);
      }
      out << ')';
    }
    out << ')';
  }
  out << ")\n  (declarations";
  for (const auto *declaration : sortedById(module.hir.declarations, [](const auto &node) { return node.id; })) {
    out << "\n   (declaration id="; appendId(out, declaration->id); out << ' ';
    appendSpan(out, declaration->span); out << " name="; appendEscaped(out, declaration->name);
    out << ' '; appendDeclarationPayload(out, declaration->payload); out << ')';
  }
  out << "))";

  out << "\n (mir-module "; appendSpan(out, module.mir.span); out << ' '; appendPath(out, module.mir.path);
  std::vector<const MirFunction *> mirFunctions;
  for (const auto &function : module.mir.functions) mirFunctions.push_back(&function);
  std::sort(mirFunctions.begin(), mirFunctions.end(), [](const auto *left, const auto *right) {
    if (left->hirFunction != right->hirFunction) return left->hirFunction.value < right->hirFunction.value;
    return left->name < right->name;
  });
  for (const auto *function : mirFunctions) {
    out << "\n  (mir-function hir="; appendId(out, function->hirFunction); out << ' ';
    appendSpan(out, function->span); out << " name="; appendEscaped(out, function->name);
    out << " entry="; appendId(out, function->entry);
    out << " effects=" << function->facts.effects.bits << " trust=" << static_cast<unsigned>(function->facts.trust);
    out << "\n   (locals";
    for (const auto *local : sortedById(function->locals, [](const auto &node) { return node.id; })) {
      out << "\n    (local id="; appendId(out, local->id); out << ' '; appendSpan(out, local->span);
      out << " name="; appendEscaped(out, local->name); out << " type="; appendId(out, local->type);
      out << " kind=" << static_cast<unsigned>(local->kind) << " ownership=" << static_cast<unsigned>(local->ownership)
          << " mutable=" << local->mutableStorage << " drop-flag=";
      if (local->dropFlag) appendId(out, *local->dropFlag); else out << "none";
      out << ')';
    }
    out << ")\n   (drop-flags";
    for (const auto *flag : sortedById(function->dropFlags, [](const auto &node) { return node.id; })) {
      out << " (drop-flag id="; appendId(out, flag->id); out << ' '; appendSpan(out, flag->span);
      out << " local="; appendId(out, flag->local); out << " initially-set=" << flag->initiallySet << ')';
    }
    out << ")\n   (blocks";
    for (const auto *block : sortedById(function->blocks, [](const auto &node) { return node.id; })) {
      out << "\n    (block id="; appendId(out, block->id); out << ' '; appendSpan(out, block->span);
      out << " cleanup=" << block->isCleanup << " (statements";
      for (const auto &statement : block->statements) { out << ' '; appendStatement(out, statement); }
      out << ") "; appendTerminator(out, block->terminator); out << ')';
    }
    out << ")\n   (ownership-facts";
    std::vector<const MirOwnershipFact *> ownershipFacts;
    for (const auto &fact : function->facts.ownership) ownershipFacts.push_back(&fact);
    std::sort(ownershipFacts.begin(), ownershipFacts.end(), [](const auto *left, const auto *right) {
      return std::tuple{left->local.value, left->block.value, left->statementIndex,
                        static_cast<unsigned>(left->state), left->span.file,
                        left->span.begin.offset, left->span.end.offset} <
             std::tuple{right->local.value, right->block.value, right->statementIndex,
                        static_cast<unsigned>(right->state), right->span.file,
                        right->span.begin.offset, right->span.end.offset};
    });
    for (const auto *fact : ownershipFacts) {
      out << " (ownership "; appendSpan(out, fact->span); out << " local=";
      appendId(out, fact->local); out << " block="; appendId(out, fact->block);
      out << " statement=" << fact->statementIndex << " state=" << static_cast<unsigned>(fact->state) << ')';
    }
    out << ")\n   (move-paths";
    for (const auto *path : sortedById(function->facts.movePaths, [](const auto &node) { return node.id; })) {
      out << " (move-path id="; appendId(out, path->id); out << ' '; appendPlace(out, path->place);
      out << " parent="; if (path->parent) appendId(out, *path->parent); else out << "none"; out << ')';
    }
    out << ")\n   (loans";
    std::vector<const MirLoanFact *> loans;
    for (const auto &loan : function->facts.loans) loans.push_back(&loan);
    std::sort(loans.begin(), loans.end(), [](const auto *left, const auto *right) {
      return std::tuple{left->borrower.value, left->issuedAt.value,
                        left->expiresAt.value, static_cast<unsigned>(left->access),
                        placeKey(left->borrowed), left->span.file,
                        left->span.begin.offset, left->span.end.offset} <
             std::tuple{right->borrower.value, right->issuedAt.value,
                        right->expiresAt.value, static_cast<unsigned>(right->access),
                        placeKey(right->borrowed), right->span.file,
                        right->span.begin.offset, right->span.end.offset};
    });
    for (const auto *loan : loans) {
      out << " (loan "; appendSpan(out, loan->span); out << " borrower=";
      appendId(out, loan->borrower); out << ' '; appendPlace(out, loan->borrowed);
      out << " access=" << static_cast<unsigned>(loan->access) << " issued=";
      appendId(out, loan->issuedAt); out << " expires="; appendId(out, loan->expiresAt); out << ')';
    }
    out << "))";
  }
  out << "))\n)\n";
  return out.str();
}

} // namespace zeno::stage0::semantic
