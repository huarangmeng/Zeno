#include "ownership_check.h"

#include "hir_semantics.h"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <variant>

namespace zeno::stage0::semantic {

std::string_view ownershipDiagnosticErrorCode(OwnershipDiagnosticCode code) {
  switch (code) {
  case OwnershipDiagnosticCode::UseAfterMove:
    return "E0401";
  case OwnershipDiagnosticCode::UseOfUninitialized:
  case OwnershipDiagnosticCode::UseOfPossiblyUninitialized:
  case OwnershipDiagnosticCode::BorrowOfUninitialized:
  case OwnershipDiagnosticCode::DropOfUninitialized:
    return "E0404";
  case OwnershipDiagnosticCode::OwnedValueNotDropped:
  case OwnershipDiagnosticCode::ReturnValueNotInitialized:
    return "E0405";
  case OwnershipDiagnosticCode::GuardAcrossSuspend:
  case OwnershipDiagnosticCode::LocalViewAcrossSuspend:
  case OwnershipDiagnosticCode::InvalidSuspendPoint:
    return "E0507";
  case OwnershipDiagnosticCode::GuardViewEscape:
  case OwnershipDiagnosticCode::LocalViewEscape:
    return "E0502";
  case OwnershipDiagnosticCode::ReadWhileMutablyBorrowed:
  case OwnershipDiagnosticCode::WriteWhileBorrowed:
  case OwnershipDiagnosticCode::MoveWhileBorrowed:
  case OwnershipDiagnosticCode::ConflictingBorrow:
  case OwnershipDiagnosticCode::StorageDeadWhileBorrowed:
  case OwnershipDiagnosticCode::DropWhileBorrowed:
    return "E0501";
  default:
    return "E0406";
  }
}

namespace {

template <class... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <class... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

struct PlaceKey {
  MirLocalId local;
  std::vector<MirProjection> projections;

  auto operator<=>(const PlaceKey &) const = default;
};

struct LoanKey {
  MirLocalId borrower;
  PlaceKey borrowed;
  AccessMode access = AccessMode::BorrowShared;
  MirBasicBlockId issuedAt;
  std::uint32_t statementIndex = 0;
  bool guardBarrier = false;

  auto operator<=>(const LoanKey &) const = default;
};

constexpr std::uint8_t kUninitialized = 1U << 0U;
constexpr std::uint8_t kInitialized = 1U << 1U;
constexpr std::uint8_t kMoved = 1U << 2U;
constexpr std::uint8_t kDropped = 1U << 3U;
constexpr std::uint8_t kPartial = 1U << 4U;
constexpr std::uint8_t kFlagClear = 1U << 0U;
constexpr std::uint8_t kFlagSet = 1U << 1U;

struct State {
  std::vector<std::uint8_t> places;
  std::vector<std::uint8_t> dropFlags;
  std::set<LoanKey> loans;
  // Flow-sensitive provenance of view/borrow values held in locals.
  std::map<MirLocalId, std::set<MirSourcePlace>> viewTaints;

  auto operator<=>(const State &) const = default;
};

struct Location {
  MirBasicBlockId block;
  std::optional<std::uint32_t> statementIndex;
  bool atTerminator = false;
  SourceSpan span;
};

PlaceKey keyFor(const MirPlace &place) {
  return {place.local, place.projections};
}

bool isPrefix(const PlaceKey &prefix, const PlaceKey &place) {
  return prefix.local == place.local &&
         prefix.projections.size() <= place.projections.size() &&
         std::equal(prefix.projections.begin(), prefix.projections.end(),
                    place.projections.begin());
}

bool projectionsMayAlias(const MirProjection &left,
                         const MirProjection &right) {
  if (left == right)
    return true;
  if (const auto *leftField = std::get_if<MirFieldProjection>(&left)) {
    if (const auto *rightField = std::get_if<MirFieldProjection>(&right))
      return leftField->index == rightField->index;
  }
  if (const auto *leftVariant = std::get_if<MirDowncastProjection>(&left)) {
    if (const auto *rightVariant = std::get_if<MirDowncastProjection>(&right))
      return leftVariant->variantIndex == rightVariant->variantIndex;
  }
  if (const auto *leftIndex = std::get_if<MirConstantIndexProjection>(&left)) {
    if (const auto *rightIndex =
            std::get_if<MirConstantIndexProjection>(&right)) {
      return leftIndex->fromEnd != rightIndex->fromEnd ||
             leftIndex->offset == rightIndex->offset;
    }
  }
  return true;
}

bool placesMayAlias(const PlaceKey &left, const PlaceKey &right) {
  if (left.local != right.local)
    return false;
  const auto common =
      std::min(left.projections.size(), right.projections.size());
  for (std::size_t index = 0; index < common; ++index) {
    if (!projectionsMayAlias(left.projections[index], right.projections[index]))
      return false;
  }
  return true;
}

bool isAvailable(std::uint8_t state) { return state == kInitialized; }

bool hasAvailableAlternative(std::uint8_t state) {
  return (state & (kInitialized | kPartial)) != 0;
}

State joinStates(const State &left, const State &right) {
  State joined = left;
  for (std::size_t index = 0; index < joined.places.size(); ++index)
    joined.places[index] |= right.places[index];
  for (std::size_t index = 0; index < joined.dropFlags.size(); ++index)
    joined.dropFlags[index] |= right.dropFlags[index];
  joined.loans.insert(right.loans.begin(), right.loans.end());
  for (const auto &[local, sources] : right.viewTaints)
    joined.viewTaints[local].insert(sources.begin(), sources.end());
  return joined;
}

class Checker {
public:
  Checker(const HirModule &hir, const MirFunction &function)
      : hir_(hir), function_(function) {
    for (const auto &local : function_.locals)
      locals_.try_emplace(local.id, &local);
    for (std::size_t index = 0; index < function_.dropFlags.size(); ++index)
      dropFlagIndexes_.try_emplace(function_.dropFlags[index].id, index);
    for (std::size_t index = 0; index < function_.blocks.size(); ++index)
      blockIndexes_.try_emplace(function_.blocks[index].id, index);
    collectPlaces();
  }

