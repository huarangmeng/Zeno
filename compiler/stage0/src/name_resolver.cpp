#include "name_resolver.h"

#include "module_loader.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace zeno::stage0 {
namespace {

using frontend::AccessMode;
using frontend::BinaryExpr;
using frontend::Block;
using frontend::BlockExpr;
using frontend::CallExpr;
using frontend::CastExpr;
using frontend::ClosureExpr;
using frontend::ConstantDecl;
using frontend::ConstantStatement;
using frontend::EnumDecl;
using frontend::EnumShortExpr;
using frontend::ExampleDecl;
using frontend::Expr;
using frontend::FieldExpr;
using frontend::ForeignDecl;
using frontend::GenericArgument;
using frontend::GenericParameter;
using frontend::Identifier;
using frontend::IfExpr;
using frontend::ImplDecl;
using frontend::ImplMember;
using frontend::ImplTypeAlias;
using frontend::IndexExpr;
using frontend::InterfaceDecl;
using frontend::IsExpr;
using frontend::Item;
using frontend::MatchExpr;
using frontend::NamedType;
using frontend::Pattern;
using frontend::PathPattern;
using frontend::RecordDecl;
using frontend::SourceSpan;
using frontend::Statement;
using frontend::StaticDecl;
using frontend::StructField;
using frontend::StructLiteralExpr;
using frontend::TypeAliasDecl;
using frontend::TypeNode;
using frontend::UseDecl;
using frontend::Visibility;

frontend::SourceSpan toFrontendSpan(const TextSpan &span) {
  frontend::SourceSpan result;
  result.file = span.file;
  result.begin = {span.begin.byte, span.begin.line, span.begin.column};
  result.end = {span.end.byte, span.end.line, span.end.column};
  if (result.end.offset < result.begin.offset ||
      result.end.line < result.begin.line) {
    result.end = result.begin;
  }
  return result;
}

int visibilityRank(Visibility visibility) {
  switch (visibility) {
  case Visibility::Private:
    return 0;
  case Visibility::Package:
    return 1;
  case Visibility::Public:
    return 2;
  }
  return 0;
}

std::string_view visibilityName(Visibility visibility) {
  switch (visibility) {
  case Visibility::Private:
    return "private";
  case Visibility::Package:
    return "package";
  case Visibility::Public:
    return "public";
  }
  return "private";
}

bool isPrimitiveTypeName(std::string_view name) {
  static const std::unordered_set<std::string_view> names = {
      "Bool", "Char",  "I8",   "I16",  "I32",  "I64",  "ISize", "U8",
      "U16",  "U32",   "U64",  "USize", "F32", "F64",  "Unit",  "Never",
  };
  return names.contains(name);
}

bool isEffectConstraintName(std::string_view name) {
  return name == "NoAlloc" || name == "NoPanic" || name == "NoBlock" ||
         name == "Pure";
}

std::string lowerCopy(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  for (const char character : value) {
    result.push_back(static_cast<char>(
        std::tolower(static_cast<unsigned char>(character))));
  }
  return result;
}

std::string lastSegment(std::string_view modulePath) {
  const std::size_t dot = modulePath.rfind('.');
  if (dot == std::string_view::npos)
    return std::string(modulePath);
  return std::string(modulePath.substr(dot + 1));
}

std::vector<std::string> splitDots(std::string_view text) {
  std::vector<std::string> segments;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t dot = text.find('.', start);
    const std::size_t end =
        dot == std::string_view::npos ? text.size() : dot;
    if (end > start)
      segments.emplace_back(text.substr(start, end - start));
    if (dot == std::string_view::npos)
      break;
    start = dot + 1;
  }
  return segments;
}

std::string joinSegments(const std::vector<std::string> &segments,
                         std::size_t count) {
  std::string result;
  for (std::size_t index = 0; index < count && index < segments.size();
       ++index) {
    if (!result.empty())
      result.push_back('.');
    result += segments[index];
  }
  return result;
}

bool isTypeSymbolKind(ResolvedSymbolKind kind) {
  return kind == ResolvedSymbolKind::Record ||
         kind == ResolvedSymbolKind::Enum ||
         kind == ResolvedSymbolKind::TypeAlias ||
         kind == ResolvedSymbolKind::Interface;
}

semantic::HirBuiltinTypeRole builtinRoleFor(const std::string &modulePath,
                                            const std::string &name) {
  using Role = semantic::HirBuiltinTypeRole;
  static const std::map<std::pair<std::string, std::string>, Role> roles = {
      {{"core.slice", "Text"}, Role::Text},
      {{"core.slice", "Slice"}, Role::Slice},
      {{"core.slice", "MutSlice"}, Role::MutSlice},
      {{"alloc.collections", "String"}, Role::String},
      {{"alloc.collections", "Vec"}, Role::Vec},
      {{"alloc.collections", "Buffer"}, Role::Buffer},
      {{"alloc.collections", "Map"}, Role::Map},
      {{"alloc.collections", "MapSlot"}, Role::MapSlot},
      {{"alloc.box", "Box"}, Role::Box},
      {{"alloc.box", "Shared"}, Role::Shared},
      {{"std.sync", "Mutex"}, Role::Mutex},
      {{"std.sync", "MutexGuard"}, Role::MutexGuard},
      {{"core.option", "Option"}, Role::Option},
      {{"core.result", "Result"}, Role::Result},
      {{"std.task", "TaskGroup"}, Role::TaskGroup},
  };
  const auto found = roles.find({modulePath, name});
  if (found == roles.end())
    return Role::None;
  return found->second;
}

struct UseEdge {
  std::uint32_t target = 0;
  SourceSpan span;
  std::string targetModulePath;
};

struct UseResolution {
  enum class Kind : std::uint8_t { Unresolved, Module, Item, Group };

  const UseDecl *decl = nullptr;
  Kind kind = Kind::Unresolved;
  std::uint32_t targetModule = 0;
  std::string targetModulePath;
};

enum class BindingOrigin : std::uint8_t { Prelude, Import, Local };

struct BindingState {
  std::uint32_t symbolId = 0;
  bool viaPrelude = false;
  BindingOrigin origin = BindingOrigin::Prelude;
  SourceSpan span;
};

struct ExprRef {
  enum class Category : std::uint8_t {
    Unknown,
    Local,
    ModuleRef,
    SymbolRef,
    PrimitiveType,
    GenericParam,
    SelfType,
  };

  Category category = Category::Unknown;
  std::uint32_t symbolId = 0;
  std::uint32_t moduleId = 0;
};

class Resolver {
public:
  explicit Resolver(LoadedModuleSet loaded) : loaded_(std::move(loaded)) {}

  ResolvePackageResult run() {
    fatal_ = loaded_.fatal;
    rootPackage_ = loaded_.rootPackage;
    rootManifest_ = loaded_.rootManifest;
    diagnostics_ = std::move(loaded_.diagnostics);
    modules_ = std::move(loaded_.modules);
    packages_ = std::move(loaded_.packages);
    singleFile_ = loaded_.singleFile;

    for (auto &package : packages_)
      packageByName_.emplace(package.name, &package);
    for (const auto &package : packages_) {
      auto &aliases = packageAliasMap_[package.name];
      for (const auto &alias : package.aliases)
        aliases.emplace(alias.key, alias.packageName);
    }

    if (fatal_ || modules_.empty()) {
      sortDiagnostics(diagnostics_);
      ResolvePackageResult result;
      result.diagnostics = std::move(diagnostics_);
      return result;
    }

    buildModuleGraph();
    buildSymbols();
    buildModuleScopes();
    resolveImplementations();
    resolveDeclarations();
    buildEntryAndExamples();

    sortDiagnostics(diagnostics_);

    ResolvedPackage package;
    package.rootPackage = rootPackage_;
    package.rootManifest = rootManifest_;
    package.modules = std::move(modules_);
    package.symbols = std::move(symbols_);
    package.impls = std::move(impls_);
    package.moduleScopes = std::move(finalScopes_);
    package.entryFunctionSymbol = entryFunctionSymbol_;
    package.exampleModules = std::move(exampleModules_);

    ResolvePackageResult result;
    result.package = std::move(package);
    result.diagnostics = std::move(diagnostics_);
    return result;
  }

private:
  // ------------------------------------------------------------------
  // Diagnostics and shared lookups
  // ------------------------------------------------------------------

  Diagnostic makeDiag(std::string code, std::string message,
                      const SourceSpan &span, std::string category,
                      std::string package) {
    return makeError(std::move(code), std::move(message), "frontend",
                     std::move(category), toTextSpan(span),
                     std::move(package));
  }

  void reportError(std::string code, std::string message,
                   const SourceSpan &span, std::string category = "name") {
    diagnostics_.push_back(
        makeDiag(std::move(code), std::move(message), span,
                 std::move(category), currentPackage_));
  }

  void reportModuleError(std::uint32_t moduleId, std::string code,
                         std::string message, const SourceSpan &span,
                         std::string category = "module") {
    diagnostics_.push_back(
        makeDiag(std::move(code), std::move(message), span,
                 std::move(category), modules_[moduleId].packageName));
  }

  std::optional<std::string> resolveAlias(const std::string &packageName,
                                          const std::string &alias) const {
    const auto packageIt = packageAliasMap_.find(packageName);
    if (packageIt == packageAliasMap_.end())
      return std::nullopt;
    const auto aliasIt = packageIt->second.find(alias);
    if (aliasIt == packageIt->second.end())
      return std::nullopt;
    return aliasIt->second;
  }

  bool isAccessible(std::uint32_t symbolId, std::uint32_t fromModule) const {
    const ResolvedSymbol &symbol = symbols_[symbolId];
    if (symbol.kind == ResolvedSymbolKind::Module)
      return true;
    if (symbol.moduleId == fromModule)
      return true;
    if (symbol.packageName == modules_[fromModule].packageName)
      return symbol.visibility != Visibility::Private;
    return symbol.visibility == Visibility::Public;
  }

  void reportAccessError(std::uint32_t symbolId, std::uint32_t fromModule,
                         const SourceSpan &span) {
    const ResolvedSymbol &symbol = symbols_[symbolId];
    std::string message;
    if (symbol.visibility == Visibility::Private) {
      message = "name '" + symbol.name + "' is private in module '" +
                modules_[symbol.moduleId].modulePath + "'";
    } else if (symbol.visibility == Visibility::Package) {
      message = "name '" + symbol.name +
                "' has package visibility and is not accessible from package '" +
                modules_[fromModule].packageName + "'";
    } else {
      message = "name '" + symbol.name + "' is not visible";
    }
    Diagnostic diagnostic = makeDiag(
        "E0202", std::move(message), span, "name",
        modules_[fromModule].packageName);
    diagnostic.labels.push_back({symbol.span, "declared here"});
    if (symbol.visibility == Visibility::Private) {
      diagnostic.help.push_back(
          "declare it 'pkg' for package visibility or 'pub' for external use");
    }
    diagnostics_.push_back(std::move(diagnostic));
  }

