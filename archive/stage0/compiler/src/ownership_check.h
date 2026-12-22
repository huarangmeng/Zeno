#pragma once

#include "mir.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::semantic {

enum class OwnershipDiagnosticCode : std::uint8_t {
  UnknownLocal,
  UnknownDropFlag,
  UseOfUninitialized,
  UseOfPossiblyUninitialized,
  UseAfterMove,
  UseAfterDrop,
  MoveWhileBorrowed,
  ReadWhileMutablyBorrowed,
  WriteWhileBorrowed,
  ConflictingBorrow,
  BorrowOfUninitialized,
  StorageDeadWhileBorrowed,
  DropOfUninitialized,
  DropWhileBorrowed,
  DropFlagLocalMismatch,
  DropFlagSetForUnavailableValue,
  DropFlagMismatch,
  OwnedValueNotDropped,
  ReturnValueNotInitialized,
  InvalidControlFlowEdge,
  InvalidCleanupEdge,
  MissingCleanupEdge,
  // v0.3 view, guard barrier and suspend-point diagnostics.
  GuardAcrossSuspend,
  LocalViewAcrossSuspend,
  InvalidSuspendPoint,
  GuardViewEscape,
  LocalViewEscape,
};

[[nodiscard]] std::string_view
ownershipDiagnosticErrorCode(OwnershipDiagnosticCode code);

enum class OwnershipDiagnosticSeverity : std::uint8_t { Error };

struct OwnershipDiagnostic {
  OwnershipDiagnosticCode code = OwnershipDiagnosticCode::UseOfUninitialized;
  OwnershipDiagnosticSeverity severity = OwnershipDiagnosticSeverity::Error;
  SourceSpan span;
  HirFunctionId function;
  std::optional<MirBasicBlockId> block;
  std::optional<std::uint32_t> statementIndex;
  bool atTerminator = false;
  std::optional<MirLocalId> local;
  std::optional<MirLocalId> relatedLocal;
  std::optional<MirDropFlagId> dropFlag;
  std::optional<MirBasicBlockId> edgeTarget;
  std::optional<MirPlace> place;
  std::string message;

  auto operator<=>(const OwnershipDiagnostic &) const = default;
};

enum class OwnershipValueState : std::uint8_t {
  Uninitialized,
  Initialized,
  Moved,
  Dropped,
  Partial,
  MaybeUnavailable,
};

enum class OwnershipDropFlagState : std::uint8_t {
  Clear,
  Set,
  MaybeSet,
};

struct OwnershipPlaceState {
  MirPlace place;
  OwnershipValueState state = OwnershipValueState::Uninitialized;

  auto operator<=>(const OwnershipPlaceState &) const = default;
};

struct OwnershipDropFlagStateEntry {
  MirDropFlagId flag;
  OwnershipDropFlagState state = OwnershipDropFlagState::Clear;

  auto operator<=>(const OwnershipDropFlagStateEntry &) const = default;
};

struct OwnershipLoanState {
  MirLocalId borrower;
  MirPlace borrowed;
  AccessMode access = AccessMode::BorrowShared;
  MirBasicBlockId issuedAt;
  std::uint32_t statementIndex = 0;
  bool guardBarrier = false;

  auto operator<=>(const OwnershipLoanState &) const = default;
};

struct OwnershipBlockState {
  MirBasicBlockId block;
  bool reachable = false;
  std::vector<OwnershipPlaceState> entryPlaces;
  std::vector<OwnershipPlaceState> exitPlaces;
  std::vector<OwnershipDropFlagStateEntry> entryDropFlags;
  std::vector<OwnershipDropFlagStateEntry> exitDropFlags;
  std::vector<OwnershipLoanState> entryLoans;
  std::vector<OwnershipLoanState> exitLoans;

  auto operator<=>(const OwnershipBlockState &) const = default;
};

struct OwnershipCheckResult {
  HirFunctionId function;
  std::vector<OwnershipDiagnostic> diagnostics;
  std::vector<OwnershipBlockState> blocks;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

struct OwnershipModuleCheckResult {
  std::vector<OwnershipCheckResult> functions;

  [[nodiscard]] bool accepted() const;
};

// This verifier derives ownership state exclusively from typed MIR operations.
[[nodiscard]] OwnershipCheckResult
checkMirOwnership(const HirModule &hir, const MirFunction &function);

[[nodiscard]] OwnershipModuleCheckResult
checkMirOwnership(const SemanticIrModule &module);

} // namespace zeno::stage0::semantic
