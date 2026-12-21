#include "package_graph.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace zeno::stage0 {
namespace {

TextSpan zeroSpan(std::string file) {
  return {std::move(file), {0, 1, 1}, {0, 1, 1}};
}

bool isKnownTrustCapability(std::string_view capability) {
  return capability == "ffi" || capability == "rawMemory" ||
         capability == "hardware" || capability == "inlineAsm" ||
         capability == "interrupts" || capability == "threadSafety";
}

bool trustCapabilityEnabled(const TrustConfig &trust,
                            std::string_view capability) {
  if (capability == "ffi")
    return trust.ffi;
  if (capability == "rawMemory")
    return trust.rawMemory;
  if (capability == "hardware")
    return trust.hardware;
  if (capability == "inlineAsm")
    return trust.inlineAsm;
  if (capability == "interrupts")
    return trust.interrupts;
  if (capability == "threadSafety")
    return trust.threadSafety;
  return false;
}

std::string logicalManifestPath(const std::filesystem::path &manifestPath,
                                const std::filesystem::path &rootDir) {
  if (manifestPath.filename() == "Zeno.toml" &&
      manifestPath.parent_path().lexically_normal() ==
          rootDir.lexically_normal()) {
    return "Zeno.toml";
  }
  std::error_code error;
  const auto relative = std::filesystem::relative(manifestPath, rootDir, error);
  if (!error && !relative.empty())
    return relative.generic_string();
  return manifestPath.filename().string();
}

std::string pathKey(const std::filesystem::path &path) {
  std::error_code error;
  const auto canonical = std::filesystem::weakly_canonical(path, error);
  if (!error && !canonical.empty())
    return canonical.generic_string();
  const auto absolute = std::filesystem::absolute(path, error);
  if (!error)
    return absolute.lexically_normal().generic_string();
  return path.lexically_normal().generic_string();
}

std::string relativeSourcePath(const std::filesystem::path &rootDir,
                               const std::filesystem::path &targetDir) {
  std::error_code error;
  auto relative = std::filesystem::relative(targetDir, rootDir, error);
  if (error || relative.empty())
    relative = targetDir.lexically_relative(rootDir);
  std::string result = relative.generic_string();
  if (result.empty())
    result = ".";
  return result;
}

std::string normalizedRelativePath(std::string_view value) {
  if (value.empty())
    return {};
  std::filesystem::path path(value);
  std::string result = path.lexically_normal().generic_string();
  while (result.size() > 2 && result.starts_with("./"))
    result.erase(0, 2);
  if (result.size() > 1 && result.back() == '/')
    result.pop_back();
  if (result.empty())
    result = ".";
  return result;
}

std::string normalizedLockPathSource(std::string_view source) {
  if (source.starts_with("path:"))
    return "path:" + normalizedRelativePath(source.substr(5));
  return std::string(source);
}

bool wildcardMatch(std::string_view pattern, std::string_view value) {
  std::size_t patternIndex = 0;
  std::size_t valueIndex = 0;
  std::size_t starIndex = std::string_view::npos;
  std::size_t matchIndex = 0;
  while (valueIndex < value.size()) {
    if (patternIndex < pattern.size() &&
        (pattern[patternIndex] == '?' ||
         pattern[patternIndex] == value[valueIndex])) {
      ++patternIndex;
      ++valueIndex;
    } else if (patternIndex < pattern.size() &&
               pattern[patternIndex] == '*') {
      starIndex = patternIndex++;
      matchIndex = valueIndex;
    } else if (starIndex != std::string_view::npos) {
      patternIndex = starIndex + 1;
      valueIndex = ++matchIndex;
    } else {
      return false;
    }
  }
  while (patternIndex < pattern.size() && pattern[patternIndex] == '*')
    ++patternIndex;
  return patternIndex == pattern.size();
}

bool hasWildcard(std::string_view segment) {
  return segment.find('*') != std::string_view::npos ||
         segment.find('?') != std::string_view::npos;
}

std::vector<std::string> splitPattern(std::string_view pattern) {
  std::vector<std::string> segments;
  std::size_t start = 0;
  while (start <= pattern.size()) {
    const std::size_t slash = pattern.find('/', start);
    const std::size_t end =
        slash == std::string_view::npos ? pattern.size() : slash;
    if (end > start)
      segments.emplace_back(pattern.substr(start, end - start));
    if (slash == std::string_view::npos)
      break;
    start = slash + 1;
  }
  return segments;
}

bool readStringField(const toml::Entry &entry, std::vector<Diagnostic> &diags,
                     std::string *out) {
  if (entry.value.kind != toml::Value::Kind::String) {
    diags.push_back(makeError(
        "E1001", "field '" + entry.key + "' must be a string", "package",
        "lock", entry.span));
    return false;
  }
  *out = entry.value.stringValue;
  return true;
}

} // namespace

