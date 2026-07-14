#include "../src/hir_pattern_lowering.h"

#include <algorithm>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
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

AstOrigin origin(std::string owner = "patterns") {
  return {"hir_pattern_lowering_test.zn", "test", std::move(owner), 1, 1};
}

SourceSpan span(std::uint32_t offset = 0) {
  return {"hir_pattern_lowering_test.zn",
          {offset, 1, offset + 1},
          {offset + 1, 1, offset + 2}};
}

PatternNode node(std::string id, PatternKind kind, std::string name = {},
                 std::string literal = {}, std::string rangeEnd = {},
                 bool inclusive = false) {
  return {origin(),        PatternId{std::move(id)}, kind,
          std::move(name), std::move(literal),       std::move(rangeEnd),
          inclusive};
}

PatternEdge edge(std::string parent, std::string child, std::string role,
                 std::size_t index) {
  return {origin(), PatternId{std::move(parent)}, PatternId{std::move(child)},
          std::move(role), index};
}

StatementNode statement(std::string id, StatementKind kind, std::size_t index,
                        std::optional<PatternId> pattern = std::nullopt) {
  return {origin("scope"),
          StatementId{std::move(id)},
          kind,
          index,
          {},
          "opaque-subject-must-not-be-read",
          "opaque-type",
          "opaque-pattern",
          "opaque-target",
          "opaque-operation",
          {},
          std::move(pattern)};
}

StatementBodyNode body(std::string id, std::string role) {
  return {origin("scope"), StatementBodyId{std::move(id)},
          StatementBodyKind::Control, std::move(role)};
}

StatementEdge contains(std::string parent, std::string child) {
  return {origin("scope"), StatementBodyId{std::move(parent)},
          StatementId{std::move(child)}, "statement"};
}

StatementBodyEdge childBody(std::string parent, std::string child,
                            std::string role) {
  return {origin("scope"), StatementId{std::move(parent)},
          StatementBodyId{std::move(child)}, std::move(role), 0};
}

struct ResolverFixture {
  std::unordered_map<std::string, HirResolvedPatternBinding> bindings;
  std::unordered_map<std::string, HirConstValue> values;
  std::unordered_map<std::string, HirResolvedTuplePattern> tuples;
  std::unordered_map<std::string, HirResolvedStructPattern> structures;
  std::unordered_map<std::string, HirResolvedVariantPattern> variants;

  HirPatternResolvers resolvers() const {
    HirPatternResolvers result;
    result.span = [](const PatternNode &) {
      return std::optional<SourceSpan>(span());
    };
    result.type = [](const PatternNode &) {
      return std::optional<HirTypeId>(HirTypeId{0});
    };
    result.literal =
        [this](const PatternNode &pattern,
               HirPatternLiteralPart part) -> std::optional<HirConstValue> {
      std::string key = pattern.id.value;
      if (part == HirPatternLiteralPart::RangeLower)
        key += ".lower";
      if (part == HirPatternLiteralPart::RangeUpper)
        key += ".upper";
      const auto found = values.find(key);
      return found == values.end()
                 ? std::nullopt
                 : std::optional<HirConstValue>(found->second);
    };
    result.binding = [this](const PatternNode &pattern)
        -> std::optional<HirResolvedPatternBinding> {
      const auto found = bindings.find(pattern.id.value);
      return found == bindings.end()
                 ? std::nullopt
                 : std::optional<HirResolvedPatternBinding>(found->second);
    };
    result.tuple = [this](const PatternNode &pattern)
        -> std::optional<HirResolvedTuplePattern> {
      const auto found = tuples.find(pattern.id.value);
      return found == tuples.end()
                 ? std::nullopt
                 : std::optional<HirResolvedTuplePattern>(found->second);
    };
    result.structure = [this](const PatternNode &pattern)
        -> std::optional<HirResolvedStructPattern> {
      const auto found = structures.find(pattern.id.value);
      return found == structures.end()
                 ? std::nullopt
                 : std::optional<HirResolvedStructPattern>(found->second);
    };
    result.variant = [this](const PatternNode &pattern)
        -> std::optional<HirResolvedVariantPattern> {
      const auto found = variants.find(pattern.id.value);
      return found == variants.end()
                 ? std::nullopt
                 : std::optional<HirResolvedVariantPattern>(found->second);
    };
    return result;
  }
};

