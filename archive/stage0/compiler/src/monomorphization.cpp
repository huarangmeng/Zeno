#include "monomorphization.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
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

template <typename T, typename Id>
const T *findById(const std::vector<T> &values, Id id) {
  const auto found =
      std::find_if(values.begin(), values.end(),
                   [id](const T &value) { return value.id.value == id.value; });
  return found == values.end() ? nullptr : &*found;
}

const HirDeclaration *findDeclaration(const SemanticIrModule &module,
                                      HirDeclarationId id) {
  return findById(module.hir.declarations, id);
}

const HirType *findType(const SemanticIrModule &module, HirTypeId id) {
  return findById(module.hir.types, id);
}

const HirPattern *findPattern(const SemanticIrModule &module, HirPatternId id) {
  return findById(module.hir.patterns, id);
}

const HirExpression *findExpression(const SemanticIrModule &module,
                                    HirExpressionId id) {
  return findById(module.hir.expressions, id);
}

const HirBody *findBody(const SemanticIrModule &module, HirBodyId id) {
  return findById(module.hir.bodies, id);
}

const HirFunction *findFunction(const SemanticIrModule &module,
                                HirFunctionId id) {
  return findById(module.hir.functions, id);
}

const MirFunction *findMirFunction(const SemanticIrModule &module,
                                   HirFunctionId id) {
  const auto found =
      std::find_if(module.mir.functions.begin(), module.mir.functions.end(),
                   [id](const MirFunction &function) {
                     return function.hirFunction.value == id.value;
                   });
  return found == module.mir.functions.end() ? nullptr : &*found;
}

const std::vector<HirGenericParameter> *
genericParameters(const HirDeclaration &declaration) {
  return std::visit(
      Overloaded{[](const HirStructDeclaration &value)
                     -> const std::vector<HirGenericParameter> * {
                   return &value.genericParameters;
                 },
                 [](const HirEnumDeclaration &value)
                     -> const std::vector<HirGenericParameter> * {
                   return &value.genericParameters;
                 },
                 [](const HirTypeAliasDeclaration &value)
                     -> const std::vector<HirGenericParameter> * {
                   return &value.genericParameters;
                 },
                 [](const auto &) -> const std::vector<HirGenericParameter> * {
                   return nullptr;
                 }},
      declaration.payload);
}

std::string escape(std::string_view value) {
  std::ostringstream out;
  out << value.size() << ':' << value;
  return out.str();
}

std::string constKey(const HirConstValue &value) {
  return std::visit(
      Overloaded{
          [](const HirUnitValue &) { return std::string("unit"); },
          [](const HirNullValue &) { return std::string("null"); },
          [](bool item) { return std::string(item ? "bool:1" : "bool:0"); },
          [](std::int64_t item) { return "i:" + std::to_string(item); },
          [](std::uint64_t item) { return "u:" + std::to_string(item); },
          [](double item) {
            std::ostringstream out;
            out << "f:" << std::hex << std::bit_cast<std::uint64_t>(item);
            return out.str();
          },
          [](char32_t item) {
            return "c:" + std::to_string(static_cast<std::uint32_t>(item));
          },
          [](const std::string &item) { return "s:" + escape(item); }},
      value);
}

class Canonicalizer {
public:
  explicit Canonicalizer(const SemanticIrModule &module) : module_(module) {}

  std::string type(HirTypeId id) {
    if (const auto found = typeCache_.find(id.value); found != typeCache_.end())
      return found->second;
    if (!activeTypes_.insert(id.value).second)
      return "cycle:" + std::to_string(id.value);
    const auto *node = findType(module_, id);
    if (node == nullptr) {
      activeTypes_.erase(id.value);
      return "dangling:" + std::to_string(id.value);
    }
    const auto result = std::visit(
        Overloaded{
            [](const HirPrimitiveType &value) {
              return "p:" +
                     std::to_string(static_cast<std::uint32_t>(value.kind));
            },
            [&](const HirNamedType &value) {
              std::string result = "n:" + declaration(value.declaration) + "[";
              for (const auto &argument : value.arguments)
                result += generic(argument) + ";";
              return result + "]";
            },
            [&](const HirTupleType &value) {
              std::string result = "tuple[";
              for (const auto element : value.elements)
                result += type(element) + ";";
              return result + "]";
            },
            [&](const HirArrayType &value) {
              return "array[" + type(value.element) + ";" +
                     std::to_string(value.length) + "]";
            },
            [&](const HirSliceType &value) {
              return "slice[" + type(value.element) + "]";
            },
            [&](const HirReferenceType &value) {
              return "ref:" +
                     std::to_string(static_cast<std::uint32_t>(value.access)) +
                     "[" + type(value.referent) + "]";
            },
            [&](const HirFunctionType &value) {
              std::string result = value.variadic ? "variadic[" : "fun[";
              for (const auto parameter : value.parameters)
                result += type(parameter) + ";";
              return result + "]->" + type(value.result);
            },
            [](const HirInferredType &value) {
              return "var:" + std::to_string(value.variable);
            }},
        node->payload);
    activeTypes_.erase(id.value);
    typeCache_.emplace(id.value, result);
    return result;
  }

  std::string generic(const HirGenericArgument &argument) {
    return std::visit(
        Overloaded{[&](const HirTypeGenericArgument &value) {
                     return "t{" + type(value.type) + "}";
                   },
                   [&](const HirConstGenericArgument &value) {
                     return "k{" + type(value.type) + ";" +
                            constKey(value.value) + "}";
                   },
                   [](const HirLifetimeGenericArgument &value) {
                     return "l{" +
                            std::to_string(
                                static_cast<std::uint32_t>(value.kind)) +
                            ";" + std::to_string(value.binder) + "}";
                   }},
        argument);
  }

  std::string declaration(HirDeclarationId id) const {
    const auto *node = findDeclaration(module_, id);
    if (node == nullptr)
      return "dangling:" + std::to_string(id.value);
    return escape(node->name) + "#" + std::to_string(id.value);
  }

private:
  const SemanticIrModule &module_;
  std::unordered_map<std::uint32_t, std::string> typeCache_;
  std::unordered_set<std::uint32_t> activeTypes_;
};

std::string functionKey(const SemanticIrModule &module, HirFunctionId function,
                        const std::vector<HirGenericArgument> &arguments,
                        const std::optional<MonomorphizationMethodOwner>
                            &methodOwner = std::nullopt) {
  Canonicalizer canonical(module);
  std::string result = "fun:";
  for (const auto &segment : module.hir.path.segments)
    result += escape(segment) + "/";
  const auto *node = findFunction(module, function);
  result += node == nullptr ? "dangling" : escape(node->name);
  result += "#" + std::to_string(function.value) + "[";
  for (const auto &argument : arguments)
    result += canonical.generic(argument) + ";";
  result += "]";
  if (methodOwner) {
    result += "@owner{" + canonical.declaration(methodOwner->declaration) + "[";
    for (const auto &argument : methodOwner->genericArguments)
      result += canonical.generic(argument) + ";";
    result +=
        "];receiver:" + std::to_string(methodOwner->receiverParameter) + "}";
  }
  return result;
}

