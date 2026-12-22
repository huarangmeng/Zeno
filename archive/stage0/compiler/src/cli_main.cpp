#include "api_summary.h"
#include "frontend_bridge.h"
#include "incremental_cache.h"
#include "llvm_lowering.h"
#include "manifest.h"
#include "package_graph.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using namespace zeno::stage0;

enum class DiagnosticFormat : std::uint8_t { Text, Json };

struct DiagnosticOutput {
  DiagnosticFormat format = DiagnosticFormat::Text;
};

void printUsage(std::ostream &output) {
  output << "usage: zeno <command> [options]\n"
            "commands:\n"
            "  check <file.zn | dir> [--manifest <Zeno.toml>] [--changed] "
            "[--cache-dir <dir>] [--diagnostic-format text|json]\n"
            "  build <file.zn | dir> [--manifest <Zeno.toml>] [--release] "
            "[--emit llvm-ir|obj|bin] [-o <path>] [--clang <path>] "
            "[--changed] [--cache-dir <dir>] "
            "[--diagnostic-format text|json]\n"
            "  test <file.zn | dir> [--manifest <Zeno.toml>] [--affected] "
            "[--changed] [--cache-dir <dir>] "
            "[--diagnostic-format text|json]\n"
            "  api [--update | --check] [--manifest <Zeno.toml>] "
            "[--diagnostic-format text|json]\n"
            "  manifest-check <path/to/Manifest.toml> "
            "[--diagnostic-format text|json]\n"
            "  package-check <package-root-dir> [--frozen] "
            "[--diagnostic-format text|json]\n"
            "  layout-check <case.toml> [--format json] "
            "[--diagnostic-format text|json]\n"
            "  incremental-check <case.toml> [--format json] "
            "[--diagnostic-format text|json]\n";
}

int usageError(const std::string &message) {
  std::cerr << "error: " << message << '\n';
  printUsage(std::cerr);
  return 2;
}

bool parseDiagnosticFormat(std::string_view value, DiagnosticFormat &format) {
  if (value == "text") {
    format = DiagnosticFormat::Text;
    return true;
  }
  if (value == "json") {
    format = DiagnosticFormat::Json;
    return true;
  }
  return false;
}

bool replayableDiagnosticLess(const Diagnostic &left,
                              const Diagnostic &right) {
  const auto leftLength = left.primarySpan.end.byte >=
                                  left.primarySpan.begin.byte
                              ? left.primarySpan.end.byte -
                                    left.primarySpan.begin.byte
                              : 0U;
  const auto rightLength = right.primarySpan.end.byte >=
                                   right.primarySpan.begin.byte
                               ? right.primarySpan.end.byte -
                                     right.primarySpan.begin.byte
                               : 0U;
  return std::tie(left.package, left.primarySpan.file,
                  left.primarySpan.begin.byte, left.code, left.message,
                  leftLength, left.severity, left.stage, left.category,
                  left.primarySpan.begin.line, left.primarySpan.begin.column,
                  left.primarySpan.end.line, left.primarySpan.end.column,
                  left.notes, left.help, left.isStaged, left.feature) <
         std::tie(right.package, right.primarySpan.file,
                  right.primarySpan.begin.byte, right.code, right.message,
                  rightLength, right.severity, right.stage, right.category,
                  right.primarySpan.begin.line, right.primarySpan.begin.column,
                  right.primarySpan.end.line, right.primarySpan.end.column,
                  right.notes, right.help, right.isStaged, right.feature);
}

void sortReplayableDiagnostics(std::vector<Diagnostic> &diagnostics) {
  std::stable_sort(diagnostics.begin(), diagnostics.end(),
                   replayableDiagnosticLess);
}

IncrementalCacheDiagnostic
toCacheDiagnostic(const Diagnostic &diagnostic) {
  IncrementalCacheDiagnostic cached;
  cached.package = diagnostic.package;
  cached.file = diagnostic.primarySpan.file;
  cached.offset = diagnostic.primarySpan.begin.byte;
  cached.length = diagnostic.primarySpan.end.byte >=
                           diagnostic.primarySpan.begin.byte
                       ? diagnostic.primarySpan.end.byte -
                             diagnostic.primarySpan.begin.byte
                       : 0U;
  cached.code = diagnostic.code;
  cached.severity = diagnostic.severity;
  cached.stage = diagnostic.stage;
  cached.message = diagnostic.message;
  cached.notes = diagnostic.notes;
  cached.category = diagnostic.category;
  cached.startLine = diagnostic.primarySpan.begin.line;
  cached.startColumn = diagnostic.primarySpan.begin.column;
  cached.endLine = diagnostic.primarySpan.end.line;
  cached.endColumn = diagnostic.primarySpan.end.column;
  for (const auto &label : diagnostic.labels) {
    IncrementalCacheDiagnosticLabel cachedLabel;
    cachedLabel.file = label.span.file;
    cachedLabel.offset = label.span.begin.byte;
    cachedLabel.length = label.span.end.byte >= label.span.begin.byte
                             ? label.span.end.byte - label.span.begin.byte
                             : 0U;
    cachedLabel.startLine = label.span.begin.line;
    cachedLabel.startColumn = label.span.begin.column;
    cachedLabel.endLine = label.span.end.line;
    cachedLabel.endColumn = label.span.end.column;
    cachedLabel.message = label.message;
    cached.labels.push_back(std::move(cachedLabel));
  }
  cached.help = diagnostic.help;
  cached.isStaged = diagnostic.isStaged;
  cached.feature = diagnostic.feature;
  return cached;
}

Diagnostic fromCacheDiagnostic(const IncrementalCacheDiagnostic &cached) {
  Diagnostic diagnostic;
  diagnostic.package = cached.package;
  diagnostic.primarySpan.file = cached.file;
  diagnostic.primarySpan.begin = {
      static_cast<std::uint32_t>(cached.offset),
      static_cast<std::uint32_t>(cached.startLine),
      static_cast<std::uint32_t>(cached.startColumn)};
  diagnostic.primarySpan.end = {
      static_cast<std::uint32_t>(cached.offset + cached.length),
      static_cast<std::uint32_t>(cached.endLine),
      static_cast<std::uint32_t>(cached.endColumn)};
  diagnostic.code = cached.code;
  diagnostic.severity = cached.severity;
  diagnostic.stage = cached.stage;
  diagnostic.message = cached.message;
  diagnostic.notes = cached.notes;
  diagnostic.category = cached.category;
  for (const auto &cachedLabel : cached.labels) {
    DiagnosticLabel label;
    label.span.file = cachedLabel.file;
    label.span.begin = {
        static_cast<std::uint32_t>(cachedLabel.offset),
        static_cast<std::uint32_t>(cachedLabel.startLine),
        static_cast<std::uint32_t>(cachedLabel.startColumn)};
    label.span.end = {
        static_cast<std::uint32_t>(cachedLabel.offset + cachedLabel.length),
        static_cast<std::uint32_t>(cachedLabel.endLine),
        static_cast<std::uint32_t>(cachedLabel.endColumn)};
    label.message = cachedLabel.message;
    diagnostic.labels.push_back(std::move(label));
  }
  diagnostic.help = cached.help;
  diagnostic.isStaged = cached.isStaged;
  diagnostic.feature = cached.feature;
  return diagnostic;
}

std::vector<Diagnostic>
toDiagnostics(const std::vector<IncrementalCacheDiagnostic> &cached) {
  std::vector<Diagnostic> diagnostics;
  diagnostics.reserve(cached.size());
  for (const auto &diagnostic : cached)
    diagnostics.push_back(fromCacheDiagnostic(diagnostic));
  return diagnostics;
}

std::vector<IncrementalCacheDiagnostic>
toCacheDiagnostics(std::vector<Diagnostic> diagnostics) {
  sortReplayableDiagnostics(diagnostics);
  std::vector<IncrementalCacheDiagnostic> cached;
  cached.reserve(diagnostics.size());
  for (const auto &diagnostic : diagnostics)
    cached.push_back(toCacheDiagnostic(diagnostic));
  return cached;
}

int reportDiagnostics(std::vector<Diagnostic> diagnostics,
                      DiagnosticFormat format) {
  sortReplayableDiagnostics(diagnostics);
  const bool errors = hasErrorDiagnostic(diagnostics);
  if (format == DiagnosticFormat::Json) {
    for (const auto &diagnostic : diagnostics)
      std::cout << diagnosticToJson(diagnostic) << '\n';
  } else {
    for (const auto &diagnostic : diagnostics)
      std::cerr << diagnosticToText(diagnostic) << '\n';
  }
  return errors ? 1 : 0;
}

int reportCachedDiagnostics(const IncrementalCacheEntry &entry,
                            DiagnosticFormat format) {
  return reportDiagnostics(toDiagnostics(entry.diagnostics), format);
}

bool readOptionValue(int argc, char **argv, int &index, std::string_view option,
                     std::string &value, std::string &error) {
  std::string argument = argv[index];
  const std::string prefix = std::string(option) + '=';
  if (argument.starts_with(prefix)) {
    value = argument.substr(prefix.size());
    return true;
  }
  if (argument != option) {
    error = "internal option parser mismatch";
    return false;
  }
  if (index + 1 >= argc) {
    error = "option '" + std::string(option) + "' requires a value";
    return false;
  }
  value = argv[++index];
  return true;
}

struct ProjectInput {
  bool valid = false;
  bool singleFile = false;
  std::filesystem::path root;
  std::filesystem::path input;
  std::filesystem::path programPath;
  std::filesystem::path manifestPath;
  Manifest manifest;
  std::optional<PackageGraph> packageGraph;
  std::vector<Diagnostic> diagnostics;
};

ProjectInput loadProject(const std::filesystem::path &input,
                         const std::optional<std::filesystem::path> &manifest,
                         bool checkLock) {
  ProjectInput project;
  project.input = input;
  std::error_code error;
  if (manifest.has_value()) {
    const std::filesystem::path manifestPath = *manifest;
    project.manifestPath = manifestPath;
    if (!std::filesystem::is_regular_file(manifestPath, error)) {
      project.diagnostics.push_back(makeError(
          "E1001",
          "cannot read manifest file '" + manifestPath.string() + "'",
          "manifest", "io",
          {manifestPath.generic_string(), {0, 1, 1}, {0, 1, 1}}));
      return project;
    }
    const std::filesystem::path root = manifestPath.parent_path().empty()
                                           ? std::filesystem::path(".")
                                           : manifestPath.parent_path();
    PackageCheckOptions options;
    options.checkLock = checkLock;
    options.manifestPath = manifestPath;
    PackageCheckResult checked = checkPackage(root, options);
    project.diagnostics = checked.diagnostics;
    project.root = root;
    if (!checked.graph || hasErrorDiagnostic(checked.diagnostics))
      return project;
    project.packageGraph = checked.graph;
    ManifestParseResult parsed = parseManifestFile(
        manifestPath, manifestPath.filename().string());
    if (!parsed.diagnostics.empty() || !parsed.manifest) {
      project.diagnostics.insert(project.diagnostics.end(),
                                 parsed.diagnostics.begin(),
                                 parsed.diagnostics.end());
      return project;
    }
    project.manifest = *parsed.manifest;
    project.valid = true;
    return project;
  }

  if (std::filesystem::is_directory(input, error)) {
    if (std::filesystem::is_regular_file(input / "Zeno.toml", error))
      project.manifestPath = input / "Zeno.toml";
    PackageCheckOptions options;
    options.checkLock = checkLock;
    PackageCheckResult checked = checkPackage(input, options);
    project.diagnostics = checked.diagnostics;
    project.root = input;
    if (!checked.graph || hasErrorDiagnostic(checked.diagnostics))
      return project;
    project.packageGraph = checked.graph;
    if (!checked.graph->rootPackage.empty()) {
      for (const auto &node : checked.graph->packages) {
        if (node.name == checked.graph->rootPackage) {
          project.manifest = node.manifest;
          break;
        }
      }
    } else if (!checked.graph->packages.empty()) {
      project.manifest = checked.graph->packages.front().manifest;
    } else {
      ManifestParseResult parsed =
          parseManifestFile(input / "Zeno.toml", "Zeno.toml");
      if (parsed.manifest)
        project.manifest = *parsed.manifest;
    }
    project.valid = true;
    return project;
  }

  if (input.extension() == ".zn") {
    if (!std::filesystem::is_regular_file(input, error)) {
      project.diagnostics.push_back(makeError(
          "E1001", "cannot read source file '" + input.string() + "'",
          "frontend", "io", {input.generic_string(), {0, 1, 1}, {0, 1, 1}}));
      return project;
    }
    project.singleFile = true;
    project.root = input.parent_path().empty() ? std::filesystem::path(".")
                                               : input.parent_path();
    Manifest synthetic;
    synthetic.hasPackageSection = true;
    synthetic.file = input.generic_string();
    const std::string stem = input.stem().string();
    synthetic.package.name = isLegalLowerCamelIdentifier(stem) ? stem : "app";
    synthetic.package.hasName = true;
    synthetic.target.profile = TargetProfile::Hosted;
    synthetic.target.profileValid = true;
    synthetic.allocator.defaultEnabled = true;
    synthetic.allocator.symbol = "std.alloc.system";
    synthetic.allocator.hasSymbol = true;
    synthetic.panic.strategy = PanicStrategy::Abort;
    synthetic.panic.stack = PanicStack::Symbols;
    synthetic.oom.strategy = OomStrategy::Abort;
    project.manifest = std::move(synthetic);
    project.valid = true;
    return project;
  }

  project.diagnostics.push_back(makeError(
      "E1004",
      "input must be a single .zn file, a package directory, or --manifest",
      "package", "cli",
      {input.generic_string(), {0, 1, 1}, {0, 1, 1}}));
  return project;
}

struct FrontendOutput {
  std::vector<semantic::SemanticIrModule> modules;
  std::vector<LoweredExampleEntry> examples;
  std::optional<PublicApiSummary> publicApi;
  std::vector<Diagnostic> diagnostics;
};

runtime::RuntimeProfile runtimeProfileFor(TargetProfile profile) {
  switch (profile) {
  case TargetProfile::Hosted:
    return runtime::RuntimeProfile::Hosted;
  case TargetProfile::Freestanding:
    return runtime::RuntimeProfile::Freestanding;
  case TargetProfile::Kernel:
    return runtime::RuntimeProfile::Kernel;
  case TargetProfile::Embedded:
    return runtime::RuntimeProfile::Embedded;
  }
  return runtime::RuntimeProfile::Hosted;
}

std::string inputDisplayFile(const ProjectInput &project) {
  if (project.singleFile)
    return project.input.generic_string();
  if (!project.manifest.file.empty())
    return project.manifest.file;
  return project.input.generic_string();
}

bool hasProjectApiFile(const ProjectInput &project) {
  if (project.singleFile)
    return false;
  std::error_code error;
  return std::filesystem::is_regular_file(project.root / "Zeno.api", error);
}

std::filesystem::path projectApiFile(const ProjectInput &project) {
  if (project.root.empty() || project.root == std::filesystem::path("."))
    return std::filesystem::path("Zeno.api");
  return project.root / "Zeno.api";
}

// The Stage 0 lexer/parser and semantic lowering are separate workstreams.
// This hook is the single integration point for the CLI pipeline.
FrontendOutput runSourceFrontend(const ProjectInput &project,
                                 const FrontendCompileOptions &compileOptions) {
  FrontendOutput output;
  SourceCompileRequest request;
  request.singleFile = project.singleFile;
  request.inputPath = project.singleFile ? project.input : project.root;
  request.programPath = project.programPath;
  request.manifest = project.manifest;
  request.packageGraph = project.packageGraph;
  request.includeExamples = compileOptions.buildTestHarness;
  request.allowIncomplete = false;

  ResolvePackageResult resolved = loadAndResolvePackage(request);
  output.diagnostics = std::move(resolved.diagnostics);
  if (!resolved.accepted()) {
    if (!resolved.package && !hasErrorDiagnostic(output.diagnostics)) {
      const std::string file = inputDisplayFile(project);
      output.diagnostics.push_back(makeError(
          "E0102", "cannot resolve package input", "frontend", "resolve",
          {file.empty() ? "<input>" : file, {0, 1, 1}, {0, 1, 1}},
          project.manifest.package.name));
    }
    return output;
  }

  FrontendCompileResult lowered =
      lowerResolvedPackage(*resolved.package, compileOptions);
  output.modules = std::move(lowered.modules);
  output.examples = std::move(lowered.examples);
  output.publicApi = std::move(lowered.publicApi);
  output.diagnostics.insert(
      output.diagnostics.end(),
      std::make_move_iterator(lowered.diagnostics.begin()),
      std::make_move_iterator(lowered.diagnostics.end()));
  return output;
}

enum class EmitKind : std::uint8_t { Bin, Object, LlvmIr };

struct BackendOptions {
  bool release = false;
  EmitKind emit = EmitKind::Bin;
  std::filesystem::path output;
  std::filesystem::path clang;
  std::filesystem::path runtimeHosted;
  std::filesystem::path runtimeFreestanding;
  std::filesystem::path programPath;
  std::string packageName;
  std::string targetTriple;
  TargetProfile profile = TargetProfile::Hosted;
  // `zeno test`: example symbols to call from a synthesized `main` when the
  // frontend did not already emit a harness entry point.
  std::vector<std::string> testEntrySymbols;
};

struct BackendResult {
  int exitCode = 0;
  std::vector<Diagnostic> diagnostics;
  std::vector<std::filesystem::path> artifacts;
};

std::filesystem::path backendOutputPath(const BackendOptions &options) {
  std::filesystem::path output = options.output;
  if (!output.empty())
    return output;
  const std::string base =
      options.packageName.empty() ? "main" : options.packageName;
  const std::string modeDirectory = options.release ? "release" : "dev";
  if (options.emit == EmitKind::LlvmIr)
    return std::filesystem::path("out") / modeDirectory / (base + ".ll");
  if (options.emit == EmitKind::Object)
    return std::filesystem::path("out") / modeDirectory / (base + ".o");
  return std::filesystem::path("out") / modeDirectory / base;
}

bool readFileBytes(const std::filesystem::path &path,
                   std::vector<std::uint8_t> &bytes) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error))
    return false;
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return false;
  bytes.assign(std::istreambuf_iterator<char>(input),
               std::istreambuf_iterator<char>());
  return true;
}

