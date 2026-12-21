#include "llvm_lowering.h"
#include "manifest.h"
#include "package_graph.h"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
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
  Manifest manifest;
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
  std::vector<Diagnostic> diagnostics;
};

// The Stage 0 lexer/parser and semantic lowering are separate workstreams.
// This hook is the single integration point for the CLI pipeline.
FrontendOutput runSourceFrontend(const ProjectInput &project) {
  FrontendOutput output;
  const std::string file = project.singleFile
                               ? project.input.generic_string()
                               : project.manifest.file;
  Diagnostic staged =
      makeError("E0001", "source frontend is not implemented in stage0 yet",
                "frontend", "staged",
                {file.empty() ? "<input>" : file, {0, 1, 1}, {0, 1, 1}});
  staged.isStaged = true;
  staged.feature = "source-frontend";
  output.diagnostics.push_back(std::move(staged));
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
  if (WIFEXITED(status))
    result.exitCode = WEXITSTATUS(status);
  return result;
}

BackendResult runBackend(
    const std::vector<semantic::SemanticIrModule> &modules,
    const BackendOptions &options) {
  BackendResult result;
  std::string combinedIr;
  for (const auto &module : modules) {
    semantic::LlvmLoweringResult lowered =
        semantic::lowerSemanticMirToLlvmIr(module);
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
    if (!runtime.empty())
      arguments.push_back(runtime.string());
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
    if (!project.diagnostics.empty() || !project.valid) {
      return reportDiagnostics(std::move(project.diagnostics), format);
    }
    FrontendOutput frontend = runSourceFrontend(project);
    return reportDiagnostics(std::move(frontend.diagnostics), format);
  }

  if (positionals.size() != 1)
    return usageError(command + " requires exactly one input path");
  ProjectInput project =
      loadProject(positionals.front(), manifestPath, command != "test");
  if (!project.diagnostics.empty() || !project.valid) {
    const int exitCode =
        reportDiagnostics(std::move(project.diagnostics), format);
    return exitCode == 0 ? 1 : exitCode;
  }

  FrontendOutput frontend = runSourceFrontend(project);
  if (!frontend.diagnostics.empty()) {
    const int exitCode =
        reportDiagnostics(std::move(frontend.diagnostics), format);
    return exitCode == 0 ? 1 : exitCode;
  }
  if (command == "test") {
    std::vector<Diagnostic> diagnostics;
    Diagnostic staged = makeError(
        "E0001", "example runner is not implemented in stage0 yet", "test",
        "staged",
        {project.input.generic_string(), {0, 1, 1}, {0, 1, 1}});
    staged.isStaged = true;
    staged.feature = "test-runner";
    diagnostics.push_back(std::move(staged));
    return reportDiagnostics(std::move(diagnostics), format);
  }
  if (command == "check") {
    return 0;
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
  sortDiagnostics(built.diagnostics);
  const bool errors = hasErrorDiagnostic(built.diagnostics);
  if (format == DiagnosticFormat::Json) {
    for (const auto &diagnostic : built.diagnostics)
      std::cout << diagnosticToJson(diagnostic) << '\n';
  } else {
    for (const auto &diagnostic : built.diagnostics)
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
