#include "../src/llvm_lowering.h"
#include "../src/frontend_bridge.h"

#include <algorithm>
#include <cstdlib>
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
#include <variant>
#include <vector>

namespace {

using namespace zeno::stage0::semantic;
namespace fs = std::filesystem;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

SourceSpan span() { return {"LlvmLoweringTest.zn", {0, 1, 1}, {8, 1, 9}}; }

HirLiteral i32(std::int64_t value) {
  return {span(), HirTypeId{0}, HirConstValue{value}};
}

MirPlace place(MirLocalId local, AccessMode access = AccessMode::Read,
               std::vector<MirProjection> projections = {}) {
  return {span(), local, std::move(projections), access};
}

MirOperand copy(MirLocalId local, std::vector<MirProjection> projections = {}) {
  return MirCopyOperand{place(local, AccessMode::Read, std::move(projections))};
}

MirStatement assign(MirLocalId destination, MirRvalue value,
                    std::vector<MirProjection> projections = {}) {
  return {span(), MirAssignStatement{place(destination, AccessMode::Write,
                                           std::move(projections)),
                                     std::move(value)}};
}

MirTerminator terminator(MirTerminatorPayload payload) {
  return {span(), std::move(payload)};
}

MirLocal local(std::uint32_t id, std::string name, HirTypeId type,
               MirLocalKind kind = MirLocalKind::Temporary) {
  return {MirLocalId{id},      span(), std::move(name), type, kind,
          OwnershipKind::Copy, true,   std::nullopt};
}

SemanticIrModule makeExecutableModule() {
  constexpr HirTypeId i32Type{0};
  constexpr HirTypeId boolType{1};
  constexpr HirTypeId i64Type{2};
  constexpr HirTypeId tupleType{3};
  constexpr HirTypeId arrayType{4};
  constexpr HirTypeId structType{5};
  constexpr HirTypeId i32RefType{6};

  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "llvm_lowering"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32Type, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {boolType, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {i64Type, span(), HirPrimitiveType{HirPrimitiveKind::I64}},
      {tupleType, span(), HirTupleType{{i32Type, i32Type}}},
      {arrayType, span(), HirArrayType{i32Type, 2}},
      {structType, span(), HirNamedType{HirDeclarationId{0}, {}}},
      {i32RefType, span(),
       HirReferenceType{i32Type, AccessMode::BorrowMutable}},
      {HirTypeId{7}, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {HirTypeId{8}, span(), HirPrimitiveType{HirPrimitiveKind::Char}},
      {HirTypeId{9}, span(), HirPrimitiveType{HirPrimitiveKind::I8}},
      {HirTypeId{10}, span(), HirPrimitiveType{HirPrimitiveKind::I16}},
      {HirTypeId{11}, span(), HirPrimitiveType{HirPrimitiveKind::I128}},
      {HirTypeId{12}, span(), HirPrimitiveType{HirPrimitiveKind::U8}},
      {HirTypeId{13}, span(), HirPrimitiveType{HirPrimitiveKind::U16}},
      {HirTypeId{14}, span(), HirPrimitiveType{HirPrimitiveKind::U32}},
      {HirTypeId{15}, span(), HirPrimitiveType{HirPrimitiveKind::U64}},
      {HirTypeId{16}, span(), HirPrimitiveType{HirPrimitiveKind::U128}},
      {HirTypeId{17}, span(), HirPrimitiveType{HirPrimitiveKind::F32}},
      {HirTypeId{18}, span(), HirPrimitiveType{HirPrimitiveKind::F64}},
      {HirTypeId{19}, span(), HirPrimitiveType{HirPrimitiveKind::Never}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Pair",
       HirStructDeclaration{
           {},
           {{span(), "first", i32Type, 0}, {span(), "second", i32Type, 1}}}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), i32Type,
       HirBindingPattern{"value", HirBindingMode::Value, std::nullopt}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, std::nullopt},
      {HirBodyId{1}, span(), {}, std::nullopt},
      {HirBodyId{2}, span(), {}, std::nullopt},
  };
  module.hir.functions = {
      {HirFunctionId{0},
       span(),
       "twice",
       {},
       {{span(), 0, HirPatternId{0}, i32Type, AccessMode::Read}},
       i32Type,
       HirBodyId{0},
       HirAbi::Zeno,
       false,
       false},
      {HirFunctionId{1},
       span(),
       "main",
       {},
       {},
       i32Type,
       HirBodyId{1},
       HirAbi::C,
       false,
       false},
      {HirFunctionId{2},
       span(),
       "never_path",
       {},
       {},
       HirTypeId{19},
       HirBodyId{2},
       HirAbi::Zeno,
       false,
       false},
  };

  MirFunction twice;
  twice.hirFunction = HirFunctionId{0};
  twice.span = span();
  twice.name = "twice";
  twice.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      local(1, "value", i32Type, MirLocalKind::Parameter),
  };
  twice.entry = MirBasicBlockId{0};
  twice.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {assign(MirLocalId{0},
               MirBinaryRvalue{HirBinaryOperator::Multiply, copy(MirLocalId{1}),
                               MirConstantOperand{i32(2)}})},
       terminator(MirReturnTerminator{})},
  };

  MirFunction main;
  main.hirFunction = HirFunctionId{1};
  main.span = span();
  main.name = "main";
  main.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      local(1, "x", i32Type, MirLocalKind::User),
      local(2, "condition", boolType),
      local(3, "tuple", tupleType),
      local(4, "wide", i64Type),
      local(5, "array", arrayType),
      local(6, "index", i32Type),
      local(7, "pair", structType),
      local(8, "reference", i32RefType),
      local(9, "loaded", i32Type),
      local(10, "unit", HirTypeId{7}),
      local(11, "character", HirTypeId{8}),
      local(12, "small_signed", HirTypeId{9}),
      local(13, "medium_signed", HirTypeId{10}),
      local(14, "wide_signed", HirTypeId{11}),
      local(15, "small_unsigned", HirTypeId{12}),
      local(16, "medium_unsigned", HirTypeId{13}),
      local(17, "word_unsigned", HirTypeId{14}),
      local(18, "wide_unsigned", HirTypeId{15}),
      local(19, "widest_unsigned", HirTypeId{16}),
      local(20, "single_float", HirTypeId{17}),
      local(21, "double_float", HirTypeId{18}),
  };
  main.entry = MirBasicBlockId{0};

  const std::vector<MirProjection> tupleFirst{MirFieldProjection{0, i32Type}};
  const std::vector<MirProjection> tupleSecond{MirFieldProjection{1, i32Type}};
  const std::vector<MirProjection> pairFirst{MirFieldProjection{0, i32Type}};
  const std::vector<MirProjection> pairSecond{MirFieldProjection{1, i32Type}};
  const std::vector<MirProjection> indexed{MirIndexProjection{MirLocalId{6}}};
  const std::vector<MirProjection> dereferenced{MirDerefProjection{}};

  MirBasicBlock entry{
      MirBasicBlockId{0},
      span(),
      false,
      {
          {span(), MirStorageLiveStatement{MirLocalId{1}}},
          assign(MirLocalId{1}, MirUseRvalue{MirConstantOperand{i32(20)}}),
          assign(MirLocalId{3},
                 MirAggregateRvalue{
                     MirAggregateKind::Tuple,
                     std::nullopt,
                     {},
                     {copy(MirLocalId{1}), MirConstantOperand{i32(2)}}}),
          assign(MirLocalId{1},
                 MirBinaryRvalue{HirBinaryOperator::Add,
                                 copy(MirLocalId{3}, tupleFirst),
                                 copy(MirLocalId{3}, tupleSecond)}),
          assign(MirLocalId{7},
                 MirAggregateRvalue{
                     MirAggregateKind::Struct,
                     HirDeclarationId{0},
                     {},
                     {copy(MirLocalId{1}), MirConstantOperand{i32(1)}}}),
          assign(MirLocalId{1},
                 MirBinaryRvalue{HirBinaryOperator::Add,
                                 copy(MirLocalId{7}, pairFirst),
                                 copy(MirLocalId{7}, pairSecond)}),
          assign(MirLocalId{5},
                 MirAggregateRvalue{
                     MirAggregateKind::Array,
                     std::nullopt,
                     {},
                     {MirConstantOperand{i32(3)}, MirConstantOperand{i32(4)}}}),
          assign(MirLocalId{6}, MirUseRvalue{MirConstantOperand{i32(1)}}),
          assign(MirLocalId{1},
                 MirBinaryRvalue{HirBinaryOperator::Add, copy(MirLocalId{1}),
                                 copy(MirLocalId{5}, indexed)}),
          assign(MirLocalId{4}, MirCastRvalue{copy(MirLocalId{1}), i64Type}),
          assign(MirLocalId{1}, MirCastRvalue{copy(MirLocalId{4}), i32Type}),
          assign(
              MirLocalId{8},
              MirBorrowRvalue{AccessMode::BorrowMutable,
                              place(MirLocalId{1}, AccessMode::BorrowMutable)}),
          assign(MirLocalId{8}, MirUseRvalue{MirConstantOperand{i32(6)}},
                 dereferenced),
          assign(MirLocalId{9},
                 MirUseRvalue{copy(MirLocalId{8}, dereferenced)}),
          assign(MirLocalId{2}, MirBinaryRvalue{HirBinaryOperator::Greater,
                                                copy(MirLocalId{9}),
                                                MirConstantOperand{i32(0)}}),
          assign(MirLocalId{21},
                 MirUnaryRvalue{HirUnaryOperator::Negate,
                                MirConstantOperand{{span(), HirTypeId{18},
                                                    HirConstValue{1.5}}}}),
      },
      terminator(MirSwitchIntTerminator{
          copy(MirLocalId{2}),
          {{HirConstValue{true},
            MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}}},
          MirEdge{MirBasicBlockId{2}, MirEdgeKind::Normal}})};

  MirBasicBlock positive{MirBasicBlockId{1},
                         span(),
                         false,
                         {},
                         terminator(MirCallTerminator{
                             MirFunctionOperand{HirFunctionId{0}, {}},
                             {copy(MirLocalId{1})},
                             place(MirLocalId{1}, AccessMode::Write),
                             MirEdge{MirBasicBlockId{3}, MirEdgeKind::Normal},
                             std::nullopt})};
  MirBasicBlock negative{
      MirBasicBlockId{2},
      span(),
      false,
      {assign(MirLocalId{1},
              MirUnaryRvalue{HirUnaryOperator::Negate, copy(MirLocalId{1})})},
      terminator(
          MirGotoTerminator{MirEdge{MirBasicBlockId{3}, MirEdgeKind::Normal}})};
  MirBasicBlock finish{
      MirBasicBlockId{3},
      span(),
      false,
      {assign(MirLocalId{0},
              MirBinaryRvalue{HirBinaryOperator::Add, copy(MirLocalId{1}),
                              MirConstantOperand{i32(1)}}),
       {span(), MirStorageDeadStatement{MirLocalId{1}}}},
      terminator(MirDropTerminator{
          place(MirLocalId{3}, AccessMode::Move), std::nullopt,
          MirEdge{MirBasicBlockId{4}, MirEdgeKind::Normal},
          MirEdge{MirBasicBlockId{5}, MirEdgeKind::Cleanup}})};
  MirBasicBlock returned{
      MirBasicBlockId{4}, span(), false, {}, terminator(MirReturnTerminator{})};
  MirBasicBlock cleanup{MirBasicBlockId{5},
                        span(),
                        true,
                        {},
                        terminator(MirUnreachableTerminator{})};
  main.blocks = {std::move(entry),  std::move(positive), std::move(negative),
                 std::move(finish), std::move(returned), std::move(cleanup)};

  MirFunction never;
  never.hirFunction = HirFunctionId{2};
  never.span = span();
  never.name = "never_path";
  never.locals = {
      local(0, "return", HirTypeId{19}, MirLocalKind::Return),
  };
  never.entry = MirBasicBlockId{0};
  never.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {},
       terminator(MirUnreachableTerminator{})},
  };

  module.mir.functions = {std::move(twice), std::move(main), std::move(never)};
  return module;
}

