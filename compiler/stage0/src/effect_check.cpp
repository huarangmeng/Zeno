#include "effect_check.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace zeno::stage0::semantic {

bool EffectFacts::contains(EffectKind effect) const {
  return effect == EffectKind::MayPanic ? mayPanic : mayAllocate;
}

void EffectFacts::add(EffectKind effect) {
  if (effect == EffectKind::MayPanic)
    mayPanic = true;
  else
    mayAllocate = true;
}

namespace {

struct Node {
  EffectFunction function;
  std::vector<std::size_t> callees;
  EffectFacts direct;
  EffectFacts transitive;
  std::uint32_t component = 0;
};

EffectFacts directEffects(const EffectFunction &function) {
  if (function.kind == EffectFunctionKind::Definition)
    return function.directEffects;

  switch (function.externalSummary) {
  case ExternalEffectSummary::Unknown:
    return {true, true};
  case ExternalEffectSummary::ProvenNoEffect:
    return {};
  case ExternalEffectSummary::DeclaredEffects:
    return function.directEffects;
  }
  return {true, true};
}

void merge(EffectFacts &destination, const EffectFacts &source) {
  destination.mayPanic = destination.mayPanic || source.mayPanic;
  destination.mayAllocate = destination.mayAllocate || source.mayAllocate;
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

EffectDiagnostic violation(const Node &node, EffectKind effect,
                           std::vector<std::string> path) {
  const bool panic = effect == EffectKind::MayPanic;
  EffectDiagnostic diagnostic;
  diagnostic.code = panic ? EffectDiagnosticCode::NoPanicViolation
                          : EffectDiagnosticCode::NoAllocViolation;
  diagnostic.effect = effect;
  diagnostic.function = node.function.name;
  diagnostic.location = node.function.location;
  diagnostic.callPath = std::move(path);
  diagnostic.message = std::string(panic ? "@noPanic" : "@noAlloc") +
                       " function reaches " +
                       (panic ? "a may-panic operation: "
                              : "a may-allocate operation: ") +
                       pathText(diagnostic.callPath);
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
    if (node.function.kind != EffectFunctionKind::Definition)
      continue;
    if (node.function.requirements.noPanic && node.transitive.mayPanic)
      result.diagnostics.push_back(
          violation(node, EffectKind::MayPanic,
                    witnessPath(nodes, index, EffectKind::MayPanic)));
    if (node.function.requirements.noAlloc && node.transitive.mayAllocate)
      result.diagnostics.push_back(
          violation(node, EffectKind::MayAllocate,
                    witnessPath(nodes, index, EffectKind::MayAllocate)));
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
  return result;
}

} // namespace zeno::stage0::semantic
