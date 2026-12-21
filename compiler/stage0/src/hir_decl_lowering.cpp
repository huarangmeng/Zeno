#include "hir_decl_lowering.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <type_traits>
#include <unordered_set>

namespace zeno::stage0::semantic {

struct HirDeclLoweringAccess {
  static std::vector<HirResolverSymbol> &symbols(HirResolverSymbolTable &table) {
    return table.symbols_;
  }
};

namespace {

template <typename Id> bool validId(Id id, std::size_t size) {
  return id.valid() && id.value < size;
}

bool validSpan(const SourceSpan &span) {
  return !span.file.empty() && span.begin.line != 0 &&
         span.begin.column != 0 && span.end.line != 0 &&
         span.end.column != 0 && span.begin.offset <= span.end.offset &&
         span.begin.line <= span.end.line &&
         (span.begin.line != span.end.line ||
          span.begin.column <= span.end.column);
}

std::vector<std::string> splitPath(std::string_view value) {
  std::vector<std::string> result;
  std::size_t begin = 0;
  for (std::size_t index = 0; index <= value.size(); ++index) {
    const bool colon = index + 1 < value.size() && value[index] == ':' &&
                       value[index + 1] == ':';
    const bool dot = index < value.size() && value[index] == '.';
    if (index == value.size() || colon || dot) {
      if (index > begin)
        result.emplace_back(value.substr(begin, index - begin));
      if (colon)
        ++index;
      begin = index + 1;
    }
  }
  return result;
}

std::string joinPath(const SymbolPath &path) {
  std::ostringstream out;
  for (std::size_t index = 0; index < path.segments.size(); ++index) {
    if (index != 0)
      out << "::";
    out << path.segments[index];
  }
  return out.str();
}

std::string localName(std::string_view value) {
  const auto parts = splitPath(value);
  return parts.empty() ? std::string(value) : parts.back();
}

bool samePath(const SymbolPath &left, const SymbolPath &right) {
  return left.segments == right.segments;
}

bool pathEndsWith(const SymbolPath &path,
                  const std::vector<std::string> &suffix) {
  if (suffix.size() > path.segments.size())
    return false;
  return std::equal(suffix.rbegin(), suffix.rend(), path.segments.rbegin());
}

bool isFunctionKind(DeclarationKind kind) {
  switch (kind) {
  case DeclarationKind::Function:
  case DeclarationKind::Extern:
  case DeclarationKind::InterfaceMethod:
  case DeclarationKind::ImplMethod:
  case DeclarationKind::Destroy:
    return true;
  default:
    return false;
  }
}

bool isGenericParameter(DeclarationKind kind) {
  return kind == DeclarationKind::TypeGenericParameter ||
         kind == DeclarationKind::ConstGenericParameter;
}

bool isVariantFieldKind(DeclarationKind kind) {
  return kind == DeclarationKind::EnumVariantPayload ||
         kind == DeclarationKind::EnumVariantField;
}

bool ownsGenericParameters(DeclarationKind kind) {
  switch (kind) {
  case DeclarationKind::Struct:
  case DeclarationKind::Enum:
  case DeclarationKind::Interface:
  case DeclarationKind::Impl:
  case DeclarationKind::Function:
  case DeclarationKind::TypeAlias:
  case DeclarationKind::Extern:
  case DeclarationKind::InterfaceMethod:
  case DeclarationKind::ImplMethod:
    return true;
  default:
    return false;
  }
}

bool hasCoreDeclaration(DeclarationKind kind) {
  switch (kind) {
  case DeclarationKind::Import:
  case DeclarationKind::Const:
  case DeclarationKind::Static:
  case DeclarationKind::Enum:
  case DeclarationKind::Struct:
  case DeclarationKind::Interface:
  case DeclarationKind::Impl:
  case DeclarationKind::Function:
  case DeclarationKind::TypeAlias:
  case DeclarationKind::Extern:
  case DeclarationKind::InterfaceMethod:
  case DeclarationKind::ImplMethod:
  case DeclarationKind::ImplConst:
  case DeclarationKind::Destroy:
    return true;
  default:
    return false;
  }
}

HirDeclarationRepresentation representationFor(DeclarationKind kind) {
  switch (kind) {
  case DeclarationKind::Module:
    return HirDeclarationRepresentation::Module;
  case DeclarationKind::Import:
  case DeclarationKind::Const:
  case DeclarationKind::Static:
  case DeclarationKind::Enum:
  case DeclarationKind::Struct:
  case DeclarationKind::Interface:
  case DeclarationKind::Impl:
  case DeclarationKind::Function:
  case DeclarationKind::TypeAlias:
  case DeclarationKind::Extern:
  case DeclarationKind::ImplConst:
    return HirDeclarationRepresentation::CoreDeclaration;
  case DeclarationKind::InterfaceMethod:
  case DeclarationKind::ImplMethod:
  case DeclarationKind::Destroy:
    return HirDeclarationRepresentation::FunctionMember;
  case DeclarationKind::TypeGenericParameter:
  case DeclarationKind::ConstGenericParameter:
    return HirDeclarationRepresentation::GenericParameter;
  case DeclarationKind::StructField:
  case DeclarationKind::InterfaceField:
    return HirDeclarationRepresentation::Field;
  case DeclarationKind::EnumVariant:
    return HirDeclarationRepresentation::EnumVariant;
  case DeclarationKind::EnumVariantPayload:
  case DeclarationKind::EnumVariantField:
    return HirDeclarationRepresentation::EnumVariantField;
  case DeclarationKind::ValueParameter:
  case DeclarationKind::ReceiverParameter:
    return HirDeclarationRepresentation::ValueParameter;
  case DeclarationKind::Unknown:
    return HirDeclarationRepresentation::ErrorPlaceholder;
  }
  return HirDeclarationRepresentation::ErrorPlaceholder;
}

bool validPackedAlignment(std::uint32_t alignment) {
  return alignment == 1 || alignment == 2 || alignment == 4 ||
         alignment == 8 || alignment == 16;
}

std::optional<HirPrimitiveKind> primitiveKind(std::string_view name) {
  static const std::map<std::string_view, HirPrimitiveKind> primitives{
      {"Unit", HirPrimitiveKind::Unit},       {"()", HirPrimitiveKind::Unit},
      {"Bool", HirPrimitiveKind::Bool},       {"Char", HirPrimitiveKind::Char},
      {"I8", HirPrimitiveKind::I8},           {"I16", HirPrimitiveKind::I16},
      {"I32", HirPrimitiveKind::I32},         {"I64", HirPrimitiveKind::I64},
      {"I128", HirPrimitiveKind::I128},       {"U8", HirPrimitiveKind::U8},
      {"U16", HirPrimitiveKind::U16},         {"U32", HirPrimitiveKind::U32},
      {"U64", HirPrimitiveKind::U64},         {"U128", HirPrimitiveKind::U128},
      {"F32", HirPrimitiveKind::F32},         {"F64", HirPrimitiveKind::F64},
      {"String", HirPrimitiveKind::String},   {"Never", HirPrimitiveKind::Never},
  };
  const auto found = primitives.find(name);
  return found == primitives.end() ? std::nullopt
                                   : std::optional(found->second);
}

class Builder {
public:
  Builder(const DeclarationGraph &declarations, const TypeGraph &types,
          const PatternGraph &patterns, const HirDeclPackageContext &package)
      : declarations_(declarations), types_(types), patterns_(patterns),
        package_(package) {
    result_.module.span = package_.moduleSpan;
    result_.module.path = package_.modulePath;
  }