  void maybeCheckExposureLeak(std::uint32_t symbolId,
                              const SourceSpan &useSpan) {
    if (!leakVisibility_.has_value())
      return;
    const ResolvedSymbol &symbol = symbols_[symbolId];
    if (symbol.kind == ResolvedSymbolKind::Module)
      return;
    if (visibilityRank(symbol.visibility) >=
        visibilityRank(*leakVisibility_))
      return;
    if (*leakVisibility_ == Visibility::Private)
      return;
    Diagnostic diagnostic = makeDiag(
        "E0202",
        std::string(*leakVisibility_ == Visibility::Public ? "public"
                                                          : "package") +
            " declaration exposes " +
            std::string(visibilityName(symbol.visibility)) + " name '" +
            symbol.name + "'",
        useSpan, "name", currentPackage_);
    diagnostic.labels.push_back(
        {symbol.span, "'" + symbol.name + "' is declared here"});
    diagnostics_.push_back(std::move(diagnostic));
  }

  // ------------------------------------------------------------------
  // Stage 1: file dependency graph and topological ordering
  // ------------------------------------------------------------------

  void resolveUseTarget(std::uint32_t moduleId, const UseDecl &decl,
                        const std::map<std::string, std::uint32_t> &rawPaths,
                        const std::map<std::string, std::uint32_t> &rawLower,
                        UseResolution &out) {
    out.decl = &decl;
    out.kind = UseResolution::Kind::Unresolved;
    if (decl.path.empty())
      return;
    const std::string &packageName = modules_[moduleId].packageName;
    const Identifier &first = decl.path.front();
    const auto aliased = resolveAlias(packageName, first.name);
    if (!aliased.has_value()) {
      reportModuleError(
          moduleId, "E0102",
          "unknown package or dependency '" + first.name + "'", first.span);
      return;
    }
    std::vector<std::string> segments;
    segments.push_back(*aliased);
    for (std::size_t index = 1; index < decl.path.size(); ++index)
      segments.push_back(decl.path[index].name);

    auto lookupModule = [&](const std::string &path)
        -> std::optional<std::uint32_t> {
      const auto found = rawPaths.find(path);
      if (found == rawPaths.end())
        return std::nullopt;
      return found->second;
    };

    auto reportMissing = [&](const std::string &candidate) {
      const std::string lower = lowerCopy(candidate);
      const auto lowerFound = rawLower.find(lower);
      if (lowerFound != rawLower.end() &&
          modules_[lowerFound->second].modulePath != candidate) {
        const std::string &actual =
            modules_[lowerFound->second].modulePath;
        const std::vector<std::string> actualSegments = splitDots(actual);
        SourceSpan span = decl.span;
        for (std::size_t index = 1;
             index < decl.path.size() && index < actualSegments.size();
             ++index) {
          if (decl.path[index].name != actualSegments[index]) {
            span = decl.path[index].span;
            break;
          }
        }
        reportModuleError(
            moduleId, "E0102",
            "module path '" + candidate +
                "' does not match exact spelling '" + actual +
                "' (case mismatch)",
            span);
        return;
      }
      reportModuleError(moduleId, "E0102",
                        "module '" + candidate + "' not found",
                        decl.span);
    };

    if (decl.hasGroup) {
      if (segments.size() < 2) {
        reportModuleError(
            moduleId, "E0102",
            "use group must name a module before '.{'", decl.span);
        return;
      }
      const std::string modulePath = joinSegments(segments, segments.size());
      const auto target = lookupModule(modulePath);
      if (!target.has_value()) {
        reportMissing(modulePath);
        return;
      }
      out.kind = UseResolution::Kind::Group;
      out.targetModule = *target;
      out.targetModulePath = modulePath;
      return;
    }

    if (segments.size() < 2) {
      reportModuleError(
          moduleId, "E0102",
          "use path '" + joinSegments(segments, segments.size()) +
              "' does not name a module",
          decl.path.back().span);
      return;
    }
    const std::string fullPath = joinSegments(segments, segments.size());
    if (const auto target = lookupModule(fullPath); target.has_value()) {
      out.kind = UseResolution::Kind::Module;
      out.targetModule = *target;
      out.targetModulePath = fullPath;
      return;
    }
    const std::string prefixPath =
        joinSegments(segments, segments.size() - 1);
    if (const auto target = lookupModule(prefixPath);
        target.has_value()) {
      out.kind = UseResolution::Kind::Item;
      out.targetModule = *target;
      out.targetModulePath = prefixPath;
      return;
    }
    // Report the case-mismatch hint for the most specific candidate.
    if (rawLower.find(lowerCopy(prefixPath)) != rawLower.end()) {
      reportMissing(prefixPath);
    } else {
      reportMissing(fullPath);
    }
  }

  void reportCycle(const std::vector<std::uint32_t> &cycleNodes,
                   const std::vector<const UseEdge *> &cycleEdges) {
    if (cycleEdges.empty())
      return;
    std::vector<std::uint32_t> sortedNodes = cycleNodes;
    std::sort(sortedNodes.begin(), sortedNodes.end());
    std::string key;
    for (const std::uint32_t node : sortedNodes) {
      if (!key.empty())
        key.push_back(',');
      key += std::to_string(node);
    }
    key += "|";
    for (const UseEdge *edge : cycleEdges)
      key += std::to_string(edge->target) + ",";
    if (!reportedCycles_.insert(key).second)
      return;

    std::string chain;
    for (const std::uint32_t node : cycleNodes) {
      if (!chain.empty())
        chain += " -> ";
      chain += modules_[node].modulePath;
    }
    if (!cycleEdges.empty()) {
      if (!chain.empty())
        chain += " -> ";
      chain += modules_[cycleEdges.back()->target].modulePath;
    }

    const std::uint32_t firstFrom = cycleNodes.front();
    Diagnostic diagnostic = makeDiag(
        "E0103", "module dependency cycle detected: " + chain,
        cycleEdges.front()->span, "module",
        modules_[firstFrom].packageName);
    for (const UseEdge *edge : cycleEdges) {
      diagnostic.labels.push_back(
          {toTextSpan(edge->span),
           "imports module '" + modules_[edge->target].modulePath + "'"});
    }
    std::stable_sort(
        diagnostic.labels.begin(), diagnostic.labels.end(),
        [](const DiagnosticLabel &left, const DiagnosticLabel &right) {
          return std::tie(left.span.file, left.span.begin.byte,
                          left.span.begin.line, left.span.begin.column,
                          left.span.end.byte, left.message) <
                 std::tie(right.span.file, right.span.begin.byte,
                          right.span.begin.line, right.span.begin.column,
                          right.span.end.byte, right.message);
        });
    diagnostic.notes.push_back(
        "the file dependency graph must be acyclic; remove one of the "
        "imports or move shared declarations into a separate module");
    diagnostics_.push_back(std::move(diagnostic));
  }

  void buildModuleGraph() {
    const std::uint32_t count =
        static_cast<std::uint32_t>(modules_.size());
    for (std::uint32_t index = 0; index < count; ++index) {
      modules_[index].id = index;
      rawPathToId_[modules_[index].modulePath] = index;
      rawPathLower_[lowerCopy(modules_[index].modulePath)] = index;
    }

    std::vector<std::vector<UseResolution>> rawUses(count);
    std::vector<std::vector<UseEdge>> edges(count);
    for (std::uint32_t moduleId = 0; moduleId < count; ++moduleId) {
      for (const UseDecl &decl : modules_[moduleId].ast.uses) {
        UseResolution resolution;
        resolveUseTarget(moduleId, decl, rawPathToId_, rawPathLower_,
                         resolution);
        if (resolution.kind != UseResolution::Kind::Unresolved) {
          edges[moduleId].push_back(
              {resolution.targetModule, decl.span,
               resolution.targetModulePath});
        }
        rawUses[moduleId].push_back(std::move(resolution));
      }
    }

    // Cycle detection on the raw module indices.
    std::vector<int> color(count, 0);
    std::vector<std::uint32_t> stackNodes;
    std::vector<const UseEdge *> stackEdges;
    std::function<void(std::uint32_t)> dfs = [&](std::uint32_t node) {
      color[node] = 1;
      stackNodes.push_back(node);
      for (const UseEdge &edge : edges[node]) {
        const std::uint32_t target = edge.target;
        if (color[target] == 1) {
          const auto found =
              std::find(stackNodes.begin(), stackNodes.end(), target);
          if (found != stackNodes.end()) {
            const std::size_t index =
                static_cast<std::size_t>(found - stackNodes.begin());
            std::vector<std::uint32_t> cycleNodes(
                stackNodes.begin() + static_cast<std::ptrdiff_t>(index),
                stackNodes.end());
            std::vector<const UseEdge *> cycleEdges;
            for (std::size_t position = index;
                 position < stackEdges.size(); ++position)
              cycleEdges.push_back(stackEdges[position]);
            cycleEdges.push_back(&edge);
            reportCycle(cycleNodes, cycleEdges);
          }
        } else if (color[target] == 0) {
          stackEdges.push_back(&edge);
          dfs(target);
          stackEdges.pop_back();
        }
      }
      stackNodes.pop_back();
      color[node] = 2;
    };
    for (std::uint32_t index = 0; index < count; ++index) {
      if (color[index] == 0)
        dfs(index);
    }

    // Topological order with dependencies before importers. Back edges from
    // cycles are skipped; the cycle diagnostic above already rejects them.
    std::vector<bool> visited(count, false);
    std::vector<std::uint32_t> order;
    order.reserve(count);
    std::function<void(std::uint32_t)> visit = [&](std::uint32_t node) {
      if (visited[node])
        return;
      visited[node] = true;
      for (const UseEdge &edge : edges[node]) {
        if (edge.target != node)
          visit(edge.target);
      }
      order.push_back(node);
    };
    for (std::uint32_t index = 0; index < count; ++index)
      visit(index);

    std::vector<std::uint32_t> rawToNew(count, 0);
    for (std::uint32_t newId = 0; newId < count; ++newId)
      rawToNew[order[newId]] = newId;

    std::vector<LoadedModule> reordered;
    reordered.reserve(count);
    for (std::uint32_t newId = 0; newId < count; ++newId) {
      const std::uint32_t raw = order[newId];
      LoadedModule module = std::move(modules_[raw]);
      module.id = newId;
      module.importedModules.clear();
      reordered.push_back(std::move(module));
    }
    modules_ = std::move(reordered);

    modulePathToId_.clear();
    for (std::uint32_t index = 0; index < count; ++index)
      modulePathToId_[modules_[index].modulePath] = index;

    useResolutions_.assign(count, {});
    for (std::uint32_t newId = 0; newId < count; ++newId) {
      const std::uint32_t raw = order[newId];
      for (UseResolution resolution : rawUses[raw]) {
        if (resolution.kind != UseResolution::Kind::Unresolved) {
          resolution.targetModule = rawToNew[resolution.targetModule];
          const std::uint32_t target = resolution.targetModule;
          if (std::find(modules_[newId].importedModules.begin(),
                        modules_[newId].importedModules.end(),
                        target) == modules_[newId].importedModules.end()) {
            modules_[newId].importedModules.push_back(target);
          }
        }
        useResolutions_[newId].push_back(std::move(resolution));
      }
    }
  }

  // ------------------------------------------------------------------
  // Stage 2: symbol table construction
  // ------------------------------------------------------------------

  std::uint32_t addSymbol(ResolvedSymbol symbol) {
    symbol.id = static_cast<std::uint32_t>(symbols_.size());
    const std::uint32_t id = symbol.id;
    symbols_.push_back(std::move(symbol));
    return id;
  }

