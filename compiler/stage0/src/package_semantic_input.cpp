#include "package_semantic_input.h"

#include "mir_cfg_lowering.h"
#include "package_type_materialization.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

namespace zeno::stage0::semantic {
namespace {

struct FunctionInput {
  std::string declaration;
  std::string body;
  std::string name;
  std::map<std::string, std::uint32_t> locals;
  std::map<std::uint32_t, std::string> localNames;
  std::vector<std::string> bodies;
};

struct ExpressionRelation {
  AstChildRole childRole;
  ExpressionId child;
};

struct StatementInput {
  StatementId id;
  AstOrigin origin;
  StatementKind kind = StatementKind::Unknown;
  std::size_t index = 0;
  std::optional<ExpressionId> expression;
  std::optional<TypeId> type;
  std::optional<PatternId> pattern;
};

struct StatementBodyRelation {
  std::string role;
  std::size_t index = 0;
  StatementBodyId child;
};

struct BuilderState {
  std::unordered_map<std::string, HirTypeId> types;
  std::unordered_map<std::string, HirDeclarationId> declarations;
  std::unordered_map<std::string, HirFunctionId> functions;
  std::unordered_map<std::string, std::string> functionByName;
  std::unordered_map<std::string, FunctionInput> functionsByDeclaration;
  std::unordered_map<std::string, std::string> functionByBody;
  std::unordered_map<std::string, ExpressionNode> expressionNodes;
  std::unordered_map<std::string, PatternNode> patternNodes;
  std::unordered_map<std::string, StatementNode> statementNodes;
  std::unordered_map<std::string, StatementBodyNode> statementBodyNodes;
  std::unordered_map<std::string, std::vector<StatementInput>> bodyItems;
  std::unordered_map<std::string, std::vector<StatementExpressionEdge>>
      statementExpressions;
  std::unordered_map<std::string, std::vector<StatementBodyRelation>>
      statementBodies;
  std::unordered_map<std::string, std::string> bodyOwners;
  std::unordered_map<std::string, std::vector<ExpressionRelation>> exprEdges;
  ControlGraph controls;
  std::unordered_map<std::string, HirTypeId> expressionTypes;
  std::unordered_map<std::string, HirFunctionId> runtimeCallTargets;
  std::unordered_map<std::uint32_t, std::uint32_t> patternLocals;
  std::unordered_map<std::string, std::string> sourceText;
  std::optional<HirTypeId> unitType;
  std::optional<HirTypeId> boolType;
  std::optional<HirTypeId> neverType;
};

using RuntimeOwner = runtime::RuntimeSemanticOwner;
using RuntimeOperation = runtime::RuntimeSemanticOperation;

std::optional<RuntimeOwner> runtimeOwner(std::string_view name) {
  static constexpr std::pair<std::string_view, RuntimeOwner> owners[] = {
      {"Allocator", RuntimeOwner::Allocator},
      {"Vec", RuntimeOwner::Vec},
      {"String", RuntimeOwner::String},
      {"Map", RuntimeOwner::Map},
      {"Set", RuntimeOwner::Set},
      {"Box", RuntimeOwner::Box},
      {"Thread", RuntimeOwner::Thread},
      {"Mutex", RuntimeOwner::Mutex},
      {"Atomic", RuntimeOwner::AtomicU64},
      {"Task", RuntimeOwner::Task},
  };
  const auto found = std::find_if(std::begin(owners), std::end(owners),
                                  [&](const auto &item) {
                                    return item.first == name;
                                  });
  return found == std::end(owners) ? std::optional<RuntimeOwner>{}
                                   : std::optional{found->second};
}

std::optional<RuntimeOperation> runtimeOperation(RuntimeOwner owner,
                                                 std::string_view name) {
  using Entry = std::tuple<RuntimeOwner, std::string_view, RuntimeOperation>;
  static constexpr Entry operations[] = {
      {RuntimeOwner::Allocator, "allocate", RuntimeOperation::Allocate},
      {RuntimeOwner::Allocator, "deallocate", RuntimeOperation::Deallocate},
      {RuntimeOwner::Allocator, "reallocate", RuntimeOperation::Reallocate},
      {RuntimeOwner::Allocator, "defaultAllocator",
       RuntimeOperation::DefaultAllocator},
      {RuntimeOwner::Vec, "init", RuntimeOperation::Init},
      {RuntimeOwner::Vec, "initDefault", RuntimeOperation::InitDefault},
      {RuntimeOwner::Vec, "reserve", RuntimeOperation::Reserve},
      {RuntimeOwner::Vec, "tryReserve", RuntimeOperation::TryReserve},
      {RuntimeOwner::Vec, "push", RuntimeOperation::Push},
      {RuntimeOwner::Vec, "cloneBytes", RuntimeOperation::CloneBytes},
      {RuntimeOwner::Vec, "drop", RuntimeOperation::Drop},
      {RuntimeOwner::String, "init", RuntimeOperation::Init},
      {RuntimeOwner::String, "initDefault", RuntimeOperation::InitDefault},
      {RuntimeOwner::String, "reserve", RuntimeOperation::Reserve},
      {RuntimeOwner::String, "tryReserve", RuntimeOperation::TryReserve},
      {RuntimeOwner::String, "push", RuntimeOperation::Push},
      {RuntimeOwner::String, "cloneBytes", RuntimeOperation::CloneBytes},
      {RuntimeOwner::String, "drop", RuntimeOperation::Drop},
      {RuntimeOwner::Map, "init", RuntimeOperation::Init},
      {RuntimeOwner::Map, "initDefault", RuntimeOperation::InitDefault},
      {RuntimeOwner::Map, "reserve", RuntimeOperation::Reserve},
      {RuntimeOwner::Map, "tryReserve", RuntimeOperation::TryReserve},
      {RuntimeOwner::Map, "drop", RuntimeOperation::Drop},
      {RuntimeOwner::Map, "lookup", RuntimeOperation::Lookup},
      {RuntimeOwner::Map, "insert", RuntimeOperation::Insert},
      {RuntimeOwner::Map, "remove", RuntimeOperation::Remove},
      {RuntimeOwner::Map, "cloneBytes", RuntimeOperation::CloneBytes},
      {RuntimeOwner::Set, "init", RuntimeOperation::Init},
      {RuntimeOwner::Set, "initDefault", RuntimeOperation::InitDefault},
      {RuntimeOwner::Set, "reserve", RuntimeOperation::Reserve},
      {RuntimeOwner::Set, "tryReserve", RuntimeOperation::TryReserve},
      {RuntimeOwner::Set, "drop", RuntimeOperation::Drop},
      {RuntimeOwner::Set, "lookup", RuntimeOperation::Lookup},
      {RuntimeOwner::Set, "insert", RuntimeOperation::Insert},
      {RuntimeOwner::Set, "remove", RuntimeOperation::Remove},
      {RuntimeOwner::Set, "cloneBytes", RuntimeOperation::CloneBytes},
      {RuntimeOwner::Box, "initCopy", RuntimeOperation::InitCopy},
      {RuntimeOwner::Box, "initCopyDefault", RuntimeOperation::InitCopyDefault},
      {RuntimeOwner::Box, "cloneBytes", RuntimeOperation::CloneBytes},
      {RuntimeOwner::Box, "drop", RuntimeOperation::Drop},
      {RuntimeOwner::Thread, "spawn", RuntimeOperation::Spawn},
      {RuntimeOwner::Thread, "join", RuntimeOperation::Join},
      {RuntimeOwner::Thread, "detach", RuntimeOperation::Detach},
      {RuntimeOwner::Mutex, "create", RuntimeOperation::Create},
      {RuntimeOwner::Mutex, "destroy", RuntimeOperation::Destroy},
      {RuntimeOwner::Mutex, "lock", RuntimeOperation::Lock},
      {RuntimeOwner::Mutex, "tryLock", RuntimeOperation::TryLock},
      {RuntimeOwner::Mutex, "unlock", RuntimeOperation::Unlock},
      {RuntimeOwner::AtomicU64, "init", RuntimeOperation::AtomicInit},
      {RuntimeOwner::AtomicU64, "load", RuntimeOperation::AtomicLoad},
      {RuntimeOwner::AtomicU64, "store", RuntimeOperation::AtomicStore},
      {RuntimeOwner::AtomicU64, "exchange", RuntimeOperation::AtomicExchange},
      {RuntimeOwner::AtomicU64, "compareExchange",
       RuntimeOperation::AtomicCompareExchange},
      {RuntimeOwner::AtomicU64, "fetchAdd", RuntimeOperation::AtomicFetchAdd},
      {RuntimeOwner::AtomicU64, "fetchSub", RuntimeOperation::AtomicFetchSub},
      {RuntimeOwner::Task, "spawn", RuntimeOperation::Spawn},
      {RuntimeOwner::Task, "join", RuntimeOperation::Join},
      {RuntimeOwner::Task, "joinTimeout", RuntimeOperation::JoinTimeout},
      {RuntimeOwner::Task, "cancel", RuntimeOperation::Cancel},
      {RuntimeOwner::Task, "detach", RuntimeOperation::Detach},
      {RuntimeOwner::Task, "cancelRequested",
       RuntimeOperation::CancelRequested},
      {RuntimeOwner::Task, "cancellationPoint",
       RuntimeOperation::CancellationPoint},
  };
  const auto found = std::find_if(
      std::begin(operations), std::end(operations), [&](const auto &item) {
        return std::get<0>(item) == owner && std::get<1>(item) == name;
      });
  return found == std::end(operations)
             ? std::optional<RuntimeOperation>{}
             : std::optional{std::get<2>(*found)};
}

bool callableDeclaration(DeclarationKind kind) {
  return kind == DeclarationKind::Function || kind == DeclarationKind::Extern ||
         kind == DeclarationKind::InterfaceMethod ||
         kind == DeclarationKind::ImplMethod || kind == DeclarationKind::Destroy;
}

std::optional<std::string_view> pathLast(const AstPath &path) {
  return path.segments.empty()
             ? std::optional<std::string_view>{}
             : std::optional<std::string_view>{path.segments.back().value};
}

std::optional<RuntimeOwner> ownerFromPath(const AstPath &path,
                                         std::string_view operation) {
  if (path.segments.empty())
    return std::nullopt;
  if (path.segments.back().value == operation && path.segments.size() >= 2)
    return runtimeOwner(path.segments[path.segments.size() - 2].value);
  return runtimeOwner(path.segments.back().value);
}

SourceSpan spanFor(const AstOrigin &origin,
                   const std::unordered_map<std::string, std::string> &sources,
                   std::size_t length = 1) {
  const auto line = static_cast<std::uint32_t>(std::max(origin.line, 1));
  const auto column = static_cast<std::uint32_t>(std::max(origin.column, 1));
  std::size_t offset = 0;
  const auto source = sources.find(origin.file);
  if (source != sources.end()) {
    for (int current = 1; current < origin.line; ++current) {
      const auto newline = source->second.find('\n', offset);
      if (newline == std::string::npos) {
        offset = 0;
        break;
      }
      offset = newline + 1;
    }
    offset += static_cast<std::size_t>(std::max(origin.column - 1, 0));
    offset = std::min(offset, source->second.size());
    length = std::min(length, source->second.size() - offset);
  }
  return {origin.file.empty() ? std::string("<unknown>") : origin.file,
          {static_cast<std::uint32_t>(offset), line, column},
          {static_cast<std::uint32_t>(offset + length), line,
           static_cast<std::uint32_t>(column + length)}};
}

void diagnose(PackageSemanticInput &result, PackageSemanticDiagnosticCode code,
              std::string node, const AstOrigin &origin, std::string message) {
  result.diagnostics.push_back({code, std::move(node),
                                spanFor(origin, result.package.sources),
                                std::move(message)});
}

std::optional<std::string> normalizedRole(const ExpressionEdge &edge) {
  const auto simple = [&](std::string value) -> std::optional<std::string> {
    if (edge.childRole.index || edge.childRole.name)
      return std::nullopt;
    return value;
  };
  switch (edge.childRole.kind) {
  case AstChildRoleKind::Operand:
    return simple("operand");
  case AstChildRoleKind::Left:
    return simple("left");
  case AstChildRoleKind::Right:
    return simple("right");
  case AstChildRoleKind::Target:
    return simple("target");
  case AstChildRoleKind::Value:
    return simple("value");
  case AstChildRoleKind::Callee:
    return simple("callee");
  case AstChildRoleKind::Receiver:
    return simple("receiver");
  case AstChildRoleKind::Argument:
    if (!edge.childRole.index || edge.childRole.name)
      return std::nullopt;
    return "arg" + std::to_string(*edge.childRole.index);
  default:
    return std::nullopt;
  }
}

std::optional<RuntimeOwner>
ownerFromType(const TypeGraph &types, const TypeId &id,
              std::set<std::string> &active) {
  if (!active.insert(id.value).second)
    return std::nullopt;
  const auto node = std::find_if(types.nodes.begin(), types.nodes.end(),
                                 [&](const auto &item) { return item.id == id; });
  if (node == types.nodes.end())
    return std::nullopt;
  if (node->path) {
    if (const auto name = pathLast(*node->path))
      if (const auto owner = runtimeOwner(*name))
        return owner;
  }
  if (const auto owner = runtimeOwner(node->name))
    return owner;
  if (node->resolvedType)
    if (const auto owner = ownerFromType(types, *node->resolvedType, active))
      return owner;
  for (const auto &edge : types.edges) {
    if (edge.parent != id ||
        (edge.childRole.kind != AstChildRoleKind::Referent &&
         edge.role != "referent"))
      continue;
    if (const auto owner = ownerFromType(types, edge.child, active))
      return owner;
  }
  return std::nullopt;
}

std::optional<RuntimeOwner> ownerFromType(const TypeGraph &types,
                                          const TypeId &id) {
  std::set<std::string> active;
  return ownerFromType(types, id, active);
}

std::optional<HirBinaryOperator> binaryOperator(ExpressionOperator operation) {
  switch (operation) {
  case ExpressionOperator::Add:
    return HirBinaryOperator::Add;
  case ExpressionOperator::Subtract:
    return HirBinaryOperator::Subtract;
  case ExpressionOperator::Multiply:
    return HirBinaryOperator::Multiply;
  case ExpressionOperator::Divide:
    return HirBinaryOperator::Divide;
  case ExpressionOperator::Remainder:
    return HirBinaryOperator::Remainder;
  case ExpressionOperator::Equal:
    return HirBinaryOperator::Equal;
  case ExpressionOperator::NotEqual:
    return HirBinaryOperator::NotEqual;
  case ExpressionOperator::Less:
    return HirBinaryOperator::Less;
  case ExpressionOperator::LessEqual:
    return HirBinaryOperator::LessEqual;
  case ExpressionOperator::Greater:
    return HirBinaryOperator::Greater;
  case ExpressionOperator::GreaterEqual:
    return HirBinaryOperator::GreaterEqual;
  case ExpressionOperator::LogicalAnd:
    return HirBinaryOperator::LogicalAnd;
  case ExpressionOperator::LogicalOr:
    return HirBinaryOperator::LogicalOr;
  case ExpressionOperator::BitAnd:
    return HirBinaryOperator::BitAnd;
  case ExpressionOperator::BitOr:
    return HirBinaryOperator::BitOr;
  case ExpressionOperator::BitXor:
    return HirBinaryOperator::BitXor;
  case ExpressionOperator::ShiftLeft:
    return HirBinaryOperator::ShiftLeft;
  case ExpressionOperator::ShiftRight:
    return HirBinaryOperator::ShiftRight;
  default:
    return std::nullopt;
  }
}

std::optional<HirAssignmentOperator>
assignmentOperator(ExpressionOperator operation) {
  switch (operation) {
  case ExpressionOperator::Assign:
    return HirAssignmentOperator::Assign;
  case ExpressionOperator::AddAssign:
    return HirAssignmentOperator::Add;
  case ExpressionOperator::SubtractAssign:
    return HirAssignmentOperator::Subtract;
  case ExpressionOperator::MultiplyAssign:
    return HirAssignmentOperator::Multiply;
  case ExpressionOperator::DivideAssign:
    return HirAssignmentOperator::Divide;
  case ExpressionOperator::RemainderAssign:
    return HirAssignmentOperator::Remainder;
  case ExpressionOperator::BitAndAssign:
    return HirAssignmentOperator::BitAnd;
  case ExpressionOperator::BitOrAssign:
    return HirAssignmentOperator::BitOr;
  case ExpressionOperator::BitXorAssign:
    return HirAssignmentOperator::BitXor;
  case ExpressionOperator::ShiftLeftAssign:
    return HirAssignmentOperator::ShiftLeft;
  case ExpressionOperator::ShiftRightAssign:
    return HirAssignmentOperator::ShiftRight;
  default:
    return std::nullopt;
  }
}

HirConstValue literalValue(const AstLiteral &literal) {
  return std::visit([](const auto &value) -> HirConstValue { return value; },
                    literal.value);
}

const ExpressionId *expressionChild(const ExpressionEdge &edge) {
  return std::get_if<ExpressionId>(&edge.child);
}

const ExpressionRelation *oneEdge(const BuilderState &state,
                                  std::string_view parent,
                                  AstChildRoleKind role) {
  const auto found = state.exprEdges.find(std::string(parent));
  if (found == state.exprEdges.end())
    return nullptr;
  const ExpressionRelation *result = nullptr;
  for (const auto &edge : found->second) {
    if (edge.childRole.kind != role)
      continue;
    if (result != nullptr)
      return nullptr;
    result = &edge;
  }
  return result;
}

std::optional<ExpressionId> statementExpression(const StatementGraph &graph,
                                                const StatementNode &statement,
                                                std::string_view role) {
  const StatementExpressionEdge *result = nullptr;
  for (const auto &edge : graph.expressionEdges) {
    if (edge.parent != statement.id || edge.role != role || edge.index != 0)
      continue;
    if (result != nullptr)
      return std::nullopt;
    result = &edge;
  }
  if (result)
    return result->child;
  return statement.expression;
}

const StatementExpressionEdge *
oneStatementExpression(const BuilderState &state, std::string_view statement,
                       std::string_view role, std::size_t index = 0) {
  const auto found = state.statementExpressions.find(std::string(statement));
  if (found == state.statementExpressions.end())
    return nullptr;
  const StatementExpressionEdge *result = nullptr;
  for (const auto &edge : found->second) {
    if (edge.role != role || edge.index != index)
      continue;
    if (result != nullptr)
      return nullptr;
    result = &edge;
  }
  return result;
}

const StatementBodyRelation *oneStatementBody(const BuilderState &state,
                                              std::string_view statement,
                                              std::string_view role,
                                              std::size_t index = 0) {
  const auto found = state.statementBodies.find(std::string(statement));
  if (found == state.statementBodies.end())
    return nullptr;
  const StatementBodyRelation *result = nullptr;
  for (const auto &edge : found->second) {
    if (edge.role != role || edge.index != index)
      continue;
    if (result != nullptr)
      return nullptr;
    result = &edge;
  }
  return result;
}

bool hasStatementBodyRole(const BuilderState &state, std::string_view statement,
                          std::string_view role) {
  const auto found = state.statementBodies.find(std::string(statement));
  return found != state.statementBodies.end() &&
         std::any_of(found->second.begin(), found->second.end(),
                     [&](const auto &edge) { return edge.role == role; });
}

bool sameControl(const ControlId &control, const StatementInput &statement) {
  const auto *id = std::get_if<StatementId>(&control);
  return id != nullptr && *id == statement.id;
}

const ForControlRelation *forRelation(const BuilderState &state,
                                      const StatementInput &statement) {
  const ForControlRelation *result = nullptr;
  for (const auto &relation : state.controls.forRelations) {
    if (relation.origin.owner != statement.origin.owner ||
        !sameControl(relation.iterator, statement))
      continue;
    if (result != nullptr) return nullptr;
    result = &relation;
  }
  return result;
}

const MatchControlRelation *matchRelation(const BuilderState &state,
                                          const StatementInput &statement) {
  const MatchControlRelation *result = nullptr;
  for (const auto &relation : state.controls.matchRelations) {
    if (relation.origin.owner != statement.origin.owner ||
        !sameControl(relation.match, statement))
      continue;
    if (result != nullptr) return nullptr;
    result = &relation;
  }
  return result;
}

std::vector<const MatchArmRelation *>
matchArms(const BuilderState &state, const StatementInput &statement) {
  std::vector<const MatchArmRelation *> result;
  for (const auto &arm : state.controls.matchArms)
    if (arm.origin.owner == statement.origin.owner &&
        sameControl(arm.match, statement))
      result.push_back(&arm);
  std::sort(result.begin(), result.end(), [](const auto *left,
                                             const auto *right) {
    return left->index < right->index;
  });
  return result;
}

const StatementBodyId *statementBody(const ControlBodyId &body) {
  return std::get_if<StatementBodyId>(&body);
}

SemanticPipelineDiagnostic gateDiagnostic(const SourceSpan &span,
                                          std::string id, std::string message) {
  return {SemanticPipelineDiagnosticCode::HirGateRejected,
          SemanticPipelineDiagnosticSeverity::Error,
          SemanticPipelineStage::HirGate,
          SemanticPipelineNodeKind::Statement,
          std::move(id),
          span,
          std::move(message)};
}

bool materializeControlFunction(
    HirModule &hir, const SemanticPipelineMappings &mappings,
    const BuilderState &state, const FunctionInput &input,
    HirFunctionId functionId,
    std::vector<SemanticControlDiagnostic> &diagnostics) {
  if (functionId.value >= hir.functions.size())
    return false;
  auto *function = &hir.functions.at(functionId.value);
  const auto mappedExpression =
      [&](ExpressionId source) -> std::optional<HirExpressionId> {
    const auto found = mappings.expressions.find(source.value);
    return found == mappings.expressions.end()
               ? std::optional<HirExpressionId>{}
               : std::optional{found->second};
  };
  const auto addExpression = [&](const SourceSpan &span, HirTypeId type,
                                 HirExpressionPayload payload) {
    const HirExpressionId id{
        static_cast<std::uint32_t>(hir.expressions.size())};
    hir.expressions.push_back(
        {id, span, type, AccessMode::Read, std::move(payload)});
    return id;
  };
  const auto reject = [&](const StatementInput &statement,
                          std::string message) {
    diagnostics.push_back({SemanticControlDiagnosticCode::ResolverFailure,
                           std::nullopt, statement.id,
                           spanFor(statement.origin, state.sourceText),
                           std::move(message)});
  };

  std::unordered_map<std::string, HirBodyId> bodies;
  for (const auto &sourceBody : input.bodies) {
    const auto node = state.statementBodyNodes.find(sourceBody);
    const SourceSpan bodySpan =
        node == state.statementBodyNodes.end()
            ? function->span
            : spanFor(node->second.origin, state.sourceText);
    const HirBodyId id{static_cast<std::uint32_t>(hir.bodies.size())};
    hir.bodies.push_back({id, bodySpan, {}, std::nullopt});
    bodies.emplace(sourceBody, id);
  }
  if (!bodies.contains(input.body))
    return false;
  function = &hir.functions.at(functionId.value);
  function->body = bodies.at(input.body);

  for (const auto &sourceBody : input.bodies) {
    const auto items = state.bodyItems.find(sourceBody);
    if (items == state.bodyItems.end())
      continue;
    auto &body = hir.bodies.at(bodies.at(sourceBody).value);
    for (const auto &statement : items->second) {
      const auto statementSpan = spanFor(statement.origin, state.sourceText);
      switch (statement.kind) {
      case StatementKind::Let:
      case StatementKind::Var: {
        const auto initializer = statement.expression
                                     ? mappedExpression(*statement.expression)
                                     : std::optional<HirExpressionId>{};
        const auto pattern =
            statement.pattern ? mappings.patterns.find(statement.pattern->value)
                              : mappings.patterns.end();
        if (!initializer || !statement.pattern ||
            pattern == mappings.patterns.end()) {
          reject(statement, "let/var ids did not map into control HIR");
          continue;
        }
        std::optional<HirTypeId> annotation;
        if (statement.type) {
          const auto type = mappings.types.find(statement.type->value);
          if (type == mappings.types.end()) {
            reject(statement,
                   "let/var annotation did not map into control HIR");
            continue;
          }
          annotation = type->second;
        }
        body.statements.push_back(
            {statementSpan,
             HirLetStatement{pattern->second, annotation, *initializer,
                             statement.kind == StatementKind::Var}});
        break;
      }
      case StatementKind::Assignment:
      case StatementKind::Expr: {
        const auto value = statement.expression
                               ? mappedExpression(*statement.expression)
                               : std::optional<HirExpressionId>{};
        if (!value) {
          reject(statement,
                 "statement expression did not map into control HIR");
          continue;
        }
        body.statements.push_back(
            {statementSpan, HirExpressionStatement{*value}});
        break;
      }
      case StatementKind::Return: {
        const auto value = statement.expression
                               ? mappedExpression(*statement.expression)
                               : std::optional<HirExpressionId>{};
        if (!value || !state.neverType) {
          reject(statement, "return ids did not map into control HIR");
          continue;
        }
        body.tail =
            addExpression(statementSpan, *state.neverType,
                          HirControlExpression{*value, std::monostate{}});
        break;
      }
      case StatementKind::If: {
        const auto *conditionEdge =
            oneStatementExpression(state, statement.id.value, "condition");
        const auto *thenEdge =
            oneStatementBody(state, statement.id.value, "then");
        const auto *elseEdge =
            oneStatementBody(state, statement.id.value, "else");
        const auto condition = conditionEdge
                                   ? mappedExpression(conditionEdge->child)
                                   : std::optional<HirExpressionId>{};
        if (!condition || !thenEdge || !state.unitType ||
            !bodies.contains(thenEdge->child.value) ||
            (elseEdge && !bodies.contains(elseEdge->child.value))) {
          reject(statement, "if ids did not map into control HIR");
          continue;
        }
        const auto expression = addExpression(
            statementSpan, *state.unitType,
            HirIfExpression{
                *condition, bodies.at(thenEdge->child.value),
                elseEdge ? std::optional{bodies.at(elseEdge->child.value)}
                         : std::nullopt});
        body.statements.push_back(
            {statementSpan, HirExpressionStatement{expression}});
        break;
      }
      case StatementKind::While: {
        const auto *conditionEdge =
            oneStatementExpression(state, statement.id.value, "condition");
        const auto *loopEdge =
            oneStatementBody(state, statement.id.value, "body");
        const auto condition = conditionEdge
                                   ? mappedExpression(conditionEdge->child)
                                   : std::optional<HirExpressionId>{};
        if (!condition || !loopEdge || !state.unitType ||
            !bodies.contains(loopEdge->child.value)) {
          reject(statement, "while ids did not map into control HIR");
          continue;
        }
        const auto expression = addExpression(
            statementSpan, *state.unitType,
            HirControlExpression{
                std::nullopt,
                HirWhileExpression{*condition,
                                   bodies.at(loopEdge->child.value)}});
        body.statements.push_back(
            {statementSpan, HirExpressionStatement{expression}});
        break;
      }
      case StatementKind::Break:
      case StatementKind::Continue: {
        if (!state.neverType) {
          reject(statement, "loop transfer has no Never type");
          continue;
        }
        HirControlKind control = statement.kind == StatementKind::Break
                                     ? HirControlKind{HirBreakExpression{}}
                                     : HirControlKind{HirContinueExpression{}};
        body.tail = addExpression(
            statementSpan, *state.neverType,
            HirControlExpression{std::nullopt, std::move(control)});
        break;
      }
      case StatementKind::Try: {
        const auto *sourceEdge =
            oneStatementExpression(state, statement.id.value, "operand");
        const auto *conditionEdge =
            oneStatementExpression(state, statement.id.value, "condition");
        const auto *successEdge =
            oneStatementExpression(state, statement.id.value, "value", 0);
        const auto *errorEdge =
            oneStatementExpression(state, statement.id.value, "value", 1);
        const auto *successBody =
            oneStatementBody(state, statement.id.value, "then");
        const auto pattern =
            statement.pattern ? mappings.patterns.find(statement.pattern->value)
                              : mappings.patterns.end();
        const auto source = sourceEdge ? mappedExpression(sourceEdge->child)
                                       : std::optional<HirExpressionId>{};
        const auto condition = conditionEdge
                                   ? mappedExpression(conditionEdge->child)
                                   : std::optional<HirExpressionId>{};
        const auto success = successEdge ? mappedExpression(successEdge->child)
                                         : std::optional<HirExpressionId>{};
        const auto error = errorEdge ? mappedExpression(errorEdge->child)
                                     : std::optional<HirExpressionId>{};
        if (!source || !condition || !success || !error || !successBody ||
            !statement.pattern || pattern == mappings.patterns.end() ||
            !state.unitType || !bodies.contains(successBody->child.value)) {
          reject(statement, "fallible branch ids did not map into control HIR");
          continue;
        }
        const auto expression = addExpression(
            statementSpan, *state.unitType,
            HirControlExpression{
                std::nullopt,
                HirTryExpression{
                    *source, *condition,
                    HirTryBranch{pattern->second, *success,
                                 bodies.at(successBody->child.value)},
                    HirTryPropagation{*error}}});
        body.statements.push_back(
            {statementSpan, HirExpressionStatement{expression}});
        break;
      }
      case StatementKind::Match: {
        const auto *relation = matchRelation(state, statement);
        const auto source = relation == nullptr
                                ? std::optional<HirExpressionId>{}
                                : mappedExpression(relation->scrutinee);
        std::vector<HirMatchArm> hirArms;
        bool valid = source.has_value() && state.unitType.has_value();
        for (const auto *arm : matchArms(state, statement)) {
          const auto pattern = mappings.patterns.find(arm->pattern.value);
          const auto *sourceBody = statementBody(arm->body);
          const auto guard = arm->guard ? mappedExpression(*arm->guard)
                                        : std::optional<HirExpressionId>{};
          if (pattern == mappings.patterns.end() || sourceBody == nullptr ||
              !bodies.contains(sourceBody->value) ||
              (arm->guard.has_value() && !guard.has_value())) {
            valid = false;
            break;
          }
          hirArms.push_back(
              {spanFor(arm->origin, state.sourceText), pattern->second, guard,
               bodies.at(sourceBody->value)});
        }
        if (!valid || hirArms.empty()) {
          reject(statement, "match relation ids did not map into control HIR");
          continue;
        }
        const auto expression = addExpression(
            statementSpan, *state.unitType,
            HirMatchExpression{*source, std::move(hirArms)});
        body.statements.push_back(
            {statementSpan, HirExpressionStatement{expression}});
        break;
      }
      case StatementKind::MatchArm:
        break;
      default:
        reject(statement, "unsupported statement reached control HIR builder");
        break;
      }
    }
  }
  return diagnostics.empty();
}

std::vector<RuntimeCallSite> runtimeCallSites(
    const SemanticIrModule &module,
    const std::vector<PackageRuntimeFunctionBinding> &bindings) {
  std::vector<RuntimeCallSite> sites;
  for (const auto &function : module.mir.functions) {
    for (const auto &block : function.blocks) {
      const auto *call =
          std::get_if<MirCallTerminator>(&block.terminator.payload);
      const auto *callee = call == nullptr
                               ? nullptr
                               : std::get_if<MirFunctionOperand>(&call->callee);
      if (callee == nullptr)
        continue;
      const auto binding = std::find_if(
          bindings.begin(), bindings.end(), [&](const auto &candidate) {
            return candidate.function == callee->function;
          });
      if (binding == bindings.end())
        continue;
      sites.push_back({function.hirFunction, block.id,
                       binding->semanticId, binding->abi});
    }
  }
  std::sort(sites.begin(), sites.end(), [](const auto &left, const auto &right) {
    return std::tie(left.caller, left.block, left.semanticId) <
           std::tie(right.caller, right.block, right.semanticId);
  });
  return sites;
}

} // namespace

std::optional<SemanticDriverResult> PackageSemanticInput::run() const {
  if (!accepted())
    return std::nullopt;
  auto discovery = runSemanticDriver(
      {declarations, types, patterns, expressions, statements, sources,
       package, expressionResolvers, driverOptions, {}});
  if (runtimeFunctions.empty() || !discovery.semanticPipeline ||
      !discovery.semanticPipeline->accepted())
    return discovery;

  auto sites = runtimeCallSites(discovery.semanticPipeline->module,
                                runtimeFunctions);
  if (sites.empty())
    return discovery;
  SemanticDriverRequest runtimeRequest{
      declarations, types, patterns, expressions, statements, sources,
      package, expressionResolvers, driverOptions, std::move(sites)};
  return runSemanticDriver(runtimeRequest);
}

PackageSemanticInput
buildPackageSemanticInput(const DeclarationGraph &declarations,
                          const TypeGraph &types, const PatternGraph &patterns,
                          const ExpressionGraph &expressions,
                          const StatementGraph &statements,
                          const ControlGraph &controls,
                          PackageSemanticConfiguration configuration) {
  PackageSemanticInput result;
  auto materialized = materializePackageTypes(
      declarations, types, patterns, expressions, statements);
  result.declarations = std::move(materialized.declarations);
  result.types = std::move(materialized.types);
  result.patterns = std::move(materialized.patterns);
  result.expressions = std::move(materialized.expressions);
  result.statements = std::move(materialized.statements);
  result.controls = controls;
  result.package.packageName = std::move(configuration.packageName);
  result.package.modulePath = std::move(configuration.modulePath);
  result.package.sources = std::move(configuration.sources);
  for (const auto &declaration : result.declarations.nodes)
    if (declaration.kind == DeclarationKind::Extern)
      result.package.declarations[declaration.id.value].isExtern = true;

  for (const auto &diagnostic : materialized.diagnostics) {
    diagnose(result, PackageSemanticDiagnosticCode::TypeMaterialization,
             diagnostic.nodeId, diagnostic.origin,
             "package type materialization failed: " + diagnostic.message);
  }

  std::optional<TypeId> canonicalI32;
  for (const auto &type : result.types.nodes) {
    const bool isI32 =
        type.kind == TypeKind::Path &&
        (type.name == "I32" || (type.path && type.path->segments.size() == 1 &&
                                type.path->segments.front().value == "I32"));
    if (!isI32)
      continue;
    if (!canonicalI32)
      canonicalI32 = type.id;
  }
  for (const auto &pattern : result.patterns.nodes)
    if (pattern.type)
      result.package.patternTypes.emplace(pattern.id.value, *pattern.type);

  const auto hasStatementKind = [&](StatementKind kind) {
    return std::any_of(
        result.statements.nodes.begin(), result.statements.nodes.end(),
        [&](const auto &statement) { return statement.kind == kind; });
  };
  // Every function body has a Unit-valued empty/continuation path, including
  // scalar-only bodies. Keep that type available before HIR materialization.
  constexpr bool needsUnit = true;
  const bool needsBool = hasStatementKind(StatementKind::If) ||
                         hasStatementKind(StatementKind::While) ||
                         hasStatementKind(StatementKind::Try) ||
                         hasStatementKind(StatementKind::For) ||
                         hasStatementKind(StatementKind::Match);
  const bool needsNever = hasStatementKind(StatementKind::Return) ||
                          hasStatementKind(StatementKind::Break) ||
                          hasStatementKind(StatementKind::Continue);
  const auto idExists = [&](const std::string &candidate) {
    return std::any_of(
        result.types.nodes.begin(), result.types.nodes.end(),
        [&](const auto &type) { return type.id.value == candidate; });
  };
  const auto ensureType = [&](std::string_view name, TypeKind kind,
                              bool needed) -> std::optional<TypeId> {
    for (const auto &type : result.types.nodes) {
      if ((kind == TypeKind::Unit && type.kind == TypeKind::Unit) ||
          (type.kind == TypeKind::Path && type.name == name))
        return type.id;
    }
    if (!needed)
      return std::nullopt;
    std::string id = "package-" + std::string(name);
    std::size_t suffix = 0;
    while (idExists(id))
      id = "package-" + std::string(name) + "-" + std::to_string(++suffix);
    TypeNode node;
    node.origin = !result.expressions.nodes.empty()
                      ? result.expressions.nodes.front().origin
                      : AstOrigin{};
    node.id = TypeId{id};
    node.kind = kind;
    if (kind != TypeKind::Unit)
      node.name = std::string(name);
    result.types.nodes.push_back(node);
    return node.id;
  };
  const auto unitType = ensureType("Unit", TypeKind::Unit, needsUnit);
  const auto boolType = ensureType("Bool", TypeKind::Path, needsBool);
  const auto neverType = ensureType("Never", TypeKind::Path, needsNever);
  for (auto &expression : result.expressions.nodes) {
    if (expression.type)
      continue;
    switch (expression.kind) {
    case ExpressionKind::LiteralInt:
    case ExpressionKind::Name:
    case ExpressionKind::Binary:
    case ExpressionKind::Call:
      if (canonicalI32)
        expression.type = *canonicalI32;
      break;
    case ExpressionKind::LiteralBool:
      if (boolType)
        expression.type = *boolType;
      break;
    case ExpressionKind::Assignment:
      if (unitType)
        expression.type = *unitType;
      break;
    default:
      break;
    }
  }

  if (result.package.packageName.empty() ||
      result.package.modulePath.segments.empty())
    result.diagnostics.push_back({PackageSemanticDiagnosticCode::MissingPayload,
                                  {},
                                  {},
                                  "package name and module path are required"});

  auto state = std::make_shared<BuilderState>();
  state->sourceText = result.package.sources;
  state->controls = result.controls;
  for (const auto &node : result.expressions.nodes)
    state->expressionNodes.emplace(node.id.value, node);
  for (const auto &node : result.patterns.nodes)
    state->patternNodes.emplace(node.id.value, node);
  for (const auto &node : result.statements.nodes)
    state->statementNodes.emplace(node.id.value, node);
  for (const auto &node : result.statements.bodyNodes)
    state->statementBodyNodes.emplace(node.id.value, node);
  for (const auto &edge : result.statements.expressionEdges)
    state->statementExpressions[edge.parent.value].push_back(edge);
  for (const auto &edge : result.statements.bodyEdges)
    state->statementBodies[edge.parent.value].push_back(
        {edge.role, edge.index, edge.child});
  for (auto &[statement, edges] : state->statementBodies) {
    static_cast<void>(statement);
    std::sort(edges.begin(), edges.end(),
              [](const auto &left, const auto &right) {
                return std::tie(left.role, left.index, left.child.value) <
                       std::tie(right.role, right.index, right.child.value);
              });
  }

  for (auto &edge : result.expressions.edges) {
    const auto role = normalizedRole(edge);
    if (!role) {
      diagnose(result, PackageSemanticDiagnosticCode::InvalidChildRole,
               edge.parent.value, edge.origin,
               "expression edge has no supported structured childRole");
      continue;
    }
    edge.role = *role;
    const auto *child = expressionChild(edge);
    if (child == nullptr) {
      diagnose(
          result, PackageSemanticDiagnosticCode::InvalidChildRole,
          edge.parent.value, edge.origin,
          "initial production expression edges require expression children");
      continue;
    }
    state->exprEdges[edge.parent.value].push_back({edge.childRole, *child});
  }

  const auto graphVerification =
      verifyTypedAstGraphs(result.declarations, result.types, result.patterns,
                           result.statements, result.expressions);
  if (!graphVerification.accepted())
    result.diagnostics.push_back(
        {PackageSemanticDiagnosticCode::InvalidGraph,
         {},
         {},
         "typed graphs are invalid: declarations=" +
             std::to_string(graphVerification.declarations.accepted()) +
             ", types=" + std::to_string(graphVerification.types.accepted()) +
             ", patterns=" +
             std::to_string(graphVerification.patterns.accepted()) +
             ", expressions=" +
             std::to_string(graphVerification.expressions.accepted()) +
             ", statements=" +
             std::to_string(graphVerification.statements.accepted()) +
             ", dangling-statement-expressions=" +
             std::to_string(graphVerification.danglingStatementExpressions) +
             ", dangling-statement-bodies=" +
             std::to_string(graphVerification.danglingStatementBodies)});

  const auto controlVerification = verifyControlGraph(
      result.controls, result.expressions, result.statements, result.patterns);
  if (!controlVerification.accepted())
    result.diagnostics.push_back(
        {PackageSemanticDiagnosticCode::InvalidControlContract,
         {},
         {},
         "typed control graph is invalid: dangling=" +
             std::to_string(controlVerification.danglingControls +
                            controlVerification.danglingExpressions +
                            controlVerification.danglingPatterns +
                            controlVerification.danglingBodies +
                            controlVerification.danglingMatchParents) +
             ", missing=" +
             std::to_string(controlVerification.missingForRelations +
                            controlVerification.missingMatchRelations +
                            controlVerification.missingMatchArmRelations) +
             ", duplicates=" +
             std::to_string(controlVerification.duplicateForControls +
                            controlVerification.duplicateMatchControls +
                            controlVerification.duplicateMatchArmIds +
                            controlVerification.duplicateMatchArmIndexes) +
             ", malformed=" +
             std::to_string(controlVerification.malformedRelations)});

  std::set<std::string> rangeIterables;
  for (const auto &relation : result.controls.forRelations)
    rangeIterables.insert(relation.iterable.value);
  for (auto &node : result.expressions.nodes) {
    if (node.kind != ExpressionKind::Range ||
        !rangeIterables.contains(node.id.value))
      continue;
    node.kind = ExpressionKind::Binary;
    node.operation = ExpressionOperator::Add;
  }

  std::unordered_map<std::string, const DeclarationNode *> declarationNodes;
  std::unordered_map<std::string, const StatementBodyNode *> bodyNodes;
  for (const auto &node : result.declarations.nodes)
    declarationNodes.emplace(node.id.value, &node);
  for (const auto &node : result.statements.bodyNodes)
    bodyNodes.emplace(node.id.value, &node);

  for (const auto &binding : configuration.functionBodies) {
    const auto declaration = declarationNodes.find(binding.function.value);
    const auto body = bodyNodes.find(binding.body.value);
    if (declaration == declarationNodes.end() ||
        declaration->second->kind != DeclarationKind::Function ||
        body == bodyNodes.end() ||
        body->second->kind != StatementBodyKind::Function) {
      result.diagnostics.push_back(
          {PackageSemanticDiagnosticCode::DanglingBinding,
           binding.function.value,
           {},
           "function body binding references a missing or invalid typed node"});
      continue;
    }
    if (state->functionsByDeclaration.contains(binding.function.value) ||
        state->functionByBody.contains(binding.body.value)) {
      result.diagnostics.push_back(
          {PackageSemanticDiagnosticCode::DuplicateBinding,
           binding.function.value,
           {},
           "function or statement body is bound more than once"});
      continue;
    }
    FunctionInput input;
    input.declaration = binding.function.value;
    input.body = binding.body.value;
    input.name = declaration->second->name;
    state->functionByBody.emplace(input.body, input.declaration);
    state->functionsByDeclaration.emplace(input.declaration, std::move(input));
  }

  for (const auto &node : result.declarations.nodes) {
    if (node.kind == DeclarationKind::Function &&
        !state->functionsByDeclaration.contains(node.id.value))
      diagnose(result, PackageSemanticDiagnosticCode::DanglingBinding,
               node.id.value, node.origin,
               "non-extern function has no explicit StatementBodyId binding");
  }

  for (const auto &edge : result.statements.edges) {
    const auto body = state->statementBodyNodes.find(edge.parent.value);
    const auto statement = state->statementNodes.find(edge.child.value);
    if (body == state->statementBodyNodes.end() ||
        statement == state->statementNodes.end()) {
      diagnose(result, PackageSemanticDiagnosticCode::DanglingBinding,
               edge.child.value, edge.origin,
               "statement edge references a missing typed body or statement");
      continue;
    }
    const auto &node = statement->second;
    std::string_view role = "value";
    if (node.kind == StatementKind::Let || node.kind == StatementKind::Var)
      role = "initializer";
    state->bodyItems[edge.parent.value].push_back(
        {node.id, node.origin, node.kind, node.index,
         statementExpression(result.statements, node, role), node.typeId,
         node.patternId});
  }
  for (auto &[body, items] : state->bodyItems) {
    static_cast<void>(body);
    std::sort(items.begin(), items.end(),
              [](const auto &left, const auto &right) {
                return left.index < right.index;
              });
  }

  for (const auto &edge : result.statements.bodyEdges) {
    if (!state->statementNodes.contains(edge.parent.value) ||
        !state->statementBodyNodes.contains(edge.child.value))
      diagnose(result, PackageSemanticDiagnosticCode::DanglingBinding,
               edge.parent.value, edge.origin,
               "control body edge references a missing statement or body");
  }

  for (auto &[declaration, function] : state->functionsByDeclaration) {
    std::set<std::string> active;
    std::function<void(const std::string &)> visit =
        [&](const std::string &body) {
          if (!state->statementBodyNodes.contains(body))
            return;
          if (active.contains(body)) {
            result.diagnostics.push_back(
                {PackageSemanticDiagnosticCode::InvalidControlContract,
                 body,
                 {},
                 "statement body graph contains a control-flow cycle"});
            return;
          }
          const auto owner = state->bodyOwners.find(body);
          if (owner != state->bodyOwners.end()) {
            if (owner->second != declaration)
              result.diagnostics.push_back(
                  {PackageSemanticDiagnosticCode::InvalidControlContract,
                   body,
                   {},
                   "statement body is reachable from more than one function"});
            return;
          }
          active.insert(body);
          state->bodyOwners.emplace(body, declaration);
          function.bodies.push_back(body);
          const auto items = state->bodyItems.find(body);
          if (items != state->bodyItems.end()) {
            for (const auto &item : items->second) {
              const auto children = state->statementBodies.find(item.id.value);
              if (children == state->statementBodies.end())
                continue;
              for (const auto &child : children->second)
                visit(child.child.value);
            }
            for (const auto &item : items->second) {
              if (const auto *relation = forRelation(*state, item)) {
                if (const auto *child = statementBody(relation->body))
                  visit(child->value);
              }
              if (matchRelation(*state, item) != nullptr)
                for (const auto *arm : matchArms(*state, item))
                  if (const auto *child = statementBody(arm->body))
                    visit(child->value);
            }
          }
          active.erase(body);
        };
    visit(function.body);
  }

  for (const auto &edge : result.declarations.edges) {
    const auto function = state->functionsByDeclaration.find(edge.parent.value);
    const auto declaration = declarationNodes.find(edge.child.value);
    if (function == state->functionsByDeclaration.end() ||
        declaration == declarationNodes.end() ||
        declaration->second->kind != DeclarationKind::ValueParameter)
      continue;
    const auto &parameter = *declaration->second;
    if (!parameter.pattern || !parameter.declaredType) {
      diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
               parameter.id.value, parameter.origin,
               "I32 parameter requires typed pattern and declared type ids");
      continue;
    }
    const auto pattern = state->patternNodes.find(parameter.pattern->value);
    if (pattern == state->patternNodes.end() ||
        pattern->second.kind != PatternKind::Binding) {
      diagnose(result, PackageSemanticDiagnosticCode::DanglingBinding,
               parameter.id.value, parameter.origin,
               "parameter pattern must be a typed binding node");
      continue;
    }
    const std::string name = pattern->second.binding
                                 ? pattern->second.binding->value
                                 : pattern->second.name;
    function->second.locals.emplace(name,
                                    static_cast<std::uint32_t>(edge.index));
    function->second.localNames.emplace(static_cast<std::uint32_t>(edge.index),
                                        name);
    result.package.patternTypes.emplace(parameter.pattern->value,
                                        *parameter.declaredType);
    const auto loweredPattern = static_cast<std::uint32_t>(std::distance(
        result.patterns.nodes.begin(),
        std::find_if(
            result.patterns.nodes.begin(), result.patterns.nodes.end(),
            [&](const auto &item) { return item.id == *parameter.pattern; })));
    state->patternLocals.emplace(loweredPattern,
                                 static_cast<std::uint32_t>(edge.index));
  }

