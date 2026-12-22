#include "mir_cfg_lowering.h"

#include <algorithm>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

static_assert(std::variant_size_v<HirExpressionPayload> == 17,
              "update CFG lowering for the new HIR expression variant");
static_assert(std::variant_size_v<HirStatementPayload> == 2,
              "update CFG lowering for the new HIR statement variant");
static_assert(std::variant_size_v<HirPatternPayload> == 8,
              "update CFG lowering for the new HIR pattern variant");

class MirCfgLowerer {
public:
  MirCfgLowerer(const HirModule &module, const HirFunction &function,
                const HirBody &body, const MirCfgLoweringOptions &options)
      : module_(module), hirFunction_(function), rootBody_(body),
        options_(options) {}

  MirCfgLoweringResult run() {
    validateInput();
    if (!diagnostics_.empty())
      return finish();

    result_.hirFunction = hirFunction_.id;
    result_.span = hirFunction_.span;
    result_.name = hirFunction_.name;
    addLocal(hirFunction_.span, "return", hirFunction_.returnType,
             MirLocalKind::Return, OwnershipKind::Copy, true);
    returnLocal_ = MirLocalId{0};
    addParameters();

    result_.entry = addBlock(rootBody_.span, false);
    auto current = lowerBody(rootBody_, result_.entry, returnLocal_);
    if (current)
      terminate(*current, rootBody_.span, MirReturnTerminator{});

    return finish();
  }

private:
  struct PatternDecision {
    bool otherwise = false;
    std::vector<HirConstValue> values;
  };

  MirCfgLoweringResult finish() {
    MirCfgLoweringResult output;
    output.diagnostics = std::move(diagnostics_);
    if (output.diagnostics.empty())
      output.function = std::move(result_);
    return output;
  }

  void diagnose(MirCfgDiagnosticCode code, const SourceSpan &span,
                std::string message,
                std::optional<HirExpressionId> expression = std::nullopt,
                std::optional<HirPatternId> pattern = std::nullopt) {
    diagnostics_.push_back({code, span, hirFunction_.id, rootBody_.id,
                            expression, pattern, std::move(message)});
  }

  void validateInput() {
    const auto *storedFunction = module_.find(hirFunction_.id);
    if (storedFunction == nullptr) {
      diagnose(MirCfgDiagnosticCode::MissingFunction, hirFunction_.span,
               "HIR module does not contain the requested function");
    }
    const auto *storedBody = module_.find(rootBody_.id);
    if (storedBody == nullptr) {
      diagnose(MirCfgDiagnosticCode::MissingBody, rootBody_.span,
               "HIR module does not contain the requested body");
    }
    if (!hirFunction_.body) {
      diagnose(MirCfgDiagnosticCode::MissingBody, hirFunction_.span,
               "HIR function has no body");
    } else if (*hirFunction_.body != rootBody_.id) {
      diagnose(MirCfgDiagnosticCode::BodyMismatch, rootBody_.span,
               "HIR body is not the requested function body");
    }
  }

  OwnershipKind ownership(HirTypeId type) const {
    return options_.resolvers.ownership
               ? options_.resolvers.ownership(type)
               : OwnershipKind::Copy;
  }

  bool mutableStorage(HirTypeId type) const {
    return options_.resolvers.mutableStorage
               ? options_.resolvers.mutableStorage(type)
               : true;
  }

  bool isUnitType(HirTypeId type) const {
    const auto *node = module_.find(type);
    const auto *primitive =
        node == nullptr ? nullptr : std::get_if<HirPrimitiveType>(&node->payload);
    return primitive != nullptr && primitive->kind == HirPrimitiveKind::Unit;
  }

  bool isBoolType(HirTypeId type) const {
    const auto *node = module_.find(type);
    const auto *primitive =
        node == nullptr ? nullptr : std::get_if<HirPrimitiveType>(&node->payload);
    return primitive != nullptr && primitive->kind == HirPrimitiveKind::Bool;
  }

  bool isNeverType(HirTypeId type) const {
    const auto *node = module_.find(type);
    const auto *primitive =
        node == nullptr ? nullptr : std::get_if<HirPrimitiveType>(&node->payload);
    return primitive != nullptr && primitive->kind == HirPrimitiveKind::Never;
  }

  MirLocalId addLocal(const SourceSpan &span, std::string name, HirTypeId type,
                      MirLocalKind kind, OwnershipKind owner,
                      bool isMutable) {
    const MirLocalId id{static_cast<std::uint32_t>(result_.locals.size())};
    result_.locals.push_back({id, span, std::move(name), type, kind, owner,
                              isMutable, std::nullopt});
    return id;
  }

  std::string patternName(HirPatternId pattern, std::string fallback) const {
    const auto *node = module_.find(pattern);
    if (node != nullptr) {
      if (const auto *binding =
              std::get_if<HirBindingPattern>(&node->payload))
        return binding->name;
    }
    return fallback;
  }

  void addParameters() {
    std::uint32_t ordinal = 0;
    for (const auto &parameter : hirFunction_.parameters) {
      if (hirLocals_.contains(parameter.local)) {
        diagnose(MirCfgDiagnosticCode::DuplicateLocal, parameter.span,
                 "HIR parameter local is duplicated", std::nullopt,
                 parameter.pattern);
        continue;
      }
      std::string name = patternName(
          parameter.pattern, "arg" + std::to_string(ordinal));
      if (options_.resolvers.localName)
        name = options_.resolvers.localName(parameter.local, parameter.pattern);
      const auto local = addLocal(
          parameter.span, std::move(name), parameter.type,
          MirLocalKind::Parameter, ownership(parameter.type),
          parameter.access == AccessMode::Write ||
              parameter.access == AccessMode::ReadWrite ||
              parameter.access == AccessMode::BorrowMutable);
      hirLocals_.emplace(parameter.local, local);
      nextInferredLocal_ = std::max(nextInferredLocal_, parameter.local + 1);
      ++ordinal;
    }
  }

  std::optional<MirLocalId> ensureBindingLocal(HirPatternId pattern) {
    if (const auto found = patternLocals_.find(pattern.value);
        found != patternLocals_.end())
      return found->second;
    const auto *node = module_.find(pattern);
    if (node == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, rootBody_.span,
               "binding pattern is dangling", std::nullopt, pattern);
      return std::nullopt;
    }
    const auto *binding = std::get_if<HirBindingPattern>(&node->payload);
    if (binding == nullptr) {
      diagnose(MirCfgDiagnosticCode::UnsupportedPattern, node->span,
               "pattern does not introduce one MIR local", std::nullopt,
               pattern);
      return std::nullopt;
    }

    std::uint32_t hirLocal = nextInferredLocal_;
    if (options_.resolvers.patternLocal) {
      const auto resolved = options_.resolvers.patternLocal(pattern);
      if (!resolved) {
        diagnose(MirCfgDiagnosticCode::ResolverFailure, node->span,
                 "binding pattern has no resolved HIR local", std::nullopt,
                 pattern);
        return std::nullopt;
      }
      hirLocal = *resolved;
    } else {
      while (hirLocals_.contains(hirLocal))
        ++hirLocal;
    }
    if (hirLocals_.contains(hirLocal)) {
      diagnose(MirCfgDiagnosticCode::DuplicateLocal, node->span,
               "binding resolves to an existing HIR local", std::nullopt,
               pattern);
      return std::nullopt;
    }