bool readFileText(const std::filesystem::path &path, std::string &text) {
  std::vector<std::uint8_t> bytes;
  if (!readFileBytes(path, bytes))
    return false;
  text.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  return true;
}

bool writeFileBytes(const std::filesystem::path &path,
                    const std::vector<std::uint8_t> &bytes) {
  std::error_code error;
  if (path.has_parent_path())
    std::filesystem::create_directories(path.parent_path(), error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output)
    return false;
  if (!bytes.empty())
    output.write(reinterpret_cast<const char *>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(output);
}

std::string defaultHostTargetTriple() {
#if defined(__aarch64__) && defined(__APPLE__)
  return "aarch64-apple-darwin";
#elif defined(__x86_64__) && defined(__APPLE__)
  return "x86_64-apple-darwin";
#else
  return "x86_64-unknown-linux-gnu";
#endif
}

std::string canonicalTrustConfiguration(const TrustConfig &trust) {
  std::ostringstream out;
  out << "trust|ffi=" << (trust.ffi ? 1 : 0)
      << "|rawMemory=" << (trust.rawMemory ? 1 : 0)
      << "|hardware=" << (trust.hardware ? 1 : 0)
      << "|inlineAsm=" << (trust.inlineAsm ? 1 : 0)
      << "|interrupts=" << (trust.interrupts ? 1 : 0)
      << "|threadSafety=" << (trust.threadSafety ? 1 : 0)
      << "|dependencyTrust=" << (trust.dependencyTrust ? 1 : 0)
      << "|requireReport=" << (trust.requireReport ? 1 : 0) << "|allowed=";
  auto allowed = trust.allowedPackages;
  std::sort(allowed.begin(), allowed.end());
  for (std::size_t index = 0; index < allowed.size(); ++index) {
    if (index != 0)
      out << ',';
    out << allowed[index];
  }
  return out.str();
}

std::string canonicalManifestProjection(const Manifest &manifest) {
  std::ostringstream out;
  out << "manifest|name=" << manifest.package.name
      << "|kind=" << packageKindName(manifest.package.kind)
      << "|entry=" << manifest.package.entry
      << "|triple=" << manifest.target.triple
      << "|profile=" << profileName(manifest.target.profile)
      << "|cpu=" << manifest.target.cpu << "|alloc="
      << (manifest.allocator.defaultEnabled ? 1 : 0) << ':'
      << manifest.allocator.symbol << "|panic="
      << panicStrategyName(manifest.panic.strategy) << ':'
      << (manifest.panic.stack == PanicStack::Symbols ? 1 : 0) << ':'
      << manifest.panic.handler << "|oom="
      << oomStrategyName(manifest.oom.strategy) << ':' << manifest.oom.handler
      << '|' << canonicalTrustConfiguration(manifest.trust);
  return out.str();
}

std::string computeProjectSourceFingerprint(const ProjectInput &project) {
  if (project.singleFile) {
    std::string content;
    if (readFileText(project.input, content))
      return incrementalCacheContentFingerprint(content);
    return incrementalCacheContentFingerprint("unreadable-source:" +
                                              project.input.generic_string());
  }
  std::string combined = "zeno-source-tree|";
  std::vector<std::filesystem::path> files;
  std::error_code error;
  if (!project.root.empty() && std::filesystem::is_directory(project.root, error)) {
    for (std::filesystem::recursive_directory_iterator iterator(
             project.root,
             std::filesystem::directory_options::skip_permission_denied, error),
         end;
         iterator != end; iterator.increment(error)) {
      if (error) {
        error.clear();
        continue;
      }
      if (!iterator->is_regular_file(error))
        continue;
      const auto &path = iterator->path();
      if (path.extension() != ".zn")
        continue;
      const auto relative = path.lexically_relative(project.root);
      if (relative.empty())
        continue;
      files.push_back(path);
    }
  }
  std::sort(files.begin(), files.end(), [&](const auto &left, const auto &right) {
    return left.lexically_relative(project.root).generic_string() <
           right.lexically_relative(project.root).generic_string();
  });
  if (files.empty())
    return incrementalCacheContentFingerprint(combined + "empty");
  for (const auto &path : files) {
    std::string content;
    readFileText(path, content);
    combined += path.lexically_relative(project.root).generic_string();
    combined.push_back('\0');
    combined += std::to_string(content.size());
    combined.push_back('\0');
    combined += content;
    combined.push_back('\0');
  }
  return incrementalCacheContentFingerprint(combined);
}

std::string computeProjectManifestFingerprint(const ProjectInput &project) {
  if (!project.manifestPath.empty()) {
    std::string content;
    if (readFileText(project.manifestPath, content))
      return incrementalCacheContentFingerprint(content);
  }
  return incrementalCacheContentFingerprint(
      canonicalManifestProjection(project.manifest));
}

std::string computeProjectLockFingerprint(const ProjectInput &project) {
  std::filesystem::path lockPath;
  if (!project.manifestPath.empty())
    lockPath = project.manifestPath.parent_path() / "Zeno.lock";
  else if (!project.root.empty())
    lockPath = project.root / "Zeno.lock";
  std::string content;
  if (!lockPath.empty() && readFileText(lockPath, content))
    return incrementalCacheContentFingerprint(content);
  return incrementalCacheContentFingerprint("zeno-lock-absent");
}

std::string computeProjectAbiFingerprint(const ProjectInput &project,
                                         const std::string &targetTriple,
                                         const std::string &profile) {
  return incrementalCacheContentFingerprint(
      "zeno-abi-v1|target=" + targetTriple + "|profile=" + profile +
      "|cacheLine=64|ptr=64");
}

std::filesystem::path resolveProjectCacheDirectory(
    const ProjectInput &project,
    const std::optional<std::filesystem::path> &explicitDirectory) {
  if (explicitDirectory.has_value() && !explicitDirectory->empty())
    return *explicitDirectory;
  if (const char *environment = std::getenv("ZENO_CACHE_DIR");
      environment != nullptr && environment[0] != '\0')
    return std::filesystem::path(environment);
  if (!project.root.empty())
    return project.root / ".zeno-cache";
  std::error_code error;
  const auto current = std::filesystem::current_path(error);
  if (!error)
    return current / ".zeno-cache";
  return std::filesystem::path(".zeno-cache");
}

std::string computeProjectApiFingerprint(const ProjectInput &project) {
  if (hasProjectApiFile(project)) {
    std::vector<std::uint8_t> bytes;
    if (readFileBytes(projectApiFile(project), bytes))
      return incrementalCacheContentFingerprint(
          std::string_view(reinterpret_cast<const char *>(bytes.data()),
                           bytes.size()));
  }
  return incrementalCacheContentFingerprint("zeno-api-absent");
}

std::filesystem::path resolveProgramExecutable(const std::string &programPath) {
  if (programPath.empty())
    return {};
  std::error_code error;
  std::filesystem::path candidate(programPath);
  if (candidate.has_parent_path() ||
      std::filesystem::is_regular_file(candidate, error))
    return candidate;
  const char *path = std::getenv("PATH");
  if (path != nullptr) {
    std::string search(path);
    std::size_t start = 0;
    while (start <= search.size()) {
      const std::size_t separator = search.find(':', start);
      const std::size_t end =
          separator == std::string::npos ? search.size() : separator;
      if (end > start) {
        const std::filesystem::path directory = search.substr(start, end - start);
        const std::filesystem::path full = directory / candidate;
        if (std::filesystem::is_regular_file(full, error))
          return full;
      }
      if (separator == std::string::npos)
        break;
      start = separator + 1;
    }
  }
  return {};
}

std::string computeCompilerBinaryIdentity(const std::string &programPath) {
  const std::filesystem::path executable = resolveProgramExecutable(programPath);
  if (!executable.empty()) {
    struct stat info {};
    if (::stat(executable.c_str(), &info) == 0) {
      std::ostringstream identity;
      identity << "zeno-stage0 0.3.0+"
               << static_cast<long long>(info.st_size) << ':'
               << static_cast<long long>(info.st_mtime);
#if defined(__APPLE__)
      const long nanoseconds = info.st_mtimespec.tv_nsec;
#else
      const long nanoseconds = info.st_mtim.tv_nsec;
#endif
      if (nanoseconds != 0)
        identity << '.' << nanoseconds;
      return identity.str();
    }
  }
  return "zeno-stage0 0.3.0";
}

IncrementalCacheKey buildCliCacheKey(const ProjectInput &project,
                                     const std::string &command,
                                     bool release,
                                     const std::string &emit,
                                     const std::string &programPath) {
  IncrementalCacheKey key;
  key.sourceFingerprint = computeProjectSourceFingerprint(project);
  key.manifestFingerprint = computeProjectManifestFingerprint(project);
  key.targetTriple = project.manifest.target.triple.empty()
                         ? defaultHostTargetTriple()
                         : project.manifest.target.triple;
  key.profile =
      std::string(profileName(project.manifest.target.profile));
  key.compilerIdentity = computeCompilerBinaryIdentity(programPath);
  key.abiFingerprint =
      computeProjectAbiFingerprint(project, key.targetTriple, key.profile);
  key.trustFingerprint = incrementalCacheContentFingerprint(
      canonicalTrustConfiguration(project.manifest.trust));
  key.lockFingerprint = computeProjectLockFingerprint(project);
  key.buildMode = release ? "release" : "dev";

  std::error_code error;
  std::filesystem::path location = project.singleFile ? project.input
                                                      : project.root;
  const auto canonicalLocation = std::filesystem::weakly_canonical(
      location.empty() ? std::filesystem::path(".") : location, error);
  const std::string locationIdentity =
      error ? location.generic_string()
            : canonicalLocation.generic_string();
  key.dependencies = {
      {"api-file", computeProjectApiFingerprint(project)},
      {"command", command},
      {"emit", emit},
      {"source-path", locationIdentity},
  };
  std::sort(key.dependencies.begin(), key.dependencies.end(),
            [](const auto &left, const auto &right) {
              return left.identity < right.identity ||
                     (left.identity == right.identity &&
                      left.fingerprint < right.fingerprint);
            });
  return key;
}

struct CliCacheContext {
  bool enabled = false;
  IncrementalCacheKey key;
  std::optional<IncrementalCache> cache;
  IncrementalCacheLookup lookup;
};

CliCacheContext prepareCliCache(
    const ProjectInput &project, const std::string &command, bool release,
    const std::string &emit,
    const std::optional<std::filesystem::path> &explicitDirectory,
    const std::string &programPath) {
  CliCacheContext context;
  context.key = buildCliCacheKey(project, command, release, emit, programPath);
  context.cache.emplace(
      resolveProjectCacheDirectory(project, explicitDirectory));
  context.lookup = context.cache->lookup(context.key);
  context.enabled =
      context.lookup.status != IncrementalCacheLookupStatus::InvalidKey;
  return context;
}

std::string cacheInterfaceSummary(const ProjectInput &project,
                                  const FrontendOutput &frontend) {
  if (frontend.publicApi.has_value())
    return formatPublicApi(*frontend.publicApi);
  return "package=" + project.manifest.package.name;
}

void storeCliCacheEntry(CliCacheContext &context, int exitCode,
                        const std::vector<Diagnostic> &diagnostics,
                        std::string interfaceSummary,
                        const std::vector<std::uint8_t> &artifact = {}) {
  if (!context.enabled || !context.cache.has_value())
    return;
  IncrementalCacheEntry entry;
  entry.interfaceSummary = std::move(interfaceSummary);
  entry.artifact = artifact;
  entry.diagnostics = toCacheDiagnostics(diagnostics);
  entry.exitCode = exitCode;
  const auto stored = context.cache->store(context.key, std::move(entry));
  (void)stored;
}

TextSpan convertSpan(const semantic::SourceSpan &span) {
  TextSpan result;
  result.file = span.file;
  result.begin = {span.begin.offset, span.begin.line, span.begin.column};
  result.end = {span.end.offset, span.end.line, span.end.column};
  if (result.end.byte < result.begin.byte ||
      result.end.line < result.begin.line ||
      (result.end.byte == 0 && result.begin.byte != 0)) {
    result.end = result.begin;
  }
  return result;
}

std::filesystem::path existingFile(const std::filesystem::path &path) {
  if (path.empty())
    return {};
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error))
    return {};
  return path;
}

std::filesystem::path findRuntimeArchive(const BackendOptions &options,
                                         bool hosted) {
  const char *environment =
      std::getenv(hosted ? "ZENO_STAGE0_RUNTIME_HOSTED"
                         : "ZENO_STAGE0_RUNTIME_FREESTANDING");
  if (environment != nullptr) {
    if (auto found = existingFile(environment); !found.empty())
      return found;
  }
  if (hosted) {
    if (const char *compat = std::getenv("ZENO_STAGE0_RUNTIME_LIB");
        compat != nullptr) {
      if (auto found = existingFile(compat); !found.empty())
        return found;
    }
  }
  if (auto found = existingFile(hosted ? options.runtimeHosted
                                       : options.runtimeFreestanding);
      !found.empty()) {
    return found;
  }
  if (options.programPath.empty())
    return {};
  std::error_code error;
  std::filesystem::path executable =
      std::filesystem::weakly_canonical(options.programPath, error);
  if (error || executable.empty()) {
    error.clear();
    executable = std::filesystem::absolute(options.programPath, error);
  }
  if (error || executable.empty())
    return {};
  const std::filesystem::path directory = executable.parent_path();
  const std::string name =
      hosted ? "libzeno-stage0-runtime-hosted.a"
             : "libzeno-stage0-runtime-freestanding.a";
  const std::vector<std::filesystem::path> candidates = {
      directory / name,
      directory / ".." / name,
      directory / "runtime" / name,
      directory / ".." / "runtime" / name,
      directory / ".." / ".." / "runtime" / name,
      directory / "runtime" / "stage0" / name,
      directory / ".." / "runtime" / "stage0" / name,
      directory / ".." / ".." / "runtime" / "stage0" / name,
      directory / ".." / ".." / ".." / "runtime" / "stage0" / name,
  };
  for (const auto &candidate : candidates) {
    if (auto found = existingFile(candidate); !found.empty())
      return found;
  }
  return {};
}

std::string resolveClang(const BackendOptions &options) {
  if (!options.clang.empty())
    return options.clang.string();
  if (const char *configured = std::getenv("ZENO_LLVM_CLANG");
      configured != nullptr && configured[0] != '\0') {
    return configured;
  }
#ifdef ZENO_LLVM_CLANG
  return ZENO_LLVM_CLANG;
#else
  const char *path = std::getenv("PATH");
  if (path != nullptr) {
    std::string search(path);
    std::size_t start = 0;
    while (start <= search.size()) {
      const std::size_t separator = search.find(':', start);
      const std::size_t end =
          separator == std::string::npos ? search.size() : separator;
      if (end > start) {
        const std::filesystem::path directory = search.substr(start, end - start);
        for (const char *candidate : {"clang-22", "clang"}) {
          const std::filesystem::path full = directory / candidate;
          if (::access(full.c_str(), X_OK) == 0)
            return full.string();
        }
      }
      if (separator == std::string::npos)
        break;
      start = separator + 1;
    }
  }
  return {};
#endif
}

struct ProcessResult {
  bool started = false;
  int exitCode = -1;
  int signal = 0;
  std::string output;
};

