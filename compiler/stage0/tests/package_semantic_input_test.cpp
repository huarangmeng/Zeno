#include "../src/package_semantic_input.h"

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

AstOrigin origin(std::string owner, int line = 1) {
  return {"PackageSemanticInputTest.zn", "production", std::move(owner),
          line, 1};
}

ExpressionNode expression(std::string id, std::string owner,
                          ExpressionKind kind, TypeId type) {
  ExpressionNode node;
  node.origin = origin(std::move(owner));
  node.id = ExpressionId{std::move(id)};
  node.kind = kind;
  node.type = std::move(type);
  return node;
}

ExpressionEdge edge(std::string parent, std::string child,
                    AstChildRoleKind role,
                    std::optional<std::size_t> index = std::nullopt) {
  ExpressionEdge value;
  value.origin = origin(parent == "e_call" ? "d_main" : "d_bump");
  value.parent = ExpressionId{std::move(parent)};
  value.child = ExpressionId{std::move(child)};
  value.role = "wrong-role-must-not-be-read";
  value.childRole = {role, index, std::nullopt};
  return value;
}

struct Fixture {
  DeclarationGraph declarations;
  TypeGraph types;
  PatternGraph patterns;
  ExpressionGraph expressions;
  StatementGraph statements;
  ControlGraph controls;
  PackageSemanticConfiguration configuration;
};

Fixture fixture() {
  Fixture value;
  const TypeId i32{"t_i32"};
  const TypeId unit{"t_unit"};
  value.types.nodes = {
      {origin("types"), i32, TypeKind::Path, "I32", std::nullopt, false,
       std::nullopt, std::nullopt},
      {origin("types"), unit, TypeKind::Unit, "", std::nullopt, false,
       std::nullopt, std::nullopt},
  };

  value.patterns.nodes = {
      {origin("d_bump"),
       PatternId{"p_x"},
       PatternKind::Binding,
       "x",
       {},
       {},
       false,
       AstName{"x"},
       {},
       {},
       {},
       {}},
      {origin("d_bump"),
       PatternId{"p_y"},
       PatternKind::Binding,
       "y",
       {},
       {},
       false,
       AstName{"y"},
       {},
       {},
       {},
       {}},
      {origin("d_main"),
       PatternId{"p_answer"},
       PatternKind::Binding,
       "answer",
       {},
       {},
       false,
       AstName{"answer"},
       {},
       {},
       {},
       {}},
  };

  value.declarations.nodes = {
      {origin("production"),
       DeclarationId{"d_module"},
       DeclarationKind::Module,
       "production",
       {},
       {}},
      {origin("production"),
       DeclarationId{"d_bump"},
       DeclarationKind::Function,
       "bump",
       i32,
       {}},
      {origin("production"), DeclarationId{"d_x"},
       DeclarationKind::ValueParameter, "x", i32, PatternId{"p_x"}},
      {origin("production"),
       DeclarationId{"d_main"},
       DeclarationKind::Function,
       "main",
       i32,
       {}},
  };
  value.declarations.edges = {
      {origin("production"), DeclarationId{"d_module"}, DeclarationId{"d_bump"},
       "item", 0},
      {origin("production"), DeclarationId{"d_module"}, DeclarationId{"d_main"},
       "item", 1},
      {origin("production"), DeclarationId{"d_bump"}, DeclarationId{"d_x"},
       "parameter", 0},
  };

  auto xInitializer =
      expression("e_x_initializer", "d_bump", ExpressionKind::Name, i32);
  xInitializer.name = AstName{"x"};
  auto yTarget = expression("e_y_target", "d_bump", ExpressionKind::Name, i32);
  yTarget.name = AstName{"x"};
  auto yRead = expression("e_y_read", "d_bump", ExpressionKind::Name, i32);
  yRead.name = AstName{"x"};
  auto one = expression("e_one", "d_bump", ExpressionKind::LiteralInt, i32);
  one.literal = AstLiteral{std::int64_t{1}, ""};
  auto sum = expression("e_sum", "d_bump", ExpressionKind::Binary, i32);
  sum.operation = ExpressionOperator::Add;
  auto assign =
      expression("e_assign", "d_bump", ExpressionKind::Assignment, unit);
  assign.operation = ExpressionOperator::Assign;
  auto yReturn = expression("e_y_return", "d_bump", ExpressionKind::Name, i32);
  yReturn.name = AstName{"x"};

  auto callee = expression("e_callee", "d_main", ExpressionKind::Name, i32);
  callee.name = AstName{"bump"};
  auto fortyOne = expression("e_41", "d_main", ExpressionKind::LiteralInt, i32);
  fortyOne.literal = AstLiteral{std::int64_t{41}, ""};
  auto call = expression("e_call", "d_main", ExpressionKind::Call, i32);
  auto answer =
      expression("e_answer", "d_main", ExpressionKind::LiteralInt, i32);
  answer.literal = AstLiteral{std::int64_t{0}, ""};

  value.expressions.nodes = {
      xInitializer, yTarget, yRead,    one,  sum,    assign,
      yReturn,      callee,  fortyOne, call, answer,
  };
  value.expressions.edges = {
      edge("e_sum", "e_y_read", AstChildRoleKind::Left),
      edge("e_sum", "e_one", AstChildRoleKind::Right),
      edge("e_assign", "e_y_target", AstChildRoleKind::Target),
      edge("e_assign", "e_sum", AstChildRoleKind::Value),
      edge("e_call", "e_callee", AstChildRoleKind::Callee),
      edge("e_call", "e_41", AstChildRoleKind::Argument, 0),
  };

  value.statements.bodyNodes = {
      {origin("d_bump"), StatementBodyId{"body_bump"},
       StatementBodyKind::Function, "wrong-body-role"},
      {origin("d_main"), StatementBodyId{"body_main"},
       StatementBodyKind::Function, "wrong-body-role"},
  };
  StatementNode var;
  var.origin = origin("d_bump", 2);
  var.id = StatementId{"s_var"};
  var.kind = StatementKind::Var;
  var.index = 0;
  var.expression = ExpressionId{"e_x_initializer"};
  var.patternId = PatternId{"p_y"};
  StatementNode assignment;
  assignment.origin = origin("d_bump", 3);
  assignment.id = StatementId{"s_assign"};
  assignment.kind = StatementKind::Assignment;
  assignment.index = 1;
  assignment.expression = ExpressionId{"e_assign"};
  StatementNode bumpReturn;
  bumpReturn.origin = origin("d_bump", 4);
  bumpReturn.id = StatementId{"s_bump_return"};
  bumpReturn.kind = StatementKind::Return;
  bumpReturn.index = 2;
  bumpReturn.expression = ExpressionId{"e_y_return"};
  StatementNode let;
  let.origin = origin("d_main", 6);
  let.id = StatementId{"s_let"};
  let.kind = StatementKind::Let;
  let.index = 0;
  let.expression = ExpressionId{"e_call"};
  let.patternId = PatternId{"p_answer"};
  StatementNode mainReturn;
  mainReturn.origin = origin("d_main", 7);
  mainReturn.id = StatementId{"s_main_return"};
  mainReturn.kind = StatementKind::Return;
  mainReturn.index = 1;
  mainReturn.expression = ExpressionId{"e_answer"};
  value.statements.nodes = {var, assignment, bumpReturn, let, mainReturn};
  value.statements.edges = {
      {origin("d_bump"), StatementBodyId{"body_bump"}, StatementId{"s_var"},
       "statement"},
      {origin("d_bump"), StatementBodyId{"body_bump"}, StatementId{"s_assign"},
       "statement"},
      {origin("d_bump"), StatementBodyId{"body_bump"},
       StatementId{"s_bump_return"}, "statement"},
      {origin("d_main"), StatementBodyId{"body_main"}, StatementId{"s_let"},
       "statement"},
      {origin("d_main"), StatementBodyId{"body_main"},
       StatementId{"s_main_return"}, "statement"},
  };
  for (const auto &statement : value.statements.nodes) {
    value.statements.expressionEdges.push_back(
        {statement.origin, statement.id, *statement.expression,
         statement.kind == StatementKind::Let ||
                 statement.kind == StatementKind::Var
             ? "initializer"
             : "value",
         0});
  }

  value.configuration.packageName = "production";
  value.configuration.modulePath = SymbolPath{{"production"}};
  value.configuration.sources.emplace("PackageSemanticInputTest.zn",
                                      std::string(512, 'x'));
  value.configuration.functionBodies = {
      {DeclarationId{"d_bump"}, StatementBodyId{"body_bump"}},
      {DeclarationId{"d_main"}, StatementBodyId{"body_main"}},
  };
  value.configuration.cAbiFunctions = {DeclarationId{"d_main"}};
  return value;
}