SemanticIrModule makeEnumExecutableModule() {
  constexpr HirTypeId i32Type{0};
  constexpr HirTypeId choiceType{1};
  constexpr HirDeclarationId choiceDeclaration{0};

  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "llvm_enum_lowering"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32Type, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {choiceType, span(), HirNamedType{choiceDeclaration, {}}},
  };
  module.hir.declarations = {
      {choiceDeclaration, span(), "Choice",
       HirEnumDeclaration{
           {},
           {{span(), "None", 3, {}},
            {span(), "Some", 7,
             {{span(), "value", i32Type, 0}}}}}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, std::nullopt},
  };
  module.hir.functions = {
      {HirFunctionId{0}, span(), "main", {}, {}, i32Type, HirBodyId{0},
       HirAbi::C, false, false},
  };

  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      local(1, "none", choiceType, MirLocalKind::User),
      local(2, "some", choiceType, MirLocalKind::User),
      local(3, "none_tag", i32Type),
      local(4, "some_tag", i32Type),
      local(5, "payload", i32Type),
  };
  const std::vector<MirProjection> somePayload{
      MirDowncastProjection{choiceDeclaration, 1},
      MirFieldProjection{0, i32Type},
  };
  main.entry = MirBasicBlockId{0};
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {
           assign(MirLocalId{1},
                  MirAggregateRvalue{MirAggregateKind::EnumVariant,
                                     choiceDeclaration,
                                     {},
                                     {},
                                     MirEnumVariantIdentity{0, 3}}),
           assign(MirLocalId{3},
                  MirDiscriminantRvalue{place(MirLocalId{1})}),
           assign(MirLocalId{2},
                  MirAggregateRvalue{
                      MirAggregateKind::EnumVariant,
                      choiceDeclaration,
                      {},
                      {MirConstantOperand{i32(35)}},
                      MirEnumVariantIdentity{1, 7}}),
           assign(MirLocalId{4},
                  MirDiscriminantRvalue{place(MirLocalId{2})}),
           assign(MirLocalId{5},
                  MirUseRvalue{copy(MirLocalId{2}, somePayload)}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{3}),
                                  copy(MirLocalId{4})}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}),
                                  copy(MirLocalId{5})}),
       },
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions.push_back(std::move(main));
  return module;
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
  const fs::path versionFile = directory / "clang-version.txt";
  const std::string command =
      shellQuote(clang) + " --version > " + shellQuote(versionFile) + " 2>&1";
  if (std::system(command.c_str()) != 0)
    return false;
  std::ifstream input(versionFile);
  const std::string version((std::istreambuf_iterator<char>(input)),
                            std::istreambuf_iterator<char>());
  return version.find("version 22.") != std::string::npos;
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

void testExplicitExportNames() {
  auto module = makeExecutableModule();
  auto &function = module.hir.functions.front();
  function.abi = HirAbi::C;
  function.exportedSymbol = "doubleValue";
  const auto direct = lowerSemanticMirToLlvmIr(module);
  expect(direct.accepted() &&
             direct.ir.find("define i32 @doubleValue(") != std::string::npos &&
             direct.ir.find("call i32 @doubleValue(") != std::string::npos,
         "direct exports and their calls must use the same external symbol");

  function.abi = HirAbi::BridgeC;
  const auto bridged = lowerSemanticMirToLlvmIr(module);
  expect(bridged.accepted() &&
             bridged.ir.find("define i32 @twice(") != std::string::npos &&
             bridged.ir.find("@doubleValue(") == std::string::npos,
         "only the generated wrapper publishes a bridge export");
}

void testVerifiedLoweringAndMachineCode() {
  const SemanticIrModule module = makeExecutableModule();
  const auto verification = verifySemanticIr(module);
  if (!verification.accepted()) {
    std::string message = "test module failed semantic verification:";
    for (const auto &issue : verification.issues)
      message += "\n- " + issue.message;
    throw TestFailure(message);
  }
  const LlvmLoweringResult lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "verified MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("define i32 @main()") != std::string::npos,
         "lowering should define a C-compatible main");
  expect(lowered.ir.find("switch i1") != std::string::npos,
         "multi-block MIR should lower switch-int");
  expect(lowered.ir.find("insertvalue") != std::string::npos &&
             lowered.ir.find("getelementptr") != std::string::npos,
         "aggregate construction and field places should be real IR");
  expect(lowered.ir.find("call i32 @tests.llvm_lowering.twice") !=
             std::string::npos,
         "direct MIR calls should lower to LLVM calls");
  expect(lowered.ir.find("define void @tests.llvm_lowering.never_path()") !=
             std::string::npos,
         "Never results should lower to a non-returning void CFG");
  expect(lowered.ir.find("alloca i128") != std::string::npos &&
             lowered.ir.find("alloca float") != std::string::npos &&
             lowered.ir.find("alloca double") != std::string::npos &&
             lowered.ir.find("alloca {}") != std::string::npos,
         "scalar primitive layouts should reach concrete LLVM types");
  expect(lowered.ir.find("bb5:") != std::string::npos,
         "cleanup basic blocks should remain explicit LLVM blocks");

  const fs::path directory = fs::temp_directory_path() /
                             ("zeno-llvm-lowering-" +
                              std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path ir = directory / "module.ll";
  const fs::path object = directory / "module.o";
  const fs::path executable = directory / "module-test";
  const fs::path log = directory / "clang.log";
  writeFile(ir, lowered.ir);

  const std::string compile = shellQuote(clang) + " -x ir -c " +
                              shellQuote(ir) + " -o " + shellQuote(object) +
                              " > " + shellQuote(log) + " 2>&1";
  expect(std::system(compile.c_str()) == 0,
         "LLVM 22 clang should compile generated IR into an object");
  expect(fs::exists(object) && fs::file_size(object) > 0,
         "LLVM lowering test should produce a non-empty object file");

  const std::string link = shellQuote(clang) + " " + shellQuote(object) +
                           " -o " + shellQuote(executable) + " >> " +
                           shellQuote(log) + " 2>&1";
  expect(std::system(link.c_str()) == 0,
         "LLVM 22 clang should link the generated object");
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 13,
         "generated machine code should exit with MIR-computed value 13");
  fs::remove_all(directory);
}

void testEnumTagPayloadObjectLinkAndRun() {
  const SemanticIrModule module = makeEnumExecutableModule();
  const auto verification = verifySemanticIr(module);
  if (!verification.accepted()) {
    std::string message = "enum module failed semantic verification:";
    for (const auto &issue : verification.issues)
      message += "\n- " + issue.message;
    throw TestFailure(message);
  }
  const LlvmLoweringResult lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "enum MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("%type.1 = type { i32, [1 x i128] }") !=
             std::string::npos,
         "enum should have deterministic tag plus payload storage layout");
  expect(lowered.ir.find("store i32 3") != std::string::npos &&
             lowered.ir.find("store i32 7") != std::string::npos &&
             lowered.ir.find("store i32 35") != std::string::npos,
         "both variant tags and payload should be materialized in LLVM IR");

  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-enum-lowering-" +
       std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path ir = directory / "enum.ll";
  const fs::path object = directory / "enum.o";
  const fs::path executable = directory / "enum-test";
  const fs::path log = directory / "clang.log";
  writeFile(ir, lowered.ir);

  const std::string compile = shellQuote(clang) + " -x ir -c " +
                              shellQuote(ir) + " -o " + shellQuote(object) +
                              " > " + shellQuote(log) + " 2>&1";
  expect(std::system(compile.c_str()) == 0,
         "LLVM 22 clang should compile enum IR into an object");
  expect(fs::exists(object) && fs::file_size(object) > 0,
         "enum lowering should produce a non-empty object file");
  const std::string link = shellQuote(clang) + " " + shellQuote(object) +
                           " -o " + shellQuote(executable) + " >> " +
                           shellQuote(log) + " 2>&1";
  expect(std::system(link.c_str()) == 0,
         "LLVM 22 clang should link enum machine code");
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 45,
         "enum machine code should return None tag + Some tag + payload");
  fs::remove_all(directory);
}