  OwnershipCheckResult run() {
    OwnershipCheckResult result;
    result.function = function_.hirFunction;
    result.blocks.resize(function_.blocks.size());
    for (std::size_t index = 0; index < function_.blocks.size(); ++index)
      result.blocks[index].block = function_.blocks[index].id;

    const auto entry = blockIndexes_.find(function_.entry);
    if (entry == blockIndexes_.end()) {
      Location location{function_.entry, std::nullopt, true, function_.span};
      addDiagnostic(OwnershipDiagnosticCode::InvalidControlFlowEdge, location,
                    "MIR entry block does not exist", std::nullopt,
                    std::nullopt, std::nullopt, function_.entry);
      finish(result);
      return result;
    }

    std::vector<std::optional<State>> inputs(function_.blocks.size());
    State initial;
    initial.places.assign(places_.size(), kUninitialized);
    initial.dropFlags.reserve(function_.dropFlags.size());
    for (const auto &flag : function_.dropFlags)
      initial.dropFlags.push_back(flag.initiallySet ? kFlagSet : kFlagClear);
    for (const auto &local : function_.locals) {
      if (local.kind == MirLocalKind::Parameter)
        markSubtree(initial, PlaceKey{local.id, {}}, kInitialized);
    }
    validateInitialDropFlags(initial);
    inputs[entry->second] = initial;

    std::deque<std::size_t> worklist{entry->second};
    std::vector<bool> queued(function_.blocks.size(), false);
    queued[entry->second] = true;
    std::vector<std::optional<State>> exits(function_.blocks.size());

    while (!worklist.empty()) {
      const auto blockIndex = worklist.front();
      worklist.pop_front();
      queued[blockIndex] = false;
      if (!inputs[blockIndex])
        continue;

      const auto &block = function_.blocks[blockIndex];
      State state = *inputs[blockIndex];
      for (std::uint32_t statementIndex = 0;
           statementIndex < block.statements.size(); ++statementIndex) {
        const auto &statement = block.statements[statementIndex];
        processStatement(statement, statementIndex, block, state);
      }

      auto transfers = processTerminator(block, state);
      State exitState = state;
      if (!transfers.empty()) {
        exitState = transfers.front().second;
        for (std::size_t index = 1; index < transfers.size(); ++index)
          exitState = joinStates(exitState, transfers[index].second);
      }
      exits[blockIndex] = exitState;

      for (const auto &[edge, edgeState] : transfers) {
        const Location location{block.id, std::nullopt, true,
                                block.terminator.span};
        const auto target = validateEdge(block, edge, location);
        if (!target)
          continue;
        State next = edgeState;
        bool changed = false;
        if (!inputs[*target]) {
          inputs[*target] = next;
          changed = true;
        } else {
          State joined = joinStates(*inputs[*target], next);
          if (joined != *inputs[*target]) {
            inputs[*target] = std::move(joined);
            changed = true;
          }
        }
        if (changed && !queued[*target]) {
          worklist.push_back(*target);
          queued[*target] = true;
        }
      }
    }

    for (std::size_t index = 0; index < function_.blocks.size(); ++index) {
      auto &blockResult = result.blocks[index];
      blockResult.reachable = inputs[index].has_value();
      if (inputs[index])
        appendSnapshot(*inputs[index], blockResult.entryPlaces,
                       blockResult.entryDropFlags, blockResult.entryLoans);
      if (exits[index])
        appendSnapshot(*exits[index], blockResult.exitPlaces,
                       blockResult.exitDropFlags, blockResult.exitLoans);
    }
    finish(result);
    return result;
  }

private:
  const HirModule &hir_;
  const MirFunction &function_;
  std::map<MirLocalId, const MirLocal *> locals_;
  std::map<MirDropFlagId, std::size_t> dropFlagIndexes_;
  std::map<MirBasicBlockId, std::size_t> blockIndexes_;
  std::map<PlaceKey, SourceSpan> placeSpans_;
  std::vector<PlaceKey> places_;
  std::map<PlaceKey, std::size_t> placeIndexes_;
  std::vector<OwnershipDiagnostic> diagnostics_;

  HirViewKind viewKindOf(MirLocalId id) const {
    const auto found = locals_.find(id);
    if (found == locals_.end())
      return HirViewKind::None;
    if (found->second->viewKind != HirViewKind::None)
      return found->second->viewKind;
    if (hir_.find(found->second->type) == nullptr)
      return HirViewKind::None;
    return queryHirTypeFacts(hir_, found->second->type).view;
  }

  MirSourcePlace sourcePlaceFor(const MirPlace &place) const {
    return {place.local, place.projections,
            viewKindOf(place.local) == HirViewKind::Guard};
  }

  std::set<MirSourcePlace> taintsOfPlace(const MirPlace &place,
                                         const State &state) const {
    if (const auto found = state.viewTaints.find(place.local);
        found != state.viewTaints.end() && !found->second.empty())
      return found->second;
    return {sourcePlaceFor(place)};
  }

  bool isLocalAvailable(const State &state, MirLocalId local) const {
    const auto found = placeIndexes_.find(PlaceKey{local, {}});
    if (found == placeIndexes_.end())
      return false;
    return hasAvailableAlternative(state.places[found->second]);
  }

  void setTaints(State &state, MirLocalId local,
                 std::set<MirSourcePlace> taints) const {
    if (taints.empty())
      state.viewTaints.erase(local);
    else
      state.viewTaints[local] = std::move(taints);
  }

  void addPlace(const MirPlace &place) {
    PlaceKey key{place.local, {}};
    placeSpans_.try_emplace(key, place.span);
    for (const auto &projection : place.projections) {
      key.projections.push_back(projection);
      placeSpans_.try_emplace(key, place.span);
    }
  }

  void addOperandPlaces(const MirOperand &operand) {
    std::visit(
        Overloaded{[&](const MirCopyOperand &copy) { addPlace(copy.place); },
                   [&](const MirMoveOperand &move) { addPlace(move.place); },
                   [](const MirConstantOperand &) {},
                   [](const MirFunctionOperand &) {}},
        operand);
  }

  void addRvaluePlaces(const MirRvalue &rvalue) {
    std::visit(
        Overloaded{
            [&](const MirUseRvalue &use) { addOperandPlaces(use.operand); },
            [&](const MirUnaryRvalue &unary) {
              addOperandPlaces(unary.operand);
            },
            [&](const MirBinaryRvalue &binary) {
              addOperandPlaces(binary.left);
              addOperandPlaces(binary.right);
            },
            [&](const MirBorrowRvalue &borrow) { addPlace(borrow.place); },
            [&](const MirAggregateRvalue &aggregate) {
              for (const auto &field : aggregate.fields)
                addOperandPlaces(field);
            },
            [&](const MirCastRvalue &cast) { addOperandPlaces(cast.operand); },
            [&](const MirLenRvalue &len) { addPlace(len.place); },
            [&](const MirDiscriminantRvalue &discriminant) {
              addPlace(discriminant.place);
            }},
        rvalue);
  }

