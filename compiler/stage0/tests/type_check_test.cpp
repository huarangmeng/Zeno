#include "../src/type_check.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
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

SourceSpan span(std::uint32_t offset = 0) {
  return {"type_check_test.zn", {offset, 1, offset + 1},
          {offset + 1, 1, offset + 2}};
}

AstOrigin origin(std::string owner = "test") {
  return {"type_check_test.zn", "test", std::move(owner), 1, 1};
}

HirType type(std::uint32_t id, HirTypePayload payload) {
  return {HirTypeId{id}, span(id), std::move(payload)};
}

HirExpression expression(std::uint32_t id, std::uint32_t typeId,
                         HirExpressionPayload payload,
                         AccessMode access = AccessMode::Read) {
  return {HirExpressionId{id}, span(id + 20), HirTypeId{typeId}, access,
          std::move(payload)};
}

HirPattern bindingPattern(std::uint32_t id, std::uint32_t typeId,
                          std::string name) {
  return {HirPatternId{id}, span(id + 40), HirTypeId{typeId},
          HirBindingPattern{std::move(name), HirBindingMode::Value,
                            std::nullopt}};
}

struct Fixture {
  DeclarationGraph declarations;
  TypeGraph types;
  ExpressionGraph expressions;
  StatementGraph statements;
  HirModule module;
  TypeCheckBindings bindings;
};

void addTypedExpression(Fixture &fixture, std::string id, ExpressionKind kind,
                        std::uint32_t hir) {
  fixture.expressions.nodes.push_back(
      {origin(), ExpressionId{id}, kind,
       "compatibility-string:must-never-be-consulted"});
  fixture.bindings.expressions.emplace(std::move(id), HirExpressionId{hir});
}

void addTypedType(Fixture &fixture, std::string id, TypeKind kind,
                  std::uint32_t hir) {
  fixture.types.nodes.push_back(
      {origin(), TypeId{id}, kind,
       "legacy-name-that-is-not-semantic", std::nullopt, false});
  fixture.bindings.types.emplace(std::move(id), HirTypeId{hir});
}