  std::uint32_t createTopLevelSymbol(std::uint32_t moduleId,
                                     std::size_t itemIndex,
                                     ResolvedSymbolKind kind,
                                     const Identifier &name, Visibility visibility,
                                     const SourceSpan &span) {
    ResolvedSymbol symbol;
    symbol.kind = kind;
    symbol.moduleId = moduleId;
    symbol.itemIndex = itemIndex;
    symbol.packageName = modules_[moduleId].packageName;
    symbol.qualifiedName =
        modules_[moduleId].modulePath + "." + name.name;
    symbol.name = name.name;
    symbol.visibility = visibility;
    symbol.builtinRole =
        builtinRoleFor(modules_[moduleId].modulePath, name.name);
    symbol.span = toTextSpan(span);
    const std::uint32_t id = addSymbol(std::move(symbol));
    auto &bindings = localBindings_[moduleId];
    const auto found = bindings.find(name.name);
    if (found != bindings.end()) {
      Diagnostic diagnostic = makeDiag(
          "E0203",
          "duplicate declaration '" + name.name + "' in module '" +
              modules_[moduleId].modulePath + "'",
          span, "name", modules_[moduleId].packageName);
      diagnostic.labels.push_back(
          {symbols_[found->second].span, "previous declaration here"});
      diagnostics_.push_back(std::move(diagnostic));
    } else {
      bindings.emplace(name.name, id);
      localBindingOrder_[moduleId].push_back({name.name, id});
    }
    return id;
  }

  std::uint32_t createNestedSymbol(std::uint32_t moduleId,
                                   std::size_t itemIndex,
                                   std::size_t memberIndex,
                                   ResolvedSymbolKind kind,
                                   std::string qualifiedName,
                                   const Identifier &name, Visibility visibility,
                                   const SourceSpan &span) {
    ResolvedSymbol symbol;
    symbol.kind = kind;
    symbol.moduleId = moduleId;
    symbol.itemIndex = itemIndex;
    symbol.memberIndex = memberIndex;
    symbol.packageName = modules_[moduleId].packageName;
    symbol.qualifiedName = std::move(qualifiedName);
    symbol.name = name.name;
    symbol.visibility = visibility;
    symbol.builtinRole = semantic::HirBuiltinTypeRole::None;
    symbol.span = toTextSpan(span);
    return addSymbol(std::move(symbol));
  }

  void reportDuplicateMember(std::uint32_t moduleId, const std::string &name,
                             const Identifier &nameIdentifier,
                             const std::unordered_map<std::string,
                                                      std::uint32_t> &known,
                             const std::string &ownerKind) {
    const auto found = known.find(name);
    if (found == known.end())
      return;
    Diagnostic diagnostic = makeDiag(
        "E0203",
        "duplicate " + ownerKind + " member '" + name + "' in module '" +
            modules_[moduleId].modulePath + "'",
        nameIdentifier.span, "name", modules_[moduleId].packageName);
    diagnostic.labels.push_back(
        {symbols_[found->second].span, "previous member here"});
    diagnostics_.push_back(std::move(diagnostic));
  }

  void createSyntheticSymbols() {
    std::uint32_t moduleId = 0;
    if (const auto found = modulePathToId_.find("core.traits");
        found != modulePathToId_.end()) {
      moduleId = found->second;
    }
    auto makeSynthetic = [&](const std::string &name,
                             ResolvedSymbolKind kind) {
      ResolvedSymbol symbol;
      symbol.kind = kind;
      symbol.moduleId = moduleId;
      symbol.itemIndex = 0;
      symbol.packageName = moduleId < modules_.size()
                               ? modules_[moduleId].packageName
                               : std::string("core");
      symbol.qualifiedName = "builtin." + name;
      symbol.name = name;
      symbol.visibility = Visibility::Public;
      symbol.builtinRole = semantic::HirBuiltinTypeRole::None;
      symbol.span = TextSpan{"<builtin>", {0, 1, 1}, {0, 1, 1}};
      syntheticSymbols_[name] = addSymbol(std::move(symbol));
    };
    for (const char *name :
         {"Bool", "Char", "I8", "I16", "I32", "I64", "ISize", "U8", "U16",
          "U32", "U64", "USize", "F32", "F64", "Unit", "Never"}) {
      makeSynthetic(name, ResolvedSymbolKind::Record);
    }
    for (const char *name : {"Fn", "MutFn", "OnceFn"})
      makeSynthetic(name, ResolvedSymbolKind::Interface);
  }

  std::optional<std::uint32_t>
  lookupTopLevel(std::string_view modulePath, std::string_view name) const {
    const auto moduleFound =
        modulePathToId_.find(std::string(modulePath));
    if (moduleFound == modulePathToId_.end())
      return std::nullopt;
    const auto itemFound =
        localBindings_[moduleFound->second].find(std::string(name));
    if (itemFound == localBindings_[moduleFound->second].end())
      return std::nullopt;
    return itemFound->second;
  }

  std::optional<std::uint32_t>
  lookupEnumVariant(std::uint32_t enumSymbol, std::string_view name) const {
    const auto found = enumVariantsById_.find(enumSymbol);
    if (found == enumVariantsById_.end())
      return std::nullopt;
    const auto variant = found->second.find(std::string(name));
    if (variant == found->second.end())
      return std::nullopt;
    return variant->second;
  }

  void buildPrelude() {
    std::unordered_set<std::string> seen;
    auto add = [&](const std::string &name, std::optional<std::uint32_t> id) {
      if (!id.has_value() || !seen.insert(name).second)
        return;
      preludeBindings_.push_back({name, *id});
    };
    auto addSynthetic = [&](const std::string &name) {
      const auto found = syntheticSymbols_.find(name);
      if (found != syntheticSymbols_.end())
        add(name, found->second);
      else
        add(name, std::nullopt);
    };
    auto addTop = [&](const std::string &name, std::string_view modulePath,
                      std::string_view itemName) {
      add(name, lookupTopLevel(modulePath, itemName));
    };
    auto addVariant = [&](const std::string &name, std::string_view modulePath,
                          std::string_view enumName,
                          std::string_view variantName) {
      const auto enumId = lookupTopLevel(modulePath, enumName);
      if (!enumId.has_value())
        return;
      add(name, lookupEnumVariant(*enumId, variantName));
    };

    for (const char *name :
         {"Bool", "Char", "I8", "I16", "I32", "I64", "ISize", "U8", "U16",
          "U32", "U64", "USize", "F32", "F64", "Unit", "Never"})
      addSynthetic(name);

    for (const char *name :
         {"Copy", "Send", "Sync", "Escapable", "Eq", "Ord", "Hash", "Clone",
          "Iterator", "ErrorFrom"})
      addTop(name, "core.traits", name);
    addTop("Format", "core.format", "Format");
    for (const char *name : {"Fn", "MutFn", "OnceFn"})
      addSynthetic(name);

    addTop("Option", "core.option", "Option");
    addVariant("Some", "core.option", "Option", "Some");
    addVariant("None", "core.option", "Option", "None");

    addTop("Result", "core.result", "Result");
    addVariant("Ok", "core.result", "Result", "Ok");
    addVariant("Err", "core.result", "Result", "Err");

    for (const char *name :
         {"Array", "Table", "Slice", "MutSlice", "Text", "Bytes",
          "MutBytes"})
      addTop(name, "core.slice", name);
    addTop("panic", "core.panic", "panic");

    for (const char *name : {"String", "Vec", "Buffer"})
      addTop(name, "alloc.collections", name);
    for (const char *name : {"Box", "Shared"})
      addTop(name, "alloc.box", name);
  }