std::string declarationKey(const SemanticIrModule &module,
                           HirDeclarationId declaration,
                           const std::vector<HirGenericArgument> &arguments) {
  Canonicalizer canonical(module);
  std::string result = "decl:" + canonical.declaration(declaration) + "[";
  for (const auto &argument : arguments)
    result += canonical.generic(argument) + ";";
  return result + "]";
}

std::string shortHash(std::string_view value) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char character : value) {
    hash ^= character;
    hash *= 1099511628211ULL;
  }
  std::ostringstream out;
  out << std::hex << std::setfill('0') << std::setw(16) << hash;
  return out.str();
}

template <typename Id, typename T>
std::uint32_t nextId(const std::vector<T> &values) {
  std::uint32_t next = 0;
  for (const auto &value : values)
    if (value.id.valid())
      next = std::max(next, value.id.value + 1);
  return next;
}

struct StackFrame {
  enum class Kind : std::uint8_t { Function, Declaration };
  Kind kind = Kind::Function;
  std::uint32_t source = 0;
  std::string key;
};

struct WorkItem {
  StackFrame::Kind kind = StackFrame::Kind::Function;
  std::string key;
  std::uint32_t source = 0;
  std::uint32_t generated = 0;
  std::vector<HirGenericArgument> arguments;
  std::vector<StackFrame> stack;
  std::optional<MonomorphizationMethodOwner> methodOwner;
};

class Monomorphizer {
public:
  Monomorphizer(const SemanticIrModule &input, MonomorphizationLimits limits)
      : input_(input), limits_(limits) {
    result_.module = input;
    nextFunction_ = nextId<HirFunctionId>(result_.module.hir.functions);
    nextDeclaration_ =
        nextId<HirDeclarationId>(result_.module.hir.declarations);
    nextType_ = nextId<HirTypeId>(result_.module.hir.types);
    nextPattern_ = nextId<HirPatternId>(result_.module.hir.patterns);
    nextExpression_ = nextId<HirExpressionId>(result_.module.hir.expressions);
    nextBody_ = nextId<HirBodyId>(result_.module.hir.bodies);
  }

  MonomorphizationResult run(const MonomorphizationRequest &request) {
    const auto *function = findFunction(input_, request.function);
    if (function == nullptr) {
      diagnose(MonomorphizationDiagnosticCode::UnknownFunction, input_.hir.span,
               "monomorphization root function is missing");
      return std::move(result_);
    }
    if (function->genericParameters.empty() && !request.methodOwner) {
      std::set<std::uint32_t> variables;
      std::unordered_set<std::uint32_t> seen;
      for (const auto &parameter : function->parameters)
        collectVariables(parameter.type, variables, seen);
      collectVariables(function->returnType, variables, seen);
      if (!variables.empty()) {
        diagnose(MonomorphizationDiagnosticCode::MissingMethodOwner,
                 function->span,
                 "method depends on impl owner type parameters, but the "
                 "monomorphization request has no structured method owner");
        return std::move(result_);
      }
      diagnose(MonomorphizationDiagnosticCode::NonGenericTarget, function->span,
               "monomorphization root is not a generic function");
      return std::move(result_);
    }
    static_cast<void>(ensureFunction(request.function, request.genericArguments,
                                     {}, request.methodOwner));
    while (!worklist_.empty()) {
      WorkItem item = std::move(worklist_.front());
      worklist_.pop_front();
      if (item.kind == StackFrame::Kind::Function)
        processFunction(item);
      else
        processDeclaration(item);
    }
    return std::move(result_);
  }

private:
  struct Context {
    std::map<std::uint32_t, HirTypeId> substitutions;
    std::unordered_map<std::uint32_t, HirTypeId> typeCache;
    std::unordered_map<std::uint32_t, HirPatternId> patternCache;
    std::unordered_map<std::uint32_t, HirExpressionId> expressionCache;
    std::unordered_map<std::uint32_t, HirBodyId> bodyCache;
    std::vector<StackFrame> stack;
    std::string key;
    std::optional<HirFunctionId> sourceFunction;
    std::optional<MonomorphizationMethodOwner> methodOwner;
  };

  void diagnose(MonomorphizationDiagnosticCode code, SourceSpan span,
                std::string message, const Context *context = nullptr) {
    MonomorphizationDiagnostic diagnostic{
        code, std::move(span), std::move(message), std::nullopt, {}};
    if (context != nullptr) {
      diagnostic.instanceKey = context->key;
      for (const auto &frame : context->stack)
        diagnostic.instantiationStack.push_back(frame.key);
    }
    const auto duplicate =
        std::find_if(result_.diagnostics.begin(), result_.diagnostics.end(),
                     [&](const MonomorphizationDiagnostic &existing) {
                       return existing.code == diagnostic.code &&
                              existing.message == diagnostic.message &&
                              existing.instanceKey == diagnostic.instanceKey;
                     });
    if (duplicate == result_.diagnostics.end())
      result_.diagnostics.push_back(std::move(diagnostic));
  }

  bool validateArguments(const std::vector<HirGenericParameter> &parameters,
                         const std::vector<HirGenericArgument> &arguments,
                         SourceSpan span, const std::string &key,
                         const std::vector<StackFrame> &stack) {
    Context context;
    context.key = key;
    context.stack = stack;
    if (parameters.size() != arguments.size()) {
      diagnose(MonomorphizationDiagnosticCode::GenericArgumentCountMismatch,
               std::move(span),
               "generic argument count does not match parameter count",
               &context);
      return false;
    }
    for (std::size_t index = 0; index < parameters.size(); ++index) {
      const bool matches =
          (parameters[index].kind == HirGenericParameterKind::Type &&
           std::holds_alternative<HirTypeGenericArgument>(arguments[index])) ||
          (parameters[index].kind == HirGenericParameterKind::Const &&
           std::holds_alternative<HirConstGenericArgument>(arguments[index])) ||
          (parameters[index].kind == HirGenericParameterKind::Lifetime &&
           std::holds_alternative<HirLifetimeGenericArgument>(
               arguments[index]));
      if (!matches) {
        diagnose(MonomorphizationDiagnosticCode::GenericArgumentKindMismatch,
                 parameters[index].span,
                 "generic argument kind does not match parameter kind",
                 &context);
        return false;
      }
    }
    return true;
  }

