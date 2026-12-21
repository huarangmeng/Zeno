#include "../src/type_check.h"
#include "../src/hir_semantics.h"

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
  return {"TypeCheckTest.zn", {offset, 1, offset + 1},
          {offset + 1, 1, offset + 2}};
}

AstOrigin origin(std::string owner = "test") {
  return {"TypeCheckTest.zn", "test", std::move(owner), 1, 1};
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
      {origin(), ExpressionId{id}, kind});
  fixture.bindings.expressions.emplace(std::move(id), HirExpressionId{hir});
}

void addTypedType(Fixture &fixture, std::string id, TypeKind kind,
                  std::uint32_t hir) {
  fixture.types.nodes.push_back(
      {origin(), TypeId{id}, kind,
       "unused-name-that-is-not-semantic", std::nullopt, false});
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

void testExhaustiveTypedKindDiagnostics() {
  ExpressionGraph expressions;
  for (std::size_t index = 0; index < allExpressionKinds.size(); ++index)
    expressions.nodes.push_back(
        {origin(), ExpressionId{"e" + std::to_string(index)},
         allExpressionKinds[index]});
  TypeGraph types;
  for (std::size_t index = 0; index < allTypeKinds.size(); ++index)
    types.nodes.push_back({origin(), TypeId{"t" + std::to_string(index)},
                           allTypeKinds[index], "I32", std::nullopt, false});
  HirModule module;
  module.span = span();
  const auto result = checkTypes({}, types, expressions, {}, module);
  // Await, Try, While and For now have semantic HIR representations; closure,
  // async block, trust block and unknown remain explicitly unsupported.
  expect(diagnosticCount(
             result, TypeCheckDiagnosticCode::UnsupportedExpressionKind) == 4,
         "every unsupported ExpressionKind should produce an explicit diagnostic");
  expect(diagnosticCount(result,
                         TypeCheckDiagnosticCode::UnsupportedTypeKind) == 1,
         "unknown TypeKind should produce an explicit diagnostic");
}

struct MiniModule {
  HirModule module;
  std::function<SourceSpan()> nextSpan = [this]() {
    return span(static_cast<std::uint32_t>(module.types.size() +
                                          module.expressions.size() +
                                          module.functions.size()));
  };

  HirTypeId addType(HirTypePayload payload) {
    const HirTypeId id{static_cast<std::uint32_t>(module.types.size())};
    module.types.push_back({id, nextSpan(), std::move(payload)});
    return id;
  }

  HirTypeId primitive(HirPrimitiveKind kind) {
    return addType(HirPrimitiveType{kind});
  }

  HirDeclarationId addDeclaration(std::string name,
                                  HirDeclarationPayload payload) {
    const HirDeclarationId id{
        static_cast<std::uint32_t>(module.declarations.size())};
    module.declarations.push_back(
        {id, nextSpan(), std::move(name), std::move(payload)});
    return id;
  }

  HirDeclarationId addStruct(std::string name,
                             std::vector<HirFieldDeclaration> fields = {},
                             HirViewKind view = HirViewKind::None,
                             bool copy = false,
                             HirBuiltinTypeRole role = HirBuiltinTypeRole::None,
                             bool autoProject = false,
                             std::vector<HirGenericParameter> generics = {},
                             std::vector<HirAnnotation> annotations = {}) {
    HirStructDeclaration declaration;
    declaration.genericParameters = std::move(generics);
    declaration.fields = std::move(fields);
    declaration.viewKind = view;
    declaration.isCopy = copy;
    declaration.builtinRole = role;
    declaration.autoProjectValue = autoProject;
    declaration.annotations = std::move(annotations);
    return addDeclaration(std::move(name), std::move(declaration));
  }

  HirPatternId addPattern(HirTypeId type, std::optional<std::uint32_t> local,
                          std::string name = "binding") {
    const HirPatternId id{
        static_cast<std::uint32_t>(module.patterns.size())};
    module.patterns.push_back(
        {id, nextSpan(), type,
         HirBindingPattern{std::move(name), HirBindingMode::Value,
                           std::nullopt, local}});
    return id;
  }

  HirExpressionId addExpression(HirTypeId type, HirExpressionPayload payload,
                                AccessMode access = AccessMode::Read) {
    const HirExpressionId id{
        static_cast<std::uint32_t>(module.expressions.size())};
    module.expressions.push_back(
        {id, nextSpan(), type, access, std::move(payload)});
    return id;
  }

  HirBodyId addBody(std::vector<HirStatement> statements = {},
                    std::optional<HirExpressionId> tail = std::nullopt) {
    const HirBodyId id{static_cast<std::uint32_t>(module.bodies.size())};
    module.bodies.push_back({id, nextSpan(), std::move(statements), tail});
    return id;
  }

  HirFunctionId addFunction(
      std::string name, std::vector<HirParameter> parameters,
      HirTypeId returnType, std::optional<HirBodyId> body,
      HirReturnMode mode = HirReturnMode::Owned, bool explicitFrom = false,
      std::vector<HirSourcePath> sources = {}, bool isAsync = false,
      bool isExtern = false, bool isInterfaceMethod = false,
      std::vector<HirAnnotation> annotations = {}) {
    const HirFunctionId id{
        static_cast<std::uint32_t>(module.functions.size())};
    HirFunction function;
    function.id = id;
    function.span = nextSpan();
    function.name = std::move(name);
    function.parameters = std::move(parameters);
    function.returnType = returnType;
    function.body = body;
    function.returnMode = mode;
    function.hasExplicitFrom = explicitFrom;
    function.returnSources = std::move(sources);
    function.isAsync = isAsync;
    function.isExtern = isExtern;
    function.isInterfaceMethod = isInterfaceMethod;
    function.annotations = std::move(annotations);
    module.functions.push_back(std::move(function));
    return id;
  }
};

HirParameter makeParam(MiniModule &mini, std::uint32_t local, HirTypeId type,
                       AccessMode access = AccessMode::Read,
                       bool isSelf = false) {
  return {mini.nextSpan(), local, mini.addPattern(type, local, "p"),
          type, access, isSelf};
}

HirSourcePath fromParam(MiniModule &mini, std::uint32_t index,
                        std::vector<HirSourceSegment> fields = {},
                        bool self = false) {
  HirSourcePath path;
  path.parameter = index;
  path.self = self;
  path.fields = std::move(fields);
  path.span = mini.nextSpan();
  return path;
}

HirStatement letStatement(MiniModule &mini, HirPatternId pattern,
                          HirExpressionId initializer, bool mutableBinding,
                          std::optional<HirTypeId> annotation = std::nullopt) {
  return {mini.nextSpan(),
          HirLetStatement{pattern, annotation, initializer, mutableBinding}};
}

HirStatement exprStatement(MiniModule &mini, HirExpressionId expression) {
  return {mini.nextSpan(), HirExpressionStatement{expression}};
}

bool hasTypeDiagnostic(const TypeCheckResult &result,
                       TypeCheckDiagnosticCode code) {
  return hasDiagnostic(result, code);
}

void testThreeLayerViewPlacement() {
  MiniModule mini;
  const auto u8 = mini.primitive(HirPrimitiveKind::U8);
  const auto textDecl =
      mini.addStruct("Text", {}, HirViewKind::None, true,
                     HirBuiltinTypeRole::Text);
  const auto text = mini.addType(HirNamedType{textDecl, {}});
  const auto sliceDecl = mini.addStruct(
      "MutSlice", {}, HirViewKind::None, false,
      HirBuiltinTypeRole::MutSlice, false,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto mutSlice = mini.addType(
      HirNamedType{sliceDecl, {HirTypeGenericArgument{u8}}});
  const auto optionDecl = mini.addStruct(
      "Option", {}, HirViewKind::None, true, HirBuiltinTypeRole::Option, false,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto optionText = mini.addType(
      HirNamedType{optionDecl, {HirTypeGenericArgument{text}}});

  const auto good = mini.addStruct("GoodView",
                                   {{span(), "input", text, 0}},
                                   HirViewKind::Shared, true);
  const auto badPlain = mini.addStruct("BadPlain",
                                       {{span(), "text", text, 0}});
  const auto badView = mini.addStruct("BadView",
                                      {{span(), "data", mutSlice, 0}},
                                      HirViewKind::Shared);
  mini.addStruct("Writable", {{span(), "data", mutSlice, 0}},
                 HirViewKind::Exclusive);
  mini.addStruct("CopyWritable", {{span(), "data", mutSlice, 0}},
                 HirViewKind::Exclusive, true);
  const auto genericView = mini.addStruct(
      "GenericHole", {{span(), "maybe", optionText, 0}});

  const auto result = checkTypes(mini.module);
  expect(hasTypeDiagnostic(result,
                           TypeCheckDiagnosticCode::ViewInEscapableField),
         "plain struct with view field must be rejected (E0503)");
  expect(hasTypeDiagnostic(
             result, TypeCheckDiagnosticCode::ExclusiveViewInSharedView),
         "view struct with exclusive view field must suggest mut view struct");
  expect(hasTypeDiagnostic(result,
                           TypeCheckDiagnosticCode::InvalidViewPlacement),
         "copy mut view struct must be rejected");
  expect(std::count_if(result.diagnostics.begin(), result.diagnostics.end(),
                       [](const auto &diagnostic) {
                         return diagnostic.code ==
                                TypeCheckDiagnosticCode::ViewInEscapableField;
                       }) >= 2,
         "generic wrapper cannot smuggle a view into an escapable field");
  static_cast<void>(good);
  static_cast<void>(badPlain);
  static_cast<void>(badView);
  static_cast<void>(genericView);

  expect(hirViewKind(mini.module, mutSlice) == HirViewKind::Exclusive &&
             !hirIsCopy(mini.module, mutSlice),
         "MutSlice must be an exclusive non-copy view");
  expect(hirViewKind(mini.module, optionText) == HirViewKind::Shared &&
             hirIsCopy(mini.module, optionText),
         "Option<Text> inherits shared view classification");
  const auto goodType = mini.addType(HirNamedType{good, {}});
  expect(hirViewKind(mini.module, goodType) == HirViewKind::Shared,
         "view struct is a shared view");
  const auto badViewType = mini.addType(HirNamedType{badView, {}});
  expect(hirViewKind(mini.module, badViewType) == HirViewKind::Shared,
         "view struct classification comes from its declaration");
}

void testBorrowReturnSources() {
  MiniModule mini;
  const auto u32 = mini.primitive(HirPrimitiveKind::U32);
  const auto boolType = mini.primitive(HirPrimitiveKind::Bool);
  const auto unit = mini.primitive(HirPrimitiveKind::Unit);
  const auto textDecl =
      mini.addStruct("Text", {}, HirViewKind::None, true,
                     HirBuiltinTypeRole::Text);
  const auto text = mini.addType(HirNamedType{textDecl, {}});
  const auto bufferDecl = mini.addStruct(
      "Buffer", {}, HirViewKind::None, false, HirBuiltinTypeRole::Buffer);
  const auto buffer = mini.addType(HirNamedType{bufferDecl, {}});
  const auto counterDecl = mini.addStruct(
      "Counter", {{span(), "value", u32, 0}});
  const auto counter = mini.addType(HirNamedType{counterDecl, {}});
  const auto packetDecl = mini.addStruct(
      "Packet", {{span(), "bytes", buffer, 0}, {span(), "other", buffer, 1}});
  const auto packet = mini.addType(HirNamedType{packetDecl, {}});

  const auto bufferView = mini.addFunction(
      "bufferView", {makeParam(mini, 0, buffer, AccessMode::Read, true)}, text,
      std::nullopt, HirReturnMode::Owned, true,
      {fromParam(mini, 0, {}, true)}, false, true);
  static_cast<void>(bufferView);
  const auto makeBuffer = mini.addFunction(
      "makeBuffer", {}, buffer, std::nullopt, HirReturnMode::Owned, false, {},
      false, true);

  auto runFunction = [&](std::string name, std::vector<HirParameter> params,
                         HirTypeId ret, std::optional<HirBodyId> body,
                         HirReturnMode mode = HirReturnMode::Owned,
                         bool explicitFrom = false,
                         std::vector<HirSourcePath> sources = {},
                         bool isExtern = false) -> TypeCheckResult {
    auto copy = mini;
    copy.addFunction(std::move(name), std::move(params), ret, body, mode,
                     explicitFrom, std::move(sources), false, isExtern);
    return checkTypes(copy.module);
  };

  {
    auto copy = mini;
    const auto body = copy.addBody(
        {}, copy.addExpression(text, HirLocalExpression{0}));
    copy.addFunction("removePrefixGood",
                     {makeParam(copy, 0, text), makeParam(copy, 1, text)},
                     text, body, HirReturnMode::Owned, true,
                     {fromParam(copy, 0)});
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "returning the declared from source should pass: " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
  {
    auto copy = mini;
    const auto body = copy.addBody(
        {}, copy.addExpression(text, HirLocalExpression{1}));
    copy.addFunction("removePrefixWrong",
                     {makeParam(copy, 0, text), makeParam(copy, 1, text)},
                     text, body, HirReturnMode::Owned, true,
                     {fromParam(copy, 0)});
    const auto result = checkTypes(copy.module);
    expect(hasTypeDiagnostic(
               result, TypeCheckDiagnosticCode::ReturnSourceOutOfBounds),
           "returning a different source must report E0505");
  }
  {
    auto copy = mini;
    const auto body = copy.addBody(
        {}, copy.addExpression(text, HirLocalExpression{0}));
    copy.addFunction("chooseDefault",
                     {makeParam(copy, 0, text), makeParam(copy, 1, text),
                      makeParam(copy, 2, boolType)},
                     text, body);
    expect(checkTypes(copy.module).accepted(),
           "default sources union must include both text parameters");
  }
  {
    auto copy = mini;
    const auto field = copy.addExpression(
        buffer, HirFieldExpression{copy.addExpression(
                      packet, HirLocalExpression{0}), "bytes", 0});
    const auto viewCall = copy.addExpression(
        text, HirCallExpression{HirDirectCallTarget{bufferView}, {}, {field}});
    const auto body = copy.addBody({}, viewCall);
    copy.addFunction("fromFieldGood", {makeParam(copy, 0, packet)}, text, body,
                     HirReturnMode::Owned, true,
                     {fromParam(copy, 0, {{"bytes", 0}})});
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "from packet.bytes should cover packet.bytes.view(): " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
  {
    auto copy = mini;
    const auto field = copy.addExpression(
        buffer, HirFieldExpression{copy.addExpression(
                      packet, HirLocalExpression{0}), "other", 1});
    const auto viewCall = copy.addExpression(
        text, HirCallExpression{HirDirectCallTarget{bufferView}, {}, {field}});
    const auto body = copy.addBody({}, viewCall);
    copy.addFunction("fromFieldWrong", {makeParam(copy, 0, packet)}, text,
                     body, HirReturnMode::Owned, true,
                     {fromParam(copy, 0, {{"bytes", 0}})});
    const auto result = checkTypes(copy.module);
    expect(hasTypeDiagnostic(
               result, TypeCheckDiagnosticCode::ReturnSourceOutOfBounds),
           "from packet.bytes must not allow returning packet.other");
  }
  {
    auto copy = mini;
    const auto makeCall = copy.addExpression(
        buffer, HirCallExpression{HirDirectCallTarget{makeBuffer}, {}, {}});
    const auto local = copy.addExpression(buffer, HirLocalExpression{0});
    const auto viewCall = copy.addExpression(
        text, HirCallExpression{HirDirectCallTarget{bufferView}, {}, {local}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(buffer, 0, "b"), makeCall, false)},
        viewCall);
    copy.addFunction("fromLocal", {}, text, body);
    const auto result = checkTypes(copy.module);
    expect(hasTypeDiagnostic(result,
                             TypeCheckDiagnosticCode::LocalViewEscape),
           "view of a local temporary must not escape (E0502)");
  }
  {
    auto copy = mini;
    const auto never = copy.primitive(HirPrimitiveKind::Never);
    const auto field = copy.addExpression(
        u32, HirFieldExpression{copy.addExpression(
                 counter, HirLocalExpression{0}), "value", 0});
    const auto ret = copy.addExpression(
        never, HirControlExpression{field, std::monostate{}, true});
    const auto body = copy.addBody({}, ret);
    copy.addFunction("mutReturnGood",
                     {makeParam(copy, 0, counter, AccessMode::ReadWrite)},
                     u32, body, HirReturnMode::MutableBorrow, true,
                     {fromParam(copy, 0)});
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "return mut field from a mut source should pass: " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
  {
    auto copy = mini;
    const auto body = copy.addBody({}, copy.addExpression(
                                            unit, HirLiteralExpression{
                                                      {span(), unit,
                                                       HirConstValue{
                                                           HirUnitValue{}}}}));
    copy.addFunction("mutReturnMissingFrom",
                     {makeParam(copy, 0, counter, AccessMode::ReadWrite)},
                     u32, body, HirReturnMode::MutableBorrow, false, {});
    const auto result = checkTypes(copy.module);
    expect(hasTypeDiagnostic(result, TypeCheckDiagnosticCode::MissingFrom),
           "mutable borrow return must write explicit from");
  }
  {
    auto copy = mini;
    copy.addFunction("mutReturnReadOnlySource",
                     {makeParam(copy, 0, counter)},
                     u32, std::nullopt, HirReturnMode::MutableBorrow, true,
                     {fromParam(copy, 0)}, false, true);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidFromSource),
           "mutable borrow return requires a mutable source");
  }
  {
    auto copy = mini;
    copy.addFunction("fromScalar", {makeParam(copy, 0, u32)}, text,
                     std::nullopt, HirReturnMode::Owned, true,
                     {fromParam(copy, 0)}, false, true);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidFromSource),
           "scalar parameter cannot be a from source");
  }
  {
    auto copy = mini;
    copy.addFunction("fromMoveOwner",
                     {makeParam(copy, 0, buffer, AccessMode::Move)}, text,
                     std::nullopt, HirReturnMode::Owned, true,
                     {fromParam(copy, 0)}, false, true);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidFromSource),
           "move owner parameter cannot be a from source");
  }
  static_cast<void>(unit);
}