    std::string name = binding->name;
    if (options_.resolvers.localName)
      name = options_.resolvers.localName(hirLocal, pattern);
    const auto local =
        addLocal(node->span, std::move(name), node->type, MirLocalKind::User,
                 ownership(node->type), mutableStorage(node->type));
    hirLocals_.emplace(hirLocal, local);
    patternLocals_.emplace(pattern.value, local);
    nextInferredLocal_ = std::max(nextInferredLocal_, hirLocal + 1);
    return local;
  }

  MirLocalId temporary(const HirExpression &expression) {
    if (const auto found = temporaries_.find(expression.id.value);
        found != temporaries_.end())
      return found->second;
    const auto local = addLocal(expression.span,
                                "_t" + std::to_string(expression.id.value),
                                expression.type, MirLocalKind::Temporary,
                                ownership(expression.type), true);
    temporaries_.emplace(expression.id.value, local);
    return local;
  }

  MirBasicBlockId addBlock(const SourceSpan &span, bool cleanup) {
    const MirBasicBlockId id{
        static_cast<std::uint32_t>(result_.blocks.size())};
    result_.blocks.push_back(
        {id, span, cleanup, {}, {span, MirUnreachableTerminator{}}});
    terminated_.push_back(false);
    return id;
  }

  MirBasicBlock &block(MirBasicBlockId id) {
    return result_.blocks[id.value];
  }

  template <typename Payload>
  void terminate(MirBasicBlockId id, const SourceSpan &span, Payload payload) {
    if (terminated_[id.value]) {
      diagnose(MirCfgDiagnosticCode::InternalInvariant, span,
               "MIR basic block was terminated twice");
      return;
    }
    block(id).terminator = {span, MirTerminatorPayload{std::move(payload)}};
    terminated_[id.value] = true;
  }

  void emit(MirBasicBlockId id, const SourceSpan &span,
            MirStatementPayload payload) {
    if (terminated_[id.value]) {
      diagnose(MirCfgDiagnosticCode::InternalInvariant, span,
               "MIR statement follows a terminator");
      return;
    }
    block(id).statements.push_back({span, std::move(payload)});
  }

  MirPlace place(const SourceSpan &span, MirLocalId local,
                 AccessMode access) const {
    return {span, local, {}, access};
  }

  MirValueResolvers valueResolvers() {
    MirValueResolvers resolvers;
    resolvers.local = [this](std::uint32_t local)
        -> std::optional<MirLocalId> {
      const auto found = hirLocals_.find(local);
      return found == hirLocals_.end() ? std::nullopt
                                       : std::optional<MirLocalId>(found->second);
    };
    resolvers.temporary = [this](HirExpressionId expression, HirTypeId)
        -> std::optional<MirLocalId> {
      const auto *node = module_.find(expression);
      return node == nullptr ? std::nullopt
                             : std::optional<MirLocalId>(temporary(*node));
    };
    resolvers.function = options_.resolvers.function;
    resolvers.aggregateKind = options_.resolvers.aggregateKind;
    return resolvers;
  }

  template <typename T>
  std::optional<T> takeValueResult(MirValueLoweringResult<T> lowered,
                                   const HirExpression &expression) {
    for (const auto &diagnostic : lowered.diagnostics) {
      MirCfgDiagnosticCode code = MirCfgDiagnosticCode::InvalidValue;
      if (diagnostic.code == MirValueDiagnosticCode::MissingResolver ||
          diagnostic.code == MirValueDiagnosticCode::UnresolvedLocal ||
          diagnostic.code == MirValueDiagnosticCode::UnresolvedTemporary)
        code = MirCfgDiagnosticCode::ResolverFailure;
      else if (diagnostic.code == MirValueDiagnosticCode::InvalidCall)
        code = MirCfgDiagnosticCode::InvalidCall;
      diagnose(code, diagnostic.span.valid() ? diagnostic.span
                                             : expression.span,
               diagnostic.message, expression.id);
    }
    return lowered.value;
  }

  std::optional<MirOperand> operand(HirExpressionId id) {
    const auto *expression = module_.find(id);
    if (expression == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, rootBody_.span,
               "operand expression is dangling", id);
      return std::nullopt;
    }
    const bool direct =
        std::holds_alternative<HirLiteralExpression>(expression->payload) ||
        std::holds_alternative<HirLocalExpression>(expression->payload) ||
        std::holds_alternative<HirDeclarationExpression>(expression->payload) ||
        std::holds_alternative<HirFieldExpression>(expression->payload) ||
        std::holds_alternative<HirIndexExpression>(expression->payload) ||
        (std::holds_alternative<HirUnaryExpression>(expression->payload) &&
         std::get<HirUnaryExpression>(expression->payload).operation ==
             HirUnaryOperator::Dereference);
    if (direct) {
      auto lowered = takeValueResult(
          lowerMirRvalue(module_, id, valueResolvers()), *expression);
      if (!lowered)
        return std::nullopt;
      const auto *use = std::get_if<MirUseRvalue>(&*lowered);
      if (use == nullptr) {
        diagnose(MirCfgDiagnosticCode::InternalInvariant, expression->span,
                 "direct HIR operand did not lower to MIR use", id);
        return std::nullopt;
      }
      return use->operand;
    }
    const auto local = temporary(*expression);
    const auto access = expression->access == AccessMode::Move
                            ? AccessMode::Move
                            : AccessMode::Read;
    auto source = place(expression->span, local, access);
    if (access == AccessMode::Move)
      return MirMoveOperand{std::move(source)};
    return MirCopyOperand{std::move(source)};
  }

  std::optional<MirBasicBlockId>
  materializeRvalue(const HirExpression &expression, MirBasicBlockId current) {
    auto lowered = takeValueResult(
        lowerMirRvalue(module_, expression.id, valueResolvers()), expression);
    if (!lowered)
      return std::nullopt;
    const auto destination = temporary(expression);
    emit(current, expression.span,
         MirAssignStatement{place(expression.span, destination,
                                  AccessMode::Write),
                            std::move(*lowered)});
    return current;
  }

  void emitUnit(MirBasicBlockId current, const SourceSpan &span,
                MirLocalId destination, HirTypeId type) {
    HirLiteral literal{span, type, HirUnitValue{}};
    emit(current, span,
         MirAssignStatement{place(span, destination, AccessMode::Write),
                            MirUseRvalue{MirConstantOperand{literal}}});
  }

  bool assignExpression(MirBasicBlockId current, const SourceSpan &span,
                        MirLocalId destination, HirExpressionId expression) {
    const auto source = operand(expression);
    if (!source)
      return false;
    emit(current, span,
         MirAssignStatement{place(span, destination, AccessMode::Write),
                            MirUseRvalue{*source}});
    return true;
  }

  std::optional<MirBasicBlockId>
  lowerDependencies(const std::vector<HirExpressionId> &dependencies,
                    MirBasicBlockId current) {
    std::optional<MirBasicBlockId> flow = current;
    for (const auto dependency : dependencies) {
      if (!flow)
        break;
      flow = lowerExpression(dependency, *flow);
    }
    return flow;
  }

  std::optional<MirBasicBlockId> lowerExpression(HirExpressionId id,
                                                  MirBasicBlockId current) {
    const auto *expression = module_.find(id);
    if (expression == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, rootBody_.span,
               "HIR expression is dangling", id);
      return std::nullopt;
    }
    if (!activeExpressions_.insert(id.value).second) {
      diagnose(MirCfgDiagnosticCode::InvalidControlFlow, expression->span,
               "HIR expression dependency contains a cycle", id);
      return std::nullopt;
    }
    struct Guard {
      std::unordered_set<std::uint32_t> &active;
      std::uint32_t id;
      ~Guard() { active.erase(id); }
    } guard{activeExpressions_, id.value};

    return std::visit(
        Overloaded{
            [&](const HirLiteralExpression &)
                -> std::optional<MirBasicBlockId> { return current; },
            [&](const HirLocalExpression &value)
                -> std::optional<MirBasicBlockId> {
              if (!hirLocals_.contains(value.local)) {
                diagnose(MirCfgDiagnosticCode::ResolverFailure,
                         expression->span,
                         "HIR local has no MIR storage", expression->id);
                return std::nullopt;
              }
              return current;
            },
            [&](const HirDeclarationExpression &)
                -> std::optional<MirBasicBlockId> { return current; },
            [&](const HirUnaryExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerExpression(value.operand, current);
              if (!flow || value.operation == HirUnaryOperator::Dereference)
                return flow;
              return materializeRvalue(*expression, *flow);
            },
            [&](const HirBinaryExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerDependencies({value.left, value.right}, current);
              return flow ? materializeRvalue(*expression, *flow)
                          : std::nullopt;
            },
            [&](const HirAssignmentExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerDependencies({value.target, value.value}, current);
              if (!flow)
                return std::nullopt;
              auto lowered = takeValueResult(
                  lowerMirAssignment(module_, expression->id, valueResolvers()),
                  *expression);
              if (!lowered)
                return std::nullopt;
              emit(*flow, expression->span, std::move(*lowered));
              const auto destination = temporary(*expression);
              emitUnit(*flow, expression->span, destination, expression->type);
              return flow;
            },
            [&](const HirCallExpression &value)
                -> std::optional<MirBasicBlockId> {
              if (std::holds_alternative<HirConstructorCallTarget>(value.target)) {
                auto flow = lowerDependencies(value.arguments, current);
                return flow ? materializeRvalue(*expression, *flow)
                            : std::nullopt;
              }
              if (std::holds_alternative<HirBuiltinCallTarget>(value.target)) {
                diagnose(MirCfgDiagnosticCode::InvalidCall, expression->span,
                         "builtin call has no MIR call representation",
                         expression->id);
                return std::nullopt;
              }
              std::vector<HirExpressionId> dependencies;
              if (const auto *indirect =
                      std::get_if<HirIndirectCallTarget>(&value.target))
                dependencies.push_back(indirect->callee);
              dependencies.insert(dependencies.end(), value.arguments.begin(),
                                  value.arguments.end());
              auto flow = lowerDependencies(dependencies, current);
              return flow ? lowerCall(*expression, *flow) : std::nullopt;
            },
            [&](const HirFieldExpression &value)
                -> std::optional<MirBasicBlockId> {
              return lowerExpression(value.base, current);
            },
            [&](const HirIndexExpression &value)
                -> std::optional<MirBasicBlockId> {
              return lowerDependencies({value.base, value.index}, current);
            },
            [&](const HirTupleExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerDependencies(value.elements, current);
              return flow ? materializeRvalue(*expression, *flow)
                          : std::nullopt;
            },
            [&](const HirBorrowExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerExpression(value.value, current);
              return flow ? materializeRvalue(*expression, *flow)
                          : std::nullopt;
            },
            [&](const HirCastExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerExpression(value.value, current);
              return flow ? materializeRvalue(*expression, *flow)
                          : std::nullopt;
            },
            [&](const HirBlockExpression &value)
                -> std::optional<MirBasicBlockId> {
              const auto *body = module_.find(value.body);
              if (body == nullptr) {
                diagnose(MirCfgDiagnosticCode::DanglingReference,
                         expression->span, "block body is dangling",
                         expression->id);
                return std::nullopt;
              }
              return lowerBody(*body, current, temporary(*expression));
            },
            [&](const HirIfExpression &value)
                -> std::optional<MirBasicBlockId> {
              return lowerIf(*expression, value, current);
            },
            [&](const HirMatchExpression &value)
                -> std::optional<MirBasicBlockId> {
              return lowerMatch(*expression, value, current);
            },
            [&](const HirControlExpression &value)
                -> std::optional<MirBasicBlockId> {
              return lowerControl(*expression, value, current);
            },
            [&](const HirAwaitExpression &value)
                -> std::optional<MirBasicBlockId> {
              auto flow = lowerExpression(value.value, current);
              if (!flow)
                return std::nullopt;
              emit(*flow, expression->span,
                   MirSuspendStatement{MirSuspendKind::Await});
              return flow;
            }},
        expression->payload);
  }

  const HirBody *validateLoopBody(const HirExpression &expression,
                                  HirBodyId bodyId,
                                  std::string_view loopName) {
    if (!isUnitType(expression.type)) {
      diagnose(MirCfgDiagnosticCode::InvalidValue, expression.span,
               std::string(loopName) + " expression requires Unit type",
               expression.id);
      return nullptr;
    }
    const auto *body = module_.find(bodyId);
    if (body == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, expression.span,
               std::string(loopName) + " body is dangling", expression.id);
      return nullptr;
    }
    if (body->tail) {
      const auto *tail = module_.find(*body->tail);
      if (tail == nullptr) {
        diagnose(MirCfgDiagnosticCode::DanglingReference, body->span,
                 std::string(loopName) + " body tail is dangling",
                 expression.id);
        return nullptr;
      }
      if (!isUnitType(tail->type) && !isNeverType(tail->type)) {
        diagnose(MirCfgDiagnosticCode::InvalidValue, tail->span,
                 std::string(loopName) +
                     " body must complete with Unit or Never",
                 expression.id);
        return nullptr;
      }
    }
    return body;
  }

  std::optional<MirBasicBlockId>
  lowerLoopTransfer(const HirExpression &expression, MirBasicBlockId current,
                    MirLoopTransferKind transfer) {
    auto resolved = loopContext_.target(transfer, expression.span);
    if (!resolved.accepted()) {
      if (resolved.diagnostic) {
        resolved.diagnostic->function = hirFunction_.id;
        resolved.diagnostic->body = rootBody_.id;
        resolved.diagnostic->expression = expression.id;
        diagnostics_.push_back(std::move(*resolved.diagnostic));
      }
      return std::nullopt;
    }
    terminate(current, expression.span,
              MirGotoTerminator{MirEdge{*resolved.target,
                                        MirEdgeKind::Normal}});
    return std::nullopt;
  }

  std::optional<MirBasicBlockId>
  lowerWhile(const HirExpression &expression, const HirWhileExpression &value,
             MirBasicBlockId current) {
    const auto *condition = module_.find(value.condition);
    const auto *body = validateLoopBody(expression, value.body, "while");
    if (condition == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, expression.span,
               "while condition is dangling", expression.id);
      return std::nullopt;
    }
    if (!isBoolType(condition->type)) {
      diagnose(MirCfgDiagnosticCode::InvalidValue, condition->span,
               "while condition requires Bool type", expression.id);
      return std::nullopt;
    }
    if (body == nullptr)
      return std::nullopt;

    const auto conditionBlock = addBlock(condition->span, false);
    terminate(current, expression.span,
              MirGotoTerminator{MirEdge{conditionBlock, MirEdgeKind::Normal}});
    auto conditionFlow = lowerExpression(value.condition, conditionBlock);
    const auto conditionValue = operand(value.condition);
    if (!conditionFlow || !conditionValue)
      return std::nullopt;

    const auto bodyBlock = addBlock(body->span, false);
    const auto exitBlock = addBlock(expression.span, false);
    terminate(*conditionFlow, condition->span,
              MirSwitchIntTerminator{
                  *conditionValue,
                  {{HirConstValue{true},
                    MirEdge{bodyBlock, MirEdgeKind::Normal}}},
                  MirEdge{exitBlock, MirEdgeKind::Normal}});

    loopContext_.push(
        {exitBlock, conditionBlock, cleanupContext_.size()});
    const auto bodyFlow = lowerBody(*body, bodyBlock, std::nullopt);
    const bool popped = loopContext_.pop();
    if (!popped) {
      diagnose(MirCfgDiagnosticCode::InternalInvariant, expression.span,
               "while loop scope was lost during CFG lowering",
               expression.id);
      return std::nullopt;
    }
    if (bodyFlow) {
      terminate(*bodyFlow, body->span,
                MirGotoTerminator{
                    MirEdge{conditionBlock, MirEdgeKind::Normal}});
    }
    emitUnit(exitBlock, expression.span, temporary(expression),
             expression.type);
    return exitBlock;
  }

  bool validateForPattern(HirPatternId id, bool iteratorPattern,
                          const SourceSpan &span,
                          HirExpressionId expression) {
    const auto *pattern = module_.find(id);
    if (pattern == nullptr) {
      diagnose(MirCfgDiagnosticCode::InvalidForIteratorContract, span,
               iteratorPattern ? "for iterator binding pattern is dangling"
                               : "for item pattern is dangling",
               expression, id);
      return false;
    }
    if (!iteratorPattern &&
        std::holds_alternative<HirWildcardPattern>(pattern->payload))
      return true;
    const auto *binding = std::get_if<HirBindingPattern>(&pattern->payload);
    if (binding == nullptr || binding->subpattern) {
      diagnose(
          MirCfgDiagnosticCode::InvalidForIteratorContract, pattern->span,
          iteratorPattern
              ? "for iterator contract requires one plain binding pattern"
              : "for item contract supports only wildcard or plain binding",
          expression, id);
      return false;
    }
    return true;
  }

  bool bindForPattern(HirPatternId pattern, HirExpressionId source,
                      MirBasicBlockId current, bool allowWildcard) {
    const auto *node = module_.find(pattern);
    if (node == nullptr)
      return false;
    if (allowWildcard &&
        std::holds_alternative<HirWildcardPattern>(node->payload))
      return true;
    const auto local = ensureBindingLocal(pattern);
    if (!local)
      return false;
    emit(current, node->span, MirStorageLiveStatement{*local});
    return assignExpression(current, node->span, *local, source);
  }

  std::optional<MirBasicBlockId>
  lowerFor(const HirExpression &expression, const HirForExpression &value,
           MirBasicBlockId current) {
    const auto &contract = value.iterator;
    const auto *body = validateLoopBody(expression, value.body, "for");
    const auto *initialize = module_.find(contract.initialize);
    const auto *hasNext = module_.find(contract.hasNext);
    const auto *next = module_.find(contract.next);
    const auto *iteratorPattern = module_.find(contract.iteratorPattern);
    const auto *itemPattern = module_.find(value.itemPattern);
    bool valid = body != nullptr;
    valid = validateForPattern(contract.iteratorPattern, true, expression.span,
                               expression.id) &&
            valid;
    valid = validateForPattern(value.itemPattern, false, expression.span,
                               expression.id) &&
            valid;
    if (contract.initialize == contract.hasNext ||
        contract.initialize == contract.next ||
        contract.hasNext == contract.next) {
      diagnose(MirCfgDiagnosticCode::InvalidForIteratorContract,
               expression.span,
               "for iterator contract requires distinct initialize, "
               "has-next, and next expressions",
               expression.id);
      valid = false;
    }
    if (initialize == nullptr || hasNext == nullptr || next == nullptr) {
      diagnose(MirCfgDiagnosticCode::InvalidForIteratorContract,
               expression.span,
               "for iterator contract contains a dangling expression",
               expression.id);
      valid = false;
    }
    if (hasNext != nullptr && !isBoolType(hasNext->type)) {
      diagnose(MirCfgDiagnosticCode::InvalidForIteratorContract,
               hasNext->span,
               "for iterator has-next expression requires Bool type",
               expression.id);
      valid = false;
    }
    if (initialize != nullptr && iteratorPattern != nullptr &&
        initialize->type != iteratorPattern->type) {
      diagnose(MirCfgDiagnosticCode::InvalidForIteratorContract,
               initialize->span,
               "for iterator initializer type does not match its binding",
               expression.id, contract.iteratorPattern);
      valid = false;
    }
    if (next != nullptr && itemPattern != nullptr &&
        next->type != itemPattern->type) {
      diagnose(MirCfgDiagnosticCode::InvalidForIteratorContract, next->span,
               "for iterator next type does not match the item pattern",
               expression.id, value.itemPattern);
      valid = false;
    }
    if (!valid)
      return std::nullopt;

    auto initialized = lowerExpression(contract.initialize, current);
    if (!initialized ||
        !bindForPattern(contract.iteratorPattern, contract.initialize,
                        *initialized, false))
      return std::nullopt;

    const auto conditionBlock = addBlock(hasNext->span, false);
    terminate(*initialized, expression.span,
              MirGotoTerminator{MirEdge{conditionBlock, MirEdgeKind::Normal}});
    auto conditionFlow = lowerExpression(contract.hasNext, conditionBlock);
    const auto conditionValue = operand(contract.hasNext);
    if (!conditionFlow || !conditionValue)
      return std::nullopt;

    const auto bodyBlock = addBlock(body->span, false);
    const auto exitBlock = addBlock(expression.span, false);
    terminate(*conditionFlow, hasNext->span,
              MirSwitchIntTerminator{
                  *conditionValue,
                  {{HirConstValue{true},
                    MirEdge{bodyBlock, MirEdgeKind::Normal}}},
                  MirEdge{exitBlock, MirEdgeKind::Normal}});

    loopContext_.push(
        {exitBlock, conditionBlock, cleanupContext_.size()});
    auto itemFlow = lowerExpression(contract.next, bodyBlock);
    if (itemFlow &&
        !bindForPattern(value.itemPattern, contract.next, *itemFlow, true))
      itemFlow = std::nullopt;
    const auto bodyFlow = itemFlow
                              ? lowerBody(*body, *itemFlow, std::nullopt)
                              : std::optional<MirBasicBlockId>{};
    const bool popped = loopContext_.pop();
    if (!popped) {
      diagnose(MirCfgDiagnosticCode::InternalInvariant, expression.span,
               "for loop scope was lost during CFG lowering", expression.id);
      return std::nullopt;
    }
    if (bodyFlow) {
      terminate(*bodyFlow, body->span,
                MirGotoTerminator{
                    MirEdge{conditionBlock, MirEdgeKind::Normal}});
    }
    if (!diagnostics_.empty())
      return std::nullopt;
    emitUnit(exitBlock, expression.span, temporary(expression),
             expression.type);
    return exitBlock;
  }

  const HirBody *validateTryBody(const HirExpression &expression,
                                 HirBodyId bodyId,
                                 std::string_view branchName) {
    const auto *body = module_.find(bodyId);
    if (body == nullptr) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, expression.span,
               std::string("fallible branch ") + std::string(branchName) +
                   " body is dangling",
               expression.id);
      return nullptr;
    }
    if (!body->tail) {
      if (!isUnitType(expression.type)) {
        diagnose(MirCfgDiagnosticCode::InvalidTryContract, body->span,
                 std::string("fallible branch ") + std::string(branchName) +
                     " body without a tail requires Unit result type",
                 expression.id);
        return nullptr;
      }
      return body;
    }
    const auto *tail = module_.find(*body->tail);
    if (tail == nullptr) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, body->span,
               std::string("fallible branch ") + std::string(branchName) +
                   " body tail is dangling",
               expression.id);
      return nullptr;
    }
    if (tail->type != expression.type && !isNeverType(tail->type)) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, tail->span,
               std::string("fallible branch ") + std::string(branchName) +
                   " body result type does not match the fallible branch expression",
               expression.id);
      return nullptr;
    }
    return body;
  }

  bool validateTryProjectedValue(const HirExpression &expression,
                                 HirPatternId patternId,
                                 HirExpressionId valueId,
                                 std::string_view branchName) {
    const auto *pattern = module_.find(patternId);
    const auto *value = module_.find(valueId);
    if (pattern == nullptr || value == nullptr) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, expression.span,
               std::string("fallible branch ") + std::string(branchName) +
                   " binding contains a dangling pattern or value",
               expression.id, patternId);
      return false;
    }
    if (!std::holds_alternative<HirWildcardPattern>(pattern->payload)) {
      const auto *binding = std::get_if<HirBindingPattern>(&pattern->payload);
      if (binding == nullptr || binding->subpattern) {
        diagnose(MirCfgDiagnosticCode::InvalidTryContract, pattern->span,
                 std::string("fallible branch ") + std::string(branchName) +
                     " requires a wildcard or plain binding pattern",
                 expression.id, patternId);
        return false;
      }
    }
    if (pattern->type != value->type) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, value->span,
               std::string("fallible branch ") + std::string(branchName) +
                   " projected value type does not match its pattern",
               expression.id, patternId);
      return false;
    }
    if (ownership(value->type) == OwnershipKind::Owned &&
        value->access != AccessMode::Move) {
      diagnose(MirCfgDiagnosticCode::InvalidOwnershipContract, value->span,
               std::string("fallible branch ") + std::string(branchName) +
                   " Owned projection must be moved into its binding",
               expression.id, patternId);
      return false;
    }
    return true;
  }

  bool bindTryPattern(const HirTryBranch &branch, MirBasicBlockId current) {
    const auto *pattern = module_.find(branch.pattern);
    if (pattern == nullptr)
      return false;
    if (std::holds_alternative<HirWildcardPattern>(pattern->payload))
      return true;
    const auto local = ensureBindingLocal(branch.pattern);
    if (!local)
      return false;
    emit(current, pattern->span, MirStorageLiveStatement{*local});
    return assignExpression(current, pattern->span, *local, branch.value);
  }

  std::optional<MirBasicBlockId>
  lowerTryBranch(const HirTryBranch &branch, const HirBody &body,
                 MirBasicBlockId entry,
                 MirLocalId destination, MirBasicBlockId join) {
    auto flow = lowerExpression(branch.value, entry);
    if (!flow || !bindTryPattern(branch, *flow))
      return std::nullopt;
    flow = lowerBody(body, *flow, destination);
    if (!flow)
      return std::nullopt;
    terminate(*flow, body.span,
              MirGotoTerminator{MirEdge{join, MirEdgeKind::Normal}});
    return join;
  }

  void lowerTryPropagation(const HirExpression &expression,
                           const HirTryPropagation &propagation,
                           MirBasicBlockId entry) {
    auto flow = lowerExpression(propagation.value, entry);
    if (!flow || !assignExpression(*flow, expression.span, returnLocal_,
                                   propagation.value))
      return;
    if (!options_.emitCleanupEdges) {
      terminate(*flow, expression.span, MirReturnTerminator{});
      return;
    }
    // Result-error propagation is an ordinary return, not an unwind. Keep its
    // exit block distinct so calls evaluated on the error path retain their
    // own typed cleanup edges without turning this return into an exception
    // cleanup block.
    const auto propagationExit = addBlock(expression.span, false);
    terminate(propagationExit, expression.span, MirReturnTerminator{});
    terminate(*flow, expression.span,
              MirGotoTerminator{
                  MirEdge{propagationExit, MirEdgeKind::Normal}});
  }

  std::optional<MirBasicBlockId>
  lowerTry(const HirExpression &expression, const HirTryExpression &value,
           MirBasicBlockId current) {
    const auto *source = module_.find(value.source);
    const auto *discriminant = module_.find(value.isSuccess);
    const auto *successBody =
        validateTryBody(expression, value.success.body, "success");
    bool valid = successBody != nullptr;
    if (source == nullptr || discriminant == nullptr) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, expression.span,
               "fallible branch source or success discriminator is dangling",
               expression.id);
      valid = false;
    }
    if (discriminant != nullptr && !isBoolType(discriminant->type)) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract,
               discriminant->span,
               "fallible branch success discriminator requires Bool type",
               expression.id);
      valid = false;
    }
    if (source != nullptr && ownership(source->type) == OwnershipKind::Owned &&
        source->access != AccessMode::Move) {
      diagnose(MirCfgDiagnosticCode::InvalidOwnershipContract, source->span,
               "fallible branch consumes an Owned source and therefore requires Move "
               "access",
               expression.id);
      valid = false;
    }
    valid = validateTryProjectedValue(expression, value.success.pattern,
                                      value.success.value, "success") &&
            valid;

    const HirBody *errorBody = nullptr;
    std::visit(
        Overloaded{
            [&](const HirTryBranch &branch) {
              errorBody = validateTryBody(expression, branch.body, "error");
              valid = validateTryProjectedValue(expression, branch.pattern,
                                                branch.value, "error") &&
                      errorBody != nullptr && valid;
            },
            [&](const HirTryPropagation &propagation) {
              const auto *projected = module_.find(propagation.value);
              if (projected == nullptr) {
                diagnose(MirCfgDiagnosticCode::InvalidTryContract,
                         expression.span,
                         "error propagation value is dangling", expression.id);
                valid = false;
                return;
              }
              if (projected->type != hirFunction_.returnType) {
                diagnose(MirCfgDiagnosticCode::InvalidTryContract,
                         projected->span,
                         "error propagation value type does not match the "
                         "function return type",
                         expression.id);
                valid = false;
              }
              if (ownership(projected->type) == OwnershipKind::Owned &&
                  projected->access != AccessMode::Move) {
                diagnose(MirCfgDiagnosticCode::InvalidOwnershipContract,
                         projected->span,
                         "error propagation of an Owned error requires Move "
                         "access",
                         expression.id);
                valid = false;
              }
            }},
        value.error);

    std::unordered_set<std::uint32_t> contractExpressions{
        value.source.value, value.isSuccess.value, value.success.value.value};
    const auto errorValue = std::visit(
        [](const auto &action) { return action.value; }, value.error);
    if (!contractExpressions.insert(errorValue.value).second ||
        contractExpressions.size() != 4) {
      diagnose(MirCfgDiagnosticCode::InvalidTryContract, expression.span,
               "fallible branch source, discriminator, success value, and error value "
               "must be distinct expressions",
               expression.id);
      valid = false;
    }
    if (!valid)
      return std::nullopt;

    auto sourceFlow = lowerExpression(value.source, current);
    if (!sourceFlow)
      return std::nullopt;
    auto discriminantFlow = lowerExpression(value.isSuccess, *sourceFlow);
    const auto condition = operand(value.isSuccess);
    if (!discriminantFlow || !condition)
      return std::nullopt;

    const auto successBlock = addBlock(successBody->span, false);
    const auto errorBlock = addBlock(expression.span, false);
    const auto join = addBlock(expression.span, false);
    terminate(*discriminantFlow, discriminant->span,
              MirSwitchIntTerminator{
                  *condition,
                  {{HirConstValue{true},
                    MirEdge{successBlock, MirEdgeKind::Normal}}},
                  MirEdge{errorBlock, MirEdgeKind::Normal}});

    const auto destination = temporary(expression);
    const bool successReachesJoin =
        lowerTryBranch(value.success, *successBody, successBlock, destination,
                       join)
            .has_value();
    bool errorReachesJoin = false;
    std::visit(
        Overloaded{
            [&](const HirTryBranch &branch) {
              errorReachesJoin =
                  lowerTryBranch(branch, *errorBody, errorBlock, destination,
                                 join)
                      .has_value();
            },
            [&](const HirTryPropagation &propagation) {
              lowerTryPropagation(expression, propagation, errorBlock);
            }},
        value.error);

    if (!successReachesJoin && !errorReachesJoin)
      terminate(join, expression.span, MirUnreachableTerminator{});
    return successReachesJoin || errorReachesJoin
               ? std::optional<MirBasicBlockId>(join)
               : std::nullopt;
  }

  std::optional<MirBasicBlockId>
  lowerControl(const HirExpression &expression,
               const HirControlExpression &value,
               MirBasicBlockId current) {
    return std::visit(
        Overloaded{
            [&](const std::monostate &)
                -> std::optional<MirBasicBlockId> {
              if (value.value) {
                auto flow = lowerExpression(*value.value, current);
                if (!flow ||
                    !assignExpression(*flow, expression.span, returnLocal_,
                                      *value.value))
                  return std::nullopt;
                terminate(*flow, expression.span, MirReturnTerminator{});
              } else {
                if (!isUnitType(hirFunction_.returnType)) {
                  diagnose(MirCfgDiagnosticCode::InvalidValue,
                           expression.span,
                           "return without a value requires Unit return type",
                           expression.id);
                  return std::nullopt;
                }
                emitUnit(current, expression.span, returnLocal_,
                         hirFunction_.returnType);
                terminate(current, expression.span, MirReturnTerminator{});
              }
              return std::nullopt;
            },
            [&](const auto &control) -> std::optional<MirBasicBlockId> {
              if (value.value) {
                diagnose(MirCfgDiagnosticCode::InvalidControlFlow,
                         expression.span,
                         "non-return control expression cannot carry a "
                         "return value",
                         expression.id);
                return std::nullopt;
              }
              using Control = std::decay_t<decltype(control)>;
              if constexpr (std::is_same_v<Control, HirWhileExpression>) {
                return lowerWhile(expression, control, current);
              } else if constexpr (std::is_same_v<Control,
                                                  HirForExpression>) {
                return lowerFor(expression, control, current);
              } else if constexpr (std::is_same_v<Control,
                                                  HirTryExpression>) {
                return lowerTry(expression, control, current);
              } else if constexpr (std::is_same_v<Control,
                                                  HirBreakExpression>) {
                return lowerLoopTransfer(expression, current,
                                         MirLoopTransferKind::Break);
              } else {
                return lowerLoopTransfer(expression, current,
                                         MirLoopTransferKind::Continue);
              }
            }},
        value.control);
  }

  std::optional<MirBasicBlockId> lowerCall(const HirExpression &expression,
                                           MirBasicBlockId current) {
    const auto next = addBlock(expression.span, false);
    std::optional<MirBasicBlockId> cleanup;
    if (options_.emitCleanupEdges) {
      cleanup = ensureCleanupBlock(expression.span);
      result_.facts.effects.add(Effect::MayPanic);
    }
    std::optional<MirPlace> destination;
    if (!isUnitType(expression.type)) {
      const auto local = temporary(expression);
      destination = place(expression.span, local, AccessMode::Write);
    }
    auto lowered = takeValueResult(
        lowerMirCallTerminator(
            module_, expression.id,
            MirCallSite{next, cleanup, std::move(destination)},
            valueResolvers()),
        expression);
    if (!lowered)
      return std::nullopt;
    terminate(current, expression.span, std::move(*lowered));
    return next;
  }

  MirBasicBlockId ensureCleanupBlock(const SourceSpan &span) {
    if (const auto target = cleanupContext_.currentTarget())
      return *target;
    const auto cleanup = addBlock(span, true);
    terminate(cleanup, span, MirUnreachableTerminator{});
    cleanupContext_.push(cleanup);
    return cleanup;
  }

  std::optional<MirBasicBlockId>
  lowerIf(const HirExpression &expression, const HirIfExpression &value,
          MirBasicBlockId current) {
    auto flow = lowerExpression(value.condition, current);
    const auto condition = operand(value.condition);
    if (!flow || !condition)
      return std::nullopt;

    const auto thenBlock = addBlock(expression.span, false);
    const auto elseBlock = addBlock(expression.span, false);
    const auto join = addBlock(expression.span, false);
    terminate(*flow, expression.span,
              MirSwitchIntTerminator{
                  *condition,
                  {{HirConstValue{true},
                    MirEdge{thenBlock, MirEdgeKind::Normal}}},
                  MirEdge{elseBlock, MirEdgeKind::Normal}});

    const auto destination = temporary(expression);
    bool reachesJoin = false;
    const auto *thenBody = module_.find(value.thenBody);
    if (thenBody == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, expression.span,
               "if then body is dangling", expression.id);
    } else if (auto thenFlow = lowerBody(*thenBody, thenBlock, destination)) {
      terminate(*thenFlow, thenBody->span,
                MirGotoTerminator{MirEdge{join, MirEdgeKind::Normal}});
      reachesJoin = true;
    }

    if (value.elseBody) {
      const auto *elseBody = module_.find(*value.elseBody);
      if (elseBody == nullptr) {
        diagnose(MirCfgDiagnosticCode::DanglingReference, expression.span,
                 "if else body is dangling", expression.id);
      } else if (auto elseFlow = lowerBody(*elseBody, elseBlock, destination)) {
        terminate(*elseFlow, elseBody->span,
                  MirGotoTerminator{MirEdge{join, MirEdgeKind::Normal}});
        reachesJoin = true;
      }
    } else {
      if (!isUnitType(expression.type)) {
        diagnose(MirCfgDiagnosticCode::InvalidValue, expression.span,
                 "if without else requires Unit result type", expression.id);
        terminate(elseBlock, expression.span, MirUnreachableTerminator{});
        if (!reachesJoin)
          terminate(join, expression.span, MirUnreachableTerminator{});
        return std::nullopt;
      }
      emitUnit(elseBlock, expression.span, destination, expression.type);
      terminate(elseBlock, expression.span,
                MirGotoTerminator{MirEdge{join, MirEdgeKind::Normal}});
      reachesJoin = true;
    }
    if (!reachesJoin)
      terminate(join, expression.span, MirUnreachableTerminator{});
    return reachesJoin ? std::optional<MirBasicBlockId>(join) : std::nullopt;
  }

  PatternDecision patternDecision(HirPatternId id) {
    PatternDecision decision;
    const auto *pattern = module_.find(id);
    if (pattern == nullptr) {
      diagnose(MirCfgDiagnosticCode::DanglingReference, rootBody_.span,
               "match pattern is dangling", std::nullopt, id);
      return decision;
    }
    std::visit(
        Overloaded{
            [&](const HirWildcardPattern &) { decision.otherwise = true; },
            [&](const HirBindingPattern &value) {
              if (value.subpattern)
                decision = patternDecision(*value.subpattern);
              else
                decision.otherwise = true;
            },
            [&](const HirLiteralPattern &value) {
              const auto &constant = value.literal.value;
              if (std::holds_alternative<bool>(constant) ||
                  std::holds_alternative<std::int64_t>(constant) ||
                  std::holds_alternative<std::uint64_t>(constant) ||
                  std::holds_alternative<char32_t>(constant)) {
                decision.values.push_back(constant);
              } else {
                diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                         pattern->span,
                         "literal pattern is not representable by switch-int",
                         std::nullopt, id);
              }
            },
            [&](const HirTuplePattern &) {
              diagnose(MirCfgDiagnosticCode::UnsupportedPattern, pattern->span,
                       "tuple match pattern needs structural pattern MIR",
                       std::nullopt, id);
            },
            [&](const HirStructPattern &) {
              diagnose(MirCfgDiagnosticCode::UnsupportedPattern, pattern->span,
                       "struct match pattern needs structural pattern MIR",
                       std::nullopt, id);
            },
            [&](const HirVariantPattern &) {
              diagnose(MirCfgDiagnosticCode::UnsupportedPattern, pattern->span,
                       "variant match pattern needs discriminant metadata",
                       std::nullopt, id);
            },
            [&](const HirRangePattern &) {
              diagnose(MirCfgDiagnosticCode::UnsupportedPattern, pattern->span,
                       "range match pattern needs range-test MIR",
                       std::nullopt, id);
            },
            [&](const HirOrPattern &value) {
              for (const auto alternative : value.alternatives) {
                auto nested = patternDecision(alternative);
                decision.otherwise = decision.otherwise || nested.otherwise;
                decision.values.insert(decision.values.end(),
                                       nested.values.begin(),
                                       nested.values.end());
              }
            }},
        pattern->payload);
    return decision;
  }

  bool patternIntroducesBinding(HirPatternId id) const {
    const auto *pattern = module_.find(id);
    if (pattern == nullptr)
      return false;
    return std::visit(
        Overloaded{
            [](const HirWildcardPattern &) { return false; },
            [](const HirBindingPattern &) { return true; },
            [](const HirLiteralPattern &) { return false; },
            [&](const HirTuplePattern &value) {
              return std::any_of(value.elements.begin(), value.elements.end(),
                                 [&](HirPatternId child) {
                                   return patternIntroducesBinding(child);
                                 });
            },
            [&](const HirStructPattern &value) {
              return std::any_of(value.fields.begin(), value.fields.end(),
                                 [&](const HirPatternField &field) {
                                   return patternIntroducesBinding(field.pattern);
                                 });
            },
            [&](const HirVariantPattern &value) {
              return std::any_of(value.positional.begin(),
                                 value.positional.end(),
                                 [&](HirPatternId child) {
                                   return patternIntroducesBinding(child);
                                 }) ||
                     std::any_of(value.fields.begin(), value.fields.end(),
                                 [&](const HirPatternField &field) {
                                   return patternIntroducesBinding(field.pattern);
                                 });
            },
            [](const HirRangePattern &) { return false; },
            [&](const HirOrPattern &value) {
              return std::any_of(value.alternatives.begin(),
                                 value.alternatives.end(),
                                 [&](HirPatternId child) {
                                   return patternIntroducesBinding(child);
                                 });
            }},
        pattern->payload);
  }

  bool bindMatchPattern(HirPatternId id, HirExpressionId scrutinee,
                        MirBasicBlockId current) {
    const auto *pattern = module_.find(id);
    if (pattern == nullptr)
      return false;
    return std::visit(
        Overloaded{
            [&](const HirWildcardPattern &) { return true; },
            [&](const HirBindingPattern &) {
              const auto local = ensureBindingLocal(id);
              if (!local)
                return false;
              emit(current, pattern->span, MirStorageLiveStatement{*local});
              return assignExpression(current, pattern->span, *local,
                                      scrutinee);
            },
            [&](const HirLiteralPattern &) { return true; },
            [&](const HirTuplePattern &) { return false; },
            [&](const HirStructPattern &) { return false; },
            [&](const HirVariantPattern &) { return false; },
            [&](const HirRangePattern &) { return false; },
            [&](const HirOrPattern &) {
              if (patternIntroducesBinding(id)) {
                diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                         pattern->span,
                         "or-pattern bindings need binding-set MIR",
                         std::nullopt, id);
                return false;
              }
              return true;
            }},
        pattern->payload);
  }

  std::optional<MirBasicBlockId>
  lowerMatch(const HirExpression &expression, const HirMatchExpression &value,
             MirBasicBlockId current) {
    if (value.arms.empty()) {
      diagnose(MirCfgDiagnosticCode::InvalidControlFlow, expression.span,
               "match expression has no arms", expression.id);
      return std::nullopt;
    }
    auto flow = lowerExpression(value.scrutinee, current);
    const auto discriminant = operand(value.scrutinee);
    if (!flow || !discriminant)
      return std::nullopt;
    const auto destination = temporary(expression);
    const auto join = addBlock(expression.span, false);
    auto decisionBlock = *flow;
    bool reachesJoin = false;

    for (const auto &arm : value.arms) {
      const auto decision = patternDecision(arm.pattern);
      if (!diagnostics_.empty() && decision.values.empty() &&
          !decision.otherwise)
        return std::nullopt;
      if (decision.values.empty() && !decision.otherwise) {
        diagnose(MirCfgDiagnosticCode::InvalidControlFlow, arm.span,
                 "match arm has no representable pattern alternatives",
                 expression.id, arm.pattern);
        return std::nullopt;
      }
      const auto selected = addBlock(arm.span, false);
      const auto nextDecision = addBlock(arm.span, false);
      if (decision.otherwise) {
        terminate(decisionBlock, arm.span,
                  MirGotoTerminator{MirEdge{selected, MirEdgeKind::Normal}});
      } else {
        std::vector<MirSwitchTarget> targets;
        std::vector<HirConstValue> seen;
        for (const auto &constant : decision.values) {
          if (std::find(seen.begin(), seen.end(), constant) != seen.end()) {
            diagnose(MirCfgDiagnosticCode::InvalidControlFlow, arm.span,
                     "match arm contains a duplicate switch value",
                     expression.id, arm.pattern);
            continue;
          }
          seen.push_back(constant);
          targets.push_back(
              {constant, MirEdge{selected, MirEdgeKind::Normal}});
        }
        terminate(decisionBlock, arm.span,
                  MirSwitchIntTerminator{
                      *discriminant, std::move(targets),
                      MirEdge{nextDecision, MirEdgeKind::Normal}});
      }

      auto armEntry = selected;
      if (!bindMatchPattern(arm.pattern, value.scrutinee, armEntry))
        return std::nullopt;
      if (arm.guard) {
        auto guardFlow = lowerExpression(*arm.guard, armEntry);
        const auto guardValue = operand(*arm.guard);
        if (!guardFlow || !guardValue)
          return std::nullopt;
        const auto bodyEntry = addBlock(arm.span, false);
        terminate(*guardFlow, arm.span,
                  MirSwitchIntTerminator{
                      *guardValue,
                      {{HirConstValue{true},
                        MirEdge{bodyEntry, MirEdgeKind::Normal}}},
                      MirEdge{nextDecision, MirEdgeKind::Normal}});
        armEntry = bodyEntry;
      } else if (decision.otherwise) {
        // An unguarded catch-all makes later decisions unreachable, but keeping
        // their blocks is harmless and preserves complete HIR diagnostics.
      }

      const auto *body = module_.find(arm.body);
      if (body == nullptr) {
        diagnose(MirCfgDiagnosticCode::DanglingReference, arm.span,
                 "match arm body is dangling", expression.id, arm.pattern);
      } else if (auto armFlow = lowerBody(*body, armEntry, destination)) {
        terminate(*armFlow, arm.span,
                  MirGotoTerminator{MirEdge{join, MirEdgeKind::Normal}});
        reachesJoin = true;
      }
      decisionBlock = nextDecision;
    }
    terminate(decisionBlock, expression.span, MirUnreachableTerminator{});
    if (!reachesJoin) {
      terminate(join, expression.span, MirUnreachableTerminator{});
      return std::nullopt;
    }
    return join;
  }

  std::optional<MirBasicBlockId> lowerBody(const HirBody &body,
                                           MirBasicBlockId current,
                                           std::optional<MirLocalId> destination) {
    std::optional<MirBasicBlockId> flow = current;
    for (const auto &statement : body.statements) {
      if (!flow)
        break;
      flow = std::visit(
          Overloaded{
              [&](const HirLetStatement &value)
                  -> std::optional<MirBasicBlockId> {
                auto initializer = lowerExpression(value.initializer, *flow);
                if (!initializer)
                  return std::nullopt;
                const auto *pattern = module_.find(value.pattern);
                if (pattern == nullptr) {
                  diagnose(MirCfgDiagnosticCode::DanglingReference,
                           statement.span, "let pattern is dangling",
                           value.initializer, value.pattern);
                  return std::nullopt;
                }
                return std::visit(
                    Overloaded{
                        [&](const HirWildcardPattern &)
                            -> std::optional<MirBasicBlockId> {
                          return initializer;
                        },
                        [&](const HirBindingPattern &binding)
                            -> std::optional<MirBasicBlockId> {
                          if (binding.subpattern) {
                            diagnose(
                                MirCfgDiagnosticCode::UnsupportedPattern,
                                pattern->span,
                                "let binding subpattern needs pattern-test MIR",
                                value.initializer, value.pattern);
                            return std::nullopt;
                          }
                          const auto local = ensureBindingLocal(value.pattern);
                          if (!local)
                            return std::nullopt;
                          emit(*initializer, statement.span,
                               MirStorageLiveStatement{*local});
                          if (!assignExpression(*initializer, statement.span,
                                                *local, value.initializer))
                            return std::nullopt;
                          return initializer;
                        },
                        [&](const HirLiteralPattern &)
                            -> std::optional<MirBasicBlockId> {
                          diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                                   pattern->span,
                                   "refutable literal pattern is invalid in let",
                                   value.initializer, value.pattern);
                          return std::nullopt;
                        },
                        [&](const HirTuplePattern &)
                            -> std::optional<MirBasicBlockId> {
                          diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                                   pattern->span,
                                   "tuple let pattern needs destructuring MIR",
                                   value.initializer, value.pattern);
                          return std::nullopt;
                        },
                        [&](const HirStructPattern &)
                            -> std::optional<MirBasicBlockId> {
                          diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                                   pattern->span,
                                   "struct let pattern needs destructuring MIR",
                                   value.initializer, value.pattern);
                          return std::nullopt;
                        },
                        [&](const HirVariantPattern &)
                            -> std::optional<MirBasicBlockId> {
                          diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                                   pattern->span,
                                   "variant let pattern needs discriminant MIR",
                                   value.initializer, value.pattern);
                          return std::nullopt;
                        },
                        [&](const HirRangePattern &)
                            -> std::optional<MirBasicBlockId> {
                          diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                                   pattern->span,
                                   "range pattern is invalid in let",
                                   value.initializer, value.pattern);
                          return std::nullopt;
                        },
                        [&](const HirOrPattern &)
                            -> std::optional<MirBasicBlockId> {
                          diagnose(MirCfgDiagnosticCode::UnsupportedPattern,
                                   pattern->span,
                                   "or pattern is invalid in let",
                                   value.initializer, value.pattern);
                          return std::nullopt;
                        }},
                    pattern->payload);
              },
              [&](const HirExpressionStatement &value)
                  -> std::optional<MirBasicBlockId> {
                return lowerExpression(value.expression, *flow);
              }},
          statement.payload);
    }
    if (!flow)
      return std::nullopt;
    if (body.tail) {
      flow = lowerExpression(*body.tail, *flow);
      if (!flow)
        return std::nullopt;
      if (destination &&
          !assignExpression(*flow, body.span, *destination, *body.tail))
        return std::nullopt;
    } else if (destination) {
      const auto *local = result_.find(*destination);
      const HirTypeId type = local == nullptr ? hirFunction_.returnType
                                              : local->type;
      if (!isUnitType(type)) {
        diagnose(MirCfgDiagnosticCode::InvalidValue, body.span,
                 "body without a tail requires Unit result type");
        return std::nullopt;
      }
      emitUnit(*flow, body.span, *destination, type);
    }
    return flow;
  }

  const HirModule &module_;
  const HirFunction &hirFunction_;
  const HirBody &rootBody_;
  const MirCfgLoweringOptions &options_;
  MirFunction result_;
  MirLocalId returnLocal_;
  std::uint32_t nextInferredLocal_ = 0;
  std::unordered_map<std::uint32_t, MirLocalId> hirLocals_;
  std::unordered_map<std::uint32_t, MirLocalId> patternLocals_;
  std::unordered_map<std::uint32_t, MirLocalId> temporaries_;
  std::unordered_set<std::uint32_t> activeExpressions_;
  std::vector<bool> terminated_;
  MirCleanupContext cleanupContext_;
  MirLoopContext loopContext_;
  std::vector<MirCfgDiagnostic> diagnostics_;
};

} // namespace