template <typename Payload>
const Payload &payload(const HirModule &module,
                       const HirPatternGraphLoweringResult &result,
                       std::string_view source) {
  const auto id = result.patterns.at(std::string(source));
  const auto *pattern = module.find(id);
  expect(pattern != nullptr, "lowered pattern id must exist in the HIR module");
  const auto *value = std::get_if<Payload>(&pattern->payload);
  expect(value != nullptr,
         "lowered pattern must have the expected HIR payload");
  return *value;
}

bool hasDiagnostic(const auto &result, HirPatternDiagnosticCode code) {
  return std::any_of(
      result.diagnostics.begin(), result.diagnostics.end(),
      [&](const auto &diagnostic) { return diagnostic.code == code; });
}

void addSemanticHeaders(HirModule &module) {
  module.types.push_back(
      {{0}, span(), HirPrimitiveType{HirPrimitiveKind::I32}});
  module.declarations.push_back({{0}, span(), "Point", HirStructDeclaration{}});
  module.declarations.push_back(
      {{1}, span(), "Maybe::Some", HirEnumDeclaration{}});
}

void testEveryPatternKindAndSemanticPayload() {
  PatternGraph graph;
  graph.nodes = {
      node("wild", PatternKind::Wildcard),
      node("move", PatternKind::Binding, "moved"),
      node("ref", PatternKind::Binding, "x"),
      node("refmut", PatternKind::Binding, "code"),
      node("literal", PatternKind::Literal, {}, "42"),
      node("tuple", PatternKind::Tuple),
      node("struct", PatternKind::Struct, "Point"),
      node("variant", PatternKind::Variant, "Maybe::Some"),
      node("range", PatternKind::Range, {}, "0", "9", true),
      node("left", PatternKind::Binding, "choice"),
      node("right", PatternKind::Binding, "choice"),
      node("or", PatternKind::Or),
  };
  graph.edges = {
      edge("tuple", "wild", "element", 0),
      edge("tuple", "move", "element", 1),
      edge("struct", "ref", "field", 0),
      edge("variant", "literal", "payload", 0),
      edge("variant", "refmut", "payload", 1),
      edge("or", "left", "alternative", 0),
      edge("or", "right", "alternative", 1),
  };

  ResolverFixture fixture;
  fixture.bindings = {
      {"move", {1, HirBindingMode::Value, AccessMode::Move}},
      {"ref", {2, HirBindingMode::Ref, AccessMode::BorrowShared}},
      {"refmut", {3, HirBindingMode::RefMut, AccessMode::BorrowMutable}},
      {"left", {4, HirBindingMode::Value, AccessMode::Move}},
      {"right", {4, HirBindingMode::Value, AccessMode::Move}},
  };
  fixture.values = {
      {"literal", HirConstValue{std::int64_t{42}}},
      {"range.lower", HirConstValue{std::int64_t{0}}},
      {"range.upper", HirConstValue{std::int64_t{9}}},
  };
  fixture.tuples["tuple"] = HirResolvedTuplePattern{std::nullopt};
  fixture.structures["struct"] = {
      HirDeclarationId{0}, {}, {{0, "x", 7, true}}, true};
  fixture.variants["variant"] = {
      HirDeclarationId{1},
      {},
      {{0, std::nullopt, 0, false}, {1, std::string("code"), 11, true}}};

  HirModule module;
  addSemanticHeaders(module);
  LoweringContext context(module);
  const auto result = lowerHirPatterns(graph, {}, context, fixture.resolvers());

  expect(result.accepted(), "complete typed pattern graph should lower");
  expect(result.patterns.size() == graph.nodes.size(),
         "every concrete PatternKind node must have a HIR pattern");
  expect(std::holds_alternative<HirWildcardPattern>(
             module.find(result.patterns.at("wild"))->payload) &&
             std::holds_alternative<HirLiteralPattern>(
                 module.find(result.patterns.at("literal"))->payload) &&
             std::holds_alternative<HirRangePattern>(
                 module.find(result.patterns.at("range"))->payload),
         "wildcard, literal, and range must have concrete HIR payloads");

  const auto &binding = payload<HirBindingPattern>(module, result, "move");
  expect(binding.mode == HirBindingMode::Value && result.bindings.size() == 5 &&
             result.bindings.front().access == AccessMode::Move,
         "binding HIR and metadata must preserve value/move semantics");
  expect(payload<HirBindingPattern>(module, result, "ref").mode ==
                 HirBindingMode::Ref &&
             payload<HirBindingPattern>(module, result, "refmut").mode ==
                 HirBindingMode::RefMut,
         "shared and mutable reference binding modes must survive lowering");

  const auto &tuple = payload<HirTuplePattern>(module, result, "tuple");
  const auto &structure = payload<HirStructPattern>(module, result, "struct");
  const auto &variant = payload<HirVariantPattern>(module, result, "variant");
  const auto &orPattern = payload<HirOrPattern>(module, result, "or");
  expect(
      tuple.elements.size() == 2 && !tuple.restIndex &&
          structure.declaration == HirDeclarationId{0} &&
          structure.fields.size() == 1 &&
          structure.fields.front().name == "x" &&
          structure.fields.front().declarationIndex == 7 &&
          structure.fields.front().shorthand && structure.hasRest,
      "tuple and struct shape, field name, field index, and rest must lower");
  expect(variant.variant == HirDeclarationId{1} &&
             variant.positional.size() == 1 && variant.fields.size() == 1 &&
             variant.fields.front().name == "code" &&
             variant.fields.front().declarationIndex == 11 &&
             orPattern.alternatives.size() == 2,
         "variant positional/named payloads and or alternatives must lower");
  expect(
      result.refutability.at("wild") == HirPatternRefutability::Irrefutable &&
          result.refutability.at("tuple") ==
              HirPatternRefutability::Irrefutable &&
          result.refutability.at("variant") ==
              HirPatternRefutability::Refutable &&
          result.refutability.at("or") == HirPatternRefutability::Irrefutable,
      "structural refutability must be computed recursively");
}

