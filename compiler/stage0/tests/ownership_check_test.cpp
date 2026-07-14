#include "../src/ownership_check.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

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

SourceSpan span(std::uint32_t begin = 0, std::uint32_t end = 1) {
  return {"ownership_check_test.zn", {begin, 1, begin + 1}, {end, 1, end + 1}};
}

MirPlace place(MirLocalId local, AccessMode access = AccessMode::Read) {
  return {span(), local, {}, access};
}

MirPlace field(MirLocalId local, std::uint32_t index,
               AccessMode access = AccessMode::Read) {
  return {span(), local, {MirFieldProjection{index, HirTypeId{0}}}, access};
}

MirOperand copy(MirPlace value) { return MirCopyOperand{std::move(value)}; }

MirOperand move(MirPlace value) { return MirMoveOperand{std::move(value)}; }

MirOperand constant(std::int64_t value = 1) {
  return MirConstantOperand{
      HirLiteral{span(), HirTypeId{0}, HirConstValue{value}}};
}

MirStatement assign(MirPlace destination, MirOperand operand) {
  destination.access = AccessMode::Write;
  return {span(), MirAssignStatement{std::move(destination),
                                     MirUseRvalue{std::move(operand)}}};
}

MirStatement borrow(MirLocalId destination, MirLocalId borrowed,
                    AccessMode access) {
  return {span(),
          MirAssignStatement{place(destination, AccessMode::Write),
                             MirBorrowRvalue{access, place(borrowed, access)}}};
}

MirTerminator terminator(MirTerminatorPayload payload) {
  return {span(), std::move(payload)};
}

MirEdge normal(std::uint32_t target) {
  return {MirBasicBlockId{target}, MirEdgeKind::Normal};
}

MirEdge cleanup(std::uint32_t target) {
  return {MirBasicBlockId{target}, MirEdgeKind::Cleanup};
}

MirLocal local(std::uint32_t id, std::string name, MirLocalKind kind,
               OwnershipKind ownership = OwnershipKind::Copy,
               std::optional<MirDropFlagId> dropFlag = std::nullopt) {
  return {MirLocalId{id}, span(), std::move(name), HirTypeId{0}, kind,
          ownership,      true,   dropFlag};
}

MirBasicBlock block(std::uint32_t id, std::vector<MirStatement> statements,
                    MirTerminatorPayload payload, bool isCleanup = false) {
  return {MirBasicBlockId{id}, span(), isCleanup, std::move(statements),
          terminator(std::move(payload))};
}

MirFunction function(std::string name, std::vector<MirLocal> locals,
                     std::vector<MirDropFlag> flags,
                     std::vector<MirBasicBlock> blocks) {
  MirFunction result;
  result.hirFunction = HirFunctionId{0};
  result.span = span(0, 20);
  result.name = std::move(name);
  result.locals = std::move(locals);
  result.dropFlags = std::move(flags);
  result.blocks = std::move(blocks);
  result.entry = MirBasicBlockId{0};
  return result;
}

bool hasDiagnostic(const OwnershipCheckResult &result,
                   OwnershipDiagnosticCode code,
                   std::optional<MirLocalId> localId = std::nullopt) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [&](const auto &diagnostic) {
                       return diagnostic.code == code &&
                              (!localId || diagnostic.local == localId);
                     });
}

const OwnershipBlockState &blockState(const OwnershipCheckResult &result,
                                      MirBasicBlockId id) {
  const auto found =
      std::find_if(result.blocks.begin(), result.blocks.end(),
                   [&](const auto &state) { return state.block == id; });
  if (found == result.blocks.end())
    throw TestFailure("missing ownership block state");
  return *found;
}

OwnershipValueState
placeState(const std::vector<OwnershipPlaceState> &states, MirLocalId localId,
           std::optional<std::uint32_t> fieldIndex = std::nullopt) {
  const auto found =
      std::find_if(states.begin(), states.end(), [&](const auto &state) {
        if (state.place.local != localId)
          return false;
        if (!fieldIndex)
          return state.place.projections.empty();
        if (state.place.projections.size() != 1)
          return false;
        const auto *projection =
            std::get_if<MirFieldProjection>(&state.place.projections.front());
        return projection && projection->index == *fieldIndex;
      });
  if (found == states.end())
    throw TestFailure("missing ownership place state");
  return found->state;
}

