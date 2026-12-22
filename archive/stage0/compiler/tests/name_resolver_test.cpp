#include "../src/frontend_bridge.h"
#include "../src/manifest.h"
#include "../src/name_resolver.h"
#include "../src/package_graph.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

#ifndef ZENO_SOURCE_DIR
#define ZENO_SOURCE_DIR "."
#endif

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
           ("zeno-name-resolver-test-" + std::to_string(::getpid()) + "-" +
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
  expect(static_cast<bool>(output),
         "test fixture file should be writable: " + path.string());
}

std::string dumpDiagnostics(const std::vector<Diagnostic> &diagnostics) {
  std::ostringstream out;
  for (const auto &diagnostic : diagnostics)
    out << diagnosticToText(diagnostic) << "\n";
  if (diagnostics.empty())
    out << "<no diagnostics>\n";
  return out.str();
}

const Diagnostic *findDiagnostic(const std::vector<Diagnostic> &diagnostics,
                                 std::string_view code) {
  for (const auto &diagnostic : diagnostics) {
    if (diagnostic.code == code)
      return &diagnostic;
  }
  return nullptr;
}

void expectAccepted(const ResolvePackageResult &result,
                    std::string_view context) {
  if (!result.accepted()) {
    throw TestFailure(std::string(context) + " expected no errors:\n" +
                      dumpDiagnostics(result.diagnostics));
  }
}

fs::path repositoryRoot() { return fs::path(ZENO_SOURCE_DIR); }

fs::path builtinLibRoot() { return repositoryRoot() / "lib" / "zeno"; }

SourceCompileRequest makeSingleFileRequest(const fs::path &file) {
  SourceCompileRequest request;
  request.singleFile = true;
  request.inputPath = file;
  request.builtinLibRoot = builtinLibRoot();
  request.includeExamples = true;
  Manifest manifest;
  manifest.hasPackageSection = true;
  const std::string stem = file.stem().string();
  manifest.package.name =
      isLegalLowerCamelIdentifier(stem) ? stem : "app";
  manifest.package.hasName = true;
  manifest.package.kind = PackageKind::Application;
  manifest.target.profile = TargetProfile::Hosted;
  manifest.target.profileValid = true;
  manifest.file = file.generic_string();
  request.manifest = manifest;
  return request;
}

SourceCompileRequest makePackageRequest(const fs::path &root) {
  SourceCompileRequest request;
  request.singleFile = false;
  request.inputPath = root;
  request.builtinLibRoot = builtinLibRoot();
  const ManifestParseResult parsed =
      parseManifestFile(root / "Zeno.toml", "Zeno.toml");
  expect(parsed.accepted(), "test fixture manifest should parse");
  request.manifest = *parsed.manifest;
  return request;
}

std::optional<std::uint32_t> findModuleId(const ResolvedPackage &package,
                                          const std::string &path) {
  for (const auto &module : package.modules) {
    if (module.modulePath == path)
      return module.id;
  }
  return std::nullopt;
}

const ResolvedSymbol *findBuiltinRoleSymbol(const ResolvedPackage &package,
                                            semantic::HirBuiltinTypeRole role) {
  for (const auto &symbol : package.symbols) {
    if (symbol.builtinRole == role)
      return &symbol;
  }
  return nullptr;
}

void verifyResolvedInvariants(const ResolvedPackage &package) {
  expect(package.moduleScopes.size() == package.modules.size(),
         "moduleScopes must be indexed by module ID");
  for (std::size_t index = 0; index < package.modules.size(); ++index) {
    const LoadedModule &module = package.modules[index];
    expect(module.id == index, "module id must equal its vector index");
    for (const std::uint32_t imported : module.importedModules)
      expect(imported < package.modules.size(),
             "imported module id must be valid");
  }
  for (const auto &symbol : package.symbols) {
    expect(symbol.id < package.symbols.size(),
           "symbol id must be within symbols vector");
    expect(symbol.moduleId < package.modules.size(),
           "symbol module id must be valid");
  }
  for (const auto &impl : package.impls) {
    expect(impl.moduleId < package.modules.size(),
           "impl module id must be valid");
    expect(impl.itemIndex <
               package.modules[impl.moduleId].ast.items.size(),
           "impl item index must be valid");
    if (impl.targetSymbol != 0)
      expect(impl.targetSymbol < package.symbols.size(),
             "impl target symbol must be valid");
    if (impl.interfaceSymbol.has_value())
      expect(*impl.interfaceSymbol < package.symbols.size(),
             "impl interface symbol must be valid");
    for (const std::uint32_t method : impl.methods)
      expect(method < package.symbols.size(),
             "impl method symbol must be valid");
    for (const std::uint32_t associated : impl.associatedTypes)
      expect(associated < package.symbols.size(),
             "impl associated type symbol must be valid");
  }
}

