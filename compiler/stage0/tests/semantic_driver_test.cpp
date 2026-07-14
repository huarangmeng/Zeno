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

SourceSpan span() { return {"semantic_driver_test.zn", {0, 1, 1}, {8, 1, 9}}; }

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
      {origin(), TypeId{"t_i32"}, TypeKind::Path, "I32", std::nullopt, false},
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
      {origin(), StatementId{"s_value"}, ExpressionId{"e_value"}, "value", 0});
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
    return std::optional<HirConstValue>{HirConstValue{std::int64_t{42}}};
  };
  return resolvers;
}

SemanticPipelineOptions pipelineOptions(bool invalidOwnership) {
  SemanticPipelineOptions options;
  options.hirGate = [](HirModule &hir,
                       const SemanticPipelineMappings &mappings) {
    const auto bodyId =
        HirBodyId{static_cast<std::uint32_t>(hir.bodies.size())};
    hir.bodies.push_back(
        {bodyId, span(), {}, mappings.expressions.at("e_value")});
    hir.functions.at(mappings.functions.at("d_main").value).body = bodyId;
    return SemanticHirGateResult{};
  };
  options.controlLowerer = [invalidOwnership](
                               const SemanticControlLoweringRequest &request) {
    SemanticControlLoweringResult result;
    const auto functionId = request.mappings.functions.at("d_main");
    MirFunction function;
    function.hirFunction = functionId;
    function.span = span();
    function.name = "main";
    function.entry = MirBasicBlockId{0};
    function.locals.push_back({MirLocalId{0}, span(), "return", HirTypeId{0},
                               MirLocalKind::Return, OwnershipKind::Copy, true,
                               std::nullopt});

    MirRvalue value;
    if (invalidOwnership) {
      function.locals.push_back({MirLocalId{1}, span(), "uninitialized",
                                 HirTypeId{0}, MirLocalKind::Temporary,
                                 OwnershipKind::Copy, true, std::nullopt});
      value = MirUseRvalue{MirCopyOperand{
          MirPlace{span(), MirLocalId{1}, {}, AccessMode::Read}}};
    } else {
      value = MirUseRvalue{MirConstantOperand{
          HirLiteral{span(), HirTypeId{0}, HirConstValue{std::int64_t{42}}}}};
    }
    function.blocks.push_back(
        {MirBasicBlockId{0},
         span(),
         false,
         {{span(),
           MirAssignStatement{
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
  return runSemanticDriver({value.declarations, value.types, value.patterns,
                            value.expressions, value.statements, value.sources,
                            value.package, expressionResolvers(invalidLiteral),
                            std::move(options)});
}

SemanticDriverResult runWithEffects(EffectCheckInput graph, bool &mirRan) {
  const auto value = fixture();
  SemanticDriverOptions options;
  options.semanticPipeline = pipelineOptions(false);
  const auto lowerControl = options.semanticPipeline.controlLowerer;
  options.semanticPipeline.controlLowerer =
      [lowerControl, &mirRan](const SemanticControlLoweringRequest &request) {
        mirRan = true;
        return lowerControl(request);
      };
  options.effects.policy = SemanticEffectPolicy::Enforce;
  options.effects.graph = std::move(graph);
  return runSemanticDriver({value.declarations, value.types, value.patterns,
                            value.expressions, value.statements, value.sources,
                            value.package, expressionResolvers(false),
                            std::move(options)});
}

EffectFunction effectFunction(std::string name, EffectFacts direct = {},
                              EffectRequirements requirements = {}) {
  EffectFunction function;
  function.name = std::move(name);
  function.directEffects = direct;
  function.requirements = requirements;
  function.location = {"effects.zn", 12};
  return function;
}

SemanticDriverResult runInferredReturn() {
  auto value = fixture();
  value.types.nodes.push_back({origin(), TypeId{"t_inferred"},
                               TypeKind::Generic, "_", std::nullopt, false});
  value.declarations.nodes.at(1).declaredType = TypeId{"t_inferred"};
  SemanticDriverOptions options;
  options.semanticPipeline = pipelineOptions(false);
  options.semanticPipeline
      .controlLowerer = [](const SemanticControlLoweringRequest &request) {
    SemanticControlLoweringResult result;
    const auto functionId = request.mappings.functions.at("d_main");
    const auto returnType =
        request.hir.functions.at(functionId.value).returnType;
    MirFunction function;
    function.hirFunction = functionId;
    function.span = span();
    function.name = "main";
    function.entry = MirBasicBlockId{0};
    function.locals.push_back({MirLocalId{0}, span(), "return", returnType,
                               MirLocalKind::Return, OwnershipKind::Copy, true,
                               std::nullopt});
    function.blocks.push_back(
        {MirBasicBlockId{0},
         span(),
         false,
         {{span(),
           MirAssignStatement{
               MirPlace{span(), MirLocalId{0}, {}, AccessMode::Write},
               MirUseRvalue{MirConstantOperand{HirLiteral{
                   span(), returnType, HirConstValue{std::int64_t{42}}}}}}}},
         {span(), MirReturnTerminator{}}});
    result.mir.span = request.hir.span;
    result.mir.path = request.hir.path;
    result.mir.functions.push_back(std::move(function));
    result.loweredStatements.push_back(StatementId{"s_value"});
    return result;
  };
  return runSemanticDriver({value.declarations, value.types, value.patterns,
                            value.expressions, value.statements, value.sources,
                            value.package, expressionResolvers(false),
                            std::move(options)});
}

Fixture multiFunctionFixture() {
  Fixture value;
  value.declarations.nodes = {
      {origin("driver"), DeclarationId{"d_module"}, DeclarationKind::Module,
       "driver", std::nullopt, std::nullopt},
      {origin("driver"), DeclarationId{"d_add"}, DeclarationKind::Function,
       "add", TypeId{"t_i32"}, std::nullopt},
      {origin("driver"), DeclarationId{"d_x"}, DeclarationKind::ValueParameter,
       "x", TypeId{"t_i32"}, PatternId{"p_x"}},
      {origin("driver"), DeclarationId{"d_main"}, DeclarationKind::Function,
       "main", TypeId{"t_i32"}, std::nullopt},
  };
  value.declarations.edges = {
      {origin("driver"), DeclarationId{"d_module"}, DeclarationId{"d_add"},
       "item", 0},
      {origin("driver"), DeclarationId{"d_module"}, DeclarationId{"d_main"},
       "item", 1},
      {origin("driver"), DeclarationId{"d_add"}, DeclarationId{"d_x"},
       "parameter", 0},
  };
  value.types.nodes = {
      {origin(), TypeId{"t_i32"}, TypeKind::Path, "I32", std::nullopt, false},
  };
  value.patterns.nodes = {
      {origin("add"), PatternId{"p_x"}, PatternKind::Binding, "x"},
  };
  value.expressions.nodes = {
      {origin("add"), ExpressionId{"e_x"}, ExpressionKind::Name, {}},
      {origin("add"), ExpressionId{"e_one"}, ExpressionKind::LiteralInt, {}},
      {origin("add"), ExpressionId{"e_sum"}, ExpressionKind::Binary, {}},
      {origin("main"), ExpressionId{"e_callee"}, ExpressionKind::Name, {}},
      {origin("main"), ExpressionId{"e_arg"}, ExpressionKind::LiteralInt, {}},
      {origin("main"), ExpressionId{"e_call"}, ExpressionKind::Call, {}},
  };
  value.expressions.edges = {
      {origin("add"), ExpressionId{"e_sum"}, ExpressionId{"e_x"}, "left"},
      {origin("add"), ExpressionId{"e_sum"}, ExpressionId{"e_one"}, "right"},
      {origin("main"), ExpressionId{"e_call"}, ExpressionId{"e_callee"},
       "callee"},
      {origin("main"), ExpressionId{"e_call"}, ExpressionId{"e_arg"}, "arg0"},
  };
  StatementNode addStatement;
  addStatement.origin = origin("add");
  addStatement.id = StatementId{"s_sum"};
  addStatement.kind = StatementKind::Expr;
  addStatement.expression = ExpressionId{"e_sum"};
  StatementNode mainStatement;
  mainStatement.origin = origin("main");
  mainStatement.id = StatementId{"s_call"};
  mainStatement.kind = StatementKind::Expr;
  mainStatement.expression = ExpressionId{"e_call"};
  value.statements.nodes = {addStatement, mainStatement};
  value.statements.expressionEdges = {
      {origin("add"), StatementId{"s_sum"}, ExpressionId{"e_sum"}, "value", 0},
      {origin("main"), StatementId{"s_call"}, ExpressionId{"e_call"}, "value",
       0},
  };
  value.package.packageName = "driver";
  value.package.modulePath = SymbolPath{{"driver"}};
  value.package.moduleSpan = span();
  value.package.sources.emplace("semantic_driver_test.zn",
                                std::string(128, 'x'));
  value.package.patternTypes.emplace("p_x", TypeId{"t_i32"});
  value.package.declarations["d_main"].abi = HirAbi::C;
  return value;
}

HirExpressionResolvers multiFunctionResolvers() {
  HirExpressionResolvers resolvers;
  resolvers.span = [](const ExpressionNode &) { return std::optional{span()}; };
  resolvers.type = [](const ExpressionNode &) {
    return std::optional{HirTypeId{0}};
  };
  resolvers.literal =
      [](const ExpressionNode &node) -> std::optional<HirConstValue> {
    if (node.id.value == "e_one")
      return HirConstValue{std::int64_t{1}};
    if (node.id.value == "e_arg")
      return HirConstValue{std::int64_t{41}};
    return std::nullopt;
  };
  resolvers.name =
      [](const ExpressionNode &node) -> std::optional<HirResolvedName> {
    if (node.id.value == "e_x")
      return HirResolvedLocal{0};
    if (node.id.value == "e_callee")
      return HirResolvedDeclaration{HirDeclarationId{0}, {}};
    return std::nullopt;
  };
  resolvers.binary =
      [](const ExpressionNode &node) -> std::optional<HirBinaryOperator> {
    return node.id.value == "e_sum" ? std::optional{HirBinaryOperator::Add}
                                    : std::nullopt;
  };
  resolvers.call =
      [](const ExpressionNode &node) -> std::optional<HirResolvedCall> {
    if (node.id.value == "e_call")
      return HirResolvedCall{HirDirectCallTarget{HirFunctionId{0}}, {}, false};
    return std::nullopt;
  };
  return resolvers;
}

SemanticPipelineOptions multiFunctionPipelineOptions() {
  SemanticPipelineOptions options;
  options.hirGate = [](HirModule &hir,
                       const SemanticPipelineMappings &mappings) {
    const HirTypeId functionType{static_cast<std::uint32_t>(hir.types.size())};
    hir.types.push_back({functionType, span(),
                         HirFunctionType{{HirTypeId{0}}, HirTypeId{0}, false}});
    hir.expressions.at(mappings.expressions.at("e_callee").value).type =
        functionType;
    const HirBodyId addBody{static_cast<std::uint32_t>(hir.bodies.size())};
    hir.bodies.push_back(
        {addBody, span(), {}, mappings.expressions.at("e_sum")});
    hir.functions.at(mappings.functions.at("d_add").value).body = addBody;
    const HirBodyId mainBody{static_cast<std::uint32_t>(hir.bodies.size())};
    hir.bodies.push_back(
        {mainBody, span(), {}, mappings.expressions.at("e_call")});
    hir.functions.at(mappings.functions.at("d_main").value).body = mainBody;
    return SemanticHirGateResult{};
  };
  options.mirValueResolvers.local = [](std::uint32_t local) {
    return local == 0 ? std::optional{MirLocalId{1}} : std::nullopt;
  };
  options.mirValueResolvers.temporary =
      [](HirExpressionId expression, HirTypeId) -> std::optional<MirLocalId> {
    if (expression.value == 2)
      return MirLocalId{2};
    return std::nullopt;
  };
  options.mirValueResolvers.function =
      [](HirDeclarationId declaration) -> std::optional<HirFunctionId> {
    return declaration == HirDeclarationId{0} ? std::optional{HirFunctionId{0}}
                                              : std::nullopt;
  };
  options.mirCallSite = [](const ExpressionNode &node,
                           HirExpressionId) -> std::optional<MirCallSite> {
    if (node.id.value == "e_call")
      return MirCallSite{
          MirBasicBlockId{1}, std::nullopt,
          MirPlace{span(), MirLocalId{0}, {}, AccessMode::Write}};
    return std::nullopt;
  };
  options.controlLowerer = [](const SemanticControlLoweringRequest &request) {
    SemanticControlLoweringResult result;
    const auto addId = request.mappings.functions.at("d_add");
    const auto mainId = request.mappings.functions.at("d_main");

    MirFunction add;
    add.hirFunction = addId;
    add.span = span();
    add.name = "add";
    add.entry = MirBasicBlockId{0};
    add.locals = {
        {MirLocalId{0}, span(), "return", HirTypeId{0}, MirLocalKind::Return,
         OwnershipKind::Copy, true, std::nullopt},
        {MirLocalId{1}, span(), "x", HirTypeId{0}, MirLocalKind::Parameter,
         OwnershipKind::Copy, true, std::nullopt},
    };
    add.blocks.push_back(
        {MirBasicBlockId{0},
         span(),
         false,
         {{span(),
           MirAssignStatement{
               MirPlace{span(), MirLocalId{0}, {}, AccessMode::Write},
               MirBinaryRvalue{
                   HirBinaryOperator::Add,
                   MirCopyOperand{
                       MirPlace{span(), MirLocalId{1}, {}, AccessMode::Read}},
                   MirConstantOperand{
                       HirLiteral{span(), HirTypeId{0},
                                  HirConstValue{std::int64_t{1}}}}}}}},
         {span(), MirReturnTerminator{}}});

    MirFunction main;
    main.hirFunction = mainId;
    main.span = span();
    main.name = "main";
    main.entry = MirBasicBlockId{0};
    main.locals = {
        {MirLocalId{0}, span(), "return", HirTypeId{0}, MirLocalKind::Return,
         OwnershipKind::Copy, true, std::nullopt},
    };
    main.blocks = {
        {MirBasicBlockId{0},
         span(),
         false,
         {},
         {span(),
          MirCallTerminator{
              MirFunctionOperand{addId, {}},
              {MirConstantOperand{HirLiteral{span(), HirTypeId{0},
                                             HirConstValue{std::int64_t{41}}}}},
              MirPlace{span(), MirLocalId{0}, {}, AccessMode::Write},
              MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal},
              std::nullopt}}},
        {MirBasicBlockId{1},
         span(),
         false,
         {},
         {span(), MirReturnTerminator{}}},
    };
    result.mir.span = request.hir.span;
    result.mir.path = request.hir.path;
    result.mir.functions = {std::move(add), std::move(main)};
    result.loweredStatements = {StatementId{"s_sum"}, StatementId{"s_call"}};
    return result;
  };
  return options;
}

SemanticDriverResult runMultiFunction() {
  const auto value = multiFunctionFixture();
  SemanticDriverOptions options;
  options.semanticPipeline = multiFunctionPipelineOptions();
  return runSemanticDriver({value.declarations, value.types, value.patterns,
                            value.expressions, value.statements, value.sources,
                            value.package, multiFunctionResolvers(),
                            std::move(options)});
}

void testMinimalI32ProgramReachesLlvm() {
  const auto result = run();
  if (!result.accepted()) {
    if (result.failedStage)
      std::cerr << "failed stage: " << static_cast<int>(*result.failedStage)
                << '\n';
    for (const auto &diagnostic : result.diagnostics)
      std::cerr << "driver: " << diagnostic.message << '\n';
    if (result.typeCheck) {
      for (const auto &diagnostic : result.typeCheck->diagnostics)
        std::cerr << "type: " << diagnostic.message << '\n';
    }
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
             !result.monomorphization && !result.llvmLowering,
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
  expect(!result.monomorphization,
         "ownership failure must not enter monomorphization");
}

void testTransitiveEffectViolationStopsBeforeMirAndLlvm() {
  EffectCheckInput graph;
  graph.functions = {
      effectFunction("main", {}, {.noPanic = true}),
      effectFunction("helper"),
      effectFunction("leaf", {.mayPanic = true}),
  };
  graph.calls = {{"main", "helper", {"effects.zn", 20}},
                 {"helper", "leaf", {"effects.zn", 30}}};
  bool mirRan = false;
  const auto result = runWithEffects(std::move(graph), mirRan);

  expect(result.failedStage == SemanticDriverStage::EffectCheck,
         "transitive @noPanic violation should fail the effect gate");
  expect(result.effectCheck && result.effectCheck->diagnostics.size() == 1 &&
             result.effectCheck->diagnostics.front().callPath ==
                 std::vector<std::string>({"main", "helper", "leaf"}),
         "effect gate should preserve the deterministic witness path");
  expect(result.diagnostics.size() == 1 &&
             result.diagnostics.front().stage ==
                 SemanticDriverStage::EffectCheck &&
             result.diagnostics.front().code ==
                 SemanticDriverDiagnosticCode::EffectNoPanicViolation,
         "effect violation should map to a stable driver diagnostic");
  expect(!mirRan && !result.semanticPipeline && !result.ownership &&
             !result.monomorphization && !result.llvmLowering,
         "rejected effect gate must not construct MIR or enter LLVM");
}

void testRecursiveSccPropagatesAllocationEffect() {
  EffectCheckInput graph;
  graph.functions = {
      effectFunction("main", {}, {.noAlloc = true}),
      effectFunction("left"),
      effectFunction("right", {.mayAllocate = true}),
  };
  graph.calls = {{"main", "left", {"effects.zn", 20}},
                 {"left", "right", {"effects.zn", 30}},
                 {"right", "left", {"effects.zn", 40}}};
  bool mirRan = false;
  const auto result = runWithEffects(std::move(graph), mirRan);

  expect(result.failedStage == SemanticDriverStage::EffectCheck &&
             result.diagnostics.size() == 1 &&
             result.diagnostics.front().code ==
                 SemanticDriverDiagnosticCode::EffectNoAllocViolation,
         "recursive SCC effects should reach the annotated caller");
  expect(result.effectCheck && result.effectCheck->functions.size() == 3 &&
             result.effectCheck->functions.at(0).transitiveEffects.mayAllocate,
         "effect summaries should expose SCC-propagated allocation");
  expect(!mirRan && !result.llvmLowering,
         "SCC rejection must happen before MIR and LLVM");
}

void testUnknownAndPureExternalsUseConservativePolicy() {
  EffectCheckInput unknown;
  unknown.functions = {effectFunction("main", {}, {.noPanic = true})};
  unknown.calls = {{"main", "foreign", {"effects.zn", 20}}};
  bool unknownMirRan = false;
  const auto rejected = runWithEffects(std::move(unknown), unknownMirRan);
  expect(rejected.failedStage == SemanticDriverStage::EffectCheck &&
             rejected.effectCheck &&
             rejected.effectCheck->diagnostics.front().callPath ==
                 std::vector<std::string>({"main", "foreign"}),
         "missing callee should remain an unknown effectful external");
  expect(!unknownMirRan && !rejected.llvmLowering,
         "unknown external rejection must stop before MIR and LLVM");

  EffectCheckInput pure;
  pure.functions = {effectFunction("main", {},
                                   {.noPanic = true, .noAlloc = true})};
  auto external = effectFunction("foreign");
  external.kind = EffectFunctionKind::External;
  external.externalSummary = ExternalEffectSummary::ProvenNoEffect;
  pure.functions.push_back(std::move(external));
  pure.calls = {{"main", "foreign", {"effects.zn", 20}}};
  bool pureMirRan = false;
  const auto accepted = runWithEffects(std::move(pure), pureMirRan);
  expect(accepted.accepted() && accepted.effectCheck &&
             accepted.effectCheck->accepted() && pureMirRan &&
             accepted.llvmLowering,
         "explicit pure external should pass both effect gates and reach LLVM");
}

void testInferredReturnTypeIsMaterializedBeforeMir() {
  const auto result = runInferredReturn();
  expect(result.accepted(),
         "inferred function return should materialize before MIR lowering");
  const auto &module = result.monomorphization->module;
  expect(std::holds_alternative<HirPrimitiveType>(
             module.hir.types.at(1).payload) &&
             std::get<HirPrimitiveType>(module.hir.types.at(1).payload).kind ==
                 HirPrimitiveKind::I32,
         "accepted inference should replace HirInferredType with I32 payload");
  expect(module.mir.functions.front().locals.front().type == HirTypeId{1},
         "MIR should be constructed from the materialized HIR interface");
}

void testMultiFunctionParameterBinaryAndDirectCallReachLlvm() {
  const auto result = runMultiFunction();
  if (!result.accepted()) {
    if (result.typeCheck)
      for (const auto &diagnostic : result.typeCheck->diagnostics)
        std::cerr << "multi type: " << diagnostic.message << '\n';
    if (result.semanticPipeline)
      for (const auto &diagnostic : result.semanticPipeline->diagnostics)
        std::cerr << "multi pipeline: " << diagnostic.message << '\n';
    if (result.ownership)
      for (const auto &function : result.ownership->functions)
        for (const auto &diagnostic : function.diagnostics)
          std::cerr << "multi ownership: " << diagnostic.message << '\n';
    if (result.llvmLowering)
      for (const auto &diagnostic : result.llvmLowering->diagnostics)
        std::cerr << "multi llvm: " << diagnostic.message << '\n';
  }
  expect(result.accepted(),
         "multi-function parameter/binary/direct-call graph should reach LLVM");
  expect(
      result.monomorphization &&
          result.monomorphization->identityFunctions.size() == 2 &&
          result.monomorphization->functions.size() == 2,
      "every non-generic MIR function should pass identity monomorphization");
  if (result.llvmLowering->ir.find("define i32 @\"driver::add\"(i32 %arg0)") ==
          std::string::npos ||
      result.llvmLowering->ir.find("define i32 @\"driver::main\"()") ==
          std::string::npos)
    std::cerr << result.llvmLowering->ir;
  expect(result.llvmLowering->ir.find(
             "define i32 @\"driver::add\"(i32 %arg0)") != std::string::npos &&
             result.llvmLowering->ir.find("define i32 @\"driver::main\"()") !=
                 std::string::npos,
         "verified LLVM should contain both real function definitions");
  expect(result.llvmLowering->ir.find("call i32 @\"driver::add\"(i32 41)") !=
             std::string::npos,
         "verified LLVM should preserve the direct call");
}

} // namespace

int main() {
  try {
    testMinimalI32ProgramReachesLlvm();
    testTypeFailureDoesNotEnterLlvm();
    testOwnershipFailureDoesNotEnterLlvm();
    testTransitiveEffectViolationStopsBeforeMirAndLlvm();
    testRecursiveSccPropagatesAllocationEffect();
    testUnknownAndPureExternalsUseConservativePolicy();
    testInferredReturnTypeIsMaterializedBeforeMir();
    testMultiFunctionParameterBinaryAndDirectCallReachLlvm();
  } catch (const std::exception &error) {
    std::cerr << "semantic_driver_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "semantic_driver_test: PASS\n";
  return 0;
}
