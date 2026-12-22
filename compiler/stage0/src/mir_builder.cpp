#include "mir_builder.h"

#include "hir_semantics.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

struct BuilderValue {
  MirOperand operand;
  HirTypeId type;
  std::optional<MirPlace> place;
  // Zero-field aggregate constructors (such as Option::None) are applied
  // directly to their final destination when possible. Materializing them in a
  // temporary would make the ownership checker treat the temporary local as a
  // view source.
  std::optional<MirRvalue> deferred;
};

class MirBuilder {
public:
  MirBuilder(const HirModule &module, const HirFunction &function,
             const MirBuildContext &context)
      : module_(module), function_(function), context_(context) {}

  MirBuildResult run() {
    MirBuildResult output;
    result_.hirFunction = function_.id;
    result_.span = function_.span.valid() ? function_.span : fallbackSpan();
    result_.name = function_.name;
    result_.isAsync = function_.isAsync;

    if (!function_.body) {
      output.diagnostics.push_back(
          {"E0901", result_.span, "MIR lowering requires a function body"});
      return output;
    }
    const auto *body = module_.find(*function_.body);
    if (body == nullptr) {
      output.diagnostics.push_back(
          {"E0901", result_.span, "function body is dangling"});
      return output;
    }

    // Reserve: 0 = entry, 1 = cleanup entry, 2 = normal exit entry.
    addBlock(result_.span, false);
    addBlock(result_.span, true);
    addBlock(result_.span, false);
    result_.entry = MirBasicBlockId{0};

    // Return local and parameter locals.
    const HirTypeId returnType = validType(function_.returnType, result_.span);
    MirLocal returnLocal;
    returnLocal.id = MirLocalId{0};
    returnLocal.span = result_.span;
    returnLocal.name = "return";
    returnLocal.type = returnType;
    returnLocal.kind = MirLocalKind::Return;
    returnLocal.ownership = OwnershipKind::Copy;
    returnLocal.mutableStorage = true;
    returnLocal.viewKind = viewKindOf(returnType);
    result_.locals.push_back(returnLocal);

    for (std::size_t index = 0; index < function_.parameters.size(); ++index) {
      const auto &parameter = function_.parameters[index];
      HirTypeId type = validType(parameter.type, parameter.span);
      std::string name = "arg" + std::to_string(index);
      if (const auto *pattern = module_.find(parameter.pattern)) {
        if (const auto *binding =
                std::get_if<HirBindingPattern>(&pattern->payload))
          name = binding->name;
      }
      OwnershipKind ownership = ownershipForType(type);
      if (parameter.access == AccessMode::Write)
        ownership = OwnershipKind::MutableBorrow;
      if (context_.destroyFunctions.contains(function_.id.value))
        ownership = OwnershipKind::MutableBorrow;
      bool mutableStorage =
          parameter.access != AccessMode::Read ||
          parameter.access == AccessMode::Move;
      const MirLocalId id = createLocal(
          parameter.span.valid() ? parameter.span : result_.span, name, type,
          MirLocalKind::Parameter, ownership, mutableStorage,
          viewKindOf(type));
      hirLocals_[parameter.local] = id;
    }

    current_ = MirBasicBlockId{0};
    lowerStatements(*body);
    if (current_) {
      if (body->tail) {
        if (auto value = lowerExpr(*body->tail)) {
          assignReturn(*value);
        }
      } else if (returnType == unitType()) {
        assignReturn(unitValue(result_.span));
      } else {
        // Fallthrough for a non-Unit body: assign a placeholder value so the
        // return local is initialized on paths the type checker accepted.
        BuilderValue placeholder;
        placeholder.type = returnType;
        placeholder.operand = MirConstantOperand{
            HirLiteral{result_.span, returnType, HirUnitValue{}}};
        assignReturn(placeholder);
      }
      gotoBlock(result_.span, MirBasicBlockId{2}, MirEdgeKind::Normal);
    }

    prepareSafeOwnedLocals();
    finalizeChains();
    output.function = std::move(result_);
    return output;
  }

private:
  SourceSpan fallbackSpan() const {
    return {"<mir>", {0, 1, 1}, {0, 1, 1}};
  }