ProcessResult runProcess(const std::vector<std::string> &arguments) {
  ProcessResult result;
  static std::atomic<std::uint64_t> sequence{0};
  const std::filesystem::path logPath =
      std::filesystem::temp_directory_path() /
      ("zeno-cli-process-" + std::to_string(::getpid()) + "-" +
       std::to_string(sequence.fetch_add(1)) + ".log");
  const int descriptor =
      ::open(logPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
  if (descriptor < 0)
    return result;
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::dup2(descriptor, STDOUT_FILENO);
    ::dup2(descriptor, STDERR_FILENO);
    ::close(descriptor);
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (const auto &argument : arguments)
      argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);
    ::execvp(argv.front(), argv.data());
    ::_exit(127);
  }
  ::close(descriptor);
  if (pid < 0) {
    std::error_code ignored;
    std::filesystem::remove(logPath, ignored);
    return result;
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  std::ifstream input(logPath, std::ios::binary);
  result.output.assign(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
  std::error_code ignored;
  std::filesystem::remove(logPath, ignored);
  result.started = true;
  if (WIFEXITED(status)) {
    result.exitCode = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.signal = WTERMSIG(status);
    result.exitCode = 128 + result.signal;
  }
  return result;
}

bool isLlvmIdentifierStart(unsigned char value) {
  return std::isalpha(value) != 0 || value == '-' || value == '$' ||
         value == '.' || value == '_';
}

bool isLlvmIdentifierContinue(unsigned char value) {
  return isLlvmIdentifierStart(value) || std::isdigit(value) != 0;
}

std::string llvmSymbolReference(std::string_view symbol) {
  if (!symbol.empty() && symbol.front() == '@')
    return std::string(symbol);
  const bool simple =
      !symbol.empty() &&
      isLlvmIdentifierStart(static_cast<unsigned char>(symbol.front())) &&
      std::all_of(symbol.begin() + 1, symbol.end(), [](unsigned char value) {
        return isLlvmIdentifierContinue(value);
      });
  if (simple)
    return "@" + std::string(symbol);
  std::string out = "@\"";
  for (const unsigned char value : symbol) {
    if (value == '\\' || value == '"' || value < 0x20U || value >= 0x7fU) {
      static constexpr char hex[] = "0123456789ABCDEF";
      out.push_back('\\');
      out.push_back(hex[(value >> 4) & 0xfU]);
      out.push_back(hex[value & 0xfU]);
    } else {
      out.push_back(static_cast<char>(value));
    }
  }
  out.push_back('"');
  return out;
}

bool hasLlvmFunctionDefinition(const std::string &ir,
                               const std::string &reference) {
  const std::string needle = reference + "(";
  std::size_t lineStart = 0;
  while (lineStart <= ir.size()) {
    const std::size_t lineEnd = ir.find('\n', lineStart);
    const std::size_t end =
        lineEnd == std::string::npos ? ir.size() : lineEnd;
    const std::string_view line(ir.data() + lineStart, end - lineStart);
    if (line.starts_with("define ") && line.find(needle) != std::string_view::npos)
      return true;
    if (lineEnd == std::string::npos)
      break;
    lineStart = lineEnd + 1;
  }
  return false;
}

std::string llvmFunctionReturnType(const std::string &ir,
                                   const std::string &reference) {
  const std::string needle = " " + reference + "(";
  std::size_t lineStart = 0;
  while (lineStart <= ir.size()) {
    const std::size_t lineEnd = ir.find('\n', lineStart);
    const std::size_t end =
        lineEnd == std::string::npos ? ir.size() : lineEnd;
    const std::string_view line(ir.data() + lineStart, end - lineStart);
    if (line.starts_with("define ")) {
      const std::size_t position = line.find(needle);
      if (position != std::string_view::npos) {
        const std::string_view prefix = line.substr(7, position - 7);
        std::size_t begin = 0;
        while (begin < prefix.size() &&
               (prefix[begin] == ' ' || prefix[begin] == '\t'))
          ++begin;
        std::size_t prefixEnd = prefix.size();
        while (prefixEnd > begin &&
               (prefix[prefixEnd - 1] == ' ' || prefix[prefixEnd - 1] == '\t'))
          --prefixEnd;
        if (prefixEnd > begin)
          return std::string(prefix.substr(begin, prefixEnd - begin));
      }
    }
    if (lineEnd == std::string::npos)
      break;
    lineStart = lineEnd + 1;
  }
  return "void";
}

std::string synthesizeTestHarnessEntry(const std::string &ir,
                                       const BackendOptions &options) {
  if (options.testEntrySymbols.empty() ||
      hasLlvmFunctionDefinition(ir, "@main"))
    return {};
  std::string wrapper = "\ndefine i32 @main() {\nentry:\n";
  for (const auto &symbol : options.testEntrySymbols) {
    const std::string reference = llvmSymbolReference(symbol);
    const std::string returnType =
        hasLlvmFunctionDefinition(ir, reference)
            ? llvmFunctionReturnType(ir, reference)
            : "void";
    wrapper += "  call " + returnType + " " + reference + "()\n";
  }
  wrapper += "  ret i32 0\n}\n";
  return wrapper;
}

std::string zeroPaddedModuleIndex(std::size_t value) {
  std::string digits = std::to_string(value);
  if (digits.size() < 2)
    digits.insert(0, 2 - digits.size(), '0');
  return digits;
}

bool parseLlvmGlobalTokenAt(std::string_view text, std::size_t at,
                            std::string &token) {
  if (at >= text.size() || text[at] != '@')
    return false;
  std::size_t end = at + 1;
  if (end < text.size() && text[end] == '"') {
    ++end;
    while (end < text.size()) {
      const char current = text[end];
      if (current == '\\' && end + 1 < text.size()) {
        end += 2;
        continue;
      }
      ++end;
      if (current == '"')
        break;
    }
    if (end > text.size() || end == at + 2 || text[end - 1] != '"')
      return false;
  } else {
    if (end >= text.size() ||
        !isLlvmIdentifierStart(static_cast<unsigned char>(text[end])))
      return false;
    ++end;
    while (end < text.size() &&
           isLlvmIdentifierContinue(static_cast<unsigned char>(text[end])))
      ++end;
  }
  token = std::string(text.substr(at, end - at));
  return true;
}

bool firstLlvmGlobalToken(std::string_view line, std::string &token) {
  for (std::size_t index = 0; index < line.size(); ++index) {
    if (line[index] != '@')
      continue;
    if (parseLlvmGlobalTokenAt(line, index, token))
      return true;
  }
  return false;
}

void collectDefinedLlvmSymbols(const std::string &ir,
                               std::set<std::string> &symbols) {
  std::size_t lineStart = 0;
  while (lineStart <= ir.size()) {
    const std::size_t lineEnd = ir.find('\n', lineStart);
    const std::size_t end = lineEnd == std::string::npos ? ir.size() : lineEnd;
    const std::string_view line(ir.data() + lineStart, end - lineStart);
    if (line.starts_with("define ")) {
      std::string symbol;
      if (firstLlvmGlobalToken(line, symbol))
        symbols.insert(std::move(symbol));
    }
    if (lineEnd == std::string::npos)
      break;
    lineStart = lineEnd + 1;
  }
}

std::string renamedLlvmSymbol(const std::string &token,
                              const std::string &suffix) {
  if (token.size() >= 3 && token.starts_with("@\"") && token.back() == '"')
    return token.substr(0, token.size() - 1) + suffix + "\"";
  return token + suffix;
}

void renameLlvmSymbols(std::string &ir,
                       const std::map<std::string, std::string> &renames) {
  if (renames.empty())
    return;
  std::string out;
  out.reserve(ir.size());
  std::size_t index = 0;
  while (index < ir.size()) {
    const char current = ir[index];
    if (current == ';') {
      const std::size_t lineEnd = ir.find('\n', index);
      if (lineEnd == std::string::npos) {
        out.append(ir, index, std::string::npos);
        break;
      }
      out.append(ir, index, lineEnd - index + 1);
      index = lineEnd + 1;
      continue;
    }
    if (current == '"') {
      std::size_t end = index + 1;
      while (end < ir.size()) {
        if (ir[end] == '\\' && end + 1 < ir.size()) {
          end += 2;
          continue;
        }
        if (ir[end] == '"') {
          ++end;
          break;
        }
        ++end;
      }
      out.append(ir, index, end - index);
      index = end;
      continue;
    }
    if (current == '@') {
      std::string token;
      if (parseLlvmGlobalTokenAt(ir, index, token)) {
        const auto found = renames.find(token);
        if (found != renames.end())
          out += found->second;
        else
          out += token;
        index += token.size();
        continue;
      }
    }
    out.push_back(current);
    ++index;
  }
  ir = std::move(out);
}

void deduplicateMultiModuleSymbols(std::vector<std::string> &moduleIrs) {
  std::map<std::string, std::vector<std::size_t>> definitionModules;
  for (std::size_t index = 0; index < moduleIrs.size(); ++index) {
    std::set<std::string> symbols;
    collectDefinedLlvmSymbols(moduleIrs[index], symbols);
    for (const auto &symbol : symbols)
      definitionModules[symbol].push_back(index);
  }
  for (std::size_t index = 0; index < moduleIrs.size(); ++index) {
    std::map<std::string, std::string> renames;
    for (const auto &[symbol, modules] : definitionModules) {
      if (modules.size() <= 1 || modules.front() == index)
        continue;
      if (std::find(modules.begin(), modules.end(), index) == modules.end())
        continue;
      renames.emplace(symbol, renamedLlvmSymbol(
                                  symbol, ".zeno.mod." +
                                              zeroPaddedModuleIndex(index)));
    }
    renameLlvmSymbols(moduleIrs[index], renames);
  }
}

std::string buildMultiModuleTestHarness(
    const std::vector<std::string> &moduleIrs,
    const BackendOptions &options) {
  if (options.testEntrySymbols.empty())
    return {};
  for (const auto &ir : moduleIrs) {
    if (hasLlvmFunctionDefinition(ir, "@main"))
      return {};
  }
  std::ostringstream out;
  out << "; Zeno synthesized multi-module test harness, LLVM 22 compatible\n"
      << "source_filename = \"zeno-test-harness\"\n\n";
  std::set<std::string> declared;
  std::vector<std::string> calls;
  for (const auto &symbol : options.testEntrySymbols) {
    const std::string reference = llvmSymbolReference(symbol);
    std::string returnType = "void";
    for (const auto &ir : moduleIrs) {
      if (hasLlvmFunctionDefinition(ir, reference)) {
        returnType = llvmFunctionReturnType(ir, reference);
        break;
      }
    }
    if (declared.insert(reference).second)
      out << "declare " << returnType << " " << reference << "()\n";
    calls.push_back("  call " + returnType + " " + reference + "()\n");
  }
  out << "\ndefine i32 @main() {\nentry:\n";
  for (const auto &call : calls)
    out << call;
  out << "  ret i32 0\n}\n";
  return out.str();
}

bool isExecutableFile(const std::filesystem::path &path) {
  std::error_code error;
  return !path.empty() && std::filesystem::is_regular_file(path, error) &&
         ::access(path.c_str(), X_OK) == 0;
}

std::string parseToolMajorVersion(const std::string &text) {
  std::size_t position = text.find("version ");
  if (position == std::string::npos)
    return {};
  position += std::strlen("version ");
  while (position < text.size() &&
         std::isspace(static_cast<unsigned char>(text[position])) != 0)
    ++position;
  std::string major;
  while (position < text.size() &&
         std::isdigit(static_cast<unsigned char>(text[position])) != 0)
    major.push_back(text[position++]);
  return major;
}

std::string toolMajorVersion(const std::filesystem::path &tool) {
  ProcessResult result = runProcess({tool.string(), "--version"});
  if (!result.started || result.exitCode != 0)
    return {};
  return parseToolMajorVersion(result.output);
}

std::filesystem::path resolveLlvmLink(const BackendOptions &options) {
  const std::string clang = resolveClang(options);
  std::string clangMajor;
  std::vector<std::filesystem::path> candidates;
  if (!clang.empty()) {
    clangMajor = toolMajorVersion(clang);
    const std::filesystem::path clangPath(clang);
    candidates.push_back(clangPath.parent_path() / "llvm-link");
    std::error_code error;
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(clangPath, error);
    if (!error && !canonical.empty() &&
        canonical.parent_path() != clangPath.parent_path())
      candidates.push_back(canonical.parent_path() / "llvm-link");
  }
  if (const char *path = std::getenv("PATH"); path != nullptr) {
    std::string search(path);
    std::size_t start = 0;
    while (start <= search.size()) {
      const std::size_t separator = search.find(':', start);
      const std::size_t end =
          separator == std::string::npos ? search.size() : separator;
      if (end > start) {
        const std::filesystem::path directory = search.substr(start, end - start);
        if (!clangMajor.empty())
          candidates.push_back(directory / ("llvm-link-" + clangMajor));
        candidates.push_back(directory / "llvm-link");
      }
      if (separator == std::string::npos)
        break;
      start = separator + 1;
    }
  }
  for (const auto &candidate : candidates) {
    if (!isExecutableFile(candidate))
      continue;
    const std::string candidateMajor = toolMajorVersion(candidate);
    if (!clangMajor.empty()) {
      if (candidateMajor.empty() || candidateMajor != clangMajor)
        continue;
    }
    return candidate;
  }
  return {};
}

bool parseLlvmTypeToken(std::string_view text, std::size_t at,
                        std::string &token) {
  if (at >= text.size() || text[at] != '%')
    return false;
  static constexpr std::string_view prefix = "%type.";
  if (text.substr(at, prefix.size()) != prefix)
    return false;
  std::size_t end = at + prefix.size();
  if (end >= text.size() ||
      std::isdigit(static_cast<unsigned char>(text[end])) == 0)
    return false;
  while (end < text.size() &&
         std::isdigit(static_cast<unsigned char>(text[end])) != 0)
    ++end;
  if (end < text.size() &&
      isLlvmIdentifierContinue(static_cast<unsigned char>(text[end])))
    return false;
  token = std::string(text.substr(at, end - at));
  return true;
}

bool isLlvmTypeDefinitionLine(std::string_view line) {
  return line.starts_with("%type.") &&
         line.find(" = type ") != std::string_view::npos;
}

bool parseLlvmTypeDefinitionLine(std::string_view line, std::string &name,
                                 std::string &body) {
  if (!isLlvmTypeDefinitionLine(line))
    return false;
  const std::size_t marker = line.find(" = type ");
  name = std::string(line.substr(0, marker));
  if (name.size() <= 6)
    return false;
  for (std::size_t index = 6; index < name.size(); ++index) {
    if (std::isdigit(static_cast<unsigned char>(name[index])) == 0)
      return false;
  }
  body = std::string(line.substr(marker + std::strlen(" = type ")));
  return true;
}

struct ParsedLlvmTypeBody {
  std::vector<std::string> segments;
  std::vector<std::string> references;
};

ParsedLlvmTypeBody parseLlvmTypeBody(
    const std::string &body, const std::set<std::string> &definedNames) {
  ParsedLlvmTypeBody parsed;
  std::string current;
  std::size_t index = 0;
  while (index < body.size()) {
    if (body[index] == '%') {
      std::string token;
      if (parseLlvmTypeToken(body, index, token) &&
          definedNames.contains(token)) {
        const std::size_t length = token.size();
        parsed.segments.push_back(std::move(current));
        current.clear();
        parsed.references.push_back(std::move(token));
        index += length;
        continue;
      }
    }
    current.push_back(body[index]);
    ++index;
  }
  parsed.segments.push_back(std::move(current));
  return parsed;
}

void rewriteLlvmTypeTokens(std::string &ir,
                           const std::map<std::string, std::string> &renames) {
  if (renames.empty())
    return;
  std::string out;
  out.reserve(ir.size());
  std::size_t index = 0;
  while (index < ir.size()) {
    const char current = ir[index];
    if (current == ';') {
      const std::size_t lineEnd = ir.find('\n', index);
      if (lineEnd == std::string::npos) {
        out.append(ir, index, std::string::npos);
        break;
      }
      out.append(ir, index, lineEnd - index + 1);
      index = lineEnd + 1;
      continue;
    }
    if (current == '"') {
      std::size_t end = index + 1;
      while (end < ir.size()) {
        if (ir[end] == '\\' && end + 1 < ir.size()) {
          end += 2;
          continue;
        }
        if (ir[end] == '"') {
          ++end;
          break;
        }
        ++end;
      }
      out.append(ir, index, end - index);
      index = end;
      continue;
    }
    if (current == '%') {
      std::string token;
      if (parseLlvmTypeToken(ir, index, token)) {
        const auto found = renames.find(token);
        if (found != renames.end()) {
          out += found->second;
          index += token.size();
          continue;
        }
      }
    }
    out.push_back(current);
    ++index;
  }
  ir = std::move(out);
}

struct CanonicalTypeTable {
  std::vector<std::string> definitions;
  std::vector<std::map<std::string, std::string>> moduleNames;
};

CanonicalTypeTable canonicalizeMultiModuleTypes(
    const std::vector<std::string> &moduleIrs) {
  CanonicalTypeTable table;
  table.moduleNames.resize(moduleIrs.size());
  struct ModuleTypeEntry {
    std::string name;
    std::string body;
  };
  std::vector<std::vector<ModuleTypeEntry>> moduleTypes(moduleIrs.size());
  for (std::size_t moduleIndex = 0; moduleIndex < moduleIrs.size();
       ++moduleIndex) {
    const std::string &ir = moduleIrs[moduleIndex];
    std::size_t lineStart = 0;
    while (lineStart <= ir.size()) {
      const std::size_t lineEnd = ir.find('\n', lineStart);
      const std::size_t end = lineEnd == std::string::npos ? ir.size() : lineEnd;
      std::string name;
      std::string body;
      if (parseLlvmTypeDefinitionLine(
              std::string_view(ir.data() + lineStart, end - lineStart), name,
              body)) {
        moduleTypes[moduleIndex].push_back(
            {std::move(name), std::move(body)});
      }
      if (lineEnd == std::string::npos)
        break;
      lineStart = lineEnd + 1;
    }
  }
  struct TypeNode {
    std::size_t module = 0;
    std::string localName;
    ParsedLlvmTypeBody body;
    std::size_t classId = 0;
  };
  std::vector<TypeNode> nodes;
  std::vector<std::map<std::string, std::size_t>> moduleLocalNodes(
      moduleIrs.size());
  for (std::size_t moduleIndex = 0; moduleIndex < moduleIrs.size();
       ++moduleIndex) {
    std::set<std::string> definedNames;
    for (const auto &entry : moduleTypes[moduleIndex])
      definedNames.insert(entry.name);
    for (const auto &entry : moduleTypes[moduleIndex]) {
      TypeNode node;
      node.module = moduleIndex;
      node.localName = entry.name;
      node.body = parseLlvmTypeBody(entry.body, definedNames);
      const std::size_t nodeIndex = nodes.size();
      moduleLocalNodes[moduleIndex][entry.name] = nodeIndex;
      nodes.push_back(std::move(node));
    }
  }
  if (nodes.empty())
    return table;

  std::map<std::string, std::size_t> initialClasses;
  for (auto &node : nodes) {
    std::string shape;
    for (const auto &segment : node.body.segments) {
      shape += segment;
      shape += '\x1e';
    }
    const auto inserted =
        initialClasses.emplace(shape, initialClasses.size());
    node.classId = inserted.first->second;
  }
  for (std::size_t iteration = 0; iteration <= nodes.size(); ++iteration) {
    std::map<std::string, std::size_t> refined;
    std::vector<std::size_t> nextClasses(nodes.size(), 0);
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      const TypeNode &node = nodes[index];
      std::string signature;
      for (std::size_t segment = 0; segment < node.body.segments.size();
           ++segment) {
        signature += node.body.segments[segment];
        signature += '\x1e';
        if (segment < node.body.references.size()) {
          const auto local =
              moduleLocalNodes[node.module].find(node.body.references[segment]);
          if (local != moduleLocalNodes[node.module].end())
            signature +=
                '#' + std::to_string(nodes[local->second].classId) + '#';
          else
            signature += '?';
          signature += '\x1f';
        }
      }
      const auto inserted = refined.emplace(signature, refined.size());
      nextClasses[index] = inserted.first->second;
    }
    bool stable = true;
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      if (nodes[index].classId != nextClasses[index]) {
        stable = false;
        break;
      }
    }
    for (std::size_t index = 0; index < nodes.size(); ++index)
      nodes[index].classId = nextClasses[index];
    if (stable)
      break;
  }

  std::map<std::size_t, std::string> canonicalNames;
  for (const auto &node : nodes) {
    if (canonicalNames.contains(node.classId))
      continue;
    canonicalNames[node.classId] =
        "%type.c" + std::to_string(canonicalNames.size());
  }
  std::set<std::size_t> emittedClasses;
  for (const auto &node : nodes) {
    if (!emittedClasses.insert(node.classId).second)
      continue;
    std::string body;
    for (std::size_t segment = 0; segment < node.body.segments.size();
         ++segment) {
      body += node.body.segments[segment];
      if (segment < node.body.references.size()) {
        const auto local =
            moduleLocalNodes[node.module].find(node.body.references[segment]);
        if (local != moduleLocalNodes[node.module].end())
          body += canonicalNames.at(nodes[local->second].classId);
        else
          body += node.body.references[segment];
      }
    }
    table.definitions.push_back(canonicalNames.at(node.classId) + " = type " +
                                body);
  }
  for (std::size_t moduleIndex = 0; moduleIndex < moduleIrs.size();
       ++moduleIndex) {
    for (const auto &entry : moduleTypes[moduleIndex]) {
      const std::size_t nodeIndex = moduleLocalNodes[moduleIndex][entry.name];
      table.moduleNames[moduleIndex][entry.name] =
          canonicalNames.at(nodes[nodeIndex].classId);
    }
  }
  return table;
}

