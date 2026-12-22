#pragma once

#include "manifest.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0 {

struct LockPackageDependency {
  std::string key;
  std::string package;
  TextSpan span;
};

struct LockPackage {
  std::string name;
  std::string version;
  std::string source;
  std::string registry;
  std::string manifestHash;
  std::string contentHash;
  std::vector<std::string> trust;
  std::vector<LockPackageDependency> dependencies;
  TextSpan packageSpan;
  TextSpan nameSpan;
  TextSpan versionSpan;
  TextSpan sourceSpan;
  TextSpan trustSpan;
};

struct Lockfile {
  std::int64_t version = 1;
  bool hasVersion = false;
  std::string root;
  bool hasRoot = false;
  std::string compiler;
  bool hasCompiler = false;
  std::vector<LockPackage> packages;
  TextSpan versionSpan;
  TextSpan rootSpan;
  TextSpan compilerSpan;
  TextSpan fileSpan;
};

struct LockfileParseResult {
  std::optional<Lockfile> lockfile;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return lockfile.has_value() && diagnostics.empty();
  }
};

[[nodiscard]] LockfileParseResult
parseLockfileText(std::string_view text, std::string file);
[[nodiscard]] LockfileParseResult
parseLockfileFile(const std::filesystem::path &path,
                  std::string displayFile = {});

struct PackageEdge {
  std::string key;
  std::string packageName;
  std::optional<std::size_t> target;
  bool builtin = false;
  DependencySource source = DependencySource::Builtin;
};

struct PackageNode {
  std::string name;
  std::string version;
  std::string source;
  std::filesystem::path root;
  Manifest manifest;
  std::vector<PackageEdge> dependencies;
  TextSpan manifestSpan;
};

struct PackageGraph {
  std::filesystem::path root;
  std::string rootPackage;
  bool workspace = false;
  std::vector<PackageNode> packages;
  std::optional<Lockfile> lockfile;
};

struct PackageCheckOptions {
  bool frozen = false;
  bool checkLock = true;
  std::optional<std::filesystem::path> manifestPath;
};

struct PackageCheckResult {
  std::optional<PackageGraph> graph;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return graph.has_value() && diagnostics.empty();
  }
};

[[nodiscard]] PackageCheckResult
checkPackage(const std::filesystem::path &packageRoot,
             PackageCheckOptions options = {});

} // namespace zeno::stage0
