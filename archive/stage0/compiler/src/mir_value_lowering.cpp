#include "mir_value_lowering.h"

#include <cstdint>
#include <optional>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

class MirValueLowerer {
public:
  MirValueLowerer(const HirModule &module, const MirValueResolvers &resolvers)
      : module_(module), resolvers_(resolvers) {}

  MirValueLoweringResult<MirPlace> lowerPlace(HirExpressionId expression,
                                               AccessMode access) {
    MirValueLoweringResult<MirPlace> result;
    result.value = place(expression, access);
    result.diagnostics = std::move(diagnostics_);
    if (!result.diagnostics.empty())
      result.value.reset();
    return result;
  }

  MirValueLoweringResult<MirRvalue>
  lowerRvalue(HirExpressionId expression) {
    MirValueLoweringResult<MirRvalue> result;
    const auto *node = require(expression);
    if (node != nullptr)
      result.value = rvalue(*node);
    result.diagnostics = std::move(diagnostics_);
    if (!result.diagnostics.empty())
      result.value.reset();
    return result;
  }

  MirValueLoweringResult<MirAssignStatement>
  lowerAssignment(HirExpressionId expression) {
    MirValueLoweringResult<MirAssignStatement> result;
    const auto *node = require(expression);
    if (node != nullptr) {
      const auto *assignment =
          std::get_if<HirAssignmentExpression>(&node->payload);
      if (assignment == nullptr) {
        diagnose(MirValueDiagnosticCode::Unsupported, *node,
                 "HIR expression is not an assignment");
      } else {
        const AccessMode destinationAccess =
            assignment->operation == HirAssignmentOperator::Assign
                ? AccessMode::Write
                : AccessMode::ReadWrite;
        const auto destination = place(assignment->target, destinationAccess);
        std::optional<MirRvalue> value;
        if (assignment->operation == HirAssignmentOperator::Assign) {
          const auto *source = require(assignment->value);
          if (source != nullptr)
            value = rvalue(*source);
        } else {
          const auto target = place(assignment->target, AccessMode::Read);
          const auto source = operand(assignment->value);
          const auto operation = binaryOperation(assignment->operation);
          if (target && source && operation) {
            value = MirBinaryRvalue{*operation, MirCopyOperand{*target},
                                    *source};
          }
        }
        if (destination && value)
          result.value = MirAssignStatement{*destination, *value};
      }
    }
    result.diagnostics = std::move(diagnostics_);
    if (!result.diagnostics.empty())
      result.value.reset();
    return result;
  }

  MirValueLoweringResult<MirCallTerminator>
  lowerCall(HirExpressionId expression, const MirCallSite &site) {
    MirValueLoweringResult<MirCallTerminator> result;
    const auto *node = require(expression);
    if (node != nullptr) {
      const auto *call = std::get_if<HirCallExpression>(&node->payload);
      if (call == nullptr) {
        diagnose(MirValueDiagnosticCode::InvalidCall, *node,
                 "HIR expression is not a call");
      } else {
        std::optional<MirOperand> callee = std::visit(
            [&](const auto &target) -> std::optional<MirOperand> {
              using Target = std::decay_t<decltype(target)>;
              if constexpr (std::is_same_v<Target, HirDirectCallTarget>) {
                return MirFunctionOperand{target.function,
                                          call->genericArguments};
              } else if constexpr (std::is_same_v<Target,
                                                  HirIndirectCallTarget>) {
                return operand(target.callee);
              } else if constexpr (std::is_same_v<
                                       Target, HirConstructorCallTarget>) {
                diagnose(MirValueDiagnosticCode::InvalidCall, *node,
                         "constructor calls lower to aggregate rvalues");
                return std::nullopt;
              } else {
                diagnose(MirValueDiagnosticCode::InvalidCall, *node,
                         "builtin call target has no MIR function operand");
                return std::nullopt;
              }
            },
            call->target);

        std::vector<MirOperand> arguments;
        arguments.reserve(call->arguments.size());
        bool valid = callee.has_value();
        for (const auto argument : call->arguments) {
          const auto lowered = operand(argument);
          if (lowered)
            arguments.push_back(*lowered);
          else
            valid = false;
        }

        auto destination = site.destination;
        if (destination)
          destination->access = AccessMode::Write;
        if (valid) {
          result.value = MirCallTerminator{
              *callee,
              std::move(arguments),
              std::move(destination),
              MirEdge{site.next, MirEdgeKind::Normal},
              site.cleanup
                  ? std::optional<MirEdge>(
                        MirEdge{*site.cleanup, MirEdgeKind::Cleanup})
                  : std::nullopt};
        }
      }
    }
    result.diagnostics = std::move(diagnostics_);
    if (!result.diagnostics.empty())
      result.value.reset();
    return result;
  }

private:
  class ActiveGuard {
  public:
    ActiveGuard(std::unordered_set<std::uint32_t> &active,
                std::uint32_t expression)
        : active_(active), expression_(expression),
          entered_(active_.insert(expression_).second) {}
    ~ActiveGuard() {
      if (entered_)
        active_.erase(expression_);
    }
    [[nodiscard]] bool entered() const { return entered_; }

