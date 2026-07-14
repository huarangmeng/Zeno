#include "../src/monomorphization.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace zeno::stage0::semantic;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

SourceSpan span(std::uint32_t begin = 0, std::uint32_t end = 8) {
  return {"monomorphization_test.zn", {begin, 1, begin + 1}, {end, 1, end + 1}};
}

HirGenericParameter typeParameter(std::string name) {
  return {span(), std::move(name), HirGenericParameterKind::Type, std::nullopt};
}

MirPlace place(std::uint32_t local, AccessMode access = AccessMode::Read) {
  return {span(), MirLocalId{local}, {}, access};
}

MirOperand functionOperand(std::uint32_t function, HirTypeId argument) {
  return MirFunctionOperand{HirFunctionId{function},
                            {HirTypeGenericArgument{argument}}};
}

MirTerminator terminator(MirTerminatorPayload payload) {
  return {span(), std::move(payload)};
}

MirBasicBlock callBlock(std::uint32_t id, std::uint32_t function,
                        HirTypeId argument, std::uint32_t next,
                        std::vector<MirStatement> statements = {}) {
  return {
      MirBasicBlockId{id}, span(), false, std::move(statements),
      terminator(MirCallTerminator{functionOperand(function, argument),
                                   {},
                                   place(0, AccessMode::Write),
                                   {MirBasicBlockId{next}, MirEdgeKind::Normal},
                                   std::nullopt})};
}

MirBasicBlock returnBlock(std::uint32_t id) {
  return {MirBasicBlockId{id},
          span(),
          false,
          {},
          terminator(MirReturnTerminator{})};
}

MirLocal returnLocal(HirTypeId type) {
  return {MirLocalId{0},       span(), "return",    type, MirLocalKind::Return,
          OwnershipKind::Copy, true,   std::nullopt};
}

MirFunction mirFunction(std::uint32_t id, std::string name, HirTypeId type,
                        std::vector<MirBasicBlock> blocks) {
  MirFunction result;
  result.hirFunction = HirFunctionId{id};
  result.span = span();
  result.name = std::move(name);
  result.locals = {returnLocal(type)};
  result.blocks = std::move(blocks);
  result.entry = MirBasicBlockId{0};
  return result;
}

const HirFunction &hirFunction(const SemanticIrModule &module,
                               HirFunctionId id) {
  const auto found = std::find_if(
      module.hir.functions.begin(), module.hir.functions.end(),
      [id](const HirFunction &function) { return function.id == id; });
  expect(found != module.hir.functions.end(), "HIR function must exist");
  return *found;
}

const MirFunction &mirFunction(const SemanticIrModule &module,
                               HirFunctionId id) {
  const auto found = std::find_if(
      module.mir.functions.begin(), module.mir.functions.end(),
      [id](const MirFunction &function) { return function.hirFunction == id; });
  expect(found != module.mir.functions.end(), "MIR function must exist");
  return *found;
}

const HirType &hirType(const SemanticIrModule &module, HirTypeId id) {
  const auto found =
      std::find_if(module.hir.types.begin(), module.hir.types.end(),
                   [id](const HirType &type) { return type.id == id; });
  expect(found != module.hir.types.end(), "HIR type must exist");
  return *found;
}

const HirDeclaration &hirDeclaration(const SemanticIrModule &module,
                                     HirDeclarationId id) {
  const auto found = std::find_if(
      module.hir.declarations.begin(), module.hir.declarations.end(),
      [id](const HirDeclaration &declaration) { return declaration.id == id; });
  expect(found != module.hir.declarations.end(), "HIR declaration must exist");
  return *found;
}

bool hasDiagnostic(const MonomorphizationResult &result,
                   MonomorphizationDiagnosticCode code) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [code](const MonomorphizationDiagnostic &diagnostic) {
                       return diagnostic.code == code;
                     });
}

