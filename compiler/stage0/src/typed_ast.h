#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace zeno::stage0 {

struct AstOrigin {
  std::string file;
  std::string module;
  std::string owner;
  int line = 1;
  int column = 1;

  auto operator<=>(const AstOrigin &) const = default;
};

struct ExpressionId {
  std::string value;

  auto operator<=>(const ExpressionId &) const = default;
};

struct ExpressionBodyId {
  std::string value;

  auto operator<=>(const ExpressionBodyId &) const = default;
};

struct StatementId {
  std::string value;

  auto operator<=>(const StatementId &) const = default;
};

struct StatementBodyId {
  std::string value;

  auto operator<=>(const StatementBodyId &) const = default;
};

struct DeclarationId {
  std::string value;

  auto operator<=>(const DeclarationId &) const = default;
};

struct TypeId {
  std::string value;

  auto operator<=>(const TypeId &) const = default;
};

struct PatternId {
  std::string value;

  auto operator<=>(const PatternId &) const = default;
};

struct MatchArmId {
  std::string value;

  auto operator<=>(const MatchArmId &) const = default;
};

struct SourceId {
  std::string value;

  auto operator<=>(const SourceId &) const = default;
};

struct AstName {
  std::string value;

  [[nodiscard]] bool empty() const { return value.empty(); }
  auto operator<=>(const AstName &) const = default;
};

struct AstPath {
  bool absolute = false;
  std::vector<AstName> segments;

  [[nodiscard]] bool empty() const { return segments.empty(); }
  auto operator<=>(const AstPath &) const = default;
};

using AstLiteralValue =
    std::variant<std::int64_t, std::uint64_t, double, bool, char32_t,
                 std::string>;

struct AstLiteral {
  AstLiteralValue value = std::int64_t{0};
  std::string suffix;

  auto operator<=>(const AstLiteral &) const = default;
};

enum class ExpressionOperator {
  Unknown,
  Assign,
  AddAssign,
  SubtractAssign,
  MultiplyAssign,
  DivideAssign,
  RemainderAssign,
  BitAndAssign,
  BitOrAssign,
  BitXorAssign,
  ShiftLeftAssign,
  ShiftRightAssign,
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  Equal,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
  LogicalAnd,
  LogicalOr,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,
  Negate,
  LogicalNot,
  BitNot,
  RangeExclusive,
  RangeInclusive,
};

enum class AstChildRoleKind {
  Unknown,
  Operand,
  Left,
  Right,
  Target,
  Value,
  Callee,
  Receiver,
  Argument,
  Base,
  Index,
  Element,
  Field,
  Condition,
  Scrutinee,
  Iterable,
  Then,
  Else,
  Body,
  Guard,
  Arm,
  Pattern,
  LowerBound,
  UpperBound,
  TypeArgument,
  Bound,
  Referent,
  Payload,
  Alternative,
};

struct AstChildRole {
  AstChildRoleKind kind = AstChildRoleKind::Unknown;
  std::optional<std::size_t> index;
  std::optional<AstName> name;

  auto operator<=>(const AstChildRole &) const = default;
};

enum class ExpressionKind {
  Unknown,
  Assignment,
  Binary,
  Compare,
  Name,
  LiteralInt,
  LiteralFloat,
  LiteralBool,
  LiteralChar,
  LiteralString,
  Call,
  MethodCall,
  TypeStaticCall,
  VariantValue,
  VariantLiteral,
  Field,
  Index,
  Tuple,
  Unit,
  Paren,
  Block,
  Closure,
  AsyncBlock,
  TrustBlock,
  Await,
  Try,
  Return,
  Range,
  Cast,
  Prefix,
  Move,
  Mut,
  If,
  While,
  For,
  Match,
  StructLiteral,
};

enum class StatementKind {
  Unknown,
  Expr,
  Return,
  Val,
  Var,
  Const,
  Assignment,
  If,
  IfPattern,
  Else,
  While,
  WhilePattern,
  For,
  Match,
  MatchArm,
  Try,
  Break,
  Continue,
  Block,
};