  HirDeclLoweringResult run() {
    validatePackage();
    indexGraphs();
    indexDeclarationRelations();
    validateTypeEdges();
    validatePatternEdges();
    buildDeclarationRecordsAndSymbols();
    allocateCoreDeclarations();
    linkVariantSymbols();
    lowerTypes();
    lowerPatterns();
    fillDeclarations();
    validateUnusedInputs();
    result_.verification = verifyHirDeclLowering(result_);
    result_.verification.sourceDeclarations = declarations_.nodes.size();
    result_.verification.sourceTypes = types_.nodes.size();
    result_.verification.sourcePatterns = patterns_.nodes.size();
    return std::move(result_);
  }

private:
  SourceSpan spanFor(const AstOrigin &origin, std::size_t length) {
    SourceSpan fallback{
        origin.file.empty() ? std::string("<unknown>") : origin.file,
        {0, static_cast<std::uint32_t>(std::max(origin.line, 1)),
         static_cast<std::uint32_t>(std::max(origin.column, 1))},
        {0, static_cast<std::uint32_t>(std::max(origin.line, 1)),
         static_cast<std::uint32_t>(std::max(origin.column, 1))}};
    const auto source = package_.sources.find(origin.file);
    if (source == package_.sources.end() || origin.line <= 0 ||
        origin.column <= 0) {
      return fallback;
    }
    std::size_t offset = 0;
    for (int line = 1; line < origin.line; ++line) {
      const auto newline = source->second.find('\n', offset);
      if (newline == std::string::npos)
        return fallback;
      offset = newline + 1;
    }
    offset += static_cast<std::size_t>(origin.column - 1);
    if (offset > source->second.size())
      return fallback;
    length = std::min(length, source->second.size() - offset);
    SourcePosition begin{static_cast<std::uint32_t>(offset),
                         static_cast<std::uint32_t>(origin.line),
                         static_cast<std::uint32_t>(origin.column)};
    SourcePosition end = begin;
    for (std::size_t index = 0; index < length; ++index) {
      ++end.offset;
      if (source->second[offset + index] == '\n') {
        ++end.line;
        end.column = 1;
      } else {
        ++end.column;
      }
    }
    return {origin.file, begin, end};
  }

  void diagnose(HirDeclDiagnosticCode code, SourceSpan span,
                std::string message,
                std::optional<DeclarationId> declaration = std::nullopt,
                std::optional<TypeId> type = std::nullopt,
                std::optional<PatternId> pattern = std::nullopt,
                HirDeclDiagnosticSeverity severity =
                    HirDeclDiagnosticSeverity::Error) {
    result_.diagnostics.push_back({code, severity, std::move(span),
                                   std::move(declaration), std::move(type),
                                   std::move(pattern), std::move(message)});
  }

  void diagnoseDeclaration(HirDeclDiagnosticCode code,
                           const DeclarationNode &node, std::string message) {
    diagnose(code, spanFor(node.origin, std::max<std::size_t>(node.name.size(), 1)),
             std::move(message), node.id);
  }

  void diagnoseType(HirDeclDiagnosticCode code, const TypeNode &node,
                    std::string message) {
    diagnose(code, spanFor(node.origin, std::max<std::size_t>(node.name.size(), 1)),
             std::move(message), std::nullopt, node.id);
  }

  void diagnosePattern(HirDeclDiagnosticCode code, const PatternNode &node,
                       std::string message) {
    const std::size_t length = std::max(
        {std::size_t{1}, node.name.size(), node.literal.size(),
         node.rangeEnd.size()});
    diagnose(code, spanFor(node.origin, length), std::move(message),
             std::nullopt, std::nullopt, node.id);
  }

  void validatePackage() {
    if (package_.packageName.empty())
      diagnose(HirDeclDiagnosticCode::InvalidPackageContext,
               package_.moduleSpan, "package name is empty");
    if (package_.modulePath.segments.empty())
      diagnose(HirDeclDiagnosticCode::InvalidPackageContext,
               package_.moduleSpan, "module path is empty");
    if (!validSpan(package_.moduleSpan))
      diagnose(HirDeclDiagnosticCode::InvalidPackageContext,
               package_.moduleSpan, "module span is invalid");
    for (const auto &[file, source] : package_.sources) {
      static_cast<void>(source);
      if (file.empty())
        diagnose(HirDeclDiagnosticCode::InvalidPackageContext,
                 package_.moduleSpan, "registered source path is empty");
    }
  }

  template <typename Node, typename Map>
  void indexNodes(const std::vector<Node> &nodes, Map &map,
                  std::string_view label) {
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      const auto &node = nodes[index];
      if (node.id.value.empty()) {
        diagnose(HirDeclDiagnosticCode::InvalidGraph,
                 spanFor(node.origin, 1),
                 std::string(label) + " source id is empty");
        continue;
      }
      if (!map.emplace(node.id.value, index).second) {
        if constexpr (std::is_same_v<Node, DeclarationNode>)
          diagnoseDeclaration(HirDeclDiagnosticCode::DuplicateSourceId, node,
                              "duplicate declaration source id: " +
                                  node.id.value);
        else if constexpr (std::is_same_v<Node, TypeNode>)
          diagnoseType(HirDeclDiagnosticCode::DuplicateSourceId, node,
                       "duplicate type source id: " + node.id.value);
        else
          diagnosePattern(HirDeclDiagnosticCode::DuplicateSourceId, node,
                          "duplicate pattern source id: " + node.id.value);
      }
      if (!package_.sources.contains(node.origin.file)) {
        diagnose(HirDeclDiagnosticCode::InvalidPackageContext,
                 spanFor(node.origin, 1),
                 std::string(label) + " source file is not registered: " +
                     node.origin.file);
      }
    }
  }

  void indexGraphs() {
    indexNodes(declarations_.nodes, declarationIndex_, "declaration");
    indexNodes(types_.nodes, typeIndex_, "type");
    indexNodes(patterns_.nodes, patternIndex_, "pattern");
  }

  bool validDeclarationRelation(DeclarationKind parent,
                                DeclarationKind child,
                                std::string_view role) const {
    if (parent == DeclarationKind::Module)
      return role == "item" || role == "member" || role == "use";
    if (child == DeclarationKind::EnumVariant)
      return parent == DeclarationKind::Enum && role == "variant";
    if (isVariantFieldKind(child))
      return parent == DeclarationKind::EnumVariant &&
             ((child == DeclarationKind::EnumVariantPayload &&
               role == "payload") ||
              (child == DeclarationKind::EnumVariantField &&
               role == "field"));
    if (child == DeclarationKind::StructField)
      return parent == DeclarationKind::Struct && role == "field";
    if (child == DeclarationKind::InterfaceField)
      return parent == DeclarationKind::Interface &&
             (role == "field" || role == "member");
    if (child == DeclarationKind::InterfaceMethod)
      return parent == DeclarationKind::Interface &&
             (role == "method" || role == "member");
    if (child == DeclarationKind::ImplMethod)
      return parent == DeclarationKind::Impl &&
             (role == "method" || role == "member");
    if (child == DeclarationKind::ImplConst)
      return parent == DeclarationKind::Impl &&
             (role == "const" || role == "member");
    if (child == DeclarationKind::Destroy)
      return (parent == DeclarationKind::Struct ||
              parent == DeclarationKind::Impl) &&
             (role == "destroy" || role == "member");
    if (child == DeclarationKind::ValueParameter ||
        child == DeclarationKind::ReceiverParameter)
      return isFunctionKind(parent) && role == "parameter";
    if (isGenericParameter(child))
      return ownsGenericParameters(parent) && role == "generic-parameter";
    return false;
  }

  void indexDeclarationRelations() {
    for (const auto &edge : declarations_.edges) {
      const auto parent = declarationIndex_.find(edge.parent.value);
      const auto child = declarationIndex_.find(edge.child.value);
      if (parent == declarationIndex_.end() || child == declarationIndex_.end()) {
        diagnose(HirDeclDiagnosticCode::DanglingEdge,
                 spanFor(edge.origin, 1),
                 "declaration edge references a missing endpoint",
                 parent == declarationIndex_.end()
                     ? std::optional<DeclarationId>(edge.parent)
                     : std::optional<DeclarationId>(edge.child));
        continue;
      }
      const auto &parentNode = declarations_.nodes[parent->second];
      const auto &childNode = declarations_.nodes[child->second];
      if (!validDeclarationRelation(parentNode.kind, childNode.kind,
                                    edge.role)) {
        diagnose(HirDeclDiagnosticCode::InvalidEdgeRole,
                 spanFor(edge.origin, 1),
                 "invalid declaration edge role '" + edge.role + "'",
                 childNode.id);
        continue;
      }
      children_[parent->second].push_back(&edge);
      parents_[child->second].push_back(&edge);
    }
    for (auto &[parent, edges] : children_) {
      static_cast<void>(parent);
      std::sort(edges.begin(), edges.end(), [](const auto *left,
                                               const auto *right) {
        if (left->role != right->role)
          return left->role < right->role;
        return left->index < right->index;
      });
      std::set<std::pair<std::string, std::size_t>> indexes;
      for (const auto *edge : edges) {
        if (!indexes.emplace(edge->role, edge->index).second)
          diagnose(HirDeclDiagnosticCode::InvalidGraph,
                   spanFor(edge->origin, 1),
                   "duplicate declaration child role/index", edge->child);
      }
    }
    for (const auto &[child, edges] : parents_) {
      if (edges.size() > 1)
        diagnoseDeclaration(HirDeclDiagnosticCode::MultipleParents,
                            declarations_.nodes[child],
                            "declaration has multiple parents");
    }
    for (const auto &edge : declarations_.typeEdges) {
      const auto parent = declarationIndex_.find(edge.parent.value);
      const auto child = typeIndex_.find(edge.child.value);
      if (parent == declarationIndex_.end() || child == typeIndex_.end()) {
        diagnose(HirDeclDiagnosticCode::DanglingEdge,
                 spanFor(edge.origin, 1),
                 "declaration type edge references a missing endpoint",
                 edge.parent, edge.child);
        continue;
      }
      declarationTypeEdges_[parent->second].push_back(&edge);
    }
    for (auto &[parent, edges] : declarationTypeEdges_) {
      static_cast<void>(parent);
      std::sort(edges.begin(), edges.end(), [](const auto *left,
                                               const auto *right) {
        if (left->role != right->role)
          return left->role < right->role;
        return left->index < right->index;
      });
      std::set<std::pair<std::string, std::size_t>> indexes;
      for (const auto *edge : edges) {
        if (edge->role.empty())
          diagnose(HirDeclDiagnosticCode::InvalidEdgeRole,
                   spanFor(edge->origin, 1),
                   "declaration type edge role is empty", edge->parent,
                   edge->child);
        if (!indexes.emplace(edge->role, edge->index).second)
          diagnose(HirDeclDiagnosticCode::InvalidGraph,
                   spanFor(edge->origin, 1),
                   "duplicate declaration type role/index", edge->parent,
                   edge->child);
      }
    }
  }