  void buildSymbols() {
    const std::uint32_t count =
        static_cast<std::uint32_t>(modules_.size());
    moduleSymbolIds_.assign(count, 0);
    localBindings_.assign(count, {});
    localBindingOrder_.assign(count, {});

    for (std::uint32_t moduleId = 0; moduleId < count; ++moduleId) {
      ResolvedSymbol symbol;
      symbol.kind = ResolvedSymbolKind::Module;
      symbol.moduleId = moduleId;
      symbol.itemIndex = 0;
      symbol.packageName = modules_[moduleId].packageName;
      symbol.qualifiedName = modules_[moduleId].modulePath;
      symbol.name = lastSegment(modules_[moduleId].modulePath);
      symbol.visibility = Visibility::Public;
      symbol.builtinRole = semantic::HirBuiltinTypeRole::None;
      symbol.span =
          TextSpan{modules_[moduleId].displayPath, {0, 1, 1}, {0, 1, 1}};
      moduleSymbolIds_[moduleId] = addSymbol(std::move(symbol));
    }

    for (std::uint32_t moduleId = 0; moduleId < count; ++moduleId) {
      auto &items = modules_[moduleId].ast.items;
      for (std::size_t itemIndex = 0; itemIndex < items.size(); ++itemIndex) {
        const Item &item = items[itemIndex];
        if (const auto *function =
                std::get_if<frontend::FunctionDecl>(&item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::Function,
                               function->signature.name,
                               function->visibility,
                               function->signature.name.span);
        } else if (const auto *record =
                       std::get_if<RecordDecl>(&item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::Record, record->name,
                               record->visibility, record->name.span);
        } else if (const auto *enumeration =
                       std::get_if<EnumDecl>(&item.declaration)) {
          const std::uint32_t enumSymbol = createTopLevelSymbol(
              moduleId, itemIndex, ResolvedSymbolKind::Enum,
              enumeration->name, enumeration->visibility,
              enumeration->name.span);
          std::unordered_map<std::string, std::uint32_t> variants;
          for (std::size_t variantIndex = 0;
               variantIndex < enumeration->variants.size(); ++variantIndex) {
            const frontend::EnumVariant &variant =
                enumeration->variants[variantIndex];
            const std::uint32_t variantSymbol = createNestedSymbol(
                moduleId, itemIndex, variantIndex,
                ResolvedSymbolKind::EnumVariant,
                modules_[moduleId].modulePath + "." +
                    enumeration->name.name + "." + variant.name.name,
                variant.name, enumeration->visibility,
                variant.name.span);
            const auto existing = variants.find(variant.name.name);
            if (existing != variants.end()) {
              Diagnostic diagnostic = makeDiag(
                  "E0203",
                  "duplicate enum variant '" + variant.name.name + "' in enum '" +
                      enumeration->name.name + "'",
                  variant.name.span, "name",
                  modules_[moduleId].packageName);
              diagnostic.labels.push_back(
                  {symbols_[existing->second].span,
                   "previous variant here"});
              diagnostics_.push_back(std::move(diagnostic));
            } else {
              variants.emplace(variant.name.name, variantSymbol);
              variantNameIndex_[variant.name.name].push_back(variantSymbol);
            }
          }
          enumVariantsById_[enumSymbol] = std::move(variants);
        } else if (const auto *interface =
                       std::get_if<InterfaceDecl>(&item.declaration)) {
          const std::uint32_t interfaceSymbol = createTopLevelSymbol(
              moduleId, itemIndex, ResolvedSymbolKind::Interface,
              interface->name, interface->visibility,
              interface->name.span);
          std::unordered_map<std::string, std::uint32_t> members;
          for (std::size_t memberIndex = 0;
               memberIndex < interface->members.size(); ++memberIndex) {
            const frontend::InterfaceMember &member =
                interface->members[memberIndex];
            if (const auto *associated =
                    std::get_if<frontend::AssociatedType>(
                        &member.declaration)) {
              const std::uint32_t symbol = createNestedSymbol(
                  moduleId, itemIndex, memberIndex,
                  ResolvedSymbolKind::AssociatedType,
                  modules_[moduleId].modulePath + "." +
                      interface->name.name + "." + associated->name.name,
                  associated->name, interface->visibility,
                  associated->name.span);
              reportDuplicateMember(moduleId, associated->name.name,
                                    associated->name, members, "interface");
              members.emplace(associated->name.name, symbol);
              memberIndex_[interfaceSymbol][associated->name.name]
                  .push_back(symbol);
            } else if (const auto *function =
                           std::get_if<frontend::FunctionDecl>(
                               &member.declaration)) {
              const std::uint32_t symbol = createNestedSymbol(
                  moduleId, itemIndex, memberIndex,
                  ResolvedSymbolKind::Method,
                  modules_[moduleId].modulePath + "." +
                      interface->name.name + "." +
                      function->signature.name.name,
                  function->signature.name, interface->visibility,
                  function->signature.name.span);
              reportDuplicateMember(moduleId,
                                    function->signature.name.name,
                                    function->signature.name, members,
                                    "interface");
              members.emplace(function->signature.name.name, symbol);
              memberIndex_[interfaceSymbol]
                          [function->signature.name.name]
                              .push_back(symbol);
            }
          }
        } else if (const auto *implementation =
                       std::get_if<ImplDecl>(&item.declaration)) {
          ResolvedImpl entry;
          entry.moduleId = moduleId;
          entry.itemIndex = itemIndex;
          entry.trusted = implementation->isTrust;
          const std::size_t implIndex = impls_.size();
          impls_.push_back(entry);
          implCoords_.push_back({moduleId, itemIndex});
          implConstants_.emplace_back();
          implIndexByItem_[{moduleId, itemIndex}] = implIndex;

          std::unordered_map<std::string, std::uint32_t> members;
          bool sawDestroy = false;
          SourceSpan firstDestroySpan;
          for (std::size_t memberIndex = 0;
               memberIndex < implementation->members.size(); ++memberIndex) {
            const ImplMember &member = implementation->members[memberIndex];
            if (const auto *function =
                    std::get_if<frontend::FunctionDecl>(
                        &member.declaration)) {
              const std::uint32_t symbol = createNestedSymbol(
                  moduleId, itemIndex, memberIndex,
                  ResolvedSymbolKind::Method,
                  modules_[moduleId].modulePath + "." +
                      function->signature.name.name,
                  function->signature.name, function->visibility,
                  function->signature.name.span);
              reportDuplicateMember(moduleId,
                                    function->signature.name.name,
                                    function->signature.name, members,
                                    "implementation");
              members.emplace(function->signature.name.name, symbol);
              impls_[implIndex].methods.push_back(symbol);
            } else if (const auto *constant =
                           std::get_if<ConstantDecl>(
                               &member.declaration)) {
              const std::uint32_t symbol = createNestedSymbol(
                  moduleId, itemIndex, memberIndex,
                  ResolvedSymbolKind::Constant,
                  modules_[moduleId].modulePath + "." +
                      constant->name.name,
                  constant->name, constant->visibility,
                  constant->name.span);
              reportDuplicateMember(moduleId, constant->name.name,
                                    constant->name, members,
                                    "implementation");
              members.emplace(constant->name.name, symbol);
              implConstants_[implIndex].push_back(symbol);
            } else if (const auto *alias =
                           std::get_if<ImplTypeAlias>(
                               &member.declaration)) {
              const std::uint32_t symbol = createNestedSymbol(
                  moduleId, itemIndex, memberIndex,
                  ResolvedSymbolKind::AssociatedType,
                  modules_[moduleId].modulePath + "." + alias->name.name,
                  alias->name, Visibility::Private, alias->name.span);
              reportDuplicateMember(moduleId, alias->name.name, alias->name,
                                    members, "implementation");
              members.emplace(alias->name.name, symbol);
              impls_[implIndex].associatedTypes.push_back(symbol);
            } else if (const auto *destroy =
                           std::get_if<frontend::DestroyDecl>(
                               &member.declaration)) {
              if (sawDestroy) {
                Diagnostic diagnostic = makeDiag(
                    "E0203", "duplicate destroy declaration",
                    destroy->span, "name", modules_[moduleId].packageName);
                diagnostic.labels.push_back(
                    {toTextSpan(firstDestroySpan),
                     "previous destroy here"});
                diagnostics_.push_back(std::move(diagnostic));
              } else {
                sawDestroy = true;
                firstDestroySpan = destroy->span;
                impls_[implIndex].hasDestroy = true;
              }
            }
          }
        } else if (const auto *alias =
                       std::get_if<TypeAliasDecl>(&item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::TypeAlias, alias->name,
                               alias->visibility, alias->name.span);
        } else if (const auto *constant =
                       std::get_if<ConstantDecl>(&item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::Constant, constant->name,
                               constant->visibility, constant->name.span);
        } else if (const auto *staticItem =
                       std::get_if<StaticDecl>(&item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::Static, staticItem->name,
                               staticItem->visibility,
                               staticItem->name.span);
        } else if (const auto *foreign =
                       std::get_if<ForeignDecl>(&item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::Function,
                               foreign->signature.name, foreign->visibility,
                               foreign->signature.name.span);
        } else if (const auto *composition =
                       std::get_if<frontend::CompositionDecl>(
                           &item.declaration)) {
          createTopLevelSymbol(moduleId, itemIndex,
                               ResolvedSymbolKind::Composition,
                               composition->name, Visibility::Private,
                               composition->name.span);
        }
      }
    }

    createSyntheticSymbols();
    buildPrelude();
  }

  // ------------------------------------------------------------------
  // Stage 3: module scopes, imports and visibility checks
  // ------------------------------------------------------------------

  void buildModuleScopes() {
    const std::uint32_t count =
        static_cast<std::uint32_t>(modules_.size());
    scopeMap_.assign(count, {});
    finalScopes_.assign(count, {});

    for (std::uint32_t moduleId = 0; moduleId < count; ++moduleId) {
      currentModule_ = moduleId;
      currentPackage_ = modules_[moduleId].packageName;

      std::unordered_map<std::string, BindingState> bindings;
      for (const auto &[name, symbolId] : preludeBindings_) {
        BindingState state;
        state.symbolId = symbolId;
        state.viaPrelude = true;
        state.origin = BindingOrigin::Prelude;
        state.span = toFrontendSpan(symbols_[symbolId].span);
        bindings.emplace(name, state);
      }

      std::vector<std::string> importedOrder;
      auto addImportBinding =
          [&](const std::string &localName, std::uint32_t symbolId,
              const SourceSpan &span) {
            const auto localFound = localBindings_[moduleId].find(localName);
            if (localFound != localBindings_[moduleId].end() &&
                localFound->second != symbolId) {
              Diagnostic diagnostic = makeDiag(
                  "E0203",
                  "import '" + localName +
                      "' conflicts with a declaration in this module",
                  span, "name", modules_[moduleId].packageName);
              diagnostic.labels.push_back(
                  {symbols_[localFound->second].span, "declared here"});
              diagnostics_.push_back(std::move(diagnostic));
            }
            const auto existing = bindings.find(localName);
            if (existing != bindings.end()) {
              if (existing->second.origin == BindingOrigin::Prelude) {
                existing->second = BindingState{symbolId, false,
                                                BindingOrigin::Import, span};
                importedOrder.push_back(localName);
              } else if (existing->second.symbolId != symbolId) {
                Diagnostic diagnostic = makeDiag(
                    "E0203", "duplicate import binding '" + localName + "'",
                    span, "name", modules_[moduleId].packageName);
                diagnostic.labels.push_back(
                    {toTextSpan(existing->second.span),
                     "previous import here"});
                diagnostics_.push_back(std::move(diagnostic));
              }
            } else {
              bindings.emplace(localName,
                               BindingState{symbolId, false,
                                            BindingOrigin::Import, span});
              importedOrder.push_back(localName);
            }
          };

      for (const UseResolution &resolution : useResolutions_[moduleId]) {
        if (resolution.kind == UseResolution::Kind::Unresolved ||
            !resolution.decl) {
          continue;
        }
        const UseDecl &decl = *resolution.decl;
        const std::uint32_t targetModule = resolution.targetModule;
        if (resolution.kind == UseResolution::Kind::Module) {
          if (decl.path.empty())
            continue;
          const Identifier &name = decl.path.back();
          addImportBinding(name.name, moduleSymbolIds_[targetModule],
                           name.span);
          continue;
        }
        auto resolveItem = [&](const Identifier &name) {
          const auto found = localBindings_[targetModule].find(name.name);
          if (found == localBindings_[targetModule].end()) {
            reportError(
                "E0201",
                "name '" + name.name + "' is not defined in module '" +
                    modules_[targetModule].modulePath + "'",
                name.span);
            return;
          }
          const std::uint32_t symbolId = found->second;
          if (!isAccessible(symbolId, moduleId)) {
            reportAccessError(symbolId, moduleId, name.span);
            // Keep the binding to avoid cascading unresolved-name
            // diagnostics in the rest of the file.
            addImportBinding(name.name, symbolId, name.span);
            return;
          }
          addImportBinding(name.name, symbolId, name.span);
        };
        if (resolution.kind == UseResolution::Kind::Item) {
          if (!decl.path.empty())
            resolveItem(decl.path.back());
        } else if (resolution.kind == UseResolution::Kind::Group) {
          for (const Identifier &name : decl.group)
            resolveItem(name);
        }
      }

      for (const auto &[name, symbolId] : localBindingOrder_[moduleId]) {
        BindingState state;
        state.symbolId = symbolId;
        state.viaPrelude = false;
        state.origin = BindingOrigin::Local;
        state.span = toFrontendSpan(symbols_[symbolId].span);
        bindings[name] = state;
      }

      for (const auto &[name, state] : bindings)
        scopeMap_[moduleId][name] = state.symbolId;

      std::vector<ModuleScopeBinding> output;
      std::unordered_set<std::string> emitted;
      auto emit = [&](const std::string &name, BindingOrigin expected) {
        const auto found = bindings.find(name);
        if (found == bindings.end() || found->second.origin != expected)
          return;
        if (!emitted.insert(name).second)
          return;
        output.push_back(
            {name, found->second.symbolId, found->second.viaPrelude});
      };
      for (const auto &[name, symbolId] : preludeBindings_) {
        (void)symbolId;
        emit(name, BindingOrigin::Prelude);
      }
      for (const std::string &name : importedOrder)
        emit(name, BindingOrigin::Import);
      for (const auto &[name, symbolId] : localBindingOrder_[moduleId]) {
        (void)symbolId;
        emit(name, BindingOrigin::Local);
      }
      finalScopes_[moduleId] = std::move(output);
    }
  }

  // ------------------------------------------------------------------
  // Type resolution
  // ------------------------------------------------------------------

  bool isGenericParameter(const std::string &name) const {
    return std::find(genericParams_.begin(), genericParams_.end(), name) !=
           genericParams_.end();
  }

  void addGenericParameterNames(
      const std::vector<GenericParameter> &generics) {
    for (const auto &parameter : generics)
      genericParams_.push_back(parameter.name.name);
  }

  void resolveGenericParameterHeader(
      const std::vector<GenericParameter> &generics) {
    for (const auto &parameter : generics) {
      for (const auto &bound : parameter.bounds) {
        if (bound)
          resolveTypeNode(*bound);
      }
      if (parameter.defaultType)
        resolveTypeNode(*parameter.defaultType);
      if (parameter.constType)
        resolveTypeNode(*parameter.constType);
    }
  }

