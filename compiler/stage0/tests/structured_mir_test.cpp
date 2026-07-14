#include "../src/structured_mir.h"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using namespace zeno::stage0;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

void expectContains(std::string_view text, std::string_view expected,
                    std::string_view context) {
  if (text.find(expected) == std::string_view::npos) {
    throw TestFailure(std::string(context) + ": expected to find '" +
                      std::string(expected) + "' in:\n" + std::string(text));
  }
}

void expectBefore(std::string_view text, std::string_view first,
                  std::string_view second, std::string_view context) {
  const std::size_t firstPosition = text.find(first);
  const std::size_t secondPosition = text.find(second);
  if (firstPosition == std::string_view::npos ||
      secondPosition == std::string_view::npos ||
      firstPosition >= secondPosition) {
    throw TestFailure(std::string(context) + ": expected '" +
                      std::string(first) + "' before '" +
                      std::string(second) + "' in:\n" + std::string(text));
  }
}

AstOrigin origin(std::string owner) {
  return AstOrigin{"structured_mir_test.zn", "test", std::move(owner), 1, 1};
}

void addNode(ExpressionGraph &graph, std::string_view owner,
             std::string_view id, ExpressionKind kind, std::string fact) {
  graph.nodes.push_back(
      {origin(std::string(owner)), ExpressionId{std::string(id)}, kind,
       std::move(fact)});
}

void addEdge(ExpressionGraph &graph, std::string_view owner,
             std::string_view parent, std::string_view child,
             std::string role) {
  graph.edges.push_back(
      {origin(std::string(owner)), ExpressionId{std::string(parent)},
       ExpressionId{std::string(child)}, std::move(role)});
}

StructuredMirFunctionInput input(std::string name,
                                 std::vector<std::string> parameters,
                                 std::string root) {
  return {std::move(name), std::move(parameters), "I32",
          ExpressionId{std::move(root)}};
}

const StructuredMirFunction &requireFunction(const StructuredMirLoweringResult &result,
                                             std::string_view name) {
  const auto *function = result.module.findFunction(name);
  expect(function != nullptr, "expected lowered function");
  return *function;
}

const StructuredMirBasicBlock &requireEntry(const StructuredMirFunction &function) {
  const auto *block = function.entryBlock();
  expect(block != nullptr, "expected entry block");
  return *block;
}

const StructuredMirUnsupportedFunction &
requireRejected(const StructuredMirLoweringResult &result,
                std::string_view functionName) {
  expect(!result.accepted(), "expected lowering to be rejected");
  expect(result.module.findFunction(functionName) == nullptr,
         "rejected function must not be emitted");
  const auto *unsupported = result.findUnsupported(functionName);
  expect(unsupported != nullptr, "expected unsupported function detail");
  return *unsupported;
}

void testI32ConstantAndParameter() {
  ExpressionGraph graph;
  addNode(graph, "constant", "constant.root", ExpressionKind::LiteralInt,
          "int-literal:-2147483648");
  addNode(graph, "identity", "identity.root", ExpressionKind::Name,
          "name:value");

  const auto result = lowerStructuredMir(
      graph, {input("constant", {}, "constant.root"),
              input("identity", {"value"}, "identity.root")});

  expect(result.accepted(), "constant and parameter lowering should succeed");
  const auto &constant = requireFunction(result, "constant");
  const auto &constantBlock = requireEntry(constant);
  expect(constantBlock.statements.empty(),
         "constant return should not create a temporary");
  const auto &constantReturn =
      std::get<StructuredMirReturn>(constantBlock.terminator);
  expect(constantReturn.value ==
             StructuredMirOperand{StructuredMirI32Constant{-2147483647 - 1}},
         "constant return should preserve signed I32 value");

  const auto &identity = requireFunction(result, "identity");
  expect(identity.parameters ==
             std::vector<StructuredMirParameter>{{"value"}},
         "parameter list should preserve names");
  const auto &identityBlock = requireEntry(identity);
  expect(identityBlock.statements.empty(),
         "parameter return should not create a temporary");
  const auto &identityReturn =
      std::get<StructuredMirReturn>(identityBlock.terminator);
  expect(identityReturn.value ==
             StructuredMirOperand{StructuredMirParameter{"value"}},
         "return should refer to the I32 parameter");
}

