#include "../src/api_summary.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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
           ("zeno-api-summary-test-" + std::to_string(::getpid()) + "-" +
            std::to_string(sequence.fetch_add(1)));
    fs::create_directories(path);
  }

  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }

  fs::path path;
};

std::string readFile(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  expect(static_cast<bool>(input), "file should be readable: " +
                                       path.generic_string());
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

void writeFile(const fs::path &path, std::string_view contents) {
  std::error_code error;
  if (path.has_parent_path())
    fs::create_directories(path.parent_path(), error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << contents;
  expect(static_cast<bool>(output), "file should be writable");
}

TextSpan spanAt(std::string file, std::uint32_t line) {
  return {std::move(file), {0, line, 1}, {8, line, 9}};
}

PublicApiItem makeItem(std::string symbol, std::string kind,
                       std::string signature, std::vector<std::string> effects,
                       std::vector<std::string> contracts,
                       std::string viewKind, std::uint32_t line) {
  PublicApiItem item;
  item.symbol = std::move(symbol);
  item.kind = std::move(kind);
  item.signature = std::move(signature);
  item.effects = std::move(effects);
  item.contracts = std::move(contracts);
  item.viewKind = std::move(viewKind);
  item.span = spanAt("src/lib.zn", line);
  return item;
}

PublicApiSummary sampleSummary() {
  PublicApiSummary summary;
  summary.packageName = "sample";
  // Deliberately unsorted; formatting and comparison must sort by symbol.
  summary.items.push_back(makeItem(
      "sample.zeta", "function",
      "pub fun zeta(x: I32) -> I32 from x", {"Alloc", "IO"},
      {"@Requires(x > 0)", "@Ensures(result >= 0)"}, "shared", 20));
  summary.items.push_back(makeItem(
      "sample.alpha", "struct", "pub copy struct Alpha { pub x: U32 }", {},
      {}, "None", 5));
  summary.items.push_back(makeItem(
      "sample.text", "constant", "pub const text: String = \"a\nb\\c\"", {},
      {}, "None", 11));
  return summary;
}

const Diagnostic *findDiagnostic(const std::vector<Diagnostic> &diagnostics,
                                 std::string_view needle) {
  for (const auto &diagnostic : diagnostics) {
    if (diagnostic.message.find(needle) != std::string::npos)
      return &diagnostic;
  }
  return nullptr;
}

void testFormatIsDeterministicAndSorted() {
  const PublicApiSummary summary = sampleSummary();
  const std::string first = formatPublicApi(summary);
  const std::string second = formatPublicApi(summary);
  expect(first == second, "formatPublicApi must be deterministic");
  expect(first.starts_with("zeno-api 1\npackage \"sample\"\n"),
         "header and package line should be stable");
  const std::size_t alpha = first.find("item \"sample.alpha\"");
  const std::size_t zeta = first.find("item \"sample.zeta\"");
  expect(alpha != std::string::npos && zeta != std::string::npos,
         "all public items should be formatted");
  expect(alpha < zeta, "items must be ordered lexicographically by symbol");
  expect(first.find("  kind \"function\"\n") != std::string::npos,
         "item kind field should be present");
  expect(first.find("  effects [\"Alloc\", \"IO\"]\n") != std::string::npos,
         "effects should be serialized as a deterministic list");
  expect(first.find("  contracts [\"@Requires(x > 0)\", "
                    "\"@Ensures(result >= 0)\"]\n") != std::string::npos,
         "contracts should be serialized as a deterministic list");
  expect(first.find("  signature \"pub const text: String = \\\"a\\nb\\\\c"
                    "\\\"\"\n") != std::string::npos,
         "quotes, backslashes and newlines must be escaped");
  expect(first.find("item \"sample.text\"") != std::string::npos,
         "constant summary item should be present");

  // Reordering the input yields the same canonical text.
  PublicApiSummary reordered = summary;
  std::swap(reordered.items[0], reordered.items[1]);
  expect(formatPublicApi(reordered) == first,
         "formatPublicApi must normalize item order");
}

void testWriteAndCompareRoundTrip() {
  TemporaryDirectory temporary;
  const fs::path apiFile = temporary.path / "nested" / "Zeno.api";
  const PublicApiSummary summary = sampleSummary();

  const std::vector<Diagnostic> written = writePublicApiFile(apiFile, summary);
  expect(written.empty(), "writePublicApiFile should succeed without diagnostics");
  expect(fs::is_regular_file(apiFile), "writePublicApiFile should create the file");
  expect(readFile(apiFile) == formatPublicApi(summary),
         "written content should match formatPublicApi exactly");

  const std::vector<Diagnostic> unchanged =
      comparePublicApiFile(apiFile, summary);
  expect(unchanged.empty(),
         "comparePublicApiFile should accept the freshly written summary");
  expect(describePublicApiChanges(apiFile, summary).empty(),
         "unchanged summary should report no changes");

  // Rewriting later changes the file atomically and stays canonical.
  PublicApiSummary updated = summary;
  updated.items.push_back(makeItem("sample.omega", "function",
                                   "pub fun omega()", {}, {}, "None", 30));
  expect(writePublicApiFile(apiFile, updated).empty(),
         "writing an updated summary should succeed");
  expect(readFile(apiFile) == formatPublicApi(updated),
         "updated content should match formatPublicApi");
  expect(comparePublicApiFile(apiFile, updated).empty(),
         "updated summary should compare cleanly");
}

void testCompareDetectsStructuralChanges() {
  TemporaryDirectory temporary;
  const fs::path apiFile = temporary.path / "Zeno.api";
  PublicApiSummary base = sampleSummary();
  expect(writePublicApiFile(apiFile, base).empty(), "base write should succeed");

  {
    PublicApiSummary changed = base;
    changed.items[1].signature = "pub struct Alpha { pub x: U64 }";
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    expect(diagnostics.size() == 1,
           "signature change should yield one E0312 diagnostic");
    expect(diagnostics.front().code == "E0312", "diff diagnostics use E0312");
    expect(diagnostics.front().message.find("sample.alpha") !=
               std::string::npos,
           "diagnostic should name the changed symbol");
    expect(diagnostics.front().message.find("signature") != std::string::npos,
           "diagnostic should list changed fields");
    expect(diagnostics.front().primarySpan.file == "src/lib.zn" &&
               diagnostics.front().primarySpan.begin.line == 5,
           "changed item should point at the current declaration span");
    expect(diagnosticToJson(diagnostics.front())
               .find("\"code\":\"E0312\"") != std::string::npos,
           "diagnostic should serialize as schema v1 JSON");
  }
  {
    PublicApiSummary changed = base;
    changed.items[0].effects = {"Alloc"};
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    expect(diagnostics.size() == 1 &&
               diagnostics.front().message.find("effects") != std::string::npos,
           "effect change should be reported");
  }
  {
    PublicApiSummary changed = base;
    changed.items[1].viewKind = "mut view";
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    expect(diagnostics.size() == 1 &&
               diagnostics.front().message.find("viewKind") !=
                   std::string::npos,
           "view kind change should be reported");
  }
  {
    PublicApiSummary changed = base;
    changed.items[0].contracts.push_back("@Ensures(result > 0)");
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    expect(diagnostics.size() == 1 &&
               diagnostics.front().message.find("contracts") !=
                   std::string::npos,
           "contract change should be reported");
  }
  {
    PublicApiSummary changed = base;
    changed.items.push_back(makeItem("sample.added", "function",
                                    "pub fun added()", {}, {}, "None", 40));
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    const Diagnostic *added = findDiagnostic(diagnostics, "sample.added");
    expect(added != nullptr && added->code == "E0312",
           "added item should be reported");
    expect(added->message.find("added") != std::string::npos,
           "added item reason should be explicit");
    expect(added->primarySpan.begin.line == 40,
           "added item should point at its declaration");
  }
  {
    PublicApiSummary changed = base;
    changed.items.erase(changed.items.begin()); // remove sample.zeta
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    const Diagnostic *removed = findDiagnostic(diagnostics, "sample.zeta");
    expect(removed != nullptr && removed->code == "E0312",
           "removed item should be reported");
    expect(removed->message.find("removed") != std::string::npos,
           "removed item reason should be explicit");
    expect(removed->primarySpan.file == apiFile.generic_string() &&
               removed->primarySpan.begin.line > 0,
           "removed item should point into the committed Zeno.api");
  }
  {
    PublicApiSummary changed = base;
    changed.packageName = "renamed";
    const auto diagnostics = comparePublicApiFile(apiFile, changed);
    expect(diagnostics.size() == 1 &&
               diagnostics.front().message.find("package") != std::string::npos,
           "package name change should be reported");
  }
}

void testMissingMalformedAndNonCanonicalFiles() {
  TemporaryDirectory temporary;
  const fs::path missing = temporary.path / "Missing.api";
  const PublicApiSummary summary = sampleSummary();
  {
    const auto diagnostics = comparePublicApiFile(missing, summary);
    expect(diagnostics.size() == 1 && diagnostics.front().code == "E0312",
           "missing Zeno.api should report E0312");
    expect(diagnostics.front().message.find("missing") != std::string::npos &&
               diagnostics.front().message.find("--update") !=
                   std::string::npos,
           "missing diagnostic should suggest zeno api --update");
  }
  const fs::path malformed = temporary.path / "Malformed.api";
  writeFile(malformed, "not a zeno api file\n");
  {
    const auto diagnostics = comparePublicApiFile(malformed, summary);
    expect(diagnostics.size() == 1 && diagnostics.front().code == "E0312",
           "malformed Zeno.api should report E0312");
    expect(diagnostics.front().message.find("malformed") != std::string::npos,
           "malformed diagnostic should explain the problem");
    expect(diagnostics.front().primarySpan.begin.line == 1,
           "malformed header should point at line 1");
  }
  const fs::path incomplete = temporary.path / "Incomplete.api";
  writeFile(incomplete,
            "zeno-api 1\npackage \"sample\"\n\nitem \"sample.alpha\" {\n"
            "  kind \"struct\"\n"
            "}\n");
  {
    const auto diagnostics = comparePublicApiFile(incomplete, summary);
    expect(diagnostics.size() == 1 && diagnostics.front().code == "E0312" &&
               diagnostics.front().message.find("missing required fields") !=
                   std::string::npos,
           "incomplete item blocks should be rejected");
  }
  const fs::path nonCanonical = temporary.path / "NonCanonical.api";
  std::string canonical = formatPublicApi(summary);
  canonical.insert(canonical.find("\n\n"), "\n# hand-written comment");
  writeFile(nonCanonical, canonical);
  {
    const auto diagnostics = comparePublicApiFile(nonCanonical, summary);
    expect(diagnostics.size() == 1 && diagnostics.front().code == "E0312" &&
               diagnostics.front().message.find("canonical") !=
                   std::string::npos,
           "non-canonical formatting should be reported");
  }
}

void testWriteFailureAndChangeDescription() {
  TemporaryDirectory temporary;
  const fs::path blocker = temporary.path / "blocker";
  writeFile(blocker, "occupied");
  const PublicApiSummary summary = sampleSummary();
  const auto diagnostics =
      writePublicApiFile(blocker / "Zeno.api", summary);
  expect(!diagnostics.empty() && diagnostics.front().code == "E1001",
         "write failure should produce an E1001 diagnostic");

  const fs::path apiFile = temporary.path / "Zeno.api";
  const auto created = describePublicApiChanges(apiFile, summary);
  expect(created.size() == summary.items.size() &&
             created.front().starts_with("+ "),
         "creating Zeno.api should describe all added items");

  expect(writePublicApiFile(apiFile, summary).empty(), "write should succeed");
  PublicApiSummary changed = summary;
  changed.items[0].signature = "pub fun zeta() -> I32";
  const auto described = describePublicApiChanges(apiFile, changed);
  expect(described.size() == 1 &&
             described.front() == "~ sample.zeta: signature",
         "changed item should be summarized deterministically");

  changed.items.push_back(
      makeItem("sample.added", "function", "pub fun added()", {}, {}, "None",
               50));
  const auto added = describePublicApiChanges(apiFile, changed);
  expect(added.size() == 2 &&
             std::find(added.begin(), added.end(), "+ sample.added") !=
                 added.end(),
         "added item should appear in change summary");
}

void testEmptySummary() {
  PublicApiSummary summary;
  summary.packageName = "empty";
  const std::string formatted = formatPublicApi(summary);
  expect(formatted == "zeno-api 1\npackage \"empty\"\n",
         "empty summary should still be canonical");
  TemporaryDirectory temporary;
  const fs::path apiFile = temporary.path / "Zeno.api";
  expect(writePublicApiFile(apiFile, summary).empty(), "empty write");
  expect(comparePublicApiFile(apiFile, summary).empty(),
         "empty summary should compare cleanly");
}

} // namespace

int main() {
  try {
    testFormatIsDeterministicAndSorted();
    testWriteAndCompareRoundTrip();
    testCompareDetectsStructuralChanges();
    testMissingMalformedAndNonCanonicalFiles();
    testWriteFailureAndChangeDescription();
    testEmptySummary();
  } catch (const TestFailure &failure) {
    std::cerr << "api summary test failed: " << failure.what() << '\n';
    return 1;
  }
  return 0;
}