  std::optional<std::uint32_t> resolveNamedTypeNode(const NamedType &named) {
    if (named.path.empty())
      return std::nullopt;
    const Identifier &first = named.path.front();
    std::optional<std::uint32_t> result;
    if (first.name == "Self" || first.name == "self" ||
        isGenericParameter(first.name) ||
        isEffectConstraintName(first.name)) {
      // Language keywords, generic parameters and effect constraints are
      // accepted implicitly; generic arguments are still resolved below.
    } else if (isPrimitiveTypeName(first.name)) {
      const auto synthetic = syntheticSymbols_.find(first.name);
      if (synthetic != syntheticSymbols_.end())
        result = synthetic->second;
    } else {
      const auto scopeFound = scopeMap_[currentModule_].find(first.name);
      if (scopeFound == scopeMap_[currentModule_].end()) {
        reportError("E0201",
                    "unresolved type or name '" + first.name + "'",
                    first.span);
      } else {
        const std::uint32_t symbolId = scopeFound->second;
        const ResolvedSymbol &symbol = symbols_[symbolId];
        if (symbol.kind == ResolvedSymbolKind::Module) {
          if (named.path.size() < 2) {
            reportError("E0201",
                        "module '" + first.name +
                            "' cannot be used as a type",
                        first.span);
          } else {
            const Identifier &second = named.path[1];
            const auto targetFound =
                localBindings_[symbol.moduleId].find(second.name);
            if (targetFound == localBindings_[symbol.moduleId].end()) {
              reportError(
                  "E0201",
                  "module '" + symbol.qualifiedName + "' has no name '" +
                      second.name + "'",
                  second.span);
            } else {
              const std::uint32_t targetId = targetFound->second;
              if (!isAccessible(targetId, currentModule_)) {
                reportAccessError(targetId, currentModule_, second.span);
              } else {
                const ResolvedSymbol &target = symbols_[targetId];
                if (!isTypeSymbolKind(target.kind)) {
                  reportError("E0201",
                              "'" + second.name + "' is not a type",
                              second.span);
                } else {
                  maybeCheckExposureLeak(targetId, second.span);
                  result = targetId;
                }
              }
            }
          }
        } else {
          const bool typeProjection =
              named.path.size() > 1 &&
              symbol.kind == ResolvedSymbolKind::Interface;
          if (!isTypeSymbolKind(symbol.kind) && !typeProjection) {
            reportError("E0201", "'" + first.name + "' is not a type",
                        first.span);
          } else {
            maybeCheckExposureLeak(symbolId, first.span);
            result = symbolId;
          }
        }
      }
    }

    for (const GenericArgument &argument : named.arguments) {
      if (argument.kind == GenericArgument::Kind::Type &&
          argument.type) {
        resolveTypeNode(*argument.type);
      } else if (argument.kind ==
                     GenericArgument::Kind::ConstExpression &&
                 argument.expression) {
        resolveExpr(*argument.expression);
      }
    }
    return result;
  }

  std::optional<std::uint32_t> resolveTypeNode(const TypeNode &type) {
    if (const auto *named = std::get_if<NamedType>(&type.node))
      return resolveNamedTypeNode(*named);
    if (const auto *dynamic = std::get_if<frontend::DynType>(&type.node))
      return resolveNamedTypeNode(dynamic->named);
    if (const auto *tuple =
            std::get_if<frontend::TupleType>(&type.node)) {
      for (const auto &element : tuple->elements) {
        if (element)
          resolveTypeNode(*element);
      }
      return std::nullopt;
    }
    if (const auto *function =
            std::get_if<frontend::FunctionType>(&type.node)) {
      for (const auto &parameter : function->parameters) {
        if (parameter.type)
          resolveTypeNode(*parameter.type);
      }
      if (function->returnType.has_value() &&
          function->returnType->type) {
        resolveTypeNode(*function->returnType->type);
      }
      return std::nullopt;
    }
    return std::nullopt;
  }

  // ------------------------------------------------------------------
  // Stage 4: implementation index
  // ------------------------------------------------------------------

  void resolveImplementations() {
    std::map<std::pair<std::uint32_t, std::string>, std::uint32_t>
        inherentMethods;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t>
        traitImplementations;

    for (std::size_t implIndex = 0; implIndex < impls_.size(); ++implIndex) {
      const std::uint32_t moduleId = implCoords_[implIndex].first;
      const std::size_t itemIndex = implCoords_[implIndex].second;
      currentModule_ = moduleId;
      currentPackage_ = modules_[moduleId].packageName;
      genericParams_.clear();
      localScopes_.clear();
      leakVisibility_.reset();
      if (itemIndex >= modules_[moduleId].ast.items.size())
        continue;
      const Item &item = modules_[moduleId].ast.items[itemIndex];
      const auto *declaration = std::get_if<ImplDecl>(&item.declaration);
      if (!declaration)
        continue;
      addGenericParameterNames(declaration->generics);

      std::optional<std::uint32_t> targetId;
      if (declaration->type)
        targetId = resolveTypeNode(*declaration->type);

      std::optional<std::uint32_t> traitId;
      if (declaration->trait) {
        const auto resolved = resolveTypeNode(*declaration->trait);
        if (resolved.has_value()) {
          const ResolvedSymbol &traitSymbol = symbols_[*resolved];
          if (traitSymbol.kind != ResolvedSymbolKind::Interface) {
            Diagnostic diagnostic = makeDiag(
                "E0201",
                "'" + traitSymbol.name + "' is not an interface",
                declaration->trait->span, "name", currentPackage_);
            diagnostic.labels.push_back(
                {traitSymbol.span, "declared here"});
            diagnostics_.push_back(std::move(diagnostic));
          } else if (!isAccessible(*resolved, moduleId)) {
            reportAccessError(*resolved, moduleId,
                              declaration->trait->span);
          } else {
            traitId = resolved;
          }
        }
      }
      impls_[implIndex].targetSymbol = targetId.value_or(0);
      impls_[implIndex].interfaceSymbol = traitId;

      resolveGenericParameterHeader(declaration->generics);

      if (traitId.has_value() && targetId.has_value() &&
          *targetId != 0) {
        const auto key = std::make_pair(*traitId, *targetId);
        const auto existing = traitImplementations.find(key);
        if (existing != traitImplementations.end()) {
          const std::uint32_t previousModule =
              implCoords_[existing->second].first;
          const std::size_t previousItem =
              implCoords_[existing->second].second;
          Diagnostic diagnostic = makeDiag(
              "E0203",
              "overlapping implementation of interface '" +
                  symbols_[*traitId].name + "' for type '" +
                  symbols_[*targetId].name + "'",
              item.span, "name", currentPackage_);
          if (previousModule < modules_.size() &&
              previousItem <
                  modules_[previousModule].ast.items.size()) {
            diagnostic.labels.push_back(
                {toTextSpan(modules_[previousModule]
                                .ast.items[previousItem]
                                .span),
                 "previous implementation here"});
          }
          diagnostics_.push_back(std::move(diagnostic));
        } else {
          traitImplementations.emplace(key, implIndex);
        }
      }

      std::string targetName;
      if (targetId.has_value() && *targetId < symbols_.size()) {
        targetName = symbols_[*targetId].name;
      } else if (declaration->type) {
        if (const auto *named =
                std::get_if<NamedType>(&declaration->type->node);
            named && !named->path.empty())
          targetName = named->path.back().name;
      }
      if (targetName.empty())
        targetName = "impl";
      const std::string interfaceName =
          traitId.has_value() ? symbols_[*traitId].name : std::string();

      for (const std::uint32_t methodSymbol :
           impls_[implIndex].methods) {
        ResolvedSymbol &method = symbols_[methodSymbol];
        if (traitId.has_value())
          method.visibility = symbols_[*traitId].visibility;
        if (!traitId.has_value() && targetId.has_value() &&
            *targetId < symbols_.size()) {
          const ResolvedSymbol &target = symbols_[*targetId];
          if (visibilityRank(method.visibility) >
              visibilityRank(target.visibility)) {
            Diagnostic diagnostic = makeDiag(
                "E0202",
                "method '" + method.name +
                    "' visibility exceeds its target type visibility",
                toFrontendSpan(method.span), "name", currentPackage_);
            diagnostic.labels.push_back(
                {target.span, "target type declared here"});
            diagnostics_.push_back(std::move(diagnostic));
          }
        }
        if (targetId.has_value() && *targetId < symbols_.size()) {
          const ResolvedSymbol &target = symbols_[*targetId];
          if (visibilityRank(method.visibility) >
              visibilityRank(target.visibility)) {
            method.visibility = target.visibility;
          }
        }
        method.qualifiedName =
            modules_[moduleId].modulePath + "." + targetName;
        if (traitId.has_value())
          method.qualifiedName += "." + interfaceName;
        method.qualifiedName += "." + method.name;

        if (targetId.has_value() && *targetId != 0) {
          memberIndex_[*targetId][method.name].push_back(methodSymbol);
        }
        if (!traitId.has_value() && targetId.has_value() &&
            *targetId != 0) {
          const auto key = std::make_pair(*targetId, method.name);
          const auto existing = inherentMethods.find(key);
          if (existing != inherentMethods.end()) {
            Diagnostic diagnostic = makeDiag(
                "E0203",
                "duplicate inherent method '" + method.name +
                    "' for type '" + targetName + "'",
                toFrontendSpan(method.span), "name", currentPackage_);
            diagnostic.labels.push_back(
                {symbols_[existing->second].span,
                 "previous method here"});
            diagnostics_.push_back(std::move(diagnostic));
          } else {
            inherentMethods.emplace(key, methodSymbol);
          }
        }
      }

      for (const std::uint32_t constantSymbol :
           implConstants_[implIndex]) {
        ResolvedSymbol &constant = symbols_[constantSymbol];
        if (traitId.has_value())
          constant.visibility = symbols_[*traitId].visibility;
        if (targetId.has_value() && *targetId < symbols_.size() &&
            visibilityRank(constant.visibility) >
                visibilityRank(symbols_[*targetId].visibility)) {
          constant.visibility = symbols_[*targetId].visibility;
        }
        constant.qualifiedName =
            modules_[moduleId].modulePath + "." + targetName;
        if (traitId.has_value())
          constant.qualifiedName += "." + interfaceName;
        constant.qualifiedName += "." + constant.name;
        if (targetId.has_value() && *targetId != 0)
          memberIndex_[*targetId][constant.name].push_back(constantSymbol);
      }

      for (const std::uint32_t associatedSymbol :
           impls_[implIndex].associatedTypes) {
        ResolvedSymbol &associated = symbols_[associatedSymbol];
        if (traitId.has_value()) {
          associated.visibility = symbols_[*traitId].visibility;
        } else if (targetId.has_value() &&
                   *targetId < symbols_.size()) {
          associated.visibility = symbols_[*targetId].visibility;
        }
        if (targetId.has_value() && *targetId < symbols_.size() &&
            visibilityRank(associated.visibility) >
                visibilityRank(symbols_[*targetId].visibility)) {
          associated.visibility = symbols_[*targetId].visibility;
        }
        associated.qualifiedName =
            modules_[moduleId].modulePath + "." + targetName;
        if (traitId.has_value())
          associated.qualifiedName += "." + interfaceName;
        associated.qualifiedName += "." + associated.name;
        if (targetId.has_value() && *targetId != 0) {
          memberIndex_[*targetId][associated.name].push_back(
              associatedSymbol);
        }
      }
    }
  }

  // ------------------------------------------------------------------
  // Stage 5: expression / pattern / declaration name resolution
  // ------------------------------------------------------------------

