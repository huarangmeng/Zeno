#include "../src/semantic_driver.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace {

using namespace zeno::stage0;
using namespace zeno::stage0::semantic;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

AstOrigin origin(std::string owner = "main") {
  return {"semantic_driver_test.zn", "driver", std::move(owner), 1, 1};
}

SourceSpan span() {
  return {"semantic_driver_test.zn", {0, 1, 1}, {8, 1, 9}};
}

struct Fixture {
  DeclarationGraph declarations;
  TypeGraph types;
  PatternGraph patterns;
  ExpressionGraph expressions;
  StatementGraph statements;
  SourceGraph sources;
  HirDeclPackageContext package;
};

Fixture fixture() {
  Fixture value;
  value.declarations.nodes = {
      {origin("driver"), DeclarationId{"d_module"}, DeclarationKind::Module,
       "driver", std::nullopt, std::nullopt},
      {origin("driver"), DeclarationId{"d_main"}, DeclarationKind::Function,
       "main", TypeId{"t_i32"}, std::nullopt},
  };
  value.declarations.edges = {
      {origin("driver"), DeclarationId{"d_module"}, DeclarationId{"d_main"},
       "item", 0},
  };
  value.types.nodes = {
      {origin(), TypeId{"t_i32"}, TypeKind::Path, "I32", std::nullopt,
       false},
  };
  value.expressions.nodes = {
      {origin(), ExpressionId{"e_value"}, ExpressionKind::LiteralInt, {}},
  };
  StatementNode statement;
  statement.origin = origin();
  statement.id = StatementId{"s_value"};
  statement.kind = StatementKind::Expr;
  statement.expression = ExpressionId{"e_value"};
  value.statements.nodes.push_back(statement);
  value.statements.expressionEdges.push_back(
      {origin(), StatementId{"s_value"}, ExpressionId{"e_value"}, "value",
       0});
  value.package.packageName = "driver";
  value.package.modulePath = SymbolPath{{"driver"}};
  value.package.moduleSpan = span();
  value.package.sources.emplace("semantic_driver_test.zn",
                                std::string(64, 'x'));
  value.package.declarations["d_main"].abi = HirAbi::C;
  return value;
}

HirExpressionResolvers expressionResolvers(bool invalidLiteral) {
  HirExpressionResolvers resolvers;
  resolvers.span = [](const ExpressionNode &) { return std::optional{span()}; };
  resolvers.type = [](const ExpressionNode &) {
    return std::optional{HirTypeId{0}};
  };
  resolvers.literal = [invalidLiteral](const ExpressionNode &) {
    if (invalidLiteral)
      return std::optional<HirConstValue>{HirConstValue{true}};
    return std::optional<HirConstValue>{
        HirConstValue{std::int64_t{42}}};
  };
  return resolvers;
}

SemanticPipelineOptions pipelineOptions(bool invalidOwnership) {
  SemanticPipelineOptions options;
  options.controlLowerer = [invalidOwnership](
                               const SemanticControlLoweringRequest &request) {
    SemanticControlLoweringResult result;
    const auto functionId = request.mappings.functions.at("d_main");
    const auto expressionId = request.mappings.expressions.at("e_value");
    const auto bodyId = request.context.addBody(
        {HirBodyId{}, span(), {}, expressionId});
    request.hir.functions.at(functionId.value).body = bodyId;

    MirFunction function;
    function.hirFunction = functionId;
    function.span = span();
    function.name = "main";
    function.entry = MirBasicBlockId{0};
    function.locals.push_back(
        {MirLocalId{0}, span(), "return", HirTypeId{0},
         MirLocalKind::Return, OwnershipKind::Copy, true, std::nullopt});

    MirRvalue value;
    if (invalidOwnership) {
      function.locals.push_back(
          {MirLocalId{1}, span(), "uninitialized", HirTypeId{0},
           MirLocalKind::Temporary, OwnershipKind::Copy, true, std::nullopt});
      value = MirUseRvalue{MirCopyOperand{
          MirPlace{span(), MirLocalId{1}, {}, AccessMode::Read}}};
    } else {
      value = MirUseRvalue{MirConstantOperand{
          HirLiteral{span(), HirTypeId{0}, HirConstValue{std::int64_t{42}}}}};
    }
    function.blocks.push_back(
        {MirBasicBlockId{0}, span(), false,
         {{span(), MirAssignStatement{
                       MirPlace{span(), MirLocalId{0}, {}, AccessMode::Write},
                       std::move(value)}}},
         {span(), MirReturnTerminator{}}});
    result.mir.span = request.hir.span;
    result.mir.path = request.hir.path;
    result.mir.functions.push_back(std::move(function));
    result.loweredStatements.push_back(StatementId{"s_value"});
    return result;
  };
  return options;
}

SemanticDriverResult run(bool invalidLiteral = false,
                         bool invalidOwnership = false) {
  const auto value = fixture();
  SemanticDriverOptions options;
  options.semanticPipeline = pipelineOptions(invalidOwnership);
  return runSemanticDriver(
      {value.declarations, value.types, value.patterns, value.expressions,
       value.statements, value.sources, value.package,
       expressionResolvers(invalidLiteral), std::move(options)});
}

void testMinimalI32ProgramReachesLlvm() {
  const auto result = run();
  if (!result.accepted()) {
    if (result.semanticPipeline) {
      for (const auto &diagnostic : result.semanticPipeline->diagnostics)
        std::cerr << diagnostic.message << '\n';
    }
    if (result.llvmLowering) {
      for (const auto &diagnostic : result.llvmLowering->diagnostics)
        std::cerr << diagnostic.message << '\n';
    }
  }
  expect(result.accepted(), "minimal typed I32 graph should reach LLVM");
  expect(result.llvmLowering->ir.find("define ") != std::string::npos,
         "driver should expose a real LLVM function definition");
}

void testTypeFailureDoesNotEnterLlvm() {
  const auto result = run(true, false);
  expect(result.failedStage == SemanticDriverStage::TypeCheck,
         "invalid I32 literal payload should fail type checking");
  expect(result.typeCheck && !result.typeCheck->accepted(),
         "type diagnostics should remain structured");
  expect(!result.semanticPipeline && !result.ownership &&
             !result.llvmLowering,
         "type failure must expose no later-stage results");
}

void testOwnershipFailureDoesNotEnterLlvm() {
  const auto result = run(false, true);
  expect(result.failedStage == SemanticDriverStage::Ownership,
         "uninitialized MIR read should fail ownership checking");
  expect(result.ownership && !result.ownership->accepted(),
         "ownership diagnostics should remain structured");
  expect(!result.llvmLowering,
         "ownership failure must not enter LLVM lowering");
}

} // namespace

int main() {
  try {
    testMinimalI32ProgramReachesLlvm();
    testTypeFailureDoesNotEnterLlvm();
    testOwnershipFailureDoesNotEnterLlvm();
  } catch (const std::exception &error) {
    std::cerr << "semantic_driver_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "semantic_driver_test: PASS\n";
  return 0;
}
