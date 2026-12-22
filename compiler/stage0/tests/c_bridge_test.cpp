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

bool isLlvm22Clang(const fs::path &clang, const fs::path &directory) {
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
  return contents.find("version 22.") != std::string::npos;
}

fs::path findLlvm22Clang(const fs::path &directory) {
  std::vector<fs::path> candidates;
  if (const char *configured = std::getenv("ZENO_LLVM_CLANG"))
    candidates.emplace_back(configured);
  if (const char *tools = std::getenv("LLVM_TOOLS_BINARY_DIR"))
    candidates.emplace_back(fs::path(tools) / "clang");
  candidates.emplace_back("/opt/homebrew/opt/llvm@22/bin/clang");
  candidates.emplace_back("/usr/local/opt/llvm@22/bin/clang");
  const fs::path cellar = "/opt/homebrew/Cellar/llvm@22";
  if (fs::exists(cellar)) {
    for (const auto &entry : fs::directory_iterator(cellar))
      candidates.emplace_back(entry.path() / "bin/clang");
  }
  for (const auto &candidate : candidates) {
    if (isLlvm22Clang(candidate, directory))
      return candidate;
  }
  throw TestFailure("LLVM 22 clang was not found in the environment");
}

void writeFile(const fs::path &path, std::string_view contents) {
  std::ofstream output(path);
  output << contents;
  if (!output)
    throw TestFailure("failed to write " + path.string());
}

CBridgeType scalar(CBridgeScalar type) { return CBridgeType::scalarType(type); }

zeno::stage0::semantic::SourceSpan semanticSpan() {
  return {"CBridgeTest.zn", {0, 1, 1}, {1, 1, 2}};
}

zeno::stage0::semantic::SemanticIrModule semanticBridgeModule() {
  using namespace zeno::stage0::semantic;
  const SourceSpan span = semanticSpan();
  SemanticIrModule module;
  module.hir.span = span;
  module.hir.path = SymbolPath{{"bridge_fixture"}};
  module.mir.span = span;
  module.mir.path = module.hir.path;

  module.hir.types = {
      {HirTypeId{0}, span, HirPrimitiveType{HirPrimitiveKind::I32}},
      {HirTypeId{1}, span, HirPrimitiveType{HirPrimitiveKind::U8}},
      {HirTypeId{2}, span, HirPrimitiveType{HirPrimitiveKind::Unit}},
      {HirTypeId{3}, span, HirNamedType{HirDeclarationId{0}, {}}},
      {HirTypeId{4}, span, HirNamedType{HirDeclarationId{1}, {}}},
      {HirTypeId{5}, span, HirNamedType{HirDeclarationId{2}, {}}},
      {HirTypeId{6}, span, HirNamedType{HirDeclarationId{3}, {}}},
      {HirTypeId{7}, span, HirPrimitiveType{HirPrimitiveKind::String}},
      {HirTypeId{8}, span,
       HirNamedType{HirDeclarationId{4},
                    {HirTypeGenericArgument{HirTypeId{1}}}}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span, "Slice$mono$u8",
       HirStructDeclaration{
           {},
           {{span, "data", HirTypeId{8}, 0}, {span, "len", HirTypeId{0}, 1}}}},
      {HirDeclarationId{1}, span, "Text", HirStructDeclaration{}},
      {HirDeclarationId{2}, span, "Option$mono$u8",
       HirEnumDeclaration{
           {},
           {{span, "None", 0, {}},
            {span, "Some", 1, {{span, "value", HirTypeId{1}, 0}}}}}},
      {HirDeclarationId{3}, span, "Result$mono$i32_u8",
       HirEnumDeclaration{
           {},
           {{span, "Err", 0, {{span, "error", HirTypeId{1}, 0}}},
            {span, "Ok", 1, {{span, "value", HirTypeId{0}, 0}}}}}},
      {HirDeclarationId{4}, span, "RawPointer", HirStructDeclaration{}},
      {HirDeclarationId{5}, span, "process_bytes",
       HirFunctionDeclaration{HirFunctionId{0}}},
      {HirDeclarationId{6}, span, "find_byte",
       HirFunctionDeclaration{HirFunctionId{1}}},
      {HirDeclarationId{7}, span, "scalar_mix",
       HirFunctionDeclaration{HirFunctionId{2}}},
      {HirDeclarationId{8}, span, "main",
       HirFunctionDeclaration{HirFunctionId{3}}},
      {HirDeclarationId{9}, span, "private_helper",
       HirFunctionDeclaration{HirFunctionId{4}}},
      {HirDeclarationId{10}, span, "foreign",
       HirFunctionDeclaration{HirFunctionId{5}}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span, {}, std::nullopt},
      {HirBodyId{1}, span, {}, std::nullopt},
      {HirBodyId{2}, span, {}, std::nullopt},
      {HirBodyId{3}, span, {}, std::nullopt},
      {HirBodyId{4}, span, {}, std::nullopt},
  };
  const auto parameter = [&](std::uint32_t local, HirTypeId type,
                             AccessMode access = AccessMode::Read) {
    return HirParameter{span, local, HirPatternId{local}, type, access};
  };
  module.hir.functions = {
      {HirFunctionId{0},
       span,
       "zeno::process_bytes",
       {},
       {parameter(0, HirTypeId{0}),
        parameter(1, HirTypeId{3}, AccessMode::BorrowMutable),
        parameter(2, HirTypeId{4})},
       HirTypeId{6},
       HirBodyId{0},
       HirAbi::BridgeC,
       false,
       false,
       false,
       "process_bytes"},
      {HirFunctionId{1},
       span,
       "zeno::find_byte",
       {},
       {parameter(0, HirTypeId{3})},
       HirTypeId{5},
       HirBodyId{1},
       HirAbi::BridgeC,
       false,
       false,
       false,
       "find_byte"},
      {HirFunctionId{2},
       span,
       "zeno::scalar_mix",
       {},
       {parameter(0, HirTypeId{0})},
       HirTypeId{0},
       HirBodyId{2},
       HirAbi::BridgeC,
       false,
       false,
       false,
       "scalar_mix"},
      {HirFunctionId{3},
       span,
       "main",
       {},
       {},
       HirTypeId{0},
       HirBodyId{3},
       HirAbi::C,
       false,
       false},
      {HirFunctionId{4},
       span,
       "zeno::private_helper",
       {},
       {},
       HirTypeId{0},
       HirBodyId{4},
       HirAbi::Zeno,
       false,
       false},
      {HirFunctionId{5},
       span,
       "foreign",
       {},
       {},
       HirTypeId{0},
       std::nullopt,
       HirAbi::C,
       false,
       true},
  };
  for (std::uint32_t id = 0; id < 5; ++id) {
    MirFunction function;
    function.hirFunction = HirFunctionId{id};
    function.span = span;
    function.name = module.hir.functions[id].name;
    module.mir.functions.push_back(std::move(function));
  }
  return module;
}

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
      {"bytes", CBridgeType::slice(scalar(CBridgeScalar::U8), true)},
      {"name", CBridgeType::text()},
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
      {"bytes", CBridgeType::slice(scalar(CBridgeScalar::U8))},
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