void testRejectedAndUnsupportedInputsProduceNoIr() {
  auto invalid = makeExecutableModule();
  invalid.mir.functions[1].entry = MirBasicBlockId{99};
  const auto rejected = lowerSemanticMirToLlvmIr(invalid);
  expect(!rejected.accepted() && rejected.ir.empty() &&
             !rejected.diagnostics.empty() &&
             rejected.diagnostics.front().code ==
                 LlvmLoweringDiagnosticCode::SemanticIrRejected,
         "unverified semantic MIR must never produce LLVM IR");

  const auto bare = lowerMirToLlvmIr(makeExecutableModule().mir);
  expect(!bare.accepted() && bare.ir.empty() && bare.diagnostics.size() == 1 &&
             bare.diagnostics.front().code ==
                 LlvmLoweringDiagnosticCode::MissingSemanticContext,
         "bare MirModule should diagnose its missing semantic type context");

  auto unwind = makeExecutableModule();
  auto &call = std::get<MirCallTerminator>(
      unwind.mir.functions[1].blocks[1].terminator.payload);
  call.cleanup = MirEdge{MirBasicBlockId{5}, MirEdgeKind::Cleanup};
  const auto unsupported = lowerSemanticMirToLlvmIr(unwind);
  expect(!unsupported.accepted() && unsupported.ir.empty(),
         "unsupported unwind ABI must not leak partial IR");
  expect(std::any_of(unsupported.diagnostics.begin(),
                     unsupported.diagnostics.end(),
                     [](const auto &diagnostic) {
                       return diagnostic.code ==
                              LlvmLoweringDiagnosticCode::UnsupportedUnwind;
                     }),
         "call cleanup should report a structured unwind diagnostic");

  auto inferredLocal = makeExecutableModule();
  inferredLocal.hir.types.push_back(
      {HirTypeId{20}, span(), HirInferredType{77}});
  inferredLocal.mir.functions[1].locals.push_back(
      local(22, "inferred", HirTypeId{20}));
  const auto unsupportedInferred = lowerSemanticMirToLlvmIr(inferredLocal);
  expect(!unsupportedInferred.accepted() && unsupportedInferred.ir.empty() &&
             std::any_of(unsupportedInferred.diagnostics.begin(),
                         unsupportedInferred.diagnostics.end(),
                         [](const auto &diagnostic) {
                           return diagnostic.code ==
                                  LlvmLoweringDiagnosticCode::UnsupportedType;
                         }),
         "unresolved inferred types should be reported as a structured "
         "diagnostic");
}

fs::path findRuntimeLibrary(const fs::path &directory) {
  std::vector<fs::path> candidates;
#ifdef ZENO_STAGE0_RUNTIME_LIB
  candidates.emplace_back(ZENO_STAGE0_RUNTIME_LIB);
#endif
  if (const char *configured = std::getenv("ZENO_STAGE0_RUNTIME_LIB"))
    candidates.emplace_back(configured);
  fs::path current = fs::current_path();
  for (int depth = 0; depth < 6; ++depth) {
    candidates.emplace_back(current / "runtime/libzeno-stage0-runtime-hosted.a");
    candidates.emplace_back(current /
                             "runtime/stage0/libzeno-stage0-runtime-hosted.a");
    candidates.emplace_back(current / "libzeno-stage0-runtime-hosted.a");
    candidates.emplace_back(current / "build/runtime/"
                                      "libzeno-stage0-runtime-hosted.a");
    candidates.emplace_back(current / "build/runtime/stage0/"
                                      "libzeno-stage0-runtime-hosted.a");
    if (!current.has_parent_path() || current.parent_path() == current)
      break;
    current = current.parent_path();
  }
  (void)directory;
  for (const auto &candidate : candidates) {
    if (fs::exists(candidate) && fs::file_size(candidate) > 0)
      return candidate;
  }
  throw TestFailure(
      "libzeno-stage0-runtime-hosted.a was not found; set "
      "ZENO_STAGE0_RUNTIME_LIB");
}