  const HirNamedType *receiverOwnerType(HirTypeId id,
                                        HirDeclarationId owner) const {
    std::unordered_set<std::uint32_t> seen;
    while (seen.insert(id.value).second) {
      const auto *type = findType(input_, id);
      if (type == nullptr)
        return nullptr;
      if (const auto *reference =
              std::get_if<HirReferenceType>(&type->payload)) {
        id = reference->referent;
        continue;
      }
      const auto *named = std::get_if<HirNamedType>(&type->payload);
      return named != nullptr && named->declaration == owner ? named : nullptr;
    }
    return nullptr;
  }

  bool validateMethodOwner(const HirFunction &function,
                           const MonomorphizationMethodOwner &owner,
                           const std::string &key,
                           const std::vector<StackFrame> &stack) {
    Context context;
    context.key = key;
    context.stack = stack;
    const auto *declaration = findDeclaration(input_, owner.declaration);
    if (declaration == nullptr) {
      diagnose(
          MonomorphizationDiagnosticCode::UnknownDeclaration, function.span,
          "impl method owner refers to a missing type declaration", &context);
      return false;
    }
    const auto *parameters = genericParameters(*declaration);
    if (parameters == nullptr || parameters->empty()) {
      diagnose(MonomorphizationDiagnosticCode::MethodOwnerMismatch,
               declaration->span,
               "impl method owner must be a generic type declaration",
               &context);
      return false;
    }
    if (!validateArguments(*parameters, owner.genericArguments,
                           declaration->span, key, stack))
      return false;
    if (owner.receiverParameter >= function.parameters.size()) {
      diagnose(
          MonomorphizationDiagnosticCode::InvalidMethodReceiver, function.span,
          "impl method receiver parameter index is out of bounds", &context);
      return false;
    }
    const auto *receiver = receiverOwnerType(
        function.parameters[owner.receiverParameter].type, owner.declaration);
    if (receiver == nullptr) {
      diagnose(MonomorphizationDiagnosticCode::MethodOwnerMismatch,
               function.parameters[owner.receiverParameter].span,
               "impl method receiver does not structurally reference the "
               "requested owner declaration",
               &context);
      return false;
    }
    if (!validateArguments(*parameters, receiver->arguments,
                           function.parameters[owner.receiverParameter].span,
                           key, stack)) {
      diagnose(MonomorphizationDiagnosticCode::InvalidMethodReceiver,
               function.parameters[owner.receiverParameter].span,
               "impl method receiver generic arguments do not match its "
               "owner declaration",
               &context);
      return false;
    }
    return true;
  }

  bool exceedsLimits(StackFrame::Kind kind, std::uint32_t source,
                     const std::string &key,
                     const std::vector<StackFrame> &stack, SourceSpan span) {
    Context context;
    context.key = key;
    context.stack = stack;
    if (stack.size() >= limits_.maximumDepth) {
      diagnose(MonomorphizationDiagnosticCode::InstanceLimitExceeded,
               std::move(span), "monomorphization depth limit exceeded",
               &context);
      return true;
    }
    if (functionInstances_.size() + declarationInstances_.size() >=
        limits_.maximumInstances) {
      diagnose(MonomorphizationDiagnosticCode::InstanceLimitExceeded,
               std::move(span), "monomorphization instance limit exceeded",
               &context);
      return true;
    }
    const auto recursive =
        std::find_if(stack.begin(), stack.end(), [&](const StackFrame &frame) {
          return frame.kind == kind && frame.source == source &&
                 frame.key != key;
        });
    if (recursive != stack.end()) {
      diagnose(MonomorphizationDiagnosticCode::RecursiveInstantiation,
               std::move(span),
               "generic recursion changes its arguments and would create "
               "unbounded instances",
               &context);
      return true;
    }
    return false;
  }

  std::optional<HirFunctionId> ensureFunction(
      HirFunctionId source, const std::vector<HirGenericArgument> &arguments,
      const std::vector<StackFrame> &parentStack,
      std::optional<MonomorphizationMethodOwner> methodOwner = std::nullopt) {
    const auto *function = findFunction(input_, source);
    if (function == nullptr) {
      diagnose(MonomorphizationDiagnosticCode::UnknownFunction, input_.hir.span,
               "generic call refers to a missing function");
      return std::nullopt;
    }
    if (function->genericParameters.empty() && !methodOwner) {
      std::set<std::uint32_t> variables;
      std::unordered_set<std::uint32_t> seen;
      for (const auto &parameter : function->parameters)
        collectVariables(parameter.type, variables, seen);
      collectVariables(function->returnType, variables, seen);
      if (!variables.empty()) {
        Context context;
        context.key = functionKey(result_.module, source, arguments);
        context.stack = parentStack;
        diagnose(MonomorphizationDiagnosticCode::MissingMethodOwner,
                 function->span,
                 "call target depends on impl owner type parameters, but no "
                 "structured method owner was supplied",
                 &context);
        return std::nullopt;
      }
      if (!arguments.empty())
        diagnose(MonomorphizationDiagnosticCode::NonGenericTarget,
                 function->span,
                 "non-generic function is referenced with generic arguments");
      return arguments.empty() ? std::optional<HirFunctionId>(source)
                               : std::nullopt;
    }
    const auto key =
        functionKey(result_.module, source, arguments, methodOwner);
    if (const auto found = functionInstances_.find(key);
        found != functionInstances_.end())
      return found->second;
    if (!validateArguments(function->genericParameters, arguments,
                           function->span, key, parentStack) ||
        (methodOwner &&
         !validateMethodOwner(*function, *methodOwner, key, parentStack)) ||
        exceedsLimits(StackFrame::Kind::Function, source.value, key,
                      parentStack, function->span))
      return std::nullopt;

    const HirFunctionId generated{nextFunction_++};
    functionInstances_.emplace(key, generated);
    const std::string name = function->name + "$mono$" + shortHash(key);
    result_.module.hir.functions.push_back({generated,
                                            function->span,
                                            name,
                                            {},
                                            {},
                                            function->returnType,
                                            std::nullopt,
                                            function->abi,
                                            function->isAsync,
                                            function->isExtern});
    functionSlots_.emplace(generated.value,
                           result_.module.hir.functions.size() - 1);

    const auto *sourceMir = findMirFunction(input_, source);
    if (sourceMir != nullptr) {
      MirFunction placeholder = *sourceMir;
      placeholder.hirFunction = generated;
      placeholder.name = name;
      result_.module.mir.functions.push_back(std::move(placeholder));
      mirSlots_.emplace(generated.value,
                        result_.module.mir.functions.size() - 1);
    }

    for (const auto &declaration : input_.hir.declarations) {
      const auto *functionDeclaration =
          std::get_if<HirFunctionDeclaration>(&declaration.payload);
      if (functionDeclaration != nullptr &&
          functionDeclaration->function == source) {
        const HirDeclarationId generatedDeclaration{nextDeclaration_++};
        result_.module.hir.declarations.push_back(
            {generatedDeclaration, declaration.span, name,
             HirFunctionDeclaration{generated}});
        break;
      }
    }

    result_.functions.push_back(
        {key, source, generated, arguments, methodOwner});
    auto stack = parentStack;
    stack.push_back({StackFrame::Kind::Function, source.value, key});
    worklist_.push_back({StackFrame::Kind::Function, key, source.value,
                         generated.value, arguments, std::move(stack),
                         std::move(methodOwner)});
    return generated;
  }

