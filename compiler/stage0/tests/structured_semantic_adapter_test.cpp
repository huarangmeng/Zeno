#include "../src/structured_semantic_adapter.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace zeno::stage0;
using namespace zeno::stage0::semantic;
namespace fs = std::filesystem;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

SourceSpan span() {
  return {"structured_semantic_adapter_test.zn", {0, 1, 1}, {8, 1, 9}};
}

StructuredMirStatement binary(std::size_t destination,
                              StructuredMirBinaryOperator operation,
                              StructuredMirOperand left,
                              StructuredMirOperand right) {
  return {StructuredMirTemporary{destination},
          StructuredMirBinary{operation, std::move(left), std::move(right)}};
}

StructuredMirStatement call(std::size_t destination, std::string function,
                            std::vector<StructuredMirOperand> arguments) {
  return {StructuredMirTemporary{destination},
          StructuredMirDirectCall{std::move(function), std::move(arguments)}};
}

StructuredMirBasicBlock returning(std::string name,
                                  StructuredMirOperand value) {
  return {std::move(name), {}, StructuredMirReturn{std::move(value)}, {}};
}

StructuredMirModule executableModule() {
  StructuredMirFunction sum;
  sum.name = "sum";
  sum.parameters = {{"left"}, {"right"}};
  auto sumEntry = returning("entry", StructuredMirTemporary{0});
  sumEntry.statements = {
      binary(0, StructuredMirBinaryOperator::Add,
             StructuredMirParameter{"left"}, StructuredMirParameter{"right"}),
  };
  sumEntry.instructions = {sumEntry.statements.front()};
  sum.blocks = {std::move(sumEntry)};

  StructuredMirFunction main;
  main.name = "main";
  auto entry = returning("entry", StructuredMirTemporary{0});
  entry.statements = {
      binary(0, StructuredMirBinaryOperator::Multiply,
             StructuredMirI32Constant{6}, StructuredMirI32Constant{7}),
  };
  entry.instructions = {entry.statements.front()};
  main.blocks = {
      std::move(entry),
      returning("matched", StructuredMirI32Constant{13}),
      returning("otherwise", StructuredMirI32Constant{99}),
  };

  return {{std::move(sum), std::move(main)}};
}

StructuredMirBasicBlock
blockWithStatements(std::vector<StructuredMirStatement> statements,
                    StructuredMirOperand result) {
  auto block = returning("entry", std::move(result));
  block.statements = std::move(statements);
  for (const auto &statement : block.statements)
    block.instructions.emplace_back(statement);
  return block;
}

StructuredMirModule nestedDirectCallModule() {
  StructuredMirFunction add;
  add.name = "add";
  add.parameters = {{"left"}, {"right"}};
  add.blocks = {blockWithStatements(
      {binary(0, StructuredMirBinaryOperator::Add,
              StructuredMirParameter{"left"}, StructuredMirParameter{"right"})},
      StructuredMirTemporary{0})};

  StructuredMirFunction twice;
  twice.name = "twice";
  twice.parameters = {{"value"}};
  twice.blocks = {blockWithStatements({call(0, "add",
                                            {StructuredMirParameter{"value"},
                                             StructuredMirParameter{"value"}})},
                                      StructuredMirTemporary{0})};

  StructuredMirFunction identity;
  identity.name = "identity";
  identity.parameters = {{"value"}};
  identity.blocks = {
      returning("entry", StructuredMirParameter{"value"}),
  };

  StructuredMirFunction adjust;
  adjust.name = "adjust";
  adjust.parameters = {{"value"}};
  adjust.blocks = {blockWithStatements(
      {call(0, "identity", {StructuredMirParameter{"value"}}),
       call(1, "twice", {StructuredMirTemporary{0}}),
       call(2, "add",
            {StructuredMirTemporary{1}, StructuredMirI32Constant{4}})},
      StructuredMirTemporary{2})};

  StructuredMirFunction main;
  main.name = "main";
  main.blocks = {
      blockWithStatements({call(0, "adjust", {StructuredMirI32Constant{17}})},
                          StructuredMirTemporary{0})};

  return {{std::move(add), std::move(twice), std::move(identity),
           std::move(adjust), std::move(main)}};
}

