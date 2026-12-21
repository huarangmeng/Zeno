#include "ctfe.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <sstream>
#include <type_traits>
#include <utility>

namespace zeno::stage0::semantic {

bool CtfeValue::scalar() const {
  return !std::holds_alternative<CtfeAggregateValue>(payload);
}

std::optional<HirConstValue> CtfeValue::asHirConst() const {
  return std::visit(
      [](const auto &value) -> std::optional<HirConstValue> {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, CtfeAggregateValue>)
          return std::nullopt;
        else
          return HirConstValue{value};
      },
      payload);
}

CtfeValue makeCtfeValue(HirTypeId type, HirConstValue value) {
  return std::visit(
      [type](auto scalar) -> CtfeValue {
        return {type, CtfeValuePayload{std::move(scalar)}};
      },
      std::move(value));
}

namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

struct IntegerType {
  bool isSigned = false;
  unsigned bits = 0;
};

enum class SlotState { Dead, Uninitialized, Initialized, Moved };

struct Slot {
  HirTypeId type;
  SlotState state = SlotState::Uninitialized;
  std::optional<CtfeValue> value;
};

struct Frame {
  const MirFunction *function = nullptr;
  std::map<std::uint32_t, Slot> locals;
  std::map<std::uint32_t, bool> dropFlags;
};

class Engine {
public:
  Engine(const SemanticIrModule &module, CtfeOptions options)
      : module_(module), options_(options) {}

  CtfeResult evaluate(HirFunctionId function,
                      const std::vector<CtfeValue> &arguments) {
    const auto *mir = findFunction(function);
    if (!mir) {
      fail(CtfeDiagnosticCode::MissingFunction, module_.hir.span,
           "CTFE function " + std::to_string(function.value) +
               " has no MIR body");
      return finish(std::nullopt);
    }
    return finish(runFunction(*mir, arguments, mir->span));
  }

  CtfeResult evaluate(const MirFunction &function,
                      const std::vector<CtfeValue> &arguments) {
    return finish(runFunction(function, arguments, function.span));
  }

private:
  const SemanticIrModule &module_;
  CtfeOptions options_;
  std::size_t steps_ = 0;
  std::vector<CtfeDiagnostic> diagnostics_;
  std::vector<CtfeStackFrame> stack_;

  CtfeResult finish(std::optional<CtfeValue> value) {
    if (!diagnostics_.empty())
      value.reset();
    return {std::move(value), std::move(diagnostics_), steps_};
  }

  void fail(CtfeDiagnosticCode code, const SourceSpan &span,
            std::string message) {
    if (diagnostics_.empty())
      diagnostics_.push_back(
          {code, span, std::move(message), stack_});
  }

  bool tick(const SourceSpan &span) {
    if (steps_ >= options_.stepLimit) {
      fail(CtfeDiagnosticCode::StepLimitExceeded, span,
           "CTFE step limit of " + std::to_string(options_.stepLimit) +
               " was exceeded");
      return false;
    }
    ++steps_;
    return true;
  }

  const HirType *findType(HirTypeId id) const {
    const auto it = std::find_if(module_.hir.types.begin(),
                                 module_.hir.types.end(),
                                 [id](const HirType &type) {
                                   return type.id == id;
                                 });
    return it == module_.hir.types.end() ? nullptr : &*it;
  }

  const HirDeclaration *findDeclaration(HirDeclarationId id) const {
    const auto it = std::find_if(
        module_.hir.declarations.begin(), module_.hir.declarations.end(),
        [id](const HirDeclaration &declaration) {
          return declaration.id == id;
        });
    return it == module_.hir.declarations.end() ? nullptr : &*it;
  }

  const HirFunction *findHirFunction(HirFunctionId id) const {
    const auto it = std::find_if(module_.hir.functions.begin(),
                                 module_.hir.functions.end(),
                                 [id](const HirFunction &function) {
                                   return function.id == id;
                                 });
    return it == module_.hir.functions.end() ? nullptr : &*it;
  }

  const MirFunction *findFunction(HirFunctionId id) const {
    const auto it = std::find_if(module_.mir.functions.begin(),
                                 module_.mir.functions.end(),
                                 [id](const MirFunction &function) {
                                   return function.hirFunction == id;
                                 });
    return it == module_.mir.functions.end() ? nullptr : &*it;
  }

  const MirBasicBlock *findBlock(const MirFunction &function,
                                 MirBasicBlockId id) const {
    const auto it = std::find_if(
        function.blocks.begin(), function.blocks.end(),
        [id](const MirBasicBlock &block) { return block.id == id; });
    return it == function.blocks.end() ? nullptr : &*it;
  }

  std::optional<HirPrimitiveKind> primitive(HirTypeId id) const {
    const auto *type = findType(id);
    if (!type)
      return std::nullopt;
    const auto *value = std::get_if<HirPrimitiveType>(&type->payload);
    return value ? std::optional(value->kind) : std::nullopt;
  }

  std::optional<IntegerType> integerType(HirTypeId id) const {
    const auto kind = primitive(id);
    if (!kind)
      return std::nullopt;
    switch (*kind) {
    case HirPrimitiveKind::I8:
      return IntegerType{true, 8};
    case HirPrimitiveKind::I16:
      return IntegerType{true, 16};
    case HirPrimitiveKind::I32:
      return IntegerType{true, 32};
    case HirPrimitiveKind::I64:
      return IntegerType{true, 64};
    case HirPrimitiveKind::U8:
      return IntegerType{false, 8};
    case HirPrimitiveKind::U16:
      return IntegerType{false, 16};
    case HirPrimitiveKind::U32:
      return IntegerType{false, 32};
    case HirPrimitiveKind::U64:
      return IntegerType{false, 64};
    default:
      return std::nullopt;
    }
  }

  static std::int64_t signedMinimum(unsigned bits) {
    return bits == 64 ? std::numeric_limits<std::int64_t>::min()
                      : -(std::int64_t{1} << (bits - 1));
  }

  static std::int64_t signedMaximum(unsigned bits) {
    return bits == 64 ? std::numeric_limits<std::int64_t>::max()
                      : (std::int64_t{1} << (bits - 1)) - 1;
  }

  static std::uint64_t unsignedMaximum(unsigned bits) {
    return bits == 64 ? std::numeric_limits<std::uint64_t>::max()
                      : (std::uint64_t{1} << bits) - 1;
  }

  CtfeValue makeFloat(HirTypeId type, double value) const {
    if (primitive(type) == HirPrimitiveKind::F32)
      value = static_cast<double>(static_cast<float>(value));
    return {type, value};
  }

