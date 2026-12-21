#include "../src/mir_cfg_lowering.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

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
  return {"MirCfgLoweringTest.zn",
          {begin, 1, begin + 1},
          {end, 1, end + 1}};
}

HirLiteral literal(HirTypeId type, HirConstValue value) {
  return {span(), type, std::move(value)};
}

HirExpression expression(HirExpressionId id, HirTypeId type,
                         HirExpressionPayload payload,
                         AccessMode access = AccessMode::Read,
                         SourceSpan source = span()) {
  return {id, std::move(source), type, access, std::move(payload)};
}

HirModule fixture() {
  const HirTypeId i32{0};
  const HirTypeId boolean{1};
  const HirTypeId unit{2};
  HirModule module;
  module.span = span(0, 60);
  module.path = SymbolPath{{"tests", "mir_cfg"}};
  module.types = {
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {boolean, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
  };
  module.patterns = {
      {HirPatternId{0}, span(), boolean,
       HirBindingPattern{"flag", HirBindingMode::Value, std::nullopt}},
      {HirPatternId{1}, span(), i32,
       HirBindingPattern{"x", HirBindingMode::Value, std::nullopt}},
      {HirPatternId{2}, span(), i32,
       HirLiteralPattern{literal(i32, std::int64_t{1})}},
      {HirPatternId{3}, span(), i32, HirWildcardPattern{}},
  };

  module.expressions = {
      expression(HirExpressionId{0}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{1})}),
      expression(HirExpressionId{1}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{2})}),
      expression(HirExpressionId{2}, boolean, HirLocalExpression{0}),
      expression(HirExpressionId{3}, i32,
                 HirIfExpression{HirExpressionId{2}, HirBodyId{1},
                                 HirBodyId{2}}),
      expression(HirExpressionId{4}, i32, HirLocalExpression{1}),
      expression(HirExpressionId{5}, i32,
                 HirCallExpression{HirDirectCallTarget{HirFunctionId{1}}, {},
                                   {HirExpressionId{4}}}),
      expression(HirExpressionId{6}, i32,
                 HirMatchExpression{
                     HirExpressionId{4},
                     {{span(), HirPatternId{2}, HirExpressionId{2},
                       HirBodyId{3}},
                      {span(), HirPatternId{3}, std::nullopt, HirBodyId{4}}}}),
      expression(HirExpressionId{7}, i32,
                 HirBlockExpression{HirBodyId{5}}),
      expression(HirExpressionId{8}, i32,
                 HirReturnExpression{HirExpressionId{0}, std::monostate{}}),
      expression(HirExpressionId{9}, unit,
                 HirAssignmentExpression{HirAssignmentOperator::Assign,
                                         HirExpressionId{4},
                                         HirExpressionId{1}}),
  };

  module.bodies = {
      {HirBodyId{0}, span(),
       {{span(), HirLetStatement{HirPatternId{1}, i32,
                                 HirExpressionId{3}}},
        {span(), HirExpressionStatement{HirExpressionId{5}}},
        {span(), HirExpressionStatement{HirExpressionId{9}}}},
       HirExpressionId{6}},
      {HirBodyId{1}, span(), {}, HirExpressionId{7}},
      {HirBodyId{2}, span(), {}, HirExpressionId{1}},
      {HirBodyId{3}, span(), {}, HirExpressionId{1}},
      {HirBodyId{4}, span(), {}, HirExpressionId{8}},
      {HirBodyId{5}, span(), {}, HirExpressionId{0}},
  };

  module.functions = {
      {HirFunctionId{0}, span(), "main", {},
       {{span(), 0, HirPatternId{0}, boolean, AccessMode::Read}}, i32,
       HirBodyId{0}, HirAbi::Zeno, false, false},
      {HirFunctionId{1}, span(), "helper", {},
       {{span(), 0, HirPatternId{3}, i32, AccessMode::Read}}, i32,
       std::nullopt, HirAbi::C, false, true},
  };
  return module;
}