  void validateTypeEdges() {
    for (const auto &edge : types_.edges) {
      const auto parent = typeIndex_.find(edge.parent.value);
      const auto child = typeIndex_.find(edge.child.value);
      if (parent == typeIndex_.end() || child == typeIndex_.end()) {
        diagnose(HirDeclDiagnosticCode::DanglingEdge,
                 spanFor(edge.origin, 1),
                 "type edge references a missing endpoint", std::nullopt,
                 parent == typeIndex_.end() ? edge.parent : edge.child);
        continue;
      }
      const auto kind = types_.nodes[parent->second].kind;
      const bool roleValid =
          (kind == TypeKind::Path && edge.role == "argument") ||
          (kind == TypeKind::Generic && edge.role == "bound") ||
          (kind == TypeKind::Tuple && edge.role == "element") ||
          (kind == TypeKind::Array && edge.role == "element") ||
          (kind == TypeKind::Reference && edge.role == "referent");
      if (!roleValid) {
        diagnose(HirDeclDiagnosticCode::InvalidEdgeRole,
                 spanFor(edge.origin, 1), "invalid type edge role '" +
                                             edge.role + "'",
                 std::nullopt, edge.parent);
        continue;
      }
      typeEdges_[parent->second].push_back(&edge);
    }
    for (auto &[parent, edges] : typeEdges_) {
      static_cast<void>(parent);
      std::sort(edges.begin(), edges.end(),
                [](const auto *left, const auto *right) {
                  return left->index < right->index;
                });
      std::set<std::size_t> indexes;
      for (const auto *edge : edges) {
        if (!indexes.insert(edge->index).second)
          diagnose(HirDeclDiagnosticCode::InvalidGraph,
                   spanFor(edge->origin, 1), "duplicate type child index",
                   std::nullopt, edge->parent);
      }
    }
  }

  void validatePatternEdges() {
    for (const auto &edge : patterns_.edges) {
      const auto parent = patternIndex_.find(edge.parent.value);
      const auto child = patternIndex_.find(edge.child.value);
      if (parent == patternIndex_.end() || child == patternIndex_.end()) {
        diagnose(HirDeclDiagnosticCode::DanglingEdge,
                 spanFor(edge.origin, 1),
                 "pattern edge references a missing endpoint", std::nullopt,
                 std::nullopt,
                 parent == patternIndex_.end() ? edge.parent : edge.child);
        continue;
      }
      const auto kind = patterns_.nodes[parent->second].kind;
      const bool roleValid =
          (kind == PatternKind::Tuple && edge.role == "element") ||
          (kind == PatternKind::Struct && edge.role == "field") ||
          (kind == PatternKind::Variant && edge.role == "payload") ||
          (kind == PatternKind::Or && edge.role == "alternative");
      if (!roleValid) {
        diagnose(HirDeclDiagnosticCode::InvalidEdgeRole,
                 spanFor(edge.origin, 1), "invalid pattern edge role '" +
                                             edge.role + "'",
                 std::nullopt, std::nullopt, edge.parent);
        continue;
      }
      patternEdges_[parent->second].push_back(&edge);
    }
    for (auto &[parent, edges] : patternEdges_) {
      static_cast<void>(parent);
      std::sort(edges.begin(), edges.end(),
                [](const auto *left, const auto *right) {
                  return left->index < right->index;
                });
      std::set<std::size_t> indexes;
      for (const auto *edge : edges) {
        if (!indexes.insert(edge->index).second)
          diagnose(HirDeclDiagnosticCode::InvalidGraph,
                   spanFor(edge->origin, 1), "duplicate pattern child index",
                   std::nullopt, std::nullopt, edge->parent);
      }
    }
  }

  HirDeclarationInput semanticsFor(const DeclarationNode &node) {
    const auto found = package_.declarations.find(node.id.value);
    return found == package_.declarations.end() ? HirDeclarationInput{}
                                                : found->second;
  }

