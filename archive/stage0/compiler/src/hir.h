#pragma once

#include <compare>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

struct SourcePosition {
  std::uint32_t offset = 0;
  std::uint32_t line = 1;
  std::uint32_t column = 1;

  auto operator<=>(const SourcePosition &) const = default;
};

struct SourceSpan {
  std::string file;
  SourcePosition begin;
  SourcePosition end;

  [[nodiscard]] bool valid() const;
  auto operator<=>(const SourceSpan &) const = default;
};

enum class AccessMode : std::uint8_t {
  Read,
  Write,
  ReadWrite,
  Move,
  BorrowShared,
  BorrowMutable,
};

// v0.3 classifies every type as either escapable or one of three view layers.
// Shared views copy their provenance; exclusive views are unique and never
// copy; guard views own lexical cleanup and act as source barriers.
enum class HirViewKind : std::uint8_t {
  None,
  Shared,
  Exclusive,
  Guard,
};

[[nodiscard]] bool isViewKind(HirViewKind kind);
[[nodiscard]] HirViewKind mergeViewKinds(HirViewKind left, HirViewKind right);

// Top-level return position mode. Single-value borrow returns exist only in the
// function's top-level return slot and always carry explicit `from` sources.
enum class HirReturnMode : std::uint8_t {
  Owned,
  SharedBorrow,
  MutableBorrow,
};

// Structured identities for prelude/builtin types. The checker never guesses
// behavior from declaration spelling; producers mark builtin declarations
// explicitly. MapSlot/hasSlot facts, Box/Shared/MutexGuard projection and the
// guard barrier all key off this identity.
enum class HirBuiltinTypeRole : std::uint8_t {
  None,
  Text,
  String,
  Slice,
  MutSlice,
  Map,
  MapSlot,
  Box,
  Shared,
  Mutex,
  MutexGuard,
  Vec,
  Buffer,
  Option,
  Result,
  TaskGroup,
};

enum class HirAnnotationKind : std::uint8_t {
  Pure,
  NoAlloc,
  NoBlock,
  NoPanic,
  Total,
  May,
  Requires,
  Ensures,
  Derive,
  Inline,
  Cold,
  Layout,
  Export,
  Abi,
  Deprecated,
  Unknown,
};

struct HirAnnotation {
  HirAnnotationKind kind = HirAnnotationKind::Unknown;
  SourceSpan span;
  // Effect names for @May, trait names for @Derive, or contract text. Unknown
  // annotations keep their original name in `name`.
  std::string name;
  std::vector<std::string> arguments;

  auto operator<=>(const HirAnnotation &) const = default;
};

struct HirSourceSegment {
  std::string name;
  std::uint32_t declarationIndex = 0;

  auto operator<=>(const HirSourceSegment &) const = default;
};

// A `from` source path resolves to a function parameter (or `self`) plus an
// optional visible field path. `parameter` indexes HirFunction::parameters or a
// function type parameter; `self` marks the receiver source.
struct HirSourcePath {
  std::optional<std::uint32_t> parameter;
  bool self = false;
  std::vector<HirSourceSegment> fields;
  SourceSpan span;

  auto operator<=>(const HirSourcePath &) const = default;
};

template <typename Tag> struct SemanticId {
  static constexpr std::uint32_t invalidValue =
      std::numeric_limits<std::uint32_t>::max();

  std::uint32_t value = invalidValue;

  [[nodiscard]] constexpr bool valid() const { return value != invalidValue; }
  auto operator<=>(const SemanticId &) const = default;
};

struct HirDeclarationTag;
struct HirTypeTag;
struct HirPatternTag;
struct HirExpressionTag;
struct HirBodyTag;
struct HirFunctionTag;