  void collectPlaces() {
    for (const auto &local : function_.locals) {
      MirPlace root{local.span, local.id, {}, AccessMode::Read};
      addPlace(root);
    }
    for (const auto &block : function_.blocks) {
      for (const auto &statement : block.statements) {
        std::visit(Overloaded{[&](const MirAssignStatement &assign) {
                                addPlace(assign.destination);
                                addRvaluePlaces(assign.value);
                              },
                              [](const MirStorageLiveStatement &) {},
                              [](const MirStorageDeadStatement &) {},
                              [](const MirSetDropFlagStatement &) {},
                              [&](const MirDeinitStatement &deinit) {
                                addPlace(deinit.place);
                              },
                              [](const MirSuspendStatement &) {}},
                   statement.payload);
      }
      std::visit(Overloaded{[](const MirGotoTerminator &) {},
                            [&](const MirSwitchIntTerminator &switchInt) {
                              addOperandPlaces(switchInt.discriminant);
                            },
                            [&](const MirCallTerminator &call) {
                              addOperandPlaces(call.callee);
                              for (const auto &argument : call.arguments)
                                addOperandPlaces(argument);
                              if (call.destination)
                                addPlace(*call.destination);
                            },
                            [](const MirReturnTerminator &) {},
                            [&](const MirDropTerminator &drop) {
                              addPlace(drop.place);
                            },
                            [](const MirPanicTerminator &) {},
                            [](const MirUnreachableTerminator &) {}},
                 block.terminator.payload);
    }
    for (const auto &[key, span] : placeSpans_)
      places_.push_back(key);
    for (std::size_t index = 0; index < places_.size(); ++index)
      placeIndexes_.emplace(places_[index], index);
  }

  MirPlace diagnosticPlace(const PlaceKey &key,
                           AccessMode access = AccessMode::Read) const {
    const auto span = placeSpans_.find(key);
    return {span == placeSpans_.end() ? function_.span : span->second,
            key.local, key.projections, access};
  }

  std::size_t placeIndex(const PlaceKey &key) const {
    return placeIndexes_.at(key);
  }

  void markSubtree(State &state, const PlaceKey &place,
                   std::uint8_t value) const {
    for (std::size_t index = 0; index < places_.size(); ++index) {
      if (isPrefix(place, places_[index]))
        state.places[index] = value;
    }
  }

  void markAncestorsPartial(State &state, const PlaceKey &place,
                            bool preserveInitialized) const {
    for (std::size_t index = 0; index < places_.size(); ++index) {
      if (places_[index] != place && isPrefix(places_[index], place)) {
        if (!preserveInitialized || state.places[index] != kInitialized)
          state.places[index] = kPartial;
      }
    }
  }

  void addDiagnostic(OwnershipDiagnosticCode code, const Location &location,
                     std::string message,
                     std::optional<MirLocalId> local = std::nullopt,
                     std::optional<MirLocalId> relatedLocal = std::nullopt,
                     std::optional<MirDropFlagId> dropFlag = std::nullopt,
                     std::optional<MirBasicBlockId> edgeTarget = std::nullopt,
                     std::optional<MirPlace> place = std::nullopt) {
    diagnostics_.push_back(
        {code, OwnershipDiagnosticSeverity::Error, location.span,
         function_.hirFunction, location.block, location.statementIndex,
         location.atTerminator, local, relatedLocal, dropFlag, edgeTarget,
         std::move(place), std::move(message)});
  }

  bool knownLocal(MirLocalId local, const Location &location,
                  const MirPlace *place = nullptr) {
    if (locals_.contains(local))
      return true;
    addDiagnostic(OwnershipDiagnosticCode::UnknownLocal, location,
                  "MIR place refers to an unknown local", local, std::nullopt,
                  std::nullopt, std::nullopt,
                  place ? std::optional<MirPlace>(*place) : std::nullopt);
    return false;
  }

  void readProjectionIndexes(const MirPlace &place, const Location &location,
                             State &state) {
    for (const auto &projection : place.projections) {
      if (const auto *index = std::get_if<MirIndexProjection>(&projection)) {
        MirPlace indexPlace{place.span, index->index, {}, AccessMode::Read};
        readPlace(indexPlace, location, state);
      }
    }
  }

  const LoanKey *conflictingLoan(const State &state, const PlaceKey &place,
                                 bool read, bool sharedBorrow = false) const {
    for (const auto &loan : state.loans) {
      if (!placesMayAlias(loan.borrowed, place))
        continue;
      if (read || sharedBorrow) {
        if (loan.access == AccessMode::BorrowMutable)
          return &loan;
      } else {
        return &loan;
      }
    }
    return nullptr;
  }

  bool descendantHas(const State &state, const PlaceKey &place,
                     std::uint8_t value) const {
    for (std::size_t index = 0; index < places_.size(); ++index) {
      if (places_[index] != place && isPrefix(place, places_[index]) &&
          (state.places[index] & value) != 0)
        return true;
    }
    return false;
  }

  void diagnoseUnavailable(const MirPlace &place, const Location &location,
                           const State &state,
                           OwnershipDiagnosticCode uninitializedCode) {
    const PlaceKey key = keyFor(place);
    const auto value = state.places[placeIndex(key)];
    if ((value & kMoved) != 0 ||
        ((value & kPartial) != 0 && descendantHas(state, key, kMoved))) {
      addDiagnostic(OwnershipDiagnosticCode::UseAfterMove, location,
                    "value may be used after it was moved", place.local,
                    std::nullopt, std::nullopt, std::nullopt, place);
    } else if ((value & kDropped) != 0 ||
               ((value & kPartial) != 0 &&
                descendantHas(state, key, kDropped))) {
      addDiagnostic(OwnershipDiagnosticCode::UseAfterDrop, location,
                    "value may be used after it was dropped", place.local,
                    std::nullopt, std::nullopt, std::nullopt, place);
    } else if (value == kUninitialized) {
      addDiagnostic(uninitializedCode, location,
                    "value is used before it is initialized", place.local,
                    std::nullopt, std::nullopt, std::nullopt, place);
    } else {
      const auto code =
          uninitializedCode == OwnershipDiagnosticCode::UseOfUninitialized
              ? OwnershipDiagnosticCode::UseOfPossiblyUninitialized
              : uninitializedCode;
      addDiagnostic(
          code, location, "value is not initialized on every incoming path",
          place.local, std::nullopt, std::nullopt, std::nullopt, place);
    }
  }

