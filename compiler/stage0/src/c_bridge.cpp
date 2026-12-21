#include "c_bridge.h"

#include <algorithm>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>

namespace zeno::stage0::cbridge {
namespace {

bool isIdentifierStart(char value) {
  return value == '_' || (value >= 'A' && value <= 'Z') ||
         (value >= 'a' && value <= 'z');
}

bool isIdentifierContinue(char value) {
  return isIdentifierStart(value) || (value >= '0' && value <= '9');
}

bool isIdentifier(std::string_view value) {
  if (value.empty() || !isIdentifierStart(value.front()))
    return false;
  return std::all_of(value.begin() + 1, value.end(), isIdentifierContinue);
}

std::string llvmName(std::string_view name) {
  if (isIdentifier(name))
    return "@" + std::string(name);
  std::ostringstream out;
  out << "@\"";
  for (const unsigned char value : name) {
    if (value == '\\' || value == '"' || value < 0x20U || value >= 0x7fU) {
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

std::string scalarName(CBridgeScalar scalar) {
  switch (scalar) {
  case CBridgeScalar::Bool:
    return "Bool";
  case CBridgeScalar::I8:
    return "I8";
  case CBridgeScalar::U8:
    return "U8";
  case CBridgeScalar::I16:
    return "I16";
  case CBridgeScalar::U16:
    return "U16";
  case CBridgeScalar::I32:
    return "I32";
  case CBridgeScalar::U32:
    return "U32";
  case CBridgeScalar::I64:
    return "I64";
  case CBridgeScalar::U64:
    return "U64";
  case CBridgeScalar::ISize:
    return "ISize";
  case CBridgeScalar::USize:
    return "USize";
  case CBridgeScalar::F32:
    return "F32";
  case CBridgeScalar::F64:
    return "F64";
  case CBridgeScalar::CChar:
    return "CChar";
  case CBridgeScalar::RawPointer:
    return "RawPointer";
  }
  return "<invalid-scalar>";
}

std::string typeName(const CBridgeType &type) {
  switch (type.kind) {
  case CBridgeTypeKind::Unit:
    return "Unit";
  case CBridgeTypeKind::Scalar:
    return scalarName(type.scalar);
  case CBridgeTypeKind::Slice:
    return std::string(type.mutableAccess ? "mut Slice<" : "Slice<") +
           (type.arguments.empty() ? "?" : typeName(type.arguments.front())) +
           ">";
  case CBridgeTypeKind::Text:
    return "Text";
  case CBridgeTypeKind::Option:
    return "Option<" +
           (type.arguments.empty() ? std::string("?")
                                   : typeName(type.arguments.front())) +
           ">";
  case CBridgeTypeKind::Result:
    return "Result<" +
           (type.arguments.empty() ? std::string("?")
                                   : typeName(type.arguments.front())) +
           ", " +
           (type.arguments.size() < 2 ? std::string("?")
                                      : typeName(type.arguments[1])) +
           ">";
  case CBridgeTypeKind::Unsupported:
    return type.unsupportedName.empty() ? "<unsupported>"
                                        : type.unsupportedName;
  }
  return "<invalid-type>";
}

std::string sizeType(const CBridgeOptions &options) {
  return options.pointerBitWidth == 32 ? "i32" : "i64";
}

std::string scalarLlvmType(CBridgeScalar scalar,
                           const CBridgeOptions &options) {
  switch (scalar) {
  case CBridgeScalar::Bool:
    return "i1";
  case CBridgeScalar::I8:
  case CBridgeScalar::U8:
  case CBridgeScalar::CChar:
    return "i8";
  case CBridgeScalar::I16:
  case CBridgeScalar::U16:
    return "i16";
  case CBridgeScalar::I32:
  case CBridgeScalar::U32:
    return "i32";
  case CBridgeScalar::I64:
  case CBridgeScalar::U64:
    return "i64";
  case CBridgeScalar::ISize:
  case CBridgeScalar::USize:
    return sizeType(options);
  case CBridgeScalar::F32:
    return "float";
  case CBridgeScalar::F64:
    return "double";
  case CBridgeScalar::RawPointer:
    return "ptr";
  }
  return "void";
}

std::string valueLlvmType(const CBridgeType &type,
                          const CBridgeOptions &options) {
  if (type.kind == CBridgeTypeKind::Scalar)
    return scalarLlvmType(type.scalar, options);
  if (type.kind == CBridgeTypeKind::Slice ||
      type.kind == CBridgeTypeKind::Text)
    return "{ ptr, " + sizeType(options) + " }";
  if (type.kind == CBridgeTypeKind::Unit)
    return "void";
  return "void";
}

bool isBridgeValue(const CBridgeType &type) {
  if (type.kind == CBridgeTypeKind::Scalar ||
      type.kind == CBridgeTypeKind::Text)
    return true;
  return type.kind == CBridgeTypeKind::Slice &&
         type.arguments.size() == 1 &&
         type.arguments.front().kind == CBridgeTypeKind::Scalar;
}

bool validShape(const CBridgeType &type) {
  switch (type.kind) {
  case CBridgeTypeKind::Unit:
  case CBridgeTypeKind::Scalar:
  case CBridgeTypeKind::Text:
    return !type.mutableAccess && type.arguments.empty();
  case CBridgeTypeKind::Slice:
    return type.arguments.size() == 1 && validShape(type.arguments.front());
  case CBridgeTypeKind::Option:
    return !type.mutableAccess && type.arguments.size() == 1 &&
           validShape(type.arguments.front());
  case CBridgeTypeKind::Result:
    return !type.mutableAccess && type.arguments.size() == 2 &&
           validShape(type.arguments[0]) && validShape(type.arguments[1]);
  case CBridgeTypeKind::Unsupported:
    return !type.mutableAccess && type.arguments.empty();
  }
  return false;
}

std::string implementationReturnType(const CBridgeType &type,
                                     const CBridgeOptions &options) {
  if (type.kind == CBridgeTypeKind::Option) {
    return "{ i1, " + valueLlvmType(type.arguments[0], options) + " }";
  }
  if (type.kind == CBridgeTypeKind::Result) {
    return "{ i1, " + valueLlvmType(type.arguments[0], options) + ", " +
           valueLlvmType(type.arguments[1], options) + " }";
  }
  return valueLlvmType(type, options);
}

std::string outputType(const CBridgeType &type, const CBridgeOptions &options) {
  if (type.kind == CBridgeTypeKind::Option)
    return "{ i8, " + valueLlvmType(type.arguments[0], options) + " }";
  return "{ i8, " + valueLlvmType(type.arguments[0], options) + ", " +
         valueLlvmType(type.arguments[1], options) + " }";
}

void addDiagnostic(CBridgeThunkResult &result, CBridgeDiagnosticCode code,
                   std::string subject, std::string message) {
  result.diagnostics.push_back({code, std::move(subject), std::move(message)});
}

void validateTypeShape(CBridgeThunkResult &result, const CBridgeType &type,
                       std::string subject) {
  if (!validShape(type)) {
    addDiagnostic(
        result, CBridgeDiagnosticCode::InvalidTypeShape, std::move(subject),
        "CB0007: malformed structured C bridge type " + typeName(type));
  }
}

std::string join(const std::vector<std::string> &values) {
  std::ostringstream output;
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index != 0)
      output << ", ";
    output << values[index];
  }
  return output.str();
}

struct ParameterLowering {
  std::vector<std::string> externalDeclarations;
  std::string internalArgument;
  std::vector<std::string> instructions;
};

ParameterLowering lowerParameter(const CBridgeParameter &parameter,
                                 std::size_t index,
                                 const CBridgeOptions &options) {
  ParameterLowering lowered;
  const std::string prefix = "%arg" + std::to_string(index);
  if (parameter.type.kind == CBridgeTypeKind::Scalar) {
    const std::string type = valueLlvmType(parameter.type, options);
    lowered.externalDeclarations.push_back(type + " " + prefix);
    lowered.internalArgument = type + " " + prefix;
    return lowered;
  }

  const std::string aggregate = valueLlvmType(parameter.type, options);
  const std::string pointer = prefix + ".ptr";
  const std::string length = prefix + ".len";
  const std::string first = prefix + ".value.0";
  const std::string value = prefix + ".value";
  lowered.externalDeclarations.push_back("ptr " + pointer);
  lowered.externalDeclarations.push_back(sizeType(options) + " " + length);
  lowered.instructions.push_back("  " + first + " = insertvalue " + aggregate +
                                 " undef, ptr " + pointer + ", 0");
  lowered.instructions.push_back("  " + value + " = insertvalue " + aggregate +
                                 " " + first + ", " + sizeType(options) + " " +
                                 length + ", 1");
  lowered.internalArgument = aggregate + " " + value;
  return lowered;
}

void emitTaggedReturn(std::ostringstream &ir, const CBridgeType &resultType,
                      const CBridgeOptions &options) {
  const bool isOption = resultType.kind == CBridgeTypeKind::Option;
  const std::string internal = implementationReturnType(resultType, options);
  const std::string output = outputType(resultType, options);
  ir << "  %tag = extractvalue " << internal << " %call, 0\n";
  ir << "  %tag.c = zext i1 %tag to i8\n";
  ir << "  %tag.out = getelementptr inbounds " << output
     << ", ptr %out_result, i32 0, i32 0\n";
  ir << "  store i8 %tag.c, ptr %tag.out\n";
  ir << "  br i1 %tag, label %tagged.present, label %tagged.absent\n\n";
  ir << "tagged.present:\n";
  ir << "  %present.value = extractvalue " << internal << " %call, 1\n";
  ir << "  %present.out = getelementptr inbounds " << output
     << ", ptr %out_result, i32 0, i32 1\n";
  ir << "  store " << valueLlvmType(resultType.arguments[0], options)
     << " %present.value, ptr %present.out\n";
  ir << "  br label %tagged.done\n\n";
  ir << "tagged.absent:\n";
  if (!isOption) {
    ir << "  %absent.value = extractvalue " << internal << " %call, 2\n";
    ir << "  %absent.out = getelementptr inbounds " << output
       << ", ptr %out_result, i32 0, i32 2\n";
    ir << "  store " << valueLlvmType(resultType.arguments[1], options)
       << " %absent.value, ptr %absent.out\n";
  }
  ir << "  br label %tagged.done\n\n";
  ir << "tagged.done:\n";
  ir << "  ret void\n";
}

} // namespace

CBridgeType CBridgeType::unit() {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Unit;
  return result;
}

CBridgeType CBridgeType::scalarType(CBridgeScalar scalar) {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Scalar;
  result.scalar = scalar;
  return result;
}

CBridgeType CBridgeType::slice(CBridgeType element, bool mutableAccess) {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Slice;
  result.mutableAccess = mutableAccess;
  result.arguments.push_back(std::move(element));
  return result;
}

CBridgeType CBridgeType::text() {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Text;
  return result;
}

CBridgeType CBridgeType::option(CBridgeType payload) {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Option;
  result.arguments.push_back(std::move(payload));
  return result;
}

CBridgeType CBridgeType::result(CBridgeType ok, CBridgeType error) {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Result;
  result.arguments.push_back(std::move(ok));
  result.arguments.push_back(std::move(error));
  return result;
}

CBridgeType CBridgeType::unsupported(std::string name) {
  CBridgeType result;
  result.kind = CBridgeTypeKind::Unsupported;
  result.unsupportedName = std::move(name);
  return result;
}

CBridgeThunkResult generateCBridgeThunk(const CBridgeSignature &signature,
                                        const CBridgeOptions &options) {
  CBridgeThunkResult result;
  if (!isIdentifier(signature.exportedSymbol)) {
    addDiagnostic(result, CBridgeDiagnosticCode::InvalidExportedSymbol,
                  signature.exportedSymbol,
                  "CB0001: exported C symbol must be an identifier");
  }
  if (signature.implementationSymbol.empty()) {
    addDiagnostic(result, CBridgeDiagnosticCode::InvalidImplementationSymbol,
                  signature.implementationSymbol,
                  "CB0002: implementation symbol must not be empty");
  }
  if (!signature.exportedSymbol.empty() &&
      signature.exportedSymbol == signature.implementationSymbol) {
    addDiagnostic(result, CBridgeDiagnosticCode::RecursiveSymbol,
                  signature.exportedSymbol,
                  "CB0003: exported and implementation symbols must differ");
  }
  if (options.pointerBitWidth != 32 && options.pointerBitWidth != 64) {
    addDiagnostic(result, CBridgeDiagnosticCode::UnsupportedTarget,
                  std::to_string(options.pointerBitWidth),
                  "CB0004: C bridge pointer width must be 32 or 64 bits");
  }

  std::unordered_set<std::string> parameterNames;
  for (const auto &parameter : signature.parameters) {
    if (!isIdentifier(parameter.name)) {
      addDiagnostic(result, CBridgeDiagnosticCode::InvalidParameterName,
                    parameter.name,
                    "CB0005: C bridge parameter name must be an identifier");
    } else if (!parameterNames.insert(parameter.name).second) {
      addDiagnostic(
          result, CBridgeDiagnosticCode::DuplicateParameterName, parameter.name,
          "CB0006: duplicate C bridge parameter name " + parameter.name);
    }
    validateTypeShape(result, parameter.type, parameter.name);
    if (validShape(parameter.type) && !isBridgeValue(parameter.type)) {
      addDiagnostic(result, CBridgeDiagnosticCode::UnsupportedParameterType,
                    parameter.name,
                    "CB0008: parameter " + parameter.name +
                        " has non-C-"
                        "compatible bridge type " +
                        typeName(parameter.type));
    }
  }

  validateTypeShape(result, signature.result, "return");
  const bool optionReturn = signature.result.kind == CBridgeTypeKind::Option &&
                            signature.result.arguments.size() == 1 &&
                            isBridgeValue(signature.result.arguments[0]);
  const bool resultReturn = signature.result.kind == CBridgeTypeKind::Result &&
                            signature.result.arguments.size() == 2 &&
                            isBridgeValue(signature.result.arguments[0]) &&
                            isBridgeValue(signature.result.arguments[1]);
  const bool validReturn = signature.result.kind == CBridgeTypeKind::Unit ||
                           isBridgeValue(signature.result) || optionReturn ||
                           resultReturn;
  if (validShape(signature.result) && !validReturn) {
    addDiagnostic(result, CBridgeDiagnosticCode::UnsupportedReturnType,
                  "return",
                  "CB0009: return has non-C-compatible bridge type " +
                      typeName(signature.result));
  }

  if (!result.diagnostics.empty())
    return result;

  std::vector<std::string> externalParameters;
  std::vector<std::string> internalArguments;
  std::vector<std::string> setupInstructions;
  std::vector<std::string> internalParameterTypes;
  for (std::size_t index = 0; index < signature.parameters.size(); ++index) {
    const auto lowered =
        lowerParameter(signature.parameters[index], index, options);
    externalParameters.insert(externalParameters.end(),
                              lowered.externalDeclarations.begin(),
                              lowered.externalDeclarations.end());
    internalArguments.push_back(lowered.internalArgument);
    setupInstructions.insert(setupInstructions.end(),
                             lowered.instructions.begin(),
                             lowered.instructions.end());
    internalParameterTypes.push_back(
        valueLlvmType(signature.parameters[index].type, options));
  }

  const bool tagged = signature.result.kind == CBridgeTypeKind::Option ||
                      signature.result.kind == CBridgeTypeKind::Result;
  if (tagged)
    externalParameters.push_back("ptr %out_result");
  const std::string internalReturn =
      implementationReturnType(signature.result, options);
  const std::string externalReturn = tagged ? "void" : internalReturn;

  std::ostringstream ir;
  ir << "; Zeno structured C bridge thunk, LLVM 21 compatible\n";
  if (options.emitImplementationDeclaration) {
    ir << "declare " << internalReturn << " "
       << llvmName(signature.implementationSymbol) << "("
       << join(internalParameterTypes) << ")\n\n";
  }
  ir << "define " << externalReturn << " @" << signature.exportedSymbol << "("
     << join(externalParameters) << ") {\n";
  ir << "entry:\n";
  for (const auto &instruction : setupInstructions)
    ir << instruction << "\n";
  if (signature.result.kind == CBridgeTypeKind::Unit) {
    ir << "  call void " << llvmName(signature.implementationSymbol) << "("
       << join(internalArguments) << ")\n";
    ir << "  ret void\n";
  } else {
    ir << "  %call = call " << internalReturn << " "
       << llvmName(signature.implementationSymbol) << "("
       << join(internalArguments) << ")\n";
    if (tagged)
      emitTaggedReturn(ir, signature.result, options);
    else
      ir << "  ret " << externalReturn << " %call\n";
  }
  ir << "}\n";
  result.llvmIr = ir.str();
  return result;
}

namespace {

using semantic::HirAbi;
using semantic::HirArrayType;
using semantic::HirDeclaration;
using semantic::HirEnumDeclaration;
using semantic::HirFunction;
using semantic::HirFunctionDeclaration;
using semantic::HirGenericArgument;
using semantic::HirInferredType;
using semantic::HirNamedType;
using semantic::HirPrimitiveKind;
using semantic::HirPrimitiveType;
using semantic::HirReferenceType;
using semantic::HirSliceType;
using semantic::HirStructDeclaration;
using semantic::HirType;
using semantic::HirTypeAliasDeclaration;
using semantic::HirTypeGenericArgument;
using semantic::HirTypeId;
using semantic::MirFunction;
using semantic::SemanticIrModule;

std::string leafName(std::string_view name) {
  const std::size_t separator = name.rfind("::");
  std::string result(
      separator == std::string_view::npos ? name : name.substr(separator + 2));
  if (const std::size_t mono = result.find("$mono$");
      mono != std::string::npos) {
    result.resize(mono);
  }
  return result;
}

const HirDeclaration *declarationFor(const SemanticIrModule &module,
                                     const HirFunction &function) {
  const auto found = std::find_if(
      module.hir.declarations.begin(), module.hir.declarations.end(),
      [&](const HirDeclaration &declaration) {
        const auto *payload =
            std::get_if<HirFunctionDeclaration>(&declaration.payload);
        return payload != nullptr && payload->function == function.id;
      });
  return found == module.hir.declarations.end() ? nullptr : &*found;
}

const HirDeclaration *findDeclaration(const SemanticIrModule &module,
                                      semantic::HirDeclarationId id) {
  const auto found = std::find_if(
      module.hir.declarations.begin(), module.hir.declarations.end(),
      [id](const HirDeclaration &declaration) { return declaration.id == id; });
  return found == module.hir.declarations.end() ? nullptr : &*found;
}

const HirType *findType(const SemanticIrModule &module, HirTypeId id) {
  const auto found =
      std::find_if(module.hir.types.begin(), module.hir.types.end(),
                   [id](const HirType &type) { return type.id == id; });
  return found == module.hir.types.end() ? nullptr : &*found;
}

const MirFunction *implementationFor(const SemanticIrModule &module,
                                     const HirFunction &function) {
  const auto found =
      std::find_if(module.mir.functions.begin(), module.mir.functions.end(),
                   [&](const MirFunction &implementation) {
                     return implementation.hirFunction == function.id;
                   });
  return found == module.mir.functions.end() ? nullptr : &*found;
}

std::vector<HirTypeId>
typeArguments(const std::vector<HirGenericArgument> &arguments) {
  std::vector<HirTypeId> result;
  result.reserve(arguments.size());
  for (const auto &argument : arguments) {
    const auto *type = std::get_if<HirTypeGenericArgument>(&argument);
    if (type == nullptr)
      return {};
    result.push_back(type->type);
  }
  return result;
}

class SemanticTypeLowerer {
public:
  explicit SemanticTypeLowerer(const SemanticIrModule &module)
      : module_(module) {}