using HirDeclarationId = SemanticId<HirDeclarationTag>;
using HirTypeId = SemanticId<HirTypeTag>;
using HirPatternId = SemanticId<HirPatternTag>;
using HirExpressionId = SemanticId<HirExpressionTag>;
using HirBodyId = SemanticId<HirBodyTag>;
using HirFunctionId = SemanticId<HirFunctionTag>;

struct SymbolPath {
  std::vector<std::string> segments;

  auto operator<=>(const SymbolPath &) const = default;
};

enum class HirPrimitiveKind : std::uint8_t {
  Unit,
  Bool,
  Char,
  I8,
  I16,
  I32,
  I64,
  I128,
  U8,
  U16,
  U32,
  U64,
  U128,
  F32,
  F64,
  String,
  Never,
};

struct HirUnitValue {
  auto operator<=>(const HirUnitValue &) const = default;
};

struct HirNullValue {
  auto operator<=>(const HirNullValue &) const = default;
};

using HirConstValue =
    std::variant<HirUnitValue, HirNullValue, bool, std::int64_t,
                 std::uint64_t, double, char32_t, std::string>;

struct HirTypeGenericArgument {
  HirTypeId type;
  auto operator<=>(const HirTypeGenericArgument &) const = default;
};

struct HirConstGenericArgument {
  HirTypeId type;
  HirConstValue value;
  auto operator<=>(const HirConstGenericArgument &) const = default;
};

enum class HirLifetimeKind : std::uint8_t { Static, Inferred, Bound };

struct HirLifetimeGenericArgument {
  HirLifetimeKind kind = HirLifetimeKind::Inferred;
  std::uint32_t binder = 0;
  auto operator<=>(const HirLifetimeGenericArgument &) const = default;
};

using HirGenericArgument =
    std::variant<HirTypeGenericArgument, HirConstGenericArgument,
                 HirLifetimeGenericArgument>;

struct HirPrimitiveType {
  HirPrimitiveKind kind = HirPrimitiveKind::Unit;
  auto operator<=>(const HirPrimitiveType &) const = default;
};

struct HirNamedType {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> arguments;
  auto operator<=>(const HirNamedType &) const = default;
};

struct HirTupleType {
  std::vector<HirTypeId> elements;
  auto operator<=>(const HirTupleType &) const = default;
};

struct HirArrayType {
  HirTypeId element;
  std::uint64_t length = 0;
  auto operator<=>(const HirArrayType &) const = default;
};

struct HirSliceType {
  HirTypeId element;
  bool mutableSlice = false;
  auto operator<=>(const HirSliceType &) const = default;
};

struct HirReferenceType {
  HirTypeId referent;
  AccessMode access = AccessMode::BorrowShared;
  auto operator<=>(const HirReferenceType &) const = default;
};

struct HirFunctionType {
  std::vector<HirTypeId> parameters;
  HirTypeId result;
  bool variadic = false;
  // Function type results cannot reference arguments unless `from` is written.
  HirReturnMode returnMode = HirReturnMode::Owned;
  bool hasExplicitFrom = false;
  std::vector<HirSourcePath> returnSources;
  auto operator<=>(const HirFunctionType &) const = default;
};

struct HirInferredType {
  std::uint32_t variable = 0;
  auto operator<=>(const HirInferredType &) const = default;
};

using HirTypePayload =
    std::variant<HirPrimitiveType, HirNamedType, HirTupleType, HirArrayType,
                 HirSliceType, HirReferenceType, HirFunctionType,
                 HirInferredType>;

struct HirType {
  HirTypeId id;
  SourceSpan span;
  HirTypePayload payload;

  auto operator<=>(const HirType &) const = default;
};

struct HirLiteral {
  SourceSpan span;
  HirTypeId type;
  HirConstValue value;

  auto operator<=>(const HirLiteral &) const = default;
};

enum class HirUnaryOperator : std::uint8_t {
  Negate,
  LogicalNot,
  BitwiseNot,
  Dereference,
};

