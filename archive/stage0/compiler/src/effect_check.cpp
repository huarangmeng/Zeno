#include "effect_check.h"

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace zeno::stage0::semantic {

std::string_view effectKindName(EffectKind effect) {
  switch (effect) {
  case EffectKind::MayPanic:
    return "Panic";
  case EffectKind::MayAllocate:
    return "Alloc";
  case EffectKind::MayIo:
    return "IO";
  case EffectKind::MayBlock:
    return "Block";
  case EffectKind::MaySync:
    return "Sync";
  case EffectKind::MayState:
    return "State";
  }
  return "Unknown";
}

std::string_view effectDiagnosticErrorCode(EffectDiagnosticCode code) {
  switch (code) {
  case EffectDiagnosticCode::NoAllocViolation:
    return "E0305";
  case EffectDiagnosticCode::NoPanicViolation:
    return "E0306";
  case EffectDiagnosticCode::PureViolation:
    return "E0307";
  case EffectDiagnosticCode::NoBlockViolation:
    return "E0308";
  case EffectDiagnosticCode::TotalViolation:
    return "E0309";
  case EffectDiagnosticCode::InterfaceEffectViolation:
    return "E0313";
  case EffectDiagnosticCode::InvalidMayTarget:
    return "E0310";
  default:
    return "E0203";
  }
}

std::optional<EffectKind> parseEffectKind(std::string_view name) {
  if (name == "Panic")
    return EffectKind::MayPanic;
  if (name == "Alloc")
    return EffectKind::MayAllocate;
  if (name == "IO" || name == "Io")
    return EffectKind::MayIo;
  if (name == "Block")
    return EffectKind::MayBlock;
  if (name == "Sync")
    return EffectKind::MaySync;
  if (name == "State")
    return EffectKind::MayState;
  return std::nullopt;
}

constexpr std::array kAllEffects{
    EffectKind::MayPanic, EffectKind::MayAllocate, EffectKind::MayIo,
    EffectKind::MayBlock, EffectKind::MaySync,    EffectKind::MayState};

bool EffectFacts::contains(EffectKind effect) const {
  switch (effect) {
  case EffectKind::MayPanic:
    return mayPanic;
  case EffectKind::MayAllocate:
    return mayAllocate;
  case EffectKind::MayIo:
    return mayIo;
  case EffectKind::MayBlock:
    return mayBlock;
  case EffectKind::MaySync:
    return maySync;
  case EffectKind::MayState:
    return mayState;
  }
  return false;
}

void EffectFacts::add(EffectKind effect) {
  switch (effect) {
  case EffectKind::MayPanic:
    mayPanic = true;
    return;
  case EffectKind::MayAllocate:
    mayAllocate = true;
    return;
  case EffectKind::MayIo:
    mayIo = true;
    return;
  case EffectKind::MayBlock:
    mayBlock = true;
    return;
  case EffectKind::MaySync:
    maySync = true;
    return;
  case EffectKind::MayState:
    mayState = true;
    return;
  }
}

bool EffectFacts::empty() const {
  for (const auto effect : kAllEffects)
    if (contains(effect))
      return false;
  return true;
}

bool EffectFacts::isSubsetOf(const EffectFacts &allowed) const {
  for (const auto effect : kAllEffects)
    if (contains(effect) && !allowed.contains(effect))
      return false;
  return true;
}

void EffectFacts::merge(const EffectFacts &other) {
  for (const auto effect : kAllEffects)
    if (other.contains(effect))
      add(effect);
}

namespace {

struct Node {
  EffectFunction function;
  std::vector<std::size_t> callees;
  EffectFacts direct;
  EffectFacts transitive;
  std::uint32_t component = 0;
};

EffectFacts allEffects() {
  EffectFacts result;
  for (const auto effect : kAllEffects)
    result.add(effect);
  return result;
}

EffectFacts allowedInterfaceEffects(const EffectFunction &function) {
  EffectFacts allowed =
      function.mayBound ? *function.mayBound : EffectFacts{};
  // Interface methods allow Panic unless @NoPanic prohibits it. @May(...) only
  // widens non-panic effects.
  if (!function.requirements.noPanic)
    allowed.mayPanic = true;
  else if (function.mayBound && function.mayBound->mayPanic)
    allowed.mayPanic = true;
  return allowed;
}

EffectFacts directEffects(const EffectFunction &function) {
  if (function.kind == EffectFunctionKind::Definition)
    return function.directEffects;

  if (function.kind == EffectFunctionKind::InterfaceMethod)
    return allowedInterfaceEffects(function);

  switch (function.externalSummary) {
  case ExternalEffectSummary::Unknown:
    return allEffects();
  case ExternalEffectSummary::ProvenNoEffect:
    return {};
  case ExternalEffectSummary::DeclaredEffects:
    if (function.mayBound)
      return *function.mayBound;
    return function.directEffects;
  }
  return allEffects();
}

void merge(EffectFacts &destination, const EffectFacts &source) {
  destination.merge(source);
}

std::string pathText(const std::vector<std::string> &path) {
  std::ostringstream out;
  for (std::size_t index = 0; index < path.size(); ++index) {
    if (index != 0)
      out << " -> ";
    out << path[index];
  }
  return out.str();
}

std::vector<std::string> witnessPath(const std::vector<Node> &nodes,
                                     std::size_t root, EffectKind effect) {
  std::vector<bool> visited(nodes.size(), false);
  std::vector<std::optional<std::size_t>> parent(nodes.size());
  std::queue<std::size_t> pending;
  visited[root] = true;
  pending.push(root);

  std::optional<std::size_t> witness;
  while (!pending.empty()) {
    const auto current = pending.front();
    pending.pop();
    if (nodes[current].direct.contains(effect)) {
      witness = current;
      break;
    }
    for (const auto callee : nodes[current].callees) {
      if (visited[callee] || !nodes[callee].transitive.contains(effect))
        continue;
      visited[callee] = true;
      parent[callee] = current;
      pending.push(callee);
    }
  }

  if (!witness)
    return {nodes[root].function.name};

  std::vector<std::string> reversed;
  for (std::optional<std::size_t> current = witness; current;
       current = parent[*current])
    reversed.push_back(nodes[*current].function.name);
  return {reversed.rbegin(), reversed.rend()};
}

EffectDiagnostic makeDiagnostic(EffectDiagnosticCode code, EffectKind effect,
                                const Node &node,
                                std::vector<std::string> path,
                                std::string message) {
  EffectDiagnostic diagnostic;
  diagnostic.code = code;
  diagnostic.effect = effect;
  diagnostic.function = node.function.name;
  diagnostic.location = node.function.location;
  diagnostic.callPath = std::move(path);
  diagnostic.message = std::move(message);
  return diagnostic;
}

} // namespace

EffectCheckResult checkEffects(const EffectCheckInput &input) {
  EffectCheckResult result;
  std::map<std::string, EffectFunction> uniqueFunctions;

  for (const auto &function : input.functions) {
    const auto [found, inserted] =
        uniqueFunctions.emplace(function.name, function);
    if (!inserted) {
      result.diagnostics.push_back(
          {EffectDiagnosticCode::DuplicateFunction,
           EffectKind::MayPanic,
           function.name,
           function.location,
           {function.name},
           "duplicate function in effect graph: " + function.name});
    }
  }

  // @May is only meaningful on interface methods and externals. A normal
  // function's effects are always inferred; writing @May there is E0310.
  for (const auto &[name, function] : uniqueFunctions) {
    if (!function.mayBound)
      continue;
    if (function.kind == EffectFunctionKind::Definition) {
      result.diagnostics.push_back(
          {EffectDiagnosticCode::InvalidMayTarget,
           EffectKind::MayPanic,
           function.name,
           function.location,
           {function.name},
           "@May is only allowed on interface methods and external functions: " +
               name});
    } else if (function.requirements.noPanic &&
               function.mayBound->mayPanic) {
      result.diagnostics.push_back(
          {EffectDiagnosticCode::InvalidMayTarget,
           EffectKind::MayPanic,
           function.name,
           function.location,
           {function.name},
           "@May(Panic) conflicts with @NoPanic on " + name});
    }
  }

  std::set<std::string> syntheticExternals;
  for (const auto &call : input.calls) {
    if (!uniqueFunctions.contains(call.caller)) {
      result.diagnostics.push_back(
          {EffectDiagnosticCode::UnknownCaller,
           EffectKind::MayPanic,
           call.caller,
           call.location,
           {call.caller, call.callee},
           "call edge has unknown caller: " + call.caller});
      continue;
    }
    if (!uniqueFunctions.contains(call.callee))
      syntheticExternals.insert(call.callee);
  }
  for (const auto &name : syntheticExternals) {
    EffectFunction external;
    external.name = name;
    external.kind = EffectFunctionKind::External;
    external.externalSummary = ExternalEffectSummary::Unknown;
    uniqueFunctions.emplace(name, std::move(external));
  }

  std::vector<Node> nodes;
  std::map<std::string, std::size_t> nodeByName;
  nodes.reserve(uniqueFunctions.size());
  for (const auto &[name, function] : uniqueFunctions) {
    nodeByName.emplace(name, nodes.size());
    nodes.push_back({function, {}, directEffects(function), {}, 0});
  }

  for (const auto &call : input.calls) {
    const auto caller = nodeByName.find(call.caller);
    const auto callee = nodeByName.find(call.callee);
    if (caller == nodeByName.end() || callee == nodeByName.end())
      continue;
    nodes[caller->second].callees.push_back(callee->second);
  }
  for (auto &node : nodes) {
    std::sort(node.callees.begin(), node.callees.end(), [&](auto left,
                                                            auto right) {
      return nodes[left].function.name < nodes[right].function.name;
    });
    node.callees.erase(std::unique(node.callees.begin(), node.callees.end()),
                       node.callees.end());
  }

  // Tarjan SCCs collapse recursion before effect propagation.
  std::vector<int> discovery(nodes.size(), -1);
  std::vector<int> lowLink(nodes.size(), -1);
  std::vector<std::size_t> stack;
  std::vector<bool> onStack(nodes.size(), false);
  std::vector<std::vector<std::size_t>> components;
  int nextDiscovery = 0;
  std::function<void(std::size_t)> visit = [&](std::size_t node) {
    discovery[node] = lowLink[node] = nextDiscovery++;
    stack.push_back(node);
    onStack[node] = true;
    for (const auto callee : nodes[node].callees) {
      if (discovery[callee] == -1) {
        visit(callee);
        lowLink[node] = std::min(lowLink[node], lowLink[callee]);
      } else if (onStack[callee]) {
        lowLink[node] = std::min(lowLink[node], discovery[callee]);
      }
    }
    if (lowLink[node] != discovery[node])
      return;
    components.emplace_back();
    while (true) {
      const auto member = stack.back();
      stack.pop_back();
      onStack[member] = false;
      components.back().push_back(member);
      if (member == node)
        break;
    }
  };
  for (std::size_t node = 0; node < nodes.size(); ++node) {
    if (discovery[node] == -1)
      visit(node);
  }

  std::sort(components.begin(), components.end(), [&](const auto &left,
                                                       const auto &right) {
    const auto minimumName = [&](const auto &component) {
      return std::min_element(component.begin(), component.end(),
                              [&](auto a, auto b) {
        return nodes[a].function.name < nodes[b].function.name;
      });
    };
    return nodes[*minimumName(left)].function.name <
           nodes[*minimumName(right)].function.name;
  });

  std::vector<EffectFacts> componentEffects(components.size());
  std::vector<std::set<std::size_t>> componentCallees(components.size());
  for (std::size_t component = 0; component < components.size(); ++component) {
    for (const auto member : components[component])
      nodes[member].component = static_cast<std::uint32_t>(component);
  }
  for (std::size_t component = 0; component < components.size(); ++component) {
    for (const auto member : components[component]) {
      merge(componentEffects[component], nodes[member].direct);
      for (const auto callee : nodes[member].callees) {
        const auto target = nodes[callee].component;
        if (target != component)
          componentCallees[component].insert(target);
      }
    }
  }

  std::vector<bool> propagated(components.size(), false);
  std::function<EffectFacts(std::size_t)> propagate =
      [&](std::size_t component) {
        if (propagated[component])
          return componentEffects[component];
        propagated[component] = true;
        for (const auto callee : componentCallees[component])
          merge(componentEffects[component], propagate(callee));
        return componentEffects[component];
      };
  for (std::size_t component = 0; component < components.size(); ++component)
    propagate(component);

  for (auto &node : nodes)
    node.transitive = componentEffects[node.component];

  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const auto &node = nodes[index];
    result.functions.push_back(
        {node.function.name, node.transitive, node.component});
    if (node.function.kind != EffectFunctionKind::Definition &&
        node.function.kind != EffectFunctionKind::InterfaceMethod)
      continue;
    // An unannotated external is not a definition and cannot satisfy a hard
    // requirement; requirements on definitions/interfaces are checked here.
    const auto &requirements = node.function.requirements;
    const auto emit = [&](EffectDiagnosticCode code, EffectKind effect) {
      auto path = witnessPath(nodes, index, effect);
      std::string requirementName;
      switch (code) {
      case EffectDiagnosticCode::NoPanicViolation: requirementName = "@NoPanic"; break;
      case EffectDiagnosticCode::NoAllocViolation: requirementName = "@NoAlloc"; break;
      case EffectDiagnosticCode::NoBlockViolation: requirementName = "@NoBlock"; break;
      case EffectDiagnosticCode::PureViolation: requirementName = "@Pure"; break;
      case EffectDiagnosticCode::TotalViolation: requirementName = "@Total"; break;
      default: requirementName = "effect"; break;
      }
      auto message = requirementName + " function " + node.function.name +
                     " reaches " + std::string(effectKindName(effect)) +
                     " via " + pathText(path);
      result.diagnostics.push_back(makeDiagnostic(code, effect, node,
                                                  std::move(path),
                                                  std::move(message)));
    };

    if (requirements.noPanic && node.transitive.mayPanic)
      emit(EffectDiagnosticCode::NoPanicViolation, EffectKind::MayPanic);
    if (requirements.noAlloc && node.transitive.mayAllocate)
      emit(EffectDiagnosticCode::NoAllocViolation, EffectKind::MayAllocate);
    if (requirements.noBlock && node.transitive.mayBlock)
      emit(EffectDiagnosticCode::NoBlockViolation, EffectKind::MayBlock);
    if (requirements.pure) {
      if (node.transitive.mayIo)
        emit(EffectDiagnosticCode::PureViolation, EffectKind::MayIo);
      if (node.transitive.mayState)
        emit(EffectDiagnosticCode::PureViolation, EffectKind::MayState);
      if (node.transitive.maySync)
        emit(EffectDiagnosticCode::PureViolation, EffectKind::MaySync);
    }
    if (requirements.total) {
      const auto &component = components[node.component];
      const bool recursive =
          component.size() > 1 ||
          std::find(node.callees.begin(), node.callees.end(), index) !=
              node.callees.end();
      if (recursive) {
        result.diagnostics.push_back(
            {EffectDiagnosticCode::TotalViolation, EffectKind::MayPanic,
             node.function.name, node.function.location,
             {node.function.name, node.function.name},
             "@Total function participates in a recursive call cycle: " +
                 node.function.name});
      } else {
        for (const auto callee : node.callees) {
          const auto &calleeFunction = nodes[callee].function;
          if (calleeFunction.kind == EffectFunctionKind::Definition &&
              !calleeFunction.requirements.total) {
            result.diagnostics.push_back(
                {EffectDiagnosticCode::TotalViolation, EffectKind::MayPanic,
                 node.function.name, node.function.location,
                 {node.function.name, calleeFunction.name},
                 "@Total function calls non-@Total function " +
                     calleeFunction.name});
          }
        }
      }
    }
  }

  // Interface implementations cannot exceed the interface allowance.
  for (const auto &edge : input.implementations) {
    const auto implementation = nodeByName.find(edge.implementation);
    const auto interfaceMethod = nodeByName.find(edge.interfaceMethod);
    if (implementation == nodeByName.end() ||
        interfaceMethod == nodeByName.end()) {
      result.diagnostics.push_back(
          {EffectDiagnosticCode::UnknownImplementation,
           EffectKind::MayPanic,
           edge.implementation,
           edge.location,
           {edge.implementation, edge.interfaceMethod},
           "implementation edge references an unknown function"});
      continue;
    }
    const auto &allowedNode = nodes[interfaceMethod->second];
    if (allowedNode.function.kind != EffectFunctionKind::InterfaceMethod) {
      result.diagnostics.push_back(
          {EffectDiagnosticCode::UnknownImplementation,
           EffectKind::MayPanic,
           edge.implementation,
           edge.location,
           {edge.implementation, edge.interfaceMethod},
           "implementation target is not an interface method: " +
               edge.interfaceMethod});
      continue;
    }
    const auto &allowed = allowedNode.transitive;
    const auto &implementationNode = nodes[implementation->second];
    for (const auto effect : kAllEffects) {
      if (!implementationNode.transitive.contains(effect) ||
          allowed.contains(effect))
        continue;
      auto diagnostic =
          makeDiagnostic(EffectDiagnosticCode::InterfaceEffectViolation,
                         effect, implementationNode,
                         witnessPath(nodes, implementation->second, effect),
                         std::string("implementation ") +
                             implementationNode.function.name +
                             " reaches " + std::string(effectKindName(effect)) +
                             " outside interface method " +
                             allowedNode.function.name + " upper bound");
      result.diagnostics.push_back(std::move(diagnostic));
    }
  }

  std::sort(result.diagnostics.begin(), result.diagnostics.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.location.file, left.location.offset,
                              left.function, left.code, left.callPath,
                              left.message) <
                     std::tie(right.location.file, right.location.offset,
                              right.function, right.code, right.callPath,
                              right.message);
            });
  std::sort(result.functions.begin(), result.functions.end(),
            [](const auto &left, const auto &right) {
              return left.function < right.function;
            });
  return result;
}

} // namespace zeno::stage0::semantic