  void validateSemantics(const DeclarationNode &node,
                         const HirDeclarationInput &semantics) {
    if (semantics.layout.kind == HirLayoutKind::Packed) {
      if (!semantics.layout.packedAlignment ||
          !validPackedAlignment(*semantics.layout.packedAlignment))
        diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                            "packed layout alignment must be 1, 2, 4, 8, or 16");
    } else if (semantics.layout.packedAlignment) {
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "non-packed layout has a packed alignment");
    }
    if (semantics.layout.kind != HirLayoutKind::Automatic &&
        node.kind != DeclarationKind::Struct)
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "explicit layout is only valid on a struct");
    if (semantics.mutableStatic && node.kind != DeclarationKind::Static)
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "mutable-static metadata is attached to a non-static declaration");
    if (semantics.variadic && !isFunctionKind(node.kind))
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "variadic metadata is attached to a non-function declaration");
    if ((semantics.isAsync || semantics.isExtern || semantics.trusted) &&
        !isFunctionKind(node.kind))
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "function metadata is attached to a non-function declaration");
    if (semantics.abi == HirAbi::BridgeC && !semantics.exportedSymbol)
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "@Abi(BridgeC) requires @Export");
    if (semantics.exportedSymbol &&
        (node.kind != DeclarationKind::Function || semantics.isExtern ||
         semantics.isAsync || semantics.visibility != HirVisibility::Public ||
         semantics.exportedSymbol->empty() || semantics.abi == HirAbi::Zeno))
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "@Export requires a public function with an external ABI");
    if (node.kind == DeclarationKind::Extern && !semantics.isExtern)
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "extern declaration is missing extern metadata");
    if (node.kind == DeclarationKind::Import && !semantics.importPath)
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "use declaration has no path");
    if (node.kind != DeclarationKind::Import && semantics.importPath)
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "use path is attached to another declaration kind");
    std::unordered_set<std::string> attributes;
    for (const auto &attribute : semantics.attributes) {
      if (attribute.empty() || !attributes.insert(attribute).second)
        diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                            "attribute names must be non-empty and unique");
    }
  }

  SymbolPath symbolPathFor(std::size_t nodeIndex,
                           std::vector<bool> &visiting) {
    const auto &node = declarations_.nodes[nodeIndex];
    if (node.kind == DeclarationKind::Module)
      return package_.modulePath;
    if (visiting[nodeIndex]) {
      diagnoseDeclaration(HirDeclDiagnosticCode::InvalidGraph, node,
                          "declaration parent relation contains a cycle");
      SymbolPath cycle = package_.modulePath;
      cycle.segments.push_back(localName(node.name));
      return cycle;
    }
    visiting[nodeIndex] = true;
    SymbolPath path = package_.modulePath;
    const auto parent = parents_.find(nodeIndex);
    if (parent != parents_.end() && parent->second.size() == 1) {
      const auto found = declarationIndex_.find(parent->second.front()->parent.value);
      if (found != declarationIndex_.end()) {
        if (declarationPaths_[found->second].segments.empty())
          declarationPaths_[found->second] =
              symbolPathFor(found->second, visiting);
        path = declarationPaths_[found->second];
      }
    }
    path.segments.push_back(localName(node.name));
    visiting[nodeIndex] = false;
    return path;
  }

  void buildDeclarationRecordsAndSymbols() {
    result_.declarations.reserve(declarations_.nodes.size());
    declarationPaths_.resize(declarations_.nodes.size());
    std::vector<bool> visiting(declarations_.nodes.size(), false);
    for (std::size_t index = 0; index < declarations_.nodes.size(); ++index) {
      if (declarationPaths_[index].segments.empty())
        declarationPaths_[index] = symbolPathFor(index, visiting);
    }
    for (std::size_t index = 0; index < declarations_.nodes.size(); ++index) {
      const auto &node = declarations_.nodes[index];
      const auto semantics = semanticsFor(node);
      validateSemantics(node, semantics);
      if (node.kind == DeclarationKind::Unknown)
        diagnoseDeclaration(HirDeclDiagnosticCode::UnsupportedVariant, node,
                            "unknown declaration kind cannot be lowered");
      if (node.name.empty())
        diagnoseDeclaration(HirDeclDiagnosticCode::InvalidGraph, node,
                            "declaration name is empty");
      std::optional<DeclarationId> parent;
      const auto parentEdges = parents_.find(index);
      if (parentEdges != parents_.end() && parentEdges->second.size() == 1)
        parent = parentEdges->second.front()->parent;
      result_.declarations.push_back(
          {node.id, node.kind,
           spanFor(node.origin, std::max<std::size_t>(node.name.size(), 1)),
           declarationPaths_[index], parent, representationFor(node.kind),
           std::nullopt, std::nullopt, std::nullopt, std::nullopt, {},
           semantics});
      auto &symbols = HirDeclLoweringAccess::symbols(result_.symbols);
      symbols.push_back({declarationPaths_[index], node.id, node.kind, parent,
                         std::nullopt});
    }
    std::map<std::vector<std::string>, std::size_t> counts;
    for (const auto &symbol : result_.symbols.symbols())
      ++counts[symbol.path.segments];
    for (const auto &[path, count] : counts) {
      if (count <= 1)
        continue;
      for (const auto &symbol : result_.symbols.symbols()) {
        if (symbol.path.segments == path) {
          const auto found = declarationIndex_.find(symbol.source.value);
          if (found != declarationIndex_.end())
            diagnoseDeclaration(HirDeclDiagnosticCode::DuplicateSymbol,
                                declarations_.nodes[found->second],
                                "duplicate symbol: " +
                                    joinPath(SymbolPath{path}));
        }
      }
    }
  }

  std::string hirName(std::size_t index) const {
    const auto &path = declarationPaths_[index];
    const auto parent = parents_.find(index);
    if (parent == parents_.end())
      return declarations_.nodes[index].name;
    return joinPath(path);
  }

  void allocateCoreDeclarations() {
    for (std::size_t index = 0; index < declarations_.nodes.size(); ++index) {
      const auto &node = declarations_.nodes[index];
      if (!hasCoreDeclaration(node.kind))
        continue;
      const HirDeclarationId id{
          static_cast<std::uint32_t>(result_.module.declarations.size())};
      result_.module.declarations.push_back(
          {id, result_.declarations[index].span, hirName(index),
           HirImportDeclaration{SymbolPath{{"<pending>"}}}});
      result_.declarationIds.emplace(node.id.value, id);
      result_.declarations[index].hirDeclaration = id;
      auto &symbols = HirDeclLoweringAccess::symbols(result_.symbols);
      symbols[index].hirDeclaration = id;
      if (isFunctionKind(node.kind)) {
        const HirFunctionId function{
            static_cast<std::uint32_t>(result_.module.functions.size())};
        result_.module.functions.push_back(
            {function, result_.declarations[index].span, hirName(index), {}, {},
             HirTypeId{}, std::nullopt, HirAbi::Zeno, false, false});
        result_.functionIds.emplace(node.id.value, function);
        result_.declarations[index].hirFunction = function;
      }
    }
  }

  void linkVariantSymbols() {
    auto &symbols = HirDeclLoweringAccess::symbols(result_.symbols);
    for (std::size_t index = 0; index < declarations_.nodes.size(); ++index) {
      if (declarations_.nodes[index].kind != DeclarationKind::EnumVariant)
        continue;
      const auto parent = parents_.find(index);
      if (parent == parents_.end() || parent->second.size() != 1)
        continue;
      const auto owner =
          result_.declarationIds.find(parent->second.front()->parent.value);
      if (owner != result_.declarationIds.end()) {
        result_.declarations[index].hirDeclaration = owner->second;
        symbols[index].hirDeclaration = owner->second;
      }
    }
  }

  SymbolPath scopeFor(const AstOrigin &origin) const {
    SymbolPath scope = package_.modulePath;
    if (origin.owner.empty())
      return scope;
    const auto ownerParts = splitPath(origin.owner);
    if (ownerParts.empty() || pathEndsWith(scope, ownerParts))
      return scope;
    for (const auto &symbol : result_.symbols.symbols()) {
      if (pathEndsWith(symbol.path, ownerParts))
        return symbol.path;
    }
    return scope;
  }

  const HirResolverSymbol *resolve(std::string_view name,
                                   const AstOrigin &origin,
                                   SourceSpan span,
                                   std::optional<TypeId> type = std::nullopt,
                                   std::optional<PatternId> pattern =
                                       std::nullopt) {
    const auto resolution = result_.symbols.resolve(name, scopeFor(origin));
    if (resolution.kind == HirSymbolResolutionKind::Found)
      return resolution.symbol;
    diagnose(resolution.kind == HirSymbolResolutionKind::Ambiguous
                 ? HirDeclDiagnosticCode::AmbiguousSymbol
                 : HirDeclDiagnosticCode::UnresolvedSymbol,
             std::move(span),
             (resolution.kind == HirSymbolResolutionKind::Ambiguous
                  ? "ambiguous symbol: "
                  : "unresolved symbol: ") +
                 std::string(name),
             std::nullopt, type, pattern);
    return nullptr;
  }

  std::optional<HirTypeId> lookupType(const TypeId &source) const {
    const auto found = result_.typeIds.find(source.value);
    return found == result_.typeIds.end()
               ? std::nullopt
               : std::optional<HirTypeId>(found->second);
  }

  std::vector<HirGenericArgument>
  lowerGenericArguments(std::string_view key, const AstOrigin &origin,
                        SourceSpan span,
                        const std::vector<const TypeEdge *> &fallbackEdges,
                        std::optional<TypeId> diagnosticType = std::nullopt,
                        std::optional<PatternId> diagnosticPattern =
                            std::nullopt) {
    std::vector<HirGenericArgument> result;
    const auto supplied = package_.genericArguments.find(std::string(key));
    if (supplied != package_.genericArguments.end()) {
      for (const auto &argument : supplied->second) {
        std::visit(
            [&](const auto &value) {
              using Value = std::decay_t<decltype(value)>;
              if constexpr (std::is_same_v<Value, TypeId>) {
                const auto type = lookupType(value);
                if (type)
                  result.push_back(HirTypeGenericArgument{*type});
                else
                  diagnose(HirDeclDiagnosticCode::MissingType, span,
                           "generic type argument is missing: " + value.value,
                           std::nullopt, diagnosticType, diagnosticPattern);
              } else if constexpr (std::is_same_v<Value,
                                                   HirConstGenericInput>) {
                const auto type = lookupType(value.type);
                if (type)
                  result.push_back(HirConstGenericArgument{*type, value.value});
                else
                  diagnose(HirDeclDiagnosticCode::MissingType, span,
                           "const generic argument type is missing: " +
                               value.type.value,
                           std::nullopt, diagnosticType, diagnosticPattern);
              } else {
                result.push_back(
                    HirLifetimeGenericArgument{value.kind, value.binder});
              }
            },
            argument);
      }
      return result;
    }
    static_cast<void>(origin);
    for (const auto *edge : fallbackEdges) {
      const auto type = lookupType(edge->child);
      if (type)
        result.push_back(HirTypeGenericArgument{*type});
      else
        diagnose(HirDeclDiagnosticCode::MissingType, span,
                 "generic type argument is missing: " + edge->child.value,
                 std::nullopt, diagnosticType, diagnosticPattern);
    }
    return result;
  }

  void lowerTypes() {
    result_.module.types.resize(types_.nodes.size());
    for (std::size_t index = 0; index < types_.nodes.size(); ++index) {
      const auto &node = types_.nodes[index];
      const HirTypeId id{static_cast<std::uint32_t>(index)};
      result_.typeIds.emplace(node.id.value, id);
      result_.module.types[index] =
          {id, spanFor(node.origin, std::max<std::size_t>(node.name.size(), 1)),
           HirInferredType{static_cast<std::uint32_t>(index)}};
    }
    for (std::size_t index = 0; index < types_.nodes.size(); ++index) {
      const auto &node = types_.nodes[index];
      auto &target = result_.module.types[index];
      const auto edges = typeEdges_.find(index);
      const std::vector<const TypeEdge *> empty;
      const auto &children = edges == typeEdges_.end() ? empty : edges->second;
      switch (node.kind) {
      case TypeKind::Unknown:
        diagnoseType(HirDeclDiagnosticCode::UnsupportedVariant, node,
                     "unknown type kind cannot be lowered");
        break;
      case TypeKind::Path: {
        if (node.name.empty()) {
          diagnoseType(HirDeclDiagnosticCode::InvalidGraph, node,
                       "path type name is empty");
          break;
        }
        if (const auto primitive = primitiveKind(node.name)) {
          if (!children.empty())
            diagnoseType(HirDeclDiagnosticCode::InvalidMetadata, node,
                         "primitive type cannot have generic arguments");
          target.payload = HirPrimitiveType{*primitive};
          break;
        }
        const auto *symbol = resolve(node.name, node.origin, target.span, node.id);
        if (!symbol || !symbol->hirDeclaration) {
          if (symbol)
            diagnoseType(HirDeclDiagnosticCode::UnresolvedSymbol, node,
                         "type symbol has no HIR declaration: " + node.name);
          break;
        }
        target.payload = HirNamedType{
            *symbol->hirDeclaration,
            lowerGenericArguments(node.id.value, node.origin, target.span,
                                  children, node.id)};
        break;
      }
      case TypeKind::Generic:
        if (node.name.empty())
          diagnoseType(HirDeclDiagnosticCode::InvalidGraph, node,
                       "generic type name is empty");
        target.payload = HirInferredType{static_cast<std::uint32_t>(index)};
        break;
      case TypeKind::Tuple: {
        std::vector<HirTypeId> elements;
        for (const auto *edge : children) {
          if (const auto child = lookupType(edge->child))
            elements.push_back(*child);
        }
        target.payload = HirTupleType{std::move(elements)};
        break;
      }
      case TypeKind::Array:
        if (children.size() != 1 || !node.arrayLength) {
          diagnoseType(HirDeclDiagnosticCode::MissingType, node,
                       "array type requires one element and a length");
          break;
        }
        target.payload = HirArrayType{*lookupType(children.front()->child),
                                      static_cast<std::uint64_t>(*node.arrayLength)};
        break;
      case TypeKind::Reference:
        if (children.size() != 1) {
          diagnoseType(HirDeclDiagnosticCode::MissingType, node,
                       "reference type requires one referent");
          break;
        }
        target.payload = HirReferenceType{
            *lookupType(children.front()->child),
            node.mutableReference ? AccessMode::BorrowMutable
                                  : AccessMode::BorrowShared};
        break;
      case TypeKind::Self: {
        const HirResolverSymbol *symbol = nullptr;
        SymbolPath scope = scopeFor(node.origin);
        while (!scope.segments.empty() && symbol == nullptr) {
          for (const auto &candidate : result_.symbols.symbols()) {
            if (samePath(candidate.path, scope) &&
                candidate.hirDeclaration &&
                (candidate.kind == DeclarationKind::Struct ||
                 candidate.kind == DeclarationKind::Enum ||
                 candidate.kind == DeclarationKind::Interface ||
                 candidate.kind == DeclarationKind::Impl)) {
              symbol = &candidate;
              break;
            }
          }
          if (symbol == nullptr)
            scope.segments.pop_back();
        }
        if (symbol && symbol->hirDeclaration)
          target.payload = HirNamedType{*symbol->hirDeclaration, {}};
        else
          diagnoseType(HirDeclDiagnosticCode::UnresolvedSymbol, node,
                       "Self type has no enclosing type declaration");
        break;
      }
      case TypeKind::Unit:
        target.payload = HirPrimitiveType{HirPrimitiveKind::Unit};
        break;
      }
    }
  }

  std::optional<HirPatternId> lookupPattern(const PatternId &source) const {
    const auto found = result_.patternIds.find(source.value);
    return found == result_.patternIds.end()
               ? std::nullopt
               : std::optional<HirPatternId>(found->second);
  }

  std::optional<HirConstValue> parseLiteral(std::string_view text) const {
    if (text == "()")
      return HirConstValue{HirUnitValue{}};
    if (text == "null")
      return HirConstValue{HirNullValue{}};
    if (text == "true")
      return HirConstValue{true};
    if (text == "false")
      return HirConstValue{false};
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"')
      return HirConstValue{std::string(text.substr(1, text.size() - 2))};
    if (text.size() >= 3 && text.front() == '\'' && text.back() == '\'' &&
        text.size() == 3)
      return HirConstValue{static_cast<char32_t>(text[1])};
    if (text.find_first_of(".eE") != std::string_view::npos) {
      std::string copy(text);
      char *end = nullptr;
      const double value = std::strtod(copy.c_str(), &end);
      if (end == copy.c_str() + copy.size())
        return HirConstValue{value};
      return std::nullopt;
    }
    std::int64_t signedValue = 0;
    const auto signedResult =
        std::from_chars(text.data(), text.data() + text.size(), signedValue);
    if (signedResult.ec == std::errc{} &&
        signedResult.ptr == text.data() + text.size())
      return HirConstValue{signedValue};
    std::uint64_t unsignedValue = 0;
    const auto unsignedResult =
        std::from_chars(text.data(), text.data() + text.size(), unsignedValue);
    if (unsignedResult.ec == std::errc{} &&
        unsignedResult.ptr == text.data() + text.size())
      return HirConstValue{unsignedValue};
    return std::nullopt;
  }

  HirLiteral literal(const PatternNode &node, std::string_view text,
                     HirTypeId type) {
    const auto value = parseLiteral(text);
    if (!value) {
      diagnosePattern(HirDeclDiagnosticCode::InvalidLiteral, node,
                      "invalid pattern literal: " + std::string(text));
      return {spanFor(node.origin, std::max<std::size_t>(text.size(), 1)), type,
              HirConstValue{HirUnitValue{}}};
    }
    return {spanFor(node.origin, std::max<std::size_t>(text.size(), 1)), type,
            *value};
  }

  void lowerPatterns() {
    result_.module.patterns.resize(patterns_.nodes.size());
    for (std::size_t index = 0; index < patterns_.nodes.size(); ++index) {
      const auto &node = patterns_.nodes[index];
      const HirPatternId id{static_cast<std::uint32_t>(index)};
      result_.patternIds.emplace(node.id.value, id);
      result_.module.patterns[index] =
          {id, spanFor(node.origin, 1), HirTypeId{}, HirWildcardPattern{}};
    }
    for (std::size_t index = 0; index < patterns_.nodes.size(); ++index) {
      const auto &node = patterns_.nodes[index];
      auto &target = result_.module.patterns[index];
      const auto suppliedType = package_.patternTypes.find(node.id.value);
      if (suppliedType == package_.patternTypes.end()) {
        diagnosePattern(HirDeclDiagnosticCode::MissingPatternType, node,
                        "pattern has no typed result");
      } else if (const auto type = lookupType(suppliedType->second)) {
        target.type = *type;
      } else {
        diagnosePattern(HirDeclDiagnosticCode::MissingPatternType, node,
                        "pattern type is missing: " +
                            suppliedType->second.value);
      }
      const auto edges = patternEdges_.find(index);
      const std::vector<const PatternEdge *> empty;
      const auto &children = edges == patternEdges_.end() ? empty : edges->second;
      switch (node.kind) {
      case PatternKind::Unknown:
        diagnosePattern(HirDeclDiagnosticCode::UnsupportedVariant, node,
                        "unknown pattern kind cannot be lowered");
        break;
      case PatternKind::Wildcard:
        target.payload = HirWildcardPattern{};
        break;
      case PatternKind::Binding:
        if (node.name.empty())
          diagnosePattern(HirDeclDiagnosticCode::InvalidGraph, node,
                          "binding pattern name is empty");
        target.payload = HirBindingPattern{node.name, HirBindingMode::Value,
                                           std::nullopt};
        break;
      case PatternKind::Literal:
        target.payload = HirLiteralPattern{literal(node, node.literal,
                                                   target.type)};
        break;
      case PatternKind::Tuple: {
        std::vector<HirPatternId> elements;
        for (const auto *edge : children)
          if (const auto child = lookupPattern(edge->child))
            elements.push_back(*child);
        target.payload = HirTuplePattern{std::move(elements), std::nullopt};
        break;
      }
      case PatternKind::Struct: {
        const auto *symbol =
            resolve(node.name, node.origin, target.span, std::nullopt, node.id);
        HirStructPattern value;
        if (symbol && symbol->hirDeclaration)
          value.declaration = *symbol->hirDeclaration;
        value.arguments = lowerGenericArguments(
            node.id.value, node.origin, target.span, {}, std::nullopt, node.id);
        const auto names = package_.patternFieldNames.find(node.id.value);
        if (names == package_.patternFieldNames.end() ||
            names->second.size() != children.size()) {
          diagnosePattern(HirDeclDiagnosticCode::InvalidMetadata, node,
                          "struct pattern field names do not match its fields");
        }
        for (std::size_t childIndex = 0; childIndex < children.size(); ++childIndex) {
          const auto child = lookupPattern(children[childIndex]->child);
          if (!child)
            continue;
          const std::string name =
              names != package_.patternFieldNames.end() &&
                      childIndex < names->second.size()
                  ? names->second[childIndex]
                  : std::string("<missing>");
          bool shorthand = false;
          const auto sourceChild = patternIndex_.find(children[childIndex]->child.value);
          if (sourceChild != patternIndex_.end()) {
            const auto &childNode = patterns_.nodes[sourceChild->second];
            shorthand = childNode.kind == PatternKind::Binding &&
                        childNode.name == name;
          }
          value.fields.push_back({target.span, name,
                                  static_cast<std::uint32_t>(
                                      children[childIndex]->index),
                                  *child, shorthand});
        }
        target.payload = std::move(value);
        break;
      }
      case PatternKind::Variant: {
        const auto *symbol =
            resolve(node.name, node.origin, target.span, std::nullopt, node.id);
        HirVariantPattern value;
        if (symbol && symbol->hirDeclaration)
          value.variant = *symbol->hirDeclaration;
        value.arguments = lowerGenericArguments(
            node.id.value, node.origin, target.span, {}, std::nullopt, node.id);
        const auto names = package_.patternFieldNames.find(node.id.value);
        for (std::size_t childIndex = 0; childIndex < children.size(); ++childIndex) {
          const auto child = lookupPattern(children[childIndex]->child);
          if (!child)
            continue;
          if (names != package_.patternFieldNames.end() &&
              childIndex < names->second.size()) {
            value.fields.push_back(
                {target.span, names->second[childIndex],
                 static_cast<std::uint32_t>(children[childIndex]->index),
                 *child, false});
          } else {
            value.positional.push_back(*child);
          }
        }
        target.payload = std::move(value);
        break;
      }
      case PatternKind::Range:
        target.payload = HirRangePattern{
            literal(node, node.literal, target.type),
            literal(node, node.rangeEnd, target.type), node.inclusiveRange};
        break;
      case PatternKind::Or: {
        std::vector<HirPatternId> alternatives;
        for (const auto *edge : children)
          if (const auto child = lookupPattern(edge->child))
            alternatives.push_back(*child);
        if (alternatives.size() < 2)
          diagnosePattern(HirDeclDiagnosticCode::InvalidGraph, node,
                          "or pattern requires at least two alternatives");
        target.payload = HirOrPattern{std::move(alternatives)};
        break;
      }
      }
    }
  }

  std::vector<const DeclarationEdge *>
  childrenOf(std::size_t parent, DeclarationKind kind) const {
    std::vector<const DeclarationEdge *> result;
    const auto found = children_.find(parent);
    if (found == children_.end())
      return result;
    for (const auto *edge : found->second) {
      const auto child = declarationIndex_.find(edge->child.value);
      if (child != declarationIndex_.end() &&
          declarations_.nodes[child->second].kind == kind)
        result.push_back(edge);
    }
    std::sort(result.begin(), result.end(), [](const auto *left,
                                               const auto *right) {
      return left->index < right->index;
    });
    return result;
  }

  std::optional<HirTypeId> declaredType(const DeclarationNode &node,
                                        std::string_view purpose) {
    if (!node.declaredType) {
      diagnoseDeclaration(HirDeclDiagnosticCode::MissingType, node,
                          std::string(purpose) + " has no type");
      return std::nullopt;
    }
    const auto type = lookupType(*node.declaredType);
    if (!type)
      diagnoseDeclaration(HirDeclDiagnosticCode::MissingType, node,
                          std::string(purpose) + " type is missing: " +
                              node.declaredType->value);
    return type;
  }

  std::vector<HirGenericParameter> genericParameters(std::size_t owner) {
    std::vector<HirGenericParameter> result;
    const auto append = [&](DeclarationKind kind) {
      for (const auto *edge : childrenOf(owner, kind)) {
        const auto childIndex = declarationIndex_.at(edge->child.value);
        const auto &child = declarations_.nodes[childIndex];
        std::optional<HirTypeId> type;
        if (kind == DeclarationKind::ConstGenericParameter)
          type = declaredType(child, "const generic parameter");
        else {
          const auto relations = declarationTypeEdges_.find(childIndex);
          if (relations != declarationTypeEdges_.end()) {
            for (const auto *relation : relations->second) {
              if (relation->role == "generic-bound" ||
                  relation->role == "bound") {
                type = lookupType(relation->child);
                break;
              }
            }
          }
        }
        result.push_back({result_.declarations[childIndex].span, child.name,
                          kind == DeclarationKind::ConstGenericParameter
                              ? HirGenericParameterKind::Const
                              : HirGenericParameterKind::Type,
                          type});
      }
    };
    append(DeclarationKind::TypeGenericParameter);
    append(DeclarationKind::ConstGenericParameter);
    return result;
  }

  HirFieldDeclaration field(const DeclarationEdge &edge) {
    const auto index = declarationIndex_.at(edge.child.value);
    const auto &node = declarations_.nodes[index];
    const auto type = declaredType(node, "field");
    result_.declarations[index].declaredType = type;
    return {result_.declarations[index].span, node.name,
            type.value_or(HirTypeId{}), static_cast<std::uint32_t>(edge.index)};
  }

  HirStructDeclaration structPayload(std::size_t owner) {
    HirStructDeclaration result;
    result.genericParameters = genericParameters(owner);
    for (const auto *edge : childrenOf(owner, DeclarationKind::StructField))
      result.fields.push_back(field(*edge));
    for (const auto *edge : childrenOf(owner, DeclarationKind::InterfaceField))
      result.fields.push_back(field(*edge));
    return result;
  }

  HirEnumDeclaration enumPayload(std::size_t owner) {
    HirEnumDeclaration result;
    result.genericParameters = genericParameters(owner);
    for (const auto *variantEdge : childrenOf(owner, DeclarationKind::EnumVariant)) {
      const auto variantIndex = declarationIndex_.at(variantEdge->child.value);
      const auto &variantNode = declarations_.nodes[variantIndex];
      const auto &semantics = result_.declarations[variantIndex].semantics;
      HirEnumVariantDeclaration variant{
          result_.declarations[variantIndex].span, variantNode.name,
          semantics.enumDiscriminant.value_or(
              static_cast<std::uint32_t>(variantEdge->index)),
          {}};
      for (const auto *edge :
           childrenOf(variantIndex, DeclarationKind::EnumVariantPayload))
        variant.fields.push_back(field(*edge));
      for (const auto *edge :
           childrenOf(variantIndex, DeclarationKind::EnumVariantField))
        variant.fields.push_back(field(*edge));
      result.variants.push_back(std::move(variant));
    }
    return result;
  }

  std::vector<HirParameter> parameters(std::size_t owner) {
    std::vector<const DeclarationEdge *> edges =
        childrenOf(owner, DeclarationKind::ReceiverParameter);
    auto values = childrenOf(owner, DeclarationKind::ValueParameter);
    edges.insert(edges.end(), values.begin(), values.end());
    std::sort(edges.begin(), edges.end(), [](const auto *left,
                                             const auto *right) {
      return left->index < right->index;
    });
    std::vector<HirParameter> result;
    for (const auto *edge : edges) {
      const auto index = declarationIndex_.at(edge->child.value);
      const auto &node = declarations_.nodes[index];
      const auto type = declaredType(node, "parameter");
      std::optional<HirPatternId> pattern;
      if (node.pattern)
        pattern = lookupPattern(*node.pattern);
      if (!pattern)
        diagnoseDeclaration(HirDeclDiagnosticCode::InvalidMetadata, node,
                            "parameter has no lowered pattern");
      if (pattern && pattern->value < result_.module.patterns.size()) {
        auto &payload = result_.module.patterns[pattern->value].payload;
        if (auto *binding = std::get_if<HirBindingPattern>(&payload))
          binding->mode = result_.declarations[index].semantics.bindingMode;
      }
      result_.declarations[index].declaredType = type;
      result_.declarations[index].pattern = pattern;
      result.push_back({result_.declarations[index].span,
                        static_cast<std::uint32_t>(edge->index),
                        pattern.value_or(HirPatternId{}),
                        type.value_or(HirTypeId{}),
                        result_.declarations[index].semantics.parameterAccess});
    }
    return result;
  }

  HirFunctionDeclaration functionPayload(std::size_t index) {
    const auto &node = declarations_.nodes[index];
    const auto functionId = result_.functionIds.at(node.id.value);
    auto &function = result_.module.functions[functionId.value];
    const auto returnType = declaredType(node, "function return");
    function.genericParameters = genericParameters(index);
    function.parameters = parameters(index);
    function.returnType = returnType.value_or(HirTypeId{});
    function.abi = result_.declarations[index].semantics.abi;
    function.exportedSymbol = result_.declarations[index].semantics.exportedSymbol;
    const auto &attributes = result_.declarations[index].semantics.attributes;
    function.isConst =
        std::find(attributes.begin(), attributes.end(), "Const") != attributes.end();
    function.isAsync = result_.declarations[index].semantics.isAsync;
    function.isExtern = node.kind == DeclarationKind::Extern ||
                        result_.declarations[index].semantics.isExtern;
    result_.declarations[index].declaredType = returnType;
    return {functionId};
  }

  HirConstDeclaration constPayload(std::size_t index) {
    const auto &node = declarations_.nodes[index];
    const auto type = declaredType(node, "constant");
    HirExpressionId initializer;
    const auto &semantics = result_.declarations[index].semantics;
    if (!semantics.initializer) {
      diagnoseDeclaration(HirDeclDiagnosticCode::MissingInitializer, node,
                          "constant/static declaration has no initializer");
    } else if (type) {
      initializer = HirExpressionId{
          static_cast<std::uint32_t>(result_.module.expressions.size())};
      HirLiteral literal{result_.declarations[index].span, *type,
                         semantics.initializer->value};
      result_.module.expressions.push_back(
          {initializer, result_.declarations[index].span, *type,
           AccessMode::Read, HirLiteralExpression{std::move(literal)}});
    }
    result_.declarations[index].declaredType = type;
    return {type.value_or(HirTypeId{}), initializer};
  }

  void fillDeclarations() {
    for (std::size_t index = 0; index < declarations_.nodes.size(); ++index) {
      const auto &node = declarations_.nodes[index];
      if (node.declaredType) {
        if (const auto type = lookupType(*node.declaredType))
          result_.declarations[index].declaredType = *type;
        else
          diagnoseDeclaration(HirDeclDiagnosticCode::MissingType, node,
                              "declared type is missing: " +
                                  node.declaredType->value);
      }
      if (node.pattern) {
        if (const auto pattern = lookupPattern(*node.pattern))
          result_.declarations[index].pattern = *pattern;
        else
          diagnoseDeclaration(HirDeclDiagnosticCode::MissingPatternType, node,
                              "declaration pattern is missing: " +
                                  node.pattern->value);
      }
      const auto relations = declarationTypeEdges_.find(index);
      if (relations != declarationTypeEdges_.end()) {
        for (const auto *edge : relations->second) {
          if (const auto type = lookupType(edge->child))
            result_.declarations[index].relatedTypes.push_back(*type);
        }
      }
      if (!result_.declarationIds.contains(node.id.value))
        continue;
      auto &target = result_.module.declarations[
          result_.declarations[index].hirDeclaration->value];
      switch (node.kind) {
      case DeclarationKind::Import: {
        const auto &semantics = result_.declarations[index].semantics;
        target.payload = HirImportDeclaration{
            semantics.importPath.value_or(SymbolPath{})};
        break;
      }
      case DeclarationKind::Const:
      case DeclarationKind::Static:
      case DeclarationKind::ImplConst:
        target.payload = constPayload(index);
        break;
      case DeclarationKind::Enum:
        target.payload = enumPayload(index);
        break;
      case DeclarationKind::Struct:
      case DeclarationKind::Interface:
      case DeclarationKind::Impl:
        target.payload = structPayload(index);
        break;
      case DeclarationKind::Function:
      case DeclarationKind::Extern:
      case DeclarationKind::InterfaceMethod:
      case DeclarationKind::ImplMethod:
      case DeclarationKind::Destroy:
        target.payload = functionPayload(index);
        break;
      case DeclarationKind::TypeAlias: {
        const auto type = declaredType(node, "type alias");
        result_.declarations[index].declaredType = type;
        target.payload = HirTypeAliasDeclaration{
            genericParameters(index), type.value_or(HirTypeId{})};
        break;
      }
      case DeclarationKind::Unknown:
      case DeclarationKind::Module:
      case DeclarationKind::EnumVariant:
      case DeclarationKind::EnumVariantPayload:
      case DeclarationKind::EnumVariantField:
      case DeclarationKind::StructField:
      case DeclarationKind::InterfaceField:
      case DeclarationKind::ValueParameter:
      case DeclarationKind::ReceiverParameter:
      case DeclarationKind::TypeGenericParameter:
      case DeclarationKind::ConstGenericParameter:
        diagnoseDeclaration(HirDeclDiagnosticCode::InternalInvariant, node,
                            "non-core declaration received a core HIR id");
        break;
      }
    }
  }

  void validateUnusedInputs() {
    for (const auto &[key, value] : package_.declarations) {
      static_cast<void>(value);
      if (!declarationIndex_.contains(key))
        diagnose(HirDeclDiagnosticCode::InvalidMetadata, package_.moduleSpan,
                 "declaration metadata references an unknown source id: " + key);
    }
    for (const auto &[key, value] : package_.genericArguments) {
      static_cast<void>(value);
      if (!typeIndex_.contains(key) && !patternIndex_.contains(key))
        diagnose(HirDeclDiagnosticCode::InvalidMetadata, package_.moduleSpan,
                 "generic arguments reference an unknown source id: " + key);
    }
    for (const auto &[key, value] : package_.patternTypes) {
      static_cast<void>(value);
      if (!patternIndex_.contains(key))
        diagnose(HirDeclDiagnosticCode::InvalidMetadata, package_.moduleSpan,
                 "pattern type references an unknown pattern id: " + key);
    }
    for (const auto &[key, value] : package_.patternFieldNames) {
      static_cast<void>(value);
      if (!patternIndex_.contains(key))
        diagnose(HirDeclDiagnosticCode::InvalidMetadata, package_.moduleSpan,
                 "pattern fields reference an unknown pattern id: " + key);
    }
  }

  const DeclarationGraph &declarations_;
  const TypeGraph &types_;
  const PatternGraph &patterns_;
  const HirDeclPackageContext &package_;
  HirDeclLoweringResult result_;
  std::unordered_map<std::string, std::size_t> declarationIndex_;
  std::unordered_map<std::string, std::size_t> typeIndex_;
  std::unordered_map<std::string, std::size_t> patternIndex_;
  std::unordered_map<std::size_t, std::vector<const DeclarationEdge *>> children_;
  std::unordered_map<std::size_t, std::vector<const DeclarationEdge *>> parents_;
  std::unordered_map<std::size_t, std::vector<const DeclarationTypeEdge *>>
      declarationTypeEdges_;
  std::unordered_map<std::size_t, std::vector<const TypeEdge *>> typeEdges_;
  std::unordered_map<std::size_t, std::vector<const PatternEdge *>> patternEdges_;
  std::vector<SymbolPath> declarationPaths_;
};

} // namespace

