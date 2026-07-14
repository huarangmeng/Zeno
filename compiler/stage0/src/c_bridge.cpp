#include "c_bridge.h"

#include <algorithm>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <utility>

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
  case CBridgeTypeKind::ArraySlice:
    return std::string(type.mutableAccess ? "mut ArraySlice<" : "ArraySlice<") +
           (type.arguments.empty() ? "?" : typeName(type.arguments.front())) +
           ">";
  case CBridgeTypeKind::StringSlice:
    return "StringSlice";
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
  if (type.kind == CBridgeTypeKind::ArraySlice ||
      type.kind == CBridgeTypeKind::StringSlice)
    return "{ ptr, " + sizeType(options) + " }";
  if (type.kind == CBridgeTypeKind::Unit)
    return "void";
  return "void";
}

bool isBridgeValue(const CBridgeType &type) {
  if (type.kind == CBridgeTypeKind::Scalar ||
      type.kind == CBridgeTypeKind::StringSlice)
    return true;
  return type.kind == CBridgeTypeKind::ArraySlice &&
         type.arguments.size() == 1 &&
         type.arguments.front().kind == CBridgeTypeKind::Scalar;
}

bool validShape(const CBridgeType &type) {
  switch (type.kind) {
  case CBridgeTypeKind::Unit:
  case CBridgeTypeKind::Scalar:
  case CBridgeTypeKind::StringSlice:
    return !type.mutableAccess && type.arguments.empty();
  case CBridgeTypeKind::ArraySlice:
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

CBridgeType CBridgeType::arraySlice(CBridgeType element, bool mutableAccess) {
  CBridgeType result;
  result.kind = CBridgeTypeKind::ArraySlice;
  result.mutableAccess = mutableAccess;
  result.arguments.push_back(std::move(element));
  return result;
}

CBridgeType CBridgeType::stringSlice() {
  CBridgeType result;
  result.kind = CBridgeTypeKind::StringSlice;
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
  if (!isIdentifier(signature.implementationSymbol)) {
    addDiagnostic(result, CBridgeDiagnosticCode::InvalidImplementationSymbol,
                  signature.implementationSymbol,
                  "CB0002: implementation symbol must be an identifier");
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
  ir << "declare " << internalReturn << " @" << signature.implementationSymbol
     << "(" << join(internalParameterTypes) << ")\n\n";
  ir << "define " << externalReturn << " @" << signature.exportedSymbol << "("
     << join(externalParameters) << ") {\n";
  ir << "entry:\n";
  for (const auto &instruction : setupInstructions)
    ir << instruction << "\n";
  if (signature.result.kind == CBridgeTypeKind::Unit) {
    ir << "  call void @" << signature.implementationSymbol << "("
       << join(internalArguments) << ")\n";
    ir << "  ret void\n";
  } else {
    ir << "  %call = call " << internalReturn << " @"
       << signature.implementationSymbol << "(" << join(internalArguments)
       << ")\n";
    if (tagged)
      emitTaggedReturn(ir, signature.result, options);
    else
      ir << "  ret " << externalReturn << " %call\n";
  }
  ir << "}\n";
  result.llvmIr = ir.str();
  return result;
}

} // namespace zeno::stage0::cbridge