enum class StatementBodyKind {
  Unknown,
  Function,
  Block,
  Closure,
  Async,
  Trust,
  Control,
};

enum class DeclarationKind {
  Unknown,
  Module,
  Import,
  Const,
  Static,
  Enum,
  Struct,
  Interface,
  Impl,
  Function,
  TypeAlias,
  Extern,
  EnumVariant,
  EnumVariantPayload,
  EnumVariantField,
  StructField,
  InterfaceField,
  InterfaceMethod,
  ImplMethod,
  ImplConst,
  Destroy,
  ValueParameter,
  ReceiverParameter,
  TypeGenericParameter,
  ConstGenericParameter,
};

enum class TypeKind {
  Unknown,
  Path,
  Generic,
  Tuple,
  Array,
  Reference,
  Self,
  Unit,
};

enum class PatternKind {
  Unknown,
  Wildcard,
  Binding,
  Literal,
  Tuple,
  Struct,
  Variant,
  Range,
  Or,
};

enum class SourceKind {
  AccessExpression,
  Attribute,
  AttributeArgument,
  Block,
  CastExpression,
  ClosureParameter,
  File,
  GenericArgument,
  ImportItem,
  ImportPath,
  InterfaceParent,
  PathSegment,
  PatternAlternative,
  PatternAtom,
  PatternBound,
  PatternCondition,
  PatternElement,
  PatternField,
  ReturnExpression,
  Statement,
  TypeComponent,
};

enum class SourceAccessMode { Read, Mut, Move };

enum class SourceValueKind { None, Named, Positional, Type, Expression };

using ExpressionChild = std::variant<ExpressionId, ExpressionBodyId>;

struct ExpressionNode {
  AstOrigin origin;
  ExpressionId id;
  ExpressionKind kind = ExpressionKind::Unknown;
  std::string fact;
  std::optional<AstLiteral> literal;
  std::optional<ExpressionOperator> operation;
  std::optional<AstName> name;
  std::optional<AstPath> path;
  std::optional<TypeId> type;
};

struct ExpressionBodyNode {
  AstOrigin origin;
  ExpressionBodyId id;
  ExpressionId parent;
  std::string role;
};

struct ExpressionEdge {
  AstOrigin origin;
  ExpressionId parent;
  ExpressionChild child;
  std::string role;
  AstChildRole childRole;
};

struct ExpressionGraph {
  std::vector<ExpressionNode> nodes;
  std::vector<ExpressionBodyNode> bodyNodes;
  std::vector<ExpressionEdge> edges;
};

struct StatementNode {
  AstOrigin origin;
  StatementId id;
  StatementKind kind = StatementKind::Unknown;
  std::size_t index = 0;
  std::optional<ExpressionId> expression;
  std::string subject;
  std::string type;
  std::string pattern;
  std::string target;
  std::string operation;
  std::optional<TypeId> typeId;
  std::optional<PatternId> patternId;
};

struct StatementBodyNode {
  AstOrigin origin;
  StatementBodyId id;
  StatementBodyKind kind = StatementBodyKind::Unknown;
  std::string role;
};

struct StatementEdge {
  AstOrigin origin;
  StatementBodyId parent;
  StatementId child;
  std::string role;
};

struct StatementExpressionEdge {
  AstOrigin origin;
  StatementId parent;
  ExpressionId child;
  std::string role;
  std::size_t index = 0;
};

struct StatementBodyEdge {
  AstOrigin origin;
  StatementId parent;
  StatementBodyId child;
  std::string role;
  std::size_t index = 0;
};

struct StatementGraph {
  std::vector<StatementNode> nodes;
  std::vector<StatementBodyNode> bodyNodes;
  std::vector<StatementEdge> edges;
  std::vector<StatementExpressionEdge> expressionEdges;
  std::vector<StatementBodyEdge> bodyEdges;
};

