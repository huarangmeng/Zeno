#pragma once

#include "typed_ast.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace zeno::stage0 {

enum class StructuredMirType {
  I32,
};

struct StructuredMirI32Constant {
  std::int32_t value = 0;

  auto operator<=>(const StructuredMirI32Constant &) const = default;
};

struct StructuredMirParameter {
  std::string name;

  auto operator<=>(const StructuredMirParameter &) const = default;
};

struct StructuredMirTemporary {
  std::size_t index = 0;

  auto operator<=>(const StructuredMirTemporary &) const = default;
};

struct StructuredMirLocal {
  std::size_t index = 0;
  std::string name;
  bool isMutable = false;

  auto operator<=>(const StructuredMirLocal &) const = default;
};

using StructuredMirOperand =
    std::variant<StructuredMirI32Constant, StructuredMirParameter,
                 StructuredMirTemporary, StructuredMirLocal>;

enum class StructuredMirBinaryOperator {
  Add,
  Subtract,
  Multiply,
  SignedDivide,
};

struct StructuredMirUse {
  StructuredMirOperand operand;

  auto operator<=>(const StructuredMirUse &) const = default;
};

struct StructuredMirBinary {
  StructuredMirBinaryOperator operation = StructuredMirBinaryOperator::Add;
  StructuredMirOperand left;
  StructuredMirOperand right;

  auto operator<=>(const StructuredMirBinary &) const = default;
};

struct StructuredMirDirectCall {
  std::string function;
  std::vector<StructuredMirOperand> arguments;

  auto operator<=>(const StructuredMirDirectCall &) const = default;
};

using StructuredMirRvalue =
    std::variant<StructuredMirUse, StructuredMirBinary,
                 StructuredMirDirectCall>;

struct StructuredMirStatement {
  StructuredMirTemporary destination;
  StructuredMirRvalue value;

  auto operator<=>(const StructuredMirStatement &) const = default;
};

struct StructuredMirLocalBinding {
  StructuredMirLocal local;
  StructuredMirOperand initializer;

  auto operator<=>(const StructuredMirLocalBinding &) const = default;
};

struct StructuredMirLocalAssignment {
  StructuredMirLocal local;
  StructuredMirOperand value;

  auto operator<=>(const StructuredMirLocalAssignment &) const = default;
};

struct StructuredMirLocalCompoundAssignment {
  StructuredMirLocal local;
  StructuredMirBinaryOperator operation = StructuredMirBinaryOperator::Add;
  StructuredMirOperand value;

  auto operator<=>(const StructuredMirLocalCompoundAssignment &) const = default;
};

struct StructuredMirEvaluate {
  StructuredMirOperand value;

  auto operator<=>(const StructuredMirEvaluate &) const = default;
};

using StructuredMirInstruction =
    std::variant<StructuredMirStatement, StructuredMirLocalBinding,
                 StructuredMirLocalAssignment,
                 StructuredMirLocalCompoundAssignment, StructuredMirEvaluate>;

struct StructuredMirReturn {
  StructuredMirOperand value;

  auto operator<=>(const StructuredMirReturn &) const = default;
};

using StructuredMirTerminator = std::variant<StructuredMirReturn>;

struct StructuredMirBasicBlock {
  std::string name;
  std::vector<StructuredMirStatement> statements;
  StructuredMirTerminator terminator;
  std::vector<StructuredMirInstruction> instructions;

  auto operator<=>(const StructuredMirBasicBlock &) const = default;
};

struct StructuredMirFunction {
  std::string name;
  std::vector<StructuredMirParameter> parameters;
  StructuredMirType returnType = StructuredMirType::I32;
  std::vector<StructuredMirBasicBlock> blocks;

  [[nodiscard]] const StructuredMirBasicBlock *entryBlock() const;
  [[nodiscard]] StructuredMirBasicBlock *entryBlock();

  auto operator<=>(const StructuredMirFunction &) const = default;
};

struct StructuredMirModule {
  std::vector<StructuredMirFunction> functions;