  private:
    std::unordered_set<std::uint32_t> &active_;
    std::uint32_t expression_;
    bool entered_;
  };

  const HirExpression *require(HirExpressionId expression) {
    const auto *node = module_.find(expression);
    if (node == nullptr) {
      diagnostics_.push_back(
          {MirValueDiagnosticCode::MissingExpression, expression, {},
           "HIR module does not contain the requested expression"});
    }
    return node;
  }

  void diagnose(MirValueDiagnosticCode code, const HirExpression &expression,
                std::string message) {
    diagnostics_.push_back(
        {code, expression.id, expression.span, std::move(message)});
  }

  std::optional<MirLocalId> local(const HirExpression &expression,
                                  std::uint32_t hirLocal) {
    if (!resolvers_.local) {
      diagnose(MirValueDiagnosticCode::MissingResolver, expression,
               "MIR local resolver is not installed");
      return std::nullopt;
    }
    const auto resolved = resolvers_.local(hirLocal);
    if (!resolved || !resolved->valid()) {
      diagnose(MirValueDiagnosticCode::UnresolvedLocal, expression,
               "HIR local has no MIR storage");
      return std::nullopt;
    }
    return resolved;
  }

  std::optional<MirLocalId> temporary(const HirExpression &expression) {
    if (!resolvers_.temporary) {
      diagnose(MirValueDiagnosticCode::MissingResolver, expression,
               "MIR temporary resolver is not installed");
      return std::nullopt;
    }
    const auto resolved = resolvers_.temporary(expression.id, expression.type);
    if (!resolved || !resolved->valid()) {
      diagnose(MirValueDiagnosticCode::UnresolvedTemporary, expression,
               "scheduled HIR value has no MIR temporary storage");
      return std::nullopt;
    }
    return resolved;
  }

  static AccessMode operandAccess(const HirExpression &expression) {
    return expression.access == AccessMode::Move ? AccessMode::Move
                                                 : AccessMode::Read;
  }

  static MirOperand placeOperand(MirPlace value, AccessMode access) {
    if (access == AccessMode::Move)
      return MirMoveOperand{std::move(value)};
    return MirCopyOperand{std::move(value)};
  }

