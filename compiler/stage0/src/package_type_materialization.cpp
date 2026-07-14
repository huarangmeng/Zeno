#include "package_type_materialization.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace zeno::stage0::semantic {
namespace {

using Scope = std::tuple<std::string, std::string, std::string>;
using NodeKey = std::tuple<std::string, std::string, std::string, std::string>;
using ModuleName = std::tuple<std::string, std::string, std::string>;

Scope scopeOf(const AstOrigin &origin) {
  return {origin.file, origin.module, origin.owner};
}

NodeKey keyOf(const AstOrigin &origin, std::string_view id) {
  return {origin.file, origin.module, origin.owner, std::string(id)};
}

ScopedTypeId scopedType(const AstOrigin &origin, const TypeId &id) {
  return {origin.file, origin.module, origin.owner, id};
}

std::string upperAscii(std::string value) {
  for (char &character : value) {
    character =
        static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
  }
  return value;
}

constexpr std::string_view kPrimitiveNames[] = {
    "Bool", "Char", "I8",    "I16",   "I32", "I64", "U8",   "U16",
    "U32",  "U64",  "ISize", "USize", "F32", "F64", "Unit", "Never",
};

bool isPrimitiveName(std::string_view name) {
  return std::find(std::begin(kPrimitiveNames), std::end(kPrimitiveNames),
                   name) != std::end(kPrimitiveNames);
}

std::optional<std::string> primitiveName(const TypeNode &node) {
  if (node.kind == TypeKind::Unit)
    return std::string("Unit");
  if (node.kind != TypeKind::Path)
    return std::nullopt;
  std::string name = node.name;
  if (node.path && !node.path->absolute && node.path->segments.size() == 1)
    name = node.path->segments.front().value;
  if (!isPrimitiveName(name))
    return std::nullopt;
  return name;
}

std::optional<std::string> pathName(const AstPath &path) {
  if (path.segments.empty())
    return std::nullopt;
  return path.segments.back().value;
}

class Materializer {
public:
  Materializer(const DeclarationGraph &declarations, const TypeGraph &types,
               const PatternGraph &patterns, const ExpressionGraph &expressions,
               const StatementGraph &statements) {
    result_.declarations = declarations;
    result_.types = types;
    result_.patterns = patterns;
    result_.expressions = expressions;
    result_.statements = statements;
  }

  PackageTypeMaterializationResult run() {
    validateScopedIds();
    canonicalizePrimitives();
    rebuildIndexes();
    validateRelations();
    materializeNominalTypes();
    rebuildIndexes();
    seedDeclarationsAndPatterns();

    bool changed = true;
    const std::size_t limit = result_.expressions.nodes.size() * 4U +
                              result_.patterns.nodes.size() * 3U +
                              result_.statements.nodes.size() * 2U + 16U;
    for (std::size_t pass = 0; changed && pass < limit; ++pass) {
      changed = false;
      changed = materializeStatements() || changed;
      changed = materializeExpressions() || changed;
      changed = materializeStatements() || changed;
      changed = materializePatterns() || changed;
    }

    diagnoseUnresolved();
    rewriteCanonicalReferences();
    sortOutput();
    return std::move(result_);
  }

private:
  PackageTypeMaterializationResult result_;
  std::map<NodeKey, std::size_t> typeIndex_;
  std::map<NodeKey, std::size_t> expressionIndex_;
  std::map<NodeKey, std::size_t> patternIndex_;
  std::map<NodeKey, std::size_t> statementIndex_;
  std::map<NodeKey, std::size_t> declarationIndex_;
  std::map<NodeKey, NodeKey> canonical_;
  std::map<ModuleName, std::vector<std::size_t>> declarationsByName_;
  std::map<NodeKey, TypeId> bindings_;
  std::map<NodeKey, TypeId> nominalTypes_;
  std::set<std::tuple<PackageTypeDiagnosticCode, NodeKey, std::string>>
      emittedDiagnostics_;

  template <typename Node, typename Id>
  void validateIds(const std::vector<Node> &nodes, const Id Node::*idMember,
                   std::string_view graphName) {
    std::set<NodeKey> keys;
    for (const auto &node : nodes) {
      const NodeKey key = keyOf(node.origin, (node.*idMember).value);
      if (!keys.insert(key).second) {
        diagnose(PackageTypeDiagnosticCode::DuplicateScopedId, node.origin,
                 (node.*idMember).value,
                 std::string(graphName) + " has a duplicate scoped ID");
      }
    }
  }

  void validateScopedIds() {
    validateIds(result_.declarations.nodes, &DeclarationNode::id,
                "declaration graph");
    validateIds(result_.types.nodes, &TypeNode::id, "type graph");
    validateIds(result_.patterns.nodes, &PatternNode::id, "pattern graph");
    validateIds(result_.expressions.nodes, &ExpressionNode::id,
                "expression graph");
    validateIds(result_.statements.nodes, &StatementNode::id,
                "statement graph");
  }

  void diagnose(PackageTypeDiagnosticCode code, const AstOrigin &origin,
                std::string nodeId, std::string message) {
    const auto key = std::tuple{code, keyOf(origin, nodeId), message};
    if (!emittedDiagnostics_.insert(key).second)
      return;
    result_.diagnostics.push_back(
        {code, origin, std::move(nodeId), std::move(message)});
  }

  void canonicalizePrimitives() {
    using PrimitiveKey = std::tuple<Scope, std::string>;
    std::map<PrimitiveKey, std::vector<std::size_t>> groups;
    for (std::size_t index = 0; index < result_.types.nodes.size(); ++index) {
      const auto primitive = primitiveName(result_.types.nodes[index]);
      if (primitive)
        groups[{scopeOf(result_.types.nodes[index].origin), *primitive}]
            .push_back(index);
    }

    std::set<std::size_t> removed;
    for (auto &[group, indexes] : groups) {
      static_cast<void>(group);
      std::sort(indexes.begin(), indexes.end(),
                [&](std::size_t left, std::size_t right) {
                  return result_.types.nodes[left].id.value <
                         result_.types.nodes[right].id.value;
                });
      const TypeNode &canonicalNode = result_.types.nodes[indexes.front()];
      const NodeKey canonicalKey =
          keyOf(canonicalNode.origin, canonicalNode.id.value);
      canonical_[canonicalKey] = canonicalKey;
      for (std::size_t position = 1; position < indexes.size(); ++position) {
        const TypeNode &duplicate = result_.types.nodes[indexes[position]];
        const NodeKey duplicateKey =
            keyOf(duplicate.origin, duplicate.id.value);
        canonical_[duplicateKey] = canonicalKey;
        removed.insert(indexes[position]);
        result_.canonicalizations.push_back(
            {scopedType(duplicate.origin, duplicate.id),
             scopedType(canonicalNode.origin, canonicalNode.id)});
      }
    }

    if (removed.empty())
      return;
    std::vector<TypeNode> nodes;
    nodes.reserve(result_.types.nodes.size() - removed.size());
    for (std::size_t index = 0; index < result_.types.nodes.size(); ++index) {
      if (!removed.contains(index))
        nodes.push_back(std::move(result_.types.nodes[index]));
    }
    result_.types.nodes = std::move(nodes);
    result_.types.edges.erase(
        std::remove_if(result_.types.edges.begin(), result_.types.edges.end(),
                       [&](const TypeEdge &edge) {
                         const NodeKey parent =
                             keyOf(edge.origin, edge.parent.value);
                         return canonical_.contains(parent) &&
                                canonical_.at(parent) != parent;
                       }),
        result_.types.edges.end());
    rewriteCanonicalReferences();
  }