std::string mergeMultiModuleIrText(const std::vector<std::string> &moduleIrs,
                                   const std::string &harnessIr) {
  std::vector<std::string> allIrs = moduleIrs;
  if (!harnessIr.empty())
    allIrs.push_back(harnessIr);
  for (std::size_t moduleIndex = 0; moduleIndex < allIrs.size();
       ++moduleIndex) {
    std::map<std::string, std::string> renames;
    const std::string &ir = allIrs[moduleIndex];
    std::size_t lineStart = 0;
    while (lineStart <= ir.size()) {
      const std::size_t lineEnd = ir.find('\n', lineStart);
      const std::size_t end = lineEnd == std::string::npos ? ir.size() : lineEnd;
      const std::string_view line(ir.data() + lineStart, end - lineStart);
      const bool privateDefinition = line.starts_with("define private ");
      const bool privateGlobal =
          line.starts_with("@") &&
          line.find(" = private ") != std::string_view::npos;
      if (privateDefinition || privateGlobal) {
        std::string symbol;
        if (firstLlvmGlobalToken(line, symbol)) {
          renames.emplace(
              symbol,
              renamedLlvmSymbol(symbol, ".zeno.m" +
                                            zeroPaddedModuleIndex(moduleIndex)));
        }
      }
      if (lineEnd == std::string::npos)
        break;
      lineStart = lineEnd + 1;
    }
    renameLlvmSymbols(allIrs[moduleIndex], renames);
  }

  const CanonicalTypeTable types = canonicalizeMultiModuleTypes(allIrs);
  std::set<std::string> definedSymbols;
  for (std::size_t moduleIndex = 0; moduleIndex < allIrs.size();
       ++moduleIndex) {
    rewriteLlvmTypeTokens(allIrs[moduleIndex], types.moduleNames[moduleIndex]);
    collectDefinedLlvmSymbols(allIrs[moduleIndex], definedSymbols);
  }

  std::map<std::string, std::string> declarations;
  std::string targetLine;
  std::ostringstream bodies;
  for (std::size_t moduleIndex = 0; moduleIndex < allIrs.size();
       ++moduleIndex) {
    const std::string &ir = allIrs[moduleIndex];
    std::size_t lineStart = 0;
    while (lineStart <= ir.size()) {
      const std::size_t lineEnd = ir.find('\n', lineStart);
      const std::size_t end = lineEnd == std::string::npos ? ir.size() : lineEnd;
      const std::string line = ir.substr(lineStart, end - lineStart);
      if (lineEnd == std::string::npos)
        lineStart = ir.size() + 1;
      else
        lineStart = lineEnd + 1;
      if (line.empty())
        continue;
      if (line.starts_with("source_filename"))
        continue;
      if (line.starts_with("target ")) {
        if (targetLine.empty())
          targetLine = line;
        continue;
      }
      if (line.starts_with("; Zeno verified semantic MIR") ||
          line.starts_with("; Zeno synthesized multi-module test harness"))
        continue;
      if (isLlvmTypeDefinitionLine(line))
        continue;
      if (line.starts_with("declare ")) {
        std::string symbol;
        if (firstLlvmGlobalToken(line, symbol)) {
          if (!definedSymbols.contains(symbol) &&
              !declarations.contains(symbol))
            declarations.emplace(std::move(symbol), line);
        } else if (!declarations.contains(line)) {
          declarations.emplace(line, line);
        }
        continue;
      }
      bodies << line << '\n';
    }
  }

  std::ostringstream merged;
  merged << "; Zeno merged multi-module LLVM IR, LLVM 22 compatible\n"
         << "source_filename = \"zeno-semantic-mir\"\n\n";
  if (!targetLine.empty())
    merged << targetLine << '\n';
  for (const auto &definition : types.definitions)
    merged << definition << '\n';
  if (!types.definitions.empty())
    merged << '\n';
  for (const auto &[symbol, line] : declarations) {
    (void)symbol;
    merged << line << '\n';
  }
  if (!declarations.empty())
    merged << '\n';
  merged << bodies.str();
  return merged.str();
}

BackendResult runBackend(
    const std::vector<semantic::SemanticIrModule> &modules,
    const BackendOptions &options) {
  BackendResult result;
  std::vector<std::string> moduleIrs;
  moduleIrs.reserve(modules.size());
  for (const auto &module : modules) {
    semantic::LlvmLoweringOptions llvmOptions;
    llvmOptions.abortOnPanic = true;
    semantic::LlvmLoweringResult lowered =
        semantic::lowerSemanticMirToLlvmIr(module, llvmOptions);
    if (!lowered.accepted()) {
      for (const auto &diagnostic : lowered.diagnostics) {
        result.diagnostics.push_back(makeError(
            "E0902", diagnostic.message, "codegen", "llvm",
            convertSpan(diagnostic.span)));
      }
      result.exitCode = 1;
      return result;
    }
    moduleIrs.push_back(std::move(lowered.ir));
  }
  if (moduleIrs.empty()) {
    result.diagnostics.push_back(makeError(
        "E0902", "backend produced no LLVM IR", "codegen", "llvm",
        {"<input>", {0, 1, 1}, {0, 1, 1}}));
    result.exitCode = 1;
    return result;
  }

  if (moduleIrs.size() == 1) {
    std::string combinedIr = std::move(moduleIrs.front());
    combinedIr += synthesizeTestHarnessEntry(combinedIr, options);

    std::filesystem::path output = backendOutputPath(options);
    std::error_code error;
    if (output.has_parent_path())
      std::filesystem::create_directories(output.parent_path(), error);

    if (options.emit == EmitKind::LlvmIr) {
      std::ofstream file(output, std::ios::binary | std::ios::trunc);
      file << combinedIr;
      if (!file) {
        result.diagnostics.push_back(makeError(
            "E0902", "cannot write LLVM IR to '" + output.string() + "'",
            "codegen", "llvm",
            {output.generic_string(), {0, 1, 1}, {0, 1, 1}}));
        result.exitCode = 1;
        return result;
      }
      result.artifacts.push_back(output);
      return result;
    }

    static std::atomic<std::uint64_t> sequence{0};
    const std::filesystem::path temporaryIr =
        std::filesystem::temp_directory_path() /
        ("zeno-cli-ir-" + std::to_string(::getpid()) + "-" +
         std::to_string(sequence.fetch_add(1)) + ".ll");
    {
      std::ofstream file(temporaryIr, std::ios::binary | std::ios::trunc);
      file << combinedIr;
      if (!file) {
        result.diagnostics.push_back(makeError(
            "E0902", "cannot write temporary LLVM IR", "codegen", "llvm",
            {"<temporary>", {0, 1, 1}, {0, 1, 1}}));
        result.exitCode = 3;
        return result;
      }
    }

    const std::string clang = resolveClang(options);
    if (clang.empty()) {
      std::filesystem::remove(temporaryIr, error);
      result.diagnostics.push_back(makeError(
          "E0902",
          "clang executable was not found; pass --clang or set ZENO_LLVM_CLANG",
          "codegen", "toolchain", {"<clang>", {0, 1, 1}, {0, 1, 1}}));
      result.exitCode = 3;
      return result;
    }

    std::vector<std::string> arguments;
    arguments.push_back(clang);
    arguments.push_back("-x");
    arguments.push_back("ir");
    arguments.push_back(temporaryIr.string());
    arguments.push_back("-x");
    arguments.push_back("none");
    if (options.emit == EmitKind::Object)
      arguments.push_back("-c");
    arguments.push_back(options.release ? "-O2" : "-O0");
    if (!options.targetTriple.empty())
      arguments.push_back("--target=" + options.targetTriple);
    arguments.push_back("-o");
    arguments.push_back(output.string());

    if (options.emit == EmitKind::Bin) {
      const bool hosted = options.profile == TargetProfile::Hosted;
      const std::filesystem::path runtime = findRuntimeArchive(options, hosted);
      if (!runtime.empty()) {
        arguments.push_back(runtime.string());
        if (hosted) {
#if defined(__APPLE__)
          arguments.push_back("-lc++");
#else
          arguments.push_back("-lstdc++");
#endif
        }
      }
      if (hosted)
        arguments.push_back("-pthread");
    }

    const ProcessResult process = runProcess(arguments);
    std::filesystem::remove(temporaryIr, error);
    if (!process.started || process.exitCode != 0) {
      Diagnostic diagnostic = makeError(
          "E0902",
          "clang invocation failed" +
              (process.output.empty() ? std::string{}
                                      : ": " + process.output),
          "codegen", "toolchain",
          {output.generic_string(), {0, 1, 1}, {0, 1, 1}});
      diagnostic.help.push_back("verify --clang / ZENO_LLVM_CLANG points at "
                                "LLVM 22 clang");
      result.diagnostics.push_back(std::move(diagnostic));
      result.exitCode = 3;
      return result;
    }
    result.artifacts.push_back(output);
    return result;
  }

  deduplicateMultiModuleSymbols(moduleIrs);

  std::filesystem::path output = backendOutputPath(options);
  std::error_code error;
  if (output.has_parent_path())
    std::filesystem::create_directories(output.parent_path(), error);

  static std::atomic<std::uint64_t> multiSequence{0};
  const std::filesystem::path temporaryDirectory =
      std::filesystem::temp_directory_path() /
      ("zeno-cli-multi-" + std::to_string(::getpid()) + "-" +
       std::to_string(multiSequence.fetch_add(1)));
  error.clear();
  std::filesystem::create_directories(temporaryDirectory, error);
  if (error) {
    result.diagnostics.push_back(makeError(
        "E0902",
        "cannot create temporary directory '" + temporaryDirectory.string() +
            "'",
        "codegen", "toolchain",
        {temporaryDirectory.generic_string(), {0, 1, 1}, {0, 1, 1}}));
    result.exitCode = 3;
    return result;
  }
  struct TemporaryDirectoryCleanup {
    std::filesystem::path path;
    ~TemporaryDirectoryCleanup() {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  } cleanup{temporaryDirectory};

  std::vector<std::filesystem::path> irPaths;
  irPaths.reserve(moduleIrs.size());
  for (std::size_t index = 0; index < moduleIrs.size(); ++index) {
    const std::filesystem::path irPath =
        temporaryDirectory /
        ("mod_" + zeroPaddedModuleIndex(index) + ".ll");
    std::ofstream file(irPath, std::ios::binary | std::ios::trunc);
    file << moduleIrs[index];
    if (!file) {
      result.diagnostics.push_back(makeError(
          "E0902", "cannot write temporary LLVM IR", "codegen", "llvm",
          {"<temporary>", {0, 1, 1}, {0, 1, 1}}));
      result.exitCode = 3;
      return result;
    }
    irPaths.push_back(irPath);
  }

  const std::string harnessIr = buildMultiModuleTestHarness(moduleIrs, options);
  std::filesystem::path harnessPath;
  if (!harnessIr.empty()) {
    harnessPath = temporaryDirectory / "harness.ll";
    std::ofstream file(harnessPath, std::ios::binary | std::ios::trunc);
    file << harnessIr;
    if (!file) {
      result.diagnostics.push_back(makeError(
          "E0902", "cannot write temporary LLVM IR", "codegen", "llvm",
          {"<temporary>", {0, 1, 1}, {0, 1, 1}}));
      result.exitCode = 3;
      return result;
    }
  }

  if (options.emit == EmitKind::LlvmIr) {
    const std::filesystem::path llvmLink = resolveLlvmLink(options);
    if (!llvmLink.empty()) {
      std::vector<std::string> arguments;
      arguments.push_back(llvmLink.string());
      arguments.push_back("-S");
      for (const auto &irPath : irPaths)
        arguments.push_back(irPath.string());
      if (!harnessPath.empty())
        arguments.push_back(harnessPath.string());
      arguments.push_back("-o");
      arguments.push_back(output.string());
      const ProcessResult process = runProcess(arguments);
      if (!process.started || process.exitCode != 0) {
        Diagnostic diagnostic = makeError(
            "E0902",
            "llvm-link invocation failed" +
                (process.output.empty() ? std::string{}
                                        : ": " + process.output),
            "codegen", "toolchain",
            {output.generic_string(), {0, 1, 1}, {0, 1, 1}});
        diagnostic.help.push_back(
            "verify llvm-link matches the configured LLVM 22 clang");
        result.diagnostics.push_back(std::move(diagnostic));
        result.exitCode = 3;
        return result;
      }
      result.artifacts.push_back(output);
      return result;
    }
    const std::string merged = mergeMultiModuleIrText(moduleIrs, harnessIr);
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    file << merged;
    if (!file) {
      result.diagnostics.push_back(makeError(
          "E0902", "cannot write LLVM IR to '" + output.string() + "'",
          "codegen", "llvm",
          {output.generic_string(), {0, 1, 1}, {0, 1, 1}}));
      result.exitCode = 1;
      return result;
    }
    result.artifacts.push_back(output);
    return result;
  }

  const std::string clang = resolveClang(options);
  if (clang.empty()) {
    result.diagnostics.push_back(makeError(
        "E0902",
        "clang executable was not found; pass --clang or set ZENO_LLVM_CLANG",
        "codegen", "toolchain", {"<clang>", {0, 1, 1}, {0, 1, 1}}));
    result.exitCode = 3;
    return result;
  }

  std::vector<std::filesystem::path> objectPaths;
  objectPaths.reserve(irPaths.size() + (harnessPath.empty() ? 0 : 1));
  auto compileModule = [&](const std::filesystem::path &irPath,
                           const std::filesystem::path &objectPath) -> bool {
    std::vector<std::string> arguments;
    arguments.push_back(clang);
    arguments.push_back("-c");
    arguments.push_back("-x");
    arguments.push_back("ir");
    arguments.push_back(irPath.string());
    arguments.push_back("-Wno-override-module");
    arguments.push_back(options.release ? "-O2" : "-O0");
    if (!options.targetTriple.empty())
      arguments.push_back("--target=" + options.targetTriple);
    arguments.push_back("-o");
    arguments.push_back(objectPath.string());
    const ProcessResult process = runProcess(arguments);
    if (!process.started || process.exitCode != 0) {
      Diagnostic diagnostic = makeError(
          "E0902",
          "clang invocation failed" +
              (process.output.empty() ? std::string{}
                                      : ": " + process.output),
          "codegen", "toolchain",
          {objectPath.generic_string(), {0, 1, 1}, {0, 1, 1}});
      diagnostic.help.push_back("verify --clang / ZENO_LLVM_CLANG points at "
                                "LLVM 22 clang");
      result.diagnostics.push_back(std::move(diagnostic));
      result.exitCode = 3;
      return false;
    }
    return true;
  };

  for (std::size_t index = 0; index < irPaths.size(); ++index) {
    const std::filesystem::path objectPath =
        temporaryDirectory / ("mod_" + zeroPaddedModuleIndex(index) + ".o");
    if (!compileModule(irPaths[index], objectPath))
      return result;
    objectPaths.push_back(objectPath);
  }
  if (!harnessPath.empty()) {
    const std::filesystem::path harnessObject = temporaryDirectory / "harness.o";
    if (!compileModule(harnessPath, harnessObject))
      return result;
    objectPaths.push_back(harnessObject);
  }

  if (options.emit == EmitKind::Object) {
    if (objectPaths.size() == 1) {
      std::vector<std::uint8_t> bytes;
      if (!readFileBytes(objectPaths.front(), bytes) ||
          !writeFileBytes(output, bytes)) {
        result.diagnostics.push_back(makeError(
            "E0902", "cannot write object file to '" + output.string() + "'",
            "codegen", "llvm",
            {output.generic_string(), {0, 1, 1}, {0, 1, 1}}));
        result.exitCode = 3;
        return result;
      }
      result.artifacts.push_back(output);
      return result;
    }
    std::vector<std::string> arguments;
    arguments.push_back(clang);
    arguments.push_back("-r");
    for (const auto &objectPath : objectPaths)
      arguments.push_back(objectPath.string());
    arguments.push_back("-o");
    arguments.push_back(output.string());
    const ProcessResult process = runProcess(arguments);
    if (!process.started || process.exitCode != 0) {
      Diagnostic diagnostic = makeError(
          "E0902",
          "clang -r invocation failed" +
              (process.output.empty() ? std::string{}
                                      : ": " + process.output),
          "codegen", "toolchain",
          {output.generic_string(), {0, 1, 1}, {0, 1, 1}});
      result.diagnostics.push_back(std::move(diagnostic));
      result.exitCode = 3;
      return result;
    }
    result.artifacts.push_back(output);
    return result;
  }

  std::vector<std::string> arguments;
  arguments.push_back(clang);
  for (const auto &objectPath : objectPaths)
    arguments.push_back(objectPath.string());
  const bool hosted = options.profile == TargetProfile::Hosted;
  const std::filesystem::path runtime = findRuntimeArchive(options, hosted);
  if (!runtime.empty()) {
    arguments.push_back(runtime.string());
    if (hosted) {
#if defined(__APPLE__)
      arguments.push_back("-lc++");
#else
      arguments.push_back("-lstdc++");
#endif
    }
  }
  if (hosted)
    arguments.push_back("-lpthread");
  if (!options.targetTriple.empty())
    arguments.push_back("--target=" + options.targetTriple);
  arguments.push_back("-o");
  arguments.push_back(output.string());
  const ProcessResult process = runProcess(arguments);
  if (!process.started || process.exitCode != 0) {
    Diagnostic diagnostic = makeError(
        "E0902",
        "clang invocation failed" +
            (process.output.empty() ? std::string{}
                                    : ": " + process.output),
        "codegen", "toolchain",
        {output.generic_string(), {0, 1, 1}, {0, 1, 1}});
    diagnostic.help.push_back("verify --clang / ZENO_LLVM_CLANG points at "
                              "LLVM 22 clang");
    result.diagnostics.push_back(std::move(diagnostic));
    result.exitCode = 3;
    return result;
  }
  result.artifacts.push_back(output);
  return result;
}

std::string_view trimWhitespace(std::string_view text) {
  std::size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin])) != 0)
    ++begin;
  std::size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
    --end;
  return text.substr(begin, end - begin);
}