Fixture validFixture() {
  Fixture fixture;
  fixture.module.span = span();
  fixture.module.path = SymbolPath{{"test"}};
  fixture.module.types = {
      type(0, HirPrimitiveType{HirPrimitiveKind::Unit}),
      type(1, HirPrimitiveType{HirPrimitiveKind::Bool}),
      type(2, HirPrimitiveType{HirPrimitiveKind::I32}),
      type(3, HirPrimitiveType{HirPrimitiveKind::String}),
      type(4, HirPrimitiveType{HirPrimitiveKind::Never}),
      type(5, HirTupleType{{HirTypeId{2}, HirTypeId{1}}}),
      type(6, HirArrayType{HirTypeId{2}, 4}),
      type(7, HirReferenceType{HirTypeId{2}, AccessMode::BorrowShared}),
      type(8, HirFunctionType{{HirTypeId{2}}, HirTypeId{2}, false}),
      type(9, HirNamedType{HirDeclarationId{0}, {}}),
      type(10, HirNamedType{HirDeclarationId{3}, {}}),
      type(11, HirNamedType{HirDeclarationId{4},
                            {HirTypeGenericArgument{HirTypeId{2}}}}),
  };

  fixture.module.patterns = {bindingPattern(0, 2, "value")};
  fixture.module.declarations = {
      {HirDeclarationId{0}, span(50), "Point",
       HirStructDeclaration{{}, {{span(51), "x", HirTypeId{2}, 0}}}},
      {HirDeclarationId{1}, span(52), "identity",
       HirFunctionDeclaration{HirFunctionId{0}}},
      {HirDeclarationId{2}, span(53), "main",
       HirFunctionDeclaration{HirFunctionId{1}}},
      {HirDeclarationId{3}, span(54), "Maybe",
       HirEnumDeclaration{
           {}, {{span(55), "Some", 0,
                 {{span(56), "value", HirTypeId{2}, 0}}}}}},
      {HirDeclarationId{4}, span(57), "Box",
       HirStructDeclaration{
           {{span(58), "T", HirGenericParameterKind::Type, std::nullopt}},
           {{span(59), "value", HirTypeId{2}, 0}}}},
  };

  fixture.module.expressions = {
      expression(0, 2, HirLocalExpression{0}),
      expression(1, 2,
                 HirLiteralExpression{{span(61), HirTypeId{2},
                                        HirConstValue{std::int64_t{7}}}}),
      expression(2, 2,
                 HirCallExpression{HirDirectCallTarget{HirFunctionId{0}},
                                   {HirTypeGenericArgument{HirTypeId{2}}},
                                   {HirExpressionId{1}}}),
      expression(3, 9,
                 HirCallExpression{
                     HirConstructorCallTarget{HirDeclarationId{0}}, {},
                     {HirExpressionId{1}}}),
      expression(4, 2,
                 HirFieldExpression{HirExpressionId{3}, "x", 0}),
      expression(5, 2,
                 HirBinaryExpression{HirBinaryOperator::Add,
                                     HirExpressionId{2}, HirExpressionId{4}}),
      expression(6, 10,
                 HirCallExpression{
                     HirConstructorCallTarget{HirDeclarationId{3}, 0}, {},
                     {HirExpressionId{1}}}),
      expression(7, 11,
                 HirCallExpression{
                     HirConstructorCallTarget{HirDeclarationId{4}},
                     {HirTypeGenericArgument{HirTypeId{2}}},
                     {HirExpressionId{1}}}),
  };
  fixture.module.bodies = {
      {HirBodyId{0}, span(70), {}, HirExpressionId{0}},
      {HirBodyId{1}, span(71), {}, HirExpressionId{5}},
  };
  fixture.module.functions = {
      {HirFunctionId{0}, span(80), "identity",
       {{span(83), "T", HirGenericParameterKind::Type, std::nullopt}},
       {{span(81), 0, HirPatternId{0}, HirTypeId{2}, AccessMode::Read}},
       HirTypeId{2}, HirBodyId{0}, HirAbi::Zeno, false, false},
      {HirFunctionId{1}, span(82), "main", {}, {}, HirTypeId{2}, HirBodyId{1},
       HirAbi::Zeno, false, false},
  };

  fixture.declarations.nodes = {
      {origin(), DeclarationId{"d.point"}, DeclarationKind::Struct, "Point",
       std::nullopt, std::nullopt},
      {origin(), DeclarationId{"d.identity"}, DeclarationKind::Function,
       "identity", std::nullopt, std::nullopt},
      {origin(), DeclarationId{"d.main"}, DeclarationKind::Function, "main",
       std::nullopt, std::nullopt},
      {origin(), DeclarationId{"d.maybe"}, DeclarationKind::Enum, "Maybe",
       std::nullopt, std::nullopt},
      {origin(), DeclarationId{"d.box"}, DeclarationKind::Struct, "Box",
       std::nullopt, std::nullopt},
  };
  fixture.bindings.declarations = {
      {"d.point", HirDeclarationId{0}},
      {"d.identity", HirDeclarationId{1}},
      {"d.main", HirDeclarationId{2}},
      {"d.maybe", HirDeclarationId{3}},
      {"d.box", HirDeclarationId{4}},
  };
  addTypedType(fixture, "t.unit", TypeKind::Unit, 0);
  addTypedType(fixture, "t.bool", TypeKind::Path, 1);
  addTypedType(fixture, "t.i32", TypeKind::Path, 2);
  addTypedType(fixture, "t.string", TypeKind::Path, 3);
  addTypedType(fixture, "t.tuple", TypeKind::Tuple, 5);
  addTypedType(fixture, "t.array", TypeKind::Array, 6);
  addTypedType(fixture, "t.ref", TypeKind::Reference, 7);
  addTypedType(fixture, "t.point", TypeKind::Path, 9);
  addTypedType(fixture, "t.maybe", TypeKind::Path, 10);
  addTypedType(fixture, "t.box-i32", TypeKind::Path, 11);
  addTypedExpression(fixture, "e.local", ExpressionKind::Name, 0);
  addTypedExpression(fixture, "e.literal", ExpressionKind::LiteralInt, 1);
  addTypedExpression(fixture, "e.call", ExpressionKind::Call, 2);
  addTypedExpression(fixture, "e.point", ExpressionKind::StructLiteral, 3);
  addTypedExpression(fixture, "e.field", ExpressionKind::Field, 4);
  addTypedExpression(fixture, "e.add", ExpressionKind::Binary, 5);
  addTypedExpression(fixture, "e.some", ExpressionKind::VariantLiteral, 6);
  addTypedExpression(fixture, "e.box", ExpressionKind::StructLiteral, 7);
  return fixture;
}