  std::optional<CBridgeType> lower(HirTypeId id) {
    if (!active_.insert(id.value).second)
      return std::nullopt;
    const HirType *type = findType(module_, id);
    const auto result =
        type == nullptr ? std::optional<CBridgeType>{} : lower(*type);
    active_.erase(id.value);
    return result;
  }

private:
  std::optional<CBridgeType> lower(const HirType &type) {
    if (const auto *primitive = std::get_if<HirPrimitiveType>(&type.payload)) {
      switch (primitive->kind) {
      case HirPrimitiveKind::Unit:
        return CBridgeType::unit();
      case HirPrimitiveKind::Bool:
        return CBridgeType::scalarType(CBridgeScalar::Bool);
      case HirPrimitiveKind::I8:
        return CBridgeType::scalarType(CBridgeScalar::I8);
      case HirPrimitiveKind::I16:
        return CBridgeType::scalarType(CBridgeScalar::I16);
      case HirPrimitiveKind::I32:
        return CBridgeType::scalarType(CBridgeScalar::I32);
      case HirPrimitiveKind::I64:
        return CBridgeType::scalarType(CBridgeScalar::I64);
      case HirPrimitiveKind::U8:
        return CBridgeType::scalarType(CBridgeScalar::U8);
      case HirPrimitiveKind::U16:
        return CBridgeType::scalarType(CBridgeScalar::U16);
      case HirPrimitiveKind::U32:
        return CBridgeType::scalarType(CBridgeScalar::U32);
      case HirPrimitiveKind::U64:
        return CBridgeType::scalarType(CBridgeScalar::U64);
      case HirPrimitiveKind::F32:
        return CBridgeType::scalarType(CBridgeScalar::F32);
      case HirPrimitiveKind::F64:
        return CBridgeType::scalarType(CBridgeScalar::F64);
      case HirPrimitiveKind::Char:
      case HirPrimitiveKind::I128:
      case HirPrimitiveKind::U128:
      case HirPrimitiveKind::String:
      case HirPrimitiveKind::Never:
        return std::nullopt;
      }
    }
    if (const auto *slice = std::get_if<HirSliceType>(&type.payload)) {
      auto element = lower(slice->element);
      if (!element)
        return std::nullopt;
      return CBridgeType::slice(std::move(*element));
    }
    if (const auto *reference = std::get_if<HirReferenceType>(&type.payload)) {
      const HirType *referent = findType(module_, reference->referent);
      const auto *slice = referent == nullptr
                              ? nullptr
                              : std::get_if<HirSliceType>(&referent->payload);
      if (slice == nullptr)
        return CBridgeType::scalarType(CBridgeScalar::RawPointer);
      auto element = lower(slice->element);
      if (!element)
        return std::nullopt;
      const bool mutableAccess =
          reference->access == semantic::AccessMode::BorrowMutable ||
          reference->access == semantic::AccessMode::ReadWrite ||
          reference->access == semantic::AccessMode::Write;
      return CBridgeType::slice(std::move(*element), mutableAccess);
    }
    if (const auto *named = std::get_if<HirNamedType>(&type.payload))
      return lowerNamed(*named);
    if (const auto *inferred = std::get_if<HirInferredType>(&type.payload)) {
      static_cast<void>(inferred);
      return std::nullopt;
    }
    if (std::holds_alternative<HirArrayType>(type.payload))
      return std::nullopt;
    return std::nullopt;
  }