void testRepositoryExamples() {
  const fs::path examplesDir = repositoryRoot() / "examples";
  std::vector<fs::path> files;
  for (const auto &entry : fs::directory_iterator(examplesDir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".zn")
      files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  expect(!files.empty(), "examples directory must contain .zn files");

  bool checkedHello = false;
  bool checkedRemovePrefix = false;
  bool checkedFileDestroy = false;
  for (const auto &file : files) {
    SourceCompileRequest request = makeSingleFileRequest(file);
    ResolvePackageResult result = loadAndResolvePackage(request);
    expectAccepted(result, "example " + file.filename().string());
    expect(result.package.has_value(), "example must produce a package");
    const ResolvedPackage &package = *result.package;
    verifyResolvedInvariants(package);

    const std::uint32_t rootModuleId =
        static_cast<std::uint32_t>(package.modules.size() - 1);
    expect(!package.modules.empty() &&
               package.modules[rootModuleId].packageName ==
                   request.manifest.package.name,
           "root module should be topologically last for single-file input");
    expect(!package.symbols.empty(), "symbols should be populated");
    expect(package.moduleScopes[rootModuleId].size() > 10,
           "prelude and local bindings should populate module scope");

    bool sawDestroy = false;
    for (const auto &impl : package.impls) {
      if (impl.moduleId == rootModuleId && impl.hasDestroy)
        sawDestroy = true;
    }

    if (file.filename() == "hello.zn") {
      checkedHello = true;
      expect(package.entryFunctionSymbol.has_value(),
             "hello.zn should resolve the main entry");
      expect(package.symbols[*package.entryFunctionSymbol].name == "main",
             "hello.zn entry symbol should be main");
    }
    if (file.filename() == "removePrefix.zn") {
      checkedRemovePrefix = true;
      expect(!package.entryFunctionSymbol.has_value(),
             "removePrefix.zn has no main entry");
      expect(std::find(package.exampleModules.begin(),
                       package.exampleModules.end(),
                       rootModuleId) != package.exampleModules.end(),
             "removePrefix.zn example module should be indexed");
    }
    if (file.filename() == "fileDestroy.zn") {
      checkedFileDestroy = true;
      expect(sawDestroy, "fileDestroy.zn should index destroy on its impl");
    }
  }
  expect(checkedHello, "examples/hello.zn should be tested");
  expect(checkedRemovePrefix, "examples/removePrefix.zn should be tested");
  expect(checkedFileDestroy, "examples/fileDestroy.zn should be tested");
}

void testBuiltinLibraryResolution() {
  for (const char *packageName : {"core", "alloc", "std"}) {
    SourceCompileRequest request =
        makePackageRequest(builtinLibRoot() / packageName);
    ResolvePackageResult result = loadAndResolvePackage(request);
    expectAccepted(result,
                   std::string("builtin package ") + packageName);
    expect(result.package.has_value(), "builtin package must resolve");
    const ResolvedPackage &package = *result.package;
    verifyResolvedInvariants(package);
    expect(!package.modules.empty(), "builtin modules should load");
    expect(package.entryFunctionSymbol == std::nullopt,
           "library packages have no application entry");

    expect(findModuleId(package, "core.slice").has_value(),
           "core.slice should load");
    expect(findModuleId(package, "core.hash").has_value(),
           "core.hash should load");
    expect(findModuleId(package, "core.traits").has_value(),
           "core.traits should load");
    expect(findModuleId(package, "alloc.vec").has_value(),
           "alloc.vec should load");
    expect(findModuleId(package, "alloc.string").has_value(),
           "alloc.string should load");
    expect(findModuleId(package, "alloc.map").has_value(),
           "alloc.map should load");
    expect(findModuleId(package, "alloc.set").has_value(),
           "alloc.set should load");
    expect(findModuleId(package, "alloc.box").has_value(),
           "alloc.box should load");
    expect(findModuleId(package, "alloc.shared").has_value(),
           "alloc.shared should load");
    expect(findModuleId(package, "std.path").has_value(),
           "std.path should load");
    expect(findModuleId(package, "std.fs").has_value(),
           "std.fs should load");
    expect(findModuleId(package, "std.task").has_value(),
           "std.task should load");

    expect(findBuiltinRoleSymbol(package,
                                 semantic::HirBuiltinTypeRole::Text) !=
               nullptr,
           "Text builtin role should be assigned");
    expect(findBuiltinRoleSymbol(package,
                                 semantic::HirBuiltinTypeRole::Option) !=
               nullptr,
           "Option builtin role should be assigned");
    expect(findBuiltinRoleSymbol(package,
                                 semantic::HirBuiltinTypeRole::Buffer) !=
               nullptr,
           "Buffer builtin role should be assigned");
    expect(findBuiltinRoleSymbol(
               package, semantic::HirBuiltinTypeRole::MutexGuard) !=
               nullptr,
           "MutexGuard builtin role should be assigned");

    bool sawTextImpl = false;
    bool sawCharImpl = false;
    bool sawIteratorImpl = false;
    bool sawTrustedImpl = false;
    for (const auto &impl : package.impls) {
      if (impl.trusted)
        sawTrustedImpl = true;
      if (impl.interfaceSymbol.has_value()) {
        const ResolvedSymbol &interface =
            package.symbols[*impl.interfaceSymbol];
        if (interface.name == "Iterator")
          sawIteratorImpl = true;
      }
      if (impl.methods.empty() || impl.targetSymbol == 0)
        continue;
      const ResolvedSymbol &target = package.symbols[impl.targetSymbol];
      if (target.name == "Text" && !impl.interfaceSymbol.has_value())
        sawTextImpl = true;
      if (target.name == "Char" && !impl.interfaceSymbol.has_value())
        sawCharImpl = true;
    }
    expect(sawTextImpl, "Text inherent impl should be indexed with methods");
    expect(sawCharImpl, "Char impl should resolve its primitive target");
    expect(sawIteratorImpl,
           "Iterator implementations should be indexed");
    expect(sawTrustedImpl, "trust impl should be marked trusted");
  }
}

void testImportCycleDiagnostics() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
kind = "library"
)");
  writeFile(app / "src" / "a.zn", R"(use app.b

pub fun aValue() -> I32 {
    return 1
}
)");
  writeFile(app / "src" / "b.zn", R"(use app.a

pub fun bValue() -> I32 {
    return 2
}
)");
  const ResolvePackageResult result =
      loadAndResolvePackage(makePackageRequest(app));
  expect(!result.accepted(), "import cycle must be rejected");
  const Diagnostic *cycle = findDiagnostic(result.diagnostics, "E0103");
  expect(cycle != nullptr, "import cycle should report E0103");
  expect(cycle->message.find("cycle") != std::string::npos,
         "cycle diagnostic should mention cycle");
  expect(cycle->labels.size() == 2,
         "cycle diagnostic should show every import edge");
  bool sawA = false;
  bool sawB = false;
  for (const auto &label : cycle->labels) {
    sawA |= label.span.file == "src/a.zn";
    sawB |= label.span.file == "src/b.zn";
  }
  expect(sawA && sawB,
         "cycle labels should point at both importing files");
}

