#include "../src/c_bridge.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace zeno::stage0::cbridge;
namespace fs = std::filesystem;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

void expectContains(std::string_view text, std::string_view needle,
                    std::string_view message) {
  expect(text.find(needle) != std::string_view::npos, message);
}

std::string shellQuote(const fs::path &path) {
  std::string result = "'";
  for (const char value : path.string()) {
    if (value == '\'')
      result += "'\\''";
    else
      result += value;
  }
  result += '\'';
  return result;
}

bool isLlvm21Clang(const fs::path &clang, const fs::path &directory) {
  if (!fs::exists(clang))
    return false;
  const fs::path version = directory / "clang-version.txt";
  const std::string command =
      shellQuote(clang) + " --version > " + shellQuote(version) + " 2>&1";
  if (std::system(command.c_str()) != 0)
    return false;
  std::ifstream input(version);
  const std::string contents((std::istreambuf_iterator<char>(input)),
                             std::istreambuf_iterator<char>());
  return contents.find("version 21.") != std::string::npos;
}

fs::path findLlvm21Clang(const fs::path &directory) {
  std::vector<fs::path> candidates;
  if (const char *configured = std::getenv("ZENO_LLVM_CLANG"))
    candidates.emplace_back(configured);
  if (const char *tools = std::getenv("LLVM_TOOLS_BINARY_DIR"))
    candidates.emplace_back(fs::path(tools) / "clang");
  candidates.emplace_back("/opt/homebrew/opt/llvm@21/bin/clang");
  candidates.emplace_back("/usr/local/opt/llvm@21/bin/clang");
  const fs::path cellar = "/opt/homebrew/Cellar/llvm@21";
  if (fs::exists(cellar)) {
    for (const auto &entry : fs::directory_iterator(cellar))
      candidates.emplace_back(entry.path() / "bin/clang");
  }
  for (const auto &candidate : candidates) {
    if (isLlvm21Clang(candidate, directory))
      return candidate;
  }
  throw TestFailure("LLVM 21 clang was not found in the environment");
}

void writeFile(const fs::path &path, std::string_view contents) {
  std::ofstream output(path);
  output << contents;
  if (!output)
    throw TestFailure("failed to write " + path.string());
}

CBridgeType scalar(CBridgeScalar type) { return CBridgeType::scalarType(type); }

void testStructuredValidationAndStableDiagnostics() {
  CBridgeSignature invalid;
  invalid.implementationSymbol = "same";
  invalid.exportedSymbol = "same";
  invalid.parameters = {
      {"payload", CBridgeType::unsupported("String")},
      {"payload", CBridgeType::option(scalar(CBridgeScalar::I32))},
  };
  invalid.result = CBridgeType::result(scalar(CBridgeScalar::I32),
                                       CBridgeType::unsupported("OwnedError"));

  const auto rejected = generateCBridgeThunk(invalid);
  expect(!rejected.accepted() && rejected.llvmIr.empty(),
         "invalid bridge signatures must not expose partial LLVM IR");
  expect(rejected.diagnostics.size() == 5,
         "all structured bridge validation failures should be reported");
  expect(rejected.diagnostics[0].code == CBridgeDiagnosticCode::RecursiveSymbol,
         "symbol diagnostics should have stable ordering");
  expect(rejected.diagnostics[1].code ==
                 CBridgeDiagnosticCode::UnsupportedParameterType &&
             rejected.diagnostics[1].message ==
                 "CB0008: parameter payload has non-C-compatible bridge type "
                 "String",
         "unsupported owned parameter should have a stable diagnostic");
  expect(rejected.diagnostics[2].code ==
             CBridgeDiagnosticCode::DuplicateParameterName,
         "duplicate parameter diagnostics should be stable");
  expect(rejected.diagnostics.back().message ==
             "CB0009: return has non-C-compatible bridge type Result<I32, "
             "OwnedError>",
         "nested unsupported Result payload should be rejected structurally");

  CBridgeSignature invalidTarget;
  invalidTarget.implementationSymbol = "impl";
  invalidTarget.exportedSymbol = "bad-symbol";
  invalidTarget.result = scalar(CBridgeScalar::I32);
  const auto badTarget = generateCBridgeThunk(invalidTarget, {128});
  expect(!badTarget.accepted() && badTarget.diagnostics.size() == 2 &&
             badTarget.diagnostics[0].code ==
                 CBridgeDiagnosticCode::InvalidExportedSymbol &&
             badTarget.diagnostics[1].code ==
                 CBridgeDiagnosticCode::UnsupportedTarget,
         "symbol injection and unsupported target widths must fail closed");
}

