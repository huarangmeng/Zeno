#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0 {

struct TextPosition {
  std::uint32_t byte = 0;
  std::uint32_t line = 1;
  std::uint32_t column = 1;

  auto operator<=>(const TextPosition &) const = default;
};

struct TextSpan {
  std::string file;
  TextPosition begin;
  TextPosition end;

  auto operator<=>(const TextSpan &) const = default;
};

struct DiagnosticLabel {
  TextSpan span;
  std::string message;
};

// Schema v1 diagnostic shared by manifest, package and CLI stages. `package` is
// an internal ordering key and is not serialized into JSON Lines.
struct Diagnostic {
  std::string severity = "error";
  std::string code;
  std::string message;
  std::string stage;
  std::string category;
  TextSpan primarySpan;
  std::vector<DiagnosticLabel> labels;
  std::vector<std::string> notes;
  std::vector<std::string> help;
  bool isStaged = false;
  std::string feature;
  std::string package;
};

[[nodiscard]] Diagnostic makeError(std::string code, std::string message,
                                   std::string stage, std::string category,
                                   TextSpan span, std::string package = {});

[[nodiscard]] std::string diagnosticToJson(const Diagnostic &diagnostic);
[[nodiscard]] std::string diagnosticToText(const Diagnostic &diagnostic);
void sortDiagnostics(std::vector<Diagnostic> &diagnostics);
[[nodiscard]] bool hasErrorDiagnostic(const std::vector<Diagnostic> &diagnostics);

namespace toml {

struct Value;
struct Field {
  std::string key;
  TextSpan keySpan;
  TextSpan span;
  std::shared_ptr<Value> value;
};

struct Value {
  enum class Kind : std::uint8_t {
    String,
    Integer,
    Boolean,
    Array,
    InlineTable,
  };

  Kind kind = Kind::String;
  std::string stringValue;
  std::int64_t integerValue = 0;
  bool booleanValue = false;
  std::vector<Value> array;
  std::vector<Field> inlineTable;
  TextSpan span;
};

struct Entry {
  std::string key;
  TextSpan keySpan;
  TextSpan span;
  Value value;
};

struct Table {
  std::string name;
  bool isArray = false;
  TextSpan headerSpan;
  TextSpan lastSpan;
  std::vector<Entry> entries;
};

struct Document {
  std::vector<Table> tables;
};

[[nodiscard]] Document parseToml(std::string_view text, std::string file,
                                 std::string stage,
                                 std::vector<Diagnostic> &diagnostics);

[[nodiscard]] const Entry *findEntry(const Table &table, std::string_view key);
[[nodiscard]] const Table *findTable(const Document &document,
                                     std::string_view name);
[[nodiscard]] std::vector<const Table *>
findArrayTables(const Document &document, std::string_view name);

} // namespace toml

[[nodiscard]] bool isLegalLowerCamelIdentifier(std::string_view value);
[[nodiscard]] bool isAbsoluteDependencyPath(std::string_view value);
[[nodiscard]] bool isExactDependencyVersion(std::string_view value);

enum class PackageKind : std::uint8_t { Application, Library };
enum class TargetProfile : std::uint8_t {
  Hosted,
  Freestanding,
  Kernel,
  Embedded,
};
enum class PanicStrategy : std::uint8_t { Abort, Trap, Handler, Unwind };
enum class PanicStack : std::uint8_t { None, Addresses, Symbols };
enum class OomStrategy : std::uint8_t { Abort, Trap, Handler, Panic };
enum class DependencySource : std::uint8_t { Builtin, Path, Git, Registry };

struct PackageMeta {
  std::string name;
  bool hasName = false;
  std::string version;
  bool hasVersion = false;
  PackageKind kind = PackageKind::Application;
  std::string entry = "main.main";
  bool entrySpecified = false;
};

struct DependencySpec {
  std::string key;
  DependencySource source = DependencySource::Builtin;
  std::string path;
  std::string gitUrl;
  std::string rev;
  std::string version;
  std::string registry;
  TextSpan span;
};

struct WorkspaceMember {
  std::string pattern;
  TextSpan span;
};

struct TargetConfig {
  std::string triple;
  bool tripleSpecified = false;
  TargetProfile profile = TargetProfile::Hosted;
  bool profileSpecified = false;
  bool profileValid = true;
  std::string cpu;
  std::vector<std::string> features;
};

struct AllocatorConfig {
  bool defaultEnabled = false;
  bool defaultSpecified = false;
  std::string symbol;
  bool hasSymbol = false;
};

struct PanicConfig {
  PanicStrategy strategy = PanicStrategy::Abort;
  bool strategySpecified = false;
  PanicStack stack = PanicStack::Symbols;
  bool stackSpecified = false;
  std::string handler;
  bool hasHandler = false;
};

struct OomConfig {
  OomStrategy strategy = OomStrategy::Abort;
  bool strategySpecified = false;
  std::string handler;
  bool hasHandler = false;
};

struct TrustConfig {
  bool ffi = false;
  bool rawMemory = false;
  bool hardware = false;
  bool inlineAsm = false;
  bool interrupts = false;
  bool threadSafety = false;
  bool dependencyTrust = false;
  bool requireReport = false;
  bool requireReportSpecified = false;
  std::vector<std::string> allowedPackages;
  bool allowedPackagesSpecified = false;
};

struct Manifest {
  bool hasPackageSection = false;
  bool hasWorkspaceSection = false;
  PackageMeta package;
  std::vector<DependencySpec> dependencies;
  std::vector<WorkspaceMember> workspaceMembers;
  TargetConfig target;
  AllocatorConfig allocator;
  PanicConfig panic;
  OomConfig oom;
  TrustConfig trust;
  std::string file;
};

struct ManifestParseResult {
  std::optional<Manifest> manifest;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return manifest.has_value() && diagnostics.empty();
  }
};

[[nodiscard]] ManifestParseResult parseManifestText(std::string_view text,
                                                     std::string file);
[[nodiscard]] ManifestParseResult parseManifestFile(
    const std::filesystem::path &path,
    std::string displayFile = {});

[[nodiscard]] std::string_view profileName(TargetProfile profile);
[[nodiscard]] std::string_view packageKindName(PackageKind kind);
[[nodiscard]] std::string_view panicStrategyName(PanicStrategy strategy);
[[nodiscard]] std::string_view oomStrategyName(OomStrategy strategy);

} // namespace zeno::stage0