Fixture runtimeFixture(std::string ownerName, std::string operationName,
                       TypeId resultType,
                       std::vector<TypeId> parameterTypes,
                       std::optional<TypeId> mainParameterType = std::nullopt) {
  Fixture value;
  const TypeId i32{"t_i32"};
  const TypeId u64{"t_u64"};
  const TypeId u8{"t_u8"};
  const TypeId unit{"t_unit"};
  const TypeId owner{"t_owner"};
  const TypeId ownerPointer{"t_owner_ptr"};
  const TypeId opaquePointer{"t_opaque_ptr"};
  value.types.nodes = {
      {origin("types"), i32, TypeKind::Path, "I32", std::nullopt, false,
       std::nullopt, std::nullopt},
      {origin("types"), u64, TypeKind::Path, "U64", std::nullopt, false,
       std::nullopt, std::nullopt},
      {origin("types"), u8, TypeKind::Path, "U8", std::nullopt, false,
       std::nullopt, std::nullopt},
      {origin("types"), unit, TypeKind::Unit, "", std::nullopt, false,
       std::nullopt, std::nullopt},
      {origin("types"), owner, TypeKind::Path, ownerName, std::nullopt, false,
       AstPath{false, {AstName{ownerName}}}, std::nullopt},
      {origin("types"), ownerPointer, TypeKind::Reference, "", std::nullopt,
       false, std::nullopt, std::nullopt},
      {origin("types"), opaquePointer, TypeKind::Reference, "", std::nullopt,
       false, std::nullopt, std::nullopt},
  };
  value.types.edges = {
      {origin("types"), ownerPointer, owner, "referent", 0,
       {AstChildRoleKind::Referent}},
      {origin("types"), opaquePointer, u8, "referent", 0,
       {AstChildRoleKind::Referent}},
  };

  value.declarations.nodes = {
      {origin("production"), DeclarationId{"d_module"},
       DeclarationKind::Module, "production", {}, {}},
      {origin("production"), DeclarationId{"d_owner"},
       DeclarationKind::Struct, ownerName, {}, {}},
      {origin("production"), DeclarationId{"d_runtime"},
       DeclarationKind::Extern, operationName, resultType, {}},
      {origin("production"), DeclarationId{"d_main"},
       DeclarationKind::Function, "main", i32, {}},
  };
  value.declarations.edges = {
      {origin("production"), DeclarationId{"d_module"},
       DeclarationId{"d_owner"}, "item", 0},
      {origin("production"), DeclarationId{"d_module"},
       DeclarationId{"d_runtime"}, "item", 1},
      {origin("production"), DeclarationId{"d_module"},
       DeclarationId{"d_main"}, "item", 2},
  };
  for (std::size_t index = 0; index < parameterTypes.size(); ++index) {
    const std::string suffix = std::to_string(index);
    const PatternId pattern{"p_runtime_" + suffix};
    const DeclarationId parameter{"d_runtime_" + suffix};
    value.patterns.nodes.push_back(
        {origin("production"), pattern, PatternKind::Binding, "arg" + suffix,
         {}, {}, false, AstName{"arg" + suffix}, {}, {}, {},
         parameterTypes[index]});
    value.declarations.nodes.push_back(
        {origin("production"), parameter, DeclarationKind::ValueParameter,
         "arg" + suffix, parameterTypes[index], pattern});
    value.declarations.edges.push_back(
        {origin("production"), DeclarationId{"d_runtime"}, parameter,
         "parameter", index});
  }

  std::vector<ExpressionNode> arguments;
  if (mainParameterType) {
    const PatternId pattern{"p_main_arg"};
    value.patterns.nodes.push_back(
        {origin("production"), pattern, PatternKind::Binding, "value",
         {}, {}, false, AstName{"value"}, {}, {}, {}, *mainParameterType});
    value.declarations.nodes.push_back(
        {origin("production"), DeclarationId{"d_main_arg"},
         DeclarationKind::ValueParameter, "value", *mainParameterType,
         pattern});
    value.declarations.edges.push_back(
        {origin("production"), DeclarationId{"d_main"},
         DeclarationId{"d_main_arg"}, "parameter", 0});
    auto argument =
        expression("e_arg", "d_main", ExpressionKind::Name,
                   *mainParameterType);
    argument.name = AstName{"value"};
    arguments.push_back(std::move(argument));
  } else {
    for (std::size_t index = 0; index < parameterTypes.size(); ++index) {
      auto argument = expression("e_arg_" + std::to_string(index), "d_main",
                                 ExpressionKind::LiteralInt,
                                 parameterTypes[index]);
      argument.literal = AstLiteral{std::uint64_t{index + 8}, ""};
      argument.literal->suffix = "U64";
      arguments.push_back(std::move(argument));
    }
  }

  auto call = expression("e_runtime_call", "d_main",
                         ExpressionKind::Call, resultType);
  auto callee = expression("e_runtime_callee", "d_main",
                           ExpressionKind::Name, resultType);
  callee.name = AstName{operationName};
  callee.path = AstPath{false, {AstName{ownerName}, AstName{operationName}}};
  auto zero = expression("e_zero", "d_main", ExpressionKind::LiteralInt, i32);
  zero.literal = AstLiteral{std::int64_t{0}, ""};
  value.expressions.nodes = arguments;
  value.expressions.nodes.push_back(callee);
  value.expressions.nodes.push_back(call);
  value.expressions.nodes.push_back(zero);
  value.expressions.edges.push_back(
      {origin("d_main"), ExpressionId{"e_runtime_call"},
       ExpressionId{"e_runtime_callee"}, "ignored",
       {AstChildRoleKind::Callee}});
  for (std::size_t index = 0; index < arguments.size(); ++index)
    value.expressions.edges.push_back(
        {origin("d_main"), ExpressionId{"e_runtime_call"},
         arguments[index].id, "ignored",
         {AstChildRoleKind::Argument, index}});

  value.statements.bodyNodes = {
      {origin("d_main"), StatementBodyId{"body_main"},
       StatementBodyKind::Function, "body"},
  };
  StatementNode runtimeStatement;
  runtimeStatement.origin = origin("d_main", 2);
  runtimeStatement.id = StatementId{"s_runtime"};
  runtimeStatement.kind = StatementKind::Expr;
  runtimeStatement.index = 0;
  runtimeStatement.expression = ExpressionId{"e_runtime_call"};
  StatementNode returnStatement;
  returnStatement.origin = origin("d_main", 3);
  returnStatement.id = StatementId{"s_return"};
  returnStatement.kind = StatementKind::Return;
  returnStatement.index = 1;
  returnStatement.expression = ExpressionId{"e_zero"};
  value.statements.nodes = {runtimeStatement, returnStatement};
  value.statements.edges = {
      {origin("d_main"), StatementBodyId{"body_main"},
       StatementId{"s_runtime"}, "statement"},
      {origin("d_main"), StatementBodyId{"body_main"},
       StatementId{"s_return"}, "statement"},
  };
  value.statements.expressionEdges = {
      {origin("d_main"), StatementId{"s_runtime"},
       ExpressionId{"e_runtime_call"}, "value", 0},
      {origin("d_main"), StatementId{"s_return"}, ExpressionId{"e_zero"},
       "value", 0},
  };
  value.configuration.packageName = "production";
  value.configuration.modulePath = SymbolPath{{"production"}};
  value.configuration.sources.emplace("PackageSemanticInputTest.zn",
                                      std::string(512, 'x'));
  value.configuration.functionBodies = {
      {DeclarationId{"d_main"}, StatementBodyId{"body_main"}},
  };
  value.configuration.cAbiFunctions = {DeclarationId{"d_main"}};
  return value;
}

