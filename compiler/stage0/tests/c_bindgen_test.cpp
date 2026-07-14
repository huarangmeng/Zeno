#include "../src/c_bindgen.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>

#ifndef ZENO_LLVM_CLANG
#define ZENO_LLVM_CLANG "/opt/homebrew/Cellar/llvm@21/21.1.8/bin/clang"
#endif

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

CBindgenOptions options() {
  CBindgenOptions result;
  result.clangPath = ZENO_LLVM_CLANG;
  result.moduleName = "fixture.raw";
  result.targetTriple = "aarch64-apple-darwin";
  return result;
}

void testAllSupportedCShapesAndStableOutput() {
  const std::string header = R"C(
typedef unsigned int Count;
typedef int Samples[4];
typedef int (*Callback)(int value, const char *name);

typedef struct {
    signed char tag;
    unsigned short length;
    const float *values;
    double matrix[2][3];
    Callback callback;
} Packet;

typedef enum {
    MODE_COLD = -2,
    MODE_WARM,
    MODE_HOT = 9
} Mode;

struct Point {
    int x;
    int y;
};

float scale(float value, double factor);
long process_packet(const Packet *packet, Count count, Count *counts, int *output);
void install_callback(Callback callback);
)C";

  const auto first = bindgenCHeaderText(header, "ffi/sample.h", options());
  if (!first.succeeded()) {
    for (const auto &diagnostic : first.diagnostics)
      std::cerr << diagnostic.location.file << ':' << diagnostic.location.line
                << ':' << diagnostic.location.column << ' '
                << diagnostic.message << '\n';
  }
  expect(first.succeeded(), "supported C header must generate bindings");
  const auto second = bindgenCHeaderText(header, "ffi/sample.h", options());
  expect(second.source == first.source,
         "temporary paths and Clang AST ids must not affect output");

  const std::string expected = R"ZN(module fixture.raw;

// Generated from Clang AST JSON. C ABI helper types are provided by core.ffi.
pub type Count = U32;

pub type Samples = CArray<I32, 4>;

pub type Callback = CPointer<Fn<I32, CConstPointer<I8>, I32>>;

@layout(C)
pub struct Packet {
    pub tag: I8,
    pub length: U16,
    pub values: CConstPointer<F32>,
    pub matrix: CArray<CArray<F64, 3>, 2>,
    pub callback: Callback,
}

pub type Mode = I32;
pub const MODE_COLD: Mode = -2;
pub const MODE_WARM: Mode = -1;
pub const MODE_HOT: Mode = 9;

@layout(C)
pub struct Point {
    pub x: I32,
    pub y: I32,
}

trust extern "C" fn scale(value: F32, factor: F64) -> F32;

trust extern "C" fn process_packet(packet: CConstPointer<Packet>, count: Count, counts: CPointer<Count>, output: CPointer<I32>) -> I64;

trust extern "C" fn install_callback(callback: Callback);
)ZN";
  expect(first.source == expected,
         "bindings must preserve ABI names and canonical type mappings");
}

void testFileInputAndClangArguments() {
  const auto directory =
      std::filesystem::temp_directory_path() /
      ("zeno-bindgen-test-" + std::to_string(static_cast<long long>(getpid())));
  std::filesystem::create_directories(directory);
  const auto header = directory / "configured.h";
  {
    std::ofstream output(header);
    output << "typedef VALUE_TYPE Value;\n"
              "Value configured(Value value);\n";
  }
  auto configured = options();
  configured.definitions.push_back("VALUE_TYPE=unsigned long long");
  const auto result = bindgenCHeaderFile(header, configured);
  std::filesystem::remove(header);
  std::filesystem::remove(directory);
  expect(result.succeeded(), "file input and -D arguments must reach Clang");
  expect(result.source.find("pub type Value = U64;") != std::string::npos &&
             result.source.find(
                 "trust extern \"C\" fn configured(value: Value) -> Value;") !=
                 std::string::npos,
         "typedef ABI names must be retained in function signatures");
}

bool hasCode(const CBindgenResult &result, CBindgenDiagnosticCode code) {
  for (const auto &diagnostic : result.diagnostics) {
    if (diagnostic.code == code)
      return true;
  }
  return false;
}

void testUnsupportedTypesFailClosedAtSourceLocations() {
  const std::string header = R"C(
struct Broken {
    int flags : 3;
    long double exact;
};
)C";
  const auto result =
      bindgenCHeaderText(header, "ffi/unsupported.h", options());
  expect(!result.succeeded() && result.source.empty(),
         "unsupported ABI shapes must never produce partial bindings");
  expect(hasCode(result, CBindgenDiagnosticCode::UnsupportedDeclaration) &&
             hasCode(result, CBindgenDiagnosticCode::UnsupportedType),
         "bitfields and long double need distinct closed diagnostics");
  for (const auto &diagnostic : result.diagnostics) {
    expect(diagnostic.location.file == "ffi/unsupported.h" &&
               diagnostic.location.line != 0 && diagnostic.location.column != 0,
           "unsupported declarations need virtual file, line, and column");
  }

  const auto unionResult =
      bindgenCHeaderText("union Value { int number; float decimal; };\n",
                         "ffi/union.h", options());
  expect(!unionResult.succeeded() && unionResult.source.empty() &&
             hasCode(unionResult, CBindgenDiagnosticCode::UnsupportedType),
         "union layout must fail closed");

  const auto asmLabel = bindgenCHeaderText(
      "int api(void) __asm__(\"real_api_symbol\");\n", "ffi/asm.h", options());
  expect(!asmLabel.succeeded() && asmLabel.source.empty() &&
             hasCode(asmLabel, CBindgenDiagnosticCode::UnsupportedDeclaration),
         "unrepresentable explicit ABI labels must fail closed");
}

void testClangSyntaxFailureAndMissingFile() {
  const auto syntax =
      bindgenCHeaderText("int broken( ;\n", "ffi/broken.h", options());
  expect(!syntax.succeeded() && syntax.source.empty() &&
             hasCode(syntax, CBindgenDiagnosticCode::ClangFailed),
         "C syntax errors must come from the real Clang parser");

  const auto missing = bindgenCHeaderFile(
      "/tmp/zeno-bindgen-file-that-does-not-exist.h", options());
  expect(!missing.succeeded() &&
             hasCode(missing, CBindgenDiagnosticCode::IoError),
         "missing header should produce an IO diagnostic");
}

template <typename Callback>
void run(std::string_view name, Callback callback, int &failures) {
  try {
    callback();
    std::cout << "PASS " << name << '\n';
  } catch (const std::exception &error) {
    ++failures;
    std::cerr << "FAIL " << name << ": " << error.what() << '\n';
  }
}

} // namespace

int main() {
  int failures = 0;
  run("supported C shapes and stable output",
      testAllSupportedCShapesAndStableOutput, failures);
  run("file input and clang arguments", testFileInputAndClangArguments,
      failures);
  run("unsupported types fail closed",
      testUnsupportedTypesFailClosedAtSourceLocations, failures);
  run("clang and IO failures", testClangSyntaxFailureAndMissingFile, failures);
  return failures == 0 ? 0 : 1;
}
