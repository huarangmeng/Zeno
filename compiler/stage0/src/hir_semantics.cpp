#include "hir_semantics.h"

#include <algorithm>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace zeno::stage0::semantic {

bool isViewKind(HirViewKind kind) { return kind != HirViewKind::None; }

HirViewKind mergeViewKinds(HirViewKind left, HirViewKind right) {
  const auto rank = [](HirViewKind value) {
    switch (value) {
    case HirViewKind::None:
      return 0;
    case HirViewKind::Shared:
      return 1;
    case HirViewKind::Exclusive:
      return 2;
    case HirViewKind::Guard:
      return 3;
    }
    return 0;
  };
  return rank(left) >= rank(right) ? left : right;
}

namespace {

class Classifier {
public:
  explicit Classifier(const HirModule &module) {
    for (const auto &declaration : module.declarations)
      declarations_.try_emplace(declaration.id.value, &declaration);
    for (const auto &type : module.types)
      types_.try_emplace(type.id.value, &type);
  }

  HirTypeFacts classify(HirTypeId id) {
    const auto found = cache_.find(id.value);
    if (found != cache_.end())
      return found->second;
    if (!id.valid() || !visiting_.insert(id.value).second)
      return {};
    const auto *node = findType(id);
    HirTypeFacts facts;
    if (node == nullptr) {
      facts.copy = false;
      facts.escapable = false;
    } else {
      facts = classifyPayload(*node);
    }
    facts.escapable = facts.view == HirViewKind::None;
    visiting_.erase(id.value);
    cache_.emplace(id.value, facts);
    return facts;
  }

  HirTypeFacts classifyDeclarationTarget(HirDeclarationId id) {
    const auto found = declarations_.find(id.value);
    if (found == declarations_.end()) {
      HirTypeFacts unknown;
      unknown.copy = false;
      unknown.escapable = false;
      return unknown;
    }
    const auto &declaration = *found->second;
    if (const auto *alias =
            std::get_if<HirTypeAliasDeclaration>(&declaration.payload))
      return classify(alias->target);
    if (std::holds_alternative<HirEnumDeclaration>(declaration.payload)) {
      HirTypeFacts facts;
      const auto &enumeration =
          std::get<HirEnumDeclaration>(declaration.payload);
      facts.copy = enumeration.isCopy;
      return facts;
    }
    return {};
  }

private:
  const HirType *findType(HirTypeId id) const {
    if (!id.valid())
      return nullptr;
    const auto found = types_.find(id.value);
    return found == types_.end() ? nullptr : found->second;
  }

  const HirDeclaration *findDeclaration(HirDeclarationId id) const {
    if (!id.valid())
      return nullptr;
    const auto found = declarations_.find(id.value);
    return found == declarations_.end() ? nullptr : found->second;
  }

  HirTypeFacts classifyNamed(const HirNamedType &named) {
    HirTypeFacts facts;
    const auto *declaration = findDeclaration(named.declaration);
    if (declaration == nullptr) {
      facts.copy = false;
      facts.escapable = false;
      return facts;
    }
    if (const auto *alias =
            std::get_if<HirTypeAliasDeclaration>(&declaration->payload)) {
      facts = classify(alias->target);
    } else if (const auto *structure =
                   std::get_if<HirStructDeclaration>(
                       &declaration->payload)) {
      const auto role = structure->builtinRole;
      switch (role) {
      case HirBuiltinTypeRole::Text:
      case HirBuiltinTypeRole::Slice:
        facts.view = HirViewKind::Shared;
        facts.copy = true;
        break;
      case HirBuiltinTypeRole::MutSlice:
        facts.view = HirViewKind::Exclusive;
        facts.copy = false;
        break;
      case HirBuiltinTypeRole::MutexGuard:
      case HirBuiltinTypeRole::TaskGroup:
        facts.view = HirViewKind::Guard;
        facts.copy = false;
        break;
      case HirBuiltinTypeRole::MapSlot:
        facts.copy = true;
        break;
      case HirBuiltinTypeRole::String:
      case HirBuiltinTypeRole::Box:
      case HirBuiltinTypeRole::Shared:
      case HirBuiltinTypeRole::Mutex:
      case HirBuiltinTypeRole::Map:
      case HirBuiltinTypeRole::Vec:
      case HirBuiltinTypeRole::Buffer:
        facts.copy = structure->isCopy;
        break;
      case HirBuiltinTypeRole::Option:
      case HirBuiltinTypeRole::Result:
        facts.copy = true;
        break;
      default:
        facts.view = structure->viewKind;
        facts.copy = structure->isCopy;
        break;
      }
      if (structure->viewKind != HirViewKind::None)
        facts.view = mergeViewKinds(facts.view, structure->viewKind);
      if (facts.view == HirViewKind::Exclusive ||
          facts.view == HirViewKind::Guard)
        facts.copy = false;

      const auto propagateArgument = [&](const HirTypeFacts &argument) {
        facts.view = mergeViewKinds(facts.view, argument.view);
        if (role == HirBuiltinTypeRole::Option ||
            role == HirBuiltinTypeRole::Result)
          facts.copy = facts.copy && argument.copy;
        if (facts.view == HirViewKind::Exclusive ||
            facts.view == HirViewKind::Guard)
          facts.copy = false;
      };
      for (const auto &argument : named.arguments) {
        if (const auto *typeArgument =
                std::get_if<HirTypeGenericArgument>(&argument))
          propagateArgument(classify(typeArgument->type));
        else if (const auto *constArgument =
                     std::get_if<HirConstGenericArgument>(&argument))
          propagateArgument(classify(constArgument->type));
      }
      // View structs can only copy when explicitly marked copy; generic
      // wrappers such as Option/Result derive copy from their arguments.
      if (facts.view != HirViewKind::None && structure->viewKind != HirViewKind::None &&
          !structure->isCopy)
        facts.copy = false;
    } else if (const auto *enumeration =
                   std::get_if<HirEnumDeclaration>(&declaration->payload)) {
      facts.copy = enumeration->isCopy;
    } else {
      facts.copy = false;
    }
    return facts;
  }