SemanticIrModule fixture() {
  constexpr HirTypeId i32{0};
  constexpr HirTypeId boolean{1};
  constexpr HirTypeId generic{2};
  constexpr HirTypeId genericTuple{3};
  constexpr HirTypeId boxOfGeneric{4};
  constexpr HirTypeId nestedBox{5};
  constexpr HirTypeId concreteTuple{6};

  SemanticIrModule module;
  module.hir.span = span(0, 100);
  module.hir.path = SymbolPath{{"tests", "monomorphization"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {boolean, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {generic, span(), HirInferredType{0}},
      {genericTuple, span(), HirTupleType{{generic, boolean}}},
      {boxOfGeneric, span(),
       HirNamedType{HirDeclarationId{0}, {HirTypeGenericArgument{generic}}}},
      {nestedBox, span(),
       HirNamedType{HirDeclarationId{0},
                    {HirTypeGenericArgument{boxOfGeneric}}}},
      {concreteTuple, span(), HirTupleType{{i32, boolean}}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Box",
       HirStructDeclaration{{typeParameter("T")},
                            {{span(), "value", genericTuple, 0}}}},
      {HirDeclarationId{1}, span(), "root",
       HirFunctionDeclaration{HirFunctionId{0}}},
      {HirDeclarationId{2}, span(), "identity",
       HirFunctionDeclaration{HirFunctionId{1}}},
      {HirDeclarationId{3}, span(), "expand",
       HirFunctionDeclaration{HirFunctionId{2}}},
      {HirDeclarationId{4}, span(), "plain",
       HirFunctionDeclaration{HirFunctionId{3}}},
  };

  module.hir.expressions = {
      {HirExpressionId{0}, span(), generic, AccessMode::Read,
       HirCallExpression{HirDirectCallTarget{HirFunctionId{1}},
                         {HirTypeGenericArgument{generic}},
                         {}}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, HirExpressionId{0}},
      {HirBodyId{1}, span(), {}, std::nullopt},
      {HirBodyId{2}, span(), {}, std::nullopt},
      {HirBodyId{3}, span(), {}, std::nullopt},
  };
  module.hir.functions = {
      {HirFunctionId{0},
       span(),
       "root",
       {typeParameter("T")},
       {},
       nestedBox,
       HirBodyId{0},
       HirAbi::Zeno,
       false,
       false},
      {HirFunctionId{1},
       span(),
       "identity",
       {typeParameter("U")},
       {},
       generic,
       HirBodyId{1},
       HirAbi::Zeno,
       false,
       false},
      {HirFunctionId{2},
       span(),
       "expand",
       {typeParameter("T")},
       {},
       generic,
       HirBodyId{2},
       HirAbi::Zeno,
       false,
       false},
      {HirFunctionId{3},
       span(),
       "plain",
       {},
       {},
       i32,
       HirBodyId{3},
       HirAbi::Zeno,
       false,
       false},
  };

  MirStatement aggregate{
      span(),
      MirAssignStatement{place(0, AccessMode::Write),
                         MirAggregateRvalue{MirAggregateKind::Struct,
                                            HirDeclarationId{0},
                                            {HirTypeGenericArgument{generic}},
                                            {}}}};
  module.mir.functions = {
      mirFunction(0, "root", nestedBox,
                  {callBlock(0, 1, generic, 1, {aggregate}),
                   callBlock(1, 1, generic, 2), returnBlock(2)}),
      mirFunction(1, "identity", generic, {returnBlock(0)}),
      mirFunction(2, "expand", generic,
                  {callBlock(0, 2, boxOfGeneric, 1), returnBlock(1)}),
      mirFunction(3, "plain", i32, {returnBlock(0)}),
  };
  return module;
}

SemanticIrModule optionMethodFixture() {
  constexpr HirTypeId i32{0};
  constexpr HirTypeId boolean{1};
  constexpr HirTypeId generic{2};
  constexpr HirTypeId optionOfGeneric{3};

  SemanticIrModule module;
  module.hir.span = span(0, 100);
  module.hir.path = SymbolPath{{"tests", "option_method"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {boolean, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {generic, span(), HirInferredType{17}},
      {optionOfGeneric, span(),
       HirNamedType{HirDeclarationId{0}, {HirTypeGenericArgument{generic}}}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), optionOfGeneric,
       HirBindingPattern{"self", HirBindingMode::Value, std::nullopt, 1}},
  };
  module.hir.expressions = {
      {HirExpressionId{0}, span(), boolean, AccessMode::Read,
       HirLiteralExpression{HirLiteral{span(), boolean, HirConstValue{true}}}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, HirExpressionId{0}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Option",
       HirEnumDeclaration{{typeParameter("T")},
                          {{span(), "Some", 0, {{span(), "value", generic, 0}}},
                           {span(), "None", 1, {}}}}},
      {HirDeclarationId{1}, span(), "Option::isSome",
       HirFunctionDeclaration{HirFunctionId{0}}},
  };
  module.hir.functions = {
      {HirFunctionId{0},
       span(),
       "Option::isSome",
       {},
       {{span(), 1, HirPatternId{0}, optionOfGeneric, AccessMode::Read}},
       boolean,
       HirBodyId{0},
       HirAbi::Zeno,
       false,
       false},
  };

  MirFunction method;
  method.hirFunction = HirFunctionId{0};
  method.span = span();
  method.name = "Option::isSome";
  method.locals = {
      {MirLocalId{0}, span(), "return", boolean, MirLocalKind::Return,
       OwnershipKind::Copy, true, std::nullopt},
      {MirLocalId{1}, span(), "self", optionOfGeneric, MirLocalKind::Parameter,
       OwnershipKind::Owned, false, std::nullopt},
  };
  method.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {{span(),
         MirAssignStatement{place(0, AccessMode::Write),
                            MirUseRvalue{MirConstantOperand{HirLiteral{
                                span(), boolean, HirConstValue{true}}}}}}},
       terminator(MirReturnTerminator{})},
  };
  method.entry = MirBasicBlockId{0};
  module.mir.functions.push_back(std::move(method));
  return module;
}

void testStablePrimitiveAndNestedKeys() {
  const auto module = fixture();
  const std::vector<HirGenericArgument> i32 = {
      HirTypeGenericArgument{HirTypeId{0}}};
  const std::vector<HirGenericArgument> tuple = {
      HirTypeGenericArgument{HirTypeId{6}}};
  const auto first =
      makeMonomorphizationInstanceKey(module, HirFunctionId{0}, i32);
  const auto second =
      makeMonomorphizationInstanceKey(module, HirFunctionId{0}, i32);
  const auto different =
      makeMonomorphizationInstanceKey(module, HirFunctionId{0}, tuple);
  expect(first == second, "instance keys must be deterministic");
  expect(first != different,
         "primitive and aggregate arguments must produce different keys");
  expect(first.find("p:5") != std::string::npos,
         "primitive kind must participate in the key");
}

void testTypedHirMirReplacementAndDeduplication() {
  const auto module = fixture();
  const auto result =
      monomorphize(module, HirFunctionId{0},
                   {HirGenericArgument{HirTypeGenericArgument{HirTypeId{0}}}});
  expect(result.accepted(), "valid generic root must monomorphize");
  expect(result.functions.size() == 2,
         "duplicate helper calls must share one helper instance");

  const auto root =
      std::find_if(result.functions.begin(), result.functions.end(),
                   [](const MonomorphizedFunction &function) {
                     return function.genericFunction == HirFunctionId{0};
                   });
  const auto helper =
      std::find_if(result.functions.begin(), result.functions.end(),
                   [](const MonomorphizedFunction &function) {
                     return function.genericFunction == HirFunctionId{1};
                   });
  expect(root != result.functions.end() && helper != result.functions.end(),
         "root and recursively discovered helper must be emitted");

  const auto &rootHir = hirFunction(result.module, root->function);
  expect(rootHir.genericParameters.empty(),
         "generated HIR function must not retain generic parameters");
  expect(rootHir.body && *rootHir.body != HirBodyId{0},
         "generated HIR body must be cloned");
  const auto &clonedBody = *std::find_if(
      result.module.hir.bodies.begin(), result.module.hir.bodies.end(),
      [&](const HirBody &body) { return body.id == *rootHir.body; });
  const auto &clonedCall =
      *std::find_if(result.module.hir.expressions.begin(),
                    result.module.hir.expressions.end(),
                    [&](const HirExpression &expression) {
                      return expression.id == *clonedBody.tail;
                    });
  const auto &call = std::get<HirCallExpression>(clonedCall.payload);
  expect(std::get<HirDirectCallTarget>(call.target).function ==
             helper->function,
         "HIR call target must reference the concrete helper");
  expect(call.genericArguments.empty(),
         "concrete HIR calls must not retain generic arguments");

  const auto &rootMir = mirFunction(result.module, root->function);
  for (std::size_t index = 0; index < 2; ++index) {
    const auto &callee = std::get<MirFunctionOperand>(
        std::get<MirCallTerminator>(rootMir.blocks[index].terminator.payload)
            .callee);
    expect(callee.function == helper->function,
           "MIR calls must share the concrete helper target");
    expect(callee.genericArguments.empty(),
           "concrete MIR calls must not retain generic arguments");
  }
  expect(mirFunction(result.module, helper->function).locals.front().type ==
             HirTypeId{0},
         "primitive generic MIR local must be substituted");

  const auto &aggregate = std::get<MirAggregateRvalue>(
      std::get<MirAssignStatement>(
          rootMir.blocks.front().statements.front().payload)
          .value);
  expect(aggregate.declaration != HirDeclarationId{0} &&
             aggregate.genericArguments.empty(),
         "MIR aggregate must reference a concrete declaration");

  const auto &outerType = std::get<HirNamedType>(
      hirType(result.module, rootHir.returnType).payload);
  expect(outerType.arguments.empty() &&
             outerType.declaration != HirDeclarationId{0},
         "nested generic return type must use a concrete outer declaration");
  const auto &outer = std::get<HirStructDeclaration>(
      hirDeclaration(result.module, outerType.declaration).payload);
  expect(outer.genericParameters.empty(),
         "concrete aggregate declaration must clear generic parameters");
  const auto &outerFieldTuple = std::get<HirTupleType>(
      hirType(result.module, outer.fields.front().type).payload);
  const auto &innerType = std::get<HirNamedType>(
      hirType(result.module, outerFieldTuple.elements.front()).payload);
  expect(innerType.arguments.empty() &&
             innerType.declaration != HirDeclarationId{0},
         "nested aggregate argument must itself be monomorphized");

  const auto verification = verifySemanticIr(result.module);
  for (const auto &issue : verification.issues)
    std::cerr << "semantic IR issue: " << issue.message << '\n';
  expect(verification.accepted(),
         "monomorphized HIR/MIR must pass semantic IR verification");
}

void testGenericEnumOwnerMethodMonomorphization() {
  const auto module = optionMethodFixture();
  MonomorphizationRequest request;
  request.function = HirFunctionId{0};
  request.methodOwner = MonomorphizationMethodOwner{
      HirDeclarationId{0}, {HirTypeGenericArgument{HirTypeId{0}}}, 0};

  const auto result = monomorphize(module, request);
  for (const auto &diagnostic : result.diagnostics)
    std::cerr << "method monomorphization diagnostic: " << diagnostic.message
              << '\n';
  expect(result.accepted(),
         "Option<I32>.isSome must monomorphize through its impl owner");
  expect(result.functions.size() == 1,
         "one concrete method request must emit one method instance");
  const auto &instance = result.functions.front();
  expect(instance.genericFunction == HirFunctionId{0} &&
             instance.methodOwner == request.methodOwner,
         "method instance must retain its structured owner identity");
  expect(instance.key.find("@owner{") != std::string::npos,
         "method instance key must include the generic owner");
  expect(instance.key == makeMonomorphizationInstanceKey(module, request),
         "method instance key must be deterministic at the concrete call");

  const auto &method = hirFunction(result.module, instance.function);
  expect(method.genericParameters.empty() && method.body.has_value() &&
             *method.body != HirBodyId{0},
         "concrete method must contain a cloned monomorphic HIR body");
  expect(method.parameters.size() == 1,
         "concrete method must preserve its receiver parameter");
  const auto &receiver = std::get<HirNamedType>(
      hirType(result.module, method.parameters.front().type).payload);
  expect(receiver.arguments.empty() &&
             receiver.declaration != HirDeclarationId{0},
         "method receiver must reference a concrete Option declaration");

  const auto &option = std::get<HirEnumDeclaration>(
      hirDeclaration(result.module, receiver.declaration).payload);
  expect(option.genericParameters.empty(),
         "concrete Option declaration must not retain owner parameters");
  expect(option.variants.front().fields.front().type == HirTypeId{0},
         "Option<I32> payload must be materialized as I32");

  const auto &methodMir = mirFunction(result.module, instance.function);
  expect(methodMir.locals.size() == 2 &&
             methodMir.locals[1].type == method.parameters.front().type,
         "concrete method MIR receiver must use the monomorphic owner type");
  expect(!methodMir.blocks.empty(),
         "concrete method must contain a real MIR function body");

  const auto verification = verifySemanticIr(result.module);
  for (const auto &issue : verification.issues)
    std::cerr << "method semantic IR issue: " << issue.message << '\n';
  expect(verification.accepted(),
         "owner-method monomorphization must preserve valid HIR/MIR");
}

void testMethodOwnerDiagnostics() {
  const auto module = optionMethodFixture();
  const auto missing = monomorphize(module, HirFunctionId{0}, {});
  expect(hasDiagnostic(missing,
                       MonomorphizationDiagnosticCode::MissingMethodOwner),
         "owner-dependent method without owner metadata must fail closed");

  MonomorphizationRequest wrongReceiver;
  wrongReceiver.function = HirFunctionId{0};
  wrongReceiver.methodOwner = MonomorphizationMethodOwner{
      HirDeclarationId{0}, {HirTypeGenericArgument{HirTypeId{0}}}, 1};
  const auto invalid = monomorphize(module, wrongReceiver);
  expect(hasDiagnostic(invalid,
                       MonomorphizationDiagnosticCode::InvalidMethodReceiver),
         "invalid receiver metadata must fail closed");
}

void testFailureDiagnostics() {
  const auto module = fixture();
  const auto missing = monomorphize(module, HirFunctionId{0}, {});
  expect(hasDiagnostic(
             missing,
             MonomorphizationDiagnosticCode::GenericArgumentCountMismatch),
         "missing arguments must be diagnosed");

  const auto wrongKind =
      monomorphize(module, HirFunctionId{0},
                   {HirGenericArgument{HirLifetimeGenericArgument{
                       HirLifetimeKind::Static, 0}}});
  expect(hasDiagnostic(
             wrongKind,
             MonomorphizationDiagnosticCode::GenericArgumentKindMismatch),
         "argument kind mismatch must be diagnosed");

  const auto plain = monomorphize(module, HirFunctionId{3}, {});
  expect(hasDiagnostic(plain, MonomorphizationDiagnosticCode::NonGenericTarget),
         "non-generic roots must be rejected");

  const auto recursive =
      monomorphize(module, HirFunctionId{2},
                   {HirGenericArgument{HirTypeGenericArgument{HirTypeId{0}}}});
  expect(hasDiagnostic(recursive,
                       MonomorphizationDiagnosticCode::RecursiveInstantiation),
         "argument-growing generic recursion must be diagnosed");
  const auto diagnostic = std::find_if(
      recursive.diagnostics.begin(), recursive.diagnostics.end(),
      [](const MonomorphizationDiagnostic &value) {
        return value.code ==
               MonomorphizationDiagnosticCode::RecursiveInstantiation;
      });
  expect(diagnostic != recursive.diagnostics.end() &&
             !diagnostic->instantiationStack.empty(),
         "recursive diagnostics must include the instantiation stack");
}

} // namespace

int main() {
  try {
    testStablePrimitiveAndNestedKeys();
    testTypedHirMirReplacementAndDeduplication();
    testGenericEnumOwnerMethodMonomorphization();
    testMethodOwnerDiagnostics();
    testFailureDiagnostics();
    std::cout << "monomorphization tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "monomorphization test failure: " << error.what() << '\n';
    return 1;
  }
}