void testSemanticModuleSelectionAndFailClosedLowering() {
  using namespace zeno::stage0::semantic;
  const auto module = semanticBridgeModule();
  const auto lowered = generateCBridgeThunks(module);
  expect(lowered.accepted() && lowered.thunkCount == 3,
         "defined monomorphic C ABI functions should lower from semantic IR");
  expectContains(lowered.llvmIr,
                 "define void @process_bytes(i32 %arg0, ptr %arg1.ptr, i64 "
                 "%arg1.len, ptr %arg2.ptr, i64 %arg2.len, ptr %out_result)",
                 "semantic Slice, Text, and Result should lower");
  expectContains(lowered.llvmIr,
                 "call { i1, i32, i8 } @\"zeno::process_bytes\"",
                 "merged thunk should call the qualified semantic symbol");
  expectContains(lowered.llvmIr, "define void @find_byte(",
                 "semantic Option return should lower through an out pointer");
  expectContains(lowered.llvmIr, "define i32 @scalar_mix(i32 %arg0)",
                 "semantic scalar bridge should remain scalar");
  expect(
      lowered.llvmIr.find("declare ") == std::string::npos,
      "production semantic thunks must merge without duplicate declarations");
  expect(lowered.llvmIr.find("private_helper") == std::string::npos &&
             lowered.llvmIr.find("foreign") == std::string::npos &&
             lowered.llvmIr.find("define i32 @main") == std::string::npos,
         "Zeno helpers, externs, and identity C definitions need no thunk");

  const auto lowered32 = generateCBridgeThunks(module, {32});
  expect(lowered32.accepted(), "32-bit semantic C bridge should lower");
  expectContains(lowered32.llvmIr,
                 "ptr %arg1.ptr, i32 %arg1.len, ptr %arg2.ptr, i32 "
                 "%arg2.len",
                 "target pointer width should control flattened slice lengths");

  auto identityOnly = module;
  identityOnly.hir.functions = {module.hir.functions[3]};
  CBridgeOptions invalidTarget;
  invalidTarget.pointerBitWidth = 128;
  const auto invalidTargetResult =
      generateCBridgeThunks(identityOnly, invalidTarget);
  expect(!invalidTargetResult.accepted() &&
             invalidTargetResult.llvmIr.empty() &&
             invalidTargetResult.diagnostics.size() == 1 &&
             invalidTargetResult.diagnostics.front().code ==
                 CBridgeDiagnosticCode::UnsupportedTarget,
         "module bridge must reject invalid targets even when no thunk is "
         "needed");

  auto renamed = module;
  renamed.hir.functions[1].exportedSymbol = "zeno_first";
  const auto explicitName = generateCBridgeThunks(renamed);
  expect(explicitName.accepted() &&
             explicitName.llvmIr.find("define void @zeno_first(") != std::string::npos &&
             explicitName.llvmIr.find("define void @find_byte(") == std::string::npos,
         "a bridge must use its explicit export name");
  renamed.hir.functions[1].exportedSymbol.reset();
  const auto missing = generateCBridgeThunks(renamed);
  expect(!missing.accepted() && missing.llvmIr.empty() &&
             missing.diagnostics.front().code == CBridgeDiagnosticCode::InvalidExportedSymbol,
         "missing export names must fail without guessing from function names");

  auto unsupported = module;
  unsupported.hir.functions[0].parameters[0].type = HirTypeId{7};
  const auto rejected = generateCBridgeThunks(unsupported);
  expect(!rejected.accepted() && rejected.llvmIr.empty() &&
             rejected.thunkCount == 0 &&
             rejected.diagnostics.front().code ==
                 CBridgeDiagnosticCode::UnsupportedSemanticType,
         "one unsupported semantic export must reject the complete bridge");

  auto generic = module;
  generic.hir.functions[2].genericParameters.push_back(
      {semanticSpan(), "T", HirGenericParameterKind::Type, std::nullopt});
  const auto genericRejected = generateCBridgeThunks(generic);
  expect(!genericRejected.accepted() && genericRejected.llvmIr.empty() &&
             genericRejected.diagnostics.front().code ==
                 CBridgeDiagnosticCode::GenericSemanticFunction,
         "generic C ABI functions must fail before producing partial IR");
}