void testDiagnosticsAreStructuredAndNoKindIsSkipped() {
  ResolverFixture fixture;

  PatternGraph unknown;
  unknown.nodes.push_back(node("unknown", PatternKind::Unknown));
  HirModule unknownModule;
  addSemanticHeaders(unknownModule);
  LoweringContext unknownContext(unknownModule);
  const auto unsupported = lowerHirPattern(unknown, PatternId{"unknown"},
                                           unknownContext, fixture.resolvers());
  expect(!unsupported.accepted() &&
             hasDiagnostic(unsupported, HirPatternDiagnosticCode::Unsupported),
         "Unknown PatternKind must produce a structured diagnostic");

  PatternGraph missing;
  missing.nodes = {node("binding", PatternKind::Binding, "value")};
  HirModule missingModule;
  addSemanticHeaders(missingModule);
  LoweringContext missingContext(missingModule);
  const auto unresolved = lowerHirPattern(missing, PatternId{"binding"},
                                          missingContext, fixture.resolvers());
  expect(!unresolved.accepted() &&
             hasDiagnostic(unresolved,
                           HirPatternDiagnosticCode::UnresolvedPayload),
         "missing explicit binding payload must not be inferred from its name");

  auto noType = fixture.resolvers();
  noType.type = {};
  PatternGraph wildcard;
  wildcard.nodes.push_back(node("wild", PatternKind::Wildcard));
  HirModule noTypeModule;
  addSemanticHeaders(noTypeModule);
  LoweringContext noTypeContext(noTypeModule);
  const auto missingResolver =
      lowerHirPattern(wildcard, PatternId{"wild"}, noTypeContext, noType);
  expect(
      hasDiagnostic(missingResolver, HirPatternDiagnosticCode::MissingResolver),
      "missing type resolver must have a structured diagnostic");

  PatternGraph badStruct;
  badStruct.nodes = {node("struct", PatternKind::Struct, "Point"),
                     node("field", PatternKind::Wildcard)};
  badStruct.edges = {edge("struct", "field", "field", 0)};
  ResolverFixture badStructFixture;
  badStructFixture.structures["struct"] = {HirDeclarationId{0}, {}, {}, false};
  HirModule badStructModule;
  addSemanticHeaders(badStructModule);
  LoweringContext badStructContext(badStructModule);
  const auto badField =
      lowerHirPattern(badStruct, PatternId{"struct"}, badStructContext,
                      badStructFixture.resolvers());
  expect(!badField.accepted() &&
             hasDiagnostic(badField, HirPatternDiagnosticCode::InvalidPayload),
         "missing field descriptors must reject struct lowering");

  PatternGraph mismatch;
  mismatch.nodes = {node("a", PatternKind::Binding, "x"),
                    node("b", PatternKind::Binding, "y"),
                    node("or", PatternKind::Or)};
  mismatch.edges = {edge("or", "a", "alternative", 0),
                    edge("or", "b", "alternative", 1)};
  ResolverFixture mismatchFixture;
  mismatchFixture.bindings = {
      {"a", {1, HirBindingMode::Value, AccessMode::Read}},
      {"b", {1, HirBindingMode::Value, AccessMode::Read}},
  };
  HirModule mismatchModule;
  addSemanticHeaders(mismatchModule);
  LoweringContext mismatchContext(mismatchModule);
  const auto inconsistent = lowerHirPattern(
      mismatch, PatternId{"or"}, mismatchContext, mismatchFixture.resolvers());
  expect(!inconsistent.accepted() &&
             hasDiagnostic(inconsistent,
                           HirPatternDiagnosticCode::InconsistentOrBindings),
         "or-pattern alternatives must bind identical semantic locals");

  PatternGraph cycle;
  cycle.nodes = {node("cycle", PatternKind::Tuple)};
  cycle.edges = {edge("cycle", "cycle", "element", 0)};
  ResolverFixture cycleFixture;
  cycleFixture.tuples["cycle"] = HirResolvedTuplePattern{};
  HirModule cycleModule;
  addSemanticHeaders(cycleModule);
  LoweringContext cycleContext(cycleModule);
  const auto cyclic = lowerHirPattern(cycle, PatternId{"cycle"}, cycleContext,
                                      cycleFixture.resolvers());
  expect(!cyclic.accepted() &&
             hasDiagnostic(cyclic, HirPatternDiagnosticCode::Cycle),
         "cyclic PatternGraph must be diagnosed instead of skipped");
}