StatementNode
statementNode(std::string id, StatementKind kind, std::size_t index, int line,
              std::optional<ExpressionId> expressionId = std::nullopt,
              std::optional<PatternId> patternId = std::nullopt) {
  StatementNode node;
  node.origin = origin("d_main", line);
  node.id = StatementId{std::move(id)};
  node.kind = kind;
  node.index = index;
  node.expression = std::move(expressionId);
  node.patternId = std::move(patternId);
  return node;
}

void removeMainStatements(Fixture &value) {
  value.statements.nodes.erase(
      std::remove_if(
          value.statements.nodes.begin(), value.statements.nodes.end(),
          [](const auto &node) { return node.origin.owner == "d_main"; }),
      value.statements.nodes.end());
  value.statements.edges.erase(
      std::remove_if(
          value.statements.edges.begin(), value.statements.edges.end(),
          [](const auto &edge) { return edge.parent.value == "body_main"; }),
      value.statements.edges.end());
  value.statements.expressionEdges.erase(
      std::remove_if(
          value.statements.expressionEdges.begin(),
          value.statements.expressionEdges.end(),
          [](const auto &edge) { return edge.origin.owner == "d_main"; }),
      value.statements.expressionEdges.end());
}

Fixture nestedControlFixture() {
  auto value = fixture();
  removeMainStatements(value);
  for (auto &pattern : value.patterns.nodes)
    if (pattern.id.value == "p_answer")
      pattern.type = TypeId{"t_i32"};
  const TypeId boolean{"t_bool"};
  TypeNode boolType{origin("types"), boolean, TypeKind::Path, "Bool",
                    std::nullopt,    false,   std::nullopt,   std::nullopt};
  value.types.nodes.push_back(boolType);
  for (const auto &id :
       {"e_outer_condition", "e_if_condition", "e_inner_condition"}) {
    auto condition =
        expression(id, "d_main", ExpressionKind::LiteralBool, boolean);
    condition.literal = AstLiteral{true, ""};
    value.expressions.nodes.push_back(condition);
  }

  value.statements.bodyNodes.insert(
      value.statements.bodyNodes.end(),
      {{origin("d_main"), StatementBodyId{"body_outer"},
        StatementBodyKind::Control, "body"},
       {origin("d_main"), StatementBodyId{"body_then"},
        StatementBodyKind::Control, "then"},
       {origin("d_main"), StatementBodyId{"body_else"},
        StatementBodyKind::Control, "else"},
       {origin("d_main"), StatementBodyId{"body_inner"},
        StatementBodyKind::Control, "body"}});
  value.statements.nodes.insert(
      value.statements.nodes.end(),
      {statementNode("s_outer", StatementKind::While, 0, 10),
       statementNode("s_main_return", StatementKind::Return, 1, 20,
                     ExpressionId{"e_answer"}),
       statementNode("s_if", StatementKind::If, 0, 11),
       statementNode("s_outer_break", StatementKind::Break, 1, 18),
       statementNode("s_inner", StatementKind::While, 0, 12),
       statementNode("s_outer_continue", StatementKind::Continue, 0, 17),
       statementNode("s_inner_break", StatementKind::Break, 0, 13)});
  value.statements.edges.insert(
      value.statements.edges.end(),
      {{origin("d_main"), StatementBodyId{"body_main"}, StatementId{"s_outer"},
        "statement"},
       {origin("d_main"), StatementBodyId{"body_main"},
        StatementId{"s_main_return"}, "statement"},
       {origin("d_main"), StatementBodyId{"body_outer"}, StatementId{"s_if"},
        "statement"},
       {origin("d_main"), StatementBodyId{"body_outer"},
        StatementId{"s_outer_break"}, "statement"},
       {origin("d_main"), StatementBodyId{"body_then"}, StatementId{"s_inner"},
        "statement"},
       {origin("d_main"), StatementBodyId{"body_else"},
        StatementId{"s_outer_continue"}, "statement"},
       {origin("d_main"), StatementBodyId{"body_inner"},
        StatementId{"s_inner_break"}, "statement"}});
  value.statements.expressionEdges.insert(
      value.statements.expressionEdges.end(),
      {{origin("d_main"), StatementId{"s_outer"},
        ExpressionId{"e_outer_condition"}, "condition", 0},
       {origin("d_main"), StatementId{"s_if"}, ExpressionId{"e_if_condition"},
        "condition", 0},
       {origin("d_main"), StatementId{"s_inner"},
        ExpressionId{"e_inner_condition"}, "condition", 0},
       {origin("d_main"), StatementId{"s_main_return"},
        ExpressionId{"e_answer"}, "value", 0}});
  value.statements.bodyEdges = {
      {origin("d_main"), StatementId{"s_outer"}, StatementBodyId{"body_outer"},
       "body", 0},
      {origin("d_main"), StatementId{"s_if"}, StatementBodyId{"body_then"},
       "then", 0},
      {origin("d_main"), StatementId{"s_if"}, StatementBodyId{"body_else"},
       "else", 0},
      {origin("d_main"), StatementId{"s_inner"}, StatementBodyId{"body_inner"},
       "body", 0},
  };
  return value;
}