  std::optional<HirDeclarationId>
  ensureDeclaration(HirDeclarationId source,
                    const std::vector<HirGenericArgument> &arguments,
                    const std::vector<StackFrame> &parentStack) {
    const auto *declaration = findDeclaration(input_, source);
    if (declaration == nullptr) {
      diagnose(MonomorphizationDiagnosticCode::UnknownDeclaration,
               input_.hir.span, "generic type refers to a missing declaration");
      return std::nullopt;
    }
    const auto *parameters = genericParameters(*declaration);
    if (parameters == nullptr || parameters->empty()) {
      if (!arguments.empty())
        diagnose(MonomorphizationDiagnosticCode::NonGenericTarget,
                 declaration->span,
                 "non-generic declaration is referenced with generic "
                 "arguments");
      return arguments.empty() ? std::optional<HirDeclarationId>(source)
                               : std::nullopt;
    }
    const auto key = declarationKey(result_.module, source, arguments);
    if (const auto found = declarationInstances_.find(key);
        found != declarationInstances_.end())
      return found->second;
    if (!validateArguments(*parameters, arguments, declaration->span, key,
                           parentStack) ||
        exceedsLimits(StackFrame::Kind::Declaration, source.value, key,
                      parentStack, declaration->span))
      return std::nullopt;

    const HirDeclarationId generated{nextDeclaration_++};
    declarationInstances_.emplace(key, generated);
    HirDeclaration placeholder = *declaration;
    placeholder.id = generated;
    placeholder.name += "$mono$" + shortHash(key);
    result_.module.hir.declarations.push_back(std::move(placeholder));
    declarationSlots_.emplace(generated.value,
                              result_.module.hir.declarations.size() - 1);
    auto stack = parentStack;
    stack.push_back({StackFrame::Kind::Declaration, source.value, key});
    worklist_.push_back({StackFrame::Kind::Declaration, key, source.value,
                         generated.value, arguments, std::move(stack)});
    return generated;
  }

  void collectVariables(HirTypeId id, std::set<std::uint32_t> &variables,
                        std::unordered_set<std::uint32_t> &seen) const {
    if (!seen.insert(id.value).second)
      return;
    const auto *node = findType(input_, id);
    if (node == nullptr)
      return;
    std::visit(
        Overloaded{[](const HirPrimitiveType &) {},
                   [&](const HirNamedType &value) {
                     for (const auto &argument : value.arguments) {
                       if (const auto *typeArgument =
                               std::get_if<HirTypeGenericArgument>(&argument))
                         collectVariables(typeArgument->type, variables, seen);
                       else if (const auto *constant =
                                    std::get_if<HirConstGenericArgument>(
                                        &argument))
                         collectVariables(constant->type, variables, seen);
                     }
                   },
                   [&](const HirTupleType &value) {
                     for (const auto element : value.elements)
                       collectVariables(element, variables, seen);
                   },
                   [&](const HirArrayType &value) {
                     collectVariables(value.element, variables, seen);
                   },
                   [&](const HirSliceType &value) {
                     collectVariables(value.element, variables, seen);
                   },
                   [&](const HirReferenceType &value) {
                     collectVariables(value.referent, variables, seen);
                   },
                   [&](const HirFunctionType &value) {
                     for (const auto parameter : value.parameters)
                       collectVariables(parameter, variables, seen);
                     collectVariables(value.result, variables, seen);
                   },
                   [&](const HirInferredType &value) {
                     variables.insert(value.variable);
                   }},
        node->payload);
  }

  Context functionContext(const WorkItem &item, const HirFunction &function) {
    Context context;
    context.key = item.key;
    context.stack = item.stack;
    context.sourceFunction = function.id;
    context.methodOwner = item.methodOwner;
    std::set<std::uint32_t> variables;
    std::unordered_set<std::uint32_t> seen;
    for (const auto &parameter : function.parameters)
      collectVariables(parameter.type, variables, seen);
    collectVariables(function.returnType, variables, seen);
    if (const auto *mir = findMirFunction(input_, function.id))
      for (const auto &local : mir->locals)
        collectVariables(local.type, variables, seen);
    if (item.methodOwner)
      bindMethodOwner(function, *item.methodOwner, context);
    bindTypeArguments(function.genericParameters, item.arguments, variables,
                      function.span, context);
    return context;
  }

  Context declarationContext(const WorkItem &item,
                             const HirDeclaration &declaration) {
    Context context;
    context.key = item.key;
    context.stack = item.stack;
    std::set<std::uint32_t> variables;
    std::unordered_set<std::uint32_t> seen;
    std::visit(Overloaded{[&](const HirStructDeclaration &value) {
                            for (const auto &field : value.fields)
                              collectVariables(field.type, variables, seen);
                          },
                          [&](const HirEnumDeclaration &value) {
                            for (const auto &variant : value.variants)
                              for (const auto &field : variant.fields)
                                collectVariables(field.type, variables, seen);
                          },
                          [&](const HirTypeAliasDeclaration &value) {
                            collectVariables(value.target, variables, seen);
                          },
                          [](const auto &) {}},
               declaration.payload);
    bindTypeArguments(*genericParameters(declaration), item.arguments,
                      variables, declaration.span, context);
    return context;
  }