void testBorrowBindingAndProjection() {
  MiniModule mini;
  const auto u32 = mini.primitive(HirPrimitiveKind::U32);
  const auto unit = mini.primitive(HirPrimitiveKind::Unit);
  const auto copyInt = mini.primitive(HirPrimitiveKind::I32);
  const auto textDecl =
      mini.addStruct("Text", {}, HirViewKind::None, true,
                     HirBuiltinTypeRole::Text);
  const auto text = mini.addType(HirNamedType{textDecl, {}});
  const auto counterDecl = mini.addStruct(
      "Counter", {{span(), "value", u32, 0}, {span(), "visits", u32, 1}});
  const auto counter = mini.addType(HirNamedType{counterDecl, {}});
  const auto mutexDecl = mini.addStruct(
      "Mutex", {}, HirViewKind::None, false, HirBuiltinTypeRole::Mutex, false,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto mutexCounter =
      mini.addType(HirNamedType{mutexDecl, {HirTypeGenericArgument{counter}}});
  const auto guardDecl = mini.addStruct(
      "MutexGuard", {}, HirViewKind::None, false,
      HirBuiltinTypeRole::MutexGuard, true,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto guardCounter = mini.addType(
      HirNamedType{guardDecl, {HirTypeGenericArgument{counter}}});
  const auto sharedDecl = mini.addStruct(
      "Shared", {}, HirViewKind::None, false, HirBuiltinTypeRole::Shared, true,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto sharedCounter = mini.addType(
      HirNamedType{sharedDecl, {HirTypeGenericArgument{counter}}});
  const auto slotDecl = mini.addStruct(
      "MapSlot", {}, HirViewKind::None, true, HirBuiltinTypeRole::MapSlot);

  const auto lock = mini.addFunction(
      "lock", {makeParam(mini, 0, mutexCounter)}, guardCounter, std::nullopt,
      HirReturnMode::Owned, true, {fromParam(mini, 0)}, false, true);

  // Guard auto-projection: var can write projected field, let cannot.
  {
    auto copy = mini;
    const auto makeCall = copy.addExpression(
        guardCounter, HirCallExpression{HirDirectCallTarget{lock}, {},
                                       {copy.addExpression(
                                           mutexCounter,
                                           HirLocalExpression{0})}});
    const auto visits = copy.addExpression(
        u32, HirFieldExpression{copy.addExpression(
                 guardCounter, HirLocalExpression{1}), "visits", 1});
    const auto assign = copy.addExpression(
        unit, HirAssignmentExpression{HirAssignmentOperator::Assign, visits,
                                      copy.addExpression(
                                          u32, HirLiteralExpression{
                                                   {span(), u32,
                                                    HirConstValue{
                                                        std::uint64_t{1}}}})});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(guardCounter, 1, "guard"), makeCall,
                      true),
         exprStatement(copy, assign)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("guardProjection",
                     {makeParam(copy, 0, mutexCounter)}, unit, body);
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "var MutexGuard projection must be writable: " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
  {
    auto copy = mini;
    const auto makeCall = copy.addExpression(
        guardCounter, HirCallExpression{HirDirectCallTarget{lock}, {},
                                       {copy.addExpression(
                                           mutexCounter,
                                           HirLocalExpression{0})}});
    const auto visits = copy.addExpression(
        u32, HirFieldExpression{copy.addExpression(
                 guardCounter, HirLocalExpression{1}), "visits", 1});
    const auto assign = copy.addExpression(
        unit, HirAssignmentExpression{HirAssignmentOperator::Assign, visits,
                                      copy.addExpression(
                                          u32, HirLiteralExpression{
                                                   {span(), u32,
                                                    HirConstValue{
                                                        std::uint64_t{1}}}})});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(guardCounter, 1, "guard"), makeCall,
                      false),
         exprStatement(copy, assign)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("letGuardProjection",
                     {makeParam(copy, 0, mutexCounter)}, unit, body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::MissingWritableAccess),
           "let MutexGuard binding is deeply immutable");
  }
  {
    auto copy = mini;
    const auto makeShared = copy.addFunction(
        "makeShared", {}, sharedCounter, std::nullopt, HirReturnMode::Owned,
        false, {}, false, true);
    const auto init = copy.addExpression(
        sharedCounter, HirCallExpression{HirDirectCallTarget{makeShared}, {},
                                         {}});
    const auto visits = copy.addExpression(
        u32, HirFieldExpression{copy.addExpression(
                 sharedCounter, HirLocalExpression{0}), "visits", 1});
    const auto assign = copy.addExpression(
        unit, HirAssignmentExpression{HirAssignmentOperator::Assign, visits,
                                      copy.addExpression(
                                          u32, HirLiteralExpression{
                                                   {span(), u32,
                                                    HirConstValue{
                                                        std::uint64_t{1}}}})});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(sharedCounter, 0, "shared"), init,
                      true),
         exprStatement(copy, assign)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("sharedProjectionReadOnly", {}, unit, body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::MissingWritableAccess),
           "Shared projection is always read-only even on var handles");
  }

  // Single-value borrow binding rules at call sites.
  const auto counterAt = mini.addFunction(
      "counterAt", {makeParam(mini, 0, counter)}, counter, std::nullopt,
      HirReturnMode::Owned, true, {fromParam(mini, 0)}, false, true);
  const auto counterAtMut = mini.addFunction(
      "counterAtMut", {makeParam(mini, 0, counter, AccessMode::ReadWrite)},
      counter, std::nullopt, HirReturnMode::MutableBorrow, true,
      {fromParam(mini, 0)}, false, true);
  {
    auto copy = mini;
    const auto call = copy.addExpression(
        counter, HirCallExpression{HirDirectCallTarget{counterAt}, {},
                                   {copy.addExpression(
                                       counter, HirLocalExpression{0})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(counter, 1, "x"), call, false)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("letSharedBorrow", {makeParam(copy, 0, counter)}, unit,
                     body);
    const auto result = checkTypes(copy.module);
    expect(result.accepted(), "let may bind a non-Copy shared borrow return");
  }
  {
    auto copy = mini;
    const auto call = copy.addExpression(
        counter, HirCallExpression{HirDirectCallTarget{counterAt}, {},
                                   {copy.addExpression(
                                       counter, HirLocalExpression{0})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(counter, 1, "x"), call, true)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("varSharedBorrow", {makeParam(copy, 0, counter)}, unit,
                     body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidBorrowBinding),
           "var cannot bind a non-Copy shared borrow return");
  }
  {
    auto copy = mini;
    const auto call = copy.addExpression(
        counter, HirCallExpression{HirDirectCallTarget{counterAtMut}, {},
                                   {copy.addExpression(
                                       counter, HirLocalExpression{0})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(counter, 1, "x"), call, false)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("letMutBorrow",
                     {makeParam(copy, 0, counter, AccessMode::ReadWrite)},
                     unit, body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidBorrowBinding),
           "let cannot bind a mutable borrow return (E0504)");
  }
  {
    auto copy = mini;
    const auto call = copy.addExpression(
        counter, HirCallExpression{HirDirectCallTarget{counterAtMut}, {},
                                   {copy.addExpression(
                                       counter, HirLocalExpression{0})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(counter, 1, "x"), call, true)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("varMutBorrow",
                     {makeParam(copy, 0, counter, AccessMode::ReadWrite)},
                     unit, body);
    const auto result = checkTypes(copy.module);
    expect(result.accepted(), "var binds a mutable borrow return position");
  }
  {
    auto copy = mini;
    const auto ctor = copy.addExpression(
        copy.addType(HirNamedType{slotDecl, {}}),
        HirCallExpression{HirConstructorCallTarget{slotDecl}, {}, {}});
    const auto bodyWithCtor = copy.addBody(
        {exprStatement(copy, ctor)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("constructSlot", {}, unit, bodyWithCtor);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidCall),
           "MapSlot is opaque and must not be constructed directly");
    const auto slotType = copy.addType(HirNamedType{slotDecl, {}});
    const auto facts = queryHirTypeFacts(copy.module, slotType);
    expect(facts.copy && facts.view == HirViewKind::None && facts.escapable,
           "MapSlot is an opaque copy escapable value");
  }
  static_cast<void>(text);
  static_cast<void>(copyInt);
}

void testMoveAndWritableDiagnostics() {
  MiniModule mini;
  const auto unit = mini.primitive(HirPrimitiveKind::Unit);
  const auto bufferDecl = mini.addStruct(
      "Buffer", {}, HirViewKind::None, false, HirBuiltinTypeRole::Buffer);
  const auto buffer = mini.addType(HirNamedType{bufferDecl, {}});
  const auto push = mini.addFunction(
      "push", {makeParam(mini, 0, buffer, AccessMode::ReadWrite)},
      unit, std::nullopt, HirReturnMode::Owned, false, {}, false, true);
  const auto makeBuffer = mini.addFunction(
      "makeBuffer", {}, buffer, std::nullopt, HirReturnMode::Owned, false, {},
      false, true);
  {
    auto copy = mini;
    const auto body = copy.addBody(
        {}, copy.addExpression(buffer, HirLocalExpression{0}));
    copy.addFunction("transfer",
                     {makeParam(copy, 0, buffer, AccessMode::Move)}, buffer,
                     body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::MissingMove),
           "named non-Copy return requires explicit move (E0402)");
  }
  {
    auto copy = mini;
    const auto init = copy.addExpression(
        buffer, HirCallExpression{HirDirectCallTarget{makeBuffer}, {}, {}});
    const auto pushCall = copy.addExpression(
        unit, HirCallExpression{HirDirectCallTarget{push}, {},
                                {copy.addExpression(
                                    buffer, HirLocalExpression{0})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(buffer, 0, "data"), init, false),
         exprStatement(copy, pushCall)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("letPush", {}, unit, body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::MissingWritableAccess),
           "mut method on let binding is E0504");
  }
  {
    auto copy = mini;
    const auto init = copy.addExpression(
        buffer, HirCallExpression{HirDirectCallTarget{makeBuffer}, {}, {}});
    const auto pushCall = copy.addExpression(
        unit, HirCallExpression{HirDirectCallTarget{push}, {},
                                {copy.addExpression(
                                    buffer, HirLocalExpression{0})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(buffer, 0, "data"), init, true),
         exprStatement(copy, pushCall)},
        copy.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}}));
    copy.addFunction("varPush", {}, unit, body);
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "var binding allows mut receiver calls: " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
}

void testAnnotationsAndMay() {
  MiniModule mini;
  const auto unit = mini.primitive(HirPrimitiveKind::Unit);
  const auto body = mini.addBody(
      {}, mini.addExpression(unit, HirLiteralExpression{
                                      {span(), unit,
                                       HirConstValue{HirUnitValue{}}}}));
  auto annotation = [&](HirAnnotationKind kind, std::string name,
                        std::vector<std::string> arguments = {}) {
    HirAnnotation value;
    value.kind = kind;
    value.span = mini.nextSpan();
    value.name = std::move(name);
    value.arguments = std::move(arguments);
    return value;
  };
  mini.addFunction("misplacedMay", {}, unit, body, HirReturnMode::Owned, false,
                   {}, false, false, false,
                   {annotation(HirAnnotationKind::May, "May", {"IO"})});
  mini.addFunction("interfaceMay", {}, unit, body, HirReturnMode::Owned, false,
                   {}, false, false, true,
                   {annotation(HirAnnotationKind::May, "May", {"IO"})});
  mini.addFunction("externMay", {}, unit, std::nullopt, HirReturnMode::Owned,
                   false, {}, false, true, false,
                   {annotation(HirAnnotationKind::May, "May", {"IO"})});
  mini.addFunction("unknownAnnotation", {}, unit, body,
                   HirReturnMode::Owned, false, {}, false, false, false,
                   {annotation(HirAnnotationKind::Unknown, "Bogus")});
  mini.addFunction("duplicateAnnotation", {}, unit, body,
                   HirReturnMode::Owned, false, {}, false, false, false,
                   {annotation(HirAnnotationKind::Pure, "Pure"),
                    annotation(HirAnnotationKind::Pure, "Pure")});
  mini.addFunction("deriveOnFunction", {}, unit, body, HirReturnMode::Owned,
                   false, {}, false, false, false,
                   {annotation(HirAnnotationKind::Derive, "Derive")});
  mini.addFunction("conflictMay", {}, unit, body, HirReturnMode::Owned, false,
                   {}, false, false, true,
                   {annotation(HirAnnotationKind::Pure, "Pure"),
                    annotation(HirAnnotationKind::May, "May", {"State"})});
  mini.addFunction("conflictNoPanic", {}, unit, body, HirReturnMode::Owned,
                   false, {}, false, false, true,
                   {annotation(HirAnnotationKind::NoPanic, "NoPanic"),
                    annotation(HirAnnotationKind::May, "May", {"Panic"})});
  mini.addStruct("BadStructAnnotation", {}, HirViewKind::None, false,
                 HirBuiltinTypeRole::None, false, {},
                 {annotation(HirAnnotationKind::Pure, "Pure")});
  mini.addFunction("unknownEffect", {}, unit, body, HirReturnMode::Owned, false,
                   {}, false, false, true,
                   {annotation(HirAnnotationKind::May, "May", {"IO", "Nope"})});
  const auto result = checkTypes(mini.module);
  expect(hasTypeDiagnostic(result, TypeCheckDiagnosticCode::MisplacedMay),
         "@May on an ordinary function is E0310");
  expect(hasTypeDiagnostic(result, TypeCheckDiagnosticCode::InvalidAnnotation),
         "unknown annotation/target is E0310");
  expect(hasTypeDiagnostic(result, TypeCheckDiagnosticCode::DuplicateAnnotation),
         "duplicate annotation is rejected");
  expect(hasTypeDiagnostic(result, TypeCheckDiagnosticCode::ConflictingAnnotation),
         "@Pure/@May and @NoPanic/@May(Panic) conflicts are rejected");
  expect(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [](const auto &diagnostic) {
                       return diagnostic.code ==
                                  TypeCheckDiagnosticCode::MisplacedMay &&
                              diagnostic.span.file.find("TypeCheckTest") !=
                                  std::string::npos;
                     }),
         "annotation diagnostics retain source spans");
  // Accepted cases must not appear for the two valid @May targets.
  for (const auto &diagnostic : result.diagnostics)
    expect(diagnostic.message.find("interfaceMay") == std::string::npos &&
               diagnostic.message.find("externMay") == std::string::npos,
           "valid @May targets must be accepted");
}

void testMutexGuardBarrierAndAwait() {
  MiniModule mini;
  const auto u32 = mini.primitive(HirPrimitiveKind::U32);
  const auto unit = mini.primitive(HirPrimitiveKind::Unit);
  const auto textDecl =
      mini.addStruct("Text", {}, HirViewKind::None, true,
                     HirBuiltinTypeRole::Text);
  const auto text = mini.addType(HirNamedType{textDecl, {}});
  const auto bufferDecl = mini.addStruct(
      "Buffer", {}, HirViewKind::None, false, HirBuiltinTypeRole::Buffer);
  const auto buffer = mini.addType(HirNamedType{bufferDecl, {}});
  const auto counterDecl = mini.addStruct(
      "Counter", {{span(), "visits", u32, 0}});
  const auto counter = mini.addType(HirNamedType{counterDecl, {}});
  const auto guardDecl = mini.addStruct(
      "MutexGuard", {}, HirViewKind::None, false,
      HirBuiltinTypeRole::MutexGuard, true,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto guardCounter = mini.addType(
      HirNamedType{guardDecl, {HirTypeGenericArgument{counter}}});
  const auto mutexDecl = mini.addStruct(
      "Mutex", {}, HirViewKind::None, false, HirBuiltinTypeRole::Mutex, false,
      {{span(), "T", HirGenericParameterKind::Type, std::nullopt}});
  const auto mutexCounter =
      mini.addType(HirNamedType{mutexDecl, {HirTypeGenericArgument{counter}}});
  const auto lock = mini.addFunction(
      "lock", {makeParam(mini, 0, mutexCounter)}, guardCounter, std::nullopt,
      HirReturnMode::Owned, true, {fromParam(mini, 0)}, false, true);
  const auto guardView = mini.addFunction(
      "guardView", {makeParam(mini, 0, guardCounter, AccessMode::Read, true)},
      text, std::nullopt, HirReturnMode::Owned, true,
      {fromParam(mini, 0, {}, true)}, false, true);
  const auto bufferView = mini.addFunction(
      "bufferView", {makeParam(mini, 0, buffer, AccessMode::Read, true)}, text,
      std::nullopt, HirReturnMode::Owned, true,
      {fromParam(mini, 0, {}, true)}, false, true);
  const auto makeBuffer = mini.addFunction(
      "makeBuffer", {}, buffer, std::nullopt, HirReturnMode::Owned, false, {},
      false, true);
  const auto sink = mini.addFunction(
      "sink", {makeParam(mini, 0, text)}, unit, std::nullopt,
      HirReturnMode::Owned, false, {}, false, true);
  const auto unlock = mini.addFunction(
      "unlock", {makeParam(mini, 0, guardCounter, AccessMode::Move)}, unit,
      std::nullopt, HirReturnMode::Owned, false, {}, false, true);

  const auto unitLiteral = [&](MiniModule &m) {
    return m.addExpression(unit, HirLiteralExpression{
                                     {span(), unit,
                                      HirConstValue{HirUnitValue{}}}});
  };

  // Guard held across await.
  {
    auto copy = mini;
    const auto lockCall = copy.addExpression(
        guardCounter, HirCallExpression{HirDirectCallTarget{lock}, {},
                                       {copy.addExpression(
                                           mutexCounter,
                                           HirLocalExpression{0})}});
    const auto awaitExpr = copy.addExpression(
        unit, HirAwaitExpression{unitLiteral(copy)});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(guardCounter, 1, "guard"), lockCall,
                      false),
         exprStatement(copy, awaitExpr)},
        unitLiteral(copy));
    copy.addFunction("holdGuard", {makeParam(copy, 0, mutexCounter)}, unit,
                     body, HirReturnMode::Owned, false, {}, true);
    const auto result = checkTypes(copy.module);
    expect(hasTypeDiagnostic(result,
                             TypeCheckDiagnosticCode::GuardAcrossSuspend),
           "MutexGuard cannot survive across await (E0507)");
  }
  // Guard moved before await is accepted.
  {
    auto copy = mini;
    const auto lockCall = copy.addExpression(
        guardCounter, HirCallExpression{HirDirectCallTarget{lock}, {},
                                       {copy.addExpression(
                                           mutexCounter,
                                           HirLocalExpression{0})}});
    const auto movedGuard = copy.addExpression(
        guardCounter, HirLocalExpression{1}, AccessMode::Move);
    const auto unlockCall = copy.addExpression(
        unit, HirCallExpression{HirDirectCallTarget{unlock}, {},
                                {movedGuard}});
    const auto awaitExpr = copy.addExpression(
        unit, HirAwaitExpression{unitLiteral(copy)});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(guardCounter, 1, "guard"), lockCall,
                      true),
         exprStatement(copy, unlockCall), exprStatement(copy, awaitExpr)},
        unitLiteral(copy));
    copy.addFunction("unlockBeforeAwait",
                     {makeParam(copy, 0, mutexCounter)}, unit, body,
                     HirReturnMode::Owned, false, {}, true);
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "explicit move consumption releases guard before await: " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
  // Local view held across await.
  {
    auto copy = mini;
    const auto makeCall = copy.addExpression(
        buffer, HirCallExpression{HirDirectCallTarget{makeBuffer}, {}, {}});
    const auto viewCall = copy.addExpression(
        text, HirCallExpression{HirDirectCallTarget{bufferView}, {},
                                {copy.addExpression(
                                    buffer, HirLocalExpression{0})}});
    const auto awaitExpr = copy.addExpression(
        unit, HirAwaitExpression{unitLiteral(copy)});
    const auto useAfter = copy.addExpression(
        unit, HirCallExpression{HirDirectCallTarget{sink}, {},
                                {copy.addExpression(
                                    text, HirLocalExpression{1})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(buffer, 0, "local"), makeCall,
                      false),
         letStatement(copy, copy.addPattern(text, 1, "bytes"), viewCall, false),
         exprStatement(copy, awaitExpr), exprStatement(copy, useAfter)},
        unitLiteral(copy));
    copy.addFunction("localViewAcrossAwait", {}, unit, body,
                     HirReturnMode::Owned, false, {}, true);
    const auto result = checkTypes(copy.module);
    expect(hasTypeDiagnostic(
               result, TypeCheckDiagnosticCode::LocalViewAcrossSuspend),
           "view of a local variable across await is E0507");
  }
  // Guard-derived view cannot escape the guard cleanup scope.
  {
    auto copy = mini;
    const auto lockCall = copy.addExpression(
        guardCounter, HirCallExpression{HirDirectCallTarget{lock}, {},
                                       {copy.addExpression(
                                           mutexCounter,
                                           HirLocalExpression{0})}});
    const auto viewCall = copy.addExpression(
        text, HirCallExpression{HirDirectCallTarget{guardView}, {},
                                {copy.addExpression(
                                    guardCounter, HirLocalExpression{1})}});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(guardCounter, 1, "guard"), lockCall,
                      false)},
        viewCall);
    copy.addFunction("guardEscape", {makeParam(copy, 0, mutexCounter)}, text,
                     body, HirReturnMode::Owned, true,
                     {fromParam(copy, 0)});
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::GuardViewEscape),
           "view derived from MutexGuard cannot escape (E0502)");
  }
  // await outside async is rejected.
  {
    auto copy = mini;
    const auto awaitExpr = copy.addExpression(
        unit, HirAwaitExpression{unitLiteral(copy)});
    const auto body =
        copy.addBody({exprStatement(copy, awaitExpr)}, unitLiteral(copy));
    copy.addFunction("syncAwait", {}, unit, body);
    expect(hasTypeDiagnostic(checkTypes(copy.module),
                             TypeCheckDiagnosticCode::InvalidAwait),
           "await is only valid in async functions (E0507)");
  }
  // View sourced from a parameter is not a local borrow and may cross await.
  {
    auto copy = mini;
    const auto awaitExpr = copy.addExpression(
        unit, HirAwaitExpression{unitLiteral(copy)});
    const auto body = copy.addBody(
        {letStatement(copy, copy.addPattern(text, 1, "alias"),
                      copy.addExpression(text, HirLocalExpression{0}), false),
         exprStatement(copy, awaitExpr),
         exprStatement(copy, copy.addExpression(
                                 unit, HirCallExpression{
                                           HirDirectCallTarget{sink},
                                           {},
                                           {copy.addExpression(
                                               text, HirLocalExpression{1})}}))},
        unitLiteral(copy));
    copy.addFunction("paramViewAcrossAwait", {makeParam(copy, 0, text)}, unit,
                     body, HirReturnMode::Owned, false, {}, true);
    const auto result = checkTypes(copy.module);
    expect(result.accepted(),
           "view sourced from a parameter may be used across await: " +
               (result.diagnostics.empty()
                    ? std::string()
                    : result.diagnostics.front().message));
  }
}