  template <typename Node, typename Id>
  static void indexNodes(const std::vector<Node> &nodes,
                         const Id Node::*idMember,
                         std::map<NodeKey, std::size_t> &index) {
    index.clear();
    for (std::size_t position = 0; position < nodes.size(); ++position)
      index.emplace(
          keyOf(nodes[position].origin, (nodes[position].*idMember).value),
          position);
  }

  void rebuildIndexes() {
    indexNodes(result_.types.nodes, &TypeNode::id, typeIndex_);
    indexNodes(result_.expressions.nodes, &ExpressionNode::id,
               expressionIndex_);
    indexNodes(result_.patterns.nodes, &PatternNode::id, patternIndex_);
    indexNodes(result_.statements.nodes, &StatementNode::id, statementIndex_);
    indexNodes(result_.declarations.nodes, &DeclarationNode::id,
               declarationIndex_);
    declarationsByName_.clear();
    for (std::size_t index = 0; index < result_.declarations.nodes.size();
         ++index) {
      const auto &node = result_.declarations.nodes[index];
      declarationsByName_[{node.origin.file, node.origin.module, node.name}]
          .push_back(index);
    }
  }

  void validateRelations() {
    std::set<NodeKey> expressionBodies;
    std::set<NodeKey> statementBodies;
    for (const auto &node : result_.expressions.bodyNodes)
      expressionBodies.insert(keyOf(node.origin, node.id.value));
    for (const auto &node : result_.statements.bodyNodes)
      statementBodies.insert(keyOf(node.origin, node.id.value));

    for (const auto &edge : result_.declarations.edges) {
      if (!declarationIndex_.contains(keyOf(edge.origin, edge.parent.value)) ||
          !declarationIndex_.contains(keyOf(edge.origin, edge.child.value))) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value,
                 "declaration edge has a dangling scoped endpoint");
      }
    }
    for (const auto &edge : result_.declarations.typeEdges) {
      if (!declarationIndex_.contains(keyOf(edge.origin, edge.parent.value)) ||
          !resolveTypeKey(edge.origin, edge.child, false)) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value,
                 "declaration type edge has a dangling scoped endpoint");
      }
    }
    for (const auto &edge : result_.types.edges) {
      if (!resolveTypeKey(edge.origin, edge.parent, false) ||
          !resolveTypeKey(edge.origin, edge.child, false)) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value, "type edge has a dangling scoped endpoint");
      }
      if (edge.childRole.kind == AstChildRoleKind::Unknown) {
        diagnose(PackageTypeDiagnosticCode::InvalidChildRole, edge.origin,
                 edge.parent.value,
                 "type edge requires a structured childRole");
      }
    }
    for (const auto &edge : result_.patterns.edges) {
      if (!patternIndex_.contains(keyOf(edge.origin, edge.parent.value)) ||
          !patternIndex_.contains(keyOf(edge.origin, edge.child.value))) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value,
                 "pattern edge has a dangling scoped endpoint");
      }
      if (edge.childRole.kind == AstChildRoleKind::Unknown) {
        diagnose(PackageTypeDiagnosticCode::InvalidChildRole, edge.origin,
                 edge.parent.value,
                 "pattern edge requires a structured childRole");
      }
    }
    for (const auto &edge : result_.expressions.edges) {
      const bool parent =
          expressionIndex_.contains(keyOf(edge.origin, edge.parent.value));
      const bool child = std::visit(
          [&](const auto &id) {
            using Id = std::decay_t<decltype(id)>;
            if constexpr (std::is_same_v<Id, ExpressionId>)
              return expressionIndex_.contains(keyOf(edge.origin, id.value));
            else
              return expressionBodies.contains(keyOf(edge.origin, id.value));
          },
          edge.child);
      if (!parent || !child) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value,
                 "expression edge has a dangling scoped endpoint");
      }
      if (edge.childRole.kind == AstChildRoleKind::Unknown) {
        diagnose(PackageTypeDiagnosticCode::InvalidChildRole, edge.origin,
                 edge.parent.value,
                 "expression edge requires a structured childRole");
      }
    }
    for (const auto &edge : result_.statements.edges) {
      if (!statementBodies.contains(keyOf(edge.origin, edge.parent.value)) ||
          !statementIndex_.contains(keyOf(edge.origin, edge.child.value))) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.child.value,
                 "statement edge has a dangling scoped endpoint");
      }
    }
    for (const auto &edge : result_.statements.expressionEdges) {
      if (!statementIndex_.contains(keyOf(edge.origin, edge.parent.value)) ||
          !expressionIndex_.contains(keyOf(edge.origin, edge.child.value))) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value,
                 "statement expression edge has a dangling scoped endpoint");
      }
    }
    for (const auto &edge : result_.statements.bodyEdges) {
      if (!statementIndex_.contains(keyOf(edge.origin, edge.parent.value)) ||
          !statementBodies.contains(keyOf(edge.origin, edge.child.value))) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
                 edge.parent.value,
                 "statement body edge has a dangling scoped endpoint");
      }
    }
  }

  std::optional<NodeKey> resolveTypeKey(const AstOrigin &origin,
                                        const TypeId &id, bool report = true) {
    NodeKey exact = keyOf(origin, id.value);
    if (const auto canonical = canonical_.find(exact);
        canonical != canonical_.end())
      exact = canonical->second;
    if (typeIndex_.contains(exact))
      return exact;

    std::vector<NodeKey> candidates;
    for (const auto &[key, index] : typeIndex_) {
      static_cast<void>(index);
      if (std::get<0>(key) == origin.file &&
          std::get<1>(key) == origin.module && std::get<3>(key) == id.value) {
        candidates.push_back(key);
      }
    }
    if (candidates.size() == 1)
      return candidates.front();
    if (report) {
      diagnose(candidates.empty()
                   ? PackageTypeDiagnosticCode::MissingType
                   : PackageTypeDiagnosticCode::AmbiguousReference,
               origin, id.value,
               candidates.empty() ? "TypeId does not resolve in this module"
                                  : "TypeId is ambiguous across owner scopes");
    }
    return std::nullopt;
  }

  std::optional<TypeId> canonicalType(const AstOrigin &origin, const TypeId &id,
                                      bool report = true) {
    const auto key = resolveTypeKey(origin, id, report);
    if (!key)
      return std::nullopt;
    return result_.types.nodes[typeIndex_.at(*key)].id;
  }

  const TypeNode *typeNode(const AstOrigin &origin, const TypeId &id,
                           bool report = true) {
    const auto key = resolveTypeKey(origin, id, report);
    return key ? &result_.types.nodes[typeIndex_.at(*key)] : nullptr;
  }

  bool sameType(const AstOrigin &leftOrigin, const TypeId &left,
                const AstOrigin &rightOrigin, const TypeId &right) {
    const auto leftKey = resolveTypeKey(leftOrigin, left);
    const auto rightKey = resolveTypeKey(rightOrigin, right);
    return leftKey && rightKey && *leftKey == *rightKey;
  }

  TypeId ensurePrimitive(const AstOrigin &origin, std::string name) {
    for (const auto &[key, index] : typeIndex_) {
      const TypeNode &node = result_.types.nodes[index];
      if (std::get<0>(key) == origin.file &&
          std::get<1>(key) == origin.module &&
          std::get<2>(key) == origin.owner &&
          primitiveName(node) == std::optional{name}) {
        return node.id;
      }
    }
    for (const auto &[key, index] : typeIndex_) {
      const TypeNode &node = result_.types.nodes[index];
      if (std::get<0>(key) == origin.file &&
          std::get<1>(key) == origin.module &&
          primitiveName(node) == std::optional{name}) {
        return node.id;
      }
    }

    TypeNode node;
    node.origin = origin;
    node.id = uniqueTypeId(origin, "materialized." + name);
    node.kind = name == "Unit" ? TypeKind::Unit : TypeKind::Path;
    if (node.kind == TypeKind::Path) {
      node.name = name;
      node.path = AstPath{false, {AstName{name}}};
    }
    result_.types.nodes.push_back(node);
    rebuildIndexes();
    return node.id;
  }

  TypeId uniqueTypeId(const AstOrigin &origin, std::string base) const {
    std::string candidate = std::move(base);
    std::size_t suffix = 0;
    while (typeIndex_.contains(keyOf(origin, candidate)))
      candidate = candidate.substr(0, candidate.find('#')) + "#" +
                  std::to_string(++suffix);
    return TypeId{candidate};
  }

  static std::optional<std::string> expressionName(const ExpressionNode &node) {
    if (node.name && !node.name->empty())
      return node.name->value;
    if (node.path)
      return pathName(*node.path);
    return std::nullopt;
  }

  std::vector<const ExpressionEdge *>
  expressionChildren(const ExpressionNode &node, AstChildRoleKind role) const {
    std::vector<const ExpressionEdge *> result;
    for (const auto &edge : result_.expressions.edges) {
      if (keyOf(edge.origin, edge.parent.value) ==
              keyOf(node.origin, node.id.value) &&
          edge.childRole.kind == role) {
        result.push_back(&edge);
      }
    }
    std::sort(
        result.begin(), result.end(), [](const auto *left, const auto *right) {
          return std::tuple{left->childRole.index.value_or(0),
                            left->childRole.name ? left->childRole.name->value
                                                 : std::string{}} <
                 std::tuple{right->childRole.index.value_or(0),
                            right->childRole.name ? right->childRole.name->value
                                                  : std::string{}};
        });
    return result;
  }

  ExpressionNode *expressionChild(const ExpressionEdge &edge,
                                  const AstOrigin &parentOrigin) {
    const auto *id = std::get_if<ExpressionId>(&edge.child);
    if (!id) {
      diagnose(PackageTypeDiagnosticCode::InvalidChildRole, edge.origin,
               edge.parent.value,
               "type-bearing childRole must reference an expression node");
      return nullptr;
    }
    const NodeKey exact = keyOf(edge.origin, id->value);
    auto found = expressionIndex_.find(exact);
    if (found == expressionIndex_.end())
      found = expressionIndex_.find(keyOf(parentOrigin, id->value));
    if (found == expressionIndex_.end()) {
      diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin, id->value,
               "expression edge references a missing scoped child");
      return nullptr;
    }
    return &result_.expressions.nodes[found->second];
  }

  PatternNode *patternChild(const PatternEdge &edge,
                            const AstOrigin &parentOrigin) {
    auto found = patternIndex_.find(keyOf(edge.origin, edge.child.value));
    if (found == patternIndex_.end())
      found = patternIndex_.find(keyOf(parentOrigin, edge.child.value));
    if (found == patternIndex_.end()) {
      diagnose(PackageTypeDiagnosticCode::InvalidGraph, edge.origin,
               edge.child.value,
               "pattern edge references a missing scoped child");
      return nullptr;
    }
    return &result_.patterns.nodes[found->second];
  }

  std::vector<const PatternEdge *>
  patternChildren(const PatternNode &node, AstChildRoleKind role) const {
    std::vector<const PatternEdge *> result;
    for (const auto &edge : result_.patterns.edges) {
      if (keyOf(edge.origin, edge.parent.value) ==
              keyOf(node.origin, node.id.value) &&
          edge.childRole.kind == role) {
        result.push_back(&edge);
      }
    }
    std::sort(
        result.begin(), result.end(), [](const auto *left, const auto *right) {
          return std::tuple{left->childRole.index.value_or(left->index),
                            left->childRole.name ? left->childRole.name->value
                                                 : std::string{}} <
                 std::tuple{right->childRole.index.value_or(right->index),
                            right->childRole.name ? right->childRole.name->value
                                                  : std::string{}};
        });
    return result;
  }

  std::optional<TypeId> declarationType(const DeclarationNode &node) {
    if (node.declaredType)
      return canonicalType(node.origin, *node.declaredType);
    for (const auto &edge : result_.declarations.typeEdges) {
      if (keyOf(edge.origin, edge.parent.value) ==
          keyOf(node.origin, node.id.value)) {
        return canonicalType(edge.origin, edge.child);
      }
    }
    return std::nullopt;
  }

  std::optional<std::size_t>
  uniqueDeclaration(std::string_view name, const AstOrigin &origin,
                    DeclarationKind first,
                    DeclarationKind second = DeclarationKind::Unknown) {
    const auto found = declarationsByName_.find(
        {origin.file, origin.module, std::string(name)});
    if (found == declarationsByName_.end())
      return std::nullopt;
    std::vector<std::size_t> candidates;
    for (const std::size_t index : found->second) {
      const auto kind = result_.declarations.nodes[index].kind;
      if (kind == first ||
          (second != DeclarationKind::Unknown && kind == second))
        candidates.push_back(index);
    }
    if (candidates.size() == 1)
      return candidates.front();
    if (candidates.size() > 1) {
      diagnose(PackageTypeDiagnosticCode::AmbiguousReference, origin,
               std::string(name),
               "declaration name is ambiguous in this module");
    }
    return std::nullopt;
  }

  void materializeNominalTypes() {
    for (auto &declaration : result_.declarations.nodes) {
      if (declaration.kind != DeclarationKind::Struct &&
          declaration.kind != DeclarationKind::Enum)
        continue;
      std::optional<TypeId> nominal = declarationType(declaration);
      if (!nominal) {
        std::vector<const TypeNode *> candidates;
        for (const auto &node : result_.types.nodes) {
          if (node.origin.file == declaration.origin.file &&
              node.origin.module == declaration.origin.module &&
              node.kind == TypeKind::Path && node.name == declaration.name)
            candidates.push_back(&node);
        }
        if (candidates.size() == 1)
          nominal = candidates.front()->id;
      }
      if (!nominal) {
        TypeNode node;
        node.origin = declaration.origin;
        node.id = uniqueTypeId(declaration.origin,
                               "materialized.nominal." + declaration.id.value);
        node.kind = TypeKind::Path;
        node.name = declaration.name;
        node.path = AstPath{false, {AstName{declaration.name}}};
        result_.types.nodes.push_back(node);
        nominal = node.id;
      }
      declaration.declaredType = *nominal;
      nominalTypes_[keyOf(declaration.origin, declaration.id.value)] = *nominal;
    }
  }

  void seedDeclarationsAndPatterns() {
    for (auto &declaration : result_.declarations.nodes) {
      const auto type = declarationType(declaration);
      if (declaration.declaredType && type)
        declaration.declaredType = *type;
      if (declaration.pattern && type) {
        auto pattern = patternIndex_.find(
            keyOf(declaration.origin, declaration.pattern->value));
        if (pattern == patternIndex_.end()) {
          // Declaration-to-pattern references are cross-graph IDs. The
          // producer may give the pattern its lexical owner while the
          // declaration retains its module owner, so accept a unique match in
          // the same file/module without weakening duplicate scope isolation.
          for (auto candidate = patternIndex_.begin();
               candidate != patternIndex_.end(); ++candidate) {
            const auto &[file, module, owner, id] = candidate->first;
            static_cast<void>(owner);
            if (file != declaration.origin.file ||
                module != declaration.origin.module ||
                id != declaration.pattern->value)
              continue;
            if (pattern != patternIndex_.end()) {
              pattern = patternIndex_.end();
              break;
            }
            pattern = candidate;
          }
        }
        if (pattern != patternIndex_.end())
          assignPatternType(result_.patterns.nodes[pattern->second], *type,
                            declaration.origin);
      }
      if ((declaration.kind == DeclarationKind::ValueParameter ||
           declaration.kind == DeclarationKind::ReceiverParameter) &&
          type) {
        bindings_[keyOf(declaration.origin, declaration.name)] = *type;
      }
    }
  }

  std::optional<TypeId> literalType(const AstOrigin &origin,
                                    const AstLiteral &literal,
                                    ExpressionKind kind) {
    std::string requested;
    const std::string suffix = upperAscii(literal.suffix);
    if (!suffix.empty()) {
      if (suffix == "ISIZE")
        requested = "ISize";
      else if (suffix == "USIZE")
        requested = "USize";
      else {
        for (const auto primitive : kPrimitiveNames) {
          if (upperAscii(std::string(primitive)) == suffix) {
            requested = std::string(primitive);
            break;
          }
        }
      }
    } else {
      switch (kind) {
      case ExpressionKind::LiteralInt:
        requested = "I32";
        break;
      case ExpressionKind::LiteralFloat:
        requested = "F64";
        break;
      case ExpressionKind::LiteralBool:
        requested = "Bool";
        break;
      case ExpressionKind::LiteralChar:
        requested = "Char";
        break;
      default:
        break;
      }
    }
    if (requested.empty() ||
        (kind == ExpressionKind::LiteralFloat && requested != "F32" &&
         requested != "F64") ||
        (kind == ExpressionKind::LiteralBool && requested != "Bool") ||
        (kind == ExpressionKind::LiteralChar && requested != "Char")) {
      return std::nullopt;
    }
    return ensurePrimitive(origin, requested);
  }

  bool assignExpressionType(ExpressionNode &node, const TypeId &type,
                            const AstOrigin &typeOrigin) {
    const auto canonical = canonicalType(typeOrigin, type);
    if (!canonical)
      return false;
    if (!node.type) {
      node.type = *canonical;
      return true;
    }
    if (!sameType(node.origin, *node.type, typeOrigin, *canonical)) {
      diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
               node.id.value, "expression constraints require different types");
    }
    return false;
  }

  bool assignPatternType(PatternNode &node, const TypeId &type,
                         const AstOrigin &typeOrigin) {
    const auto canonical = canonicalType(typeOrigin, type);
    if (!canonical)
      return false;
    if (!node.type) {
      node.type = *canonical;
      if (node.kind == PatternKind::Binding) {
        const auto name = node.binding ? node.binding->value : node.name;
        if (!name.empty())
          bindings_[keyOf(node.origin, name)] = *canonical;
      }
      return true;
    }
    if (!sameType(node.origin, *node.type, typeOrigin, *canonical)) {
      diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
               node.id.value, "pattern constraints require different types");
    }
    return false;
  }

  bool materializeStatements() {
    bool changed = false;
    for (auto &statement : result_.statements.nodes) {
      if (statement.kind != StatementKind::Val &&
          statement.kind != StatementKind::Var &&
          statement.kind != StatementKind::Const &&
          statement.kind != StatementKind::Try)
        continue;
      std::optional<ExpressionId> initializer =
          statement.kind == StatementKind::Try ? std::nullopt
                                                : statement.expression;
      if (statement.kind == StatementKind::Try) {
        const auto edge = std::find_if(
            result_.statements.expressionEdges.begin(),
            result_.statements.expressionEdges.end(), [&](const auto &item) {
              return keyOf(item.origin, item.parent.value) ==
                         keyOf(statement.origin, statement.id.value) &&
                     item.role == "value" && item.index == 0;
            });
        if (edge != result_.statements.expressionEdges.end())
          initializer = edge->child;
      }
      if (!initializer) {
        std::vector<ExpressionId> candidates;
        for (const auto &edge : result_.statements.expressionEdges) {
          if (keyOf(edge.origin, edge.parent.value) ==
              keyOf(statement.origin, statement.id.value))
            candidates.push_back(edge.child);
        }
        if (candidates.size() == 1)
          initializer = candidates.front();
      }
      if (!initializer)
        continue;
      const auto found =
          expressionIndex_.find(keyOf(statement.origin, initializer->value));
      if (found == expressionIndex_.end()) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, statement.origin,
                 statement.id.value,
                 "binding initializer does not resolve in its owner scope");
        continue;
      }
      auto &expression = result_.expressions.nodes[found->second];
      if (statement.typeId && !expression.type)
        changed = assignExpressionType(expression, *statement.typeId,
                                       statement.origin) ||
                  changed;
      if (!statement.typeId && expression.type) {
        statement.typeId = *canonicalType(expression.origin, *expression.type);
        changed = true;
      }
      if (statement.typeId && expression.type &&
          !sameType(statement.origin, *statement.typeId, expression.origin,
                    *expression.type)) {
        diagnose(PackageTypeDiagnosticCode::TypeMismatch, statement.origin,
                 statement.id.value,
                 "binding annotation does not match initializer type");
      }
      if (!statement.patternId || !statement.typeId)
        continue;
      auto pattern = patternIndex_.find(
          keyOf(statement.origin, statement.patternId->value));
      if (pattern == patternIndex_.end()) {
        for (auto candidate = patternIndex_.begin();
             candidate != patternIndex_.end(); ++candidate) {
          const auto &[file, module, owner, id] = candidate->first;
          static_cast<void>(owner);
          if (file != statement.origin.file ||
              module != statement.origin.module ||
              id != statement.patternId->value)
            continue;
          if (pattern != patternIndex_.end()) {
            pattern = patternIndex_.end();
            break;
          }
          pattern = candidate;
        }
      }
      if (pattern == patternIndex_.end()) {
        diagnose(PackageTypeDiagnosticCode::InvalidGraph, statement.origin,
                 statement.patternId->value,
                 "binding statement references a missing pattern");
        continue;
      }
      changed = assignPatternType(result_.patterns.nodes[pattern->second],
                                  *statement.typeId, statement.origin) ||
                changed;
    }
    return changed;
  }

  std::optional<TypeId> nameType(const ExpressionNode &node,
                                 std::string_view name) {
    if (const auto binding = bindings_.find(keyOf(node.origin, name));
        binding != bindings_.end())
      return binding->second;
    std::optional<TypeId> moduleBinding;
    for (const auto &[key, type] : bindings_) {
      const auto &[file, module, owner, bindingName] = key;
      static_cast<void>(owner);
      if (file != node.origin.file || module != node.origin.module ||
          bindingName != name)
        continue;
      if (moduleBinding && *moduleBinding != type)
        return std::nullopt;
      moduleBinding = type;
    }
    if (moduleBinding)
      return moduleBinding;
    const auto function = uniqueDeclaration(
        name, node.origin, DeclarationKind::Function, DeclarationKind::Extern);
    if (function)
      return declarationType(result_.declarations.nodes[*function]);
    return std::nullopt;
  }

  static bool isComparison(ExpressionOperator operation) {
    return operation == ExpressionOperator::Equal ||
           operation == ExpressionOperator::NotEqual ||
           operation == ExpressionOperator::Less ||
           operation == ExpressionOperator::LessEqual ||
           operation == ExpressionOperator::Greater ||
           operation == ExpressionOperator::GreaterEqual;
  }

  static bool isLogical(ExpressionOperator operation) {
    return operation == ExpressionOperator::LogicalAnd ||
           operation == ExpressionOperator::LogicalOr;
  }

  bool inferBinary(ExpressionNode &node) {
    const auto leftEdges = expressionChildren(node, AstChildRoleKind::Left);
    const auto rightEdges = expressionChildren(node, AstChildRoleKind::Right);
    if (leftEdges.size() != 1 || rightEdges.size() != 1 || !node.operation) {
      diagnose(
          PackageTypeDiagnosticCode::InvalidChildRole, node.origin,
          node.id.value,
          "binary expression requires one structured left and right child");
      return false;
    }
    ExpressionNode *left = expressionChild(*leftEdges.front(), node.origin);
    ExpressionNode *right = expressionChild(*rightEdges.front(), node.origin);
    if (!left || !right)
      return false;
    bool changed = false;
    if (left->type && !right->type)
      changed =
          assignExpressionType(*right, *left->type, left->origin) || changed;
    if (right->type && !left->type)
      changed =
          assignExpressionType(*left, *right->type, right->origin) || changed;
    if (left->type && right->type &&
        !sameType(left->origin, *left->type, right->origin, *right->type)) {
      diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
               node.id.value, "binary operands have different types");
      return changed;
    }
    if (isComparison(*node.operation) || node.kind == ExpressionKind::Compare) {
      changed = assignExpressionType(node, ensurePrimitive(node.origin, "Bool"),
                                     node.origin) ||
                changed;
    } else if (isLogical(*node.operation)) {
      const TypeId boolean = ensurePrimitive(node.origin, "Bool");
      changed = assignExpressionType(*left, boolean, node.origin) || changed;
      changed = assignExpressionType(*right, boolean, node.origin) || changed;
      changed = assignExpressionType(node, boolean, node.origin) || changed;
    } else if (left->type) {
      changed =
          assignExpressionType(node, *left->type, left->origin) || changed;
    }
    return changed;
  }

  std::optional<TypeId> nominalForName(const AstOrigin &origin,
                                       std::string_view name,
                                       DeclarationKind kind) {
    const auto declaration = uniqueDeclaration(name, origin, kind);
    if (!declaration)
      return std::nullopt;
    const auto &node = result_.declarations.nodes[*declaration];
    const auto found = nominalTypes_.find(keyOf(node.origin, node.id.value));
    return found == nominalTypes_.end() ? declarationType(node)
                                        : std::optional<TypeId>{found->second};
  }

  std::optional<TypeId> aggregateExpressionType(ExpressionNode &node) {
    std::optional<std::string> name = expressionName(node);
    if (!name && node.path)
      name = pathName(*node.path);
    if (!name)
      return std::nullopt;
    if (node.kind == ExpressionKind::StructLiteral)
      return nominalForName(node.origin, *name, DeclarationKind::Struct);
    if (node.kind == ExpressionKind::VariantLiteral ||
        node.kind == ExpressionKind::VariantValue) {
      if (node.path && node.path->segments.size() >= 2)
        name = node.path->segments[node.path->segments.size() - 2].value;
      return nominalForName(node.origin, *name, DeclarationKind::Enum);
    }
    return std::nullopt;
  }

  std::vector<std::size_t>
  declarationChildren(const DeclarationNode &parent,
                      std::initializer_list<DeclarationKind> kinds) const {
    std::vector<std::pair<std::size_t, std::size_t>> ordered;
    for (const auto &edge : result_.declarations.edges) {
      if (keyOf(edge.origin, edge.parent.value) !=
          keyOf(parent.origin, parent.id.value))
        continue;
      const auto child =
          declarationIndex_.find(keyOf(edge.origin, edge.child.value));
      if (child == declarationIndex_.end())
        continue;
      const auto kind = result_.declarations.nodes[child->second].kind;
      if (std::find(kinds.begin(), kinds.end(), kind) != kinds.end())
        ordered.emplace_back(edge.index, child->second);
    }
    std::sort(ordered.begin(), ordered.end());
    std::vector<std::size_t> result;
    for (const auto &[index, child] : ordered) {
      static_cast<void>(index);
      result.push_back(child);
    }
    return result;
  }

  bool propagateExpressionFields(ExpressionNode &node,
                                 const DeclarationNode &aggregate,
                                 std::initializer_list<DeclarationKind> kinds) {
    std::map<std::string, const DeclarationNode *> fields;
    std::vector<const DeclarationNode *> positional;
    for (const auto index : declarationChildren(aggregate, kinds)) {
      const auto &field = result_.declarations.nodes[index];
      fields.emplace(field.name, &field);
      positional.push_back(&field);
    }
    const auto edges = expressionChildren(node, AstChildRoleKind::Field);
    bool changed = false;
    for (std::size_t index = 0; index < edges.size(); ++index) {
      const DeclarationNode *field = nullptr;
      if (edges[index]->childRole.name) {
        const auto found = fields.find(edges[index]->childRole.name->value);
        if (found != fields.end())
          field = found->second;
      } else if (edges[index]->childRole.index &&
                 *edges[index]->childRole.index < positional.size()) {
        field = positional[*edges[index]->childRole.index];
      } else if (index < positional.size()) {
        field = positional[index];
      }
      ExpressionNode *child = expressionChild(*edges[index], node.origin);
      if (!field || !child) {
        diagnose(PackageTypeDiagnosticCode::InvalidChildRole, node.origin,
                 node.id.value,
                 "aggregate field edge does not resolve to a declared field");
        continue;
      }
      if (const auto type = declarationType(*field))
        changed = assignExpressionType(*child, *type, field->origin) || changed;
    }
    return changed;
  }

  bool inferNamedAggregate(ExpressionNode &node) {
    const auto rootType = aggregateExpressionType(node);
    bool changed = false;
    if (rootType)
      changed = assignExpressionType(node, *rootType, node.origin) || changed;

    std::optional<std::string> aggregateName = expressionName(node);
    if (node.kind == ExpressionKind::StructLiteral) {
      if (!aggregateName)
        return changed;
      const auto declaration = uniqueDeclaration(*aggregateName, node.origin,
                                                 DeclarationKind::Struct);
      if (declaration)
        changed = propagateExpressionFields(
                      node, result_.declarations.nodes[*declaration],
                      {DeclarationKind::StructField}) ||
                  changed;
      return changed;
    }

    if (!node.path || node.path->segments.size() < 2)
      return changed;
    const std::string enumName =
        node.path->segments[node.path->segments.size() - 2].value;
    const std::string variantName = node.path->segments.back().value;
    const auto enumDeclaration =
        uniqueDeclaration(enumName, node.origin, DeclarationKind::Enum);
    if (!enumDeclaration)
      return changed;
    for (const auto variantIndex :
         declarationChildren(result_.declarations.nodes[*enumDeclaration],
                             {DeclarationKind::EnumVariant})) {
      const auto &variant = result_.declarations.nodes[variantIndex];
      if (variant.name != variantName)
        continue;
      changed =
          propagateExpressionFields(node, variant,
                                    {DeclarationKind::EnumVariantPayload,
                                     DeclarationKind::EnumVariantField}) ||
          changed;
      return changed;
    }
    diagnose(PackageTypeDiagnosticCode::UnknownAggregate, node.origin,
             node.id.value,
             "enum variant path does not name a declared variant");
    return changed;
  }

  std::optional<TypeId>
  aggregateType(const AstOrigin &origin, TypeKind kind,
                const std::vector<std::pair<AstOrigin, TypeId>> &elements,
                std::optional<std::size_t> arrayLength = std::nullopt) {
    for (const auto &candidate : result_.types.nodes) {
      if (candidate.origin.file != origin.file ||
          candidate.origin.module != origin.module || candidate.kind != kind ||
          candidate.arrayLength != arrayLength)
        continue;
      std::vector<const TypeEdge *> edges;
      for (const auto &edge : result_.types.edges) {
        if (keyOf(edge.origin, edge.parent.value) ==
                keyOf(candidate.origin, candidate.id.value) &&
            edge.childRole.kind == AstChildRoleKind::Element)
          edges.push_back(&edge);
      }
      std::sort(edges.begin(), edges.end(),
                [](const auto *left, const auto *right) {
                  return left->childRole.index.value_or(left->index) <
                         right->childRole.index.value_or(right->index);
                });
      if (edges.size() != elements.size())
        continue;
      bool equal = true;
      for (std::size_t index = 0; index < edges.size(); ++index) {
        if (!sameType(edges[index]->origin, edges[index]->child,
                      elements[index].first, elements[index].second)) {
          equal = false;
          break;
        }
      }
      if (equal)
        return candidate.id;
    }

    TypeNode node;
    node.origin = origin;
    node.kind = kind;
    node.arrayLength = arrayLength;
    node.id =
        uniqueTypeId(origin, kind == TypeKind::Tuple ? "materialized.tuple"
                                                     : "materialized.array");
    result_.types.nodes.push_back(node);
    for (std::size_t index = 0; index < elements.size(); ++index) {
      result_.types.edges.push_back(
          {origin,
           node.id,
           elements[index].second,
           "element",
           index,
           {AstChildRoleKind::Element, index, std::nullopt}});
    }
    rebuildIndexes();
    return node.id;
  }

  bool inferTupleOrArray(ExpressionNode &node) {
    const auto edges = expressionChildren(node, AstChildRoleKind::Element);
    std::vector<std::pair<AstOrigin, TypeId>> elements;
    for (const auto *edge : edges) {
      ExpressionNode *child = expressionChild(*edge, node.origin);
      if (!child || !child->type)
        return false;
      elements.emplace_back(child->origin, *child->type);
    }
    if (node.type) {
      const TypeNode *expected = typeNode(node.origin, *node.type);
      if (expected && expected->kind == TypeKind::Array) {
        if (expected->arrayLength != elements.size()) {
          diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
                   node.id.value,
                   "array expression element count does not match its type");
        }
        const auto expectedElements = typeElements(*expected);
        if (expectedElements.size() != 1) {
          diagnose(PackageTypeDiagnosticCode::InvalidGraph, expected->origin,
                   expected->id.value,
                   "array type requires exactly one structured element type");
        } else {
          for (const auto &[elementOrigin, elementType] : elements) {
            if (!sameType(elementOrigin, elementType,
                          expectedElements.front().first,
                          expectedElements.front().second)) {
              diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
                       node.id.value,
                       "array expression element does not match array type");
            }
          }
        }
        return false;
      }
    }
    const auto type = aggregateType(node.origin, TypeKind::Tuple, elements);
    return type && assignExpressionType(node, *type, node.origin);
  }

  bool inferCall(ExpressionNode &node) {
    const auto calleeEdges = expressionChildren(node, AstChildRoleKind::Callee);
    if (calleeEdges.size() != 1) {
      diagnose(PackageTypeDiagnosticCode::InvalidChildRole, node.origin,
               node.id.value, "call requires exactly one structured callee");
      return false;
    }
    ExpressionNode *callee = expressionChild(*calleeEdges.front(), node.origin);
    if (!callee)
      return false;
    const auto name = expressionName(*callee);
    if (!name) {
      diagnose(PackageTypeDiagnosticCode::UnknownCallable, node.origin,
               node.id.value,
               "stage0 direct call has no structured callee name");
      return false;
    }
    const auto declaration = uniqueDeclaration(
        *name, node.origin, DeclarationKind::Function, DeclarationKind::Extern);
    if (!declaration) {
      diagnose(PackageTypeDiagnosticCode::UnknownCallable, node.origin,
               node.id.value, "direct call target does not resolve uniquely");
      return false;
    }
    const auto type = declarationType(result_.declarations.nodes[*declaration]);
    return type &&
           assignExpressionType(
               node, *type, result_.declarations.nodes[*declaration].origin);
  }

  bool inferAssignment(ExpressionNode &node) {
    const auto targets = expressionChildren(node, AstChildRoleKind::Target);
    const auto values = expressionChildren(node, AstChildRoleKind::Value);
    if (targets.size() != 1 || values.size() != 1) {
      diagnose(PackageTypeDiagnosticCode::InvalidChildRole, node.origin,
               node.id.value,
               "assignment requires structured target and value children");
      return false;
    }
    ExpressionNode *target = expressionChild(*targets.front(), node.origin);
    ExpressionNode *value = expressionChild(*values.front(), node.origin);
    if (!target || !value)
      return false;
    bool changed = false;
    if (target->type && !value->type)
      changed = assignExpressionType(*value, *target->type, target->origin) ||
                changed;
    if (value->type && !target->type)
      changed =
          assignExpressionType(*target, *value->type, value->origin) || changed;
    if (target->type && value->type &&
        !sameType(target->origin, *target->type, value->origin, *value->type))
      diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
               node.id.value, "assignment target and value types differ");
    changed = assignExpressionType(node, ensurePrimitive(node.origin, "Unit"),
                                   node.origin) ||
              changed;
    return changed;
  }

  bool materializeExpressions() {
    bool changed = false;
    for (auto &node : result_.expressions.nodes) {
      if (node.type) {
        const auto canonical = canonicalType(node.origin, *node.type);
        if (canonical && *canonical != *node.type) {
          node.type = *canonical;
          changed = true;
        }
      }
      switch (node.kind) {
      case ExpressionKind::LiteralInt:
      case ExpressionKind::LiteralFloat:
      case ExpressionKind::LiteralBool:
      case ExpressionKind::LiteralChar:
        if (!node.literal) {
          diagnose(PackageTypeDiagnosticCode::UnsupportedInference, node.origin,
                   node.id.value,
                   "literal expression has no structured literal payload");
        } else if (const auto type =
                       literalType(node.origin, *node.literal, node.kind)) {
          changed = assignExpressionType(node, *type, node.origin) || changed;
        } else {
          diagnose(PackageTypeDiagnosticCode::UnsupportedInference, node.origin,
                   node.id.value, "literal suffix is not valid for its kind");
        }
        break;
      case ExpressionKind::Unit:
        changed =
            assignExpressionType(node, ensurePrimitive(node.origin, "Unit"),
                                 node.origin) ||
            changed;
        break;
      case ExpressionKind::Name:
        if (const auto name = expressionName(node)) {
          if (const auto type = nameType(node, *name))
            changed = assignExpressionType(node, *type, node.origin) || changed;
        }
        break;
      case ExpressionKind::Binary:
      case ExpressionKind::Compare:
        changed = inferBinary(node) || changed;
        break;
      case ExpressionKind::Call:
      case ExpressionKind::TypeStaticCall:
        changed = inferCall(node) || changed;
        break;
      case ExpressionKind::Tuple:
        changed = inferTupleOrArray(node) || changed;
        break;
      case ExpressionKind::StructLiteral:
      case ExpressionKind::VariantLiteral:
      case ExpressionKind::VariantValue:
        changed = inferNamedAggregate(node) || changed;
        break;
      case ExpressionKind::Assignment:
        changed = inferAssignment(node) || changed;
        break;
      case ExpressionKind::Paren:
      case ExpressionKind::Move:
      case ExpressionKind::Mut:
      case ExpressionKind::Prefix: {
        const auto operands =
            expressionChildren(node, AstChildRoleKind::Operand);
        if (operands.size() == 1) {
          if (ExpressionNode *operand =
                  expressionChild(*operands.front(), node.origin);
              operand && operand->type)
            changed =
                assignExpressionType(node, *operand->type, operand->origin) ||
                changed;
        }
        break;
      }
      case ExpressionKind::Index: {
        const auto bases = expressionChildren(node, AstChildRoleKind::Base);
        if (bases.size() == 1) {
          ExpressionNode *base = expressionChild(*bases.front(), node.origin);
          if (base && base->type) {
            const TypeNode *baseType = typeNode(base->origin, *base->type);
            if (baseType && baseType->kind == TypeKind::Array) {
              for (const auto &edge : result_.types.edges) {
                if (keyOf(edge.origin, edge.parent.value) ==
                        keyOf(baseType->origin, baseType->id.value) &&
                    edge.childRole.kind == AstChildRoleKind::Element)
                  changed =
                      assignExpressionType(node, edge.child, edge.origin) ||
                      changed;
              }
            }
          }
        }
        break;
      }
      default:
        break;
      }
    }
    return changed;
  }

  std::vector<std::pair<AstOrigin, TypeId>> typeElements(const TypeNode &node) {
    std::vector<const TypeEdge *> edges;
    for (const auto &edge : result_.types.edges) {
      if (keyOf(edge.origin, edge.parent.value) ==
              keyOf(node.origin, node.id.value) &&
          edge.childRole.kind == AstChildRoleKind::Element)
        edges.push_back(&edge);
    }
    std::sort(edges.begin(), edges.end(),
              [](const auto *left, const auto *right) {
                return left->childRole.index.value_or(left->index) <
                       right->childRole.index.value_or(right->index);
              });
    std::vector<std::pair<AstOrigin, TypeId>> result;
    for (const auto *edge : edges)
      result.emplace_back(edge->origin, edge->child);
    return result;
  }

  bool propagateAggregatePattern(PatternNode &node) {
    if (!node.type)
      return false;
    const TypeNode *aggregate = typeNode(node.origin, *node.type);
    if (!aggregate)
      return false;
    const auto elements = typeElements(*aggregate);
    const auto children = patternChildren(node, AstChildRoleKind::Element);
    const std::size_t expectedArity = aggregate->kind == TypeKind::Array
                                          ? aggregate->arrayLength.value_or(0)
                                          : elements.size();
    if ((aggregate->kind == TypeKind::Tuple ||
         aggregate->kind == TypeKind::Array) &&
        children.size() != expectedArity) {
      diagnose(PackageTypeDiagnosticCode::TypeMismatch, node.origin,
               node.id.value,
               "tuple/array pattern arity does not match aggregate type");
      return false;
    }
    if (aggregate->kind == TypeKind::Array && elements.size() != 1) {
      diagnose(PackageTypeDiagnosticCode::InvalidGraph, aggregate->origin,
               aggregate->id.value,
               "array type requires exactly one structured element type");
      return false;
    }
    bool changed = false;
    for (std::size_t index = 0; index < children.size(); ++index) {
      const std::size_t typeIndex =
          aggregate->kind == TypeKind::Array ? 0 : index;
      if (typeIndex >= elements.size())
        break;
      if (PatternNode *child = patternChild(*children[index], node.origin))
        changed = assignPatternType(*child, elements[typeIndex].second,
                                    elements[typeIndex].first) ||
                  changed;
    }
    return changed;
  }

  bool propagatePatternFields(PatternNode &node,
                              const DeclarationNode &aggregate,
                              std::initializer_list<DeclarationKind> kinds) {
    std::map<std::string, const DeclarationNode *> fields;
    std::vector<const DeclarationNode *> positional;
    for (const auto index : declarationChildren(aggregate, kinds)) {
      const auto &field = result_.declarations.nodes[index];
      fields.emplace(field.name, &field);
      positional.push_back(&field);
    }
    const auto children = patternChildren(
        node, node.kind == PatternKind::Variant ? AstChildRoleKind::Payload
                                                : AstChildRoleKind::Field);
    bool changed = false;
    for (std::size_t index = 0; index < children.size(); ++index) {
      const DeclarationNode *field = nullptr;
      if (children[index]->childRole.name) {
        const auto found = fields.find(children[index]->childRole.name->value);
        if (found != fields.end())
          field = found->second;
      } else if (children[index]->childRole.index &&
                 *children[index]->childRole.index < positional.size()) {
        field = positional[*children[index]->childRole.index];
      } else if (index < positional.size()) {
        field = positional[index];
      }
      PatternNode *child = patternChild(*children[index], node.origin);
      if (!field || !child) {
        diagnose(PackageTypeDiagnosticCode::InvalidChildRole, node.origin,
                 node.id.value,
                 "aggregate pattern edge does not resolve to a declared field");
        continue;
      }
      if (const auto type = declarationType(*field))
        changed = assignPatternType(*child, *type, field->origin) || changed;
    }
    return changed;
  }

  bool materializePatterns() {
    bool changed = false;
    for (auto &node : result_.patterns.nodes) {
      if (node.type) {
        if (const auto canonical = canonicalType(node.origin, *node.type);
            canonical && *canonical != *node.type) {
          node.type = *canonical;
          changed = true;
        }
      }
      if ((node.kind == PatternKind::Literal ||
           node.kind == PatternKind::Range) &&
          node.literalValue && !node.type) {
        ExpressionKind literalKind = ExpressionKind::LiteralInt;
        if (std::holds_alternative<double>(node.literalValue->value))
          literalKind = ExpressionKind::LiteralFloat;
        else if (std::holds_alternative<bool>(node.literalValue->value))
          literalKind = ExpressionKind::LiteralBool;
        else if (std::holds_alternative<char32_t>(node.literalValue->value))
          literalKind = ExpressionKind::LiteralChar;
        if (const auto type =
                literalType(node.origin, *node.literalValue, literalKind))
          changed = assignPatternType(node, *type, node.origin) || changed;
      }
      if (node.kind == PatternKind::Struct) {
        std::optional<std::string> name =
            node.path ? pathName(*node.path)
                      : std::optional<std::string>{node.name};
        if (name && !name->empty()) {
          if (const auto type =
                  nominalForName(node.origin, *name, DeclarationKind::Struct))
            changed = assignPatternType(node, *type, node.origin) || changed;
          const auto declaration =
              uniqueDeclaration(*name, node.origin, DeclarationKind::Struct);
          if (declaration)
            changed = propagatePatternFields(
                          node, result_.declarations.nodes[*declaration],
                          {DeclarationKind::StructField}) ||
                      changed;
        }
      } else if (node.kind == PatternKind::Variant) {
        std::optional<std::string> name;
        if (node.path && node.path->segments.size() >= 2)
          name = node.path->segments[node.path->segments.size() - 2].value;
        if (name) {
          if (const auto type =
                  nominalForName(node.origin, *name, DeclarationKind::Enum))
            changed = assignPatternType(node, *type, node.origin) || changed;
          const auto enumDeclaration =
              uniqueDeclaration(*name, node.origin, DeclarationKind::Enum);
          if (enumDeclaration && node.path) {
            const std::string variantName = node.path->segments.back().value;
            for (const auto variantIndex : declarationChildren(
                     result_.declarations.nodes[*enumDeclaration],
                     {DeclarationKind::EnumVariant})) {
              const auto &variant = result_.declarations.nodes[variantIndex];
              if (variant.name == variantName) {
                changed = propagatePatternFields(
                              node, variant,
                              {DeclarationKind::EnumVariantPayload,
                               DeclarationKind::EnumVariantField}) ||
                          changed;
                break;
              }
            }
          }
        }
      } else if (node.kind == PatternKind::Tuple) {
        changed = propagateAggregatePattern(node) || changed;
      } else if (node.kind == PatternKind::Or && node.type) {
        for (const auto *edge :
             patternChildren(node, AstChildRoleKind::Alternative)) {
          if (PatternNode *child = patternChild(*edge, node.origin))
            changed =
                assignPatternType(*child, *node.type, node.origin) || changed;
        }
      }
      if (node.kind == PatternKind::Binding && node.type) {
        const std::string name = node.binding ? node.binding->value : node.name;
        if (!name.empty())
          bindings_[keyOf(node.origin, name)] = *node.type;
      }
    }
    return changed;
  }

  void diagnoseUnresolved() {
    for (const auto &statement : result_.statements.nodes) {
      if ((statement.kind == StatementKind::Val ||
           statement.kind == StatementKind::Var ||
           statement.kind == StatementKind::Const) &&
          !statement.typeId) {
        diagnose(PackageTypeDiagnosticCode::UnsupportedInference,
                 statement.origin, statement.id.value,
                 "binding type could not be inferred from structured graphs");
      }
    }
    for (const auto &node : result_.expressions.nodes) {
      if (node.type)
        continue;
      switch (node.kind) {
      case ExpressionKind::Name:
        diagnose(PackageTypeDiagnosticCode::UnknownBinding, node.origin,
                 node.id.value,
                 "name expression does not resolve to a typed binding");
        break;
      case ExpressionKind::Call:
      case ExpressionKind::TypeStaticCall:
        diagnose(PackageTypeDiagnosticCode::UnknownCallable, node.origin,
                 node.id.value, "call result type could not be inferred");
        break;
      case ExpressionKind::StructLiteral:
      case ExpressionKind::VariantLiteral:
      case ExpressionKind::VariantValue:
        diagnose(PackageTypeDiagnosticCode::UnknownAggregate, node.origin,
                 node.id.value,
                 "aggregate expression type could not be resolved");
        break;
      case ExpressionKind::LiteralString:
        diagnose(
            PackageTypeDiagnosticCode::UnsupportedInference, node.origin,
            node.id.value,
            "String is not a primitive scalar in this materialization stage");
        break;
      default:
        break;
      }
    }
    for (const auto &node : result_.patterns.nodes) {
      if (node.type || node.kind == PatternKind::Wildcard)
        continue;
      if (node.kind == PatternKind::Binding ||
          node.kind == PatternKind::Literal ||
          node.kind == PatternKind::Tuple || node.kind == PatternKind::Struct ||
          node.kind == PatternKind::Variant ||
          node.kind == PatternKind::Range || node.kind == PatternKind::Or) {
        diagnose(PackageTypeDiagnosticCode::UnsupportedInference, node.origin,
                 node.id.value,
                 "pattern type could not be inferred from structured graphs");
      }
    }
  }

  void rewriteType(std::optional<TypeId> &type, const AstOrigin &origin) {
    if (!type)
      return;
    if (const auto canonical = canonicalType(origin, *type, false))
      type = *canonical;
  }

  void rewriteCanonicalReferences() {
    rebuildIndexes();
    for (auto &node : result_.declarations.nodes)
      rewriteType(node.declaredType, node.origin);
    for (auto &edge : result_.declarations.typeEdges) {
      if (const auto canonical = canonicalType(edge.origin, edge.child, false))
        edge.child = *canonical;
    }
    for (auto &node : result_.patterns.nodes)
      rewriteType(node.type, node.origin);
    for (auto &node : result_.expressions.nodes)
      rewriteType(node.type, node.origin);
    for (auto &node : result_.statements.nodes)
      rewriteType(node.typeId, node.origin);
    for (auto &edge : result_.types.edges) {
      if (const auto canonical = canonicalType(edge.origin, edge.child, false))
        edge.child = *canonical;
    }
  }

  void sortOutput() {
    std::sort(result_.canonicalizations.begin(),
              result_.canonicalizations.end());
    std::sort(result_.diagnostics.begin(), result_.diagnostics.end(),
              [](const auto &left, const auto &right) {
                return std::tuple{left.origin.file,   left.origin.module,
                                  left.origin.owner,  left.origin.line,
                                  left.origin.column, left.nodeId,
                                  left.code,          left.message} <
                       std::tuple{right.origin.file,   right.origin.module,
                                  right.origin.owner,  right.origin.line,
                                  right.origin.column, right.nodeId,
                                  right.code,          right.message};
              });
  }
};

} // namespace

PackageTypeMaterializationResult
materializePackageTypes(const DeclarationGraph &declarations,
                        const TypeGraph &types, const PatternGraph &patterns,
                        const ExpressionGraph &expressions,
                        const StatementGraph &statements) {
  return Materializer(declarations, types, patterns, expressions, statements)
      .run();
}

} // namespace zeno::stage0::semantic