void testPrivateVisibilityDiagnostics() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
  writeFile(app / "src" / "a.zn", R"(fun secret() -> I32 {
    return 1
}
)");
  writeFile(app / "src" / "main.zn", R"(use app.a.secret

fun main() {
    let value = secret()
}
)");
  const ResolvePackageResult result =
      loadAndResolvePackage(makePackageRequest(app));
  expect(!result.accepted(), "private item import must be rejected");
  const Diagnostic *error = findDiagnostic(result.diagnostics, "E0202");
  expect(error != nullptr, "private access should report E0202");
  expect(error->message.find("private") != std::string::npos,
         "visibility diagnostic should mention private");
  expect(error->message.find("secret") != std::string::npos,
         "visibility diagnostic should name the item");
  expect(error->primarySpan.file == "src/main.zn",
         "primary span should be in the importing file");
  expect(error->primarySpan.begin.line == 1 &&
             error->primarySpan.begin.column == 11 &&
             error->primarySpan.end.column == 17,
         "primary span should cover the imported private name 'secret'");
  expect(!error->labels.empty() &&
             error->labels.front().span.file == "src/a.zn",
         "diagnostic label should point at the private declaration");
  for (const auto &diagnostic : result.diagnostics) {
    expect(diagnostic.code != "E0201",
           "private import should not cascade into unresolved-name errors");
  }
}