Fixture tryControlFixture() {
  auto value = fixture();
  removeMainStatements(value);
  const TypeId boolean{"t_bool"};
  TypeNode boolType{origin("types"), boolean, TypeKind::Path, "Bool",
                    std::nullopt,    false,   std::nullopt,   std::nullopt};
  value.types.nodes.push_back(boolType);
  auto condition = expression("e_try_condition", "d_main",
                              ExpressionKind::LiteralBool, boolean);
  condition.literal = AstLiteral{true, ""};
  auto success = expression("e_try_success", "d_main",
                            ExpressionKind::LiteralInt, TypeId{"t_i32"});
  success.literal = AstLiteral{std::int64_t{7}, ""};
  auto error = expression("e_try_error", "d_main", ExpressionKind::LiteralInt,
                          TypeId{"t_i32"});
  error.literal = AstLiteral{std::int64_t{0}, ""};
  value.expressions.nodes.insert(value.expressions.nodes.end(),
                                 {condition, success, error});
  value.statements.bodyNodes.push_back({origin("d_main"),
                                        StatementBodyId{"body_try_success"},
                                        StatementBodyKind::Control, "then"});
  value.statements.nodes.insert(
      value.statements.nodes.end(),
      {statementNode("s_try", StatementKind::Try, 0, 10, std::nullopt,
                     PatternId{"p_answer"}),
       statementNode("s_main_return", StatementKind::Return, 1, 20,
                     ExpressionId{"e_answer"}),
       statementNode("s_try_value", StatementKind::Expr, 0, 11,
                     ExpressionId{"e_answer"})});
  value.statements.edges.insert(
      value.statements.edges.end(),
      {{origin("d_main"), StatementBodyId{"body_main"}, StatementId{"s_try"},
        "statement"},
       {origin("d_main"), StatementBodyId{"body_main"},
        StatementId{"s_main_return"}, "statement"},
       {origin("d_main"), StatementBodyId{"body_try_success"},
        StatementId{"s_try_value"}, "statement"}});
  value.statements.expressionEdges.insert(
      value.statements.expressionEdges.end(),
      {{origin("d_main"), StatementId{"s_try"}, ExpressionId{"e_call"},
        "operand", 0},
       {origin("d_main"), StatementId{"s_try"}, ExpressionId{"e_try_condition"},
        "condition", 0},
       {origin("d_main"), StatementId{"s_try"}, ExpressionId{"e_try_success"},
        "value", 0},
       {origin("d_main"), StatementId{"s_try"}, ExpressionId{"e_try_error"},
        "value", 1},
       {origin("d_main"), StatementId{"s_main_return"},
        ExpressionId{"e_answer"}, "value", 0},
       {origin("d_main"), StatementId{"s_try_value"}, ExpressionId{"e_answer"},
        "expression", 0}});
  value.statements.bodyEdges = {
      {origin("d_main"), StatementId{"s_try"},
       StatementBodyId{"body_try_success"}, "then", 0},
  };
  return value;
}