LockfileParseResult parseLockfileText(std::string_view text,
                                      std::string file) {
  LockfileParseResult result;
  std::vector<Diagnostic> diagnostics;
  toml::Document document = toml::parseToml(text, file, "package", diagnostics);

  Lockfile lockfile;
  lockfile.fileSpan = zeroSpan(file);
  lockfile.versionSpan = lockfile.rootSpan = lockfile.compilerSpan =
      lockfile.fileSpan;

  if (!document.tables.empty()) {
    const toml::Table &root = document.tables.front();
    for (const auto &entry : root.entries) {
      if (entry.key == "version") {
        lockfile.versionSpan = entry.span;
        if (entry.value.kind == toml::Value::Kind::Integer) {
          lockfile.version = entry.value.integerValue;
          lockfile.hasVersion = true;
        } else {
          diagnostics.push_back(makeError(
              "E1001", "lockfile field 'version' must be an integer",
              "package", "lock", entry.span));
        }
      } else if (entry.key == "root") {
        lockfile.rootSpan = entry.span;
        if (readStringField(entry, diagnostics, &lockfile.root))
          lockfile.hasRoot = true;
      } else if (entry.key == "compiler") {
        lockfile.compilerSpan = entry.span;
        if (readStringField(entry, diagnostics, &lockfile.compiler))
          lockfile.hasCompiler = true;
      } else {
        diagnostics.push_back(makeError(
            "E1001", "unknown lockfile field '" + entry.key + "'", "package",
            "lock", entry.span));
      }
    }
  }

  if (!lockfile.hasVersion) {
    diagnostics.push_back(makeError("E1003",
                                    "lockfile is missing required field "
                                    "'version'",
                                    "package", "lock", lockfile.fileSpan));
  } else if (lockfile.version != 1) {
    diagnostics.push_back(makeError(
        "E1003", "unsupported lockfile version " +
                     std::to_string(lockfile.version),
        "package", "lock", lockfile.versionSpan));
  }
  if (!lockfile.hasRoot) {
    diagnostics.push_back(makeError(
        "E1003", "lockfile is missing required field 'root'", "package",
        "lock", lockfile.fileSpan));
  }
  if (!lockfile.hasCompiler) {
    diagnostics.push_back(makeError(
        "E1003", "lockfile is missing required field 'compiler'", "package",
        "lock", lockfile.fileSpan));
  }

  for (std::size_t index = 1; index < document.tables.size(); ++index) {
    const toml::Table &table = document.tables[index];
    if (table.name != "package" || !table.isArray) {
      diagnostics.push_back(makeError(
          "E1001", "unknown lockfile section '" + table.name + "'", "package",
          "lock", table.headerSpan));
      continue;
    }

    LockPackage package;
    package.packageSpan = table.lastSpan;
    package.nameSpan = package.versionSpan = package.sourceSpan =
        package.trustSpan = table.headerSpan;
    for (const auto &entry : table.entries) {
      if (entry.key == "name") {
        package.nameSpan = entry.span;
        readStringField(entry, diagnostics, &package.name);
      } else if (entry.key == "version") {
        package.versionSpan = entry.span;
        readStringField(entry, diagnostics, &package.version);
      } else if (entry.key == "source") {
        package.sourceSpan = entry.span;
        if (readStringField(entry, diagnostics, &package.source)) {
          if (package.source.starts_with("path:")) {
            const std::string remainder = package.source.substr(5);
            if (isAbsoluteDependencyPath(remainder)) {
              diagnostics.push_back(makeError(
                  "E1004",
                  "lockfile source path must be relative, not absolute",
                  "package", "lock", entry.span));
            }
          }
        }
      } else if (entry.key == "registry") {
        readStringField(entry, diagnostics, &package.registry);
      } else if (entry.key == "manifestHash") {
        readStringField(entry, diagnostics, &package.manifestHash);
      } else if (entry.key == "contentHash") {
        readStringField(entry, diagnostics, &package.contentHash);
      } else if (entry.key == "trust") {
        package.trustSpan = entry.span;
        if (entry.value.kind != toml::Value::Kind::Array) {
          diagnostics.push_back(makeError(
              "E1001", "lockfile field 'trust' must be an array of strings",
              "package", "lock", entry.span));
          continue;
        }
        for (const auto &item : entry.value.array) {
          if (item.kind != toml::Value::Kind::String) {
            diagnostics.push_back(makeError(
                "E1001", "lockfile trust entries must be strings", "package",
                "lock", item.span));
            continue;
          }
          package.trust.push_back(item.stringValue);
        }
      } else if (entry.key == "dependencies") {
        if (entry.value.kind != toml::Value::Kind::Array) {
          diagnostics.push_back(makeError(
              "E1001",
              "lockfile field 'dependencies' must be an array of tables",
              "package", "lock", entry.span));
          continue;
        }
        for (const auto &item : entry.value.array) {
          if (item.kind != toml::Value::Kind::InlineTable) {
            diagnostics.push_back(makeError(
                "E1001",
                "lockfile dependency entries must be inline tables", "package",
                "lock", item.span));
            continue;
          }
          LockPackageDependency dependency;
          dependency.span = item.span;
          bool hasKey = false;
          bool hasPackage = false;
          for (const auto &field : item.inlineTable) {
            if (field.key == "key" || field.key == "package") {
              if (field.value == nullptr ||
                  field.value->kind != toml::Value::Kind::String) {
                diagnostics.push_back(makeError(
                    "E1001",
                    "lockfile dependency field '" + field.key +
                        "' must be a string",
                    "package", "lock", field.span));
                continue;
              }
              if (field.key == "key") {
                dependency.key = field.value->stringValue;
                hasKey = true;
              } else {
                dependency.package = field.value->stringValue;
                hasPackage = true;
              }
            } else {
              diagnostics.push_back(makeError(
                  "E1001",
                  "unknown lockfile dependency field '" + field.key + "'",
                  "package", "lock", field.span));
            }
          }
          if (!hasKey || !hasPackage) {
            diagnostics.push_back(makeError(
                "E1003",
                "lockfile dependency entry requires 'key' and 'package'",
                "package", "lock", item.span));
            continue;
          }
          package.dependencies.push_back(std::move(dependency));
        }
      } else {
        diagnostics.push_back(makeError(
            "E1001", "unknown lockfile package field '" + entry.key + "'",
            "package", "lock", entry.span));
      }
    }
    if (package.name.empty()) {
      diagnostics.push_back(makeError(
          "E1003", "lockfile package entry requires 'name'", "package", "lock",
          table.lastSpan));
    }
    lockfile.packages.push_back(std::move(package));
  }

  result.diagnostics = std::move(diagnostics);
  if (!hasErrorDiagnostic(result.diagnostics))
    result.lockfile = std::move(lockfile);
  return result;
}