  void pushLocalScope() { localScopes_.emplace_back(); }
  void popLocalScope() {
    if (!localScopes_.empty())
      localScopes_.pop_back();
  }
  void addLocalName(const std::string &name) {
    if (!localScopes_.empty())
      localScopes_.back().insert(name);
  }
  bool isLocalName(const std::string &name) const {
    for (auto iterator = localScopes_.rbegin();
         iterator != localScopes_.rend(); ++iterator) {
      if (iterator->contains(name))
        return true;
    }
    return false;
  }

  void resolveGenericArguments(
      const std::vector<GenericArgument> &arguments) {
    for (const GenericArgument &argument : arguments) {
      if (argument.kind == GenericArgument::Kind::Type && argument.type) {
        resolveTypeNode(*argument.type);
      } else if (argument.kind ==
                     GenericArgument::Kind::ConstExpression &&
                 argument.expression) {
        resolveExpr(*argument.expression);
      }
    }
  }

  std::optional<std::uint32_t>
  validateEnumShortMember(const Identifier &name) {
    const auto found = variantNameIndex_.find(name.name);
    if (found == variantNameIndex_.end() || found->second.empty()) {
      reportError("E0201", "unknown enum variant '." + name.name + "'",
                  name.span);
      return std::nullopt;
    }
    std::optional<std::uint32_t> inaccessible;
    for (const std::uint32_t candidate : found->second) {
      if (isAccessible(candidate, currentModule_))
        return candidate;
      if (!inaccessible.has_value())
        inaccessible = candidate;
    }
    if (inaccessible.has_value())
      reportAccessError(*inaccessible, currentModule_, name.span);
    return std::nullopt;
  }

  ExprRef resolveIdentifier(const Identifier &identifier) {
    const std::string &name = identifier.name;
    if (isLocalName(name))
      return {ExprRef::Category::Local, 0, 0};
    if (name == "Self")
      return {ExprRef::Category::SelfType, 0, 0};
    if (isGenericParameter(name))
      return {ExprRef::Category::GenericParam, 0, 0};
    if (isPrimitiveTypeName(name))
      return {ExprRef::Category::PrimitiveType, 0, 0};
    const auto found = scopeMap_[currentModule_].find(name);
    if (found == scopeMap_[currentModule_].end()) {
      reportError("E0201", "unresolved name '" + name + "'",
                  identifier.span);
      return {};
    }
    const ResolvedSymbol &symbol = symbols_[found->second];
    if (symbol.kind == ResolvedSymbolKind::Module)
      return {ExprRef::Category::ModuleRef, found->second,
              symbol.moduleId};
    return {ExprRef::Category::SymbolRef, found->second,
            symbol.moduleId};
  }

  ExprRef resolveFieldExpr(const FieldExpr &field, const Expr &objectExpr) {
    ExprRef object = resolveExpr(objectExpr);
    if (field.tupleIndex)
      return {};
    if (object.category == ExprRef::Category::ModuleRef) {
      const std::uint32_t targetModule = object.moduleId;
      const auto found =
          localBindings_[targetModule].find(field.name.name);
      if (found == localBindings_[targetModule].end()) {
        reportError(
            "E0201",
            "module '" + modules_[targetModule].modulePath +
                "' has no member '" + field.name.name + "'",
            field.name.span);
        return {};
      }
      const std::uint32_t symbolId = found->second;
      if (!isAccessible(symbolId, currentModule_)) {
        reportAccessError(symbolId, currentModule_, field.name.span);
        return {};
      }
      return {ExprRef::Category::SymbolRef, symbolId,
              symbols_[symbolId].moduleId};
    }
    if (object.category != ExprRef::Category::SymbolRef)
      return {};
    const ResolvedSymbol &symbol = symbols_[object.symbolId];
    if (symbol.kind == ResolvedSymbolKind::Enum) {
      if (const auto variant =
              lookupEnumVariant(symbol.id, field.name.name);
          variant.has_value()) {
        return {ExprRef::Category::SymbolRef, *variant,
                symbols_[*variant].moduleId};
      }
      if (const auto members = memberIndex_.find(symbol.id);
          members != memberIndex_.end()) {
        const auto member = members->second.find(field.name.name);
        if (member != members->second.end() && !member->second.empty()) {
          return {ExprRef::Category::SymbolRef, member->second.front(),
                  symbols_[member->second.front()].moduleId};
        }
      }
      reportError("E0201",
                  "enum '" + symbol.name + "' has no member '" +
                      field.name.name + "'",
                  field.name.span);
      return {};
    }
    if (symbol.kind == ResolvedSymbolKind::Record ||
        symbol.kind == ResolvedSymbolKind::Interface) {
      if (const auto members = memberIndex_.find(symbol.id);
          members != memberIndex_.end()) {
        const auto member = members->second.find(field.name.name);
        if (member != members->second.end() && !member->second.empty()) {
          return {ExprRef::Category::SymbolRef, member->second.front(),
                  symbols_[member->second.front()].moduleId};
        }
      }
      reportError(
          "E0201",
          std::string(symbol.kind == ResolvedSymbolKind::Record ? "type '"
                                                                : "interface '") +
              symbol.name + "' has no associated member '" +
              field.name.name + "'",
          field.name.span);
      return {};
    }
    // Type aliases and value-like receivers need type inference for member
    // lookup; the type checker handles those.
    return {};
  }

  void resolvePattern(const Pattern &pattern,
                      std::vector<std::string> &bindings) {
    if (const auto *binding =
            std::get_if<frontend::BindingPattern>(&pattern.node)) {
      bindings.push_back(binding->name.name);
      return;
    }
    if (const auto *tuple =
            std::get_if<frontend::TuplePattern>(&pattern.node)) {
      for (const auto &element : tuple->elements) {
        if (element)
          resolvePattern(*element, bindings);
      }
      return;
    }
    if (const auto *orPattern =
            std::get_if<frontend::OrPattern>(&pattern.node)) {
      for (const auto &alternative : orPattern->alternatives) {
        if (alternative)
          resolvePattern(*alternative, bindings);
      }
      return;
    }
    if (const auto *pathPattern =
            std::get_if<PathPattern>(&pattern.node)) {
      if (!pathPattern->path.empty()) {
        if (pathPattern->relative) {
          validateEnumShortMember(pathPattern->path.front());
        } else {
          const Identifier &first = pathPattern->path.front();
          if (first.name == "Self") {
            // Self.Variant is allowed; no further qualification check.
          } else if (pathPattern->path.size() == 1) {
            const auto found =
                scopeMap_[currentModule_].find(first.name);
            if (found == scopeMap_[currentModule_].end()) {
              reportError("E0201",
                          "unresolved pattern name '" + first.name + "'",
                          first.span);
            }
          } else {
            const auto found =
                scopeMap_[currentModule_].find(first.name);
            if (found == scopeMap_[currentModule_].end()) {
              if (!isGenericParameter(first.name)) {
                reportError(
                    "E0201",
                    "unresolved pattern name '" + first.name + "'",
                    first.span);
              }
            } else {
              const ResolvedSymbol &symbol = symbols_[found->second];
              const Identifier &second = pathPattern->path[1];
              if (symbol.kind == ResolvedSymbolKind::Module) {
                const auto targetFound =
                    localBindings_[symbol.moduleId].find(second.name);
                if (targetFound ==
                    localBindings_[symbol.moduleId].end()) {
                  reportError(
                      "E0201",
                      "module '" + symbol.qualifiedName +
                          "' has no name '" + second.name + "'",
                      second.span);
                } else if (!isAccessible(targetFound->second,
                                         currentModule_)) {
                  reportAccessError(targetFound->second, currentModule_,
                                    second.span);
                }
              } else if (symbol.kind == ResolvedSymbolKind::Enum) {
                if (!lookupEnumVariant(symbol.id, second.name).has_value()) {
                  reportError(
                      "E0201",
                      "enum '" + symbol.name + "' has no variant '" +
                          second.name + "'",
                      second.span);
                }
              }
            }
          }
        }
      }
      for (const auto &subpattern : pathPattern->positional) {
        if (subpattern)
          resolvePattern(*subpattern, bindings);
      }
      for (const auto &field : pathPattern->fields) {
        if (field.pattern)
          resolvePattern(*field.pattern, bindings);
        else
          bindings.push_back(field.name.name);
      }
      return;
    }
  }

  void resolveStatement(const Statement &statement) {
    if (const auto *binding =
            std::get_if<frontend::BindingStatement>(&statement.node)) {
      if (binding->type)
        resolveTypeNode(*binding->type);
      if (binding->initializer)
        resolveExpr(*binding->initializer);
      if (binding->pattern) {
        std::vector<std::string> names;
        resolvePattern(*binding->pattern, names);
        for (const std::string &name : names)
          addLocalName(name);
      }
      return;
    }
    if (const auto *constant =
            std::get_if<ConstantStatement>(&statement.node)) {
      if (constant->type)
        resolveTypeNode(*constant->type);
      if (constant->value)
        resolveExpr(*constant->value);
      addLocalName(constant->name.name);
      return;
    }
    if (const auto *assignment =
            std::get_if<frontend::AssignmentStatement>(&statement.node)) {
      if (assignment->target)
        resolveExpr(*assignment->target);
      if (assignment->value)
        resolveExpr(*assignment->value);
      return;
    }
    if (const auto *expression =
            std::get_if<frontend::ExpressionStatement>(&statement.node)) {
      if (expression->expression)
        resolveExpr(*expression->expression);
      return;
    }
    if (const auto *returnStatement =
            std::get_if<frontend::ReturnStatement>(&statement.node)) {
      if (returnStatement->value)
        resolveExpr(*returnStatement->value);
      return;
    }
    if (const auto *breakStatement =
            std::get_if<frontend::BreakStatement>(&statement.node)) {
      if (breakStatement->value)
        resolveExpr(*breakStatement->value);
      return;
    }
    if (const auto *expectStatement =
            std::get_if<frontend::ExpectStatement>(&statement.node)) {
      if (expectStatement->expression)
        resolveExpr(*expectStatement->expression);
      return;
    }
    if (const auto *whileStatement =
            std::get_if<frontend::WhileStatement>(&statement.node)) {
      pushLocalScope();
      if (whileStatement->condition)
        resolveExpr(*whileStatement->condition);
      if (whileStatement->body)
        resolveBlock(*whileStatement->body);
      popLocalScope();
      return;
    }
    if (const auto *forStatement =
            std::get_if<frontend::ForStatement>(&statement.node)) {
      if (forStatement->iterable)
        resolveExpr(*forStatement->iterable);
      pushLocalScope();
      if (forStatement->pattern) {
        std::vector<std::string> names;
        resolvePattern(*forStatement->pattern, names);
        for (const std::string &name : names)
          addLocalName(name);
      }
      if (forStatement->body)
        resolveBlock(*forStatement->body);
      popLocalScope();
      return;
    }
  }

  void resolveBlock(const Block &block) {
    pushLocalScope();
    for (const auto &statement : block.statements) {
      if (statement)
        resolveStatement(*statement);
    }
    popLocalScope();
  }