void testLoweringShape() {
  CBridgeSignature signature;
  signature.implementationSymbol = "zeno_process";
  signature.exportedSymbol = "process_bytes";
  signature.parameters = {
      {"seed", scalar(CBridgeScalar::I32)},
      {"bytes", CBridgeType::arraySlice(scalar(CBridgeScalar::U8), true)},
      {"name", CBridgeType::stringSlice()},
  };
  signature.result = CBridgeType::result(scalar(CBridgeScalar::I32),
                                         scalar(CBridgeScalar::U8));

  const auto lowered = generateCBridgeThunk(signature);
  expect(lowered.accepted(), "valid structured C bridge should lower");
  expectContains(lowered.llvmIr,
                 "declare { i1, i32, i8 } @zeno_process(i32, { ptr, i64 "
                 "}, { ptr, i64 })",
                 "implementation ABI should preserve structured slices");
  expectContains(lowered.llvmIr,
                 "define void @process_bytes(i32 %arg0, ptr %arg1.ptr, i64 "
                 "%arg1.len, ptr %arg2.ptr, i64 %arg2.len, ptr "
                 "%out_result)",
                 "C ABI should flatten mutable and immutable slices");
  expectContains(lowered.llvmIr,
                 "%arg1.value = insertvalue { ptr, i64 } %arg1.value.0, i64 "
                 "%arg1.len, 1",
                 "slice ptr and len should form a real implementation value");
  expectContains(lowered.llvmIr,
                 "br i1 %tag, label %tagged.present, label %tagged.absent",
                 "Result lowering should branch on the implementation tag");
  expectContains(lowered.llvmIr, "store i8 %absent.value, ptr %absent.out",
                 "Result error payload should be written only on Err");

  CBridgeSignature option;
  option.implementationSymbol = "zeno_find";
  option.exportedSymbol = "find_byte";
  option.parameters = {
      {"bytes", CBridgeType::arraySlice(scalar(CBridgeScalar::U8))},
  };
  option.result = CBridgeType::option(scalar(CBridgeScalar::U8));
  const auto optionIr = generateCBridgeThunk(option);
  expect(optionIr.accepted(), "Option scalar return should lower");
  expectContains(optionIr.llvmIr, "declare { i1, i8 } @zeno_find",
                 "Option implementation should return an i1-tagged value");
  expect(optionIr.llvmIr.find("%absent.value") == std::string::npos,
         "Option None should not read or write a payload");

  CBridgeSignature scalarSignature;
  scalarSignature.implementationSymbol = "zeno_scalar_mix";
  scalarSignature.exportedSymbol = "scalar_mix";
  scalarSignature.parameters = {
      {"flag", scalar(CBridgeScalar::Bool)},
      {"scale", scalar(CBridgeScalar::F64)},
      {"context", scalar(CBridgeScalar::RawPointer)},
      {"size", scalar(CBridgeScalar::USize)},
  };
  scalarSignature.result = scalar(CBridgeScalar::USize);
  const auto scalarIr = generateCBridgeThunk(scalarSignature);
  expect(scalarIr.accepted(), "direct C-compatible scalars should lower");
  expectContains(
      scalarIr.llvmIr,
      "define i64 @scalar_mix(i1 %arg0, double %arg1, ptr %arg2, i64 %arg3)",
      "C-compatible bool, float, pointer, and size scalars should stay direct");
}