enum class HirBinaryOperator : std::uint8_t {
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  LogicalAnd,
  LogicalOr,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,
  Equal,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
  // Explicit wrapping arithmetic (`+%`, `-%`, `*%`) shares the expression
  // shape of the checked operators and skips overflow traps during lowering.
  AddWrapping,
  SubtractWrapping,
  MultiplyWrapping,
};

enum class HirAssignmentOperator : std::uint8_t {
  Assign,
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,
  AddWrapping,
  SubtractWrapping,
  MultiplyWrapping,
};

struct HirWildcardPattern {
  auto operator<=>(const HirWildcardPattern &) const = default;
};

enum class HirBindingMode : std::uint8_t { Value, Ref, RefMut };

struct HirBindingPattern {
  std::string name;
  HirBindingMode mode = HirBindingMode::Value;
  std::optional<HirPatternId> subpattern;
  std::optional<std::uint32_t> local;
  auto operator<=>(const HirBindingPattern &) const = default;
};

struct HirLiteralPattern {
  HirLiteral literal;
  auto operator<=>(const HirLiteralPattern &) const = default;
};

struct HirTuplePattern {
  std::vector<HirPatternId> elements;
  std::optional<std::uint32_t> restIndex;
  auto operator<=>(const HirTuplePattern &) const = default;
};

struct HirPatternField {
  SourceSpan span;
  std::string name;
  std::uint32_t declarationIndex = 0;
  HirPatternId pattern;
  bool shorthand = false;

  auto operator<=>(const HirPatternField &) const = default;
};

struct HirStructPattern {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> arguments;
  std::vector<HirPatternField> fields;
  bool hasRest = false;
  auto operator<=>(const HirStructPattern &) const = default;
};

struct HirVariantPattern {
  HirDeclarationId variant;
  std::vector<HirGenericArgument> arguments;
  std::vector<HirPatternId> positional;
  std::vector<HirPatternField> fields;
  auto operator<=>(const HirVariantPattern &) const = default;
};

struct HirRangePattern {
  HirLiteral lower;
  HirLiteral upper;
  bool inclusive = false;
  auto operator<=>(const HirRangePattern &) const = default;
};

struct HirOrPattern {
  std::vector<HirPatternId> alternatives;
  auto operator<=>(const HirOrPattern &) const = default;
};

using HirPatternPayload =
    std::variant<HirWildcardPattern, HirBindingPattern, HirLiteralPattern,
                 HirTuplePattern, HirStructPattern, HirVariantPattern,
                 HirRangePattern, HirOrPattern>;

struct HirPattern {
  HirPatternId id;
  SourceSpan span;
  HirTypeId type;
  HirPatternPayload payload;

  auto operator<=>(const HirPattern &) const = default;
};

struct HirLiteralExpression {
  HirLiteral literal;
  auto operator<=>(const HirLiteralExpression &) const = default;
};

struct HirLocalExpression {
  std::uint32_t local = 0;
  auto operator<=>(const HirLocalExpression &) const = default;
};

struct HirDeclarationExpression {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> arguments;
  auto operator<=>(const HirDeclarationExpression &) const = default;
};

struct HirUnaryExpression {
  HirUnaryOperator operation = HirUnaryOperator::Negate;
  HirExpressionId operand;
  auto operator<=>(const HirUnaryExpression &) const = default;
};

struct HirBinaryExpression {
  HirBinaryOperator operation = HirBinaryOperator::Add;
  HirExpressionId left;
  HirExpressionId right;
  auto operator<=>(const HirBinaryExpression &) const = default;
};

struct HirAssignmentExpression {
  HirAssignmentOperator operation = HirAssignmentOperator::Assign;
  HirExpressionId target;
  HirExpressionId value;
  auto operator<=>(const HirAssignmentExpression &) const = default;
};

struct HirDirectCallTarget {
  HirFunctionId function;
  auto operator<=>(const HirDirectCallTarget &) const = default;
};

