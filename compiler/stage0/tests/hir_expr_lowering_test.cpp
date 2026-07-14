#include "../src/hir_expr_lowering.h"
#include "../src/mir_value_lowering.h"

#include <algorithm>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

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

AstOrigin origin(std::string owner = "lowering") {
  return {"hir_expr_lowering_test.zn", "test", std::move(owner), 1, 1};
}

SourceSpan span(std::uint32_t offset = 0) {
  return {"hir_expr_lowering_test.zn", {offset, 1, offset + 1},
          {offset + 1, 1, offset + 2}};
}

void addNode(ExpressionGraph &graph, std::string id, ExpressionKind kind) {
  graph.nodes.push_back(
      {origin(), ExpressionId{std::move(id)}, kind,
       "compatibility:must-never-be-read"});
}

void addEdge(ExpressionGraph &graph, std::string parent, std::string child,
             std::string role) {
  graph.edges.push_back({origin(), ExpressionId{std::move(parent)},
                         ExpressionId{std::move(child)}, std::move(role)});
}

struct ResolverFixture {
  std::unordered_map<std::string, HirTypeId> types;
  std::unordered_map<std::string, HirConstValue> literals;
  std::unordered_map<std::string, HirResolvedName> names;
  std::unordered_map<std::string, HirUnaryOperator> unary;
  std::unordered_map<std::string, HirBinaryOperator> binary;
  std::unordered_map<std::string, HirAssignmentOperator> assignments;
  std::unordered_map<std::string, HirTypeId> casts;
  std::unordered_map<std::string, HirResolvedCall> calls;
  std::unordered_map<std::string, HirResolvedField> fields;
  std::unordered_map<std::string, HirResolvedAggregate> aggregates;
  std::unordered_map<std::string, HirResolvedRange> ranges;

  HirExpressionResolvers resolvers() const {
    HirExpressionResolvers result;
    result.span = [](const ExpressionNode &) { return span(); };
    result.type = [this](const ExpressionNode &node)
        -> std::optional<HirTypeId> {
      const auto found = types.find(node.id.value);
      return found == types.end() ? std::optional<HirTypeId>(HirTypeId{0})
                                  : found->second;
    };
    result.literal = [this](const ExpressionNode &node)
        -> std::optional<HirConstValue> {
      const auto found = literals.find(node.id.value);
      return found == literals.end() ? std::nullopt
                                     : std::optional<HirConstValue>(found->second);
    };
    result.name = [this](const ExpressionNode &node)
        -> std::optional<HirResolvedName> {
      const auto found = names.find(node.id.value);
      return found == names.end() ? std::nullopt
                                  : std::optional<HirResolvedName>(found->second);
    };
    result.unary = [this](const ExpressionNode &node)
        -> std::optional<HirUnaryOperator> {
      const auto found = unary.find(node.id.value);
      return found == unary.end() ? std::nullopt
                                  : std::optional<HirUnaryOperator>(found->second);
    };
    result.binary = [this](const ExpressionNode &node)
        -> std::optional<HirBinaryOperator> {
      const auto found = binary.find(node.id.value);
      return found == binary.end()
                 ? std::nullopt
                 : std::optional<HirBinaryOperator>(found->second);
    };
    result.assignment = [this](const ExpressionNode &node)
        -> std::optional<HirAssignmentOperator> {
      const auto found = assignments.find(node.id.value);
      return found == assignments.end()
                 ? std::nullopt
                 : std::optional<HirAssignmentOperator>(found->second);
    };
    result.castTarget = [this](const ExpressionNode &node)
        -> std::optional<HirTypeId> {
      const auto found = casts.find(node.id.value);
      return found == casts.end() ? std::nullopt
                                  : std::optional<HirTypeId>(found->second);
    };
    result.call = [this](const ExpressionNode &node)
        -> std::optional<HirResolvedCall> {
      const auto found = calls.find(node.id.value);
      return found == calls.end() ? std::nullopt
                                  : std::optional<HirResolvedCall>(found->second);
    };
    result.field = [this](const ExpressionNode &node)
        -> std::optional<HirResolvedField> {
      const auto found = fields.find(node.id.value);
      return found == fields.end()
                 ? std::nullopt
                 : std::optional<HirResolvedField>(found->second);
    };
    result.aggregate = [this](const ExpressionNode &node)
        -> std::optional<HirResolvedAggregate> {
      const auto found = aggregates.find(node.id.value);
      return found == aggregates.end()
                 ? std::nullopt
                 : std::optional<HirResolvedAggregate>(found->second);
    };
    result.range = [this](const ExpressionNode &node)
        -> std::optional<HirResolvedRange> {
      const auto found = ranges.find(node.id.value);
      return found == ranges.end()
                 ? std::nullopt
                 : std::optional<HirResolvedRange>(found->second);
    };
    return result;
  }
};

