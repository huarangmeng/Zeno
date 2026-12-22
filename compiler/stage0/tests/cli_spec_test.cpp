#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

struct CommandResult {
  int exitCode = -1;
  std::string output;
  std::string error;
};

CommandResult runProcess(const std::vector<std::string> &arguments) {
  static std::atomic<std::uint64_t> sequence{0};
  const fs::path base = fs::temp_directory_path() /
                        ("zeno-cli-spec-test-" +
                         std::to_string(::getpid()) + "-" +
                         std::to_string(sequence.fetch_add(1)));
  const fs::path outputPath = base.string() + ".out";
  const fs::path errorPath = base.string() + ".err";
  const int outputFd =
      ::open(outputPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
  const int errorFd =
      ::open(errorPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
  if (outputFd < 0 || errorFd < 0)
    throw TestFailure("cannot create process capture files");
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::dup2(outputFd, STDOUT_FILENO);
    ::dup2(errorFd, STDERR_FILENO);
    ::close(outputFd);
    ::close(errorFd);
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (const auto &argument : arguments)
      argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);
    ::execv(argv.front(), argv.data());
    ::_exit(127);
  }
  ::close(outputFd);
  ::close(errorFd);
  if (pid < 0)
    throw TestFailure("cannot fork process");
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  CommandResult result;
  if (WIFEXITED(status))
    result.exitCode = WEXITSTATUS(status);
  {
    std::ifstream input(outputPath, std::ios::binary);
    result.output.assign(std::istreambuf_iterator<char>(input),
                         std::istreambuf_iterator<char>());
  }
  {
    std::ifstream input(errorPath, std::ios::binary);
    result.error.assign(std::istreambuf_iterator<char>(input),
                        std::istreambuf_iterator<char>());
  }
  std::error_code ignored;
  fs::remove(outputPath, ignored);
  fs::remove(errorPath, ignored);
  return result;
}