HirModule hir() {
  HirModule module;
  module.span = span(0, 20);
  module.types.push_back(
      {HirTypeId{0}, span(), HirPrimitiveType{HirPrimitiveKind::I32}});
  return module;
}

void testBranchJoinInitialization() {
  auto mir = function(
      "branch_join",
      {local(0, "return", MirLocalKind::Return),
       local(1, "condition", MirLocalKind::Parameter),
       local(2, "value", MirLocalKind::User)},
      {},
      {block(0, {},
             MirSwitchIntTerminator{copy(place(MirLocalId{1})),
                                    {{HirConstValue{true}, normal(1)}},
                                    normal(2)}),
       block(1, {assign(place(MirLocalId{2}), constant())},
             MirGotoTerminator{normal(3)}),
       block(2, {}, MirGotoTerminator{normal(3)}),
       block(3, {assign(place(MirLocalId{0}), copy(place(MirLocalId{2})))},
             MirReturnTerminator{})});

  const auto rejected = checkMirOwnership(hir(), mir);
  expect(hasDiagnostic(rejected,
                       OwnershipDiagnosticCode::UseOfPossiblyUninitialized,
                       MirLocalId{2}),
         "branch join must reject a value initialized on only one path");
  const auto diagnostic = std::find_if(
      rejected.diagnostics.begin(), rejected.diagnostics.end(),
      [](const auto &item) {
        return item.code == OwnershipDiagnosticCode::UseOfPossiblyUninitialized;
      });
  expect(diagnostic != rejected.diagnostics.end() &&
             diagnostic->function == HirFunctionId{0} &&
             diagnostic->block == MirBasicBlockId{3} &&
             diagnostic->statementIndex == 0 && diagnostic->place,
         "ownership failures must retain typed diagnostic coordinates");

  mir.blocks[2].statements.push_back(assign(place(MirLocalId{2}), constant(2)));
  const auto accepted = checkMirOwnership(hir(), mir);
  expect(accepted.accepted(),
         "branch join must accept a value initialized on every path");
}

void testPartialInitializationAndMovePaths() {
  const auto partial = function(
      "partial_init",
      {local(0, "return", MirLocalKind::Return),
       local(1, "pair", MirLocalKind::User),
       local(2, "whole", MirLocalKind::Temporary)},
      {},
      {block(0,
             {assign(field(MirLocalId{1}, 0), constant()),
              assign(place(MirLocalId{0}), copy(field(MirLocalId{1}, 0))),
              assign(place(MirLocalId{2}), copy(place(MirLocalId{1})))},
             MirReturnTerminator{})});
  const auto partialResult = checkMirOwnership(hir(), partial);
  expect(hasDiagnostic(partialResult,
                       OwnershipDiagnosticCode::UseOfPossiblyUninitialized,
                       MirLocalId{1}),
         "whole-place read must reject a partially initialized aggregate");
  expect(
      placeState(blockState(partialResult, MirBasicBlockId{0}).exitPlaces,
                 MirLocalId{1}) == OwnershipValueState::Partial &&
          placeState(blockState(partialResult, MirBasicBlockId{0}).exitPlaces,
                     MirLocalId{1}, 0) == OwnershipValueState::Initialized,
      "partial initialization must preserve the initialized field state");

  const auto moved = function(
      "partial_move",
      {local(0, "return", MirLocalKind::Return),
       local(1, "pair", MirLocalKind::Parameter),
       local(2, "field", MirLocalKind::Temporary),
       local(3, "whole", MirLocalKind::Temporary)},
      {},
      {block(0,
             {assign(place(MirLocalId{2}), move(field(MirLocalId{1}, 0))),
              assign(place(MirLocalId{0}), copy(field(MirLocalId{1}, 1))),
              assign(place(MirLocalId{3}), copy(place(MirLocalId{1})))},
             MirReturnTerminator{})});
  const auto movedResult = checkMirOwnership(hir(), moved);
  expect(hasDiagnostic(movedResult, OwnershipDiagnosticCode::UseAfterMove,
                       MirLocalId{1}),
         "whole-place read must observe a moved field");
  const auto &movedExit =
      blockState(movedResult, MirBasicBlockId{0}).exitPlaces;
  expect(placeState(movedExit, MirLocalId{1}) == OwnershipValueState::Partial &&
             placeState(movedExit, MirLocalId{1}, 0) ==
                 OwnershipValueState::Moved &&
             placeState(movedExit, MirLocalId{1}, 1) ==
                 OwnershipValueState::Initialized,
         "partial move must not poison disjoint initialized fields");
}

