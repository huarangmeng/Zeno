#include "../src/typed_ast.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iostream>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace zeno::stage0;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

AstOrigin origin(std::string owner) {
  return AstOrigin{"typed_ast_test.zn", "test", std::move(owner), 1, 1};
}

ExpressionNode expression(std::string owner, std::string id,
                          ExpressionKind kind, std::string fact) {
  return {origin(std::move(owner)), ExpressionId{std::move(id)}, kind,
          std::move(fact)};
}

ExpressionBodyNode body(std::string owner, std::string id,
                        std::string parent, std::string role) {
  return {origin(std::move(owner)), ExpressionBodyId{std::move(id)},
          ExpressionId{std::move(parent)}, std::move(role)};
}

ExpressionEdge expressionEdge(std::string owner, std::string parent,
                              std::string child, std::string role) {
  return {origin(std::move(owner)), ExpressionId{std::move(parent)},
          ExpressionId{std::move(child)}, std::move(role)};
}

ExpressionEdge bodyEdge(std::string owner, std::string parent,
                        std::string child, std::string role) {
  return {origin(std::move(owner)), ExpressionId{std::move(parent)},
          ExpressionBodyId{std::move(child)}, std::move(role)};
}

StatementNode statement(
    std::string owner, std::string id, StatementKind kind, std::size_t index,
    std::optional<ExpressionId> expressionId = std::nullopt,
    std::string subject = {}, std::string type = {}, std::string pattern = {},
    std::string target = {}, std::string operation = {},
    std::optional<TypeId> typeId = std::nullopt,
    std::optional<PatternId> patternId = std::nullopt) {
  return {origin(std::move(owner)),
          StatementId{std::move(id)},
          kind,
          index,
          std::move(expressionId),
          std::move(subject),
          std::move(type),
          std::move(pattern),
          std::move(target),
          std::move(operation),
          std::move(typeId),
          std::move(patternId)};
}

StatementBodyNode statementBody(std::string owner, std::string id,
                                StatementBodyKind kind, std::string role) {
  return {origin(std::move(owner)), StatementBodyId{std::move(id)}, kind,
          std::move(role)};
}

StatementEdge statementEdge(std::string owner, std::string parent,
                            std::string child, std::string role) {
  return {origin(std::move(owner)), StatementBodyId{std::move(parent)},
          StatementId{std::move(child)}, std::move(role)};
}

StatementExpressionEdge statementExpressionEdge(
    std::string owner, std::string parent, std::string child, std::string role,
    std::size_t index) {
  return {origin(std::move(owner)), StatementId{std::move(parent)},
          ExpressionId{std::move(child)}, std::move(role), index};
}

StatementBodyEdge statementBodyEdge(std::string owner, std::string parent,
                                    std::string child, std::string role,
                                    std::size_t index) {
  return {origin(std::move(owner)), StatementId{std::move(parent)},
          StatementBodyId{std::move(child)}, std::move(role), index};
}

DeclarationNode declaration(
    std::string owner, std::string id, DeclarationKind kind, std::string name,
    std::optional<TypeId> type = std::nullopt,
    std::optional<PatternId> pattern = std::nullopt) {
  return {origin(std::move(owner)), DeclarationId{std::move(id)}, kind,
          std::move(name), std::move(type), std::move(pattern)};
}

DeclarationEdge declarationEdge(std::string owner, std::string parent,
                                std::string child, std::string role,
                                std::size_t index) {
  return {origin(std::move(owner)), DeclarationId{std::move(parent)},
          DeclarationId{std::move(child)}, std::move(role), index};
}

DeclarationTypeEdge declarationTypeEdge(std::string owner,
                                        std::string parent,
                                        std::string child, std::string role,
                                        std::size_t index) {
  return {origin(std::move(owner)), DeclarationId{std::move(parent)},
          TypeId{std::move(child)}, std::move(role), index};
}

TypeNode typeNode(std::string owner, std::string id, TypeKind kind,
                  std::string name = {},
                  std::optional<std::size_t> arrayLength = std::nullopt,
                  bool mutableReference = false) {
  return {origin(std::move(owner)), TypeId{std::move(id)}, kind,
          std::move(name), arrayLength, mutableReference};
}

TypeEdge typeEdge(std::string owner, std::string parent, std::string child,
                  std::string role, std::size_t index) {
  return {origin(std::move(owner)), TypeId{std::move(parent)},
          TypeId{std::move(child)}, std::move(role), index};
}

PatternNode patternNode(std::string owner, std::string id, PatternKind kind,
                        std::string name = {}, std::string literal = {},
                        std::string rangeEnd = {}, bool inclusive = false) {
  return {origin(std::move(owner)), PatternId{std::move(id)}, kind,
          std::move(name), std::move(literal), std::move(rangeEnd), inclusive};
}

PatternEdge patternEdge(std::string owner, std::string parent,
                        std::string child, std::string role,
                        std::size_t index) {
  return {origin(std::move(owner)), PatternId{std::move(parent)},
          PatternId{std::move(child)}, std::move(role), index};
}

SourceNode sourceNode(std::string owner, std::string id, SourceKind kind,
                      std::size_t index = 0, std::string role = {},
                      std::string name = {}, std::string text = {}) {
  return {origin(std::move(owner)), SourceId{std::move(id)}, kind, index,
          std::move(role), std::move(name), std::move(text)};
}

SourceEdge sourceEdge(std::string owner, std::string parent,
                      std::string child, std::string role,
                      std::size_t index) {
  return {origin(std::move(owner)), SourceId{std::move(parent)},
          SourceId{std::move(child)}, std::move(role), index};
}

struct ExpressionKindCase {
  std::string_view fact;
  ExpressionKind kind;
  std::string_view legacy;
};

constexpr std::array expressionKindCases{
    ExpressionKindCase{"not-a-known-fact", ExpressionKind::Unknown,
                       "unknown"},
    ExpressionKindCase{"assignment:=", ExpressionKind::Assignment,
                       "assignment"},
    ExpressionKindCase{"binary:+", ExpressionKind::Binary, "binary"},
    ExpressionKindCase{"compare:==", ExpressionKind::Compare, "compare"},
    ExpressionKindCase{"name:value", ExpressionKind::Name, "name"},
    ExpressionKindCase{"int-literal:42", ExpressionKind::LiteralInt,
                       "literal-int"},
    ExpressionKindCase{"float-literal:1.5", ExpressionKind::LiteralFloat,
                       "literal-float"},
    ExpressionKindCase{"bool-literal:true", ExpressionKind::LiteralBool,
                       "literal-bool"},
    ExpressionKindCase{"char-literal", ExpressionKind::LiteralChar,
                       "literal-char"},
    ExpressionKindCase{"string-literal", ExpressionKind::LiteralString,
                       "literal-string"},
    ExpressionKindCase{"call:run", ExpressionKind::Call, "call"},
    ExpressionKindCase{"method-call:push", ExpressionKind::MethodCall,
                       "method-call"},
    ExpressionKindCase{"type-static-call:new", ExpressionKind::TypeStaticCall,
                       "type-static-call"},
    ExpressionKindCase{"variant-value:Some", ExpressionKind::VariantValue,
                       "variant-value"},
    ExpressionKindCase{"variant-literal:None", ExpressionKind::VariantLiteral,
                       "variant-literal"},
    ExpressionKindCase{"field:length", ExpressionKind::Field, "field-access"},
    ExpressionKindCase{"index:0", ExpressionKind::Index, "index"},
    ExpressionKindCase{"tuple", ExpressionKind::Tuple, "tuple"},
    ExpressionKindCase{"unit", ExpressionKind::Unit, "unit"},
    ExpressionKindCase{"paren", ExpressionKind::Paren, "paren"},
    ExpressionKindCase{"block", ExpressionKind::Block, "block"},
    ExpressionKindCase{"closure:move", ExpressionKind::Closure, "closure"},
    ExpressionKindCase{"async-block", ExpressionKind::AsyncBlock,
                       "async-block"},
    ExpressionKindCase{"trust-block", ExpressionKind::TrustBlock,
                       "trust-block"},
    ExpressionKindCase{"await:future", ExpressionKind::Await, "await"},
    ExpressionKindCase{"try:result", ExpressionKind::Try, "try"},
    ExpressionKindCase{"return-expr:value", ExpressionKind::Return, "return"},
    ExpressionKindCase{"range:closed", ExpressionKind::Range, "range"},
    ExpressionKindCase{"cast:I64", ExpressionKind::Cast, "cast"},
    ExpressionKindCase{"prefix:-", ExpressionKind::Prefix, "prefix"},
    ExpressionKindCase{"move:value", ExpressionKind::Move, "access-move"},
    ExpressionKindCase{"mut:value", ExpressionKind::Mut, "access-mut"},
    ExpressionKindCase{"if-expr", ExpressionKind::If, "if-expr"},
    ExpressionKindCase{"while-expr", ExpressionKind::While, "while-expr"},
    ExpressionKindCase{"for-expr", ExpressionKind::For, "for-expr"},
    ExpressionKindCase{"match:move", ExpressionKind::Match, "match"},
    ExpressionKindCase{"struct-literal:Point", ExpressionKind::StructLiteral,
                       "struct-literal"},
};

static_assert(expressionKindCases.size() ==
              static_cast<std::size_t>(ExpressionKind::StructLiteral) + 1);

struct StatementKindCase {
  std::string_view text;
  StatementKind kind;
  std::string_view legacy;
};

constexpr std::array statementKindCases{
    StatementKindCase{"future-statement", StatementKind::Unknown, "unknown"},
    StatementKindCase{"expr", StatementKind::Expr, "expr"},
    StatementKindCase{"return", StatementKind::Return, "return"},
    StatementKindCase{"val", StatementKind::Val, "val"},
    StatementKindCase{"var", StatementKind::Var, "var"},
    StatementKindCase{"const", StatementKind::Const, "const"},
    StatementKindCase{"assign", StatementKind::Assignment, "assign"},
    StatementKindCase{"if", StatementKind::If, "if"},
    StatementKindCase{"if-pattern", StatementKind::IfPattern, "if-pattern"},
    StatementKindCase{"else", StatementKind::Else, "else"},
    StatementKindCase{"while", StatementKind::While, "while"},
    StatementKindCase{"while-pattern", StatementKind::WhilePattern,
                      "while-pattern"},
    StatementKindCase{"for", StatementKind::For, "for"},
    StatementKindCase{"match", StatementKind::Match, "match"},
    StatementKindCase{"match-arm", StatementKind::MatchArm, "match-arm"},
    StatementKindCase{"try", StatementKind::Try, "try"},
    StatementKindCase{"break", StatementKind::Break, "break"},
    StatementKindCase{"continue", StatementKind::Continue, "continue"},
    StatementKindCase{"block", StatementKind::Block, "block"},
};

static_assert(statementKindCases.size() ==
              static_cast<std::size_t>(StatementKind::Block) + 1);

struct StatementBodyKindCase {
  std::string_view text;
  StatementBodyKind kind;
  std::string_view legacy;
};

constexpr std::array statementBodyKindCases{
    StatementBodyKindCase{"future-body", StatementBodyKind::Unknown,
                          "unknown"},
    StatementBodyKindCase{"function-body", StatementBodyKind::Function,
                          "function"},
    StatementBodyKindCase{"block-body", StatementBodyKind::Block, "block"},
    StatementBodyKindCase{"closure-body", StatementBodyKind::Closure,
                          "closure"},
    StatementBodyKindCase{"async-body", StatementBodyKind::Async, "async"},
    StatementBodyKindCase{"trust-body", StatementBodyKind::Trust, "trust"},
    StatementBodyKindCase{"control-body", StatementBodyKind::Control,
                          "control"},
};

static_assert(statementBodyKindCases.size() ==
              static_cast<std::size_t>(StatementBodyKind::Control) + 1);

template <typename Kind> struct TypedKindCase {
  std::string_view text;
  Kind kind;
  std::string_view legacy;
};