struct DeclarationNode {
  AstOrigin origin;
  DeclarationId id;
  DeclarationKind kind = DeclarationKind::Unknown;
  std::string name;
  std::optional<TypeId> declaredType;
  std::optional<PatternId> pattern;
};

struct DeclarationEdge {
  AstOrigin origin;
  DeclarationId parent;
  DeclarationId child;
  std::string role;
  std::size_t index = 0;
};

struct DeclarationTypeEdge {
  AstOrigin origin;
  DeclarationId parent;
  TypeId child;
  std::string role;
  std::size_t index = 0;
};

struct DeclarationGraph {
  std::vector<DeclarationNode> nodes;
  std::vector<DeclarationEdge> edges;
  std::vector<DeclarationTypeEdge> typeEdges;
};

struct TypeNode {
  AstOrigin origin;
  TypeId id;
  TypeKind kind = TypeKind::Unknown;
  std::string name;
  std::optional<std::size_t> arrayLength;
  bool mutableReference = false;
  std::optional<AstPath> path;
  std::optional<TypeId> resolvedType;
};

struct TypeEdge {
  AstOrigin origin;
  TypeId parent;
  TypeId child;
  std::string role;
  std::size_t index = 0;
  AstChildRole childRole;
};

struct TypeGraph {
  std::vector<TypeNode> nodes;
  std::vector<TypeEdge> edges;
};

struct PatternNode {
  AstOrigin origin;
  PatternId id;
  PatternKind kind = PatternKind::Unknown;
  std::string name;
  std::string literal;
  std::string rangeEnd;
  bool inclusiveRange = false;
  std::optional<AstName> binding;
  std::optional<AstLiteral> literalValue;
  std::optional<AstLiteral> rangeEndValue;
  std::optional<AstPath> path;
  std::optional<TypeId> type;
};

struct PatternEdge {
  AstOrigin origin;
  PatternId parent;
  PatternId child;
  std::string role;
  std::size_t index = 0;
  AstChildRole childRole;
};

struct PatternGraph {
  std::vector<PatternNode> nodes;
  std::vector<PatternEdge> edges;
};

using ControlId = std::variant<ExpressionId, StatementId>;
using ControlBodyId =
    std::variant<ExpressionId, ExpressionBodyId, StatementBodyId>;

struct ForControlRelation {
  AstOrigin origin;
  ControlId iterator;
  ExpressionId iterable;
  PatternId pattern;
  ControlBodyId body;
  AstChildRole iterableRole{AstChildRoleKind::Iterable};
  AstChildRole patternRole{AstChildRoleKind::Pattern};
  AstChildRole bodyRole{AstChildRoleKind::Body};
};

struct MatchControlRelation {
  AstOrigin origin;
  ControlId match;
  ExpressionId scrutinee;
  AstChildRole scrutineeRole{AstChildRoleKind::Scrutinee};
};

struct MatchArmRelation {
  AstOrigin origin;
  MatchArmId id;
  ControlId match;
  std::size_t index = 0;
  PatternId pattern;
  std::optional<ExpressionId> guard;
  ControlBodyId body;
  AstChildRole armRole{AstChildRoleKind::Arm};
  AstChildRole patternRole{AstChildRoleKind::Pattern};
  AstChildRole guardRole{AstChildRoleKind::Guard};
  AstChildRole bodyRole{AstChildRoleKind::Body};
};

struct ControlGraph {
  std::vector<ForControlRelation> forRelations;
  std::vector<MatchControlRelation> matchRelations;
  std::vector<MatchArmRelation> matchArms;
};

struct SourceNode {
  AstOrigin origin;
  SourceId id;
  SourceKind kind = SourceKind::File;
  std::size_t index = 0;
  std::string role;
  std::string name;
  std::string text;
  SourceAccessMode accessMode = SourceAccessMode::Read;
  SourceValueKind valueKind = SourceValueKind::None;
  std::optional<ExpressionId> expression;
  std::optional<StatementId> statement;
  std::optional<StatementBodyId> body;
  std::optional<DeclarationId> declaration;
  std::optional<TypeId> type;
  std::optional<PatternId> pattern;
};