  bool requireAvailable(const MirPlace &place, const Location &location,
                        State &state,
                        OwnershipDiagnosticCode uninitializedCode =
                            OwnershipDiagnosticCode::UseOfUninitialized) {
    readProjectionIndexes(place, location, state);
    if (!knownLocal(place.local, location, &place))
      return false;
    const auto key = keyFor(place);
    if (!isAvailable(state.places[placeIndex(key)])) {
      diagnoseUnavailable(place, location, state, uninitializedCode);
      return false;
    }
    return true;
  }

  void readPlace(const MirPlace &place, const Location &location,
                 State &state) {
    const bool available = requireAvailable(place, location, state);
    if (!available)
      return;
    const auto key = keyFor(place);
    if (const auto *loan = conflictingLoan(state, key, true)) {
      addDiagnostic(OwnershipDiagnosticCode::ReadWhileMutablyBorrowed, location,
                    "value is read while mutably borrowed", place.local,
                    loan->borrower, std::nullopt, std::nullopt, place);
    }
  }

  void killBorrowerLoans(State &state, MirLocalId borrower) const {
    std::erase_if(state.loans, [&](const LoanKey &loan) {
      return loan.borrower == borrower;
    });
  }

  void writePlace(const MirPlace &place, const Location &location,
                  State &state) {
    readProjectionIndexes(place, location, state);
    if (!knownLocal(place.local, location, &place))
      return;
    const PlaceKey key = keyFor(place);
    if (key.projections.empty())
      killBorrowerLoans(state, key.local);
    if (const auto *loan = conflictingLoan(state, key, false)) {
      addDiagnostic(OwnershipDiagnosticCode::WriteWhileBorrowed, location,
                    "value is written while borrowed", place.local,
                    loan->borrower, std::nullopt, std::nullopt, place);
    }
    markSubtree(state, key, kInitialized);
    markAncestorsPartial(state, key, true);
  }

  void movePlace(const MirPlace &place, const Location &location,
                 State &state) {
    if (!requireAvailable(place, location, state))
      return;
    const PlaceKey key = keyFor(place);
    if (const auto *loan = conflictingLoan(state, key, false)) {
      addDiagnostic(OwnershipDiagnosticCode::MoveWhileBorrowed, location,
                    "value is moved while borrowed", place.local,
                    loan->borrower, std::nullopt, std::nullopt, place);
    }
    if (key.projections.empty())
      killBorrowerLoans(state, key.local);
    markSubtree(state, key, kMoved);
    markAncestorsPartial(state, key, false);
  }

  void processOperand(const MirOperand &operand, const Location &location,
                      State &state) {
    std::visit(Overloaded{[&](const MirCopyOperand &copy) {
                            readPlace(copy.place, location, state);
                          },
                          [&](const MirMoveOperand &move) {
                            movePlace(move.place, location, state);
                          },
                          [](const MirConstantOperand &) {},
                          [](const MirFunctionOperand &) {}},
               operand);
  }

  std::set<MirSourcePlace> operandTaints(const MirOperand &operand,
                                         const State &state,
                                         bool includeOwnerStorage = false) const {
    const auto placeTaints = [&](const MirPlace &place) {
      if (const auto found = state.viewTaints.find(place.local);
          found != state.viewTaints.end() && !found->second.empty())
        return found->second;
      if (includeOwnerStorage)
        return std::set<MirSourcePlace>{sourcePlaceFor(place)};
      return std::set<MirSourcePlace>{};
    };
    return std::visit(
        Overloaded{
            [&](const MirCopyOperand &copy) { return placeTaints(copy.place); },
            [&](const MirMoveOperand &move) { return placeTaints(move.place); },
            [&](const MirConstantOperand &) { return std::set<MirSourcePlace>{}; },
            [&](const MirFunctionOperand &) { return std::set<MirSourcePlace>{}; }},
        operand);
  }

  struct RvalueOutcome {
    std::optional<LoanKey> loan;
    std::set<MirSourcePlace> taints;
  };

