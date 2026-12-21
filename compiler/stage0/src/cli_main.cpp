#include "api_summary.h"
#include "frontend_bridge.h"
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
#include <optional>
#include <string>
#include <string_view>
#include <sys/wait.h>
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
            "[--diagnostic-format text|json]\n"
            "  build <file.zn | dir> [--manifest <Zeno.toml>] [--release] "
            "[--emit llvm-ir|obj|bin] [-o <path>] [--clang <path>] "
            "[--diagnostic-format text|json]\n"
            "  test <file.zn | dir> [--manifest <Zeno.toml>] [--affected] "
            "[--diagnostic-format text|json]\n"
            "  api [--update | --check] [--manifest <Zeno.toml>] "
            "[--diagnostic-format text|json]\n"
            "  manifest-check <path/to/Manifest.toml> "
            "[--diagnostic-format text|json]\n"
            "  package-check <package-root-dir> [--frozen] "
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

int reportDiagnostics(std::vector<Diagnostic> diagnostics,
                      DiagnosticFormat format) {
  sortDiagnostics(diagnostics);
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
        for (const char *candidate : {"clang-21", "clang"}) {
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

BackendResult runBackend(
    const std::vector<semantic::SemanticIrModule> &modules,
    const BackendOptions &options) {
  BackendResult result;
  std::string combinedIr;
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
    if (!combinedIr.empty())
      combinedIr += '\n';
    combinedIr += lowered.ir;
  }
  if (combinedIr.empty()) {
    result.diagnostics.push_back(makeError(
        "E0902", "backend produced no LLVM IR", "codegen", "llvm",
        {"<input>", {0, 1, 1}, {0, 1, 1}}));
    result.exitCode = 1;
    return result;
  }
  combinedIr += synthesizeTestHarnessEntry(combinedIr, options);

  const std::string base =
      options.packageName.empty() ? "main" : options.packageName;
  const std::string modeDirectory = options.release ? "release" : "dev";
  std::filesystem::path output = options.output;
  if (output.empty()) {
    if (options.emit == EmitKind::LlvmIr) {
      output = std::filesystem::path("out") / modeDirectory / (base + ".ll");
    } else if (options.emit == EmitKind::Object) {
      output = std::filesystem::path("out") / modeDirectory / (base + ".o");
    } else {
      output = std::filesystem::path("out") / modeDirectory / base;
    }
  }
  std::error_code error;
  if (output.has_parent_path())
    std::filesystem::create_directories(output.parent_path(), error);

  if (options.emit == EmitKind::LlvmIr) {
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    file << combinedIr;
    if (!file) {
      result.diagnostics.push_back(makeError(
          "E0902", "cannot write LLVM IR to '" + output.string() + "'",
          "codegen", "llvm", {output.generic_string(), {0, 1, 1}, {0, 1, 1}}));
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
                              "LLVM 21 clang");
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

  FrontendOutput frontend = runSourceFrontend(project, compileOptions);
  if (hasErrorDiagnostic(frontend.diagnostics)) {
    return reportDiagnostics(std::move(frontend.diagnostics), format);
  }
  if (command == "test") {
    if (frontend.examples.empty()) {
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
      const int exitCode =
          reportDiagnostics(std::move(frontend.diagnostics), format);
      if (built.exitCode != 0)
        return built.exitCode;
      return exitCode == 0 ? 1 : exitCode;
    }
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
  sortDiagnostics(diagnostics);
  const bool errors = hasErrorDiagnostic(diagnostics);
  if (format == DiagnosticFormat::Json) {
    for (const auto &diagnostic : diagnostics)
      std::cout << diagnosticToJson(diagnostic) << '\n';
  } else {
    for (const auto &diagnostic : diagnostics)
      std::cerr << diagnosticToText(diagnostic) << '\n';
    if (!errors) {
      for (const auto &artifact : built.artifacts)
        std::cout << artifact.generic_string() << '\n';
    }
  }
  if (built.exitCode != 0)
    return built.exitCode;
  return errors ? 1 : 0;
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
  if (command == "check" || command == "build" || command == "test" ||
      command == "api") {
    return sourceCommand(command, argc, argv);
  }
  return usageError("unknown command '" + command + "'");
}