bool hasDiagnostic(const TypeCheckResult &result, TypeCheckDiagnosticCode code) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [&](const TypeCheckDiagnostic &diagnostic) {
                       return diagnostic.code == code;
                     });
}

std::size_t diagnosticCount(const TypeCheckResult &result,
                            TypeCheckDiagnosticCode code) {
  return static_cast<std::size_t>(std::count_if(
      result.diagnostics.begin(), result.diagnostics.end(),
      [&](const TypeCheckDiagnostic &diagnostic) {
        return diagnostic.code == code;
      }));
}

void testValidProgramAndSymbols() {
  auto fixture = validFixture();
  const auto result =
      checkTypes(fixture.declarations, fixture.types, fixture.expressions,
                 fixture.statements, fixture.module, fixture.bindings);
  if (!result.accepted())
    for (const auto &diagnostic : result.diagnostics)
      std::cerr << static_cast<int>(diagnostic.code) << ": "
                << diagnostic.message << '\n';
  expect(result.accepted(), "well-typed HIR and typed graphs should pass");
  expect(result.diagnostics.empty(), "valid program should be diagnostic-free");
  expect(result.symbols.resolve("Point") != nullptr,
         "declaration symbol should be resolvable");
  expect(result.symbols.find(HirFunctionId{0}) != nullptr,
         "function symbol should be indexed");
  expect(result.symbols.findLocal(0) != nullptr,
         "parameter local should be indexed");
  expect(result.expressionTypes.at(5) == HirTypeId{2},
         "computed expression type should be published");
}

void testStructuralUnificationAndInference() {
  HirModule module;
  module.types = {
      type(0, HirPrimitiveType{HirPrimitiveKind::I32}),
      type(1, HirPrimitiveType{HirPrimitiveKind::Bool}),
      type(2, HirInferredType{77}),
      type(3, HirTupleType{{HirTypeId{2}, HirTypeId{1}}}),
      type(4, HirTupleType{{HirTypeId{0}, HirTypeId{1}}}),
      type(5, HirArrayType{HirTypeId{0}, 4}),
      type(6, HirArrayType{HirTypeId{0}, 8}),
      type(7, HirTupleType{{HirTypeId{2}, HirTypeId{1}}}),
      type(8, HirTupleType{{HirTypeId{0}, HirTypeId{0}}}),
  };
  const auto inferred = unifyHirTypes(module, HirTypeId{3}, HirTypeId{4});
  expect(inferred.compatible && inferred.inferredTypes.at(77) == HirTypeId{0},
         "tuple unification should bind nested inferred variables");
  const auto rejected = unifyHirTypes(module, HirTypeId{5}, HirTypeId{6});
  expect(!rejected.compatible && !rejected.reason.empty(),
         "array length mismatch should reject structurally");
  const auto rolledBack = unifyHirTypes(module, HirTypeId{7}, HirTypeId{8});
  expect(!rolledBack.compatible && rolledBack.inferredTypes.empty(),
         "failed structural unification must roll back partial inference");
}

void testCallAndReturnDiagnostics() {
  auto callFixture = validFixture();
  callFixture.module.expressions[1] =
      expression(1, 1,
                 HirLiteralExpression{{span(90), HirTypeId{1},
                                       HirConstValue{true}}});
  auto result = checkTypes(callFixture.declarations, callFixture.types,
                           callFixture.expressions, callFixture.statements,
                           callFixture.module, callFixture.bindings);
  expect(!result.accepted() &&
             hasDiagnostic(result, TypeCheckDiagnosticCode::TypeMismatch),
         "wrong call argument should produce a type mismatch");

  auto returnFixture = validFixture();
  returnFixture.module.functions[1].returnType = HirTypeId{1};
  result = checkTypes(returnFixture.declarations, returnFixture.types,
                      returnFixture.expressions, returnFixture.statements,
                      returnFixture.module, returnFixture.bindings);
  expect(!result.accepted() &&
             hasDiagnostic(result, TypeCheckDiagnosticCode::TypeMismatch),
         "wrong function return type should be diagnosed");
}

