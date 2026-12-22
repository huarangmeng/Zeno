#pragma once

#include <compare>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace zeno::stage0::frontend {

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

enum class SyntaxDiagnosticCode : std::uint8_t {
  IllegalSymbol,
  Unclosed,
  MissingSymbol,
  SyntaxNotAllowed,
};

[[nodiscard]] std::string_view
syntaxDiagnosticCodeName(SyntaxDiagnosticCode code);

struct SyntaxDiagnostic {
  SyntaxDiagnosticCode code = SyntaxDiagnosticCode::SyntaxNotAllowed;
  SourceSpan span;
  std::string message;

  auto operator<=>(const SyntaxDiagnostic &) const = default;
};

struct Identifier {
  std::string name;
  SourceSpan span;

  auto operator<=>(const Identifier &) const = default;
};

struct DocComment {
  std::string text;
  SourceSpan span;

  auto operator<=>(const DocComment &) const = default;
};

enum class Visibility : std::uint8_t { Private, Package, Public };
enum class AccessMode : std::uint8_t { Read, Mut, Move };
enum class ViewKind : std::uint8_t { None, Shared, Mutable };

struct Literal {
  enum class Kind : std::uint8_t {
    Integer,
    Float,
    Boolean,
    Character,
    String,
  };

  Kind kind = Kind::Integer;
  std::uint64_t integerValue = 0;
  double floatValue = 0.0;
  bool boolValue = false;
  char32_t charValue = 0;
  std::string stringValue;
  std::string suffix;
  std::string raw;
  SourceSpan span;

  auto operator<=>(const Literal &) const = default;
};

struct Expr;
struct Pattern;
struct TypeNode;
struct Statement;
struct Block;

using ExprPtr = std::unique_ptr<Expr>;
using PatternPtr = std::unique_ptr<Pattern>;
using TypePtr = std::unique_ptr<TypeNode>;
using StmtPtr = std::unique_ptr<Statement>;
using BlockPtr = std::unique_ptr<Block>;

struct InvalidType {};

struct GenericArgument {
  enum class Kind : std::uint8_t { Type, Literal, ConstExpression };

  Kind kind = Kind::Type;
  TypePtr type;
  Literal literal;
  ExprPtr expression;
  SourceSpan span;
};

struct NamedType {
  std::vector<Identifier> path;
  std::vector<GenericArgument> arguments;
  bool hasArguments = false;
};

struct DynType {
  NamedType named;
};

struct TupleType {
  std::vector<TypePtr> elements;
};

struct FunctionTypeParameter {
  std::optional<AccessMode> access;
  std::optional<Identifier> name;
  TypePtr type;
  SourceSpan span;
};

struct SourcePath {
  // The first segment may be the keyword "self".
  std::vector<Identifier> segments;
  SourceSpan span;
};

struct ReturnType {
  SourceSpan span;
  bool isMutable = false;
  TypePtr type;
  std::vector<SourcePath> from;

  [[nodiscard]] bool present() const { return type != nullptr; }
};

struct FunctionType {
  std::vector<FunctionTypeParameter> parameters;
  std::optional<ReturnType> returnType;
  SourceSpan span;
};

struct TypeNode {
  SourceSpan span;
  std::variant<InvalidType, NamedType, DynType, TupleType, FunctionType>
      node;
};

struct StringPartAst {
  bool interpolation = false;
  std::string text;
  std::string format;
  ExprPtr expression;
  SourceSpan span;
};

struct InvalidPattern {};
struct WildcardPattern {};
struct BindingPattern {
  Identifier name;
};
struct LiteralPattern {
  Literal literal;
};
struct RangePattern {
  Literal lower;
  Literal upper;
  bool inclusive = false;
};
struct TuplePattern {
  std::vector<PatternPtr> elements;
};
struct FieldPattern {
  Identifier name;
  PatternPtr pattern;
  SourceSpan span;
};
enum class PatternPayloadKind : std::uint8_t { None, Positional, Struct };
struct PathPattern {
  bool relative = false;
  std::vector<Identifier> path;
  PatternPayloadKind payloadKind = PatternPayloadKind::None;
  std::vector<PatternPtr> positional;
  std::vector<FieldPattern> fields;
};
struct OrPattern {
  std::vector<PatternPtr> alternatives;
};