struct HirIndirectCallTarget {
  HirExpressionId callee;
  auto operator<=>(const HirIndirectCallTarget &) const = default;
};

struct HirConstructorCallTarget {
  HirDeclarationId declaration;
  std::optional<std::uint32_t> enumVariantIndex;
  auto operator<=>(const HirConstructorCallTarget &) const = default;
};

enum class HirBuiltinFunction : std::uint8_t {
  SizeOf,
  AlignOf,
  Panic,
  Assert,
};

struct HirBuiltinCallTarget {
  HirBuiltinFunction builtin = HirBuiltinFunction::SizeOf;
  auto operator<=>(const HirBuiltinCallTarget &) const = default;
};

using HirCallTarget =
    std::variant<HirDirectCallTarget, HirIndirectCallTarget,
                 HirConstructorCallTarget, HirBuiltinCallTarget>;

struct HirCallExpression {
  HirCallTarget target;
  std::vector<HirGenericArgument> genericArguments;
  std::vector<HirExpressionId> arguments;
  auto operator<=>(const HirCallExpression &) const = default;
};

struct HirFieldExpression {
  HirExpressionId base;
  std::string name;
  std::uint32_t declarationIndex = 0;
  auto operator<=>(const HirFieldExpression &) const = default;
};

struct HirIndexExpression {
  HirExpressionId base;
  HirExpressionId index;
  auto operator<=>(const HirIndexExpression &) const = default;
};

struct HirTupleExpression {
  std::vector<HirExpressionId> elements;
  auto operator<=>(const HirTupleExpression &) const = default;
};

struct HirBorrowExpression {
  AccessMode access = AccessMode::BorrowShared;
  HirExpressionId value;
  auto operator<=>(const HirBorrowExpression &) const = default;
};

struct HirCastExpression {
  HirExpressionId value;
  HirTypeId target;
  auto operator<=>(const HirCastExpression &) const = default;
};

struct HirBlockExpression {
  HirBodyId body;
  auto operator<=>(const HirBlockExpression &) const = default;
};

struct HirIfExpression {
  HirExpressionId condition;
  HirBodyId thenBody;
  std::optional<HirBodyId> elseBody;
  auto operator<=>(const HirIfExpression &) const = default;
};

struct HirMatchArm {
  SourceSpan span;
  HirPatternId pattern;
  std::optional<HirExpressionId> guard;
  HirBodyId body;
  auto operator<=>(const HirMatchArm &) const = default;
};

struct HirMatchExpression {
  HirExpressionId scrutinee;
  std::vector<HirMatchArm> arms;
  auto operator<=>(const HirMatchExpression &) const = default;
};

struct HirWhileExpression {
  HirExpressionId condition;
  HirBodyId body;
  auto operator<=>(const HirWhileExpression &) const = default;
};

// `for (item in source)` is desugared before MIR CFG lowering. `initialize`
// constructs the iterator and is bound to `iteratorPattern` once. `hasNext`
// must produce Bool on every loop test, and `next` must produce one item before
// the body executes. The expressions may refer to the generated iterator local.
struct HirForIteratorContract {
  HirPatternId iteratorPattern;
  HirExpressionId initialize;
  HirExpressionId hasNext;
  HirExpressionId next;
  auto operator<=>(const HirForIteratorContract &) const = default;
};

struct HirForExpression {
  HirPatternId itemPattern;
  HirForIteratorContract iterator;
  HirBodyId body;
  auto operator<=>(const HirForExpression &) const = default;
};

struct HirBreakExpression {
  auto operator<=>(const HirBreakExpression &) const = default;
};

struct HirContinueExpression {
  auto operator<=>(const HirContinueExpression &) const = default;
};

// `?` evaluates `source` exactly once, then evaluates `isSuccess`. The
// selected branch alone evaluates its projected `value` and binds it to the
// branch pattern. A projected Owned value must use AccessMode::Move; Copy
// values may use Read or Move. Both branches must agree on the result type.
struct HirTryBranch {
  HirPatternId pattern;
  HirExpressionId value;
  HirBodyId body;
  auto operator<=>(const HirTryBranch &) const = default;
};