constexpr std::array declarationKindCases{
    TypedKindCase{"future", DeclarationKind::Unknown, "unknown"},
    TypedKindCase{"module", DeclarationKind::Module, "module"},
    TypedKindCase{"import", DeclarationKind::Import, "import"},
    TypedKindCase{"const", DeclarationKind::Const, "const"},
    TypedKindCase{"static", DeclarationKind::Static, "static"},
    TypedKindCase{"enum", DeclarationKind::Enum, "enum"},
    TypedKindCase{"struct", DeclarationKind::Struct, "struct"},
    TypedKindCase{"interface", DeclarationKind::Interface, "interface"},
    TypedKindCase{"impl", DeclarationKind::Impl, "impl"},
    TypedKindCase{"function", DeclarationKind::Function, "function"},
    TypedKindCase{"type-alias", DeclarationKind::TypeAlias, "type-alias"},
    TypedKindCase{"extern", DeclarationKind::Extern, "extern"},
    TypedKindCase{"enum-variant", DeclarationKind::EnumVariant,
                  "enum-variant"},
    TypedKindCase{"enum-variant-payload", DeclarationKind::EnumVariantPayload,
                  "enum-variant-payload"},
    TypedKindCase{"enum-variant-field", DeclarationKind::EnumVariantField,
                  "enum-variant-field"},
    TypedKindCase{"struct-field", DeclarationKind::StructField,
                  "struct-field"},
    TypedKindCase{"interface-field", DeclarationKind::InterfaceField,
                  "interface-field"},
    TypedKindCase{"interface-method", DeclarationKind::InterfaceMethod,
                  "interface-method"},
    TypedKindCase{"impl-method", DeclarationKind::ImplMethod, "impl-method"},
    TypedKindCase{"impl-const", DeclarationKind::ImplConst, "impl-const"},
    TypedKindCase{"destroy", DeclarationKind::Destroy, "destroy"},
    TypedKindCase{"value-parameter", DeclarationKind::ValueParameter,
                  "value-parameter"},
    TypedKindCase{"receiver-parameter", DeclarationKind::ReceiverParameter,
                  "receiver-parameter"},
    TypedKindCase{"type-generic-parameter",
                  DeclarationKind::TypeGenericParameter,
                  "type-generic-parameter"},
    TypedKindCase{"const-generic-parameter",
                  DeclarationKind::ConstGenericParameter,
                  "const-generic-parameter"},
};

constexpr std::array typeKindCases{
    TypedKindCase{"future", TypeKind::Unknown, "unknown"},
    TypedKindCase{"path", TypeKind::Path, "path"},
    TypedKindCase{"generic", TypeKind::Generic, "generic"},
    TypedKindCase{"tuple", TypeKind::Tuple, "tuple"},
    TypedKindCase{"array", TypeKind::Array, "array"},
    TypedKindCase{"reference", TypeKind::Reference, "reference"},
    TypedKindCase{"self", TypeKind::Self, "self"},
    TypedKindCase{"unit", TypeKind::Unit, "unit"},
};

constexpr std::array patternKindCases{
    TypedKindCase{"future", PatternKind::Unknown, "unknown"},
    TypedKindCase{"wildcard", PatternKind::Wildcard, "wildcard"},
    TypedKindCase{"binding", PatternKind::Binding, "binding"},
    TypedKindCase{"literal", PatternKind::Literal, "literal"},
    TypedKindCase{"tuple", PatternKind::Tuple, "tuple"},
    TypedKindCase{"struct", PatternKind::Struct, "struct"},
    TypedKindCase{"variant", PatternKind::Variant, "variant"},
    TypedKindCase{"range", PatternKind::Range, "range"},
    TypedKindCase{"or", PatternKind::Or, "or"},
};

static_assert(declarationKindCases.size() ==
              static_cast<std::size_t>(DeclarationKind::ConstGenericParameter) +
                  1);
static_assert(typeKindCases.size() ==
              static_cast<std::size_t>(TypeKind::Unit) + 1);
static_assert(patternKindCases.size() ==
              static_cast<std::size_t>(PatternKind::Or) + 1);

void testExpressionKindClassificationAndLegacyNames() {
  for (const auto &test : expressionKindCases) {
    const auto classified = classifyExpressionFact(test.fact);
    if (classified != test.kind) {
      throw TestFailure("classification mismatch for fact '" +
                        std::string(test.fact) + "'");
    }
    if (legacyExpressionKind(test.kind) != test.legacy) {
      throw TestFailure("legacy name mismatch for fact '" +
                        std::string(test.fact) + "'");
    }
  }

  expect(classifyExpressionFact("call-expr") == ExpressionKind::Call,
         "call-expr alias should classify as a call");
  expect(classifyExpressionFact("closure") == ExpressionKind::Closure,
         "bare closure alias should classify as a closure");
  expect(classifyExpressionFact("match") == ExpressionKind::Match,
         "bare match alias should classify as a match");
}

void testLegacyNodePreservesDetailedFacts() {
  const auto match = expression("owner", "match", ExpressionKind::Match,
                                "match:move");
  expect(classifyExpressionFact(match.fact) == ExpressionKind::Match,
         "match:move must not classify as an access move");
  expect(legacyExpressionKind(match) == "match:move",
         "match detail should survive legacy conversion");

  const auto unknown = expression("owner", "unknown", ExpressionKind::Unknown,
                                  "future-expression:detail");
  expect(legacyExpressionKind(unknown) == "future-expression:detail",
         "unknown node facts should survive legacy conversion");

  const auto move =
      expression("owner", "move", ExpressionKind::Move, "move:value");
  expect(legacyExpressionKind(move) == "access-move",
         "ordinary move nodes should retain their legacy kind");
}

void testExplicitExpressionKindsOverrideCompatibilityFacts() {
  struct ExplicitKindCase {
    ExpressionKind kind;
    std::string_view legacy;
  };
  constexpr std::array cases{
      ExplicitKindCase{ExpressionKind::Name, "name"},
      ExplicitKindCase{ExpressionKind::LiteralInt, "literal-int"},
      ExplicitKindCase{ExpressionKind::Unit, "unit"},
      ExplicitKindCase{ExpressionKind::Paren, "paren"},
      ExplicitKindCase{ExpressionKind::Await, "await"},
      ExplicitKindCase{ExpressionKind::Try, "try"},
      ExplicitKindCase{ExpressionKind::Prefix, "prefix"},
      ExplicitKindCase{ExpressionKind::Binary, "binary"},
      ExplicitKindCase{ExpressionKind::Compare, "compare"},
      ExplicitKindCase{ExpressionKind::Range, "range"},
      ExplicitKindCase{ExpressionKind::Assignment, "assignment"},
  };

  for (std::size_t index = 0; index < cases.size(); ++index) {
    const auto node = expression("owner",
                                 "e" + std::to_string(index) + "_" +
                                     std::to_string(index + 1),
                                 cases[index].kind,
                                 "future-expression:compatibility-only");
    expect(legacyExpressionKind(node) == cases[index].legacy,
           "an explicit expression kind must not be inferred from its fact");
  }
}

void testStructuredSemanticPayloads() {
  ExpressionNode literal = expression(
      "payload", "literal", ExpressionKind::LiteralInt,
      "fact-is-deliberately-not-semantic");
  literal.literal = AstLiteral{std::int64_t{42}, "I32"};
  literal.type = TypeId{"i32"};

  ExpressionNode operation = expression(
      "payload", "compare", ExpressionKind::Compare,
      "binary:+ would describe the wrong operator");
  operation.operation = ExpressionOperator::Equal;

  ExpressionNode name = expression(
      "payload", "name", ExpressionKind::Name,
      "name:also_not_the_structured_name");
  name.name = AstName{"answer"};
  name.path = AstPath{true,
                      {AstName{"core"}, AstName{"option"}, AstName{"Some"}}};
  name.type = TypeId{"maybe-i32"};

  ExpressionGraph expressions;
  appendExpressionGraph(expressions, literal);
  appendExpressionGraph(expressions, operation);
  appendExpressionGraph(expressions, name);
  auto argument = expressionEdge("payload", "compare", "literal",
                                 "legacy-role-is-not-consumed");
  argument.childRole = AstChildRole{AstChildRoleKind::Argument, 2,
                                    AstName{"value"}};
  appendExpressionGraph(expressions, argument);

  const auto &storedLiteral = expressions.nodes[0];
  expect(storedLiteral.literal.has_value() &&
             std::get<std::int64_t>(storedLiteral.literal->value) == 42 &&
             storedLiteral.literal->suffix == "I32" &&
             storedLiteral.type == std::optional<TypeId>{TypeId{"i32"}},
         "expression literals and their type must be semantic values");
  expect(expressions.nodes[1].operation ==
                 std::optional{ExpressionOperator::Equal} &&
             expressionOperatorName(*expressions.nodes[1].operation) ==
                 "equal",
         "operators must be represented independently from compatibility facts");
  expect(expressions.nodes[2].name ==
                 std::optional<AstName>{AstName{"answer"}} &&
             expressions.nodes[2].path->absolute &&
             expressions.nodes[2].path->segments ==
                 std::vector<AstName>{AstName{"core"}, AstName{"option"},
                                      AstName{"Some"}},
         "names and qualified paths must preserve segment boundaries");
  expect(expressions.edges.front().childRole ==
                 AstChildRole{AstChildRoleKind::Argument, 2,
                              AstName{"value"}} &&
             childRoleName(expressions.edges.front().childRole.kind) ==
                 "argument",
         "expression child roles must carry kind, index, and field name");

  TypeGraph types;
  TypeNode pathType =
      typeNode("payload", "option", TypeKind::Path, "legacy::text");
  pathType.path = AstPath{false,
                          {AstName{"std"}, AstName{"option"}, AstName{"Option"}}};
  pathType.resolvedType = TypeId{"option-decl"};
  appendTypeGraph(types, pathType);
  appendTypeGraph(types,
                  typeNode("payload", "argument", TypeKind::Path, "I32"));
  auto typeArgument =
      typeEdge("payload", "option", "argument", "legacy-argument", 0);
  typeArgument.childRole =
      AstChildRole{AstChildRoleKind::TypeArgument, 0, std::nullopt};
  appendTypeGraph(types, typeArgument);

  expect(types.nodes.front().path->segments.size() == 3 &&
             types.nodes.front().path->segments.back().value == "Option" &&
             types.nodes.front().resolvedType ==
                 std::optional<TypeId>{TypeId{"option-decl"}} &&
             types.edges.front().childRole.kind ==
                 AstChildRoleKind::TypeArgument,
         "type paths, resolution, and child roles must be structured");

  PatternGraph patterns;
  PatternNode range = patternNode("payload", "range", PatternKind::Range,
                                  {}, "wrong-start", "wrong-end", false);
  range.literalValue = AstLiteral{std::int64_t{1}, {}};
  range.rangeEndValue = AstLiteral{std::int64_t{9}, {}};
  range.inclusiveRange = true;
  range.type = TypeId{"i32"};
  appendPatternGraph(patterns, range);

  PatternNode variant = patternNode("payload", "variant", PatternKind::Variant,
                                    "legacy.variant");
  variant.binding = AstName{"payload"};
  variant.path = AstPath{false, {AstName{"Maybe"}, AstName{"Some"}}};
  appendPatternGraph(patterns, variant);
  auto field = patternEdge("payload", "variant", "range", "legacy-field", 0);
  field.childRole =
      AstChildRole{AstChildRoleKind::Field, 0, AstName{"value"}};
  appendPatternGraph(patterns, field);

  expect(std::get<std::int64_t>(patterns.nodes[0].literalValue->value) == 1 &&
             std::get<std::int64_t>(patterns.nodes[0].rangeEndValue->value) ==
                 9 &&
             patterns.nodes[0].inclusiveRange &&
             patterns.nodes[0].type ==
                 std::optional<TypeId>{TypeId{"i32"}},
         "pattern literal and range bounds must not be parsed from text");
  expect(patterns.nodes[1].binding ==
                 std::optional<AstName>{AstName{"payload"}} &&
             patterns.nodes[1].path->segments[1].value == "Some" &&
             patterns.edges.front().childRole.name ==
                 std::optional<AstName>{AstName{"value"}},
         "pattern bindings, variant paths, and named fields must be structured");

  ExpressionGraph copiedExpressions;
  appendExpressionGraph(copiedExpressions, expressions);
  TypeGraph movedTypes;
  appendTypeGraph(movedTypes, std::move(types));
  PatternGraph copiedPatterns;
  appendPatternGraph(copiedPatterns, patterns);
  expect(copiedExpressions.nodes[0].literal == literal.literal &&
             movedTypes.nodes[0].path == pathType.path &&
             copiedPatterns.edges[0].childRole == field.childRole,
         "graph copy and move operations must preserve structured payloads");
}