  ExprRef resolveExpr(const Expr &expression) {
    if (const auto *name = std::get_if<frontend::NameExpr>(&expression.node))
      return resolveIdentifier(name->name);
    if (std::holds_alternative<EnumShortExpr>(expression.node)) {
      const auto &shortExpr = std::get<EnumShortExpr>(expression.node);
      if (const auto symbol = validateEnumShortMember(shortExpr.name);
          symbol.has_value()) {
        return {ExprRef::Category::SymbolRef, *symbol,
                symbols_[*symbol].moduleId};
      }
      return {};
    }
    if (const auto *stringLiteral =
            std::get_if<frontend::StringLiteralExpr>(&expression.node)) {
      for (const auto &part : stringLiteral->parts) {
        if (part.interpolation && part.expression)
          resolveExpr(*part.expression);
      }
      return {};
    }
    if (const auto *paren =
            std::get_if<frontend::ParenExpr>(&expression.node)) {
      if (paren->expression)
        return resolveExpr(*paren->expression);
      return {};
    }
    if (const auto *tuple =
            std::get_if<frontend::TupleExpr>(&expression.node)) {
      for (const auto &element : tuple->elements) {
        if (element)
          resolveExpr(*element);
      }
      return {};
    }
    if (const auto *array =
            std::get_if<frontend::ArrayExpr>(&expression.node)) {
      for (const auto &element : array->elements) {
        if (element)
          resolveExpr(*element);
      }
      return {};
    }
    if (const auto *call = std::get_if<CallExpr>(&expression.node)) {
      if (call->callee)
        resolveExpr(*call->callee);
      for (const auto &argument : call->arguments) {
        if (argument)
          resolveExpr(*argument);
      }
      return {};
    }
    if (const auto *field = std::get_if<FieldExpr>(&expression.node)) {
      if (!field->object)
        return {};
      return resolveFieldExpr(*field, *field->object);
    }
    if (const auto *index =
            std::get_if<IndexExpr>(&expression.node)) {
      if (index->object)
        resolveExpr(*index->object);
      if (index->index)
        resolveExpr(*index->index);
      return {};
    }
    if (const auto *tried =
            std::get_if<frontend::TryExpr>(&expression.node)) {
      if (tried->operand)
        resolveExpr(*tried->operand);
      return {};
    }
    if (const auto *cast = std::get_if<CastExpr>(&expression.node)) {
      if (cast->operand)
        resolveExpr(*cast->operand);
      if (cast->type)
        resolveTypeNode(*cast->type);
      return {};
    }
    if (const auto *unary =
            std::get_if<frontend::UnaryExpr>(&expression.node)) {
      if (unary->operand)
        resolveExpr(*unary->operand);
      return {};
    }
    if (const auto *binary =
            std::get_if<BinaryExpr>(&expression.node)) {
      if (binary->left)
        resolveExpr(*binary->left);
      if (binary->right)
        resolveExpr(*binary->right);
      return {};
    }
    if (const auto *isExpr = std::get_if<IsExpr>(&expression.node)) {
      if (isExpr->expression)
        resolveExpr(*isExpr->expression);
      if (isExpr->pattern) {
        std::vector<std::string> names;
        resolvePattern(*isExpr->pattern, names);
        for (const std::string &name : names)
          addLocalName(name);
      }
      return {};
    }
    if (const auto *awaited =
            std::get_if<frontend::AwaitExpr>(&expression.node)) {
      if (awaited->operand)
        resolveExpr(*awaited->operand);
      return {};
    }
    if (const auto *access =
            std::get_if<frontend::AccessExpr>(&expression.node)) {
      if (access->place)
        resolveExpr(*access->place);
      return {};
    }
    if (const auto *genericArgs =
            std::get_if<frontend::GenericArgsExpr>(&expression.node)) {
      ExprRef base;
      if (genericArgs->base)
        base = resolveExpr(*genericArgs->base);
      resolveGenericArguments(genericArgs->arguments);
      return base;
    }
    if (const auto *closure =
            std::get_if<ClosureExpr>(&expression.node)) {
      for (const auto &capture : closure->captures) {
        if (!isLocalName(capture.name.name) &&
            !scopeMap_[currentModule_].contains(capture.name.name) &&
            !isGenericParameter(capture.name.name)) {
          reportError("E0201",
                      "unresolved closure capture '" + capture.name.name +
                          "'",
                      capture.name.span);
        }
      }
      pushLocalScope();
      for (const auto &parameter : closure->parameters) {
        if (parameter.type)
          resolveTypeNode(*parameter.type);
        addLocalName(parameter.name.name);
      }
      if (closure->body)
        resolveExpr(*closure->body);
      popLocalScope();
      return {};
    }
    if (const auto *literal =
            std::get_if<StructLiteralExpr>(&expression.node)) {
      if (literal->type)
        resolveTypeNode(*literal->type);
      if (literal->base && literal->base->expression)
        resolveExpr(*literal->base->expression);
      for (const auto &entry : literal->entries) {
        if (entry.key.relative) {
          validateEnumShortMember(entry.key.name);
        } else if (entry.shorthand) {
          resolveIdentifier(entry.key.name);
        }
        if (entry.value)
          resolveExpr(*entry.value);
      }
      return {};
    }
    if (const auto *ifExpr = std::get_if<IfExpr>(&expression.node)) {
      pushLocalScope();
      if (ifExpr->condition)
        resolveExpr(*ifExpr->condition);
      if (ifExpr->thenBlock)
        resolveBlock(*ifExpr->thenBlock);
      if (ifExpr->elseIf)
        resolveExpr(*ifExpr->elseIf);
      if (ifExpr->elseBlock)
        resolveBlock(*ifExpr->elseBlock);
      popLocalScope();
      return {};
    }
    if (const auto *matchExpr =
            std::get_if<MatchExpr>(&expression.node)) {
      if (matchExpr->scrutinee)
        resolveExpr(*matchExpr->scrutinee);
      for (const auto &arm : matchExpr->arms) {
        pushLocalScope();
        if (arm.pattern) {
          std::vector<std::string> names;
          resolvePattern(*arm.pattern, names);
          for (const std::string &name : names)
            addLocalName(name);
        }
        if (arm.guard)
          resolveExpr(*arm.guard);
        if (arm.body)
          resolveExpr(*arm.body);
        if (arm.statementBody)
          resolveStatement(*arm.statementBody);
        popLocalScope();
      }
      return {};
    }
    if (const auto *loop =
            std::get_if<frontend::LoopExpr>(&expression.node)) {
      if (loop->body)
        resolveBlock(*loop->body);
      return {};
    }
    if (const auto *trustBlock =
            std::get_if<frontend::TrustBlockExpr>(&expression.node)) {
      if (trustBlock->body)
        resolveBlock(*trustBlock->body);
      return {};
    }
    if (const auto *blockExpr =
            std::get_if<BlockExpr>(&expression.node)) {
      if (blockExpr->block)
        resolveBlock(*blockExpr->block);
      return {};
    }
    return {};
  }

  void resolveFunctionDecl(const frontend::FunctionDecl &function,
                           Visibility exposure, bool checkLeak) {
    const std::vector<std::string> savedGenerics = genericParams_;
    const std::optional<Visibility> savedLeak = leakVisibility_;
    addGenericParameterNames(function.signature.generics);
    if (checkLeak)
      leakVisibility_ = exposure;
    else
      leakVisibility_.reset();

    resolveGenericParameterHeader(function.signature.generics);
    for (const auto &parameter : function.signature.parameters) {
      if (parameter.type)
        resolveTypeNode(*parameter.type);
    }
    if (function.signature.returnType.present() &&
        function.signature.returnType.type) {
      resolveTypeNode(*function.signature.returnType.type);
    }

    leakVisibility_.reset();
    if (function.body) {
      pushLocalScope();
      for (const auto &parameter : function.signature.parameters) {
        if (!parameter.name.name.empty())
          addLocalName(parameter.name.name);
      }
      resolveBlock(*function.body);
      popLocalScope();
    }
    genericParams_ = savedGenerics;
    leakVisibility_ = savedLeak;
  }

  void resolveRecordDecl(const RecordDecl &declaration) {
    const auto savedGenerics = genericParams_;
    const auto savedLeak = leakVisibility_;
    addGenericParameterNames(declaration.generics);
    leakVisibility_ = declaration.visibility;
    resolveGenericParameterHeader(declaration.generics);
    std::map<std::string, SourceSpan> fields;
    for (const StructField &field : declaration.fields) {
      if (visibilityRank(field.visibility) >
          visibilityRank(declaration.visibility)) {
        Diagnostic diagnostic = makeDiag(
            "E0202",
            "field '" + field.name.name +
                "' visibility exceeds its struct visibility",
            field.name.span, "name", currentPackage_);
        diagnostic.labels.push_back(
            {toTextSpan(declaration.name.span), "struct declared here"});
        diagnostics_.push_back(std::move(diagnostic));
      }
      const auto inserted = fields.emplace(field.name.name, field.name.span);
      if (!inserted.second) {
        Diagnostic diagnostic = makeDiag(
            "E0203",
            "duplicate field '" + field.name.name + "' in struct '" +
                declaration.name.name + "'",
            field.name.span, "name", currentPackage_);
        diagnostic.labels.push_back(
            {toTextSpan(inserted.first->second), "previous field here"});
        diagnostics_.push_back(std::move(diagnostic));
      }
      if (field.type)
        resolveTypeNode(*field.type);
    }
    genericParams_ = savedGenerics;
    leakVisibility_ = savedLeak;
  }

  void resolveEnumDecl(const EnumDecl &declaration) {
    const auto savedGenerics = genericParams_;
    const auto savedLeak = leakVisibility_;
    addGenericParameterNames(declaration.generics);
    leakVisibility_ = declaration.visibility;
    resolveGenericParameterHeader(declaration.generics);
    for (const frontend::EnumVariant &variant : declaration.variants) {
      for (const auto &type : variant.positional) {
        if (type)
          resolveTypeNode(*type);
      }
      std::map<std::string, SourceSpan> fields;
      for (const StructField &field : variant.fields) {
        if (visibilityRank(field.visibility) >
            visibilityRank(declaration.visibility)) {
          Diagnostic diagnostic = makeDiag(
              "E0202",
              "field '" + field.name.name +
                  "' visibility exceeds its enum visibility",
              field.name.span, "name", currentPackage_);
          diagnostic.labels.push_back(
              {toTextSpan(declaration.name.span), "enum declared here"});
          diagnostics_.push_back(std::move(diagnostic));
        }
        const auto inserted =
            fields.emplace(field.name.name, field.name.span);
        if (!inserted.second) {
          Diagnostic diagnostic = makeDiag(
              "E0203",
              "duplicate field '" + field.name.name + "' in enum variant '" +
                  variant.name.name + "'",
              field.name.span, "name", currentPackage_);
          diagnostic.labels.push_back(
              {toTextSpan(inserted.first->second), "previous field here"});
          diagnostics_.push_back(std::move(diagnostic));
        }
        if (field.type)
          resolveTypeNode(*field.type);
      }
    }
    genericParams_ = savedGenerics;
    leakVisibility_ = savedLeak;
  }

  void resolveInterfaceDecl(const InterfaceDecl &declaration) {
    const auto savedGenerics = genericParams_;
    const auto savedLeak = leakVisibility_;
    addGenericParameterNames(declaration.generics);
    leakVisibility_ = declaration.visibility;
    resolveGenericParameterHeader(declaration.generics);
    for (const auto &supertrait : declaration.supertraits) {
      if (supertrait)
        resolveTypeNode(*supertrait);
    }
    for (const auto &member : declaration.members) {
      if (const auto *associated =
              std::get_if<frontend::AssociatedType>(
                  &member.declaration)) {
        for (const auto &bound : associated->bounds) {
          if (bound)
            resolveTypeNode(*bound);
        }
      } else if (const auto *function =
                     std::get_if<frontend::FunctionDecl>(
                         &member.declaration)) {
        resolveFunctionDecl(*function, declaration.visibility, true);
      }
    }
    genericParams_ = savedGenerics;
    leakVisibility_ = savedLeak;
  }

