#include "mir_cfg_lowering.h"

#include <algorithm>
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

static_assert(std::variant_size_v<HirExpressionPayload> == 16,
              "update CFG lowering for the new HIR expression variant");
static_assert(std::variant_size_v<HirStatementPayload> == 2,
              "update CFG lowering for the new HIR statement variant");
static_assert(std::variant_size_v<HirPatternPayload> == 8,
              "update CFG lowering for the new HIR pattern variant");

const char *unsupportedControlName(MirUnsupportedHirControl control) {
  switch (control) {
  case MirUnsupportedHirControl::While: return "while";
  case MirUnsupportedHirControl::For: return "for";
  case MirUnsupportedHirControl::Try: return "try";
  case MirUnsupportedHirControl::Break: return "break";
  case MirUnsupportedHirControl::Continue: return "continue";
  }
  return "unknown";
}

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
                            expression, pattern, std::nullopt,
                            std::move(message)});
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
            [&](const HirReturnExpression &value)
                -> std::optional<MirBasicBlockId> {
              if (value.value) {
                auto flow = lowerExpression(*value.value, current);
                if (!flow ||
                    !assignExpression(*flow, expression->span, returnLocal_,
                                      *value.value))
                  return std::nullopt;
                terminate(*flow, expression->span, MirReturnTerminator{});
              } else {
                if (!isUnitType(hirFunction_.returnType)) {
                  diagnose(MirCfgDiagnosticCode::InvalidValue,
                           expression->span,
                           "return without a value requires Unit return type",
                           expression->id);
                  return std::nullopt;
                }
                emitUnit(current, expression->span, returnLocal_,
                         hirFunction_.returnType);
                terminate(current, expression->span, MirReturnTerminator{});
              }
              return std::nullopt;
            }},
        expression->payload);
  }

  std::optional<MirBasicBlockId> lowerCall(const HirExpression &expression,
                                           MirBasicBlockId current) {
    const auto next = addBlock(expression.span, false);
    std::optional<MirBasicBlockId> cleanup;
    if (options_.emitCleanupEdges) {
      cleanup = ensureCleanupBlock(expression.span);
      result_.facts.effects.add(Effect::MayPanic);
    }
    const auto destination = temporary(expression);
    auto lowered = takeValueResult(
        lowerMirCallTerminator(
            module_, expression.id,
            MirCallSite{next, cleanup,
                        place(expression.span, destination, AccessMode::Write)},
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
  const auto control = transfer == MirLoopTransferKind::Break
                           ? MirUnsupportedHirControl::Break
                           : MirUnsupportedHirControl::Continue;
  MirCfgDiagnostic diagnostic = makeUnsupportedHirControlDiagnostic(control, span);
  diagnostic.code = MirCfgDiagnosticCode::OutsideLoop;
  diagnostic.message = transfer == MirLoopTransferKind::Break
                           ? "break requested outside a loop context"
                           : "continue requested outside a loop context";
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

MirCfgDiagnostic makeUnsupportedHirControlDiagnostic(
    MirUnsupportedHirControl control, const SourceSpan &span,
    std::optional<HirFunctionId> function, std::optional<HirBodyId> body) {
  return {MirCfgDiagnosticCode::UnsupportedSchemaControlFlow,
          span,
          function,
          body,
          std::nullopt,
          std::nullopt,
          control,
          std::string("HIR schema has no ") + unsupportedControlName(control) +
              " control-flow variant"};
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
         std::nullopt, std::nullopt, std::nullopt, std::nullopt,
         "HIR function has no body"});
    return result;
  }
  const auto *body = module.find(*function.body);
  if (body == nullptr) {
    MirCfgLoweringResult result;
    result.diagnostics.push_back(
        {MirCfgDiagnosticCode::MissingBody, function.span, function.id,
         *function.body, std::nullopt, std::nullopt, std::nullopt,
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
         std::nullopt, std::nullopt, std::nullopt, std::nullopt,
         "HIR module does not contain the requested function"});
    return result;
  }
  return lowerMirCfg(module, *node, options);
}

} // namespace zeno::stage0::semantic
