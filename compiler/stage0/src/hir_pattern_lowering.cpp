#include "hir_pattern_lowering.h"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

struct LoweredPatternInfo {
  HirPatternId id;
  HirPatternRefutability refutability = HirPatternRefutability::Refutable;
  std::vector<HirPatternBinding> bindings;
};

class HirPatternLowerer {
public:
  HirPatternLowerer(const PatternGraph &patterns, LoweringContext &context,
                    const HirPatternResolvers &resolvers)
      : patterns_(patterns), context_(context), resolvers_(resolvers) {
    indexGraph();
  }

  HirPatternLoweringResult lowerRoot(const PatternId &root) {
    HirPatternLoweringResult result;
    const auto lowered = lowerNode(root);
    if (lowered) {
      result.pattern = lowered->id;
      result.refutability = lowered->refutability;
      result.bindings = lowered->bindings;
    }
    result.diagnostics = diagnostics_;
    if (!result.diagnostics.empty()) {
      result.pattern.reset();
      result.refutability.reset();
    }
    return result;
  }

  HirPatternGraphLoweringResult lowerGraph(const StatementGraph &statements) {
    for (const auto &node : patterns_.nodes)
      static_cast<void>(lowerNode(node.id));

    HirPatternGraphLoweringResult result;
    for (const auto &[source, info] : lowered_) {
      result.patterns.emplace(source, info.id);
      result.refutability.emplace(source, info.refutability);
    }
    result.bindings = allBindings_;
    analyzeScopes(statements, result.scopes);
    result.diagnostics = diagnostics_;
    return result;
  }

private:
  void indexGraph() {
    for (const auto &node : patterns_.nodes) {
      const auto [found, inserted] = nodes_.emplace(node.id.value, &node);
      if (node.id.value.empty()) {
        diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                 "pattern id is empty", "id");
        found->second = nullptr;
      } else if (!inserted) {
        diagnose(HirPatternDiagnosticCode::DuplicateNode, node,
                 "duplicate pattern id");
        found->second = nullptr;
      }
    }
    for (const auto &edge : patterns_.edges) {
      if (!nodes_.contains(edge.parent.value) ||
          nodes_[edge.parent.value] == nullptr) {
        diagnoseMissing(edge.parent, edge.role);
      }
      edges_[edge.parent.value].push_back(&edge);
    }
  }

  void diagnose(HirPatternDiagnosticCode code, const PatternNode &node,
                std::string message, std::string role = {},
                std::optional<StatementId> statement = std::nullopt) {
    diagnostics_.push_back({code, node.id, node.kind, std::move(statement),
                            node.origin, std::move(role), std::move(message)});
  }

  void diagnoseMissing(const PatternId &id, std::string role = {},
                       std::optional<StatementId> statement = std::nullopt) {
    diagnostics_.push_back(
        {HirPatternDiagnosticCode::MissingNode,
         id,
         PatternKind::Unknown,
         std::move(statement),
         {},
         std::move(role),
         "pattern graph does not contain the requested node"});
  }

  template <typename T>
  std::optional<T>
  resolve(const PatternNode &node,
          const std::function<std::optional<T>(const PatternNode &)> &resolver,
          std::string_view role) {
    if (!resolver) {
      diagnose(HirPatternDiagnosticCode::MissingResolver, node,
               "required pattern resolver is not installed", std::string(role));
      return std::nullopt;
    }
    auto result = resolver(node);
    if (!result) {
      diagnose(HirPatternDiagnosticCode::UnresolvedPayload, node,
               "pattern resolver did not produce a semantic payload",
               std::string(role));
    }
    return result;
  }

  std::optional<HirConstValue> resolveLiteral(const PatternNode &node,
                                              HirPatternLiteralPart part,
                                              std::string_view role) {
    if (!resolvers_.literal) {
      diagnose(HirPatternDiagnosticCode::MissingResolver, node,
               "required pattern resolver is not installed", std::string(role));
      return std::nullopt;
    }
    auto result = resolvers_.literal(node, part);
    if (!result) {
      diagnose(HirPatternDiagnosticCode::UnresolvedPayload, node,
               "pattern resolver did not produce a semantic payload",
               std::string(role));
    }
    return result;
  }

  const std::vector<const PatternEdge *> &
  edgesFor(const PatternNode &node) const {
    static const std::vector<const PatternEdge *> empty;
    const auto found = edges_.find(node.id.value);
    return found == edges_.end() ? empty : found->second;
  }

  bool noEdges(const PatternNode &node) {
    bool valid = true;
    for (const auto *edge : edgesFor(node)) {
      diagnose(HirPatternDiagnosticCode::UnexpectedChild, node,
               "pattern kind does not accept child edges", edge->role);
      valid = false;
    }
    return valid;
  }

  std::optional<std::vector<const PatternEdge *>>
  orderedEdges(const PatternNode &node, std::string_view role) {
    std::vector<const PatternEdge *> result;
    bool valid = true;
    for (const auto *edge : edgesFor(node)) {
      if (edge->role != role) {
        diagnose(HirPatternDiagnosticCode::UnexpectedChild, node,
                 "pattern edge has an unexpected role", edge->role);
        valid = false;
      } else {
        result.push_back(edge);
      }
    }
    std::sort(result.begin(), result.end(),
              [](const auto *left, const auto *right) {
                return left->index < right->index;
              });
    for (std::size_t index = 0; index < result.size(); ++index) {
      if (index != 0 && result[index - 1]->index == result[index]->index) {
        diagnose(HirPatternDiagnosticCode::DuplicateChildIndex, node,
                 "ordered pattern edges contain a duplicate index",
                 std::string(role));
        valid = false;
      }
      if (result[index]->index != index) {
        diagnose(HirPatternDiagnosticCode::MissingChild, node,
                 "ordered pattern edge indexes must be contiguous",
                 std::string(role));
        valid = false;
      }
    }
    return valid ? std::optional<std::vector<const PatternEdge *>>(
                       std::move(result))
                 : std::nullopt;
  }

  std::optional<std::vector<LoweredPatternInfo>>
  lowerChildren(const PatternNode &node,
                const std::vector<const PatternEdge *> &edges) {
    std::vector<LoweredPatternInfo> result;
    bool valid = true;
    for (const auto *edge : edges) {
      const auto child = lowerNode(edge->child);
      if (child)
        result.push_back(*child);
      else {
        diagnose(HirPatternDiagnosticCode::InvalidChild, node,
                 "child pattern failed to lower", edge->role);
        valid = false;
      }
    }
    return valid ? std::optional<std::vector<LoweredPatternInfo>>(
                       std::move(result))
                 : std::nullopt;
  }

  bool mergeBindings(const PatternNode &node,
                     const std::vector<LoweredPatternInfo> &children,
                     std::vector<HirPatternBinding> &result) {
    std::set<std::string> names;
    bool valid = true;
    for (const auto &child : children) {
      for (const auto &binding : child.bindings) {
        if (!names.insert(binding.name).second) {
          diagnose(HirPatternDiagnosticCode::DuplicateBinding, node,
                   "pattern binds the same name more than once", binding.name);
          valid = false;
        } else {
          result.push_back(binding);
        }
      }
    }
    return valid;
  }

  bool validateOrBindings(const PatternNode &node,
                          const std::vector<LoweredPatternInfo> &alternatives,
                          std::vector<HirPatternBinding> &result) {
    if (alternatives.empty())
      return false;
    const auto signature = [](const auto &bindings) {
      std::map<std::string, HirPatternBinding> value;
      for (const auto &binding : bindings)
        value.emplace(binding.name, binding);
      return value;
    };
    const auto expected = signature(alternatives.front().bindings);
    bool valid = expected.size() == alternatives.front().bindings.size();
    if (!valid)
      diagnose(HirPatternDiagnosticCode::DuplicateBinding, node,
               "or-pattern alternative binds a name more than once");
    for (std::size_t index = 1; index < alternatives.size(); ++index) {
      const auto actual = signature(alternatives[index].bindings);
      if (actual.size() != alternatives[index].bindings.size()) {
        diagnose(HirPatternDiagnosticCode::DuplicateBinding, node,
                 "or-pattern alternative binds a name more than once",
                 "alternative");
        valid = false;
      }
      if (actual.size() != expected.size()) {
        diagnose(HirPatternDiagnosticCode::InconsistentOrBindings, node,
                 "or-pattern alternatives bind different names", "alternative");
        valid = false;
        continue;
      }
      for (const auto &[name, binding] : expected) {
        const auto found = actual.find(name);
        if (found == actual.end()) {
          diagnose(HirPatternDiagnosticCode::InconsistentOrBindings, node,
                   "or-pattern alternatives bind different names", name);
          valid = false;
          continue;
        }
        const auto &other = found->second;
        if (binding.local != other.local || binding.mode != other.mode ||
            binding.access != other.access) {
          diagnose(HirPatternDiagnosticCode::InconsistentOrBindings, node,
                   "or-pattern binding mode, access, and local must agree",
                   name);
          valid = false;
        }
      }
    }
    if (valid)
      result = alternatives.front().bindings;
    return valid;
  }

  std::optional<LoweredPatternInfo>
  emit(const PatternNode &node, SourceSpan span, HirTypeId type,
       HirPatternPayload payload, HirPatternRefutability refutability,
       std::vector<HirPatternBinding> bindings) {
    HirPatternId id;
    if (const auto existing = context_.lookup(node.id)) {
      id = *existing;
    } else {
      id = context_.addPattern(
          HirPattern{{}, std::move(span), type, std::move(payload)});
      context_.bind(node.id, id);
    }
    for (auto &binding : bindings) {
      if (!binding.pattern.valid())
        binding.pattern = id;
    }
    LoweredPatternInfo result{id, refutability, std::move(bindings)};
    lowered_.insert_or_assign(node.id.value, result);
    return result;
  }

  std::optional<LoweredPatternInfo> lowerNode(const PatternId &id) {
    if (const auto done = lowered_.find(id.value); done != lowered_.end())
      return done->second;
    const auto found = nodes_.find(id.value);
    if (found == nodes_.end() || found->second == nullptr) {
      if (found == nodes_.end())
        diagnoseMissing(id);
      return std::nullopt;
    }
    const PatternNode &node = *found->second;
    if (states_[id.value] == 1) {
      diagnose(HirPatternDiagnosticCode::Cycle, node,
               "pattern graph contains a dependency cycle");
      return std::nullopt;
    }
    if (states_[id.value] == 2)
      return std::nullopt;
    states_[id.value] = 1;
    auto result = lowerPayload(node);
    states_[id.value] = 2;
    return result;
  }

  std::optional<LoweredPatternInfo> lowerPayload(const PatternNode &node) {
    if (node.kind == PatternKind::Unknown) {
      diagnose(HirPatternDiagnosticCode::Unsupported, node,
               "unknown pattern kind cannot be lowered");
      return std::nullopt;
    }

    const auto sourceSpan = resolve(node, resolvers_.span, "span");
    const auto sourceType = resolve(node, resolvers_.type, "type");
    if (!sourceSpan || !sourceType)
      return std::nullopt;
    if (!sourceSpan->valid() || !sourceType->valid()) {
      diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
               "pattern span and type must be valid", "header");
      return std::nullopt;
    }

    switch (node.kind) {
    case PatternKind::Unknown:
      break;
    case PatternKind::Wildcard:
      if (!noEdges(node))
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType, HirWildcardPattern{},
                  HirPatternRefutability::Irrefutable, {});
    case PatternKind::Binding: {
      const auto binding = resolve(node, resolvers_.binding, "binding");
      if (!noEdges(node) || !binding)
        return std::nullopt;
      if (node.name.empty()) {
        diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                 "binding pattern name is empty", "name");
        return std::nullopt;
      }
      const bool validAccess = (binding->mode == HirBindingMode::Value &&
                                (binding->access == AccessMode::Read ||
                                 binding->access == AccessMode::Move)) ||
                               (binding->mode == HirBindingMode::Ref &&
                                binding->access == AccessMode::BorrowShared) ||
                               (binding->mode == HirBindingMode::RefMut &&
                                binding->access == AccessMode::BorrowMutable);
      if (!validAccess) {
        diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                 "binding mode and access mode are inconsistent", "binding");
        return std::nullopt;
      }
      HirPatternBinding metadata{node.id,       {},
                                 node.name,     binding->local,
                                 binding->mode, binding->access};
      auto result =
          emit(node, *sourceSpan, *sourceType,
               HirBindingPattern{node.name, binding->mode, std::nullopt},
               HirPatternRefutability::Irrefutable, {metadata});
      if (result) {
        allBindings_.push_back(result->bindings.front());
      }
      return result;
    }
    case PatternKind::Literal: {
      const auto value =
          resolveLiteral(node, HirPatternLiteralPart::Value, "literal");
      if (!noEdges(node) || !value)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirLiteralPattern{{*sourceSpan, *sourceType, *value}},
                  HirPatternRefutability::Refutable, {});
    }
    case PatternKind::Tuple: {
      const auto shape = resolve(node, resolvers_.tuple, "tuple");
      const auto edges = orderedEdges(node, "element");
      if (!shape || !edges)
        return std::nullopt;
      const auto children = lowerChildren(node, *edges);
      if (!children)
        return std::nullopt;
      if (shape->restIndex && *shape->restIndex > children->size()) {
        diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                 "tuple rest index is outside the element sequence", "rest");
        return std::nullopt;
      }
      std::vector<HirPatternId> elements;
      std::vector<HirPatternBinding> bindings;
      bool refutable = false;
      for (const auto &child : *children) {
        elements.push_back(child.id);
        refutable = refutable ||
                    child.refutability == HirPatternRefutability::Refutable;
      }
      if (!mergeBindings(node, *children, bindings))
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirTuplePattern{std::move(elements), shape->restIndex},
                  refutable ? HirPatternRefutability::Refutable
                            : HirPatternRefutability::Irrefutable,
                  std::move(bindings));
    }
    case PatternKind::Struct: {
      const auto structure = resolve(node, resolvers_.structure, "structure");
      const auto edges = orderedEdges(node, "field");
      if (!structure || !edges)
        return std::nullopt;
      const auto children = lowerChildren(node, *edges);
      if (!children)
        return std::nullopt;
      if (!structure->declaration.valid() ||
          structure->fields.size() != edges->size()) {
        diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                 "struct declaration and every field descriptor are required",
                 "structure");
        return std::nullopt;
      }
      std::map<std::size_t, HirResolvedPatternField> fields;
      for (const auto &field : structure->fields) {
        if (field.name.empty() ||
            !fields.emplace(field.edgeIndex, field).second) {
          diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                   "struct field names and edge indexes must be unique",
                   "field");
          return std::nullopt;
        }
      }
      HirStructPattern payload;
      payload.declaration = structure->declaration;
      payload.arguments = structure->genericArguments;
      payload.hasRest = structure->hasRest;
      bool refutable = false;
      for (std::size_t index = 0; index < children->size(); ++index) {
        const auto descriptor = fields.find((*edges)[index]->index);
        if (descriptor == fields.end()) {
          diagnose(HirPatternDiagnosticCode::UnresolvedPayload, node,
                   "struct field descriptor is missing", "field");
          return std::nullopt;
        }
        if (descriptor->second.shorthand &&
            (children->at(index).bindings.size() != 1 ||
             children->at(index).bindings.front().name !=
                 descriptor->second.name)) {
          diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                   "shorthand field must bind the field name", "field");
          return std::nullopt;
        }
        payload.fields.push_back({*sourceSpan, descriptor->second.name,
                                  descriptor->second.declarationIndex,
                                  children->at(index).id,
                                  descriptor->second.shorthand});
        refutable = refutable || children->at(index).refutability ==
                                     HirPatternRefutability::Refutable;
      }
      std::vector<HirPatternBinding> bindings;
      if (!mergeBindings(node, *children, bindings))
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType, std::move(payload),
                  refutable ? HirPatternRefutability::Refutable
                            : HirPatternRefutability::Irrefutable,
                  std::move(bindings));
    }
    case PatternKind::Variant: {
      const auto variant = resolve(node, resolvers_.variant, "variant");
      const auto edges = orderedEdges(node, "payload");
      if (!variant || !edges)
        return std::nullopt;
      const auto children = lowerChildren(node, *edges);
      if (!children)
        return std::nullopt;
      if (!variant->variant.valid() ||
          variant->elements.size() != edges->size()) {
        diagnose(
            HirPatternDiagnosticCode::InvalidPayload, node,
            "variant declaration and every payload descriptor are required",
            "variant");
        return std::nullopt;
      }
      std::map<std::size_t, HirResolvedVariantElement> elements;
      for (const auto &element : variant->elements) {
        if ((element.fieldName && element.fieldName->empty()) ||
            !elements.emplace(element.edgeIndex, element).second) {
          diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                   "variant payload descriptors must have unique indexes",
                   "payload");
          return std::nullopt;
        }
      }
      HirVariantPattern payload;
      payload.variant = variant->variant;
      payload.arguments = variant->genericArguments;
      for (std::size_t index = 0; index < children->size(); ++index) {
        const auto descriptor = elements.find((*edges)[index]->index);
        if (descriptor == elements.end()) {
          diagnose(HirPatternDiagnosticCode::UnresolvedPayload, node,
                   "variant payload descriptor is missing", "payload");
          return std::nullopt;
        }
        if (!descriptor->second.fieldName) {
          if (descriptor->second.shorthand) {
            diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                     "positional variant payload cannot be shorthand",
                     "payload");
            return std::nullopt;
          }
          payload.positional.push_back(children->at(index).id);
        } else {
          if (descriptor->second.shorthand &&
              (children->at(index).bindings.size() != 1 ||
               children->at(index).bindings.front().name !=
                   *descriptor->second.fieldName)) {
            diagnose(HirPatternDiagnosticCode::InvalidPayload, node,
                     "shorthand field must bind the field name", "payload");
            return std::nullopt;
          }
          payload.fields.push_back({*sourceSpan, *descriptor->second.fieldName,
                                    descriptor->second.declarationIndex,
                                    children->at(index).id,
                                    descriptor->second.shorthand});
        }
      }
      std::vector<HirPatternBinding> bindings;
      if (!mergeBindings(node, *children, bindings))
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType, std::move(payload),
                  HirPatternRefutability::Refutable, std::move(bindings));
    }
    case PatternKind::Range: {
      const auto lower = resolveLiteral(node, HirPatternLiteralPart::RangeLower,
                                        "range-lower");
      const auto upper = resolveLiteral(node, HirPatternLiteralPart::RangeUpper,
                                        "range-upper");
      if (!noEdges(node) || !lower || !upper)
        return std::nullopt;
      return emit(node, *sourceSpan, *sourceType,
                  HirRangePattern{{*sourceSpan, *sourceType, *lower},
                                  {*sourceSpan, *sourceType, *upper},
                                  node.inclusiveRange},
                  HirPatternRefutability::Refutable, {});
    }
    case PatternKind::Or: {
      const auto edges = orderedEdges(node, "alternative");
      if (!edges)
        return std::nullopt;
      if (edges->size() < 2) {
        diagnose(HirPatternDiagnosticCode::MissingChild, node,
                 "or-pattern requires at least two alternatives",
                 "alternative");
        return std::nullopt;
      }
      const auto children = lowerChildren(node, *edges);
      if (!children)
        return std::nullopt;
      std::vector<HirPatternBinding> bindings;
      if (!validateOrBindings(node, *children, bindings))
        return std::nullopt;
      std::vector<HirPatternId> alternatives;
      bool irrefutable = false;
      for (const auto &child : *children) {
        alternatives.push_back(child.id);
        irrefutable = irrefutable ||
                      child.refutability == HirPatternRefutability::Irrefutable;
      }
      return emit(node, *sourceSpan, *sourceType,
                  HirOrPattern{std::move(alternatives)},
                  irrefutable ? HirPatternRefutability::Irrefutable
                              : HirPatternRefutability::Refutable,
                  std::move(bindings));
    }
    }
    diagnose(HirPatternDiagnosticCode::Unsupported, node,
             "pattern kind has no HIR lowering implementation");
    return std::nullopt;
  }

  void analyzeScopes(const StatementGraph &statements,
                     std::vector<HirPatternScope> &scopes) {
    std::unordered_map<std::string, const StatementNode *> statementNodes;
    std::unordered_map<std::string, const StatementBodyNode *> bodyNodes;
    for (const auto &statement : statements.nodes) {
      const auto [found, inserted] =
          statementNodes.emplace(statement.id.value, &statement);
      if (!inserted) {
        diagnostics_.push_back(
            {HirPatternDiagnosticCode::DuplicateNode,
             {},
             PatternKind::Unknown,
             statement.id,
             statement.origin,
             "statement",
             "duplicate statement id while deriving pattern scope"});
        found->second = nullptr;
      }
    }
    for (const auto &body : statements.bodyNodes) {
      const auto [found, inserted] = bodyNodes.emplace(body.id.value, &body);
      if (!inserted)
        found->second = nullptr;
    }

    std::unordered_map<std::string, std::vector<const StatementEdge *>> parents;
    for (const auto &edge : statements.edges)
      parents[edge.child.value].push_back(&edge);
    std::unordered_map<std::string, std::vector<const StatementBodyEdge *>>
        childBodies;
    for (const auto &edge : statements.bodyEdges)
      childBodies[edge.parent.value].push_back(&edge);

    const auto oneBody =
        [&](const StatementNode &statement,
            std::string_view role) -> std::optional<StatementBodyId> {
      std::vector<const StatementBodyEdge *> matches;
      for (const auto *edge : childBodies[statement.id.value])
        if (edge->role == role)
          matches.push_back(edge);
      if (matches.empty()) {
        diagnostics_.push_back(
            {HirPatternDiagnosticCode::MissingStatementBody,
             statement.patternId.value_or(PatternId{}), PatternKind::Unknown,
             statement.id, statement.origin, std::string(role),
             "pattern context is missing its typed statement body edge"});
        return std::nullopt;
      }
      if (matches.size() != 1 ||
          !bodyNodes.contains(matches.front()->child.value) ||
          bodyNodes[matches.front()->child.value] == nullptr) {
        diagnostics_.push_back(
            {HirPatternDiagnosticCode::AmbiguousStatementBody,
             statement.patternId.value_or(PatternId{}), PatternKind::Unknown,
             statement.id, statement.origin, std::string(role),
             "pattern context body edge is duplicate or dangling"});
        return std::nullopt;
      }
      return matches.front()->child;
    };

    const auto parentBody =
        [&](const StatementNode &statement) -> std::optional<StatementBodyId> {
      const auto found = parents.find(statement.id.value);
      if (found == parents.end() || found->second.empty()) {
        diagnostics_.push_back(
            {HirPatternDiagnosticCode::MissingStatementBody,
             statement.patternId.value_or(PatternId{}), PatternKind::Unknown,
             statement.id, statement.origin, "parent",
             "pattern statement is not contained by a typed statement body"});
        return std::nullopt;
      }
      if (found->second.size() != 1 ||
          !bodyNodes.contains(found->second.front()->parent.value) ||
          bodyNodes[found->second.front()->parent.value] == nullptr) {
        diagnostics_.push_back(
            {HirPatternDiagnosticCode::AmbiguousStatementBody,
             statement.patternId.value_or(PatternId{}), PatternKind::Unknown,
             statement.id, statement.origin, "parent",
             "pattern statement has a duplicate or dangling parent body"});
        return std::nullopt;
      }
      return found->second.front()->parent;
    };

    for (const auto &statement : statements.nodes) {
      if (!statement.patternId)
        continue;
      const auto lowered = lowered_.find(statement.patternId->value);
      if (lowered == lowered_.end()) {
        if (!nodes_.contains(statement.patternId->value))
          diagnoseMissing(*statement.patternId, "statement-pattern",
                          statement.id);
        continue;
      }
      const auto &pattern = lowered->second;
      HirPatternScope scope;
      scope.statement = statement.id;
      scope.context = statement.kind;
      scope.pattern = pattern.id;
      scope.refutability = pattern.refutability;
      scope.bindings = pattern.bindings;

      std::optional<StatementBodyId> body;
      switch (statement.kind) {
      case StatementKind::Let:
      case StatementKind::Var:
      case StatementKind::Const:
        if (pattern.refutability == HirPatternRefutability::Refutable) {
          diagnostics_.push_back(
              {HirPatternDiagnosticCode::RefutablePattern, *statement.patternId,
               PatternKind::Unknown, statement.id, statement.origin,
               "declaration",
               "local declaration requires an irrefutable pattern"});
          continue;
        }
        body = parentBody(statement);
        scope.kind = HirPatternScopeKind::RemainderOfBody;
        scope.firstStatementIndex = statement.index + 1;
        break;
      case StatementKind::IfPattern:
        body = oneBody(statement, "then");
        scope.kind = HirPatternScopeKind::ChildBody;
        break;
      case StatementKind::WhilePattern:
      case StatementKind::For:
        body = oneBody(statement, "body");
        scope.kind = HirPatternScopeKind::ChildBody;
        break;
      case StatementKind::MatchArm: {
        body = oneBody(statement, "arm");
        const auto parent = parentBody(statement);
        bool belongsToMatch = false;
        if (parent) {
          for (const auto &candidate : statements.bodyEdges) {
            if (candidate.child == *parent && candidate.role == "match") {
              const auto owner = statementNodes.find(candidate.parent.value);
              belongsToMatch = owner != statementNodes.end() &&
                               owner->second != nullptr &&
                               owner->second->kind == StatementKind::Match;
              if (belongsToMatch)
                break;
            }
          }
        }
        if (!belongsToMatch) {
          diagnostics_.push_back(
              {HirPatternDiagnosticCode::InvalidPatternContext,
               *statement.patternId, PatternKind::Unknown, statement.id,
               statement.origin, "match",
               "match-arm pattern is not contained by a typed match body"});
          body.reset();
        }
        scope.kind = HirPatternScopeKind::GuardAndChildBody;
        scope.visibleInGuard = true;
        break;
      }
      default:
        diagnostics_.push_back(
            {HirPatternDiagnosticCode::InvalidPatternContext,
             *statement.patternId, PatternKind::Unknown, statement.id,
             statement.origin, "statement-pattern",
             "statement kind does not define a pattern binding scope"});
        continue;
      }
      if (body) {
        scope.body = *body;
        scopes.push_back(std::move(scope));
      }
    }
  }

  const PatternGraph &patterns_;
  LoweringContext &context_;
  const HirPatternResolvers &resolvers_;
  std::unordered_map<std::string, const PatternNode *> nodes_;
  std::unordered_map<std::string, std::vector<const PatternEdge *>> edges_;
  std::unordered_map<std::string, int> states_;
  std::unordered_map<std::string, LoweredPatternInfo> lowered_;
  std::vector<HirPatternBinding> allBindings_;
  std::vector<HirPatternDiagnostic> diagnostics_;
};

} // namespace

HirPatternLoweringResult lowerHirPattern(const PatternGraph &patterns,
                                         const PatternId &root,
                                         LoweringContext &context,
                                         const HirPatternResolvers &resolvers) {
  return HirPatternLowerer(patterns, context, resolvers).lowerRoot(root);
}

HirPatternGraphLoweringResult
lowerHirPatterns(const PatternGraph &patterns, const StatementGraph &statements,
                 LoweringContext &context,
                 const HirPatternResolvers &resolvers) {
  return HirPatternLowerer(patterns, context, resolvers).lowerGraph(statements);
}

} // namespace zeno::stage0::semantic
