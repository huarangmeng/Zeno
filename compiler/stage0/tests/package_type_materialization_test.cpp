#include "../src/package_type_materialization.h"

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

AstOrigin origin(std::string owner = "main", int line = 1) {
  return {"package_type_materialization_test.zn", "types", std::move(owner),
          line, 1};
}

AstPath path(std::initializer_list<std::string_view> segments) {
  AstPath result;
  for (const auto segment : segments)
    result.segments.push_back(AstName{std::string(segment)});
  return result;
}

TypeNode primitive(std::string id, std::string name,
                   std::string owner = "main") {
  TypeNode node;
  node.origin = origin(std::move(owner));
  node.id = TypeId{std::move(id)};
  node.kind = name == "Unit" ? TypeKind::Unit : TypeKind::Path;
  if (node.kind == TypeKind::Path) {
    node.name = name;
    node.path = path({name});
  }
  return node;
}

ExpressionNode expression(std::string id, ExpressionKind kind,
                          std::string owner = "main") {
  ExpressionNode node;
  node.origin = origin(std::move(owner));
  node.id = ExpressionId{std::move(id)};
  node.kind = kind;
  node.fact = "invalid legacy fact must never be read";
  return node;
}

ExpressionEdge expressionEdge(std::string parent, std::string child,
                              AstChildRoleKind role,
                              std::optional<std::size_t> index = std::nullopt,
                              std::optional<std::string> name = std::nullopt,
                              std::string owner = "main") {
  ExpressionEdge edge;
  edge.origin = origin(std::move(owner));
  edge.parent = ExpressionId{std::move(parent)};
  edge.child = ExpressionId{std::move(child)};
  edge.role = "wrong legacy role";
  edge.childRole = {role, index,
                    name ? std::optional<AstName>{AstName{*name}}
                         : std::nullopt};
  return edge;
}

PatternNode binding(std::string id, std::string name) {
  PatternNode node;
  node.origin = origin();
  node.id = PatternId{std::move(id)};
  node.kind = PatternKind::Binding;
  node.name = name;
  node.binding = AstName{std::move(name)};
  return node;
}

PatternEdge patternEdge(std::string parent, std::string child,
                        AstChildRoleKind role,
                        std::optional<std::size_t> index = std::nullopt,
                        std::optional<std::string> name = std::nullopt) {
  PatternEdge edge;
  edge.origin = origin();
  edge.parent = PatternId{std::move(parent)};
  edge.child = PatternId{std::move(child)};
  edge.role = "wrong legacy role";
  edge.index = index.value_or(0);
  edge.childRole = {role, index,
                    name ? std::optional<AstName>{AstName{*name}}
                         : std::nullopt};
  return edge;
}

const ExpressionNode &
findExpression(const PackageTypeMaterializationResult &result,
               std::string_view id, std::string_view owner = "main") {
  const auto found =
      std::find_if(result.expressions.nodes.begin(),
                   result.expressions.nodes.end(), [&](const auto &node) {
                     return node.id.value == id && node.origin.owner == owner;
                   });
  if (found == result.expressions.nodes.end())
    throw TestFailure("missing expression in materialized graph");
  return *found;
}

const PatternNode &findPattern(const PackageTypeMaterializationResult &result,
                               std::string_view id) {
  const auto found =
      std::find_if(result.patterns.nodes.begin(), result.patterns.nodes.end(),
                   [&](const auto &node) { return node.id.value == id; });
  if (found == result.patterns.nodes.end())
    throw TestFailure("missing pattern in materialized graph");
  return *found;
}

const StatementNode &
findStatement(const PackageTypeMaterializationResult &result,
              std::string_view id) {
  const auto found = std::find_if(
      result.statements.nodes.begin(), result.statements.nodes.end(),
      [&](const auto &node) { return node.id.value == id; });
  if (found == result.statements.nodes.end())
    throw TestFailure("missing statement in materialized graph");
  return *found;
}

const TypeNode &findType(const PackageTypeMaterializationResult &result,
                         const AstOrigin &useOrigin, const TypeId &id) {
  const TypeNode *exact = nullptr;
  const TypeNode *unique = nullptr;
  std::size_t candidates = 0;
  for (const auto &node : result.types.nodes) {
    if (node.origin.file != useOrigin.file ||
        node.origin.module != useOrigin.module || node.id != id)
      continue;
    ++candidates;
    unique = &node;
    if (node.origin.owner == useOrigin.owner)
      exact = &node;
  }
  if (exact)
    return *exact;
  if (candidates == 1)
    return *unique;
  throw TestFailure("TypeId did not resolve uniquely in test result");
}