const std::vector<HirResolverSymbol> &HirResolverSymbolTable::symbols() const {
  return symbols_;
}

const HirResolverSymbol *
HirResolverSymbolTable::find(const DeclarationId &source) const {
  const auto found = std::find_if(symbols_.begin(), symbols_.end(),
                                  [&](const auto &symbol) {
                                    return symbol.source == source;
                                  });
  return found == symbols_.end() ? nullptr : &*found;
}

HirSymbolResolution
HirResolverSymbolTable::resolve(std::string_view name,
                                const SymbolPath &scope) const {
  const auto parts = splitPath(name);
  if (parts.empty())
    return {};
  std::vector<const HirResolverSymbol *> matches;
  const bool qualified = parts.size() > 1;
  if (qualified) {
    for (const auto &symbol : symbols_) {
      if (pathEndsWith(symbol.path, parts))
        matches.push_back(&symbol);
    }
  } else {
    SymbolPath candidate = scope;
    while (true) {
      candidate.segments.push_back(parts.front());
      for (const auto &symbol : symbols_) {
        if (samePath(symbol.path, candidate))
          matches.push_back(&symbol);
      }
      candidate.segments.pop_back();
      if (!matches.empty() || candidate.segments.empty())
        break;
      candidate.segments.pop_back();
    }
    if (matches.empty()) {
      for (const auto &symbol : symbols_) {
        if (!symbol.path.segments.empty() &&
            symbol.path.segments.back() == parts.front())
          matches.push_back(&symbol);
      }
    }
  }
  if (matches.empty())
    return {HirSymbolResolutionKind::NotFound, nullptr};
  if (matches.size() != 1)
    return {HirSymbolResolutionKind::Ambiguous, nullptr};
  return {HirSymbolResolutionKind::Found, matches.front()};
}