void testLlvm22ObjectAndNativeExecution() {
  CBridgeSignature scalarSignature;
  scalarSignature.implementationSymbol = "zeno_scalar_abi";
  scalarSignature.exportedSymbol = "scalar_abi";
  scalarSignature.parameters = {
      {"flag", scalar(CBridgeScalar::Bool)},
      {"scale", scalar(CBridgeScalar::F64)},
      {"context", scalar(CBridgeScalar::RawPointer)},
      {"size", scalar(CBridgeScalar::USize)},
  };
  scalarSignature.result = scalar(CBridgeScalar::USize);
  CBridgeOptions mergedOptions;
  mergedOptions.emitImplementationDeclaration = false;
  const auto scalarThunk = generateCBridgeThunk(scalarSignature, mergedOptions);
  const auto semanticThunks = generateCBridgeThunks(semanticBridgeModule());
  expect(scalarThunk.accepted() && semanticThunks.accepted(),
         "native fixture thunks must lower");

  const std::string implementations = R"llvm(
define { i1, i32, i8 } @"zeno::process_bytes"(i32 %seed, { ptr, i64 } %bytes, { ptr, i64 } %name) {
entry:
  %bytes.data = extractvalue { ptr, i64 } %bytes, 0
  %bytes.len = extractvalue { ptr, i64 } %bytes, 1
  %name.data = extractvalue { ptr, i64 } %name, 0
  %name.len = extractvalue { ptr, i64 } %name, 1
  %byte = load i8, ptr %bytes.data
  %name.byte = load i8, ptr %name.data
  %byte.i32 = zext i8 %byte to i32
  %name.byte.i32 = zext i8 %name.byte to i32
  %lengths = add i64 %bytes.len, %name.len
  %lengths.i32 = trunc i64 %lengths to i32
  %value0 = add i32 %seed, %lengths.i32
  %value1 = add i32 %value0, %byte.i32
  %value = add i32 %value1, %name.byte.i32
  %ok = icmp sge i32 %seed, 0
  br i1 %ok, label %success, label %failure
success:
  %next.byte = add i8 %byte, 1
  store i8 %next.byte, ptr %bytes.data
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

define { i1, i8 } @"zeno::find_byte"({ ptr, i64 } %bytes) {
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

define i32 @"zeno::scalar_mix"(i32 %value) {
entry:
  ret i32 %value
}

define i64 @zeno_scalar_abi(i1 %flag, double %scale, ptr %context, i64 %size) {
entry:
  %flag.i64 = zext i1 %flag to i64
  %scale.i64 = fptoui double %scale to i64
  %has.context = icmp ne ptr %context, null
  %context.i64 = zext i1 %has.context to i64
  %sum0 = add i64 %size, %flag.i64
  %sum1 = add i64 %sum0, %scale.i64
  %sum2 = add i64 %sum1, %context.i64
  ret i64 %sum2
}
)llvm";

  const std::string harness = R"c(
#include <stdbool.h>
#include <stdint.h>

typedef struct {
  uint8_t tag;
  int32_t value;
  uint8_t error;
} ResultI32U8;

typedef struct {
  uint8_t tag;
  uint8_t value;
} OptionU8;

extern void process_bytes(int32_t seed, uint8_t *bytes, uintptr_t bytes_len,
                          const uint8_t *name, uintptr_t name_len,
                          ResultI32U8 *out);
extern void find_byte(const uint8_t *bytes, uintptr_t bytes_len,
                      OptionU8 *out);
extern int32_t scalar_mix(int32_t value);
extern uintptr_t scalar_abi(bool flag, double scale, void *context,
                            uintptr_t size);

int main(void) {
  uint8_t bytes[2] = {7, 9};
  const uint8_t name[3] = {4, 2, 1};

  ResultI32U8 success = {.tag = 0xEE, .value = -1, .error = 0xA5};
  process_bytes(37, bytes, 2, name, 3, &success);
  if (success.tag != 1 || success.value != 53 || success.error != 0xA5 ||
      bytes[0] != 8)
    return 11;

  OptionU8 some = {.tag = 0xEE, .value = 0xCC};
  find_byte(bytes, 2, &some);
  if (some.tag != 1 || some.value != 8)
    return 12;

  ResultI32U8 failure = {
      .tag = 0xEE, .value = INT32_C(0x12345678), .error = 0xA5};
  process_bytes(-1, bytes, 2, name, 3, &failure);
  if (failure.tag != 0 || failure.value != INT32_C(0x12345678) ||
      failure.error != 5 || bytes[0] != 8)
    return 13;

  OptionU8 none = {.tag = 0xEE, .value = 0x5A};
  find_byte(bytes, 0, &none);
  if (none.tag != 0 || none.value != 0x5A)
    return 14;
  if (scalar_mix(11) != 11)
    return 15;
  if (scalar_abi(true, 2.0, bytes, 11) != 15)
    return 16;
  return 0;
}
)c";

  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-c-bridge-" + std::to_string(static_cast<long long>(getpid())));
  fs::remove_all(directory);
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path bridgeIr = directory / "bridge.ll";
  const fs::path bridgeObject = directory / "bridge.o";
  const fs::path harnessC = directory / "harness.c";
  const fs::path harnessObject = directory / "harness.o";
  const fs::path executable = directory / "bridge-test";
  const fs::path log = directory / "clang.log";
  writeFile(bridgeIr,
            implementations + semanticThunks.llvmIr + scalarThunk.llvmIr);
  writeFile(harnessC, harness);

  const std::string compileBridge =
      shellQuote(clang) + " -x ir -c " + shellQuote(bridgeIr) + " -o " +
      shellQuote(bridgeObject) + " > " + shellQuote(log) + " 2>&1";
  expect(std::system(compileBridge.c_str()) == 0,
         "LLVM 22 clang must verify and compile generated bridge IR");
  expect(fs::exists(bridgeObject) && fs::file_size(bridgeObject) > 0,
         "bridge lowering must produce a real object file");
  const std::string compileHarness =
      shellQuote(clang) + " -std=c17 -c " + shellQuote(harnessC) + " -o " +
      shellQuote(harnessObject) + " >> " + shellQuote(log) + " 2>&1";
  expect(std::system(compileHarness.c_str()) == 0,
         "LLVM 22 clang must compile the independent C ABI harness");
  expect(fs::exists(harnessObject) && fs::file_size(harnessObject) > 0,
         "C ABI harness must produce a separate real object file");
  const std::string link = shellQuote(clang) + " " + shellQuote(bridgeObject) +
                           " " + shellQuote(harnessObject) + " -o " +
                           shellQuote(executable) + " >> " + shellQuote(log) +
                           " 2>&1";
  expect(std::system(link.c_str()) == 0,
         "LLVM 22 clang must link the generated bridge object");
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
    testSemanticModuleSelectionAndFailClosedLowering();
    testLlvm22ObjectAndNativeExecution();
    std::cout << "c bridge tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "c bridge test failed: " << error.what() << '\n';
    return 1;
  }
}