void testPrivateQualifiedAccessDiagnostics() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
  writeFile(app / "src" / "a.zn", R"(fun secret() -> I32 {
    return 1
}
)");
  writeFile(app / "src" / "main.zn", R"(use app.a

fun main() {
    let value = a.secret()
}
)");
  const ResolvePackageResult result =
      loadAndResolvePackage(makePackageRequest(app));
  expect(!result.accepted(), "qualified private access must be rejected");
  const Diagnostic *error = findDiagnostic(result.diagnostics, "E0202");
  expect(error != nullptr,
         "qualified private access should report E0202");
  expect(error->primarySpan.file == "src/main.zn" &&
             error->primarySpan.begin.line == 4 &&
             error->primarySpan.begin.column == 19,
         "qualified access span should cover the member name");
}

void testPackageVisibilityRules() {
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
)");
  writeFile(library / "src" / "util.zn", R"(pkg fun internal() -> I32 {
    return 1
}

pub fun open() -> I32 {
    return 2
}
)");
  writeFile(app / "src" / "main.zn", R"(use lib.util.internal

fun main() {
    let value = internal()
}
)");
  const ResolvePackageResult denied =
      loadAndResolvePackage(makePackageRequest(app));
  expect(!denied.accepted(),
         "package visibility must not cross package boundaries");
  const Diagnostic *error = findDiagnostic(denied.diagnostics, "E0202");
  expect(error != nullptr,
         "cross-package pkg access should report E0202");
  expect(error->message.find("package visibility") != std::string::npos,
         "diagnostic should mention package visibility");

  writeFile(app / "src" / "main.zn", R"(use lib.util.open

fun main() {
    let value = open()
}
)");
  const ResolvePackageResult allowed =
      loadAndResolvePackage(makePackageRequest(app));
  expectAccepted(allowed, "public dependency import should be accepted");
}

void testPackageVisibilityWithinSamePackage() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
  writeFile(app / "src" / "a.zn", R"(pkg fun helper() -> I32 {
    return 1
}
)");
  writeFile(app / "src" / "main.zn", R"(use app.a.helper

fun main() {
    let value = helper()
}
)");
  const ResolvePackageResult result =
      loadAndResolvePackage(makePackageRequest(app));
  expectAccepted(result, "pkg visibility should work inside one package");
}

void testUnresolvedAndDuplicateDiagnostics() {
  {
    TemporaryDirectory directory;
    const fs::path app = directory.path / "app";
    writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
    writeFile(app / "src" / "a.zn", R"(pub fun exists() -> I32 {
    return 1
}
)");
    writeFile(app / "src" / "main.zn", R"(use app.a.missing

fun main() {
    let value = missingName
}
)");
    const ResolvePackageResult result =
        loadAndResolvePackage(makePackageRequest(app));
    expect(!result.accepted(), "unresolved names must be rejected");
    std::size_t unresolvedCount = 0;
    std::vector<const Diagnostic *> unresolved;
    for (const auto &diagnostic : result.diagnostics) {
      if (diagnostic.code == "E0201") {
        ++unresolvedCount;
        unresolved.push_back(&diagnostic);
      }
    }
    expect(unresolvedCount == 2,
           "expected one unresolved import and one unresolved name");
    const Diagnostic *importError = unresolved.front();
    expect(importError->primarySpan.file == "src/main.zn" &&
               importError->primarySpan.begin.line == 1 &&
               importError->primarySpan.begin.column == 11,
           "unresolved import span should point at 'missing'");
    expect(importError->message.find("missing") != std::string::npos,
           "unresolved import message should name 'missing'");
  }
  {
    TemporaryDirectory directory;
    const fs::path app = directory.path / "app";
    writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
    writeFile(app / "src" / "main.zn", R"(fun duplicate() -> I32 {
    return 1
}

fun duplicate() -> I32 {
    return 2
}

pub fun open() -> I32 {
    return 3
}
)");
    const ResolvePackageResult result =
        loadAndResolvePackage(makePackageRequest(app));
    expect(!result.accepted(), "duplicate declaration must be rejected");
    const Diagnostic *error = findDiagnostic(result.diagnostics, "E0203");
    expect(error != nullptr, "duplicate declaration should report E0203");
    expect(error->primarySpan.file == "src/main.zn" &&
               error->primarySpan.begin.line == 5,
           "duplicate declaration span should point at the second name");
    expect(!error->labels.empty(),
           "duplicate declaration should label the original declaration");
  }
  {
    TemporaryDirectory directory;
    const fs::path app = directory.path / "app";
    writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
    writeFile(app / "src" / "a.zn", R"(pub fun same() -> I32 {
    return 1
}
)");
    writeFile(app / "src" / "b.zn", R"(pub fun same() -> I32 {
    return 2
}
)");
    writeFile(app / "src" / "main.zn", R"(use app.a.same
use app.b.same

fun main() {
}
)");
    const ResolvePackageResult result =
        loadAndResolvePackage(makePackageRequest(app));
    expect(!result.accepted(), "conflicting imports must be rejected");
    const Diagnostic *error = findDiagnostic(result.diagnostics, "E0203");
    expect(error != nullptr, "conflicting imports should report E0203");
    expect(error->primarySpan.file == "src/main.zn" &&
               error->primarySpan.begin.line == 2,
           "conflicting import span should point at the second import");
  }
}