  HirTypeFacts classifyPayload(const HirType &node) {
    return std::visit(
        [&](const auto &payload) -> HirTypeFacts {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, HirPrimitiveType>) {
            HirTypeFacts facts;
            switch (payload.kind) {
            case HirPrimitiveKind::String:
              facts.view = HirViewKind::Shared;
              facts.copy = true;
              facts.scalar = false;
              break;
            case HirPrimitiveKind::Unit:
            case HirPrimitiveKind::Never:
              facts.scalar = true;
              facts.copy = true;
              break;
            default:
              facts.scalar = true;
              facts.copy = true;
              break;
            }
            return facts;
          } else if constexpr (std::is_same_v<Payload, HirNamedType>) {
            return classifyNamed(payload);
          } else if constexpr (std::is_same_v<Payload, HirTupleType>) {
            HirTypeFacts facts;
            for (const auto element : payload.elements) {
              const auto child = classify(element);
              facts.view = mergeViewKinds(facts.view, child.view);
              facts.copy = facts.copy && child.copy;
            }
            if (facts.view == HirViewKind::Exclusive ||
                facts.view == HirViewKind::Guard)
              facts.copy = false;
            return facts;
          } else if constexpr (std::is_same_v<Payload, HirArrayType>) {
            HirTypeFacts facts = classify(payload.element);
            facts.scalar = false;
            if (facts.view == HirViewKind::Exclusive ||
                facts.view == HirViewKind::Guard)
              facts.copy = false;
            return facts;
          } else if constexpr (std::is_same_v<Payload, HirSliceType>) {
            HirTypeFacts facts;
            facts.view = payload.mutableSlice ? HirViewKind::Exclusive
                                              : HirViewKind::Shared;
            facts.copy = !payload.mutableSlice;
            facts.scalar = false;
            return facts;
          } else if constexpr (std::is_same_v<Payload, HirReferenceType>) {
            HirTypeFacts facts;
            facts.view = payload.access == AccessMode::BorrowMutable
                             ? HirViewKind::Exclusive
                             : HirViewKind::Shared;
            facts.copy = payload.access != AccessMode::BorrowMutable;
            return facts;
          } else if constexpr (std::is_same_v<Payload, HirFunctionType>) {
            HirTypeFacts facts;
            facts.copy = true;
            return facts;
          } else {
            return HirTypeFacts{};
          }
        },
        node.payload);
  }

  std::unordered_map<std::uint32_t, const HirDeclaration *> declarations_;
  std::unordered_map<std::uint32_t, const HirType *> types_;
  std::unordered_map<std::uint32_t, HirTypeFacts> cache_;
  std::unordered_set<std::uint32_t> visiting_;
};

} // namespace

HirTypeFacts queryHirTypeFacts(const HirModule &module, HirTypeId type) {
  Classifier classifier(module);
  return classifier.classify(type);
}

HirViewKind hirViewKind(const HirModule &module, HirTypeId type) {
  return queryHirTypeFacts(module, type).view;
}

bool hirIsCopy(const HirModule &module, HirTypeId type) {
  return queryHirTypeFacts(module, type).copy;
}

bool hirIsScalar(const HirModule &module, HirTypeId type) {
  return queryHirTypeFacts(module, type).scalar;
}