  RvalueOutcome processRvalue(const MirRvalue &rvalue,
                              const MirPlace &destination,
                              const Location &location, State &state) {
    RvalueOutcome outcome;
    const bool destinationHoldsView =
        viewKindOf(destination.local) != HirViewKind::None;
    const auto destinationLocalIt = locals_.find(destination.local);
    const bool destinationIsPlainCopy =
        !destinationHoldsView && destinationLocalIt != locals_.end() &&
        destinationLocalIt->second->ownership == OwnershipKind::Copy;
    std::visit(
        Overloaded{
            [&](const MirUseRvalue &use) {
              const auto *copyOp = std::get_if<MirCopyOperand>(&use.operand);
              const bool copyingScalarField =
                  destinationIsPlainCopy && copyOp != nullptr &&
                  !copyOp->place.projections.empty();
              if (!copyingScalarField)
                outcome.taints =
                    operandTaints(use.operand, state, destinationHoldsView);
              processOperand(use.operand, location, state);
            },
            [&](const MirUnaryRvalue &unary) {
              outcome.taints = operandTaints(unary.operand, state,
                                             destinationHoldsView);
              processOperand(unary.operand, location, state);
            },
            [&](const MirBinaryRvalue &binary) {
              outcome.taints = operandTaints(binary.left, state,
                                             destinationHoldsView);
              const auto rightTaints = operandTaints(
                  binary.right, state, destinationHoldsView);
              outcome.taints.insert(rightTaints.begin(), rightTaints.end());
              processOperand(binary.left, location, state);
              processOperand(binary.right, location, state);
            },
            [&](const MirBorrowRvalue &borrow) {
              const bool available = requireAvailable(
                  borrow.place, location, state,
                  OwnershipDiagnosticCode::BorrowOfUninitialized);
              const bool guardBarrier =
                  viewKindOf(borrow.place.local) == HirViewKind::Guard;
              outcome.taints = taintsOfPlace(borrow.place, state);
              if (guardBarrier) {
                std::set<MirSourcePlace> barrierTaints;
                for (const auto &taint : outcome.taints) {
                  auto adjusted = taint;
                  adjusted.guardBarrier = true;
                  barrierTaints.insert(std::move(adjusted));
                }
                outcome.taints = std::move(barrierTaints);
              }
              const bool shared = borrow.access == AccessMode::BorrowShared;
              // Shared view parameters inherit their underlying source and do
              // not lock the receiver/variable; exclusive views reborrow.
              const auto borrowedLocal = locals_.find(borrow.place.local);
              const bool sharedViewInherited =
                  borrowedLocal != locals_.end() &&
                  borrowedLocal->second->kind == MirLocalKind::Parameter &&
                  viewKindOf(borrow.place.local) == HirViewKind::Shared &&
                  shared;
              PlaceKey borrowed = keyFor(borrow.place);
              if (guardBarrier)
                borrowed = PlaceKey{borrow.place.local, {}};
              if (available) {
                if (const auto *loan =
                        conflictingLoan(state, borrowed, shared)) {
                  addDiagnostic(OwnershipDiagnosticCode::ConflictingBorrow,
                                location,
                                "borrow conflicts with an active loan",
                                borrow.place.local, loan->borrower,
                                std::nullopt, std::nullopt, borrow.place);
                }
              }
              if (!sharedViewInherited && destination.projections.empty() &&
                  (borrow.access == AccessMode::BorrowShared ||
                   borrow.access == AccessMode::BorrowMutable)) {
                outcome.loan =
                    LoanKey{destination.local, borrowed, borrow.access,
                            location.block,
                            location.statementIndex.value_or(0),
                            guardBarrier};
              }
            },
            [&](const MirAggregateRvalue &aggregate) {
              for (const auto &field : aggregate.fields) {
                const auto fieldTaints =
                    operandTaints(field, state, destinationHoldsView);
                outcome.taints.insert(fieldTaints.begin(), fieldTaints.end());
                processOperand(field, location, state);
              }
            },
            [&](const MirCastRvalue &cast) {
              outcome.taints = operandTaints(cast.operand, state,
                                             destinationHoldsView);
              processOperand(cast.operand, location, state);
            },
            [&](const MirLenRvalue &len) {
              readPlace(len.place, location, state);
            },
            [&](const MirDiscriminantRvalue &discriminant) {
              readPlace(discriminant.place, location, state);
            }},
        rvalue);
    return outcome;
  }

  void diagnoseBorrowedStorageEnd(const PlaceKey &place,
                                  const Location &location, const State &state,
                                  OwnershipDiagnosticCode code) {
    if (const auto *loan = conflictingLoan(state, place, false)) {
      addDiagnostic(code, location, "borrowed storage is invalidated",
                    place.local, loan->borrower, std::nullopt, std::nullopt,
                    diagnosticPlace(place, AccessMode::Write));
    }
  }

  void checkOwnedReleased(MirLocalId local, const Location &location,
                          const State &state) {
    const auto found = locals_.find(local);
    if (found == locals_.end() ||
        found->second->ownership != OwnershipKind::Owned ||
        found->second->kind == MirLocalKind::Return)
      return;
    const PlaceKey root{local, {}};
    const auto value = state.places[placeIndex(root)];
    if (hasAvailableAlternative(value)) {
      addDiagnostic(OwnershipDiagnosticCode::OwnedValueNotDropped, location,
                    "owned value leaves storage without being moved or dropped",
                    local, std::nullopt, found->second->dropFlag);
    }
    if (!found->second->dropFlag)
      return;
    const auto flag = dropFlagIndexes_.find(*found->second->dropFlag);
    if (flag == dropFlagIndexes_.end())
      return;
    const auto flagState = state.dropFlags[flag->second];
    if ((flagState == kFlagSet && !hasAvailableAlternative(value)) ||
        (flagState == kFlagClear && hasAvailableAlternative(value))) {
      addDiagnostic(OwnershipDiagnosticCode::DropFlagMismatch, location,
                    "drop flag disagrees with the owned value state", local,
                    std::nullopt, *found->second->dropFlag);
    }
  }

  void checkSuspendPoint(const SourceSpan &span, const Location &location,
                         const State &state) {
    static_cast<void>(span);
    if (!function_.isAsync) {
      addDiagnostic(OwnershipDiagnosticCode::InvalidSuspendPoint, location,
                    "await suspension point is only valid in an async function");
    }
    for (const auto &local : function_.locals) {
      if (viewKindOf(local.id) == HirViewKind::Guard &&
          isLocalAvailable(state, local.id)) {
        addDiagnostic(OwnershipDiagnosticCode::GuardAcrossSuspend, location,
                      "guard view cannot remain live across await",
                      local.id);
      }
    }
    for (const auto &loan : state.loans) {
      if (loan.guardBarrier) {
        addDiagnostic(OwnershipDiagnosticCode::GuardAcrossSuspend, location,
                      "view derived from a guard cannot cross await",
                      loan.borrower, loan.borrowed.local);
        continue;
      }
      const auto borrowedLocal = locals_.find(loan.borrowed.local);
      if (borrowedLocal != locals_.end() &&
          borrowedLocal->second->kind != MirLocalKind::Parameter) {
        addDiagnostic(OwnershipDiagnosticCode::LocalViewAcrossSuspend,
                      location,
                      "borrow of a local variable cannot cross await",
                      loan.borrower, loan.borrowed.local);
      }
    }
    for (const auto &[local, taints] : state.viewTaints) {
      if (!isLocalAvailable(state, local))
        continue;
      for (const auto &source : taints) {
        const auto sourceLocal = locals_.find(source.local);
        if (sourceLocal == locals_.end())
          continue;
        if (source.guardBarrier) {
          addDiagnostic(OwnershipDiagnosticCode::GuardAcrossSuspend, location,
                        "view derived from a guard cannot cross await", local,
                        source.local);
        } else if (sourceLocal->second->kind != MirLocalKind::Parameter) {
          addDiagnostic(OwnershipDiagnosticCode::LocalViewAcrossSuspend,
                        location,
                        "view of a local variable cannot cross await", local,
                        source.local);
        }
      }
    }
  }