void testNestedModulePathsAndGroupImports() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
  writeFile(app / "src" / "ui" / "theme.zn", R"(pub copy enum ButtonState {
    Normal
    Pressed
}

pub copy struct ButtonStyle {
    pub background: U32
    pub radius: U16
}

pub fun styleFor(state: ButtonState) -> ButtonStyle {
    return ButtonStyle { background: 0, radius: 0 }
}
)");
  writeFile(app / "src" / "main.zn", R"(use app.ui.theme.{ButtonState, ButtonStyle, styleFor}

fun main() -> ButtonStyle {
    return styleFor(.Normal)
}
)");
  const ResolvePackageResult result =
      loadAndResolvePackage(makePackageRequest(app));
  expectAccepted(result, "nested module group import");
  expect(result.package.has_value(), "nested module package should resolve");
  const ResolvedPackage &package = *result.package;
  verifyResolvedInvariants(package);
  const auto theme = findModuleId(package, "app.ui.theme");
  const auto mainModule = findModuleId(package, "app.main");
  expect(theme.has_value() && mainModule.has_value(),
         "nested module paths should load");
  expect(std::find(package.modules[*mainModule].importedModules.begin(),
                   package.modules[*mainModule].importedModules.end(),
                   *theme) !=
             package.modules[*mainModule].importedModules.end(),
         "importedModules should record the nested module dependency");
  expect(*theme < *mainModule,
         "imported module should be topologically before its importer");
}

void testCaseMismatchAndEnumShorthandDiagnostics() {
  {
    TemporaryDirectory directory;
    const fs::path app = directory.path / "app";
    writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
    writeFile(app / "src" / "a.zn", R"(pub fun value() -> I32 {
    return 1
}
)");
    writeFile(app / "src" / "main.zn", R"(use app.A

fun main() {
}
)");
    const ResolvePackageResult result =
        loadAndResolvePackage(makePackageRequest(app));
    expect(!result.accepted(), "case-mismatched module must be rejected");
    const Diagnostic *error = findDiagnostic(result.diagnostics, "E0102");
    expect(error != nullptr,
           "case-mismatched module should report E0102");
    expect(error->message.find("case") != std::string::npos,
           "case mismatch diagnostic should mention case");
    expect(error->primarySpan.file == "src/main.zn" &&
               error->primarySpan.begin.line == 1 &&
               error->primarySpan.begin.column == 9,
           "case mismatch span should point at the wrong-case segment");
  }
  {
    TemporaryDirectory directory;
    const fs::path app = directory.path / "app";
    writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
    writeFile(app / "src" / "a.zn", R"(enum Hidden {
    Secret
}
)");
    writeFile(app / "src" / "main.zn", R"(fun main() {
    let value = .Secret
    let missing = .NotThere
}
)");
    const ResolvePackageResult result =
        loadAndResolvePackage(makePackageRequest(app));
    expect(!result.accepted(),
           "inaccessible and unknown enum members must be rejected");
    const Diagnostic *inaccessible =
        findDiagnostic(result.diagnostics, "E0202");
    expect(inaccessible != nullptr,
           "private enum member access should report E0202");
    expect(inaccessible->primarySpan.file == "src/main.zn" &&
               inaccessible->primarySpan.begin.line == 2,
           "private enum member span should point at the member");
    const Diagnostic *unknown = findDiagnostic(result.diagnostics, "E0201");
    expect(unknown != nullptr,
           "unknown enum member should report E0201");
    expect(unknown->message.find("NotThere") != std::string::npos,
           "unknown enum member message should name the member");
  }
}