struct SourceEdge {
  AstOrigin origin;
  SourceId parent;
  SourceId child;
  std::string role;
  std::size_t index = 0;
};

struct SourceGraph {
  std::vector<SourceNode> nodes;
  std::vector<SourceEdge> edges;
};

struct ExpressionGraphVerification {
  std::size_t expressionNodes = 0;
  std::size_t bodyNodes = 0;
  std::size_t edges = 0;
  std::size_t danglingParents = 0;
  std::size_t danglingChildren = 0;
  std::size_t nodeIdCollisions = 0;
  std::size_t assignments = 0;
  std::size_t malformedAssignments = 0;

  [[nodiscard]] bool topologyAccepted() const;
  [[nodiscard]] bool assignmentShapesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct StatementGraphVerification {
  std::size_t statementNodes = 0;
  std::size_t bodyNodes = 0;
  std::size_t edges = 0;
  std::size_t danglingParents = 0;
  std::size_t danglingChildren = 0;
  std::size_t nodeIdCollisions = 0;
  std::size_t duplicateStatementIndexes = 0;

  [[nodiscard]] bool topologyAccepted() const;
  [[nodiscard]] bool statementIndexesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct DeclarationGraphVerification {
  std::size_t declarationNodes = 0;
  std::size_t edges = 0;
  std::size_t danglingParents = 0;
  std::size_t danglingChildren = 0;
  std::size_t nodeIdCollisions = 0;
  std::size_t duplicateChildIndexes = 0;
  std::size_t malformedNodes = 0;

  [[nodiscard]] bool topologyAccepted() const;
  [[nodiscard]] bool shapesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct TypeGraphVerification {
  std::size_t typeNodes = 0;
  std::size_t edges = 0;
  std::size_t danglingParents = 0;
  std::size_t danglingChildren = 0;
  std::size_t nodeIdCollisions = 0;
  std::size_t duplicateChildIndexes = 0;
  std::size_t malformedNodes = 0;

  [[nodiscard]] bool topologyAccepted() const;
  [[nodiscard]] bool shapesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct PatternGraphVerification {
  std::size_t patternNodes = 0;
  std::size_t edges = 0;
  std::size_t danglingParents = 0;
  std::size_t danglingChildren = 0;
  std::size_t nodeIdCollisions = 0;
  std::size_t duplicateChildIndexes = 0;
  std::size_t malformedNodes = 0;

  [[nodiscard]] bool topologyAccepted() const;
  [[nodiscard]] bool shapesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct ControlGraphVerification {
  std::size_t forRelations = 0;
  std::size_t matchRelations = 0;
  std::size_t matchArms = 0;
  std::size_t danglingControls = 0;
  std::size_t danglingExpressions = 0;
  std::size_t danglingPatterns = 0;
  std::size_t danglingBodies = 0;
  std::size_t danglingMatchParents = 0;
  std::size_t missingForRelations = 0;
  std::size_t missingMatchRelations = 0;
  std::size_t missingMatchArmRelations = 0;
  std::size_t duplicateForControls = 0;
  std::size_t duplicateMatchControls = 0;
  std::size_t duplicateMatchArmIds = 0;
  std::size_t duplicateMatchArmIndexes = 0;
  std::size_t malformedRelations = 0;

  [[nodiscard]] bool referencesAccepted() const;
  [[nodiscard]] bool uniquenessAccepted() const;
  [[nodiscard]] bool shapesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct SourceGraphVerification {
  std::size_t sourceNodes = 0;
  std::size_t edges = 0;
  std::size_t danglingParents = 0;
  std::size_t danglingChildren = 0;
  std::size_t nodeIdCollisions = 0;
  std::size_t duplicateChildIndexes = 0;
  std::size_t danglingExpressions = 0;
  std::size_t danglingStatements = 0;
  std::size_t danglingBodies = 0;
  std::size_t danglingDeclarations = 0;
  std::size_t danglingTypes = 0;
  std::size_t danglingPatterns = 0;

  [[nodiscard]] bool topologyAccepted() const;
  [[nodiscard]] bool referencesAccepted() const;
  [[nodiscard]] bool accepted() const;
};

struct TypedAstGraphVerification {
  DeclarationGraphVerification declarations;
  StatementGraphVerification statements;
  ExpressionGraphVerification expressions;
  TypeGraphVerification types;
  PatternGraphVerification patterns;
  ControlGraphVerification controls;
  std::size_t danglingDeclarationTypes = 0;
  std::size_t danglingDeclarationPatterns = 0;
  std::size_t danglingStatementTypes = 0;
  std::size_t danglingStatementPatterns = 0;
  std::size_t danglingDeclarationTypeEdges = 0;
  std::size_t danglingStatementExpressions = 0;
  std::size_t danglingStatementBodies = 0;
  std::size_t duplicateDeclarationTypeRoleIndexes = 0;
  std::size_t duplicateStatementExpressionRoleIndexes = 0;
  std::size_t duplicateStatementBodyRoleIndexes = 0;

  [[nodiscard]] bool accepted() const;
};

[[nodiscard]] bool accepted(const ExpressionGraphVerification &verification);
[[nodiscard]] bool accepted(const StatementGraphVerification &verification);
[[nodiscard]] bool accepted(const DeclarationGraphVerification &verification);
[[nodiscard]] bool accepted(const TypeGraphVerification &verification);
[[nodiscard]] bool accepted(const PatternGraphVerification &verification);
[[nodiscard]] bool accepted(const ControlGraphVerification &verification);
[[nodiscard]] bool accepted(const SourceGraphVerification &verification);
[[nodiscard]] bool accepted(const TypedAstGraphVerification &verification);
[[nodiscard]] ExpressionKind classifyExpressionFact(std::string_view fact);
[[nodiscard]] std::string_view legacyExpressionKind(ExpressionKind kind);
[[nodiscard]] std::string legacyExpressionKind(const ExpressionNode &node);
[[nodiscard]] std::string_view legacyChildKind(const ExpressionChild &child);
[[nodiscard]] StatementKind classifyStatementKind(std::string_view kind);
[[nodiscard]] std::string_view legacyStatementKind(StatementKind kind);
[[nodiscard]] StatementBodyKind
classifyStatementBodyKind(std::string_view kind);
[[nodiscard]] std::string_view
legacyStatementBodyKind(StatementBodyKind kind);
[[nodiscard]] DeclarationKind classifyDeclarationKind(std::string_view kind);
[[nodiscard]] std::string_view legacyDeclarationKind(DeclarationKind kind);
[[nodiscard]] TypeKind classifyTypeKind(std::string_view kind);
[[nodiscard]] std::string_view legacyTypeKind(TypeKind kind);
[[nodiscard]] PatternKind classifyPatternKind(std::string_view kind);
[[nodiscard]] std::string_view legacyPatternKind(PatternKind kind);
[[nodiscard]] std::string_view legacySourceKind(SourceKind kind);
[[nodiscard]] std::string_view
expressionOperatorName(ExpressionOperator operation);
[[nodiscard]] std::string_view childRoleName(AstChildRoleKind role);

void appendExpressionGraph(ExpressionGraph &graph, ExpressionNode node);
void appendExpressionGraph(ExpressionGraph &graph, ExpressionBodyNode node);
void appendExpressionGraph(ExpressionGraph &graph, ExpressionEdge edge);
void appendExpressionGraph(ExpressionGraph &destination,
                           const ExpressionGraph &source);
void appendExpressionGraph(ExpressionGraph &destination,
                           ExpressionGraph &&source);

void appendStatementGraph(StatementGraph &graph, StatementNode node);
void appendStatementGraph(StatementGraph &graph, StatementBodyNode node);
void appendStatementGraph(StatementGraph &graph, StatementEdge edge);
void appendStatementGraph(StatementGraph &graph, StatementExpressionEdge edge);
void appendStatementGraph(StatementGraph &graph, StatementBodyEdge edge);
void appendStatementGraph(StatementGraph &destination,
                          const StatementGraph &source);
void appendStatementGraph(StatementGraph &destination,
                          StatementGraph &&source);

void appendDeclarationGraph(DeclarationGraph &graph, DeclarationNode node);
void appendDeclarationGraph(DeclarationGraph &graph, DeclarationEdge edge);
void appendDeclarationGraph(DeclarationGraph &graph,
                            DeclarationTypeEdge edge);
void appendDeclarationGraph(DeclarationGraph &destination,
                            const DeclarationGraph &source);
void appendDeclarationGraph(DeclarationGraph &destination,
                            DeclarationGraph &&source);

void appendTypeGraph(TypeGraph &graph, TypeNode node);
void appendTypeGraph(TypeGraph &graph, TypeEdge edge);
void appendTypeGraph(TypeGraph &destination, const TypeGraph &source);
void appendTypeGraph(TypeGraph &destination, TypeGraph &&source);

void appendPatternGraph(PatternGraph &graph, PatternNode node);
void appendPatternGraph(PatternGraph &graph, PatternEdge edge);
void appendPatternGraph(PatternGraph &destination, const PatternGraph &source);
void appendPatternGraph(PatternGraph &destination, PatternGraph &&source);

void appendControlGraph(ControlGraph &graph, ForControlRelation relation);
void appendControlGraph(ControlGraph &graph, MatchControlRelation relation);
void appendControlGraph(ControlGraph &graph, MatchArmRelation relation);
void appendControlGraph(ControlGraph &destination, const ControlGraph &source);
void appendControlGraph(ControlGraph &destination, ControlGraph &&source);

void appendSourceGraph(SourceGraph &graph, SourceNode node);
void appendSourceGraph(SourceGraph &graph, SourceEdge edge);
void appendSourceGraph(SourceGraph &destination, const SourceGraph &source);
void appendSourceGraph(SourceGraph &destination, SourceGraph &&source);

[[nodiscard]] ExpressionGraphVerification
verifyExpressionGraph(const ExpressionGraph &graph);

[[nodiscard]] StatementGraphVerification
verifyStatementGraph(const StatementGraph &graph);

[[nodiscard]] DeclarationGraphVerification
verifyDeclarationGraph(const DeclarationGraph &graph);

[[nodiscard]] TypeGraphVerification verifyTypeGraph(const TypeGraph &graph);

[[nodiscard]] PatternGraphVerification
verifyPatternGraph(const PatternGraph &graph);
[[nodiscard]] ControlGraphVerification
verifyControlGraph(const ControlGraph &graph,
                   const ExpressionGraph &expressions,
                   const StatementGraph &statements,
                   const PatternGraph &patterns);

[[nodiscard]] SourceGraphVerification
verifySourceGraph(const SourceGraph &graph);

[[nodiscard]] SourceGraphVerification verifySourceGraph(
    const SourceGraph &graph, const ExpressionGraph &expressions,
    const StatementGraph &statements, const DeclarationGraph &declarations,
    const TypeGraph &types, const PatternGraph &patterns);

[[nodiscard]] TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns);

[[nodiscard]] TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns,
                     const StatementGraph &statements);

[[nodiscard]] TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns,
                     const StatementGraph &statements,
                     const ExpressionGraph &expressions);
[[nodiscard]] TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns,
                     const StatementGraph &statements,
                     const ExpressionGraph &expressions,
                     const ControlGraph &controls);

} // namespace zeno::stage0