void testStructuredPayloadEnumNamesAreComplete() {
  constexpr std::array operations{
      ExpressionOperator::Unknown,
      ExpressionOperator::Assign,
      ExpressionOperator::AddAssign,
      ExpressionOperator::SubtractAssign,
      ExpressionOperator::MultiplyAssign,
      ExpressionOperator::DivideAssign,
      ExpressionOperator::RemainderAssign,
      ExpressionOperator::BitAndAssign,
      ExpressionOperator::BitOrAssign,
      ExpressionOperator::BitXorAssign,
      ExpressionOperator::ShiftLeftAssign,
      ExpressionOperator::ShiftRightAssign,
      ExpressionOperator::Add,
      ExpressionOperator::Subtract,
      ExpressionOperator::Multiply,
      ExpressionOperator::Divide,
      ExpressionOperator::Remainder,
      ExpressionOperator::Equal,
      ExpressionOperator::NotEqual,
      ExpressionOperator::Less,
      ExpressionOperator::LessEqual,
      ExpressionOperator::Greater,
      ExpressionOperator::GreaterEqual,
      ExpressionOperator::LogicalAnd,
      ExpressionOperator::LogicalOr,
      ExpressionOperator::BitAnd,
      ExpressionOperator::BitOr,
      ExpressionOperator::BitXor,
      ExpressionOperator::ShiftLeft,
      ExpressionOperator::ShiftRight,
      ExpressionOperator::Negate,
      ExpressionOperator::LogicalNot,
      ExpressionOperator::BitNot,
      ExpressionOperator::RangeExclusive,
      ExpressionOperator::RangeInclusive,
  };
  for (std::size_t index = 0; index < operations.size(); ++index) {
    const auto name = expressionOperatorName(operations[index]);
    expect(!name.empty() && (index == 0 || name != "unknown"),
           "every expression operator must have a stable semantic name");
  }

  constexpr std::array roles{
      AstChildRoleKind::Unknown,      AstChildRoleKind::Operand,
      AstChildRoleKind::Left,         AstChildRoleKind::Right,
      AstChildRoleKind::Target,       AstChildRoleKind::Value,
      AstChildRoleKind::Callee,       AstChildRoleKind::Receiver,
      AstChildRoleKind::Argument,     AstChildRoleKind::Base,
      AstChildRoleKind::Index,        AstChildRoleKind::Element,
      AstChildRoleKind::Field,        AstChildRoleKind::Condition,
      AstChildRoleKind::Scrutinee,    AstChildRoleKind::Iterable,
      AstChildRoleKind::Then,         AstChildRoleKind::Else,
      AstChildRoleKind::Body,         AstChildRoleKind::Guard,
      AstChildRoleKind::Arm,          AstChildRoleKind::LowerBound,
      AstChildRoleKind::UpperBound,   AstChildRoleKind::TypeArgument,
      AstChildRoleKind::Bound,        AstChildRoleKind::Referent,
      AstChildRoleKind::Payload,      AstChildRoleKind::Alternative,
  };
  for (std::size_t index = 0; index < roles.size(); ++index) {
    const auto name = childRoleName(roles[index]);
    expect(!name.empty() && (index == 0 || name != "unknown"),
           "every structured child role must have a stable semantic name");
  }
}

void testTypedProjectionKindsAndTopology() {
  constexpr std::string_view compatibilityOnly =
      "future-expression:compatibility-only";
  struct ProjectionCase {
    std::string_view id;
    ExpressionKind kind;
    std::string_view legacy;
  };
  constexpr std::array projectionCases{
      ProjectionCase{"direct", ExpressionKind::Call, "call"},
      ProjectionCase{"indirect", ExpressionKind::Call, "call"},
      ProjectionCase{"method", ExpressionKind::MethodCall, "method-call"},
      ProjectionCase{"static", ExpressionKind::TypeStaticCall,
                     "type-static-call"},
      ProjectionCase{"field", ExpressionKind::Field, "field-access"},
      ProjectionCase{"index", ExpressionKind::Index, "index"},
      ProjectionCase{"tuple", ExpressionKind::Tuple, "tuple"},
      ProjectionCase{"struct", ExpressionKind::StructLiteral,
                     "struct-literal"},
      ProjectionCase{"variant-literal", ExpressionKind::VariantLiteral,
                     "variant-literal"},
      ProjectionCase{"variant-value", ExpressionKind::VariantValue,
                     "variant-value"},
  };

  ExpressionGraph graph;
  for (const auto &test : projectionCases) {
    const auto node = expression("projection", std::string(test.id), test.kind,
                                 std::string(compatibilityOnly));
    expect(legacyExpressionKind(node) == test.legacy,
           "projection kind must be explicit when its compatibility fact "
           "disagrees");
    appendExpressionGraph(graph, node);
  }

  constexpr std::array childIds{
      "direct-callee",       "direct-arg0",       "direct-arg1",
      "indirect-callee",     "indirect-arg0",     "method-receiver",
      "method-arg0",         "static-arg0",       "static-arg1",
      "field-base",          "index-base",        "index-value",
      "tuple-element0",      "tuple-element1",    "tuple-element2",
      "struct-x",            "struct-y",          "variant-field",
  };
  for (const std::string_view id : childIds) {
    appendExpressionGraph(
        graph,
        expression("projection", std::string(id), ExpressionKind::Name,
                   std::string(compatibilityOnly)));
  }

  const auto addEdge = [&](std::string parent, std::string child,
                           std::string role) {
    appendExpressionGraph(
        graph, expressionEdge("projection", std::move(parent),
                              std::move(child), std::move(role)));
  };
  addEdge("direct", "direct-callee", "callee");
  addEdge("direct", "direct-arg0", "arg0");
  addEdge("direct", "direct-arg1", "arg1");
  addEdge("indirect", "indirect-callee", "callee");
  addEdge("indirect", "indirect-arg0", "arg0");
  addEdge("method", "method-receiver", "receiver");
  addEdge("method", "method-arg0", "arg0");
  addEdge("static", "static-arg0", "arg0");
  addEdge("static", "static-arg1", "arg1");
  addEdge("field", "field-base", "base");
  addEdge("index", "index-base", "base");
  addEdge("index", "index-value", "index");
  addEdge("tuple", "tuple-element0", "element0");
  addEdge("tuple", "tuple-element1", "element1");
  addEdge("tuple", "tuple-element2", "element2");
  addEdge("struct", "struct-x", "field:x");
  addEdge("struct", "struct-y", "field:y");
  addEdge("variant-literal", "variant-field", "field:value");

  const auto expectEdges = [&](std::string_view parent,
                               std::initializer_list<std::pair<
                                   std::string_view, std::string_view>>
                                   expected) {
    std::size_t actualCount = 0;
    for (const auto &edge : graph.edges) {
      if (edge.parent.value != parent) continue;
      ++actualCount;
      const auto *child = std::get_if<ExpressionId>(&edge.child);
      const bool found = child != nullptr &&
                         std::any_of(expected.begin(), expected.end(),
                                     [&](const auto &item) {
                                       return item.first == edge.role &&
                                              item.second == child->value;
                                     });
      expect(found, "projection emitted an unexpected role or child ID");
    }
    expect(actualCount == expected.size(),
           "projection did not retain its complete role set");
  };

  expectEdges("direct", {{"callee", "direct-callee"},
                          {"arg0", "direct-arg0"},
                          {"arg1", "direct-arg1"}});
  expectEdges("indirect", {{"callee", "indirect-callee"},
                            {"arg0", "indirect-arg0"}});
  expectEdges("method", {{"receiver", "method-receiver"},
                          {"arg0", "method-arg0"}});
  expectEdges("static", {{"arg0", "static-arg0"},
                          {"arg1", "static-arg1"}});
  expectEdges("field", {{"base", "field-base"}});
  expectEdges("index", {{"base", "index-base"},
                         {"index", "index-value"}});
  expectEdges("tuple", {{"element0", "tuple-element0"},
                         {"element1", "tuple-element1"},
                         {"element2", "tuple-element2"}});
  expectEdges("struct", {{"field:x", "struct-x"},
                          {"field:y", "struct-y"}});
  expectEdges("variant-literal", {{"field:value", "variant-field"}});
  expectEdges("variant-value", {});

  const auto verification = verifyExpressionGraph(graph);
  expect(verification.edges == 18 && verification.danglingParents == 0 &&
             verification.danglingChildren == 0 && verification.accepted(),
         "call, postfix, and aggregate projection topology should verify as "
         "one typed graph");
}

void testTypedControlAndBodySourceTopology() {
  constexpr std::string_view compatibilityOnly =
      "future-expression:compatibility-only";
  struct KindCase {
    std::string_view id;
    ExpressionKind kind;
    std::string_view legacy;
  };
  constexpr std::array kindCases{
      KindCase{"block", ExpressionKind::Block, "block"},
      KindCase{"async", ExpressionKind::AsyncBlock, "async-block"},
      KindCase{"trust", ExpressionKind::TrustBlock, "trust-block"},
      KindCase{"closure-block", ExpressionKind::Closure, "closure"},
      KindCase{"closure-expr", ExpressionKind::Closure, "closure"},
      KindCase{"if", ExpressionKind::If, "if-expr"},
      KindCase{"while", ExpressionKind::While, "while-expr"},
      KindCase{"for", ExpressionKind::For, "for-expr"},
      KindCase{"match", ExpressionKind::Match, "match"},
      KindCase{"block-arg", ExpressionKind::Block, "block"},
  };

  ExpressionGraph graph;
  for (const auto &test : kindCases) {
    const auto node = expression("control", std::string(test.id), test.kind,
                                 std::string(compatibilityOnly));
    expect(legacyExpressionKind(node) == test.legacy,
           "control/body kind must come from the typed source node");
    appendExpressionGraph(graph, node);
  }
  appendExpressionGraph(
      graph, expression("control", "call", ExpressionKind::Call,
                        std::string(compatibilityOnly)));

  constexpr std::array expressionChildren{
      "closure-value", "condition", "pattern-value", "iterable",
      "match-value",   "guard0",    "arm0",          "arm1",
  };
  for (const std::string_view id : expressionChildren) {
    appendExpressionGraph(
        graph,
        expression("control", std::string(id), ExpressionKind::Name,
                   std::string(compatibilityOnly)));
  }

  const auto addExpressionEdge = [&](std::string parent, std::string child,
                                     std::string role) {
    appendExpressionGraph(
        graph, expressionEdge("control", std::move(parent), std::move(child),
                              std::move(role)));
  };
  const auto addBodyEdge = [&](std::string parent, std::string id,
                               std::string role) {
    appendExpressionGraph(graph, body("control", id, parent, role));
    appendExpressionGraph(
        graph, bodyEdge("control", std::move(parent), std::move(id),
                        std::move(role)));
  };

  addBodyEdge("block", "block-body", "body");
  addBodyEdge("async", "async-body", "body");
  addBodyEdge("trust", "trust-body", "body");
  addBodyEdge("closure-block", "closure-body", "body");
  addExpressionEdge("closure-expr", "closure-value", "body");
  addExpressionEdge("if", "condition", "condition");
  addBodyEdge("if", "if-then", "then");
  addBodyEdge("if", "if-else", "else");
  addExpressionEdge("while", "pattern-value", "scrutinee");
  addBodyEdge("while", "while-body", "body");
  addExpressionEdge("for", "iterable", "iterable");
  addBodyEdge("for", "for-body", "body");
  addExpressionEdge("match", "match-value", "scrutinee");
  addExpressionEdge("match", "guard0", "guard0");
  addExpressionEdge("match", "arm0", "arm0");
  addExpressionEdge("match", "arm1", "arm1");
  addExpressionEdge("call", "block-arg", "arg0");
  addBodyEdge("block-arg", "block-arg-body", "body");

  struct ExpectedEdge {
    std::string_view parent;
    std::string_view role;
    std::string_view child;
    bool body;
  };
  constexpr std::array expectedEdges{
      ExpectedEdge{"block", "body", "block-body", true},
      ExpectedEdge{"async", "body", "async-body", true},
      ExpectedEdge{"trust", "body", "trust-body", true},
      ExpectedEdge{"closure-block", "body", "closure-body", true},
      ExpectedEdge{"closure-expr", "body", "closure-value", false},
      ExpectedEdge{"if", "condition", "condition", false},
      ExpectedEdge{"if", "then", "if-then", true},
      ExpectedEdge{"if", "else", "if-else", true},
      ExpectedEdge{"while", "scrutinee", "pattern-value", false},
      ExpectedEdge{"while", "body", "while-body", true},
      ExpectedEdge{"for", "iterable", "iterable", false},
      ExpectedEdge{"for", "body", "for-body", true},
      ExpectedEdge{"match", "scrutinee", "match-value", false},
      ExpectedEdge{"match", "guard0", "guard0", false},
      ExpectedEdge{"match", "arm0", "arm0", false},
      ExpectedEdge{"match", "arm1", "arm1", false},
      ExpectedEdge{"call", "arg0", "block-arg", false},
      ExpectedEdge{"block-arg", "body", "block-arg-body", true},
  };

  expect(graph.edges.size() == expectedEdges.size(),
         "control/body source topology should emit the complete role set");
  for (const auto &edge : graph.edges) {
    const auto expected = std::find_if(
        expectedEdges.begin(), expectedEdges.end(), [&](const auto &item) {
          return item.parent == edge.parent.value && item.role == edge.role;
        });
    expect(expected != expectedEdges.end(),
           "control/body source topology emitted an unexpected role");
    const auto *expressionChild = std::get_if<ExpressionId>(&edge.child);
    const auto *bodyChild = std::get_if<ExpressionBodyId>(&edge.child);
    expect(expected->body ? bodyChild != nullptr : expressionChild != nullptr,
           "control/body edge used the wrong typed child variant");
    expect(expected->child ==
               (expected->body ? bodyChild->value : expressionChild->value),
           "control/body edge did not preserve its source-span child ID");
  }
  expect(std::none_of(graph.nodes.begin(), graph.nodes.end(),
                      [](const auto &node) {
                        return node.id.value.find("placeholder") !=
                               std::string::npos;
                      }),
         "body topology must not manufacture block expression placeholders");

  const auto verification = verifyExpressionGraph(graph);
  expect(verification.expressionNodes == 19 &&
             verification.bodyNodes == 9 && verification.edges == 18 &&
             verification.danglingParents == 0 &&
             verification.danglingChildren == 0 && verification.accepted(),
         "control/body typed source topology should verify as one graph");
}