  std::optional<MirOperand> operand(HirExpressionId expression) {
    const auto *node = require(expression);
    if (node == nullptr)
      return std::nullopt;
    ActiveGuard guard(active_, expression.value);
    if (!guard.entered()) {
      diagnose(MirValueDiagnosticCode::InvalidPlace, *node,
               "HIR value dependency contains a cycle");
      return std::nullopt;
    }

    if (const auto *literal =
            std::get_if<HirLiteralExpression>(&node->payload)) {
      return MirConstantOperand{literal->literal};
    }
    if (const auto *value = std::get_if<HirLocalExpression>(&node->payload)) {
      const auto resolved = local(*node, value->local);
      if (!resolved)
        return std::nullopt;
      return placeOperand(
          MirPlace{node->span, *resolved, {}, operandAccess(*node)},
          operandAccess(*node));
    }
    if (const auto *declaration =
            std::get_if<HirDeclarationExpression>(&node->payload)) {
      if (!resolvers_.function) {
        diagnose(MirValueDiagnosticCode::MissingResolver, *node,
                 "MIR function resolver is not installed");
        return std::nullopt;
      }
      const auto function = resolvers_.function(declaration->declaration);
      if (!function || !function->valid()) {
        diagnose(MirValueDiagnosticCode::InvalidCall, *node,
                 "HIR declaration is not a MIR function value");
        return std::nullopt;
      }
      return MirFunctionOperand{*function, declaration->arguments};
    }
    if (std::holds_alternative<HirFieldExpression>(node->payload) ||
        std::holds_alternative<HirIndexExpression>(node->payload) ||
        (std::holds_alternative<HirUnaryExpression>(node->payload) &&
         std::get<HirUnaryExpression>(node->payload).operation ==
             HirUnaryOperator::Dereference)) {
      const auto lowered = placeBody(*node, operandAccess(*node));
      if (!lowered)
        return std::nullopt;
      return placeOperand(*lowered, operandAccess(*node));
    }

    const auto storage = temporary(*node);
    if (!storage)
      return std::nullopt;
    return placeOperand(MirPlace{node->span, *storage, {}, operandAccess(*node)},
                        operandAccess(*node));
  }

  std::optional<MirLocalId> indexLocal(HirExpressionId expression) {
    const auto *node = require(expression);
    if (node == nullptr)
      return std::nullopt;
    if (const auto *value = std::get_if<HirLocalExpression>(&node->payload))
      return local(*node, value->local);
    return temporary(*node);
  }

  std::optional<MirConstantIndexProjection>
  constantIndex(const HirExpression &expression) {
    const auto *literal =
        std::get_if<HirLiteralExpression>(&expression.payload);
    if (literal == nullptr)
      return std::nullopt;
    if (const auto *value = std::get_if<std::uint64_t>(&literal->literal.value))
      return MirConstantIndexProjection{*value, *value + 1, false};
    if (const auto *value = std::get_if<std::int64_t>(&literal->literal.value);
        value != nullptr && *value >= 0) {
      const auto index = static_cast<std::uint64_t>(*value);
      return MirConstantIndexProjection{index, index + 1, false};
    }
    return std::nullopt;
  }

  std::optional<MirPlace> place(HirExpressionId expression,
                                AccessMode access) {
    const auto *node = require(expression);
    if (node == nullptr)
      return std::nullopt;
    ActiveGuard guard(active_, expression.value);
    if (!guard.entered()) {
      diagnose(MirValueDiagnosticCode::InvalidPlace, *node,
               "HIR place dependency contains a cycle");
      return std::nullopt;
    }
    return placeBody(*node, access);
  }

  std::optional<MirPlace> placeBody(const HirExpression &node,
                                    AccessMode access) {
    if (const auto *value = std::get_if<HirLocalExpression>(&node.payload)) {
      const auto resolved = local(node, value->local);
      if (!resolved)
        return std::nullopt;
      return MirPlace{node.span, *resolved, {}, access};
    }
    if (const auto *field = std::get_if<HirFieldExpression>(&node.payload)) {
      auto base = place(field->base, access);
      if (!base)
        return std::nullopt;
      base->span = node.span;
      base->access = access;
      base->projections.push_back(
          MirFieldProjection{field->declarationIndex, node.type});
      return base;
    }
    if (const auto *index = std::get_if<HirIndexExpression>(&node.payload)) {
      auto base = place(index->base, access);
      const auto *indexExpression = require(index->index);
      if (!base || indexExpression == nullptr)
        return std::nullopt;
      base->span = node.span;
      base->access = access;
      if (const auto constant = constantIndex(*indexExpression)) {
        base->projections.push_back(*constant);
      } else {
        const auto storage = indexLocal(index->index);
        if (!storage)
          return std::nullopt;
        base->projections.push_back(MirIndexProjection{*storage});
      }
      return base;
    }
    if (const auto *unary = std::get_if<HirUnaryExpression>(&node.payload);
        unary != nullptr &&
        unary->operation == HirUnaryOperator::Dereference) {
      auto base = place(unary->operand, access);
      if (!base)
        return std::nullopt;
      base->span = node.span;
      base->access = access;
      base->projections.push_back(MirDerefProjection{});
      return base;
    }

    diagnose(MirValueDiagnosticCode::InvalidPlace, node,
             "HIR expression cannot be used as a MIR place");
    return std::nullopt;
  }