std::string readFile(const fs::path &path) {
  std::ifstream input(path);
  return std::string((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
}

int compileAndLink(const fs::path &directory, std::string_view irText,
                   const fs::path &clang, const fs::path &executable,
                   bool linkRuntime, fs::path *runtimeLibrary = nullptr) {
  const fs::path ir = directory / (executable.filename().string() + ".ll");
  const fs::path object =
      directory / (executable.filename().string() + ".o");
  const fs::path log = directory / (executable.filename().string() + ".log");
  writeFile(ir, irText);
  const std::string compile = shellQuote(clang) + " -x ir -c " +
                              shellQuote(ir) + " -o " + shellQuote(object) +
                              " > " + shellQuote(log) + " 2>&1";
  if (std::system(compile.c_str()) != 0)
    throw TestFailure("clang failed to compile IR:\n" + readFile(log));
  std::string link = shellQuote(clang) + " " + shellQuote(object);
  if (linkRuntime) {
    const fs::path library =
        runtimeLibrary != nullptr ? *runtimeLibrary
                                  : findRuntimeLibrary(directory);
    link += " " + shellQuote(library);
#if defined(__APPLE__)
    link += " -lc++";
#else
    link += " -lstdc++";
#endif
  }
  link += " -o " + shellQuote(executable) + " >> " + shellQuote(log) +
          " 2>&1";
  if (std::system(link.c_str()) != 0)
    throw TestFailure("clang failed to link IR:\n" + readFile(log));
  return 0;
}

SemanticIrModule makeHelloModule() {
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  constexpr HirTypeId u64{2};
  constexpr HirTypeId u8{3};
  constexpr HirTypeId text{4};
  constexpr HirTypeId u64Ref{5};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "hello"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {u64, span(), HirPrimitiveType{HirPrimitiveKind::U64}},
      {u8, span(), HirPrimitiveType{HirPrimitiveKind::U8}},
      {text, span(), HirNamedType{HirDeclarationId{0}, {}}},
      {u64Ref, span(),
       HirReferenceType{u64, AccessMode::BorrowMutable}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Text",
       HirStructDeclaration{{}, {}, HirViewKind::None, true,
                            HirBuiltinTypeRole::Text}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), text, HirWildcardPattern{}},
      {HirPatternId{1}, span(), u64Ref, HirWildcardPattern{}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {
      {HirFunctionId{0}, span(), "main", {}, {}, unit, HirBodyId{0},
       HirAbi::Zeno, false, false},
      {HirFunctionId{1}, span(), "zeno_stage0_io_write_stdout", {},
       {{span(), 0, HirPatternId{0}, text, AccessMode::Read},
        {span(), 1, HirPatternId{1}, u64Ref, AccessMode::Read}},
       i32, std::nullopt, HirAbi::C, false, true},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals = {
      local(0, "return", unit, MirLocalKind::Return),
      local(1, "text", text),
      local(2, "written", u64),
      local(3, "written_ref", u64Ref),
      local(4, "status", i32, MirLocalKind::Temporary),
  };
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {assign(MirLocalId{1},
               MirUseRvalue{MirConstantOperand{
                   {span(), text,
                    HirConstValue{std::string("Hello, Zeno!\n")}}}}),
        assign(MirLocalId{3},
               MirBorrowRvalue{AccessMode::BorrowMutable,
                               place(MirLocalId{2}, AccessMode::BorrowMutable)})},
       terminator(MirCallTerminator{
           MirFunctionOperand{HirFunctionId{1}, {}},
           {copy(MirLocalId{1}), copy(MirLocalId{3})},
           place(MirLocalId{4}, AccessMode::Write),
           MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{1}, span(), false, {},
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions.push_back(std::move(main));
  return module;
}

void testHelloEquivalentLinksRuntimeAndRuns() {
  const SemanticIrModule module = makeHelloModule();
  expect(verifySemanticIr(module).accepted(),
         "hello-equivalent MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "hello MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("define void @zeno.main()") != std::string::npos &&
             lowered.ir.find("define i32 @main(i32 %argc, ptr %argv)") !=
                 std::string::npos &&
             lowered.ir.find("call void @zeno_stage0_env_init(i32 %argc, ptr "
                             "%argv)") != std::string::npos,
         "Zeno main must get a native argc/argv wrapper calling env_init");
  expect(lowered.ir.find("call i32 @zeno_stage0_io_write_stdout") !=
             std::string::npos &&
             lowered.ir.find("private unnamed_addr constant [14 x i8] "
                             "c\"Hello, Zeno!\\0A\\00\"") !=
                 std::string::npos,
         "string constants and host IO calls must lower to concrete LLVM IR");

  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-hello-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "hello";
  const fs::path stdoutPath = directory / "stdout.txt";
  const fs::path stderrPath = directory / "stderr.txt";
  compileAndLink(directory, lowered.ir, clang, executable, true);
  const std::string command = shellQuote(executable) + " > " +
                              shellQuote(stdoutPath) + " 2> " +
                              shellQuote(stderrPath);
  const int status = std::system(command.c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 0,
         "linked hello binary must exit with code 0; stderr=" +
             readFile(stderrPath));
  expect(readFile(stdoutPath) == "Hello, Zeno!\n",
         "linked hello binary must write the real stdout payload");
  fs::remove_all(directory);
}

SemanticIrModule makeWrappingModule() {
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "wrapping"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {
      {HirFunctionId{0}, span(), "main", {}, {}, i32, HirBodyId{0},
       HirAbi::C, false, false},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals = {
      local(0, "return", i32, MirLocalKind::Return),
      local(1, "value", i32),
  };
  const auto wrapLiteral = [&](std::int64_t value) {
    return MirConstantOperand{
        {span(), i32, HirConstValue{std::int64_t{value}}}};
  };
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {
           assign(MirLocalId{1},
                  MirUseRvalue{wrapLiteral(250)}),
           assign(MirLocalId{1},
                  MirBinaryRvalue{HirBinaryOperator::AddWrapping,
                                  copy(MirLocalId{1}), wrapLiteral(10)}),
           assign(MirLocalId{1},
                  MirBinaryRvalue{HirBinaryOperator::SubtractWrapping,
                                  copy(MirLocalId{1}), wrapLiteral(255)}),
           assign(MirLocalId{1},
                  MirBinaryRvalue{HirBinaryOperator::MultiplyWrapping,
                                  copy(MirLocalId{1}), wrapLiteral(60)}),
           assign(MirLocalId{0}, MirUseRvalue{copy(MirLocalId{1})}),
       },
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions.push_back(std::move(main));
  return module;
}

void testCheckedAndWrappingArithmetic() {
  const auto checked = lowerSemanticMirToLlvmIr(makeExecutableModule());
  expect(checked.accepted() &&
             checked.ir.find("@llvm.smul.with.overflow.i32") !=
                 std::string::npos &&
             checked.ir.find("@llvm.sadd.with.overflow.i32") !=
                 std::string::npos &&
             checked.ir.find("@llvm.trap") != std::string::npos,
         "default integer arithmetic must lower to overflow checks with traps");

  const SemanticIrModule module = makeWrappingModule();
  expect(verifySemanticIr(module).accepted(),
         "wrapping arithmetic MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  expect(lowered.accepted() &&
             lowered.ir.find("with.overflow") == std::string::npos &&
             lowered.ir.find("add i32") != std::string::npos &&
             lowered.ir.find("sub i32") != std::string::npos &&
             lowered.ir.find("mul i32") != std::string::npos,
         "wrapping arithmetic must lower to plain LLVM add/sub/mul");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-wrap-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "wrap";
  compileAndLink(directory, lowered.ir, clang, executable, false);
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 44,
         "wrapping arithmetic must produce (250+%10-%255)*%60 == 300");
  fs::remove_all(directory);
}

SemanticIrModule makeStringSliceModule() {
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  constexpr HirTypeId u64{2};
  constexpr HirTypeId u8{3};
  constexpr HirTypeId text{4};
  constexpr HirTypeId sliceType{5};
  constexpr HirTypeId mutSliceType{6};
  constexpr HirTypeId bytesAlias{7};
  constexpr HirTypeId declText{0};
  constexpr HirTypeId declSlice{1};
  constexpr HirTypeId declMutSlice{2};
  constexpr HirTypeId declBytes{3};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "string_slice"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {u64, span(), HirPrimitiveType{HirPrimitiveKind::U64}},
      {u8, span(), HirPrimitiveType{HirPrimitiveKind::U8}},
      {text, span(), HirNamedType{HirDeclarationId{0}, {}}},
      {sliceType, span(),
       HirNamedType{HirDeclarationId{1},
                    {HirTypeGenericArgument{HirTypeId{3}}}}},
      {mutSliceType, span(),
       HirNamedType{HirDeclarationId{2},
                    {HirTypeGenericArgument{HirTypeId{3}}}}},
      {bytesAlias, span(), HirNamedType{HirDeclarationId{3}, {}}},
  };
  module.hir.declarations = {
      {HirDeclarationId{0}, span(), "Text",
       HirStructDeclaration{{}, {}, HirViewKind::None, true,
                            HirBuiltinTypeRole::Text}},
      {HirDeclarationId{1}, span(), "Slice",
       HirStructDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {}, HirViewKind::None, true, HirBuiltinTypeRole::Slice}},
      {HirDeclarationId{2}, span(), "MutSlice",
       HirStructDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {}, HirViewKind::None, false, HirBuiltinTypeRole::MutSlice}},
      {HirDeclarationId{3}, span(), "Bytes",
       HirTypeAliasDeclaration{{}, sliceType}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), sliceType, HirWildcardPattern{}},
      {HirPatternId{1}, span(), mutSliceType, HirWildcardPattern{}},
      {HirPatternId{2}, span(), bytesAlias, HirWildcardPattern{}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, std::nullopt},
      {HirBodyId{1}, span(), {}, std::nullopt},
      {HirBodyId{2}, span(), {}, std::nullopt},
      {HirBodyId{3}, span(), {}, std::nullopt},
  };
  module.hir.functions = {
      {HirFunctionId{0}, span(), "sliceLen", {},
       {{span(), 0, HirPatternId{0}, sliceType, AccessMode::Read}},
       u64, HirBodyId{0}, HirAbi::Zeno, false, false},
      {HirFunctionId{1}, span(), "mutSliceLen", {},
       {{span(), 0, HirPatternId{1}, mutSliceType, AccessMode::Read}},
       u64, HirBodyId{1}, HirAbi::Zeno, false, false},
      {HirFunctionId{2}, span(), "main", {}, {}, i32, HirBodyId{2},
       HirAbi::C, false, false},
      {HirFunctionId{3}, span(), "bytesLen", {},
       {{span(), 0, HirPatternId{2}, bytesAlias, AccessMode::Read}},
       u64, HirBodyId{3}, HirAbi::Zeno, false, false},
  };

  MirFunction sliceLen;
  sliceLen.hirFunction = HirFunctionId{0};
  sliceLen.span = span();
  sliceLen.name = "sliceLen";
  sliceLen.entry = MirBasicBlockId{0};
  sliceLen.locals = {
      local(0, "return", u64, MirLocalKind::Return),
      local(1, "slice", sliceType, MirLocalKind::Parameter),
  };
  sliceLen.blocks = {
      {MirBasicBlockId{0}, span(), false,
       {assign(MirLocalId{0},
               MirLenRvalue{place(MirLocalId{1})})},
       terminator(MirReturnTerminator{})},
  };
  MirFunction mutSliceLen;
  mutSliceLen.hirFunction = HirFunctionId{1};
  mutSliceLen.span = span();
  mutSliceLen.name = "mutSliceLen";
  mutSliceLen.entry = MirBasicBlockId{0};
  mutSliceLen.locals = {
      local(0, "return", u64, MirLocalKind::Return),
      local(1, "slice", mutSliceType, MirLocalKind::Parameter),
  };
  mutSliceLen.blocks = {
      {MirBasicBlockId{0}, span(), false,
       {assign(MirLocalId{0},
               MirLenRvalue{place(MirLocalId{1})})},
       terminator(MirReturnTerminator{})},
  };
  MirFunction bytesLen;
  bytesLen.hirFunction = HirFunctionId{3};
  bytesLen.span = span();
  bytesLen.name = "bytesLen";
  bytesLen.entry = MirBasicBlockId{0};
  bytesLen.locals = {
      local(0, "return", u64, MirLocalKind::Return),
      local(1, "bytes", bytesAlias, MirLocalKind::Parameter),
  };
  bytesLen.blocks = {
      {MirBasicBlockId{0}, span(), false,
       {assign(MirLocalId{0},
               MirLenRvalue{place(MirLocalId{1})})},
       terminator(MirReturnTerminator{})},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{2};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals = {
      local(0, "return", i32, MirLocalKind::Return),
      local(1, "text", text),
      local(2, "length", u64),
      local(3, "index", u64),
      local(4, "byte", u8),
  };
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {
           assign(MirLocalId{1},
                  MirUseRvalue{MirConstantOperand{
                      {span(), text, HirConstValue{std::string("Zeno")}}}}),
           assign(MirLocalId{3},
                  MirUseRvalue{MirConstantOperand{
                      {span(), u64, HirConstValue{std::uint64_t{1}}}}}),
           assign(MirLocalId{4},
                  MirUseRvalue{copy(MirLocalId{1}, {MirIndexProjection{
                                                        MirLocalId{3}}})}),
           assign(MirLocalId{2},
                  MirLenRvalue{place(MirLocalId{1})}),
           assign(MirLocalId{0},
                  MirCastRvalue{copy(MirLocalId{2}), i32}),
       },
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions = {std::move(sliceLen), std::move(mutSliceLen),
                          std::move(bytesLen), std::move(main)};
  return module;
}

void testTextAndSliceLowering() {
  const SemanticIrModule module = makeStringSliceModule();
  expect(verifySemanticIr(module).accepted(),
         "Text/Slice lowering MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "Text/Slice MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("define i64 @tests.string_slice.sliceLen({ ptr, i64 } "
                         "%arg0)") != std::string::npos &&
             lowered.ir.find("define i64 @tests.string_slice.mutSliceLen({ ptr, "
                             "i64 } %arg0)") != std::string::npos &&
             lowered.ir.find("define i64 @tests.string_slice.bytesLen({ ptr, "
                             "i64 } %arg0)") != std::string::npos &&
             lowered.ir.find("icmp uge i64") != std::string::npos &&
             lowered.ir.find("getelementptr inbounds i8, ptr") !=
                 std::string::npos,
         "Text/Slice/MutSlice must lower to ptr+length pairs with checked "
         "indexing");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-slice-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "slice";
  compileAndLink(directory, lowered.ir, clang, executable, false);
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 4,
         "string constant length must lower to runtime value 4");
  fs::remove_all(directory);
}

SemanticIrModule makeOptionResultModule() {
  constexpr HirTypeId i32{0};
  constexpr HirTypeId i8{1};
  constexpr HirTypeId optionType{2};
  constexpr HirTypeId resultType{3};
  constexpr HirDeclarationId optionDecl{0};
  constexpr HirDeclarationId resultDecl{1};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "option_result"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {i8, span(), HirPrimitiveType{HirPrimitiveKind::I8}},
      {optionType, span(),
       HirNamedType{optionDecl, {HirTypeGenericArgument{i32}}}},
      {resultType, span(),
       HirNamedType{resultDecl,
                    {HirTypeGenericArgument{i32},
                     HirTypeGenericArgument{i8}}}},
  };
  module.hir.declarations = {
      {optionDecl, span(), "Option",
       HirEnumDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {{span(), "Some", 0, {{span(), "value", i32, 0}}},
            {span(), "None", 1, {}}}}},
      {resultDecl, span(), "Result",
       HirEnumDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt},
            {span(), "E", HirGenericParameterKind::Type, std::nullopt}},
           {{span(), "Ok", 0, {{span(), "value", i32, 0}}},
            {span(), "Err", 1, {{span(), "error", i8, 0}}}}}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {
      {HirFunctionId{0}, span(), "main", {}, {}, i32, HirBodyId{0},
       HirAbi::C, false, false},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals = {
      local(0, "return", i32, MirLocalKind::Return),
      local(1, "some", optionType),
      local(2, "none", optionType),
      local(3, "ok", resultType),
      local(4, "err", resultType),
      local(5, "some_tag", i32),
      local(6, "none_tag", i32),
      local(7, "ok_tag", i32),
      local(8, "err_tag", i32),
      local(9, "some_payload", i32),
      local(10, "ok_payload", i32),
      local(11, "err_payload", i8),
      local(12, "err_wide", i32),
  };
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {
           assign(MirLocalId{1},
                  MirAggregateRvalue{
                      MirAggregateKind::EnumVariant,
                      optionDecl,
                      {},
                      {MirConstantOperand{
                          {span(), i32, HirConstValue{std::int64_t{35}}}}},
                      MirEnumVariantIdentity{0, 0}}),
           assign(MirLocalId{2},
                  MirAggregateRvalue{MirAggregateKind::EnumVariant, optionDecl,
                                     {}, {}, MirEnumVariantIdentity{1, 1}}),
           assign(MirLocalId{3},
                  MirAggregateRvalue{
                      MirAggregateKind::EnumVariant,
                      resultDecl,
                      {},
                      {MirConstantOperand{
                          {span(), i32, HirConstValue{std::int64_t{7}}}}},
                      MirEnumVariantIdentity{0, 0}}),
           assign(MirLocalId{4},
                  MirAggregateRvalue{
                      MirAggregateKind::EnumVariant,
                      resultDecl,
                      {},
                      {MirConstantOperand{
                          {span(), i8, HirConstValue{std::int64_t{2}}}}},
                      MirEnumVariantIdentity{1, 1}}),
           assign(MirLocalId{5},
                  MirDiscriminantRvalue{place(MirLocalId{1})}),
           assign(MirLocalId{6},
                  MirDiscriminantRvalue{place(MirLocalId{2})}),
           assign(MirLocalId{7},
                  MirDiscriminantRvalue{place(MirLocalId{3})}),
           assign(MirLocalId{8},
                  MirDiscriminantRvalue{place(MirLocalId{4})}),
           assign(MirLocalId{9},
                  MirUseRvalue{copy(
                      MirLocalId{1},
                      {MirDowncastProjection{optionDecl, 0},
                       MirFieldProjection{0, i32}})}),
           assign(MirLocalId{10},
                  MirUseRvalue{copy(
                      MirLocalId{3},
                      {MirDowncastProjection{resultDecl, 0},
                       MirFieldProjection{0, i32}})}),
           assign(MirLocalId{11},
                  MirUseRvalue{copy(
                      MirLocalId{4},
                      {MirDowncastProjection{resultDecl, 1},
                       MirFieldProjection{0, i8}})}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{5}), copy(MirLocalId{6})}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}), copy(MirLocalId{7})}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}), copy(MirLocalId{8})}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}), copy(MirLocalId{9})}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}), copy(MirLocalId{10})}),
           assign(MirLocalId{12},
                  MirCastRvalue{copy(MirLocalId{11}), i32}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}),
                                  copy(MirLocalId{12})}),
       },
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions.push_back(std::move(main));
  return module;
}