Fixture matchControlFixture() {
  auto value = fixture();
  removeMainStatements(value);
  value.declarations.nodes.erase(
      std::remove_if(value.declarations.nodes.begin(),
                     value.declarations.nodes.end(), [](const auto &node) {
                       return node.id.value == "d_bump" ||
                              node.id.value == "d_x";
                     }),
      value.declarations.nodes.end());
  value.declarations.edges.erase(
      std::remove_if(value.declarations.edges.begin(),
                     value.declarations.edges.end(), [](const auto &edge) {
                       return edge.parent.value == "d_bump" ||
                              edge.child.value == "d_bump" ||
                              edge.child.value == "d_x";
                     }),
      value.declarations.edges.end());
  value.expressions.nodes.erase(
      std::remove_if(value.expressions.nodes.begin(), value.expressions.nodes.end(),
                     [](const auto &node) {
                       return node.id.value != "e_answer";
                     }),
      value.expressions.nodes.end());
  value.expressions.edges.clear();
  value.patterns.nodes.clear();
  value.patterns.edges.clear();
  value.configuration.functionBodies = {
      {DeclarationId{"d_main"}, StatementBodyId{"body_main"}}};
  const TypeId boolean{"t_bool"};
  value.types.nodes.push_back({origin("types"), boolean, TypeKind::Path, "Bool",
                               std::nullopt, false, std::nullopt, std::nullopt});
  auto scrutinee = expression("e_match_scrutinee", "d_main",
                              ExpressionKind::LiteralBool, boolean);
  scrutinee.literal = AstLiteral{true, ""};
  value.expressions.nodes.push_back(scrutinee);

  PatternNode truth;
  truth.origin = origin("d_main", 10);
  truth.id = PatternId{"p_match_true"};
  truth.kind = PatternKind::Literal;
  truth.literal = "true";
  truth.literalValue = AstLiteral{true, ""};
  truth.type = boolean;
  PatternNode fallback;
  fallback.origin = origin("d_main", 11);
  fallback.id = PatternId{"p_match_fallback"};
  fallback.kind = PatternKind::Wildcard;
  fallback.type = boolean;
  value.patterns.nodes.insert(value.patterns.nodes.end(), {truth, fallback});

  value.statements.bodyNodes.insert(
      value.statements.bodyNodes.end(),
      {{origin("d_main"), StatementBodyId{"body_match_true"},
        StatementBodyKind::Control, "arm"},
       {origin("d_main"), StatementBodyId{"body_match_fallback"},
        StatementBodyKind::Control, "arm"}});
  value.statements.nodes = {
      statementNode("s_match", StatementKind::Match, 0, 9),
      statementNode("s_main_return", StatementKind::Return, 1, 12,
                    ExpressionId{"e_answer"}),
  };
  value.statements.edges = {
      {origin("d_main"), StatementBodyId{"body_main"}, StatementId{"s_match"},
       "statement"},
      {origin("d_main"), StatementBodyId{"body_main"},
       StatementId{"s_main_return"}, "statement"},
  };
  value.statements.expressionEdges = {
      {origin("d_main"), StatementId{"s_main_return"},
       ExpressionId{"e_answer"}, "value", 0},
  };
  const ControlId match{StatementId{"s_match"}};
  value.controls.matchRelations.push_back(
      {origin("d_main", 9), match, ExpressionId{"e_match_scrutinee"}});
  MatchArmRelation trueArm{origin("d_main", 10), MatchArmId{"ma_true"},
                           match, 0, PatternId{"p_match_true"}, std::nullopt,
                           ControlBodyId{StatementBodyId{"body_match_true"}}};
  trueArm.armRole.index = 0;
  MatchArmRelation fallbackArm{
      origin("d_main", 11), MatchArmId{"ma_fallback"}, match, 1,
      PatternId{"p_match_fallback"}, std::nullopt,
      ControlBodyId{StatementBodyId{"body_match_fallback"}}};
  fallbackArm.armRole.index = 1;
  value.controls.matchArms = {trueArm, fallbackArm};
  return value;
}

