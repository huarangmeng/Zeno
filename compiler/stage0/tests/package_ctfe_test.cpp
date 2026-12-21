#include "../src/package_ctfe.h"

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

constexpr HirTypeId kI8{0};
constexpr HirTypeId kI32{1};
constexpr HirTypeId kBool{2};
constexpr HirTypeId kPair{3};

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

SourceSpan span(std::uint32_t begin = 0, std::uint32_t end = 8) {
  return {"PackageCtfeTest.zn",
          {begin, 1, begin + 1},
          {end, 1, end + 1}};
}

HirLiteral literal(HirTypeId type, HirConstValue value) {
  return {span(), type, std::move(value)};
}

MirOperand constant(HirTypeId type, HirConstValue value) {
  return MirConstantOperand{literal(type, std::move(value))};
}

MirPlace place(MirLocalId local, AccessMode access = AccessMode::Read) {
  return {span(), local, {}, access};
}

MirOperand copy(MirLocalId local) {
  return MirCopyOperand{place(local)};
}

MirStatement assign(MirLocalId destination, MirRvalue value) {
  return {span(), MirAssignStatement{
                      place(destination, AccessMode::Write),
                      std::move(value)}};
}

MirBasicBlock block(std::uint32_t id, std::vector<MirStatement> statements,
                    MirTerminatorPayload terminator) {
  return {MirBasicBlockId{id}, span(), false, std::move(statements),
          {span(), std::move(terminator)}};
}

MirLocal local(std::uint32_t id, std::string name, HirTypeId type,
               MirLocalKind kind) {
  return {MirLocalId{id}, span(), std::move(name), type, kind,
          OwnershipKind::Copy, true, std::nullopt};
}

MirFunction function(std::uint32_t id, std::string name,
                     std::vector<MirLocal> locals,
                     std::vector<MirBasicBlock> blocks) {
  MirFunction result;
  result.hirFunction = HirFunctionId{id};
  result.span = span();
  result.name = std::move(name);
  result.locals = std::move(locals);
  result.blocks = std::move(blocks);
  result.entry = MirBasicBlockId{0};
  return result;
}

void addHirFunction(SemanticIrModule &module, std::uint32_t id,
                    std::string name, HirTypeId result) {
  module.hir.bodies.push_back(
      {HirBodyId{id}, span(), {}, std::nullopt});
  module.hir.functions.push_back(
      {HirFunctionId{id}, span(), std::move(name), {}, {}, result,
       HirBodyId{id}, HirAbi::Zeno, false, false, true});
}

MirFunction constantFunction(std::uint32_t id, std::string name,
                             std::int64_t value) {
  return function(
      id, std::move(name),
      {local(0, "return", kI32, MirLocalKind::Return)},
      {block(0,
             {assign(MirLocalId{0},
                     MirUseRvalue{constant(kI32, value)})},
             MirReturnTerminator{})});
}