  std::optional<CBridgeType> lowerNamed(const HirNamedType &named) {
    const HirDeclaration *declaration =
        findDeclaration(module_, named.declaration);
    if (declaration == nullptr)
      return std::nullopt;
    const std::string name = leafName(declaration->name);
    const auto arguments = typeArguments(named.arguments);
    if (!named.arguments.empty() && arguments.size() != named.arguments.size())
      return std::nullopt;

    if (name == "ISize" && arguments.empty())
      return CBridgeType::scalarType(CBridgeScalar::ISize);
    if (name == "USize" && arguments.empty())
      return CBridgeType::scalarType(CBridgeScalar::USize);
    if (name == "CChar" && arguments.empty())
      return CBridgeType::scalarType(CBridgeScalar::CChar);
    if (name == "RawPointer")
      return arguments.size() <= 1 ? std::optional(CBridgeType::scalarType(
                                         CBridgeScalar::RawPointer))
                                   : std::nullopt;
    if (name == "Bytes" && arguments.empty())
      return CBridgeType::slice(CBridgeType::scalarType(CBridgeScalar::U8));
    if (name == "Text" && arguments.empty())
      return CBridgeType::text();
    if (name == "Slice" && arguments.size() == 1) {
      auto element = lower(arguments.front());
      return element
                 ? std::optional(CBridgeType::slice(std::move(*element)))
                 : std::nullopt;
    }
    if (name == "Option" && arguments.size() == 1) {
      auto payload = lower(arguments.front());
      return payload ? std::optional(CBridgeType::option(std::move(*payload)))
                     : std::nullopt;
    }
    if (name == "Result" && arguments.size() == 2) {
      auto ok = lower(arguments[0]);
      auto error = lower(arguments[1]);
      return ok && error ? std::optional(CBridgeType::result(std::move(*ok),
                                                             std::move(*error)))
                         : std::nullopt;
    }
    if (!arguments.empty())
      return std::nullopt;

    if (const auto *alias =
            std::get_if<HirTypeAliasDeclaration>(&declaration->payload)) {
      if (!alias->genericParameters.empty())
        return std::nullopt;
      return lower(alias->target);
    }
    if (name == "Option")
      return lowerMonomorphicOption(*declaration);
    if (name == "Result")
      return lowerMonomorphicResult(*declaration);
    if (name == "Slice")
      return lowerMonomorphicSlice(*declaration);
    return std::nullopt;
  }