  void processStatement(const MirStatement &statement,
                        std::uint32_t statementIndex,
                        const MirBasicBlock &block, State &state) {
    const Location location{block.id, statementIndex, false, statement.span};
    std::visit(
        Overloaded{
            [&](const MirAssignStatement &assign) {
              auto outcome = processRvalue(assign.value, assign.destination,
                                           location, state);
              writePlace(assign.destination, location, state);
              if (assign.destination.projections.empty())
                setTaints(state, assign.destination.local,
                          std::move(outcome.taints));
              if (outcome.loan)
                state.loans.insert(std::move(*outcome.loan));
            },
            [&](const MirStorageLiveStatement &storageLive) {
              if (!knownLocal(storageLive.local, location))
                return;
              killBorrowerLoans(state, storageLive.local);
              setTaints(state, storageLive.local, {});
              markSubtree(state, PlaceKey{storageLive.local, {}},
                          kUninitialized);
            },
            [&](const MirStorageDeadStatement &storageDead) {
              if (!knownLocal(storageDead.local, location))
                return;
              const PlaceKey root{storageDead.local, {}};
              diagnoseBorrowedStorageEnd(
                  root, location, state,
                  OwnershipDiagnosticCode::StorageDeadWhileBorrowed);
              checkOwnedReleased(storageDead.local, location, state);
              markSubtree(state, root, kUninitialized);
              setTaints(state, storageDead.local, {});
              killBorrowerLoans(state, storageDead.local);
              std::erase_if(state.loans, [&](const LoanKey &loan) {
                return placesMayAlias(loan.borrowed, root);
              });
            },
            [&](const MirSetDropFlagStatement &setFlag) {
              const auto found = dropFlagIndexes_.find(setFlag.flag);
              if (found == dropFlagIndexes_.end()) {
                addDiagnostic(OwnershipDiagnosticCode::UnknownDropFlag,
                              location, "MIR refers to an unknown drop flag",
                              std::nullopt, std::nullopt, setFlag.flag);
                return;
              }
              const auto &definition = function_.dropFlags[found->second];
              if (setFlag.value) {
                const PlaceKey root{definition.local, {}};
                const auto rootIndex = placeIndexes_.find(root);
                if (!locals_.contains(definition.local) ||
                    rootIndex == placeIndexes_.end() ||
                    !isAvailable(state.places[rootIndex->second])) {
                  addDiagnostic(
                      OwnershipDiagnosticCode::DropFlagSetForUnavailableValue,
                      location,
                      "drop flag is set while its value is unavailable",
                      definition.local, std::nullopt, setFlag.flag);
                }
              }
              state.dropFlags[found->second] =
                  setFlag.value ? kFlagSet : kFlagClear;
            },
            [&](const MirDeinitStatement &deinit) {
              const PlaceKey key = keyFor(deinit.place);
              readProjectionIndexes(deinit.place, location, state);
              if (!knownLocal(deinit.place.local, location, &deinit.place))
                return;
              diagnoseBorrowedStorageEnd(
                  key, location, state,
                  OwnershipDiagnosticCode::WriteWhileBorrowed);
              markSubtree(state, key, kUninitialized);
              markAncestorsPartial(state, key, false);
              if (key.projections.empty())
                setTaints(state, key.local, {});
            },
            [&](const MirSuspendStatement &) {
              checkSuspendPoint(statement.span, location, state);
            }},
        statement.payload);
  }

  State dropPlace(const MirDropTerminator &drop, const Location &location,
                  State state) {
    const PlaceKey key = keyFor(drop.place);
    requireAvailable(drop.place, location, state,
                     OwnershipDiagnosticCode::DropOfUninitialized);
    if (const auto *loan = conflictingLoan(state, key, false)) {
      addDiagnostic(OwnershipDiagnosticCode::DropWhileBorrowed, location,
                    "value is dropped while borrowed", drop.place.local,
                    loan->borrower, drop.flag, std::nullopt, drop.place);
    }
    markSubtree(state, key, kDropped);
    markAncestorsPartial(state, key, false);
    if (key.projections.empty())
      killBorrowerLoans(state, key.local);
    return state;
  }

  State conditionallyDropPlace(const MirDropTerminator &drop,
                               const Location &location, State state) {
    readProjectionIndexes(drop.place, location, state);
    if (!knownLocal(drop.place.local, location, &drop.place))
      return state;
    const PlaceKey key = keyFor(drop.place);
    const auto value = state.places[placeIndex(key)];
    if ((value & kInitialized) == 0)
      return dropPlace(drop, location, std::move(state));
    if (const auto *loan = conflictingLoan(state, key, false)) {
      addDiagnostic(OwnershipDiagnosticCode::DropWhileBorrowed, location,
                    "value is conditionally dropped while borrowed",
                    drop.place.local, loan->borrower, drop.flag, std::nullopt,
                    drop.place);
    }
    for (std::size_t index = 0; index < places_.size(); ++index) {
      if (!isPrefix(key, places_[index]))
        continue;
      const bool initialized = (state.places[index] & kInitialized) != 0;
      state.places[index] &= static_cast<std::uint8_t>(~kInitialized);
      if (initialized)
        state.places[index] |= kDropped;
    }
    markAncestorsPartial(state, key, false);
    return state;
  }

  void checkDropFlagOwner(const MirDropTerminator &drop,
                          const Location &location) {
    if (!drop.flag)
      return;
    const auto found = dropFlagIndexes_.find(*drop.flag);
    if (found == dropFlagIndexes_.end()) {
      addDiagnostic(OwnershipDiagnosticCode::UnknownDropFlag, location,
                    "drop terminator refers to an unknown drop flag",
                    drop.place.local, std::nullopt, drop.flag);
      return;
    }
    if (function_.dropFlags[found->second].local != drop.place.local) {
      addDiagnostic(OwnershipDiagnosticCode::DropFlagLocalMismatch, location,
                    "drop flag belongs to a different local", drop.place.local,
                    function_.dropFlags[found->second].local, drop.flag,
                    std::nullopt, drop.place);
    }
  }