  void resolveImplDeclaration(std::uint32_t moduleId,
                              std::size_t itemIndex) {
    const auto foundImpl = implIndexByItem_.find({moduleId, itemIndex});
    if (foundImpl == implIndexByItem_.end())
      return;
    const ResolvedImpl &impl = impls_[foundImpl->second];
    const Item &item = modules_[moduleId].ast.items[itemIndex];
    const auto *declaration = std::get_if<ImplDecl>(&item.declaration);
    if (!declaration)
      return;
    const auto savedGenerics = genericParams_;
    const auto savedLeak = leakVisibility_;
    genericParams_.clear();
    addGenericParameterNames(declaration->generics);

    auto effectiveExposure = [&](Visibility base) {
      if (impl.targetSymbol != 0 && impl.targetSymbol < symbols_.size() &&
          visibilityRank(symbols_[impl.targetSymbol].visibility) <
              visibilityRank(base)) {
        return symbols_[impl.targetSymbol].visibility;
      }
      return base;
    };

    for (const ImplMember &member : declaration->members) {
      if (const auto *function =
              std::get_if<frontend::FunctionDecl>(
                  &member.declaration)) {
        const Visibility rawExposure =
            impl.interfaceSymbol.has_value()
                ? symbols_[*impl.interfaceSymbol].visibility
                : function->visibility;
        resolveFunctionDecl(*function, effectiveExposure(rawExposure),
                            true);
      } else if (const auto *constant =
                     std::get_if<ConstantDecl>(&member.declaration)) {
        const Visibility rawExposure =
            impl.interfaceSymbol.has_value()
                ? symbols_[*impl.interfaceSymbol].visibility
                : constant->visibility;
        leakVisibility_ = effectiveExposure(rawExposure);
        if (constant->type)
          resolveTypeNode(*constant->type);
        leakVisibility_.reset();
        if (constant->value)
          resolveExpr(*constant->value);
      } else if (const auto *alias =
                     std::get_if<ImplTypeAlias>(&member.declaration)) {
        if (impl.interfaceSymbol.has_value()) {
          leakVisibility_ = effectiveExposure(
              symbols_[*impl.interfaceSymbol].visibility);
        } else if (impl.targetSymbol != 0 &&
                   impl.targetSymbol < symbols_.size()) {
          leakVisibility_ = symbols_[impl.targetSymbol].visibility;
        }
        if (alias->type)
          resolveTypeNode(*alias->type);
        leakVisibility_.reset();
      } else if (const auto *destroy =
                     std::get_if<frontend::DestroyDecl>(
                         &member.declaration)) {
        leakVisibility_.reset();
        pushLocalScope();
        addLocalName("self");
        if (destroy->body)
          resolveBlock(*destroy->body);
        popLocalScope();
      }
    }
    genericParams_ = savedGenerics;
    leakVisibility_ = savedLeak;
  }

  void resolveDeclarations() {
    const std::uint32_t count =
        static_cast<std::uint32_t>(modules_.size());
    for (std::uint32_t moduleId = 0; moduleId < count; ++moduleId) {
      currentModule_ = moduleId;
      currentPackage_ = modules_[moduleId].packageName;
      auto &items = modules_[moduleId].ast.items;
      for (std::size_t itemIndex = 0; itemIndex < items.size();
           ++itemIndex) {
        genericParams_.clear();
        localScopes_.clear();
        leakVisibility_.reset();
        const Item &item = items[itemIndex];
        if (const auto *function =
                std::get_if<frontend::FunctionDecl>(&item.declaration)) {
          resolveFunctionDecl(*function, function->visibility, true);
        } else if (const auto *record =
                       std::get_if<RecordDecl>(&item.declaration)) {
          resolveRecordDecl(*record);
        } else if (const auto *enumeration =
                       std::get_if<EnumDecl>(&item.declaration)) {
          resolveEnumDecl(*enumeration);
        } else if (const auto *interface =
                       std::get_if<InterfaceDecl>(&item.declaration)) {
          resolveInterfaceDecl(*interface);
        } else if (std::holds_alternative<ImplDecl>(item.declaration)) {
          resolveImplDeclaration(moduleId, itemIndex);
        } else if (const auto *alias =
                       std::get_if<TypeAliasDecl>(&item.declaration)) {
          const auto savedGenerics = genericParams_;
          const auto savedLeak = leakVisibility_;
          addGenericParameterNames(alias->generics);
          leakVisibility_ = alias->visibility;
          resolveGenericParameterHeader(alias->generics);
          if (alias->type)
            resolveTypeNode(*alias->type);
          genericParams_ = savedGenerics;
          leakVisibility_ = savedLeak;
        } else if (const auto *constant =
                       std::get_if<ConstantDecl>(&item.declaration)) {
          leakVisibility_ = constant->visibility;
          if (constant->type)
            resolveTypeNode(*constant->type);
          leakVisibility_.reset();
          if (constant->value)
            resolveExpr(*constant->value);
        } else if (const auto *staticItem =
                       std::get_if<StaticDecl>(&item.declaration)) {
          leakVisibility_ = staticItem->visibility;
          if (staticItem->type)
            resolveTypeNode(*staticItem->type);
          leakVisibility_.reset();
          if (staticItem->value)
            resolveExpr(*staticItem->value);
        } else if (const auto *foreign =
                       std::get_if<ForeignDecl>(&item.declaration)) {
          leakVisibility_ = foreign->visibility;
          for (const auto &parameter :
               foreign->signature.parameters) {
            if (parameter.type)
              resolveTypeNode(*parameter.type);
          }
          if (foreign->signature.returnType.present() &&
              foreign->signature.returnType.type) {
            resolveTypeNode(*foreign->signature.returnType.type);
          }
          leakVisibility_.reset();
        } else if (const auto *example =
                       std::get_if<ExampleDecl>(&item.declaration)) {
          pushLocalScope();
          if (example->body)
            resolveBlock(*example->body);
          popLocalScope();
        }
      }
    }
  }

  // ------------------------------------------------------------------
  // Stage 6: entry point and example module index
  // ------------------------------------------------------------------

  void buildEntryAndExamples() {
    exampleModules_.clear();
    for (std::uint32_t moduleId = 0;
         moduleId < static_cast<std::uint32_t>(modules_.size());
         ++moduleId) {
      for (const Item &item : modules_[moduleId].ast.items) {
        if (std::holds_alternative<ExampleDecl>(item.declaration)) {
          exampleModules_.push_back(moduleId);
          break;
        }
      }
    }

    entryFunctionSymbol_.reset();
    if (rootManifest_.package.kind != PackageKind::Application)
      return;
    std::string entry = rootManifest_.package.entry;
    if (entry.empty())
      entry = "main.main";
    const std::size_t dot = entry.rfind('.');
    const std::string functionName =
        dot == std::string::npos ? entry : entry.substr(dot + 1);
    const std::string modulePart =
        dot == std::string::npos ? std::string() : entry.substr(0, dot);

    auto tryModule = [&](const std::string &modulePath)
        -> std::optional<std::uint32_t> {
      const auto moduleFound = modulePathToId_.find(modulePath);
      if (moduleFound == modulePathToId_.end())
        return std::nullopt;
      const auto itemFound =
          localBindings_[moduleFound->second].find(functionName);
      if (itemFound == localBindings_[moduleFound->second].end())
        return std::nullopt;
      if (symbols_[itemFound->second].kind !=
          ResolvedSymbolKind::Function)
        return std::nullopt;
      return itemFound->second;
    };

    if (!modulePart.empty()) {
      if (const auto found = tryModule(rootPackage_ + "." + modulePart);
          found.has_value()) {
        entryFunctionSymbol_ = found;
        return;
      }
      if (const auto found = tryModule(modulePart); found.has_value()) {
        entryFunctionSymbol_ = found;
        return;
      }
    }
    if (singleFile_) {
      for (std::uint32_t moduleId = 0;
           moduleId < static_cast<std::uint32_t>(modules_.size());
           ++moduleId) {
        if (modules_[moduleId].packageName != rootPackage_)
          continue;
        const auto itemFound =
            localBindings_[moduleId].find(functionName);
        if (itemFound != localBindings_[moduleId].end() &&
            symbols_[itemFound->second].kind ==
                ResolvedSymbolKind::Function) {
          entryFunctionSymbol_ = itemFound->second;
          return;
        }
      }
    }
  }

  // ------------------------------------------------------------------
  // State
  // ------------------------------------------------------------------

  LoadedModuleSet loaded_;
  bool fatal_ = false;
  bool singleFile_ = false;
  std::string rootPackage_;
  Manifest rootManifest_;
  std::vector<Diagnostic> diagnostics_;
  std::vector<LoadedModule> modules_;
  std::vector<LoadedPackage> packages_;
  std::map<std::string, const LoadedPackage *> packageByName_;
  std::map<std::string, std::map<std::string, std::string>>
      packageAliasMap_;

  std::map<std::string, std::uint32_t> rawPathToId_;
  std::map<std::string, std::uint32_t> rawPathLower_;
  std::map<std::string, std::uint32_t> modulePathToId_;
  std::vector<std::vector<UseResolution>> useResolutions_;
  std::set<std::string> reportedCycles_;

  std::vector<ResolvedSymbol> symbols_;
  std::vector<std::uint32_t> moduleSymbolIds_;
  std::vector<std::unordered_map<std::string, std::uint32_t>>
      localBindings_;
  std::vector<std::vector<std::pair<std::string, std::uint32_t>>>
      localBindingOrder_;
  std::unordered_map<std::uint32_t,
                     std::unordered_map<std::string, std::uint32_t>>
      enumVariantsById_;
  std::unordered_map<std::string, std::vector<std::uint32_t>>
      variantNameIndex_;
  std::unordered_map<std::uint32_t,
                     std::unordered_map<std::string,
                                        std::vector<std::uint32_t>>>
      memberIndex_;
  std::unordered_map<std::string, std::uint32_t> syntheticSymbols_;
  std::vector<std::pair<std::string, std::uint32_t>> preludeBindings_;

  std::vector<ResolvedImpl> impls_;
  std::vector<std::pair<std::uint32_t, std::size_t>> implCoords_;
  std::vector<std::vector<std::uint32_t>> implConstants_;
  std::map<std::pair<std::uint32_t, std::size_t>, std::size_t>
      implIndexByItem_;

  std::vector<std::unordered_map<std::string, std::uint32_t>> scopeMap_;
  std::vector<std::vector<ModuleScopeBinding>> finalScopes_;

  std::uint32_t currentModule_ = 0;
  std::string currentPackage_;
  std::vector<std::string> genericParams_;
  std::vector<std::unordered_set<std::string>> localScopes_;
  std::optional<Visibility> leakVisibility_;

  std::optional<std::uint32_t> entryFunctionSymbol_;
  std::vector<std::uint32_t> exampleModules_;
};

} // namespace

ResolvePackageResult
loadAndResolvePackage(const SourceCompileRequest &request) {
  LoadedModuleSet loaded = loadSourceModules(request);
  Resolver resolver(std::move(loaded));
  return resolver.run();
}

} // namespace zeno::stage0