void testArithmeticDirectCallAndRenderers() {
  ExpressionGraph graph;
  addNode(graph, "calculate", "a", ExpressionKind::Name, "name:a");
  addNode(graph, "calculate", "b", ExpressionKind::Name, "name:b");
  addNode(graph, "calculate", "seven", ExpressionKind::LiteralInt,
          "int-literal:7");
  addNode(graph, "calculate", "two", ExpressionKind::LiteralInt,
          "int-literal:2");
  addNode(graph, "calculate", "add", ExpressionKind::Binary, "binary:+");
  addNode(graph, "calculate", "sub", ExpressionKind::Binary, "binary:-");
  addNode(graph, "calculate", "mul", ExpressionKind::Binary, "binary:*");
  addNode(graph, "calculate", "div", ExpressionKind::Binary, "binary:/");
  addNode(graph, "calculate", "callee", ExpressionKind::Name,
          "name:consume");
  addNode(graph, "calculate", "call", ExpressionKind::Call,
          "call:consume");

  addEdge(graph, "calculate", "add", "a", "left");
  addEdge(graph, "calculate", "add", "seven", "right");
  addEdge(graph, "calculate", "sub", "add", "left");
  addEdge(graph, "calculate", "sub", "b", "right");
  addEdge(graph, "calculate", "mul", "sub", "left");
  addEdge(graph, "calculate", "mul", "two", "right");
  addEdge(graph, "calculate", "div", "mul", "left");
  addEdge(graph, "calculate", "div", "b", "right");
  addEdge(graph, "calculate", "call", "callee", "callee");
  addEdge(graph, "calculate", "call", "div", "arg0");
  addEdge(graph, "calculate", "call", "seven", "arg1");

  const auto result = lowerStructuredMir(
      graph, {input("calculate", {"a", "b"}, "call")});
  expect(result.accepted(), "arithmetic and direct call lowering should succeed");

  const auto &function = requireFunction(result, "calculate");
  const auto &block = requireEntry(function);
  expect(block.statements.size() == 5,
         "four binary expressions and one call should be emitted");

  const std::vector<StructuredMirBinaryOperator> expectedOperations = {
      StructuredMirBinaryOperator::Add,
      StructuredMirBinaryOperator::Subtract,
      StructuredMirBinaryOperator::Multiply,
      StructuredMirBinaryOperator::SignedDivide,
  };
  for (std::size_t index = 0; index < expectedOperations.size(); ++index) {
    const auto *binary =
        std::get_if<StructuredMirBinary>(&block.statements[index].value);
    expect(binary != nullptr, "expected binary MIR statement");
    expect(binary->operation == expectedOperations[index],
           "binary MIR operation should preserve source operation");
    expect(block.statements[index].destination.index == index,
           "temporaries should be assigned in dependency order");
  }

  const auto *call =
      std::get_if<StructuredMirDirectCall>(&block.statements.back().value);
  expect(call != nullptr, "expected direct call MIR statement");
  expect(call->function == "consume", "direct call should preserve callee");
  expect(call->arguments ==
             std::vector<StructuredMirOperand>{
                 StructuredMirTemporary{3}, StructuredMirI32Constant{7}},
         "direct call should preserve ordered I32 arguments");

  const auto mirLines = renderStructuredMir(result.module);
  std::string mirText;
  for (const auto &line : mirLines)
    mirText += line + '\n';
  expectContains(mirText, "fn @calculate(%a: I32, %b: I32) -> I32 {",
                 "structured MIR signature");
  expectContains(mirText, "%t0: I32 = add %a, 7", "structured MIR add");
  expectContains(mirText, "%t4: I32 = call @consume(%t3, 7)",
                 "structured MIR direct call");
  expectContains(mirText, "return %t4", "structured MIR return");

  const std::string llvm = renderStructuredLlvmFunction(function);
  expectContains(llvm, "define i32 @calculate(i32 %a, i32 %b) {",
                 "LLVM function signature");
  expectContains(llvm, "bb0:", "LLVM entry block");
  expectContains(llvm, "%t0 = add i32 %a, 7", "LLVM add");
  expectContains(llvm, "%t1 = sub i32 %t0, %b", "LLVM subtract");
  expectContains(llvm, "%t2 = mul i32 %t1, 2", "LLVM multiply");
  expectContains(llvm, "%t3 = sdiv i32 %t2, %b", "LLVM signed divide");
  expectContains(llvm, "%t4 = call i32 @consume(i32 %t3, i32 7)",
                 "LLVM direct call");
  expectContains(llvm, "ret i32 %t4", "LLVM return");
}