void printFailure(const SemanticDriverResult &result) {
  if (result.typeCheck)
    for (const auto &diagnostic : result.typeCheck->diagnostics)
      std::cerr << "type: " << diagnostic.message << " hir-expression="
                << (diagnostic.hirExpression
                        ? std::to_string(diagnostic.hirExpression->value)
                        : std::string("none"))
                << '\n';
  if (result.semanticPipeline)
    for (const auto &diagnostic : result.semanticPipeline->diagnostics)
      std::cerr << "pipeline: " << diagnostic.message << '\n';
  if (result.ownership)
    for (const auto &function : result.ownership->functions)
      for (const auto &diagnostic : function.diagnostics)
        std::cerr << "ownership: " << diagnostic.message << '\n';
  if (result.runtimeCallLowering)
    for (const auto &diagnostic : result.runtimeCallLowering->diagnostics)
      std::cerr << "runtime: " << diagnostic.message << '\n';
  if (result.llvmLowering)
    for (const auto &diagnostic : result.llvmLowering->diagnostics)
      std::cerr << "llvm: " << diagnostic.message << '\n';
}

void testProductionGraphsReachVerifiedLlvm() {
  auto value = fixture();
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, std::move(value.configuration));
  for (const auto &diagnostic : input.diagnostics)
    std::cerr << "builder: " << diagnostic.nodeId << ": " << diagnostic.message
              << '\n';
  expect(input.accepted(), "structured package graphs should build input");
  const auto result = input.run();
  expect(result.has_value(), "accepted input should invoke semantic driver");
  if (!result->accepted())
    printFailure(*result);
  expect(result->accepted(), "production input should reach verified LLVM");
  expect(result->semanticPipeline->module.mir.functions.size() == 2,
         "both function bodies should become semantic MIR CFGs");
  std::size_t userLocals = 0;
  std::size_t storageLive = 0;
  for (const auto &function : result->semanticPipeline->module.mir.functions) {
    for (const auto &local : function.locals)
      if (local.kind == MirLocalKind::User)
        ++userLocals;
    for (const auto &block : function.blocks)
      for (const auto &statement : block.statements)
        if (std::holds_alternative<MirStorageLiveStatement>(statement.payload))
          ++storageLive;
  }
  expect(userLocals == 2 && storageLive == 2,
         "var and let should each materialize real semantic MIR storage");
  const auto &ir = result->llvmLowering->ir;
  expect(ir.find("define i32 @\"production::bump\"(i32 %arg0)") !=
             std::string::npos,
         "LLVM should contain the parameterized bump function");
  expect(ir.find("define i32 @\"production::main\"()") != std::string::npos,
         "LLVM should contain main");
  expect(ir.find("call i32 @\"production::bump\"(i32 41)") != std::string::npos,
         "LLVM should preserve the real direct call");
}

void testNestedControlFlowReachesVerifiedLlvm() {
  auto value = nestedControlFixture();
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, std::move(value.configuration));
  for (const auto &diagnostic : input.diagnostics)
    std::cerr << "nested builder: " << diagnostic.nodeId << ": "
              << diagnostic.message << '\n';
  expect(input.accepted(), "nested if/while graph should build semantic input");
  const auto result = input.run();
  expect(result.has_value(), "nested control input should invoke driver");
  if (!result->accepted())
    printFailure(*result);
  expect(result->accepted(),
         "nested if/while/break/continue should reach verified LLVM");

  const MirFunction *main = nullptr;
  for (const auto &function : result->semanticPipeline->module.mir.functions)
    if (function.name.ends_with("main"))
      main = &function;
  expect(main != nullptr, "nested fixture should lower main MIR");
  std::size_t switches = 0;
  std::size_t gotos = 0;
  for (const auto &block : main->blocks) {
    switches +=
        std::holds_alternative<MirSwitchIntTerminator>(block.terminator.payload)
            ? 1U
            : 0U;
    gotos += std::holds_alternative<MirGotoTerminator>(block.terminator.payload)
                 ? 1U
                 : 0U;
  }
  expect(switches >= 3,
         "two while conditions and one if must remain real MIR switches");
  expect(gotos >= 5,
         "nested loop break/continue must remain explicit MIR edges");
  expect(verifySemanticIr(result->semanticPipeline->module).accepted(),
         "nested control MIR must satisfy the semantic verifier");
}

