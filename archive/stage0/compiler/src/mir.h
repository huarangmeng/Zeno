#pragma once

#include "hir.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

struct MirLocalTag;
struct MirBasicBlockTag;
struct MirDropFlagTag;
struct MirMovePathTag;

using MirLocalId = SemanticId<MirLocalTag>;
using MirBasicBlockId = SemanticId<MirBasicBlockTag>;
using MirDropFlagId = SemanticId<MirDropFlagTag>;
using MirMovePathId = SemanticId<MirMovePathTag>;

enum class MirLocalKind : std::uint8_t {
  Return,
  Parameter,
  User,
  Temporary,
};

enum class OwnershipKind : std::uint8_t {
  Copy,
  Owned,
  SharedBorrow,
  MutableBorrow,
  Raw,
};

struct MirDerefProjection {
  auto operator<=>(const MirDerefProjection &) const = default;
};

struct MirFieldProjection {
  std::uint32_t index = 0;
  HirTypeId type;
  auto operator<=>(const MirFieldProjection &) const = default;
};

struct MirIndexProjection {
  MirLocalId index;
  auto operator<=>(const MirIndexProjection &) const = default;
};

struct MirConstantIndexProjection {
  std::uint64_t offset = 0;
  std::uint64_t minimumLength = 0;
  bool fromEnd = false;
  auto operator<=>(const MirConstantIndexProjection &) const = default;
};

struct MirDowncastProjection {
  HirDeclarationId variant;
  std::uint32_t variantIndex = 0;
  auto operator<=>(const MirDowncastProjection &) const = default;
};

using MirProjection =
    std::variant<MirDerefProjection, MirFieldProjection, MirIndexProjection,
                 MirConstantIndexProjection, MirDowncastProjection>;

struct MirSourcePlace {
  MirLocalId local;
  std::vector<MirProjection> projections;
  // Guard views are source barriers: derived views lock the guard itself and
  // never penetrate to the underlying Mutex storage.
  bool guardBarrier = false;

  auto operator<=>(const MirSourcePlace &) const = default;
};

struct MirPlace {
  SourceSpan span;
  MirLocalId local;
  std::vector<MirProjection> projections;
  AccessMode access = AccessMode::Read;

  auto operator<=>(const MirPlace &) const = default;
};

struct MirLocal {
  MirLocalId id;
  SourceSpan span;
  std::string name;
  HirTypeId type;
  MirLocalKind kind = MirLocalKind::Temporary;
  OwnershipKind ownership = OwnershipKind::Copy;
  bool mutableStorage = false;
  std::optional<MirDropFlagId> dropFlag;
  // v0.3 view/borrow classification for flow-sensitive checks.
  HirViewKind viewKind = HirViewKind::None;
  std::vector<MirSourcePlace> viewSources;
  bool borrowPosition = false;
  bool guardConsumed = false;

  auto operator<=>(const MirLocal &) const = default;
};

struct MirCopyOperand {
  MirPlace place;
  auto operator<=>(const MirCopyOperand &) const = default;
};

struct MirMoveOperand {
  MirPlace place;
  auto operator<=>(const MirMoveOperand &) const = default;
};

struct MirConstantOperand {
  HirLiteral literal;
  auto operator<=>(const MirConstantOperand &) const = default;
};

struct MirFunctionOperand {
  HirFunctionId function;
  std::vector<HirGenericArgument> genericArguments;
  auto operator<=>(const MirFunctionOperand &) const = default;
};

using MirOperand =
    std::variant<MirCopyOperand, MirMoveOperand, MirConstantOperand,
                 MirFunctionOperand>;

struct MirUseRvalue {
  MirOperand operand;
  auto operator<=>(const MirUseRvalue &) const = default;
};

struct MirUnaryRvalue {
  HirUnaryOperator operation = HirUnaryOperator::Negate;
  MirOperand operand;
  auto operator<=>(const MirUnaryRvalue &) const = default;
};

struct MirBinaryRvalue {
  HirBinaryOperator operation = HirBinaryOperator::Add;
  MirOperand left;
  MirOperand right;
  auto operator<=>(const MirBinaryRvalue &) const = default;
};

struct MirBorrowRvalue {
  AccessMode access = AccessMode::BorrowShared;
  MirPlace place;
  auto operator<=>(const MirBorrowRvalue &) const = default;
};

enum class MirAggregateKind : std::uint8_t {
  Tuple,
  Array,
  Struct,
  EnumVariant,
  Closure,
};

struct MirEnumVariantIdentity {
  std::uint32_t variantIndex = 0;
  std::uint32_t discriminant = 0;
  auto operator<=>(const MirEnumVariantIdentity &) const = default;
};