template <typename Payload>
const Payload &payload(const HirModule &module, const LoweringContext &context,
                       std::string_view source) {
  const auto id = context.lookup(ExpressionId{std::string(source)});
  expect(id.has_value(), "source expression should be bound");
  const auto *expression = module.find(*id);
  expect(expression != nullptr, "bound HIR expression should exist");
  const auto *value = std::get_if<Payload>(&expression->payload);
  expect(value != nullptr, "HIR expression payload has the expected type");
  return *value;
}

MirValueResolvers mirResolvers() {
  MirValueResolvers resolvers;
  resolvers.local = [](std::uint32_t local) {
    return std::optional<MirLocalId>(MirLocalId{local + 10});
  };
  resolvers.temporary = [](HirExpressionId expression, HirTypeId) {
    return std::optional<MirLocalId>(MirLocalId{expression.value + 100});
  };
  resolvers.function = [](HirDeclarationId declaration) {
    return std::optional<HirFunctionId>(HirFunctionId{declaration.value + 20});
  };
  resolvers.aggregateKind = [](HirDeclarationId declaration)
      -> std::optional<MirAggregateKind> {
    if (declaration == HirDeclarationId{30})
      return MirAggregateKind::Struct;
    if (declaration == HirDeclarationId{31} ||
        declaration == HirDeclarationId{32})
      return MirAggregateKind::EnumVariant;
    return std::nullopt;
  };
  return resolvers;
}