void testOrderedLocalBindingAssignmentAndCompoundAssignment() {
  ExpressionGraph graph;
  addNode(graph, "mutate", "one", ExpressionKind::LiteralInt,
          "int-literal:1");
  addNode(graph, "mutate", "two", ExpressionKind::LiteralInt,
          "int-literal:2");
  addNode(graph, "mutate", "initial", ExpressionKind::Binary, "binary:+");
  addEdge(graph, "mutate", "initial", "one", "left");
  addEdge(graph, "mutate", "initial", "two", "right");

  for (int value = 3; value <= 7; ++value) {
    addNode(graph, "mutate", "constant" + std::to_string(value),
            ExpressionKind::LiteralInt,
            "int-literal:" + std::to_string(value));
  }
  addNode(graph, "mutate", "observe.callee", ExpressionKind::Name,
          "name:observe");
  addNode(graph, "mutate", "observe.x", ExpressionKind::Name, "name:x");
  addNode(graph, "mutate", "observe.call", ExpressionKind::Call,
          "call:observe");
  addEdge(graph, "mutate", "observe.call", "observe.callee", "callee");
  addEdge(graph, "mutate", "observe.call", "observe.x", "arg0");
  addNode(graph, "mutate", "return.x", ExpressionKind::Name, "name:x");

  auto functionInput = input("mutate", {}, "return.x");
  functionInput.body = {
      StructuredMirLocalBindingInput{
          "x", ExpressionId{"initial"}, true},
      StructuredMirCompoundAssignmentInput{
          "x", StructuredMirBinaryOperator::Add, ExpressionId{"constant3"}},
      StructuredMirCompoundAssignmentInput{
          "x", StructuredMirBinaryOperator::Multiply,
          ExpressionId{"constant4"}},
      StructuredMirCompoundAssignmentInput{
          "x", StructuredMirBinaryOperator::Subtract,
          ExpressionId{"constant5"}},
      StructuredMirCompoundAssignmentInput{
          "x", StructuredMirBinaryOperator::SignedDivide,
          ExpressionId{"constant6"}},
      StructuredMirAssignmentInput{"x", ExpressionId{"constant7"}},
      StructuredMirEvaluateInput{ExpressionId{"observe.call"}},
  };

  const auto result = lowerStructuredMir(graph, {functionInput});
  expect(result.accepted(), "ordered local lowering should succeed");
  const auto &block = requireEntry(requireFunction(result, "mutate"));
  expect(block.statements.size() == 2,
         "initializer binary and evaluated call should create temporaries");
  expect(block.instructions.size() == 9,
         "typed instruction stream should preserve all source statements");
  expect(std::holds_alternative<StructuredMirStatement>(block.instructions[0]),
         "initializer computation should precede its binding");
  const auto *binding =
      std::get_if<StructuredMirLocalBinding>(&block.instructions[1]);
  expect(binding != nullptr && binding->local.name == "x" &&
             binding->local.isMutable &&
             binding->initializer ==
                 StructuredMirOperand{StructuredMirTemporary{0}},
         "binding should retain typed local identity and initializer");
  for (std::size_t index = 0; index < 4; ++index) {
    const auto *compound = std::get_if<StructuredMirLocalCompoundAssignment>(
        &block.instructions[index + 2]);
    expect(compound != nullptr,
           "compound assignments should retain statement order");
  }
  expect(std::holds_alternative<StructuredMirLocalAssignment>(
             block.instructions[6]),
         "plain assignment should follow compound assignments");
  expect(std::holds_alternative<StructuredMirStatement>(block.instructions[7]) &&
             std::holds_alternative<StructuredMirEvaluate>(
                 block.instructions[8]),
         "expression statement should compute then evaluate in order");

  std::string mir;
  for (const auto &line : renderStructuredMir(result.module))
    mir += line + '\n';
  expectContains(mir, "%t0: I32 = add 1, 2", "MIR initializer");
  expectContains(mir, "local %x#0: I32 mutable = %t0", "MIR local binding");
  expectContains(mir, "compound-assign %x#0: I32 += 3",
                 "MIR compound assignment");
  expectContains(mir, "assign %x#0: I32 = 7", "MIR assignment");
  expectContains(mir, "evaluate I32 %t1", "MIR expression statement");
  expectContains(mir, "return %x#0", "MIR local return");

  const std::string llvm =
      renderStructuredLlvmFunction(requireFunction(result, "mutate"));
  expectContains(llvm, "%l0 = alloca i32", "LLVM local allocation");
  expectContains(llvm, "%t0 = add i32 1, 2", "LLVM initializer");
  expectContains(llvm, "store i32 %t0, ptr %l0", "LLVM local binding");
  expectContains(llvm, " = add i32 %l0.load", "LLVM add assignment");
  expectContains(llvm, " = mul i32 %l0.load", "LLVM multiply assignment");
  expectContains(llvm, " = sub i32 %l0.load", "LLVM subtract assignment");
  expectContains(llvm, " = sdiv i32 %l0.load", "LLVM divide assignment");
  expectContains(llvm, "store i32 7, ptr %l0", "LLVM plain assignment");
  expectContains(llvm, "%t1 = call i32 @observe(i32 %l0.load",
                 "LLVM evaluated call");
  expectContains(llvm, "ret i32 %l0.load", "LLVM local return");
}