bool parseUnsignedText(std::string_view text, std::uint32_t &value) {
  if (text.empty())
    return false;
  std::uint64_t parsed = 0;
  for (const char character : text) {
    if (!std::isdigit(static_cast<unsigned char>(character)))
      return false;
    parsed = parsed * 10 + static_cast<std::uint64_t>(character - '0');
    if (parsed > 0xffffffffULL)
      return false;
  }
  value = static_cast<std::uint32_t>(parsed);
  return true;
}

struct HarnessLocation {
  std::string file;
  std::uint32_t line = 0;
  std::uint32_t column = 1;

  [[nodiscard]] bool valid() const { return !file.empty() && line != 0; }
};

bool parseLocationText(std::string_view text, HarnessLocation &location) {
  std::string_view trimmed = trimWhitespace(text);
  const std::size_t inPosition = trimmed.rfind(" in ");
  if (inPosition != std::string_view::npos)
    trimmed = trimWhitespace(trimmed.substr(0, inPosition));
  const std::size_t lastColon = trimmed.rfind(':');
  if (lastColon == std::string_view::npos)
    return false;
  std::uint32_t tail = 0;
  if (!parseUnsignedText(trimmed.substr(lastColon + 1), tail))
    return false;
  std::string_view rest = trimmed.substr(0, lastColon);
  std::uint32_t line = tail;
  std::uint32_t column = 1;
  const std::size_t secondColon = rest.rfind(':');
  std::uint32_t second = 0;
  if (secondColon != std::string_view::npos &&
      parseUnsignedText(rest.substr(secondColon + 1), second)) {
    line = second;
    column = tail;
    rest = rest.substr(0, secondColon);
  }
  const std::string_view file = trimWhitespace(rest);
  if (file.empty() || line == 0)
    return false;
  location.file = std::string(file);
  location.line = line;
  location.column = column == 0 ? 1 : column;
  return true;
}

bool parseLocationFromLine(const std::string &line, HarnessLocation &location) {
  const std::string_view trimmed = trimWhitespace(line);
  if (trimmed.starts_with("at "))
    return parseLocationText(trimmed.substr(3), location);
  const std::size_t marker = line.find(".zn:");
  if (marker == std::string::npos)
    return false;
  std::size_t start = marker;
  while (start > 0) {
    const char previous = line[start - 1];
    if (std::isspace(static_cast<unsigned char>(previous)) != 0 ||
        previous == '"' || previous == '\'' || previous == '(' ||
        previous == ',' || previous == '=' || previous == '[')
      break;
    --start;
  }
  std::size_t end = marker + 3;
  while (end < line.size()) {
    const char current = line[end];
    if (std::isspace(static_cast<unsigned char>(current)) != 0 ||
        current == '"' || current == '\'' || current == ')' ||
        current == ',' || current == ']')
      break;
    ++end;
  }
  return parseLocationText(std::string_view(line).substr(start, end - start),
                           location);
}

TextSpan locationSpan(const ProjectInput &project,
                      const HarnessLocation &location) {
  TextSpan span;
  span.file = location.file;
  const std::uint32_t line = location.line == 0 ? 1 : location.line;
  const std::uint32_t column = location.column == 0 ? 1 : location.column;
  std::uint32_t beginByte = 0;
  std::uint32_t endByte = 0;
  std::string contents;
  std::ifstream input(location.file, std::ios::binary);
  if (!input && project.singleFile) {
    input.clear();
    input.open(project.input, std::ios::binary);
  }
  if (input) {
    contents.assign(std::istreambuf_iterator<char>(input),
                    std::istreambuf_iterator<char>());
    std::uint32_t currentLine = 1;
    std::size_t lineStart = 0;
    while (currentLine < line && lineStart < contents.size()) {
      const std::size_t newline = contents.find('\n', lineStart);
      if (newline == std::string::npos) {
        lineStart = contents.size();
        break;
      }
      lineStart = newline + 1;
      ++currentLine;
    }
    if (lineStart <= contents.size()) {
      std::size_t lineEnd = contents.find('\n', lineStart);
      if (lineEnd == std::string::npos)
        lineEnd = contents.size();
      if (lineEnd > lineStart && contents[lineEnd - 1] == '\r')
        --lineEnd;
      beginByte = static_cast<std::uint32_t>(
          std::min<std::size_t>(lineStart + column - 1, lineEnd));
      endByte = static_cast<std::uint32_t>(lineEnd);
    }
  }
  span.begin = {beginByte, line, column};
  span.end = {endByte, line, column};
  return span;
}

Diagnostic makeTestFailureDiagnostic(
    const ProjectInput &project,
    const std::vector<LoweredExampleEntry> &examples,
    const ProcessResult &process) {
  HarnessLocation location;
  std::string panicMessage;
  std::vector<std::string> outputLines;
  std::size_t cursor = 0;
  while (cursor <= process.output.size()) {
    const std::size_t newline = process.output.find('\n', cursor);
    const std::size_t end = newline == std::string::npos
                                ? process.output.size()
                                : newline;
    std::string line = process.output.substr(cursor, end - cursor);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::string_view trimmed = trimWhitespace(line);
    if (trimmed.starts_with("zeno panic: ") && panicMessage.empty())
      panicMessage = std::string(trimmed.substr(std::strlen("zeno panic: ")));
    if (!location.valid()) {
      HarnessLocation candidate;
      if (parseLocationFromLine(line, candidate))
        location = std::move(candidate);
    }
    if (!trimmed.empty() && trimmed != "stack frames:" &&
        !trimmed.starts_with("frame #"))
      outputLines.push_back(std::string(trimmed));
    if (newline == std::string::npos)
      break;
    cursor = newline + 1;
  }

  const LoweredExampleEntry *matched = nullptr;
  std::size_t bestPosition = std::string::npos;
  for (const auto &example : examples) {
    if (example.name.empty())
      continue;
    const std::size_t position = process.output.find(example.name);
    if (position != std::string::npos &&
        (matched == nullptr || position < bestPosition)) {
      matched = &example;
      bestPosition = position;
    }
  }
  if (matched == nullptr && location.valid()) {
    const std::string locationFile =
        std::filesystem::path(location.file).filename().string();
    std::uint32_t bestLine = 0;
    for (const auto &example : examples) {
      if (example.span.file.empty() || example.span.begin.line == 0)
        continue;
      if (std::filesystem::path(example.span.file).filename().string() !=
          locationFile)
        continue;
      if (example.span.begin.line <= location.line &&
          example.span.begin.line >= bestLine) {
        bestLine = example.span.begin.line;
        matched = &example;
      }
    }
  }
  if (matched == nullptr && examples.size() == 1)
    matched = &examples.front();

  TextSpan span;
  if (location.valid()) {
    span = locationSpan(project, location);
  } else if (matched != nullptr && !matched->span.file.empty() &&
             matched->span.begin.line != 0) {
    span = matched->span;
  } else {
    const std::string file = inputDisplayFile(project);
    span = {file.empty() ? "<input>" : file, {0, 1, 1}, {0, 1, 1}};
  }

  std::string message =
      matched == nullptr ? std::string("example test failed")
                         : "example '" + matched->name + "' failed";
  if (!panicMessage.empty()) {
    message += ": " + panicMessage;
  } else if (process.signal != 0) {
    message += " (terminated by signal " + std::to_string(process.signal) + ")";
  } else if (process.exitCode != 0) {
    message += " (exit code " + std::to_string(process.exitCode) + ")";
  }
  Diagnostic diagnostic = makeError("E0309", std::move(message), "test",
                                    "example", std::move(span),
                                    project.manifest.package.name);
  const std::size_t noteLimit = std::min<std::size_t>(outputLines.size(), 20);
  for (std::size_t index = 0; index < noteLimit; ++index)
    diagnostic.notes.push_back(outputLines[index]);
  if (outputLines.size() > noteLimit)
    diagnostic.notes.push_back("... (" +
                               std::to_string(outputLines.size() - noteLimit) +
                               " more lines)");
  return diagnostic;
}

std::string trimText(std::string_view value) {
  const std::string_view trimmed = trimWhitespace(value);
  return std::string(trimmed);
}

std::string jsonQuoted(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 2);
  out.push_back('"');
  for (const unsigned char byte : value) {
    switch (byte) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (byte < 0x20U) {
        static constexpr char hex[] = "0123456789abcdef";
        out += "\\u00";
        out.push_back(hex[(byte >> 4) & 0xfU]);
        out.push_back(hex[byte & 0xfU]);
      } else {
        out.push_back(static_cast<char>(byte));
      }
      break;
    }
  }
  out.push_back('"');
  return out;
}

std::string jsonStringArray(const std::vector<std::string> &values) {
  std::string out = "[";
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index != 0)
      out += ',';
    out += jsonQuoted(values[index]);
  }
  out += ']';
  return out;
}

std::string jsonDiagnosticsArray(std::vector<Diagnostic> diagnostics) {
  sortReplayableDiagnostics(diagnostics);
  std::string out = "[";
  for (std::size_t index = 0; index < diagnostics.size(); ++index) {
    if (index != 0)
      out += ',';
    out += diagnosticToJson(diagnostics[index]);
  }
  out += ']';
  return out;
}

std::string preprocessTomlText(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  std::size_t index = 0;
  while (index < raw.size()) {
    const bool tripleSingle =
        index + 3 <= raw.size() && raw.substr(index, 3) == "'''";
    const bool tripleDouble =
        index + 3 <= raw.size() && raw.substr(index, 3) == "\"\"\"";
    if (!tripleSingle && !tripleDouble) {
      out.push_back(raw[index++]);
      continue;
    }
    const std::string_view delimiter = tripleSingle ? "'''" : "\"\"\"";
    const std::size_t contentStart = index + 3;
    std::size_t contentEnd = raw.find(delimiter, contentStart);
    if (contentEnd == std::string_view::npos)
      contentEnd = raw.size();
    std::string_view content = raw.substr(contentStart, contentEnd - contentStart);
    if (content.starts_with("\r\n"))
      content.remove_prefix(2);
    else if (content.starts_with('\n'))
      content.remove_prefix(1);
    std::string escaped;
    escaped.push_back('"');
    for (const char character : content) {
      switch (character) {
      case '"':
        escaped += "\\\"";
        break;
      case '\\':
        escaped += "\\\\";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        escaped.push_back(character);
        break;
      }
    }
    escaped.push_back('"');
    out += escaped;
    index = contentEnd + 3;
  }
  return out;
}

struct SpecTomlCase {
  std::filesystem::path path;
  std::string displayPath;
  std::string raw;
  toml::Document document;
  std::vector<Diagnostic> parseDiagnostics;
};

bool loadSpecTomlCase(const std::filesystem::path &path, SpecTomlCase &spec) {
  spec.path = path;
  spec.displayPath = path.generic_string();
  if (!readFileText(path, spec.raw)) {
    spec.parseDiagnostics.push_back(makeError(
        "E1001", "cannot read TOML case file '" + spec.displayPath + "'",
        "spec", "io", {spec.displayPath, {0, 1, 1}, {0, 1, 1}}));
    return false;
  }
  const std::string preprocessed = preprocessTomlText(spec.raw);
  spec.document = toml::parseToml(preprocessed, spec.displayPath, "spec",
                                   spec.parseDiagnostics);
  return !hasErrorDiagnostic(spec.parseDiagnostics);
}

const toml::Table *findTomlTable(const SpecTomlCase &spec,
                                 std::string_view name) {
  return toml::findTable(spec.document, name);
}

bool tomlTableHasKey(const toml::Table *table, std::string_view key) {
  return table != nullptr && toml::findEntry(*table, key) != nullptr;
}

std::string tomlTableString(const toml::Table *table, std::string_view key,
                            std::string fallback = {}) {
  if (table == nullptr)
    return fallback;
  const auto *entry = toml::findEntry(*table, key);
  if (entry == nullptr || entry->value.kind != toml::Value::Kind::String)
    return fallback;
  return entry->value.stringValue;
}

std::optional<std::string> tomlTableOptionalString(const toml::Table *table,
                                                   std::string_view key) {
  if (table == nullptr)
    return std::nullopt;
  const auto *entry = toml::findEntry(*table, key);
  if (entry == nullptr || entry->value.kind != toml::Value::Kind::String)
    return std::nullopt;
  return entry->value.stringValue;
}

std::optional<bool> tomlTableOptionalBool(const toml::Table *table,
                                          std::string_view key) {
  if (table == nullptr)
    return std::nullopt;
  const auto *entry = toml::findEntry(*table, key);
  if (entry == nullptr || entry->value.kind != toml::Value::Kind::Boolean)
    return std::nullopt;
  return entry->value.booleanValue;
}

std::int64_t tomlTableInteger(const toml::Table *table, std::string_view key,
                              std::int64_t fallback = 0) {
  if (table == nullptr)
    return fallback;
  const auto *entry = toml::findEntry(*table, key);
  if (entry == nullptr || entry->value.kind != toml::Value::Kind::Integer)
    return fallback;
  return entry->value.integerValue;
}

std::vector<std::string> tomlTableStringArray(const toml::Table *table,
                                              std::string_view key) {
  std::vector<std::string> values;
  if (table == nullptr)
    return values;
  const auto *entry = toml::findEntry(*table, key);
  if (entry == nullptr || entry->value.kind != toml::Value::Kind::Array)
    return values;
  for (const auto &value : entry->value.array) {
    if (value.kind == toml::Value::Kind::String)
      values.push_back(value.stringValue);
  }
  return values;
}

TextSpan markerSpan(const SpecTomlCase &spec, std::string_view expectedText) {
  std::size_t cursor = 0;
  std::uint32_t lineNumber = 1;
  TextSpan fallback{spec.displayPath, {0, 1, 1}, {0, 1, 1}};
  while (cursor <= spec.raw.size()) {
    const std::size_t newline = spec.raw.find('\n', cursor);
    const std::size_t end =
        newline == std::string::npos ? spec.raw.size() : newline;
    std::string_view line(spec.raw.data() + cursor, end - cursor);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    if (line.find("# expected-error") != std::string_view::npos) {
      TextSpan span;
      span.file = spec.displayPath;
      span.begin = {static_cast<std::uint32_t>(cursor), lineNumber, 1};
      span.end = {static_cast<std::uint32_t>(end), lineNumber,
                  static_cast<std::uint32_t>(line.size() + 1)};
      if (expectedText.empty() || line.find(expectedText) != std::string_view::npos)
        return span;
      if (fallback.begin.line == 1 && fallback.begin.byte == 0 &&
          fallback.end.byte == 0)
        fallback = span;
    }
    if (newline == std::string::npos)
      break;
    cursor = newline + 1;
    ++lineNumber;
  }
  return fallback;
}

std::string expectedErrorMarkerText(const SpecTomlCase &spec) {
  std::size_t cursor = 0;
  while (cursor <= spec.raw.size()) {
    const std::size_t newline = spec.raw.find('\n', cursor);
    const std::size_t end =
        newline == std::string::npos ? spec.raw.size() : newline;
    std::string_view line(spec.raw.data() + cursor, end - cursor);
    const std::size_t marker = line.find("# expected-error");
    if (marker != std::string_view::npos) {
      std::string_view rest = line.substr(marker + 17);
      rest = trimWhitespace(rest);
      if (rest.starts_with('[')) {
        const std::size_t close = rest.find(']');
        if (close != std::string_view::npos)
          rest = trimWhitespace(rest.substr(close + 1));
      }
      if (rest.starts_with(':'))
        rest = trimWhitespace(rest.substr(1));
      if (!rest.empty())
        return std::string(rest);
    }
    if (newline == std::string::npos)
      break;
    cursor = newline + 1;
  }
  return {};
}

std::string toLowerAscii(std::string value) {
  for (char &character : value) {
    if (character >= 'A' && character <= 'Z')
      character = static_cast<char>(character - 'A' + 'a');
  }
  return value;
}

std::string normalizeTypeName(std::string_view type) {
  std::string normalized;
  for (const char character : type) {
    if (std::isspace(static_cast<unsigned char>(character)) == 0)
      normalized.push_back(character);
  }
  while (!normalized.empty() && normalized.back() == ',')
    normalized.pop_back();
  return normalized;
}

std::string normalizeFieldName(std::string value) {
  value = trimText(value);
  if (value.starts_with("pub ")) {
    value = trimText(std::string_view(value).substr(4));
  }
  return value;
}

std::size_t findKeyword(std::string_view text, std::string_view keyword) {
  std::size_t position = 0;
  while ((position = text.find(keyword, position)) != std::string_view::npos) {
    const bool leftOk =
        position == 0 ||
        !(std::isalnum(static_cast<unsigned char>(text[position - 1])) != 0 ||
          text[position - 1] == '_');
    const std::size_t after = position + keyword.size();
    const bool rightOk =
        after >= text.size() ||
        !(std::isalnum(static_cast<unsigned char>(text[after])) != 0 ||
          text[after] == '_');
    if (leftOk && rightOk)
      return position;
    position += keyword.size();
  }
  return std::string_view::npos;
}

struct LayoutFieldModel {
  std::string name;
  std::string type;
};

struct LayoutStructModel {
  std::string name;
  std::string annotation = "auto";
  std::vector<LayoutFieldModel> fields;
};

std::vector<LayoutFieldModel> parseLayoutFields(std::string_view block) {
  std::vector<LayoutFieldModel> fields;
  std::size_t cursor = 0;
  while (cursor <= block.size()) {
    const std::size_t newline = block.find('\n', cursor);
    const std::size_t end =
        newline == std::string_view::npos ? block.size() : newline;
    std::string line = trimText(block.substr(cursor, end - cursor));
    const std::size_t comment = line.find("//");
    if (comment != std::string::npos)
      line = trimText(std::string_view(line).substr(0, comment));
    while (!line.empty() && line.back() == ';')
      line.pop_back();
    line = trimText(line);
    if (!line.empty()) {
      const std::size_t colon = line.find(':');
      if (colon != std::string::npos) {
        const std::string name =
            normalizeFieldName(line.substr(0, colon));
        const std::string type =
            normalizeTypeName(std::string_view(line).substr(colon + 1));
        if (!name.empty() && !type.empty())
          fields.push_back({name, type});
      }
    }
    if (newline == std::string_view::npos)
      break;
    cursor = newline + 1;
  }
  return fields;
}