void testScalarHirAndMirRvalues() {
  ExpressionGraph graph;
  for (const auto &[id, kind] :
       std::vector<std::pair<std::string, ExpressionKind>>{
           {"int", ExpressionKind::LiteralInt},
           {"float", ExpressionKind::LiteralFloat},
           {"bool", ExpressionKind::LiteralBool},
           {"char", ExpressionKind::LiteralChar},
           {"string", ExpressionKind::LiteralString},
           {"unit", ExpressionKind::Unit},
           {"local", ExpressionKind::Name},
           {"decl", ExpressionKind::Name},
           {"neg", ExpressionKind::Prefix},
           {"deref", ExpressionKind::Prefix},
           {"binary", ExpressionKind::Binary},
           {"compare", ExpressionKind::Compare},
           {"range", ExpressionKind::Range},
           {"cast", ExpressionKind::Cast},
           {"paren", ExpressionKind::Paren},
           {"paren.value", ExpressionKind::LiteralInt},
           {"move", ExpressionKind::Move},
           {"move.local", ExpressionKind::Name},
           {"mut", ExpressionKind::Mut},
           {"mut.local", ExpressionKind::Name},
           {"return", ExpressionKind::Return},
           {"all", ExpressionKind::Tuple}}) {
    addNode(graph, id, kind);
  }
  addEdge(graph, "neg", "int", "operand");
  addEdge(graph, "deref", "local", "operand");
  addEdge(graph, "binary", "int", "left");
  addEdge(graph, "binary", "local", "right");
  addEdge(graph, "compare", "binary", "left");
  addEdge(graph, "compare", "int", "right");
  addEdge(graph, "range", "int", "left");
  addEdge(graph, "range", "local", "right");
  addEdge(graph, "cast", "int", "value");
  addEdge(graph, "paren", "paren.value", "inner");
  addEdge(graph, "move", "move.local", "operand");
  addEdge(graph, "mut", "mut.local", "operand");
  addEdge(graph, "return", "int", "value");
  const std::vector<std::string> elements = {
      "float",  "bool",  "char",  "string", "unit",  "decl", "neg",
      "deref",  "binary", "compare", "range", "cast", "paren", "move",
      "mut",    "return"};
  for (std::size_t index = 0; index < elements.size(); ++index)
    addEdge(graph, "all", elements[index], "element" + std::to_string(index));

  ResolverFixture fixture;
  fixture.literals = {{"int", std::int64_t{7}},
                      {"float", 3.5},
                      {"bool", true},
                      {"char", char32_t{'z'}},
                      {"string", std::string{"typed"}},
                      {"paren.value", std::int64_t{9}}};
  fixture.names = {{"local", HirResolvedLocal{1}},
                   {"decl", HirResolvedDeclaration{HirDeclarationId{8}, {}}},
                   {"move.local", HirResolvedLocal{2}},
                   {"mut.local", HirResolvedLocal{3}}};
  fixture.unary = {{"neg", HirUnaryOperator::Negate},
                   {"deref", HirUnaryOperator::Dereference}};
  fixture.binary = {{"binary", HirBinaryOperator::Multiply},
                    {"compare", HirBinaryOperator::GreaterEqual}};
  fixture.ranges = {{"range", {HirDirectCallTarget{HirFunctionId{4}}, {}}}};
  fixture.casts = {{"cast", HirTypeId{2}}};

  HirModule module;
  LoweringContext context(module);
  const auto lowered = lowerHirExpression(graph, {}, ExpressionId{"all"},
                                          context, fixture.resolvers());
  expect(lowered.accepted(), "scalar HIR graph should lower");
  expect(std::get<std::int64_t>(
             payload<HirLiteralExpression>(module, context, "int")
                 .literal.value) == 7,
         "literal callback should determine the semantic constant");
  expect(payload<HirLocalExpression>(module, context, "local").local == 1,
         "name callback should resolve locals");
  expect(payload<HirDeclarationExpression>(module, context, "decl")
             .declaration == HirDeclarationId{8},
         "name callback should resolve declarations");
  expect(payload<HirUnaryExpression>(module, context, "neg").operation ==
             HirUnaryOperator::Negate,
         "unary callback should determine the operator");
  expect(payload<HirBinaryExpression>(module, context, "compare").operation ==
             HirBinaryOperator::GreaterEqual,
         "compare should lower through the typed binary resolver");
  expect(std::holds_alternative<HirDirectCallTarget>(
             payload<HirCallExpression>(module, context, "range").target),
         "range should lower to its resolved semantic call");
  expect(payload<HirCastExpression>(module, context, "cast").target ==
             HirTypeId{2},
         "cast target should come from its resolver");
  const auto moveId = context.lookup(ExpressionId{"move"});
  expect(moveId && module.find(*moveId)->access == AccessMode::Move,
         "move should be represented as moving HIR access");
  expect(payload<HirBorrowExpression>(module, context, "mut").access ==
             AccessMode::BorrowMutable,
         "mut access should lower to a mutable borrow");
  expect(payload<HirReturnExpression>(module, context, "return")
             .value.has_value(),
         "return value should lower concretely");

  const auto mir = mirResolvers();
  const auto binaryId = context.lookup(ExpressionId{"binary"});
  const auto binary = lowerMirRvalue(module, *binaryId, mir);
  expect(binary.accepted() &&
             std::get<MirBinaryRvalue>(*binary.value).operation ==
                 HirBinaryOperator::Multiply,
         "binary HIR should produce a MIR binary rvalue");
  const auto cast = lowerMirRvalue(
      module, *context.lookup(ExpressionId{"cast"}), mir);
  expect(cast.accepted() &&
             std::get<MirCastRvalue>(*cast.value).target == HirTypeId{2},
         "cast HIR should produce a MIR cast rvalue");
  const auto functionValue = lowerMirRvalue(
      module, *context.lookup(ExpressionId{"decl"}), mir);
  expect(functionValue.accepted() &&
             std::get<MirFunctionOperand>(
                 std::get<MirUseRvalue>(*functionValue.value).operand)
                     .function == HirFunctionId{28},
         "declaration value should use the explicit MIR function resolver");
  const auto dereferenced = lowerMirPlace(
      module, *context.lookup(ExpressionId{"deref"}), AccessMode::Read, mir);
  expect(dereferenced.accepted() &&
             dereferenced.value->local == MirLocalId{11} &&
             dereferenced.value->projections.size() == 1 &&
             std::holds_alternative<MirDerefProjection>(
                 dereferenced.value->projections.front()),
         "dereference should extend the resolved local place");
  const auto moved = lowerMirRvalue(module, *moveId, mir);
  expect(moved.accepted() &&
             std::holds_alternative<MirMoveOperand>(
                 std::get<MirUseRvalue>(*moved.value).operand),
         "moving HIR access should produce a MIR move operand");
  const auto borrowed = lowerMirRvalue(
      module, *context.lookup(ExpressionId{"mut"}), mir);
  expect(borrowed.accepted() &&
             std::get<MirBorrowRvalue>(*borrowed.value).access ==
                 AccessMode::BorrowMutable,
         "mutable HIR borrow should produce a MIR borrow rvalue");
  const auto tuple = lowerMirRvalue(module, *lowered.expression, mir);
  expect(tuple.accepted() &&
             std::get<MirAggregateRvalue>(*tuple.value).kind ==
                 MirAggregateKind::Tuple,
         "tuple HIR should produce a MIR tuple aggregate");
}