void testPackageGraphLoadingAndImplIndex() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  const fs::path platform = directory.path / "platform";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"

[dependencies]
platform = { path = "../platform" }
)");
  writeFile(platform / "Zeno.toml", R"(
[package]
name = "platform"
kind = "library"
)");
  writeFile(platform / "src" / "math.zn", R"(pub fun add(a: I32, b: I32) -> I32 {
    return a + b
}
)");
  writeFile(app / "src" / "main.zn", R"(use platform.math.add

pub interface Greeter {
    fun greet(self) -> USize
}

pub struct Counter {
    pub count: USize
}

impl Counter {
    pub fun new() -> Counter {
        return Counter { count: 0 }
    }
}

impl Greeter for Counter {
    fun greet(self) -> USize {
        return self.count
    }
}

fun main() -> I32 {
    return add(1, 2)
}
)");
  PackageCheckOptions options;
  options.checkLock = false;
  const PackageCheckResult checked = checkPackage(app, options);
  expect(checked.accepted(), "fixture package graph should be accepted");

  SourceCompileRequest request = makePackageRequest(app);
  request.packageGraph = *checked.graph;
  const ResolvePackageResult result = loadAndResolvePackage(request);
  expectAccepted(result, "package graph load");
  expect(result.package.has_value(), "package graph should resolve");
  const ResolvedPackage &package = *result.package;
  verifyResolvedInvariants(package);

  const auto platformModule = findModuleId(package, "platform.math");
  const auto rootModule = findModuleId(package, "app.main");
  const auto builtinModule = findModuleId(package, "core.slice");
  expect(platformModule.has_value() && rootModule.has_value() &&
             builtinModule.has_value(),
         "builtin, dependency and root modules should all load");
  expect(*builtinModule < *platformModule &&
             *platformModule < *rootModule,
         "modules should be topologically ordered builtins -> "
         "dependencies -> root");

  bool sawCounterImpl = false;
  bool sawGreeterImpl = false;
  for (const auto &impl : package.impls) {
    if (impl.moduleId != *rootModule)
      continue;
    if (impl.targetSymbol == 0)
      continue;
    const ResolvedSymbol &target = package.symbols[impl.targetSymbol];
    if (target.name != "Counter")
      continue;
    if (!impl.interfaceSymbol.has_value()) {
      sawCounterImpl = true;
      expect(impl.methods.size() == 1 &&
                 package.symbols[impl.methods.front()].name == "new",
             "inherent Counter impl should index new()");
    } else {
      const ResolvedSymbol &interface =
          package.symbols[*impl.interfaceSymbol];
      if (interface.name == "Greeter") {
        sawGreeterImpl = true;
        expect(impl.methods.size() == 1 &&
                   package.symbols[impl.methods.front()].name == "greet",
               "trait impl should index greet()");
        expect(package.symbols[impl.methods.front()].visibility ==
                   frontend::Visibility::Public,
               "interface implementation method inherits interface "
               "visibility");
      }
    }
  }
  expect(sawCounterImpl, "inherent impl should be indexed");
  expect(sawGreeterImpl, "trait impl should be indexed");
  expect(package.entryFunctionSymbol.has_value() &&
             package.symbols[*package.entryFunctionSymbol].name == "main",
         "package entry main should resolve");
}

void testCrossModuleConstAndForwardTypeResolution() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  const fs::path platform = directory.path / "platform";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"

