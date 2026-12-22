#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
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
    verifyUsageAndTextDiagnostics(zeno, root);
  } catch (const TestFailure &failure) {
    std::cerr << "cli spec test failed: " << failure.what() << '\n';
    return 1;
  }
  return 0;
}