struct MirAggregateRvalue {
  MirAggregateKind kind = MirAggregateKind::Tuple;
  std::optional<HirDeclarationId> declaration;
  std::vector<HirGenericArgument> genericArguments;
  std::vector<MirOperand> fields;
  std::optional<MirEnumVariantIdentity> enumVariant;
  auto operator<=>(const MirAggregateRvalue &) const = default;
};

struct MirCastRvalue {
  MirOperand operand;
  HirTypeId target;
  auto operator<=>(const MirCastRvalue &) const = default;
};

struct MirLenRvalue {
  MirPlace place;
  auto operator<=>(const MirLenRvalue &) const = default;
};

struct MirDiscriminantRvalue {
  MirPlace place;
  auto operator<=>(const MirDiscriminantRvalue &) const = default;
};

using MirRvalue =
    std::variant<MirUseRvalue, MirUnaryRvalue, MirBinaryRvalue,
                 MirBorrowRvalue, MirAggregateRvalue, MirCastRvalue,
                 MirLenRvalue, MirDiscriminantRvalue>;

struct MirAssignStatement {
  MirPlace destination;
  MirRvalue value;
  auto operator<=>(const MirAssignStatement &) const = default;
};

struct MirStorageLiveStatement {
  MirLocalId local;
  auto operator<=>(const MirStorageLiveStatement &) const = default;
};

struct MirStorageDeadStatement {
  MirLocalId local;
  auto operator<=>(const MirStorageDeadStatement &) const = default;
};

struct MirSetDropFlagStatement {
  MirDropFlagId flag;
  bool value = false;
  auto operator<=>(const MirSetDropFlagStatement &) const = default;
};

struct MirDeinitStatement {
  MirPlace place;
  auto operator<=>(const MirDeinitStatement &) const = default;
};

enum class MirSuspendKind : std::uint8_t { Await };

// Explicit suspension point. Async state machines cannot move a live guard
// view or a view/borrow into a local across this statement (E0507).
struct MirSuspendStatement {
  MirSuspendKind kind = MirSuspendKind::Await;
  auto operator<=>(const MirSuspendStatement &) const = default;
};

using MirStatementPayload =
    std::variant<MirAssignStatement, MirStorageLiveStatement,
                 MirStorageDeadStatement, MirSetDropFlagStatement,
                 MirDeinitStatement, MirSuspendStatement>;

struct MirStatement {
  SourceSpan span;
  MirStatementPayload payload;
  auto operator<=>(const MirStatement &) const = default;
};

enum class MirEdgeKind : std::uint8_t { Normal, Cleanup };

struct MirEdge {
  MirBasicBlockId target;
  MirEdgeKind kind = MirEdgeKind::Normal;
  auto operator<=>(const MirEdge &) const = default;
};

struct MirGotoTerminator {
  MirEdge target;
  auto operator<=>(const MirGotoTerminator &) const = default;
};

struct MirSwitchTarget {
  HirConstValue value;
  MirEdge target;
  auto operator<=>(const MirSwitchTarget &) const = default;
};

struct MirSwitchIntTerminator {
  MirOperand discriminant;
  std::vector<MirSwitchTarget> targets;
  MirEdge otherwise;
  auto operator<=>(const MirSwitchIntTerminator &) const = default;
};

struct MirCallTerminator {
  MirOperand callee;
  std::vector<MirOperand> arguments;
  std::optional<MirPlace> destination;
  MirEdge next;
  std::optional<MirEdge> cleanup;
  auto operator<=>(const MirCallTerminator &) const = default;
};

struct MirReturnTerminator {
  auto operator<=>(const MirReturnTerminator &) const = default;
};

struct MirDropTerminator {
  MirPlace place;
  std::optional<MirDropFlagId> flag;
  MirEdge next;
  std::optional<MirEdge> cleanup;
  auto operator<=>(const MirDropTerminator &) const = default;
};

struct MirPanicTerminator {
  std::string message;
  std::optional<MirEdge> cleanup;
  auto operator<=>(const MirPanicTerminator &) const = default;
};

struct MirUnreachableTerminator {
  auto operator<=>(const MirUnreachableTerminator &) const = default;
};

using MirTerminatorPayload =
    std::variant<MirGotoTerminator, MirSwitchIntTerminator, MirCallTerminator,
                 MirReturnTerminator, MirDropTerminator, MirPanicTerminator,
                 MirUnreachableTerminator>;

struct MirTerminator {
  SourceSpan span;
  MirTerminatorPayload payload;
  auto operator<=>(const MirTerminator &) const = default;
};

struct MirBasicBlock {
  MirBasicBlockId id;
  SourceSpan span;
  bool isCleanup = false;
  std::vector<MirStatement> statements;
  MirTerminator terminator;