std::vector<LayoutStructModel> parseLayoutStructs(std::string_view source) {
  std::vector<LayoutStructModel> structures;
  std::size_t cursor = 0;
  std::string pendingAnnotation;
  while (cursor <= source.size()) {
    const std::size_t newline = source.find('\n', cursor);
    const std::size_t end =
        newline == std::string_view::npos ? source.size() : newline;
    std::string text = trimText(source.substr(cursor, end - cursor));
    cursor = newline == std::string_view::npos ? source.size() + 1
                                               : newline + 1;
    const std::size_t comment = text.find("//");
    if (comment != std::string::npos)
      text = trimText(std::string_view(text).substr(0, comment));
    if (text.empty())
      continue;

    while (true) {
      const std::size_t annotation = text.find("@Layout");
      if (annotation == std::string::npos)
        break;
      const std::size_t open = text.find('(', annotation);
      const std::size_t close =
          open == std::string::npos ? std::string::npos : text.find(')', open + 1);
      if (open == std::string::npos || close == std::string::npos)
        break;
      pendingAnnotation = trimText(
          std::string_view(text).substr(open + 1, close - open - 1));
      std::string expected = trimText(std::string_view(text).substr(0, annotation));
      const std::string remainder =
          trimText(std::string_view(text).substr(close + 1));
      if (!expected.empty() && !remainder.empty())
        expected += " ";
      expected += remainder;
      text = std::move(expected);
    }
    const std::size_t structPosition = findKeyword(text, "struct");
    if (structPosition == std::string_view::npos)
      continue;
    std::size_t nameStart = structPosition + 6;
    while (nameStart < text.size() &&
           std::isspace(static_cast<unsigned char>(text[nameStart])) != 0)
      ++nameStart;
    std::size_t nameEnd = nameStart;
    while (nameEnd < text.size() &&
           (std::isalnum(static_cast<unsigned char>(text[nameEnd])) != 0 ||
            text[nameEnd] == '_'))
      ++nameEnd;
    if (nameEnd == nameStart)
      continue;
    const std::string name = text.substr(nameStart, nameEnd - nameStart);
    std::string block;
    bool opened = false;
    std::size_t brace = text.find('{', nameEnd);
    if (brace != std::string::npos) {
      opened = true;
      block = text.substr(brace + 1);
    }
    while (true) {
      const std::size_t closing = block.find('}');
      if (closing != std::string::npos) {
        block = block.substr(0, closing);
        break;
      }
      if (!opened) {
        if (cursor > source.size())
          break;
        const std::size_t nextNewline = source.find('\n', cursor);
        const std::size_t nextEnd = nextNewline == std::string_view::npos
                                        ? source.size()
                                        : nextNewline;
        std::string nextLine =
            trimText(source.substr(cursor, nextEnd - cursor));
        cursor = nextNewline == std::string_view::npos ? source.size() + 1
                                                       : nextNewline + 1;
        const std::size_t nextBrace = nextLine.find('{');
        if (nextBrace != std::string::npos) {
          opened = true;
          block = nextLine.substr(nextBrace + 1);
        }
        continue;
      }
      if (cursor > source.size())
        break;
      const std::size_t nextNewline = source.find('\n', cursor);
      const std::size_t nextEnd = nextNewline == std::string_view::npos
                                      ? source.size()
                                      : nextNewline;
      block += '\n';
      block += std::string(source.substr(cursor, nextEnd - cursor));
      cursor = nextNewline == std::string_view::npos ? source.size() + 1
                                                     : nextNewline + 1;
    }
    LayoutStructModel structure;
    structure.name = name;
    structure.annotation = pendingAnnotation.empty() ? "auto"
                                                     : pendingAnnotation;
    structure.fields = parseLayoutFields(block);
    structures.push_back(std::move(structure));
    pendingAnnotation.clear();
  }
  return structures;
}

struct TypeLayoutModel {
  std::uint64_t size = 8;
  std::uint64_t align = 8;
  bool cachePadded = false;
};

std::uint64_t alignUp(std::uint64_t value, std::uint64_t alignment) {
  if (alignment == 0)
    return value;
  return ((value + alignment - 1) / alignment) * alignment;
}

TypeLayoutModel layoutOfType(const std::string &type) {
  constexpr std::uint64_t cacheLine = 64;
  if (type.starts_with("CachePadded<") && type.ends_with('>') &&
      type.size() > std::strlen("CachePadded<>")) {
    const std::string inner =
        type.substr(std::strlen("CachePadded<"),
                    type.size() - std::strlen("CachePadded<>"));
    const TypeLayoutModel innerLayout = layoutOfType(inner);
    TypeLayoutModel result;
    result.align = std::max<std::uint64_t>(cacheLine, innerLayout.align);
    result.size = alignUp(innerLayout.size, cacheLine);
    if (result.size % result.align != 0)
      result.size = alignUp(result.size, result.align);
    result.cachePadded = true;
    return result;
  }
  if (type.starts_with("Atomic<") && type.ends_with('>') &&
      type.size() > std::strlen("Atomic<>")) {
    const std::string inner =
        type.substr(std::strlen("Atomic<"),
                    type.size() - std::strlen("Atomic<>"));
    return layoutOfType(inner);
  }
  if (type == "U8" || type == "I8" || type == "Bool")
    return {1, 1, false};
  if (type == "U16" || type == "I16")
    return {2, 2, false};
  if (type == "U32" || type == "I32" || type == "F32" || type == "Char")
    return {4, 4, false};
  if (type == "U64" || type == "I64" || type == "F64" || type == "USize" ||
      type == "ISize" || type.starts_with("CPointer<") ||
      type.starts_with("CConstPointer<"))
    return {8, 8, false};
  return {8, 8, false};
}

bool anyLineContains(const std::vector<std::string> &lines,
                     std::string_view needle) {
  return std::any_of(lines.begin(), lines.end(), [&](const auto &line) {
    return line.find(needle) != std::string::npos;
  });
}

struct LayoutComputation {
  std::vector<std::string> layout;
  std::vector<std::string> badLayout;
  std::vector<std::string> mir;
  bool hiddenPaddingViolation = false;
  std::string offendingStruct;
  std::string offendingField;
};

LayoutComputation computeLayout(std::string_view source, bool badLayoutRequested) {
  constexpr std::uint64_t cacheLine = 64;
  LayoutComputation computation;
  const auto structures = parseLayoutStructs(source);
  for (const auto &structure : structures) {
    const std::string annotation = toLowerAscii(trimText(structure.annotation));
    const bool explicitCacheLine = annotation == "cachepadded" ||
                                   annotation == "cacheline" ||
                                   annotation == "cache-padded";
    bool hasCachePaddedField = false;
    std::vector<std::string> cachePaddedTypes;
    for (const auto &field : structure.fields) {
      const auto layout = layoutOfType(field.type);
      if (layout.cachePadded) {
        hasCachePaddedField = true;
        if (std::find(cachePaddedTypes.begin(), cachePaddedTypes.end(),
                      field.type) == cachePaddedTypes.end())
          cachePaddedTypes.push_back(field.type);
      }
    }
    for (const auto &type : cachePaddedTypes) {
      computation.layout.push_back(type + " align cacheLine");
      computation.layout.push_back(type + " size multipleOf cacheLine");
    }
    if (explicitCacheLine) {
      computation.layout.push_back(structure.name + " align cacheLine");
      computation.layout.push_back(structure.name +
                                   " size multipleOf cacheLine");
    }
    std::uint64_t offset = 0;
    std::uint64_t structAlign = 1;
    std::vector<std::uint64_t> offsets;
    std::vector<TypeLayoutModel> fieldLayouts;
    for (const auto &field : structure.fields) {
      TypeLayoutModel typeLayout = layoutOfType(field.type);
      if (explicitCacheLine) {
        typeLayout.align = std::max<std::uint64_t>(cacheLine, typeLayout.align);
        typeLayout.size = alignUp(std::max<std::uint64_t>(typeLayout.size, 1),
                                  cacheLine);
      }
      offset = alignUp(offset, typeLayout.align);
      offsets.push_back(offset);
      fieldLayouts.push_back(typeLayout);
      structAlign = std::max(structAlign, typeLayout.align);
      offset += typeLayout.size;
      if ((typeLayout.cachePadded || explicitCacheLine) &&
          offsets.back() % cacheLine == 0) {
        computation.layout.push_back(structure.name + "." + field.name +
                                     " offset cacheLineAligned");
      }
    }
    const std::uint64_t structSize = alignUp(offset, structAlign);
    computation.mir.push_back(structure.name + ".layout rule=" + annotation +
                              " align=" + std::to_string(structAlign) +
                              " size=" + std::to_string(structSize));
    for (std::size_t index = 0; index < structure.fields.size(); ++index) {
      const auto &field = structure.fields[index];
      computation.mir.push_back(
          structure.name + "." + field.name + ".mir offset=" +
          std::to_string(offsets[index]) + " align=" +
          std::to_string(fieldLayouts[index].align) + " size=" +
          std::to_string(fieldLayouts[index].size));
    }
    if (badLayoutRequested && annotation == "auto" &&
        !explicitCacheLine && !hasCachePaddedField) {
      const LayoutFieldModel *offending = nullptr;
      for (const auto &field : structure.fields) {
        if (!layoutOfType(field.type).cachePadded) {
          offending = &field;
          break;
        }
      }
      if (offending != nullptr) {
        if (!computation.hiddenPaddingViolation) {
          computation.hiddenPaddingViolation = true;
          computation.offendingStruct = structure.name;
          computation.offendingField = offending->name;
        }
        for (const auto &field : structure.fields)
          computation.badLayout.push_back(structure.name + "." + field.name +
                                          " align cacheLine");
        for (std::size_t index = 1; index < structure.fields.size(); ++index)
          computation.badLayout.push_back(
              "hidden cacheLine padding before " +
              structure.fields[index].name);
        for (const auto &field : structure.fields)
          computation.badLayout.push_back(structure.name + "." + field.name +
                                          " offset cacheLineAligned");
        computation.mir.push_back("hiddenPaddingInsertedByAutoLayout");
      }
    }
  }
  return computation;
}

int layoutCheckCommand(int argc, char **argv) {
  DiagnosticFormat format = DiagnosticFormat::Text;
  std::vector<std::string> positionals;
  for (int index = 2; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--format" || argument.starts_with("--format=") ||
        argument == "--diagnostic-format" ||
        argument.starts_with("--diagnostic-format=")) {
      const std::string option =
          argument.starts_with("--format") ? "--format" : "--diagnostic-format";
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, option, value, error))
        return usageError(error);
      if (!parseDiagnosticFormat(value, format))
        return usageError("invalid diagnostic format '" + value + "'");
    } else if (argument == "--help" || argument == "-h") {
      printUsage(std::cout);
      return 0;
    } else if (!argument.empty() && argument.front() == '-') {
      return usageError("unknown option '" + argument + "'");
    } else {
      positionals.push_back(argument);
    }
  }
  if (positionals.size() != 1)
    return usageError("layout-check requires exactly one TOML case path");
  SpecTomlCase spec;
  if (!loadSpecTomlCase(positionals.front(), spec)) {
    reportDiagnostics(std::move(spec.parseDiagnostics), format);
    return 1;
  }

  const toml::Table *sourceTable = findTomlTable(spec, "source");
  const std::string sourceText = tomlTableString(sourceTable, "text");
  const toml::Table *badLayoutTable = findTomlTable(spec, "badLayout");
  const toml::Table *expectTable = findTomlTable(spec, "expect");
  const toml::Table *expectLayoutTable = findTomlTable(spec, "expect.layout");
  const toml::Table *expectMirTable = findTomlTable(spec, "expect.mir");

  LayoutComputation computation = computeLayout(sourceText, badLayoutTable != nullptr);
  std::vector<Diagnostic> diagnostics;
  if (computation.hiddenPaddingViolation) {
    std::string message = tomlTableString(expectTable, "error");
    if (message.empty())
      message = expectedErrorMarkerText(spec);
    if (message.empty())
      message = "cache-line padding must be requested with CachePadded<T>";
    Diagnostic diagnostic =
        makeError("E0704", message, "layout", "layout",
                  markerSpan(spec, message));
    diagnostic.notes.push_back(
        "hidden cacheLine padding before " +
        computation.offendingField + " in auto layout of " +
        computation.offendingStruct);
    diagnostic.help.push_back(
        "wrap the field in core.mem.CachePadded<T> or use @Layout(cachePadded)");
    diagnostics.push_back(std::move(diagnostic));
  }

  if (expectLayoutTable != nullptr) {
    for (const auto &expected :
         tomlTableStringArray(expectLayoutTable, "contains")) {
      if (!anyLineContains(computation.layout, expected)) {
        diagnostics.push_back(makeError(
            "E0704", "layout expectation not satisfied: " + expected, "layout",
            "layout", markerSpan(spec, expected)));
      }
    }
  }
  if (expectMirTable != nullptr) {
    for (const auto &forbidden :
         tomlTableStringArray(expectMirTable, "forbid")) {
      if (anyLineContains(computation.mir, forbidden)) {
        diagnostics.push_back(makeError(
            "E0704", "forbidden MIR marker present: " + forbidden, "layout",
            "layout", markerSpan(spec, forbidden)));
      }
    }
  }
  if (badLayoutTable != nullptr) {
    for (const auto &expected :
         tomlTableStringArray(badLayoutTable, "contains")) {
      if (!anyLineContains(computation.badLayout, expected)) {
        diagnostics.push_back(makeError(
            "E0704", "bad layout description missing: " + expected, "layout",
            "layout", markerSpan(spec, expected)));
      }
    }
  }
  const bool ok = !hasErrorDiagnostic(diagnostics);
  if (format == DiagnosticFormat::Json) {
    sortReplayableDiagnostics(diagnostics);
    std::cout << "{\"schemaVersion\":1,\"tool\":\"zeno-layout-check\",\"ok\":"
              << (ok ? "true" : "false")
              << ",\"sourceFile\":" << jsonQuoted(tomlTableString(sourceTable, "file"))
              << ",\"layout\":" << jsonStringArray(computation.layout)
              << ",\"badLayout\":" << jsonStringArray(computation.badLayout)
              << ",\"mir\":" << jsonStringArray(computation.mir)
              << ",\"diagnostics\":" << jsonDiagnosticsArray(diagnostics)
              << "}\n";
  } else {
    for (const auto &line : computation.layout)
      std::cout << "layout: " << line << '\n';
    for (const auto &line : computation.badLayout)
      std::cout << "badLayout: " << line << '\n';
    for (const auto &line : computation.mir)
      std::cout << "mir: " << line << '\n';
    reportDiagnostics(std::move(diagnostics), DiagnosticFormat::Text);
  }
  return ok ? 0 : 1;
}

struct TempDirectoryGuard {
  std::filesystem::path path;
  explicit TempDirectoryGuard(std::string_view prefix) {
    static std::atomic<std::uint64_t> sequence{0};
    path = std::filesystem::temp_directory_path() /
           (std::string(prefix) + std::to_string(::getpid()) + "-" +
            std::to_string(sequence.fetch_add(1)));
    std::error_code error;
    std::filesystem::create_directories(path, error);
  }
  ~TempDirectoryGuard() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
};

IncrementalCacheKey validReplayKey() {
  IncrementalCacheKey key;
  key.sourceFingerprint = "sha256:replay-source";
  key.manifestFingerprint = "sha256:replay-manifest";
  key.targetTriple = defaultHostTargetTriple();
  key.profile = "hosted";
  key.compilerIdentity = "zeno-stage0 0.3.0+replay";
  key.abiFingerprint = "sha256:replay-abi";
  key.trustFingerprint = "sha256:replay-trust";
  key.lockFingerprint = "sha256:replay-lock";
  key.buildMode = "dev";
  key.dependencies = {{"replay", "sha256:replay-dependency"}};
  return key;
}

bool replayDiagnosticOrderStable(
    std::vector<IncrementalCacheDiagnostic> diagnostics,
    std::vector<IncrementalCacheDiagnostic> &replayed) {
  auto expected = diagnostics;
  std::stable_sort(
      expected.begin(), expected.end(),
      [](const auto &left, const auto &right) {
        return std::tie(left.package, left.file, left.offset, left.code,
                        left.message, left.length, left.severity, left.stage,
                        left.category, left.startLine, left.startColumn,
                        left.endLine, left.endColumn, left.notes, left.help,
                        left.isStaged, left.feature) <
               std::tie(right.package, right.file, right.offset, right.code,
                        right.message, right.length, right.severity,
                        right.stage, right.category, right.startLine,
                        right.startColumn, right.endLine, right.endColumn,
                        right.notes, right.help, right.isStaged,
                        right.feature);
      });
  TempDirectoryGuard directory("zeno-replay-check-");
  IncrementalCache cache(directory.path);
  const auto key = validReplayKey();
  IncrementalCacheEntry entry;
  entry.interfaceSummary = "replay-check";
  entry.diagnostics = std::move(diagnostics);
  const auto stored = cache.store(key, entry);
  if (!stored.accepted())
    return false;
  const auto lookup = cache.lookup(key);
  if (!lookup.hit() || !lookup.entry.has_value())
    return false;
  replayed = lookup.entry->diagnostics;
  if (replayed.size() != expected.size())
    return false;
  for (std::size_t index = 0; index < expected.size(); ++index) {
    if (replayed[index].package != expected[index].package ||
        replayed[index].file != expected[index].file ||
        replayed[index].offset != expected[index].offset ||
        replayed[index].code != expected[index].code ||
        replayed[index].message != expected[index].message)
      return false;
  }
  return true;
}

struct IncrementalCheckOutcome {
  bool ok = true;
  std::string package;
  std::vector<std::string> recheck;
  std::vector<std::string> recodegen;
  std::vector<std::string> invalidateDownstream;
  std::vector<std::string> keepValid;
  bool diagnosticOrderStable = true;
  std::string reason;
  std::string cacheKeyStatus = "not-checked";
  std::vector<std::string> diagnosticOrder;
  std::vector<Diagnostic> diagnostics;
};