std::string typeName(const PackageTypeMaterializationResult &result,
                     const AstOrigin &useOrigin,
                     const std::optional<TypeId> &type) {
  if (!type)
    return {};
  const TypeNode &node = findType(result, useOrigin, *type);
  return node.kind == TypeKind::Unit ? "Unit" : node.name;
}

void addScalarLiteral(ExpressionGraph &graph, std::string id,
                      ExpressionKind kind, AstLiteralValue value,
                      std::string suffix = {}) {
  auto node = expression(std::move(id), kind);
  node.literal = AstLiteral{std::move(value), std::move(suffix)};
  graph.nodes.push_back(std::move(node));
}

void testProductionMaterialization() {
  TypeGraph types;
  for (const auto *name :
       {"Bool", "Char", "I8", "I16", "I32", "I64", "U8", "U16", "U32", "U64",
        "ISize", "USize", "F32", "F64", "Unit", "Never"}) {
    types.nodes.push_back(primitive("t_" + std::string(name), name));
  }
  types.nodes.push_back(primitive("zz_duplicate_i32", "I32"));

  TypeNode pointType;
  pointType.origin = origin();
  pointType.id = TypeId{"t_point"};
  pointType.kind = TypeKind::Path;
  pointType.name = "Point";
  pointType.path = path({"Point"});
  types.nodes.push_back(pointType);
  TypeNode maybeType;
  maybeType.origin = origin();
  maybeType.id = TypeId{"t_maybe"};
  maybeType.kind = TypeKind::Path;
  maybeType.name = "Maybe";
  maybeType.path = path({"Maybe"});
  types.nodes.push_back(maybeType);
  TypeNode arrayType;
  arrayType.origin = origin();
  arrayType.id = TypeId{"t_array_i32_2"};
  arrayType.kind = TypeKind::Array;
  arrayType.arrayLength = 2;
  types.nodes.push_back(arrayType);
  types.edges.push_back({origin(),
                         arrayType.id,
                         TypeId{"zz_duplicate_i32"},
                         "wrong",
                         0,
                         {AstChildRoleKind::Element, 0, std::nullopt}});

  DeclarationGraph declarations;
  declarations.nodes = {
      {origin(), DeclarationId{"d_point"}, DeclarationKind::Struct, "Point",
       pointType.id, std::nullopt},
      {origin(), DeclarationId{"d_x"}, DeclarationKind::StructField, "x",
       TypeId{"zz_duplicate_i32"}, std::nullopt},
      {origin(), DeclarationId{"d_maybe"}, DeclarationKind::Enum, "Maybe",
       maybeType.id, std::nullopt},
      {origin(), DeclarationId{"d_some"}, DeclarationKind::EnumVariant, "Some",
       std::nullopt, std::nullopt},
      {origin(), DeclarationId{"d_some_value"},
       DeclarationKind::EnumVariantPayload, "value", TypeId{"t_F64"},
       std::nullopt},
      {origin("callee"), DeclarationId{"d_value"}, DeclarationKind::Function,
       "value", TypeId{"t_I64"}, std::nullopt},
  };
  declarations.edges = {
      {origin(), DeclarationId{"d_point"}, DeclarationId{"d_x"}, "wrong", 0},
      {origin(), DeclarationId{"d_maybe"}, DeclarationId{"d_some"}, "wrong", 0},
      {origin(), DeclarationId{"d_some"}, DeclarationId{"d_some_value"},
       "wrong", 0},
  };

  ExpressionGraph expressions;
  addScalarLiteral(expressions, "lit_i8", ExpressionKind::LiteralInt,
                   std::int64_t{1}, "I8");
  addScalarLiteral(expressions, "lit_i16", ExpressionKind::LiteralInt,
                   std::int64_t{1}, "I16");
  addScalarLiteral(expressions, "lit_i32", ExpressionKind::LiteralInt,
                   std::int64_t{1}, "I32");
  addScalarLiteral(expressions, "lit_i64", ExpressionKind::LiteralInt,
                   std::int64_t{1}, "I64");
  addScalarLiteral(expressions, "lit_isize", ExpressionKind::LiteralInt,
                   std::int64_t{1}, "ISize");
  addScalarLiteral(expressions, "lit_u8", ExpressionKind::LiteralInt,
                   std::uint64_t{1}, "U8");
  addScalarLiteral(expressions, "lit_u16", ExpressionKind::LiteralInt,
                   std::uint64_t{1}, "U16");
  addScalarLiteral(expressions, "lit_u32", ExpressionKind::LiteralInt,
                   std::uint64_t{1}, "U32");
  addScalarLiteral(expressions, "lit_u64", ExpressionKind::LiteralInt,
                   std::uint64_t{1}, "U64");
  addScalarLiteral(expressions, "lit_usize", ExpressionKind::LiteralInt,
                   std::uint64_t{1}, "USize");
  addScalarLiteral(expressions, "lit_f32", ExpressionKind::LiteralFloat, 1.0,
                   "F32");
  addScalarLiteral(expressions, "lit_f64", ExpressionKind::LiteralFloat, 1.0,
                   "F64");
  addScalarLiteral(expressions, "lit_bool", ExpressionKind::LiteralBool, true);
  addScalarLiteral(expressions, "lit_char", ExpressionKind::LiteralChar,
                   char32_t{'z'});
  expressions.nodes.push_back(expression("unit", ExpressionKind::Unit));

  auto callee = expression("callee", ExpressionKind::Name);
  callee.name = AstName{"value"};
  expressions.nodes.push_back(callee);
  expressions.nodes.push_back(expression("call", ExpressionKind::Call));
  expressions.edges.push_back(
      expressionEdge("call", "callee", AstChildRoleKind::Callee));

  auto compare = expression("compare", ExpressionKind::Compare);
  compare.operation = ExpressionOperator::Less;
  expressions.nodes.push_back(compare);
  expressions.edges.push_back(
      expressionEdge("compare", "lit_i16", AstChildRoleKind::Left));
  expressions.edges.push_back(
      expressionEdge("compare", "lit_i16", AstChildRoleKind::Right));

  expressions.nodes.push_back(expression("tuple", ExpressionKind::Tuple));
  expressions.edges.push_back(
      expressionEdge("tuple", "lit_i32", AstChildRoleKind::Element, 0));
  expressions.edges.push_back(
      expressionEdge("tuple", "lit_bool", AstChildRoleKind::Element, 1));

  auto array = expression("array", ExpressionKind::Tuple);
  array.type = arrayType.id;
  expressions.nodes.push_back(array);
  expressions.edges.push_back(
      expressionEdge("array", "lit_i32", AstChildRoleKind::Element, 0));
  expressions.edges.push_back(
      expressionEdge("array", "lit_i32", AstChildRoleKind::Element, 1));

  auto point = expression("point", ExpressionKind::StructLiteral);
  point.path = path({"Point"});
  expressions.nodes.push_back(point);
  expressions.edges.push_back(
      expressionEdge("point", "lit_i32", AstChildRoleKind::Field, 0, "x"));

  auto some = expression("some", ExpressionKind::VariantLiteral);
  some.path = path({"Maybe", "Some"});
  expressions.nodes.push_back(some);
  expressions.edges.push_back(
      expressionEdge("some", "lit_f64", AstChildRoleKind::Field, 0, "value"));

  PatternGraph patterns;
  patterns.nodes.push_back(binding("p_result", "result"));
  PatternNode arrayPattern;
  arrayPattern.origin = origin();
  arrayPattern.id = PatternId{"p_array"};
  arrayPattern.kind = PatternKind::Tuple;
  patterns.nodes.push_back(arrayPattern);
  patterns.nodes.push_back(binding("p_a", "a"));
  patterns.nodes.push_back(binding("p_b", "b"));
  patterns.edges.push_back(
      patternEdge("p_array", "p_a", AstChildRoleKind::Element, 0));
  patterns.edges.push_back(
      patternEdge("p_array", "p_b", AstChildRoleKind::Element, 1));

  PatternNode pointPattern;
  pointPattern.origin = origin();
  pointPattern.id = PatternId{"p_point"};
  pointPattern.kind = PatternKind::Struct;
  pointPattern.name = "Point";
  pointPattern.path = path({"Point"});
  patterns.nodes.push_back(pointPattern);
  patterns.nodes.push_back(binding("p_x", "x"));
  patterns.edges.push_back(
      patternEdge("p_point", "p_x", AstChildRoleKind::Field, 0, "x"));

  PatternNode somePattern;
  somePattern.origin = origin();
  somePattern.id = PatternId{"p_some"};
  somePattern.kind = PatternKind::Variant;
  somePattern.name = "Maybe::Some";
  somePattern.path = path({"Maybe", "Some"});
  patterns.nodes.push_back(somePattern);
  patterns.nodes.push_back(binding("p_payload", "payload"));
  patterns.edges.push_back(patternEdge("p_some", "p_payload",
                                       AstChildRoleKind::Payload, 0, "value"));

  StatementGraph statements;
  StatementNode resultBinding;
  resultBinding.origin = origin();
  resultBinding.id = StatementId{"s_result"};
  resultBinding.kind = StatementKind::Val;
  resultBinding.expression = ExpressionId{"call"};
  resultBinding.patternId = PatternId{"p_result"};
  StatementNode arrayBinding;
  arrayBinding.origin = origin();
  arrayBinding.id = StatementId{"s_array"};
  arrayBinding.kind = StatementKind::Var;
  arrayBinding.index = 1;
  arrayBinding.expression = ExpressionId{"array"};
  arrayBinding.patternId = PatternId{"p_array"};
  statements.nodes = {resultBinding, arrayBinding};

  const auto result = materializePackageTypes(declarations, types, patterns,
                                              expressions, statements);
  if (!result.accepted()) {
    for (const auto &diagnostic : result.diagnostics)
      std::cerr << diagnostic.nodeId << ": " << diagnostic.message << '\n';
  }
  expect(result.accepted(), "complete structured fixture must materialize");
  expect(result.canonicalizations.size() == 1,
         "duplicate I32 must have one canonicalization record");
  expect(result.types.nodes.size() >= 19,
         "all primitives and aggregate types must remain materialized");

  for (const auto &[id, expected] :
       {std::pair{"lit_i8", "I8"}, std::pair{"lit_i16", "I16"},
        std::pair{"lit_i32", "I32"}, std::pair{"lit_i64", "I64"},
        std::pair{"lit_isize", "ISize"}, std::pair{"lit_u8", "U8"},
        std::pair{"lit_u16", "U16"}, std::pair{"lit_u32", "U32"},
        std::pair{"lit_u64", "U64"}, std::pair{"lit_usize", "USize"},
        std::pair{"lit_f32", "F32"}, std::pair{"lit_f64", "F64"},
        std::pair{"lit_bool", "Bool"}, std::pair{"lit_char", "Char"},
        std::pair{"unit", "Unit"}, std::pair{"compare", "Bool"},
        std::pair{"call", "I64"}}) {
    const auto &node = findExpression(result, id);
    expect(typeName(result, node.origin, node.type) == expected,
           std::string(id) + " has the expected primitive result type");
  }

  expect(typeName(result, findStatement(result, "s_result").origin,
                  findStatement(result, "s_result").typeId) == "I64",
         "unannotated val must infer the direct call result");
  expect(typeName(result, findPattern(result, "p_result").origin,
                  findPattern(result, "p_result").type) == "I64",
         "val binding pattern must receive the inferred type");
  expect(typeName(result, findExpression(result, "point").origin,
                  findExpression(result, "point").type) == "Point",
         "struct literal must resolve its nominal type");
  expect(typeName(result, findExpression(result, "some").origin,
                  findExpression(result, "some").type) == "Maybe",
         "enum literal must resolve its enum type");
  expect(typeName(result, findPattern(result, "p_x").origin,
                  findPattern(result, "p_x").type) == "I32",
         "struct pattern field must receive its declaration type");
  expect(typeName(result, findPattern(result, "p_payload").origin,
                  findPattern(result, "p_payload").type) == "F64",
         "variant payload pattern must receive its declaration type");
  expect(typeName(result, findPattern(result, "p_a").origin,
                  findPattern(result, "p_a").type) == "I32" &&
             typeName(result, findPattern(result, "p_b").origin,
                      findPattern(result, "p_b").type) == "I32",
         "array pattern elements must receive the array element type");

  const auto &tuple = findExpression(result, "tuple");
  expect(tuple.type && findType(result, tuple.origin, *tuple.type).kind ==
                           TypeKind::Tuple,
         "tuple expression must synthesize a structural tuple TypeId");
  const auto arrayEdge = std::find_if(
      result.types.edges.begin(), result.types.edges.end(),
      [](const auto &edge) { return edge.parent.value == "t_array_i32_2"; });
  expect(arrayEdge != result.types.edges.end() &&
             arrayEdge->child.value == "t_I32",
         "array element relation must be rewritten to canonical I32");
}