  std::optional<MirRvalue> rvalue(const HirExpression &node) {
    if (std::holds_alternative<HirLiteralExpression>(node.payload) ||
        std::holds_alternative<HirLocalExpression>(node.payload) ||
        std::holds_alternative<HirDeclarationExpression>(node.payload) ||
        std::holds_alternative<HirFieldExpression>(node.payload) ||
        std::holds_alternative<HirIndexExpression>(node.payload)) {
      const auto value = operand(node.id);
      return value ? std::optional<MirRvalue>(MirUseRvalue{*value})
                   : std::nullopt;
    }
    if (const auto *unary = std::get_if<HirUnaryExpression>(&node.payload)) {
      if (unary->operation == HirUnaryOperator::Dereference) {
        const auto value = placeBody(node, operandAccess(node));
        return value ? std::optional<MirRvalue>(
                           MirUseRvalue{placeOperand(*value,
                                                   operandAccess(node))})
                     : std::nullopt;
      }
      const auto value = operand(unary->operand);
      return value ? std::optional<MirRvalue>(
                         MirUnaryRvalue{unary->operation, *value})
                   : std::nullopt;
    }
    if (const auto *binary = std::get_if<HirBinaryExpression>(&node.payload)) {
      const auto left = operand(binary->left);
      const auto right = operand(binary->right);
      return left && right
                 ? std::optional<MirRvalue>(MirBinaryRvalue{
                       binary->operation, *left, *right})
                 : std::nullopt;
    }
    if (const auto *tuple = std::get_if<HirTupleExpression>(&node.payload)) {
      std::vector<MirOperand> fields;
      fields.reserve(tuple->elements.size());
      bool valid = true;
      for (const auto element : tuple->elements) {
        const auto value = operand(element);
        if (value)
          fields.push_back(*value);
        else
          valid = false;
      }
      return valid ? std::optional<MirRvalue>(MirAggregateRvalue{
                         MirAggregateKind::Tuple, std::nullopt, {},
                         std::move(fields)})
                   : std::nullopt;
    }
    if (const auto *borrow = std::get_if<HirBorrowExpression>(&node.payload)) {
      const auto value = place(borrow->value, borrow->access);
      return value ? std::optional<MirRvalue>(
                         MirBorrowRvalue{borrow->access, *value})
                   : std::nullopt;
    }
    if (const auto *cast = std::get_if<HirCastExpression>(&node.payload)) {
      const auto value = operand(cast->value);
      return value
                 ? std::optional<MirRvalue>(MirCastRvalue{*value, cast->target})
                 : std::nullopt;
    }
    if (const auto *call = std::get_if<HirCallExpression>(&node.payload)) {
      const auto *constructor =
          std::get_if<HirConstructorCallTarget>(&call->target);
      if (constructor == nullptr) {
        diagnose(MirValueDiagnosticCode::InvalidCall, node,
                 "non-constructor calls lower to MIR call terminators");
        return std::nullopt;
      }
      if (!resolvers_.aggregateKind) {
        diagnose(MirValueDiagnosticCode::MissingResolver, node,
                 "MIR aggregate kind resolver is not installed");
        return std::nullopt;
      }
      const auto kind = resolvers_.aggregateKind(constructor->declaration);
      if (!kind) {
        diagnose(MirValueDiagnosticCode::InvalidCall, node,
                 "constructor declaration has no MIR aggregate kind");
        return std::nullopt;
      }
      std::vector<MirOperand> fields;
      fields.reserve(call->arguments.size());
      bool valid = true;
      for (const auto argument : call->arguments) {
        const auto value = operand(argument);
        if (value)
          fields.push_back(*value);
        else
          valid = false;
      }

      std::optional<MirEnumVariantIdentity> enumVariant;
      if (*kind == MirAggregateKind::EnumVariant) {
        const auto *declaration = module_.find(constructor->declaration);
        const auto *enumeration =
            declaration == nullptr
                ? nullptr
                : std::get_if<HirEnumDeclaration>(&declaration->payload);
        if (!constructor->enumVariantIndex || enumeration == nullptr ||
            *constructor->enumVariantIndex >= enumeration->variants.size()) {
          diagnose(MirValueDiagnosticCode::InvalidCall, node,
                   "enum constructor has no valid structured variant identity");
          valid = false;
        } else {
          const auto &variant =
              enumeration->variants[*constructor->enumVariantIndex];
          if (variant.fields.size() != fields.size()) {
            diagnose(MirValueDiagnosticCode::InvalidCall, node,
                     "enum constructor payload disagrees with its variant");
            valid = false;
          } else {
            enumVariant = MirEnumVariantIdentity{
                *constructor->enumVariantIndex, variant.discriminant};
          }
        }
      } else if (constructor->enumVariantIndex) {
        diagnose(MirValueDiagnosticCode::InvalidCall, node,
                 "non-enum constructor carries an enum variant identity");
        valid = false;
      }
      return valid ? std::optional<MirRvalue>(MirAggregateRvalue{
                         *kind, constructor->declaration,
                         call->genericArguments, std::move(fields),
                         enumVariant})
                   : std::nullopt;
    }
    if (std::holds_alternative<HirAssignmentExpression>(node.payload)) {
      diagnose(MirValueDiagnosticCode::Unsupported, node,
               "assignment requires lowerMirAssignment");
      return std::nullopt;
    }

    diagnose(MirValueDiagnosticCode::Unsupported, node,
             "HIR expression has no MIR rvalue lowering");
    return std::nullopt;
  }