void MirLoopContext::push(MirLoopScope scope) {
  scopes_.push_back(std::move(scope));
}

bool MirLoopContext::pop() {
  if (scopes_.empty())
    return false;
  scopes_.pop_back();
  return true;
}

bool MirLoopContext::empty() const { return scopes_.empty(); }

std::size_t MirLoopContext::size() const { return scopes_.size(); }

const MirLoopScope *MirLoopContext::current() const {
  return scopes_.empty() ? nullptr : &scopes_.back();
}

MirLoopTargetResult
MirLoopContext::target(MirLoopTransferKind transfer,
                       const SourceSpan &span) const {
  if (const auto *scope = current()) {
    return {transfer == MirLoopTransferKind::Break ? scope->breakTarget
                                                   : scope->continueTarget,
            std::nullopt};
  }
  MirCfgDiagnostic diagnostic{
      MirCfgDiagnosticCode::OutsideLoop,
      span,
      std::nullopt,
      std::nullopt,
      std::nullopt,
      std::nullopt,
      transfer == MirLoopTransferKind::Break
          ? "break requested outside a loop context"
          : "continue requested outside a loop context"};
  return {std::nullopt, std::move(diagnostic)};
}

void MirCleanupContext::push(MirBasicBlockId target) {
  targets_.push_back(target);
}