void testDiagnosticErrorCodes() {
  expect(typeCheckDiagnosticErrorCode(
             TypeCheckDiagnosticCode::LocalViewEscape) == "E0502" &&
             typeCheckDiagnosticErrorCode(
                 TypeCheckDiagnosticCode::ViewInEscapableField) == "E0503" &&
             typeCheckDiagnosticErrorCode(
                 TypeCheckDiagnosticCode::ReturnSourceOutOfBounds) ==
                 "E0505" &&
             typeCheckDiagnosticErrorCode(TypeCheckDiagnosticCode::MissingFrom) ==
                 "E0506" &&
             typeCheckDiagnosticErrorCode(
                 TypeCheckDiagnosticCode::GuardAcrossSuspend) == "E0507" &&
             typeCheckDiagnosticErrorCode(
                 TypeCheckDiagnosticCode::MisplacedMay) == "E0310" &&
             typeCheckDiagnosticErrorCode(TypeCheckDiagnosticCode::MissingMove) ==
                 "E0402" &&
             typeCheckDiagnosticErrorCode(
                 TypeCheckDiagnosticCode::MissingWritableAccess) == "E0504",
         "view/source/annotation diagnostics must map to frozen error codes");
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
      testExhaustiveTypedKindDiagnostics, failures);
  run("three-layer view placement", testThreeLayerViewPlacement, failures);
  run("borrow return sources", testBorrowReturnSources, failures);
  run("borrow binding and projection", testBorrowBindingAndProjection,
      failures);
  run("move and writable diagnostics", testMoveAndWritableDiagnostics,
      failures);
  run("annotations and @May", testAnnotationsAndMay, failures);
  run("MutexGuard barrier and await", testMutexGuardBarrierAndAwait,
      failures);
  run("diagnostic error codes", testDiagnosticErrorCodes, failures);
  return failures == 0 ? 0 : 1;
}