void testCallsAggregatesPlacesAndAssignments() {
  ExpressionGraph graph;
  for (const auto &[id, kind] :
       std::vector<std::pair<std::string, ExpressionKind>>{
           {"one", ExpressionKind::LiteralInt},
           {"two", ExpressionKind::LiteralInt},
           {"callee", ExpressionKind::Name},
           {"receiver", ExpressionKind::Name},
           {"direct", ExpressionKind::Call},
           {"method", ExpressionKind::MethodCall},
           {"static", ExpressionKind::TypeStaticCall},
           {"indirect.callee", ExpressionKind::Name},
           {"indirect", ExpressionKind::Call},
           {"struct", ExpressionKind::StructLiteral},
           {"variant", ExpressionKind::VariantLiteral},
           {"variant.value", ExpressionKind::VariantValue},
           {"base", ExpressionKind::Name},
           {"field", ExpressionKind::Field},
           {"index", ExpressionKind::Index},
           {"assign.target", ExpressionKind::Name},
           {"assign", ExpressionKind::Assignment},
           {"compound.target", ExpressionKind::Name},
           {"compound", ExpressionKind::Assignment},
           {"all", ExpressionKind::Tuple}}) {
    addNode(graph, id, kind);
  }
  addEdge(graph, "direct", "callee", "callee");
  addEdge(graph, "direct", "one", "arg0");
  addEdge(graph, "method", "receiver", "receiver");
  addEdge(graph, "method", "two", "arg0");
  addEdge(graph, "static", "one", "arg0");
  addEdge(graph, "static", "two", "arg1");
  addEdge(graph, "indirect", "indirect.callee", "callee");
  addEdge(graph, "indirect", "one", "arg0");
  addEdge(graph, "struct", "two", "field:y");
  addEdge(graph, "struct", "one", "field:x");
  addEdge(graph, "variant", "one", "field:value");
  addEdge(graph, "field", "base", "base");
  addEdge(graph, "index", "field", "base");
  addEdge(graph, "index", "two", "index");
  addEdge(graph, "assign", "assign.target", "target");
  addEdge(graph, "assign", "one", "value");
  addEdge(graph, "compound", "compound.target", "target");
  addEdge(graph, "compound", "two", "value");
  const std::vector<std::string> roots = {
      "direct", "method", "static", "indirect", "struct", "variant",
      "variant.value", "index", "assign", "compound"};
  for (std::size_t index = 0; index < roots.size(); ++index)
    addEdge(graph, "all", roots[index], "element" + std::to_string(index));

  ResolverFixture fixture;
  fixture.literals = {{"one", std::int64_t{1}}, {"two", std::int64_t{2}}};
  fixture.names = {{"receiver", HirResolvedLocal{1}},
                   {"indirect.callee", HirResolvedLocal{2}},
                   {"base", HirResolvedLocal{3}},
                   {"assign.target", HirResolvedLocal{4}},
                   {"compound.target", HirResolvedLocal{5}}};
  fixture.calls = {
      {"direct", {HirDirectCallTarget{HirFunctionId{10}}, {}, false}},
      {"method", {HirDirectCallTarget{HirFunctionId{11}}, {}, true}},
      {"static", {HirDirectCallTarget{HirFunctionId{12}}, {}, false}},
      {"indirect", {HirIndirectCall{}, {}, false}},
  };
  fixture.aggregates = {
      {"struct", {HirDeclarationId{30}, {}, {"field:x", "field:y"}}},
      {"variant",
       {HirDeclarationId{31}, {}, {"field:value"}, std::uint32_t{0}}},
      {"variant.value",
       {HirDeclarationId{32}, {}, {}, std::uint32_t{1}}},
  };
  fixture.fields = {{"field", {"items", 4}}};
  fixture.assignments = {{"assign", HirAssignmentOperator::Assign},
                         {"compound", HirAssignmentOperator::Add}};

  HirModule module;
  module.declarations = {
      {HirDeclarationId{31}, span(), "PayloadChoice",
       HirEnumDeclaration{
           {}, {{span(), "WithValue", 17,
                 {{span(), "value", HirTypeId{0}, 0}}}}}},
      {HirDeclarationId{32}, span(), "UnitChoice",
       HirEnumDeclaration{
           {}, {{span(), "First", 3, {}}, {span(), "Second", 29, {}}}}},
  };
  LoweringContext context(module);
  const auto lowered = lowerHirExpression(graph, {}, ExpressionId{"all"},
                                          context, fixture.resolvers());
  expect(lowered.accepted(), "call, aggregate, and place graph should lower");
  const auto &method = payload<HirCallExpression>(module, context, "method");
  expect(method.arguments.size() == 2,
         "method receiver should precede explicit arguments");
  const auto &indirect =
      payload<HirCallExpression>(module, context, "indirect");
  expect(std::holds_alternative<HirIndirectCallTarget>(indirect.target),
         "indirect call should retain its lowered callee expression");
  const auto &structure =
      payload<HirCallExpression>(module, context, "struct");
  const auto firstField = module.find(structure.arguments.front());
  expect(std::get<std::int64_t>(
             std::get<HirLiteralExpression>(firstField->payload).literal.value) ==
             1,
         "aggregate resolver field order should control constructor arguments");
  const auto &variantCall =
      payload<HirCallExpression>(module, context, "variant");
  const auto *variantTarget =
      std::get_if<HirConstructorCallTarget>(&variantCall.target);
  expect(variantTarget != nullptr &&
             variantTarget->enumVariantIndex == std::uint32_t{0},
         "HIR constructor should retain the resolved enum variant index");

  const auto mir = mirResolvers();
  const auto structValue = lowerMirRvalue(
      module, *context.lookup(ExpressionId{"struct"}), mir);
  expect(structValue.accepted() &&
             std::get<MirAggregateRvalue>(*structValue.value).kind ==
                 MirAggregateKind::Struct,
         "struct constructor should lower to aggregate rvalue");
  const auto variant = lowerMirRvalue(
      module, *context.lookup(ExpressionId{"variant"}), mir);
  const auto *variantAggregate =
      variant.accepted()
          ? std::get_if<MirAggregateRvalue>(&*variant.value)
          : nullptr;
  expect(variantAggregate != nullptr && variantAggregate->enumVariant &&
             variantAggregate->enumVariant->variantIndex == 0 &&
             variantAggregate->enumVariant->discriminant == 17 &&
             variantAggregate->fields.size() == 1,
         "payload enum constructor should lower explicit identity and payload");
  const auto variantValue = lowerMirRvalue(
      module, *context.lookup(ExpressionId{"variant.value"}), mir);
  const auto *unitAggregate =
      variantValue.accepted()
          ? std::get_if<MirAggregateRvalue>(&*variantValue.value)
          : nullptr;
  expect(unitAggregate != nullptr && unitAggregate->fields.empty() &&
             unitAggregate->enumVariant &&
             unitAggregate->enumVariant->variantIndex == 1 &&
             unitAggregate->enumVariant->discriminant == 29,
         "unit enum variant should retain its explicit tag without payload");

  const auto place = lowerMirPlace(
      module, *context.lookup(ExpressionId{"index"}), AccessMode::Write, mir);
  expect(place.accepted() && place.value->local == MirLocalId{13} &&
             place.value->projections.size() == 2 &&
             std::holds_alternative<MirFieldProjection>(
                 place.value->projections[0]) &&
             std::holds_alternative<MirConstantIndexProjection>(
                 place.value->projections[1]) &&
             place.value->access == AccessMode::Write,
         "field and constant index should form a writable projected place");

  const auto assign = lowerMirAssignment(
      module, *context.lookup(ExpressionId{"assign"}), mir);
  expect(assign.accepted() &&
             assign.value->destination.access == AccessMode::Write &&
             std::holds_alternative<MirUseRvalue>(assign.value->value),
         "simple assignment should lower to write plus use rvalue");
  const auto compound = lowerMirAssignment(
      module, *context.lookup(ExpressionId{"compound"}), mir);
  expect(compound.accepted() &&
             compound.value->destination.access == AccessMode::ReadWrite &&
             std::get<MirBinaryRvalue>(compound.value->value).operation ==
                 HirBinaryOperator::Add,
         "compound assignment should lower to read-write binary assignment");

  const MirCallSite site{MirBasicBlockId{7}, MirBasicBlockId{8},
                         MirPlace{span(), MirLocalId{9}, {}, AccessMode::Read}};
  for (const std::string_view call : {"direct", "method", "static"}) {
    const auto terminator = lowerMirCallTerminator(
        module, *context.lookup(ExpressionId{std::string(call)}), site, mir);
    expect(terminator.accepted() &&
               std::holds_alternative<MirFunctionOperand>(
                   terminator.value->callee) &&
               terminator.value->destination->access == AccessMode::Write &&
               terminator.value->next.target == MirBasicBlockId{7} &&
               terminator.value->cleanup->target == MirBasicBlockId{8},
           "resolved call should produce a direct MIR call terminator");
  }
  const auto indirectTerminator = lowerMirCallTerminator(
      module, *context.lookup(ExpressionId{"indirect"}), site, mir);
  expect(indirectTerminator.accepted() &&
             std::holds_alternative<MirCopyOperand>(
                 indirectTerminator.value->callee),
         "indirect call should use its callee value as MIR operand");
}