void testAppendIndividualGraphElements() {
  ExpressionGraph graph;
  appendExpressionGraph(
      graph, expression("owner", "match", ExpressionKind::Match, "match:move"));
  appendExpressionGraph(graph, body("owner", "body", "match", "arm"));
  appendExpressionGraph(graph, bodyEdge("owner", "match", "body", "body"));

  expect(graph.nodes.size() == 1 && graph.nodes.front().id.value == "match" &&
             graph.nodes.front().fact == "match:move",
         "appending an expression should preserve its fields");
  expect(graph.bodyNodes.size() == 1 &&
             graph.bodyNodes.front().id.value == "body" &&
             graph.bodyNodes.front().parent.value == "match" &&
             graph.bodyNodes.front().role == "arm",
         "appending a body should preserve its fields");
  expect(graph.edges.size() == 1 && graph.edges.front().parent.value == "match" &&
             std::get<ExpressionBodyId>(graph.edges.front().child).value ==
                 "body" &&
             graph.edges.front().role == "body",
         "appending an edge should preserve its fields and child variant");
}

void testAppendGraphByCopyAndMove() {
  ExpressionGraph destination;
  appendExpressionGraph(destination,
                        expression("owner", "seed", ExpressionKind::Unit,
                                   "unit"));

  ExpressionGraph copied;
  appendExpressionGraph(copied,
                        expression("owner", "copy", ExpressionKind::Name,
                                   "name:copy"));
  appendExpressionGraph(copied, body("owner", "copy-body", "copy", "body"));
  appendExpressionGraph(
      copied, expressionEdge("owner", "copy", "copy", "self-test"));

  appendExpressionGraph(destination,
                        static_cast<const ExpressionGraph &>(copied));
  expect(destination.nodes.size() == 2 &&
             destination.nodes[0].id.value == "seed" &&
             destination.nodes[1].id.value == "copy" &&
             destination.bodyNodes.front().id.value == "copy-body" &&
             destination.edges.front().role == "self-test",
         "copy append should preserve each vector and append order");
  expect(copied.nodes.size() == 1 && copied.bodyNodes.size() == 1 &&
             copied.edges.size() == 1,
         "copy append should leave the source unchanged");

  ExpressionGraph moved;
  appendExpressionGraph(
      moved, expression("owner", "moved", ExpressionKind::Match, "match:move"));
  appendExpressionGraph(moved,
                        body("owner", "moved-body", "moved", "body"));
  appendExpressionGraph(
      moved, bodyEdge("owner", "moved", "moved-body", "body"));

  appendExpressionGraph(destination, std::move(moved));
  expect(destination.nodes.size() == 3 &&
             destination.nodes.back().id.value == "moved" &&
             destination.nodes.back().fact == "match:move" &&
             destination.bodyNodes.back().id.value == "moved-body" &&
             std::get<ExpressionBodyId>(destination.edges.back().child).value ==
                 "moved-body",
         "move append should preserve values and append order");
}

void testOwnerScopedIdsDoNotCollide() {
  ExpressionGraph graph;
  appendExpressionGraph(
      graph, expression("first", "shared", ExpressionKind::Unit, "unit"));
  appendExpressionGraph(
      graph, expression("second", "shared", ExpressionKind::Unit, "unit"));
  appendExpressionGraph(graph, body("first", "body", "shared", "body"));
  appendExpressionGraph(graph, body("second", "body", "shared", "body"));

  const auto verification = verifyExpressionGraph(graph);
  expect(verification.expressionNodes == 2 && verification.bodyNodes == 2,
         "verification should count all owner-scoped nodes");
  expect(verification.nodeIdCollisions == 0,
         "equal IDs in distinct owners should not collide");
  expect(verification.accepted() && accepted(verification),
         "owner-isolated IDs should produce an accepted graph");
}

void testSameOwnerNodeIdCollisions() {
  ExpressionGraph duplicateExpressions;
  appendExpressionGraph(
      duplicateExpressions,
      expression("owner", "duplicate", ExpressionKind::Unit, "unit"));
  appendExpressionGraph(
      duplicateExpressions,
      expression("owner", "duplicate", ExpressionKind::Unit, "unit"));
  expect(verifyExpressionGraph(duplicateExpressions).nodeIdCollisions == 1,
         "duplicate expression IDs in one owner should collide");

  ExpressionGraph duplicateBodies;
  appendExpressionGraph(
      duplicateBodies,
      expression("owner", "parent", ExpressionKind::Block, "block"));
  appendExpressionGraph(duplicateBodies,
                        body("owner", "duplicate", "parent", "first"));
  appendExpressionGraph(duplicateBodies,
                        body("owner", "duplicate", "parent", "second"));
  expect(verifyExpressionGraph(duplicateBodies).nodeIdCollisions == 1,
         "duplicate body IDs in one owner should collide");

  ExpressionGraph expressionBodyCollision;
  appendExpressionGraph(
      expressionBodyCollision,
      expression("owner", "shared", ExpressionKind::Block, "block"));
  appendExpressionGraph(expressionBodyCollision,
                        body("owner", "shared", "shared", "body"));
  const auto verification = verifyExpressionGraph(expressionBodyCollision);
  expect(verification.nodeIdCollisions == 1,
         "expression and body IDs should share a collision namespace");
  expect(!verification.topologyAccepted() && !verification.accepted(),
         "ID collisions should reject graph topology");
}

void testDanglingParentsAndChildren() {
  ExpressionGraph graph;
  appendExpressionGraph(
      graph, expression("owner", "root", ExpressionKind::Block, "block"));
  appendExpressionGraph(graph,
                        body("owner", "orphan-body", "missing", "body"));
  appendExpressionGraph(
      graph, expressionEdge("owner", "missing", "root", "dangling-parent"));
  appendExpressionGraph(
      graph, expressionEdge("owner", "root", "missing-expr", "expr"));
  appendExpressionGraph(
      graph, bodyEdge("owner", "root", "missing-body", "body"));

  const auto verification = verifyExpressionGraph(graph);
  expect(verification.danglingParents == 2,
         "body parents and edge parents should both be checked");
  expect(verification.danglingChildren == 2,
         "expression and body edge children should both be checked");
  expect(!verification.topologyAccepted() && !verification.accepted(),
         "dangling graph references should reject topology");
}

ExpressionGraph assignmentGraph(bool includeValue, bool duplicateTarget) {
  ExpressionGraph graph;
  appendExpressionGraph(
      graph, expression("owner", "assign", ExpressionKind::Assignment,
                        "assignment:="));
  appendExpressionGraph(
      graph, expression("owner", "target", ExpressionKind::Name,
                        "name:target"));
  appendExpressionGraph(
      graph, expression("owner", "value", ExpressionKind::LiteralInt,
                        "int-literal:1"));
  appendExpressionGraph(
      graph, expressionEdge("owner", "assign", "target", "target"));
  if (duplicateTarget) {
    appendExpressionGraph(
        graph, expressionEdge("owner", "assign", "target", "target"));
  }
  if (includeValue) {
    appendExpressionGraph(
        graph, expressionEdge("owner", "assign", "value", "value"));
  }
  return graph;
}

void testAssignmentShapes() {
  const auto valid = verifyExpressionGraph(assignmentGraph(true, false));
  expect(valid.assignments == 1 && valid.malformedAssignments == 0,
         "one target and one value edge should form a valid assignment");
  expect(valid.assignmentShapesAccepted() && valid.accepted(),
         "a complete assignment should be accepted");

  const auto missing = verifyExpressionGraph(assignmentGraph(false, false));
  expect(missing.assignments == 1 && missing.malformedAssignments == 1,
         "an assignment missing its value edge should be malformed");
  expect(missing.topologyAccepted() && !missing.assignmentShapesAccepted() &&
             !missing.accepted(),
         "a missing assignment edge should fail only shape verification");

  const auto duplicate = verifyExpressionGraph(assignmentGraph(true, true));
  expect(duplicate.assignments == 1 && duplicate.malformedAssignments == 1,
         "a duplicate target edge should make an assignment malformed");
  expect(duplicate.topologyAccepted() &&
             !duplicate.assignmentShapesAccepted() && !duplicate.accepted(),
         "a duplicate assignment edge should fail only shape verification");
}

void testStatementKindClassification() {
  for (const auto &test : statementKindCases) {
    if (classifyStatementKind(test.text) != test.kind) {
      throw TestFailure("statement classification mismatch for '" +
                        std::string(test.text) + "'");
    }
    if (legacyStatementKind(test.kind) != test.legacy) {
      throw TestFailure("legacy statement name mismatch for '" +
                        std::string(test.text) + "'");
    }

    const std::string prefixed = "stmt." + std::string(test.text);
    if (classifyStatementKind(prefixed) != test.kind) {
      throw TestFailure("prefixed statement classification mismatch for '" +
                        prefixed + "'");
    }
  }

  expect(classifyStatementKind("assignment") == StatementKind::Assignment &&
             classifyStatementKind("stmt.assignment") ==
                 StatementKind::Assignment,
         "assignment aliases should classify as assignment statements");
  expect(classifyStatementKind("stmt.pattern-val") == StatementKind::Val &&
             classifyStatementKind("stmt.pattern-var") == StatementKind::Var,
         "destructuring binding nodes should retain binding kinds");
}

void testStatementBodyKindClassification() {
  for (const auto &test : statementBodyKindCases) {
    if (classifyStatementBodyKind(test.text) != test.kind) {
      throw TestFailure("statement body classification mismatch for '" +
                        std::string(test.text) + "'");
    }
    if (legacyStatementBodyKind(test.kind) != test.legacy) {
      throw TestFailure("legacy statement body name mismatch for '" +
                        std::string(test.text) + "'");
    }

    const std::string prefixed = "ast." + std::string(test.text);
    if (classifyStatementBodyKind(prefixed) != test.kind) {
      throw TestFailure(
          "prefixed statement body classification mismatch for '" + prefixed +
          "'");
    }
  }

  expect(classifyStatementBodyKind("function") ==
                 StatementBodyKind::Function &&
             classifyStatementBodyKind("control") ==
                 StatementBodyKind::Control,
         "bare statement body names should classify");
}

void testAppendIndividualStatementGraphElements() {
  StatementGraph graph;
  appendStatementGraph(
      graph, statement("owner", "assign", StatementKind::Assignment, 3,
                       ExpressionId{"value-expr"}, "item", "I32", "item",
                       "item.field", "+="));
  appendStatementGraph(
      graph, statementBody("owner", "function", StatementBodyKind::Function,
                           "function-body"));
  appendStatementGraph(
      graph, statementEdge("owner", "function", "assign", "statement"));

  expect(graph.nodes.size() == 1 &&
             graph.nodes.front().origin.owner == "owner" &&
             graph.nodes.front().id.value == "assign" &&
             graph.nodes.front().kind == StatementKind::Assignment &&
             graph.nodes.front().index == 3 &&
             graph.nodes.front().expression ==
                 std::optional<ExpressionId>{ExpressionId{"value-expr"}} &&
             graph.nodes.front().subject == "item" &&
             graph.nodes.front().type == "I32" &&
             graph.nodes.front().pattern == "item" &&
             graph.nodes.front().target == "item.field" &&
             graph.nodes.front().operation == "+=",
         "appending a statement should preserve every field");
  expect(graph.bodyNodes.size() == 1 &&
             graph.bodyNodes.front().id.value == "function" &&
             graph.bodyNodes.front().kind == StatementBodyKind::Function &&
             graph.bodyNodes.front().role == "function-body",
         "appending a statement body should preserve every field");
  expect(graph.edges.size() == 1 &&
             graph.edges.front().parent.value == "function" &&
             graph.edges.front().child.value == "assign" &&
             graph.edges.front().role == "statement",
         "appending a statement edge should preserve every field");
}