MirFunction callingFunction(std::uint32_t id, std::string name,
                            std::int64_t argument) {
  return function(
      id, std::move(name),
      {local(0, "return", kI32, MirLocalKind::Return)},
      {block(0, {},
             MirCallTerminator{
                 MirFunctionOperand{HirFunctionId{1}, {}},
                 {constant(kI32, argument)},
                 place(MirLocalId{0}, AccessMode::Write),
                 {MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt}),
       block(1, {}, MirReturnTerminator{})});
}

SemanticIrModule fixture() {
  SemanticIrModule module;
  module.hir.span = span(0, 100);
  module.hir.path = SymbolPath{{"tests", "package_ctfe"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {kI8, span(), HirPrimitiveType{HirPrimitiveKind::I8}},
      {kI32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {kBool, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {kPair, span(), HirNamedType{HirDeclarationId{0}, {}}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Pair",
       HirStructDeclaration{
           {}, {{span(), "tag", kI8, 0},
                {span(), "value", kI32, 1}}}},
  };

  addHirFunction(module, 0, "ordinary", kI32);
  addHirFunction(module, 1, "increment", kI32);
  addHirFunction(module, 2, "sum_loop", kI32);
  addHirFunction(module, 3, "direct_method_root", kI32);
  addHirFunction(module, 4, "static_method_root", kI32);
  addHirFunction(module, 5, "mono_identity_I32", kI32);
  addHirFunction(module, 6, "match_value", kI32);

  module.mir.functions.push_back(constantFunction(0, "ordinary", 7));
  module.mir.functions.push_back(function(
      1, "increment",
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "value", kI32, MirLocalKind::Parameter)},
      {block(0,
             {assign(MirLocalId{0},
                     MirBinaryRvalue{HirBinaryOperator::Add,
                                     copy(MirLocalId{1}),
                                     constant(kI32, std::int64_t{1})})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(function(
      2, "sum_loop",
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
             MirGotoTerminator{
                 {MirBasicBlockId{1}, MirEdgeKind::Normal}}),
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
                 place(MirLocalId{2}, AccessMode::Write),
                 {MirBasicBlockId{3}, MirEdgeKind::Normal}, std::nullopt}),
       block(3,
             {assign(MirLocalId{3},
                     MirBinaryRvalue{HirBinaryOperator::Add,
                                     copy(MirLocalId{3}),
                                     copy(MirLocalId{2})})},
             MirGotoTerminator{
                 {MirBasicBlockId{1}, MirEdgeKind::Normal}}),
       block(4,
             {assign(MirLocalId{0},
                     MirUseRvalue{copy(MirLocalId{3})})},
             MirReturnTerminator{})}));
  module.mir.functions.push_back(
      callingFunction(3, "direct_method_root", 8));
  module.mir.functions.push_back(
      callingFunction(4, "static_method_root", 10));
  module.mir.functions.push_back(
      constantFunction(5, "mono_identity_I32", 13));
  module.mir.functions.push_back(function(
      6, "match_value",
      {local(0, "return", kI32, MirLocalKind::Return),
       local(1, "value", kI32, MirLocalKind::Parameter)},
      {block(0, {},
             MirSwitchIntTerminator{
                 copy(MirLocalId{1}),
                 {{HirConstValue{std::int64_t{1}},
                   {MirBasicBlockId{1}, MirEdgeKind::Normal}}},
                 {MirBasicBlockId{2}, MirEdgeKind::Normal}}),
       block(1,
             {assign(MirLocalId{0},
                     MirUseRvalue{constant(kI32, std::int64_t{11})})},
             MirReturnTerminator{}),
       block(2,
             {assign(MirLocalId{0},
                     MirUseRvalue{constant(kI32, std::int64_t{22})})},
             MirReturnTerminator{})}));
  return module;
}

PackageCtfeValueRequest request(
    std::string id, HirFunctionId function,
    PackageCtfeInvocationKind invocation =
        PackageCtfeInvocationKind::Function,
    PackageCtfeValueKind kind = PackageCtfeValueKind::Const,
    std::vector<CtfeValue> arguments = {}) {
  return {std::move(id), span(), kind, invocation, function,
          std::move(arguments), PackageCtfeStaticLifetime::Trivial};
}

const PackageCtfeMaterialized &materialized(const PackageCtfeResult &result,
                                            std::string_view id) {
  const auto found = std::ranges::find(result.materialized, id,
                                       &PackageCtfeMaterialized::id);
  expect(found != result.materialized.end(),
         "expected package CTFE materialization is missing");
  return *found;
}

std::int64_t integer(const PackageCtfeResult &result, std::string_view id) {
  const auto *value = std::get_if<CtfeValue>(&materialized(result, id).payload);
  expect(value != nullptr, "materialized payload should be a CTFE value");
  return std::get<std::int64_t>(value->payload);
}

void testStructuredMaterialization() {
  const auto module = fixture();
  PackageCtfePlan plan;
  plan.values = {
      request("ordinary", HirFunctionId{0}),
      request("direct", HirFunctionId{3},
              PackageCtfeInvocationKind::DirectMethod),
      request("static", HirFunctionId{4},
              PackageCtfeInvocationKind::StaticMethod,
              PackageCtfeValueKind::Static),
      request("loop", HirFunctionId{2},
              PackageCtfeInvocationKind::Function,
              PackageCtfeValueKind::Const,
              {makeCtfeValue(kI32,
                             HirConstValue{std::int64_t{4}})}),
      request("match", HirFunctionId{6},
              PackageCtfeInvocationKind::Function,
              PackageCtfeValueKind::Const,
              {makeCtfeValue(kI32,
                             HirConstValue{std::int64_t{1}})}),
      request("mono", HirFunctionId{5},
              PackageCtfeInvocationKind::MonomorphizedFunction),
  };
  plan.layouts = {{"pair_layout", span(), kPair}};

  const auto result = materializePackageCtfe(module, plan);
  for (const auto &diagnostic : result.diagnostics)
    std::cerr << "unexpected CTFE diagnostic "
              << static_cast<int>(diagnostic.code) << ": "
              << diagnostic.message << '\n';
  expect(result.accepted(),
         "structured const/static/layout materialization should succeed");
  expect(result.materialized.size() == 7,
         "all structured requests should materialize");
  expect(integer(result, "ordinary") == 7,
         "ordinary function result should materialize");
  expect(integer(result, "direct") == 9,
         "direct method call should execute through MIR call");
  expect(integer(result, "static") == 11,
         "static method call should execute through MIR call");
  expect(integer(result, "loop") == 10,
         "MIR loop should materialize its final value");
  expect(integer(result, "match") == 11,
         "MIR match switch should select the matching arm");
  expect(integer(result, "mono") == 13,
         "already monomorphized instance should materialize");

  const auto *layout = std::get_if<PackageCtfeLayout>(
      &materialized(result, "pair_layout").payload);
  expect(layout != nullptr, "layout request should produce a layout");
  expect(layout->size == 8 && layout->alignment == 4 &&
             layout->fieldOffsets == std::vector<std::uint64_t>({0, 4}),
         "struct layout should include padding and stable field offsets");
}

void expectForbidden(SemanticIrModule module, PackageCtfePlan plan,
                     PackageCtfeDiagnosticCode code,
                     std::string_view message) {
  const auto first = materializePackageCtfe(module, plan);
  const auto second = materializePackageCtfe(module, plan);
  expect(!first.accepted() && first.materialized.empty(), message);
  expect(first.diagnostics.size() == 1 &&
             first.diagnostics.front().code == code,
         message);
  expect(first.diagnostics == second.diagnostics,
         "package CTFE diagnostics must be stable across runs");
}

void testForbiddenEffects() {
  for (const auto index : {3, 1}) {
    auto module = fixture();
    module.hir.functions[index].isConst = false;
    PackageCtfePlan plan;
    plan.values = {request("unmarked", HirFunctionId{3})};
    expectForbidden(module, plan, PackageCtfeDiagnosticCode::MissingConstAnnotation,
                    "both entry and nested callee require @Const");
  }
  {
    auto module = fixture();
    PackageCtfePlan plan;
    plan.values = {request("runtime_io", HirFunctionId{3})};
    plan.functionPolicies = {
        {HirFunctionId{1}, {PackageCtfeRuntimeCapability::RuntimeIo}}};
    const auto result = materializePackageCtfe(module, plan);
    expect(!result.accepted() && result.diagnostics.size() == 1 &&
               result.diagnostics.front().code ==
                   PackageCtfeDiagnosticCode::ForbiddenRuntimeIo,
           "runtime I/O must be rejected before interpretation");
    expect(result.diagnostics.front().callPath ==
               std::vector<HirFunctionId>({HirFunctionId{3},
                                           HirFunctionId{1}}),
           "transitive forbidden call should report a stable call path");
  }
  {
    auto module = fixture();
    module.hir.functions[1].isExtern = true;
    module.hir.functions[1].abi = HirAbi::C;
    module.hir.functions[1].body.reset();
    std::erase_if(module.mir.functions, [](const MirFunction &function) {
      return function.hirFunction == HirFunctionId{1};
    });
    PackageCtfePlan plan;
    plan.values = {request("ffi", HirFunctionId{3})};
    expectForbidden(std::move(module), std::move(plan),
                    PackageCtfeDiagnosticCode::ForbiddenFfi,
                    "FFI must be rejected");
  }
  {
    auto module = fixture();
    module.mir.functions[0].facts.effects.add(Effect::Allocates);
    PackageCtfePlan plan;
    plan.values = {request("allocator", HirFunctionId{0})};
    expectForbidden(std::move(module), std::move(plan),
                    PackageCtfeDiagnosticCode::ForbiddenAllocator,
                    "allocator use must be rejected");
  }
  {
    auto module = fixture();
    module.mir.functions[0].facts.effects.add(Effect::MayBlock);
    PackageCtfePlan plan;
    plan.values = {request("thread", HirFunctionId{0})};
    expectForbidden(std::move(module), std::move(plan),
                    PackageCtfeDiagnosticCode::ForbiddenThread,
                    "thread/blocking use must be rejected");
  }
  {
    auto module = fixture();
    module.hir.functions[0].isAsync = true;
    module.mir.functions[0].facts.effects.add(Effect::Async);
    PackageCtfePlan plan;
    plan.values = {request("task", HirFunctionId{0})};
    expectForbidden(std::move(module), std::move(plan),
                    PackageCtfeDiagnosticCode::ForbiddenTask,
                    "task/async use must be rejected");
  }
  {
    auto module = fixture();
    PackageCtfePlan plan;
    auto staticRequest =
        request("exit_destructor", HirFunctionId{0},
                PackageCtfeInvocationKind::Function,
                PackageCtfeValueKind::Static);
    staticRequest.staticLifetime =
        PackageCtfeStaticLifetime::RegistersExitDestructor;
    plan.values = {std::move(staticRequest)};
    expectForbidden(
        std::move(module), std::move(plan),
        PackageCtfeDiagnosticCode::ForbiddenExitDestructorInitialization,
        "exit-destructor initialization must be rejected");
  }
}

void testNonMonomorphizedInputFailsClosed() {
  auto module = fixture();
  module.hir.functions[5].genericParameters.push_back(
      {span(), "T", HirGenericParameterKind::Type, std::nullopt});
  PackageCtfePlan plan;
  plan.values = {request("generic", HirFunctionId{5},
                         PackageCtfeInvocationKind::MonomorphizedFunction)};
  const auto result = materializePackageCtfe(module, plan);
  expect(!result.accepted() && result.materialized.empty() &&
             result.diagnostics.size() == 1 &&
             result.diagnostics.front().code ==
                 PackageCtfeDiagnosticCode::NonMonomorphizedFunction,
         "unsubstituted generic function must fail closed");
}

} // namespace

int main() {
  try {
    testStructuredMaterialization();
    testForbiddenEffects();
    testNonMonomorphizedInputFailsClosed();
    std::cout << "package_ctfe_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "package_ctfe_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