void testStatementBoundaryAndDiagnostics() {
  ExpressionGraph graph;
  addNode(graph, "value", ExpressionKind::LiteralInt);
  ResolverFixture fixture;
  fixture.literals = {{"value", std::int64_t{42}}};
  StatementGraph statements;
  StatementNode statementNode;
  statementNode.origin = origin();
  statementNode.id = StatementId{"statement"};
  statementNode.kind = StatementKind::Expr;
  statements.nodes.push_back(std::move(statementNode));
  statements.expressionEdges.push_back(
      {origin(), StatementId{"statement"}, ExpressionId{"value"}, "value", 0});
  HirModule module;
  LoweringContext context(module);
  const auto selected = lowerHirStatementExpression(
      graph, statements, StatementId{"statement"}, "value", 0, context,
      fixture.resolvers());
  expect(selected.accepted(),
         "statement expression edge should select a typed graph root");

  ExpressionGraph missingChild;
  addNode(missingChild, "binary", ExpressionKind::Binary);
  ResolverFixture binaryFixture;
  binaryFixture.binary = {{"binary", HirBinaryOperator::Add}};
  HirModule missingModule;
  LoweringContext missingContext(missingModule);
  const auto missing = lowerHirExpression(
      missingChild, {}, ExpressionId{"binary"}, missingContext,
      binaryFixture.resolvers());
  expect(!missing.accepted() && !missing.diagnostics.empty() &&
             missing.diagnostics.front().code ==
                 HirExpressionDiagnosticCode::MissingChild,
         "missing binary edges should produce structured diagnostics");

  ExpressionGraph cycle;
  addNode(cycle, "cycle", ExpressionKind::Binary);
  addEdge(cycle, "cycle", "cycle", "left");
  addEdge(cycle, "cycle", "cycle", "right");
  ResolverFixture cycleFixture;
  cycleFixture.binary = {{"cycle", HirBinaryOperator::Add}};
  HirModule cycleModule;
  LoweringContext cycleContext(cycleModule);
  const auto cyclic = lowerHirExpression(cycle, {}, ExpressionId{"cycle"},
                                         cycleContext,
                                         cycleFixture.resolvers());
  expect(!cyclic.accepted(), "cyclic expression graph should be rejected");
  expect(std::any_of(cyclic.diagnostics.begin(), cyclic.diagnostics.end(),
                     [](const auto &diagnostic) {
                       return diagnostic.code ==
                              HirExpressionDiagnosticCode::Cycle;
                     }),
         "cycle rejection should retain a structured cycle code");

  const std::vector<ExpressionKind> unsupportedKinds = {
      ExpressionKind::Unknown,    ExpressionKind::Block,
      ExpressionKind::Closure,    ExpressionKind::AsyncBlock,
      ExpressionKind::TrustBlock, ExpressionKind::Await,
      ExpressionKind::Try,        ExpressionKind::If,
      ExpressionKind::While,      ExpressionKind::For,
      ExpressionKind::Match,
  };
  for (std::size_t index = 0; index < unsupportedKinds.size(); ++index) {
    ExpressionGraph unsupportedGraph;
    addNode(unsupportedGraph, "unsupported" + std::to_string(index),
            unsupportedKinds[index]);
    HirModule unsupportedModule;
    LoweringContext unsupportedContext(unsupportedModule);
    const auto unsupported = lowerHirExpression(
        unsupportedGraph, {}, unsupportedGraph.nodes.front().id,
        unsupportedContext, fixture.resolvers());
    expect(!unsupported.accepted() && unsupported.diagnostics.size() == 1 &&
               unsupported.diagnostics.front().code ==
                   HirExpressionDiagnosticCode::Unsupported,
           "non-value expression kind should have a structured diagnostic");
  }

  HirExpressionResolvers noType = fixture.resolvers();
  noType.type = {};
  HirModule noTypeModule;
  LoweringContext noTypeContext(noTypeModule);
  const auto unresolved = lowerHirExpression(
      graph, {}, ExpressionId{"value"}, noTypeContext, noType);
  expect(!unresolved.accepted() &&
             std::any_of(unresolved.diagnostics.begin(),
                         unresolved.diagnostics.end(), [](const auto &diagnostic) {
                           return diagnostic.code ==
                                  HirExpressionDiagnosticCode::MissingResolver;
                         }),
         "missing type callback should not fall back to compatibility data");

  const auto invalidPlace = lowerMirPlace(
      module, *selected.expression, AccessMode::Write, mirResolvers());
  expect(!invalidPlace.accepted() &&
             invalidPlace.diagnostics.front().code ==
                 MirValueDiagnosticCode::InvalidPlace,
         "literal place should produce a structured MIR diagnostic");
}

} // namespace

int main() {
  try {
    testScalarHirAndMirRvalues();
    testCallsAggregatesPlacesAndAssignments();
    testStatementBoundaryAndDiagnostics();
    std::cout << "hir expression and MIR value lowering tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "hir expression lowering test failed: " << error.what()
              << '\n';
    return 1;
  }
}