  void validateInitialDropFlags(const State &state) {
    const Location location{function_.entry, std::nullopt, false,
                            function_.span};
    for (const auto &local : function_.locals) {
      if (!local.dropFlag)
        continue;
      const auto flag = dropFlagIndexes_.find(*local.dropFlag);
      if (flag == dropFlagIndexes_.end()) {
        addDiagnostic(OwnershipDiagnosticCode::UnknownDropFlag, location,
                      "local refers to an unknown drop flag", local.id,
                      std::nullopt, local.dropFlag);
      } else if (function_.dropFlags[flag->second].local != local.id) {
        addDiagnostic(OwnershipDiagnosticCode::DropFlagLocalMismatch, location,
                      "local's drop flag belongs to a different local",
                      local.id, function_.dropFlags[flag->second].local,
                      local.dropFlag);
      }
    }
    for (std::size_t index = 0; index < function_.dropFlags.size(); ++index) {
      const auto &flag = function_.dropFlags[index];
      const auto local = locals_.find(flag.local);
      if (local == locals_.end()) {
        addDiagnostic(OwnershipDiagnosticCode::UnknownLocal, location,
                      "drop flag refers to an unknown local", flag.local,
                      std::nullopt, flag.id);
        continue;
      }
      if (local->second->dropFlag != flag.id) {
        addDiagnostic(OwnershipDiagnosticCode::DropFlagLocalMismatch, location,
                      "drop flag is not attached to its declared local",
                      flag.local, std::nullopt, flag.id);
      }
      const auto root = placeIndexes_.find(PlaceKey{flag.local, {}});
      if (flag.initiallySet && (root == placeIndexes_.end() ||
                                !isAvailable(state.places[root->second]))) {
        addDiagnostic(OwnershipDiagnosticCode::DropFlagSetForUnavailableValue,
                      location, "drop flag starts set for an unavailable value",
                      flag.local, std::nullopt, flag.id);
      }
    }
  }

  bool hasLiveOwned(const State &state,
                    std::optional<MirLocalId> excluding = std::nullopt) const {
    for (const auto &local : function_.locals) {
      if (local.ownership != OwnershipKind::Owned ||
          local.kind == MirLocalKind::Return ||
          (excluding && local.id == *excluding))
        continue;
      if (hasAvailableAlternative(
              state.places[placeIndex(PlaceKey{local.id, {}})]))
        return true;
    }
    return false;
  }

  void
  requireCleanupIfLive(const Location &location, const State &state,
                       std::optional<MirLocalId> excluding = std::nullopt) {
    if (hasLiveOwned(state, excluding)) {
      addDiagnostic(
          OwnershipDiagnosticCode::MissingCleanupEdge, location,
          "unwinding operation has live owned values but no cleanup edge");
    }
  }

  void checkReturn(const Location &location, const State &state) {
    for (const auto &local : function_.locals) {
      if (local.kind == MirLocalKind::Return) {
        const auto root = PlaceKey{local.id, {}};
        if (!isAvailable(state.places[placeIndex(root)])) {
          addDiagnostic(
              OwnershipDiagnosticCode::ReturnValueNotInitialized, location,
              "return place is not initialized on every incoming path",
              local.id, std::nullopt, local.dropFlag, std::nullopt,
              diagnosticPlace(root));
        }
        if (const auto tainted = state.viewTaints.find(local.id);
            tainted != state.viewTaints.end()) {
          for (const auto &source : tainted->second) {
            const auto sourceLocal = locals_.find(source.local);
            if (sourceLocal == locals_.end())
              continue;
            if (sourceLocal->second->kind == MirLocalKind::Parameter)
              continue;
            const bool guard =
                source.guardBarrier ||
                viewKindOf(source.local) == HirViewKind::Guard;
            addDiagnostic(
                guard ? OwnershipDiagnosticCode::GuardViewEscape
                      : OwnershipDiagnosticCode::LocalViewEscape,
                location,
                guard ? "view derived from a guard escapes its cleanup scope"
                      : "view of a local variable escapes through return",
                local.id, source.local, std::nullopt, std::nullopt,
                diagnosticPlace(root));
          }
        }
      }
      checkOwnedReleased(local.id, location, state);
    }
  }

