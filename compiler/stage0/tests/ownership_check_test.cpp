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
  return {"OwnershipCheckTest.zn", {begin, 1, begin + 1}, {end, 1, end + 1}};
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

MirLocal viewLocal(std::uint32_t id, std::string name, MirLocalKind kind,
                   OwnershipKind ownership, HirViewKind view,
                   bool borrowPosition = false,
                   std::optional<MirDropFlagId> dropFlag = std::nullopt) {
  auto value = local(id, std::move(name), kind, ownership, dropFlag);
  value.viewKind = view;
  value.borrowPosition = borrowPosition;
  return value;
}

void testGuardBarrierAndEscape() {
  const auto guardEscape = function(
      "guard_escape",
      {local(0, "return", MirLocalKind::Return),
       local(1, "mutex", MirLocalKind::Parameter),
       viewLocal(2, "guard", MirLocalKind::User, OwnershipKind::MutableBorrow,
                 HirViewKind::Guard),
       viewLocal(3, "view", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {assign(place(MirLocalId{2}), constant()),
              borrow(MirLocalId{3}, MirLocalId{2}, AccessMode::BorrowShared),
              assign(place(MirLocalId{0}), copy(place(MirLocalId{3})))},
             MirReturnTerminator{})});
  const auto escapeResult = checkMirOwnership(hir(), guardEscape);
  expect(hasDiagnostic(escapeResult, OwnershipDiagnosticCode::GuardViewEscape,
                       MirLocalId{0}),
         "view derived from MutexGuard must not escape through return (E0502)");
  expect(!hasDiagnostic(escapeResult,
                        OwnershipDiagnosticCode::LocalViewEscape),
         "guard escape must not be reported as an ordinary local escape");

  const auto guardLifetime = function(
      "guard_lifetime",
      {local(0, "return", MirLocalKind::Return),
       local(1, "mutex", MirLocalKind::Parameter),
       viewLocal(2, "guard", MirLocalKind::User, OwnershipKind::MutableBorrow,
                 HirViewKind::Guard),
       viewLocal(3, "view", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {assign(place(MirLocalId{2}), constant()),
              borrow(MirLocalId{3}, MirLocalId{2}, AccessMode::BorrowShared),
              {span(), MirStorageDeadStatement{MirLocalId{2}}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  const auto lifetimeResult = checkMirOwnership(hir(), guardLifetime);
  expect(hasDiagnostic(lifetimeResult,
                       OwnershipDiagnosticCode::StorageDeadWhileBorrowed,
                       MirLocalId{2}),
         "guard storage cannot end while a derived view is alive");
}

void testSuspendPointGuardsAndLocalViews() {
  auto holdGuard = function(
      "hold_guard",
      {local(0, "return", MirLocalKind::Return),
       viewLocal(1, "guard", MirLocalKind::User, OwnershipKind::MutableBorrow,
                 HirViewKind::Guard)},
      {},
      {block(0,
             {assign(place(MirLocalId{1}), constant()),
              {span(), MirSuspendStatement{MirSuspendKind::Await}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  holdGuard.isAsync = true;
  const auto holdResult = checkMirOwnership(hir(), holdGuard);
  expect(hasDiagnostic(holdResult, OwnershipDiagnosticCode::GuardAcrossSuspend,
                       MirLocalId{1}),
         "MutexGuard held across await must be rejected (E0507)");

  auto consumedGuard = function(
      "consumed_guard",
      {local(0, "return", MirLocalKind::Return),
       viewLocal(1, "guard", MirLocalKind::User, OwnershipKind::MutableBorrow,
                 HirViewKind::Guard),
       local(2, "consumed", MirLocalKind::Temporary)},
      {},
      {block(0,
             {assign(place(MirLocalId{1}), constant()),
              assign(place(MirLocalId{2}), move(place(MirLocalId{1}))),
              {span(), MirSuspendStatement{MirSuspendKind::Await}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  consumedGuard.isAsync = true;
  expect(checkMirOwnership(hir(), consumedGuard).accepted(),
         "guard moved before await must be accepted");

  auto localBorrow = function(
      "local_borrow",
      {local(0, "return", MirLocalKind::Return),
       local(1, "local", MirLocalKind::User, OwnershipKind::Owned),
       viewLocal(2, "view", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {assign(place(MirLocalId{1}), constant()),
              borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowShared),
              {span(), MirSuspendStatement{MirSuspendKind::Await}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  localBorrow.isAsync = true;
  expect(hasDiagnostic(checkMirOwnership(hir(), localBorrow),
                       OwnershipDiagnosticCode::LocalViewAcrossSuspend,
                       MirLocalId{2}),
         "view of a function-local variable across await is E0507");

  auto paramBorrow = function(
      "param_borrow",
      {local(0, "return", MirLocalKind::Return),
       local(1, "input", MirLocalKind::Parameter),
       viewLocal(2, "view", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowShared),
              {span(), MirSuspendStatement{MirSuspendKind::Await}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  paramBorrow.isAsync = true;
  expect(checkMirOwnership(hir(), paramBorrow).accepted(),
         "borrow of a parameter may cross await");

  const auto syncSuspend = function(
      "sync_suspend",
      {local(0, "return", MirLocalKind::Return)},
      {},
      {block(0,
             {{span(), MirSuspendStatement{MirSuspendKind::Await}},
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  expect(hasDiagnostic(checkMirOwnership(hir(), syncSuspend),
                       OwnershipDiagnosticCode::InvalidSuspendPoint),
         "await in a synchronous MIR function is invalid");
}

void testViewEscapeAndInvalidation() {
  const auto localEscape = function(
      "local_escape",
      {local(0, "return", MirLocalKind::Return),
       local(1, "temporary", MirLocalKind::User, OwnershipKind::Owned),
       viewLocal(2, "view", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {assign(place(MirLocalId{1}), constant()),
              borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowShared),
              assign(place(MirLocalId{0}), copy(place(MirLocalId{2})))},
             MirReturnTerminator{})});
  expect(hasDiagnostic(checkMirOwnership(hir(), localEscape),
                       OwnershipDiagnosticCode::LocalViewEscape,
                       MirLocalId{0}),
         "view of a local temporary cannot escape through return");

  const auto activeView = function(
      "active_view",
      {local(0, "return", MirLocalKind::Return),
       local(1, "data", MirLocalKind::Parameter),
       viewLocal(2, "bytes", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowShared)},
             MirCallTerminator{
                 MirFunctionOperand{HirFunctionId{1}, {}},
                 {MirCopyOperand{place(MirLocalId{1}, AccessMode::ReadWrite)}},
                 std::nullopt, normal(1), std::nullopt}),
       block(1, {assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  const auto invalidation = checkMirOwnership(hir(), activeView);
  expect(hasDiagnostic(invalidation, OwnershipDiagnosticCode::WriteWhileBorrowed,
                       MirLocalId{1}),
         "mutating storage under an active view must be rejected (E0501)");
  expect(ownershipDiagnosticErrorCode(
             OwnershipDiagnosticCode::WriteWhileBorrowed) == "E0501",
         "access conflicts map to E0501");
}

void testViewAliasAndInheritance() {
  const auto exclusiveAlias = function(
      "exclusive_alias",
      {local(0, "return", MirLocalKind::Return),
       viewLocal(1, "slice", MirLocalKind::Parameter,
                 OwnershipKind::MutableBorrow, HirViewKind::Exclusive),
       viewLocal(2, "first", MirLocalKind::User, OwnershipKind::MutableBorrow,
                 HirViewKind::Exclusive),
       viewLocal(3, "second", MirLocalKind::User, OwnershipKind::MutableBorrow,
                 HirViewKind::Exclusive)},
      {},
      {block(0,
             {borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowMutable),
              borrow(MirLocalId{3}, MirLocalId{1}, AccessMode::BorrowMutable),
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  expect(hasDiagnostic(checkMirOwnership(hir(), exclusiveAlias),
                       OwnershipDiagnosticCode::ConflictingBorrow,
                       MirLocalId{1}),
         "two exclusive reborrows of a MutSlice must conflict");

  const auto sharedInherit = function(
      "shared_inherit",
      {local(0, "return", MirLocalKind::Return),
       viewLocal(1, "lexer", MirLocalKind::Parameter,
                 OwnershipKind::SharedBorrow, HirViewKind::Shared),
       viewLocal(2, "token", MirLocalKind::User, OwnershipKind::SharedBorrow,
                 HirViewKind::Shared, true)},
      {},
      {block(0,
             {borrow(MirLocalId{2}, MirLocalId{1}, AccessMode::BorrowShared),
              assign(place(MirLocalId{1}, AccessMode::Write), constant()),
              assign(place(MirLocalId{0}), constant())},
             MirReturnTerminator{})});
  expect(checkMirOwnership(hir(), sharedInherit).accepted(),
         "shared view source inheritance must not lock the receiver");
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
    testGuardBarrierAndEscape();
    testSuspendPointGuardsAndLocalViews();
    testViewEscapeAndInvalidation();
    testViewAliasAndInheritance();
    testDropFlagsAndCleanupEdges();
    testModuleEntryPoint();
  } catch (const std::exception &error) {
    std::cerr << "ownership_check_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "ownership_check_test: PASS\n";
  return 0;
}