  for (auto &[declaration, function] : state->functionsByDeclaration) {
    std::uint32_t nextLocal = 0;
    for (const auto &[local, name] : function.localNames) {
      static_cast<void>(name);
      nextLocal = std::max(nextLocal, local + 1);
    }
    for (const auto &body : function.bodies) {
      const auto items = state->bodyItems.find(body);
      if (items == state->bodyItems.end())
        continue;
      for (const auto &statement : items->second) {
        if (statement.kind != StatementKind::Let &&
            statement.kind != StatementKind::Var &&
            statement.kind != StatementKind::Try)
          continue;
        if (!statement.pattern) {
          diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                   statement.id.value, statement.origin,
                   statement.kind == StatementKind::Try
                       ? "propagation node requires a typed success PatternId"
                       : "let/var statement requires a typed PatternId");
          continue;
        }
        const auto pattern = state->patternNodes.find(statement.pattern->value);
        if (pattern == state->patternNodes.end() ||
            pattern->second.kind != PatternKind::Binding) {
          diagnose(result, PackageSemanticDiagnosticCode::DanglingBinding,
                   statement.id.value, statement.origin,
                   statement.kind == StatementKind::Try
                       ? "fallible branch PatternId must reference a binding pattern"
                       : "let/var PatternId must reference a binding pattern");
          continue;
        }
        const std::string name = pattern->second.binding
                                     ? pattern->second.binding->value
                                     : pattern->second.name;
        function.locals.emplace(name, nextLocal);
        function.localNames.emplace(nextLocal, name);
        const auto loweredPattern = static_cast<std::uint32_t>(std::distance(
            result.patterns.nodes.begin(),
            std::find_if(result.patterns.nodes.begin(),
                         result.patterns.nodes.end(), [&](const auto &item) {
                           return item.id == *statement.pattern;
                         })));
        state->patternLocals.emplace(loweredPattern, nextLocal);
        ++nextLocal;
        std::optional<ExpressionId> initializer = statement.expression;
        if (statement.kind == StatementKind::Try) {
          const auto *success =
              oneStatementExpression(*state, statement.id.value, "value", 0);
          initializer = success ? std::optional{success->child} : std::nullopt;
        }
        if (!initializer) {
          diagnose(
              result, PackageSemanticDiagnosticCode::MissingPayload,
              statement.id.value, statement.origin,
              statement.kind == StatementKind::Try
                  ? "propagation node requires a success projection expression"
                  : "let/var statement requires one initializer expression");
          continue;
        }
        const auto expression = state->expressionNodes.find(initializer->value);
        if (expression == state->expressionNodes.end() ||
            !expression->second.type) {
          diagnose(
              result, PackageSemanticDiagnosticCode::MissingPayload,
              statement.id.value, statement.origin,
              statement.kind == StatementKind::Try
                  ? "fallible branch success projection requires a structured result TypeId"
                  : "let/var initializer requires a structured result TypeId");
          continue;
        }
        result.package.patternTypes.emplace(statement.pattern->value,
                                            *expression->second.type);
      }
    }
    static_cast<void>(declaration);
  }

  for (const auto &id : configuration.cAbiFunctions) {
    if (!state->functionsByDeclaration.contains(id.value))
      result.diagnostics.push_back(
          {PackageSemanticDiagnosticCode::DanglingBinding,
           id.value,
           {},
           "C ABI function id is not a bound function declaration"});
    else
      result.package.declarations[id.value].abi = HirAbi::C;
  }

  if (!result.package.sources.empty()) {
    const auto &origin = !result.declarations.nodes.empty()
                             ? result.declarations.nodes.front().origin
                             : AstOrigin{};
    result.package.moduleSpan = spanFor(origin, result.package.sources);
  }

  const auto declarationLowering = lowerHirDeclarations(
      result.declarations, result.types, result.patterns, result.package);
  if (!declarationLowering.accepted()) {
    std::string details;
    for (const auto &diagnostic : declarationLowering.diagnostics) {
      if (!details.empty())
        details += "; ";
      details += diagnostic.message;
    }
    result.diagnostics.push_back(
        {PackageSemanticDiagnosticCode::LoweringContract,
         {},
         {},
         "typed declarations cannot form a production HIR package" +
             (details.empty() ? std::string{} : ": " + details)});
  }
  state->types = declarationLowering.typeIds;
  if (unitType) {
    const auto found = state->types.find(unitType->value);
    if (found != state->types.end())
      state->unitType = found->second;
  }
  if (boolType) {
    const auto found = state->types.find(boolType->value);
    if (found != state->types.end())
      state->boolType = found->second;
  }
  if (neverType) {
    const auto found = state->types.find(neverType->value);
    if (found != state->types.end())
      state->neverType = found->second;
  }
  state->declarations = declarationLowering.declarationIds;
  state->functions = declarationLowering.functionIds;
  for (const auto &declaration : result.declarations.nodes) {
    if (!callableDeclaration(declaration.kind) ||
        !state->functions.contains(declaration.id.value))
      continue;
    if (!state->functionByName
             .emplace(declaration.name, declaration.id.value)
             .second)
      result.diagnostics.push_back(
          {PackageSemanticDiagnosticCode::DuplicateBinding,
           declaration.id.value,
           {},
           "function name is ambiguous in the package semantic input"});
  }

  const auto declarationOwner = [&](const DeclarationNode &declaration)
      -> std::optional<RuntimeOwner> {
    for (const auto &edge : result.declarations.edges) {
      if (edge.child != declaration.id)
        continue;
      const auto parent = declarationNodes.find(edge.parent.value);
      if (parent == declarationNodes.end())
        continue;
      if (const auto owner = runtimeOwner(parent->second->name))
        return owner;
      if (parent->second->declaredType)
        if (const auto owner =
                ownerFromType(result.types, *parent->second->declaredType))
          return owner;
    }
    for (const auto &edge : result.declarations.edges) {
      if (edge.parent != declaration.id)
        continue;
      const auto parameter = declarationNodes.find(edge.child.value);
      if (parameter == declarationNodes.end() ||
          parameter->second->kind != DeclarationKind::ReceiverParameter ||
          !parameter->second->declaredType)
        continue;
      if (const auto owner =
              ownerFromType(result.types, *parameter->second->declaredType))
        return owner;
    }
    return std::nullopt;
  };

  const auto resolveRuntimeDeclaration = [&](RuntimeOwner owner,
                                             std::string_view operation)
      -> std::optional<DeclarationId> {
    std::vector<const DeclarationNode *> candidates;
    const auto ownerName = runtime::semanticIdSpelling(
        {owner, runtimeOperation(owner, operation).value()});
    for (const auto &declaration : result.declarations.nodes) {
      if (!callableDeclaration(declaration.kind) ||
          !state->functions.contains(declaration.id.value))
        continue;
      const bool nameMatches =
          declaration.name == operation || declaration.name == ownerName ||
          declaration.name ==
              ownerName.substr(0, ownerName.find('.')) + "::" +
                  std::string(operation);
      if (nameMatches)
        candidates.push_back(&declaration);
    }
    std::vector<const DeclarationNode *> ownerMatches;
    for (const auto *candidate : candidates)
      if (declarationOwner(*candidate) == owner)
        ownerMatches.push_back(candidate);
    if (ownerMatches.size() == 1)
      return ownerMatches.front()->id;
    if (ownerMatches.empty() && candidates.size() == 1)
      return candidates.front()->id;
    return std::nullopt;
  };

  const auto registry = runtime::createDefaultRuntimeSymbolRegistry();
  std::map<HirFunctionId, runtime::RuntimeSemanticId> runtimeIds;
  for (const auto &node : result.expressions.nodes) {
    if (node.kind != ExpressionKind::Call &&
        node.kind != ExpressionKind::MethodCall &&
        node.kind != ExpressionKind::TypeStaticCall)
      continue;

    const ExpressionNode *callee = nullptr;
    const ExpressionNode *receiver = nullptr;
    if (node.kind == ExpressionKind::Call) {
      const auto *relation =
          oneEdge(*state, node.id.value, AstChildRoleKind::Callee);
      const auto found = relation == nullptr
                             ? state->expressionNodes.end()
                             : state->expressionNodes.find(
                                   relation->child.value);
      if (found != state->expressionNodes.end())
        callee = &found->second;
    } else if (node.kind == ExpressionKind::MethodCall) {
      const auto *relation =
          oneEdge(*state, node.id.value, AstChildRoleKind::Receiver);
      const auto found = relation == nullptr
                             ? state->expressionNodes.end()
                             : state->expressionNodes.find(
                                   relation->child.value);
      if (found != state->expressionNodes.end())
        receiver = &found->second;
    }

    std::optional<std::string_view> operation;
    if (node.name && !node.name->empty())
      operation = node.name->value;
    if (!operation && node.path)
      operation = pathLast(*node.path);
    if (!operation && callee && callee->name && !callee->name->empty())
      operation = callee->name->value;
    if (callee && callee->path) {
      const auto last = pathLast(*callee->path);
      if (last && !runtimeOwner(*last))
        operation = last;
    }

    std::vector<RuntimeOwner> ownerSignals;
    const auto appendOwner = [&](std::optional<RuntimeOwner> owner) {
      if (owner)
        ownerSignals.push_back(*owner);
    };
    if (operation && node.path)
      appendOwner(ownerFromPath(*node.path, *operation));
    if (operation && callee && callee->path)
      appendOwner(ownerFromPath(*callee->path, *operation));
    if (receiver && receiver->type)
      appendOwner(ownerFromType(result.types, *receiver->type));
    std::sort(ownerSignals.begin(), ownerSignals.end());
    ownerSignals.erase(std::unique(ownerSignals.begin(), ownerSignals.end()),
                       ownerSignals.end());
    if (ownerSignals.empty())
      continue;
    if (ownerSignals.size() != 1 || !operation) {
      diagnose(result, PackageSemanticDiagnosticCode::RuntimeCallResolution,
               node.id.value, node.origin,
               "runtime call owner or operation is ambiguous");
      continue;
    }
    const auto semanticOperation =
        runtimeOperation(ownerSignals.front(), *operation);
    if (!semanticOperation) {
      diagnose(result, PackageSemanticDiagnosticCode::RuntimeCallResolution,
               node.id.value, node.origin,
               "runtime call operation is unknown for its resolved owner");
      continue;
    }
    const runtime::RuntimeSemanticId semanticId{ownerSignals.front(),
                                                 *semanticOperation};
    const auto declaration =
        resolveRuntimeDeclaration(ownerSignals.front(), *operation);
    if (!declaration) {
      diagnose(result, PackageSemanticDiagnosticCode::RuntimeCallResolution,
               node.id.value, node.origin,
               "runtime call declaration is missing or ambiguous");
      continue;
    }
    const auto function = state->functions.find(declaration->value);
    const auto contract = registry.lookup(semanticId, runtime::RuntimeProfile::Hosted);
    if (function == state->functions.end() || !contract.accepted() ||
        contract.contract == nullptr) {
      diagnose(result, PackageSemanticDiagnosticCode::RuntimeCallResolution,
               node.id.value, node.origin,
               "runtime call has no resolved HIR function or ABI contract");
      continue;
    }
    const auto prior = runtimeIds.find(function->second);
    if (prior != runtimeIds.end() && prior->second != semanticId) {
      diagnose(result, PackageSemanticDiagnosticCode::RuntimeCallResolution,
               node.id.value, node.origin,
               "runtime declaration resolves to conflicting semantic IDs");
      continue;
    }
    runtimeIds.insert_or_assign(function->second, semanticId);
    state->runtimeCallTargets.insert_or_assign(node.id.value,
                                               function->second);
    if (prior == runtimeIds.end())
      result.runtimeFunctions.push_back(
          {function->second, semanticId, contract.contract->abi});
  }
  std::sort(result.runtimeFunctions.begin(), result.runtimeFunctions.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.function, left.semanticId) <
                     std::tie(right.function, right.semanticId);
            });

  for (const auto &node : result.expressions.nodes) {
    const auto type =
        node.type ? state->types.find(node.type->value) : state->types.end();
    if (type != state->types.end())
      state->expressionTypes.emplace(node.id.value, type->second);
    switch (node.kind) {
    case ExpressionKind::LiteralInt:
      if (!node.literal ||
          (!std::holds_alternative<std::int64_t>(node.literal->value) &&
           !std::holds_alternative<std::uint64_t>(node.literal->value)))
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "integer literal requires a structured integer payload");
      break;
    case ExpressionKind::LiteralBool:
      if (!node.literal || !std::holds_alternative<bool>(node.literal->value))
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "boolean literal requires a structured Bool payload");
      break;
    case ExpressionKind::Name:
      if (!node.name || node.name->empty())
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "name expression requires a structured AstName payload");
      break;
    case ExpressionKind::Binary:
      if (!node.operation || !binaryOperator(*node.operation) ||
          !oneEdge(*state, node.id.value, AstChildRoleKind::Left) ||
          !oneEdge(*state, node.id.value, AstChildRoleKind::Right))
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "binary expression requires operator and left/right childRole "
                 "edges");
      break;
    case ExpressionKind::Assignment:
      if (!node.operation || !assignmentOperator(*node.operation) ||
          !oneEdge(*state, node.id.value, AstChildRoleKind::Target) ||
          !oneEdge(*state, node.id.value, AstChildRoleKind::Value))
        diagnose(
            result, PackageSemanticDiagnosticCode::MissingPayload,
            node.id.value, node.origin,
            "assignment requires operator and target/value childRole edges");
      break;
    case ExpressionKind::Call:
      if (!oneEdge(*state, node.id.value, AstChildRoleKind::Callee))
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "direct call requires one callee childRole edge");
      break;
    case ExpressionKind::MethodCall:
      if (!oneEdge(*state, node.id.value, AstChildRoleKind::Receiver) ||
          !state->runtimeCallTargets.contains(node.id.value))
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "runtime method call requires a receiver and resolved "
                 "runtime declaration");
      break;
    case ExpressionKind::TypeStaticCall:
      if (!state->runtimeCallTargets.contains(node.id.value))
        diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
                 node.id.value, node.origin,
                 "runtime type-static call requires a resolved runtime "
                 "declaration");
      break;
    default:
      diagnose(result, PackageSemanticDiagnosticCode::UnsupportedNode,
               node.id.value, node.origin,
               "expression kind is outside the initial production subset");
      break;
    }
    if (!state->expressionTypes.contains(node.id.value))
      diagnose(result, PackageSemanticDiagnosticCode::MissingPayload,
               node.id.value, node.origin,
               "expression requires a structured result TypeId");
  }

  for (const auto &[body, declaration] : state->bodyOwners) {
    const auto items = state->bodyItems.find(body);
    if (items == state->bodyItems.end())
      continue;
    bool returned = false;
    for (std::size_t index = 0; index < items->second.size(); ++index) {
      const auto &statement = items->second[index];
      if (returned) {
        diagnose(result, PackageSemanticDiagnosticCode::InvalidStatement,
                 statement.id.value, statement.origin,
                 "statement follows the function return");
        continue;
      }
      switch (statement.kind) {
      case StatementKind::Let:
      case StatementKind::Var:
      case StatementKind::Assignment:
      case StatementKind::Expr:
        break;
      case StatementKind::Return:
        returned = true;
        break;
      case StatementKind::If:
        if (!oneStatementExpression(*state, statement.id.value, "condition") ||
            !oneStatementBody(*state, statement.id.value, "then"))
          diagnose(result,
                   PackageSemanticDiagnosticCode::InvalidControlContract,
                   statement.id.value, statement.origin,
                   "if requires one condition expression edge and one then "
                   "body edge");
        break;
      case StatementKind::While:
        if (!oneStatementExpression(*state, statement.id.value, "condition") ||
            !oneStatementBody(*state, statement.id.value, "body"))
          diagnose(
              result, PackageSemanticDiagnosticCode::InvalidControlContract,
              statement.id.value, statement.origin,
              "while requires one condition expression edge and one body edge");
        break;
      case StatementKind::Break:
      case StatementKind::Continue:
        if (state->statementExpressions.contains(statement.id.value) ||
            state->statementBodies.contains(statement.id.value))
          diagnose(result,
                   PackageSemanticDiagnosticCode::InvalidControlContract,
                   statement.id.value, statement.origin,
                   "break/continue cannot carry a value or nested body");
        returned = true;
        break;
      case StatementKind::Try:
        if (!statement.pattern ||
            !oneStatementExpression(*state, statement.id.value, "operand") ||
            !oneStatementExpression(*state, statement.id.value, "condition") ||
            !oneStatementExpression(*state, statement.id.value, "value", 0) ||
            !oneStatementExpression(*state, statement.id.value, "value", 1) ||
            !oneStatementBody(*state, statement.id.value, "then") ||
            hasStatementBodyRole(*state, statement.id.value, "else"))
          diagnose(result,
                   PackageSemanticDiagnosticCode::InvalidControlContract,
                   statement.id.value, statement.origin,
                   "error propagation requires PatternId, operand, condition, "
                   "value[0], value[1], and then body typed edges; handled "
                   "error branches require a second PatternId and fail closed");
        break;
      case StatementKind::For:
        if (const auto *relation = forRelation(*state, statement);
            relation == nullptr || statementBody(relation->body) == nullptr) {
          diagnose(result,
                   PackageSemanticDiagnosticCode::InvalidControlContract,
                   statement.id.value, statement.origin,
                   "for requires one typed relation with iterable, PatternId, "
                   "and StatementBodyId");
        } else {
          const auto iterable =
              state->expressionNodes.find(relation->iterable.value);
          if (iterable == state->expressionNodes.end() ||
              iterable->second.kind != ExpressionKind::Range ||
              (iterable->second.operation != ExpressionOperator::RangeExclusive &&
               iterable->second.operation != ExpressionOperator::RangeInclusive) ||
              !oneEdge(*state, relation->iterable.value,
                       AstChildRoleKind::Left) ||
              !oneEdge(*state, relation->iterable.value,
                       AstChildRoleKind::Right))
            diagnose(result,
                     PackageSemanticDiagnosticCode::InvalidControlContract,
                     statement.id.value, statement.origin,
                     "for iterable requires a typed half-open or closed range "
                     "until iterator-protocol resolution is available");
        }
        break;
      case StatementKind::Match: {
        const auto arms = matchArms(*state, statement);
        bool valid = matchRelation(*state, statement) != nullptr && !arms.empty();
        for (std::size_t arm = 0; arm < arms.size(); ++arm)
          valid = valid && arms[arm]->index == arm &&
                  statementBody(arms[arm]->body) != nullptr;
        if (!valid)
          diagnose(result,
                   PackageSemanticDiagnosticCode::InvalidControlContract,
                   statement.id.value, statement.origin,
                   "match requires one scrutinee relation and contiguous "
                   "ordered PatternId/guard/StatementBodyId arm relations");
        break;
      }
      case StatementKind::MatchArm:
        break;
      default:
        diagnose(result, PackageSemanticDiagnosticCode::UnsupportedNode,
                 statement.id.value, statement.origin,
                 "statement kind is outside the initial production subset");
        break;
      }
    }
    static_cast<void>(declaration);
  }

  result.expressionResolvers.span = [state](const ExpressionNode &node) {
    return std::optional{spanFor(node.origin, state->sourceText)};
  };
  result.expressionResolvers.type =
      [state](const ExpressionNode &node) -> std::optional<HirTypeId> {
    const auto found = state->expressionTypes.find(node.id.value);
    return found == state->expressionTypes.end() ? std::optional<HirTypeId>{}
                                                 : std::optional{found->second};
  };
  result.expressionResolvers.literal =
      [](const ExpressionNode &node) -> std::optional<HirConstValue> {
    return node.literal ? std::optional{literalValue(*node.literal)}
                        : std::nullopt;
  };
  result.expressionResolvers.name =
      [state](const ExpressionNode &node) -> std::optional<HirResolvedName> {
    if (!node.name)
      return std::nullopt;
    auto owner = state->functionsByDeclaration.find(node.origin.owner);
    if (owner == state->functionsByDeclaration.end()) {
      const auto declaration = state->functionByName.find(node.origin.owner);
      if (declaration != state->functionByName.end())
        owner = state->functionsByDeclaration.find(declaration->second);
    }
    if (owner != state->functionsByDeclaration.end()) {
      const auto local = owner->second.locals.find(node.name->value);
      if (local != owner->second.locals.end())
        return HirResolvedLocal{local->second};
    }
    const auto function = state->functionByName.find(node.name->value);
    if (function == state->functionByName.end())
      return std::nullopt;
    const auto declaration = state->declarations.find(function->second);
    if (declaration == state->declarations.end())
      return std::nullopt;
    return HirResolvedDeclaration{declaration->second, {}};
  };
  result.expressionResolvers.binary = [](const ExpressionNode &node) {
    return node.operation ? binaryOperator(*node.operation) : std::nullopt;
  };
  result.expressionResolvers.assignment = [](const ExpressionNode &node) {
    return node.operation ? assignmentOperator(*node.operation) : std::nullopt;
  };
  result.expressionResolvers.call =
      [state](const ExpressionNode &node) -> std::optional<HirResolvedCall> {
    const auto runtimeTarget = state->runtimeCallTargets.find(node.id.value);
    if (runtimeTarget != state->runtimeCallTargets.end())
      return HirResolvedCall{HirDirectCallTarget{runtimeTarget->second}, {},
                             node.kind == ExpressionKind::MethodCall};
    const auto callee =
        oneEdge(*state, node.id.value, AstChildRoleKind::Callee);
    const auto expression =
        callee == nullptr ? state->expressionNodes.end()
                          : state->expressionNodes.find(callee->child.value);
    if (expression == state->expressionNodes.end() || !expression->second.name)
      return std::nullopt;
    const auto function =
        state->functionByName.find(expression->second.name->value);
    if (function == state->functionByName.end())
      return std::nullopt;
    const auto mapped = state->functions.find(function->second);
    if (mapped == state->functions.end())
      return std::nullopt;
    return HirResolvedCall{HirDirectCallTarget{mapped->second}, {}, false};
  };

  result.driverOptions.semanticPipeline
      .hirGate = [state](HirModule &hir,
                         const SemanticPipelineMappings &mappings) {
    SemanticHirGateResult gate;
    for (auto &pattern : hir.patterns) {
      const auto local = state->patternLocals.find(pattern.id.value);
      auto *binding = std::get_if<HirBindingPattern>(&pattern.payload);
      if (local != state->patternLocals.end() && binding != nullptr)
        binding->local = local->second;
    }

    const auto reject = [&](const StatementInput &statement,
                            std::string message) {
      gate.accepted = false;
      gate.diagnostics.push_back(
          gateDiagnostic(spanFor(statement.origin, state->sourceText),
                         statement.id.value, std::move(message)));
    };
    const auto mappedExpression =
        [&](ExpressionId source) -> std::optional<HirExpressionId> {
      const auto found = mappings.expressions.find(source.value);
      return found == mappings.expressions.end()
                 ? std::optional<HirExpressionId>{}
                 : std::optional{found->second};
    };
    const auto addExpression = [&](const SourceSpan &span, HirTypeId type,
                                   HirExpressionPayload payload) {
      const HirExpressionId id{
          static_cast<std::uint32_t>(hir.expressions.size())};
      hir.expressions.push_back(
          {id, span, type, AccessMode::Read, std::move(payload)});
      return id;
    };

    struct BoundFunction {
      std::string declaration;
      const FunctionInput *input = nullptr;
      HirFunctionId function;
    };
    std::vector<BoundFunction> functions;
    for (const auto &[declaration, input] : state->functionsByDeclaration) {
      const auto mapped = mappings.functions.find(declaration);
      if (mapped != mappings.functions.end())
        functions.push_back({declaration, &input, mapped->second});
    }
    std::sort(functions.begin(), functions.end(),
              [](const auto &left, const auto &right) {
                return left.function.value < right.function.value;
              });

    std::unordered_map<std::uint32_t, HirTypeId> functionTypes;
    std::unordered_map<std::string, HirBodyId> bodies;
    for (const auto &function : hir.functions) {
      std::vector<HirTypeId> parameters;
      for (const auto &parameter : function.parameters)
        parameters.push_back(parameter.type);
      const HirTypeId type{static_cast<std::uint32_t>(hir.types.size())};
      hir.types.push_back(
          {type, function.span,
           HirFunctionType{std::move(parameters), function.returnType, false}});
      functionTypes.emplace(function.id.value, type);
    }
    for (const auto &bound : functions) {
      auto &function = hir.functions.at(bound.function.value);
      for (const auto &sourceBody : bound.input->bodies) {
        const auto node = state->statementBodyNodes.find(sourceBody);
        const SourceSpan bodySpan =
            node == state->statementBodyNodes.end()
                ? function.span
                : spanFor(node->second.origin, state->sourceText);
        const HirBodyId id{static_cast<std::uint32_t>(hir.bodies.size())};
        hir.bodies.push_back({id, bodySpan, {}, std::nullopt});
        bodies.emplace(sourceBody, id);
      }
      const auto root = bodies.find(bound.input->body);
      if (root == bodies.end()) {
        gate.accepted = false;
        gate.diagnostics.push_back(
            gateDiagnostic(function.span, bound.declaration,
                           "bound function root body was not materialized"));
      } else {
        function.body = root->second;
      }
    }

    for (const auto &bound : functions) {
      for (const auto &sourceBody : bound.input->bodies) {
        const auto targetBody = bodies.find(sourceBody);
        if (targetBody == bodies.end())
          continue;
        auto &body = hir.bodies.at(targetBody->second.value);
        const auto items = state->bodyItems.find(sourceBody);
        if (items == state->bodyItems.end())
          continue;
        for (const auto &statement : items->second) {
          const SourceSpan statementSpan =
              spanFor(statement.origin, state->sourceText);
          switch (statement.kind) {
          case StatementKind::Let:
          case StatementKind::Var: {
            const auto initializer =
                statement.expression ? mappedExpression(*statement.expression)
                                     : std::optional<HirExpressionId>{};
            const auto pattern =
                statement.pattern
                    ? mappings.patterns.find(statement.pattern->value)
                    : mappings.patterns.end();
            if (!initializer || !statement.pattern ||
                pattern == mappings.patterns.end()) {
              reject(statement,
                     "let/var initializer or pattern has no typed HIR binding");
              continue;
            }
            std::optional<HirTypeId> annotation;
            if (statement.type) {
              const auto type = mappings.types.find(statement.type->value);
              if (type == mappings.types.end()) {
                reject(statement,
                       "let/var annotation has no typed HIR binding");
                continue;
              }
              annotation = type->second;
            }
            body.statements.push_back(
                {statementSpan,
                 HirLetStatement{pattern->second, annotation, *initializer,
                                 statement.kind == StatementKind::Var}});
            break;
          }
          case StatementKind::Assignment: {
            const auto value = statement.expression
                                   ? mappedExpression(*statement.expression)
                                   : std::optional<HirExpressionId>{};
            if (!value) {
              reject(statement,
                     "assignment expression has no typed HIR binding");
              continue;
            }
            if (const auto target = oneEdge(*state, statement.expression->value,
                                            AstChildRoleKind::Target)) {
              const auto mappedTarget = mappedExpression(target->child);
              if (mappedTarget)
                body.statements.push_back(
                    {statementSpan,
                     HirExpressionStatement{*mappedTarget}});
            }
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{*value}});
            break;
          }
          case StatementKind::Expr: {
            const auto value = statement.expression
                                   ? mappedExpression(*statement.expression)
                                   : std::optional<HirExpressionId>{};
            if (!value) {
              reject(statement,
                     "expression statement has no typed HIR binding");
              continue;
            }
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{*value}});
            break;
          }
          case StatementKind::Return: {
            const auto value = statement.expression
                                   ? mappedExpression(*statement.expression)
                                   : std::optional<HirExpressionId>{};
            if (!value) {
              reject(statement, "return value has no typed HIR binding");
              continue;
            }
            body.tail = *value;
            break;
          }
          case StatementKind::If: {
            const auto *conditionEdge =
                oneStatementExpression(*state, statement.id.value, "condition");
            const auto *thenEdge =
                oneStatementBody(*state, statement.id.value, "then");
            const auto *elseEdge =
                oneStatementBody(*state, statement.id.value, "else");
            const auto condition = conditionEdge
                                       ? mappedExpression(conditionEdge->child)
                                       : std::optional<HirExpressionId>{};
            if (!condition || !thenEdge || !state->unitType ||
                !bodies.contains(thenEdge->child.value) ||
                (elseEdge && !bodies.contains(elseEdge->child.value))) {
              reject(statement,
                     "if typed condition/body ids did not map to HIR");
              continue;
            }
            const auto control = addExpression(
                statementSpan, *state->unitType,
                HirIfExpression{
                    *condition, bodies.at(thenEdge->child.value),
                    elseEdge ? std::optional{bodies.at(elseEdge->child.value)}
                             : std::nullopt});
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{control}});
            break;
          }
          case StatementKind::While: {
            const auto *conditionEdge =
                oneStatementExpression(*state, statement.id.value, "condition");
            const auto *loopEdge =
                oneStatementBody(*state, statement.id.value, "body");
            const auto condition = conditionEdge
                                       ? mappedExpression(conditionEdge->child)
                                       : std::optional<HirExpressionId>{};
            if (!condition || !loopEdge || !state->unitType ||
                !bodies.contains(loopEdge->child.value)) {
              reject(statement,
                     "while typed condition/body ids did not map to HIR");
              continue;
            }
            const auto control = addExpression(
                statementSpan, *state->unitType,
                HirIfExpression{*condition, bodies.at(loopEdge->child.value),
                                std::nullopt});
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{control}});
            break;
          }
          case StatementKind::Break:
          case StatementKind::Continue: {
            if (!state->unitType) {
              reject(statement, "loop transfer requires the Unit type");
              continue;
            }
            const auto control = addExpression(
                statementSpan, *state->unitType,
                HirLiteralExpression{HirLiteral{statementSpan, *state->unitType,
                                                HirUnitValue{}}});
            body.tail = control;
            break;
          }
          case StatementKind::Try: {
            const auto *sourceEdge =
                oneStatementExpression(*state, statement.id.value, "operand");
            const auto *conditionEdge =
                oneStatementExpression(*state, statement.id.value, "condition");
            const auto *successEdge =
                oneStatementExpression(*state, statement.id.value, "value", 0);
            const auto *errorEdge =
                oneStatementExpression(*state, statement.id.value, "value", 1);
            const auto *successBody =
                oneStatementBody(*state, statement.id.value, "then");
            const auto pattern =
                statement.pattern
                    ? mappings.patterns.find(statement.pattern->value)
                    : mappings.patterns.end();
            const auto source = sourceEdge ? mappedExpression(sourceEdge->child)
                                           : std::optional<HirExpressionId>{};
            const auto condition = conditionEdge
                                       ? mappedExpression(conditionEdge->child)
                                       : std::optional<HirExpressionId>{};
            const auto success = successEdge
                                     ? mappedExpression(successEdge->child)
                                     : std::optional<HirExpressionId>{};
            const auto error = errorEdge ? mappedExpression(errorEdge->child)
                                         : std::optional<HirExpressionId>{};
            if (!source || !condition || !success || !error || !successBody ||
                !statement.pattern || pattern == mappings.patterns.end() ||
                !state->unitType ||
                !bodies.contains(successBody->child.value)) {
              reject(
                  statement,
                  "fallible branch typed expression/body/pattern ids did not map to HIR");
              continue;
            }
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{*source}});
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{*success}});
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{*error}});
            const auto control = addExpression(
                statementSpan, *state->unitType,
                HirIfExpression{*condition, bodies.at(successBody->child.value),
                                std::nullopt});
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{control}});
            break;
          }
          case StatementKind::Match: {
            const auto *relation = matchRelation(*state, statement);
            const auto source = relation == nullptr
                                    ? std::optional<HirExpressionId>{}
                                    : mappedExpression(relation->scrutinee);
            std::vector<HirMatchArm> hirArms;
            bool valid = source.has_value() && state->unitType.has_value();
            for (const auto *arm : matchArms(*state, statement)) {
              const auto pattern = mappings.patterns.find(arm->pattern.value);
              const auto *sourceBody = statementBody(arm->body);
              const auto guard = arm->guard ? mappedExpression(*arm->guard)
                                            : std::optional<HirExpressionId>{};
              if (pattern == mappings.patterns.end() || sourceBody == nullptr ||
                  !bodies.contains(sourceBody->value) ||
                  (arm->guard.has_value() && !guard.has_value())) {
                valid = false;
                break;
              }
              hirArms.push_back(
                  {spanFor(arm->origin, state->sourceText), pattern->second,
                   guard, bodies.at(sourceBody->value)});
            }
            if (!valid || hirArms.empty()) {
              reject(statement, "match relation ids did not map to HIR");
              continue;
            }
            const auto control = addExpression(
                statementSpan, *state->unitType,
                HirMatchExpression{*source, std::move(hirArms)});
            body.statements.push_back(
                {statementSpan, HirExpressionStatement{control}});
            break;
          }
          case StatementKind::MatchArm:
            break;
          default:
            reject(statement,
                   "unsupported statement reached production HIR gate");
            break;
          }
        }
      }
    }

    for (auto &expression : hir.expressions) {
      const auto *declaration =
          std::get_if<HirDeclarationExpression>(&expression.payload);
      if (declaration == nullptr)
        continue;
      const auto found =
          std::find_if(hir.declarations.begin(), hir.declarations.end(),
                       [&](const HirDeclaration &item) {
                         return item.id == declaration->declaration;
                       });
      if (found == hir.declarations.end())
        continue;
      const auto *function =
          std::get_if<HirFunctionDeclaration>(&found->payload);
      if (function != nullptr &&
          functionTypes.contains(function->function.value))
        expression.type = functionTypes.at(function->function.value);
    }
    return gate;
  };

  // The remaining callbacks are installed below after body construction is
  // validated. They are intentionally derived only from typed ids.
  result.driverOptions.semanticPipeline.mirValueResolvers.local =
      [](std::uint32_t local) { return std::optional{MirLocalId{local + 1}}; };
  result.driverOptions.semanticPipeline.mirValueResolvers.temporary =
      [](HirExpressionId expression, HirTypeId) {
        return std::optional{MirLocalId{expression.value + 1024}};
      };
  result.driverOptions.semanticPipeline.mirValueResolvers.function =
      [state](HirDeclarationId declaration) -> std::optional<HirFunctionId> {
    for (const auto &[source, mapped] : state->declarations) {
      if (mapped != declaration)
        continue;
      const auto function = state->functions.find(source);
      if (function != state->functions.end())
        return function->second;
    }
    return std::nullopt;
  };
  result.driverOptions.semanticPipeline
      .mirCallSite = [state](const ExpressionNode &node,
                             HirExpressionId expression) {
    std::optional<MirPlace> destination;
    const auto type = state->expressionTypes.find(node.id.value);
    if (!state->unitType || type == state->expressionTypes.end() ||
        type->second != *state->unitType) {
      destination = MirPlace{
          {}, MirLocalId{expression.value + 1024}, {}, AccessMode::Write};
    }
    return std::optional{MirCallSite{MirBasicBlockId{1}, std::nullopt,
                                     std::move(destination)}};
  };

  result.driverOptions.semanticPipeline
      .controlLowerer = [state](const SemanticControlLoweringRequest &request) {
    SemanticControlLoweringResult output;
    output.mir.span = request.hir.span;
    output.mir.path = request.hir.path;
    HirModule controlHir = request.hir;
    std::vector<std::pair<HirFunctionId, const FunctionInput *>> functions;
    for (const auto &[declaration, input] : state->functionsByDeclaration) {
      const auto mapped = request.mappings.functions.find(declaration);
      if (mapped == request.mappings.functions.end())
        continue;
      functions.emplace_back(mapped->second, &input);
    }
    std::sort(functions.begin(), functions.end(),
              [](const auto &left, const auto &right) {
                return left.first.value < right.first.value;
              });
    for (const auto &[functionId, inputPointer] : functions) {
      const auto &input = *inputPointer;
      const auto diagnosticCount = output.diagnostics.size();
      materializeControlFunction(controlHir, request.mappings, *state, input,
                                 functionId, output.diagnostics);
      const auto *function = controlHir.find(functionId);
      const auto *body = function && function->body
                             ? controlHir.find(*function->body)
                             : nullptr;
      if (function == nullptr || body == nullptr ||
          output.diagnostics.size() != diagnosticCount) {
        output.diagnostics.push_back(
            {SemanticControlDiagnosticCode::ResolverFailure, std::nullopt,
             std::nullopt, request.hir.span,
             "bound function has no materialized HIR body"});
        continue;
      }
      MirCfgLoweringOptions options;
      options.emitCleanupEdges = std::any_of(
          input.bodies.begin(), input.bodies.end(), [&](const auto &bodyId) {
            const auto items = state->bodyItems.find(bodyId);
            return items != state->bodyItems.end() &&
                   std::any_of(items->second.begin(), items->second.end(),
                               [](const auto &statement) {
                                 return statement.kind == StatementKind::Try;
                               });
          });
      options.resolvers.patternLocal = [state](HirPatternId pattern) {
        const auto found = state->patternLocals.find(pattern.value);
        return found == state->patternLocals.end()
                   ? std::optional<std::uint32_t>{}
                   : std::optional{found->second};
      };
      options.resolvers.function =
          [state](HirDeclarationId target) -> std::optional<HirFunctionId> {
        for (const auto &[source, mappedDeclaration] : state->declarations) {
          if (mappedDeclaration != target)
            continue;
          const auto found = state->functions.find(source);
          if (found != state->functions.end())
            return found->second;
        }
        return std::nullopt;
      };
      options.resolvers.localName = [input](std::uint32_t local, HirPatternId) {
        const auto found = input.localNames.find(local);
        return found == input.localNames.end() ? "local" + std::to_string(local)
                                               : found->second;
      };
      const auto lowered = lowerMirCfg(controlHir, *function, *body, options);
      if (lowered.accepted()) {
        output.mir.functions.push_back(*lowered.function);
      } else {
        for (const auto &diagnostic : lowered.diagnostics) {
          output.diagnostics.push_back(
              {SemanticControlDiagnosticCode::InvalidControlFlow, std::nullopt,
               std::nullopt, diagnostic.span, diagnostic.message});
        }
      }
      for (const auto &sourceBody : input.bodies) {
        output.loweredBodies.push_back(StatementBodyId{sourceBody});
        const auto statements = state->bodyItems.find(sourceBody);
        if (statements != state->bodyItems.end())
          for (const auto &statement : statements->second)
            output.loweredStatements.push_back(statement.id);
      }
    }
    for (const auto &[id, mapped] : request.mappings.expressions) {
      static_cast<void>(mapped);
      output.loweredExpressions.push_back(ExpressionId{id});
    }
    std::sort(output.loweredExpressions.begin(),
              output.loweredExpressions.end(),
              [](const auto &left, const auto &right) {
                return left.value < right.value;
              });
    return output;
  };

  std::sort(result.diagnostics.begin(), result.diagnostics.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.nodeId, left.code, left.message) <
                     std::tie(right.nodeId, right.code, right.message);
            });
  result.diagnostics.erase(
      std::unique(result.diagnostics.begin(), result.diagnostics.end()),
      result.diagnostics.end());
  return result;
}

PackageSemanticInput
buildPackageSemanticInput(const DeclarationGraph &declarations,
                          const TypeGraph &types, const PatternGraph &patterns,
                          const ExpressionGraph &expressions,
                          const StatementGraph &statements,
                          PackageSemanticConfiguration configuration) {
  return buildPackageSemanticInput(declarations, types, patterns, expressions,
                                   statements, ControlGraph{},
                                   std::move(configuration));
}

} // namespace zeno::stage0::semantic