void testTaggedOptionResultLowering() {
  const SemanticIrModule module = makeOptionResultModule();
  expect(verifySemanticIr(module).accepted(),
         "Option/Result MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "Option/Result MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("%type.2 = type { i1, i32 }") != std::string::npos &&
             lowered.ir.find("%type.3 = type { i1, i32, i8 }") !=
                 std::string::npos &&
             lowered.ir.find("store i1 1") != std::string::npos &&
             lowered.ir.find("store i1 0") != std::string::npos,
         "Option/Result must use canonical i1-tagged union layouts");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-tagged-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "tagged";
  compileAndLink(directory, lowered.ir, clang, executable, false);
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 46,
         "tagged Option/Result tags and payloads must compute 46");
  fs::remove_all(directory);
}

SemanticIrModule makeBorrowReturnModule() {
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  constexpr HirTypeId i32Ref{2};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "borrow_return"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {i32Ref, span(),
       HirReferenceType{i32, AccessMode::BorrowShared}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), i32Ref, HirWildcardPattern{}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {
      {HirFunctionId{0}, span(), "borrow", {},
       {{span(), 0, HirPatternId{0}, i32Ref, AccessMode::Read}},
       i32, HirBodyId{0}, HirAbi::Zeno, false, false, false, std::nullopt,
       HirReturnMode::SharedBorrow, false, {}},
  };
  MirFunction borrow;
  borrow.hirFunction = HirFunctionId{0};
  borrow.span = span();
  borrow.name = "borrow";
  borrow.entry = MirBasicBlockId{0};
  borrow.locals = {
      local(0, "return", i32, MirLocalKind::Return),
      local(1, "reference", i32Ref, MirLocalKind::Parameter),
  };
  borrow.blocks = {
      {MirBasicBlockId{0}, span(), false,
       {assign(MirLocalId{0},
               MirBorrowRvalue{
                   AccessMode::BorrowShared,
                   place(MirLocalId{1}, AccessMode::Read,
                         {MirDerefProjection{}})})},
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions.push_back(std::move(borrow));
  return module;
}

void testBorrowReturnLowersToPointer() {
  const SemanticIrModule module = makeBorrowReturnModule();
  expect(verifySemanticIr(module).accepted(),
         "borrow return MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "borrow return MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("define ptr @tests.borrow_return.borrow(ptr %arg0)") !=
                 std::string::npos &&
             lowered.ir.find("ret ptr") != std::string::npos,
         "shared/mutable borrow returns must lower to ptr ABI results");
}

SemanticIrModule makeWrapperModule() {
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  constexpr HirTypeId payloadType{2};
  constexpr HirTypeId boxType{3};
  constexpr HirTypeId sharedType{4};
  constexpr HirTypeId guardType{5};
  constexpr HirDeclarationId payloadDecl{0};
  constexpr HirDeclarationId boxDecl{1};
  constexpr HirDeclarationId sharedDecl{2};
  constexpr HirDeclarationId guardDecl{3};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "wrappers"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {payloadType, span(), HirNamedType{payloadDecl, {}}},
      {boxType, span(),
       HirNamedType{boxDecl, {HirTypeGenericArgument{payloadType}}}},
      {sharedType, span(),
       HirNamedType{sharedDecl, {HirTypeGenericArgument{payloadType}}}},
      {guardType, span(),
       HirNamedType{guardDecl, {HirTypeGenericArgument{payloadType}}}},
  };
  module.hir.declarations = {
      {payloadDecl, span(), "Payload",
       HirStructDeclaration{{}, {{span(), "value", i32, 0}}}},
      {boxDecl, span(), "Box",
       HirStructDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {}, HirViewKind::None, false, HirBuiltinTypeRole::Box}},
      {sharedDecl, span(), "Shared",
       HirStructDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {}, HirViewKind::None, false, HirBuiltinTypeRole::Shared}},
      {guardDecl, span(), "MutexGuard",
       HirStructDeclaration{
           {{span(), "T", HirGenericParameterKind::Type, std::nullopt}},
           {}, HirViewKind::None, false,
           HirBuiltinTypeRole::MutexGuard}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {
      {HirFunctionId{0}, span(), "main", {}, {}, i32, HirBodyId{0},
       HirAbi::C, false, false},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals = {
      local(0, "return", i32, MirLocalKind::Return),
      local(1, "payload", payloadType),
      local(2, "boxed", boxType),
      local(3, "shared", sharedType),
      local(4, "guard", guardType),
      local(5, "value", i32),
  };
  const std::vector<MirProjection> wrapperValue{
      MirFieldProjection{0, payloadType},
      MirFieldProjection{0, i32}};
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {
           assign(MirLocalId{1},
                  MirAggregateRvalue{
                      MirAggregateKind::Struct,
                      payloadDecl,
                      {},
                      {MirConstantOperand{
                          {span(), i32, HirConstValue{std::int64_t{42}}}}}}),
           assign(MirLocalId{2},
                  MirAggregateRvalue{MirAggregateKind::Struct, boxDecl, {},
                                     {copy(MirLocalId{1})}}),
           assign(MirLocalId{5}, MirUseRvalue{copy(MirLocalId{2},
                                                   wrapperValue)}),
           assign(MirLocalId{0}, MirUseRvalue{copy(MirLocalId{5})}),
           assign(MirLocalId{3},
                  MirAggregateRvalue{MirAggregateKind::Struct, sharedDecl,
                                     {}, {copy(MirLocalId{1})}}),
           assign(MirLocalId{5},
                  MirUseRvalue{copy(MirLocalId{3}, wrapperValue)}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}), copy(MirLocalId{5})}),
           assign(MirLocalId{4},
                  MirAggregateRvalue{MirAggregateKind::Struct, guardDecl, {},
                                     {copy(MirLocalId{1})}}),
           assign(MirLocalId{5},
                  MirUseRvalue{copy(MirLocalId{4}, wrapperValue)}),
           assign(MirLocalId{0},
                  MirBinaryRvalue{HirBinaryOperator::Add,
                                  copy(MirLocalId{0}), copy(MirLocalId{5})}),
       },
       terminator(MirDropTerminator{
           place(MirLocalId{2}, AccessMode::Move), std::nullopt,
           MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{1},
       span(),
       false,
       {},
       terminator(MirDropTerminator{
           place(MirLocalId{3}, AccessMode::Move), std::nullopt,
           MirEdge{MirBasicBlockId{2}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{2},
       span(),
       false,
       {},
       terminator(MirDropTerminator{
           place(MirLocalId{4}, AccessMode::Move), std::nullopt,
           MirEdge{MirBasicBlockId{3}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{3}, span(), false, {},
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions.push_back(std::move(main));
  return module;
}

void testBoxSharedMutexGuardLowering() {
  const SemanticIrModule module = makeWrapperModule();
  expect(verifySemanticIr(module).accepted(),
         "wrapper MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "wrapper MIR failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("@zeno_stage0_box_init_copy_default") !=
             std::string::npos &&
             lowered.ir.find("@zeno_stage0_box_drop") != std::string::npos &&
             lowered.ir.find("atomicrmw sub ptr") != std::string::npos &&
             lowered.ir.find("@zeno_stage0_allocator_deallocate") !=
                 std::string::npos &&
             lowered.ir.find("@zeno_stage0_mutex_unlock") !=
                 std::string::npos,
         "Box/Shared/MutexGuard must lower construction, projection, and drop "
         "cleanup");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-wrapobj-" +
       std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "wrappers";
  compileAndLink(directory, lowered.ir, clang, executable, true);
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 126,
         "Box/Shared/MutexGuard projection must compute 42*3 == 126");
  fs::remove_all(directory);
}

void testExpectFailureTrap() {
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "expect"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {
      {HirFunctionId{0}, span(), "main", {}, {}, i32, HirBodyId{0},
       HirAbi::C, false, false},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.facts.effects.add(Effect::MayPanic);
  main.locals = {local(0, "return", i32, MirLocalKind::Return)};
  main.blocks = {
      {MirBasicBlockId{0}, span(), false, {},
       terminator(MirPanicTerminator{"expect failed", std::nullopt})},
  };
  module.mir.functions.push_back(std::move(main));
  expect(verifySemanticIr(module).accepted(),
         "panic terminator MIR must verify with MayPanic");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  expect(lowered.accepted() &&
             lowered.ir.find("call void @llvm.trap()") != std::string::npos &&
             lowered.ir.find("unreachable") != std::string::npos,
         "expect/panic failure must lower to a trap and unreachable");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-trap-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path object = directory / "trap.o";
  writeFile(directory / "trap.ll", lowered.ir);
  const std::string compile = shellQuote(clang) + " -x ir -c " +
                              shellQuote(directory / "trap.ll") + " -o " +
                              shellQuote(object);
  expect(std::system(compile.c_str()) == 0 &&
             fs::exists(object) && fs::file_size(object) > 0,
         "trap lowering must compile to a real object");
  fs::remove_all(directory);
}

SemanticIrModule makeMutPointerModule() {
  constexpr HirTypeId i32Type{0};
  constexpr HirTypeId unitType{1};
  constexpr HirTypeId counterType{2};
  constexpr HirDeclarationId counterDecl{0};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "mut_pointer_abi"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32Type, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {unitType, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {counterType, span(), HirNamedType{counterDecl, {}}},
  };
  module.hir.declarations = {
      {counterDecl, span(), "Counter",
       HirStructDeclaration{{}, {{span(), "value", i32Type, 0}}}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), counterType, HirWildcardPattern{}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, std::nullopt},
      {HirBodyId{1}, span(), {}, std::nullopt},
  };
  HirFunction bump;
  bump.id = HirFunctionId{0};
  bump.span = span();
  bump.name = "bump";
  bump.parameters = {{span(), 0, HirPatternId{0}, counterType, AccessMode::Write}};
  bump.returnType = unitType;
  bump.body = HirBodyId{0};
  bump.abi = HirAbi::Zeno;
  HirFunction mainFunction;
  mainFunction.id = HirFunctionId{1};
  mainFunction.span = span();
  mainFunction.name = "main";
  mainFunction.returnType = i32Type;
  mainFunction.body = HirBodyId{1};
  mainFunction.abi = HirAbi::C;
  module.hir.functions = {std::move(bump), std::move(mainFunction)};

  MirFunction bumpMir;
  bumpMir.hirFunction = HirFunctionId{0};
  bumpMir.span = span();
  bumpMir.name = "bump";
  bumpMir.entry = MirBasicBlockId{0};
  bumpMir.locals = {
      local(0, "return", unitType, MirLocalKind::Return),
      {MirLocalId{1}, span(), "counter", counterType,
       MirLocalKind::Parameter, OwnershipKind::MutableBorrow, true,
       std::nullopt},
  };
  bumpMir.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {assign(MirLocalId{0},
               MirUseRvalue{MirConstantOperand{
                   HirLiteral{span(), unitType, HirUnitValue{}}}})},
       terminator(MirReturnTerminator{})},
  };
  // Overwrite the statement list with the in-place field increment.
  bumpMir.blocks.front().statements = {
      assign(MirLocalId{1},
             MirBinaryRvalue{HirBinaryOperator::Add,
                             copy(MirLocalId{1}, {MirFieldProjection{0, i32Type}}),
                             MirConstantOperand{
                                 HirLiteral{span(), i32Type, std::int64_t{1}}}},
             {MirFieldProjection{0, i32Type}}),
      assign(MirLocalId{0},
             MirUseRvalue{MirConstantOperand{
                 HirLiteral{span(), unitType, HirUnitValue{}}}}),
  };

  MirFunction mainMir;
  mainMir.hirFunction = HirFunctionId{1};
  mainMir.span = span();
  mainMir.name = "main";
  mainMir.entry = MirBasicBlockId{0};
  mainMir.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      local(1, "counter", counterType, MirLocalKind::User),
  };
  const std::vector<MirProjection> valueField{
      MirFieldProjection{0, i32Type}};
  mainMir.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {assign(MirLocalId{1},
               MirAggregateRvalue{
                   MirAggregateKind::Struct,
                   counterDecl,
                   {},
                   {MirConstantOperand{
                       HirLiteral{span(), i32Type, std::int64_t{41}}}}})},
       terminator(MirCallTerminator{
           MirFunctionOperand{HirFunctionId{0}, {}},
           {MirCopyOperand{place(MirLocalId{1}, AccessMode::Write)}},
           std::nullopt,
           MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{1},
       span(),
       false,
       {assign(MirLocalId{0},
               MirUseRvalue{copy(MirLocalId{1}, valueField)})},
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions = {std::move(bumpMir), std::move(mainMir)};
  return module;
}

void testMutParameterPointerAbi() {
  const SemanticIrModule module = makeMutPointerModule();
  expect(verifySemanticIr(module).accepted(),
         "mut parameter pointer ABI MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "mut parameter module failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("define void @tests.mut_pointer_abi.bump(ptr %arg0)") !=
                 std::string::npos &&
             lowered.ir.find("store i32") != std::string::npos,
         "mut parameters must use a pointer ABI and store through it");
  expect(lowered.ir.find("call void @tests.mut_pointer_abi.bump(ptr %local.") !=
             std::string::npos,
         "mut call sites must pass the caller storage pointer");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-mut-abi-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "mut";
  compileAndLink(directory, lowered.ir, clang, executable, false);
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 42,
         "mut parameter call must mutate caller storage in place (41 + 1)");
  fs::remove_all(directory);
}

SemanticIrModule makeDynDispatchModule() {
  constexpr HirTypeId i32Type{0};
  constexpr HirTypeId unitType{1};
  constexpr HirTypeId dynType{2};
  constexpr HirTypeId counterType{3};
  constexpr HirDeclarationId writerDecl{0};
  constexpr HirDeclarationId counterDecl{1};
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "dyn_dispatch"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  module.hir.types = {
      {i32Type, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {unitType, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {dynType, span(), HirNamedType{writerDecl, {}}},
      {counterType, span(), HirNamedType{counterDecl, {}}},
  };
  module.hir.declarations = {
      {writerDecl, span(), "Writer", HirStructDeclaration{}},
      {counterDecl, span(), "Counter",
       HirStructDeclaration{{}, {{span(), "value", i32Type, 0}}}},
  };
  module.hir.patterns = {
      {HirPatternId{0}, span(), counterType, HirWildcardPattern{}},
      {HirPatternId{1}, span(), i32Type, HirWildcardPattern{}},
      {HirPatternId{2}, span(), dynType, HirWildcardPattern{}},
      {HirPatternId{3}, span(), i32Type, HirWildcardPattern{}},
  };
  module.hir.bodies = {
      {HirBodyId{0}, span(), {}, std::nullopt},
      {HirBodyId{1}, span(), {}, std::nullopt},
      {HirBodyId{2}, span(), {}, std::nullopt},
  };
  auto parameter = [&](std::uint32_t localId, HirTypeId type,
                       AccessMode access, bool isSelf,
                       HirPatternId pattern) {
    HirParameter parameter;
    parameter.span = span();
    parameter.local = localId;
    parameter.pattern = pattern;
    parameter.type = type;
    parameter.access = access;
    parameter.isSelf = isSelf;
    return parameter;
  };
  HirFunction iface;
  iface.id = HirFunctionId{0};
  iface.span = span();
  iface.name = "Writer.write";
  iface.parameters = {parameter(0, dynType, AccessMode::Write, true,
                                HirPatternId{2}),
                      parameter(1, i32Type, AccessMode::Read, false,
                                HirPatternId{3})};
  iface.returnType = i32Type;
  iface.abi = HirAbi::Zeno;
  iface.isExtern = true;
  iface.isInterfaceMethod = true;
  HirFunction concrete;
  concrete.id = HirFunctionId{1};
  concrete.span = span();
  concrete.name = "Counter.write";
  concrete.parameters = {parameter(0, counterType, AccessMode::Write, true,
                                   HirPatternId{0}),
                         parameter(1, i32Type, AccessMode::Read, false,
                                   HirPatternId{1})};
  concrete.returnType = i32Type;
  concrete.body = HirBodyId{0};
  concrete.abi = HirAbi::Zeno;
  HirFunction relay;
  relay.id = HirFunctionId{2};
  relay.span = span();
  relay.name = "relay";
  relay.parameters = {parameter(0, dynType, AccessMode::Write, false,
                                HirPatternId{2}),
                      parameter(1, i32Type, AccessMode::Read, false,
                                HirPatternId{3})};
  relay.returnType = i32Type;
  relay.body = HirBodyId{1};
  relay.abi = HirAbi::Zeno;
  HirFunction mainFunction;
  mainFunction.id = HirFunctionId{3};
  mainFunction.span = span();
  mainFunction.name = "main";
  mainFunction.returnType = i32Type;
  mainFunction.body = HirBodyId{2};
  mainFunction.abi = HirAbi::C;
  module.hir.functions = {std::move(iface), std::move(concrete),
                          std::move(relay), std::move(mainFunction)};

  MirFunction concreteMir;
  concreteMir.hirFunction = HirFunctionId{1};
  concreteMir.span = span();
  concreteMir.name = "Counter.write";
  concreteMir.entry = MirBasicBlockId{0};
  concreteMir.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      {MirLocalId{1}, span(), "self", counterType, MirLocalKind::Parameter,
       OwnershipKind::MutableBorrow, true, std::nullopt},
      local(2, "value", i32Type, MirLocalKind::Parameter),
  };
  const std::vector<MirProjection> counterField{
      MirFieldProjection{0, i32Type}};
  concreteMir.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {assign(MirLocalId{1},
               MirBinaryRvalue{HirBinaryOperator::Add,
                               copy(MirLocalId{1}, counterField),
                               copy(MirLocalId{2})},
               counterField),
        assign(MirLocalId{0},
               MirUseRvalue{copy(MirLocalId{1}, counterField)})},
       terminator(MirReturnTerminator{})},
  };

  MirFunction relayMir;
  relayMir.hirFunction = HirFunctionId{2};
  relayMir.span = span();
  relayMir.name = "relay";
  relayMir.entry = MirBasicBlockId{0};
  relayMir.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      {MirLocalId{1}, span(), "writer", dynType, MirLocalKind::Parameter,
       OwnershipKind::MutableBorrow, true, std::nullopt},
      local(2, "value", i32Type, MirLocalKind::Parameter),
      local(3, "result", i32Type, MirLocalKind::Temporary),
  };
  relayMir.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {},
       terminator(MirCallTerminator{
           MirFunctionOperand{HirFunctionId{0}, {}},
           {MirCopyOperand{place(MirLocalId{1}, AccessMode::Write)},
            MirCopyOperand{place(MirLocalId{2}, AccessMode::Read)}},
           place(MirLocalId{3}, AccessMode::Write),
           MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{1},
       span(),
       false,
       {assign(MirLocalId{0}, MirUseRvalue{copy(MirLocalId{3})})},
       terminator(MirReturnTerminator{})},
  };

  MirFunction mainMir;
  mainMir.hirFunction = HirFunctionId{3};
  mainMir.span = span();
  mainMir.name = "main";
  mainMir.entry = MirBasicBlockId{0};
  mainMir.locals = {
      local(0, "return", i32Type, MirLocalKind::Return),
      local(1, "counter", counterType, MirLocalKind::User),
      local(2, "result", i32Type, MirLocalKind::Temporary),
  };
  mainMir.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {assign(MirLocalId{1},
               MirAggregateRvalue{
                   MirAggregateKind::Struct,
                   counterDecl,
                   {},
                   {MirConstantOperand{
                       HirLiteral{span(), i32Type, std::int64_t{5}}}}})},
       terminator(MirCallTerminator{
           MirFunctionOperand{HirFunctionId{2}, {}},
           {MirCopyOperand{place(MirLocalId{1}, AccessMode::Write)},
            MirConstantOperand{
                HirLiteral{span(), i32Type, std::int64_t{7}}}},
           place(MirLocalId{2}, AccessMode::Write),
           MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt})},
      {MirBasicBlockId{1},
       span(),
       false,
       {assign(MirLocalId{0}, MirUseRvalue{copy(MirLocalId{2})})},
       terminator(MirReturnTerminator{})},
  };
  module.mir.functions = {std::move(concreteMir), std::move(relayMir),
                          std::move(mainMir)};
  return module;
}

