#include "../src/lowering_context.h"
#include "../src/mir.h"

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

SourceSpan span(std::uint32_t begin = 0, std::uint32_t end = 8) {
  return {"SemanticIrTest.zn", {begin, 1, begin + 1},
          {end, 1, end + 1}};
}

HirLiteral i32Literal(std::int64_t value) {
  return {span(), HirTypeId{0}, HirConstValue{value}};
}

MirPlace place(MirLocalId local, AccessMode access = AccessMode::Read) {
  return {span(), local, {}, access};
}

MirOperand copy(MirLocalId local) {
  return MirCopyOperand{place(local)};
}

MirTerminator terminator(MirTerminatorPayload payload) {
  return {span(), std::move(payload)};
}

SemanticIrModule makeModule() {
  SemanticIrModule module;
  module.hir.span = span(0, 40);
  module.hir.path = SymbolPath{{"tests", "semantic_ir"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;

  module.hir.types = {
      {HirTypeId{0}, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {HirTypeId{1}, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {HirTypeId{2}, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {HirTypeId{3}, span(),
       HirNamedType{HirDeclarationId{1},
                    {HirTypeGenericArgument{HirTypeId{0}}}}},
  };

  module.hir.patterns = {
      {HirPatternId{0}, span(), HirTypeId{0},
       HirBindingPattern{"value", HirBindingMode::Value, std::nullopt}},
      {HirPatternId{1}, span(), HirTypeId{0},
       HirBindingPattern{"field", HirBindingMode::Ref, std::nullopt}},
      {HirPatternId{2}, span(), HirTypeId{3},
       HirStructPattern{HirDeclarationId{1},
                        {HirTypeGenericArgument{HirTypeId{0}}},
                        {{span(), "field", 0, HirPatternId{1}, true}}, false}},
  };

  module.hir.expressions = {
      {HirExpressionId{0}, span(), HirTypeId{0}, AccessMode::Read,
       HirLiteralExpression{i32Literal(7)}},
      {HirExpressionId{1}, span(), HirTypeId{0}, AccessMode::Read,
       HirLocalExpression{0}},
      {HirExpressionId{2}, span(), HirTypeId{0}, AccessMode::Read,
       HirBinaryExpression{HirBinaryOperator::Add, HirExpressionId{1},
                           HirExpressionId{0}}},
      {HirExpressionId{3}, span(), HirTypeId{0}, AccessMode::Read,
       HirCallExpression{HirDirectCallTarget{HirFunctionId{0}},
                         {HirTypeGenericArgument{HirTypeId{0}}},
                         {HirExpressionId{2}}}},
  };

  module.hir.bodies = {
      {HirBodyId{0}, span(),
       {{span(), HirExpressionStatement{HirExpressionId{2}}}},
       HirExpressionId{3}},
  };

  module.hir.functions = {
      {HirFunctionId{0}, span(), "compute",
       {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
       {{span(), 0, HirPatternId{0}, HirTypeId{0}, AccessMode::Read}},
       HirTypeId{0}, HirBodyId{0}, HirAbi::Zeno, false, false},
  };

  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "compute",
       HirFunctionDeclaration{HirFunctionId{0}}},
      {HirDeclarationId{1}, span(), "Box",
       HirStructDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {{span(), "field", HirTypeId{0}, 0}}}},
  };

  MirFunction mir;
  mir.hirFunction = HirFunctionId{0};
  mir.span = span();
  mir.name = "compute";
  mir.locals = {
      {MirLocalId{0}, span(), "return", HirTypeId{0}, MirLocalKind::Return,
       OwnershipKind::Copy, true, std::nullopt},
      {MirLocalId{1}, span(), "owned", HirTypeId{3}, MirLocalKind::User,
       OwnershipKind::Owned, true, MirDropFlagId{0}},
      {MirLocalId{2}, span(), "condition", HirTypeId{1},
       MirLocalKind::Temporary, OwnershipKind::Copy, false, std::nullopt},
  };
  mir.dropFlags = {{MirDropFlagId{0}, span(), MirLocalId{1}, true}};
  mir.entry = MirBasicBlockId{0};
  mir.facts.effects.add(Effect::ReadsMemory);
  mir.facts.effects.add(Effect::WritesMemory);
  mir.facts.effects.add(Effect::MayPanic);
  mir.facts.trust = TrustLevel::Trusted;
  mir.facts.ownership = {
      {span(), MirLocalId{1}, MirBasicBlockId{0}, 1,
       MirOwnershipState::Initialized},
      {span(), MirLocalId{0}, MirBasicBlockId{5}, 0,
       MirOwnershipState::Initialized},
  };
  mir.facts.movePaths = {
      {MirMovePathId{0}, place(MirLocalId{1}), std::nullopt},
  };
  mir.facts.loans = {
      {span(), MirLocalId{2}, place(MirLocalId{1}),
       AccessMode::BorrowShared, MirBasicBlockId{0}, MirBasicBlockId{3}},
      {span(), MirLocalId{2}, place(MirLocalId{0}),
       AccessMode::BorrowShared, MirBasicBlockId{2}, MirBasicBlockId{5}},
  };

  MirBasicBlock block0{MirBasicBlockId{0}, span(), false, {},
                       terminator(MirUnreachableTerminator{})};
  block0.statements = {
      {span(), MirStorageLiveStatement{MirLocalId{1}}},
      {span(), MirSetDropFlagStatement{MirDropFlagId{0}, true}},
      {span(), MirAssignStatement{
                   place(MirLocalId{0}, AccessMode::Write),
                   MirBinaryRvalue{HirBinaryOperator::Add, copy(MirLocalId{0}),
                                   MirConstantOperand{i32Literal(1)}}}},
  };
  block0.terminator = terminator(MirSwitchIntTerminator{
      copy(MirLocalId{2}),
      {{HirConstValue{true},
        MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}},
       {HirConstValue{false},
        MirEdge{MirBasicBlockId{4}, MirEdgeKind::Normal}}},
      MirEdge{MirBasicBlockId{2}, MirEdgeKind::Normal}});

  MirBasicBlock block1{
      MirBasicBlockId{1}, span(), false, {},
      terminator(MirCallTerminator{
          MirFunctionOperand{HirFunctionId{0},
                             {HirTypeGenericArgument{HirTypeId{0}}}},
          {copy(MirLocalId{0})}, place(MirLocalId{0}, AccessMode::Write),
          MirEdge{MirBasicBlockId{3}, MirEdgeKind::Normal},
          MirEdge{MirBasicBlockId{6}, MirEdgeKind::Cleanup}})};

  MirBasicBlock block2{
      MirBasicBlockId{2}, span(), false,
      {{span(), MirDeinitStatement{place(MirLocalId{1}, AccessMode::Write)}}},
      terminator(MirGotoTerminator{
          MirEdge{MirBasicBlockId{3}, MirEdgeKind::Normal}})};

  MirBasicBlock block3{
      MirBasicBlockId{3}, span(), false,
      {{span(), MirStorageDeadStatement{MirLocalId{2}}}},
      terminator(MirDropTerminator{
          place(MirLocalId{1}, AccessMode::Move), MirDropFlagId{0},
          MirEdge{MirBasicBlockId{5}, MirEdgeKind::Normal},
          MirEdge{MirBasicBlockId{6}, MirEdgeKind::Cleanup}})};

  MirBasicBlock block4{
      MirBasicBlockId{4}, span(), false, {},
      terminator(MirPanicTerminator{
          "checked arithmetic failed",
          MirEdge{MirBasicBlockId{6}, MirEdgeKind::Cleanup}})};
  MirBasicBlock block5{MirBasicBlockId{5}, span(), false, {},
                       terminator(MirReturnTerminator{})};
  MirBasicBlock block6{
      MirBasicBlockId{6}, span(), true, {},
      terminator(MirGotoTerminator{
          MirEdge{MirBasicBlockId{7}, MirEdgeKind::Cleanup}})};
  MirBasicBlock block7{MirBasicBlockId{7}, span(), true, {},
                       terminator(MirUnreachableTerminator{})};
  mir.blocks = {block0, block1, block2, block3,
                block4, block5, block6, block7};
  module.mir.functions.push_back(std::move(mir));
  return module;
}

void testContractShapeAndValidModule() {
  static_assert(std::variant_size_v<HirExpressionPayload> == 17);
  static_assert(std::variant_size_v<HirPatternPayload> == 8);
  static_assert(std::variant_size_v<MirProjection> == 5);
  static_assert(std::variant_size_v<MirOperand> == 4);
  static_assert(std::variant_size_v<MirRvalue> == 8);
  static_assert(std::variant_size_v<MirTerminatorPayload> == 7);

  const auto module = makeModule();
  const auto verification = verifySemanticIr(module);
  if (!verification.accepted()) {
    std::string message = "valid semantic IR was rejected:";
    for (const auto &issue : verification.issues)
      message += "\n- " + issue.message;
    throw TestFailure(message);
  }

  expect(module.hir.find(HirTypeId{3}) != nullptr,
         "HIR typed arena lookup should work");
  expect(module.mir.functions.front().find(MirBasicBlockId{6})->isCleanup,
         "MIR cleanup block lookup should work");
  expect(module.mir.functions.front().facts.effects.contains(Effect::MayPanic),
         "typed effect set should retain MayPanic");
}

void testDeterministicSerialization() {
  auto ordered = makeModule();
  auto shuffled = ordered;
  std::reverse(shuffled.hir.declarations.begin(),
               shuffled.hir.declarations.end());
  std::reverse(shuffled.hir.types.begin(), shuffled.hir.types.end());
  std::reverse(shuffled.hir.patterns.begin(), shuffled.hir.patterns.end());
  std::reverse(shuffled.hir.expressions.begin(),
               shuffled.hir.expressions.end());
  std::reverse(shuffled.hir.bodies.begin(), shuffled.hir.bodies.end());
  std::reverse(shuffled.hir.functions.begin(), shuffled.hir.functions.end());
  auto &mir = shuffled.mir.functions.front();
  std::reverse(mir.locals.begin(), mir.locals.end());
  std::reverse(mir.dropFlags.begin(), mir.dropFlags.end());
  std::reverse(mir.blocks.begin(), mir.blocks.end());
  std::reverse(mir.facts.ownership.begin(), mir.facts.ownership.end());
  std::reverse(mir.facts.loans.begin(), mir.facts.loans.end());
  const auto entry = std::find_if(mir.blocks.begin(), mir.blocks.end(),
                                  [](const auto &block) {
                                    return block.id == MirBasicBlockId{0};
                                  });
  auto &switchInt =
      std::get<MirSwitchIntTerminator>(entry->terminator.payload);
  std::reverse(switchInt.targets.begin(), switchInt.targets.end());

  const std::string first = serializeSemanticIr(ordered);
  const std::string second = serializeSemanticIr(shuffled);
  auto annotated = ordered;
  annotated.hir.functions.front().isConst = true;
  expect(serializeSemanticIr(annotated) != first,
         "the @Const contract must participate in serialized function identity");
  expect(first == second,
         "serializer must ignore physical ordering of ID-addressed arenas");
  expect(first.find("(switch-int") != std::string::npos,
         "serializer should include switch terminator payload");
  expect(first.find("cleanup=(edge 1 6)") != std::string::npos,
         "serializer should include typed cleanup edges");
  expect(first.find("(move-path id=0") != std::string::npos,
         "serializer should include ownership facts");
}

void testVerifierRejectsBrokenContracts() {
  auto badCleanup = makeModule();
  auto &call = std::get<MirCallTerminator>(
      badCleanup.mir.functions.front().blocks[1].terminator.payload);
  call.cleanup->kind = MirEdgeKind::Normal;
  expect(!verifySemanticIr(badCleanup).accepted(),
         "verifier should reject an untyped cleanup edge");

  auto dangling = makeModule();
  dangling.mir.functions.front().locals[1].type = HirTypeId{99};
  expect(!verifySemanticIr(dangling).accepted(),
         "verifier should reject dangling semantic references");

  auto incompleteSpan = makeModule();
  incompleteSpan.hir.expressions[0].span.end.line = 0;
  expect(!verifySemanticIr(incompleteSpan).accepted(),
         "verifier should reject incomplete source spans");

  auto brokenDropFlag = makeModule();
  brokenDropFlag.mir.functions.front().dropFlags[0].local = MirLocalId{0};
  expect(!verifySemanticIr(brokenDropFlag).accepted(),
         "verifier should reject inconsistent drop flag ownership");

  auto duplicateSwitch = makeModule();
  auto &switchInt = std::get<MirSwitchIntTerminator>(
      duplicateSwitch.mir.functions.front().blocks[0].terminator.payload);
  switchInt.targets[1].value = switchInt.targets[0].value;
  expect(!verifySemanticIr(duplicateSwitch).accepted(),
         "verifier should reject duplicate switch values");
}

void testTypedAstLoweringContext() {
  HirModule module;
  LoweringContext context(module);
  context.registerSource("Input.zn", "fun main() {\n  42\n}\n");
  const AstOrigin origin{"Input.zn", "input", "main", 2, 3};
  const SourceSpan literalSpan = context.spanFor(origin, 2);
  expect(literalSpan.begin.offset == 15 && literalSpan.end.offset == 17,
         "lowering context should derive complete byte offsets");
  expect(literalSpan.begin.line == 2 && literalSpan.end.column == 5,
         "lowering context should preserve complete line/column endpoints");

  const auto type = context.addType(
      {HirTypeId{}, literalSpan, HirPrimitiveType{HirPrimitiveKind::I32}});
  const auto expression = context.addExpression(
      {HirExpressionId{}, literalSpan, type, AccessMode::Read,
       HirLiteralExpression{{literalSpan, type, HirConstValue{std::int64_t{42}}}}});
  context.bind(TypeId{"typed.type.0"}, type);
  context.bind(ExpressionId{"typed.expr.0"}, expression);
  expect(context.lookup(TypeId{"typed.type.0"}) == type,
         "typed AST type id should map to HIR type id");
  expect(context.lookup(ExpressionId{"typed.expr.0"}) == expression,
         "typed AST expression id should map to HIR expression id");

  bool rejectedOpaqueSource = false;
  try {
    (void)context.spanFor(
        AstOrigin{"Unregistered.zn", "input", "main", 1, 1}, 1);
  } catch (const std::invalid_argument &) {
    rejectedOpaqueSource = true;
  }
  expect(rejectedOpaqueSource,
         "lowering context must require source text for complete spans");
}

} // namespace

int main() {
  try {
    testContractShapeAndValidModule();
    testDeterministicSerialization();
    testVerifierRejectsBrokenContracts();
    testTypedAstLoweringContext();
  } catch (const std::exception &error) {
    std::cerr << "semantic_ir_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "semantic_ir_test: PASS\n";
  return 0;
}