  HirTypeId unitType() const {
    for (const auto &type : module_.types) {
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&type.payload);
          primitive != nullptr && primitive->kind == HirPrimitiveKind::Unit)
        return type.id;
    }
    return HirTypeId{};
  }

  HirTypeId boolType() const {
    for (const auto &type : module_.types) {
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&type.payload);
          primitive != nullptr && primitive->kind == HirPrimitiveKind::Bool)
        return type.id;
    }
    return HirTypeId{};
  }

  HirTypeId u32Type() const {
    for (const auto &type : module_.types) {
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&type.payload);
          primitive != nullptr && primitive->kind == HirPrimitiveKind::U32)
        return type.id;
    }
    return HirTypeId{};
  }

  HirTypeId u64Type() const {
    for (const auto &type : module_.types) {
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&type.payload);
          primitive != nullptr && primitive->kind == HirPrimitiveKind::U64)
        return type.id;
    }
    return HirTypeId{};
  }

  HirTypeId validType(HirTypeId type, const SourceSpan &span) const {
    if (module_.find(type) != nullptr)
      return type;
    (void)span;
    return HirTypeId{0};
  }

  HirViewKind viewKindOf(HirTypeId type) const {
    if (module_.find(type) == nullptr)
      return HirViewKind::None;
    return hirViewKind(module_, type);
  }

  bool isCopyType(HirTypeId type) const {
    if (module_.find(type) == nullptr)
      return true;
    return hirIsCopy(module_, type);
  }

  OwnershipKind ownershipForType(HirTypeId type) const {
    const HirViewKind view = viewKindOf(type);
    if (view == HirViewKind::Guard)
      return OwnershipKind::Owned;
    if (view == HirViewKind::Shared)
      return isCopyType(type) ? OwnershipKind::Copy
                              : OwnershipKind::SharedBorrow;
    if (view == HirViewKind::Exclusive)
      return OwnershipKind::MutableBorrow;
    return isCopyType(type) ? OwnershipKind::Copy : OwnershipKind::Owned;
  }

  MirLocalId createLocal(const SourceSpan &span, std::string name,
                         HirTypeId type, MirLocalKind kind,
                         OwnershipKind ownership, bool mutableStorage,
                         HirViewKind viewKind) {
    const MirLocalId id{static_cast<std::uint32_t>(result_.locals.size())};
    MirLocal local;
    local.id = id;
    local.span = span.valid() ? span : result_.span;
    local.name = std::move(name);
    local.type = validType(type, local.span);
    local.kind = kind;
    local.ownership = ownership;
    local.mutableStorage = mutableStorage;
    local.viewKind = viewKind;
    if (ownership == OwnershipKind::Owned &&
        kind != MirLocalKind::Return) {
      const MirDropFlagId flagId{
          static_cast<std::uint32_t>(result_.dropFlags.size())};
      MirDropFlag flag;
      flag.id = flagId;
      flag.span = local.span;
      flag.local = id;
      flag.initiallySet = kind == MirLocalKind::Parameter;
      result_.dropFlags.push_back(flag);
      local.dropFlag = flagId;
    }
    result_.locals.push_back(local);
    return id;
  }

  MirLocalId ensureHirLocal(std::uint32_t hirLocal, HirTypeId type,
                            const SourceSpan &span,
                            bool mutableStorage = false,
                            std::optional<OwnershipKind> ownershipOverride =
                                std::nullopt,
                            std::optional<HirViewKind> viewOverride =
                                std::nullopt) {
    const auto found = hirLocals_.find(hirLocal);
    if (found != hirLocals_.end())
      return found->second;
    const OwnershipKind ownership =
        ownershipOverride.value_or(ownershipForType(type));
    const HirViewKind view = viewOverride.value_or(viewKindOf(type));
    const MirLocalId id = createLocal(
        span, "local" + std::to_string(hirLocal), type, MirLocalKind::User,
        ownership, mutableStorage, view);
    hirLocals_.emplace(hirLocal, id);
    return id;
  }

  MirLocalId getOrCreateTemp(HirTypeId type, const SourceSpan &span,
                             std::optional<OwnershipKind> ownershipOverride =
                                 std::nullopt,
                             std::optional<HirViewKind> viewOverride =
                                 std::nullopt) {
    const OwnershipKind ownership =
        ownershipOverride.value_or(ownershipForType(type));
    const HirViewKind view = viewOverride.value_or(viewKindOf(type));
    return createLocal(span, "tmp", type, MirLocalKind::Temporary, ownership,
                       true, view);
  }

  MirLocal *local(MirLocalId id) {
    return id.valid() && id.value < result_.locals.size()
               ? &result_.locals[id.value]
               : nullptr;
  }

  const MirLocal *local(MirLocalId id) const {
    return id.valid() && id.value < result_.locals.size()
               ? &result_.locals[id.value]
               : nullptr;
  }

  MirLocalId returnLocal() const { return MirLocalId{0}; }

  MirBasicBlockId addBlock(const SourceSpan &span, bool cleanup) {
    const MirBasicBlockId id{
        static_cast<std::uint32_t>(result_.blocks.size())};
    MirBasicBlock block;
    block.id = id;
    block.span = span.valid() ? span : result_.span;
    block.isCleanup = cleanup;
    block.terminator = {block.span, MirUnreachableTerminator{}};
    result_.blocks.push_back(std::move(block));
    return id;
  }

  void emit(const SourceSpan &span, MirStatementPayload payload) {
    if (!current_)
      return;
    result_.blocks[current_->value].statements.push_back(
        {span.valid() ? span : result_.span, std::move(payload)});
  }

  void terminate(const SourceSpan &span, MirTerminatorPayload payload) {
    if (!current_)
      return;
    auto &block = result_.blocks[current_->value];
    block.terminator = {span.valid() ? span : result_.span,
                        std::move(payload)};
    current_.reset();
  }

  void gotoBlock(const SourceSpan &span, MirBasicBlockId target,
                 MirEdgeKind kind = MirEdgeKind::Normal) {
    terminate(span, MirGotoTerminator{MirEdge{target, kind}});
  }

  MirPlace rootPlace(MirLocalId localId, const SourceSpan &span,
                     AccessMode access = AccessMode::Read) const {
    return {span, localId, {}, access};
  }

  MirPlace placeOf(BuilderValue value, AccessMode access,
                   const SourceSpan &span) const {
    MirPlace place = value.place.value_or(rootPlace(MirLocalId{0}, span));
    place.access = access;
    return place;
  }

  MirPlace copyPlace(MirPlace place, AccessMode access) const {
    place.access = access;
    return place;
  }

  AccessMode transferAccess(const BuilderValue &value, HirTypeId type,
                            AccessMode access, const SourceSpan &span) {
    if (access == AccessMode::Read && value.place &&
        value.place->projections.empty() && !isCopyType(type)) {
      const MirLocal *entry = local(value.place->local);
      if (entry != nullptr && entry->kind == MirLocalKind::Temporary &&
          entry->ownership == OwnershipKind::Owned)
        access = AccessMode::Move;
    }
    if (access == AccessMode::Move && value.place)
      recordMovePlace(*value.place, span);
    return access;
  }

  MirOperand operandFor(const BuilderValue &value, AccessMode access) const {
    if (value.place) {
      MirPlace place = *value.place;
      place.access = access;
      if (access == AccessMode::Move)
        return MirMoveOperand{place};
      return MirCopyOperand{place};
    }
    return value.operand;
  }

  BuilderValue constantValue(HirExpressionId id, HirTypeId type,
                             const SourceSpan &span, const HirLiteral &lit) {
    BuilderValue value;
    value.type = type;
    value.operand = MirConstantOperand{lit};
    exprCache_[id.value] = value;
    (void)span;
    return value;
  }

  HirLiteral dummyLiteral(HirTypeId type, const SourceSpan &span) const {
    return HirLiteral{span.valid() ? span : result_.span, type,
                      HirUnitValue{}};
  }

  BuilderValue unitValue(const SourceSpan &span) {
    BuilderValue value;
    const HirTypeId type = validType(unitType(), span);
    value.type = type;
    value.operand = MirConstantOperand{HirLiteral{
        span.valid() ? span : result_.span, type, HirUnitValue{}}};
    return value;
  }

  BuilderValue tempValue(MirLocalId localId, HirTypeId type,
                         const SourceSpan &span) {
    BuilderValue value;
    value.type = type;
    value.place = rootPlace(localId, span, AccessMode::Read);
    value.operand = MirCopyOperand{*value.place};
    return value;
  }

  BuilderValue materializeDeferred(BuilderValue value,
                                   const SourceSpan &span) {
    if (!value.deferred)
      return value;
    const MirLocalId temp = getOrCreateTemp(value.type, span);
    assignPlace(rootPlace(temp, span, AccessMode::Write),
                std::move(*value.deferred), span, true);
    value.place = rootPlace(temp, span, AccessMode::Read);
    value.operand = MirCopyOperand{*value.place};
    value.deferred.reset();
    return value;
  }

  void setDropFlag(MirLocalId localId, bool flagValue,
                   const SourceSpan &span) {
    const MirLocal *entry = local(localId);
    if (entry == nullptr || !entry->dropFlag)
      return;
    emit(span, MirSetDropFlagStatement{*entry->dropFlag, flagValue});
  }

  void emitDropFlagTrue(MirLocalId localId, const SourceSpan &span) {
    setDropFlag(localId, true, span);
  }

  void clearFlagBeforeMove(MirLocalId localId, const SourceSpan &span) {
    const MirLocal *entry = local(localId);
    if (entry == nullptr || !entry->dropFlag)
      return;
    emit(span, MirSetDropFlagStatement{*entry->dropFlag, false});
  }

  void recordMovePlace(const MirPlace &place, const SourceSpan &span) {
    if (place.projections.empty()) {
      clearFlagBeforeMove(place.local, span);
    } else {
      partiallyMovedLocals_.insert(place.local.value);
    }
  }

  void assignPlace(const MirPlace &destination, MirRvalue rvalue,
                   const SourceSpan &span, bool initializeFlag = true) {
    emit(span, MirAssignStatement{destination, std::move(rvalue)});
    if (initializeFlag && destination.projections.empty()) {
      emitDropFlagTrue(destination.local, span);
    }
  }

  void assignOperand(MirLocalId destination, HirTypeId type,
                     const MirOperand &operand, const SourceSpan &span) {
    MirPlace place = rootPlace(destination, span, AccessMode::Write);
    assignPlace(place, MirUseRvalue{operand}, span, true);
    (void)type;
  }

  void assignReturn(BuilderValue value) {
    const SourceSpan span = result_.span;
    if (value.deferred) {
      emit(span, MirAssignStatement{
                    rootPlace(returnLocal(), span, AccessMode::Write),
                    std::move(*value.deferred)});
      return;
    }
    if (value.place) {
      const AccessMode access =
          value.place->access == AccessMode::Move ? AccessMode::Move
                                                  : AccessMode::Read;
      if (access == AccessMode::Move)
        recordMovePlace(*value.place, span);
      emit(span, MirAssignStatement{
                    rootPlace(returnLocal(), span, AccessMode::Write),
                    MirUseRvalue{operandFor(value, access)}});
    } else {
      emit(span, MirAssignStatement{
                    rootPlace(returnLocal(), span, AccessMode::Write),
                    MirUseRvalue{value.operand}});
    }
  }

  std::optional<BuilderValue> lowerExpr(HirExpressionId id) {
    if (!id.valid())
      return std::nullopt;
    const auto cached = exprCache_.find(id.value);
    if (cached != exprCache_.end())
      return cached->second;
    const auto *expression = module_.find(id);
    if (expression == nullptr)
      return std::nullopt;

    return std::visit(
        Overloaded{
            [&](const HirLiteralExpression &value)
                -> std::optional<BuilderValue> {
              return constantValue(id, expression->type, expression->span,
                                   value.literal);
            },
            [&](const HirLocalExpression &value)
                -> std::optional<BuilderValue> {
              const auto found = hirLocals_.find(value.local);
              if (found == hirLocals_.end()) {
                return std::nullopt;
              }
              BuilderValue result;
              result.type = expression->type;
              result.place = rootPlace(found->second, expression->span,
                                       expression->access);
              result.operand = operandFor(result, expression->access);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirDeclarationExpression &value)
                -> std::optional<BuilderValue> {
              const auto *declaration = module_.find(value.declaration);
              BuilderValue result;
              result.type = expression->type;
              if (declaration != nullptr) {
                if (const auto *functionDeclaration =
                        std::get_if<HirFunctionDeclaration>(
                            &declaration->payload)) {
                  result.operand = MirFunctionOperand{
                      functionDeclaration->function, value.arguments};
                  exprCache_[id.value] = result;
                  return result;
                }
                if (const auto *constDeclaration =
                        std::get_if<HirConstDeclaration>(
                            &declaration->payload)) {
                  if (auto lowered = lowerExpr(constDeclaration->initializer)) {
                    exprCache_[id.value] = *lowered;
                    return lowered;
                  }
                }
              }
              result.operand =
                  MirConstantOperand{dummyLiteral(expression->type,
                                                  expression->span)};
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirUnaryExpression &value)
                -> std::optional<BuilderValue> {
              auto operand = lowerExpr(value.operand);
              if (!operand)
                return std::nullopt;
              *operand = materializeDeferred(std::move(*operand),
                                             expression->span);
              if (value.operation == HirUnaryOperator::Dereference) {
                if (!operand->place)
                  return std::nullopt;
                BuilderValue result;
                result.type = expression->type;
                MirPlace place = *operand->place;
                place.projections.push_back(MirDerefProjection{});
                place.access = AccessMode::Read;
                result.place = place;
                result.operand = MirCopyOperand{place};
                exprCache_[id.value] = result;
                return result;
              }
              const MirOperand operandValue =
                  operandFor(*operand, AccessMode::Read);
              const MirLocalId temp = getOrCreateTemp(
                  expression->type, expression->span);
              assignPlace(rootPlace(temp, expression->span,
                                    AccessMode::Write),
                          MirUnaryRvalue{value.operation, operandValue},
                          expression->span);
              BuilderValue result =
                  tempValue(temp, expression->type, expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirBinaryExpression &value)
                -> std::optional<BuilderValue> {
              auto left = lowerExpr(value.left);
              auto right = lowerExpr(value.right);
              if (!left || !right)
                return std::nullopt;
              *left = materializeDeferred(std::move(*left), expression->span);
              *right = materializeDeferred(std::move(*right), expression->span);
              const MirOperand leftOperand =
                  operandFor(*left, AccessMode::Read);
              const MirOperand rightOperand =
                  operandFor(*right, AccessMode::Read);
              const MirLocalId temp =
                  getOrCreateTemp(expression->type, expression->span);
              assignPlace(rootPlace(temp, expression->span,
                                    AccessMode::Write),
                          MirBinaryRvalue{value.operation, leftOperand,
                                          rightOperand},
                          expression->span);
              BuilderValue result =
                  tempValue(temp, expression->type, expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirAssignmentExpression &value)
                -> std::optional<BuilderValue> {
              auto destinationOpt = lowerPlace(value.target);
              if (!destinationOpt)
                return std::nullopt;
              MirPlace destination = *destinationOpt;
              destination.access = value.operation ==
                                           HirAssignmentOperator::Assign
                                       ? AccessMode::Write
                                       : AccessMode::ReadWrite;
              auto assigned = lowerExpr(value.value);
              if (!assigned)
                return std::nullopt;
              if (assigned->deferred &&
                  value.operation == HirAssignmentOperator::Assign) {
                assignPlace(destination, std::move(*assigned->deferred),
                            expression->span, true);
                BuilderValue result = unitValue(expression->span);
                exprCache_[id.value] = result;
                return result;
              }
              if (assigned->deferred)
                *assigned = materializeDeferred(std::move(*assigned),
                                                expression->span);
              if (value.operation == HirAssignmentOperator::Assign) {
                MirOperand operand =
                    operandFor(*assigned, assigned->place &&
                                               assigned->place->access ==
                                                   AccessMode::Move
                                               ? AccessMode::Move
                                               : AccessMode::Read);
                if (const auto *move =
                        std::get_if<MirMoveOperand>(&operand)) {
                  recordMovePlace(move->place, expression->span);
                }
                assignPlace(destination, MirUseRvalue{operand},
                            expression->span, true);
              } else {
                HirBinaryOperator op = HirBinaryOperator::Add;
                switch (value.operation) {
                case HirAssignmentOperator::Add: op = HirBinaryOperator::Add; break;
                case HirAssignmentOperator::Subtract:
                  op = HirBinaryOperator::Subtract; break;
                case HirAssignmentOperator::Multiply:
                  op = HirBinaryOperator::Multiply; break;
                case HirAssignmentOperator::Divide:
                  op = HirBinaryOperator::Divide; break;
                case HirAssignmentOperator::Remainder:
                  op = HirBinaryOperator::Remainder; break;
                case HirAssignmentOperator::BitAnd:
                  op = HirBinaryOperator::BitAnd; break;
                case HirAssignmentOperator::BitOr:
                  op = HirBinaryOperator::BitOr; break;
                case HirAssignmentOperator::BitXor:
                  op = HirBinaryOperator::BitXor; break;
                case HirAssignmentOperator::ShiftLeft:
                  op = HirBinaryOperator::ShiftLeft; break;
                case HirAssignmentOperator::ShiftRight:
                  op = HirBinaryOperator::ShiftRight; break;
                case HirAssignmentOperator::AddWrapping:
                  op = HirBinaryOperator::AddWrapping; break;
                case HirAssignmentOperator::SubtractWrapping:
                  op = HirBinaryOperator::SubtractWrapping; break;
                case HirAssignmentOperator::MultiplyWrapping:
                  op = HirBinaryOperator::MultiplyWrapping; break;
                case HirAssignmentOperator::Assign: break;
                }
                MirPlace readPlace = destination;
                readPlace.access = AccessMode::Read;
                assignPlace(destination,
                            MirBinaryRvalue{
                                op, MirCopyOperand{readPlace},
                                operandFor(*assigned, AccessMode::Read)},
                            expression->span, false);
              }
              BuilderValue result = unitValue(expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirCallExpression &value)
                -> std::optional<BuilderValue> {
              return lowerCall(*expression, value);
            },
            [&](const HirFieldExpression &value)
                -> std::optional<BuilderValue> {
              auto base = lowerExpr(value.base);
              if (!base)
                return std::nullopt;
              *base = materializeDeferred(std::move(*base), expression->span);
              if (!base->place) {
                const MirLocalId temp = getOrCreateTemp(
                    base->type, expression->span);
                assignOperand(temp, base->type,
                              operandFor(*base, AccessMode::Read),
                              expression->span);
                base = tempValue(temp, base->type, expression->span);
              }
              BuilderValue result;
              result.type = expression->type;
              MirPlace place = *base->place;
              place.span = expression->span;
              place.projections.push_back(MirFieldProjection{
                  value.declarationIndex, expression->type});
              place.access = expression->access;
              result.place = place;
              result.operand = operandFor(result, expression->access);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirIndexExpression &value)
                -> std::optional<BuilderValue> {
              auto base = lowerExpr(value.base);
              if (!base)
                return std::nullopt;
              *base = materializeDeferred(std::move(*base), expression->span);
              if (!base->place) {
                const MirLocalId temp =
                    getOrCreateTemp(base->type, expression->span);
                assignOperand(temp, base->type,
                              operandFor(*base, AccessMode::Read),
                              expression->span);
                base = tempValue(temp, base->type, expression->span);
              }
              BuilderValue result;
              result.type = expression->type;
              MirPlace place = *base->place;
              place.span = expression->span;
              const auto *indexExpr = module_.find(value.index);
              if (indexExpr != nullptr &&
                  std::holds_alternative<HirLiteralExpression>(
                      indexExpr->payload)) {
                const auto &literal =
                    std::get<HirLiteralExpression>(indexExpr->payload).literal;
                std::uint64_t offset = 0;
                if (const auto *u =
                        std::get_if<std::uint64_t>(&literal.value))
                  offset = *u;
                else if (const auto *i =
                             std::get_if<std::int64_t>(&literal.value))
                  offset = static_cast<std::uint64_t>(*i);
                place.projections.push_back(MirConstantIndexProjection{
                    offset, 0, false});
              } else if (auto index = lowerExpr(value.index)) {
                if (index->place &&
                    index->place->projections.empty()) {
                  place.projections.push_back(
                      MirIndexProjection{index->place->local});
                } else {
                  const MirLocalId temp =
                      getOrCreateTemp(index->type, expression->span);
                  assignOperand(temp, index->type,
                                operandFor(*index, AccessMode::Read),
                                expression->span);
                  place.projections.push_back(MirIndexProjection{temp});
                }
              }
              place.access = expression->access;
              result.place = place;
              result.operand = operandFor(result, expression->access);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirTupleExpression &value)
                -> std::optional<BuilderValue> {
              std::vector<MirOperand> fields;
              for (const auto element : value.elements) {
                auto lowered = lowerExpr(element);
                if (!lowered)
                  return std::nullopt;
                *lowered =
                    materializeDeferred(std::move(*lowered), expression->span);
                fields.push_back(operandFor(*lowered, AccessMode::Read));
              }
              const MirLocalId temp =
                  getOrCreateTemp(expression->type, expression->span);
              MirAggregateRvalue aggregate;
              aggregate.kind = MirAggregateKind::Tuple;
              aggregate.fields = std::move(fields);
              assignPlace(rootPlace(temp, expression->span, AccessMode::Write),
                          std::move(aggregate), expression->span, true);
              BuilderValue result =
                  tempValue(temp, expression->type, expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirBorrowExpression &value)
                -> std::optional<BuilderValue> {
              auto borrowed = lowerExpr(value.value);
              if (!borrowed)
                return std::nullopt;
              *borrowed =
                  materializeDeferred(std::move(*borrowed), expression->span);
              if (!borrowed->place)
                return std::nullopt;
              const MirLocalId temp =
                  getOrCreateTemp(expression->type, expression->span);
              assignPlace(rootPlace(temp, expression->span,
                                    AccessMode::Write),
                          MirBorrowRvalue{value.access, *borrowed->place},
                          expression->span, true);
              BuilderValue result =
                  tempValue(temp, expression->type, expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirCastExpression &value)
                -> std::optional<BuilderValue> {
              auto operand = lowerExpr(value.value);
              if (!operand)
                return std::nullopt;
              *operand = materializeDeferred(std::move(*operand),
                                             expression->span);
              const MirLocalId temp =
                  getOrCreateTemp(expression->type, expression->span);
              assignPlace(rootPlace(temp, expression->span,
                                    AccessMode::Write),
                          MirCastRvalue{operandFor(*operand, AccessMode::Read),
                                        value.target},
                          expression->span, true);
              BuilderValue result =
                  tempValue(temp, expression->type, expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirBlockExpression &value)
                -> std::optional<BuilderValue> {
              const auto *body = module_.find(value.body);
              if (body == nullptr)
                return std::nullopt;
              const bool needsValue = expression->type != unitType();
              MirLocalId destination{};
              if (needsValue)
                destination =
                    getOrCreateTemp(expression->type, expression->span);
              if (!lowerBodyTo(*body,
                               needsValue
                                   ? std::optional<MirLocalId>(destination)
                                   : std::nullopt,
                               expression->type)) {
                // Body may terminate all paths (e.g. return).
                if (!current_)
                  return std::nullopt;
              }
              if (needsValue) {
                BuilderValue result =
                    tempValue(destination, expression->type,
                              expression->span);
                exprCache_[id.value] = result;
                return result;
              }
              BuilderValue result = unitValue(expression->span);
              exprCache_[id.value] = result;
              return result;
            },
            [&](const HirIfExpression &value)
                -> std::optional<BuilderValue> { return lowerIf(*expression, value); },
            [&](const HirMatchExpression &value)
                -> std::optional<BuilderValue> {
              return lowerMatch(*expression, value);
            },
            [&](const HirControlExpression &value)
                -> std::optional<BuilderValue> {
              return lowerControl(*expression, value);
            },
            [&](const HirAwaitExpression &value)
                -> std::optional<BuilderValue> {
              auto operand = lowerExpr(value.value);
              if (!operand)
                return std::nullopt;
              *operand = materializeDeferred(std::move(*operand),
                                             expression->span);
              emit(expression->span,
                   MirSuspendStatement{MirSuspendKind::Await});
              const MirLocalId temp =
                  getOrCreateTemp(expression->type, expression->span);
              assignOperand(temp, expression->type,
                            operandFor(*operand, AccessMode::Read),
                            expression->span);
              BuilderValue result =
                  tempValue(temp, expression->type, expression->span);
              exprCache_[id.value] = result;
              return result;
            }},
        expression->payload);
  }

  std::optional<MirPlace> lowerPlace(HirExpressionId id) {
    const auto *expression = module_.find(id);
    if (expression == nullptr)
      return std::nullopt;
    switch (expression->payload.index()) {
    case 1: { // HirLocalExpression
      const auto &value = std::get<HirLocalExpression>(expression->payload);
      const auto found = hirLocals_.find(value.local);
      if (found == hirLocals_.end())
        return std::nullopt;
      MirPlace place = rootPlace(found->second, expression->span,
                                 expression->access);
      return place;
    }
    case 2: { // HirDeclarationExpression
      return std::nullopt;
    }
    default: break;
    }
    if (const auto *field =
            std::get_if<HirFieldExpression>(&expression->payload)) {
      auto base = lowerExpr(field->base);
      if (!base || !base->place)
        return std::nullopt;
      MirPlace place = *base->place;
      place.span = expression->span;
      place.projections.push_back(
          MirFieldProjection{field->declarationIndex, expression->type});
      place.access = expression->access;
      return place;
    }
    if (const auto *index =
            std::get_if<HirIndexExpression>(&expression->payload)) {
      auto lowered = lowerExpr(id);
      if (!lowered || !lowered->place)
        return std::nullopt;
      MirPlace place = *lowered->place;
      place.access = expression->access;
      return place;
    }
    auto cached = lowerExpr(id);
    if (cached && cached->place)
      return cached->place;
    return std::nullopt;
  }

  std::optional<BuilderValue> lowerCall(const HirExpression &expression,
                                        const HirCallExpression &call) {
    const SourceSpan span = expression.span;

    if (const auto *constructor =
            std::get_if<HirConstructorCallTarget>(&call.target)) {
      std::vector<MirOperand> fields;
      for (const auto argument : call.arguments) {
        auto lowered = lowerExpr(argument);
        if (!lowered)
          return std::nullopt;
        *lowered = materializeDeferred(std::move(*lowered), span);
        AccessMode access =
            lowered->place && lowered->place->access == AccessMode::Move
                ? AccessMode::Move
                : AccessMode::Read;
        access = transferAccess(*lowered, lowered->type, access, span);
        fields.push_back(operandFor(*lowered, access));
      }
      const MirLocalId temp =
          getOrCreateTemp(expression.type, span);
      const auto *declaration = module_.find(constructor->declaration);
      MirAggregateRvalue aggregate;
      aggregate.declaration = constructor->declaration;
      aggregate.fields = std::move(fields);
      if (declaration != nullptr) {
        if (std::holds_alternative<HirStructDeclaration>(
                declaration->payload)) {
          aggregate.kind = MirAggregateKind::Struct;
        } else if (const auto *enumeration =
                       std::get_if<HirEnumDeclaration>(
                           &declaration->payload)) {
          aggregate.kind = MirAggregateKind::EnumVariant;
          const std::uint32_t variantIndex =
              constructor->enumVariantIndex.value_or(0);
          std::uint32_t discriminant = variantIndex;
          if (variantIndex < enumeration->variants.size())
            discriminant = enumeration->variants[variantIndex].discriminant;
          aggregate.enumVariant =
              MirEnumVariantIdentity{variantIndex, discriminant};
        }
      }
      assignPlace(rootPlace(temp, span, AccessMode::Write),
                  std::move(aggregate), span, true);
      BuilderValue result = tempValue(temp, expression.type, span);
      exprCache_[expression.id.value] = result;
      return result;
    }

    if (const auto *builtin =
            std::get_if<HirBuiltinCallTarget>(&call.target)) {
      if (builtin->builtin == HirBuiltinFunction::Assert) {
        MirOperand condition = MirConstantOperand{
            HirLiteral{span, boolType(), false}};
        if (!call.arguments.empty()) {
          auto lowered = lowerExpr(call.arguments.front());
          if (!lowered)
            return std::nullopt;
          *lowered = materializeDeferred(std::move(*lowered), span);
          condition = operandFor(*lowered, AccessMode::Read);
          if (std::holds_alternative<MirCopyOperand>(condition) &&
              lowered->place &&
              lowered->place->projections.empty() &&
              lowered->place->local.valid()) {
            // Fine as a plain read.
          }
        }
        const MirBasicBlockId trueBlock = addBlock(span, false);
        const MirBasicBlockId panicBlock = addBlock(span, false);
        terminate(span,
                  MirSwitchIntTerminator{
                      condition,
                      {{HirConstValue{true},
                        MirEdge{trueBlock, MirEdgeKind::Normal}}},
                      MirEdge{panicBlock, MirEdgeKind::Normal}});
        result_.facts.effects.add(Effect::MayPanic);
        current_ = panicBlock;
        terminate(span, MirPanicTerminator{"expect failed",
                                           MirEdge{MirBasicBlockId{1},
                                                   MirEdgeKind::Cleanup}});
        current_ = trueBlock;
        BuilderValue result = unitValue(span);
        exprCache_[expression.id.value] = result;
        return result;
      }
      if (builtin->builtin == HirBuiltinFunction::Panic) {
        for (const auto argument : call.arguments)
          (void)lowerExpr(argument);
        result_.facts.effects.add(Effect::MayPanic);
        terminate(span, MirPanicTerminator{
                            "panic", MirEdge{MirBasicBlockId{1},
                                             MirEdgeKind::Cleanup}});
        return std::nullopt;
      }
      const MirLocalId temp = getOrCreateTemp(expression.type, span);
      assignPlace(rootPlace(temp, span, AccessMode::Write),
                  MirUseRvalue{MirConstantOperand{
                      dummyLiteral(expression.type, span)}},
                  span, true);
      BuilderValue result = tempValue(temp, expression.type, span);
      exprCache_[expression.id.value] = result;
      return result;
    }

    std::optional<MirOperand> calleeOperand;
    HirTypeId resultType = expression.type;
    const HirFunction *calleeFunction = nullptr;
    const HirFunctionType *calleeFunctionType = nullptr;
    std::vector<HirTypeId> parameterTypes;
    std::vector<AccessMode> parameterAccesses;
    std::vector<bool> parameterIsSelf;
    std::optional<std::uint32_t> calleeFunctionId;
    std::string calleeName;

    if (const auto *direct = std::get_if<HirDirectCallTarget>(&call.target)) {
      calleeFunction = module_.find(direct->function);
      calleeFunctionId = direct->function.value;
      if (calleeFunction != nullptr) {
        calleeName = calleeFunction->name;
        for (const auto &parameter : calleeFunction->parameters) {
          parameterTypes.push_back(parameter.type);
          parameterAccesses.push_back(parameter.access);
          parameterIsSelf.push_back(parameter.isSelf);
        }
        // Synthetic resolution helpers produce values without a real call.
        if (calleeName.rfind("__zeno_try_", 0) == 0 &&
            !call.arguments.empty()) {
          auto source = lowerExpr(call.arguments.front());
          if (!source || !source->place)
            return std::nullopt;
          const auto *sourceExpr = module_.find(call.arguments.front());
          if (sourceExpr == nullptr)
            return std::nullopt;
          HirDeclarationId enumDecl{};
          const auto *sourceNode = module_.find(sourceExpr->type);
          if (sourceNode != nullptr) {
            if (const auto *named =
                    std::get_if<HirNamedType>(&sourceNode->payload))
              enumDecl = named->declaration;
          }
          const std::uint32_t variantIndex =
              calleeName.find("error") != std::string::npos ? 1U : 0U;
          MirPlace projected = *source->place;
          projected.span = span;
          projected.projections.push_back(
              MirDowncastProjection{enumDecl, variantIndex});
          projected.projections.push_back(
              MirFieldProjection{0, expression.type});
          projected.access = AccessMode::Read;
          BuilderValue result;
          result.type = expression.type;
          result.place = projected;
          result.operand = MirCopyOperand{projected};
          exprCache_[expression.id.value] = result;
          return result;
        }
        if ((calleeName.rfind("__zeno_ctor_Option_", 0) == 0 ||
             calleeName.rfind("__zeno_ctor_Result_", 0) == 0)) {
          const std::string prefix = calleeName.rfind("__zeno_ctor_Option_", 0) == 0
                                         ? "__zeno_ctor_Option_"
                                         : "__zeno_ctor_Result_";
          std::uint32_t variantIndex = 0;
          const std::size_t start = prefix.size();
          std::size_t end = start;
          while (end < calleeName.size() && calleeName[end] >= '0' &&
                 calleeName[end] <= '9')
            ++end;
          if (end > start)
            variantIndex = static_cast<std::uint32_t>(
                std::stoul(calleeName.substr(start, end - start)));
          std::vector<MirOperand> fields;
          for (const auto argument : call.arguments) {
            auto lowered = lowerExpr(argument);
            if (!lowered)
              return std::nullopt;
            *lowered = materializeDeferred(std::move(*lowered), span);
            AccessMode access =
                lowered->place && lowered->place->access == AccessMode::Move
                    ? AccessMode::Move
                    : AccessMode::Read;
            access = transferAccess(*lowered, lowered->type, access, span);
            fields.push_back(operandFor(*lowered, access));
          }
          MirAggregateRvalue aggregate;
          aggregate.kind = MirAggregateKind::EnumVariant;
          if (const auto *typeNode = module_.find(expression.type)) {
            if (const auto *named =
                    std::get_if<HirNamedType>(&typeNode->payload)) {
              aggregate.declaration = named->declaration;
              aggregate.genericArguments = call.genericArguments;
            }
          }
          aggregate.fields = std::move(fields);
          aggregate.enumVariant =
              MirEnumVariantIdentity{variantIndex, variantIndex};
          if (aggregate.fields.empty()) {
            BuilderValue result;
            result.type = expression.type;
            result.deferred = MirRvalue{std::move(aggregate)};
            exprCache_[expression.id.value] = result;
            return result;
          }
          const MirLocalId temp = getOrCreateTemp(expression.type, span);
          assignPlace(rootPlace(temp, span, AccessMode::Write),
                      std::move(aggregate), span, true);
          BuilderValue result = tempValue(temp, expression.type, span);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_string_truncate_", 0) == 0 &&
            call.arguments.size() == 2) {
          auto receiver = lowerExpr(call.arguments[0]);
          auto newLen = lowerExpr(call.arguments[1]);
          if (!receiver || !newLen)
            return std::nullopt;
          *receiver = materializeDeferred(std::move(*receiver), span);
          *newLen = materializeDeferred(std::move(*newLen), span);
          if (!receiver->place)
            return std::nullopt;
          MirPlace lengthPlace = *receiver->place;
          lengthPlace.span = span;
          const auto *lenExpr = module_.find(call.arguments[1]);
          lengthPlace.projections.push_back(MirFieldProjection{
              1, lenExpr != nullptr ? lenExpr->type : newLen->type});
          lengthPlace.access = AccessMode::Write;
          assignPlace(lengthPlace, MirUseRvalue{operandFor(*newLen,
                                                            AccessMode::Read)},
                      span, true);
          BuilderValue result = unitValue(span);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_dyn_wrap_", 0) == 0 &&
            call.arguments.size() == 1) {
          auto lowered = lowerExpr(call.arguments.front());
          if (!lowered)
            return std::nullopt;
          BuilderValue result = *lowered;
          result.type = expression.type;
          if (result.place) {
            MirPlace place = *result.place;
            place.access = AccessMode::Read;
            result.place = place;
            result.operand = MirCopyOperand{place};
          }
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_enum_to_u64_", 0) == 0 &&
            call.arguments.size() == 1) {
          auto base = lowerExpr(call.arguments.front());
          if (!base)
            return std::nullopt;
          *base = materializeDeferred(std::move(*base), span);
          if (!base->place)
            return std::nullopt;
          const HirTypeId discType = u32Type();
          const HirTypeId wideType = u64Type();
          const MirLocalId discTemp = getOrCreateTemp(discType, span);
          assignPlace(rootPlace(discTemp, span, AccessMode::Write),
                      MirDiscriminantRvalue{*base->place}, span, true);
          const MirLocalId wideTemp = getOrCreateTemp(wideType, span);
          assignPlace(rootPlace(wideTemp, span, AccessMode::Write),
                      MirCastRvalue{
                          MirCopyOperand{rootPlace(discTemp, span,
                                                   AccessMode::Read)},
                          wideType},
                      span, true);
          BuilderValue result = tempValue(wideTemp, wideType, span);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_prim_cast_", 0) == 0 &&
            call.arguments.size() == 1) {
          auto operand = lowerExpr(call.arguments.front());
          if (!operand)
            return std::nullopt;
          *operand = materializeDeferred(std::move(*operand), span);
          const MirLocalId temp = getOrCreateTemp(expression.type, span);
          assignPlace(rootPlace(temp, span, AccessMode::Write),
                      MirCastRvalue{operandFor(*operand, AccessMode::Read),
                                    expression.type},
                      span, true);
          BuilderValue result = tempValue(temp, expression.type, span);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_text_byte_at_", 0) == 0 &&
            call.arguments.size() == 2) {
          auto base = lowerExpr(call.arguments[0]);
          auto index = lowerExpr(call.arguments[1]);
          if (!base || !index)
            return std::nullopt;
          *base = materializeDeferred(std::move(*base), span);
          *index = materializeDeferred(std::move(*index), span);
          if (!base->place)
            return std::nullopt;
          MirLocalId indexLocal{};
          if (index->place && index->place->projections.empty()) {
            indexLocal = index->place->local;
          } else {
            indexLocal = getOrCreateTemp(index->type, span);
            assignOperand(indexLocal, index->type,
                          operandFor(*index, AccessMode::Read), span);
          }
          MirPlace place = *base->place;
          place.span = span;
          place.projections.push_back(MirIndexProjection{indexLocal});
          place.access = AccessMode::Read;
          BuilderValue result;
          result.type = expression.type;
          result.place = place;
          result.operand = MirCopyOperand{place};
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_is_variant_", 0) == 0 &&
            !call.arguments.empty()) {
          const std::string prefix = "__zeno_is_variant_";
          std::size_t cursor = prefix.size();
          const std::size_t start = cursor;
          while (cursor < calleeName.size() && calleeName[cursor] >= '0' &&
                 calleeName[cursor] <= '9')
            ++cursor;
          std::uint32_t variantIndex = 0;
          if (cursor > start)
            variantIndex = static_cast<std::uint32_t>(
                std::stoul(calleeName.substr(start, cursor - start)));
          auto base = lowerExpr(call.arguments.front());
          if (!base)
            return std::nullopt;
          *base = materializeDeferred(std::move(*base), span);
          if (!base->place)
            return std::nullopt;
          HirDeclarationId declaration{};
          if (const auto *node = module_.find(base->type)) {
            if (const auto *named =
                    std::get_if<HirNamedType>(&node->payload))
              declaration = named->declaration;
          }
          const bool tagged =
              declaration.valid() &&
              context_.enumKinds.contains(declaration.value) &&
              context_.enumKinds.at(declaration.value) !=
                  MirEnumTemplateKind::Other;
          if (tagged) {
            const MirLocalId tagTemp = getOrCreateTemp(boolType(), span);
            assignPlace(rootPlace(tagTemp, span, AccessMode::Write),
                        MirDiscriminantRvalue{*base->place}, span, true);
            if (variantIndex == 0) {
              BuilderValue result =
                  tempValue(tagTemp, boolType(), span);
              exprCache_[expression.id.value] = result;
              return result;
            }
            const MirLocalId inverted = getOrCreateTemp(boolType(), span);
            assignPlace(
                rootPlace(inverted, span, AccessMode::Write),
                MirUnaryRvalue{
                    HirUnaryOperator::LogicalNot,
                    MirCopyOperand{
                        rootPlace(tagTemp, span, AccessMode::Read)}},
                span, true);
            BuilderValue result =
                tempValue(inverted, boolType(), span);
            exprCache_[expression.id.value] = result;
            return result;
          }
          const HirTypeId discType = u32Type();
          const MirLocalId discTemp = getOrCreateTemp(discType, span);
          assignPlace(rootPlace(discTemp, span, AccessMode::Write),
                      MirDiscriminantRvalue{*base->place}, span, true);
          const MirLocalId boolTemp = getOrCreateTemp(boolType(), span);
          HirLiteral variantLiteral{span, discType,
                                    std::uint64_t{variantIndex}};
          assignPlace(
              rootPlace(boolTemp, span, AccessMode::Write),
              MirBinaryRvalue{
                  HirBinaryOperator::Equal,
                  MirCopyOperand{
                      rootPlace(discTemp, span, AccessMode::Read)},
                  MirConstantOperand{std::move(variantLiteral)}},
              span, true);
          BuilderValue result = tempValue(boolTemp, boolType(), span);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_payload_", 0) == 0 &&
            !call.arguments.empty()) {
          const std::string prefix = "__zeno_payload_";
          std::size_t cursor = prefix.size();
          auto readNumber = [&]() -> std::uint32_t {
            const std::size_t start = cursor;
            while (cursor < calleeName.size() && calleeName[cursor] >= '0' &&
                   calleeName[cursor] <= '9')
              ++cursor;
            if (cursor == start)
              return 0;
            return static_cast<std::uint32_t>(std::stoul(
                calleeName.substr(start, cursor - start)));
          };
          const std::uint32_t variantIndex = readNumber();
          if (cursor < calleeName.size() && calleeName[cursor] == '_')
            ++cursor;
          const std::uint32_t fieldIndex = readNumber();
          auto base = lowerExpr(call.arguments.front());
          if (!base)
            return std::nullopt;
          *base = materializeDeferred(std::move(*base), span);
          if (!base->place)
            return std::nullopt;
          HirDeclarationId enumDecl{};
          if (const auto *node = module_.find(base->type)) {
            if (const auto *named =
                    std::get_if<HirNamedType>(&node->payload))
              enumDecl = named->declaration;
          }
          MirPlace place = *base->place;
          place.span = span;
          place.projections.push_back(
              MirDowncastProjection{enumDecl, variantIndex});
          place.projections.push_back(
              MirFieldProjection{fieldIndex, expression.type});
          place.access = AccessMode::Read;
          BuilderValue result;
          result.type = expression.type;
          result.place = place;
          result.operand = MirCopyOperand{place};
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_tuple_extract_", 0) == 0 &&
            !call.arguments.empty()) {
          const std::string prefix = "__zeno_tuple_extract_";
          std::size_t cursor = prefix.size();
          const std::size_t start = cursor;
          while (cursor < calleeName.size() && calleeName[cursor] >= '0' &&
                 calleeName[cursor] <= '9')
            ++cursor;
          std::uint32_t index = 0;
          if (cursor > start)
            index = static_cast<std::uint32_t>(
                std::stoul(calleeName.substr(start, cursor - start)));
          auto base = lowerExpr(call.arguments.front());
          if (!base)
            return std::nullopt;
          *base = materializeDeferred(std::move(*base), span);
          if (!base->place)
            return std::nullopt;
          MirPlace place = *base->place;
          place.span = span;
          place.projections.push_back(
              MirFieldProjection{index, expression.type});
          place.access = AccessMode::Read;
          BuilderValue result;
          result.type = expression.type;
          result.place = place;
          result.operand = MirCopyOperand{place};
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_len_", 0) == 0 &&
            !call.arguments.empty()) {
          auto container = lowerExpr(call.arguments.front());
          if (!container)
            return std::nullopt;
          *container = materializeDeferred(std::move(*container), span);
          if (!container->place)
            return std::nullopt;
          const MirLocalId temp = getOrCreateTemp(expression.type, span);
          assignPlace(rootPlace(temp, span, AccessMode::Write),
                      MirLenRvalue{*container->place}, span, true);
          BuilderValue result = tempValue(temp, expression.type, span);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_tuple_get_", 0) == 0 &&
            !call.arguments.empty()) {
          const std::string prefix = "__zeno_tuple_get_";
          std::size_t cursor = prefix.size();
          bool owned = false;
          if (cursor < calleeName.size() &&
              (calleeName[cursor] == 'o' || calleeName[cursor] == 'b')) {
            owned = calleeName[cursor] == 'o';
            ++cursor;
          }
          std::size_t indexStart = cursor;
          while (cursor < calleeName.size() &&
                 calleeName[cursor] >= '0' && calleeName[cursor] <= '9')
            ++cursor;
          std::uint32_t index = 0;
          if (cursor > indexStart)
            index = static_cast<std::uint32_t>(
                std::stoul(calleeName.substr(indexStart, cursor - indexStart)));
          auto base = lowerExpr(call.arguments.front());
          if (!base)
            return std::nullopt;
          *base = materializeDeferred(std::move(*base), span);
          if (!base->place) {
            const MirLocalId temp =
                getOrCreateTemp(base->type, span);
            assignOperand(temp, base->type,
                          operandFor(*base, AccessMode::Read), span);
            base = tempValue(temp, base->type, span);
          }
          MirPlace place = *base->place;
          place.span = span;
          place.projections.push_back(
              MirFieldProjection{index, expression.type});
          const bool moved = owned && !isCopyType(expression.type);
          place.access = moved ? AccessMode::Move : AccessMode::Read;
          BuilderValue result;
          result.type = expression.type;
          result.place = place;
          result.operand = operandFor(result, place.access);
          exprCache_[expression.id.value] = result;
          return result;
        }
        if (calleeName.rfind("__zeno_array_lit_", 0) == 0) {
          std::vector<MirOperand> fields;
          for (const auto argument : call.arguments) {
            auto lowered = lowerExpr(argument);
            if (!lowered)
              return std::nullopt;
            AccessMode access =
                lowered->place && lowered->place->access == AccessMode::Move
                    ? AccessMode::Move
                    : AccessMode::Read;
            access = transferAccess(*lowered, lowered->type, access, span);
            fields.push_back(operandFor(*lowered, access));
          }
          const MirLocalId temp =
              getOrCreateTemp(expression.type, span);
          MirAggregateRvalue aggregate;
          aggregate.kind = MirAggregateKind::Array;
          aggregate.fields = std::move(fields);
          assignPlace(rootPlace(temp, span, AccessMode::Write),
                      std::move(aggregate), span, true);
          BuilderValue result = tempValue(temp, expression.type, span);
          exprCache_[expression.id.value] = result;
          return result;
        }
      }
      calleeOperand = MirFunctionOperand{direct->function,
                                         call.genericArguments};
    } else if (const auto *indirect =
                   std::get_if<HirIndirectCallTarget>(&call.target)) {
      auto calleeValue = lowerExpr(indirect->callee);
      if (!calleeValue)
        return std::nullopt;
      *calleeValue = materializeDeferred(std::move(*calleeValue), span);
      calleeOperand = operandFor(*calleeValue, AccessMode::Read);
      if (const auto *calleeExpr = module_.find(indirect->callee)) {
        if (const auto *node = module_.find(calleeExpr->type)) {
          if (const auto *fnType =
                  std::get_if<HirFunctionType>(&node->payload)) {
            calleeFunctionType = fnType;
            for (const auto parameter : fnType->parameters) {
              parameterTypes.push_back(parameter);
              parameterAccesses.push_back(AccessMode::Read);
              parameterIsSelf.push_back(false);
            }
          }
        }
      }
    }
    if (!calleeOperand)
      return std::nullopt;

    // Lower arguments according to the callee's parameter access.
    std::vector<MirOperand> arguments;
    arguments.reserve(call.arguments.size());
    for (std::size_t i = 0; i < call.arguments.size(); ++i) {
      auto lowered = lowerExpr(call.arguments[i]);
      if (!lowered)
        return std::nullopt;
      *lowered = materializeDeferred(std::move(*lowered), span);
      AccessMode access = AccessMode::Read;
      if (i < parameterAccesses.size()) {
        access = parameterAccesses[i];
        if (access == AccessMode::Read &&
            lowered->place &&
            lowered->place->access == AccessMode::Move)
          access = AccessMode::Move;
      } else if (lowered->place) {
        access = lowered->place->access;
      }
      if (access == AccessMode::Read) {
        const HirTypeId transferType =
            i < parameterTypes.size() ? parameterTypes[i] : lowered->type;
        access = transferAccess(*lowered, transferType, access, span);
      }
      if (access == AccessMode::Move &&
          (viewKindOf(lowered->type) != HirViewKind::None ||
           isCopyType(lowered->type))) {
        access = AccessMode::Read;
      }
      if (access == AccessMode::Move && lowered->place) {
        recordMovePlace(*lowered->place, span);
      }
      arguments.push_back(operandFor(*lowered, access));
    }

    const MirBasicBlockId nextBlock = addBlock(span, false);
    if (resultType == unitType()) {
      terminate(span,
                MirCallTerminator{
                    *calleeOperand, std::move(arguments), std::nullopt,
                    MirEdge{nextBlock, MirEdgeKind::Normal},
                    MirEdge{MirBasicBlockId{1}, MirEdgeKind::Cleanup}});
      current_ = nextBlock;
      BuilderValue result = unitValue(span);
      exprCache_[expression.id.value] = result;
      return result;
    }

    // Determine result borrow/view behavior from the HIR callee summary.
    HirViewKind resultView = viewKindOf(resultType);
    bool borrowedResult = false;
    HirReturnMode returnMode = HirReturnMode::Owned;
    if (calleeFunction != nullptr) {
      returnMode = calleeFunction->returnMode;
      borrowedResult = returnMode != HirReturnMode::Owned ||
                       calleeFunction->hasExplicitFrom ||
                       hirFunctionReturnsView(module_, *calleeFunction);
      if (returnMode == HirReturnMode::MutableBorrow &&
          resultView == HirViewKind::None)
        resultView = HirViewKind::Exclusive;
      else if (returnMode == HirReturnMode::SharedBorrow &&
               resultView == HirViewKind::None)
        resultView = HirViewKind::Shared;
    } else if (calleeFunctionType != nullptr) {
      returnMode = calleeFunctionType->returnMode;
      borrowedResult = returnMode != HirReturnMode::Owned ||
                       calleeFunctionType->hasExplicitFrom ||
                       hirTypeContainsView(module_, calleeFunctionType->result);
      if (returnMode == HirReturnMode::MutableBorrow &&
          resultView == HirViewKind::None)
        resultView = HirViewKind::Exclusive;
      else if (returnMode == HirReturnMode::SharedBorrow &&
               resultView == HirViewKind::None)
        resultView = HirViewKind::Shared;
    }

    // A shared `-> T from self` return on a Copy non-view type produces an
    // independent copied value rather than a borrowed view of the receiver.
    if (returnMode != HirReturnMode::MutableBorrow &&
        viewKindOf(resultType) == HirViewKind::None && isCopyType(resultType)) {
      borrowedResult = false;
      returnMode = HirReturnMode::Owned;
      resultView = HirViewKind::None;
    }

    const OwnershipKind tempOwnership =
        borrowedResult
            ? (returnMode == HirReturnMode::MutableBorrow
                   ? OwnershipKind::MutableBorrow
                   : (returnMode == HirReturnMode::SharedBorrow
                          ? OwnershipKind::SharedBorrow
                          : ownershipForType(resultType)))
            : ownershipForType(resultType);
    const MirLocalId temp = getOrCreateTemp(
        resultType, span, tempOwnership,
        resultView != HirViewKind::None ? std::optional(resultView)
                                        : std::nullopt);
    if (isBorrowOrViewLocal(temp) && !borrowScopes_.empty()) {
      auto &scope = borrowScopes_.back();
      if (std::find(scope.begin(), scope.end(), temp) == scope.end())
        scope.push_back(temp);
    }

    if (borrowedResult && canonicalFunctionIdValid(calleeFunction)) {
      const auto paths = effectiveHirReturnSources(module_, *calleeFunction);
      auto &localEntry = result_.locals[temp.value];
      for (const auto &path : paths) {
        std::optional<std::uint32_t> rootIndex;
        if (path.self) {
          for (std::uint32_t i = 0; i < calleeFunction->parameters.size(); ++i)
            if (calleeFunction->parameters[i].isSelf) {
              rootIndex = i;
              break;
            }
        } else {
          rootIndex = path.parameter;
        }
        if (!rootIndex || *rootIndex >= call.arguments.size())
          continue;
        const auto found = exprCache_.find(call.arguments[*rootIndex].value);
        if (found == exprCache_.end() || !found->second.place)
          continue;
        const MirLocal *sourceLocal = local(found->second.place->local);
        const bool guard =
            sourceLocal != nullptr && sourceLocal->viewKind == HirViewKind::Guard;
        MirSourcePlace sourcePlace{found->second.place->local, {}, guard};
        if (std::find(localEntry.viewSources.begin(),
                      localEntry.viewSources.end(),
                      sourcePlace) == localEntry.viewSources.end()) {
          localEntry.viewSources.push_back(std::move(sourcePlace));
        }
      }
    }

    terminate(span,
              MirCallTerminator{
                  *calleeOperand, std::move(arguments),
                  rootPlace(temp, span, AccessMode::Write),
                  MirEdge{nextBlock, MirEdgeKind::Normal},
                  MirEdge{MirBasicBlockId{1}, MirEdgeKind::Cleanup}});
    current_ = nextBlock;
    emitDropFlagTrue(temp, span);
    BuilderValue result = tempValue(temp, resultType, span);
    exprCache_[expression.id.value] = result;
    return result;
  }

  bool canonicalFunctionIdValid(const HirFunction *function) const {
    return function != nullptr;
  }

  bool isBorrowOrViewLocal(MirLocalId id) const {
    const MirLocal *entry = local(id);
    if (entry == nullptr)
      return false;
    return entry->ownership == OwnershipKind::SharedBorrow ||
           entry->ownership == OwnershipKind::MutableBorrow ||
           (entry->viewKind != HirViewKind::None &&
            entry->ownership == OwnershipKind::Copy);
  }

  void expireBorrowLocals(const std::vector<MirLocalId> &locals,
                          const SourceSpan &span) {
    if (!current_)
      return;
    for (std::size_t i = locals.size(); i > 0; --i) {
      emit(span, MirStorageDeadStatement{locals[i - 1]});
    }
  }

  void expireBorrowScopesTo(std::size_t targetDepth, const SourceSpan &span) {
    if (!current_)
      return;
    for (std::size_t depth = borrowScopes_.size(); depth > targetDepth; --depth) {
      expireBorrowLocals(borrowScopes_[depth - 1], span);
    }
  }

  bool lowerBodyTo(const HirBody &body, std::optional<MirLocalId> destination,
                   HirTypeId valueType) {
    borrowScopes_.emplace_back();
    for (const auto &statement : body.statements) {
      if (!current_) {
        borrowScopes_.pop_back();
        return false;
      }
      lowerStatement(statement);
    }
    if (!current_) {
      borrowScopes_.pop_back();
      return false;
    }
    if (body.tail) {
      auto value = lowerExpr(*body.tail);
      if (!value) {
        auto scope = std::move(borrowScopes_.back());
        borrowScopes_.pop_back();
        expireBorrowLocals(scope, body.span);
        return true;
      }
      if (destination) {
        assignOperand(*destination, valueType,
                      operandFor(*value, AccessMode::Read), body.span);
      }
    } else if (destination && valueType == unitType()) {
      assignOperand(*destination, valueType,
                    MirConstantOperand{dummyLiteral(unitType(), body.span)},
                    body.span);
    }
    auto scope = std::move(borrowScopes_.back());
    borrowScopes_.pop_back();
    expireBorrowLocals(scope, body.span);
    return current_.has_value();
  }

  void lowerStatements(const HirBody &body) {
    borrowScopes_.emplace_back();
    for (const auto &statement : body.statements) {
      if (!current_)
        break;
      lowerStatement(statement);
    }
    auto scope = std::move(borrowScopes_.back());
    borrowScopes_.pop_back();
    expireBorrowLocals(scope, body.span);
  }

  void lowerStatement(const HirStatement &statement) {
    if (!current_)
      return;
    if (const auto *let = std::get_if<HirLetStatement>(&statement.payload)) {
      auto initializer = lowerExpr(let->initializer);
      if (!initializer)
        return;
      bindPattern(let->pattern, *initializer, statement.span,
                  let->mutableBinding, let->initializer);
      return;
    }
    if (const auto *expressionStatement =
            std::get_if<HirExpressionStatement>(&statement.payload)) {
      (void)lowerExpr(expressionStatement->expression);
    }
  }

  HirReturnMode borrowModeOfExpression(HirExpressionId id) const {
    const auto *expression = module_.find(id);
    if (expression == nullptr)
      return HirReturnMode::Owned;
    if (expression->access == AccessMode::Move)
      return HirReturnMode::Owned;
    if (const auto *call =
            std::get_if<HirCallExpression>(&expression->payload)) {
      if (const auto *direct =
              std::get_if<HirDirectCallTarget>(&call->target)) {
        if (const auto *callee = module_.find(direct->function)) {
          if (callee->returnMode != HirReturnMode::Owned)
            return callee->returnMode;
          if (callee->hasExplicitFrom)
            return HirReturnMode::SharedBorrow;
        }
      }
      return HirReturnMode::Owned;
    }
    if (const auto *localExpr =
            std::get_if<HirLocalExpression>(&expression->payload)) {
      if (ownedMatchScrutinees_.contains(localExpr->local))
        return HirReturnMode::Owned;
      return HirReturnMode::SharedBorrow;
    }
    if (const auto *field =
            std::get_if<HirFieldExpression>(&expression->payload)) {
      return borrowModeOfExpression(field->base);
    }
    if (const auto *index =
            std::get_if<HirIndexExpression>(&expression->payload)) {
      return borrowModeOfExpression(index->base);
    }
    if (const auto *unary =
            std::get_if<HirUnaryExpression>(&expression->payload)) {
      if (unary->operation == HirUnaryOperator::Dereference) {
        const HirReturnMode baseMode = borrowModeOfExpression(unary->operand);
        return baseMode != HirReturnMode::Owned ? baseMode
                                                : HirReturnMode::SharedBorrow;
      }
      return HirReturnMode::Owned;
    }
    if (const auto *tryExpr =
            std::get_if<HirControlExpression>(&expression->payload)) {
      if (std::holds_alternative<HirTryExpression>(tryExpr->control))
        return HirReturnMode::Owned;
    }
    return HirReturnMode::Owned;
  }

  void bindPattern(HirPatternId patternId, const BuilderValue &source,
                   const SourceSpan &span, bool mutableBinding,
                   HirExpressionId sourceExpression,
                   std::optional<HirDeclarationId> downcastEnum = std::nullopt,
                   std::optional<std::uint32_t> downcastVariant = std::nullopt,
                   std::optional<MirPlace> projectedSource = std::nullopt) {
    const auto *pattern = module_.find(patternId);
    if (pattern == nullptr)
      return;
    if (source.deferred && !std::holds_alternative<HirBindingPattern>(
                               pattern->payload)) {
      BuilderValue materialized =
          materializeDeferred(source, span);
      bindPattern(patternId, materialized, span, mutableBinding,
                  sourceExpression, downcastEnum, downcastVariant,
                  projectedSource);
      return;
    }
    std::visit(
        Overloaded{
            [&](const HirWildcardPattern &) {},
            [&](const HirBindingPattern &binding) {
              if (!binding.local)
                return;
              const HirReturnMode borrowMode =
                  borrowModeOfExpression(sourceExpression);
              if (binding.name.rfind("__zeno_match_scrutinee_", 0) == 0 &&
                  borrowMode == HirReturnMode::Owned) {
                ownedMatchScrutinees_.insert(*binding.local);
              }
              std::optional<OwnershipKind> ownershipOverride;
              std::optional<HirViewKind> viewOverride;
              if (borrowMode == HirReturnMode::MutableBorrow &&
                  viewKindOf(pattern->type) == HirViewKind::None) {
                ownershipOverride = OwnershipKind::MutableBorrow;
                viewOverride = HirViewKind::Exclusive;
              } else if (borrowMode == HirReturnMode::SharedBorrow &&
                         viewKindOf(pattern->type) == HirViewKind::None &&
                         !isCopyType(pattern->type)) {
                ownershipOverride = OwnershipKind::SharedBorrow;
                viewOverride = HirViewKind::Shared;
              } else if (binding.mode == HirBindingMode::Ref ||
                         binding.mode == HirBindingMode::RefMut) {
                ownershipOverride = OwnershipKind::Copy;
              }
              const MirLocalId localId = ensureHirLocal(
                  *binding.local, pattern->type, span, mutableBinding,
                  ownershipOverride, viewOverride);
              if (isBorrowOrViewLocal(localId) && !borrowScopes_.empty()) {
                auto &scope = borrowScopes_.back();
                if (std::find(scope.begin(), scope.end(), localId) ==
                    scope.end())
                  scope.push_back(localId);
              }
              emit(span, MirStorageLiveStatement{localId});
              MirPlace destination =
                  rootPlace(localId, span, AccessMode::Write);
              const bool syntheticBinding =
                  binding.name.rfind("__", 0) == 0;
              if (source.deferred) {
                assignPlace(destination, *source.deferred, span, true);
                if (!syntheticBinding)
                  createViewLoan(*binding.local, pattern->type,
                                 sourceExpression, span);
                return;
              }
              MirRvalue rvalue;
              const std::optional<MirPlace> sourcePlace =
                  projectedSource ? projectedSource : source.place;
              if (sourcePlace) {
                MirPlace place = *sourcePlace;
                place.span = span;
                if (downcastVariant && downcastEnum) {
                  place.projections.push_back(MirDowncastProjection{
                      *downcastEnum, *downcastVariant});
                }
                const AccessMode access =
                    source.place && !projectedSource &&
                            source.place->access == AccessMode::Move
                        ? AccessMode::Move
                        : AccessMode::Read;
                if (access == AccessMode::Move)
                  recordMovePlace(place, span);
                place.access = access;
                if (access == AccessMode::Move)
                  rvalue = MirUseRvalue{MirMoveOperand{place}};
                else
                  rvalue = MirUseRvalue{MirCopyOperand{place}};
              } else {
                rvalue = MirUseRvalue{source.operand};
              }
              assignPlace(destination, std::move(rvalue), span, true);
              // Register a borrow loan for view / borrow-return bindings when
              // the source storage is writable. Compiler-generated comparison
              // and pattern bindings are materialized snapshots, not user
              // borrow declarations.
              if (!syntheticBinding)
                createViewLoan(*binding.local, pattern->type, sourceExpression,
                               span);
            },
            [&](const HirTuplePattern &tuple) {
              const auto *typeNode = module_.find(pattern->type);
              const auto *tupleType =
                  typeNode == nullptr
                      ? nullptr
                      : std::get_if<HirTupleType>(&typeNode->payload);
              std::optional<MirPlace> base = projectedSource
                                                 ? projectedSource
                                                 : source.place;
              if (!base) {
                const MirLocalId temp = getOrCreateTemp(
                    pattern->type, span);
                assignOperand(temp, pattern->type,
                              operandFor(source, AccessMode::Read), span);
                base = rootPlace(temp, span, AccessMode::Read);
              }
              for (std::size_t i = 0; i < tuple.elements.size(); ++i) {
                HirTypeId elementType =
                    tupleType != nullptr && i < tupleType->elements.size()
                        ? tupleType->elements[i]
                        : HirTypeId{};
                MirPlace elementPlace = *base;
                elementPlace.projections.push_back(
                    MirFieldProjection{static_cast<std::uint32_t>(i),
                                       elementType});
                BuilderValue elementValue;
                elementValue.type = elementType;
                elementValue.place = elementPlace;
                elementValue.operand = MirCopyOperand{elementPlace};
                bindPattern(tuple.elements[i], elementValue, span,
                            mutableBinding, sourceExpression,
                            std::nullopt, std::nullopt, elementPlace);
              }
            },
            [&](const HirStructPattern &structure) {
              std::optional<MirPlace> base = projectedSource
                                                 ? projectedSource
                                                 : source.place;
              bool movedSource = false;
              if (!base) {
                const MirLocalId temp =
                    getOrCreateTemp(pattern->type, span);
                assignOperand(temp, pattern->type,
                              operandFor(source, AccessMode::Read), span);
                base = rootPlace(temp, span, AccessMode::Read);
              } else if (source.place &&
                         source.place->access == AccessMode::Move) {
                movedSource = true;
              }
              const auto *declaration = module_.find(structure.declaration);
              const auto *structDecl =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirStructDeclaration>(
                            &declaration->payload);
              for (const auto &field : structure.fields) {
                HirTypeId fieldType{};
                if (structDecl != nullptr &&
                    field.declarationIndex < structDecl->fields.size())
                  fieldType = structDecl->fields[field.declarationIndex].type;
                MirPlace fieldPlace = *base;
                fieldPlace.projections.push_back(
                    MirFieldProjection{field.declarationIndex, fieldType});
                BuilderValue fieldValue;
                fieldValue.type = fieldType;
                fieldValue.place = fieldPlace;
                fieldValue.operand = MirCopyOperand{fieldPlace};
                bindPattern(field.pattern, fieldValue, span, mutableBinding,
                            sourceExpression, std::nullopt, std::nullopt,
                            fieldPlace);
              }
              if (movedSource && base) {
                const MirPlace root = *base;
                emit(span, MirDeinitStatement{
                              rootPlace(root.local, span, AccessMode::Write)});
                clearFlagBeforeMove(root.local, span);
              }
            },
            [&](const HirVariantPattern &variant) {
              std::optional<MirPlace> base = projectedSource
                                                 ? projectedSource
                                                 : source.place;
              if (!base) {
                const MirLocalId temp =
                    getOrCreateTemp(pattern->type, span);
                assignOperand(temp, pattern->type,
                              operandFor(source, AccessMode::Read), span);
                base = rootPlace(temp, span, AccessMode::Read);
              }
              std::uint32_t variantIndex = downcastVariant.value_or(0);
              if (const auto found =
                      context_.patternVariantIndex.find(patternId.value);
                  found != context_.patternVariantIndex.end())
                variantIndex = found->second;
              const auto *declaration = module_.find(variant.variant);
              const auto *enumDecl =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirEnumDeclaration>(
                            &declaration->payload);
              const std::vector<HirFieldDeclaration> *fields = nullptr;
              if (enumDecl != nullptr && variantIndex < enumDecl->variants.size())
                fields = &enumDecl->variants[variantIndex].fields;
              std::size_t index = 0;
              for (const auto positional : variant.positional) {
                HirTypeId fieldType{};
                if (fields != nullptr && index < fields->size())
                  fieldType = (*fields)[index].type;
                MirPlace elementPlace = *base;
                elementPlace.projections.push_back(MirDowncastProjection{
                    variant.variant, variantIndex});
                elementPlace.projections.push_back(
                    MirFieldProjection{static_cast<std::uint32_t>(index),
                                       fieldType});
                BuilderValue elementValue;
                elementValue.type = fieldType;
                elementValue.place = elementPlace;
                elementValue.operand = MirCopyOperand{elementPlace};
                bindPattern(positional, elementValue, span, mutableBinding,
                            sourceExpression, std::nullopt, std::nullopt,
                            elementPlace);
                ++index;
              }
              for (const auto &field : variant.fields) {
                HirTypeId fieldType{};
                if (fields != nullptr) {
                  for (const auto &declared : *fields)
                    if (declared.index == field.declarationIndex &&
                        declared.name == field.name)
                      fieldType = declared.type;
                }
                MirPlace elementPlace = *base;
                elementPlace.projections.push_back(MirDowncastProjection{
                    variant.variant, variantIndex});
                elementPlace.projections.push_back(MirFieldProjection{
                    field.declarationIndex, fieldType});
                BuilderValue elementValue;
                elementValue.type = fieldType;
                elementValue.place = elementPlace;
                elementValue.operand = MirCopyOperand{elementPlace};
                bindPattern(field.pattern, elementValue, span, mutableBinding,
                            sourceExpression, std::nullopt, std::nullopt,
                            elementPlace);
              }
            },
            [&](const HirLiteralPattern &) {},
            [&](const HirRangePattern &) {},
            [&](const HirOrPattern &orPattern) {
              if (!orPattern.alternatives.empty())
                bindPattern(orPattern.alternatives.front(), source, span,
                            mutableBinding, sourceExpression, downcastEnum,
                            downcastVariant, projectedSource);
            }},
        pattern->payload);
  }

  void createViewLoan(std::uint32_t hirLocal, HirTypeId type,
                      HirExpressionId initializer, const SourceSpan &span) {
    if (!current_)
      return;
    const auto *initExpr = module_.find(initializer);
    if (initExpr == nullptr)
      return;
    const auto *call = std::get_if<HirCallExpression>(&initExpr->payload);
    if (call == nullptr)
      return;
    const auto *direct = std::get_if<HirDirectCallTarget>(&call->target);
    if (direct == nullptr)
      return;
    const auto *callee = module_.find(direct->function);
    if (callee == nullptr)
      return;
    const HirViewKind view = viewKindOf(type);
    const HirReturnMode returnMode = callee->returnMode;
    if (view == HirViewKind::None && isCopyType(type) &&
        returnMode == HirReturnMode::SharedBorrow)
      return;
    const bool borrowed = returnMode != HirReturnMode::Owned ||
                          callee->hasExplicitFrom ||
                          hirFunctionReturnsView(module_, *callee);
    if (!borrowed && view == HirViewKind::None)
      return;
    const auto paths = effectiveHirReturnSources(module_, *callee);
    if (paths.empty())
      return;
    const auto &path = paths.front();
    std::optional<std::uint32_t> rootIndex;
    if (path.self) {
      for (std::uint32_t i = 0; i < callee->parameters.size(); ++i)
        if (callee->parameters[i].isSelf) {
          rootIndex = i;
          break;
        }
    } else {
      rootIndex = path.parameter;
    }
    if (!rootIndex || *rootIndex >= call->arguments.size())
      return;
    const auto sourceFound =
        exprCache_.find(call->arguments[*rootIndex].value);
    if (sourceFound == exprCache_.end())
      return;
    if (!sourceFound->second.place ||
        !sourceFound->second.place->projections.empty())
      return;
    const MirLocalId sourceLocal = sourceFound->second.place->local;
    const MirLocal *sourceEntry = local(sourceLocal);
    if (sourceEntry == nullptr || !sourceEntry->mutableStorage)
      return;
    if (sourceEntry->viewKind == HirViewKind::Shared)
      return;
    const auto destinationIt = hirLocals_.find(hirLocal);
    if (destinationIt == hirLocals_.end())
      return;
    const MirLocalId destination = destinationIt->second;
    const MirLocal *destinationEntry = local(destination);
    if (destinationEntry == nullptr || destinationEntry->ownership ==
                                            OwnershipKind::Owned)
      return;
    AccessMode access = AccessMode::BorrowShared;
    if (returnMode == HirReturnMode::MutableBorrow)
      access = AccessMode::BorrowMutable;
    else if (view == HirViewKind::Exclusive ||
             returnMode == HirReturnMode::MutableBorrow)
      access = AccessMode::BorrowMutable;
    MirPlace borrowedPlace =
        rootPlace(sourceLocal, span, AccessMode::Read);
    emit(span, MirAssignStatement{
                  rootPlace(destination, span, AccessMode::Write),
                  MirBorrowRvalue{access, borrowedPlace}});
  }

  void lowerLoopBody(const HirBody &body) {
    borrowScopes_.emplace_back();
    for (const auto &statement : body.statements) {
      if (!current_) {
        borrowScopes_.pop_back();
        return;
      }
      lowerStatement(statement);
    }
    if (current_ && body.tail) {
      (void)lowerExpr(*body.tail);
    }
    auto scope = std::move(borrowScopes_.back());
    borrowScopes_.pop_back();
    expireBorrowLocals(scope, body.span);
  }

  std::optional<BuilderValue> lowerIf(const HirExpression &expression,
                                      const HirIfExpression &value) {
    auto condition = lowerExpr(value.condition);
    if (!condition)
      return std::nullopt;
    *condition =
        materializeDeferred(std::move(*condition), expression.span);
    const MirOperand discriminant =
        operandFor(*condition, AccessMode::Read);

    const MirBasicBlockId thenBlock = addBlock(expression.span, false);
    const MirBasicBlockId elseBlock = addBlock(expression.span, false);
    const MirBasicBlockId joinBlock = addBlock(expression.span, false);
    terminate(expression.span,
              MirSwitchIntTerminator{
                  discriminant,
                  {{HirConstValue{true},
                    MirEdge{thenBlock, MirEdgeKind::Normal}}},
                  MirEdge{elseBlock, MirEdgeKind::Normal}});

    const bool needsValue = expression.type != unitType();
    MirLocalId destination{};
    if (needsValue)
      destination = getOrCreateTemp(expression.type, expression.span);
    bool reachesJoin = false;

    auto lowerBranch = [&](MirBasicBlockId entry, const HirBody *body,
                           bool assignUnitDefault) {
      current_ = entry;
      if (body != nullptr) {
        for (const auto &statement : body->statements) {
          if (!current_)
            return;
          lowerStatement(statement);
        }
        if (!current_)
          return;
        if (body->tail) {
          auto value = lowerExpr(*body->tail);
          if (!value)
            return;
          if (needsValue)
            assignOperand(destination, expression.type,
                          operandFor(*value, AccessMode::Read),
                          expression.span);
        } else if (needsValue || assignUnitDefault) {
          if (needsValue)
            assignOperand(destination, expression.type,
                          MirConstantOperand{
                              dummyLiteral(expression.type, expression.span)},
                          expression.span);
        }
      } else if (needsValue) {
        assignOperand(destination, expression.type,
                      MirConstantOperand{
                          dummyLiteral(expression.type, expression.span)},
                      expression.span);
      }
      if (!current_)
        return;
      gotoBlock(expression.span, joinBlock, MirEdgeKind::Normal);
      reachesJoin = true;
    };

    if (const auto *thenBody = module_.find(value.thenBody))
      lowerBranch(thenBlock, thenBody, false);
    else
      lowerBranch(thenBlock, nullptr, true);

    if (value.elseBody) {
      if (const auto *elseBody = module_.find(*value.elseBody))
        lowerBranch(elseBlock, elseBody, false);
      else
        lowerBranch(elseBlock, nullptr, true);
    } else {
      lowerBranch(elseBlock, nullptr, true);
    }

    if (!reachesJoin) {
      current_.reset();
      return std::nullopt;
    }
    current_ = joinBlock;
    if (needsValue) {
      BuilderValue result =
          tempValue(destination, expression.type, expression.span);
      exprCache_[expression.id.value] = result;
      return result;
    }
    BuilderValue result = unitValue(expression.span);
    exprCache_[expression.id.value] = result;
    return result;
  }

  void bindPatternForMatch(HirPatternId patternId,
                           const std::optional<MirPlace> &scrutineePlace,
                           const BuilderValue &scrutinee,
                           const SourceSpan &span) {
    if (!patternId.valid())
      return;
    bindPattern(patternId, scrutinee, span, false, HirExpressionId{},
                std::nullopt, std::nullopt, scrutineePlace);
  }

  void emitPatternTest(HirPatternId patternId,
                       const BuilderValue &scrutinee,
                       const MirBasicBlockId matched,
                       const MirBasicBlockId next) {
    const auto *pattern = module_.find(patternId);
    if (pattern == nullptr) {
      gotoBlock(result_.span, matched);
      return;
    }
    std::visit(
        Overloaded{
            [&](const HirWildcardPattern &) { gotoBlock(pattern->span, matched); },
            [&](const HirBindingPattern &) {
              gotoBlock(pattern->span, matched);
            },
            [&](const HirLiteralPattern &literal) {
              const auto value = literal.literal.value;
              std::vector<MirSwitchTarget> targets;
              targets.push_back(
                  {value, MirEdge{matched, MirEdgeKind::Normal}});
              terminate(pattern->span,
                        MirSwitchIntTerminator{
                            operandFor(scrutinee, AccessMode::Read),
                            std::move(targets),
                            MirEdge{next, MirEdgeKind::Normal}});
            },
            [&](const HirVariantPattern &) {
              std::uint32_t variantIndex = 0;
              if (const auto found =
                      context_.patternVariantIndex.find(patternId.value);
                  found != context_.patternVariantIndex.end())
                variantIndex = found->second;
              std::optional<MirPlace> place = scrutinee.place;
              if (!place) {
                const MirLocalId temp =
                    getOrCreateTemp(scrutinee.type, pattern->span);
                assignOperand(temp, scrutinee.type,
                              operandFor(scrutinee, AccessMode::Read),
                              pattern->span);
                place = rootPlace(temp, pattern->span, AccessMode::Read);
              }
              const MirLocalId disc = getOrCreateTemp(
                  scrutinee.type, pattern->span);
              assignPlace(rootPlace(disc, pattern->span, AccessMode::Write),
                          MirDiscriminantRvalue{*place}, pattern->span, true);
              terminate(pattern->span,
                        MirSwitchIntTerminator{
                            MirCopyOperand{
                                rootPlace(disc, pattern->span, AccessMode::Read)},
                            {{HirConstValue{
                                  std::uint64_t{variantIndex}},
                              MirEdge{matched, MirEdgeKind::Normal}}},
                            MirEdge{next, MirEdgeKind::Normal}});
            },
            [&](const HirOrPattern &orPattern) {
              if (orPattern.alternatives.empty()) {
                gotoBlock(pattern->span, next);
                return;
              }
              if (orPattern.alternatives.size() == 1) {
                emitPatternTest(orPattern.alternatives.front(), scrutinee,
                                matched, next);
                return;
              }
              // Test alternatives one by one.
              MirBasicBlockId current = *current_;
              for (std::size_t i = 0;
                   i < orPattern.alternatives.size(); ++i) {
                const bool last = i + 1 == orPattern.alternatives.size();
                const MirBasicBlockId selected = addBlock(pattern->span, false);
                const MirBasicBlockId after =
                    last ? next : addBlock(pattern->span, false);
                current_ = current;
                emitPatternTest(orPattern.alternatives[i], scrutinee,
                                selected, after);
                current_ = selected;
                gotoBlock(pattern->span, matched);
                current = after;
              }
              current_ = current;
            },
            [&](const auto &) {
              gotoBlock(pattern->span, matched);
            }},
        pattern->payload);
  }

  std::optional<BuilderValue> lowerMatch(const HirExpression &expression,
                                         const HirMatchExpression &value) {
    auto scrutinee = lowerExpr(value.scrutinee);
    if (!scrutinee)
      return std::nullopt;
    *scrutinee =
        materializeDeferred(std::move(*scrutinee), expression.span);
    const bool needsValue = expression.type != unitType();
    MirLocalId destination{};
    if (needsValue)
      destination = getOrCreateTemp(expression.type, expression.span);
    const MirBasicBlockId join = addBlock(expression.span, false);
    bool reachesJoin = false;
    MirBasicBlockId decision = *current_;
    for (const auto &arm : value.arms) {
      current_ = decision;
      const MirBasicBlockId selected = addBlock(arm.span, false);
      const MirBasicBlockId nextDecision = addBlock(arm.span, false);
      emitPatternTest(arm.pattern, *scrutinee, selected, nextDecision);
      current_ = selected;
      bindPatternForMatch(arm.pattern, scrutinee->place, *scrutinee, arm.span);
      MirBasicBlockId bodyEntry = selected;
      if (arm.guard) {
        auto guard = lowerExpr(*arm.guard);
        if (!guard)
          return std::nullopt;
        *guard = materializeDeferred(std::move(*guard), arm.span);
        const MirBasicBlockId bodyBlock = addBlock(arm.span, false);
        terminate(arm.span,
                  MirSwitchIntTerminator{
                      operandFor(*guard, AccessMode::Read),
                      {{HirConstValue{true},
                        MirEdge{bodyBlock, MirEdgeKind::Normal}}},
                      MirEdge{nextDecision, MirEdgeKind::Normal}});
        bodyEntry = bodyBlock;
      }
      current_ = bodyEntry;
      if (const auto *body = module_.find(arm.body)) {
        for (const auto &statement : body->statements) {
          if (!current_)
            break;
          lowerStatement(statement);
        }
        if (current_ && body->tail) {
          auto tail = lowerExpr(*body->tail);
          if (tail && needsValue)
            assignOperand(destination, expression.type,
                          operandFor(*tail, AccessMode::Read), arm.span);
        }
        if (!current_) {
          decision = nextDecision;
          continue;
        }
        if (needsValue)
          assignOperand(destination, expression.type,
                        MirConstantOperand{
                            dummyLiteral(expression.type, arm.span)},
                        arm.span);
        gotoBlock(arm.span, join, MirEdgeKind::Normal);
        reachesJoin = true;
      } else if (!current_) {
        decision = nextDecision;
        continue;
      }
      decision = nextDecision;
    }
    current_ = decision;
    gotoBlock(expression.span, join, MirEdgeKind::Normal);
    if (!reachesJoin) {
      current_.reset();
      return std::nullopt;
    }
    current_ = join;
    if (needsValue) {
      BuilderValue result =
          tempValue(destination, expression.type, expression.span);
      exprCache_[expression.id.value] = result;
      return result;
    }
    BuilderValue result = unitValue(expression.span);
    exprCache_[expression.id.value] = result;
    return result;
  }

  struct LoopEntry {
    MirBasicBlockId breakTarget;
    MirBasicBlockId continueTarget;
    std::size_t borrowScopeDepth = 0;
  };

  std::optional<BuilderValue> lowerControl(
      const HirExpression &expression, const HirControlExpression &value) {
    return std::visit(
        Overloaded{
            [&](const std::monostate &) -> std::optional<BuilderValue> {
              if (value.value) {
                auto returned = lowerExpr(*value.value);
                if (!returned)
                  return std::nullopt;
                assignReturn(*returned);
              } else {
                assignReturn(unitValue(expression.span));
              }
              gotoBlock(expression.span, MirBasicBlockId{2},
                        MirEdgeKind::Normal);
              return std::nullopt;
            },
            [&](const HirWhileExpression &control)
                -> std::optional<BuilderValue> {
              const MirBasicBlockId conditionBlock =
                  addBlock(expression.span, false);
              const MirBasicBlockId bodyBlock =
                  addBlock(expression.span, false);
              const MirBasicBlockId exitBlock =
                  addBlock(expression.span, false);
              gotoBlock(expression.span, conditionBlock);
              current_ = conditionBlock;
              auto condition = lowerExpr(control.condition);
              if (!condition)
                return std::nullopt;
              terminate(expression.span,
                        MirSwitchIntTerminator{
                            operandFor(*condition, AccessMode::Read),
                            {{HirConstValue{true},
                              MirEdge{bodyBlock, MirEdgeKind::Normal}}},
                            MirEdge{exitBlock, MirEdgeKind::Normal}});
              current_ = bodyBlock;
              loopStack_.push_back(
                  {exitBlock, conditionBlock, borrowScopes_.size()});
              if (const auto *body = module_.find(control.body))
                lowerLoopBody(*body);
              loopStack_.pop_back();
              if (current_)
                gotoBlock(expression.span, conditionBlock);
              current_ = exitBlock;
              BuilderValue result = unitValue(expression.span);
              exprCache_[expression.id.value] = result;
              return result;
            },
            [&](const HirForExpression &control)
                -> std::optional<BuilderValue> {
              // Evaluate iterator initializer.
              auto initialized =
                  lowerExpr(control.iterator.initialize);
              if (!initialized)
                return std::nullopt;
              *initialized = materializeDeferred(
                  std::move(*initialized), expression.span);
              const auto *iteratorPattern =
                  module_.find(control.iterator.iteratorPattern);
              if (iteratorPattern == nullptr)
                return std::nullopt;
              std::optional<MirLocalId> iteratorLocal;
              if (const auto *binding =
                      std::get_if<HirBindingPattern>(
                          &iteratorPattern->payload);
                  binding != nullptr && binding->local) {
                const MirLocalId localId =
                    ensureHirLocal(*binding->local, iteratorPattern->type,
                                   expression.span);
                emit(expression.span, MirStorageLiveStatement{localId});
                assignOperand(localId, iteratorPattern->type,
                              operandFor(*initialized, AccessMode::Read),
                              expression.span);
                iteratorLocal = localId;
              }
              const MirBasicBlockId conditionBlock =
                  addBlock(expression.span, false);
              const MirBasicBlockId bodyBlock =
                  addBlock(expression.span, false);
              const MirBasicBlockId exitBlock =
                  addBlock(expression.span, false);
              gotoBlock(expression.span, conditionBlock);
              current_ = conditionBlock;
              auto hasNext = lowerExpr(control.iterator.hasNext);
              if (!hasNext)
                return std::nullopt;
              *hasNext =
                  materializeDeferred(std::move(*hasNext), expression.span);
              terminate(expression.span,
                        MirSwitchIntTerminator{
                            operandFor(*hasNext, AccessMode::Read),
                            {{HirConstValue{true},
                              MirEdge{bodyBlock, MirEdgeKind::Normal}}},
                            MirEdge{exitBlock, MirEdgeKind::Normal}});
              current_ = bodyBlock;
              loopStack_.push_back(
                  {exitBlock, conditionBlock, borrowScopes_.size()});
              if (auto next = lowerExpr(control.iterator.next)) {
                *next = materializeDeferred(std::move(*next), expression.span);
                bindPattern(control.itemPattern, *next, expression.span, true,
                            control.iterator.next);
              }
              if (const auto *body = module_.find(control.body))
                lowerLoopBody(*body);
              loopStack_.pop_back();
              if (current_)
                gotoBlock(expression.span, conditionBlock);
              current_ = exitBlock;
              BuilderValue result = unitValue(expression.span);
              exprCache_[expression.id.value] = result;
              return result;
            },
            [&](const HirBreakExpression &) -> std::optional<BuilderValue> {
              if (!loopStack_.empty()) {
                expireBorrowScopesTo(loopStack_.back().borrowScopeDepth,
                                     expression.span);
                gotoBlock(expression.span, loopStack_.back().breakTarget);
              }
              return std::nullopt;
            },
            [&](const HirContinueExpression &) -> std::optional<BuilderValue> {
              if (!loopStack_.empty()) {
                expireBorrowScopesTo(loopStack_.back().borrowScopeDepth,
                                     expression.span);
                gotoBlock(expression.span, loopStack_.back().continueTarget);
              }
              return std::nullopt;
            },
            [&](const HirTryExpression &control)
                -> std::optional<BuilderValue> {
              auto source = lowerExpr(control.source);
              if (!source)
                return std::nullopt;
              *source =
                  materializeDeferred(std::move(*source), expression.span);
              if (!source->place) {
                const MirLocalId temp =
                    getOrCreateTemp(source->type, expression.span);
                assignOperand(temp, source->type,
                              operandFor(*source, AccessMode::Read),
                              expression.span);
                source = tempValue(temp, source->type, expression.span);
              }
              MirPlace sourcePlace = *source->place;
              sourcePlace.access = AccessMode::Read;
              const auto *sourceExpr = module_.find(control.source);
              HirDeclarationId enumDecl{};
              MirEnumTemplateKind enumKind = MirEnumTemplateKind::Other;
              if (sourceExpr != nullptr) {
                if (const auto *node = module_.find(sourceExpr->type)) {
                  if (const auto *named =
                          std::get_if<HirNamedType>(&node->payload)) {
                    enumDecl = named->declaration;
                    if (const auto found =
                            context_.enumKinds.find(enumDecl.value);
                        found != context_.enumKinds.end())
                      enumKind = found->second;
                  }
                }
              }
              const MirBasicBlockId successBlock =
                  addBlock(expression.span, false);
              const MirBasicBlockId errorBlock =
                  addBlock(expression.span, false);
              const MirBasicBlockId joinBlock =
                  addBlock(expression.span, false);
              const MirLocalId discriminant =
                  getOrCreateTemp(boolType(), expression.span);
              assignPlace(rootPlace(discriminant, expression.span,
                                    AccessMode::Write),
                          MirDiscriminantRvalue{sourcePlace},
                          expression.span, true);
              terminate(expression.span,
                        MirSwitchIntTerminator{
                            MirCopyOperand{rootPlace(
                                discriminant, expression.span,
                                AccessMode::Read)},
                            {{HirConstValue{true},
                              MirEdge{successBlock, MirEdgeKind::Normal}}},
                            MirEdge{errorBlock, MirEdgeKind::Normal}});

              const bool needsValue = expression.type != unitType();
              MirLocalId destination{};
              if (needsValue)
                destination =
                    getOrCreateTemp(expression.type, expression.span);

              // Success branch. The synthetic `__try_source` binding is not
              // referenced by the lowered body; the success value is produced
              // through `success.body`'s tail projection.
              current_ = successBlock;
              if (const auto *body = module_.find(control.success.body)) {
                lowerBodyTo(*body,
                            needsValue
                                ? std::optional<MirLocalId>(destination)
                                : std::nullopt,
                            expression.type);
              }
              bool successReachesJoin = current_.has_value();
              if (current_)
                gotoBlock(expression.span, joinBlock);

              // Error branch.
              current_ = errorBlock;
              bool errorReachesJoin = false;
              std::visit(
                  Overloaded{
                      [&](const HirTryPropagation &propagation) {
                        auto produced = lowerExpr(propagation.value);
                        if (produced)
                          assignReturn(*produced);
                        if (current_)
                          gotoBlock(expression.span, MirBasicBlockId{2},
                                    MirEdgeKind::Normal);
                      },
                      [&](const HirTryBranch &branch) {
                        BuilderValue errorSource = *source;
                        bindPattern(branch.pattern, errorSource,
                                    expression.span, false, control.source,
                                    enumDecl, 1U, sourcePlace);
                        if (const auto *body = module_.find(branch.body))
                          lowerBodyTo(
                              *body,
                              needsValue
                                  ? std::optional<MirLocalId>(destination)
                                  : std::nullopt,
                              expression.type);
                        if (current_) {
                          gotoBlock(expression.span, joinBlock);
                          errorReachesJoin = true;
                        }
                      }},
                  control.error);

              if (!successReachesJoin && !errorReachesJoin) {
                current_.reset();
                // The error propagation path returned, so the expression has
                // no normal continuation.
                return std::nullopt;
              }
              current_ = joinBlock;
              if (needsValue) {
                BuilderValue result =
                    tempValue(destination, expression.type, expression.span);
                exprCache_[expression.id.value] = result;
                return result;
              }
              BuilderValue result = unitValue(expression.span);
              exprCache_[expression.id.value] = result;
              return result;
            },
            [&](const auto &) -> std::optional<BuilderValue> {
              return std::nullopt;
            }},
        value.control);
  }

  bool typeNeedsSafeZero(HirTypeId type) const {
    const auto *node = module_.find(type);
    if (node == nullptr)
      return false;
    const auto *named = std::get_if<HirNamedType>(&node->payload);
    if (named == nullptr)
      return false;
    const auto *declaration = module_.find(named->declaration);
    if (declaration == nullptr)
      return false;
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration->payload);
    if (structure == nullptr)
      return false;
    switch (structure->builtinRole) {
    case HirBuiltinTypeRole::String:
    case HirBuiltinTypeRole::Vec:
    case HirBuiltinTypeRole::Buffer:
    case HirBuiltinTypeRole::Map:
    case HirBuiltinTypeRole::Box:
    case HirBuiltinTypeRole::Shared:
    case HirBuiltinTypeRole::Mutex:
    case HirBuiltinTypeRole::MutexGuard:
      return true;
    default:
      break;
    }
    return declaration->name.rfind("ThreadHandle$", 0) == 0 ||
           declaration->name.rfind("ArenaAllocator$", 0) == 0;
  }

  void prepareSafeOwnedLocals() {
    const SourceSpan span = result_.span;
    const std::size_t initialCount = result_.locals.size();
    std::vector<MirStatement> prefix;
    for (std::size_t i = 1; i < initialCount; ++i) {
      const MirLocal copy = result_.locals[i];
      if (copy.ownership != OwnershipKind::Owned ||
          copy.kind == MirLocalKind::Return ||
          copy.kind == MirLocalKind::Parameter)
        continue;
      if (!typeNeedsSafeZero(copy.type))
        continue;
      MirAggregateRvalue aggregate;
      aggregate.kind = MirAggregateKind::Struct;
      const auto *node = module_.find(copy.type);
      if (const auto *named =
              node == nullptr ? nullptr
                              : std::get_if<HirNamedType>(&node->payload))
        aggregate.declaration = named->declaration;
      prefix.push_back(
          {span, MirAssignStatement{rootPlace(copy.id, span, AccessMode::Write),
                                    std::move(aggregate)}});
      if (copy.dropFlag)
        prefix.push_back(
            {span, MirSetDropFlagStatement{*copy.dropFlag, true}});
    }
    if (!prefix.empty() && !result_.blocks.empty()) {
      auto &entry = result_.blocks[0].statements;
      prefix.insert(prefix.end(), entry.begin(), entry.end());
      entry = std::move(prefix);
    }
  }

  void finalizeChains() {
    std::vector<std::size_t> ownedLocals;
    for (std::size_t i = 0; i < result_.locals.size(); ++i) {
      const auto &entry = result_.locals[i];
      if (entry.ownership == OwnershipKind::Owned &&
          entry.kind != MirLocalKind::Return)
        ownedLocals.push_back(i);
    }
    const SourceSpan span = result_.span;
    // Normal exit chain starting at block 2.
    {
      auto &exitBlock = result_.blocks[2];
      exitBlock.span = span;
      exitBlock.isCleanup = false;
      exitBlock.statements.clear();
      // Expire view/borrow loans in reverse order before dropping owners.
      for (std::size_t i = result_.locals.size(); i > 1; --i) {
        const auto &entry = result_.locals[i - 1];
        const bool viewOrBorrow =
            entry.ownership == OwnershipKind::SharedBorrow ||
            entry.ownership == OwnershipKind::MutableBorrow ||
            (entry.viewKind != HirViewKind::None &&
             entry.ownership == OwnershipKind::Copy);
        if (viewOrBorrow)
          exitBlock.statements.push_back(
              {span, MirStorageDeadStatement{entry.id}});
      }
      std::vector<std::size_t> wholeDropLocals;
      for (const std::size_t idx : ownedLocals) {
        const auto &entry = result_.locals[idx];
        if (partiallyMovedLocals_.contains(entry.id.value)) {
          exitBlock.statements.push_back(
              {span, MirDeinitStatement{
                         rootPlace(entry.id, span, AccessMode::Write)}});
          if (entry.dropFlag)
            exitBlock.statements.push_back(
                {span, MirSetDropFlagStatement{*entry.dropFlag, false}});
        } else {
          wholeDropLocals.push_back(idx);
        }
      }
      MirBasicBlockId current = MirBasicBlockId{2};
      for (std::size_t i = 0; i < wholeDropLocals.size(); ++i) {
        const auto &entry = result_.locals[wholeDropLocals[i]];
        MirBasicBlockId next = addBlock(span, false);
        if (i + 1 == wholeDropLocals.size()) {
          result_.blocks[next.value].terminator = {
              span, MirReturnTerminator{}};
        }
        MirDropTerminator drop;
        drop.place = rootPlace(entry.id, span, AccessMode::Move);
        drop.flag = entry.dropFlag;
        drop.next = MirEdge{next, MirEdgeKind::Normal};
        drop.cleanup = MirEdge{MirBasicBlockId{1}, MirEdgeKind::Cleanup};
        result_.blocks[current.value].span = span;
        result_.blocks[current.value].isCleanup = false;
        if (current.value != 2)
          result_.blocks[current.value].statements.clear();
        result_.blocks[current.value].terminator = {span, std::move(drop)};
        current = next;
      }
      if (wholeDropLocals.empty())
        exitBlock.terminator = {span, MirReturnTerminator{}};
    }
    // Cleanup chain starting at block 1. Expire view/borrow loans before
    // deinitializing owners, matching normal exit block 2.
    {
      auto &cleanupEntry = result_.blocks[1];
      cleanupEntry.span = span;
      cleanupEntry.isCleanup = true;
      cleanupEntry.statements.clear();
      for (std::size_t i = result_.locals.size(); i > 1; --i) {
        const auto &entry = result_.locals[i - 1];
        const bool viewOrBorrow =
            entry.ownership == OwnershipKind::SharedBorrow ||
            entry.ownership == OwnershipKind::MutableBorrow ||
            (entry.viewKind != HirViewKind::None &&
             entry.ownership == OwnershipKind::Copy);
        if (viewOrBorrow)
          cleanupEntry.statements.push_back(
              {span, MirStorageDeadStatement{entry.id}});
      }
      MirBasicBlockId current = MirBasicBlockId{1};
      for (std::size_t i = 0; i < ownedLocals.size(); ++i) {
        const auto &entry = result_.locals[ownedLocals[i]];
        MirBasicBlockId next = addBlock(span, true);
        if (i + 1 == ownedLocals.size()) {
          result_.blocks[next.value].terminator = {
              span, MirUnreachableTerminator{}};
        }
        auto &block = result_.blocks[current.value];
        block.span = span;
        block.isCleanup = true;
        if (current.value != 1)
          block.statements.clear();
        block.statements.push_back(
            {span, MirDeinitStatement{
                       rootPlace(entry.id, span, AccessMode::Write)}});
        if (entry.dropFlag)
          block.statements.push_back(
              {span, MirSetDropFlagStatement{*entry.dropFlag, false}});
        block.terminator = {
            span, MirGotoTerminator{
                      MirEdge{next, MirEdgeKind::Cleanup}}};
        current = next;
      }
      if (ownedLocals.empty()) {
        result_.blocks[1].span = span;
        result_.blocks[1].isCleanup = true;
        result_.blocks[1].terminator = {span, MirUnreachableTerminator{}};
      }
    }
  }

  const HirModule &module_;
  const HirFunction &function_;
  const MirBuildContext &context_;
  MirFunction result_;
  std::unordered_map<std::uint32_t, MirLocalId> hirLocals_;
  std::unordered_map<std::uint32_t, BuilderValue> exprCache_;
  std::optional<MirBasicBlockId> current_;
  std::vector<LoopEntry> loopStack_;
  std::vector<std::vector<MirLocalId>> borrowScopes_;
  std::unordered_set<std::uint32_t> partiallyMovedLocals_;
  std::unordered_set<std::uint32_t> ownedMatchScrutinees_;
};

} // namespace

MirBuildResult buildMirFunction(const HirModule &module,
                                const HirFunction &function,
                                const MirBuildContext &context) {
  MirBuilder builder(module, function, context);
  return builder.run();
}

} // namespace zeno::stage0::semantic