void testStatementPatternScopes() {
  PatternGraph patterns;
  patterns.nodes = {
      node("local", PatternKind::Binding, "local"),
      node("if-binding", PatternKind::Binding, "ifValue"),
      node("if", PatternKind::Variant, "Maybe::Some"),
      node("while-binding", PatternKind::Binding, "whileValue"),
      node("while", PatternKind::Variant, "Maybe::Some"),
      node("arm-binding", PatternKind::Binding, "armValue"),
      node("arm", PatternKind::Variant, "Maybe::Some"),
  };
  patterns.edges = {
      edge("if", "if-binding", "payload", 0),
      edge("while", "while-binding", "payload", 0),
      edge("arm", "arm-binding", "payload", 0),
  };

  ResolverFixture fixture;
  fixture.bindings = {
      {"local", {1, HirBindingMode::Value, AccessMode::Read}},
      {"if-binding", {2, HirBindingMode::Value, AccessMode::Move}},
      {"while-binding", {3, HirBindingMode::Ref, AccessMode::BorrowShared}},
      {"arm-binding", {4, HirBindingMode::RefMut, AccessMode::BorrowMutable}},
  };
  for (const std::string id : {"if", "while", "arm"})
    fixture.variants[id] = {
        HirDeclarationId{1}, {}, {{0, std::nullopt, 0, false}}};

  StatementGraph statements;
  statements.bodyNodes = {
      body("root", "function"), body("then", "then"),   body("else", "else"),
      body("loop", "body"),     body("match", "match"), body("arm-body", "arm"),
  };
  statements.nodes = {
      statement("local-stmt", StatementKind::Val, 0, PatternId{"local"}),
      statement("if-stmt", StatementKind::IfPattern, 1, PatternId{"if"}),
      statement("while-stmt", StatementKind::WhilePattern, 2,
                PatternId{"while"}),
      statement("match-stmt", StatementKind::Match, 3),
      statement("arm-stmt", StatementKind::MatchArm, 0, PatternId{"arm"}),
  };
  statements.edges = {
      contains("root", "local-stmt"), contains("root", "if-stmt"),
      contains("root", "while-stmt"), contains("root", "match-stmt"),
      contains("match", "arm-stmt"),
  };
  statements.bodyEdges = {
      childBody("if-stmt", "then", "then"),
      childBody("if-stmt", "else", "else"),
      childBody("while-stmt", "loop", "body"),
      childBody("match-stmt", "match", "match"),
      childBody("arm-stmt", "arm-body", "arm"),
  };

  HirModule module;
  addSemanticHeaders(module);
  LoweringContext context(module);
  const auto result =
      lowerHirPatterns(patterns, statements, context, fixture.resolvers());
  expect(result.accepted() && result.scopes.size() == 4,
         "local, if, while, and match-arm scopes should be derived");

  const auto findScope = [&](std::string_view id) -> const HirPatternScope & {
    const auto found = std::find_if(
        result.scopes.begin(), result.scopes.end(),
        [&](const auto &scope) { return scope.statement.value == id; });
    if (found == result.scopes.end())
      throw TestFailure("expected pattern scope was not produced");
    return *found;
  };
  const auto &local = findScope("local-stmt");
  const auto &ifScope = findScope("if-stmt");
  const auto &whileScope = findScope("while-stmt");
  const auto &armScope = findScope("arm-stmt");
  expect(local.kind == HirPatternScopeKind::RemainderOfBody &&
             local.body.value == "root" && local.firstStatementIndex == 1 &&
             local.bindings.front().local == 1,
         "local binding must begin after its declaration in the parent body");
  expect(ifScope.body.value == "then" &&
             ifScope.bindings.front().access == AccessMode::Move &&
             std::none_of(
                 result.scopes.begin(), result.scopes.end(),
                 [](const auto &scope) { return scope.body.value == "else"; }),
         "if-pattern bindings must be visible only in the then body");
  expect(whileScope.body.value == "loop" &&
             whileScope.bindings.front().mode == HirBindingMode::Ref,
         "while-pattern bindings must be visible in the loop body");
  expect(armScope.body.value == "arm-body" && armScope.visibleInGuard &&
             armScope.kind == HirPatternScopeKind::GuardAndChildBody &&
             armScope.bindings.front().mode == HirBindingMode::RefMut,
         "match-arm bindings must cover its guard and arm body");

  PatternGraph refutablePattern;
  refutablePattern.nodes = {node("literal", PatternKind::Literal, {}, "1")};
  ResolverFixture refutableFixture;
  refutableFixture.values["literal"] = HirConstValue{std::int64_t{1}};
  StatementGraph refutableStatements;
  refutableStatements.bodyNodes = {body("root", "function")};
  refutableStatements.nodes = {
      statement("bad-local", StatementKind::Val, 0, PatternId{"literal"})};
  refutableStatements.edges = {contains("root", "bad-local")};
  HirModule refutableModule;
  addSemanticHeaders(refutableModule);
  LoweringContext refutableContext(refutableModule);
  const auto rejected =
      lowerHirPatterns(refutablePattern, refutableStatements, refutableContext,
                       refutableFixture.resolvers());
  expect(
      !rejected.accepted() &&
          hasDiagnostic(rejected, HirPatternDiagnosticCode::RefutablePattern),
      "refutable local declaration patterns must be rejected explicitly");
}

} // namespace

int main() {
  try {
    testEveryPatternKindAndSemanticPayload();
    testDiagnosticsAreStructuredAndNoKindIsSkipped();
    testStatementPatternScopes();
    std::cout << "HIR pattern lowering tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "HIR pattern lowering test failed: " << error.what() << '\n';
    return 1;
  }
}