void testDynInterfaceVtableDispatch() {
  const SemanticIrModule module = makeDynDispatchModule();
  expect(verifySemanticIr(module).accepted(),
         "dyn dispatch MIR must verify");
  const auto lowered = lowerSemanticMirToLlvmIr(module);
  if (!lowered.accepted()) {
    std::string message = "dyn dispatch module failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("@.zeno.vtable.Writer.Counter = private constant [1 x "
                         "ptr] [ptr @Counter.write]") != std::string::npos,
         "dyn interface must emit a deterministic constant vtable");
  expect(lowered.ir.find("getelementptr inbounds ptr, ptr") !=
                 std::string::npos &&
             lowered.ir.find("load ptr, ptr") != std::string::npos,
         "dyn dispatch must load the vtable slot through getelementptr");
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-dyn-" + std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "dyn";
  compileAndLink(directory, lowered.ir, clang, executable, false);
  const int status = std::system(shellQuote(executable).c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 12,
         "dyn vtable call must dispatch Counter.write(7) on count 5 -> 12");
  fs::remove_all(directory);
}

fs::path findRepositoryRoot() {
  std::vector<fs::path> starts;
  if (const char *configured = std::getenv("ZENO_SOURCE_DIR"))
    starts.emplace_back(configured);
  starts.push_back(fs::current_path());
  const fs::path filePath = fs::absolute(fs::path(__FILE__));
  if (!filePath.empty())
    starts.push_back(filePath.parent_path().parent_path().parent_path().parent_path());
  for (const auto &start : starts) {
    fs::path current = start;
    for (int depth = 0; depth < 8; ++depth) {
      if (fs::exists(current / "lib" / "zeno") &&
          fs::is_directory(current / "lib" / "zeno"))
        return current;
      if (!current.has_parent_path() || current.parent_path() == current)
        break;
      current = current.parent_path();
    }
  }
  throw TestFailure("could not locate repository root with lib/zeno");
}