void testAppendStatementGraphByCopyAndMove() {
  StatementGraph destination;
  appendStatementGraph(
      destination,
      statement("owner", "seed", StatementKind::Expr, 0));

  StatementGraph copied;
  appendStatementGraph(
      copied, statement("owner", "copy", StatementKind::Return, 1,
                        ExpressionId{"copy-expr"}));
  appendStatementGraph(
      copied,
      statementBody("owner", "copy-body", StatementBodyKind::Block, "body"));
  appendStatementGraph(
      copied, statementEdge("owner", "copy-body", "copy", "statement"));

  appendStatementGraph(destination,
                       static_cast<const StatementGraph &>(copied));
  expect(destination.nodes.size() == 2 &&
             destination.nodes[0].id.value == "seed" &&
             destination.nodes[1].id.value == "copy" &&
             destination.bodyNodes.front().id.value == "copy-body" &&
             destination.edges.front().child.value == "copy",
         "statement graph copy append should preserve vectors and order");
  expect(copied.nodes.size() == 1 && copied.bodyNodes.size() == 1 &&
             copied.edges.size() == 1,
         "statement graph copy append should leave the source unchanged");

  StatementGraph moved;
  appendStatementGraph(
      moved, statement("owner", "moved", StatementKind::Break, 2));
  appendStatementGraph(
      moved, statementBody("owner", "moved-body",
                           StatementBodyKind::Control, "while-body"));
  appendStatementGraph(
      moved, statementEdge("owner", "moved-body", "moved", "statement"));

  appendStatementGraph(destination, std::move(moved));
  expect(destination.nodes.size() == 3 &&
             destination.nodes.back().id.value == "moved" &&
             destination.nodes.back().kind == StatementKind::Break &&
             destination.bodyNodes.back().id.value == "moved-body" &&
             destination.edges.back().parent.value == "moved-body",
         "statement graph move append should preserve vectors and order");
}

void testStatementOwnerIsolation() {
  StatementGraph graph;
  appendStatementGraph(
      graph, statement("first", "shared", StatementKind::Expr, 0));
  appendStatementGraph(
      graph, statement("second", "shared", StatementKind::Expr, 0));
  appendStatementGraph(
      graph,
      statementBody("first", "body", StatementBodyKind::Function, "body"));
  appendStatementGraph(
      graph,
      statementBody("second", "body", StatementBodyKind::Function, "body"));
  appendStatementGraph(graph,
                       statementEdge("first", "body", "shared", "statement"));
  appendStatementGraph(
      graph, statementEdge("second", "body", "shared", "statement"));

  const auto verification = verifyStatementGraph(graph);
  expect(verification.statementNodes == 2 && verification.bodyNodes == 2 &&
             verification.edges == 2,
         "statement verification should count all graph elements");
  expect(verification.nodeIdCollisions == 0 &&
             verification.duplicateStatementIndexes == 0,
         "equal IDs and indexes in distinct owners should remain isolated");
  expect(verification.accepted() && accepted(verification),
         "owner-isolated statement graphs should be accepted");
}

void testStatementNodeIdCollisions() {
  StatementGraph duplicateStatements;
  appendStatementGraph(
      duplicateStatements,
      statement("owner", "duplicate", StatementKind::Expr, 0));
  appendStatementGraph(
      duplicateStatements,
      statement("owner", "duplicate", StatementKind::Return, 1));
  expect(verifyStatementGraph(duplicateStatements).nodeIdCollisions == 1,
         "duplicate statement IDs in one owner should collide");

  StatementGraph duplicateBodies;
  appendStatementGraph(
      duplicateBodies,
      statementBody("owner", "duplicate", StatementBodyKind::Block, "first"));
  appendStatementGraph(
      duplicateBodies,
      statementBody("owner", "duplicate", StatementBodyKind::Control,
                    "second"));
  expect(verifyStatementGraph(duplicateBodies).nodeIdCollisions == 1,
         "duplicate statement body IDs in one owner should collide");

  StatementGraph statementBodyCollision;
  appendStatementGraph(
      statementBodyCollision,
      statement("owner", "shared", StatementKind::Expr, 0));
  appendStatementGraph(
      statementBodyCollision,
      statementBody("owner", "shared", StatementBodyKind::Block, "body"));
  const auto verification = verifyStatementGraph(statementBodyCollision);
  expect(verification.nodeIdCollisions == 1,
         "statement and body IDs should share a collision namespace");
  expect(!verification.topologyAccepted() && !verification.accepted(),
         "statement graph ID collisions should reject topology");
}

void testStatementDanglingEdges() {
  StatementGraph graph;
  appendStatementGraph(
      graph, statement("owner", "present", StatementKind::Expr, 0));
  appendStatementGraph(
      graph,
      statementBody("owner", "body", StatementBodyKind::Function, "body"));
  appendStatementGraph(
      graph, statementEdge("owner", "missing-body", "present", "statement"));
  appendStatementGraph(
      graph, statementEdge("owner", "body", "missing-statement", "statement"));

  const auto verification = verifyStatementGraph(graph);
  expect(verification.danglingParents == 1,
         "missing statement body parents should be reported");
  expect(verification.danglingChildren == 1,
         "missing statement children should be reported");
  expect(!verification.topologyAccepted() && !verification.accepted(),
         "dangling statement edges should reject topology");
}

void testStatementIndexesAreScopedToBody() {
  StatementGraph valid;
  appendStatementGraph(
      valid, statement("owner", "first-0", StatementKind::Expr, 0));
  appendStatementGraph(
      valid, statement("owner", "first-1", StatementKind::Return, 1));
  appendStatementGraph(
      valid, statement("owner", "second-0", StatementKind::Expr, 0));
  appendStatementGraph(
      valid,
      statementBody("owner", "first", StatementBodyKind::Function, "body"));
  appendStatementGraph(
      valid,
      statementBody("owner", "second", StatementBodyKind::Block, "body"));
  appendStatementGraph(
      valid, statementEdge("owner", "first", "first-0", "statement"));
  appendStatementGraph(
      valid, statementEdge("owner", "first", "first-1", "statement"));
  appendStatementGraph(
      valid, statementEdge("owner", "second", "second-0", "statement"));

  const auto validVerification = verifyStatementGraph(valid);
  expect(validVerification.duplicateStatementIndexes == 0 &&
             validVerification.statementIndexesAccepted() &&
             validVerification.accepted(),
         "the same index in different bodies should be accepted");

  StatementGraph duplicate;
  appendStatementGraph(
      duplicate, statement("owner", "left", StatementKind::Val, 4));
  appendStatementGraph(
      duplicate, statement("owner", "right", StatementKind::Var, 4));
  appendStatementGraph(
      duplicate,
      statementBody("owner", "body", StatementBodyKind::Block, "body"));
  appendStatementGraph(
      duplicate, statementEdge("owner", "body", "left", "statement"));
  appendStatementGraph(
      duplicate, statementEdge("owner", "body", "right", "statement"));

  const auto duplicateVerification = verifyStatementGraph(duplicate);
  expect(duplicateVerification.duplicateStatementIndexes == 1,
         "duplicate indexes in one body should be reported");
  expect(duplicateVerification.topologyAccepted() &&
             !duplicateVerification.statementIndexesAccepted() &&
             !duplicateVerification.accepted(),
         "duplicate indexes should fail only statement index verification");
}

void testDeclarationTypeAndPatternClassification() {
  for (const auto &test : declarationKindCases) {
    expect(classifyDeclarationKind(test.text) == test.kind,
           "declaration kind classification should cover V0.1 declarations");
    expect(legacyDeclarationKind(test.kind) == test.legacy,
           "declaration legacy kind should be stable");
    expect(classifyDeclarationKind("decl." + std::string(test.text)) ==
               test.kind,
           "prefixed declaration kinds should classify");
  }
  expect(classifyDeclarationKind("fn") == DeclarationKind::Function &&
             classifyDeclarationKind("type") == DeclarationKind::TypeAlias &&
             classifyDeclarationKind("extern-block") ==
                 DeclarationKind::Extern &&
             classifyDeclarationKind("variant") ==
                 DeclarationKind::EnumVariant &&
             classifyDeclarationKind("variant-payload") ==
                 DeclarationKind::EnumVariantPayload &&
             classifyDeclarationKind("variant-field") ==
                 DeclarationKind::EnumVariantField &&
             classifyDeclarationKind("param") ==
                 DeclarationKind::ValueParameter &&
             classifyDeclarationKind("receiver") ==
                 DeclarationKind::ReceiverParameter &&
             classifyDeclarationKind("generic-param") ==
                 DeclarationKind::TypeGenericParameter,
         "declaration grammar aliases should classify");

  for (const auto &test : typeKindCases) {
    expect(classifyTypeKind(test.text) == test.kind,
           "type kind classification should cover V0.1 types");
    expect(legacyTypeKind(test.kind) == test.legacy,
           "type legacy kind should be stable");
    expect(classifyTypeKind("type." + std::string(test.text)) == test.kind,
           "prefixed type kinds should classify");
  }
  expect(classifyTypeKind("ref") == TypeKind::Reference,
         "ref should classify as a reference type");

  for (const auto &test : patternKindCases) {
    expect(classifyPatternKind(test.text) == test.kind,
           "pattern kind classification should cover V0.1 patterns");
    expect(legacyPatternKind(test.kind) == test.legacy,
           "pattern legacy kind should be stable");
    expect(classifyPatternKind("pattern." + std::string(test.text)) ==
               test.kind,
           "prefixed pattern kinds should classify");
  }
}

TypeGraph completeTypeGraph(std::string ownerName) {
  TypeGraph graph;
  appendTypeGraph(graph,
                  typeNode(ownerName, "path", TypeKind::Path, "core::Option"));
  appendTypeGraph(graph,
                  typeNode(ownerName, "generic", TypeKind::Generic, "T"));
  appendTypeGraph(graph, typeNode(ownerName, "tuple", TypeKind::Tuple));
  appendTypeGraph(graph,
                  typeNode(ownerName, "array", TypeKind::Array, {}, 4));
  appendTypeGraph(graph, typeNode(ownerName, "reference", TypeKind::Reference,
                                 {}, std::nullopt, true));
  appendTypeGraph(graph, typeNode(ownerName, "self", TypeKind::Self));
  appendTypeGraph(graph, typeNode(ownerName, "unit", TypeKind::Unit));
  appendTypeGraph(
      graph, typeEdge(ownerName, "path", "generic", "argument", 0));
  appendTypeGraph(graph,
                  typeEdge(ownerName, "tuple", "path", "element", 0));
  appendTypeGraph(graph,
                  typeEdge(ownerName, "tuple", "unit", "element", 1));
  appendTypeGraph(graph,
                  typeEdge(ownerName, "array", "path", "element", 0));
  appendTypeGraph(graph, typeEdge(ownerName, "reference", "array", "referent",
                                 0));
  return graph;
}

PatternGraph completePatternGraph(std::string ownerName) {
  PatternGraph graph;
  appendPatternGraph(
      graph, patternNode(ownerName, "wildcard", PatternKind::Wildcard));
  appendPatternGraph(
      graph, patternNode(ownerName, "binding", PatternKind::Binding, "value"));
  appendPatternGraph(graph, patternNode(ownerName, "literal",
                                        PatternKind::Literal, {}, "42"));
  appendPatternGraph(graph,
                     patternNode(ownerName, "tuple", PatternKind::Tuple));
  appendPatternGraph(graph, patternNode(ownerName, "struct", PatternKind::Struct,
                                        "Point"));
  appendPatternGraph(graph, patternNode(ownerName, "variant",
                                        PatternKind::Variant, "Maybe::Some"));
  appendPatternGraph(graph, patternNode(ownerName, "range", PatternKind::Range,
                                        {}, "0", "9", true));
  appendPatternGraph(graph, patternNode(ownerName, "or", PatternKind::Or));
  appendPatternGraph(
      graph, patternEdge(ownerName, "tuple", "wildcard", "element", 0));
  appendPatternGraph(
      graph, patternEdge(ownerName, "tuple", "binding", "element", 1));
  appendPatternGraph(
      graph, patternEdge(ownerName, "struct", "binding", "field", 0));
  appendPatternGraph(
      graph, patternEdge(ownerName, "variant", "literal", "payload", 0));
  appendPatternGraph(
      graph, patternEdge(ownerName, "or", "range", "alternative", 0));
  appendPatternGraph(
      graph, patternEdge(ownerName, "or", "variant", "alternative", 1));
  return graph;
}