void testRejectsInvalidLocalMutation() {
  ExpressionGraph graph;
  addNode(graph, "immutable", "one", ExpressionKind::LiteralInt,
          "int-literal:1");
  addNode(graph, "immutable", "two", ExpressionKind::LiteralInt,
          "int-literal:2");
  addNode(graph, "immutable", "result", ExpressionKind::Name, "name:x");

  auto functionInput = input("immutable", {}, "result");
  functionInput.body = {
      StructuredMirLocalBindingInput{
          "x", ExpressionId{"one"}, false},
      StructuredMirAssignmentInput{"x", ExpressionId{"two"}},
  };
  const auto result = lowerStructuredMir(graph, {functionInput});
  const auto &rejected = requireRejected(result, "immutable");
  expectContains(rejected.reason, "assignment target 'x' is immutable",
                 "immutable local rejection");
}

void testMutationInvalidatesExpressionValues() {
  ExpressionGraph graph;
  addNode(graph, "refresh", "one", ExpressionKind::LiteralInt,
          "int-literal:1");
  addNode(graph, "refresh", "seven", ExpressionKind::LiteralInt,
          "int-literal:7");
  addNode(graph, "refresh", "x", ExpressionKind::Name, "name:x");
  addNode(graph, "refresh", "plus", ExpressionKind::Binary, "binary:+");
  addEdge(graph, "refresh", "plus", "x", "left");
  addEdge(graph, "refresh", "plus", "one", "right");

  auto functionInput = input("refresh", {}, "plus");
  functionInput.body = {
      StructuredMirLocalBindingInput{"x", ExpressionId{"one"}, true},
      StructuredMirEvaluateInput{ExpressionId{"plus"}},
      StructuredMirAssignmentInput{"x", ExpressionId{"seven"}},
  };

  const auto result = lowerStructuredMir(graph, {functionInput});
  expect(result.accepted(), "mutation-aware lowering should succeed");
  const auto &function = requireFunction(result, "refresh");
  const auto &block = requireEntry(function);
  expect(block.statements.size() == 2,
         "expression should be recomputed after local mutation");

  const std::string llvm = renderStructuredLlvmFunction(function);
  expectBefore(llvm, "%t0 = add i32", "store i32 7, ptr %l0",
               "LLVM pre-mutation expression");
  expectBefore(llvm, "store i32 7, ptr %l0", "%t1 = add i32",
               "LLVM post-mutation expression");
  expectContains(llvm, "ret i32 %t1", "LLVM refreshed return value");
}