LlvmLoweringResult lowerSourceText(const fs::path &sourcePath) {
  const fs::path root = findRepositoryRoot();
  zeno::stage0::SourceCompileRequest request;
  request.singleFile = true;
  request.inputPath = sourcePath;
  request.builtinLibRoot = root / "lib" / "zeno";
  zeno::stage0::Manifest manifest;
  manifest.hasPackageSection = true;
  manifest.file = sourcePath.generic_string();
  manifest.package.name = "app";
  manifest.package.hasName = true;
  manifest.target.profile = zeno::stage0::TargetProfile::Hosted;
  manifest.target.profileValid = true;
  manifest.allocator.defaultEnabled = true;
  manifest.allocator.symbol = "std.alloc.system";
  manifest.allocator.hasSymbol = true;
  manifest.panic.strategy = zeno::stage0::PanicStrategy::Abort;
  manifest.panic.stack = zeno::stage0::PanicStack::Symbols;
  manifest.oom.strategy = zeno::stage0::OomStrategy::Abort;
  request.manifest = std::move(manifest);
  auto resolved = zeno::stage0::loadAndResolvePackage(request);
  if (!resolved.accepted()) {
    std::string message = "source resolution rejected container test:";
    for (const auto &diagnostic : resolved.diagnostics)
      message += "\n- " + diagnostic.code + " " + diagnostic.message;
    throw TestFailure(message);
  }
  zeno::stage0::FrontendCompileOptions options;
  options.buildTestHarness = false;
  auto lowered = zeno::stage0::lowerResolvedPackage(*resolved.package, options);
  if (!zeno::stage0::hasErrorDiagnostic(lowered.diagnostics)) {
    LlvmLoweringResult combined;
    for (const auto &module : lowered.modules) {
      LlvmLoweringOptions llvmOptions;
      llvmOptions.abortOnPanic = true;
      auto ir = lowerSemanticMirToLlvmIr(module, llvmOptions);
      if (!ir.accepted())
        return ir;
      combined.ir += ir.ir;
    }
    return combined;
  }
  std::string message = "source lowering rejected container test:";
  for (const auto &diagnostic : lowered.diagnostics)
    message += "\n- " + diagnostic.code + " " + diagnostic.message;
  throw TestFailure(message);
}

