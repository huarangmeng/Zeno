#include "../src/ctfe.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace zeno::stage0::semantic;

constexpr HirTypeId kI8{0};
constexpr HirTypeId kI32{1};
constexpr HirTypeId kU32{2};
constexpr HirTypeId kBool{3};
constexpr HirTypeId kUnit{4};
constexpr HirTypeId kTuple{5};
constexpr HirTypeId kArray{6};
constexpr HirTypeId kStruct{7};
constexpr HirTypeId kEnum{8};

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

SourceSpan span(std::uint32_t begin = 0, std::uint32_t end = 8) {
  return {"CtfeTest.zn", {begin, 1, begin + 1}, {end, 1, end + 1}};
}

HirLiteral literal(HirTypeId type, HirConstValue value) {
  return {span(), type, std::move(value)};
}

MirPlace place(MirLocalId local,
               std::vector<MirProjection> projections = {},
               AccessMode access = AccessMode::Read) {
  return {span(), local, std::move(projections), access};
}

MirOperand constant(HirTypeId type, HirConstValue value) {
  return MirConstantOperand{literal(type, std::move(value))};
}

MirOperand copy(MirLocalId local,
                std::vector<MirProjection> projections = {}) {
  return MirCopyOperand{place(local, std::move(projections))};
}

MirStatement assign(MirLocalId destination, MirRvalue value,
                    std::vector<MirProjection> projections = {}) {
  return {span(), MirAssignStatement{
                      place(destination, std::move(projections),
                            AccessMode::Write),
                      std::move(value)}};
}

MirTerminator terminator(MirTerminatorPayload payload) {
  return {span(), std::move(payload)};
}

MirLocal local(std::uint32_t id, std::string name, HirTypeId type,
               MirLocalKind kind) {
  return {MirLocalId{id}, span(), std::move(name), type, kind,
          OwnershipKind::Copy, true, std::nullopt};
}

MirBasicBlock block(std::uint32_t id, std::vector<MirStatement> statements,
                    MirTerminatorPayload payload) {
  return {MirBasicBlockId{id}, span(), false, std::move(statements),
          terminator(std::move(payload))};
}

MirFunction function(std::uint32_t id, std::string name, HirTypeId result,
                     std::vector<MirLocal> locals,
                     std::vector<MirBasicBlock> blocks) {
  (void)result;
  MirFunction value;
  value.hirFunction = HirFunctionId{id};
  value.span = span();
  value.name = std::move(name);
  value.locals = std::move(locals);
  value.blocks = std::move(blocks);
  value.entry = MirBasicBlockId{0};
  return value;
}

void addHirFunction(SemanticIrModule &module, std::uint32_t id,
                    std::string name, HirTypeId result,
                    bool isExtern = false) {
  module.hir.functions.push_back(
      {HirFunctionId{id}, span(), std::move(name), {}, {}, result,
       std::nullopt, HirAbi::Zeno, false, isExtern, !isExtern});
}