DeclarationGraph completeDeclarationGraph(std::string ownerName) {
  DeclarationGraph graph;
  appendDeclarationGraph(graph, declaration(ownerName, "module",
                                             DeclarationKind::Module, "sample"));
  appendDeclarationGraph(graph, declaration(ownerName, "import",
                                             DeclarationKind::Import,
                                             "core::prelude"));
  appendDeclarationGraph(
      graph, declaration(ownerName, "const", DeclarationKind::Const, "LIMIT",
                         TypeId{"path"}, PatternId{"binding"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "static", DeclarationKind::Static,
                         "COUNTER", TypeId{"path"}));
  appendDeclarationGraph(graph, declaration(ownerName, "enum",
                                             DeclarationKind::Enum, "Maybe"));
  appendDeclarationGraph(graph, declaration(ownerName, "struct",
                                             DeclarationKind::Struct, "Point"));
  appendDeclarationGraph(
      graph, declaration(ownerName, "interface", DeclarationKind::Interface,
                         "Display"));
  appendDeclarationGraph(graph, declaration(ownerName, "impl",
                                             DeclarationKind::Impl,
                                             "Display for Point"));
  appendDeclarationGraph(
      graph, declaration(ownerName, "function", DeclarationKind::Function,
                         "main", TypeId{"unit"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "alias", DeclarationKind::TypeAlias,
                         "Items", TypeId{"array"}));
  appendDeclarationGraph(graph, declaration(ownerName, "extern",
                                             DeclarationKind::Extern, "C"));
  appendDeclarationGraph(
      graph, declaration(ownerName, "variant", DeclarationKind::EnumVariant,
                         "Maybe.Some"));
  appendDeclarationGraph(
      graph, declaration(ownerName, "variant-payload",
                         DeclarationKind::EnumVariantPayload, "Maybe.Some.0",
                         TypeId{"generic"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "variant-field",
                         DeclarationKind::EnumVariantField,
                         "Maybe.Some.value", TypeId{"generic"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "struct-field",
                         DeclarationKind::StructField, "Point.x",
                         TypeId{"path"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "interface-field",
                         DeclarationKind::InterfaceField, "Display.prefix",
                         TypeId{"path"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "interface-method",
                         DeclarationKind::InterfaceMethod, "Display.display",
                         TypeId{"unit"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "impl-method", DeclarationKind::ImplMethod,
                         "Point.display", TypeId{"unit"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "impl-const", DeclarationKind::ImplConst,
                         "Point.PREFIX", TypeId{"path"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "destroy", DeclarationKind::Destroy,
                         "Point.destroy"));
  appendDeclarationGraph(
      graph, declaration(ownerName, "value-parameter",
                         DeclarationKind::ValueParameter, "main.value",
                         TypeId{"path"}, PatternId{"binding"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "receiver-parameter",
                         DeclarationKind::ReceiverParameter,
                         "Display.display.self", TypeId{"self"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "type-generic-parameter",
                         DeclarationKind::TypeGenericParameter, "Maybe.T",
                         TypeId{"path"}));
  appendDeclarationGraph(
      graph, declaration(ownerName, "const-generic-parameter",
                         DeclarationKind::ConstGenericParameter, "Point.N",
                         TypeId{"path"}));

  constexpr std::array<std::string_view, 10> children{
      "import", "const", "static", "enum", "struct",
      "interface", "impl", "function", "alias", "extern"};
  for (std::size_t index = 0; index < children.size(); ++index) {
    appendDeclarationGraph(
        graph, declarationEdge(ownerName, "module", std::string(children[index]),
                               "item", index));
  }
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "enum", "variant", "variant", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "variant", "variant-payload",
                             "payload", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "variant", "variant-field", "field",
                             0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "struct", "struct-field", "field",
                             0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "interface", "interface-field",
                             "field", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "interface", "interface-method",
                             "method", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "impl", "impl-method", "method", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "impl", "impl-const", "const", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "impl", "destroy", "destroy", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "function", "value-parameter",
                             "parameter", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "interface-method",
                             "receiver-parameter", "parameter", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "enum", "type-generic-parameter",
                             "generic-parameter", 0));
  appendDeclarationGraph(
      graph, declarationEdge(ownerName, "struct", "const-generic-parameter",
                             "generic-parameter", 0));
  return graph;
}

void testCompleteDeclarationTypeAndPatternGraphs() {
  auto declarations = completeDeclarationGraph("owner");
  auto types = completeTypeGraph("owner");
  auto patterns = completePatternGraph("owner");
  StatementGraph statements;
  appendStatementGraph(
      statements,
      statement("owner", "typed-binding", StatementKind::Val, 0,
                std::nullopt, "value", "I32", "value"));
  statements.nodes.back().typeId = TypeId{"path"};
  statements.nodes.back().patternId = PatternId{"binding"};
  appendStatementGraph(
      statements,
      statementBody("owner", "function-body", StatementBodyKind::Function,
                    "body"));
  appendStatementGraph(
      statements,
      statementEdge("owner", "function-body", "typed-binding", "statement"));

  const auto verification =
      verifyTypedAstGraphs(declarations, types, patterns, statements);
  std::array<std::size_t,
             static_cast<std::size_t>(DeclarationKind::ConstGenericParameter) +
                 1>
      declarationKindCounts{};
  for (const auto &node : declarations.nodes)
    ++declarationKindCounts[static_cast<std::size_t>(node.kind)];
  expect(declarationKindCounts[static_cast<std::size_t>(
             DeclarationKind::Unknown)] == 0,
         "the complete declaration graph should not contain unknown entities");
  for (std::size_t kind = 1; kind < declarationKindCounts.size(); ++kind) {
    expect(declarationKindCounts[kind] == 1,
           "the complete declaration graph should contain every concrete "
           "DeclarationKind exactly once");
  }
  expect(verification.declarations.declarationNodes == 24 &&
             verification.declarations.edges == 23,
         "complete declaration graph should cover every V0.1 declaration and "
         "nested declaration entity");
  expect(verification.types.typeNodes == 7 && verification.types.edges == 5,
         "complete type graph should cover every V0.1 type shape");
  expect(verification.patterns.patternNodes == 8 &&
             verification.patterns.edges == 6,
         "complete pattern graph should cover every V0.1 pattern shape");
  expect(verification.statements.statementNodes == 1 &&
             verification.danglingStatementTypes == 0 &&
             verification.danglingStatementPatterns == 0,
         "typed statement references should resolve through the shared AST "
         "type and pattern graphs");
  expect(verification.accepted() && accepted(verification),
         "complete declaration/type/pattern graphs should verify together");
}

void testTypedGraphAppendCopyAndMove() {
  DeclarationGraph declarations;
  appendDeclarationGraph(
      declarations,
      declaration("owner", "module", DeclarationKind::Module, "sample"));
  DeclarationGraph declarationSource;
  appendDeclarationGraph(
      declarationSource,
      declaration("owner", "function", DeclarationKind::Function, "main"));
  appendDeclarationGraph(
      declarationSource,
      declarationEdge("owner", "module", "function", "item", 0));
  appendDeclarationGraph(declarations,
                         static_cast<const DeclarationGraph &>(declarationSource));
  expect(declarations.nodes.size() == 2 && declarations.edges.size() == 1 &&
             declarationSource.nodes.size() == 1,
         "declaration graph copy append should preserve source and order");

  TypeGraph types;
  appendTypeGraph(types, typeNode("owner", "unit", TypeKind::Unit));
  TypeGraph movedTypes;
  appendTypeGraph(movedTypes,
                  typeNode("owner", "generic", TypeKind::Generic, "T"));
  appendTypeGraph(types, std::move(movedTypes));
  expect(types.nodes.size() == 2 && types.nodes.back().id.value == "generic",
         "type graph move append should preserve values and order");

  PatternGraph patterns;
  appendPatternGraph(
      patterns, patternNode("owner", "wildcard", PatternKind::Wildcard));
  PatternGraph copiedPatterns;
  appendPatternGraph(
      copiedPatterns,
      patternNode("owner", "binding", PatternKind::Binding, "value"));
  appendPatternGraph(patterns,
                     static_cast<const PatternGraph &>(copiedPatterns));
  expect(patterns.nodes.size() == 2 && copiedPatterns.nodes.size() == 1,
         "pattern graph copy append should preserve source and order");
}

void testTypedGraphOwnerScopedStableIds() {
  DeclarationGraph declarations;
  TypeGraph types;
  PatternGraph patterns;
  for (const std::string ownerName : {"first", "second"}) {
    appendDeclarationGraph(
        declarations,
        declaration(ownerName, "shared", DeclarationKind::Const, "VALUE",
                    TypeId{"shared"}, PatternId{"shared"}));
    appendTypeGraph(types,
                    typeNode(ownerName, "shared", TypeKind::Path, "I32"));
    appendPatternGraph(patterns, patternNode(ownerName, "shared",
                                            PatternKind::Binding, "value"));
  }
  const auto verification = verifyTypedAstGraphs(declarations, types, patterns);
  expect(verification.declarations.nodeIdCollisions == 0 &&
             verification.types.nodeIdCollisions == 0 &&
             verification.patterns.nodeIdCollisions == 0,
         "equal stable IDs in distinct owners should not collide");
  expect(verification.accepted(),
         "cross-graph references should resolve in their owner scope");
}

void testTypedGraphTopologyFailures() {
  DeclarationGraph declarations;
  appendDeclarationGraph(
      declarations,
      declaration("owner", "duplicate", DeclarationKind::Module, "one"));
  appendDeclarationGraph(
      declarations,
      declaration("owner", "duplicate", DeclarationKind::Module, "two"));
  appendDeclarationGraph(
      declarations,
      declaration("owner", "child", DeclarationKind::Function, "child"));
  appendDeclarationGraph(
      declarations,
      declarationEdge("owner", "missing", "child", "item", 0));
  appendDeclarationGraph(
      declarations,
      declarationEdge("owner", "duplicate", "missing", "item", 0));
  appendDeclarationGraph(
      declarations,
      declarationEdge("owner", "duplicate", "child", "item", 0));
  const auto declarationVerification = verifyDeclarationGraph(declarations);
  expect(declarationVerification.nodeIdCollisions == 1 &&
             declarationVerification.danglingParents == 1 &&
             declarationVerification.danglingChildren == 1 &&
             declarationVerification.duplicateChildIndexes == 1,
         "declaration verifier should report collisions, dangling edges, and slots");

  TypeGraph types;
  appendTypeGraph(types, typeNode("owner", "path", TypeKind::Path, "Box"));
  appendTypeGraph(types,
                  typeNode("owner", "generic", TypeKind::Generic, "T"));
  appendTypeGraph(types,
                  typeEdge("owner", "missing", "generic", "argument", 0));
  appendTypeGraph(types,
                  typeEdge("owner", "path", "missing", "argument", 0));
  appendTypeGraph(types,
                  typeEdge("owner", "path", "generic", "argument", 0));
  const auto typeVerification = verifyTypeGraph(types);
  expect(typeVerification.danglingParents == 1 &&
             typeVerification.danglingChildren == 1 &&
             typeVerification.duplicateChildIndexes == 1,
         "type verifier should report dangling edges and duplicate slots");

  PatternGraph patterns;
  appendPatternGraph(patterns,
                     patternNode("owner", "tuple", PatternKind::Tuple));
  appendPatternGraph(patterns, patternNode("owner", "binding",
                                          PatternKind::Binding, "value"));
  appendPatternGraph(patterns,
                     patternEdge("owner", "missing", "binding", "element", 0));
  appendPatternGraph(patterns,
                     patternEdge("owner", "tuple", "missing", "element", 0));
  appendPatternGraph(patterns,
                     patternEdge("owner", "tuple", "binding", "element", 0));
  const auto patternVerification = verifyPatternGraph(patterns);
  expect(patternVerification.danglingParents == 1 &&
             patternVerification.danglingChildren == 1 &&
             patternVerification.duplicateChildIndexes == 1,
         "pattern verifier should report dangling edges and duplicate slots");
}

void testTypedGraphShapeFailures() {
  DeclarationGraph declarations;
  appendDeclarationGraph(
      declarations,
      declaration("owner", "", DeclarationKind::Unknown, ""));
  const auto declarationVerification = verifyDeclarationGraph(declarations);
  expect(declarationVerification.malformedNodes == 1 &&
             !declarationVerification.shapesAccepted(),
         "unknown declarations with empty stable fields should be malformed");

  TypeGraph types;
  appendTypeGraph(types, typeNode("owner", "array", TypeKind::Array));
  appendTypeGraph(types,
                  typeNode("owner", "reference", TypeKind::Reference));
  appendTypeGraph(types,
                  typeNode("owner", "generic", TypeKind::Generic, ""));
  const auto typeVerification = verifyTypeGraph(types);
  expect(typeVerification.malformedNodes == 3 &&
             !typeVerification.shapesAccepted(),
         "array, reference, and generic type invariants should be enforced");

  PatternGraph patterns;
  appendPatternGraph(patterns,
                     patternNode("owner", "binding", PatternKind::Binding));
  appendPatternGraph(patterns,
                     patternNode("owner", "range", PatternKind::Range, {}, "0"));
  appendPatternGraph(patterns,
                     patternNode("owner", "or", PatternKind::Or));
  const auto patternVerification = verifyPatternGraph(patterns);
  expect(patternVerification.malformedNodes == 3 &&
             !patternVerification.shapesAccepted(),
         "binding, range, and or-pattern invariants should be enforced");
}

void testTypedGraphCrossReferences() {
  DeclarationGraph declarations;
  appendDeclarationGraph(
      declarations,
      declaration("owner", "const", DeclarationKind::Const, "VALUE",
                  TypeId{"missing-type"}, PatternId{"missing-pattern"}));
  StatementGraph statements;
  appendStatementGraph(
      statements,
      statement("owner", "binding", StatementKind::Val, 0, std::nullopt,
                "value", "Missing", "Missing(value)"));
  statements.nodes.back().typeId = TypeId{"missing-statement-type"};
  statements.nodes.back().patternId = PatternId{"missing-statement-pattern"};

  const auto verification = verifyTypedAstGraphs(
      declarations, TypeGraph{}, PatternGraph{}, statements);
  expect(verification.declarations.accepted() &&
             verification.statements.accepted() &&
             verification.types.accepted() && verification.patterns.accepted(),
         "each standalone graph should remain structurally valid");
  expect(verification.danglingDeclarationTypes == 1 &&
             verification.danglingDeclarationPatterns == 1 &&
             verification.danglingStatementTypes == 1 &&
             verification.danglingStatementPatterns == 1 &&
             !verification.accepted() && !accepted(verification),
         "joint verification should reject every declaration and statement "
         "cross-graph reference error");
}

void testTypedGraphStrongRelations() {
  constexpr std::array<std::string_view, 8> declarationTypeRoles{
      "return",          "impl-interface", "impl-target", "interface-parent",
      "marker",          "bound",          "field",       "param",
  };

  DeclarationGraph declarations;
  appendDeclarationGraph(
      declarations,
      declaration("owner", "function", DeclarationKind::Function, "compute",
                  TypeId{"type-return"}));
  TypeGraph types;
  for (std::size_t index = 0; index < declarationTypeRoles.size(); ++index) {
    const std::string typeId = "type-" + std::to_string(index);
    appendTypeGraph(types,
                    typeNode("owner", typeId, TypeKind::Path, "I32"));
    appendDeclarationGraph(
        declarations,
        declarationTypeEdge("owner", "function", typeId,
                            std::string(declarationTypeRoles[index]), 0));
  }
  appendTypeGraph(types,
                  typeNode("owner", "type-return", TypeKind::Path, "I32"));

  StatementGraph statements;
  appendStatementGraph(
      statements,
      statement("owner", "control", StatementKind::If, 0,
                ExpressionId{"condition"}));
  appendStatementGraph(
      statements,
      statementBody("owner", "then-body", StatementBodyKind::Control,
                    "then"));
  appendStatementGraph(
      statements,
      statementBody("owner", "else-body", StatementBodyKind::Control,
                    "else"));

  ExpressionGraph expressions;
  constexpr std::array<std::string_view, 5> statementExpressionRoles{
      "condition", "initializer", "iterable", "scrutinee", "guard"};
  for (std::size_t index = 0; index < statementExpressionRoles.size();
       ++index) {
    const std::string expressionId =
        index == 0 ? "condition" : "expression-" + std::to_string(index);
    appendExpressionGraph(
        expressions,
        expression("owner", expressionId, ExpressionKind::Name,
                   "name:value"));
    appendStatementGraph(
        statements,
        statementExpressionEdge("owner", "control", expressionId,
                                std::string(statementExpressionRoles[index]),
                                0));
  }
  appendStatementGraph(
      statements,
      statementBodyEdge("owner", "control", "then-body", "then", 0));
  appendStatementGraph(
      statements,
      statementBodyEdge("owner", "control", "else-body", "else", 0));

  const auto verification = verifyTypedAstGraphs(
      declarations, types, PatternGraph{}, statements, expressions);
  expect(declarations.typeEdges.size() == declarationTypeRoles.size() &&
             statements.expressionEdges.size() ==
                 statementExpressionRoles.size() &&
             statements.bodyEdges.size() == 2,
         "strong typed AST relations should retain every role and index");
  expect(verification.expressions.expressionNodes ==
                 statementExpressionRoles.size() &&
             verification.danglingDeclarationTypeEdges == 0 &&
             verification.danglingStatementExpressions == 0 &&
             verification.danglingStatementBodies == 0 &&
             verification.duplicateDeclarationTypeRoleIndexes == 0 &&
             verification.duplicateStatementExpressionRoleIndexes == 0 &&
             verification.duplicateStatementBodyRoleIndexes == 0 &&
             verification.accepted(),
         "all declaration type and statement control relations should verify");

  const auto compatibility =
      verifyTypedAstGraphs(declarations, types, PatternGraph{}, statements);
  expect(compatibility.danglingStatementExpressions == 0 &&
             compatibility.accepted(),
         "the legacy verifier overload should remain usable without an "
         "expression graph");

  DeclarationGraph invalidDeclarations;
  appendDeclarationGraph(
      invalidDeclarations,
      declaration("owner", "declaration", DeclarationKind::Function,
                  "invalid"));
  TypeGraph invalidTypes;
  appendTypeGraph(invalidTypes,
                  typeNode("owner", "type", TypeKind::Path, "I32"));
  appendDeclarationGraph(
      invalidDeclarations,
      declarationTypeEdge("owner", "missing", "type", "return", 0));
  appendDeclarationGraph(
      invalidDeclarations,
      declarationTypeEdge("owner", "declaration", "missing", "return", 1));
  appendDeclarationGraph(
      invalidDeclarations,
      declarationTypeEdge("owner", "declaration", "type", "return", 0));
  appendDeclarationGraph(
      invalidDeclarations,
      declarationTypeEdge("owner", "declaration", "type", "return", 0));

  StatementGraph invalidStatements;
  appendStatementGraph(
      invalidStatements,
      statement("owner", "statement", StatementKind::If, 0,
                ExpressionId{"missing-legacy"}));
  appendStatementGraph(
      invalidStatements,
      statementBody("owner", "body", StatementBodyKind::Control, "then"));
  appendStatementGraph(
      invalidStatements,
      statementExpressionEdge("owner", "missing", "expression", "condition",
                              1));
  appendStatementGraph(
      invalidStatements,
      statementExpressionEdge("owner", "statement", "missing", "condition",
                              1));
  appendStatementGraph(
      invalidStatements,
      statementExpressionEdge("owner", "statement", "expression",
                              "condition", 0));
  appendStatementGraph(
      invalidStatements,
      statementExpressionEdge("owner", "statement", "expression",
                              "condition", 0));
  appendStatementGraph(
      invalidStatements,
      statementBodyEdge("owner", "missing", "body", "then", 1));
  appendStatementGraph(
      invalidStatements,
      statementBodyEdge("owner", "statement", "missing", "then", 1));
  appendStatementGraph(
      invalidStatements,
      statementBodyEdge("owner", "statement", "body", "then", 0));
  appendStatementGraph(
      invalidStatements,
      statementBodyEdge("owner", "statement", "body", "then", 0));

  ExpressionGraph invalidExpressions;
  appendExpressionGraph(
      invalidExpressions,
      expression("owner", "expression", ExpressionKind::Name, "name:value"));
  const auto invalid = verifyTypedAstGraphs(
      invalidDeclarations, invalidTypes, PatternGraph{}, invalidStatements,
      invalidExpressions);
  expect(invalid.danglingDeclarationTypeEdges == 2 &&
             invalid.danglingStatementExpressions == 3 &&
             invalid.danglingStatementBodies == 2,
         "joint verification should count each dangling strong relation");
  expect(invalid.duplicateDeclarationTypeRoleIndexes == 1 &&
             invalid.duplicateStatementExpressionRoleIndexes == 1 &&
             invalid.duplicateStatementBodyRoleIndexes == 1 &&
             !invalid.accepted(),
         "joint verification should reject duplicate role/index slots");
}

void testForAndMatchControlRelations() {
  ExpressionGraph expressions;
  for (const auto &[id, kind, fact] :
       std::array<std::tuple<std::string_view, ExpressionKind,
                             std::string_view>, 9>{
           {{"for-expression", ExpressionKind::For, "for-expr"},
            {"iterable", ExpressionKind::Name, "name:items"},
            {"match-expression", ExpressionKind::Match, "match"},
            {"scrutinee", ExpressionKind::Name, "name:value"},
            {"guard", ExpressionKind::Compare, "compare:>"},
            {"arm-body-0", ExpressionKind::LiteralInt, "int-literal:1"},
            {"arm-body-1", ExpressionKind::LiteralInt, "int-literal:0"},
            {"statement-scrutinee", ExpressionKind::Name, "name:state"},
            {"statement-arm-body", ExpressionKind::Name, "name:result"}}}) {
    appendExpressionGraph(
        expressions,
        expression("owner", std::string(id), kind, std::string(fact)));
  }
  appendExpressionGraph(
      expressions,
      body("owner", "for-expression-body", "for-expression", "body"));

  StatementGraph statements;
  appendStatementGraph(
      statements,
      statement("owner", "for-statement", StatementKind::For, 0));
  appendStatementGraph(
      statements,
      statement("owner", "match-statement", StatementKind::Match, 1));
  appendStatementGraph(
      statements,
      statementBody("owner", "for-statement-body",
                    StatementBodyKind::Control, "body"));
  appendStatementGraph(
      statements,
      statementBody("owner", "statement-arm-block",
                    StatementBodyKind::Control, "body"));

  PatternGraph patterns;
  for (const std::string id : {"for-pattern", "arm-pattern-0",
                               "arm-pattern-1", "statement-for-pattern",
                               "statement-arm-pattern"}) {
    appendPatternGraph(
        patterns, patternNode("owner", id, PatternKind::Binding, id));
  }

  ControlGraph controls;
  appendControlGraph(
      controls,
      ForControlRelation{
          origin("owner"), ControlId{ExpressionId{"for-expression"}},
          ExpressionId{"iterable"}, PatternId{"for-pattern"},
          ControlBodyId{ExpressionBodyId{"for-expression-body"}}});
  appendControlGraph(
      controls,
      ForControlRelation{
          origin("owner"), ControlId{StatementId{"for-statement"}},
          ExpressionId{"iterable"}, PatternId{"statement-for-pattern"},
          ControlBodyId{StatementBodyId{"for-statement-body"}}});
  appendControlGraph(
      controls,
      MatchControlRelation{
          origin("owner"), ControlId{ExpressionId{"match-expression"}},
          ExpressionId{"scrutinee"}});
  appendControlGraph(
      controls,
      MatchControlRelation{
          origin("owner"), ControlId{StatementId{"match-statement"}},
          ExpressionId{"statement-scrutinee"}});

  MatchArmRelation firstArm{
      origin("owner"), MatchArmId{"expression-arm-0"},
      ControlId{ExpressionId{"match-expression"}}, 0,
      PatternId{"arm-pattern-0"}, ExpressionId{"guard"},
      ControlBodyId{ExpressionId{"arm-body-0"}}};
  firstArm.armRole.index = 0;
  appendControlGraph(controls, std::move(firstArm));
  MatchArmRelation secondArm{
      origin("owner"), MatchArmId{"expression-arm-1"},
      ControlId{ExpressionId{"match-expression"}}, 1,
      PatternId{"arm-pattern-1"}, std::nullopt,
      ControlBodyId{ExpressionId{"arm-body-1"}}};
  secondArm.armRole.index = 1;
  appendControlGraph(controls, std::move(secondArm));
  MatchArmRelation statementArm{
      origin("owner"), MatchArmId{"statement-arm-0"},
      ControlId{StatementId{"match-statement"}}, 0,
      PatternId{"statement-arm-pattern"}, std::nullopt,
      ControlBodyId{StatementBodyId{"statement-arm-block"}}};
  statementArm.armRole.index = 0;
  appendControlGraph(controls, std::move(statementArm));

  const auto verification = verifyTypedAstGraphs(
      DeclarationGraph{}, TypeGraph{}, patterns, statements, expressions,
      controls);
  expect(controls.forRelations.size() == 2 &&
             controls.matchRelations.size() == 2 &&
             controls.matchArms.size() == 3,
         "for and match should retain every explicit control relation");
  expect(std::get<ExpressionId>(controls.forRelations[0].iterator).value ==
                 "for-expression" &&
             controls.forRelations[0].iterable.value == "iterable" &&
             controls.forRelations[0].pattern.value == "for-pattern" &&
             std::get<ExpressionBodyId>(controls.forRelations[0].body).value ==
                 "for-expression-body" &&
             controls.forRelations[0].iterableRole.kind ==
                 AstChildRoleKind::Iterable &&
             controls.forRelations[0].patternRole.kind ==
                 AstChildRoleKind::Pattern &&
             controls.forRelations[0].bodyRole.kind == AstChildRoleKind::Body,
         "for should expose iterator, iterable, pattern, body, and child roles");
  expect(controls.matchArms[0].index == 0 &&
             controls.matchArms[1].index == 1 &&
             controls.matchArms[0].guard.has_value() &&
             !controls.matchArms[1].guard.has_value() &&
             controls.matchArms[0].pattern.value == "arm-pattern-0" &&
             controls.matchArms[0].armRole.index == 0 &&
             controls.matchArms[1].armRole.index == 1,
         "match should expose ordered arms with pattern, optional guard, and body");
  expect(verification.controls.accepted() && verification.accepted(),
         "complete for and match relations should verify without text facts");
}

void testControlRelationVerifierFailures() {
  ExpressionGraph expressions;
  appendExpressionGraph(
      expressions,
      expression("owner", "for", ExpressionKind::For, "for-expr"));
  appendExpressionGraph(
      expressions,
      expression("owner", "match", ExpressionKind::Match, "match"));
  appendExpressionGraph(
      expressions,
      expression("owner", "present", ExpressionKind::Name, "name:value"));
  PatternGraph patterns;
  appendPatternGraph(
      patterns,
      patternNode("owner", "present", PatternKind::Binding, "value"));

  ControlGraph controls;
  ForControlRelation invalidFor{
      origin("owner"), ControlId{ExpressionId{"missing-control"}},
      ExpressionId{"missing-expression"}, PatternId{"missing-pattern"},
      ControlBodyId{ExpressionBodyId{"missing-body"}}};
  invalidFor.bodyRole.kind = AstChildRoleKind::Unknown;
  appendControlGraph(controls, invalidFor);
  appendControlGraph(controls, invalidFor);

  MatchControlRelation invalidMatch{
      origin("owner"), ControlId{ExpressionId{"match"}},
      ExpressionId{"missing-scrutinee"}};
  appendControlGraph(controls, invalidMatch);
  appendControlGraph(controls, invalidMatch);

  MatchArmRelation duplicateArm{
      origin("owner"), MatchArmId{"duplicate-arm"},
      ControlId{ExpressionId{"match"}}, 0, PatternId{"missing-pattern"},
      ExpressionId{"missing-guard"},
      ControlBodyId{ExpressionId{"missing-arm-body"}}};
  duplicateArm.armRole.index = 0;
  appendControlGraph(controls, duplicateArm);
  appendControlGraph(controls, duplicateArm);
  MatchArmRelation orphanArm{
      origin("owner"), MatchArmId{"orphan-arm"},
      ControlId{ExpressionId{"for"}}, 0, PatternId{"present"}, std::nullopt,
      ControlBodyId{ExpressionId{"present"}}};
  orphanArm.armRole.index = 0;
  appendControlGraph(controls, orphanArm);

  const auto verification =
      verifyControlGraph(controls, expressions, StatementGraph{}, patterns);
  expect(verification.danglingControls == 2 &&
             verification.danglingExpressions >= 4 &&
             verification.danglingPatterns >= 3 &&
             verification.danglingBodies >= 4 &&
             verification.danglingMatchParents == 1,
         "control verifier should report every dangling relation class");
  expect(verification.duplicateForControls == 1 &&
             verification.duplicateMatchControls == 1 &&
             verification.duplicateMatchArmIds == 1 &&
             verification.duplicateMatchArmIndexes == 1,
         "control verifier should reject duplicate controls and arm slots");
  expect(verification.malformedRelations == 2 && !verification.accepted(),
         "control verifier should reject malformed child roles");
  expect(verification.missingForRelations == 1 &&
             verification.missingMatchRelations == 0 &&
             verification.missingMatchArmRelations == 0,
         "control verifier should require contracts for every typed control");
}

void testTypedSourceGraphCoverageAndTopology() {
  constexpr std::array sourceKinds{
      SourceKind::AccessExpression,   SourceKind::Attribute,
      SourceKind::AttributeArgument,  SourceKind::Block,
      SourceKind::CastExpression,     SourceKind::ClosureParameter,
      SourceKind::File,               SourceKind::GenericArgument,
      SourceKind::ImportItem,         SourceKind::ImportPath,
      SourceKind::InterfaceParent,    SourceKind::PathSegment,
      SourceKind::PatternAlternative, SourceKind::PatternAtom,
      SourceKind::PatternBound,       SourceKind::PatternCondition,
      SourceKind::PatternElement,     SourceKind::PatternField,
      SourceKind::ReturnExpression,   SourceKind::Statement,
      SourceKind::TypeComponent};
  static_assert(sourceKinds.size() == 21);

  SourceGraph graph;
  appendSourceGraph(
      graph, sourceNode("owner", "file", SourceKind::File, 0, "file",
                        "module", "module source"));
  for (std::size_t index = 0; index < sourceKinds.size(); ++index) {
    const std::string id = "source-" + std::to_string(index);
    appendSourceGraph(
        graph, sourceNode("owner", id, sourceKinds[index], index,
                          std::string(legacySourceKind(sourceKinds[index])),
                          id, "token span"));
    appendSourceGraph(
        graph, sourceEdge("owner", "file", id,
                          std::string(legacySourceKind(sourceKinds[index])),
                          0));
  }

  const auto complete = verifySourceGraph(graph);
  expect(complete.sourceNodes == 22 && complete.edges == 21 &&
             complete.accepted(),
         "all projection cleanup kinds should form accepted typed source topology");

  SourceGraph copied;
  appendSourceGraph(copied, graph);
  SourceGraph moved;
  appendSourceGraph(moved, std::move(copied));
  expect(moved.nodes.size() == graph.nodes.size() &&
             moved.edges.size() == graph.edges.size() &&
             verifySourceGraph(moved).accepted(),
         "typed source graphs should append by copy and move");

  appendSourceGraph(
      moved, sourceNode("owner", "file", SourceKind::File));
  appendSourceGraph(
      moved, sourceEdge("owner", "missing-parent", "missing-child",
                        "invalid", 0));
  appendSourceGraph(
      moved, sourceEdge("owner", "file", "source-0", "access-expr", 0));
  const auto invalid = verifySourceGraph(moved);
  expect(invalid.nodeIdCollisions == 1 && invalid.danglingParents == 1 &&
             invalid.danglingChildren == 1 &&
             invalid.duplicateChildIndexes == 1 && !invalid.accepted(),
         "typed source verification should reject collisions and broken topology");

  SourceGraph references;
  auto referenceNode =
      sourceNode("owner", "references", SourceKind::Statement);
  referenceNode.expression = ExpressionId{"expression"};
  referenceNode.statement = StatementId{"statement"};
  referenceNode.body = StatementBodyId{"body"};
  referenceNode.declaration = DeclarationId{"declaration"};
  referenceNode.type = TypeId{"type"};
  referenceNode.pattern = PatternId{"pattern"};
  appendSourceGraph(references, std::move(referenceNode));

  ExpressionGraph expressions;
  appendExpressionGraph(
      expressions,
      expression("owner", "expression", ExpressionKind::Name, "name:value"));
  StatementGraph statements;
  appendStatementGraph(
      statements,
      statement("owner", "statement", StatementKind::Expr, 0));
  appendStatementGraph(
      statements,
      statementBody("owner", "body", StatementBodyKind::Block, "block"));
  DeclarationGraph declarations;
  appendDeclarationGraph(
      declarations,
      declaration("owner", "declaration", DeclarationKind::Function,
                  "function"));
  TypeGraph types;
  appendTypeGraph(types,
                  typeNode("owner", "type", TypeKind::Path, "I32"));
  PatternGraph patterns;
  appendPatternGraph(
      patterns,
      patternNode("owner", "pattern", PatternKind::Binding, "value"));

  const auto validReferences = verifySourceGraph(
      references, expressions, statements, declarations, types, patterns);
  expect(validReferences.referencesAccepted() && validReferences.accepted(),
         "typed source references should resolve across every typed graph");

  const auto danglingReferences = verifySourceGraph(
      references, ExpressionGraph{}, StatementGraph{}, DeclarationGraph{},
      TypeGraph{}, PatternGraph{});
  expect(danglingReferences.danglingExpressions == 1 &&
             danglingReferences.danglingStatements == 1 &&
             danglingReferences.danglingBodies == 1 &&
             danglingReferences.danglingDeclarations == 1 &&
             danglingReferences.danglingTypes == 1 &&
             danglingReferences.danglingPatterns == 1 &&
             !danglingReferences.accepted(),
         "typed source verification should reject every dangling graph reference");
}

} // namespace

int main() {
  const std::vector<std::pair<std::string_view, std::function<void()>>> tests = {
      {"expression kind classification and legacy names",
       testExpressionKindClassificationAndLegacyNames},
      {"legacy node detailed fact preservation",
       testLegacyNodePreservesDetailedFacts},
      {"explicit expression kinds override compatibility facts",
       testExplicitExpressionKindsOverrideCompatibilityFacts},
      {"structured semantic payloads", testStructuredSemanticPayloads},
      {"structured payload enum names",
       testStructuredPayloadEnumNamesAreComplete},
      {"typed projection kinds and topology",
       testTypedProjectionKindsAndTopology},
      {"typed control/body source topology",
       testTypedControlAndBodySourceTopology},
      {"append individual graph elements", testAppendIndividualGraphElements},
      {"append graph by copy and move", testAppendGraphByCopyAndMove},
      {"owner-scoped IDs", testOwnerScopedIdsDoNotCollide},
      {"same-owner ID collisions", testSameOwnerNodeIdCollisions},
      {"dangling parents and children", testDanglingParentsAndChildren},
      {"assignment shapes", testAssignmentShapes},
      {"statement kind classification", testStatementKindClassification},
      {"statement body kind classification",
       testStatementBodyKindClassification},
      {"append individual statement graph elements",
       testAppendIndividualStatementGraphElements},
      {"append statement graph by copy and move",
       testAppendStatementGraphByCopyAndMove},
      {"statement owner isolation", testStatementOwnerIsolation},
      {"statement node ID collisions", testStatementNodeIdCollisions},
      {"statement dangling edges", testStatementDanglingEdges},
      {"statement indexes", testStatementIndexesAreScopedToBody},
      {"declaration/type/pattern classification",
       testDeclarationTypeAndPatternClassification},
      {"complete declaration/type/pattern graphs",
       testCompleteDeclarationTypeAndPatternGraphs},
      {"typed graph append copy and move", testTypedGraphAppendCopyAndMove},
      {"typed graph owner-scoped stable IDs",
       testTypedGraphOwnerScopedStableIds},
      {"typed graph topology failures", testTypedGraphTopologyFailures},
      {"typed graph shape failures", testTypedGraphShapeFailures},
      {"typed graph cross references", testTypedGraphCrossReferences},
      {"typed graph strong relations", testTypedGraphStrongRelations},
      {"for and match control relations", testForAndMatchControlRelations},
      {"control relation verifier failures",
       testControlRelationVerifierFailures},
      {"typed source graph coverage and topology",
       testTypedSourceGraphCoverageAndTopology},
  };

  std::size_t failures = 0;
  for (const auto &[name, test] : tests) {
    try {
      test();
      std::cout << "[PASS] " << name << '\n';
    } catch (const std::exception &error) {
      ++failures;
      std::cerr << "[FAIL] " << name << ": " << error.what() << '\n';
    }
  }

  if (failures != 0) {
    std::cerr << failures << " typed AST test(s) failed\n";
    return 1;
  }
  std::cout << tests.size() << " typed AST tests passed\n";
  return 0;
}