void testScopedIdsAndFactIndependence() {
  TypeGraph types;
  types.nodes.push_back(primitive("shared", "I32", "left"));
  types.nodes.push_back(primitive("shared", "Bool", "right"));
  TypeNode neverDuplicate = primitive("never_b", "Never", "left");
  types.nodes.push_back(neverDuplicate);
  types.nodes.push_back(primitive("never_a", "Never", "left"));

  ExpressionGraph expressions;
  auto left = expression("same", ExpressionKind::LiteralInt, "left");
  left.literal = AstLiteral{std::int64_t{7}, ""};
  left.type = TypeId{"shared"};
  auto right = expression("same", ExpressionKind::LiteralBool, "right");
  right.literal = AstLiteral{true, ""};
  right.type = TypeId{"shared"};
  expressions.nodes = {left, right};

  const auto first = materializePackageTypes({}, types, {}, expressions, {});
  expect(first.accepted(),
         "same textual IDs in different owners must not collide");
  expect(typeName(first, findExpression(first, "same", "left").origin,
                  findExpression(first, "same", "left").type) == "I32",
         "left scoped TypeId must resolve to left I32");
  expect(typeName(first, findExpression(first, "same", "right").origin,
                  findExpression(first, "same", "right").type) == "Bool",
         "right scoped TypeId must resolve to right Bool");
  expect(
      first.canonicalizations.size() == 1 &&
          first.canonicalizations.front().source.id.value == "never_b" &&
          first.canonicalizations.front().canonical.id.value == "never_a",
      "equivalent primitive TypeIds canonicalize within, not across, scopes");

  expressions.nodes[0].fact = "bool-literal: compatibility trap";
  expressions.nodes[1].fact = "int-literal: compatibility trap";
  const auto second = materializePackageTypes({}, types, {}, expressions, {});
  expect(second.accepted() &&
             typeName(second, findExpression(second, "same", "left").origin,
                      findExpression(second, "same", "left").type) == "I32" &&
             typeName(second, findExpression(second, "same", "right").origin,
                      findExpression(second, "same", "right").type) == "Bool",
         "legacy facts must not affect structured type materialization");
}