struct Pattern {
  SourceSpan span;
  std::variant<InvalidPattern, WildcardPattern, BindingPattern, LiteralPattern,
               RangePattern, TuplePattern, PathPattern, OrPattern>
      node;
};

enum class UnaryOperator : std::uint8_t { LogicalNot, Negate, BitwiseNot };
enum class BinaryOperator : std::uint8_t {
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  AddWrapping,
  SubtractWrapping,
  MultiplyWrapping,
  ShiftLeft,
  ShiftRight,
  BitAnd,
  BitXor,
  BitOr,
  RangeExclusive,
  RangeInclusive,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
  Equal,
  NotEqual,
  LogicalAnd,
  LogicalOr,
  Implication,
};

enum class AssignOperator : std::uint8_t {
  Assign,
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  AddWrapping,
  SubtractWrapping,
  MultiplyWrapping,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,
};

struct InvalidExpr {};
struct LiteralExpr {
  Literal literal;
};
struct StringLiteralExpr {
  std::vector<StringPartAst> parts;
  bool hasInterpolation = false;
};
struct NameExpr {
  Identifier name;
};
struct EnumShortExpr {
  Identifier name;
};
struct HoleExpr {
  std::optional<Identifier> name;
};
struct TupleExpr {
  std::vector<ExprPtr> elements;
};
struct ParenExpr {
  ExprPtr expression;
};
struct ArrayExpr {
  std::vector<ExprPtr> elements;
};
struct CallExpr {
  ExprPtr callee;
  std::vector<ExprPtr> arguments;
};
struct FieldExpr {
  ExprPtr object;
  Identifier name;
  bool tupleIndex = false;
  std::uint64_t tupleIndexValue = 0;
};
struct IndexExpr {
  ExprPtr object;
  ExprPtr index;
};
struct TryExpr {
  ExprPtr operand;
};
struct CastExpr {
  ExprPtr operand;
  TypePtr type;
};
struct UnaryExpr {
  UnaryOperator op = UnaryOperator::LogicalNot;
  ExprPtr operand;
};
struct BinaryExpr {
  BinaryOperator op = BinaryOperator::Add;
  ExprPtr left;
  ExprPtr right;
};
struct IsExpr {
  ExprPtr expression;
  PatternPtr pattern;
};
struct AwaitExpr {
  ExprPtr operand;
};
struct AccessExpr {
  AccessMode access = AccessMode::Read;
  ExprPtr place;
};
struct GenericArgsExpr {
  ExprPtr base;
  std::vector<GenericArgument> arguments;
};
struct ClosureParameter {
  std::optional<AccessMode> access;
  Identifier name;
  TypePtr type;
  SourceSpan span;
};
struct Capture {
  bool moveCapture = false;
  Identifier name;
};
struct ClosureExpr {
  std::vector<ClosureParameter> parameters;
  bool hasCaptureList = false;
  std::vector<Capture> captures;
  ExprPtr body;
};
struct BaseInitializer {
  std::optional<AccessMode> access;
  ExprPtr expression;
  SourceSpan span;
};
struct InitializerKey {
  bool relative = false;
  Identifier name;
};
struct InitializerEntry {
  InitializerKey key;
  ExprPtr value;
  bool shorthand = false;
  SourceSpan span;
};
struct StructLiteralExpr {
  TypePtr type;
  std::optional<BaseInitializer> base;
  std::vector<InitializerEntry> entries;
};
struct IfExpr {
  ExprPtr condition;
  BlockPtr thenBlock;
  BlockPtr elseBlock;
  ExprPtr elseIf;
};
struct MatchArm {
  PatternPtr pattern;
  ExprPtr guard;
  ExprPtr body;
  // Statement-like arm bodies such as `pattern => return value`.
  StmtPtr statementBody;
  SourceSpan span;
};
struct MatchExpr {
  std::optional<AccessMode> access;
  ExprPtr scrutinee;
  std::vector<MatchArm> arms;
};
struct LoopExpr {
  std::optional<Identifier> label;
  BlockPtr body;
};
struct TrustBlockExpr {
  BlockPtr body;
};
struct BlockExpr {
  BlockPtr block;
};

