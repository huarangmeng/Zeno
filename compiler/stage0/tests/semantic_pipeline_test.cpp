#include "../src/semantic_pipeline.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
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

AstOrigin origin(std::string owner = "main", int line = 1) {
  return {"semantic_pipeline_test.zn", "pipeline", std::move(owner), line, 1};
}

SourceSpan span(std::uint32_t begin = 0, std::uint32_t end = 4) {
  return {
      "semantic_pipeline_test.zn", {begin, 1, begin + 1}, {end, 1, end + 1}};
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

SourceNode sourceNode(std::string id, SourceKind kind) {
  SourceNode node;
  node.origin = origin();
  node.id = SourceId{std::move(id)};
  node.kind = kind;
  return node;
}

Fixture fixture() {
  Fixture value;
  value.types.nodes = {
      {origin(), TypeId{"t_i32"}, TypeKind::Path, "I32", std::nullopt, false},
  };
  value.patterns.nodes = {
      {origin(), PatternId{"p_any"}, PatternKind::Wildcard, {}, {}, {}, false},
  };
  value.declarations.nodes = {
      {origin("pipeline"), DeclarationId{"d_module"}, DeclarationKind::Module,
       "pipeline", std::nullopt, std::nullopt},
      {origin("pipeline"), DeclarationId{"d_callee"}, DeclarationKind::Function,
       "callee", TypeId{"t_i32"}, std::nullopt},
      {origin("pipeline"), DeclarationId{"d_main"}, DeclarationKind::Function,
       "main", TypeId{"t_i32"}, std::nullopt},
  };
  value.declarations.edges = {
      {origin("pipeline"), DeclarationId{"d_module"}, DeclarationId{"d_callee"},
       "item", 0},
      {origin("pipeline"), DeclarationId{"d_module"}, DeclarationId{"d_main"},
       "item", 1},
  };

  value.expressions.nodes = {
      {origin("main", 1), ExpressionId{"e_callee"}, ExpressionKind::Name, {}},
      {origin("main", 2),
       ExpressionId{"e_arg"},
       ExpressionKind::LiteralInt,
       {}},
      {origin("main", 3), ExpressionId{"e_call"}, ExpressionKind::Call, {}},
  };
  value.expressions.edges = {
      {origin("main", 3), ExpressionId{"e_call"}, ExpressionId{"e_callee"},
       "callee"},
      {origin("main", 3), ExpressionId{"e_call"}, ExpressionId{"e_arg"},
       "arg0"},
  };

  StatementNode statement;
  statement.origin = origin("main", 3);
  statement.id = StatementId{"s_call"};
  statement.kind = StatementKind::Expr;
  statement.index = 0;
  statement.expression = ExpressionId{"e_call"};
  value.statements.nodes.push_back(statement);
  value.statements.expressionEdges.push_back(
      {origin("main", 3), StatementId{"s_call"}, ExpressionId{"e_call"},
       "value", 0});

  auto file = sourceNode("src_file", SourceKind::File);
  auto declaration = sourceNode("src_decl", SourceKind::Statement);
  declaration.origin = origin("pipeline");
  declaration.declaration = DeclarationId{"d_main"};
  auto type = sourceNode("src_type", SourceKind::TypeComponent);
  type.type = TypeId{"t_i32"};
  auto pattern = sourceNode("src_pattern", SourceKind::PatternAtom);
  pattern.pattern = PatternId{"p_any"};
  auto expression = sourceNode("src_expr", SourceKind::AccessExpression);
  expression.expression = ExpressionId{"e_call"};
  auto statementSource = sourceNode("src_stmt", SourceKind::Statement);
  statementSource.statement = StatementId{"s_call"};
  value.sources.nodes = {file,    declaration, type,
                         pattern, expression,  statementSource};

  value.package.packageName = "pipeline";
  value.package.modulePath = SymbolPath{{"pipeline"}};
  value.package.moduleSpan = span(0, 128);
  value.package.sources.emplace("semantic_pipeline_test.zn",
                                std::string(512, 'x'));
  value.package.patternTypes.emplace("p_any", TypeId{"t_i32"});
  value.package.declarations["d_callee"].isExtern = true;
  return value;
}

HirExpressionResolvers expressionResolvers() {
  HirExpressionResolvers resolvers;
  resolvers.span = [](const ExpressionNode &node) -> std::optional<SourceSpan> {
    const auto begin = static_cast<std::uint32_t>(node.origin.line * 4);
    return span(begin, begin + 2);
  };
  resolvers.type = [](const ExpressionNode &) -> std::optional<HirTypeId> {
    return HirTypeId{0};
  };
  resolvers.literal =
      [](const ExpressionNode &node) -> std::optional<HirConstValue> {
    if (node.id.value == "e_arg")
      return HirConstValue{std::int64_t{7}};
    return std::nullopt;
  };
  resolvers.name =
      [](const ExpressionNode &node) -> std::optional<HirResolvedName> {
    if (node.id.value == "e_callee")
      return HirResolvedDeclaration{HirDeclarationId{0}, {}};
    return std::nullopt;
  };
  resolvers.call =
      [](const ExpressionNode &node) -> std::optional<HirResolvedCall> {
    if (node.id.value == "e_call")
      return HirResolvedCall{HirDirectCallTarget{HirFunctionId{0}}, {}, false};
    return std::nullopt;
  };
  return resolvers;
}

SemanticPipelineOptions optionsWithControl() {
  SemanticPipelineOptions options;
  options.mirValueResolvers.function =
      [](HirDeclarationId declaration) -> std::optional<HirFunctionId> {
    if (declaration == HirDeclarationId{0})
      return HirFunctionId{0};
    return std::nullopt;
  };
  options.mirCallSite = [](const ExpressionNode &node,
                           HirExpressionId) -> std::optional<MirCallSite> {
    if (node.id.value != "e_call")
      return std::nullopt;
    return MirCallSite{MirBasicBlockId{1}, std::nullopt,
                       MirPlace{span(), MirLocalId{0}, {}, AccessMode::Write}};
  };
  options.controlLowerer = [](const SemanticControlLoweringRequest &request) {
    SemanticControlLoweringResult result;
    const auto mainFunction = request.mappings.functions.at("d_main");
    const auto callExpression = request.mappings.expressions.at("e_call");
    const auto body = request.context.addBody(
        {HirBodyId{},
         span(),
         {{span(), HirExpressionStatement{callExpression, true}}},
         std::nullopt});
    request.hir.functions.at(mainFunction.value).body = body;

    const auto fragment = std::find_if(
        request.mirFragments.begin(), request.mirFragments.end(),
        [](const auto &item) { return item.source.value == "e_call"; });
    if (fragment == request.mirFragments.end() ||
        !std::holds_alternative<MirCallTerminator>(fragment->payload)) {
      result.diagnostics.push_back(
          {SemanticControlDiagnosticCode::InternalInvariant,
           ExpressionId{"e_call"}, std::nullopt, span(),
           "scheduled call fragment is missing"});
      return result;
    }

    MirFunction mir;
    mir.hirFunction = mainFunction;
    mir.span = span();
    mir.name = "main";
    mir.locals = {{MirLocalId{0}, span(), "return", HirTypeId{0},
                   MirLocalKind::Return, OwnershipKind::Copy, true,
                   std::nullopt}};
    mir.entry = MirBasicBlockId{0};
    mir.blocks = {
        {MirBasicBlockId{0},
         span(),
         false,
         {},
         {span(), std::get<MirCallTerminator>(fragment->payload)}},
        {MirBasicBlockId{1},
         span(),
         false,
         {},
         {span(), MirReturnTerminator{}}},
    };
    result.mir.span = request.hir.span;
    result.mir.path = request.hir.path;
    result.mir.functions.push_back(std::move(mir));
    result.loweredStatements.push_back(StatementId{"s_call"});
    return result;
  };
  return options;
}

SemanticPipelineResult run(const Fixture &value,
                           const SemanticPipelineOptions &options) {
  return lowerSemanticPipeline(value.declarations, value.types, value.patterns,
                               value.expressions, value.statements,
                               value.sources, value.package,
                               expressionResolvers(), options);
}

void testEndToEndPipeline() {
  const auto value = fixture();
  const auto result = run(value, optionsWithControl());
  if (!result.accepted()) {
    for (const auto &diagnostic : result.diagnostics)
      std::cerr << static_cast<int>(diagnostic.stage) << ':'
                << diagnostic.sourceId << ": " << diagnostic.message << '\n';
  }
  expect(result.accepted(),
         "complete typed graph to HIR to MIR pipeline should be accepted");
  expect(result.coverage.complete(), "coverage matrix should be complete");
  expect(result.coverage.entries.size() == 15,
         "coverage should contain every node from all six typed graphs");
  expect(std::all_of(result.coverage.entries.begin(),
                     result.coverage.entries.end(),
                     [](const auto &entry) {
                       return entry.status == SemanticCoverageStatus::Lowered;
                     }),
         "successful pipeline should lower every typed node");
  expect(result.mirFragments.size() == 3,
         "name, literal, and call should each produce a MIR fragment");
  const auto call = std::find_if(
      result.mirFragments.begin(), result.mirFragments.end(),
      [](const auto &item) { return item.source.value == "e_call"; });
  expect(call != result.mirFragments.end() &&
             std::holds_alternative<MirCallTerminator>(call->payload),
         "direct HIR call should use lowerMirCallTerminator");
  expect(result.module.mir.functions.size() == 1 &&
             result.module.mir.functions.front().blocks.size() == 2,
         "injected CFG lowerer should own complete MIR function construction");
  expect(verifySemanticPipeline(result, value.declarations, value.types,
                                value.patterns, value.expressions,
                                value.statements, value.sources)
             .accepted(),
         "standalone pipeline verifier should accept the complete result");

  auto incomplete = result;
  incomplete.coverage.entries.pop_back();
  expect(!verifySemanticPipeline(incomplete, value.declarations, value.types,
                                 value.patterns, value.expressions,
                                 value.statements, value.sources)
              .accepted(),
         "standalone verifier should reject a missing coverage row");
}

void testMissingControlLowererIsExplicitAndDeterministic() {
  auto value = fixture();
  auto options = optionsWithControl();
  options.controlLowerer = {};
  const auto first = run(value, options);
  std::reverse(value.sources.nodes.begin(), value.sources.nodes.end());
  const auto second = run(value, options);

  expect(!first.accepted(), "missing CFG lowerer must not look complete");
  const auto *statement =
      first.coverage.find(SemanticPipelineNodeKind::Statement, "s_call");
  const auto *source =
      first.coverage.find(SemanticPipelineNodeKind::Source, "src_stmt");
  expect(statement != nullptr &&
             statement->status == SemanticCoverageStatus::Diagnostic &&
             !statement->diagnosticIndexes.empty(),
         "unlowered statement should have explicit diagnostic coverage");
  expect(source != nullptr &&
             source->status == SemanticCoverageStatus::Diagnostic,
         "source provenance for an unlowered statement should be diagnostic");
  expect(first.coverage.complete(),
         "failure still requires a complete Lowered-or-Diagnostic matrix");
  expect(first.diagnostics == second.diagnostics,
         "diagnostic order should not depend on source node storage order");
}

void testRejectedHirGateNeverConstructsMir() {
  const auto value = fixture();
  auto options = optionsWithControl();
  bool sawCompleteHir = false;
  bool controlRan = false;
  options.hirGate = [&](HirModule &hir,
                        const SemanticPipelineMappings &mappings) {
    sawCompleteHir =
        hir.functions.size() == 2 && mappings.expressions.size() == 3;
    SemanticHirGateResult gate;
    gate.accepted = false;
    gate.diagnostics.push_back({SemanticPipelineDiagnosticCode::HirGateRejected,
                                SemanticPipelineDiagnosticSeverity::Error,
                                SemanticPipelineStage::HirGate,
                                SemanticPipelineNodeKind::Expression, "e_call",
                                span(), "test HIR gate rejected the module"});
    return gate;
  };
  options.controlLowerer = [&](const SemanticControlLoweringRequest &) {
    controlRan = true;
    return SemanticControlLoweringResult{};
  };

  const auto result = run(value, options);
  expect(!result.accepted(), "rejected HIR gate must reject the pipeline");
  expect(sawCompleteHir,
         "HIR gate should observe all declaration and expression mappings");
  expect(result.mirFragments.empty() && result.module.mir.functions.empty(),
         "rejected HIR gate must expose no MIR fragments or functions");
  expect(!controlRan, "rejected HIR gate must not invoke CFG lowering");
}

} // namespace

int main() {
  try {
    testEndToEndPipeline();
    testMissingControlLowererIsExplicitAndDeterministic();
    testRejectedHirGateNeverConstructsMir();
    std::cout << "semantic_pipeline_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "semantic_pipeline_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