std::string readFile(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  expect(static_cast<bool>(input), "fixture file should be readable");
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

struct Marker {
  std::string file;
  std::uint32_t line = 0;
  std::optional<std::string> code;
};

std::vector<Marker> markersFor(const fs::path &path) {
  std::vector<Marker> markers;
  std::istringstream input(readFile(path));
  std::string line;
  std::uint32_t lineNumber = 0;
  while (std::getline(input, line)) {
    ++lineNumber;
    const std::size_t marker = line.find("# expected-error");
    if (marker == std::string::npos)
      continue;
    Marker entry;
    entry.file = path.filename().string();
    entry.line = lineNumber;
    std::size_t cursor = marker + std::strlen("# expected-error");
    if (cursor < line.size() && line[cursor] == '[') {
      const std::size_t close = line.find(']', cursor + 1);
      if (close != std::string::npos)
        entry.code = line.substr(cursor + 1, close - cursor - 1);
    }
    markers.push_back(std::move(entry));
  }
  return markers;
}

bool extractString(const std::string &line, std::string_view key,
                   std::string &out) {
  const std::string needle = "\"" + std::string(key) + "\":\"";
  const std::size_t start = line.find(needle);
  if (start == std::string::npos)
    return false;
  std::string value;
  for (std::size_t index = start + needle.size(); index < line.size();
       ++index) {
    const char current = line[index];
    if (current == '\\' && index + 1 < line.size()) {
      const char escaped = line[++index];
      switch (escaped) {
      case 'n':
        value.push_back('\n');
        break;
      case 't':
        value.push_back('\t');
        break;
      case 'r':
        value.push_back('\r');
        break;
      default:
        value.push_back(escaped);
        break;
      }
      continue;
    }
    if (current == '"') {
      out = std::move(value);
      return true;
    }
    value.push_back(current);
  }
  return false;
}

std::optional<std::uint32_t> extractUnsigned(const std::string &line,
                                             std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\":";
  const std::size_t start = line.find(needle);
  if (start == std::string::npos)
    return std::nullopt;
  std::size_t index = start + needle.size();
  if (index >= line.size() || !std::isdigit(static_cast<unsigned char>(
                                  line[index])))
    return std::nullopt;
  std::uint32_t value = 0;
  while (index < line.size() &&
         std::isdigit(static_cast<unsigned char>(line[index]))) {
    value = value * 10 + static_cast<std::uint32_t>(line[index] - '0');
    ++index;
  }
  return value;
}

struct DiagnosticRecord {
  std::string code;
  std::string file;
  std::string severity;
  std::uint32_t startLine = 0;
};

std::vector<DiagnosticRecord> parseJsonLines(const std::string &output) {
  std::vector<DiagnosticRecord> diagnostics;
  std::istringstream input(output);
  std::string line;
  while (std::getline(input, line)) {
    if (line.empty())
      continue;
    expect(line.front() == '{' && line.back() == '}',
           "diagnostic output must be one JSON object per line");
    expect(line.find("\"schemaVersion\":1") != std::string::npos,
           "diagnostic JSON must declare schemaVersion 1");
    DiagnosticRecord record;
    expect(extractString(line, "code", record.code),
           "diagnostic JSON must contain a code");
    expect(extractString(line, "file", record.file),
           "diagnostic JSON must contain a primary span file");
    expect(extractString(line, "severity", record.severity),
           "diagnostic JSON must contain a severity");
    const auto lineNumber = extractUnsigned(line, "startLine");
    expect(lineNumber.has_value(),
           "diagnostic JSON must contain a startLine");
    record.startLine = *lineNumber;
    diagnostics.push_back(std::move(record));
  }
  return diagnostics;
}

void expectMarkerMatch(const std::vector<DiagnosticRecord> &diagnostics,
                       const Marker &marker, const std::string &context) {
  for (const auto &diagnostic : diagnostics) {
    if (fs::path(diagnostic.file).filename() != marker.file)
      continue;
    if (diagnostic.startLine != marker.line)
      continue;
    if (diagnostic.severity != "error")
      continue;
    if (marker.code.has_value() && diagnostic.code != *marker.code)
      continue;
    return;
  }
  throw TestFailure(context + " missing diagnostic for " + marker.file + ":" +
                    std::to_string(marker.line) +
                    (marker.code ? " [" + *marker.code + "]" : ""));
}

std::vector<fs::path> sortedEntries(const fs::path &directory) {
  std::vector<fs::path> entries;
  for (const auto &entry : fs::directory_iterator(directory))
    entries.push_back(entry.path());
  std::sort(entries.begin(), entries.end(),
            [](const auto &left, const auto &right) {
              return left.filename().generic_string() <
                     right.filename().generic_string();
            });
  return entries;
}

void verifyManifestPass(const std::string &zeno, const fs::path &root) {
  for (const auto &path : sortedEntries(root / "tests/spec/manifest-pass")) {
    if (path.extension() != ".toml")
      continue;
    const CommandResult result =
        runProcess({zeno, "manifest-check", path.string(),
                    "--diagnostic-format", "json"});
    expect(result.exitCode == 0,
           "manifest-pass should exit 0: " + path.string() + " stderr=" +
               result.error);
    expect(result.output.empty(),
           "manifest-pass should emit zero JSON diagnostics: " +
               path.string());
  }
}

void verifyManifestFail(const std::string &zeno, const fs::path &root) {
  for (const auto &path : sortedEntries(root / "tests/spec/manifest-fail")) {
    if (path.extension() != ".toml")
      continue;
    const CommandResult result =
        runProcess({zeno, "manifest-check", path.string(),
                    "--diagnostic-format", "json"});
    expect(result.exitCode == 1,
           "manifest-fail should exit 1: " + path.string() + " stderr=" +
               result.error);
    const auto diagnostics = parseJsonLines(result.output);
    for (const auto &marker : markersFor(path))
      expectMarkerMatch(diagnostics, marker, path.filename().string());
  }
}

void verifyPackageFail(const std::string &zeno, const fs::path &root) {
  for (const auto &caseDirectory :
       sortedEntries(root / "tests/spec/package-fail")) {
    if (!fs::is_directory(caseDirectory))
      continue;
    const CommandResult result =
        runProcess({zeno, "package-check", caseDirectory.string(),
                    "--diagnostic-format", "json"});
    expect(result.exitCode == 1,
           "package-fail should exit 1: " + caseDirectory.string() +
               " stderr=" + result.error);
    const auto diagnostics = parseJsonLines(result.output);
    std::vector<Marker> markers;
    for (const char *name : {"Zeno.toml", "Zeno.lock"}) {
      const fs::path markerFile = caseDirectory / name;
      if (!fs::is_regular_file(markerFile))
        continue;
      const auto fileMarkers = markersFor(markerFile);
      markers.insert(markers.end(), fileMarkers.begin(), fileMarkers.end());
    }
    expect(!markers.empty(),
           "package-fail fixture should declare expected errors");
    for (const auto &marker : markers)
      expectMarkerMatch(diagnostics, marker, caseDirectory.filename().string());
  }
}

bool extractBool(const std::string &text, std::string_view key) {
  const std::string trueNeedle = "\"" + std::string(key) + "\":true";
  const std::string falseNeedle = "\"" + std::string(key) + "\":false";
  if (text.find(trueNeedle) != std::string::npos)
    return true;
  expect(text.find(falseNeedle) != std::string::npos,
         "JSON result must contain boolean field " + std::string(key));
  return false;
}

std::vector<std::string> extractStringArray(const std::string &text,
                                            std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\":[";
  const std::size_t start = text.find(needle);
  expect(start != std::string::npos,
         "JSON result must contain array field " + std::string(key));
  std::vector<std::string> values;
  std::size_t index = start + needle.size();
  while (index < text.size()) {
    while (index < text.size() &&
           (text[index] == ' ' || text[index] == ','))
      ++index;
    if (index >= text.size())
      break;
    if (text[index] == ']')
      return values;
    expect(text[index] == '"',
           "string array field " + std::string(key) + " must contain strings");
    ++index;
    std::string value;
    while (index < text.size()) {
      const char current = text[index++];
      if (current == '\\' && index < text.size()) {
        const char escaped = text[index++];
        switch (escaped) {
        case 'n':
          value.push_back('\n');
          break;
        case 't':
          value.push_back('\t');
          break;
        case 'r':
          value.push_back('\r');
          break;
        default:
          value.push_back(escaped);
          break;
        }
        continue;
      }
      if (current == '"') {
        values.push_back(std::move(value));
        break;
      }
      value.push_back(current);
    }
  }
  throw TestFailure("unterminated JSON string array: " + std::string(key));
}

bool arrayContainsSubstring(const std::vector<std::string> &values,
                            std::string_view needle) {
  return std::any_of(values.begin(), values.end(), [&](const auto &value) {
    return value.find(needle) != std::string::npos;
  });
}

class TemporaryDirectory {
public:
  explicit TemporaryDirectory(std::string_view prefix) {
    static std::atomic<std::uint64_t> sequence{0};
    path = fs::temp_directory_path() /
           (std::string(prefix) + std::to_string(::getpid()) + "-" +
            std::to_string(sequence.fetch_add(1)));
    fs::create_directories(path);
  }
  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
  fs::path path;
};

std::vector<fs::path> caseTomlFiles(const fs::path &categoryDirectory) {
  std::vector<fs::path> files;
  for (const auto &entry : sortedEntries(categoryDirectory)) {
    if (entry.extension() == ".toml") {
      files.push_back(entry);
      continue;
    }
    if (!fs::is_directory(entry))
      continue;
    for (const auto &toml : sortedEntries(entry)) {
      if (toml.extension() == ".toml") {
        files.push_back(toml);
        break;
      }
    }
  }
  return files;
}

void verifyLayoutChecks(const std::string &zeno, const fs::path &root) {
  for (const auto &toml :
       caseTomlFiles(root / "tests/spec/codegen-pass")) {
    const CommandResult result =
        runProcess({zeno, "layout-check", toml.string(), "--format", "json"});
    expect(result.exitCode == 0,
           "codegen-pass layout-check should exit 0: " + toml.string() +
               " stderr=" + result.error + " stdout=" + result.output);
    expect(extractBool(result.output, "ok"),
           "codegen-pass layout-check should report ok=true");
    const auto layout = extractStringArray(result.output, "layout");
    expect(arrayContainsSubstring(layout, "CachePadded<Atomic<U64>> align cacheLine") &&
               arrayContainsSubstring(
                   layout, "CachePadded<Atomic<U64>> size multipleOf cacheLine") &&
               arrayContainsSubstring(layout,
                                      "WorkerCounters.local offset cacheLineAligned") &&
               arrayContainsSubstring(
                   layout, "WorkerCounters.stolen offset cacheLineAligned"),
           "CachePadded layout summary should declare cache-line alignment");
    const auto mir = extractStringArray(result.output, "mir");
    expect(!arrayContainsSubstring(mir, "hiddenPaddingInsertedByAutoLayout"),
           "explicit CachePadded MIR must not report hidden auto padding");
  }

  for (const auto &toml :
       caseTomlFiles(root / "tests/spec/codegen-fail")) {
    const CommandResult result =
        runProcess({zeno, "layout-check", toml.string(), "--format", "json"});
    expect(result.exitCode == 1,
           "codegen-fail layout-check should exit 1: " + toml.string() +
               " stderr=" + result.error + " stdout=" + result.output);
    expect(!extractBool(result.output, "ok"),
           "codegen-fail layout-check should report ok=false");
    expect(result.output.find("\"code\":\"E0704\"") != std::string::npos,
           "hidden cache padding must report E0704");
    expect(result.output.find(
               "\"message\":\"cache-line padding must be requested with "
               "CachePadded<T>\"") != std::string::npos,
           "hidden cache padding diagnostic should explain CachePadded<T>");
    const auto badLayout = extractStringArray(result.output, "badLayout");
    expect(arrayContainsSubstring(badLayout, "local align cacheLine") &&
               arrayContainsSubstring(badLayout,
                                      "hidden cacheLine padding before stolen"),
           "badLayout summary should describe hidden cache padding");
  }

  TemporaryDirectory temporary("zeno-layout-annotation-");
  const fs::path explicitCase = temporary.path / "Explicit.toml";
  {
    std::ofstream output(explicitCase, std::ios::binary | std::ios::trunc);
    output << "[source]\n"
              "file = \"src/main.zn\"\n"
              "text = '''\n"
              "@Layout(cachePadded)\n"
              "struct Counters {\n"
              "    local: Atomic<U64>\n"
              "    stolen: Atomic<U64>\n"
              "}\n"
              "'''\n"
              "\n"
              "[expect.layout]\n"
              "contains = [\n"
              "    \"Counters align cacheLine\",\n"
              "    \"Counters.local offset cacheLineAligned\",\n"
              "    \"Counters.stolen offset cacheLineAligned\",\n"
              "]\n";
    expect(static_cast<bool>(output), "should write explicit layout fixture");
  }
  const CommandResult explicitResult = runProcess(
      {zeno, "layout-check", explicitCase.string(), "--format", "json"});
  expect(explicitResult.exitCode == 0 &&
             extractBool(explicitResult.output, "ok"),
         "explicit @Layout(cachePadded) should align fields to cache lines: " +
             explicitResult.output + explicitResult.error);
}

void verifyIncrementalChecks(const std::string &zeno, const fs::path &root) {
  for (const auto &toml :
       caseTomlFiles(root / "tests/spec/incremental-pass")) {
    const CommandResult result = runProcess(
        {zeno, "incremental-check", toml.string(), "--format", "json"});
    expect(result.exitCode == 0,
           "incremental-pass should exit 0: " + toml.string() +
               " stderr=" + result.error + " stdout=" + result.output);
    expect(extractBool(result.output, "ok"),
           "incremental-pass should report ok=true: " + toml.string());
    const std::string name = toml.parent_path().filename().string();
    if (name == "layoutCAbiInvalidation") {
      const auto recodegen = extractStringArray(result.output, "recodegen");
      expect(arrayContainsSubstring(recodegen, "ffi.makePoint") &&
                 arrayContainsSubstring(recodegen, "consumer.drawPoint"),
             "layout ABI change should recodegen constructor and consumer");
      std::string reason;
      expect(extractString(result.output, "reason", reason) &&
                 reason == "@Layout(C) size/field layout changed",
             "layout ABI change should explain the layout invalidation reason");
    }
    if (name == "fromWidened") {
      const auto recheck = extractStringArray(result.output, "recheck");
      expect(recheck.size() == 2 && recheck[0] == "api.select.signature" &&
                 recheck[1] == "app.render",
             "widening from should recheck signature and direct users");
    }
  }

  for (const auto &toml :
       caseTomlFiles(root / "tests/spec/incremental-fail")) {
    const CommandResult result = runProcess(
        {zeno, "incremental-check", toml.string(), "--format", "json"});
    expect(result.exitCode == 1,
           "incremental-fail should exit 1: " + toml.string() +
               " stderr=" + result.error + " stdout=" + result.output);
    expect(!extractBool(result.output, "ok"),
           "incremental-fail should report ok=false");
    const std::string name = toml.parent_path().filename().string();
    if (name == "cacheKeyMissingTrust") {
      expect(result.output.find("\"cacheKeyStatus\":\"InvalidKey\"") !=
                 std::string::npos,
             "missing trust cache key must report InvalidKey");
      expect(result.output.find("cache key is missing trust configuration") !=
                 std::string::npos,
             "missing trust failure should report the expected error");
    }
    if (name == "unstableDiagnosticOrder") {
      expect(!extractBool(result.output, "diagnosticOrderStable"),
             "unstable observed diagnostic order must fail stability");
      expect(result.output.find(
                 "diagnostics must be sorted by package, file, offset, and "
                 "error code") != std::string::npos,
             "unstable diagnostic order should report the expected error");
    }
  }
}

void verifyCliCacheIntegration(const std::string &zeno, const fs::path &root) {
  TemporaryDirectory temporary("zeno-cli-cache-");
  const fs::path cacheDirectory = temporary.path / "cache";
  const fs::path source = root / "tests/spec/compile-fail/hole.zn";
  const CommandResult first = runProcess(
      {zeno, "check", source.string(), "--changed", "--cache-dir",
       cacheDirectory.string(), "--diagnostic-format", "json"});
  expect(first.exitCode == 1,
         "compile-fail cache baseline should exit 1: " + first.output +
             first.error);
  expect(!first.output.empty(),
         "compile-fail cache baseline should emit JSON diagnostics");
  const CommandResult second = runProcess(
      {zeno, "check", source.string(), "--changed", "--cache-dir",
       cacheDirectory.string(), "--diagnostic-format", "json"});
  expect(second.exitCode == first.exitCode,
         "cache hit must preserve the diagnostic exit code");
  expect(second.output == first.output,
         "cache hit must replay byte-identical JSON diagnostics");
  const CommandResult affected = runProcess(
      {zeno, "check", source.string(), "--affected", "--cache-dir",
       cacheDirectory.string(), "--diagnostic-format", "json"});
  expect(affected.exitCode == first.exitCode &&
             affected.output == first.output,
         "--affected cache hit must replay identical diagnostics");
  bool foundObject = false;
  const fs::path objects = cacheDirectory / "v1" / "objects";
  if (fs::is_directory(objects)) {
    for (const auto &entry : fs::recursive_directory_iterator(objects)) {
      if (entry.is_regular_file() && entry.path().extension() == ".zic") {
        foundObject = true;
        break;
      }
    }
  }
  expect(foundObject,
         "--cache-dir should persist cached objects under v1/objects");
}

std::string resolveTestClang() {
  if (const char *configured = std::getenv("ZENO_LLVM_CLANG");
      configured != nullptr && configured[0] != '\0') {
    std::error_code error;
    if (fs::is_regular_file(configured, error))
      return configured;
  }
  std::error_code error;
  for (const char *candidate : {"/opt/homebrew/opt/llvm@22/bin/clang",
                                "/usr/local/opt/llvm@22/bin/clang",
                                "/opt/homebrew/opt/llvm/bin/clang"}) {
    if (fs::is_regular_file(candidate, error))
      return candidate;
  }
  const char *path = std::getenv("PATH");
  if (path != nullptr) {
    std::string search(path);
    std::size_t start = 0;
    while (start <= search.size()) {
      const std::size_t separator = search.find(':', start);
      const std::size_t end =
          separator == std::string::npos ? search.size() : separator;
      if (end > start) {
        const fs::path directory = search.substr(start, end - start);
        for (const char *name : {"clang-22", "clang"}) {
          const fs::path full = directory / name;
          if (fs::is_regular_file(full, error))
            return full.string();
        }
      }
      if (separator == std::string::npos)
        break;
      start = separator + 1;
    }
  }
  return {};
}

void writeFixtureFile(const fs::path &path, std::string_view content) {
  if (path.has_parent_path())
    fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
  expect(static_cast<bool>(output),
         "fixture file should be writable: " + path.string());
}

std::size_t countSourceFilenameHeaders(const std::string &text) {
  std::size_t count = 0;
  for (std::size_t position = text.find("source_filename");
       position != std::string::npos;
       position = text.find("source_filename", position + 1))
    ++count;
  return count;
}

std::size_t countCacheObjects(const fs::path &cacheDirectory) {
  std::size_t count = 0;
  const fs::path objects = cacheDirectory / "v1" / "objects";
  std::error_code error;
  if (!fs::is_directory(objects, error))
    return 0;
  for (const auto &entry : fs::recursive_directory_iterator(objects, error)) {
    if (error)
      break;
    if (entry.is_regular_file(error) && entry.path().extension() == ".zic")
      ++count;
  }
  return count;
}

void verifyMultiModuleBuild(const std::string &zeno, const fs::path &root) {
  (void)root;
  const std::string clang = resolveTestClang();
  expect(!clang.empty(),
         "clang 22 is required for multi-module build verification");

  TemporaryDirectory temporary("zeno-cli-multi-");
  const fs::path cacheDirectory = temporary.path / "cache";
  const fs::path package = temporary.path / "multiPkg";
  writeFixtureFile(package / "Zeno.toml",
                   "[package]\n"
                   "name = \"multiPkg\"\n"
                   "version = \"0.1.0\"\n"
                   "kind = \"application\"\n"
                   "\n"
                   "[dependencies]\n"
                   "std = \"builtin\"\n");
  writeFixtureFile(package / "src/lib.zn",
                   "pub struct Counter {\n"
                   "    value: I64\n"
                   "}\n"
                   "\n"
                   "impl Counter {\n"
                   "    pub fun make(start: I64) -> Counter {\n"
                   "        return Counter { value: start }\n"
                   "    }\n"
                   "\n"
                   "    pub fun add(self, amount: I64) -> I64 {\n"
                   "        return self.value + amount\n"
                   "    }\n"
                   "}\n"
                   "\n"
                   "example counterExample {\n"
                   "    expect Counter.make(2).add(3) == 5\n"
                   "}\n");
  writeFixtureFile(package / "src/main.zn",
                   "use multiPkg.lib.Counter\n"
                   "use std.io\n"
                   "\n"
                   "fun main() -> I32 {\n"
                   "    let counter = Counter.make(20)\n"
                   "    if counter.add(22) == 42 {\n"
                   "        io.println(\"ok\")\n"
                   "        return 0\n"
                   "    }\n"
                   "    return 1\n"
                   "}\n"
                   "\n"
                   "example mainExample {\n"
                   "    expect Counter.make(1).add(2) == 3\n"
                   "}\n");

  const fs::path llvmIr = temporary.path / "multi.ll";
  const CommandResult irResult = runProcess(
      {zeno, "build", package.string(), "--emit", "llvm-ir", "-o",
       llvmIr.string(), "--cache-dir", cacheDirectory.string()});
  expect(irResult.exitCode == 0,
         "multi-module --emit llvm-ir should exit 0: " + irResult.error);
  expect(fs::is_regular_file(llvmIr),
         "multi-module --emit llvm-ir should write output");
  const std::string irText = readFile(llvmIr);
  expect(countSourceFilenameHeaders(irText) == 1,
         "multi-module LLVM IR must contain exactly one source_filename");
  const fs::path irCheckObject = temporary.path / "multi_ll_check.o";
  const CommandResult irCheck = runProcess(
      {clang, "-c", "-x", "ir", llvmIr.string(), "-Wno-override-module", "-O0",
       "-o", irCheckObject.string()});
  expect(irCheck.exitCode == 0,
         "multi-module LLVM IR should pass clang validation: " +
             irCheck.error);
  expect(fs::is_regular_file(irCheckObject),
         "clang validation should produce an object file");

  const fs::path object = temporary.path / "multi.o";
  const CommandResult objResult = runProcess(
      {zeno, "build", package.string(), "--emit", "obj", "-o", object.string(),
       "--cache-dir", cacheDirectory.string()});
  expect(objResult.exitCode == 0,
         "multi-module --emit obj should exit 0: " + objResult.error);
  expect(fs::is_regular_file(object) && fs::file_size(object) > 0,
         "multi-module --emit obj should write a non-empty object file");
  {
    std::ifstream input(object, std::ios::binary);
    unsigned char magic[4] = {};
    input.read(reinterpret_cast<char *>(magic), sizeof(magic));
    const bool machO =
        (magic[0] == 0xcf && magic[1] == 0xfa && magic[2] == 0xed &&
         magic[3] == 0xfe) ||
        (magic[0] == 0xfe && magic[1] == 0xed && magic[2] == 0xfa &&
         magic[3] == 0xcf);
    const bool elf = magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' &&
                     magic[3] == 'F';
    expect(machO || elf,
           "multi-module --emit obj should produce a relocatable object");
  }

  const fs::path binary = temporary.path / "multi-bin";
  const CommandResult binResult = runProcess(
      {zeno, "build", package.string(), "--emit", "bin", "-o", binary.string(),
       "--cache-dir", cacheDirectory.string()});
  expect(binResult.exitCode == 0,
         "multi-module --emit bin should exit 0: " + binResult.error);
  const CommandResult runResult = runProcess({binary.string()});
  expect(runResult.exitCode == 0 && runResult.output == "ok\n",
         "multi-module binary should run and print ok: " + runResult.error +
             " output=" + runResult.output);

  const fs::path testPackage = temporary.path / "multiTest";
  writeFixtureFile(testPackage / "Zeno.toml",
                   "[package]\n"
                   "name = \"multiTest\"\n"
                   "version = \"0.1.0\"\n"
                   "kind = \"library\"\n"
                   "\n"
                   "[dependencies]\n"
                   "std = \"builtin\"\n");
  writeFixtureFile(testPackage / "src/alpha.zn",
                   "fun twice(value: I64) -> I64 {\n"
                   "    return value + value\n"
                   "}\n"
                   "\n"
                   "example alphaExample {\n"
                   "    expect twice(2) == 4\n"
                   "}\n");
  writeFixtureFile(testPackage / "src/beta.zn",
                   "fun triple(value: I64) -> I64 {\n"
                   "    return value + value + value\n"
                   "}\n"
                   "\n"
                   "example betaExample {\n"
                   "    expect triple(2) == 6\n"
                   "}\n");
  const CommandResult testResult = runProcess(
      {zeno, "test", testPackage.string(), "--cache-dir",
       cacheDirectory.string()});
  expect(testResult.exitCode == 0,
         "multi-module zeno test should exit 0: " + testResult.error);

  const fs::path fakeBin = temporary.path / "fakebin";
  writeFixtureFile(fakeBin / "clang",
                   "#!/bin/sh\nexec \"" + clang + "\" \"$@\"\n");
  std::error_code permissionError;
  fs::permissions(fakeBin / "clang",
                  fs::perms::owner_all | fs::perms::group_read |
                      fs::perms::others_read,
                  fs::perm_options::replace, permissionError);
  expect(!permissionError,
         "fallback clang wrapper should be executable: " +
             permissionError.message());
  const std::string savedPath =
      std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
  ::setenv("PATH", fakeBin.c_str(), 1);
  const fs::path fallbackIr = temporary.path / "multi_fallback.ll";
  const CommandResult fallbackResult = runProcess(
      {zeno, "build", package.string(), "--emit", "llvm-ir", "--clang",
       (fakeBin / "clang").string(), "-o", fallbackIr.string(), "--cache-dir",
       (temporary.path / "fallback-cache").string()});
  ::setenv("PATH", savedPath.c_str(), 1);
  expect(fallbackResult.exitCode == 0,
         "multi-module llvm-ir fallback should exit 0: " +
             fallbackResult.error);
  expect(fs::is_regular_file(fallbackIr),
         "multi-module fallback should write LLVM IR");
  expect(countSourceFilenameHeaders(readFile(fallbackIr)) == 1,
         "fallback LLVM IR must contain exactly one source_filename");
  const fs::path fallbackCheck = temporary.path / "multi_fallback_check.o";
  const CommandResult fallbackCompile = runProcess(
      {clang, "-c", "-x", "ir", fallbackIr.string(), "-Wno-override-module",
       "-O0", "-o", fallbackCheck.string()});
  expect(fallbackCompile.exitCode == 0,
         "fallback LLVM IR should pass clang validation: " +
             fallbackCompile.error);
}

void verifyCompilerIdentityCacheInvalidation(const std::string &zeno,
                                             const fs::path &root) {
  TemporaryDirectory temporary("zeno-cli-identity-");
  const fs::path binary = temporary.path / "zeno-copy";
  std::error_code error;
  fs::copy_file(zeno, binary, fs::copy_options::overwrite_existing, error);
  expect(!error,
         "should copy zeno binary for identity test: " + error.message());
  fs::permissions(binary,
                  fs::perms::owner_all | fs::perms::group_read |
                      fs::perms::others_read,
                  fs::perm_options::replace, error);
  expect(!error, "copied zeno binary should be executable");

  const fs::path cacheDirectory = temporary.path / "cache";
  const fs::path source = root / "tests/spec/compile-fail/hole.zn";
  const auto checkWithCopy = [&]() {
    return runProcess({binary.string(), "check", source.string(), "--cache-dir",
                       cacheDirectory.string(), "--diagnostic-format", "json"});
  };
  const CommandResult first = checkWithCopy();
  expect(first.exitCode == 1 && !first.output.empty(),
         "identity cache baseline should emit JSON diagnostics: " +
             first.error);
  const std::size_t firstObjects = countCacheObjects(cacheDirectory);
  expect(firstObjects > 0,
         "identity cache baseline should persist a cached object");
  const CommandResult second = checkWithCopy();
  expect(second.exitCode == first.exitCode && second.output == first.output,
         "identical compiler binary should hit cache and replay diagnostics");
  expect(countCacheObjects(cacheDirectory) == firstObjects,
         "identical compiler binary runs must not create new cache objects");

  const auto originalTime = fs::last_write_time(binary, error);
  expect(!error, "should read copied binary timestamp");
  fs::last_write_time(binary, originalTime + std::chrono::seconds(60), error);
  expect(!error, "should update copied binary timestamp");
  const CommandResult third = checkWithCopy();
  expect(third.exitCode == first.exitCode && third.output == first.output,
         "compiler identity change should still replay identical diagnostics");
  expect(countCacheObjects(cacheDirectory) > firstObjects,
         "compiler binary identity change must invalidate the old cache entry");
}

void verifyUsageAndTextDiagnostics(const std::string &zeno,
                                   const fs::path &root) {
  expect(runProcess({zeno}).exitCode == 2,
         "missing command should exit with usage code 2");
  expect(runProcess({zeno, "unknown-command"}).exitCode == 2,
         "unknown command should exit with usage code 2");
  expect(runProcess({zeno, "manifest-check"}).exitCode == 2,
         "manifest-check without a path should exit with usage code 2");
  expect(runProcess({zeno, "test"}).exitCode == 2,
         "test without a path should exit with usage code 2");
  expect(runProcess({zeno, "api", "--update", "--check"}).exitCode == 2,
         "api --update --check should exit with usage code 2");
  expect(runProcess({zeno, "layout-check"}).exitCode == 2,
         "layout-check without a path should exit with usage code 2");
  expect(runProcess({zeno, "incremental-check"}).exitCode == 2,
         "incremental-check without a path should exit with usage code 2");

  const CommandResult text = runProcess(
      {zeno, "manifest-check",
       (root / "tests/spec/manifest-fail/UnknownField.toml").string()});
  expect(text.exitCode == 1 && text.output.empty() &&
             text.error.find("error[E1001]") != std::string::npos &&
             text.error.find(":18:") != std::string::npos,
         "text diagnostics should be written to stderr with location");

  const CommandResult json =
      runProcess({zeno, "manifest-check",
                  (root / "tests/spec/manifest-fail/UnknownField.toml").string(),
                  "--diagnostic-format", "json"});
  expect(json.exitCode == 1 && json.error.empty() &&
             json.output.find("\"code\":\"E1001\"") != std::string::npos,
         "JSON diagnostics should be written to stdout only");
}

} // namespace

int main(int argc, char **argv) {
  try {
    expect(argc == 3,
           "usage: zeno-cli-spec-test <zeno-binary> <repository-root>");
    const std::string zeno = argv[1];
    const fs::path root = argv[2];
    verifyManifestPass(zeno, root);
    verifyManifestFail(zeno, root);
    verifyPackageFail(zeno, root);
    verifyLayoutChecks(zeno, root);
    verifyIncrementalChecks(zeno, root);
    verifyCliCacheIntegration(zeno, root);
    verifyMultiModuleBuild(zeno, root);
    verifyCompilerIdentityCacheInvalidation(zeno, root);
    verifyUsageAndTextDiagnostics(zeno, root);
  } catch (const TestFailure &failure) {
    std::cerr << "cli spec test failed: " << failure.what() << '\n';
    return 1;
  }
  return 0;
}