void testLoansAndBorrowConflicts() {
  const auto conflict = function(
      "loan_conflict",
      {local(0, "return", MirLocalKind::Return),
       local(1, "value", MirLocalKind::Parameter),
       local(2, "shared", MirLocalKind::Temporary, OwnershipKind::SharedBorrow),
       local(3, "mutable", MirLocalKind::Temporary,
             OwnershipKind::MutableBorrow)},
      {},
      {block(0,
             {borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowShared),
              borrow(MirLocalId{3}, MirLocalId{1}, AccessMode::BorrowMutable),
              {span(), MirStorageDeadStatement{MirLocalId{2}}},
              {span(), MirStorageDeadStatement{MirLocalId{3}}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  const auto conflictResult = checkMirOwnership(hir(), conflict);
  expect(hasDiagnostic(conflictResult,
                       OwnershipDiagnosticCode::ConflictingBorrow,
                       MirLocalId{1}),
         "mutable borrow must conflict with an active shared loan");

  const auto mutableRead = function(
      "mutable_loan",
      {local(0, "return", MirLocalKind::Return),
       local(1, "value", MirLocalKind::Parameter),
       local(2, "mutable", MirLocalKind::Temporary,
             OwnershipKind::MutableBorrow)},
      {},
      {block(0,
             {borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowMutable),
              assign(place(MirLocalId{0}), copy(place(MirLocalId{1}))),
              {span(), MirStorageDeadStatement{MirLocalId{2}}}},
             MirReturnTerminator{})});
  const auto mutableReadResult = checkMirOwnership(hir(), mutableRead);
  expect(hasDiagnostic(mutableReadResult,
                       OwnershipDiagnosticCode::ReadWhileMutablyBorrowed,
                       MirLocalId{1}),
         "direct read must conflict with an active mutable loan");
  expect(blockState(mutableReadResult, MirBasicBlockId{0}).exitLoans.empty(),
         "StorageDead of the borrower must expire its inferred loan");
}

MirFunction cleanupFunction() {
  auto result = function(
      "cleanup",
      {local(0, "return", MirLocalKind::Return),
       local(1, "owned", MirLocalKind::User, OwnershipKind::Owned,
             MirDropFlagId{0})},
      {{MirDropFlagId{0}, span(), MirLocalId{1}, false}},
      {block(0,
             {assign(place(MirLocalId{1}), constant()),
              {span(), MirSetDropFlagStatement{MirDropFlagId{0}, true}}},
             MirCallTerminator{MirFunctionOperand{HirFunctionId{1}, {}},
                               {},
                               place(MirLocalId{0}, AccessMode::Write),
                               normal(1),
                               cleanup(2)}),
       block(1, {},
             MirDropTerminator{place(MirLocalId{1}, AccessMode::Move),
                               MirDropFlagId{0}, normal(3), std::nullopt}),
       block(2, {},
             MirDropTerminator{place(MirLocalId{1}, AccessMode::Move),
                               MirDropFlagId{0}, cleanup(4), std::nullopt},
             true),
       block(3, {}, MirReturnTerminator{}),
       block(4, {}, MirUnreachableTerminator{}, true)});
  return result;
}

void testDropFlagsAndCleanupEdges() {
  const auto valid = checkMirOwnership(hir(), cleanupFunction());
  if (!valid.accepted()) {
    std::string message = "valid cleanup MIR was rejected";
    for (const auto &diagnostic : valid.diagnostics)
      message += " code=" + std::to_string(static_cast<int>(diagnostic.code));
    throw TestFailure(message);
  }
  expect(blockState(valid, MirBasicBlockId{2}).reachable &&
             placeState(blockState(valid, MirBasicBlockId{2}).entryPlaces,
                        MirLocalId{0}) == OwnershipValueState::Uninitialized,
         "call cleanup edge must not initialize the normal destination");

  auto missingCleanup = cleanupFunction();
  auto &call =
      std::get<MirCallTerminator>(missingCleanup.blocks[0].terminator.payload);
  call.cleanup.reset();
  const auto missingResult = checkMirOwnership(hir(), missingCleanup);
  expect(
      hasDiagnostic(missingResult, OwnershipDiagnosticCode::MissingCleanupEdge),
      "unwinding call with a live owned value must have cleanup");

  auto invalidCleanup = cleanupFunction();
  std::get<MirCallTerminator>(invalidCleanup.blocks[0].terminator.payload)
      .cleanup->kind = MirEdgeKind::Normal;
  const auto invalidResult = checkMirOwnership(hir(), invalidCleanup);
  expect(
      hasDiagnostic(invalidResult, OwnershipDiagnosticCode::InvalidCleanupEdge),
      "cleanup target must be reached by a typed cleanup edge");

  auto mismatchedFlag = cleanupFunction();
  mismatchedFlag.blocks[1].statements.push_back(
      {span(), MirSetDropFlagStatement{MirDropFlagId{0}, false}});
  const auto mismatchResult = checkMirOwnership(hir(), mismatchedFlag);
  expect(hasDiagnostic(mismatchResult,
                       OwnershipDiagnosticCode::DropFlagMismatch,
                       MirLocalId{1}),
         "clear drop flag must not silently skip an initialized owned value");

  const auto joinedFlag = function(
      "joined_drop_flag",
      {local(0, "return", MirLocalKind::Return),
       local(1, "condition", MirLocalKind::Parameter),
       local(2, "owned", MirLocalKind::Parameter, OwnershipKind::Owned,
             MirDropFlagId{0})},
      {{MirDropFlagId{0}, span(), MirLocalId{2}, true}},
      {block(0, {},
             MirSwitchIntTerminator{copy(place(MirLocalId{1})),
                                    {{HirConstValue{true}, normal(1)}},
                                    normal(2)}),
       block(1,
             {assign(place(MirLocalId{0}), move(place(MirLocalId{2}))),
              {span(), MirSetDropFlagStatement{MirDropFlagId{0}, false}}},
             MirGotoTerminator{normal(3)}),
       block(2, {assign(place(MirLocalId{0}), constant())},
             MirGotoTerminator{normal(3)}),
       block(3, {},
             MirDropTerminator{place(MirLocalId{2}, AccessMode::Move),
                               MirDropFlagId{0}, normal(4), std::nullopt}),
       block(4, {}, MirReturnTerminator{})});
  const auto joinedFlagResult = checkMirOwnership(hir(), joinedFlag);
  expect(joinedFlagResult.accepted(),
         "drop flag join must correlate moved/clear and initialized/set paths");
}

void testModuleEntryPoint() {
  SemanticIrModule module;
  module.hir = hir();
  module.mir.functions.push_back(cleanupFunction());
  const auto result = checkMirOwnership(module);
  expect(result.accepted() && result.functions.size() == 1,
         "module entry point must check every semantic MIR function");
}

} // namespace

int main() {
  try {
    testBranchJoinInitialization();
    testPartialInitializationAndMovePaths();
    testLoansAndBorrowConflicts();
    testDropFlagsAndCleanupEdges();
    testModuleEntryPoint();
  } catch (const std::exception &error) {
    std::cerr << "ownership_check_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "ownership_check_test: PASS\n";
  return 0;
}