  static std::optional<HirBinaryOperator>
  binaryOperation(HirAssignmentOperator operation) {
    switch (operation) {
    case HirAssignmentOperator::Assign:
      return std::nullopt;
    case HirAssignmentOperator::Add:
      return HirBinaryOperator::Add;
    case HirAssignmentOperator::Subtract:
      return HirBinaryOperator::Subtract;
    case HirAssignmentOperator::Multiply:
      return HirBinaryOperator::Multiply;
    case HirAssignmentOperator::Divide:
      return HirBinaryOperator::Divide;
    case HirAssignmentOperator::Remainder:
      return HirBinaryOperator::Remainder;
    case HirAssignmentOperator::BitAnd:
      return HirBinaryOperator::BitAnd;
    case HirAssignmentOperator::BitOr:
      return HirBinaryOperator::BitOr;
    case HirAssignmentOperator::BitXor:
      return HirBinaryOperator::BitXor;
    case HirAssignmentOperator::ShiftLeft:
      return HirBinaryOperator::ShiftLeft;
    case HirAssignmentOperator::ShiftRight:
      return HirBinaryOperator::ShiftRight;
    case HirAssignmentOperator::AddWrapping:
      return HirBinaryOperator::AddWrapping;
    case HirAssignmentOperator::SubtractWrapping:
      return HirBinaryOperator::SubtractWrapping;
    case HirAssignmentOperator::MultiplyWrapping:
      return HirBinaryOperator::MultiplyWrapping;
    }
    return std::nullopt;
  }

  const HirModule &module_;
  const MirValueResolvers &resolvers_;
  std::unordered_set<std::uint32_t> active_;
  std::vector<MirValueDiagnostic> diagnostics_;
};

} // namespace

MirValueLoweringResult<MirPlace>
lowerMirPlace(const HirModule &module, HirExpressionId expression,
              AccessMode access, const MirValueResolvers &resolvers) {
  return MirValueLowerer(module, resolvers).lowerPlace(expression, access);
}

MirValueLoweringResult<MirRvalue>
lowerMirRvalue(const HirModule &module, HirExpressionId expression,
               const MirValueResolvers &resolvers) {
  return MirValueLowerer(module, resolvers).lowerRvalue(expression);
}

MirValueLoweringResult<MirAssignStatement>
lowerMirAssignment(const HirModule &module, HirExpressionId expression,
                   const MirValueResolvers &resolvers) {
  return MirValueLowerer(module, resolvers).lowerAssignment(expression);
}

MirValueLoweringResult<MirCallTerminator>
lowerMirCallTerminator(const HirModule &module, HirExpressionId expression,
                       const MirCallSite &site,
                       const MirValueResolvers &resolvers) {
  return MirValueLowerer(module, resolvers).lowerCall(expression, site);
}

} // namespace zeno::stage0::semantic