HirModule loopFixture() {
  const HirTypeId i32{0};
  const HirTypeId boolean{1};
  const HirTypeId unit{2};
  const HirTypeId never{3};
  HirModule module;
  module.span = span(0, 120);
  module.path = SymbolPath{{"tests", "mir_cfg_loops"}};
  module.types = {
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {boolean, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {never, span(), HirPrimitiveType{HirPrimitiveKind::Never}},
  };
  module.patterns = {
      {HirPatternId{0}, span(10, 11), i32,
       HirBindingPattern{"$iterator", HirBindingMode::Value, std::nullopt}},
      {HirPatternId{1}, span(12, 13), i32,
       HirBindingPattern{"item", HirBindingMode::Value, std::nullopt}},
      {HirPatternId{2}, span(14, 15), i32, HirWildcardPattern{}},
  };
  module.expressions = {
      expression(HirExpressionId{0}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{0})}),
      expression(HirExpressionId{1}, boolean,
                 HirLiteralExpression{literal(boolean, true)}),
      expression(HirExpressionId{2}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{1})}),
      expression(HirExpressionId{3}, never,
                 HirControlExpression{std::nullopt, HirContinueExpression{}},
                 AccessMode::Read, span(30, 31)),
      expression(HirExpressionId{4}, never,
                 HirControlExpression{std::nullopt, HirBreakExpression{}},
                 AccessMode::Read, span(40, 41)),
      expression(HirExpressionId{5}, unit,
                 HirControlExpression{
                     std::nullopt,
                     HirWhileExpression{HirExpressionId{1}, HirBodyId{2}}},
                 AccessMode::Read, span(50, 51)),
      expression(HirExpressionId{6}, unit,
                 HirControlExpression{
                     std::nullopt,
                     HirWhileExpression{HirExpressionId{1}, HirBodyId{1}}},
                 AccessMode::Read, span(60, 61)),
      expression(
          HirExpressionId{7}, unit,
          HirControlExpression{
              std::nullopt,
              HirForExpression{
                  HirPatternId{1},
                  HirForIteratorContract{HirPatternId{0}, HirExpressionId{0},
                                         HirExpressionId{1},
                                         HirExpressionId{2}},
                  HirBodyId{3}}},
          AccessMode::Read, span(70, 71)),
  };
  module.bodies = {
      {HirBodyId{0}, span(0, 100),
       {{span(60, 62), HirExpressionStatement{HirExpressionId{6}}},
        {span(70, 72), HirExpressionStatement{HirExpressionId{7}}}},
       std::nullopt},
      {HirBodyId{1}, span(61, 69),
       {{span(50, 52), HirExpressionStatement{HirExpressionId{5}}},
        {span(40, 42), HirExpressionStatement{HirExpressionId{4}}}},
       std::nullopt},
      {HirBodyId{2}, span(51, 59),
       {{span(30, 32), HirExpressionStatement{HirExpressionId{3}}}},
       std::nullopt},
      {HirBodyId{3}, span(71, 79),
       {{span(40, 42), HirExpressionStatement{HirExpressionId{4}}}},
       std::nullopt},
  };
  module.functions = {
      {HirFunctionId{0}, span(0, 100), "loops", {}, {}, unit, HirBodyId{0},
       HirAbi::Zeno, false, false},
  };
  return module;
}

HirModule tryFixture(bool propagateError = false) {
  const HirTypeId i32{0};
  const HirTypeId boolean{1};
  HirModule module;
  module.span = span(0, 160);
  module.path = SymbolPath{{"tests", "mir_cfg_try"}};
  module.types = {
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {boolean, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
  };
  module.patterns = {
      {HirPatternId{0}, span(10, 11), i32,
       HirBindingPattern{"value", HirBindingMode::Value, std::nullopt}},
      {HirPatternId{1}, span(12, 13), i32,
       HirBindingPattern{"error", HirBindingMode::Value, std::nullopt}},
  };
  module.expressions = {
      expression(HirExpressionId{0}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{99})},
                 AccessMode::Read, span(20, 21)),
      expression(HirExpressionId{1}, boolean,
                 HirLiteralExpression{literal(boolean, true)},
                 AccessMode::Read, span(22, 23)),
      expression(HirExpressionId{2}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{7})},
                 AccessMode::Read, span(24, 25)),
      expression(HirExpressionId{3}, i32,
                 HirLiteralExpression{literal(i32, std::int64_t{13})},
                 AccessMode::Read, span(26, 27)),
      expression(HirExpressionId{4}, i32, HirLocalExpression{0},
                 AccessMode::Read, span(28, 29)),
      expression(HirExpressionId{5}, i32, HirLocalExpression{1},
                 AccessMode::Read, span(30, 31)),
      expression(
          HirExpressionId{6}, i32,
          HirControlExpression{
              std::nullopt,
              HirTryExpression{
                  HirExpressionId{0}, HirExpressionId{1},
                  HirTryBranch{HirPatternId{0}, HirExpressionId{2},
                               HirBodyId{1}},
                  propagateError
                      ? HirTryErrorAction{
                            HirTryPropagation{HirExpressionId{3}}}
                      : HirTryErrorAction{HirTryBranch{
                            HirPatternId{1}, HirExpressionId{3},
                            HirBodyId{2}}}}},
          AccessMode::Read, span(32, 40)),
  };
  module.bodies = {
      {HirBodyId{0}, span(0, 80), {}, HirExpressionId{6}},
      {HirBodyId{1}, span(41, 50), {}, HirExpressionId{4}},
      {HirBodyId{2}, span(51, 60), {}, HirExpressionId{5}},
  };
  module.functions = {
      {HirFunctionId{0}, span(0, 80), "try_value", {}, {}, i32,
       HirBodyId{0}, HirAbi::Zeno, false, false},
  };
  return module;
}