void testTryPropagationRetainsCallCleanup() {
  auto value = tryControlFixture();
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, std::move(value.configuration));
  for (const auto &diagnostic : input.diagnostics)
    std::cerr << "fallible branch builder: " << diagnostic.nodeId << ": "
              << diagnostic.message << '\n';
  expect(input.accepted(), "complete typed fallible branch contract should build input");
  const auto result = input.run();
  expect(result.has_value() && result->semanticPipeline.has_value(),
         "fallible branch input should reach semantic CFG lowering");
  if (!result->semanticPipeline->accepted())
    printFailure(*result);
  expect(result->semanticPipeline->accepted(),
         "fallible branch CFG should pass semantic pipeline verification");
  expect(verifySemanticIr(result->semanticPipeline->module).accepted(),
         "fallible branch CFG must pass the standalone semantic IR verifier");

  bool sawCleanup = false;
  bool sawTrySwitch = false;
  for (const auto &function : result->semanticPipeline->module.mir.functions) {
    if (!function.name.ends_with("main"))
      continue;
    for (const auto &block : function.blocks) {
      if (const auto *call =
              std::get_if<MirCallTerminator>(&block.terminator.payload))
        sawCleanup =
            sawCleanup || (call->cleanup.has_value() &&
                           call->cleanup->kind == MirEdgeKind::Cleanup);
      sawTrySwitch =
          sawTrySwitch || std::holds_alternative<MirSwitchIntTerminator>(
                              block.terminator.payload);
    }
  }
  expect(sawCleanup,
         "fallible branch source call must retain a typed MIR unwind cleanup edge");
  expect(sawTrySwitch,
         "fallible branch success discriminator must remain a real MIR switch");
}

void testOrderedMatchRelationsReachMirCfg() {
  auto value = matchControlFixture();
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, value.controls, std::move(value.configuration));
  for (const auto &diagnostic : input.diagnostics)
    std::cerr << "match builder: " << diagnostic.nodeId << ": "
              << diagnostic.message << '\n';
  expect(input.accepted(), "complete ordered match relations should build");
  const auto result = input.run();
  if (result && !result->accepted()) printFailure(*result);
  expect(result && result->accepted(),
         "typed match relations should reach verified LLVM");
  const auto function = std::find_if(
      result->semanticPipeline->module.mir.functions.begin(),
      result->semanticPipeline->module.mir.functions.end(),
      [](const auto &candidate) { return candidate.name.ends_with("main"); });
  expect(function != result->semanticPipeline->module.mir.functions.end() &&
             std::any_of(function->blocks.begin(), function->blocks.end(),
                         [](const auto &block) {
                           return std::holds_alternative<MirSwitchIntTerminator>(
                               block.terminator.payload);
                         }),
         "ordered match must remain a real MIR switch");
}

void testIncompleteForAndMatchContractsFailClosed() {
  for (const auto kind : {StatementKind::For, StatementKind::Match}) {
    auto value = nestedControlFixture();
    const auto statement = std::find_if(
        value.statements.nodes.begin(), value.statements.nodes.end(),
        [](const auto &node) { return node.id.value == "s_outer"; });
    statement->kind = kind;
    auto input = buildPackageSemanticInput(
        value.declarations, value.types, value.patterns, value.expressions,
        value.statements, std::move(value.configuration));
    expect(!input.accepted(),
           "incomplete for/match control contracts must fail closed");
    expect(std::any_of(
               input.diagnostics.begin(), input.diagnostics.end(),
               [](const auto &diagnostic) {
                 return diagnostic.code ==
                        PackageSemanticDiagnosticCode::InvalidControlContract;
               }),
           "for/match failure must use a stable control-contract diagnostic");
  }
}

void testMissingStructuredRoleFailsClosed() {
  auto value = fixture();
  value.expressions.edges.front().childRole = {};
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, std::move(value.configuration));
  expect(!input.accepted(), "missing childRole must fail before HIR lowering");
  expect(!input.run(), "rejected builder input must not invoke LLVM");
}

void testDanglingFunctionBodyFailsClosed() {
  auto value = fixture();
  value.configuration.functionBodies.front().body =
      StatementBodyId{"missing_body"};
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, std::move(value.configuration));
  expect(!input.accepted(), "dangling function/body id must fail closed");
}

void testAllocatorRuntimeSiteAddsOomCfg() {
  auto value = runtimeFixture("Allocator", "allocate", TypeId{"t_opaque_ptr"},
                              {TypeId{"t_u64"}, TypeId{"t_u64"}});
  auto input = buildPackageSemanticInput(
      value.declarations, value.types, value.patterns, value.expressions,
      value.statements, std::move(value.configuration));
  for (const auto &diagnostic : input.diagnostics)
    std::cerr << "allocator builder: " << diagnostic.nodeId << ": "
              << diagnostic.message << '\n';
  expect(input.accepted(), "typed Allocator.allocate should build input");
  expect(input.runtimeFunctions.size() == 1,
         "allocator call should resolve one runtime function binding");
  const auto registry = runtime::createDefaultRuntimeSymbolRegistry();
  const auto contract = registry.lookup(
      {runtime::RuntimeSemanticOwner::Allocator,
       runtime::RuntimeSemanticOperation::Allocate},
      runtime::RuntimeProfile::Hosted);
  expect(contract.accepted() && contract.contract &&
             input.runtimeFunctions.front().abi == contract.contract->abi,
         "runtime binding must snapshot the registry ABI exactly");

  const auto result = input.run();
  if (result && !result->accepted())
    printFailure(*result);
  expect(result && result->accepted(),
         "Allocator.allocate should pass the complete semantic driver");
  expect(result->runtimeCallLowering->calls.size() == 2 &&
             result->runtimeCallLowering->calls.front().semanticId ==
                 runtime::RuntimeSemanticId{
                     runtime::RuntimeSemanticOwner::Allocator,
                     runtime::RuntimeSemanticOperation::Allocate} &&
             result->runtimeCallLowering->calls.back().semanticId ==
                 runtime::RuntimeSemanticId{
                     runtime::RuntimeSemanticOwner::Oom,
                     runtime::RuntimeSemanticOperation::Abort},
         "allocator site should lower at its real block and append OOM");
}