  void bindTypeArguments(const std::vector<HirGenericParameter> &parameters,
                         const std::vector<HirGenericArgument> &arguments,
                         const std::set<std::uint32_t> &variables,
                         const SourceSpan &span, Context &context) {
    std::vector<HirTypeId> typeArguments;
    for (std::size_t index = 0; index < parameters.size(); ++index)
      if (parameters[index].kind == HirGenericParameterKind::Type)
        typeArguments.push_back(
            std::get<HirTypeGenericArgument>(arguments[index]).type);
    std::vector<std::uint32_t> unboundVariables;
    for (const auto variable : variables)
      if (!context.substitutions.contains(variable))
        unboundVariables.push_back(variable);
    if (unboundVariables.size() < typeArguments.size()) {
      diagnose(MonomorphizationDiagnosticCode::UnresolvedTypeParameter, span,
               "generic parameter has no typed HIR variable", &context);
      return;
    }
    auto variable = unboundVariables.begin();
    for (const auto argument : typeArguments)
      context.substitutions.emplace(*variable++, argument);
    if (variable != unboundVariables.end())
      diagnose(MonomorphizationDiagnosticCode::UnresolvedTypeParameter, span,
               "typed HIR contains an unmapped generic variable", &context);
  }

  bool bindOwnerType(HirTypeId pattern, HirTypeId concrete, Context &context) {
    const auto *patternType = findType(input_, pattern);
    const auto *concreteType = findType(input_, concrete);
    if (patternType == nullptr || concreteType == nullptr) {
      diagnose(MonomorphizationDiagnosticCode::DanglingType, input_.hir.span,
               "impl method owner binding encountered a dangling type",
               &context);
      return false;
    }
    if (const auto *variable =
            std::get_if<HirInferredType>(&patternType->payload)) {
      const auto [found, inserted] =
          context.substitutions.emplace(variable->variable, concrete);
      if (!inserted && Canonicalizer(input_).type(found->second) !=
                           Canonicalizer(input_).type(concrete)) {
        diagnose(MonomorphizationDiagnosticCode::MethodOwnerMismatch,
                 patternType->span,
                 "impl method receiver binds one owner type variable to "
                 "different concrete types",
                 &context);
        return false;
      }
      return true;
    }

    bool matches = false;
    std::visit(
        Overloaded{
            [&](const HirPrimitiveType &value) {
              const auto *other =
                  std::get_if<HirPrimitiveType>(&concreteType->payload);
              matches = other != nullptr && other->kind == value.kind;
            },
            [&](const HirNamedType &value) {
              const auto *other =
                  std::get_if<HirNamedType>(&concreteType->payload);
              if (other == nullptr || other->declaration != value.declaration ||
                  other->arguments.size() != value.arguments.size())
                return;
              matches = true;
              for (std::size_t index = 0; index < value.arguments.size();
                   ++index)
                matches = bindOwnerArgument(value.arguments[index],
                                            other->arguments[index], context) &&
                          matches;
            },
            [&](const HirTupleType &value) {
              const auto *other =
                  std::get_if<HirTupleType>(&concreteType->payload);
              if (other == nullptr ||
                  other->elements.size() != value.elements.size())
                return;
              matches = true;
              for (std::size_t index = 0; index < value.elements.size();
                   ++index)
                matches = bindOwnerType(value.elements[index],
                                        other->elements[index], context) &&
                          matches;
            },
            [&](const HirArrayType &value) {
              const auto *other =
                  std::get_if<HirArrayType>(&concreteType->payload);
              matches = other != nullptr && other->length == value.length &&
                        bindOwnerType(value.element, other->element, context);
            },
            [&](const HirSliceType &value) {
              const auto *other =
                  std::get_if<HirSliceType>(&concreteType->payload);
              matches = other != nullptr &&
                        bindOwnerType(value.element, other->element, context);
            },
            [&](const HirReferenceType &value) {
              const auto *other =
                  std::get_if<HirReferenceType>(&concreteType->payload);
              matches = other != nullptr && other->access == value.access &&
                        bindOwnerType(value.referent, other->referent, context);
            },
            [&](const HirFunctionType &value) {
              const auto *other =
                  std::get_if<HirFunctionType>(&concreteType->payload);
              if (other == nullptr || other->variadic != value.variadic ||
                  other->parameters.size() != value.parameters.size())
                return;
              matches = bindOwnerType(value.result, other->result, context);
              for (std::size_t index = 0; index < value.parameters.size();
                   ++index)
                matches = bindOwnerType(value.parameters[index],
                                        other->parameters[index], context) &&
                          matches;
            },
            [&](const HirInferredType &) {}},
        patternType->payload);
    if (!matches)
      diagnose(MonomorphizationDiagnosticCode::MethodOwnerMismatch,
               patternType->span,
               "impl method receiver owner argument does not match the "
               "concrete owner type argument",
               &context);
    return matches;
  }

  bool bindOwnerArgument(const HirGenericArgument &pattern,
                         const HirGenericArgument &concrete, Context &context) {
    if (const auto *type = std::get_if<HirTypeGenericArgument>(&pattern)) {
      const auto *other = std::get_if<HirTypeGenericArgument>(&concrete);
      return other != nullptr &&
             bindOwnerType(type->type, other->type, context);
    }
    if (const auto *constant = std::get_if<HirConstGenericArgument>(&pattern)) {
      const auto *other = std::get_if<HirConstGenericArgument>(&concrete);
      return other != nullptr && constant->value == other->value &&
             bindOwnerType(constant->type, other->type, context);
    }
    const auto *lifetime = std::get_if<HirLifetimeGenericArgument>(&pattern);
    const auto *other = std::get_if<HirLifetimeGenericArgument>(&concrete);
    return lifetime != nullptr && other != nullptr && *lifetime == *other;
  }

  void bindMethodOwner(const HirFunction &function,
                       const MonomorphizationMethodOwner &owner,
                       Context &context) {
    const auto *receiver = receiverOwnerType(
        function.parameters[owner.receiverParameter].type, owner.declaration);
    if (receiver == nullptr)
      return;
    for (std::size_t index = 0; index < receiver->arguments.size(); ++index)
      static_cast<void>(bindOwnerArgument(
          receiver->arguments[index], owner.genericArguments[index], context));
  }

  std::vector<HirGenericArgument>
  substituteArguments(const std::vector<HirGenericArgument> &arguments,
                      Context &context) {
    std::vector<HirGenericArgument> result = arguments;
    for (auto &argument : result) {
      std::visit(Overloaded{[&](HirTypeGenericArgument &value) {
                              value.type = substituteType(value.type, context);
                            },
                            [&](HirConstGenericArgument &value) {
                              value.type = substituteType(value.type, context);
                            },
                            [](HirLifetimeGenericArgument &) {}},
                 argument);
    }
    return result;
  }