struct HirTryPropagation {
  HirExpressionId value;
  auto operator<=>(const HirTryPropagation &) const = default;
};

using HirTryErrorAction =
    std::variant<HirTryBranch, HirTryPropagation>;

struct HirTryExpression {
  HirExpressionId source;
  HirExpressionId isSuccess;
  HirTryBranch success;
  HirTryErrorAction error;
  auto operator<=>(const HirTryExpression &) const = default;
};

using HirControlKind =
    std::variant<std::monostate, HirWhileExpression, HirForExpression,
                 HirTryExpression, HirBreakExpression, HirContinueExpression>;

// Control transfers share one outer HIR variant so existing semantic arenas
// keep a stable variant layout. `monostate` denotes return and uses `value`;
// every other alternative requires `value` to be empty.
struct HirControlExpression {
  std::optional<HirExpressionId> value;
  HirControlKind control;
  // `return mut place` marks a mutable borrow return path.
  bool mutableBorrowReturn = false;
  auto operator<=>(const HirControlExpression &) const = default;
};

using HirReturnExpression = HirControlExpression;

// Prefix `await`. Only valid inside async functions; a guard view or a view
// borrowing a local variable cannot remain live across this suspension point.
struct HirAwaitExpression {
  HirExpressionId value;
  auto operator<=>(const HirAwaitExpression &) const = default;
};

using HirExpressionPayload =
    std::variant<HirLiteralExpression, HirLocalExpression,
                 HirDeclarationExpression, HirUnaryExpression,
                 HirBinaryExpression, HirAssignmentExpression,
                 HirCallExpression, HirFieldExpression, HirIndexExpression,
                 HirTupleExpression, HirBorrowExpression, HirCastExpression,
                 HirBlockExpression, HirIfExpression, HirMatchExpression,
                 HirControlExpression, HirAwaitExpression>;

struct HirExpression {
  HirExpressionId id;
  SourceSpan span;
  HirTypeId type;
  AccessMode access = AccessMode::Read;
  HirExpressionPayload payload;

  auto operator<=>(const HirExpression &) const = default;
};

struct HirLetStatement {
  HirPatternId pattern;
  std::optional<HirTypeId> annotation;
  HirExpressionId initializer;
  // false = `let` (deeply immutable), true = `var` (writable).
  bool mutableBinding = false;
  auto operator<=>(const HirLetStatement &) const = default;
};

struct HirExpressionStatement {
  HirExpressionId expression;
  auto operator<=>(const HirExpressionStatement &) const = default;
};

using HirStatementPayload =
    std::variant<HirLetStatement, HirExpressionStatement>;

struct HirStatement {
  SourceSpan span;
  HirStatementPayload payload;
  auto operator<=>(const HirStatement &) const = default;
};

struct HirBody {
  HirBodyId id;
  SourceSpan span;
  std::vector<HirStatement> statements;
  std::optional<HirExpressionId> tail;

  auto operator<=>(const HirBody &) const = default;
};

enum class HirGenericParameterKind : std::uint8_t { Type, Const, Lifetime };

struct HirGenericParameter {
  SourceSpan span;
  std::string name;
  HirGenericParameterKind kind = HirGenericParameterKind::Type;
  std::optional<HirTypeId> type;
  auto operator<=>(const HirGenericParameter &) const = default;
};

struct HirParameter {
  SourceSpan span;
  std::uint32_t local = 0;
  HirPatternId pattern;
  HirTypeId type;
  AccessMode access = AccessMode::Read;
  bool isSelf = false;
  auto operator<=>(const HirParameter &) const = default;
};

enum class HirAbi : std::uint8_t { Zeno, C, BridgeC };