  std::optional<CBridgeType>
  lowerMonomorphicOption(const HirDeclaration &declaration) {
    const auto *enumeration =
        std::get_if<HirEnumDeclaration>(&declaration.payload);
    if (enumeration == nullptr || !enumeration->genericParameters.empty() ||
        enumeration->variants.size() != 2)
      return std::nullopt;
    const auto some = std::find_if(
        enumeration->variants.begin(), enumeration->variants.end(),
        [](const auto &variant) { return leafName(variant.name) == "Some"; });
    const auto none = std::find_if(
        enumeration->variants.begin(), enumeration->variants.end(),
        [](const auto &variant) { return leafName(variant.name) == "None"; });
    if (some == enumeration->variants.end() ||
        none == enumeration->variants.end() || some->fields.size() != 1 ||
        !none->fields.empty())
      return std::nullopt;
    auto payload = lower(some->fields.front().type);
    return payload ? std::optional(CBridgeType::option(std::move(*payload)))
                   : std::nullopt;
  }

  std::optional<CBridgeType>
  lowerMonomorphicResult(const HirDeclaration &declaration) {
    const auto *enumeration =
        std::get_if<HirEnumDeclaration>(&declaration.payload);
    if (enumeration == nullptr || !enumeration->genericParameters.empty() ||
        enumeration->variants.size() != 2)
      return std::nullopt;
    const auto ok = std::find_if(
        enumeration->variants.begin(), enumeration->variants.end(),
        [](const auto &variant) { return leafName(variant.name) == "Ok"; });
    const auto error = std::find_if(
        enumeration->variants.begin(), enumeration->variants.end(),
        [](const auto &variant) { return leafName(variant.name) == "Err"; });
    if (ok == enumeration->variants.end() ||
        error == enumeration->variants.end() || ok->fields.size() != 1 ||
        error->fields.size() != 1)
      return std::nullopt;
    auto okType = lower(ok->fields.front().type);
    auto errorType = lower(error->fields.front().type);
    return okType && errorType ? std::optional(CBridgeType::result(
                                     std::move(*okType), std::move(*errorType)))
                               : std::nullopt;
  }