bool hirIsEscapable(const HirModule &module, HirTypeId type) {
  return queryHirTypeFacts(module, type).escapable;
}

bool hirTypeContainsView(const HirModule &module, HirTypeId type) {
  return isViewKind(hirViewKind(module, type));
}

HirBuiltinTypeRole hirBuiltinRoleOfDeclaration(const HirDeclaration &declaration) {
  if (const auto *structure =
          std::get_if<HirStructDeclaration>(&declaration.payload))
    return structure->builtinRole;
  return HirBuiltinTypeRole::None;
}

bool isProjectionWrapper(HirBuiltinTypeRole role) {
  return role == HirBuiltinTypeRole::Box || role == HirBuiltinTypeRole::Shared ||
         role == HirBuiltinTypeRole::MutexGuard;
}

std::optional<HirTypeId> hirProjectedValueType(const HirModule &module,
                                               HirTypeId type,
                                               bool *alwaysReadOnly) {
  if (alwaysReadOnly != nullptr)
    *alwaysReadOnly = false;
  const auto *node = module.find(type);
  if (node == nullptr)
    return std::nullopt;
  const auto *named = std::get_if<HirNamedType>(&node->payload);
  if (named == nullptr)
    return std::nullopt;
  const auto *declaration = module.find(named->declaration);
  if (declaration == nullptr)
    return std::nullopt;
  const auto *structure =
      std::get_if<HirStructDeclaration>(&declaration->payload);
  if (structure == nullptr)
    return std::nullopt;
  if (!isProjectionWrapper(structure->builtinRole) &&
      !structure->autoProjectValue)
    return std::nullopt;
  if (alwaysReadOnly != nullptr)
    *alwaysReadOnly = structure->builtinRole == HirBuiltinTypeRole::Shared;
  for (const auto &argument : named->arguments)
    if (const auto *typeArgument =
            std::get_if<HirTypeGenericArgument>(&argument))
      return typeArgument->type;
  if (structure->autoProjectValue) {
    const auto found = std::find_if(
        structure->fields.begin(), structure->fields.end(),
        [](const HirFieldDeclaration &field) { return field.name == "value"; });
    if (found != structure->fields.end())
      return found->type;
  }
  return std::nullopt;
}

bool hirFunctionReturnsView(const HirModule &module,
                            const HirFunction &function) {
  return hirTypeContainsView(module, function.returnType);
}

std::vector<HirSourcePath>
defaultHirReturnSources(const HirModule &module, const HirFunction &function) {
  std::vector<HirSourcePath> sources;
  if (!hirFunctionReturnsView(module, function))
    return sources;
  if (function.returnMode != HirReturnMode::Owned)
    return sources;
  const auto add = [&](std::uint32_t index, bool self) {
    HirSourcePath path;
    path.parameter = index;
    path.self = self;
    path.span = function.span;
    sources.push_back(std::move(path));
  };
  const auto excluded = [&](const HirParameter &parameter) {
    if (parameter.access == AccessMode::Move) {
      const auto view = hirViewKind(module, parameter.type);
      // move non-guard views transfer their source; move owners and move
      // guards are forbidden as sources.
      return view == HirViewKind::None || view == HirViewKind::Guard;
    }
    return false;
  };
  std::optional<std::uint32_t> selfIndex;
  for (std::uint32_t index = 0; index < function.parameters.size(); ++index)
    if (function.parameters[index].isSelf) {
      selfIndex = index;
      break;
    }
  if (selfIndex) {
    const auto &receiver = function.parameters[*selfIndex];
    if (receiver.access != AccessMode::Move) {
      add(*selfIndex, true);
      return sources;
    }
    const auto receiverView = hirViewKind(module, receiver.type);
    if (isViewKind(receiverView) && receiverView != HirViewKind::Guard) {
      add(*selfIndex, true);
      for (std::uint32_t index = 0; index < function.parameters.size(); ++index) {
        if (index == *selfIndex)
          continue;
        const auto &parameter = function.parameters[index];
        if (hirIsScalar(module, parameter.type) || excluded(parameter))
          continue;
        add(index, false);
      }
      return sources;
    }
  }
  for (std::uint32_t index = 0; index < function.parameters.size(); ++index) {
    const auto &parameter = function.parameters[index];
    if (hirIsScalar(module, parameter.type) || excluded(parameter))
      continue;
    add(index, parameter.isSelf);
  }
  return sources;
}

std::vector<HirSourcePath>
effectiveHirReturnSources(const HirModule &module,
                          const HirFunction &function) {
  if (function.hasExplicitFrom)
    return function.returnSources;
  return defaultHirReturnSources(module, function);
}

} // namespace zeno::stage0::semantic