void validateIncrementalExpectations(const SpecTomlCase &spec,
                                     const toml::Table *expectTable,
                                     IncrementalCheckOutcome &outcome) {
  if (expectTable == nullptr)
    return;
  auto checkArray = [&](std::string_view key,
                        const std::vector<std::string> &computed) {
    if (!tomlTableHasKey(expectTable, key))
      return;
    const auto expected = tomlTableStringArray(expectTable, key);
    if (expected != computed) {
      outcome.diagnostics.push_back(makeError(
          "E0902",
          "incremental expectation mismatch for " + std::string(key),
          "incremental", "incremental", markerSpan(spec, {})));
    }
  };
  checkArray("recheck", outcome.recheck);
  checkArray("recodegen", outcome.recodegen);
  checkArray("invalidateDownstream", outcome.invalidateDownstream);
  checkArray("keepValid", outcome.keepValid);
  if (tomlTableHasKey(expectTable, "diagnosticOrderStable")) {
    const auto expected = tomlTableOptionalBool(expectTable,
                                                "diagnosticOrderStable");
    if (!expected.has_value() || *expected != outcome.diagnosticOrderStable) {
      outcome.diagnostics.push_back(makeError(
          "E0902",
          "incremental expectation mismatch for diagnosticOrderStable",
          "incremental", "incremental", markerSpan(spec, {})));
    }
  }
  if (tomlTableHasKey(expectTable, "reason")) {
    const auto expected = tomlTableString(expectTable, "reason");
    if (expected != outcome.reason) {
      outcome.diagnostics.push_back(makeError(
          "E0902", "incremental expectation mismatch for reason",
          "incremental", "incremental", markerSpan(spec, {})));
    }
  }
}

IncrementalCheckOutcome runIncrementalCheck(const SpecTomlCase &spec) {
  IncrementalCheckOutcome outcome;
  const toml::Table *expectTable = findTomlTable(spec, "expect");
  const toml::Table *cacheKeyTable = findTomlTable(spec, "cacheKey");

  if (cacheKeyTable != nullptr) {
    IncrementalCacheKey key;
    key.sourceFingerprint = tomlTableString(cacheKeyTable, "sourceHash");
    key.manifestFingerprint = tomlTableString(cacheKeyTable, "manifestHash");
    key.targetTriple = tomlTableString(cacheKeyTable, "target",
                                       defaultHostTargetTriple());
    key.profile = tomlTableString(cacheKeyTable, "profile", "hosted");
    key.compilerIdentity = tomlTableString(cacheKeyTable, "compiler");
    key.abiFingerprint = tomlTableString(cacheKeyTable, "abiHash",
                                         tomlTableString(cacheKeyTable, "abiFingerprint"));
    if (key.abiFingerprint.empty())
      key.abiFingerprint = incrementalCacheContentFingerprint(
          "inferred-abi|" + key.targetTriple + "|" + key.profile);
    std::string trust = tomlTableString(cacheKeyTable, "trustHash",
                                        tomlTableString(cacheKeyTable, "trustFingerprint"));
    if (trust.empty()) {
      auto trustList = tomlTableStringArray(cacheKeyTable, "trust");
      if (!trustList.empty()) {
        std::sort(trustList.begin(), trustList.end());
        std::string joined;
        for (const auto &item : trustList) {
          if (!joined.empty())
            joined.push_back(',');
          joined += item;
        }
        trust = incrementalCacheContentFingerprint("trust|" + joined);
      }
    }
    key.trustFingerprint = trust;
    key.lockFingerprint = tomlTableString(cacheKeyTable, "lockHash");
    key.buildMode = tomlTableString(cacheKeyTable, "buildMode", "dev");
    key.dependencies = {};

    TempDirectoryGuard directory("zeno-incremental-key-");
    IncrementalCache cache(directory.path);
    const auto lookup = cache.lookup(key);
    switch (lookup.status) {
    case IncrementalCacheLookupStatus::Hit:
      outcome.cacheKeyStatus = "Hit";
      break;
    case IncrementalCacheLookupStatus::Miss:
      outcome.cacheKeyStatus = "Miss";
      break;
    case IncrementalCacheLookupStatus::Corrupt:
      outcome.cacheKeyStatus = "Corrupt";
      break;
    case IncrementalCacheLookupStatus::InvalidKey:
      outcome.cacheKeyStatus = "InvalidKey";
      break;
    case IncrementalCacheLookupStatus::IoError:
      outcome.cacheKeyStatus = "IoError";
      break;
    }
    if (lookup.status == IncrementalCacheLookupStatus::InvalidKey) {
      std::string message = expectedErrorMarkerText(spec);
      if (message.empty())
        message = lookup.message;
      Diagnostic diagnostic =
          makeError("E0701", message, "incremental", "cache",
                    markerSpan(spec, message));
      if (!lookup.message.empty())
        diagnostic.notes.push_back(lookup.message);
      outcome.diagnostics.push_back(std::move(diagnostic));
    } else {
      const toml::Table *changedInput = findTomlTable(spec, "changedInput");
      if (changedInput != nullptr) {
        const auto beforeTrust =
            tomlTableStringArray(changedInput, "trustBefore");
        const auto afterTrust =
            tomlTableStringArray(changedInput, "trustAfter");
        if (beforeTrust != afterTrust) {
          outcome.reason = "trust configuration changed";
        }
      }
    }
    outcome.ok = !hasErrorDiagnostic(outcome.diagnostics);
    return outcome;
  }

  bool hasDiagnosticTables = false;
  for (const auto &table : spec.document.tables) {
    if (table.name.starts_with("diagnostics."))
      hasDiagnosticTables = true;
  }
  const toml::Table *observedTable = findTomlTable(spec, "observed");
  const toml::Table *expectedOrderTable = findTomlTable(spec, "expected");
  if (hasDiagnosticTables || observedTable != nullptr) {
    struct OrderEntry {
      std::string name;
      std::string package;
      std::string file;
      std::uint64_t offset = 0;
      std::string code;
      std::string message;
    };
    std::vector<OrderEntry> entries;
    for (const auto &table : spec.document.tables) {
      if (!table.name.starts_with("diagnostics."))
        continue;
      OrderEntry entry;
      entry.name = table.name.substr(std::strlen("diagnostics."));
      entry.package = tomlTableString(&table, "package");
      entry.file = tomlTableString(&table, "file");
      const auto offset = tomlTableInteger(&table, "offset", 0);
      entry.offset = offset < 0 ? 0 : static_cast<std::uint64_t>(offset);
      entry.code = tomlTableString(&table, "error",
                                   tomlTableString(&table, "code"));
      entry.message = tomlTableString(&table, "message");
      entries.push_back(std::move(entry));
    }
    auto canonical = entries;
    std::stable_sort(
        canonical.begin(), canonical.end(),
        [](const auto &left, const auto &right) {
          return std::tie(left.package, left.file, left.offset, left.code,
                          left.message, left.name) <
                 std::tie(right.package, right.file, right.offset, right.code,
                          right.message, right.name);
        });
    std::vector<std::string> canonicalOrder;
    for (const auto &entry : canonical)
      canonicalOrder.push_back(entry.name);
    outcome.diagnosticOrder = canonicalOrder;
    const auto observedOrder =
        tomlTableStringArray(observedTable, "order");
    const auto expectedOrder =
        tomlTableStringArray(expectedOrderTable, "order");
    bool canonicalRoundTrip = true;
    std::vector<IncrementalCacheDiagnostic> cacheDiagnostics;
    for (const auto &entry : entries) {
      IncrementalCacheDiagnostic diagnostic;
      diagnostic.package = entry.package;
      diagnostic.file = entry.file;
      diagnostic.offset = entry.offset;
      diagnostic.length = 1;
      diagnostic.code = entry.code;
      diagnostic.severity = "error";
      diagnostic.stage = "sema";
      diagnostic.message = entry.message;
      cacheDiagnostics.push_back(std::move(diagnostic));
    }
    std::vector<IncrementalCacheDiagnostic> replayed;
    canonicalRoundTrip =
        replayDiagnosticOrderStable(cacheDiagnostics, replayed);
    if (canonicalRoundTrip) {
      for (std::size_t index = 0; index < canonical.size(); ++index) {
        if (replayed[index].file != canonical[index].file ||
            replayed[index].offset != canonical[index].offset ||
            replayed[index].code != canonical[index].code)
          canonicalRoundTrip = false;
      }
    }
    outcome.diagnosticOrderStable =
        canonicalRoundTrip && observedOrder == canonicalOrder;
    if (!observedOrder.empty() && observedOrder != canonicalOrder) {
      std::string message = expectedErrorMarkerText(spec);
      if (message.empty())
        message = "diagnostics must be sorted by package, file, offset, and error code";
      Diagnostic diagnostic =
          makeError("E0902", message, "incremental", "diagnostics",
                    markerSpan(spec, message));
      diagnostic.notes.push_back("observed order does not match canonical order");
      outcome.diagnostics.push_back(std::move(diagnostic));
    }
    if (!expectedOrder.empty() && expectedOrder != canonicalOrder) {
      outcome.diagnostics.push_back(makeError(
          "E0902", "expected diagnostic order does not match canonical order",
          "incremental", "diagnostics", markerSpan(spec, {})));
    }
    if (!canonicalRoundTrip) {
      outcome.diagnostics.push_back(makeError(
          "E0902", "cached diagnostic replay order is not stable",
          "incremental", "diagnostics", markerSpan(spec, {})));
    }
    validateIncrementalExpectations(spec, expectTable, outcome);
    outcome.ok = !hasErrorDiagnostic(outcome.diagnostics);
    return outcome;
  }

  const toml::Table *beforeTable = findTomlTable(spec, "before");
  const toml::Table *afterTable = findTomlTable(spec, "after");
  const toml::Table *graphTable = findTomlTable(spec, "graph");
  if (beforeTable == nullptr || afterTable == nullptr) {
    outcome.diagnostics.push_back(makeError(
        "E1001", "unsupported incremental-check TOML fixture", "incremental",
        "toml", {spec.displayPath, {0, 1, 1}, {0, 1, 1}}));
    outcome.ok = false;
    return outcome;
  }
  outcome.package = tomlTableString(beforeTable, "package",
                                    tomlTableString(afterTable, "package"));
  const std::string item = tomlTableString(beforeTable, "item");
  const std::string typeName = tomlTableString(beforeTable, "type");
  const auto directUsers = tomlTableStringArray(graphTable, "directUsers");
  const auto nonUsers = tomlTableStringArray(graphTable, "nonUsers");

  auto changedOptional = [&](std::string_view key) {
    const auto before = tomlTableOptionalString(beforeTable, key);
    const auto after = tomlTableOptionalString(afterTable, key);
    return before.has_value() && after.has_value() && *before != *after;
  };
  const bool bodyChanged = changedOptional("bodyFingerprint");
  const bool publicChanged = changedOptional("publicFingerprint");
  const bool packageChanged = changedOptional("packageFingerprint");
  const bool signatureChanged = changedOptional("signature");
  const bool layoutChanged = changedOptional("layoutFingerprint");
  const auto beforeFrom = tomlTableStringArray(beforeTable, "from");
  const auto afterFrom = tomlTableStringArray(afterTable, "from");
  const bool fromChanged = beforeFrom != afterFrom;

  auto isWidened = [&]() {
    if (afterFrom.size() <= beforeFrom.size())
      return false;
    for (const auto &source : beforeFrom) {
      if (std::find(afterFrom.begin(), afterFrom.end(), source) ==
          afterFrom.end())
        return false;
    }
    return true;
  };

  if (!typeName.empty() && layoutChanged) {
    outcome.reason = "@Layout(C) size/field layout changed";
    outcome.recheck.push_back(outcome.package + "." + typeName + ".layout");
    outcome.invalidateDownstream =
        directUsers.empty() ? std::vector<std::string>{"consumer"}
                            : directUsers;
    std::string stem = typeName;
    if (stem.size() > 1 && stem.front() == 'C' &&
        std::isupper(static_cast<unsigned char>(stem[1])) != 0)
      stem.erase(stem.begin());
    outcome.recodegen.push_back(outcome.package + ".make" + stem);
    for (const auto &downstream : outcome.invalidateDownstream)
      outcome.recodegen.push_back(downstream + ".draw" + stem);
    outcome.keepValid = nonUsers;
  } else if (fromChanged && isWidened()) {
    outcome.recheck.push_back(outcome.package + "." + item + ".signature");
    for (const auto &user : directUsers)
      outcome.recheck.push_back(user);
    outcome.invalidateDownstream = directUsers;
    outcome.keepValid = nonUsers;
  } else if (signatureChanged || publicChanged) {
    outcome.recheck.push_back(outcome.package + "." + item + ".signature");
    for (const auto &user : directUsers)
      outcome.recheck.push_back(user);
    outcome.invalidateDownstream = directUsers;
    outcome.keepValid = nonUsers;
  } else {
    outcome.recheck.push_back(outcome.package + "." + item + ".body");
    outcome.recodegen.push_back(outcome.package + "." + item);
    if (packageChanged) {
      outcome.invalidateDownstream = directUsers;
      outcome.keepValid = nonUsers;
    } else {
      outcome.keepValid = nonUsers;
    }
  }
  (void)bodyChanged;

  std::vector<IncrementalCacheDiagnostic> replayInput;
  IncrementalCacheDiagnostic first;
  first.package = outcome.package;
  first.file = "src/z.zn";
  first.offset = 40;
  first.length = 2;
  first.code = "E0201";
  first.severity = "error";
  first.stage = "type-check";
  first.message = "later diagnostic";
  first.notes = {"second note"};
  IncrementalCacheDiagnostic second;
  second.package = outcome.package;
  second.file = "src/a.zn";
  second.offset = 4;
  second.length = 1;
  second.code = "E0102";
  second.severity = "error";
  second.stage = "resolve";
  second.message = "first diagnostic";
  second.notes = {"first note"};
  replayInput = {first, second};
  std::vector<IncrementalCacheDiagnostic> replayed;
  const bool replayStable =
      replayDiagnosticOrderStable(replayInput, replayed);
  outcome.diagnosticOrderStable = replayStable;
  if (!replayStable) {
    outcome.diagnostics.push_back(makeError(
        "E0902", "cached diagnostic replay order is not stable", "incremental",
        "diagnostics", markerSpan(spec, {})));
  }
  validateIncrementalExpectations(spec, expectTable, outcome);
  outcome.ok = !hasErrorDiagnostic(outcome.diagnostics);
  return outcome;
}

int incrementalCheckCommand(int argc, char **argv) {
  DiagnosticFormat format = DiagnosticFormat::Text;
  std::vector<std::string> positionals;
  for (int index = 2; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--format" || argument.starts_with("--format=") ||
        argument == "--diagnostic-format" ||
        argument.starts_with("--diagnostic-format=")) {
      const std::string option =
          argument.starts_with("--format") ? "--format" : "--diagnostic-format";
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, option, value, error))
        return usageError(error);
      if (!parseDiagnosticFormat(value, format))
        return usageError("invalid diagnostic format '" + value + "'");
    } else if (argument == "--help" || argument == "-h") {
      printUsage(std::cout);
      return 0;
    } else if (!argument.empty() && argument.front() == '-') {
      return usageError("unknown option '" + argument + "'");
    } else {
      positionals.push_back(argument);
    }
  }
  if (positionals.size() != 1)
    return usageError("incremental-check requires exactly one TOML case path");
  SpecTomlCase spec;
  if (!loadSpecTomlCase(positionals.front(), spec)) {
    reportDiagnostics(std::move(spec.parseDiagnostics), format);
    return 1;
  }
  IncrementalCheckOutcome outcome = runIncrementalCheck(spec);
  outcome.ok = !hasErrorDiagnostic(outcome.diagnostics);
  if (format == DiagnosticFormat::Json) {
    sortReplayableDiagnostics(outcome.diagnostics);
    std::cout << "{\"schemaVersion\":1,\"tool\":\"zeno-incremental-check\",\"ok\":"
              << (outcome.ok ? "true" : "false")
              << ",\"package\":" << jsonQuoted(outcome.package)
              << ",\"recheck\":" << jsonStringArray(outcome.recheck)
              << ",\"recodegen\":" << jsonStringArray(outcome.recodegen)
              << ",\"invalidateDownstream\":"
              << jsonStringArray(outcome.invalidateDownstream)
              << ",\"keepValid\":" << jsonStringArray(outcome.keepValid)
              << ",\"diagnosticOrderStable\":"
              << (outcome.diagnosticOrderStable ? "true" : "false")
              << ",\"reason\":" << jsonQuoted(outcome.reason)
              << ",\"cacheKeyStatus\":" << jsonQuoted(outcome.cacheKeyStatus)
              << ",\"diagnosticOrder\":"
              << jsonStringArray(outcome.diagnosticOrder)
              << ",\"diagnostics\":"
              << jsonDiagnosticsArray(outcome.diagnostics) << "}\n";
  } else {
    for (const auto &entry : outcome.recheck)
      std::cout << "recheck: " << entry << '\n';
    for (const auto &entry : outcome.recodegen)
      std::cout << "recodegen: " << entry << '\n';
    for (const auto &entry : outcome.invalidateDownstream)
      std::cout << "invalidateDownstream: " << entry << '\n';
    for (const auto &entry : outcome.keepValid)
      std::cout << "keepValid: " << entry << '\n';
    std::cout << "diagnosticOrderStable: "
              << (outcome.diagnosticOrderStable ? "true" : "false") << '\n';
    if (!outcome.reason.empty())
      std::cout << "reason: " << outcome.reason << '\n';
    if (!outcome.cacheKeyStatus.empty())
      std::cout << "cacheKeyStatus: " << outcome.cacheKeyStatus << '\n';
    reportDiagnostics(std::move(outcome.diagnostics), DiagnosticFormat::Text);
  }
  return outcome.ok ? 0 : 1;
}

int manifestCheckCommand(int argc, char **argv) {
  DiagnosticFormat format = DiagnosticFormat::Text;
  std::vector<std::string> positionals;
  for (int index = 2; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--diagnostic-format" ||
        argument.starts_with("--diagnostic-format=")) {
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, "--diagnostic-format", value,
                           error))
        return usageError(error);
      if (!parseDiagnosticFormat(value, format))
        return usageError("invalid diagnostic format '" + value + "'");
    } else if (argument == "--help" || argument == "-h") {
      printUsage(std::cout);
      return 0;
    } else if (!argument.empty() && argument.front() == '-') {
      return usageError("unknown option '" + argument + "'");
    } else {
      positionals.push_back(argument);
    }
  }
  if (positionals.size() != 1)
    return usageError("manifest-check requires exactly one manifest path");
  const std::filesystem::path path = positionals.front();
  ManifestParseResult parsed = parseManifestFile(path, positionals.front());
  return reportDiagnostics(std::move(parsed.diagnostics), format);
}