struct Expr {
  SourceSpan span;
  std::variant<InvalidExpr, LiteralExpr, StringLiteralExpr, NameExpr,
               EnumShortExpr, HoleExpr, TupleExpr, ParenExpr, ArrayExpr,
               CallExpr, FieldExpr, IndexExpr, TryExpr, CastExpr, UnaryExpr,
               BinaryExpr, IsExpr, AwaitExpr, AccessExpr, GenericArgsExpr,
               ClosureExpr, StructLiteralExpr, IfExpr, MatchExpr, LoopExpr,
               TrustBlockExpr, BlockExpr>
      node;
};

struct InvalidStatement {};
struct ExpressionStatement {
  ExprPtr expression;
};
struct AssignmentStatement {
  AssignOperator op = AssignOperator::Assign;
  ExprPtr target;
  ExprPtr value;
};
struct BindingStatement {
  bool mutableBinding = false;
  PatternPtr pattern;
  TypePtr type;
  ExprPtr initializer;
};
struct ConstantStatement {
  Identifier name;
  TypePtr type;
  ExprPtr value;
};
struct ReturnStatement {
  ExprPtr value;
};
struct BreakStatement {
  std::optional<Identifier> label;
  ExprPtr value;
};
struct ContinueStatement {
  std::optional<Identifier> label;
};
struct ExpectStatement {
  ExprPtr expression;
};
struct WhileStatement {
  std::optional<Identifier> label;
  ExprPtr condition;
  BlockPtr body;
};
struct ForStatement {
  std::optional<Identifier> label;
  std::optional<AccessMode> access;
  PatternPtr pattern;
  ExprPtr iterable;
  BlockPtr body;
};

struct Statement {
  SourceSpan span;
  std::variant<InvalidStatement, ExpressionStatement, AssignmentStatement,
               BindingStatement, ConstantStatement, ReturnStatement,
               BreakStatement, ContinueStatement, ExpectStatement,
               WhileStatement, ForStatement>
      node;
};

struct Block {
  SourceSpan span;
  std::vector<StmtPtr> statements;
};

struct Annotation {
  Identifier name;
  std::vector<ExprPtr> arguments;
  SourceSpan span;
};

struct GenericParameter {
  enum class Kind : std::uint8_t { Type, Const };

  Kind kind = Kind::Type;
  Identifier name;
  std::vector<TypePtr> bounds;
  TypePtr defaultType;
  TypePtr constType;
  SourceSpan span;
};

struct Parameter {
  std::optional<AccessMode> access;
  bool isSelf = false;
  Identifier name;
  TypePtr type;
  SourceSpan span;
};

struct FunctionSignature {
  Identifier name;
  std::vector<GenericParameter> generics;
  std::vector<Parameter> parameters;
  ReturnType returnType;
  SourceSpan span;
};

struct FunctionDecl {
  Visibility visibility = Visibility::Private;
  bool isConst = false;
  bool isAsync = false;
  FunctionSignature signature;
  BlockPtr body;
  SourceSpan span;
};

struct StructField {
  std::vector<DocComment> docs;
  Visibility visibility = Visibility::Private;
  Identifier name;
  TypePtr type;
  SourceSpan span;
};

struct RecordDecl {
  Visibility visibility = Visibility::Private;
  bool isCopy = false;
  ViewKind view = ViewKind::None;
  Identifier name;
  std::vector<GenericParameter> generics;
  std::vector<StructField> fields;
  SourceSpan span;
};