struct HirFunction {
  HirFunctionId id;
  SourceSpan span;
  std::string name;
  std::vector<HirGenericParameter> genericParameters;
  std::vector<HirParameter> parameters;
  HirTypeId returnType;
  std::optional<HirBodyId> body;
  HirAbi abi = HirAbi::Zeno;
  bool isAsync = false;
  bool isExtern = false;
  bool isConst = false;
  std::optional<std::string> exportedSymbol;
  HirReturnMode returnMode = HirReturnMode::Owned;
  bool hasExplicitFrom = false;
  std::vector<HirSourcePath> returnSources;
  bool isInterfaceMethod = false;
  std::vector<HirAnnotation> annotations;

  auto operator<=>(const HirFunction &) const = default;
};

struct HirFunctionDeclaration {
  HirFunctionId function;
  auto operator<=>(const HirFunctionDeclaration &) const = default;
};

struct HirFieldDeclaration {
  SourceSpan span;
  std::string name;
  HirTypeId type;
  std::uint32_t index = 0;
  auto operator<=>(const HirFieldDeclaration &) const = default;
};

struct HirStructDeclaration {
  std::vector<HirGenericParameter> genericParameters;
  std::vector<HirFieldDeclaration> fields;
  HirViewKind viewKind = HirViewKind::None;
  bool isCopy = false;
  HirBuiltinTypeRole builtinRole = HirBuiltinTypeRole::None;
  bool autoProjectValue = false;
  std::vector<HirAnnotation> annotations;
  auto operator<=>(const HirStructDeclaration &) const = default;
};

struct HirEnumVariantDeclaration {
  SourceSpan span;
  std::string name;
  std::uint32_t discriminant = 0;
  std::vector<HirFieldDeclaration> fields;
  auto operator<=>(const HirEnumVariantDeclaration &) const = default;
};

struct HirEnumDeclaration {
  std::vector<HirGenericParameter> genericParameters;
  std::vector<HirEnumVariantDeclaration> variants;
  bool isCopy = false;
  std::vector<HirAnnotation> annotations;
  auto operator<=>(const HirEnumDeclaration &) const = default;
};

struct HirConstDeclaration {
  HirTypeId type;
  HirExpressionId initializer;
  auto operator<=>(const HirConstDeclaration &) const = default;
};

struct HirTypeAliasDeclaration {
  std::vector<HirGenericParameter> genericParameters;
  HirTypeId target;
  auto operator<=>(const HirTypeAliasDeclaration &) const = default;
};

struct HirImportDeclaration {
  SymbolPath path;
  auto operator<=>(const HirImportDeclaration &) const = default;
};

using HirDeclarationPayload =
    std::variant<HirFunctionDeclaration, HirStructDeclaration,
                 HirEnumDeclaration, HirConstDeclaration,
                 HirTypeAliasDeclaration, HirImportDeclaration>;

struct HirDeclaration {
  HirDeclarationId id;
  SourceSpan span;
  std::string name;
  HirDeclarationPayload payload;

  auto operator<=>(const HirDeclaration &) const = default;
};

struct HirModule {
  SourceSpan span;
  SymbolPath path;
  std::vector<HirDeclaration> declarations;
  std::vector<HirType> types;
  std::vector<HirPattern> patterns;
  std::vector<HirExpression> expressions;
  std::vector<HirBody> bodies;
  std::vector<HirFunction> functions;

  [[nodiscard]] const HirDeclaration *find(HirDeclarationId id) const;
  [[nodiscard]] const HirType *find(HirTypeId id) const;
  [[nodiscard]] const HirPattern *find(HirPatternId id) const;
  [[nodiscard]] const HirExpression *find(HirExpressionId id) const;
  [[nodiscard]] const HirBody *find(HirBodyId id) const;
  [[nodiscard]] const HirFunction *find(HirFunctionId id) const;
};

} // namespace zeno::stage0::semantic