  std::vector<std::pair<MirEdge, State>>
  processTerminator(const MirBasicBlock &block, State &state) {
    const Location location{block.id, std::nullopt, true,
                            block.terminator.span};
    std::vector<std::pair<MirEdge, State>> transfers;
    std::visit(
        Overloaded{
            [&](const MirGotoTerminator &go) {
              transfers.emplace_back(go.target, state);
            },
            [&](const MirSwitchIntTerminator &switchInt) {
              processOperand(switchInt.discriminant, location, state);
              for (const auto &target : switchInt.targets)
                transfers.emplace_back(target.target, state);
              transfers.emplace_back(switchInt.otherwise, state);
            },
            [&](const MirCallTerminator &call) {
              processOperand(call.callee, location, state);
              std::set<MirSourcePlace> argumentTaints;
              for (const auto &argument : call.arguments) {
                const auto taints = operandTaints(argument, state, true);
                argumentTaints.insert(taints.begin(), taints.end());
                const auto *copy = std::get_if<MirCopyOperand>(&argument);
                if (copy != nullptr &&
                    (copy->place.access == AccessMode::Write ||
                     copy->place.access == AccessMode::ReadWrite)) {
                  writePlace(copy->place, location, state);
                  continue;
                }
                const auto *move = std::get_if<MirMoveOperand>(&argument);
                if (move != nullptr &&
                    (move->place.access == AccessMode::Write ||
                     move->place.access == AccessMode::ReadWrite)) {
                  movePlace(move->place, location, state);
                  continue;
                }
                processOperand(argument, location, state);
              }
              if (call.cleanup)
                transfers.emplace_back(*call.cleanup, state);
              else
                requireCleanupIfLive(location, state);
              State normal = state;
              if (call.destination) {
                writePlace(*call.destination, location, normal);
                if (call.destination->projections.empty()) {
                  const auto destinationLocal =
                      locals_.find(call.destination->local);
                  const auto destinationView =
                      viewKindOf(call.destination->local);
                  std::set<MirSourcePlace> taints;
                  const auto expandSource = [&](const MirSourcePlace &source) {
                    if (const auto found = state.viewTaints.find(source.local);
                        found != state.viewTaints.end() &&
                        !found->second.empty()) {
                      taints.insert(found->second.begin(), found->second.end());
                    } else {
                      taints.insert(source);
                    }
                  };
                  if (destinationView == HirViewKind::Guard) {
                    taints.insert(MirSourcePlace{
                        call.destination->local, {}, true});
                  } else if (destinationView != HirViewKind::None) {
                    if (destinationLocal != locals_.end() &&
                        !destinationLocal->second->viewSources.empty()) {
                      for (const auto &source :
                           destinationLocal->second->viewSources)
                        expandSource(source);
                    } else {
                      taints = argumentTaints;
                    }
                  } else if (destinationLocal != locals_.end() &&
                             destinationLocal->second->ownership !=
                                 OwnershipKind::Copy) {
                    for (const auto &source :
                         destinationLocal->second->viewSources)
                      expandSource(source);
                  }
                  setTaints(normal, call.destination->local,
                            std::move(taints));
                }
              }
              transfers.emplace_back(call.next, std::move(normal));
            },
            [&](const MirReturnTerminator &) { checkReturn(location, state); },
            [&](const MirDropTerminator &drop) {
              checkDropFlagOwner(drop, location);
              State after = state;
              if (drop.flag) {
                const auto found = dropFlagIndexes_.find(*drop.flag);
                if (found != dropFlagIndexes_.end()) {
                  const auto flagState = state.dropFlags[found->second];
                  if (flagState == kFlagSet) {
                    after = dropPlace(drop, location, state);
                  } else if (flagState == (kFlagClear | kFlagSet)) {
                    after = conditionallyDropPlace(drop, location, state);
                  } else if (isAvailable(state.places[placeIndex(
                                 keyFor(drop.place))])) {
                    addDiagnostic(
                        OwnershipDiagnosticCode::DropFlagMismatch, location,
                        "initialized value is skipped by a clear drop flag",
                        drop.place.local, std::nullopt, drop.flag, std::nullopt,
                        drop.place);
                  }
                  after.dropFlags[found->second] = kFlagClear;
                } else {
                  after = dropPlace(drop, location, state);
                }
              } else {
                after = dropPlace(drop, location, state);
              }
              transfers.emplace_back(drop.next, after);
              if (drop.cleanup)
                transfers.emplace_back(*drop.cleanup, after);
              else
                requireCleanupIfLive(location, after, drop.place.local);
            },
            [&](const MirPanicTerminator &panic) {
              if (panic.cleanup)
                transfers.emplace_back(*panic.cleanup, state);
              else
                requireCleanupIfLive(location, state);
            },
            [&](const MirUnreachableTerminator &) {
              if (block.isCleanup) {
                for (const auto &local : function_.locals)
                  checkOwnedReleased(local.id, location, state);
              }
            }},
        block.terminator.payload);
    return transfers;
  }

  std::optional<std::size_t> validateEdge(const MirBasicBlock &source,
                                          const MirEdge &edge,
                                          const Location &location) {
    const auto target = blockIndexes_.find(edge.target);
    if (target == blockIndexes_.end()) {
      addDiagnostic(OwnershipDiagnosticCode::InvalidControlFlowEdge, location,
                    "control-flow edge targets an unknown block", std::nullopt,
                    std::nullopt, std::nullopt, edge.target);
      return std::nullopt;
    }
    const bool targetCleanup = function_.blocks[target->second].isCleanup;
    const bool kindCleanup = edge.kind == MirEdgeKind::Cleanup;
    if (targetCleanup != kindCleanup || (source.isCleanup && !kindCleanup)) {
      addDiagnostic(OwnershipDiagnosticCode::InvalidCleanupEdge, location,
                    "cleanup block reachability disagrees with edge kind",
                    std::nullopt, std::nullopt, std::nullopt, edge.target);
    }
    return target->second;
  }

  OwnershipValueState publicPlaceState(std::uint8_t state) const {
    if (state == kUninitialized)
      return OwnershipValueState::Uninitialized;
    if (state == kInitialized)
      return OwnershipValueState::Initialized;
    if (state == kMoved)
      return OwnershipValueState::Moved;
    if (state == kDropped)
      return OwnershipValueState::Dropped;
    if (state == kPartial)
      return OwnershipValueState::Partial;
    return OwnershipValueState::MaybeUnavailable;
  }

  OwnershipDropFlagState publicDropFlagState(std::uint8_t state) const {
    if (state == kFlagClear)
      return OwnershipDropFlagState::Clear;
    if (state == kFlagSet)
      return OwnershipDropFlagState::Set;
    return OwnershipDropFlagState::MaybeSet;
  }

  void appendSnapshot(const State &state,
                      std::vector<OwnershipPlaceState> &placeStates,
                      std::vector<OwnershipDropFlagStateEntry> &dropFlagStates,
                      std::vector<OwnershipLoanState> &loanStates) const {
    for (std::size_t index = 0; index < places_.size(); ++index) {
      placeStates.push_back({diagnosticPlace(places_[index]),
                             publicPlaceState(state.places[index])});
    }
    for (std::size_t index = 0; index < function_.dropFlags.size(); ++index) {
      dropFlagStates.push_back({function_.dropFlags[index].id,
                                publicDropFlagState(state.dropFlags[index])});
    }
    for (const auto &loan : state.loans) {
      loanStates.push_back({loan.borrower, diagnosticPlace(loan.borrowed),
                            loan.access, loan.issuedAt, loan.statementIndex,
                            loan.guardBarrier});
    }
  }

  void finish(OwnershipCheckResult &result) {
    (void)hir_;
    std::sort(diagnostics_.begin(), diagnostics_.end());
    diagnostics_.erase(std::unique(diagnostics_.begin(), diagnostics_.end()),
                       diagnostics_.end());
    result.diagnostics = std::move(diagnostics_);
    std::sort(result.blocks.begin(), result.blocks.end(),
              [](const auto &left, const auto &right) {
                return left.block < right.block;
              });
  }
};

} // namespace

bool OwnershipModuleCheckResult::accepted() const {
  return std::all_of(functions.begin(), functions.end(),
                     [](const auto &function) { return function.accepted(); });
}

OwnershipCheckResult checkMirOwnership(const HirModule &hir,
                                       const MirFunction &function) {
  return Checker(hir, function).run();
}

OwnershipModuleCheckResult checkMirOwnership(const SemanticIrModule &module) {
  OwnershipModuleCheckResult result;
  result.functions.reserve(module.mir.functions.size());
  for (const auto &function : module.mir.functions)
    result.functions.push_back(checkMirOwnership(module.hir, function));
  return result;
}

} // namespace zeno::stage0::semantic
