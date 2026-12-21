#include "llvm_lowering.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

struct Value {
  HirTypeId type;
  std::string llvmType;
  std::string expression;
};

struct PlaceValue {
  HirTypeId type;
  std::string llvmType;
  std::string pointer;
  std::optional<HirDeclarationId> enumDeclaration;
  std::optional<std::uint32_t> enumVariantIndex;
};

bool isIdentifierStart(unsigned char value) {
  return std::isalpha(value) != 0 || value == '-' || value == '$' ||
         value == '.' || value == '_';
}

bool isIdentifierContinue(unsigned char value) {
  return isIdentifierStart(value) || std::isdigit(value) != 0;
}

std::string llvmName(std::string_view name) {
  if (!name.empty() && isIdentifierStart(static_cast<unsigned char>(name[0])) &&
      std::all_of(name.begin() + 1, name.end(), [](unsigned char value) {
        return isIdentifierContinue(value);
      }))
    return "@" + std::string(name);

  std::ostringstream out;
  out << "@\"";
  for (const unsigned char value : name) {
    if (value == '\\' || value == '"') {
      out << '\\' << std::uppercase << std::hex << std::setw(2)
          << std::setfill('0') << static_cast<unsigned>(value)
          << std::nouppercase << std::dec << std::setfill(' ');
    } else if (value < 0x20U || value >= 0x7fU) {
      out << '\\' << std::uppercase << std::hex << std::setw(2)
          << std::setfill('0') << static_cast<unsigned>(value)
          << std::nouppercase << std::dec << std::setfill(' ');
    } else {
      out << static_cast<char>(value);
    }
  }
  out << '"';
  return out.str();
}

std::string functionName(const HirFunction &function) {
  // A bridge publishes its own wrapper and calls the internal symbol.
  if (function.abi == HirAbi::C && function.exportedSymbol)
    return llvmName(*function.exportedSymbol);
  return llvmName(function.name);
}

std::string blockName(MirBasicBlockId id) {
  return "bb" + std::to_string(id.value);
}

class ModuleLowerer {
public:
  explicit ModuleLowerer(const SemanticIrModule &module) : module_(module) {}

  LlvmLoweringResult lower() {
    emitTypeDefinitions();
    emitExternalDeclarations();
    for (const auto &function : module_.mir.functions)
      lowerFunction(function);

    LlvmLoweringResult result;
    result.diagnostics = std::move(diagnostics_);
    if (result.diagnostics.empty()) {
      std::ostringstream complete;
      complete << "; Zeno verified semantic MIR, LLVM 21 compatible\n"
               << "source_filename = \"zeno-semantic-mir\"\n\n"
               << typeDefinitions_.str() << declarations_.str()
               << functions_.str();
      result.ir = std::move(complete).str();
    }
    return result;
  }

private:
  const SemanticIrModule &module_;
  std::vector<LlvmLoweringDiagnostic> diagnostics_;
  std::ostringstream typeDefinitions_;
  std::ostringstream declarations_;
  std::ostringstream functions_;
  std::set<std::uint32_t> loweredFunctions_;
  const MirFunction *currentFunction_ = nullptr;
  const HirFunction *currentHirFunction_ = nullptr;
  std::ostringstream *body_ = nullptr;
  std::uint32_t temporary_ = 0;

  void diagnose(LlvmLoweringDiagnosticCode code, const SourceSpan &span,
                std::string message) {
    diagnostics_.push_back(
        {code, span,
         currentFunction_ == nullptr
             ? std::nullopt
             : std::optional<HirFunctionId>{currentFunction_->hirFunction},
         std::move(message)});
  }

  std::string temporary() { return "%v" + std::to_string(temporary_++); }