StructuredSemanticAdapterOptions options() {
  StructuredSemanticAdapterOptions result;
  result.span = span();
  result.modulePath = SymbolPath{{"tests", "structured_adapter"}};
  result.cAbiFunctions = {"main"};
  result.controlFlow = {StructuredSemanticSwitch{
      "main",
      "entry",
      StructuredMirTemporary{0},
      {{42, "matched"}},
      "otherwise",
  }};
  return result;
}

void writeFile(const fs::path &path, std::string_view contents) {
  std::ofstream output(path);
  output << contents;
  if (!output)
    throw TestFailure("failed to write " + path.string());
}

std::string quote(const fs::path &path) {
  std::string result = "'";
  for (const char value : path.string()) {
    if (value == '\'')
      result += "'\\''";
    else
      result += value;
  }
  return result + "'";
}

void testConstantsArithmeticBranchReturnAndRealLlvm() {
  const StructuredVerifiedLlvmResult result =
      lowerStructuredMirToVerifiedLlvm(executableModule(), options());
  if (!result.accepted()) {
    std::string message = "structured MIR adaptation/lowering failed:";
    for (const auto &diagnostic : result.adapterDiagnostics)
      message += "\n- " + diagnostic.message;
    for (const auto &diagnostic : result.llvmDiagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }

  expect(result.module.has_value(), "accepted result must retain semantic IR");
  expect(verifySemanticIr(*result.module).accepted(),
         "adapter output must pass semantic IR verification");
  expect(result.module->mir.functions.size() == 2,
         "both structured functions must become semantic MIR functions");
  const auto &mainMir = result.module->mir.functions[1];
  expect(mainMir.blocks.size() == 3 &&
             mainMir.blocks.front().statements.size() == 1,
         "structured blocks and arithmetic instruction must be preserved");
  const auto *assignment = std::get_if<MirAssignStatement>(
      &mainMir.blocks.front().statements.front().payload);
  expect(assignment != nullptr &&
             std::holds_alternative<MirBinaryRvalue>(assignment->value),
         "structured arithmetic must become a semantic MIR binary rvalue");
  expect(std::holds_alternative<MirSwitchIntTerminator>(
             mainMir.blocks.front().terminator.payload) &&
             std::holds_alternative<MirReturnTerminator>(
                 mainMir.blocks[1].terminator.payload) &&
             std::holds_alternative<MirReturnTerminator>(
                 mainMir.blocks[2].terminator.payload),
         "structured branch and return blocks must become semantic CFG");
  expect(result.ir.find("define i32 @sum(i32 %arg0, i32 %arg1)") !=
             std::string::npos,
         "parameter arithmetic function should reach LLVM");
  expect(result.ir.find(" = mul i32 6, 7") != std::string::npos,
         "constant arithmetic should reach LLVM");
  expect(result.ir.find("switch i32") != std::string::npos,
         "explicit structured branch should reach LLVM");
  expect(result.ir.find("ret i32") != std::string::npos,
         "structured returns should reach LLVM");

  const fs::path directory = fs::temp_directory_path() /
                             ("zeno-structured-semantic-adapter-" +
                              std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path irPath = directory / "module.ll";
  const fs::path executable = directory / "module";
  writeFile(irPath, result.ir);
  const std::string command = quote(fs::path(ZENO_LLVM_CLANG)) + " -x ir " +
                              quote(irPath) + " -o " + quote(executable);
  expect(std::system(command.c_str()) == 0,
         "LLVM 21 clang must parse, verify, and compile generated IR");
  const int status = std::system(quote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 13,
         "compiled branch must return the matched value 13");
  fs::remove_all(directory);
}

void testNestedDirectCallsReachRealLlvmAndMachineCode() {
  auto configured = options();
  configured.controlFlow.clear();
  const StructuredVerifiedLlvmResult result =
      lowerStructuredMirToVerifiedLlvm(nestedDirectCallModule(), configured);
  if (!result.accepted()) {
    std::string message = "nested direct-call lowering failed:";
    for (const auto &diagnostic : result.adapterDiagnostics)
      message += "\n- " + diagnostic.message;
    for (const auto &diagnostic : result.llvmDiagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }

  expect(result.module->mir.functions.size() == 5,
         "add/twice/identity/adjust/main must all reach semantic MIR");
  const auto &adjust = result.module->mir.functions[3];
  expect(adjust.blocks.size() == 4,
         "three direct calls must split adjust into three call blocks and a "
         "return continuation");
  expect(std::holds_alternative<MirCallTerminator>(
             adjust.blocks[0].terminator.payload) &&
             std::holds_alternative<MirCallTerminator>(
                 adjust.blocks[1].terminator.payload) &&
             std::holds_alternative<MirCallTerminator>(
                 adjust.blocks[2].terminator.payload) &&
             std::holds_alternative<MirReturnTerminator>(
                 adjust.blocks[3].terminator.payload),
         "nested calls must become semantic MIR call terminators with a final "
         "return");
  const auto &identityCall =
      std::get<MirCallTerminator>(adjust.blocks[0].terminator.payload);
  const auto &twiceCall =
      std::get<MirCallTerminator>(adjust.blocks[1].terminator.payload);
  const auto &addCall =
      std::get<MirCallTerminator>(adjust.blocks[2].terminator.payload);
  expect(std::get<MirFunctionOperand>(identityCall.callee).function ==
                 HirFunctionId{2} &&
             std::get<MirFunctionOperand>(twiceCall.callee).function ==
                 HirFunctionId{1} &&
             std::get<MirFunctionOperand>(addCall.callee).function ==
                 HirFunctionId{0},
         "direct-call targets must resolve to stable HIR function ids");
  expect(identityCall.arguments.size() == 1 &&
             twiceCall.arguments.size() == 1 && addCall.arguments.size() == 2,
         "semantic MIR calls must preserve validated argument lists");
  expect(identityCall.destination.has_value() &&
             twiceCall.destination.has_value() &&
             addCall.destination.has_value(),
         "every non-void direct call must retain its I32 destination");
  expect(result.ir.find("call i32 @identity") != std::string::npos &&
             result.ir.find("call i32 @twice") != std::string::npos &&
             result.ir.find("call i32 @add") != std::string::npos &&
             result.ir.find("call i32 @adjust") != std::string::npos,
         "verified LLVM must contain the complete nested direct-call graph");

  const fs::path directory = fs::temp_directory_path() /
                             ("zeno-structured-semantic-adapter-calls-" +
                              std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path irPath = directory / "module.ll";
  const fs::path executable = directory / "module";
  writeFile(irPath, result.ir);
  const std::string command = quote(fs::path(ZENO_LLVM_CLANG)) + " -x ir " +
                              quote(irPath) + " -o " + quote(executable);
  expect(std::system(command.c_str()) == 0,
         "LLVM 21 clang must compile nested semantic MIR calls");
  const int status = std::system(quote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 38,
         "compiled add/twice/identity/adjust/main graph must return 38");
  fs::remove_all(directory);
}

void testDirectCallsFailClosedBeforeSemanticIr() {
  const auto rejectedCall = [](StructuredMirModule module) {
    auto configured = options();
    configured.controlFlow.clear();
    return adaptStructuredMirToSemantic(module, configured);
  };

  StructuredMirFunction unknown;
  unknown.name = "main";
  unknown.blocks = {
      blockWithStatements({call(0, "missing", {})}, StructuredMirTemporary{0})};
  auto unknownResult = rejectedCall(StructuredMirModule{{std::move(unknown)}});
  expect(!unknownResult.accepted() && !unknownResult.module.has_value() &&
             !unknownResult.diagnostics.empty() &&
             unknownResult.diagnostics.front().code ==
                 StructuredSemanticAdapterDiagnosticCode::InvalidCall,
         "unknown direct-call target must fail closed");

  StructuredMirFunction identity;
  identity.name = "identity";
  identity.parameters = {{"value"}};
  identity.blocks = {
      returning("entry", StructuredMirParameter{"value"}),
  };
  StructuredMirFunction wrongArity;
  wrongArity.name = "main";
  wrongArity.blocks = {blockWithStatements({call(0, "identity", {})},
                                           StructuredMirTemporary{0})};
  auto arityResult = rejectedCall(
      StructuredMirModule{{std::move(identity), std::move(wrongArity)}});
  expect(!arityResult.accepted() && !arityResult.module.has_value() &&
             std::any_of(
                 arityResult.diagnostics.begin(), arityResult.diagnostics.end(),
                 [](const auto &value) {
                   return value.code ==
                              StructuredSemanticAdapterDiagnosticCode::
                                  InvalidCall &&
                          value.message.find("expects 1 I32 arguments") !=
                              std::string::npos;
                 }),
         "direct-call arity mismatch must fail closed");

  StructuredMirFunction validIdentity;
  validIdentity.name = "identity";
  validIdentity.parameters = {{"value"}};
  validIdentity.blocks = {
      returning("entry", StructuredMirParameter{"value"}),
  };
  StructuredMirFunction danglingArgument;
  danglingArgument.name = "main";
  danglingArgument.blocks = {
      blockWithStatements({call(0, "identity", {StructuredMirTemporary{99}})},
                          StructuredMirTemporary{0})};
  auto operandResult = rejectedCall(StructuredMirModule{
      {std::move(validIdentity), std::move(danglingArgument)}});
  expect(
      !operandResult.accepted() && !operandResult.module.has_value() &&
          std::any_of(
              operandResult.diagnostics.begin(),
              operandResult.diagnostics.end(),
              [](const auto &value) {
                return value.code ==
                       StructuredSemanticAdapterDiagnosticCode::InvalidOperand;
              }),
      "dangling direct-call argument must fail closed");

  StructuredMirFunction malformed;
  malformed.name = "malformed";
  malformed.returnType = static_cast<StructuredMirType>(255);
  malformed.blocks = {
      returning("entry", StructuredMirI32Constant{1}),
  };
  StructuredMirFunction typeCaller;
  typeCaller.name = "main";
  typeCaller.blocks = {blockWithStatements({call(0, "malformed", {})},
                                           StructuredMirTemporary{0})};
  auto typeResult = rejectedCall(
      StructuredMirModule{{std::move(malformed), std::move(typeCaller)}});
  expect(!typeResult.accepted() && !typeResult.module.has_value() &&
             std::any_of(typeResult.diagnostics.begin(),
                         typeResult.diagnostics.end(),
                         [](const auto &value) {
                           return value.code ==
                                      StructuredSemanticAdapterDiagnosticCode::
                                          InvalidCall &&
                                  value.message.find("does not return I32") !=
                                      std::string::npos;
                         }),
         "non-I32 direct-call return type must fail closed");
}

void testFailsClosedForUnknownTemporary() {
  StructuredMirFunction function;
  function.name = "main";
  function.blocks = {
      returning("entry", StructuredMirTemporary{77}),
  };
  StructuredMirModule module{{std::move(function)}};
  auto configured = options();
  configured.controlFlow.clear();

  const auto result = adaptStructuredMirToSemantic(module, configured);
  expect(!result.accepted(), "unknown temporary must reject adaptation");
  expect(!result.module.has_value(),
         "rejected adaptation must not expose partial semantic IR");
  expect(!result.diagnostics.empty() &&
             result.diagnostics.front().code ==
                 StructuredSemanticAdapterDiagnosticCode::InvalidOperand,
         "unknown temporary should produce an operand diagnostic");
}

void testFailsClosedForInvalidBranchTarget() {
  StructuredMirFunction function;
  function.name = "main";
  function.blocks = {
      returning("entry", StructuredMirI32Constant{0}),
  };
  StructuredMirModule module{{std::move(function)}};
  auto configured = options();
  configured.controlFlow = {
      StructuredSemanticGoto{"main", "entry", "missing"},
  };

  const auto result = lowerStructuredMirToVerifiedLlvm(module, configured);
  expect(!result.accepted(), "dangling branch must reject LLVM lowering");
  expect(!result.module.has_value() && result.ir.empty(),
         "dangling branch must not expose semantic or LLVM partial output");
  expect(!result.adapterDiagnostics.empty() && result.llvmDiagnostics.empty(),
         "LLVM lowering must not run after adapter rejection");
}

} // namespace

int main() {
  try {
    testConstantsArithmeticBranchReturnAndRealLlvm();
    testNestedDirectCallsReachRealLlvmAndMachineCode();
    testDirectCallsFailClosedBeforeSemanticIr();
    testFailsClosedForUnknownTemporary();
    testFailsClosedForInvalidBranchTarget();
    std::cout << "structured semantic adapter tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "structured semantic adapter test failed: " << error.what()
              << '\n';
    return 1;
  }
}