void testVectorThreadAndTaskRuntimeSites() {
  struct Case {
    std::string owner;
    std::string operation;
    TypeId result;
    runtime::RuntimeSemanticOwner semanticOwner;
    runtime::RuntimeSemanticOperation semanticOperation;
  };
  const std::vector<Case> cases{
      {"Vec", "drop", TypeId{"t_unit"},
       runtime::RuntimeSemanticOwner::Vec,
       runtime::RuntimeSemanticOperation::Drop},
      {"Thread", "join", TypeId{"t_i32"},
       runtime::RuntimeSemanticOwner::Thread,
       runtime::RuntimeSemanticOperation::Join},
      {"Task", "cancel", TypeId{"t_i32"},
       runtime::RuntimeSemanticOwner::Task,
       runtime::RuntimeSemanticOperation::Cancel},
  };
  for (const auto &item : cases) {
    auto value = runtimeFixture(item.owner, item.operation, item.result,
                                {TypeId{"t_owner_ptr"}},
                                TypeId{"t_owner_ptr"});
    auto input = buildPackageSemanticInput(
        value.declarations, value.types, value.patterns, value.expressions,
        value.statements, std::move(value.configuration));
    expect(input.accepted(), "core runtime family should build typed input");
    const auto result = input.run();
    if (result && !result->accepted())
      printFailure(*result);
    expect(result && result->accepted() && result->runtimeCallLowering &&
               result->runtimeCallLowering->calls.size() == 1,
           "core runtime family should produce one real runtime site");
    const auto &call = result->runtimeCallLowering->calls.front();
    expect(call.semanticId == runtime::RuntimeSemanticId{item.semanticOwner,
                                                         item.semanticOperation},
           "runtime site should retain its typed semantic identity");
    const auto function = std::find_if(
        result->semanticPipeline->module.mir.functions.begin(),
        result->semanticPipeline->module.mir.functions.end(),
        [&](const auto &candidate) { return candidate.hirFunction == call.caller; });
    expect(function != result->semanticPipeline->module.mir.functions.end() &&
               std::any_of(function->blocks.begin(), function->blocks.end(),
                           [&](const auto &block) {
                             return block.id == call.block &&
                                    std::holds_alternative<MirCallTerminator>(
                                        block.terminator.payload);
                           }),
           "runtime site must name a real control-lowered call block");
  }
}

void testRuntimeProfileAndResolutionFailClosed() {
  auto profile = runtimeFixture("Vec", "drop", TypeId{"t_unit"},
                                {TypeId{"t_owner_ptr"}},
                                TypeId{"t_owner_ptr"});
  auto profileInput = buildPackageSemanticInput(
      profile.declarations, profile.types, profile.patterns,
      profile.expressions, profile.statements, std::move(profile.configuration));
  profileInput.driverOptions.runtimeCallLowering.profile =
      runtime::RuntimeProfile::Freestanding;
  const auto profileResult = profileInput.run();
  expect(profileResult &&
             profileResult->failedStage ==
                 SemanticDriverStage::RuntimeCallLowering &&
             profileResult->runtimeCallLowering &&
             !profileResult->runtimeCallLowering->accepted(),
         "runtime profile rejection must stop at runtime lowering");

  auto unknown = runtimeFixture("Vec", "mystery", TypeId{"t_unit"},
                                {TypeId{"t_owner_ptr"}},
                                TypeId{"t_owner_ptr"});
  auto unknownInput = buildPackageSemanticInput(
      unknown.declarations, unknown.types, unknown.patterns,
      unknown.expressions, unknown.statements, std::move(unknown.configuration));
  expect(!unknownInput.accepted() &&
             std::any_of(unknownInput.diagnostics.begin(),
                         unknownInput.diagnostics.end(), [](const auto &item) {
                           return item.code ==
                                  PackageSemanticDiagnosticCode::
                                      RuntimeCallResolution;
                         }),
         "unknown core runtime operation must fail closed stably");

  auto ordinary = fixture();
  for (auto &declaration : ordinary.declarations.nodes)
    if (declaration.id.value == "d_bump")
      declaration.name = "drop";
  for (auto &node : ordinary.expressions.nodes)
    if (node.id.value == "e_callee")
      node.name = AstName{"drop"};
  auto ordinaryInput = buildPackageSemanticInput(
      ordinary.declarations, ordinary.types, ordinary.patterns,
      ordinary.expressions, ordinary.statements,
      std::move(ordinary.configuration));
  expect(ordinaryInput.accepted() && ordinaryInput.runtimeFunctions.empty(),
         "ordinary user function with runtime-like operation name is not runtime");
  const auto ordinaryResult = ordinaryInput.run();
  expect(ordinaryResult && ordinaryResult->accepted() &&
             ordinaryResult->runtimeCallLowering->calls.empty(),
         "ordinary user call must reach LLVM without runtime rewriting");
}

} // namespace

int main() {
  try {
    testProductionGraphsReachVerifiedLlvm();
    testNestedControlFlowReachesVerifiedLlvm();
    testTryPropagationRetainsCallCleanup();
    testOrderedMatchRelationsReachMirCfg();
    testIncompleteForAndMatchContractsFailClosed();
    testMissingStructuredRoleFailsClosed();
    testDanglingFunctionBodyFailsClosed();
    testAllocatorRuntimeSiteAddsOomCfg();
    testVectorThreadAndTaskRuntimeSites();
    testRuntimeProfileAndResolutionFailClosed();
  } catch (const std::exception &error) {
    std::cerr << "package_semantic_input_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "package_semantic_input_test: PASS\n";
  return 0;
}