bool MirCleanupContext::pop() {
  if (targets_.empty())
    return false;
  targets_.pop_back();
  return true;
}

bool MirCleanupContext::empty() const { return targets_.empty(); }

std::size_t MirCleanupContext::size() const { return targets_.size(); }

std::optional<MirBasicBlockId> MirCleanupContext::currentTarget() const {
  return targets_.empty() ? std::nullopt
                          : std::optional<MirBasicBlockId>(targets_.back());
}

std::optional<MirEdge> MirCleanupContext::currentEdge() const {
  const auto target = currentTarget();
  return target ? std::optional<MirEdge>(
                      MirEdge{*target, MirEdgeKind::Cleanup})
                : std::nullopt;
}

MirCfgLoweringResult lowerMirCfg(const HirModule &module,
                                 const HirFunction &function,
                                 const HirBody &body,
                                 const MirCfgLoweringOptions &options) {
  return MirCfgLowerer(module, function, body, options).run();
}

MirCfgLoweringResult lowerMirCfg(const HirModule &module,
                                 const HirFunction &function,
                                 const MirCfgLoweringOptions &options) {
  if (!function.body) {
    MirCfgLoweringResult result;
    result.diagnostics.push_back(
        {MirCfgDiagnosticCode::MissingBody, function.span, function.id,
         std::nullopt, std::nullopt, std::nullopt,
         "HIR function has no body"});
    return result;
  }
  const auto *body = module.find(*function.body);
  if (body == nullptr) {
    MirCfgLoweringResult result;
    result.diagnostics.push_back(
        {MirCfgDiagnosticCode::MissingBody, function.span, function.id,
         *function.body, std::nullopt, std::nullopt,
         "HIR function body is dangling"});
    return result;
  }
  return lowerMirCfg(module, function, *body, options);
}

MirCfgLoweringResult lowerMirCfg(const HirModule &module,
                                 HirFunctionId function,
                                 const MirCfgLoweringOptions &options) {
  const auto *node = module.find(function);
  if (node == nullptr) {
    MirCfgLoweringResult result;
    result.diagnostics.push_back(
        {MirCfgDiagnosticCode::MissingFunction, module.span, function,
         std::nullopt, std::nullopt, std::nullopt,
         "HIR module does not contain the requested function"});
    return result;
  }
  return lowerMirCfg(module, *node, options);
}

} // namespace zeno::stage0::semantic