struct EnumVariant {
  enum class PayloadKind : std::uint8_t { None, Positional, NamedFields };

  std::vector<DocComment> docs;
  Identifier name;
  PayloadKind payloadKind = PayloadKind::None;
  std::vector<TypePtr> positional;
  std::vector<StructField> fields;
  SourceSpan span;
};

struct EnumDecl {
  Visibility visibility = Visibility::Private;
  bool isCopy = false;
  Identifier name;
  std::vector<GenericParameter> generics;
  std::vector<EnumVariant> variants;
  SourceSpan span;
};

struct AssociatedType {
  Identifier name;
  std::vector<TypePtr> bounds;
  SourceSpan span;
};

struct InterfaceMember {
  std::vector<DocComment> docs;
  std::vector<Annotation> annotations;
  std::variant<AssociatedType, FunctionDecl> declaration;
  SourceSpan span;
};

struct InterfaceDecl {
  Visibility visibility = Visibility::Private;
  Identifier name;
  std::vector<GenericParameter> generics;
  std::vector<TypePtr> supertraits;
  std::vector<InterfaceMember> members;
  SourceSpan span;
};

struct ImplTypeAlias {
  Identifier name;
  TypePtr type;
  SourceSpan span;
};

struct DestroyDecl {
  BlockPtr body;
  SourceSpan span;
};

struct ConstantDecl {
  Visibility visibility = Visibility::Private;
  Identifier name;
  TypePtr type;
  ExprPtr value;
  SourceSpan span;
};

struct ImplMember {
  std::vector<DocComment> docs;
  std::vector<Annotation> annotations;
  std::variant<FunctionDecl, ConstantDecl, ImplTypeAlias, DestroyDecl>
      declaration;
  SourceSpan span;
};

struct ImplDecl {
  bool isTrust = false;
  std::vector<GenericParameter> generics;
  TypePtr trait;
  TypePtr type;
  std::vector<ImplMember> members;
  SourceSpan span;
};

struct TypeAliasDecl {
  Visibility visibility = Visibility::Private;
  Identifier name;
  std::vector<GenericParameter> generics;
  TypePtr type;
  SourceSpan span;
};

struct StaticDecl {
  Visibility visibility = Visibility::Private;
  Identifier name;
  TypePtr type;
  ExprPtr value;
  SourceSpan span;
};

struct ForeignDecl {
  Visibility visibility = Visibility::Private;
  std::string symbol;
  FunctionSignature signature;
  SourceSpan span;
};

struct CompositionDecl {
  Identifier name;
  std::vector<Annotation> annotations;
  SourceSpan span;
};

struct ExampleDecl {
  Identifier name;
  BlockPtr body;
  SourceSpan span;
};

struct Item {
  std::vector<DocComment> docs;
  std::vector<Annotation> annotations;
  std::variant<FunctionDecl, RecordDecl, EnumDecl, InterfaceDecl, ImplDecl,
               TypeAliasDecl, ConstantDecl, StaticDecl, ForeignDecl,
               CompositionDecl, ExampleDecl>
      declaration;
  SourceSpan span;
};

struct UseDecl {
  std::vector<Identifier> path;
  bool hasGroup = false;
  std::vector<Identifier> group;
  SourceSpan span;
};

struct SourceFile {
  std::string file;
  std::vector<DocComment> docs;
  std::vector<UseDecl> uses;
  std::vector<Item> items;
  SourceSpan span;
};

// Deterministic textual AST snapshot used by golden frontend tests and
// debugging. Offsets and identifiers never depend on hash iteration order.
[[nodiscard]] std::string dumpSourceAst(const SourceFile &file);

// Deterministic textual diagnostic snapshot. Includes UTF-8 byte spans and
// lines/columns so lexical and parser error recovery snapshots stay exact.
[[nodiscard]] std::string
dumpSyntaxDiagnostics(const std::vector<SyntaxDiagnostic> &diagnostics);

} // namespace zeno::stage0::frontend