  const HirType *typeNode(HirTypeId id, const SourceSpan &span) {
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "LLVM lowering could not resolve HIR type " +
                   std::to_string(id.value));
    return type;
  }

  const HirPrimitiveType *primitive(HirTypeId id, const SourceSpan &span) {
    const auto *type = typeNode(id, span);
    return type == nullptr ? nullptr
                           : std::get_if<HirPrimitiveType>(&type->payload);
  }

  bool isUnit(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    return value != nullptr && value->kind == HirPrimitiveKind::Unit;
  }

  bool isNever(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    return value != nullptr && value->kind == HirPrimitiveKind::Never;
  }

  bool isSignedInteger(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    if (value == nullptr)
      return false;
    switch (value->kind) {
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

  bool isInteger(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    if (value == nullptr)
      return false;
    switch (value->kind) {
    case HirPrimitiveKind::Bool:
    case HirPrimitiveKind::Char:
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

  bool isFloat(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    return value != nullptr && (value->kind == HirPrimitiveKind::F32 ||
                                value->kind == HirPrimitiveKind::F64);
  }

  bool isPointer(HirTypeId id, const SourceSpan &span) {
    const auto *type = typeNode(id, span);
    return type != nullptr &&
           (std::holds_alternative<HirReferenceType>(type->payload) ||
            std::holds_alternative<HirFunctionType>(type->payload));
  }

  const HirEnumDeclaration *enumDeclaration(HirTypeId id,
                                             const SourceSpan &span) {
    const auto *type = typeNode(id, span);
    const auto *named =
        type == nullptr ? nullptr : std::get_if<HirNamedType>(&type->payload);
    const auto *declaration =
        named == nullptr ? nullptr : module_.hir.find(named->declaration);
    return declaration == nullptr
               ? nullptr
               : std::get_if<HirEnumDeclaration>(&declaration->payload);
  }

  std::uint64_t storageWords(HirTypeId id, const SourceSpan &span,
                             std::set<std::uint32_t> &active) {
    const auto *type = typeNode(id, span);
    if (type == nullptr)
      return 1;
    if (!active.insert(id.value).second) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
               "recursive by-value aggregate has no finite LLVM layout");
      return 1;
    }
    const auto finish = [&](std::uint64_t words) {
      active.erase(id.value);
      return words;
    };
    return std::visit(
        Overloaded{
            [&](const HirPrimitiveType &primitive) {
              return finish(primitive.kind == HirPrimitiveKind::Unit ? 0 : 1);
            },
            [&](const HirNamedType &named) {
              if (!named.arguments.empty()) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "generic aggregate reached LLVM layout");
                return finish(std::uint64_t{1});
              }
              const auto *declaration = module_.hir.find(named.declaration);
              if (declaration == nullptr)
                return finish(std::uint64_t{1});
              if (const auto *structure =
                      std::get_if<HirStructDeclaration>(
                          &declaration->payload)) {
                std::uint64_t words = 0;
                for (const auto &field : structure->fields)
                  words += storageWords(field.type, field.span, active);
                return finish(std::max<std::uint64_t>(words, 1));
              }
              if (const auto *enumeration =
                      std::get_if<HirEnumDeclaration>(
                          &declaration->payload)) {
                std::uint64_t payloadWords = 0;
                for (const auto &variant : enumeration->variants) {
                  std::uint64_t variantWords = 0;
                  for (const auto &field : variant.fields)
                    variantWords += storageWords(field.type, field.span, active);
                  payloadWords = std::max(payloadWords, variantWords);
                }
                return finish(1 + payloadWords);
              }
              return finish(std::uint64_t{1});
            },
            [&](const HirTupleType &tuple) {
              std::uint64_t words = 0;
              for (const auto element : tuple.elements)
                words += storageWords(element, span, active);
              return finish(std::max<std::uint64_t>(words, 1));
            },
            [&](const HirArrayType &array) {
              const auto element = storageWords(array.element, span, active);
              if (array.length != 0 &&
                  element > std::numeric_limits<std::uint64_t>::max() /
                                array.length) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "array layout exceeds stage0 addressable storage");
                return finish(std::uint64_t{1});
              }
              return finish(std::max<std::uint64_t>(element * array.length, 1));
            },
            [&](const HirSliceType &) { return finish(std::uint64_t{1}); },
            [&](const HirReferenceType &) { return finish(std::uint64_t{1}); },
            [&](const HirFunctionType &) { return finish(std::uint64_t{1}); },
            [&](const HirInferredType &) { return finish(std::uint64_t{1}); }},
        type->payload);
  }

  std::uint64_t enumPayloadWords(const HirEnumDeclaration &enumeration,
                                 const SourceSpan &span) {
    std::uint64_t result = 0;
    for (const auto &variant : enumeration.variants) {
      std::uint64_t words = 0;
      std::set<std::uint32_t> active;
      for (const auto &field : variant.fields)
        words += storageWords(field.type, field.span.valid() ? field.span : span,
                              active);
      result = std::max(result, words);
    }
    return result;
  }

  static std::vector<HirFieldDeclaration>
  orderedFields(const HirEnumVariantDeclaration &variant) {
    auto fields = variant.fields;
    std::sort(fields.begin(), fields.end(),
              [](const auto &left, const auto &right) {
                return left.index < right.index;
              });
    return fields;
  }

  std::string variantPayloadType(const HirEnumVariantDeclaration &variant,
                                 const SourceSpan &span) {
    const auto fields = orderedFields(variant);
    std::ostringstream out;
    out << "{ ";
    for (std::size_t index = 0; index < fields.size(); ++index) {
      if (fields[index].index != index)
        diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                 fields[index].span,
                 "enum variant field indexes must be contiguous from zero");
      if (index != 0)
        out << ", ";
      out << llvmType(fields[index].type, span);
    }
    out << " }";
    return out.str();
  }

  unsigned integerWidth(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    if (value == nullptr)
      return 0;
    switch (value->kind) {
    case HirPrimitiveKind::Bool:
      return 1;
    case HirPrimitiveKind::I8:
    case HirPrimitiveKind::U8:
      return 8;
    case HirPrimitiveKind::I16:
    case HirPrimitiveKind::U16:
      return 16;
    case HirPrimitiveKind::Char:
    case HirPrimitiveKind::I32:
    case HirPrimitiveKind::U32:
      return 32;
    case HirPrimitiveKind::I64:
    case HirPrimitiveKind::U64:
      return 64;
    case HirPrimitiveKind::I128:
    case HirPrimitiveKind::U128:
      return 128;
    default:
      return 0;
    }
  }

  std::string llvmType(HirTypeId id, const SourceSpan &span,
                       bool functionResult = false) {
    const auto *type = typeNode(id, span);
    if (type == nullptr)
      return "i8";
    return std::visit(
        Overloaded{
            [&](const HirPrimitiveType &value) -> std::string {
              switch (value.kind) {
              case HirPrimitiveKind::Unit:
                return functionResult ? "void" : "{}";
              case HirPrimitiveKind::Bool:
                return "i1";
              case HirPrimitiveKind::Char:
                return "i32";
              case HirPrimitiveKind::I8:
              case HirPrimitiveKind::U8:
                return "i8";
              case HirPrimitiveKind::I16:
              case HirPrimitiveKind::U16:
                return "i16";
              case HirPrimitiveKind::I32:
              case HirPrimitiveKind::U32:
                return "i32";
              case HirPrimitiveKind::I64:
              case HirPrimitiveKind::U64:
                return "i64";
              case HirPrimitiveKind::I128:
              case HirPrimitiveKind::U128:
                return "i128";
              case HirPrimitiveKind::F32:
                return "float";
              case HirPrimitiveKind::F64:
                return "double";
              case HirPrimitiveKind::Never:
                if (functionResult)
                  return "void";
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "Never cannot be materialized in a MIR local");
                return "i8";
              case HirPrimitiveKind::String:
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "String has no stage0 LLVM ABI representation");
                return "i8";
              }
              return "i8";
            },
            [&](const HirNamedType &value) -> std::string {
              const auto *declaration = module_.hir.find(value.declaration);
              const auto *structure =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirStructDeclaration>(
                            &declaration->payload);
              const auto *enumeration =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirEnumDeclaration>(
                            &declaration->payload);
              if (structure == nullptr && enumeration == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "named type has no struct or enum LLVM layout");
                return "i8";
              }
              const bool generic =
                  (structure != nullptr &&
                   !structure->genericParameters.empty()) ||
                  (enumeration != nullptr &&
                   !enumeration->genericParameters.empty());
              if (generic ||
                  !value.arguments.empty()) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "generic aggregate layout requires monomorphized field "
                         "types in semantic MIR");
                return "i8";
              }
              return "%type." + std::to_string(id.value);
            },
            [&](const HirTupleType &value) -> std::string {
              std::ostringstream out;
              out << "{ ";
              for (std::size_t index = 0; index < value.elements.size();
                   ++index) {
                if (index != 0)
                  out << ", ";
                out << llvmType(value.elements[index], span);
              }
              out << " }";
              return out.str();
            },
            [&](const HirArrayType &value) -> std::string {
              return "[" + std::to_string(value.length) + " x " +
                     llvmType(value.element, span) + "]";
            },
            [&](const HirSliceType &) -> std::string {
              diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                       "slice ABI is not represented in semantic MIR");
              return "i8";
            },
            [](const HirReferenceType &) -> std::string { return "ptr"; },
            [](const HirFunctionType &) -> std::string { return "ptr"; },
            [&](const HirInferredType &) -> std::string {
              diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                       "inferred HIR type reached verified LLVM lowering");
              return "i8";
            }},
        type->payload);
  }

  void emitTypeDefinitions() {
    for (const auto &type : module_.hir.types) {
      const auto *named = std::get_if<HirNamedType>(&type.payload);
      if (named == nullptr)
        continue;
      const auto *declaration = module_.hir.find(named->declaration);
      if (declaration == nullptr)
        continue;
      const auto *structure =
          std::get_if<HirStructDeclaration>(&declaration->payload);
      const auto *enumeration =
          std::get_if<HirEnumDeclaration>(&declaration->payload);
      if ((structure == nullptr && enumeration == nullptr) ||
          (structure != nullptr && !structure->genericParameters.empty()) ||
          (enumeration != nullptr &&
           !enumeration->genericParameters.empty()) ||
          !named->arguments.empty()) {
        continue;
      }
      typeDefinitions_ << "%type." << type.id.value << " = type { ";
      if (structure != nullptr) {
        auto fields = structure->fields;
        std::sort(fields.begin(), fields.end(),
                  [](const auto &left, const auto &right) {
                    return left.index < right.index;
                  });
        for (std::size_t index = 0; index < fields.size(); ++index) {
          if (fields[index].index != index)
            diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                     fields[index].span,
                     "struct field indexes must be contiguous from zero for "
                     "LLVM layout");
          if (index != 0)
            typeDefinitions_ << ", ";
          typeDefinitions_ << llvmType(fields[index].type, fields[index].span);
        }
      } else {
        typeDefinitions_ << "i32";
        const auto payloadWords = enumPayloadWords(*enumeration, type.span);
        if (payloadWords != 0)
          typeDefinitions_ << ", [" << payloadWords << " x i128]";
      }
      typeDefinitions_ << " }\n";
    }
    if (!module_.hir.types.empty())
      typeDefinitions_ << '\n';
  }

  std::string functionSignature(const HirFunction &function, bool withNames) {
    std::ostringstream out;
    out << llvmType(function.returnType, function.span, true) << ' '
        << functionName(function) << '(';
    for (std::size_t index = 0; index < function.parameters.size(); ++index) {
      if (index != 0)
        out << ", ";
      out << llvmType(function.parameters[index].type,
                      function.parameters[index].span);
      if (withNames)
        out << " %arg" << index;
    }
    out << ')';
    return out.str();
  }

  void validateFunctionInterface(const HirFunction &function) {
    if (!function.genericParameters.empty())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "generic function reached LLVM lowering before "
               "monomorphization");
    if (function.isAsync)
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "async function requires coroutine ABI lowering before LLVM");
    if (function.parameters.size() > 0 &&
        std::any_of(function.parameters.begin(), function.parameters.end(),
                    [](const HirParameter &parameter) {
                      return parameter.access == AccessMode::BorrowMutable;
                    })) {
      // Mutable borrow is represented by ptr. No unproved LLVM attributes are
      // attached here.
    }
    (void)llvmType(function.returnType, function.span, true);
    for (const auto &parameter : function.parameters)
      (void)llvmType(parameter.type, parameter.span);
  }

  void emitExternalDeclarations() {
    for (const auto &function : module_.mir.functions)
      loweredFunctions_.insert(function.hirFunction.value);
    for (const auto &function : module_.hir.functions) {
      currentHirFunction_ = &function;
      validateFunctionInterface(function);
      if (function.isExtern && !loweredFunctions_.contains(function.id.value))
        declarations_ << "declare " << functionSignature(function, false)
                      << "\n";
    }
    if (!module_.hir.functions.empty())
      declarations_ << '\n';
    currentHirFunction_ = nullptr;
  }

  const MirLocal *local(MirLocalId id, const SourceSpan &span) {
    const auto *value = currentFunction_->find(id);
    if (value == nullptr)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "MIR local disappeared after verification");
    return value;
  }

  HirTypeId projectedFieldType(HirTypeId aggregate, std::uint32_t index,
                               const SourceSpan &span) {
    const auto *type = typeNode(aggregate, span);
    if (type == nullptr)
      return {};
    return std::visit(
        Overloaded{
            [&](const HirTupleType &tuple) -> HirTypeId {
              if (index < tuple.elements.size())
                return tuple.elements[index];
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "tuple field projection is out of range");
              return {};
            },
            [&](const HirNamedType &named) -> HirTypeId {
              const auto *declaration = module_.hir.find(named.declaration);
              const auto *structure = declaration == nullptr
                                          ? nullptr
                                          : std::get_if<HirStructDeclaration>(
                                                &declaration->payload);
              if (structure != nullptr) {
                const auto field = std::find_if(
                    structure->fields.begin(), structure->fields.end(),
                    [&](const HirFieldDeclaration &candidate) {
                      return candidate.index == index;
                    });
                if (field != structure->fields.end())
                  return field->type;
              }
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "named aggregate field projection is unavailable");
              return {};
            },
            [&](const HirArrayType &array) -> HirTypeId {
              if (index < array.length)
                return array.element;
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "array element projection is out of range");
              return {};
            },
            [&](const auto &) -> HirTypeId {
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "field projection requires tuple or struct storage");
              return {};
            }},
        type->payload);
  }

  PlaceValue lowerPlace(const MirPlace &place) {
    const auto *base = local(place.local, place.span);
    if (base == nullptr)
      return {{}, "i8", "null"};
    PlaceValue result{base->type, llvmType(base->type, place.span),
                      "%local." + std::to_string(place.local.value)};
    for (const auto &projection : place.projections) {
      std::visit(
          Overloaded{
              [&](const MirDerefProjection &) {
                const auto *node = typeNode(result.type, place.span);
                const auto *reference =
                    node == nullptr
                        ? nullptr
                        : std::get_if<HirReferenceType>(&node->payload);
                if (reference == nullptr) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "deref projection requires a reference type");
                  return;
                }
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = load ptr, ptr "
                       << result.pointer << "\n";
                result.type = reference->referent;
                result.llvmType = llvmType(result.type, place.span);
                result.pointer = pointer;
              },
              [&](const MirFieldProjection &field) {
                HirTypeId projected;
                std::string aggregateType = result.llvmType;
                if (result.enumDeclaration && result.enumVariantIndex) {
                  const auto *declaration =
                      module_.hir.find(*result.enumDeclaration);
                  const auto *enumeration =
                      declaration == nullptr
                          ? nullptr
                          : std::get_if<HirEnumDeclaration>(
                                &declaration->payload);
                  if (enumeration == nullptr ||
                      *result.enumVariantIndex >=
                          enumeration->variants.size()) {
                    diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                             place.span,
                             "downcast variant is unavailable during field "
                             "projection");
                  } else {
                    const auto &variant =
                        enumeration->variants[*result.enumVariantIndex];
                    const auto fields = orderedFields(variant);
                    const auto candidate = std::find_if(
                        fields.begin(), fields.end(), [&](const auto &item) {
                          return item.index == field.index;
                        });
                    if (candidate != fields.end())
                      projected = candidate->type;
                    else
                      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                               place.span,
                               "enum payload field projection is out of range");
                    aggregateType = variantPayloadType(variant, place.span);
                  }
                } else {
                  projected =
                      projectedFieldType(result.type, field.index, place.span);
                }
                if (projected.valid() && projected != field.type)
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "field projection type disagrees with aggregate "
                           "layout");
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << aggregateType << ", ptr " << result.pointer
                       << ", i32 0, i32 " << field.index << "\n";
                result.type = field.type;
                result.llvmType = llvmType(field.type, place.span);
                result.pointer = pointer;
                result.enumDeclaration.reset();
                result.enumVariantIndex.reset();
              },
              [&](const MirIndexProjection &index) {
                const auto *node = typeNode(result.type, place.span);
                const auto *array =
                    node == nullptr ? nullptr
                                    : std::get_if<HirArrayType>(&node->payload);
                const auto *indexLocal = local(index.index, place.span);
                if (array == nullptr || indexLocal == nullptr ||
                    !isInteger(indexLocal->type, place.span)) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "index projection requires an array and integer "
                           "index local");
                  return;
                }
                const std::string loadedIndex = temporary();
                const std::string indexType =
                    llvmType(indexLocal->type, place.span);
                *body_ << "  " << loadedIndex << " = load " << indexType
                       << ", ptr %local." << index.index.value << "\n";
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << result.llvmType << ", ptr " << result.pointer
                       << ", i32 0, " << indexType << ' ' << loadedIndex
                       << "\n";
                result.type = array->element;
                result.llvmType = llvmType(result.type, place.span);
                result.pointer = pointer;
              },
              [&](const MirConstantIndexProjection &index) {
                const auto *node = typeNode(result.type, place.span);
                const auto *array =
                    node == nullptr ? nullptr
                                    : std::get_if<HirArrayType>(&node->payload);
                if (array == nullptr) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "constant index projection requires an array");
                  return;
                }
                if (index.minimumLength > array->length ||
                    index.offset >= array->length) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "constant index projection exceeds array layout");
                  return;
                }
                const std::uint64_t offset =
                    index.fromEnd ? array->length - index.offset - 1
                                  : index.offset;
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << result.llvmType << ", ptr " << result.pointer
                       << ", i32 0, i64 " << offset << "\n";
                result.type = array->element;
                result.llvmType = llvmType(result.type, place.span);
                result.pointer = pointer;
              },
              [&](const MirDowncastProjection &downcast) {
                const auto *type = typeNode(result.type, place.span);
                const auto *named =
                    type == nullptr
                        ? nullptr
                        : std::get_if<HirNamedType>(&type->payload);
                const auto *declaration =
                    named == nullptr
                        ? nullptr
                        : module_.hir.find(named->declaration);
                const auto *enumeration =
                    declaration == nullptr
                        ? nullptr
                        : std::get_if<HirEnumDeclaration>(
                              &declaration->payload);
                if (named == nullptr || enumeration == nullptr ||
                    named->declaration != downcast.variant ||
                    downcast.variantIndex >= enumeration->variants.size()) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "enum downcast disagrees with the named enum "
                           "layout");
                  return;
                }
                if (enumPayloadWords(*enumeration, place.span) == 0) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "payload-free enum cannot be downcast to storage");
                  return;
                }
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << result.llvmType << ", ptr " << result.pointer
                       << ", i32 0, i32 1\n";
                result.pointer = pointer;
                result.enumDeclaration = downcast.variant;
                result.enumVariantIndex = downcast.variantIndex;
              }},
          projection);
    }
    return result;
  }

  std::string constant(const HirLiteral &literal) {
    (void)llvmType(literal.type, literal.span);
    const auto *literalPrimitive = primitive(literal.type, literal.span);
    const auto requirePrimitive = [&](HirPrimitiveKind expected,
                                      std::string_view description) {
      if (literalPrimitive == nullptr || literalPrimitive->kind != expected)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                 std::string(description) +
                     " constant disagrees with its HIR type");
    };
    return std::visit(
        Overloaded{
            [&](const HirUnitValue &) -> std::string {
              requirePrimitive(HirPrimitiveKind::Unit, "Unit");
              return "zeroinitializer";
            },
            [&](const HirNullValue &) -> std::string {
              if (!isPointer(literal.type, literal.span))
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "null literal requires reference or function type");
              return "null";
            },
            [&](bool value) -> std::string {
              requirePrimitive(HirPrimitiveKind::Bool, "Bool");
              return value ? "1" : "0";
            },
            [&](std::int64_t value) -> std::string {
              if (literalPrimitive == nullptr ||
                  !isSignedInteger(literal.type, literal.span))
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "signed integer constant disagrees with its HIR type");
              return std::to_string(value);
            },
            [&](std::uint64_t value) -> std::string {
              if (literalPrimitive == nullptr ||
                  !isInteger(literal.type, literal.span) ||
                  isSignedInteger(literal.type, literal.span) ||
                  literalPrimitive->kind == HirPrimitiveKind::Bool)
                diagnose(
                    LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                    "unsigned integer constant disagrees with its HIR type");
              return std::to_string(value);
            },
            [&](double value) -> std::string {
              if (!isFloat(literal.type, literal.span)) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "floating constant has a non-floating HIR type");
              }
              std::ostringstream out;
              out << std::scientific
                  << std::setprecision(
                         std::numeric_limits<double>::max_digits10)
                  << value;
              return out.str();
            },
            [&](char32_t value) -> std::string {
              requirePrimitive(HirPrimitiveKind::Char, "Char");
              return std::to_string(static_cast<std::uint32_t>(value));
            },
            [&](const std::string &) -> std::string {
              diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                       literal.span,
                       "String constant has no stage0 LLVM ABI representation");
              return "zeroinitializer";
            }},
        literal.value);
  }

  Value lowerOperand(const MirOperand &operand, const SourceSpan &span) {
    return std::visit(
        Overloaded{
            [&](const MirCopyOperand &value) {
              const auto place = lowerPlace(value.place);
              const std::string loaded = temporary();
              *body_ << "  " << loaded << " = load " << place.llvmType
                     << ", ptr " << place.pointer << "\n";
              return Value{place.type, place.llvmType, loaded};
            },
            [&](const MirMoveOperand &value) {
              const auto place = lowerPlace(value.place);
              const std::string loaded = temporary();
              *body_ << "  " << loaded << " = load " << place.llvmType
                     << ", ptr " << place.pointer << "\n";
              return Value{place.type, place.llvmType, loaded};
            },
            [&](const MirConstantOperand &value) {
              return Value{value.literal.type,
                           llvmType(value.literal.type, value.literal.span),
                           constant(value.literal)};
            },
            [&](const MirFunctionOperand &value) {
              const auto *function = module_.hir.find(value.function);
              if (function == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "function operand target is unavailable");
                return Value{{}, "ptr", "null"};
              }
              if (!value.genericArguments.empty())
                diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
                         span,
                         "generic function operand reached LLVM before "
                         "monomorphization");
              return Value{{}, "ptr", functionName(*function)};
            }},
        operand);
  }

  Value lowerUnary(const MirUnaryRvalue &unary, const SourceSpan &span) {
    Value operand = lowerOperand(unary.operand, span);
    const std::string result = temporary();
    switch (unary.operation) {
    case HirUnaryOperator::Negate:
      if (isFloat(operand.type, span))
        *body_ << "  " << result << " = fneg " << operand.llvmType << ' '
               << operand.expression << "\n";
      else if (isInteger(operand.type, span))
        *body_ << "  " << result << " = sub " << operand.llvmType << " 0, "
               << operand.expression << "\n";
      else
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "negation requires an integer or floating operand");
      break;
    case HirUnaryOperator::LogicalNot:
      if (operand.llvmType != "i1")
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "logical not requires Bool");
      *body_ << "  " << result << " = xor i1 " << operand.expression
             << ", true\n";
      break;
    case HirUnaryOperator::BitwiseNot:
      if (!isInteger(operand.type, span))
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "bitwise not requires an integer");
      *body_ << "  " << result << " = xor " << operand.llvmType << ' '
             << operand.expression << ", -1\n";
      break;
    case HirUnaryOperator::Dereference: {
      const auto *node = typeNode(operand.type, span);
      const auto *reference =
          node == nullptr ? nullptr
                          : std::get_if<HirReferenceType>(&node->payload);
      if (reference == nullptr) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "unary dereference requires a reference");
        break;
      }
      const std::string loadedType = llvmType(reference->referent, span);
      *body_ << "  " << result << " = load " << loadedType << ", ptr "
             << operand.expression << "\n";
      return {reference->referent, loadedType, result};
    }
    }
    return {operand.type, operand.llvmType, result};
  }

  Value lowerBinary(const MirBinaryRvalue &binary, const SourceSpan &span) {
    Value left = lowerOperand(binary.left, span);
    Value right = lowerOperand(binary.right, span);
    if (left.type != right.type || left.llvmType != right.llvmType)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "binary operands have different semantic types");
    const bool floating = isFloat(left.type, span);
    const bool integer = isInteger(left.type, span);
    const bool signedInteger = isSignedInteger(left.type, span);
    const std::string result = temporary();
    std::string opcode;
    bool comparison = false;
    switch (binary.operation) {
    case HirBinaryOperator::Add:
      opcode = floating ? "fadd" : "add";
      break;
    case HirBinaryOperator::Subtract:
      opcode = floating ? "fsub" : "sub";
      break;
    case HirBinaryOperator::Multiply:
      opcode = floating ? "fmul" : "mul";
      break;
    case HirBinaryOperator::Divide:
      opcode = floating ? "fdiv" : signedInteger ? "sdiv" : "udiv";
      break;
    case HirBinaryOperator::Remainder:
      opcode = floating ? "frem" : signedInteger ? "srem" : "urem";
      break;
    case HirBinaryOperator::LogicalAnd:
    case HirBinaryOperator::BitAnd:
      opcode = "and";
      break;
    case HirBinaryOperator::LogicalOr:
    case HirBinaryOperator::BitOr:
      opcode = "or";
      break;
    case HirBinaryOperator::BitXor:
      opcode = "xor";
      break;
    case HirBinaryOperator::ShiftLeft:
      opcode = "shl";
      break;
    case HirBinaryOperator::ShiftRight:
      opcode = signedInteger ? "ashr" : "lshr";
      break;
    case HirBinaryOperator::Equal:
      opcode = floating ? "fcmp oeq" : "icmp eq";
      comparison = true;
      break;
    case HirBinaryOperator::NotEqual:
      opcode = floating ? "fcmp une" : "icmp ne";
      comparison = true;
      break;
    case HirBinaryOperator::Less:
      opcode = floating ? "fcmp olt" : signedInteger ? "icmp slt" : "icmp ult";
      comparison = true;
      break;
    case HirBinaryOperator::LessEqual:
      opcode = floating ? "fcmp ole" : signedInteger ? "icmp sle" : "icmp ule";
      comparison = true;
      break;
    case HirBinaryOperator::Greater:
      opcode = floating ? "fcmp ogt" : signedInteger ? "icmp sgt" : "icmp ugt";
      comparison = true;
      break;
    case HirBinaryOperator::GreaterEqual:
      opcode = floating ? "fcmp oge" : signedInteger ? "icmp sge" : "icmp uge";
      comparison = true;
      break;
    }
    if (!floating && !integer && !isPointer(left.type, span))
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "binary operation requires scalar operands");
    if (isPointer(left.type, span) &&
        binary.operation != HirBinaryOperator::Equal &&
        binary.operation != HirBinaryOperator::NotEqual)
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "only equality comparisons are defined for references");
    if ((binary.operation == HirBinaryOperator::LogicalAnd ||
         binary.operation == HirBinaryOperator::LogicalOr) &&
        left.llvmType != "i1")
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "logical binary operation requires Bool operands");
    *body_ << "  " << result << " = " << opcode << ' ' << left.llvmType << ' '
           << left.expression << ", " << right.expression << "\n";
    return {comparison ? boolType(span) : left.type,
            comparison ? "i1" : left.llvmType, result};
  }

  HirTypeId boolType(const SourceSpan &span) {
    const auto found =
        std::find_if(module_.hir.types.begin(), module_.hir.types.end(),
                     [](const HirType &type) {
                       const auto *primitive =
                           std::get_if<HirPrimitiveType>(&type.payload);
                       return primitive != nullptr &&
                              primitive->kind == HirPrimitiveKind::Bool;
                     });
    if (found == module_.hir.types.end()) {
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "comparison result requires a Bool HIR type");
      return {};
    }
    return found->id;
  }

  Value lowerCast(const MirCastRvalue &cast, const SourceSpan &span) {
    Value value = lowerOperand(cast.operand, span);
    const std::string targetType = llvmType(cast.target, span);
    if (value.type == cast.target)
      return {cast.target, targetType, value.expression};
    const std::string result = temporary();
    std::string opcode;
    if (isInteger(value.type, span) && isInteger(cast.target, span)) {
      const unsigned sourceWidth = integerWidth(value.type, span);
      const unsigned targetWidth = integerWidth(cast.target, span);
      if (targetWidth == 1 && sourceWidth != 1) {
        *body_ << "  " << result << " = icmp ne " << value.llvmType << ' '
               << value.expression << ", 0\n";
        return {cast.target, targetType, result};
      }
      if (targetWidth < sourceWidth)
        opcode = "trunc";
      else if (targetWidth > sourceWidth)
        opcode = isSignedInteger(value.type, span) ? "sext" : "zext";
      else
        return {cast.target, targetType, value.expression};
    } else if (isInteger(value.type, span) && isFloat(cast.target, span)) {
      opcode = isSignedInteger(value.type, span) ? "sitofp" : "uitofp";
    } else if (isFloat(value.type, span) && isInteger(cast.target, span)) {
      if (integerWidth(cast.target, span) == 1) {
        *body_ << "  " << result << " = fcmp une " << value.llvmType << ' '
               << value.expression << ", 0.0\n";
        return {cast.target, targetType, result};
      }
      opcode = isSignedInteger(cast.target, span) ? "fptosi" : "fptoui";
    } else if (isFloat(value.type, span) && isFloat(cast.target, span)) {
      opcode = value.llvmType == "double" ? "fptrunc" : "fpext";
    } else if (isPointer(value.type, span) && isInteger(cast.target, span)) {
      opcode = "ptrtoint";
    } else if (isInteger(value.type, span) && isPointer(cast.target, span)) {
      opcode = "inttoptr";
    } else if (isPointer(value.type, span) && isPointer(cast.target, span)) {
      return {cast.target, targetType, value.expression};
    } else {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "cast has no stage0 scalar LLVM lowering");
      return {cast.target, targetType, value.expression};
    }
    *body_ << "  " << result << " = " << opcode << ' ' << value.llvmType << ' '
           << value.expression << " to " << targetType << "\n";
    return {cast.target, targetType, result};
  }

  Value lowerAggregate(const MirAggregateRvalue &aggregate, HirTypeId target,
                       const SourceSpan &span) {
    if (aggregate.kind == MirAggregateKind::EnumVariant) {
      const auto *targetNode = typeNode(target, span);
      const auto *named =
          targetNode == nullptr
              ? nullptr
              : std::get_if<HirNamedType>(&targetNode->payload);
      const auto *declaration =
          named == nullptr ? nullptr : module_.hir.find(named->declaration);
      const auto *enumeration =
          declaration == nullptr
              ? nullptr
              : std::get_if<HirEnumDeclaration>(&declaration->payload);
      if (named == nullptr || enumeration == nullptr ||
          !aggregate.declaration ||
          *aggregate.declaration != named->declaration ||
          !aggregate.enumVariant ||
          aggregate.enumVariant->variantIndex >=
              enumeration->variants.size()) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "enum aggregate identity disagrees with destination layout");
        return {target, llvmType(target, span), "zeroinitializer"};
      }
      if (!aggregate.genericArguments.empty() ||
          !named->arguments.empty() ||
          !enumeration->genericParameters.empty()) {
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "generic enum reached LLVM before monomorphization");
        return {target, llvmType(target, span), "zeroinitializer"};
      }
      const auto &variant =
          enumeration->variants[aggregate.enumVariant->variantIndex];
      if (aggregate.enumVariant->discriminant != variant.discriminant) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "MIR enum discriminant disagrees with HIR variant layout");
      }
      const auto fields = orderedFields(variant);
      if (fields.size() != aggregate.fields.size()) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "enum payload operand count disagrees with variant layout");
      }

      const std::string aggregateType = llvmType(target, span);
      const std::string storage = temporary();
      *body_ << "  " << storage << " = alloca " << aggregateType << "\n";
      *body_ << "  store " << aggregateType << " zeroinitializer, ptr "
             << storage << "\n";
      const std::string tagPointer = temporary();
      *body_ << "  " << tagPointer << " = getelementptr inbounds "
             << aggregateType << ", ptr " << storage << ", i32 0, i32 0\n";
      *body_ << "  store i32 " << variant.discriminant << ", ptr "
             << tagPointer << "\n";

      if (!aggregate.fields.empty()) {
        if (enumPayloadWords(*enumeration, span) == 0) {
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "enum payload has no allocated storage");
        } else {
          const std::string payloadPointer = temporary();
          *body_ << "  " << payloadPointer << " = getelementptr inbounds "
                 << aggregateType << ", ptr " << storage
                 << ", i32 0, i32 1\n";
          const std::string payloadType = variantPayloadType(variant, span);
          for (std::size_t index = 0;
               index < std::min(fields.size(), aggregate.fields.size());
               ++index) {
            Value field = lowerOperand(aggregate.fields[index], span);
            if (field.type != fields[index].type)
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "enum payload field type disagrees with variant layout");
            const std::string fieldPointer = temporary();
            *body_ << "  " << fieldPointer << " = getelementptr inbounds "
                   << payloadType << ", ptr " << payloadPointer
                   << ", i32 0, i32 " << index << "\n";
            *body_ << "  store " << field.llvmType << ' ' << field.expression
                   << ", ptr " << fieldPointer << "\n";
          }
        }
      }
      const std::string loaded = temporary();
      *body_ << "  " << loaded << " = load " << aggregateType << ", ptr "
             << storage << "\n";
      return {target, aggregateType, loaded};
    }
    if (aggregate.kind == MirAggregateKind::Closure) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "closure aggregate requires a finalized runtime layout");
    }
    if (aggregate.enumVariant)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "non-enum aggregate carries a variant identity");
    if (!aggregate.genericArguments.empty())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "generic aggregate reached LLVM before monomorphization");
    const auto *targetNode = typeNode(target, span);
    if (targetNode != nullptr) {
      const bool kindMatches = std::visit(
          Overloaded{[&](const HirTupleType &) {
                       return aggregate.kind == MirAggregateKind::Tuple;
                     },
                     [&](const HirArrayType &) {
                       return aggregate.kind == MirAggregateKind::Array;
                     },
                     [&](const HirNamedType &named) {
                       return aggregate.kind == MirAggregateKind::Struct &&
                              (!aggregate.declaration ||
                               *aggregate.declaration == named.declaration);
                     },
                     [&](const auto &) { return false; }},
          targetNode->payload);
      if (!kindMatches)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "aggregate kind or declaration disagrees with destination "
                 "layout");
    }
    const auto expectedFields = aggregateFieldTypes(target, span);
    if (expectedFields && expectedFields->size() != aggregate.fields.size())
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "aggregate operand count disagrees with destination layout");
    const std::string aggregateType = llvmType(target, span);
    std::string expression = "zeroinitializer";
    for (std::size_t index = 0; index < aggregate.fields.size(); ++index) {
      Value field = lowerOperand(aggregate.fields[index], span);
      const HirTypeId expected =
          expectedFields && index < expectedFields->size()
              ? (*expectedFields)[index]
              : projectedFieldType(target, static_cast<std::uint32_t>(index),
                                   span);
      if (expected.valid() && expected != field.type)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "aggregate field type disagrees with destination layout");
      const std::string inserted = temporary();
      *body_ << "  " << inserted << " = insertvalue " << aggregateType << ' '
             << expression << ", " << field.llvmType << ' ' << field.expression
             << ", " << index << "\n";
      expression = inserted;
    }
    return {target, aggregateType, expression};
  }

  std::optional<std::vector<HirTypeId>>
  aggregateFieldTypes(HirTypeId target, const SourceSpan &span) {
    const auto *node = typeNode(target, span);
    if (node == nullptr)
      return std::nullopt;
    return std::visit(
        Overloaded{[](const HirTupleType &tuple)
                       -> std::optional<std::vector<HirTypeId>> {
                     return tuple.elements;
                   },
                   [](const HirArrayType &array)
                       -> std::optional<std::vector<HirTypeId>> {
                     return std::vector<HirTypeId>(array.length, array.element);
                   },
                   [&](const HirNamedType &named)
                       -> std::optional<std::vector<HirTypeId>> {
                     const auto *declaration =
                         module_.hir.find(named.declaration);
                     const auto *structure =
                         declaration == nullptr
                             ? nullptr
                             : std::get_if<HirStructDeclaration>(
                                   &declaration->payload);
                     if (structure == nullptr)
                       return std::nullopt;
                     auto fields = structure->fields;
                     std::sort(fields.begin(), fields.end(),
                               [](const auto &left, const auto &right) {
                                 return left.index < right.index;
                               });
                     std::vector<HirTypeId> result;
                     result.reserve(fields.size());
                     for (const auto &field : fields)
                       result.push_back(field.type);
                     return result;
                   },
                   [](const auto &) -> std::optional<std::vector<HirTypeId>> {
                     return std::nullopt;
                   }},
        node->payload);
  }

  Value lowerRvalue(const MirRvalue &rvalue, HirTypeId destination,
                    const SourceSpan &span) {
    return std::visit(
        Overloaded{
            [&](const MirUseRvalue &value) {
              return lowerOperand(value.operand, span);
            },
            [&](const MirUnaryRvalue &value) {
              return lowerUnary(value, span);
            },
            [&](const MirBinaryRvalue &value) {
              return lowerBinary(value, span);
            },
            [&](const MirBorrowRvalue &value) {
              const auto place = lowerPlace(value.place);
              return Value{destination, "ptr", place.pointer};
            },
            [&](const MirAggregateRvalue &value) {
              return lowerAggregate(value, destination, span);
            },
            [&](const MirCastRvalue &value) { return lowerCast(value, span); },
            [&](const MirLenRvalue &value) {
              const auto place = lowerPlace(value.place);
              const auto *node = typeNode(place.type, span);
              const auto *array =
                  node == nullptr ? nullptr
                                  : std::get_if<HirArrayType>(&node->payload);
              if (array == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "len rvalue requires an array place");
                return Value{destination, llvmType(destination, span), "0"};
              }
              return Value{destination, llvmType(destination, span),
                           std::to_string(array->length)};
            },
            [&](const MirDiscriminantRvalue &value) {
              const auto place = lowerPlace(value.place);
              if (place.enumDeclaration ||
                  enumDeclaration(place.type, span) == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "discriminant rvalue requires a whole enum place");
                return Value{destination, llvmType(destination, span), "0"};
              }
              if (integerWidth(destination, span) != 32) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "enum discriminant destination must be a 32-bit "
                         "integer");
              }
              const std::string pointer = temporary();
              *body_ << "  " << pointer << " = getelementptr inbounds "
                     << place.llvmType << ", ptr " << place.pointer
                     << ", i32 0, i32 0\n";
              const std::string loaded = temporary();
              *body_ << "  " << loaded << " = load i32, ptr " << pointer
                     << "\n";
              return Value{destination, llvmType(destination, span), loaded};
            }},
        rvalue);
  }

  void lowerStatement(const MirStatement &statement) {
    std::visit(
        Overloaded{[&](const MirAssignStatement &assign) {
                     const auto destination = lowerPlace(assign.destination);
                     Value value = lowerRvalue(assign.value, destination.type,
                                               statement.span);
                     if (value.type != destination.type ||
                         value.llvmType != destination.llvmType)
                       diagnose(
                           LlvmLoweringDiagnosticCode::TypeMismatch,
                           statement.span,
                           "assignment rvalue type disagrees with destination");
                     *body_ << "  store " << destination.llvmType << ' '
                            << value.expression << ", ptr "
                            << destination.pointer << "\n";
                   },
                   [](const MirStorageLiveStatement &) {},
                   [](const MirStorageDeadStatement &) {},
                   [&](const MirSetDropFlagStatement &flag) {
                     *body_ << "  store i1 " << (flag.value ? "true" : "false")
                            << ", ptr %dropflag." << flag.flag.value << "\n";
                   },
                   [&](const MirDeinitStatement &deinit) {
                     // Deinitialization changes MIR ownership state, but emits
                     // no machine operation until drop glue exists.
                     (void)lowerPlace(deinit.place);
                   },
                   [&](const MirSuspendStatement &) {
                     diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation,
                              statement.span,
                              "async suspension state machines are lowered "
                              "after bootstrap (E9001)");
                   }},
        statement.payload);
  }

  struct Callee {
    std::string name;
    const HirFunctionType *indirectType = nullptr;
    const HirFunction *directFunction = nullptr;
  };

  Callee lowerCallee(const MirOperand &operand, const SourceSpan &span) {
    if (const auto *direct = std::get_if<MirFunctionOperand>(&operand)) {
      const auto *function = module_.hir.find(direct->function);
      if (function == nullptr) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "call target function is unavailable");
        return {"null", nullptr, nullptr};
      }
      if (!direct->genericArguments.empty())
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "generic call reached LLVM before monomorphization");
      if (!function->isExtern &&
          !loweredFunctions_.contains(function->id.value))
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "direct call target has neither a MIR body nor an extern "
                 "declaration");
      return {functionName(*function), nullptr, function};
    }
    Value value = lowerOperand(operand, span);
    const auto *node = typeNode(value.type, span);
    const auto *functionType =
        node == nullptr ? nullptr
                        : std::get_if<HirFunctionType>(&node->payload);
    if (functionType == nullptr)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "indirect call operand does not have function type");
    return {value.expression, functionType, nullptr};
  }

  void lowerCall(const MirCallTerminator &call, const SourceSpan &span) {
    if (call.cleanup)
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedUnwind, span,
               "call cleanup needs personality, exception payload, and "
               "resume semantics absent from MirTerminator");
    const Callee callee = lowerCallee(call.callee, span);
    std::vector<HirTypeId> parameterTypes;
    HirTypeId returnType;
    if (callee.directFunction != nullptr) {
      for (const auto &parameter : callee.directFunction->parameters)
        parameterTypes.push_back(parameter.type);
      returnType = callee.directFunction->returnType;
    } else if (callee.indirectType != nullptr) {
      parameterTypes = callee.indirectType->parameters;
      returnType = callee.indirectType->result;
      if (callee.indirectType->variadic)
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "variadic indirect calls do not have a stage0 ABI lowering");
    }
    if (parameterTypes.size() != call.arguments.size())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "call argument count disagrees with function interface");
    std::vector<Value> arguments;
    arguments.reserve(call.arguments.size());
    for (const auto &argument : call.arguments)
      arguments.push_back(lowerOperand(argument, span));
    for (std::size_t index = 0;
         index < std::min(arguments.size(), parameterTypes.size()); ++index) {
      if (arguments[index].type != parameterTypes[index])
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "call argument type disagrees with function interface");
    }
    const std::string resultType = llvmType(returnType, span, true);
    const bool returnsVoid = resultType == "void";
    std::string result;
    if (!returnsVoid)
      result = temporary();
    *body_ << "  ";
    if (!returnsVoid)
      *body_ << result << " = ";
    *body_ << "call " << resultType << ' ' << callee.name << '(';
    for (std::size_t index = 0; index < arguments.size(); ++index) {
      if (index != 0)
        *body_ << ", ";
      *body_ << arguments[index].llvmType << ' ' << arguments[index].expression;
    }
    *body_ << ")\n";
    if (call.destination) {
      const auto destination = lowerPlace(*call.destination);
      if (returnsVoid) {
        if (!isUnit(destination.type, span))
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "void call has a non-Unit destination");
        *body_ << "  store {} zeroinitializer, ptr " << destination.pointer
               << "\n";
      } else {
        if (destination.type != returnType)
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "call destination type disagrees with return type");
        *body_ << "  store " << resultType << ' ' << result << ", ptr "
               << destination.pointer << "\n";
      }
    } else if (!returnsVoid) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "non-void call result has no MIR destination");
    }
    *body_ << "  br label %" << blockName(call.next.target) << "\n";
  }

  std::string switchConstant(const HirConstValue &value,
                             const SourceSpan &span) {
    return std::visit(
        Overloaded{[&](const HirUnitValue &) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "Unit cannot be a switch discriminant");
                     return "0";
                   },
                   [&](const HirNullValue &) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "null cannot be a switch-int case");
                     return "0";
                   },
                   [](bool item) -> std::string { return item ? "1" : "0"; },
                   [](std::int64_t item) -> std::string {
                     return std::to_string(item);
                   },
                   [](std::uint64_t item) -> std::string {
                     return std::to_string(item);
                   },
                   [&](double) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "floating point switch is not switch-int");
                     return "0";
                   },
                   [](char32_t item) -> std::string {
                     return std::to_string(static_cast<std::uint32_t>(item));
                   },
                   [&](const std::string &) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "String cannot be a switch-int case");
                     return "0";
                   }},
        value);
  }

  void lowerTerminator(const MirTerminator &terminator, bool cleanupBlock) {
    std::visit(
        Overloaded{
            [&](const MirGotoTerminator &value) {
              *body_ << "  br label %" << blockName(value.target.target)
                     << "\n";
            },
            [&](const MirSwitchIntTerminator &value) {
              Value discriminant =
                  lowerOperand(value.discriminant, terminator.span);
              if (!isInteger(discriminant.type, terminator.span))
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                         terminator.span,
                         "switch-int discriminant is not an integer scalar");
              *body_ << "  switch " << discriminant.llvmType << ' '
                     << discriminant.expression << ", label %"
                     << blockName(value.otherwise.target) << " [\n";
              for (const auto &target : value.targets)
                *body_ << "    " << discriminant.llvmType << ' '
                       << switchConstant(target.value, terminator.span)
                       << ", label %" << blockName(target.target.target)
                       << "\n";
              *body_ << "  ]\n";
            },
            [&](const MirCallTerminator &value) {
              lowerCall(value, terminator.span);
            },
            [&](const MirReturnTerminator &) {
              if (cleanupBlock)
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedUnwind,
                         terminator.span,
                         "cleanup return cannot preserve an active exception");
              const auto returnLocal = std::find_if(
                  currentFunction_->locals.begin(),
                  currentFunction_->locals.end(), [](const MirLocal &local) {
                    return local.kind == MirLocalKind::Return;
                  });
              if (returnLocal == currentFunction_->locals.end())
                return;
              if (isNever(returnLocal->type, terminator.span)) {
                *body_ << "  unreachable\n";
              } else if (isUnit(returnLocal->type, terminator.span)) {
                *body_ << "  ret void\n";
              } else {
                const std::string type =
                    llvmType(returnLocal->type, terminator.span);
                const std::string result = temporary();
                *body_ << "  " << result << " = load " << type
                       << ", ptr %local." << returnLocal->id.value << "\n"
                       << "  ret " << type << ' ' << result << "\n";
              }
            },
            [&](const MirDropTerminator &value) {
              const auto place = lowerPlace(value.place);
              if (!isTriviallyDroppable(place.type, terminator.span))
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation,
                         terminator.span,
                         "drop glue is absent for this MIR place type");
              *body_ << "  br label %" << blockName(value.next.target) << "\n";
            },
            [&](const MirPanicTerminator &) {
              diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation,
                       terminator.span,
                       "panic terminator lacks a runtime ABI symbol in "
                       "semantic MIR");
              *body_ << "  unreachable\n";
            },
            [&](const MirUnreachableTerminator &) {
              *body_ << "  unreachable\n";
            }},
        terminator.payload);
  }

  bool isTriviallyDroppable(HirTypeId id, const SourceSpan &span,
                            std::set<std::uint32_t> *active = nullptr) {
    std::set<std::uint32_t> owned;
    if (active == nullptr)
      active = &owned;
    if (!active->insert(id.value).second)
      return true;
    const auto *node = typeNode(id, span);
    if (node == nullptr)
      return false;
    const bool result = std::visit(
        Overloaded{
            [](const HirPrimitiveType &value) {
              return value.kind != HirPrimitiveKind::String;
            },
            [&](const HirTupleType &tuple) {
              return std::all_of(tuple.elements.begin(), tuple.elements.end(),
                                 [&](HirTypeId element) {
                                   return isTriviallyDroppable(element, span,
                                                               active);
                                 });
            },
            [&](const HirArrayType &array) {
              return isTriviallyDroppable(array.element, span, active);
            },
            [&](const HirNamedType &named) {
              const auto *declaration = module_.hir.find(named.declaration);
              const auto *structure = declaration == nullptr
                                          ? nullptr
                                          : std::get_if<HirStructDeclaration>(
                                                &declaration->payload);
              return structure != nullptr &&
                     std::all_of(structure->fields.begin(),
                                 structure->fields.end(),
                                 [&](const HirFieldDeclaration &field) {
                                   return isTriviallyDroppable(field.type, span,
                                                               active);
                                 });
            },
            [](const HirReferenceType &) { return true; },
            [](const HirFunctionType &) { return true; },
            [](const HirSliceType &) { return false; },
            [](const HirInferredType &) { return false; }},
        node->payload);
    active->erase(id.value);
    return result;
  }

  void lowerFunction(const MirFunction &function) {
    currentFunction_ = &function;
    currentHirFunction_ = module_.hir.find(function.hirFunction);
    if (currentHirFunction_ == nullptr) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "MIR function has no HIR interface after verification");
      currentFunction_ = nullptr;
      return;
    }
    validateFunctionInterface(*currentHirFunction_);
    if (currentHirFunction_->isExtern) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span, "extern HIR function cannot have a MIR body");
      currentFunction_ = nullptr;
      currentHirFunction_ = nullptr;
      return;
    }
    std::ostringstream functionBody;
    body_ = &functionBody;
    temporary_ = 0;
    functionBody << "define " << functionSignature(*currentHirFunction_, true)
                 << " {\nentry:\n";
    for (const auto &local : function.locals) {
      if (local.kind == MirLocalKind::Return && isNever(local.type, local.span))
        continue;
      functionBody << "  %local." << local.id.value << " = alloca "
                   << llvmType(local.type, local.span) << "\n";
    }
    for (const auto &flag : function.dropFlags)
      functionBody << "  %dropflag." << flag.id.value << " = alloca i1\n"
                   << "  store i1 " << (flag.initiallySet ? "true" : "false")
                   << ", ptr %dropflag." << flag.id.value << "\n";

    std::vector<const MirLocal *> parameters;
    for (const auto &local : function.locals) {
      if (local.kind == MirLocalKind::Parameter)
        parameters.push_back(&local);
    }
    if (parameters.size() != currentHirFunction_->parameters.size())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "MIR parameter locals disagree with HIR function interface");
    for (std::size_t index = 0;
         index <
         std::min(parameters.size(), currentHirFunction_->parameters.size());
         ++index) {
      if (parameters[index]->type !=
          currentHirFunction_->parameters[index].type)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                 parameters[index]->span,
                 "MIR parameter local type disagrees with HIR parameter");
      functionBody << "  store "
                   << llvmType(parameters[index]->type, parameters[index]->span)
                   << " %arg" << index << ", ptr %local."
                   << parameters[index]->id.value << "\n";
    }
    functionBody << "  br label %" << blockName(function.entry) << "\n\n";

    for (const auto &block : function.blocks) {
      functionBody << blockName(block.id) << ":\n";
      for (const auto &statement : block.statements)
        lowerStatement(statement);
      lowerTerminator(block.terminator, block.isCleanup);
      functionBody << '\n';
    }
    functionBody << "}\n\n";
    functions_ << functionBody.str();
    body_ = nullptr;
    currentFunction_ = nullptr;
    currentHirFunction_ = nullptr;
  }
};

} // namespace

LlvmLoweringResult lowerSemanticMirToLlvmIr(const SemanticIrModule &module) {
  const SemanticIrVerification verification = verifySemanticIr(module);
  if (!verification.accepted()) {
    LlvmLoweringResult result;
    result.diagnostics.reserve(verification.issues.size());
    for (const auto &issue : verification.issues) {
      result.diagnostics.push_back(
          {LlvmLoweringDiagnosticCode::SemanticIrRejected, issue.span,
           std::nullopt,
           "semantic IR verification rejected LLVM lowering: " +
               issue.message});
    }
    return result;
  }
  return ModuleLowerer(module).lower();
}

LlvmLoweringResult lowerMirToLlvmIr(const SemanticIrModule &module) {
  return lowerSemanticMirToLlvmIr(module);
}

LlvmLoweringResult lowerMirToLlvmIr(const MirModule &module) {
  LlvmLoweringResult result;
  result.diagnostics.push_back(
      {LlvmLoweringDiagnosticCode::MissingSemanticContext, module.span,
       std::nullopt,
       "bare MirModule cannot be lowered: SemanticIrModule is required for "
       "HIR type layout and accepted verifySemanticIr evidence"});
  return result;
}

} // namespace zeno::stage0::semantic
