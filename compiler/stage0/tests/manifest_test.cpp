#include "../src/manifest.h"

#include <iostream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>

namespace {

using namespace zeno::stage0;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

const Diagnostic *findCode(const std::vector<Diagnostic> &diagnostics,
                           std::string_view code, std::uint32_t line) {
  for (const auto &diagnostic : diagnostics) {
    if (diagnostic.code == code && diagnostic.primarySpan.begin.line == line)
      return &diagnostic;
  }
  return nullptr;
}

void testHostedManifestAndDefaults() {
  const std::string text = R"(
[package]
name = "hello"
version = "0.1.0"

[target]
triple = "x86_64-unknown-linux-gnu"
profile = "hosted"

[allocator]
default = true
symbol = "std.alloc.system"

[panic]
strategy = "abort"
stack = "symbols"

[oom]
strategy = "abort"

[trust]
ffi = false
rawMemory = false
hardware = false
inlineAsm = false
interrupts = false
dependencyTrust = false
)";
  const ManifestParseResult result = parseManifestText(text, "Zeno.toml");
  expect(result.accepted(), "hosted manifest should be accepted");
  const Manifest &manifest = *result.manifest;
  expect(manifest.package.name == "hello", "package name should parse");
  expect(manifest.package.kind == PackageKind::Application,
         "kind should default to application");
  expect(manifest.target.profile == TargetProfile::Hosted,
         "profile should parse as hosted");
  expect(manifest.allocator.defaultEnabled &&
             manifest.allocator.symbol == "std.alloc.system",
         "allocator configuration should materialize");
  expect(manifest.panic.strategy == PanicStrategy::Abort &&
             manifest.panic.stack == PanicStack::Symbols,
         "panic configuration should materialize");
}

void testDependencyFormsAndValidation() {
  const std::string text = R"(
[package]
name = "app"

[dependencies]
std = "builtin"
platform = { path = "../platform" }
helper = { git = "https://example.com/helper.git", rev = "4f9c2a7d8e9f00112233445566778899aabbccdd" }
log = { version = "1.2.3" }
)";
  const ManifestParseResult result = parseManifestText(text, "Zeno.toml");
  expect(result.accepted(), "valid dependency forms should be accepted");
  const Manifest &manifest = *result.manifest;
  expect(manifest.dependencies.size() == 4,
         "four dependency entries should be present");
  expect(manifest.dependencies[0].source == DependencySource::Builtin,
         "builtin source should parse");
  expect(manifest.dependencies[1].source == DependencySource::Path &&
             manifest.dependencies[1].path == "../platform",
         "path dependency should parse");
  expect(manifest.dependencies[2].source == DependencySource::Git &&
             manifest.dependencies[2].rev ==
                 "4f9c2a7d8e9f00112233445566778899aabbccdd",
         "git dependency should parse its pinned rev");
  expect(manifest.dependencies[3].source == DependencySource::Registry &&
             manifest.dependencies[3].version == "1.2.3",
         "registry dependency should parse exact version");

  const std::string failing = R"(
[package]
name = "app"

[dependencies]
bad-key = "builtin"
absolute = { path = "/absolute/path" }
floating = { git = "https://example.com/a.git", branch = "main" }
range = { version = "^1.2" }
)";
  const ManifestParseResult invalid = parseManifestText(failing, "Zeno.toml");
  expect(!invalid.accepted(), "invalid dependencies must be rejected");
  expect(findCode(invalid.diagnostics, "E1001", 6) != nullptr,
         "invalid dependency key should be E1001");
  expect(findCode(invalid.diagnostics, "E1004", 7) != nullptr,
         "absolute dependency path should be E1004");
  expect(findCode(invalid.diagnostics, "E1002", 8) != nullptr,
         "floating git branch should be E1002");
  expect(findCode(invalid.diagnostics, "E1002", 9) != nullptr,
         "version range should be E1002");
}

void testFailureDiagnosticsAndPositions() {
  const std::string missingName = R"(
[package]
kind = "library"
)";
  const auto missing = parseManifestText(missingName, "Manifest.toml");
  expect(findCode(missing.diagnostics, "E1003", 3) != nullptr,
         "missing package name should anchor at the last package entry");

  const std::string hostedTrust = R"(
[package]
name = "hostedHardware"

[target]
triple = "x86_64-unknown-linux-gnu"
profile = "hosted"

[allocator]
default = true
symbol = "std.alloc.system"

[panic]
strategy = "abort"
stack = "symbols"

[oom]
strategy = "abort"

