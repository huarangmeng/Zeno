#include "module_loader.h"

#include "parser.h"
#include "package_graph.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>

namespace zeno::stage0 {
namespace {

std::filesystem::path normalizedAbsolute(const std::filesystem::path &path) {
  if (path.empty())
    return path;
  std::error_code error;
  std::filesystem::path absolute = std::filesystem::absolute(path, error);
  if (error || absolute.empty())
    absolute = path;
  error.clear();
  const std::filesystem::path canonical =
      std::filesystem::weakly_canonical(absolute, error);
  if (!error && !canonical.empty())
    return canonical;
  return absolute.lexically_normal();
}

bool pathEquivalent(const std::filesystem::path &left,
                    const std::filesystem::path &right) {
  if (left.empty() || right.empty())
    return false;
  return normalizedAbsolute(left).generic_string() ==
         normalizedAbsolute(right).generic_string();
}

bool readTextFile(const std::filesystem::path &path, std::string &text) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return false;
  std::ostringstream buffer;
  buffer << input.rdbuf();
  if (input.bad())
    return false;
  text = buffer.str();
  return true;
}

TextSpan zeroSpan(std::string file) {
  return {std::move(file), {0, 1, 1}, {0, 1, 1}};
}

Diagnostic moduleError(std::string code, std::string message, std::string file,
                       std::string category = "module",
                       std::string package = {}) {
  return makeError(std::move(code), std::move(message), "frontend",
                   std::move(category), zeroSpan(std::move(file)),
                   std::move(package));
}

bool isBuiltinPackageDirectory(const std::filesystem::path &root) {
  std::error_code error;
  for (const char *name : {"core", "alloc", "std"}) {
    if (std::filesystem::is_directory(root / name / "src", error))
      return true;
  }
  return false;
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

bool isZnPath(const std::filesystem::path &path) {
  return path.extension() == ".zn";
}

void addAliasUnique(LoadedPackage &package, std::string key,
                    std::string target) {
  for (const auto &alias : package.aliases) {
    if (alias.key == key)
      return;
  }
  package.aliases.push_back({std::move(key), std::move(target)});
}

Manifest synthesizedManifest(const std::string &name, bool library,
                             const std::string &file) {
  Manifest manifest;
  manifest.hasPackageSection = true;
  manifest.package.name = name;
  manifest.package.hasName = true;
  manifest.package.version = "builtin";
  manifest.package.hasVersion = true;
  manifest.package.kind = library ? PackageKind::Library
                                  : PackageKind::Application;
  manifest.target.profile =
      name == "std" ? TargetProfile::Hosted : TargetProfile::Freestanding;
  manifest.target.profileSpecified = true;
  manifest.target.profileValid = true;
  manifest.allocator.defaultEnabled = name == "std";
  manifest.allocator.defaultSpecified = true;
  manifest.panic.strategy = PanicStrategy::Abort;
  manifest.oom.strategy = OomStrategy::Abort;
  manifest.file = file;
  return manifest;
}

std::string moduleSegment(const std::filesystem::path &relativePath) {
  std::string result = relativePath.generic_string();
  if (result.size() >= 3 && result.ends_with(".zn"))
    result.erase(result.size() - 3);
  for (char &character : result) {
    if (character == '/')
      character = '.';
  }
  return result;
}

std::vector<std::string> splitSegments(std::string_view text) {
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

struct ModuleSink {
  LoadedModuleSet *result = nullptr;
  std::filesystem::path displayBase;
  std::map<std::string, std::string> lowerModulePaths;
  std::map<std::string, std::string> lowerDirectoryPaths;
  std::set<std::string> seenModulePaths;

  void report(std::string code, std::string message, std::string file,
              std::string package, std::string category = "module") {
    result->diagnostics.push_back(moduleError(
        std::move(code), std::move(message), std::move(file),
        std::move(category), std::move(package)));
  }

  std::string displayFor(const LoadedPackage &package,
                         const std::filesystem::path &file,
                         const std::string &relativeGeneric) const {
    if (package.builtin) {
      return "lib/zeno/" + package.name + "/src/" + relativeGeneric;
    }
    if (!displayBase.empty()) {
      std::error_code error;
      const std::filesystem::path relative =
          std::filesystem::relative(file, displayBase, error);
      if (!error && !relative.empty() && relative.generic_string() != ".")
        return relative.generic_string();
    }
    return "src/" + relativeGeneric;
  }

  void loadParsedModule(const LoadedPackage &package, std::string modulePath,
                        const std::filesystem::path &filePath,
                        std::string displayPath, bool builtin) {
    std::string source;
    if (!readTextFile(filePath, source)) {
      report("E0102", "cannot read source file '" + filePath.string() + "'",
             displayPath, package.name);
      if (package.root)
        result->fatal = true;
      return;
    }
    frontend::ParseResult parsed =
        frontend::parseSource(displayPath, source);
    for (const auto &syntax : parsed.diagnostics) {
      Diagnostic diagnostic = makeError(
          std::string(frontend::syntaxDiagnosticCodeName(syntax.code)),
          syntax.message, "frontend", "syntax", toTextSpan(syntax.span),
          package.name);
      result->diagnostics.push_back(std::move(diagnostic));
    }
    LoadedModule module;
    module.id = static_cast<std::uint32_t>(result->modules.size());
    module.packageName = package.name;
    module.modulePath = std::move(modulePath);
    module.filePath = normalizedAbsolute(filePath);
    module.displayPath = displayPath;
    module.builtin = builtin;
    module.ast = std::move(parsed.file);
    result->modules.push_back(std::move(module));
  }

  void scanPackage(const LoadedPackage &package, bool singleFileRoot,
                   const SourceCompileRequest &request) {
    if (singleFileRoot && request.singleFile) {
      const std::filesystem::path &input = request.inputPath;
      std::error_code error;
      if (input.extension() != ".zn") {
        report("E0102",
               "single-file input must have the .zn extension: '" +
                   input.string() + "'",
               input.generic_string(), package.name);
        result->fatal = true;
        return;
      }
      if (!std::filesystem::is_regular_file(input, error)) {
        report("E0102",
               "cannot read source file '" + input.string() + "'",
               input.generic_string(), package.name);
        result->fatal = true;
        return;
      }
      const std::string stem = input.stem().string();
      std::string modulePath = package.name;
      if (!stem.empty())
        modulePath += "." + stem;
      std::string display = input.generic_string();
      if (display.empty())
        display = input.filename().generic_string();
      loadParsedModule(package, std::move(modulePath), input, display, false);
      return;
    }

    const std::filesystem::path sourceDir = package.rootPath / "src";
    std::error_code error;
    if (!std::filesystem::is_directory(sourceDir, error)) {
      report("E0102",
             "package '" + package.name + "' does not contain a src directory",
             "src", package.name);
      if (package.root)
        result->fatal = true;
      return;
    }

    std::vector<std::filesystem::path> files;
    for (std::filesystem::recursive_directory_iterator iterator(
             sourceDir,
             std::filesystem::directory_options::skip_permission_denied,
             error),
         end;
         iterator != end; iterator.increment(error)) {
      if (error)
        break;
      if (!iterator->is_regular_file(error))
        continue;
      if (isZnPath(iterator->path()))
        files.push_back(iterator->path());
    }
    std::sort(files.begin(), files.end(),
              [&](const std::filesystem::path &left,
                  const std::filesystem::path &right) {
                return left.lexically_relative(sourceDir).generic_string() <
                       right.lexically_relative(sourceDir).generic_string();
              });

    for (const auto &file : files) {
      const std::filesystem::path relative =
          file.lexically_relative(sourceDir);
      const std::string relativeGeneric = relative.generic_string();
      const std::string display =
          displayFor(package, file, relativeGeneric);
      const std::string modulePath =
          package.name + "." + moduleSegment(relative);

      // Exact spelling checks for directory segments so case-insensitive file
      // systems cannot silently alias differently cased module paths.
      std::vector<std::string> segments = splitSegments(
          package.name + "." + moduleSegment(relative));
      bool invalidSegment = false;
      for (std::size_t segIndex = 1; segIndex < segments.size(); ++segIndex) {
        if (!isLegalLowerCamelIdentifier(segments[segIndex])) {
          report("E0102",
                 "module segment '" + segments[segIndex] +
                     "' must be a legal lowerCamelCase identifier",
                 display, package.name, "name");
          invalidSegment = true;
          break;
        }
      }
      if (invalidSegment)
        continue;
      for (std::size_t count = 1; count + 1 <= segments.size(); ++count) {
        const std::string prefix = joinSegments(segments, count);
        const std::string lower = lowerCopy(prefix);
        const auto found = lowerDirectoryPaths.find(lower);
        if (found != lowerDirectoryPaths.end() && found->second != prefix) {
          report("E0203",
                 "module directory '" + prefix +
                     "' differs only by case from '" + found->second + "'",
                 display, package.name, "name");
          break;
        }
        lowerDirectoryPaths.emplace(lower, prefix);
      }

      const std::string lowerModule = lowerCopy(modulePath);
      const auto lowerFound = lowerModulePaths.find(lowerModule);
      if (lowerFound != lowerModulePaths.end() &&
          lowerFound->second != modulePath) {
        report("E0203",
               "module '" + modulePath +
                   "' differs only by case from module '" +
                   lowerFound->second + "'",
               display, package.name, "name");
        continue;
      }
      if (!seenModulePaths.insert(modulePath).second) {
        report("E0203", "duplicate module '" + modulePath + "'", display,
               package.name, "name");
        continue;
      }
      lowerModulePaths.emplace(lowerModule, modulePath);
      loadParsedModule(package, modulePath, file, display, package.builtin);
    }
  }
};

LoadedPackage makeAliasesForNode(const PackageGraph &graph, std::size_t index,
                                 const std::set<std::string> &builtinNames,
                                 const std::string &name,
                                 const std::filesystem::path &root,
                                 const Manifest &manifest) {
  LoadedPackage package;
  package.name = name;
  package.rootPath = root;
  package.manifest = manifest;
  addAliasUnique(package, name, name);
  const PackageNode &node = graph.packages[index];
  for (const PackageEdge &edge : node.dependencies) {
    if (edge.builtin) {
      addAliasUnique(package, edge.key, edge.key);
    } else if (edge.target.has_value() &&
               *edge.target < graph.packages.size()) {
      addAliasUnique(package, edge.key,
                     graph.packages[*edge.target].name);
    }
  }
  for (const auto &builtin : builtinNames)
    addAliasUnique(package, builtin, builtin);
  return package;
}

} // namespace

std::filesystem::path
discoverBuiltinLibRoot(const SourceCompileRequest &request) {
  if (!request.builtinLibRoot.empty())
    return request.builtinLibRoot.lexically_normal();

  std::vector<std::filesystem::path> starts;
  std::error_code error;
  const std::filesystem::path cwd = std::filesystem::current_path(error);
  if (!error && !cwd.empty())
    starts.push_back(cwd);
  if (!request.programPath.empty()) {
    const std::filesystem::path absolute =
        std::filesystem::absolute(request.programPath, error);
    if (!error && !absolute.empty())
      starts.push_back(absolute.parent_path());
  }
  if (!request.inputPath.empty()) {
    const std::filesystem::path absolute =
        std::filesystem::absolute(request.inputPath, error);
    if (!error && !absolute.empty()) {
      if (std::filesystem::is_directory(absolute, error))
        starts.push_back(absolute);
      else
        starts.push_back(absolute.parent_path());
    }
  }
#ifdef ZENO_SOURCE_DIR
  starts.emplace_back(ZENO_SOURCE_DIR);
#endif

  for (const auto &start : starts) {
    std::filesystem::path current = start;
    for (int depth = 0; depth < 16 && !current.empty(); ++depth) {
      const std::filesystem::path candidate = current / "lib" / "zeno";
      if (isBuiltinPackageDirectory(candidate))
        return candidate;
      const std::filesystem::path parent = current.parent_path();
      if (parent == current)
        break;
      current = parent;
    }
  }
  return {};
}

LoadedModuleSet loadSourceModules(const SourceCompileRequest &request) {
  LoadedModuleSet result;
  result.singleFile = request.singleFile;

  const std::filesystem::path builtinRoot =
      discoverBuiltinLibRoot(request);
  if (builtinRoot.empty() || !std::filesystem::is_directory(builtinRoot)) {
    result.diagnostics.push_back(moduleError(
        "E0102",
        builtinRoot.empty()
            ? "cannot locate built-in library 'lib/zeno'"
            : "built-in library root '" + builtinRoot.string() +
                  "' does not exist",
        "<builtin>", "module"));
    result.fatal = true;
    return result;
  }

  std::vector<std::string> builtinNames;
  for (const char *name : {"core", "alloc", "std"}) {
    const std::filesystem::path directory = builtinRoot / name;
    std::error_code error;
    if (!std::filesystem::is_directory(directory / "src", error))
      continue;
    builtinNames.emplace_back(name);
    LoadedPackage package;
    package.name = name;
    package.builtin = true;
    package.root = false;
    package.rootPath = normalizedAbsolute(directory);
    package.manifest = synthesizedManifest(
        name, true, "lib/zeno/" + std::string(name) + "/Zeno.toml");
    addAliasUnique(package, name, name);
    result.packages.push_back(std::move(package));
  }
  if (builtinNames.empty()) {
    result.diagnostics.push_back(moduleError(
        "E0102",
        "built-in library root '" + builtinRoot.string() +
            "' does not contain core/alloc/std",
        "<builtin>", "module"));
    result.fatal = true;
    return result;
  }
  const std::set<std::string> builtinNameSet(builtinNames.begin(),
                                             builtinNames.end());

  Manifest rootManifest = request.manifest;
  std::filesystem::path displayBase;
  bool haveRootDescriptor = false;

  if (request.singleFile) {
    std::string packageName = request.manifest.package.name;
    const std::string stem = request.inputPath.stem().string();
    if (packageName.empty())
      packageName = isLegalLowerCamelIdentifier(stem) ? stem : "app";
    if (!rootManifest.hasPackageSection)
      rootManifest.hasPackageSection = true;
    if (rootManifest.package.name.empty()) {
      rootManifest.package.name = packageName;
      rootManifest.package.hasName = true;
    }
    if (rootManifest.file.empty())
      rootManifest.file = request.inputPath.generic_string();
    result.rootPackage = packageName;
    result.rootManifest = rootManifest;

    LoadedPackage root;
    root.name = packageName;
    root.builtin = false;
    root.root = true;
    root.rootPath = request.inputPath.parent_path().empty()
                        ? normalizedAbsolute(std::filesystem::path("."))
                        : normalizedAbsolute(request.inputPath.parent_path());
    root.manifest = rootManifest;
    addAliasUnique(root, packageName, packageName);
    for (const auto &builtin : builtinNames)
      addAliasUnique(root, builtin, builtin);
    result.packages.push_back(std::move(root));
    haveRootDescriptor = true;
    displayBase = request.inputPath.parent_path();
  } else {
    std::optional<PackageGraph> graph = request.packageGraph;
    if (!graph.has_value()) {
      std::error_code error;
      const std::filesystem::path manifestPath =
          request.inputPath / "Zeno.toml";
      if (std::filesystem::is_regular_file(manifestPath, error)) {
        PackageCheckOptions options;
        options.checkLock = false;
        PackageCheckResult checked = checkPackage(request.inputPath, options);
        result.diagnostics.insert(result.diagnostics.end(),
                                  checked.diagnostics.begin(),
                                  checked.diagnostics.end());
        if (!checked.graph || hasErrorDiagnostic(checked.diagnostics)) {
          result.fatal = true;
          return result;
        }
        graph = std::move(checked.graph);
      } else if (request.manifest.hasPackageSection &&
                 !request.manifest.package.name.empty()) {
        PackageGraph synthesized;
        synthesized.root = request.inputPath;
        synthesized.rootPackage = request.manifest.package.name;
        PackageNode node;
        node.name = request.manifest.package.name;
        node.root = request.inputPath;
        node.manifest = request.manifest;
        node.manifestSpan = zeroSpan(request.manifest.file.empty()
                                         ? std::string("Zeno.toml")
                                         : request.manifest.file);
        synthesized.packages.push_back(std::move(node));
        graph = std::move(synthesized);
      } else {
        result.diagnostics.push_back(moduleError(
            "E0102",
            "cannot find package root at '" + request.inputPath.string() +
                "'",
            "Zeno.toml", "module"));
        result.fatal = true;
        return result;
      }
    }

    const PackageGraph &packageGraph = *graph;
    if (packageGraph.packages.empty()) {
      result.diagnostics.push_back(moduleError(
          "E0102", "package graph contains no packages", "Zeno.toml",
          "module"));
      result.fatal = true;
      return result;
    }
    std::size_t rootIndex = 0;
    if (!packageGraph.rootPackage.empty()) {
      for (std::size_t index = 0; index < packageGraph.packages.size();
           ++index) {
        if (packageGraph.packages[index].name == packageGraph.rootPackage) {
          rootIndex = index;
          break;
        }
      }
    }
    const PackageNode &rootNode = packageGraph.packages[rootIndex];
    result.rootPackage = rootNode.name;
    if (request.manifest.hasPackageSection &&
        !request.manifest.package.name.empty())
      rootManifest = request.manifest;
    else
      rootManifest = rootNode.manifest;
    result.rootManifest = rootManifest;
    displayBase = rootNode.root;

    // Dependencies first, root last. Workspace-only siblings follow the
    // dependency chain but still precede the root package.
    std::vector<bool> visited(packageGraph.packages.size(), false);
    visited[rootIndex] = true;
    std::vector<std::size_t> dependencyOrder;
    std::function<void(std::size_t)> visitNode = [&](std::size_t index) {
      for (const PackageEdge &edge :
           packageGraph.packages[index].dependencies) {
        if (!edge.target.has_value())
          continue;
        const std::size_t target = *edge.target;
        if (target >= packageGraph.packages.size() || visited[target])
          continue;
        visited[target] = true;
        visitNode(target);
        dependencyOrder.push_back(target);
      }
    };
    visitNode(rootIndex);
    std::vector<std::size_t> extraOrder;
    for (std::size_t index = 0; index < packageGraph.packages.size();
         ++index) {
      if (index == rootIndex || visited[index])
        continue;
      visited[index] = true;
      visitNode(index);
      extraOrder.push_back(index);
    }

    auto mergeOrAppendGraphPackage =
        [&](std::size_t index, bool isRoot) {
          const PackageNode &node = packageGraph.packages[index];
          const Manifest &manifest =
              isRoot ? rootManifest : node.manifest;
          // A built-in package used as the root package must not be loaded
          // twice.
          if (builtinNameSet.contains(node.name)) {
            for (auto &existing : result.packages) {
              if (existing.builtin && existing.name == node.name) {
                if (pathEquivalent(existing.rootPath, node.root)) {
                  existing.root = existing.root || isRoot;
                  if (isRoot)
                    existing.manifest = manifest;
                  return;
                }
                result.diagnostics.push_back(moduleError(
                    "E0203",
                    "package name '" + node.name +
                        "' conflicts with a built-in package",
                    manifest.file.empty() ? std::string("Zeno.toml")
                                          : manifest.file,
                    "name", node.name));
                return;
              }
            }
          }
          for (const auto &existing : result.packages) {
            if (existing.name == node.name) {
              result.diagnostics.push_back(moduleError(
                  "E0203", "duplicate package identity '" + node.name + "'",
                  manifest.file.empty() ? std::string("Zeno.toml")
                                        : manifest.file,
                  "name", node.name));
              return;
            }
          }
          LoadedPackage package =
              makeAliasesForNode(packageGraph, index, builtinNameSet,
                                 node.name, node.root, manifest);
          package.root = isRoot;
          result.packages.push_back(std::move(package));
        };

    for (const std::size_t index : dependencyOrder)
      mergeOrAppendGraphPackage(index, false);
    for (const std::size_t index : extraOrder)
      mergeOrAppendGraphPackage(index, false);
    mergeOrAppendGraphPackage(rootIndex, true);
    haveRootDescriptor = true;
  }

  // Implicit built-in aliases for every package (including path deps).
  if (haveRootDescriptor) {
    for (auto &package : result.packages) {
      for (const auto &builtin : builtinNames)
        addAliasUnique(package, builtin, builtin);
    }
  }

  ModuleSink sink;
  sink.result = &result;
  sink.displayBase = displayBase;
  for (const auto &package : result.packages) {
    const bool singleFileRoot = request.singleFile && package.root;
    sink.scanPackage(package, singleFileRoot, request);
  }

  return result;
}

} // namespace zeno::stage0
