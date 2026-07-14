#include "../src/structured_semantic_adapter.h"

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
             StructuredMirParameter{"left"},
             StructuredMirParameter{"right"}),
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

  const fs::path directory =
      fs::temp_directory_path() /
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
  expect(!result.adapterDiagnostics.empty() &&
             result.llvmDiagnostics.empty(),
         "LLVM lowering must not run after adapter rejection");
}

} // namespace

int main() {
  try {
    testConstantsArithmeticBranchReturnAndRealLlvm();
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