bool HirDeclLoweringVerification::accepted() const {
  return sourceDeclarations == representedDeclarations &&
         sourceTypes == loweredTypes && sourcePatterns == loweredPatterns &&
         duplicateSymbols == 0 && danglingHirReferences == 0 && errors == 0;
}

bool HirDeclLoweringResult::accepted() const {
  return verification.accepted();
}

HirDeclLoweringVerification
verifyHirDeclLowering(const HirDeclLoweringResult &result) {
  HirDeclLoweringVerification verification;
  verification.sourceDeclarations = result.declarations.size();
  verification.representedDeclarations = result.declarations.size();
  verification.sourceTypes = result.typeIds.size();
  verification.loweredTypes = result.module.types.size();
  verification.sourcePatterns = result.patternIds.size();
  verification.loweredPatterns = result.module.patterns.size();
  verification.errors = static_cast<std::size_t>(std::count_if(
      result.diagnostics.begin(), result.diagnostics.end(), [](const auto &item) {
        return item.severity == HirDeclDiagnosticSeverity::Error;
      }));

  std::set<std::vector<std::string>> paths;
  for (const auto &symbol : result.symbols.symbols()) {
    if (!paths.insert(symbol.path.segments).second)
      ++verification.duplicateSymbols;
  }

  const auto declarationExists = [&](HirDeclarationId id) {
    return validId(id, result.module.declarations.size()) &&
           result.module.declarations[id.value].id == id;
  };
  const auto functionExists = [&](HirFunctionId id) {
    return validId(id, result.module.functions.size()) &&
           result.module.functions[id.value].id == id;
  };
  const auto typeExists = [&](HirTypeId id) {
    return validId(id, result.module.types.size()) &&
           result.module.types[id.value].id == id;
  };
  const auto patternExists = [&](HirPatternId id) {
    return validId(id, result.module.patterns.size()) &&
           result.module.patterns[id.value].id == id;
  };
  const auto expressionExists = [&](HirExpressionId id) {
    return validId(id, result.module.expressions.size()) &&
           result.module.expressions[id.value].id == id;
  };
  for (const auto &declaration : result.declarations) {
    if (declaration.hirDeclaration &&
        !declarationExists(*declaration.hirDeclaration))
      ++verification.danglingHirReferences;
    if (declaration.hirFunction && !functionExists(*declaration.hirFunction))
      ++verification.danglingHirReferences;
    if (declaration.declaredType && !typeExists(*declaration.declaredType))
      ++verification.danglingHirReferences;
    if (declaration.pattern && !patternExists(*declaration.pattern))
      ++verification.danglingHirReferences;
    for (const auto type : declaration.relatedTypes)
      if (!typeExists(type))
        ++verification.danglingHirReferences;
  }
  const auto verifyGenericParameters = [&](const auto &parameters) {
    for (const auto &parameter : parameters)
      if (parameter.type && !typeExists(*parameter.type))
        ++verification.danglingHirReferences;
  };
  const auto verifyFields = [&](const auto &fields) {
    for (const auto &field : fields)
      if (!typeExists(field.type))
        ++verification.danglingHirReferences;
  };
  for (const auto &declaration : result.module.declarations) {
    std::visit(
        [&](const auto &payload) {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, HirFunctionDeclaration>) {
            if (!functionExists(payload.function))
              ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload,
                                              HirStructDeclaration>) {
            verifyGenericParameters(payload.genericParameters);
            verifyFields(payload.fields);
          } else if constexpr (std::is_same_v<Payload, HirEnumDeclaration>) {
            verifyGenericParameters(payload.genericParameters);
            for (const auto &variant : payload.variants)
              verifyFields(variant.fields);
          } else if constexpr (std::is_same_v<Payload, HirConstDeclaration>) {
            if (!typeExists(payload.type))
              ++verification.danglingHirReferences;
            if (!expressionExists(payload.initializer))
              ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload,
                                              HirTypeAliasDeclaration>) {
            verifyGenericParameters(payload.genericParameters);
            if (!typeExists(payload.target))
              ++verification.danglingHirReferences;
          }
        },
        declaration.payload);
  }
  for (const auto &function : result.module.functions) {
    verifyGenericParameters(function.genericParameters);
    if (!typeExists(function.returnType))
      ++verification.danglingHirReferences;
    for (const auto &parameter : function.parameters) {
      if (!typeExists(parameter.type))
        ++verification.danglingHirReferences;
      if (!patternExists(parameter.pattern))
        ++verification.danglingHirReferences;
    }
  }
  for (const auto &expression : result.module.expressions) {
    if (!typeExists(expression.type))
      ++verification.danglingHirReferences;
    if (const auto *literal =
            std::get_if<HirLiteralExpression>(&expression.payload)) {
      if (!typeExists(literal->literal.type))
        ++verification.danglingHirReferences;
    }
  }
  for (const auto &type : result.module.types) {
    std::visit(
        [&](const auto &payload) {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, HirNamedType>) {
            if (!declarationExists(payload.declaration))
              ++verification.danglingHirReferences;
            for (const auto &argument : payload.arguments) {
              std::visit(
                  [&](const auto &value) {
                    using Value = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<Value,
                                                 HirTypeGenericArgument> ||
                                  std::is_same_v<Value,
                                                 HirConstGenericArgument>)
                      if (!typeExists(value.type))
                        ++verification.danglingHirReferences;
                  },
                  argument);
            }
          } else if constexpr (std::is_same_v<Payload, HirTupleType>) {
            for (const auto child : payload.elements)
              if (!typeExists(child))
                ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirArrayType> ||
                               std::is_same_v<Payload, HirSliceType>) {
            if (!typeExists(payload.element))
              ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirReferenceType>) {
            if (!typeExists(payload.referent))
              ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirFunctionType>) {
            for (const auto parameter : payload.parameters)
              if (!typeExists(parameter))
                ++verification.danglingHirReferences;
            if (!typeExists(payload.result))
              ++verification.danglingHirReferences;
          }
        },
        type.payload);
  }
  for (const auto &pattern : result.module.patterns) {
    if (!typeExists(pattern.type))
      ++verification.danglingHirReferences;
    std::visit(
        [&](const auto &payload) {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, HirBindingPattern>) {
            if (payload.subpattern && !patternExists(*payload.subpattern))
              ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirTuplePattern>) {
            for (const auto child : payload.elements)
              if (!patternExists(child))
                ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirStructPattern>) {
            if (!declarationExists(payload.declaration))
              ++verification.danglingHirReferences;
            for (const auto &field : payload.fields)
              if (!patternExists(field.pattern))
                ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirVariantPattern>) {
            if (!declarationExists(payload.variant))
              ++verification.danglingHirReferences;
            for (const auto child : payload.positional)
              if (!patternExists(child))
                ++verification.danglingHirReferences;
            for (const auto &field : payload.fields)
              if (!patternExists(field.pattern))
                ++verification.danglingHirReferences;
          } else if constexpr (std::is_same_v<Payload, HirOrPattern>) {
            for (const auto child : payload.alternatives)
              if (!patternExists(child))
                ++verification.danglingHirReferences;
          }
        },
        pattern.payload);
  }
  return verification;
}

HirDeclLoweringResult lowerHirDeclarations(
    const DeclarationGraph &declarations, const TypeGraph &types,
    const PatternGraph &patterns, const HirDeclPackageContext &package) {
  return Builder(declarations, types, patterns, package).run();
}

} // namespace zeno::stage0::semantic