  [[nodiscard]] const StructuredMirFunction *
  findFunction(std::string_view name) const;
  [[nodiscard]] StructuredMirFunction *findFunction(std::string_view name);
};

struct StructuredMirLocalBindingInput {
  std::string name;
  ExpressionId initializer;
  bool isMutable = false;

  auto operator<=>(const StructuredMirLocalBindingInput &) const = default;
};

struct StructuredMirAssignmentInput {
  std::string name;
  ExpressionId value;

  auto operator<=>(const StructuredMirAssignmentInput &) const = default;
};

struct StructuredMirCompoundAssignmentInput {
  std::string name;
  StructuredMirBinaryOperator operation = StructuredMirBinaryOperator::Add;
  ExpressionId value;

  auto operator<=>(const StructuredMirCompoundAssignmentInput &) const = default;
};

struct StructuredMirEvaluateInput {
  ExpressionId expression;

  auto operator<=>(const StructuredMirEvaluateInput &) const = default;
};

using StructuredMirBodyStatementInput =
    std::variant<StructuredMirLocalBindingInput, StructuredMirAssignmentInput,
                 StructuredMirCompoundAssignmentInput,
                 StructuredMirEvaluateInput>;

struct StructuredMirFunctionInput {
  std::string name;
  std::vector<std::string> parameters;
  std::string returnType;
  ExpressionId root;
  std::vector<StructuredMirBodyStatementInput> body;

  auto operator<=>(const StructuredMirFunctionInput &) const = default;
};

struct StructuredMirUnsupportedFunction {
  std::string name;
  std::string reason;

  auto operator<=>(const StructuredMirUnsupportedFunction &) const = default;
};

struct StructuredMirLoweringResult {
  StructuredMirModule module;
  std::vector<StructuredMirUnsupportedFunction> unsupported;

  [[nodiscard]] bool accepted() const;
  [[nodiscard]] const StructuredMirUnsupportedFunction *
  findUnsupported(std::string_view name) const;
};

[[nodiscard]] StructuredMirLoweringResult
lowerStructuredMir(const ExpressionGraph &graph,
                   const std::vector<StructuredMirFunctionInput> &functions);

[[nodiscard]] std::vector<std::string>
renderStructuredMir(const StructuredMirModule &module);

[[nodiscard]] std::string
renderStructuredLlvmFunction(const StructuredMirFunction &function);

using MirType = StructuredMirType;
using MirI32Constant = StructuredMirI32Constant;
using MirParameter = StructuredMirParameter;
using MirTemporary = StructuredMirTemporary;
using MirLocal = StructuredMirLocal;
using MirOperand = StructuredMirOperand;
using MirBinaryOperator = StructuredMirBinaryOperator;
using MirUse = StructuredMirUse;
using MirBinary = StructuredMirBinary;
using MirDirectCall = StructuredMirDirectCall;
using MirRvalue = StructuredMirRvalue;
using MirStatement = StructuredMirStatement;
using MirLocalBinding = StructuredMirLocalBinding;
using MirLocalAssignment = StructuredMirLocalAssignment;
using MirLocalCompoundAssignment = StructuredMirLocalCompoundAssignment;
using MirEvaluate = StructuredMirEvaluate;
using MirInstruction = StructuredMirInstruction;
using MirReturn = StructuredMirReturn;
using MirTerminator = StructuredMirTerminator;
using MirBasicBlock = StructuredMirBasicBlock;
using MirFunction = StructuredMirFunction;
using MirModule = StructuredMirModule;
using MirLocalBindingInput = StructuredMirLocalBindingInput;
using MirAssignmentInput = StructuredMirAssignmentInput;
using MirCompoundAssignmentInput = StructuredMirCompoundAssignmentInput;
using MirEvaluateInput = StructuredMirEvaluateInput;
using MirBodyStatementInput = StructuredMirBodyStatementInput;
using MirFunctionInput = StructuredMirFunctionInput;
using MirUnsupportedFunction = StructuredMirUnsupportedFunction;
using MirLoweringResult = StructuredMirLoweringResult;

}