  HirTypeId substituteType(HirTypeId id, Context &context) {
    if (const auto found = context.typeCache.find(id.value);
        found != context.typeCache.end())
      return found->second;
    const auto *node = findType(input_, id);
    if (node == nullptr) {
      diagnose(MonomorphizationDiagnosticCode::DanglingType, input_.hir.span,
               "type substitution encountered a dangling type", &context);
      return id;
    }
    if (const auto *variable = std::get_if<HirInferredType>(&node->payload)) {
      const auto replacement = context.substitutions.find(variable->variable);
      if (replacement == context.substitutions.end()) {
        diagnose(MonomorphizationDiagnosticCode::UnresolvedTypeParameter,
                 node->span, "generic type variable has no concrete argument",
                 &context);
        return id;
      }
      context.typeCache.emplace(id.value, replacement->second);
      return replacement->second;
    }

    HirTypePayload payload = node->payload;
    bool changed = false;
    std::visit(
        Overloaded{
            [](HirPrimitiveType &) {},
            [&](HirNamedType &value) {
              auto arguments = substituteArguments(value.arguments, context);
              changed = arguments != value.arguments;
              value.arguments = std::move(arguments);
              const auto *declaration =
                  findDeclaration(input_, value.declaration);
              const auto *parameters = declaration == nullptr
                                           ? nullptr
                                           : genericParameters(*declaration);
              if (parameters != nullptr && !parameters->empty()) {
                const auto generated = ensureDeclaration(
                    value.declaration, value.arguments, context.stack);
                if (generated) {
                  value.declaration = *generated;
                  value.arguments.clear();
                  changed = true;
                }
              }
            },
            [&](HirTupleType &value) {
              for (auto &element : value.elements) {
                const auto replacement = substituteType(element, context);
                changed = changed || replacement != element;
                element = replacement;
              }
            },
            [&](HirArrayType &value) {
              const auto replacement = substituteType(value.element, context);
              changed = replacement != value.element;
              value.element = replacement;
            },
            [&](HirSliceType &value) {
              const auto replacement = substituteType(value.element, context);
              changed = replacement != value.element;
              value.element = replacement;
            },
            [&](HirReferenceType &value) {
              const auto replacement = substituteType(value.referent, context);
              changed = replacement != value.referent;
              value.referent = replacement;
            },
            [&](HirFunctionType &value) {
              for (auto &parameter : value.parameters) {
                const auto replacement = substituteType(parameter, context);
                changed = changed || replacement != parameter;
                parameter = replacement;
              }
              const auto replacement = substituteType(value.result, context);
              changed = changed || replacement != value.result;
              value.result = replacement;
            },
            [](HirInferredType &) {}},
        payload);
    if (!changed) {
      context.typeCache.emplace(id.value, id);
      return id;
    }
    const HirTypeId generated{nextType_++};
    result_.module.hir.types.push_back(
        {generated, node->span, std::move(payload)});
    context.typeCache.emplace(id.value, generated);
    return generated;
  }

  HirLiteral substituteLiteral(HirLiteral literal, Context &context) {
    literal.type = substituteType(literal.type, context);
    return literal;
  }

  HirPatternId clonePattern(HirPatternId id, Context &context) {
    if (const auto found = context.patternCache.find(id.value);
        found != context.patternCache.end())
      return found->second;
    const auto *source = findPattern(input_, id);
    if (source == nullptr)
      return id;
    HirPattern clone = *source;
    clone.id = HirPatternId{nextPattern_++};
    context.patternCache.emplace(id.value, clone.id);
    clone.type = substituteType(clone.type, context);
    std::visit(
        Overloaded{
            [](HirWildcardPattern &) {},
            [&](HirBindingPattern &value) {
              if (value.subpattern)
                value.subpattern = clonePattern(*value.subpattern, context);
            },
            [&](HirLiteralPattern &value) {
              value.literal = substituteLiteral(value.literal, context);
            },
            [&](HirTuplePattern &value) {
              for (auto &element : value.elements)
                element = clonePattern(element, context);
            },
            [&](HirStructPattern &value) {
              value.arguments = substituteArguments(value.arguments, context);
              if (const auto generated = ensureDeclaration(
                      value.declaration, value.arguments, context.stack)) {
                value.declaration = *generated;
                value.arguments.clear();
              }
              for (auto &field : value.fields)
                field.pattern = clonePattern(field.pattern, context);
            },
            [&](HirVariantPattern &value) {
              value.arguments = substituteArguments(value.arguments, context);
              for (auto &element : value.positional)
                element = clonePattern(element, context);
              for (auto &field : value.fields)
                field.pattern = clonePattern(field.pattern, context);
            },
            [&](HirRangePattern &value) {
              value.lower = substituteLiteral(value.lower, context);
              value.upper = substituteLiteral(value.upper, context);
            },
            [&](HirOrPattern &value) {
              for (auto &alternative : value.alternatives)
                alternative = clonePattern(alternative, context);
            }},
        clone.payload);
    result_.module.hir.patterns.push_back(std::move(clone));
    return context.patternCache.at(id.value);
  }