MirCfgLoweringOptions tryOptions(OwnershipKind i32Ownership =
                                     OwnershipKind::Copy) {
  MirCfgLoweringOptions options;
  options.resolvers.patternLocal = [](HirPatternId pattern) {
    return std::optional<std::uint32_t>{pattern.value};
  };
  options.resolvers.ownership = [i32Ownership](HirTypeId type) {
    return type == HirTypeId{0} ? i32Ownership : OwnershipKind::Copy;
  };
  return options;
}

template <typename T> std::size_t terminatorCount(const MirFunction &function) {
  std::size_t count = 0;
  for (const auto &block : function.blocks)
    count += std::holds_alternative<T>(block.terminator.payload) ? 1U : 0U;
  return count;
}

bool hasDiagnostic(const MirCfgLoweringResult &result,
                   MirCfgDiagnosticCode code) {
  for (const auto &diagnostic : result.diagnostics) {
    if (diagnostic.code == code)
      return true;
  }
  return false;
}

void testMultiBlockIfMatchCallCleanupAndVerification() {
  auto module = fixture();
  const auto lowered = lowerMirCfg(module, HirFunctionId{0});
  if (!lowered.accepted()) {
    std::string message = "CFG lowering failed:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  const auto &mir = *lowered.function;
  expect(mir.blocks.size() >= 12, "if/match/call should form many basic blocks");
  expect(terminatorCount<MirSwitchIntTerminator>(mir) >= 3,
         "if, match pattern, and match guard should use switch-int");
  expect(terminatorCount<MirGotoTerminator>(mir) >= 3,
         "branch joins should use goto");
  expect(terminatorCount<MirCallTerminator>(mir) == 1,
         "ordinary HIR call should become one MIR call terminator");
  expect(terminatorCount<MirReturnTerminator>(mir) >= 2,
         "tail completion and explicit return should both return");
  expect(terminatorCount<MirUnreachableTerminator>(mir) >= 1,
         "cleanup/non-exhaustive paths should terminate as unreachable");

  bool sawCleanupBlock = false;
  bool sawCleanupEdge = false;
  bool sawCallDestination = false;
  bool sawAssignment = false;
  bool sawUserLocal = false;
  for (const auto &local : mir.locals)
    sawUserLocal = sawUserLocal || local.kind == MirLocalKind::User;
  for (const auto &block : mir.blocks) {
    sawCleanupBlock = sawCleanupBlock || block.isCleanup;
    for (const auto &statement : block.statements)
      sawAssignment = sawAssignment ||
                      std::holds_alternative<MirAssignStatement>(
                          statement.payload);
    if (const auto *call =
            std::get_if<MirCallTerminator>(&block.terminator.payload)) {
      sawCallDestination = call->destination.has_value();
      sawCleanupEdge = call->cleanup &&
                       call->cleanup->kind == MirEdgeKind::Cleanup &&
                       mir.find(call->cleanup->target)->isCleanup;
    }
  }
  expect(sawCleanupBlock && sawCleanupEdge,
         "call cleanup edge should target a typed cleanup block");
  expect(sawCallDestination,
         "a non-Unit call should retain its MIR destination");
  expect(sawAssignment && sawUserLocal,
         "let/assignment lowering should create and write user storage");

  SemanticIrModule semantic;
  semantic.hir = std::move(module);
  semantic.mir.span = semantic.hir.span;
  semantic.mir.path = semantic.hir.path;
  semantic.mir.functions.push_back(*lowered.function);
  const auto verification = verifySemanticIr(semantic);
  if (!verification.accepted()) {
    std::string message = "lowered module failed semantic IR verification:";
    for (const auto &issue : verification.issues)
      message += "\n- " + issue.message;
    throw TestFailure(message);
  }
}

void testCleanupAndLoopContextInterfaces() {
  MirCleanupContext cleanup;
  expect(!cleanup.currentEdge(), "empty cleanup context has no edge");
  cleanup.push(MirBasicBlockId{7});
  const auto edge = cleanup.currentEdge();
  expect(edge && edge->target == MirBasicBlockId{7} &&
             edge->kind == MirEdgeKind::Cleanup,
         "cleanup context should manufacture typed cleanup edges");
  expect(cleanup.pop() && cleanup.empty(), "cleanup scopes should pop");

  MirLoopContext loops;
  const auto outside = loops.target(MirLoopTransferKind::Break, span());
  expect(!outside.accepted() && outside.diagnostic &&
             outside.diagnostic->code == MirCfgDiagnosticCode::OutsideLoop,
         "break outside a loop should be a structured diagnostic");
  loops.push({MirBasicBlockId{8}, MirBasicBlockId{9}, 2});
  expect(loops.target(MirLoopTransferKind::Break, span()).target ==
                 MirBasicBlockId{8} &&
             loops.target(MirLoopTransferKind::Continue, span()).target ==
                 MirBasicBlockId{9},
         "loop context should expose distinct break/continue targets");
  expect(loops.pop() && loops.empty(), "loop scopes should pop");
}

void testWhileForBreakContinueCfg() {
  auto module = loopFixture();
  const auto lowered = lowerMirCfg(module, HirFunctionId{0});
  if (!lowered.accepted()) {
    std::string message = "loop CFG lowering failed:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  const auto &mir = *lowered.function;
  expect(terminatorCount<MirSwitchIntTerminator>(mir) == 3,
         "two while loops and one for loop should each emit one condition "
         "switch");
  expect(terminatorCount<MirReturnTerminator>(mir) == 1,
         "loop function should retain one ordinary function return");

  std::optional<MirBasicBlockId> continueTarget;
  std::vector<MirBasicBlockId> breakTargets;
  std::vector<MirBasicBlockId> conditionBlocks;
  for (const auto &block : mir.blocks) {
    if (std::holds_alternative<MirSwitchIntTerminator>(
            block.terminator.payload))
      conditionBlocks.push_back(block.id);
    const auto *jump =
        std::get_if<MirGotoTerminator>(&block.terminator.payload);
    if (jump == nullptr)
      continue;
    if (block.terminator.span.begin.offset == 30)
      continueTarget = jump->target.target;
    if (block.terminator.span.begin.offset == 40)
      breakTargets.push_back(jump->target.target);
  }
  expect(continueTarget &&
             std::find(conditionBlocks.begin(), conditionBlocks.end(),
                       *continueTarget) != conditionBlocks.end(),
         "continue should target the active loop condition block");
  expect(breakTargets.size() == 2 && breakTargets[0] != *continueTarget &&
             breakTargets[1] != *continueTarget,
         "nested while and for breaks should target loop exits");

  bool sawIterator = false;
  bool sawItem = false;
  for (const auto &local : mir.locals) {
    sawIterator = sawIterator || local.name == "$iterator";
    sawItem = sawItem || local.name == "item";
  }
  expect(sawIterator && sawItem,
         "for desugaring should materialize iterator and item bindings");

  SemanticIrModule semantic;
  semantic.hir = std::move(module);
  semantic.mir.span = semantic.hir.span;
  semantic.mir.path = semantic.hir.path;
  semantic.mir.functions.push_back(*lowered.function);
  const auto verification = verifySemanticIr(semantic);
  expect(verification.accepted(),
         "loop CFG should satisfy semantic MIR structural verification");
}

void testLoopFailureClosing() {
  auto module = loopFixture();
  module.bodies[0].statements = {
      {span(40, 42), HirExpressionStatement{HirExpressionId{4}}}};
  const auto outsideBreak = lowerMirCfg(module, HirFunctionId{0});
  expect(!outsideBreak.accepted() &&
             hasDiagnostic(outsideBreak, MirCfgDiagnosticCode::OutsideLoop),
         "break outside a loop should fail CFG lowering");

  module = loopFixture();
  auto &forExpression =
      std::get<HirControlExpression>(module.expressions[7].payload);
  auto &forControl = std::get<HirForExpression>(forExpression.control);
  forControl.iterator.hasNext = forControl.iterator.next;
  const auto malformedContract = lowerMirCfg(module, HirFunctionId{0});
  expect(!malformedContract.accepted() &&
             hasDiagnostic(malformedContract,
                           MirCfgDiagnosticCode::InvalidForIteratorContract),
         "malformed for iterator contract should fail closed");

  module = loopFixture();
  module.patterns[1].payload =
      HirTuplePattern{{HirPatternId{2}}, std::nullopt};
  const auto unsupportedItemPattern = lowerMirCfg(module, HirFunctionId{0});
  expect(!unsupportedItemPattern.accepted() &&
             hasDiagnostic(unsupportedItemPattern,
                           MirCfgDiagnosticCode::InvalidForIteratorContract),
         "unsupported for item destructuring should fail closed");
}

void testTryHandledSuccessAndErrorCfg() {
  auto module = tryFixture();
  const auto lowered =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  if (!lowered.accepted()) {
    std::string message = "handled fallible branch CFG lowering failed:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  const auto &mir = *lowered.function;
  expect(terminatorCount<MirSwitchIntTerminator>(mir) == 1,
         "fallible branch should branch once on its Bool success discriminator");
  expect(terminatorCount<MirGotoTerminator>(mir) == 2,
         "handled success and error bodies should both join");
  expect(terminatorCount<MirReturnTerminator>(mir) == 1,
         "handled fallible branch should return through the ordinary function exit");

  bool sawValue = false;
  bool sawError = false;
  for (const auto &local : mir.locals) {
    sawValue = sawValue || local.name == "value";
    sawError = sawError || local.name == "error";
  }
  expect(sawValue && sawError,
         "fallible branch success and error projections should create typed bindings");

  SemanticIrModule semantic;
  semantic.hir = std::move(module);
  semantic.mir.span = semantic.hir.span;
  semantic.mir.path = semantic.hir.path;
  semantic.mir.functions.push_back(mir);
  expect(verifySemanticIr(semantic).accepted(),
         "handled fallible branch CFG should satisfy semantic MIR verification");
}

void testTryPropagationAndCallCleanup() {
  auto module = tryFixture(true);
  module.expressions[0].payload =
      HirCallExpression{HirDirectCallTarget{HirFunctionId{1}}, {}, {}};
  module.functions.push_back(
      {HirFunctionId{1}, span(90, 100), "fallible", {}, {}, HirTypeId{0},
       std::nullopt, HirAbi::C, false, true});

  const auto lowered =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  if (!lowered.accepted()) {
    std::string message = "propagating fallible branch CFG lowering failed:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  const auto &mir = *lowered.function;
  expect(terminatorCount<MirCallTerminator>(mir) == 1,
         "fallible branch source call should remain a real MIR call terminator");
  expect(terminatorCount<MirReturnTerminator>(mir) == 2,
         "success and propagated error should have distinct returns");

  bool sawCallCleanup = false;
  bool sawPropagation = false;
  for (const auto &block : mir.blocks) {
    if (const auto *call =
            std::get_if<MirCallTerminator>(&block.terminator.payload)) {
      sawCallCleanup = call->cleanup &&
                       call->cleanup->kind == MirEdgeKind::Cleanup &&
                       mir.find(call->cleanup->target)->isCleanup;
    }
    if (const auto *go =
            std::get_if<MirGotoTerminator>(&block.terminator.payload)) {
      const auto *target = mir.find(go->target.target);
      sawPropagation = sawPropagation ||
                       (go->target.kind == MirEdgeKind::Normal &&
                        target != nullptr && !target->isCleanup &&
                        std::holds_alternative<MirReturnTerminator>(
                            target->terminator.payload));
    }
  }
  expect(sawCallCleanup,
         "a fallible call inside fallible branch should retain its unwind cleanup edge");
  expect(sawPropagation,
         "error propagation should write the return place then use an "
         "ordinary return block");

  SemanticIrModule semantic;
  semantic.hir = std::move(module);
  semantic.mir.span = semantic.hir.span;
  semantic.mir.path = semantic.hir.path;
  semantic.mir.functions.push_back(mir);
  expect(verifySemanticIr(semantic).accepted(),
         "propagating fallible branch CFG should satisfy semantic MIR verification");
}

void testTryNestedInLoop() {
  auto module = tryFixture();
  const HirTypeId unit{2};
  const HirTypeId never{3};
  module.types.push_back(
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}});
  module.types.push_back(
      {never, span(), HirPrimitiveType{HirPrimitiveKind::Never}});
  module.expressions.push_back(expression(
      HirExpressionId{7}, never,
      HirControlExpression{std::nullopt, HirBreakExpression{}},
      AccessMode::Read, span(70, 71)));
  module.expressions.push_back(expression(
      HirExpressionId{8}, never,
      HirControlExpression{std::nullopt, HirContinueExpression{}},
      AccessMode::Read, span(72, 73)));
  module.expressions.push_back(expression(
      HirExpressionId{9}, unit,
      HirControlExpression{
          std::nullopt,
          HirWhileExpression{HirExpressionId{1}, HirBodyId{3}}},
      AccessMode::Read, span(74, 80)));
  module.bodies[0] =
      {HirBodyId{0}, span(0, 100),
       {{span(74, 81), HirExpressionStatement{HirExpressionId{9}}}},
       std::nullopt};
  module.bodies[1].tail = HirExpressionId{7};
  module.bodies[2].tail = HirExpressionId{8};
  module.bodies.push_back(
      {HirBodyId{3}, span(81, 90),
       {{span(32, 40), HirExpressionStatement{HirExpressionId{6}}}},
       std::nullopt});
  module.functions[0].returnType = unit;

  const auto lowered =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  if (!lowered.accepted()) {
    std::string message = "nested loop/fallible branch CFG lowering failed:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  const auto &mir = *lowered.function;
  expect(terminatorCount<MirSwitchIntTerminator>(mir) == 2,
         "nested while/fallible branch should emit one switch for each construct");

  std::optional<MirBasicBlockId> breakTarget;
  std::optional<MirBasicBlockId> continueTarget;
  std::vector<MirBasicBlockId> switchBlocks;
  for (const auto &block : mir.blocks) {
    if (std::holds_alternative<MirSwitchIntTerminator>(
            block.terminator.payload))
      switchBlocks.push_back(block.id);
    const auto *go =
        std::get_if<MirGotoTerminator>(&block.terminator.payload);
    if (go == nullptr)
      continue;
    if (block.terminator.span.begin.offset == 70)
      breakTarget = go->target.target;
    if (block.terminator.span.begin.offset == 72)
      continueTarget = go->target.target;
  }
  expect(breakTarget && continueTarget && *breakTarget != *continueTarget,
         "fallible branch branches should preserve distinct loop break/continue targets");
  expect(std::find(switchBlocks.begin(), switchBlocks.end(),
                   *continueTarget) != switchBlocks.end(),
         "continue from a fallible branch branch should return to the while condition");
}

void testTryFailureClosingAndOwnershipContract() {
  auto module = tryFixture();
  std::get<HirTryExpression>(
      std::get<HirControlExpression>(module.expressions[6].payload).control)
      .isSuccess = HirExpressionId{0};
  const auto invalidDiscriminator =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  expect(!invalidDiscriminator.accepted() &&
             hasDiagnostic(invalidDiscriminator,
                           MirCfgDiagnosticCode::InvalidTryContract),
         "non-Bool and duplicate fallible branch contract expressions should fail closed");

  module = tryFixture();
  module.patterns[0].type = HirTypeId{1};
  const auto mismatchedPattern =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  expect(!mismatchedPattern.accepted() &&
             hasDiagnostic(mismatchedPattern,
                           MirCfgDiagnosticCode::InvalidTryContract),
         "fallible branch projected value and pattern types must match");

  module = tryFixture();
  module.expressions[0].access = AccessMode::Move;
  module.expressions[2].access = AccessMode::Read;
  module.expressions[3].access = AccessMode::Move;
  const auto copiedOwnedProjection = lowerMirCfg(
      module, HirFunctionId{0}, tryOptions(OwnershipKind::Owned));
  expect(!copiedOwnedProjection.accepted() &&
             hasDiagnostic(copiedOwnedProjection,
                           MirCfgDiagnosticCode::InvalidOwnershipContract),
         "Owned fallible branch projections must move into branch bindings");

  module = tryFixture();
  std::get<HirTryExpression>(
      std::get<HirControlExpression>(module.expressions[6].payload).control)
      .success.body = HirBodyId{99};
  const auto danglingBody =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  expect(!danglingBody.accepted() &&
             hasDiagnostic(danglingBody,
                           MirCfgDiagnosticCode::InvalidTryContract),
         "dangling fallible branch branch bodies should fail closed");

  module = tryFixture(true);
  module.expressions[3].type = HirTypeId{1};
  module.expressions[3].payload =
      HirLiteralExpression{literal(HirTypeId{1}, false)};
  const auto wrongPropagationType =
      lowerMirCfg(module, HirFunctionId{0}, tryOptions());
  expect(!wrongPropagationType.accepted() &&
             hasDiagnostic(wrongPropagationType,
                           MirCfgDiagnosticCode::InvalidTryContract),
         "propagated error type must match the function return type");
}

void testStructuredSchemaAndLoweringDiagnostics() {
  auto module = fixture();
  const auto missingBody = lowerMirCfg(module, HirFunctionId{1});
  expect(!missingBody.accepted() &&
             hasDiagnostic(missingBody, MirCfgDiagnosticCode::MissingBody),
         "extern/bodyless input should fail structurally");
  const auto missingFunction = lowerMirCfg(module, HirFunctionId{99});
  expect(!missingFunction.accepted() &&
             hasDiagnostic(missingFunction,
                           MirCfgDiagnosticCode::MissingFunction),
         "dangling function input should fail structurally");

  module.patterns[2].payload =
      HirTuplePattern{{HirPatternId{3}}, std::nullopt};
  const auto unsupportedPattern = lowerMirCfg(module, HirFunctionId{0});
  expect(!unsupportedPattern.accepted() &&
             hasDiagnostic(unsupportedPattern,
                           MirCfgDiagnosticCode::UnsupportedPattern),
         "structural match patterns without MIR support should diagnose");

  module = fixture();
  std::get<HirMatchExpression>(module.expressions[6].payload).arms.clear();
  const auto emptyMatch = lowerMirCfg(module, HirFunctionId{0});
  expect(!emptyMatch.accepted() &&
             hasDiagnostic(emptyMatch,
                           MirCfgDiagnosticCode::InvalidControlFlow),
         "empty match should fail before malformed CFG is emitted");

  module = fixture();
  module.bodies[0].tail.reset();
  const auto missingTail = lowerMirCfg(module, HirFunctionId{0});
  expect(!missingTail.accepted() &&
             hasDiagnostic(missingTail, MirCfgDiagnosticCode::InvalidValue),
         "non-Unit body without a tail should diagnose");

  module = fixture();
  MirCfgLoweringOptions options;
  options.resolvers.patternLocal =
      [](HirPatternId) -> std::optional<std::uint32_t> { return std::nullopt; };
  const auto unresolvedBinding =
      lowerMirCfg(module, HirFunctionId{0}, options);
  expect(!unresolvedBinding.accepted() &&
             hasDiagnostic(unresolvedBinding,
                           MirCfgDiagnosticCode::ResolverFailure),
         "failed binding resolver should be a structured diagnostic");
}

} // namespace

int main() {
  try {
    testMultiBlockIfMatchCallCleanupAndVerification();
    testCleanupAndLoopContextInterfaces();
    testWhileForBreakContinueCfg();
    testLoopFailureClosing();
    testTryHandledSuccessAndErrorCfg();
    testTryPropagationAndCallCleanup();
    testTryNestedInLoop();
    testTryFailureClosingAndOwnershipContract();
    testStructuredSchemaAndLoweringDiagnostics();
  } catch (const std::exception &error) {
    std::cerr << "mir_cfg_lowering_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "mir_cfg_lowering_test: PASS\n";
  return 0;
}
