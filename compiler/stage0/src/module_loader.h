#pragma once

#include "frontend_bridge.h"

#include <filesystem>
#include <string>
#include <vector>

namespace zeno::stage0 {

// One alias by which a package can be referenced from `use` paths.
struct LoadedPackageAlias {
  std::string key;
  std::string packageName;
};

struct LoadedPackage {
  std::string name;
  bool builtin = false;
  bool root = false;
  std::filesystem::path rootPath;
  Manifest manifest;
  std::vector<LoadedPackageAlias> aliases;
};

struct LoadedModuleSet {
  std::string rootPackage;
  Manifest rootManifest;
  std::vector<LoadedPackage> packages;
  // Parsed source modules in deterministic loader order (builtins ->
  // dependencies -> root package). IDs are provisional until the name resolver
  // topologically sorts the file dependency graph.
  std::vector<LoadedModule> modules;
  std::vector<Diagnostic> diagnostics;
  bool fatal = false;
  bool singleFile = false;
};

// Locates `lib/zeno` from an explicit request path, programPath, CWD or
// repository root.
[[nodiscard]] std::filesystem::path
discoverBuiltinLibRoot(const SourceCompileRequest &request);

// Loads and parses all source files for a single `.zn` file or a package
// graph, together with built-in `lib/zeno/{core,alloc,std}` declarations.
[[nodiscard]] LoadedModuleSet
loadSourceModules(const SourceCompileRequest &request);

} // namespace zeno::stage0