void testStableFailClosed() {
  TypeGraph types;
  types.nodes.push_back(primitive("t_I32", "I32"));
  ExpressionGraph expressions;
  auto unknown = expression("unknown", ExpressionKind::Name);
  unknown.name = AstName{"missing"};
  expressions.nodes.push_back(unknown);
  PatternGraph patterns;
  patterns.nodes.push_back(binding("p_missing", "missingValue"));
  StatementGraph statements;
  StatementNode statement;
  statement.origin = origin();
  statement.id = StatementId{"s_missing"};
  statement.kind = StatementKind::Val;
  statement.expression = ExpressionId{"unknown"};
  statement.patternId = PatternId{"p_missing"};
  statements.nodes.push_back(statement);

  const auto first =
      materializePackageTypes({}, types, patterns, expressions, statements);
  const auto second =
      materializePackageTypes({}, types, patterns, expressions, statements);
  expect(!first.accepted(), "unknown binding inference must fail closed");
  expect(first.diagnostics == second.diagnostics,
         "fail-closed diagnostics must be byte-for-byte stable");
  expect(std::is_sorted(
             first.diagnostics.begin(), first.diagnostics.end(),
             [](const auto &left, const auto &right) {
               return std::tuple{left.origin.file,   left.origin.module,
                                 left.origin.owner,  left.origin.line,
                                 left.origin.column, left.nodeId,
                                 left.code,          left.message} <
                      std::tuple{right.origin.file,   right.origin.module,
                                 right.origin.owner,  right.origin.line,
                                 right.origin.column, right.nodeId,
                                 right.code,          right.message};
             }),
         "diagnostics must use stable source/node/code ordering");
}

} // namespace

int main() {
  try {
    testProductionMaterialization();
    testScopedIdsAndFactIndependence();
    testStableFailClosed();
    std::cout << "package_type_materialization_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "package_type_materialization_test: FAIL: " << error.what()
              << '\n';
    return 1;
  }
}