void testSourceContainerAndOsRuntimeShims() {
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-containers-" +
       std::to_string(static_cast<long long>(getpid())));
  fs::create_directories(directory);
  const fs::path sourcePath = directory / "containers.zn";
  writeFile(sourcePath,
            R"(use alloc.map.Map
use alloc.string.String
use alloc.vec.Buffer
use std.fs
use std.io

fun main() -> I32 {
    var buffer: Buffer = Buffer.withCapacity(4)
    buffer.push(65)
    buffer.push(66)
    if buffer.len() != 2 {
        return 1
    }
    var text = String.withCapacity(8)
    text.push("ok")
    if text.len() != 2 {
        return 2
    }
    if text.view() != "ok" {
        return 3
    }
    var map: Map<U64, U64> = Map.empty()
    let inserted = map.insert(1, 10)
    if map.len() != 1 {
        return 4
    }
    let removed = map.remove(1)
    if map.len() != 0 {
        return 5
    }
    if !fs.exists(".") {
        return 6
    }
    io.println("containers ok")
    return 0
}
)");
  const auto lowered = lowerSourceText(sourcePath);
  if (!lowered.accepted()) {
    std::string message = "container/OS shim module failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("@zeno_stage0_string_buffer_push") !=
                 std::string::npos &&
             lowered.ir.find("@zeno_stage0_vector_push") !=
                 std::string::npos &&
             lowered.ir.find("@zeno_stage0_hash_map_insert") !=
                 std::string::npos &&
             lowered.ir.find("@zeno_stage0_fs_exists") != std::string::npos &&
             lowered.ir.find("@zeno_stage0_io_write_stdout") !=
                 std::string::npos,
         "container and host OS shims must lower to real runtime C calls");
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "containers";
  const fs::path stdoutPath = directory / "stdout.txt";
  compileAndLink(directory, lowered.ir, clang, executable, true);
  const std::string command = shellQuote(executable) + " > " +
                              shellQuote(stdoutPath) + " 2>/dev/null";
  const int status = std::system(command.c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 0,
         "linked container/OS shim executable must exit with 0");
  expect(readFile(stdoutPath) == "containers ok\n",
         "linked container/OS shim executable must print real stdout");
  fs::remove_all(directory);
}

std::string bridgeSourceProgram(const fs::path &dataDirectory) {
  const std::string dataPath = dataDirectory.generic_string();
  std::ostringstream source;
  source << "use alloc.string.String\n"
            "use alloc.vec.Vec\n"
            "use core.mem.replace\n"
            "use std.fs\n"
            "use std.io\n"
            "use std.process.Command\n"
            "\n"
            "fun helper(value: U64) -> U64 {\n"
            "    return value + 1\n"
            "}\n"
            "\n"
            "fun main() -> I32 {\n"
            "    var s = String.withCapacity(32)\n"
            "    s.pushChar('A')\n"
            "    s.pushChar('你')\n"
            "    let u: U64 = helper(41)\n"
            "    let i: I64 = -7\n"
            "    let f: F64 = 3.5\n"
            "    let t: Text = \"!\"\n"
            "    let b: Bool = true\n"
            "    let u32v: U32 = 9\n"
            "    let i32v: I32 = -2\n"
            "    let u8v: U8 = 3\n"
            "    let st = String.from(\"S\")\n"
            "    s.pushFormat(u)\n"
            "    s.pushFormat(i)\n"
            "    s.pushFormat(f)\n"
            "    s.pushFormat(t)\n"
            "    s.pushFormat(b)\n"
            "    s.pushFormat(u32v)\n"
            "    s.pushFormat(i32v)\n"
            "    s.pushFormat(u8v)\n"
            "    s.pushFormat(st)\n"
            "    if s.len() != 21 {\n"
            "        return 1\n"
            "    }\n"
            "    if s.view() != \"A你42-73.5!true9-23S\" {\n"
            "        return 2\n"
            "    }\n"
            "    var a: Vec<U64> = Vec.withCapacity(4)\n"
            "    a.push(1)\n"
            "    a.push(2)\n"
            "    a.push(3)\n"
            "    var b2: Vec<U64> = Vec.withCapacity(2)\n"
            "    b2.push(4)\n"
            "    b2.push(5)\n"
            "    a.append(move b2)\n"
            "    if a.len() != 5 {\n"
            "        return 3\n"
            "    }\n"
            "    let removed = a.removeAt(1)\n"
            "    if removed != 2 || a.len() != 4 {\n"
            "        return 4\n"
            "    }\n"
            "    let old = a.replaceAt(0, 9)\n"
            "    if old != 1 || a.at(0) != 9 {\n"
            "        return 5\n"
            "    }\n"
            "    a.swap(0, 3)\n"
            "    if a.at(0) != 5 || a.at(3) != 9 {\n"
            "        return 6\n"
            "    }\n"
            "    a.truncate(2)\n"
            "    if a.len() != 2 {\n"
            "        return 7\n"
            "    }\n"
            "    var x: I64 = 5\n"
            "    let prev = replace(mut x, 9)\n"
            "    if prev != 5 || x != 9 {\n"
            "        return 8\n"
            "    }\n"
            "    let base = \""
         << dataPath
         << "\"\n"
            "    match fs.createDirAll(base) {\n"
            "        Ok(_) => {}\n"
            "        Err(_) => return 9\n"
            "    }\n"
            "    let path = \""
         << dataPath
         << "/file.txt\"\n"
            "    match fs.writeAtomic(path, \"hello\".asBytes()) {\n"
            "        Ok(_) => {}\n"
            "        Err(_) => return 10\n"
            "    }\n"
            "    match fs.readToString(path) {\n"
            "        Ok(text) => {\n"
            "            if text.view() != \"hello\" {\n"
            "                return 11\n"
            "            }\n"
            "        }\n"
            "        Err(_) => return 12\n"
            "    }\n"
            "    match fs.removeFile(path) {\n"
            "        Ok(_) => {}\n"
            "        Err(_) => return 13\n"
            "    }\n"
            "    var cmd = Command.new(\"/bin/echo\")\n"
            "    cmd.arg(\"hello\")\n"
            "    cmd.arg(\"world\")\n"
            "    match cmd.output() {\n"
            "        Ok(out) => {\n"
            "            if out.status.code != 0 {\n"
            "                return 14\n"
            "            }\n"
            "            if out.stdout.len() != 12 {\n"
            "                return 15\n"
            "            }\n"
            "        }\n"
            "        Err(_) => return 16\n"
            "    }\n"
            "    io.println(\"bridges ok\")\n"
            "    return 0\n"
            "}\n";
  return source.str();
}

void testStdlibRuntimeBridgesLinkAndRun() {
  const fs::path directory =
      fs::temp_directory_path() /
      ("zeno-llvm-bridges-" +
       std::to_string(static_cast<long long>(getpid())));
  fs::remove_all(directory);
  fs::create_directories(directory);
  const fs::path sourcePath = directory / "bridges.zn";
  const fs::path dataDirectory = directory / "data";
  writeFile(sourcePath, bridgeSourceProgram(dataDirectory));
  const auto lowered = lowerSourceText(sourcePath);
  if (!lowered.accepted()) {
    std::string message = "stdlib bridge module failed LLVM lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.ir.find("@Command.new(") != std::string::npos &&
             lowered.ir.find("@Command.arg(") != std::string::npos &&
             lowered.ir.find("@Command.output(") != std::string::npos &&
             lowered.ir.find("@zeno_stage0_proc_run") != std::string::npos &&
             lowered.ir.find("@zeno_stage0_proc_result_free") !=
                 std::string::npos &&
             lowered.ir.find("@String.pushChar(") != std::string::npos &&
             lowered.ir.find("@String.pushFormat") != std::string::npos &&
             lowered.ir.find("@zeno_stage0_string_buffer_push") !=
                 std::string::npos &&
             lowered.ir.find("@Vec.append(") != std::string::npos &&
             lowered.ir.find("@Vec.removeAt(") != std::string::npos &&
             lowered.ir.find("@Vec.replaceAt(") != std::string::npos &&
             lowered.ir.find("@Vec.swap(") != std::string::npos &&
             lowered.ir.find("@Vec.truncate(") != std::string::npos &&
             lowered.ir.find("@core.mem.replace(") != std::string::npos &&
             lowered.ir.find("@std.fs.createDirAll(") != std::string::npos &&
             lowered.ir.find("@std.fs.writeAtomic(") != std::string::npos &&
             lowered.ir.find("@std.fs.removeFile(") != std::string::npos &&
             lowered.ir.find("@zeno_stage0_fs_create_dir_all") !=
                 std::string::npos &&
             lowered.ir.find("@zeno_stage0_fs_write_atomic") !=
                 std::string::npos &&
             lowered.ir.find("@zeno_stage0_fs_remove_file") !=
                 std::string::npos,
         "all 13 stdlib bridges must lower to real runtime C ABI calls");
  expect(lowered.ir.find("define linkonce_odr") != std::string::npos &&
             lowered.ir.find("define i64 @app.bridges.helper(") !=
                 std::string::npos,
         "stdlib shims must be linkonce_odr while top-level user functions "
         "stay externally linked with module-qualified symbols");
  const fs::path clang = findLlvm22Clang(directory);
  const fs::path executable = directory / "bridges";
  const fs::path stdoutPath = directory / "stdout.txt";
  compileAndLink(directory, lowered.ir, clang, executable, true);
  const std::string command = shellQuote(executable) + " > " +
                              shellQuote(stdoutPath) + " 2>/dev/null";
  const int status = std::system(command.c_str());
  expect(WIFEXITED(status) && WEXITSTATUS(status) == 0,
         "linked stdlib bridge executable must exit with 0");
  expect(readFile(stdoutPath) == "bridges ok\n",
         "linked stdlib bridge executable must print real stdout");
  fs::remove_all(directory);
}

} // namespace

int main() {
  try {
    testExplicitExportNames();
    testVerifiedLoweringAndMachineCode();
    testEnumTagPayloadObjectLinkAndRun();
    testRejectedAndUnsupportedInputsProduceNoIr();
    testHelloEquivalentLinksRuntimeAndRuns();
    testCheckedAndWrappingArithmetic();
    testTextAndSliceLowering();
    testTaggedOptionResultLowering();
    testBorrowReturnLowersToPointer();
    testBoxSharedMutexGuardLowering();
    testExpectFailureTrap();
    testMutParameterPointerAbi();
    testDynInterfaceVtableDispatch();
    testSourceContainerAndOsRuntimeShims();
    testStdlibRuntimeBridgesLinkAndRun();
  } catch (const std::exception &error) {
    std::cerr << "llvm_lowering_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "llvm_lowering_test: PASS\n";
  return 0;
}