LockfileParseResult parseLockfileFile(const std::filesystem::path &path,
                                      std::string displayFile) {
  if (displayFile.empty())
    displayFile = path.generic_string();
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    LockfileParseResult result;
    result.diagnostics.push_back(makeError(
        "E1003", "cannot read lockfile '" + path.string() + "'", "package",
        "lock", zeroSpan(std::move(displayFile))));
    return result;
  }
  const std::string text((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
  return parseLockfileText(text, std::move(displayFile));
}

PackageCheckResult checkPackage(const std::filesystem::path &packageRoot,
                                PackageCheckOptions options) {
  PackageCheckResult result;
  std::error_code error;
  if (!std::filesystem::exists(packageRoot, error) ||
      !std::filesystem::is_directory(packageRoot, error)) {
    result.diagnostics.push_back(makeError(
        "E1004", "package directory does not exist", "package", "package",
        zeroSpan("Zeno.toml")));
    return result;
  }

  const std::filesystem::path rootDir =
      std::filesystem::weakly_canonical(packageRoot, error);
  const std::filesystem::path effectiveRoot =
      error ? packageRoot.lexically_normal() : rootDir;
  const std::filesystem::path manifestPath =
      options.manifestPath.value_or(effectiveRoot / "Zeno.toml");
  const std::string manifestDisplay =
      manifestPath.filename() == "Zeno.toml"
          ? std::string("Zeno.toml")
          : manifestPath.filename().string();

  ManifestParseResult rootManifestResult =
      parseManifestFile(manifestPath, manifestDisplay);
  if (!rootManifestResult.diagnostics.empty() ||
      !rootManifestResult.manifest) {
    result.diagnostics = std::move(rootManifestResult.diagnostics);
    return result;
  }
  const Manifest rootManifest = *rootManifestResult.manifest;

  PackageGraph graph;
  graph.root = effectiveRoot;
  graph.workspace = rootManifest.hasWorkspaceSection;
  const TextSpan manifestSpan = zeroSpan(manifestDisplay);

  std::vector<Diagnostic> diagnostics;
  auto pushPackageDiagnostic = [&](std::string code, std::string message,
                                   TextSpan span,
                                   std::string category = "package",
                                   std::string package = {}) {
    Diagnostic diagnostic = makeError(std::move(code), std::move(message),
                                      "package", std::move(category),
                                      std::move(span), std::move(package));
    diagnostics.push_back(std::move(diagnostic));
  };

  std::map<std::string, std::size_t> loadedByPath;
  std::map<std::string, std::size_t> loadedByName;
  std::vector<std::size_t> workspaceMemberIndices;

  if (rootManifest.hasPackageSection) {
    PackageNode rootNode;
    rootNode.name = rootManifest.package.name;
    rootNode.version = rootManifest.package.version;
    rootNode.source = "path:.";
    rootNode.root = effectiveRoot;
    rootNode.manifest = rootManifest;
    rootNode.manifestSpan = manifestSpan;
    graph.rootPackage = rootNode.name;
    graph.packages.push_back(std::move(rootNode));
    loadedByPath.emplace(pathKey(effectiveRoot), 0);
    loadedByName.emplace(rootManifest.package.name, 0);
  }

  // Expand workspace members deterministically before dependency resolution.
  for (const auto &member : rootManifest.workspaceMembers) {
    const std::vector<std::string> segments = splitPattern(member.pattern);
    std::vector<std::filesystem::path> matchedDirectories;
    bool reportedMissing = false;
    const bool memberHasWildcard =
        std::any_of(segments.begin(), segments.end(), [](const std::string &seg) {
          return hasWildcard(seg);
        });
    std::function<void(const std::filesystem::path &, std::size_t, bool)> walk =
        [&](const std::filesystem::path &base, std::size_t index,
            bool fromWildcard) {
          if (index == segments.size()) {
            if (std::filesystem::is_directory(base, error) &&
                std::filesystem::is_regular_file(base / "Zeno.toml", error)) {
              matchedDirectories.push_back(base);
            } else if (!fromWildcard && !reportedMissing) {
              reportedMissing = true;
              pushPackageDiagnostic(
                  "E1004", "workspace member does not contain Zeno.toml",
                  member.span, "config", rootManifest.package.name);
            }
            return;
          }
          const std::string &segment = segments[index];
          if (hasWildcard(segment)) {
            std::vector<std::filesystem::path> entries;
            error.clear();
            if (std::filesystem::is_directory(base, error)) {
              for (std::filesystem::directory_iterator iterator(
                       base, std::filesystem::directory_options::
                                 skip_permission_denied,
                       error),
                   end;
                   iterator != end; iterator.increment(error)) {
                if (error)
                  break;
                entries.push_back(iterator->path());
              }
            }
            std::sort(entries.begin(), entries.end(),
                      [](const auto &left, const auto &right) {
                        return left.filename().generic_string() <
                               right.filename().generic_string();
                      });
            for (const auto &entry : entries) {
              error.clear();
              if (!std::filesystem::is_directory(entry, error))
                continue;
              if (!wildcardMatch(segment, entry.filename().string()))
                continue;
              walk(entry, index + 1, true);
            }
            return;
          }
          const std::filesystem::path next = base / segment;
          error.clear();
          if (!std::filesystem::exists(next, error)) {
            if (!reportedMissing) {
              reportedMissing = true;
              pushPackageDiagnostic(
                  "E1004", "workspace member path does not exist", member.span,
                  "config", rootManifest.package.name);
            }
            return;
          }
          walk(next, index + 1, fromWildcard);
        };
    walk(effectiveRoot, 0, false);
    if (memberHasWildcard && matchedDirectories.empty() && !reportedMissing) {
      pushPackageDiagnostic("E1004",
                            "workspace member pattern matched no packages",
                            member.span, "config", rootManifest.package.name);
    }
    std::sort(matchedDirectories.begin(), matchedDirectories.end(),
              [](const auto &left, const auto &right) {
                return left.generic_string() < right.generic_string();
              });
    matchedDirectories.erase(
        std::unique(matchedDirectories.begin(), matchedDirectories.end()),
        matchedDirectories.end());
    for (const auto &directory : matchedDirectories) {
      const std::filesystem::path memberManifestPath = directory / "Zeno.toml";
      const std::string display =
          logicalManifestPath(memberManifestPath, effectiveRoot);
      ManifestParseResult parsed =
          parseManifestFile(memberManifestPath, display);
      if (!parsed.diagnostics.empty() || !parsed.manifest) {
        diagnostics.insert(diagnostics.end(), parsed.diagnostics.begin(),
                           parsed.diagnostics.end());
        continue;
      }
      const Manifest memberManifest = *parsed.manifest;
      if (!memberManifest.hasPackageSection ||
          memberManifest.package.name.empty()) {
        pushPackageDiagnostic(
            "E1003", "workspace member manifest requires package.name",
            member.span, "package", rootManifest.package.name);
        continue;
      }
      const std::string memberKey = pathKey(directory);
      if (loadedByPath.contains(memberKey) ||
          loadedByName.contains(memberManifest.package.name)) {
        pushPackageDiagnostic(
            "E1003",
            "duplicate workspace package identity '" +
                memberManifest.package.name + "'",
            member.span, "package", rootManifest.package.name);
        continue;
      }
      PackageNode node;
      node.name = memberManifest.package.name;
      node.version = memberManifest.package.version;
      node.source =
          "path:" + relativeSourcePath(effectiveRoot, directory);
      node.root = directory;
      node.manifest = memberManifest;
      node.manifestSpan = zeroSpan(display);
      const std::size_t nodeIndex = graph.packages.size();
      graph.packages.push_back(std::move(node));
      loadedByPath.emplace(memberKey, nodeIndex);
      loadedByName.emplace(memberManifest.package.name, nodeIndex);
      workspaceMemberIndices.push_back(nodeIndex);
    }
  }

  std::set<std::size_t> resolved;
  std::set<std::string> visiting;
  std::function<void(std::size_t)> resolveNode = [&](std::size_t index) {
    if (resolved.contains(index))
      return;
    resolved.insert(index);
    const std::string nodePathKey = pathKey(graph.packages[index].root);
    visiting.insert(nodePathKey);
    const std::filesystem::path nodeRoot = graph.packages[index].root;
    const std::string ownerName = graph.packages[index].name;
    const std::vector<DependencySpec> dependencies =
        graph.packages[index].manifest.dependencies;
    for (const auto &dependency : dependencies) {
      if (dependency.source == DependencySource::Builtin) {
        graph.packages[index].dependencies.push_back(
            {dependency.key, dependency.key, std::nullopt, true,
             DependencySource::Builtin});
        continue;
      }
      if (dependency.source == DependencySource::Git ||
          dependency.source == DependencySource::Registry) {
        Diagnostic staged = makeError(
            "E9002",
            std::string("remote ") +
                (dependency.source == DependencySource::Git ? "git"
                                                             : "registry") +
                " dependency '" + dependency.key +
                "' resolution is not implemented in stage0",
            "package", "dependency", dependency.span, ownerName);
        staged.isStaged = true;
        staged.feature = "remote-dependencies";
        diagnostics.push_back(std::move(staged));
        graph.packages[index].dependencies.push_back(
            {dependency.key, dependency.key, std::nullopt, false,
             dependency.source});
        continue;
      }

      const std::filesystem::path dependencyDir =
          (nodeRoot / dependency.path).lexically_normal();
      if (!std::filesystem::exists(dependencyDir, error) ||
          !std::filesystem::is_directory(dependencyDir, error)) {
        pushPackageDiagnostic(
            "E1004", "dependency path does not exist", dependency.span,
            "dependency", ownerName);
        continue;
      }
      const std::filesystem::path dependencyManifestPath =
          dependencyDir / "Zeno.toml";
      if (!std::filesystem::is_regular_file(dependencyManifestPath, error)) {
        pushPackageDiagnostic(
            "E1004", "dependency path does not contain Zeno.toml",
            dependency.span, "dependency", ownerName);
        continue;
      }
      const std::string dependencyKey = pathKey(dependencyDir);
      if (visiting.contains(dependencyKey)) {
        pushPackageDiagnostic(
            "E1003",
            "dependency cycle detected through package '" + dependency.key +
                "'",
            dependency.span, "package", ownerName);
        continue;
      }
      const auto loaded = loadedByPath.find(dependencyKey);
      if (loaded != loadedByPath.end()) {
        const std::size_t target = loaded->second;
        graph.packages[index].dependencies.push_back(
            {dependency.key, graph.packages[target].name, target, false,
             DependencySource::Path});
        continue;
      }
      const std::filesystem::path targetManifestPath =
          dependencyDir / "Zeno.toml";
      const std::string display =
          logicalManifestPath(targetManifestPath, effectiveRoot);
      ManifestParseResult parsed =
          parseManifestFile(targetManifestPath, display);
      if (!parsed.diagnostics.empty() || !parsed.manifest) {
        diagnostics.insert(diagnostics.end(), parsed.diagnostics.begin(),
                           parsed.diagnostics.end());
        continue;
      }
      const Manifest dependencyManifest = *parsed.manifest;
      if (!dependencyManifest.hasPackageSection ||
          dependencyManifest.package.name.empty()) {
        pushPackageDiagnostic(
            "E1003", "dependency manifest requires package.name",
            dependency.span, "package", ownerName);
        continue;
      }
      if (loadedByName.contains(dependencyManifest.package.name)) {
        pushPackageDiagnostic(
            "E1003",
            "duplicate package identity '" +
                dependencyManifest.package.name + "'",
            dependency.span, "package", ownerName);
        continue;
      }
      PackageNode node;
      node.name = dependencyManifest.package.name;
      node.version = dependencyManifest.package.version;
      node.source =
          "path:" + relativeSourcePath(effectiveRoot, dependencyDir);
      node.root = dependencyDir;
      node.manifest = dependencyManifest;
      node.manifestSpan = zeroSpan(display);
      const std::size_t target = graph.packages.size();
      graph.packages.push_back(std::move(node));
      loadedByPath.emplace(dependencyKey, target);
      loadedByName.emplace(dependencyManifest.package.name, target);
      graph.packages[index].dependencies.push_back(
          {dependency.key, dependencyManifest.package.name, target, false,
           DependencySource::Path});
      resolveNode(target);
    }
    visiting.erase(nodePathKey);
  };

  const std::size_t initialPackageCount = graph.packages.size();
  for (std::size_t index = 0; index < initialPackageCount; ++index)
    resolveNode(index);

  // Validate the shared lockfile against the resolved manifest graph.
  if (options.checkLock) {
    const std::filesystem::path lockPath = effectiveRoot / "Zeno.lock";
    if (std::filesystem::is_regular_file(lockPath, error)) {
      LockfileParseResult parsedLock = parseLockfileFile(lockPath, "Zeno.lock");
      if (!parsedLock.diagnostics.empty() || !parsedLock.lockfile) {
        diagnostics.insert(diagnostics.end(), parsedLock.diagnostics.begin(),
                           parsedLock.diagnostics.end());
      } else {
        const Lockfile &lockfile = *parsedLock.lockfile;
        graph.lockfile = lockfile;

        if (!graph.rootPackage.empty() && lockfile.hasRoot &&
            lockfile.root != graph.rootPackage) {
          pushPackageDiagnostic(
              "E1003",
              "lockfile root '" + lockfile.root +
                  "' does not match root package '" + graph.rootPackage + "'",
              lockfile.rootSpan, "lock", graph.rootPackage);
        }

        std::map<std::string, const LockPackage *> lockPackages;
        for (const auto &package : lockfile.packages) {
          if (!lockPackages.emplace(package.name, &package).second) {
            pushPackageDiagnostic(
                "E1003", "duplicate package '" + package.name +
                             "' in lockfile",
                package.nameSpan, "lock", graph.rootPackage);
          }
        }

        TrustConfig rootTrust;
        if (rootManifest.hasPackageSection)
          rootTrust = rootManifest.trust;

        for (const auto &package : lockfile.packages) {
          if (package.trust.empty())
            continue;
          if (lockfile.hasRoot && package.name == lockfile.root)
            continue;
          for (const auto &capability : package.trust) {
            if (!isKnownTrustCapability(capability)) {
              pushPackageDiagnostic(
                  "E1002",
                  "unknown trust capability '" + capability +
                      "' in lockfile",
                  package.trustSpan, "trust", package.name);
              continue;
            }
            if (!rootTrust.dependencyTrust) {
              pushPackageDiagnostic(
                  "E0702",
                  "dependency trust capability " + capability +
                      " is denied by root manifest",
                  package.trustSpan, "trust", package.name);
              continue;
            }
            if (rootTrust.allowedPackagesSpecified &&
                std::find(rootTrust.allowedPackages.begin(),
                          rootTrust.allowedPackages.end(),
                          package.name) == rootTrust.allowedPackages.end()) {
              pushPackageDiagnostic(
                  "E0702",
                  "package '" + package.name +
                      "' is not allowed to use trust capability '" +
                      capability + "'",
                  package.trustSpan, "trust", package.name);
              continue;
            }
            if (!trustCapabilityEnabled(rootTrust, capability)) {
              pushPackageDiagnostic(
                  "E0702",
                  "dependency trust capability " + capability +
                      " is not enabled by root manifest",
                  package.trustSpan, "trust", package.name);
            }
          }
        }

        for (const auto &node : graph.packages) {
          if (node.manifest.dependencies.empty())
            continue;
          const auto lockNodeIterator = lockPackages.find(node.name);
          std::map<std::string, std::string> lockDependencyTargets;
          if (lockNodeIterator != lockPackages.end()) {
            for (const auto &dependency :
                 lockNodeIterator->second->dependencies) {
              lockDependencyTargets.emplace(dependency.key,
                                            dependency.package);
            }
          }
          for (const auto &dependency : node.manifest.dependencies) {
            if (dependency.source == DependencySource::Builtin)
              continue;
            std::string targetName = dependency.key;
            if (const auto found =
                    lockDependencyTargets.find(dependency.key);
                found != lockDependencyTargets.end()) {
              targetName = found->second;
            }
            const auto targetIterator = lockPackages.find(targetName);
            if (targetIterator == lockPackages.end()) {
              const TextSpan anchor =
                  lockNodeIterator != lockPackages.end()
                      ? lockNodeIterator->second->packageSpan
                      : dependency.span;
              pushPackageDiagnostic(
                  "E1003",
                  "lockfile is missing package for dependency '" +
                      dependency.key + "'",
                  anchor, "lock", node.name);
              continue;
            }
            const LockPackage &locked = *targetIterator->second;
            if (dependency.source == DependencySource::Path) {
              const std::string expected =
                  "path:" + normalizedRelativePath(dependency.path);
              const std::string actual =
                  normalizedLockPathSource(locked.source);
              if (actual != expected) {
                pushPackageDiagnostic(
                    "E1003",
                    "lockfile source for dependency '" + dependency.key +
                        "' is stale",
                    locked.sourceSpan, "lock", node.name);
              }
            } else if (dependency.source == DependencySource::Git) {
              const std::string expected =
                  "git:" + dependency.gitUrl + "#" + dependency.rev;
              if (locked.source != expected) {
                pushPackageDiagnostic(
                    "E1003",
                    "lockfile is missing git source for dependency " +
                        dependency.key,
                    locked.sourceSpan, "lock", node.name);
              }
            } else if (dependency.source == DependencySource::Registry) {
              const std::string expected =
                  "registry:" + locked.name + "@" + dependency.version;
              if (locked.source != expected) {
                pushPackageDiagnostic(
                    "E1003",
                    "lockfile registry source for dependency " +
                        dependency.key + " is stale",
                    locked.sourceSpan, "lock", node.name);
              }
              if (locked.version != dependency.version) {
                pushPackageDiagnostic(
                    "E1003",
                    "lockfile version for dependency " + dependency.key +
                        " is stale",
                    locked.versionSpan, "lock", node.name);
              }
            }
          }
        }
      }
    } else if (options.frozen) {
      pushPackageDiagnostic(
          "E1003", "frozen mode requires Zeno.lock", manifestSpan, "lock",
          rootManifest.package.name);
    }
  }

  result.diagnostics = std::move(diagnostics);
  result.graph = std::move(graph);
  return result;
}

} // namespace zeno::stage0