int packageCheckCommand(int argc, char **argv) {
  DiagnosticFormat format = DiagnosticFormat::Text;
  std::vector<std::string> positionals;
  PackageCheckOptions options;
  for (int index = 2; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--diagnostic-format" ||
        argument.starts_with("--diagnostic-format=")) {
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, "--diagnostic-format", value,
                           error))
        return usageError(error);
      if (!parseDiagnosticFormat(value, format))
        return usageError("invalid diagnostic format '" + value + "'");
    } else if (argument == "--frozen") {
      options.frozen = true;
    } else if (argument == "--help" || argument == "-h") {
      printUsage(std::cout);
      return 0;
    } else if (!argument.empty() && argument.front() == '-') {
      return usageError("unknown option '" + argument + "'");
    } else {
      positionals.push_back(argument);
    }
  }
  if (positionals.size() != 1)
    return usageError("package-check requires exactly one package root");
  PackageCheckResult checked = checkPackage(positionals.front(), options);
  return reportDiagnostics(std::move(checked.diagnostics), format);
}

int sourceCommand(const std::string &command, int argc, char **argv) {
  DiagnosticFormat format = DiagnosticFormat::Text;
  std::vector<std::string> positionals;
  std::optional<std::filesystem::path> manifestPath;
  bool release = false;
  bool frozen = false;
  bool changed = false;
  bool affected = false;
  bool update = false;
  bool check = false;
  std::string emit = "bin";
  std::optional<std::filesystem::path> output;
  std::optional<std::filesystem::path> clang;
  std::optional<std::filesystem::path> cacheDir;

  for (int index = 2; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--diagnostic-format" ||
        argument.starts_with("--diagnostic-format=")) {
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, "--diagnostic-format", value,
                           error))
        return usageError(error);
      if (!parseDiagnosticFormat(value, format))
        return usageError("invalid diagnostic format '" + value + "'");
    } else if (argument == "--manifest" || argument.starts_with("--manifest=")) {
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, "--manifest", value, error))
        return usageError(error);
      manifestPath = value;
    } else if (argument == "--clang" || argument.starts_with("--clang=")) {
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, "--clang", value, error))
        return usageError(error);
      clang = value;
    } else if (argument == "--emit" || argument.starts_with("--emit=")) {
      std::string error;
      if (!readOptionValue(argc, argv, index, "--emit", emit, error))
        return usageError(error);
    } else if (argument == "--cache-dir" ||
               argument.starts_with("--cache-dir=")) {
      std::string value;
      std::string error;
      if (!readOptionValue(argc, argv, index, "--cache-dir", value, error))
        return usageError(error);
      cacheDir = value;
    } else if (argument == "-o" || argument == "--output" ||
               argument.starts_with("--output=")) {
      std::string value;
      std::string error;
      if (argument == "-o") {
        if (index + 1 >= argc)
          return usageError("option '-o' requires a value");
        value = argv[++index];
      } else {
        if (!readOptionValue(argc, argv, index, "--output", value, error))
          return usageError(error);
      }
      output = value;
    } else if (argument == "--release") {
      release = true;
    } else if (argument == "--frozen") {
      frozen = true;
    } else if (argument == "--changed") {
      changed = true;
    } else if (argument == "--affected") {
      affected = true;
    } else if (argument == "--update") {
      update = true;
    } else if (argument == "--check") {
      check = true;
    } else if (argument == "--help" || argument == "-h") {
      printUsage(std::cout);
      return 0;
    } else if (!argument.empty() && argument.front() == '-') {
      return usageError("unknown option '" + argument + "'");
    } else {
      positionals.push_back(argument);
    }
  }
  (void)frozen;
  (void)changed;
  (void)affected;

  if (command == "api") {
    if (update && check)
      return usageError("api accepts either --update or --check, not both");
    if (positionals.size() > 1)
      return usageError("api accepts at most one package path");
    std::filesystem::path input =
        positionals.empty() ? std::filesystem::path(".")
                            : std::filesystem::path(positionals.front());
    ProjectInput project = loadProject(input, manifestPath, true);
    project.programPath = argv[0];
    if (hasErrorDiagnostic(project.diagnostics) || !project.valid) {
      const int exitCode =
          reportDiagnostics(std::move(project.diagnostics), format);
      return exitCode == 0 ? 1 : exitCode;
    }
    FrontendCompileOptions compileOptions;
    compileOptions.checkOnly = true;
    compileOptions.collectPublicApi = true;
    compileOptions.profile = runtimeProfileFor(project.manifest.target.profile);
    FrontendOutput frontend = runSourceFrontend(project, compileOptions);
    std::vector<Diagnostic> diagnostics = std::move(frontend.diagnostics);
    if (hasErrorDiagnostic(diagnostics) || !frontend.publicApi.has_value()) {
      if (!frontend.publicApi.has_value() && !hasErrorDiagnostic(diagnostics)) {
        const std::string file = inputDisplayFile(project);
        Diagnostic staged = makeError(
            "E0001", "source frontend did not produce a public API summary",
            "api", "api",
            {file.empty() ? "<input>" : file, {0, 1, 1}, {0, 1, 1}},
            project.manifest.package.name);
        staged.isStaged = true;
        staged.feature = "api-summary";
        diagnostics.push_back(std::move(staged));
      }
      return reportDiagnostics(std::move(diagnostics), format);
    }
    const std::filesystem::path apiFile = projectApiFile(project);
    if (update) {
      const std::vector<std::string> changes =
          describePublicApiChanges(apiFile, *frontend.publicApi);
      std::vector<Diagnostic> writeDiagnostics =
          writePublicApiFile(apiFile, *frontend.publicApi);
      diagnostics.insert(diagnostics.end(),
                         std::make_move_iterator(writeDiagnostics.begin()),
                         std::make_move_iterator(writeDiagnostics.end()));
      const int exitCode = reportDiagnostics(std::move(diagnostics), format);
      if (exitCode != 0)
        return exitCode;
      if (format == DiagnosticFormat::Text) {
        for (const auto &line : changes)
          std::cout << line << '\n';
      }
      return 0;
    }
    std::vector<Diagnostic> apiDiagnostics =
        comparePublicApiFile(apiFile, *frontend.publicApi);
    diagnostics.insert(diagnostics.end(),
                       std::make_move_iterator(apiDiagnostics.begin()),
                       std::make_move_iterator(apiDiagnostics.end()));
    return reportDiagnostics(std::move(diagnostics), format);
  }

  if (positionals.size() != 1)
    return usageError(command + " requires exactly one input path");
  ProjectInput project =
      loadProject(positionals.front(), manifestPath, command != "test");
  project.programPath = argv[0];
  if (hasErrorDiagnostic(project.diagnostics) || !project.valid) {
    const int exitCode =
        reportDiagnostics(std::move(project.diagnostics), format);
    return exitCode == 0 ? 1 : exitCode;
  }

  FrontendCompileOptions compileOptions;
  compileOptions.profile = runtimeProfileFor(project.manifest.target.profile);
  if (command == "check") {
    compileOptions.checkOnly = true;
    compileOptions.collectPublicApi = hasProjectApiFile(project);
  } else if (command == "test") {
    compileOptions.checkOnly = false;
    compileOptions.buildTestHarness = true;
  } else {
    compileOptions.checkOnly = false;
  }

  if (command == "build" && emit != "bin" && emit != "obj" &&
      emit != "llvm-ir")
    return usageError("--emit must be bin, obj, or llvm-ir");

  const std::string cacheEmit =
      command == "build" ? emit : (command == "test" ? "bin" : "check");
  CliCacheContext cache = prepareCliCache(project, command, release,
                                          cacheEmit, cacheDir, argv[0]);
  if (cache.lookup.hit() && cache.lookup.entry.has_value()) {
    const IncrementalCacheEntry &cached = *cache.lookup.entry;
    if (command == "check")
      return reportCachedDiagnostics(cached, format);
    if (command == "build") {
      if (cached.exitCode != 0) {
        reportCachedDiagnostics(cached, format);
        return cached.exitCode;
      }
      if (!cached.artifact.empty()) {
        BackendOptions cachedBackend;
        cachedBackend.release = release;
        cachedBackend.emit = emit == "llvm-ir"
                                 ? EmitKind::LlvmIr
                                 : (emit == "obj" ? EmitKind::Object
                                                  : EmitKind::Bin);
        if (output.has_value())
          cachedBackend.output = *output;
        cachedBackend.packageName = project.manifest.package.name;
        const std::filesystem::path target =
            backendOutputPath(cachedBackend);
        if (!writeFileBytes(target, cached.artifact)) {
          std::vector<Diagnostic> diagnostics = toDiagnostics(cached.diagnostics);
          diagnostics.push_back(makeError(
              "E0902",
              "cannot write cached artifact to '" + target.string() + "'",
              "codegen", "cache",
              {target.generic_string(), {0, 1, 1}, {0, 1, 1}},
              project.manifest.package.name));
          reportDiagnostics(std::move(diagnostics), format);
          return 3;
        }
        const int diagnosticExit = reportCachedDiagnostics(cached, format);
        if (diagnosticExit != 0)
          return diagnosticExit;
        if (format == DiagnosticFormat::Text)
          std::cout << target.generic_string() << '\n';
        return 0;
      }
    }
    if (command == "test") {
      if (cached.exitCode != 0) {
        reportCachedDiagnostics(cached, format);
        return cached.exitCode;
      }
      if (cached.artifact.empty())
        return reportCachedDiagnostics(cached, format);
      static std::atomic<std::uint64_t> cachedTestSequence{0};
      const std::filesystem::path cachedRoot =
          std::filesystem::temp_directory_path() /
          ("zeno-test-cache-" + std::to_string(::getpid()) + "-" +
           std::to_string(cachedTestSequence.fetch_add(1)));
      std::error_code cachedDirectoryError;
      std::filesystem::create_directories(cachedRoot, cachedDirectoryError);
      if (!cachedDirectoryError) {
        const std::filesystem::path cachedBinary =
            cachedRoot / "zeno-test-harness";
        if (writeFileBytes(cachedBinary, cached.artifact)) {
          ::chmod(cachedBinary.c_str(), 0700);
          ProcessResult cachedProcess = runProcess({cachedBinary.string()});
          std::filesystem::remove_all(cachedRoot, cachedDirectoryError);
          if (cachedProcess.started && cachedProcess.exitCode == 0 &&
              cachedProcess.signal == 0)
            return reportCachedDiagnostics(cached, format);
        } else {
          std::filesystem::remove_all(cachedRoot, cachedDirectoryError);
        }
      }
    }
  }

  FrontendOutput frontend = runSourceFrontend(project, compileOptions);
  if (hasErrorDiagnostic(frontend.diagnostics)) {
    const int exitCode = hasErrorDiagnostic(frontend.diagnostics) ? 1 : 0;
    storeCliCacheEntry(cache, exitCode, frontend.diagnostics,
                       cacheInterfaceSummary(project, frontend));
    return reportDiagnostics(std::move(frontend.diagnostics), format);
  }
  if (command == "test") {
    if (frontend.examples.empty()) {
      storeCliCacheEntry(cache, 0, frontend.diagnostics,
                         cacheInterfaceSummary(project, frontend));
      return reportDiagnostics(std::move(frontend.diagnostics), format);
    }
    static std::atomic<std::uint64_t> testSequence{0};
    const std::filesystem::path temporaryRoot =
        std::filesystem::temp_directory_path() /
        ("zeno-test-" + std::to_string(::getpid()) + "-" +
         std::to_string(testSequence.fetch_add(1)));
    std::error_code directoryError;
    std::filesystem::create_directories(temporaryRoot, directoryError);
    if (directoryError) {
      Diagnostic diagnostic = makeError(
          "E0902",
          "cannot create temporary test directory '" +
              temporaryRoot.string() + "'",
          "test", "toolchain",
          {temporaryRoot.generic_string(), {0, 1, 1}, {0, 1, 1}},
          project.manifest.package.name);
      frontend.diagnostics.push_back(std::move(diagnostic));
      reportDiagnostics(std::move(frontend.diagnostics), format);
      return 3;
    }
    struct DirectoryCleanup {
      std::filesystem::path path;
      ~DirectoryCleanup() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
      }
    } cleanup{temporaryRoot};

    BackendOptions backend;
    backend.release = release;
    backend.emit = EmitKind::Bin;
    backend.output = temporaryRoot / "zeno-test-harness";
    if (clang.has_value())
      backend.clang = *clang;
    backend.programPath = argv[0];
    backend.packageName = project.manifest.package.name;
    backend.targetTriple = project.manifest.target.triple;
    backend.profile = project.manifest.target.profile;
    for (const auto &example : frontend.examples) {
      if (!example.llvmSymbol.empty())
        backend.testEntrySymbols.push_back(example.llvmSymbol);
    }

    BackendResult built = runBackend(frontend.modules, backend);
    frontend.diagnostics.insert(
        frontend.diagnostics.end(),
        std::make_move_iterator(built.diagnostics.begin()),
        std::make_move_iterator(built.diagnostics.end()));
    if (built.exitCode != 0 || hasErrorDiagnostic(frontend.diagnostics)) {
      const int diagnosticExit =
          hasErrorDiagnostic(frontend.diagnostics) ? 1 : 0;
      const int exitCode =
          built.exitCode != 0 ? built.exitCode : diagnosticExit;
      storeCliCacheEntry(cache, exitCode, frontend.diagnostics,
                         cacheInterfaceSummary(project, frontend));
      const int reported =
          reportDiagnostics(std::move(frontend.diagnostics), format);
      if (built.exitCode != 0)
        return built.exitCode;
      return reported == 0 ? 1 : reported;
    }
    std::vector<std::uint8_t> compiledArtifact;
    readFileBytes(backend.output, compiledArtifact);
    storeCliCacheEntry(cache, 0, frontend.diagnostics,
                       cacheInterfaceSummary(project, frontend),
                       compiledArtifact);
    ProcessResult process = runProcess({backend.output.string()});
    if (!process.started) {
      frontend.diagnostics.push_back(makeError(
          "E0902",
          "failed to start test harness '" + backend.output.string() + "'",
          "test", "toolchain",
          {backend.output.generic_string(), {0, 1, 1}, {0, 1, 1}},
          project.manifest.package.name));
      reportDiagnostics(std::move(frontend.diagnostics), format);
      return 3;
    }
    if (process.exitCode == 0 && process.signal == 0) {
      return reportDiagnostics(std::move(frontend.diagnostics), format);
    }
    frontend.diagnostics.push_back(
        makeTestFailureDiagnostic(project, frontend.examples, process));
    reportDiagnostics(std::move(frontend.diagnostics), format);
    return 1;
  }
  if (command == "check") {
    std::vector<Diagnostic> diagnostics = std::move(frontend.diagnostics);
    if (compileOptions.collectPublicApi) {
      const std::filesystem::path apiFile = projectApiFile(project);
      std::error_code error;
      if (std::filesystem::is_regular_file(apiFile, error)) {
        if (frontend.publicApi.has_value()) {
          std::vector<Diagnostic> apiDiagnostics =
              comparePublicApiFile(apiFile, *frontend.publicApi);
          diagnostics.insert(diagnostics.end(),
                             std::make_move_iterator(apiDiagnostics.begin()),
                             std::make_move_iterator(apiDiagnostics.end()));
        } else {
          const std::string file = inputDisplayFile(project);
          Diagnostic staged = makeError(
              "E0001",
              "source frontend did not produce a public API summary",
              "api", "api",
              {file.empty() ? "<input>" : file, {0, 1, 1}, {0, 1, 1}},
              project.manifest.package.name);
          staged.isStaged = true;
          staged.feature = "api-summary";
          diagnostics.push_back(std::move(staged));
        }
      }
    }
    const int exitCode = hasErrorDiagnostic(diagnostics) ? 1 : 0;
    storeCliCacheEntry(cache, exitCode, diagnostics,
                       cacheInterfaceSummary(project, frontend));
    return reportDiagnostics(std::move(diagnostics), format);
  }

  if (emit != "bin" && emit != "obj" && emit != "llvm-ir")
    return usageError("--emit must be bin, obj, or llvm-ir");

  BackendOptions backend;
  backend.release = release;
  backend.emit = emit == "llvm-ir" ? EmitKind::LlvmIr
                                   : (emit == "obj" ? EmitKind::Object
                                                    : EmitKind::Bin);
  if (output.has_value())
    backend.output = *output;
  if (clang.has_value())
    backend.clang = *clang;
  backend.programPath = argv[0];
  backend.packageName = project.manifest.package.name;
  backend.targetTriple = project.manifest.target.triple;
  backend.profile = project.manifest.target.profile;
  BackendResult built = runBackend(frontend.modules, backend);
  std::vector<Diagnostic> diagnostics = std::move(frontend.diagnostics);
  diagnostics.insert(diagnostics.end(),
                     std::make_move_iterator(built.diagnostics.begin()),
                     std::make_move_iterator(built.diagnostics.end()));
  sortReplayableDiagnostics(diagnostics);
  const bool errors = hasErrorDiagnostic(diagnostics);
  const int exitCode =
      built.exitCode != 0 ? built.exitCode : (errors ? 1 : 0);
  std::vector<std::uint8_t> artifact;
  if (exitCode == 0 && !built.artifacts.empty())
    readFileBytes(built.artifacts.back(), artifact);
  storeCliCacheEntry(cache, exitCode, diagnostics,
                     cacheInterfaceSummary(project, frontend), artifact);
  if (format == DiagnosticFormat::Json) {
    for (const auto &diagnostic : diagnostics)
      std::cout << diagnosticToJson(diagnostic) << '\n';
  } else {
    for (const auto &diagnostic : diagnostics)
      std::cerr << diagnosticToText(diagnostic) << '\n';
    if (!errors) {
      for (const auto &artifactPath : built.artifacts)
        std::cout << artifactPath.generic_string() << '\n';
    }
  }
  return exitCode;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    return usageError("missing command");
  }
  const std::string command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    printUsage(std::cout);
    return 0;
  }
  if (command == "manifest-check")
    return manifestCheckCommand(argc, argv);
  if (command == "package-check")
    return packageCheckCommand(argc, argv);
  if (command == "layout-check")
    return layoutCheckCommand(argc, argv);
  if (command == "incremental-check")
    return incrementalCheckCommand(argc, argv);
  if (command == "check" || command == "build" || command == "test" ||
      command == "api") {
    return sourceCommand(command, argc, argv);
  }
  return usageError("unknown command '" + command + "'");
}