void testLlvm21ObjectAndNativeExecution() {
  CBridgeSignature resultSignature;
  resultSignature.implementationSymbol = "zeno_process";
  resultSignature.exportedSymbol = "process_bytes";
  resultSignature.parameters = {
      {"seed", scalar(CBridgeScalar::I32)},
      {"bytes", CBridgeType::arraySlice(scalar(CBridgeScalar::U8), true)},
      {"name", CBridgeType::stringSlice()},
  };
  resultSignature.result = CBridgeType::result(scalar(CBridgeScalar::I32),
                                               scalar(CBridgeScalar::U8));
  const auto resultThunk = generateCBridgeThunk(resultSignature);

  CBridgeSignature optionSignature;
  optionSignature.implementationSymbol = "zeno_find";
  optionSignature.exportedSymbol = "find_byte";
  optionSignature.parameters = {
      {"bytes", CBridgeType::arraySlice(scalar(CBridgeScalar::U8))},
  };
  optionSignature.result = CBridgeType::option(scalar(CBridgeScalar::U8));
  const auto optionThunk = generateCBridgeThunk(optionSignature);
  CBridgeSignature scalarSignature;
  scalarSignature.implementationSymbol = "zeno_scalar_mix";
  scalarSignature.exportedSymbol = "scalar_mix";
  scalarSignature.parameters = {
      {"flag", scalar(CBridgeScalar::Bool)},
      {"scale", scalar(CBridgeScalar::F64)},
      {"context", scalar(CBridgeScalar::RawPointer)},
      {"size", scalar(CBridgeScalar::USize)},
  };
  scalarSignature.result = scalar(CBridgeScalar::USize);
  const auto scalarThunk = generateCBridgeThunk(scalarSignature);
  expect(resultThunk.accepted() && optionThunk.accepted() &&
             scalarThunk.accepted(),
         "native fixture thunks must lower");

  const std::string implementations = R"llvm(
declare void @process_bytes(i32, ptr, i64, ptr, i64, ptr)
declare void @find_byte(ptr, i64, ptr)
declare i64 @scalar_mix(i1, double, ptr, i64)

define { i1, i32, i8 } @zeno_process(i32 %seed, { ptr, i64 } %bytes, { ptr, i64 } %name) {
entry:
  %bytes.len = extractvalue { ptr, i64 } %bytes, 1
  %name.len = extractvalue { ptr, i64 } %name, 1
  %lengths = add i64 %bytes.len, %name.len
  %lengths.i32 = trunc i64 %lengths to i32
  %value = add i32 %seed, %lengths.i32
  %ok = icmp sge i32 %seed, 0
  br i1 %ok, label %success, label %failure
success:
  %r0 = insertvalue { i1, i32, i8 } undef, i1 true, 0
  %r1 = insertvalue { i1, i32, i8 } %r0, i32 %value, 1
  %r2 = insertvalue { i1, i32, i8 } %r1, i8 0, 2
  ret { i1, i32, i8 } %r2
failure:
  %e0 = insertvalue { i1, i32, i8 } undef, i1 false, 0
  %e1 = insertvalue { i1, i32, i8 } %e0, i32 0, 1
  %e2 = insertvalue { i1, i32, i8 } %e1, i8 5, 2
  ret { i1, i32, i8 } %e2
}

define { i1, i8 } @zeno_find({ ptr, i64 } %bytes) {
entry:
  %data = extractvalue { ptr, i64 } %bytes, 0
  %length = extractvalue { ptr, i64 } %bytes, 1
  %present = icmp ugt i64 %length, 0
  br i1 %present, label %some, label %none
some:
  %value = load i8, ptr %data
  %s0 = insertvalue { i1, i8 } undef, i1 true, 0
  %s1 = insertvalue { i1, i8 } %s0, i8 %value, 1
  ret { i1, i8 } %s1
none:
  ret { i1, i8 } { i1 false, i8 0 }
}

define i64 @zeno_scalar_mix(i1 %flag, double %scale, ptr %context, i64 %size) {
entry:
  ret i64 %size
}

define i32 @main() {
entry:
  %bytes = alloca [2 x i8], align 1
  %byte0 = getelementptr inbounds [2 x i8], ptr %bytes, i32 0, i32 0
  store i8 7, ptr %byte0
  %byte1 = getelementptr inbounds [2 x i8], ptr %bytes, i32 0, i32 1
  store i8 9, ptr %byte1
  %name = alloca [3 x i8], align 1
  %result = alloca { i8, i32, i8 }, align 4
  call void @process_bytes(i32 37, ptr %bytes, i64 2, ptr %name, i64 3, ptr %result)
  %result.tag.ptr = getelementptr inbounds { i8, i32, i8 }, ptr %result, i32 0, i32 0
  %result.tag = load i8, ptr %result.tag.ptr
  %result.value.ptr = getelementptr inbounds { i8, i32, i8 }, ptr %result, i32 0, i32 1
  %result.value = load i32, ptr %result.value.ptr
  %option = alloca { i8, i8 }, align 1
  call void @find_byte(ptr %bytes, i64 2, ptr %option)
  %option.tag.ptr = getelementptr inbounds { i8, i8 }, ptr %option, i32 0, i32 0
  %option.tag = load i8, ptr %option.tag.ptr
  %option.value.ptr = getelementptr inbounds { i8, i8 }, ptr %option, i32 0, i32 1
  %option.value = load i8, ptr %option.value.ptr
  %error = alloca { i8, i32, i8 }, align 4
  call void @process_bytes(i32 -1, ptr %bytes, i64 2, ptr %name, i64 3, ptr %error)
  %error.tag.ptr = getelementptr inbounds { i8, i32, i8 }, ptr %error, i32 0, i32 0
  %error.tag = load i8, ptr %error.tag.ptr
  %error.value.ptr = getelementptr inbounds { i8, i32, i8 }, ptr %error, i32 0, i32 2
  %error.value = load i8, ptr %error.value.ptr
  %none = alloca { i8, i8 }, align 1
  call void @find_byte(ptr %bytes, i64 0, ptr %none)
  %none.tag.ptr = getelementptr inbounds { i8, i8 }, ptr %none, i32 0, i32 0
  %none.tag = load i8, ptr %none.tag.ptr
  %scalar = call i64 @scalar_mix(i1 true, double 0.000000e+00, ptr %bytes, i64 11)
  %result.ok = icmp eq i32 %result.value, 42
  %result.tag.ok = icmp eq i8 %result.tag, 1
  %option.tag.ok = icmp eq i8 %option.tag, 1
  %option.value.ok = icmp eq i8 %option.value, 7
  %error.tag.ok = icmp eq i8 %error.tag, 0
  %error.value.ok = icmp eq i8 %error.value, 5
  %none.tag.ok = icmp eq i8 %none.tag, 0
  %scalar.ok = icmp eq i64 %scalar, 11
  %ok0 = and i1 %result.ok, %result.tag.ok
  %ok1 = and i1 %option.tag.ok, %option.value.ok
  %ok2 = and i1 %error.tag.ok, %error.value.ok
  %ok3 = and i1 %none.tag.ok, %scalar.ok
  %ok4 = and i1 %ok0, %ok1
  %ok5 = and i1 %ok2, %ok3
  %all.ok = and i1 %ok4, %ok5
  %exit = select i1 %all.ok, i32 0, i32 91
  ret i32 %exit
}
)llvm";

  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-c-bridge-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm21Clang(directory);
  const fs::path thunkIr = directory / "bridge.ll";
  const fs::path thunkObject = directory / "bridge.o";
  const fs::path implementationIr = directory / "implementation.ll";
  const fs::path implementationObject = directory / "implementation.o";
  const fs::path executable = directory / "bridge-test";
  const fs::path log = directory / "clang.log";
  writeFile(thunkIr, resultThunk.llvmIr + "\n" + optionThunk.llvmIr + "\n" +
                         scalarThunk.llvmIr);
  writeFile(implementationIr, implementations);

  const std::string compile =
      shellQuote(clang) + " -x ir -c " + shellQuote(thunkIr) + " -o " +
      shellQuote(thunkObject) + " > " + shellQuote(log) + " 2>&1";
  expect(std::system(compile.c_str()) == 0,
         "LLVM 21 clang must verify and compile generated bridge IR");
  expect(fs::exists(thunkObject) && fs::file_size(thunkObject) > 0,
         "bridge lowering must produce a real object file");
  const std::string compileImplementation =
      shellQuote(clang) + " -x ir -c " + shellQuote(implementationIr) + " -o " +
      shellQuote(implementationObject) + " >> " + shellQuote(log) + " 2>&1";
  expect(std::system(compileImplementation.c_str()) == 0,
         "LLVM 21 clang must compile the Zeno ABI implementation fixture");
  const std::string link = shellQuote(clang) + " " + shellQuote(thunkObject) +
                           " " + shellQuote(implementationObject) + " -o " +
                           shellQuote(executable) + " >> " + shellQuote(log) +
                           " 2>&1";
  expect(std::system(link.c_str()) == 0,
         "LLVM 21 clang must link the generated bridge object");
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 0,
         "generated C bridge machine code should execute successfully");
  fs::remove_all(directory);
}

} // namespace

int main() {
  try {
    testStructuredValidationAndStableDiagnostics();
    testLoweringShape();
    testLlvm21ObjectAndNativeExecution();
    std::cout << "c bridge tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "c bridge test failed: " << error.what() << '\n';
    return 1;
  }
}