SemanticIrModule fixture() {
  SemanticIrModule module;
  module.hir.span = span(0, 100);
  module.hir.path = SymbolPath{{"tests", "ctfe"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {kI8, span(), HirPrimitiveType{HirPrimitiveKind::I8}},
      {kI32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {kU32, span(), HirPrimitiveType{HirPrimitiveKind::U32}},
      {kBool, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {kUnit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {kTuple, span(), HirTupleType{{kI32, kBool}}},
      {kArray, span(), HirArrayType{kI32, 3}},
      {kStruct, span(), HirNamedType{HirDeclarationId{0}, {}}},
      {kEnum, span(), HirNamedType{HirDeclarationId{1}, {}}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Pair",
       HirStructDeclaration{{}, {{span(), "left", kI32, 0},
                                 {span(), "right", kBool, 1}}}},
      {HirDeclarationId{1}, span(), "Maybe",
       HirEnumDeclaration{{}, {{span(), "Some", 9,
                                {{span(), "value", kI32, 0}}}}}},
  };

  addHirFunction(module, 0, "sum_to", kI32);
  addHirFunction(module, 1, "increment", kI32);
  addHirFunction(module, 2, "tuple_value", kTuple);
  addHirFunction(module, 3, "array_value", kArray);
  addHirFunction(module, 4, "struct_value", kStruct);
  addHirFunction(module, 5, "enum_value", kEnum);
  addHirFunction(module, 6, "enum_discriminant", kU32);
  addHirFunction(module, 7, "overflow", kI8);
  addHirFunction(module, 8, "divide", kI32);
  addHirFunction(module, 9, "divide_caller", kI32);
  addHirFunction(module, 10, "infinite", kUnit);
  addHirFunction(module, 11, "unsupported_borrow", kI32);
  addHirFunction(module, 12, "forbidden", kI32, true);
  addHirFunction(module, 13, "out_of_bounds", kI32);
  addHirFunction(module, 14, "recursive", kI32);
  addHirFunction(module, 15, "boolean_value", kBool);

  module.mir.functions.push_back(function(
      1, "increment", kI32,
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "value", kI32, MirLocalKind::Parameter)},
      {block(0,
             {assign(MirLocalId{0},
                     MirBinaryRvalue{HirBinaryOperator::Add,
                                     copy(MirLocalId{1}),
                                     constant(kI32, std::int64_t{1})})},
             MirReturnTerminator{})}));

  module.mir.functions.push_back(function(
      0, "sum_to", kI32,
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "limit", kI32, MirLocalKind::Parameter),
       local(2, "index", kI32, MirLocalKind::User),
       local(3, "sum", kI32, MirLocalKind::User),
       local(4, "condition", kBool, MirLocalKind::Temporary)},
      {block(0,
             {assign(MirLocalId{2},
                     MirUseRvalue{constant(kI32, std::int64_t{0})}),
              assign(MirLocalId{3},
                     MirUseRvalue{constant(kI32, std::int64_t{0})})},
             MirGotoTerminator{{MirBasicBlockId{1}, MirEdgeKind::Normal}}),
       block(1,
             {assign(MirLocalId{4},
                     MirBinaryRvalue{HirBinaryOperator::Less,
                                     copy(MirLocalId{2}),
                                     copy(MirLocalId{1})})},
             MirSwitchIntTerminator{
                 copy(MirLocalId{4}),
                 {{HirConstValue{true},
                   {MirBasicBlockId{2}, MirEdgeKind::Normal}}},
                 {MirBasicBlockId{4}, MirEdgeKind::Normal}}),
       block(2, {},
             MirCallTerminator{
                 MirFunctionOperand{HirFunctionId{1}, {}},
                 {copy(MirLocalId{2})},
                 place(MirLocalId{2}, {}, AccessMode::Write),
                 {MirBasicBlockId{3}, MirEdgeKind::Normal}, std::nullopt}),
       block(3,
             {assign(MirLocalId{3},
                     MirBinaryRvalue{HirBinaryOperator::Add,
                                     copy(MirLocalId{3}),
                                     copy(MirLocalId{2})})},
             MirGotoTerminator{{MirBasicBlockId{1}, MirEdgeKind::Normal}}),
       block(4,
             {assign(MirLocalId{0},
                     MirUseRvalue{copy(MirLocalId{3})})},
             MirReturnTerminator{})}));

  module.mir.functions.push_back(function(
      2, "tuple_value", kTuple,
      {local(0, "return", kTuple, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirAggregateRvalue{MirAggregateKind::Tuple, std::nullopt,
                                        {},
                                        {constant(kI32, std::int64_t{7}),
                                         constant(kBool, true)}})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      3, "array_value", kArray,
      {local(0, "return", kArray, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirAggregateRvalue{
                         MirAggregateKind::Array, std::nullopt, {},
                         {constant(kI32, std::int64_t{2}),
                          constant(kI32, std::int64_t{3}),
                          constant(kI32, std::int64_t{5})}})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      4, "struct_value", kStruct,
      {local(0, "return", kStruct, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirAggregateRvalue{MirAggregateKind::Struct,
                                        HirDeclarationId{0}, {},
                                        {constant(kI32, std::int64_t{11}),
                                         constant(kBool, false)}})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      5, "enum_value", kEnum,
      {local(0, "return", kEnum, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirAggregateRvalue{MirAggregateKind::EnumVariant,
                                        HirDeclarationId{1}, {},
                                        {constant(kI32, std::int64_t{13})}})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      6, "enum_discriminant", kU32,
      {local(0, "return", kU32, MirLocalKind::Return),
       local(1, "variant", kEnum, MirLocalKind::Temporary)},
      {block(0,
             {assign(MirLocalId{1},
                     MirAggregateRvalue{MirAggregateKind::EnumVariant,
                                        HirDeclarationId{1}, {},
                                        {constant(kI32, std::int64_t{13})}}),
              assign(MirLocalId{0},
                     MirDiscriminantRvalue{place(MirLocalId{1})})},
             MirReturnTerminator{})}));

  module.mir.functions.push_back(function(
      7, "overflow", kI8,
      {local(0, "return", kI8, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirBinaryRvalue{HirBinaryOperator::Add,
                                     constant(kI8, std::int64_t{127}),
                                     constant(kI8, std::int64_t{1})})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      8, "divide", kI32,
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "denominator", kI32, MirLocalKind::Parameter)},
      {block(0,
             {assign(MirLocalId{0},
                     MirBinaryRvalue{HirBinaryOperator::Divide,
                                     constant(kI32, std::int64_t{42}),
                                     copy(MirLocalId{1})})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      9, "divide_caller", kI32,
      {local(0, "return", kI32, MirLocalKind::Return)},
      {block(0, {},
             MirCallTerminator{
                 MirFunctionOperand{HirFunctionId{8}, {}},
                 {constant(kI32, std::int64_t{0})},
                 place(MirLocalId{0}, {}, AccessMode::Write),
                 {MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt}),
       block(1, {}, MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      10, "infinite", kUnit, {},
      {block(0, {},
             MirGotoTerminator{{MirBasicBlockId{0}, MirEdgeKind::Normal}})}));
  module.mir.functions.push_back(function(
      11, "unsupported_borrow", kI32,
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "value", kI32, MirLocalKind::User)},
      {block(0,
             {assign(MirLocalId{1},
                     MirUseRvalue{constant(kI32, std::int64_t{1})}),
              assign(MirLocalId{0},
                     MirBorrowRvalue{AccessMode::BorrowShared,
                                     place(MirLocalId{1})})},
             MirReturnTerminator{})}));
  auto forbidden = function(
      12, "forbidden", kI32,
      {local(0, "return", kI32, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirUseRvalue{constant(kI32, std::int64_t{1})})},
             MirReturnTerminator{})});
  forbidden.facts.trust = TrustLevel::Trusted;
  module.mir.functions.push_back(std::move(forbidden));
  module.mir.functions.push_back(function(
      13, "out_of_bounds", kI32,
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "values", kArray, MirLocalKind::Temporary)},
      {block(0,
             {assign(MirLocalId{1},
                     MirAggregateRvalue{
                         MirAggregateKind::Array, std::nullopt, {},
                         {constant(kI32, std::int64_t{1}),
                          constant(kI32, std::int64_t{2}),
                          constant(kI32, std::int64_t{3})}}),
              assign(MirLocalId{0},
                     MirUseRvalue{copy(
                         MirLocalId{1},
                         {MirConstantIndexProjection{9, 3, false}})})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      14, "recursive", kI32,
      {local(0, "return", kI32, MirLocalKind::Return)},
      {block(0, {},
             MirCallTerminator{
                 MirFunctionOperand{HirFunctionId{14}, {}}, {},
                 place(MirLocalId{0}, {}, AccessMode::Write),
                 {MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt}),
       block(1, {}, MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      15, "boolean_value", kBool,
      {local(0, "return", kBool, MirLocalKind::Return),
       local(1, "not_false", kBool, MirLocalKind::Temporary)},
      {block(0,
             {assign(MirLocalId{1},
                     MirUnaryRvalue{HirUnaryOperator::LogicalNot,
                                    constant(kBool, false)}),
              assign(MirLocalId{0},
                     MirBinaryRvalue{HirBinaryOperator::LogicalAnd,
                                     constant(kBool, true),
                                     copy(MirLocalId{1})})},
             MirReturnTerminator{})}));
  return module;
}

CtfeAggregateValue aggregate(const CtfeResult &result) {
  expect(result.accepted(), "aggregate CTFE evaluation should succeed");
  const auto *value =
      std::get_if<CtfeAggregateValue>(&result.value->payload);
  expect(value != nullptr, "CTFE result should be an aggregate");
  return *value;
}

void expectDiagnostic(const CtfeResult &result, CtfeDiagnosticCode code,
                      std::string_view message) {
  expect(!result.accepted(), message);
  expect(result.diagnostics.size() == 1,
         "CTFE failure should produce one deterministic root diagnostic");
  expect(result.diagnostics.front().code == code, message);
  expect(!result.diagnostics.front().message.empty(),
         "CTFE diagnostic message must be explicit");
}

void testScalarValuesArithmeticBranchLoopAndCall() {
  const auto module = fixture();
  const auto sum = evaluateCtfe(
      module, HirFunctionId{0},
      {makeCtfeValue(kI32, HirConstValue{std::int64_t{4}})});
  expect(sum.accepted(), "finite loop/call CTFE should succeed");
  expect(std::get<std::int64_t>(sum.value->payload) == 10,
         "sum_to(4) should evaluate to 10");
  expect(sum.steps > 10, "loop should consume real interpreter steps");

  const auto boolean = evaluateCtfe(module, HirFunctionId{15});
  expect(boolean.accepted() && std::get<bool>(boolean.value->payload),
         "boolean unary/binary operations should evaluate");

  const std::vector<HirConstValue> scalars = {
      HirUnitValue{}, HirNullValue{}, true, std::int64_t{-7},
      std::uint64_t{9}, 1.25, char32_t{U'Z'}, std::string{"zeno"}};
  for (const auto &scalar : scalars) {
    const auto value = makeCtfeValue(kI32, scalar);
    expect(value.scalar() && value.asHirConst() == scalar,
           "HirConstValue should round-trip through CtfeValue");
  }
}

void testTupleArrayStructAndEnumConstants() {
  const auto module = fixture();
  const auto tuple = aggregate(evaluateCtfe(module, HirFunctionId{2}));
  expect(tuple.kind == MirAggregateKind::Tuple && tuple.fields.size() == 2 &&
             std::get<std::int64_t>(tuple.fields[0].payload) == 7 &&
             std::get<bool>(tuple.fields[1].payload),
         "tuple CTFE value should retain typed fields");

  const auto array = aggregate(evaluateCtfe(module, HirFunctionId{3}));
  expect(array.kind == MirAggregateKind::Array && array.fields.size() == 3 &&
             std::get<std::int64_t>(array.fields[2].payload) == 5,
         "array CTFE value should retain element order");

  const auto structure = aggregate(evaluateCtfe(module, HirFunctionId{4}));
  expect(structure.kind == MirAggregateKind::Struct &&
             structure.declaration == HirDeclarationId{0} &&
             std::get<std::int64_t>(structure.fields[0].payload) == 11,
         "struct CTFE value should retain declaration identity");

  const auto enumeration = aggregate(evaluateCtfe(module, HirFunctionId{5}));
  expect(enumeration.kind == MirAggregateKind::EnumVariant &&
             enumeration.declaration == HirDeclarationId{1} &&
             enumeration.variantIndex == 0 && enumeration.discriminant == 9,
         "enum CTFE value should retain variant identity and discriminant");
  const auto discriminant = evaluateCtfe(module, HirFunctionId{6});
  expect(discriminant.accepted() &&
             std::get<std::uint64_t>(discriminant.value->payload) == 9,
         "MIR discriminant rvalue should read enum metadata");
}

void testDeterministicFailureDiagnostics() {
  const auto module = fixture();
  expectDiagnostic(evaluateCtfe(module, HirFunctionId{7}),
                   CtfeDiagnosticCode::Overflow,
                   "I8 overflow should be diagnosed");
  const auto divide = evaluateCtfe(module, HirFunctionId{9});
  expectDiagnostic(divide, CtfeDiagnosticCode::DivideByZero,
                   "division by zero should be diagnosed");
  expect(divide.diagnostics.front().callStack.size() == 2 &&
             divide.diagnostics.front().callStack[0].name == "divide_caller" &&
             divide.diagnostics.front().callStack[1].name == "divide",
         "nested CTFE diagnostic should preserve the compile-time call stack");
  expectDiagnostic(evaluateCtfe(module, HirFunctionId{13}),
                   CtfeDiagnosticCode::IndexOutOfBounds,
                   "constant index out of bounds should be diagnosed");
  expectDiagnostic(evaluateCtfe(module, HirFunctionId{11}),
                   CtfeDiagnosticCode::UnsupportedOperation,
                   "unsupported borrow should be diagnosed explicitly");
  expectDiagnostic(evaluateCtfe(module, HirFunctionId{12}),
                   CtfeDiagnosticCode::ForbiddenCall,
                   "trust/extern execution should be forbidden in CTFE");

  auto unmarked = fixture();
  unmarked.hir.functions[8].isConst = false;
  expectDiagnostic(evaluateCtfe(unmarked, HirFunctionId{9}),
                   CtfeDiagnosticCode::ForbiddenCall,
                   "an unmarked nested callee cannot execute during CTFE");

  CtfeOptions fuel;
  fuel.stepLimit = 12;
  expectDiagnostic(evaluateCtfe(module, HirFunctionId{10}, {}, fuel),
                   CtfeDiagnosticCode::StepLimitExceeded,
                   "infinite loop should stop at the fuel limit");
  CtfeOptions recursion;
  recursion.stepLimit = 100;
  recursion.callDepthLimit = 4;
  expectDiagnostic(evaluateCtfe(module, HirFunctionId{14}, {}, recursion),
                   CtfeDiagnosticCode::RecursionLimitExceeded,
                   "infinite recursion should stop at the call-depth limit");
}

} // namespace

int main() {
  try {
    testScalarValuesArithmeticBranchLoopAndCall();
    testTupleArrayStructAndEnumConstants();
    testDeterministicFailureDiagnostics();
  } catch (const std::exception &error) {
    std::cerr << "ctfe_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "ctfe_test: PASS\n";
  return 0;
}