  std::optional<CBridgeType>
  lowerMonomorphicSlice(const HirDeclaration &declaration) {
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration.payload);
    if (structure == nullptr || !structure->genericParameters.empty())
      return std::nullopt;
    const auto data =
        std::find_if(structure->fields.begin(), structure->fields.end(),
                     [](const auto &field) {
                       const std::string name = leafName(field.name);
                       return name == "data" || name == "ptr";
                     });
    if (data == structure->fields.end())
      return std::nullopt;
    const HirType *pointer = findType(module_, data->type);
    const auto *named = pointer == nullptr
                            ? nullptr
                            : std::get_if<HirNamedType>(&pointer->payload);
    if (named == nullptr)
      return std::nullopt;
    const HirDeclaration *pointerDeclaration =
        findDeclaration(module_, named->declaration);
    const auto arguments = typeArguments(named->arguments);
    if (pointerDeclaration == nullptr ||
        leafName(pointerDeclaration->name) != "RawPointer" ||
        arguments.size() != 1)
      return std::nullopt;
    auto element = lower(arguments.front());
    return element ? std::optional(CBridgeType::slice(std::move(*element)))
                   : std::nullopt;
  }

  const SemanticIrModule &module_;
  std::unordered_set<std::uint32_t> active_;
};

bool identityBridgeType(const CBridgeType &type) {
  return type.kind == CBridgeTypeKind::Unit ||
         type.kind == CBridgeTypeKind::Scalar;
}

void appendModuleDiagnostic(CBridgeModuleResult &result,
                            CBridgeDiagnosticCode code, std::string subject,
                            std::string message) {
  result.diagnostics.push_back({code, std::move(subject), std::move(message)});
}

} // namespace

CBridgeModuleResult
generateCBridgeThunks(const semantic::SemanticIrModule &module,
                      const CBridgeOptions &options) {
  CBridgeModuleResult result;
  if (options.pointerBitWidth != 32 && options.pointerBitWidth != 64) {
    appendModuleDiagnostic(
        result, CBridgeDiagnosticCode::UnsupportedTarget,
        std::to_string(options.pointerBitWidth),
        "CB0004: C bridge pointer width must be 32 or 64 bits");
    return result;
  }
  SemanticTypeLowerer types(module);
  std::vector<const semantic::HirFunction *> functions;
  for (const auto &function : module.hir.functions) {
    if (function.abi == semantic::HirAbi::BridgeC && !function.isExtern)
      functions.push_back(&function);
  }
  std::sort(functions.begin(), functions.end(),
            [](const auto *left, const auto *right) {
              return left->id.value < right->id.value;
            });

  std::unordered_set<std::string> exports;
  std::vector<std::string> thunks;
  for (const auto *function : functions) {
    const std::string subject = function->name;
    if (declarationFor(module, *function) == nullptr) {
      appendModuleDiagnostic(
          result, CBridgeDiagnosticCode::MissingSemanticDeclaration, subject,
          "CB0010: C ABI function has no semantic declaration");
      continue;
    }
    if (function->body == std::nullopt ||
        implementationFor(module, *function) == nullptr) {
      appendModuleDiagnostic(
          result, CBridgeDiagnosticCode::MissingSemanticImplementation, subject,
          "CB0011: C ABI export has no MIR implementation");
      continue;
    }
    if (!function->genericParameters.empty()) {
      appendModuleDiagnostic(
          result, CBridgeDiagnosticCode::GenericSemanticFunction, subject,
          "CB0012: generic C ABI function reached bridge lowering before "
          "monomorphization");
      continue;
    }

    CBridgeSignature signature;
    signature.implementationSymbol = function->name;
    if (!function->exportedSymbol || !isIdentifier(*function->exportedSymbol)) {
      appendModuleDiagnostic(
          result, CBridgeDiagnosticCode::InvalidExportedSymbol, subject,
          "CB0001: @Abi(BridgeC) requires a valid @Export symbol");
      continue;
    }
    signature.exportedSymbol = *function->exportedSymbol;
    bool supported = true;
    for (std::size_t index = 0; index < function->parameters.size(); ++index) {
      auto type = types.lower(function->parameters[index].type);
      if (!type) {
        appendModuleDiagnostic(
            result, CBridgeDiagnosticCode::UnsupportedSemanticType,
            subject + ":arg" + std::to_string(index),
            "CB0013: C ABI parameter has no stable structured bridge "
            "lowering");
        supported = false;
        continue;
      }
      if (type->kind == CBridgeTypeKind::Slice) {
        const auto access = function->parameters[index].access;
        type->mutableAccess = access == semantic::AccessMode::BorrowMutable ||
                              access == semantic::AccessMode::ReadWrite ||
                              access == semantic::AccessMode::Write;
      }
      signature.parameters.push_back(
          {"arg" + std::to_string(index), std::move(*type)});
    }
    auto returnType = types.lower(function->returnType);
    if (!returnType) {
      appendModuleDiagnostic(
          result, CBridgeDiagnosticCode::UnsupportedSemanticType,
          subject + ":return",
          "CB0014: C ABI return type has no stable structured bridge "
          "lowering");
      supported = false;
    } else {
      signature.result = std::move(*returnType);
    }
    if (!supported)
      continue;
    if (!exports.insert(signature.exportedSymbol).second) {
      appendModuleDiagnostic(
          result, CBridgeDiagnosticCode::DuplicateSemanticExport,
          signature.exportedSymbol,
          "CB0015: multiple C ABI functions resolve to the same export");
      continue;
    }

    const bool identity =
        std::all_of(signature.parameters.begin(), signature.parameters.end(),
                    [](const CBridgeParameter &parameter) {
                      return identityBridgeType(parameter.type);
                    }) &&
        identityBridgeType(signature.result);
    if (signature.implementationSymbol == signature.exportedSymbol &&
        identity) {
      continue;
    }

    CBridgeOptions mergeOptions = options;
    mergeOptions.emitImplementationDeclaration = false;
    auto thunk = generateCBridgeThunk(signature, mergeOptions);
    if (!thunk.accepted()) {
      result.diagnostics.insert(result.diagnostics.end(),
                                thunk.diagnostics.begin(),
                                thunk.diagnostics.end());
      continue;
    }
    thunks.push_back(std::move(thunk.llvmIr));
  }

  if (!result.diagnostics.empty())
    return result;
  std::ostringstream ir;
  for (const auto &thunk : thunks)
    ir << '\n' << thunk;
  result.llvmIr = ir.str();
  result.thunkCount = thunks.size();
  return result;
}

} // namespace zeno::stage0::cbridge