void testGenericAndBindingDiagnostics() {
  auto fixture = validFixture();
  auto &point = std::get<HirStructDeclaration>(
      fixture.module.declarations[0].payload);
  point.genericParameters.push_back(
      {span(100), "T", HirGenericParameterKind::Type, std::nullopt});
  auto result = checkTypes(fixture.declarations, fixture.types,
                           fixture.expressions, fixture.statements,
                           fixture.module, fixture.bindings);
  expect(!result.accepted() &&
             hasDiagnostic(result,
                           TypeCheckDiagnosticCode::InvalidGenericArgument),
         "missing struct generic argument should be diagnosed");

  fixture = validFixture();
  fixture.bindings.types["t.array"] = HirTypeId{2};
  result = checkTypes(fixture.declarations, fixture.types, fixture.expressions,
                      fixture.statements, fixture.module, fixture.bindings);
  expect(!result.accepted() &&
             hasDiagnostic(result, TypeCheckDiagnosticCode::TypeMismatch),
         "typed TypeKind/HIR payload mismatch should be diagnosed");
}

constexpr std::array allExpressionKinds{
    ExpressionKind::Unknown,       ExpressionKind::Assignment,
    ExpressionKind::Binary,        ExpressionKind::Compare,
    ExpressionKind::Name,          ExpressionKind::LiteralInt,
    ExpressionKind::LiteralFloat,  ExpressionKind::LiteralBool,
    ExpressionKind::LiteralChar,   ExpressionKind::LiteralString,
    ExpressionKind::Call,          ExpressionKind::MethodCall,
    ExpressionKind::TypeStaticCall, ExpressionKind::VariantValue,
    ExpressionKind::VariantLiteral, ExpressionKind::Field,
    ExpressionKind::Index,         ExpressionKind::Tuple,
    ExpressionKind::Unit,          ExpressionKind::Paren,
    ExpressionKind::Block,         ExpressionKind::Closure,
    ExpressionKind::AsyncBlock,    ExpressionKind::TrustBlock,
    ExpressionKind::Await,         ExpressionKind::Try,
    ExpressionKind::Return,        ExpressionKind::Range,
    ExpressionKind::Cast,          ExpressionKind::Prefix,
    ExpressionKind::Move,          ExpressionKind::Mut,
    ExpressionKind::If,            ExpressionKind::While,
    ExpressionKind::For,           ExpressionKind::Match,
    ExpressionKind::StructLiteral,
};

constexpr std::array allTypeKinds{
    TypeKind::Unknown, TypeKind::Path,      TypeKind::Generic,
    TypeKind::Tuple,   TypeKind::Array,     TypeKind::Reference,
    TypeKind::Self,    TypeKind::Unit,
};

static_assert(allExpressionKinds.size() ==
              static_cast<std::size_t>(ExpressionKind::StructLiteral) + 1);
static_assert(allTypeKinds.size() ==
              static_cast<std::size_t>(TypeKind::Unit) + 1);

void testExhaustiveTypedKindDiagnosticsWithoutLegacyFacts() {
  ExpressionGraph expressions;
  for (std::size_t index = 0; index < allExpressionKinds.size(); ++index)
    expressions.nodes.push_back(
        {origin(), ExpressionId{"e" + std::to_string(index)},
         allExpressionKinds[index], "fact:pretends-to-be-supported"});
  TypeGraph types;
  for (std::size_t index = 0; index < allTypeKinds.size(); ++index)
    types.nodes.push_back({origin(), TypeId{"t" + std::to_string(index)},
                           allTypeKinds[index], "I32", std::nullopt, false});
  HirModule module;
  module.span = span();
  const auto result = checkTypes({}, types, expressions, {}, module);
  expect(diagnosticCount(
             result, TypeCheckDiagnosticCode::UnsupportedExpressionKind) == 8,
         "every unsupported ExpressionKind should produce an explicit diagnostic");
  expect(diagnosticCount(result,
                         TypeCheckDiagnosticCode::UnsupportedTypeKind) == 1,
         "unknown TypeKind should produce an explicit diagnostic");
}

void run(std::string_view name, void (*test)(), int &failures) {
  try {
    test();
    std::cout << "PASS " << name << '\n';
  } catch (const std::exception &error) {
    ++failures;
    std::cerr << "FAIL " << name << ": " << error.what() << '\n';
  }
}

} // namespace

int main() {
  int failures = 0;
  run("valid program and symbols", testValidProgramAndSymbols, failures);
  run("structural unification and inference",
      testStructuralUnificationAndInference, failures);
  run("call and return diagnostics", testCallAndReturnDiagnostics, failures);
  run("generic and binding diagnostics", testGenericAndBindingDiagnostics,
      failures);
  run("exhaustive typed kind diagnostics",
      testExhaustiveTypedKindDiagnosticsWithoutLegacyFacts, failures);
  return failures == 0 ? 0 : 1;
}