[dependencies]
platform = { path = "../platform" }
)");
  writeFile(platform / "Zeno.toml", R"(
[package]
name = "platform"
kind = "library"
)");
  writeFile(platform / "src" / "types.zn", R"(pub const defaultKind: Kind = Kind.Alpha

pub enum Kind {
    Alpha
    Beta
}

pub struct BoxedLater {
    pub kind: Kind
}

pub fun defaultBoxed() -> BoxedLater {
    return BoxedLater { kind: defaultKind }
}
)");
  writeFile(app / "src" / "main.zn", R"(use platform.types.{Kind, BoxedLater, defaultKind, defaultBoxed}

fun probe() -> BoxedLater {
    let kind: Kind = defaultKind
    return defaultBoxed()
}

fun main() -> I32 {
    return 0
}
)");
  PackageCheckOptions options;
  options.checkLock = false;
  const PackageCheckResult checked = checkPackage(app, options);
  expect(checked.accepted(), "cross-module const fixture should be accepted");

  SourceCompileRequest request = makePackageRequest(app);
  request.packageGraph = *checked.graph;
  const ResolvePackageResult result = loadAndResolvePackage(request);
  expectAccepted(result, "cross-module const resolution");
  expect(result.package.has_value(), "cross-module const fixture resolves");
  const ResolvedPackage &package = *result.package;
  verifyResolvedInvariants(package);

  const auto rootModule = findModuleId(package, "app.main");
  const auto platformModule = findModuleId(package, "platform.types");
  expect(rootModule.has_value() && platformModule.has_value(),
         "root and dependency modules should load");

  auto scopeContains = [&](std::uint32_t moduleId,
                           const std::string &name) {
    for (const auto &binding : package.moduleScopes[moduleId])
      if (binding.localName == name)
        return true;
    return false;
  };
  for (const char *name : {"Kind", "BoxedLater", "defaultKind",
                           "defaultBoxed"}) {
    expect(scopeContains(*rootModule, name),
           std::string("root scope should bind imported name ") + name);
  }

  bool sawConst = false;
  bool sawForwardEnum = false;
  bool sawForwardStruct = false;
  for (const auto &symbol : package.symbols) {
    if (symbol.moduleId != *platformModule)
      continue;
    if (symbol.name == "defaultKind" &&
        symbol.kind == ResolvedSymbolKind::Constant)
      sawConst = true;
    if (symbol.name == "Kind" && symbol.kind == ResolvedSymbolKind::Enum)
      sawForwardEnum = true;
    if (symbol.name == "BoxedLater" &&
        symbol.kind == ResolvedSymbolKind::Record)
      sawForwardStruct = true;
  }
  expect(sawConst, "cross-module pub const should resolve");
  expect(sawForwardEnum && sawForwardStruct,
         "forward-declared enum/struct types should resolve in module scope");
}

void testInvalidModuleSegmentNamingDiagnostics() {
  TemporaryDirectory directory;
  const fs::path app = directory.path / "app";
  writeFile(app / "Zeno.toml", R"(
[package]
name = "app"
)");
  writeFile(app / "src" / "main.zn", R"(fun main() {
}
)");
  writeFile(app / "src" / "bad_mod.zn", R"(pub fun f() -> I32 {
    return 1
}
)");
  writeFile(app / "src" / "bad_dir" / "ok.zn", R"(pub fun g() -> I32 {
    return 2
}
)");
  const ResolvePackageResult result =
      loadAndResolvePackage(makePackageRequest(app));
  expect(!result.accepted(),
         "snake_case module filenames and directories must be rejected");
  bool sawBadMod = false;
  bool sawBadDir = false;
  for (const auto &diagnostic : result.diagnostics) {
    if (diagnostic.code == "E0102" &&
        diagnostic.message.find("bad_mod") != std::string::npos) {
      sawBadMod = true;
    }
    if (diagnostic.code == "E0102" &&
        diagnostic.message.find("bad_dir") != std::string::npos) {
      sawBadDir = true;
    }
  }
  expect(sawBadMod, "bad_mod.zn should emit E0102 naming diagnostic");
  expect(sawBadDir, "bad_dir/ok.zn should emit E0102 naming diagnostic");
}

} // namespace

int main() {
  try {
    testRepositoryExamples();
    testBuiltinLibraryResolution();
    testImportCycleDiagnostics();
    testPrivateVisibilityDiagnostics();
    testPrivateQualifiedAccessDiagnostics();
    testPackageVisibilityRules();
    testPackageVisibilityWithinSamePackage();
    testUnresolvedAndDuplicateDiagnostics();
    testNestedModulePathsAndGroupImports();
    testCaseMismatchAndEnumShorthandDiagnostics();
    testPackageGraphLoadingAndImplIndex();
    testCrossModuleConstAndForwardTypeResolution();
    testInvalidModuleSegmentNamingDiagnostics();
    std::cout << "name resolver tests passed\n";
    return 0;
  } catch (const TestFailure &failure) {
    std::cerr << "test failure: " << failure.what() << "\n";
    return 1;
  } catch (const std::exception &error) {
    std::cerr << "unexpected exception: " << error.what() << "\n";
    return 1;
  }
}