  HirExpressionId cloneExpression(HirExpressionId id, Context &context) {
    if (const auto found = context.expressionCache.find(id.value);
        found != context.expressionCache.end())
      return found->second;
    const auto *source = findExpression(input_, id);
    if (source == nullptr)
      return id;
    HirExpression clone = *source;
    clone.id = HirExpressionId{nextExpression_++};
    context.expressionCache.emplace(id.value, clone.id);
    clone.type = substituteType(clone.type, context);
    std::visit(
        Overloaded{
            [&](HirLiteralExpression &value) {
              value.literal = substituteLiteral(value.literal, context);
            },
            [](HirLocalExpression &) {},
            [&](HirDeclarationExpression &value) {
              value.arguments = substituteArguments(value.arguments, context);
              if (!value.arguments.empty()) {
                if (const auto generated = ensureDeclaration(
                        value.declaration, value.arguments, context.stack)) {
                  value.declaration = *generated;
                  value.arguments.clear();
                }
              }
            },
            [&](HirUnaryExpression &value) {
              value.operand = cloneExpression(value.operand, context);
            },
            [&](HirBinaryExpression &value) {
              value.left = cloneExpression(value.left, context);
              value.right = cloneExpression(value.right, context);
            },
            [&](HirAssignmentExpression &value) {
              value.target = cloneExpression(value.target, context);
              value.value = cloneExpression(value.value, context);
            },
            [&](HirCallExpression &value) {
              value.genericArguments =
                  substituteArguments(value.genericArguments, context);
              std::visit(
                  Overloaded{[&](HirDirectCallTarget &target) {
                               const auto generated = ensureFunction(
                                   target.function, value.genericArguments,
                                   context.stack,
                                   context.sourceFunction == target.function
                                       ? context.methodOwner
                                       : std::nullopt);
                               if (generated) {
                                 target.function = *generated;
                                 value.genericArguments.clear();
                               }
                             },
                             [&](HirIndirectCallTarget &target) {
                               target.callee =
                                   cloneExpression(target.callee, context);
                             },
                             [&](HirConstructorCallTarget &target) {
                               const auto generated = ensureDeclaration(
                                   target.declaration, value.genericArguments,
                                   context.stack);
                               if (generated) {
                                 target.declaration = *generated;
                                 value.genericArguments.clear();
                               }
                             },
                             [](HirBuiltinCallTarget &) {}},
                  value.target);
              for (auto &argument : value.arguments)
                argument = cloneExpression(argument, context);
            },
            [&](HirFieldExpression &value) {
              value.base = cloneExpression(value.base, context);
            },
            [&](HirIndexExpression &value) {
              value.base = cloneExpression(value.base, context);
              value.index = cloneExpression(value.index, context);
            },
            [&](HirTupleExpression &value) {
              for (auto &element : value.elements)
                element = cloneExpression(element, context);
            },
            [&](HirBorrowExpression &value) {
              value.value = cloneExpression(value.value, context);
            },
            [&](HirCastExpression &value) {
              value.value = cloneExpression(value.value, context);
              value.target = substituteType(value.target, context);
            },
            [&](HirBlockExpression &value) {
              value.body = cloneBody(value.body, context);
            },
            [&](HirIfExpression &value) {
              value.condition = cloneExpression(value.condition, context);
              value.thenBody = cloneBody(value.thenBody, context);
              if (value.elseBody)
                value.elseBody = cloneBody(*value.elseBody, context);
            },
            [&](HirMatchExpression &value) {
              value.scrutinee = cloneExpression(value.scrutinee, context);
              for (auto &arm : value.arms) {
                arm.pattern = clonePattern(arm.pattern, context);
                if (arm.guard)
                  arm.guard = cloneExpression(*arm.guard, context);
                arm.body = cloneBody(arm.body, context);
              }
            },
            [&](HirReturnExpression &value) {
              if (value.value)
                value.value = cloneExpression(*value.value, context);
              std::visit(
                  Overloaded{
                      [&](std::monostate &) {},
                      [&](HirWhileExpression &control) {
                        control.condition =
                            cloneExpression(control.condition, context);
                        control.body = cloneBody(control.body, context);
                      },
                      [&](HirForExpression &control) {
                        control.itemPattern =
                            clonePattern(control.itemPattern, context);
                        control.iterator.iteratorPattern =
                            clonePattern(control.iterator.iteratorPattern,
                                         context);
                        control.iterator.initialize =
                            cloneExpression(control.iterator.initialize, context);
                        control.iterator.hasNext =
                            cloneExpression(control.iterator.hasNext, context);
                        control.iterator.next =
                            cloneExpression(control.iterator.next, context);
                        control.body = cloneBody(control.body, context);
                      },
                      [&](HirTryExpression &control) {
                        control.source =
                            cloneExpression(control.source, context);
                        control.isSuccess =
                            cloneExpression(control.isSuccess, context);
                        control.success.pattern =
                            clonePattern(control.success.pattern, context);
                        control.success.value =
                            cloneExpression(control.success.value, context);
                        control.success.body =
                            cloneBody(control.success.body, context);
                        std::visit(
                            Overloaded{
                                [&](HirTryBranch &branch) {
                                  branch.pattern =
                                      clonePattern(branch.pattern, context);
                                  branch.value =
                                      cloneExpression(branch.value, context);
                                  branch.body = cloneBody(branch.body, context);
                                },
                                [&](HirTryPropagation &propagation) {
                                  propagation.value = cloneExpression(
                                      propagation.value, context);
                                }},
                            control.error);
                      },
                      [&](const auto &) {}},
                  value.control);
            },
            [&](HirAwaitExpression &value) {
              value.value = cloneExpression(value.value, context);
            }},
        clone.payload);
    result_.module.hir.expressions.push_back(std::move(clone));
    return context.expressionCache.at(id.value);
  }

  HirBodyId cloneBody(HirBodyId id, Context &context) {
    if (const auto found = context.bodyCache.find(id.value);
        found != context.bodyCache.end())
      return found->second;
    const auto *source = findBody(input_, id);
    if (source == nullptr)
      return id;
    HirBody clone = *source;
    clone.id = HirBodyId{nextBody_++};
    context.bodyCache.emplace(id.value, clone.id);
    for (auto &statement : clone.statements) {
      std::visit(Overloaded{[&](HirLetStatement &value) {
                              value.pattern =
                                  clonePattern(value.pattern, context);
                              if (value.annotation)
                                value.annotation =
                                    substituteType(*value.annotation, context);
                              value.initializer =
                                  cloneExpression(value.initializer, context);
                            },
                            [&](HirExpressionStatement &value) {
                              value.expression =
                                  cloneExpression(value.expression, context);
                            }},
                 statement.payload);
    }
    if (clone.tail)
      clone.tail = cloneExpression(*clone.tail, context);
    result_.module.hir.bodies.push_back(std::move(clone));
    return context.bodyCache.at(id.value);
  }

  void substitutePlace(MirPlace &place, Context &context) {
    for (auto &projection : place.projections) {
      std::visit(Overloaded{[](MirDerefProjection &) {},
                            [&](MirFieldProjection &value) {
                              value.type = substituteType(value.type, context);
                            },
                            [](MirIndexProjection &) {},
                            [](MirConstantIndexProjection &) {},
                            [](MirDowncastProjection &) {}},
                 projection);
    }
  }

  void substituteOperand(MirOperand &operand, Context &context) {
    std::visit(
        Overloaded{[&](MirCopyOperand &value) {
                     substitutePlace(value.place, context);
                   },
                   [&](MirMoveOperand &value) {
                     substitutePlace(value.place, context);
                   },
                   [&](MirConstantOperand &value) {
                     value.literal = substituteLiteral(value.literal, context);
                   },
                   [&](MirFunctionOperand &value) {
                     value.genericArguments =
                         substituteArguments(value.genericArguments, context);
                     const auto generated = ensureFunction(
                         value.function, value.genericArguments, context.stack,
                         context.sourceFunction == value.function
                             ? context.methodOwner
                             : std::nullopt);
                     if (generated) {
                       value.function = *generated;
                       value.genericArguments.clear();
                     }
                   }},
        operand);
  }

