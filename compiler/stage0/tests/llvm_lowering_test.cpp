#include "../src/llvm_lowering.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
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

bool isLlvm21Clang(const fs::path &clang, const fs::path &directory) {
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
  return version.find("version 21.") != std::string::npos;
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
  expect(lowered.ir.find("call i32 @twice") != std::string::npos,
         "direct MIR calls should lower to LLVM calls");
  expect(lowered.ir.find("define void @never_path()") != std::string::npos,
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
  const fs::path clang = findLlvm21Clang(directory);
  const fs::path ir = directory / "module.ll";
  const fs::path object = directory / "module.o";
  const fs::path executable = directory / "module-test";
  const fs::path log = directory / "clang.log";
  writeFile(ir, lowered.ir);

  const std::string compile = shellQuote(clang) + " -x ir -c " +
                              shellQuote(ir) + " -o " + shellQuote(object) +
                              " > " + shellQuote(log) + " 2>&1";
  expect(std::system(compile.c_str()) == 0,
         "LLVM 21 clang should compile generated IR into an object");
  expect(fs::exists(object) && fs::file_size(object) > 0,
         "LLVM lowering test should produce a non-empty object file");

  const std::string link = shellQuote(clang) + " " + shellQuote(object) +
                           " -o " + shellQuote(executable) + " >> " +
                           shellQuote(log) + " 2>&1";
  expect(std::system(link.c_str()) == 0,
         "LLVM 21 clang should link the generated object");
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
  const fs::path clang = findLlvm21Clang(directory);
  const fs::path ir = directory / "enum.ll";
  const fs::path object = directory / "enum.o";
  const fs::path executable = directory / "enum-test";
  const fs::path log = directory / "clang.log";
  writeFile(ir, lowered.ir);

  const std::string compile = shellQuote(clang) + " -x ir -c " +
                              shellQuote(ir) + " -o " + shellQuote(object) +
                              " > " + shellQuote(log) + " 2>&1";
  expect(std::system(compile.c_str()) == 0,
         "LLVM 21 clang should compile enum IR into an object");
  expect(fs::exists(object) && fs::file_size(object) > 0,
         "enum lowering should produce a non-empty object file");
  const std::string link = shellQuote(clang) + " " + shellQuote(object) +
                           " -o " + shellQuote(executable) + " >> " +
                           shellQuote(log) + " 2>&1";
  expect(std::system(link.c_str()) == 0,
         "LLVM 21 clang should link enum machine code");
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

  auto stringLocal = makeExecutableModule();
  stringLocal.hir.types.push_back(
      {HirTypeId{20}, span(), HirPrimitiveType{HirPrimitiveKind::String}});
  stringLocal.mir.functions[1].locals.push_back(
      local(22, "text", HirTypeId{20}));
  const auto unsupportedString = lowerSemanticMirToLlvmIr(stringLocal);
  expect(!unsupportedString.accepted() && unsupportedString.ir.empty() &&
             std::any_of(unsupportedString.diagnostics.begin(),
                         unsupportedString.diagnostics.end(),
                         [](const auto &diagnostic) {
                           return diagnostic.code ==
                                  LlvmLoweringDiagnosticCode::UnsupportedType;
                         }),
         "String ABI limits should be reported as a structured diagnostic");
}

} // namespace

int main() {
  try {
    testExplicitExportNames();
    testVerifiedLoweringAndMachineCode();
    testEnumTagPayloadObjectLinkAndRun();
    testRejectedAndUnsupportedInputsProduceNoIr();
  } catch (const std::exception &error) {
    std::cerr << "llvm_lowering_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "llvm_lowering_test: PASS\n";
  return 0;
}