  bool validate(const CtfeValue &value, HirTypeId expected,
                const SourceSpan &span) {
    if (value.type != expected) {
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "CTFE value type " + std::to_string(value.type.value) +
               " does not match expected type " +
               std::to_string(expected.value));
      return false;
    }
    const auto *type = findType(expected);
    if (!type) {
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "CTFE value refers to missing HIR type " +
               std::to_string(expected.value));
      return false;
    }

    if (const auto *primitiveType =
            std::get_if<HirPrimitiveType>(&type->payload)) {
      bool valid = false;
      switch (primitiveType->kind) {
      case HirPrimitiveKind::Unit:
        valid = std::holds_alternative<HirUnitValue>(value.payload);
        break;
      case HirPrimitiveKind::Bool:
        valid = std::holds_alternative<bool>(value.payload);
        break;
      case HirPrimitiveKind::Char:
        valid = std::holds_alternative<char32_t>(value.payload);
        break;
      case HirPrimitiveKind::I8:
      case HirPrimitiveKind::I16:
      case HirPrimitiveKind::I32:
      case HirPrimitiveKind::I64:
        if (const auto *integer = std::get_if<std::int64_t>(&value.payload)) {
          const auto info = *integerType(expected);
          valid = *integer >= signedMinimum(info.bits) &&
                  *integer <= signedMaximum(info.bits);
        }
        break;
      case HirPrimitiveKind::U8:
      case HirPrimitiveKind::U16:
      case HirPrimitiveKind::U32:
      case HirPrimitiveKind::U64:
        if (const auto *integer = std::get_if<std::uint64_t>(&value.payload))
          valid = *integer <= unsignedMaximum(integerType(expected)->bits);
        break;
      case HirPrimitiveKind::F32:
      case HirPrimitiveKind::F64:
        valid = std::holds_alternative<double>(value.payload);
        break;
      case HirPrimitiveKind::String:
        valid = std::holds_alternative<std::string>(value.payload);
        break;
      case HirPrimitiveKind::I128:
      case HirPrimitiveKind::U128:
        fail(CtfeDiagnosticCode::UnsupportedOperation, span,
             "CTFE cannot represent 128-bit integers in HirConstValue");
        return false;
      case HirPrimitiveKind::Never:
        valid = false;
        break;
      }
      if (!valid)
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE scalar payload does not match its HIR primitive type");
      return valid;
    }

    const auto *aggregate = std::get_if<CtfeAggregateValue>(&value.payload);
    if (!aggregate) {
      if (std::holds_alternative<HirNullValue>(value.payload))
        return true;
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "CTFE aggregate type has a scalar payload");
      return false;
    }

    if (const auto *tuple = std::get_if<HirTupleType>(&type->payload)) {
      if (aggregate->kind != MirAggregateKind::Tuple ||
          aggregate->fields.size() != tuple->elements.size()) {
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE tuple payload has the wrong shape");
        return false;
      }
      for (std::size_t index = 0; index < aggregate->fields.size(); ++index)
        if (!validate(aggregate->fields[index], tuple->elements[index], span))
          return false;
      return true;
    }
    if (const auto *array = std::get_if<HirArrayType>(&type->payload)) {
      if (aggregate->kind != MirAggregateKind::Array ||
          aggregate->fields.size() != array->length) {
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE array payload has the wrong length");
        return false;
      }
      for (const auto &field : aggregate->fields)
        if (!validate(field, array->element, span))
          return false;
      return true;
    }
    if (const auto *named = std::get_if<HirNamedType>(&type->payload)) {
      if (aggregate->kind != MirAggregateKind::Struct &&
          aggregate->kind != MirAggregateKind::EnumVariant) {
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE named type requires a struct or enum payload");
        return false;
      }
      if (!aggregate->declaration ||
          *aggregate->declaration != named->declaration) {
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE aggregate declaration does not match its named HIR type");
        return false;
      }
      const auto *declaration = findDeclaration(named->declaration);
      if (!declaration) {
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE aggregate refers to a missing HIR declaration");
        return false;
      }
      if (const auto *structure =
              std::get_if<HirStructDeclaration>(&declaration->payload)) {
        if (aggregate->kind != MirAggregateKind::Struct ||
            aggregate->fields.size() != structure->fields.size()) {
          fail(CtfeDiagnosticCode::TypeMismatch, span,
               "CTFE struct payload has the wrong shape");
          return false;
        }
        for (std::size_t index = 0; index < aggregate->fields.size(); ++index)
          if (!validate(aggregate->fields[index],
                        structure->fields[index].type, span))
            return false;
        return true;
      }
      if (const auto *enumeration =
              std::get_if<HirEnumDeclaration>(&declaration->payload)) {
        if (aggregate->kind != MirAggregateKind::EnumVariant ||
            aggregate->variantIndex >= enumeration->variants.size()) {
          fail(CtfeDiagnosticCode::TypeMismatch, span,
               "CTFE enum payload selects an invalid variant");
          return false;
        }
        const auto &variant = enumeration->variants[aggregate->variantIndex];
        if (aggregate->discriminant != variant.discriminant ||
            aggregate->fields.size() != variant.fields.size()) {
          fail(CtfeDiagnosticCode::TypeMismatch, span,
               "CTFE enum payload has the wrong shape or discriminant");
          return false;
        }
        for (std::size_t index = 0; index < aggregate->fields.size(); ++index)
          if (!validate(aggregate->fields[index], variant.fields[index].type,
                        span))
            return false;
        return true;
      }
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "CTFE named aggregate does not name a struct or enum declaration");
      return false;
    }
    return true;
  }

  bool forbidden(const MirFunction &function, const SourceSpan &span) {
    const auto *hir = findHirFunction(function.hirFunction);
    if (!hir || !hir->isConst) {
      fail(CtfeDiagnosticCode::ForbiddenCall, span,
           "CTFE requires @Const on '" + function.name + "'");
      return true;
    }
    if (hir->isExtern || hir->isAsync || hir->abi != HirAbi::Zeno ||
        function.facts.effects.contains(Effect::Allocates) ||
        function.facts.trust != TrustLevel::Safe ||
        function.facts.effects.contains(Effect::ForeignCall) ||
        function.facts.effects.contains(Effect::UnsafeMemory) ||
        function.facts.effects.contains(Effect::MayBlock) ||
        function.facts.effects.contains(Effect::Async)) {
      fail(CtfeDiagnosticCode::ForbiddenCall, span,
           "CTFE cannot execute extern, allocating, async, blocking, trust, or unsafe "
           "function '" +
               function.name + "'");
      return true;
    }
    return false;
  }

  std::optional<CtfeValue>
  runFunction(const MirFunction &function,
              const std::vector<CtfeValue> &arguments,
              const SourceSpan &callSite) {
    if (stack_.size() >= options_.callDepthLimit) {
      fail(CtfeDiagnosticCode::RecursionLimitExceeded, callSite,
           "CTFE call depth limit of " +
               std::to_string(options_.callDepthLimit) + " was exceeded");
      return std::nullopt;
    }

    stack_.push_back(
        {function.hirFunction, function.name, callSite});
    struct StackGuard {
      std::vector<CtfeStackFrame> &stack;
      ~StackGuard() { stack.pop_back(); }
    } guard{stack_};

    if (forbidden(function, callSite))
      return std::nullopt;

    Frame frame;
    frame.function = &function;
    std::vector<const MirLocal *> parameters;
    for (const auto &local : function.locals) {
      if (!local.id.valid() || frame.locals.contains(local.id.value)) {
        fail(CtfeDiagnosticCode::InvalidControlFlow, local.span,
             "CTFE function has an invalid or duplicate MIR local");
        return std::nullopt;
      }
      frame.locals.emplace(local.id.value,
                           Slot{local.type, SlotState::Uninitialized,
                                std::nullopt});
      if (local.kind == MirLocalKind::Parameter)
        parameters.push_back(&local);
    }
    for (const auto &flag : function.dropFlags)
      frame.dropFlags[flag.id.value] = flag.initiallySet;

    if (parameters.size() != arguments.size()) {
      fail(CtfeDiagnosticCode::InvalidArgumentCount, callSite,
           "CTFE call to '" + function.name + "' expected " +
               std::to_string(parameters.size()) + " argument(s), got " +
               std::to_string(arguments.size()));
      return std::nullopt;
    }
    for (std::size_t index = 0; index < arguments.size(); ++index) {
      if (!validate(arguments[index], parameters[index]->type, callSite))
        return std::nullopt;
      auto &slot = frame.locals.at(parameters[index]->id.value);
      slot.state = SlotState::Initialized;
      slot.value = arguments[index];
    }

    MirBasicBlockId next = function.entry;
    while (diagnostics_.empty()) {
      const auto *block = findBlock(function, next);
      if (!block) {
        fail(CtfeDiagnosticCode::MissingBlock, function.span,
             "CTFE reached missing MIR block " +
                 std::to_string(next.value) + " in function '" +
                 function.name + "'");
        return std::nullopt;
      }
      for (const auto &statement : block->statements) {
        if (!tick(statement.span) || !executeStatement(frame, statement))
          return std::nullopt;
      }
      if (!tick(block->terminator.span))
        return std::nullopt;

      bool transferred = false;
      std::optional<CtfeValue> returned;
      std::visit(
          Overloaded{
              [&](const MirGotoTerminator &value) {
                next = value.target.target;
                transferred = true;
              },
              [&](const MirSwitchIntTerminator &value) {
                auto discriminant = readOperand(frame, value.discriminant,
                                                block->terminator.span);
                if (!discriminant)
                  return;
                next = value.otherwise.target;
                for (const auto &target : value.targets) {
                  if (equalsScalar(*discriminant, target.value,
                                   block->terminator.span)) {
                    next = target.target.target;
                    break;
                  }
                  if (!diagnostics_.empty())
                    return;
                }
                transferred = true;
              },
              [&](const MirCallTerminator &value) {
                const auto *callee =
                    std::get_if<MirFunctionOperand>(&value.callee);
                if (!callee) {
                  fail(CtfeDiagnosticCode::UnsupportedOperation,
                       block->terminator.span,
                       "CTFE supports only direct MIR function calls");
                  return;
                }
                const auto *target = findFunction(callee->function);
                if (!target) {
                  fail(CtfeDiagnosticCode::MissingFunction,
                       block->terminator.span,
                       "CTFE call target has no MIR body");
                  return;
                }
                std::vector<CtfeValue> arguments;
                arguments.reserve(value.arguments.size());
                for (const auto &argument : value.arguments) {
                  auto evaluated = readOperand(frame, argument,
                                               block->terminator.span);
                  if (!evaluated)
                    return;
                  arguments.push_back(std::move(*evaluated));
                }
                auto result = runFunction(*target, arguments,
                                          block->terminator.span);
                if (!result)
                  return;
                if (value.destination &&
                    !writePlace(frame, *value.destination, std::move(*result)))
                  return;
                next = value.next.target;
                transferred = true;
              },
              [&](const MirReturnTerminator &) {
                const auto it = std::find_if(
                    function.locals.begin(), function.locals.end(),
                    [](const MirLocal &local) {
                      return local.kind == MirLocalKind::Return;
                    });
                if (it != function.locals.end()) {
                  MirPlace place{block->terminator.span, it->id, {},
                                 AccessMode::Read};
                  returned = readPlace(frame, place, false);
                  return;
                }
                const auto *hir = findHirFunction(function.hirFunction);
                if (hir && primitive(hir->returnType) ==
                               HirPrimitiveKind::Unit) {
                  returned = CtfeValue{hir->returnType, HirUnitValue{}};
                  return;
                }
                fail(CtfeDiagnosticCode::InvalidControlFlow,
                     block->terminator.span,
                     "CTFE return has no return local");
              },
              [&](const MirDropTerminator &value) {
                bool shouldDrop = true;
                if (value.flag) {
                  const auto flag = frame.dropFlags.find(value.flag->value);
                  if (flag == frame.dropFlags.end()) {
                    fail(CtfeDiagnosticCode::InvalidControlFlow,
                         block->terminator.span,
                         "CTFE drop uses a missing drop flag");
                    return;
                  }
                  shouldDrop = flag->second;
                  flag->second = false;
                }
                if (shouldDrop) {
                  auto slot = frame.locals.find(value.place.local.value);
                  if (slot == frame.locals.end()) {
                    fail(CtfeDiagnosticCode::InvalidControlFlow,
                         block->terminator.span,
                         "CTFE drop uses a missing local");
                    return;
                  }
                  slot->second.state = SlotState::Dead;
                  slot->second.value.reset();
                }
                next = value.next.target;
                transferred = true;
              },
              [&](const MirPanicTerminator &value) {
                fail(CtfeDiagnosticCode::Panic, block->terminator.span,
                     "compile-time panic: " + value.message);
              },
              [&](const MirUnreachableTerminator &) {
                fail(CtfeDiagnosticCode::Unreachable,
                     block->terminator.span,
                     "CTFE reached an unreachable MIR terminator");
              }},
          block->terminator.payload);

      if (!diagnostics_.empty())
        return std::nullopt;
      if (returned)
        return returned;
      if (!transferred) {
        fail(CtfeDiagnosticCode::InvalidControlFlow,
             block->terminator.span,
             "CTFE terminator did not return or transfer control");
        return std::nullopt;
      }
    }
    return std::nullopt;
  }

  bool executeStatement(Frame &frame, const MirStatement &statement) {
    return std::visit(
        Overloaded{
            [&](const MirAssignStatement &value) {
              const auto expected = placeType(frame, value.destination);
              if (!expected)
                return false;
              auto evaluated = evalRvalue(frame, value.value, *expected,
                                          statement.span);
              return evaluated &&
                     writePlace(frame, value.destination,
                                std::move(*evaluated));
            },
            [&](const MirStorageLiveStatement &value) {
              const auto slot = frame.locals.find(value.local.value);
              if (slot == frame.locals.end()) {
                fail(CtfeDiagnosticCode::InvalidControlFlow, statement.span,
                     "CTFE storage-live uses a missing local");
                return false;
              }
              slot->second.state = SlotState::Uninitialized;
              slot->second.value.reset();
              return true;
            },
            [&](const MirStorageDeadStatement &value) {
              const auto slot = frame.locals.find(value.local.value);
              if (slot == frame.locals.end()) {
                fail(CtfeDiagnosticCode::InvalidControlFlow, statement.span,
                     "CTFE storage-dead uses a missing local");
                return false;
              }
              slot->second.state = SlotState::Dead;
              slot->second.value.reset();
              return true;
            },
            [&](const MirSetDropFlagStatement &value) {
              const auto flag = frame.dropFlags.find(value.flag.value);
              if (flag == frame.dropFlags.end()) {
                fail(CtfeDiagnosticCode::InvalidControlFlow, statement.span,
                     "CTFE set-drop-flag uses a missing flag");
                return false;
              }
              flag->second = value.value;
              return true;
            },
            [&](const MirDeinitStatement &value) {
              const auto slot = frame.locals.find(value.place.local.value);
              if (slot == frame.locals.end()) {
                fail(CtfeDiagnosticCode::InvalidControlFlow, statement.span,
                     "CTFE deinit uses a missing local");
                return false;
              }
              slot->second.state = SlotState::Uninitialized;
              slot->second.value.reset();
              return true;
            },
            [&](const MirSuspendStatement &) {
              fail(CtfeDiagnosticCode::UnsupportedOperation, statement.span,
                   "CTFE cannot evaluate an async suspension point");
              return false;
            }},
        statement.payload);
  }

  std::optional<HirTypeId> placeType(Frame &frame, const MirPlace &place) {
    const auto slot = frame.locals.find(place.local.value);
    if (slot == frame.locals.end()) {
      fail(CtfeDiagnosticCode::InvalidControlFlow, place.span,
           "CTFE place uses a missing local");
      return std::nullopt;
    }
    if (place.projections.empty())
      return slot->second.type;
    auto value = readPlace(frame, place, false);
    return value ? std::optional(value->type) : std::nullopt;
  }

  std::optional<CtfeValue> readOperand(Frame &frame,
                                       const MirOperand &operand,
                                       const SourceSpan &span) {
    return std::visit(
        Overloaded{
            [&](const MirCopyOperand &value) {
              return readPlace(frame, value.place, false);
            },
            [&](const MirMoveOperand &value) {
              return readPlace(frame, value.place, true);
            },
            [&](const MirConstantOperand &value)
                -> std::optional<CtfeValue> {
              auto result = makeCtfeValue(value.literal.type,
                                          value.literal.value);
              if (auto *number = std::get_if<double>(&result.payload);
                  number && primitive(result.type) == HirPrimitiveKind::F32)
                *number = static_cast<double>(static_cast<float>(*number));
              return validate(result, value.literal.type, value.literal.span)
                         ? std::optional(std::move(result))
                         : std::nullopt;
            },
            [&](const MirFunctionOperand &)
                -> std::optional<CtfeValue> {
              fail(CtfeDiagnosticCode::UnsupportedOperation, span,
                   "a function item is not a first-class CTFE value");
              return std::nullopt;
            }},
        operand);
  }

  std::optional<std::uint64_t> indexValue(Frame &frame, MirLocalId local,
                                          const SourceSpan &span) {
    MirPlace place{span, local, {}, AccessMode::Read};
    auto value = readPlace(frame, place, false);
    if (!value)
      return std::nullopt;
    if (const auto *number = std::get_if<std::uint64_t>(&value->payload))
      return *number;
    if (const auto *number = std::get_if<std::int64_t>(&value->payload)) {
      if (*number >= 0)
        return static_cast<std::uint64_t>(*number);
    }
    fail(CtfeDiagnosticCode::TypeMismatch, span,
         "CTFE index must be a non-negative integer");
    return std::nullopt;
  }

  CtfeValue *project(Frame &frame, CtfeValue &root,
                     const std::vector<MirProjection> &projections,
                     const SourceSpan &span) {
    CtfeValue *current = &root;
    for (const auto &projection : projections) {
      bool ok = true;
      std::visit(
          Overloaded{
              [&](const MirDerefProjection &) {
                fail(CtfeDiagnosticCode::UnsupportedOperation, span,
                     "CTFE does not support pointer/reference dereference");
                ok = false;
              },
              [&](const MirFieldProjection &field) {
                auto *aggregate =
                    std::get_if<CtfeAggregateValue>(&current->payload);
                if (!aggregate || field.index >= aggregate->fields.size()) {
                  fail(CtfeDiagnosticCode::IndexOutOfBounds, span,
                       "CTFE field projection is out of bounds");
                  ok = false;
                  return;
                }
                current = &aggregate->fields[field.index];
              },
              [&](const MirIndexProjection &index) {
                auto *aggregate =
                    std::get_if<CtfeAggregateValue>(&current->payload);
                auto resolved = indexValue(frame, index.index, span);
                if (!aggregate || !resolved ||
                    *resolved >= aggregate->fields.size()) {
                  if (diagnostics_.empty())
                    fail(CtfeDiagnosticCode::IndexOutOfBounds, span,
                         "CTFE array index is out of bounds");
                  ok = false;
                  return;
                }
                current = &aggregate->fields[*resolved];
              },
              [&](const MirConstantIndexProjection &index) {
                auto *aggregate =
                    std::get_if<CtfeAggregateValue>(&current->payload);
                if (!aggregate ||
                    aggregate->fields.size() < index.minimumLength) {
                  fail(CtfeDiagnosticCode::IndexOutOfBounds, span,
                       "CTFE constant index minimum length is not satisfied");
                  ok = false;
                  return;
                }
                const auto size =
                    static_cast<std::uint64_t>(aggregate->fields.size());
                if ((!index.fromEnd && index.offset >= size) ||
                    (index.fromEnd &&
                     (index.offset == 0 || index.offset > size))) {
                  fail(CtfeDiagnosticCode::IndexOutOfBounds, span,
                       "CTFE constant index is out of bounds");
                  ok = false;
                  return;
                }
                const auto selected =
                    index.fromEnd ? size - index.offset : index.offset;
                current = &aggregate->fields[selected];
              },
              [&](const MirDowncastProjection &downcast) {
                auto *aggregate =
                    std::get_if<CtfeAggregateValue>(&current->payload);
                if (!aggregate ||
                    aggregate->kind != MirAggregateKind::EnumVariant ||
                    aggregate->variantIndex != downcast.variantIndex ||
                    (aggregate->declaration &&
                     *aggregate->declaration != downcast.variant)) {
                  fail(CtfeDiagnosticCode::TypeMismatch, span,
                       "CTFE enum downcast selected the wrong variant");
                  ok = false;
                }
              }},
          projection);
      if (!ok)
        return nullptr;
    }
    return current;
  }

  std::optional<CtfeValue> readPlace(Frame &frame, const MirPlace &place,
                                     bool move) {
    const auto slot = frame.locals.find(place.local.value);
    if (slot == frame.locals.end()) {
      fail(CtfeDiagnosticCode::InvalidControlFlow, place.span,
           "CTFE place uses a missing local");
      return std::nullopt;
    }
    if (slot->second.state == SlotState::Moved) {
      fail(CtfeDiagnosticCode::UseAfterMove, place.span,
           "CTFE attempted to use a moved value");
      return std::nullopt;
    }
    if (slot->second.state != SlotState::Initialized ||
        !slot->second.value) {
      fail(CtfeDiagnosticCode::UninitializedValue, place.span,
           "CTFE attempted to read an uninitialized value");
      return std::nullopt;
    }
    auto *selected = project(frame, *slot->second.value, place.projections,
                             place.span);
    if (!selected)
      return std::nullopt;
    CtfeValue result = *selected;
    if (move) {
      slot->second.state = SlotState::Moved;
      slot->second.value.reset();
    }
    return result;
  }

  bool writePlace(Frame &frame, const MirPlace &place, CtfeValue value) {
    const auto slot = frame.locals.find(place.local.value);
    if (slot == frame.locals.end()) {
      fail(CtfeDiagnosticCode::InvalidControlFlow, place.span,
           "CTFE assignment uses a missing local");
      return false;
    }
    if (place.projections.empty()) {
      if (!validate(value, slot->second.type, place.span))
        return false;
      slot->second.state = SlotState::Initialized;
      slot->second.value = std::move(value);
      return true;
    }
    if (slot->second.state != SlotState::Initialized ||
        !slot->second.value) {
      fail(CtfeDiagnosticCode::UninitializedValue, place.span,
           "CTFE projected assignment requires an initialized aggregate");
      return false;
    }
    auto *selected = project(frame, *slot->second.value, place.projections,
                             place.span);
    if (!selected || !validate(value, selected->type, place.span))
      return false;
    *selected = std::move(value);
    return true;
  }

  std::optional<CtfeValue> evalRvalue(Frame &frame, const MirRvalue &rvalue,
                                      HirTypeId expected,
                                      const SourceSpan &span) {
    return std::visit(
        Overloaded{
            [&](const MirUseRvalue &value) {
              return readOperand(frame, value.operand, span);
            },
            [&](const MirUnaryRvalue &value) -> std::optional<CtfeValue> {
              auto operand = readOperand(frame, value.operand, span);
              return operand ? evalUnary(value.operation, *operand, span)
                             : std::nullopt;
            },
            [&](const MirBinaryRvalue &value) -> std::optional<CtfeValue> {
              auto left = readOperand(frame, value.left, span);
              if (!left)
                return std::nullopt;
              auto right = readOperand(frame, value.right, span);
              return right ? evalBinary(value.operation, *left, *right,
                                        expected, span)
                           : std::nullopt;
            },
            [&](const MirBorrowRvalue &) -> std::optional<CtfeValue> {
              fail(CtfeDiagnosticCode::UnsupportedOperation, span,
                   "CTFE does not support reference-valued MIR borrows");
              return std::nullopt;
            },
            [&](const MirAggregateRvalue &value)
                -> std::optional<CtfeValue> {
              if (value.kind == MirAggregateKind::Closure) {
                fail(CtfeDiagnosticCode::UnsupportedOperation, span,
                     "CTFE closure aggregates are not supported");
                return std::nullopt;
              }
              CtfeAggregateValue aggregate;
              aggregate.kind = value.kind;
              aggregate.declaration = value.declaration;
              for (const auto &field : value.fields) {
                auto evaluated = readOperand(frame, field, span);
                if (!evaluated)
                  return std::nullopt;
                aggregate.fields.push_back(std::move(*evaluated));
              }
              if (value.kind == MirAggregateKind::EnumVariant &&
                  value.declaration) {
                if (const auto *declaration =
                        findDeclaration(*value.declaration)) {
                  if (const auto *enumeration =
                          std::get_if<HirEnumDeclaration>(
                              &declaration->payload)) {
                    const auto matches = std::count_if(
                        enumeration->variants.begin(),
                        enumeration->variants.end(),
                        [&](const HirEnumVariantDeclaration &candidate) {
                          return candidate.fields.size() ==
                                 aggregate.fields.size();
                        });
                    const auto variant = std::find_if(
                        enumeration->variants.begin(),
                        enumeration->variants.end(),
                        [&](const HirEnumVariantDeclaration &candidate) {
                          return candidate.fields.size() ==
                                 aggregate.fields.size();
                        });
                    if (matches == 1 && variant != enumeration->variants.end()) {
                      aggregate.variantIndex = static_cast<std::uint32_t>(
                          variant - enumeration->variants.begin());
                      aggregate.discriminant = variant->discriminant;
                    } else if (matches != 1) {
                      fail(CtfeDiagnosticCode::UnsupportedOperation, span,
                           "MIR enum aggregate does not identify one unique "
                           "variant");
                      return std::nullopt;
                    }
                  }
                }
              }
              CtfeValue result{expected, std::move(aggregate)};
              return validate(result, expected, span)
                         ? std::optional(std::move(result))
                         : std::nullopt;
            },
            [&](const MirCastRvalue &value) -> std::optional<CtfeValue> {
              auto operand = readOperand(frame, value.operand, span);
              return operand ? evalCast(*operand, value.target, span)
                             : std::nullopt;
            },
            [&](const MirLenRvalue &value) -> std::optional<CtfeValue> {
              auto operand = readPlace(frame, value.place, false);
              if (!operand)
                return std::nullopt;
              const auto *aggregate =
                  std::get_if<CtfeAggregateValue>(&operand->payload);
              if (!aggregate ||
                  (aggregate->kind != MirAggregateKind::Array &&
                   aggregate->kind != MirAggregateKind::Tuple)) {
                fail(CtfeDiagnosticCode::TypeMismatch, span,
                     "CTFE len requires an array or tuple value");
                return std::nullopt;
              }
              return makeInteger(expected, aggregate->fields.size(), span);
            },
            [&](const MirDiscriminantRvalue &value)
                -> std::optional<CtfeValue> {
              auto operand = readPlace(frame, value.place, false);
              if (!operand)
                return std::nullopt;
              const auto *aggregate =
                  std::get_if<CtfeAggregateValue>(&operand->payload);
              if (!aggregate ||
                  aggregate->kind != MirAggregateKind::EnumVariant) {
                fail(CtfeDiagnosticCode::TypeMismatch, span,
                     "CTFE discriminant requires an enum value");
                return std::nullopt;
              }
              return makeInteger(expected, aggregate->discriminant, span);
            }},
        rvalue);
  }

  std::optional<CtfeValue> makeInteger(HirTypeId type,
                                       std::uint64_t value,
                                       const SourceSpan &span) {
    const auto info = integerType(type);
    if (!info) {
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "CTFE integer result requires an integer HIR type");
      return std::nullopt;
    }
    CtfeValue result = info->isSigned
                           ? CtfeValue{type, static_cast<std::int64_t>(value)}
                           : CtfeValue{type, value};
    return validate(result, type, span) ? std::optional(std::move(result))
                                        : std::nullopt;
  }

  std::optional<CtfeValue> evalUnary(HirUnaryOperator operation,
                                     const CtfeValue &operand,
                                     const SourceSpan &span) {
    if (operation == HirUnaryOperator::LogicalNot) {
      if (const auto *value = std::get_if<bool>(&operand.payload))
        return CtfeValue{operand.type, !*value};
    }
    const auto info = integerType(operand.type);
    if (operation == HirUnaryOperator::Negate) {
      if (const auto *value = std::get_if<std::int64_t>(&operand.payload)) {
        if (!info || !info->isSigned ||
            *value == signedMinimum(info->bits)) {
          fail(CtfeDiagnosticCode::Overflow, span,
               "integer negation overflow during CTFE");
          return std::nullopt;
        }
        return CtfeValue{operand.type, -*value};
      }
      if (const auto *value = std::get_if<double>(&operand.payload))
        return makeFloat(operand.type, -*value);
    }
    if (operation == HirUnaryOperator::BitwiseNot && info) {
      if (info->isSigned) {
        const auto value = std::get<std::int64_t>(operand.payload);
        if (info->bits == 64)
          return CtfeValue{operand.type, ~value};
        const auto mask = unsignedMaximum(info->bits);
        auto bits = (~static_cast<std::uint64_t>(value)) & mask;
        if (bits & (std::uint64_t{1} << (info->bits - 1)))
          bits |= ~mask;
        return CtfeValue{operand.type, static_cast<std::int64_t>(bits)};
      }
      return CtfeValue{operand.type,
                       (~std::get<std::uint64_t>(operand.payload)) &
                           unsignedMaximum(info->bits)};
    }
    fail(CtfeDiagnosticCode::UnsupportedOperation, span,
         "unsupported CTFE unary operation for operand type");
    return std::nullopt;
  }

  std::optional<CtfeValue> evalBinary(HirBinaryOperator operation,
                                      const CtfeValue &left,
                                      const CtfeValue &right,
                                      HirTypeId expected,
                                      const SourceSpan &span) {
    if (left.type != right.type) {
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "CTFE binary operands have different HIR types");
      return std::nullopt;
    }
    if (operation == HirBinaryOperator::Equal ||
        operation == HirBinaryOperator::NotEqual) {
      const bool equal = left == right;
      return CtfeValue{expected, operation == HirBinaryOperator::Equal
                                     ? equal
                                     : !equal};
    }
    if (operation == HirBinaryOperator::LogicalAnd ||
        operation == HirBinaryOperator::LogicalOr) {
      const auto *lhs = std::get_if<bool>(&left.payload);
      const auto *rhs = std::get_if<bool>(&right.payload);
      if (!lhs || !rhs) {
        fail(CtfeDiagnosticCode::TypeMismatch, span,
             "CTFE logical operation requires Bool operands");
        return std::nullopt;
      }
      return CtfeValue{expected,
                       operation == HirBinaryOperator::LogicalAnd
                           ? (*lhs && *rhs)
                           : (*lhs || *rhs)};
    }

    const auto comparison = operation == HirBinaryOperator::Less ||
                            operation == HirBinaryOperator::LessEqual ||
                            operation == HirBinaryOperator::Greater ||
                            operation == HirBinaryOperator::GreaterEqual;
    const auto info = integerType(left.type);
    if (info && info->isSigned) {
      const auto lhs = std::get<std::int64_t>(left.payload);
      const auto rhs = std::get<std::int64_t>(right.payload);
      if (comparison)
        return comparisonResult(operation, lhs, rhs, expected);
      return signedBinary(operation, lhs, rhs, *info, left.type, span);
    }
    if (info) {
      const auto lhs = std::get<std::uint64_t>(left.payload);
      const auto rhs = std::get<std::uint64_t>(right.payload);
      if (comparison)
        return comparisonResult(operation, lhs, rhs, expected);
      return unsignedBinary(operation, lhs, rhs, *info, left.type, span);
    }
    if (const auto *lhs = std::get_if<double>(&left.payload)) {
      const auto rhs = std::get<double>(right.payload);
      if (comparison)
        return comparisonResult(operation, *lhs, rhs, expected);
      double result = 0.0;
      switch (operation) {
      case HirBinaryOperator::Add:
        result = *lhs + rhs;
        break;
      case HirBinaryOperator::Subtract:
        result = *lhs - rhs;
        break;
      case HirBinaryOperator::Multiply:
        result = *lhs * rhs;
        break;
      case HirBinaryOperator::Divide:
        if (rhs == 0.0) {
          fail(CtfeDiagnosticCode::DivideByZero, span,
               "division by zero during CTFE");
          return std::nullopt;
        }
        result = *lhs / rhs;
        break;
      case HirBinaryOperator::Remainder:
        if (rhs == 0.0) {
          fail(CtfeDiagnosticCode::DivideByZero, span,
               "remainder by zero during CTFE");
          return std::nullopt;
        }
        result = std::fmod(*lhs, rhs);
        break;
      default:
        fail(CtfeDiagnosticCode::UnsupportedOperation, span,
             "unsupported floating-point CTFE operation");
        return std::nullopt;
      }
      return makeFloat(left.type, result);
    }
    if (comparison) {
      if (const auto *lhs = std::get_if<char32_t>(&left.payload))
        return comparisonResult(operation, *lhs,
                                std::get<char32_t>(right.payload), expected);
      if (const auto *lhs = std::get_if<std::string>(&left.payload))
        return comparisonResult(operation, *lhs,
                                std::get<std::string>(right.payload), expected);
    }
    fail(CtfeDiagnosticCode::UnsupportedOperation, span,
         "unsupported CTFE binary operation for operand type");
    return std::nullopt;
  }

  template <typename T>
  CtfeValue comparisonResult(HirBinaryOperator operation, const T &left,
                             const T &right, HirTypeId type) {
    bool result = false;
    switch (operation) {
    case HirBinaryOperator::Less:
      result = left < right;
      break;
    case HirBinaryOperator::LessEqual:
      result = left <= right;
      break;
    case HirBinaryOperator::Greater:
      result = left > right;
      break;
    case HirBinaryOperator::GreaterEqual:
      result = left >= right;
      break;
    default:
      break;
    }
    return {type, result};
  }

  std::optional<CtfeValue> signedBinary(HirBinaryOperator operation,
                                        std::int64_t left,
                                        std::int64_t right, IntegerType info,
                                        HirTypeId type,
                                        const SourceSpan &span) {
    if ((operation == HirBinaryOperator::Divide ||
         operation == HirBinaryOperator::Remainder) &&
        right == 0) {
      fail(CtfeDiagnosticCode::DivideByZero, span,
           operation == HirBinaryOperator::Divide
               ? "division by zero during CTFE"
               : "remainder by zero during CTFE");
      return std::nullopt;
    }
    if ((operation == HirBinaryOperator::Divide ||
         operation == HirBinaryOperator::Remainder) &&
        left == signedMinimum(info.bits) && right == -1) {
      fail(CtfeDiagnosticCode::Overflow, span,
           "signed division overflow during CTFE");
      return std::nullopt;
    }
    if (operation == HirBinaryOperator::ShiftLeft ||
        operation == HirBinaryOperator::ShiftRight) {
      if (right < 0 || static_cast<std::uint64_t>(right) >= info.bits) {
        fail(CtfeDiagnosticCode::InvalidShift, span,
             "CTFE shift amount is outside the integer width");
        return std::nullopt;
      }
      if (operation == HirBinaryOperator::ShiftRight)
        return CtfeValue{type, left >> right};
      const __int128 scale = static_cast<__int128>(1) << right;
      const __int128 result = static_cast<__int128>(left) * scale;
      if (result < signedMinimum(info.bits) ||
          result > signedMaximum(info.bits)) {
        fail(CtfeDiagnosticCode::Overflow, span,
             "integer shift overflow during CTFE");
        return std::nullopt;
      }
      return CtfeValue{type, static_cast<std::int64_t>(result)};
    }
    if (operation == HirBinaryOperator::BitAnd)
      return CtfeValue{type, left & right};
    if (operation == HirBinaryOperator::BitOr)
      return CtfeValue{type, left | right};
    if (operation == HirBinaryOperator::BitXor)
      return CtfeValue{type, left ^ right};

    __int128 result = 0;
    const bool wrapping =
        operation == HirBinaryOperator::AddWrapping ||
        operation == HirBinaryOperator::SubtractWrapping ||
        operation == HirBinaryOperator::MultiplyWrapping;
    switch (operation) {
    case HirBinaryOperator::Add:
    case HirBinaryOperator::AddWrapping:
      result = static_cast<__int128>(left) + right;
      break;
    case HirBinaryOperator::Subtract:
    case HirBinaryOperator::SubtractWrapping:
      result = static_cast<__int128>(left) - right;
      break;
    case HirBinaryOperator::Multiply:
    case HirBinaryOperator::MultiplyWrapping:
      result = static_cast<__int128>(left) * right;
      break;
    case HirBinaryOperator::Divide:
      result = left / right;
      break;
    case HirBinaryOperator::Remainder:
      result = left % right;
      break;
    default:
      fail(CtfeDiagnosticCode::UnsupportedOperation, span,
           "unsupported signed integer CTFE operation");
      return std::nullopt;
    }
    if (wrapping) {
      const unsigned __int128 raw = static_cast<unsigned __int128>(result);
      const unsigned __int128 mask =
          info.bits == 64
              ? ~static_cast<unsigned __int128>(0)
              : ((static_cast<unsigned __int128>(1) << info.bits) - 1);
      const unsigned __int128 low = raw & mask;
      const unsigned __int128 signBit =
          static_cast<unsigned __int128>(1) << (info.bits - 1);
      const unsigned __int128 extended =
          (low & signBit) ? (low | ~mask) : low;
      return CtfeValue{type, static_cast<std::int64_t>(extended)};
    }
    if (result < signedMinimum(info.bits) ||
        result > signedMaximum(info.bits)) {
      fail(CtfeDiagnosticCode::Overflow, span,
           "integer arithmetic overflow during CTFE");
      return std::nullopt;
    }
    return CtfeValue{type, static_cast<std::int64_t>(result)};
  }

  std::optional<CtfeValue> unsignedBinary(HirBinaryOperator operation,
                                          std::uint64_t left,
                                          std::uint64_t right,
                                          IntegerType info, HirTypeId type,
                                          const SourceSpan &span) {
    if ((operation == HirBinaryOperator::Divide ||
         operation == HirBinaryOperator::Remainder) &&
        right == 0) {
      fail(CtfeDiagnosticCode::DivideByZero, span,
           operation == HirBinaryOperator::Divide
               ? "division by zero during CTFE"
               : "remainder by zero during CTFE");
      return std::nullopt;
    }
    if (operation == HirBinaryOperator::ShiftLeft ||
        operation == HirBinaryOperator::ShiftRight) {
      if (right >= info.bits) {
        fail(CtfeDiagnosticCode::InvalidShift, span,
             "CTFE shift amount is outside the integer width");
        return std::nullopt;
      }
      if (operation == HirBinaryOperator::ShiftRight)
        return CtfeValue{type, left >> right};
      const unsigned __int128 result =
          static_cast<unsigned __int128>(left) << right;
      if (result > unsignedMaximum(info.bits)) {
        fail(CtfeDiagnosticCode::Overflow, span,
             "integer shift overflow during CTFE");
        return std::nullopt;
      }
      return CtfeValue{type, static_cast<std::uint64_t>(result)};
    }
    if (operation == HirBinaryOperator::BitAnd)
      return CtfeValue{type, left & right};
    if (operation == HirBinaryOperator::BitOr)
      return CtfeValue{type, left | right};
    if (operation == HirBinaryOperator::BitXor)
      return CtfeValue{type, left ^ right};

    unsigned __int128 result = 0;
    const bool wrapping =
        operation == HirBinaryOperator::AddWrapping ||
        operation == HirBinaryOperator::SubtractWrapping ||
        operation == HirBinaryOperator::MultiplyWrapping;
    switch (operation) {
    case HirBinaryOperator::Add:
      result = static_cast<unsigned __int128>(left) + right;
      break;
    case HirBinaryOperator::AddWrapping:
      result = static_cast<unsigned __int128>(left) + right;
      break;
    case HirBinaryOperator::Subtract:
      if (left < right) {
        fail(CtfeDiagnosticCode::Overflow, span,
             "unsigned integer subtraction overflow during CTFE");
        return std::nullopt;
      }
      result = left - right;
      break;
    case HirBinaryOperator::SubtractWrapping:
      result = (static_cast<unsigned __int128>(left) +
                (static_cast<unsigned __int128>(1) << info.bits)) -
               right;
      break;
    case HirBinaryOperator::Multiply:
      result = static_cast<unsigned __int128>(left) * right;
      break;
    case HirBinaryOperator::MultiplyWrapping:
      result = static_cast<unsigned __int128>(left) * right;
      break;
    case HirBinaryOperator::Divide:
      result = left / right;
      break;
    case HirBinaryOperator::Remainder:
      result = left % right;
      break;
    default:
      fail(CtfeDiagnosticCode::UnsupportedOperation, span,
           "unsupported unsigned integer CTFE operation");
      return std::nullopt;
    }
    if (wrapping) {
      const unsigned __int128 mask =
          info.bits == 64 ? ~static_cast<unsigned __int128>(0)
                          : ((static_cast<unsigned __int128>(1) << info.bits) - 1);
      return CtfeValue{type, static_cast<std::uint64_t>(result & mask)};
    }
    if (result > unsignedMaximum(info.bits)) {
      fail(CtfeDiagnosticCode::Overflow, span,
           "integer arithmetic overflow during CTFE");
      return std::nullopt;
    }
    return CtfeValue{type, static_cast<std::uint64_t>(result)};
  }

  std::optional<CtfeValue> evalCast(const CtfeValue &operand,
                                    HirTypeId target,
                                    const SourceSpan &span) {
    if (operand.type == target) {
      auto result = operand;
      result.type = target;
      return result;
    }
    const auto destination = integerType(target);
    if (destination) {
      __int128 signedValue = 0;
      unsigned __int128 unsignedValue = 0;
      bool sourceSigned = false;
      if (const auto *value = std::get_if<std::int64_t>(&operand.payload)) {
        signedValue = *value;
        sourceSigned = true;
      } else if (const auto *value =
                     std::get_if<std::uint64_t>(&operand.payload)) {
        unsignedValue = *value;
      } else if (const auto *value = std::get_if<double>(&operand.payload)) {
        if (!std::isfinite(*value) || std::trunc(*value) != *value) {
          fail(CtfeDiagnosticCode::Overflow, span,
               "non-integral or non-finite float cannot be cast to integer "
               "during CTFE");
          return std::nullopt;
        }
        const auto extended = static_cast<long double>(*value);
        if (destination->isSigned &&
            (extended < static_cast<long double>(
                            signedMinimum(destination->bits)) ||
             extended > static_cast<long double>(
                            signedMaximum(destination->bits)))) {
          fail(CtfeDiagnosticCode::Overflow, span,
               "float-to-integer cast overflow during CTFE");
          return std::nullopt;
        }
        if (!destination->isSigned &&
            (extended < 0.0L ||
             extended > static_cast<long double>(
                            unsignedMaximum(destination->bits)))) {
          fail(CtfeDiagnosticCode::Overflow, span,
               "float-to-integer cast overflow during CTFE");
          return std::nullopt;
        }
        return destination->isSigned
                   ? std::optional(CtfeValue{
                         target, static_cast<std::int64_t>(*value)})
                   : std::optional(CtfeValue{
                         target, static_cast<std::uint64_t>(*value)});
      } else {
        fail(CtfeDiagnosticCode::UnsupportedOperation, span,
             "unsupported CTFE cast source type");
        return std::nullopt;
      }

      if (destination->isSigned) {
        const __int128 value =
            sourceSigned ? signedValue : static_cast<__int128>(unsignedValue);
        if (value < signedMinimum(destination->bits) ||
            value > signedMaximum(destination->bits)) {
          fail(CtfeDiagnosticCode::Overflow, span,
               "integer cast overflow during CTFE");
          return std::nullopt;
        }
        return CtfeValue{target, static_cast<std::int64_t>(value)};
      }
      if (sourceSigned && signedValue < 0) {
        fail(CtfeDiagnosticCode::Overflow, span,
             "negative integer cannot be cast to unsigned during CTFE");
        return std::nullopt;
      }
      const unsigned __int128 value =
          sourceSigned ? static_cast<unsigned __int128>(signedValue)
                       : unsignedValue;
      if (value > unsignedMaximum(destination->bits)) {
        fail(CtfeDiagnosticCode::Overflow, span,
             "integer cast overflow during CTFE");
        return std::nullopt;
      }
      return CtfeValue{target, static_cast<std::uint64_t>(value)};
    }

    const auto targetPrimitive = primitive(target);
    if (targetPrimitive == HirPrimitiveKind::F32 ||
        targetPrimitive == HirPrimitiveKind::F64) {
      if (const auto *value = std::get_if<std::int64_t>(&operand.payload))
        return makeFloat(target, static_cast<double>(*value));
      if (const auto *value = std::get_if<std::uint64_t>(&operand.payload))
        return makeFloat(target, static_cast<double>(*value));
      if (const auto *value = std::get_if<double>(&operand.payload))
        return makeFloat(target, *value);
    }
    fail(CtfeDiagnosticCode::UnsupportedOperation, span,
         "unsupported CTFE cast between HIR types");
    return std::nullopt;
  }

  bool equalsScalar(const CtfeValue &left, const HirConstValue &right,
                    const SourceSpan &span) {
    const auto scalar = left.asHirConst();
    if (!scalar) {
      fail(CtfeDiagnosticCode::TypeMismatch, span,
           "MIR switch discriminant must be a scalar CTFE value");
      return false;
    }
    return *scalar == right;
  }
};

} // namespace

CtfeInterpreter::CtfeInterpreter(const SemanticIrModule &module,
                                 CtfeOptions options)
    : module_(module), options_(options) {}

CtfeResult CtfeInterpreter::evaluate(
    HirFunctionId function, const std::vector<CtfeValue> &arguments) const {
  return Engine(module_, options_).evaluate(function, arguments);
}

CtfeResult CtfeInterpreter::evaluate(
    const MirFunction &function,
    const std::vector<CtfeValue> &arguments) const {
  return Engine(module_, options_).evaluate(function, arguments);
}

CtfeResult evaluateCtfe(const SemanticIrModule &module,
                        HirFunctionId function,
                        const std::vector<CtfeValue> &arguments,
                        CtfeOptions options) {
  return CtfeInterpreter(module, options).evaluate(function, arguments);
}

} // namespace zeno::stage0::semantic