  void substituteRvalue(MirRvalue &rvalue, Context &context) {
    std::visit(
        Overloaded{
            [&](MirUseRvalue &value) {
              substituteOperand(value.operand, context);
            },
            [&](MirUnaryRvalue &value) {
              substituteOperand(value.operand, context);
            },
            [&](MirBinaryRvalue &value) {
              substituteOperand(value.left, context);
              substituteOperand(value.right, context);
            },
            [&](MirBorrowRvalue &value) {
              substitutePlace(value.place, context);
            },
            [&](MirAggregateRvalue &value) {
              value.genericArguments =
                  substituteArguments(value.genericArguments, context);
              if (value.declaration && !value.genericArguments.empty()) {
                const auto generated = ensureDeclaration(
                    *value.declaration, value.genericArguments, context.stack);
                if (generated) {
                  value.declaration = *generated;
                  value.genericArguments.clear();
                }
              }
              for (auto &field : value.fields)
                substituteOperand(field, context);
            },
            [&](MirCastRvalue &value) {
              substituteOperand(value.operand, context);
              value.target = substituteType(value.target, context);
            },
            [&](MirLenRvalue &value) { substitutePlace(value.place, context); },
            [&](MirDiscriminantRvalue &value) {
              substitutePlace(value.place, context);
            }},
        rvalue);
  }

  void substituteMir(MirFunction &function, Context &context) {
    for (auto &local : function.locals)
      local.type = substituteType(local.type, context);
    for (auto &block : function.blocks) {
      for (auto &statement : block.statements) {
        std::visit(Overloaded{[&](MirAssignStatement &value) {
                                substitutePlace(value.destination, context);
                                substituteRvalue(value.value, context);
                              },
                              [](MirStorageLiveStatement &) {},
                              [](MirStorageDeadStatement &) {},
                              [](MirSetDropFlagStatement &) {},
                              [&](MirDeinitStatement &value) {
                                substitutePlace(value.place, context);
                              },
                              [](MirSuspendStatement &) {}},
                   statement.payload);
      }
      std::visit(Overloaded{[](MirGotoTerminator &) {},
                            [&](MirSwitchIntTerminator &value) {
                              substituteOperand(value.discriminant, context);
                            },
                            [&](MirCallTerminator &value) {
                              substituteOperand(value.callee, context);
                              for (auto &argument : value.arguments)
                                substituteOperand(argument, context);
                              if (value.destination)
                                substitutePlace(*value.destination, context);
                            },
                            [](MirReturnTerminator &) {},
                            [&](MirDropTerminator &value) {
                              substitutePlace(value.place, context);
                            },
                            [](MirPanicTerminator &) {},
                            [](MirUnreachableTerminator &) {}},
                 block.terminator.payload);
    }
  }

  void processFunction(const WorkItem &item) {
    const auto *source = findFunction(input_, HirFunctionId{item.source});
    if (source == nullptr)
      return;
    auto context = functionContext(item, *source);
    HirFunction clone = *source;
    clone.id = HirFunctionId{item.generated};
    clone.name += "$mono$" + shortHash(item.key);
    clone.genericParameters.clear();
    for (auto &parameter : clone.parameters) {
      parameter.type = substituteType(parameter.type, context);
      parameter.pattern = clonePattern(parameter.pattern, context);
    }
    clone.returnType = substituteType(clone.returnType, context);
    if (clone.body)
      clone.body = cloneBody(*clone.body, context);
    result_.module.hir.functions[functionSlots_.at(item.generated)] =
        std::move(clone);

    if (const auto *sourceMir =
            findMirFunction(input_, HirFunctionId{item.source})) {
      MirFunction mir = *sourceMir;
      mir.hirFunction = HirFunctionId{item.generated};
      mir.name =
          result_.module.hir.functions[functionSlots_.at(item.generated)].name;
      substituteMir(mir, context);
      result_.module.mir.functions[mirSlots_.at(item.generated)] =
          std::move(mir);
    }
  }

  void processDeclaration(const WorkItem &item) {
    const auto *source = findDeclaration(input_, HirDeclarationId{item.source});
    if (source == nullptr)
      return;
    auto context = declarationContext(item, *source);
    HirDeclaration clone = *source;
    clone.id = HirDeclarationId{item.generated};
    clone.name += "$mono$" + shortHash(item.key);
    std::visit(Overloaded{[&](HirStructDeclaration &value) {
                            value.genericParameters.clear();
                            for (auto &field : value.fields)
                              field.type = substituteType(field.type, context);
                          },
                          [&](HirEnumDeclaration &value) {
                            value.genericParameters.clear();
                            for (auto &variant : value.variants)
                              for (auto &field : variant.fields)
                                field.type =
                                    substituteType(field.type, context);
                          },
                          [&](HirTypeAliasDeclaration &value) {
                            value.genericParameters.clear();
                            value.target =
                                substituteType(value.target, context);
                          },
                          [](auto &) {}},
               clone.payload);
    result_.module.hir.declarations[declarationSlots_.at(item.generated)] =
        std::move(clone);
  }

  const SemanticIrModule &input_;
  MonomorphizationLimits limits_;
  MonomorphizationResult result_;
  std::deque<WorkItem> worklist_;
  std::map<std::string, HirFunctionId> functionInstances_;
  std::map<std::string, HirDeclarationId> declarationInstances_;
  std::unordered_map<std::uint32_t, std::size_t> functionSlots_;
  std::unordered_map<std::uint32_t, std::size_t> mirSlots_;
  std::unordered_map<std::uint32_t, std::size_t> declarationSlots_;
  std::uint32_t nextFunction_ = 0;
  std::uint32_t nextDeclaration_ = 0;
  std::uint32_t nextType_ = 0;
  std::uint32_t nextPattern_ = 0;
  std::uint32_t nextExpression_ = 0;
  std::uint32_t nextBody_ = 0;
};

} // namespace

const MonomorphizedFunction *
MonomorphizationResult::find(std::string_view instanceKey) const {
  const auto found =
      std::find_if(functions.begin(), functions.end(),
                   [instanceKey](const MonomorphizedFunction &function) {
                     return function.key == instanceKey;
                   });
  return found == functions.end() ? nullptr : &*found;
}

std::string makeMonomorphizationInstanceKey(
    const SemanticIrModule &module, HirFunctionId function,
    const std::vector<HirGenericArgument> &genericArguments) {
  return functionKey(module, function, genericArguments);
}

std::string
makeMonomorphizationInstanceKey(const SemanticIrModule &module,
                                const MonomorphizationRequest &request) {
  return functionKey(module, request.function, request.genericArguments,
                     request.methodOwner);
}

MonomorphizationResult monomorphize(const SemanticIrModule &module,
                                    const MonomorphizationRequest &request) {
  return Monomorphizer(module, request.limits).run(request);
}

MonomorphizationResult
monomorphize(const SemanticIrModule &module, HirFunctionId function,
             std::vector<HirGenericArgument> genericArguments,
             MonomorphizationLimits limits) {
  return monomorphize(
      module,
      MonomorphizationRequest{function, std::move(genericArguments), limits});
}

} // namespace zeno::stage0::semantic