[trust]
ffi = false
hardware = true
inlineAsm = true
interrupts = true
dependencyTrust = false
)";
  const auto hosted = parseManifestText(hostedTrust, "Manifest.toml");
  expect(hosted.diagnostics.size() == 3,
         "hosted trust violation should report each forbidden capability");
  expect(findCode(hosted.diagnostics, "E1002", 22) != nullptr &&
             findCode(hosted.diagnostics, "E1002", 23) != nullptr &&
             findCode(hosted.diagnostics, "E1002", 24) != nullptr,
         "hosted trust diagnostics should point at each field line");

  const std::string kernelTrust = R"(
[package]
name = "kernelWithoutTrustReport"
version = "0.1.0"

[target]
triple = "x86_64-unknown-linux-gnu"
profile = "kernel"

[allocator]
default = false

[panic]
strategy = "handler"
handler = "kernel.panicHandler"
stack = "addresses"

[oom]
strategy = "handler"
handler = "kernel.oomHandler"

[trust]
ffi = false
hardware = true
dependencyTrust = false
)";
  const auto kernel = parseManifestText(kernelTrust, "Manifest.toml");
  expect(findCode(kernel.diagnostics, "E1002", 25) != nullptr,
         "kernel trust report error should anchor at the last trust entry");

  const std::string unwind = R"(
[package]
name = "panicUnwindStaged"
kind = "library"

[target]
triple = "x86_64-unknown-linux-gnu"
profile = "hosted"

[allocator]
default = true

[panic]
strategy = "unwind"

[oom]
strategy = "abort"
)";
  const auto unwindResult = parseManifestText(unwind, "Manifest.toml");
  const auto *staged = findCode(unwindResult.diagnostics, "E9003", 14);
  expect(staged != nullptr && staged->isStaged &&
             staged->feature == "panic-unwind",
         "panic unwind should be a staged E9003 diagnostic");
}

void testTomlErrorsAndJsonFormatting() {
  const std::string duplicate = R"(
[package]
name = "app"
name = "other"
)";
  const auto result = parseManifestText(duplicate, "Zeno.toml");
  expect(findCode(result.diagnostics, "E1001", 4) != nullptr,
         "duplicate keys should be rejected with a line anchor");

  const std::string unknown = R"(
[package]
name = "app"

[panic]
strategy = "abort"
stackTrace = true
)";
  const auto unknownResult = parseManifestText(unknown, "Zeno.toml");
  expect(findCode(unknownResult.diagnostics, "E1001", 7) != nullptr,
         "unknown fields should be rejected with E1001");

  Diagnostic diagnostic = makeError("E1002", "bad \"quote\"\nline", "manifest",
                                    "config",
                                    {"Zeno.toml", {10, 2, 3}, {14, 2, 7}});
  const std::string json = diagnosticToJson(diagnostic);
  expect(json.find("\"schemaVersion\":1") != std::string::npos &&
             json.find("\"code\":\"E1002\"") != std::string::npos &&
             json.find("bad \\\"quote\\\"\\nline") != std::string::npos &&
             json.find("\"startLine\":2") != std::string::npos &&
             json.find("\"isStaged\":false") != std::string::npos,
         "diagnostic JSON should follow schema v1 and escaping rules");
  expect(diagnosticToText(diagnostic).find("Zeno.toml:2:3: error[E1002]") ==
             0,
         "text diagnostics should include file, line, column and code");
}

void testIdentifierAndPathHelpers() {
  expect(isLegalLowerCamelIdentifier("cryptoCore"),
         "lowerCamel identifier should be accepted");
  expect(isLegalLowerCamelIdentifier("readU16Le"),
         "digits in lowerCamel identifier should be accepted");
  expect(!isLegalLowerCamelIdentifier("bad-name") &&
             !isLegalLowerCamelIdentifier("Upper") &&
             !isLegalLowerCamelIdentifier(""),
         "invalid identifiers should be rejected");
  expect(isAbsoluteDependencyPath("/opt/zeno/platform") &&
             !isAbsoluteDependencyPath("../platform"),
         "absolute path detection should distinguish relative paths");
  expect(isExactDependencyVersion("1.2.3") &&
             !isExactDependencyVersion("^1.2") &&
             !isExactDependencyVersion("1.2"),
         "exact dependency version validation should reject ranges");
}

} // namespace

int main() {
  try {
    testHostedManifestAndDefaults();
    testDependencyFormsAndValidation();
    testFailureDiagnosticsAndPositions();
    testTomlErrorsAndJsonFormatting();
    testIdentifierAndPathHelpers();
  } catch (const TestFailure &failure) {
    std::cerr << "manifest test failed: " << failure.what() << '\n';
    return 1;
  }
  return 0;
}
