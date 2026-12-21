#include "../src/package_graph.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

using namespace zeno::stage0;
namespace fs = std::filesystem;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

class TemporaryDirectory {
public:
  TemporaryDirectory() {
    static std::atomic<std::uint64_t> sequence{0};
    path = fs::temp_directory_path() /
           ("zeno-package-graph-test-" + std::to_string(::getpid()) + "-" +
            std::to_string(sequence.fetch_add(1)));
    fs::create_directories(path);
  }

  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }

  fs::path path;
};

void writeFile(const fs::path &path, std::string_view contents) {
  std::error_code error;
  if (path.has_parent_path())
    fs::create_directories(path.parent_path(), error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << contents;
  expect(static_cast<bool>(output), "test fixture file should be writable");
}

const Diagnostic *findCode(const std::vector<Diagnostic> &diagnostics,
                           std::string_view code, std::uint32_t line = 0) {
  for (const auto &diagnostic : diagnostics) {
    if (diagnostic.code == code &&
        (line == 0 || diagnostic.primarySpan.begin.line == line)) {
      return &diagnostic;
    }
  }
  return nullptr;
}

void testPathDependencyGraph() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  const fs::path platform = directory.path / "platform";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
version = "0.1.0"

[dependencies]
platform = { path = "../platform" }
)");
  writeFile(platform / "Zeno.toml", R"(
[package]
name = "platform"
version = "0.1.0"
kind = "library"
)");

  const PackageCheckResult result = checkPackage(app);
  expect(result.accepted(), "valid path dependency graph should be accepted");
  const PackageGraph &graph = *result.graph;
  expect(graph.rootPackage == "app" && graph.packages.size() == 2,
         "graph should contain root and path dependency");
  expect(graph.packages[0].dependencies.size() == 1,
         "root package should record one dependency edge");
  const PackageEdge &edge = graph.packages[0].dependencies.front();
  expect(edge.key == "platform" && edge.target.has_value() &&
             *edge.target == 1,
         "dependency edge should resolve to the platform node");
  expect(graph.packages[1].name == "platform" &&
             graph.packages[1].source == "path:../platform",
         "dependency node should preserve identity and relative source");
}

void testDependencyCycleIsRejected() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  const fs::path library = directory.path / "lib";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"

[dependencies]
lib = { path = "../lib" }
)");
  writeFile(library / "Zeno.toml", R"(
[package]
name = "lib"
kind = "library"

[dependencies]
app = { path = "../app" }
)");

  const PackageCheckResult result = checkPackage(app);
  expect(!result.accepted(), "dependency cycle must be rejected");
  const auto *cycle = findCode(result.diagnostics, "E1003");
  expect(cycle != nullptr && cycle->message.find("cycle") != std::string::npos,
         "cycle should report E1003 with a cycle message");
}

void testWorkspaceMembersExpansion() {
  TemporaryDirectory directory;
  const fs::path workspace = directory.path / "workspace";
  writeFile(workspace / "Zeno.toml", R"(
[workspace]
members = ["tools/*"]
)");
  writeFile(workspace / "tools" / "beta" / "Zeno.toml", R"(
[package]
name = "beta"
kind = "library"
)");
  writeFile(workspace / "tools" / "alpha" / "Zeno.toml", R"(
[package]
name = "alpha"
kind = "library"
)");

  const PackageCheckResult result = checkPackage(workspace);
  expect(result.accepted(), "workspace manifest should be accepted");
  const PackageGraph &graph = *result.graph;
  expect(graph.workspace && graph.packages.size() == 2,
         "workspace should expand both members");
  expect(graph.packages[0].name == "alpha" &&
             graph.packages[1].name == "beta",
         "workspace members should be ordered deterministically");
}

void testFrozenLockfileValidation() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
  const PackageCheckResult normal = checkPackage(app);
  expect(normal.accepted(),
         "package without lockfile should pass normal package-check");

  PackageCheckOptions frozen;
  frozen.frozen = true;
  const PackageCheckResult missing = checkPackage(app, frozen);
  expect(!missing.accepted() &&
             findCode(missing.diagnostics, "E1003") != nullptr,
         "frozen mode should reject a missing lockfile");

  writeFile(app / "Zeno.lock", R"(version = 1
root = "app"
compiler = "zeno-stage0 0.2.0+test"

[[package]]
name = "app"
version = "0.1.0"
source = "path:."
manifestHash = "sha256:manifest"
contentHash = "sha256:content"
trust = []
dependencies = []
)");
  const PackageCheckResult locked = checkPackage(app, frozen);
  expect(locked.accepted(),
         "frozen mode should accept a matching lockfile");
}

void testLockfileTrustAndAbsolutePath() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  const fs::path platform = directory.path / "platform";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
version = "0.1.0"

[dependencies]
platform = { path = "../platform" }

[trust]
dependencyTrust = false
)");
  writeFile(platform / "Zeno.toml", R"(
[package]
name = "platform"
version = "0.1.0"
kind = "library"
)");
  writeFile(app / "Zeno.lock", R"(version = 1
root = "app"
compiler = "zeno-stage0 0.2.0+test"

[[package]]
name = "app"
version = "0.1.0"
source = "path:."
manifestHash = "sha256:app-manifest"
contentHash = "sha256:app-content"
trust = []
dependencies = [
  { key = "platform", package = "platform" },
]

[[package]]
name = "platform"
version = "0.1.0"
source = "path:../platform"
manifestHash = "sha256:platform-manifest"
contentHash = "sha256:platform-content"
trust = ["ffi"]
dependencies = []
)");

  const PackageCheckResult result = checkPackage(app);
  expect(!result.accepted(), "denied dependency trust must be rejected");
  const auto *denied = findCode(result.diagnostics, "E0702", 22);
  expect(denied != nullptr &&
             denied->primarySpan.file == "Zeno.lock" &&
             denied->message.find("dependency trust capability ffi") !=
                 std::string::npos,
         "lockfile trust denial should be E0702 on the trust line");

  const LockfileParseResult parsed = parseLockfileText(
      R"(version = 1
root = "app"
compiler = "zeno-stage0 0.2.0+test"

[[package]]
name = "app"
version = "0.1.0"
source = "path:/Users/example/project"
manifestHash = "sha256:app-manifest"
contentHash = "sha256:app-content"
trust = []
dependencies = []
)",
      "Zeno.lock");
  expect(!parsed.accepted(),
         "absolute lockfile source path should be rejected");
  expect(findCode(parsed.diagnostics, "E1004", 8) != nullptr,
         "absolute lockfile source should be E1004 on the source line");
}

} // namespace

int main() {
  try {
    testPathDependencyGraph();
    testDependencyCycleIsRejected();
    testWorkspaceMembersExpansion();
    testFrozenLockfileValidation();
    testLockfileTrustAndAbsolutePath();
  } catch (const TestFailure &failure) {
    std::cerr << "package graph test failed: " << failure.what() << '\n';
    return 1;
  }
  return 0;
}