void testOwnerIsolation() {
  ExpressionGraph graph;
  addNode(graph, "first", "root", ExpressionKind::Binary, "binary:+");
  addNode(graph, "first", "value", ExpressionKind::LiteralInt,
          "int-literal:10");
  addNode(graph, "first", "one", ExpressionKind::LiteralInt, "int-literal:1");
  addEdge(graph, "first", "root", "value", "left");
  addEdge(graph, "first", "root", "one", "right");

  addNode(graph, "second", "root", ExpressionKind::Binary, "binary:-");
  addNode(graph, "second", "value", ExpressionKind::LiteralInt,
          "int-literal:20");
  addNode(graph, "second", "one", ExpressionKind::LiteralInt,
          "int-literal:1");
  addEdge(graph, "second", "root", "value", "left");
  addEdge(graph, "second", "root", "one", "right");

  const auto result = lowerStructuredMir(
      graph, {input("first", {}, "root"), input("second", {}, "root")});
  expect(result.accepted(), "owners with overlapping expression IDs should lower");

  const auto &firstStatement = requireEntry(requireFunction(result, "first"))
                                   .statements.front();
  const auto &secondStatement = requireEntry(requireFunction(result, "second"))
                                    .statements.front();
  const auto &first = std::get<StructuredMirBinary>(firstStatement.value);
  const auto &second = std::get<StructuredMirBinary>(secondStatement.value);
  expect(first.operation == StructuredMirBinaryOperator::Add &&
             first.left == StructuredMirOperand{StructuredMirI32Constant{10}},
         "first owner should use only its nodes and edges");
  expect(second.operation == StructuredMirBinaryOperator::Subtract &&
             second.left == StructuredMirOperand{StructuredMirI32Constant{20}},
         "second owner should use only its nodes and edges");
}

void testRejectsDanglingEdge() {
  ExpressionGraph graph;
  addNode(graph, "dangling", "root", ExpressionKind::Binary, "binary:+");
  addNode(graph, "dangling", "one", ExpressionKind::LiteralInt,
          "int-literal:1");
  addEdge(graph, "dangling", "root", "one", "left");
  addEdge(graph, "dangling", "root", "missing", "right");

  const auto result =
      lowerStructuredMir(graph, {input("dangling", {}, "root")});
  const auto &rejected = requireRejected(result, "dangling");
  expectContains(rejected.reason, "missing expression 'missing'",
                 "dangling edge rejection");
}

void testRejectsCycle() {
  ExpressionGraph graph;
  addNode(graph, "cycle", "root", ExpressionKind::Binary, "binary:+");
  addNode(graph, "cycle", "other", ExpressionKind::Binary, "binary:*");
  addNode(graph, "cycle", "one", ExpressionKind::LiteralInt, "int-literal:1");
  addEdge(graph, "cycle", "root", "other", "left");
  addEdge(graph, "cycle", "root", "one", "right");
  addEdge(graph, "cycle", "other", "root", "left");
  addEdge(graph, "cycle", "other", "one", "right");

  const auto result = lowerStructuredMir(graph, {input("cycle", {}, "root")});
  const auto &rejected = requireRejected(result, "cycle");
  expectContains(rejected.reason, "expression cycle at 'root'",
                 "cycle rejection");
}

void testRejectsUnsupportedNode() {
  ExpressionGraph graph;
  addNode(graph, "unsupported", "root", ExpressionKind::Prefix,
          "prefix:-");

  const auto result =
      lowerStructuredMir(graph, {input("unsupported", {}, "root")});
  const auto &rejected = requireRejected(result, "unsupported");
  expectContains(rejected.reason, "unsupported fact 'prefix:-'",
                 "unsupported node rejection");
}

} // namespace

int main() {
  const std::vector<std::pair<std::string_view, std::function<void()>>> tests = {
      {"I32 constant and parameter", testI32ConstantAndParameter},
      {"arithmetic, direct call, and renderers",
       testArithmeticDirectCallAndRenderers},
      {"ordered local binding and assignment",
       testOrderedLocalBindingAssignmentAndCompoundAssignment},
      {"invalid local mutation rejection", testRejectsInvalidLocalMutation},
      {"mutation invalidates expression values",
       testMutationInvalidatesExpressionValues},
      {"owner isolation", testOwnerIsolation},
      {"dangling edge rejection", testRejectsDanglingEdge},
      {"cycle rejection", testRejectsCycle},
      {"unsupported node rejection", testRejectsUnsupportedNode},
  };

  std::size_t failures = 0;
  for (const auto &[name, test] : tests) {
    try {
      test();
      std::cout << "[PASS] " << name << '\n';
    } catch (const std::exception &error) {
      ++failures;
      std::cerr << "[FAIL] " << name << ": " << error.what() << '\n';
    }
  }

  if (failures != 0) {
    std::cerr << failures << " structured MIR test(s) failed\n";
    return 1;
  }
  std::cout << tests.size() << " structured MIR tests passed\n";
  return 0;
}