  auto operator<=>(const MirBasicBlock &) const = default;
};

struct MirDropFlag {
  MirDropFlagId id;
  SourceSpan span;
  MirLocalId local;
  bool initiallySet = false;
  auto operator<=>(const MirDropFlag &) const = default;
};

enum class MirOwnershipState : std::uint8_t {
  Uninitialized,
  Initialized,
  PartiallyMoved,
  Moved,
  BorrowedShared,
  BorrowedMutable,
  Dropped,
};

struct MirOwnershipFact {
  SourceSpan span;
  MirLocalId local;
  MirBasicBlockId block;
  std::uint32_t statementIndex = 0;
  MirOwnershipState state = MirOwnershipState::Uninitialized;
  auto operator<=>(const MirOwnershipFact &) const = default;
};

struct MirMovePath {
  MirMovePathId id;
  MirPlace place;
  std::optional<MirMovePathId> parent;
  auto operator<=>(const MirMovePath &) const = default;
};

struct MirLoanFact {
  SourceSpan span;
  MirLocalId borrower;
  MirPlace borrowed;
  AccessMode access = AccessMode::BorrowShared;
  MirBasicBlockId issuedAt;
  MirBasicBlockId expiresAt;
  bool guardBarrier = false;
  auto operator<=>(const MirLoanFact &) const = default;
};

enum class Effect : std::uint16_t {
  None = 0,
  ReadsMemory = 1U << 0U,
  WritesMemory = 1U << 1U,
  Allocates = 1U << 2U,
  MayPanic = 1U << 3U,
  MayBlock = 1U << 4U,
  Async = 1U << 5U,
  ForeignCall = 1U << 6U,
  UnsafeMemory = 1U << 7U,
};

struct EffectSet {
  std::uint16_t bits = 0;

  constexpr EffectSet() = default;
  constexpr EffectSet(Effect effect) : bits(static_cast<std::uint16_t>(effect)) {}

  constexpr void add(Effect effect) {
    bits |= static_cast<std::uint16_t>(effect);
  }
  [[nodiscard]] constexpr bool contains(Effect effect) const {
    const auto mask = static_cast<std::uint16_t>(effect);
    return (bits & mask) == mask;
  }

  auto operator<=>(const EffectSet &) const = default;
};

enum class TrustLevel : std::uint8_t { Safe, Trusted, Unsafe };

struct MirFunctionFacts {
  EffectSet effects;
  TrustLevel trust = TrustLevel::Safe;
  std::vector<MirOwnershipFact> ownership;
  std::vector<MirMovePath> movePaths;
  std::vector<MirLoanFact> loans;

  auto operator<=>(const MirFunctionFacts &) const = default;
};

struct MirFunction {
  HirFunctionId hirFunction;
  SourceSpan span;
  std::string name;
  std::vector<MirLocal> locals;
  std::vector<MirDropFlag> dropFlags;
  std::vector<MirBasicBlock> blocks;
  MirBasicBlockId entry;
  MirFunctionFacts facts;
  bool isAsync = false;

  [[nodiscard]] const MirLocal *find(MirLocalId id) const;
  [[nodiscard]] const MirDropFlag *find(MirDropFlagId id) const;
  [[nodiscard]] const MirBasicBlock *find(MirBasicBlockId id) const;
};

struct MirModule {
  SourceSpan span;
  SymbolPath path;
  std::vector<MirFunction> functions;
};

struct SemanticIrModule {
  HirModule hir;
  MirModule mir;
};

enum class SemanticIrIssueCode : std::uint8_t {
  InvalidSpan,
  InvalidId,
  DuplicateId,
  DanglingReference,
  DuplicateSymbol,
  InvalidPayload,
  InvalidControlFlow,
  InvalidCleanupEdge,
  InvalidDropFlag,
  InvalidOwnershipFact,
};

struct SemanticIrIssue {
  SemanticIrIssueCode code = SemanticIrIssueCode::InvalidPayload;
  SourceSpan span;
  std::string message;

  auto operator<=>(const SemanticIrIssue &) const = default;
};

struct SemanticIrVerification {
  std::vector<SemanticIrIssue> issues;

  [[nodiscard]] bool accepted() const { return issues.empty(); }
};

[[nodiscard]] SemanticIrVerification
verifySemanticIr(const SemanticIrModule &module);

// Canonical serialization sorts every ID-addressed arena and emits all semantic
// fields. It is intended for snapshots and cache keys, not user diagnostics.
[[nodiscard]] std::string serializeSemanticIr(const SemanticIrModule &module);

} // namespace zeno::stage0::semantic
