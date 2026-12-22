#include "../src/llvm_lowering.h"
#include "../src/runtime_call_lowering.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

#ifndef ZENO_LLVM_CLANG
#define ZENO_LLVM_CLANG "clang"
#endif

namespace {

using namespace zeno::stage0::runtime;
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

SourceSpan span() {
  return {"RuntimeCallLoweringTest.zn", {0, 1, 1}, {8, 1, 9}};
}

RuntimeSemanticId id(RuntimeSemanticOwner owner,
                     RuntimeSemanticOperation operation) {
  return {owner, operation};
}

struct ModuleFixture {
  SemanticIrModule module;
  RuntimeCallSite site;
};

bool isCallbackAbi(RuntimeCType type) {
  return type == RuntimeCType::ThreadEntry ||
         type == RuntimeCType::HashFunction ||
         type == RuntimeCType::KeyEqualFunction ||
         type == RuntimeCType::TaskEntry;
}

HirTypeId abiType(const RuntimeAbiType &abi) {
  if (abi.pointerDepth > 0 || isCallbackAbi(abi.type))
    return HirTypeId{6};
  switch (abi.type) {
  case RuntimeCType::Void:
    return HirTypeId{0};
  case RuntimeCType::U8:
    return HirTypeId{5};
  case RuntimeCType::I32:
    return HirTypeId{2};
  case RuntimeCType::U32:
    return HirTypeId{3};
  case RuntimeCType::U64:
  case RuntimeCType::USize:
    return HirTypeId{4};
  default:
    throw TestFailure("fixture does not support callback/value aggregate ABI");
  }
}

MirOperand constantFor(const RuntimeAbiType &abi) {
  const HirTypeId type = abiType(abi);
  HirConstValue value;
  if (abi.pointerDepth > 0 || isCallbackAbi(abi.type))
    value = HirNullValue{};
  else if (abi.type == RuntimeCType::I32)
    value = std::int64_t{0};
  else
    value = std::uint64_t{0};
  return MirConstantOperand{HirLiteral{span(), type, std::move(value)}};
}

ModuleFixture fixture(const RuntimeSymbolContract &contract) {
  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "runtime_calls"}};
  module.hir.types = {
      {HirTypeId{0}, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {HirTypeId{1}, span(), HirPrimitiveType{HirPrimitiveKind::Bool}},
      {HirTypeId{2}, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {HirTypeId{3}, span(), HirPrimitiveType{HirPrimitiveKind::U32}},
      {HirTypeId{4}, span(), HirPrimitiveType{HirPrimitiveKind::U64}},
      {HirTypeId{5}, span(), HirPrimitiveType{HirPrimitiveKind::U8}},
      {HirTypeId{6}, span(),
       HirReferenceType{HirTypeId{5}, AccessMode::BorrowShared}},
  };
  module.hir.bodies = {{HirBodyId{0}, span(), {}, std::nullopt}};
  module.hir.functions = {{HirFunctionId{0}, span(), "main", {}, {},
                           HirTypeId{0}, HirBodyId{0}, HirAbi::C, false,
                           false}};

  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals.push_back({MirLocalId{0}, span(), "return", HirTypeId{0},
                         MirLocalKind::Return, OwnershipKind::Copy, true,
                         std::nullopt});

  MirCallTerminator call;
  call.callee = MirFunctionOperand{HirFunctionId{0}, {}};
  for (const auto &parameter : contract.abi.parameters)
    call.arguments.push_back(constantFor(parameter));
  if (contract.abi.result.type != RuntimeCType::Void ||
      contract.abi.result.pointerDepth != 0) {
    const HirTypeId resultType = abiType(contract.abi.result);
    main.locals.push_back({MirLocalId{1}, span(), "runtime.result", resultType,
                           MirLocalKind::Temporary, OwnershipKind::Copy, true,
                           std::nullopt});
    call.destination =
        MirPlace{span(), MirLocalId{1}, {}, AccessMode::Write};
  }
  call.next = {MirBasicBlockId{1}, MirEdgeKind::Normal};
  main.blocks = {
      {MirBasicBlockId{0}, span(), false, {}, {span(), std::move(call)}},
      {MirBasicBlockId{1}, span(), false, {},
       {span(), MirReturnTerminator{}}},
  };
  module.mir = {span(), module.hir.path, {std::move(main)}};
  return {std::move(module),
          {HirFunctionId{0}, MirBasicBlockId{0}, contract.semanticId,
           contract.abi}};
}

const RuntimeSymbolContract &contract(const RuntimeSymbolRegistry &registry,
                                      RuntimeSemanticId semanticId,
                                      RuntimeProfile profile =
                                          RuntimeProfile::Hosted) {
  const auto result = registry.lookup(semanticId, profile);
  if (!result.accepted())
    throw TestFailure("missing runtime contract " +
                      semanticIdSpelling(semanticId));
  return *result.contract;
}

bool hasNeed(const RuntimeCallLoweringResult &result, RuntimeNeed need) {
  return std::find(result.runtimeNeeds.begin(), result.runtimeNeeds.end(),
                   need) != result.runtimeNeeds.end();
}

void testRepresentativeOwnersProduceVerifiedDirectCalls() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const std::vector<RuntimeSemanticId> representatives{
      id(RuntimeSemanticOwner::Panic, RuntimeSemanticOperation::Trap),
      id(RuntimeSemanticOwner::Oom, RuntimeSemanticOperation::Trap),
      id(RuntimeSemanticOwner::Allocator, RuntimeSemanticOperation::Deallocate),
      id(RuntimeSemanticOwner::Vec, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::String, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::Set, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::Box, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::Thread, RuntimeSemanticOperation::Join),
      id(RuntimeSemanticOwner::Mutex, RuntimeSemanticOperation::Lock),
      id(RuntimeSemanticOwner::AtomicU64,
         RuntimeSemanticOperation::AtomicInit),
      id(RuntimeSemanticOwner::Task, RuntimeSemanticOperation::Cancel),
  };

  for (const auto semanticId : representatives) {
    const auto &item = contract(registry, semanticId);
    auto input = fixture(item);
    RuntimeCallLoweringOptions options;
    options.lowerDefaultAllocatorFailure = false;
    const auto result =
        lowerRuntimeCalls(input.module, {input.site}, registry, options);
    expect(result.accepted(), "representative runtime call must lower");
    expect(result.calls.size() == 1 &&
               result.calls[0].semanticId == semanticId &&
               result.calls[0].symbol == item.symbol,
           "lowered call must retain semantic identity and registry symbol");
    const auto verification = verifySemanticIr(*result.module);
    expect(verification.accepted(), "rewritten MIR must verify");
    const auto &loweredCall = std::get<MirCallTerminator>(
        result.module->mir.functions.front().blocks.front().terminator.payload);
    const auto *callee = std::get_if<MirFunctionOperand>(&loweredCall.callee);
    expect(callee != nullptr && callee->function == result.calls[0].runtimeFunction,
           "runtime call must be a direct MIR function operand");
    const auto *function = result.module->hir.find(callee->function);
    expect(function != nullptr && function->isExtern &&
               function->abi == HirAbi::C && function->name == item.symbol,
           "direct call target must be the registry-governed C extern");
  }
}

void testEffectsAndRuntimeNeedsPropagate() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const auto &reserve = contract(
      registry,
      id(RuntimeSemanticOwner::Vec, RuntimeSemanticOperation::TryReserve));
  auto input = fixture(reserve);
  RuntimeCallLoweringOptions options;
  options.lowerDefaultAllocatorFailure = false;
  const auto result = lowerRuntimeCalls(input.module, {input.site}, registry,
                                        options);
  expect(result.accepted(), "Vec.tryReserve must lower");
  const auto &effects = result.module->mir.functions.front().facts.effects;
  expect(effects.contains(Effect::ForeignCall) &&
             effects.contains(Effect::Allocates) &&
             !effects.contains(Effect::MayPanic),
         "registry effects must propagate without inventing panic");
  expect(hasNeed(result, RuntimeNeed::Allocator) &&
             hasNeed(result, RuntimeNeed::Collections),
         "all registry runtime needs must propagate");
}

std::string quote(const fs::path &path) {
  std::string result = "'";
  for (const char value : path.string())
    result += value == '\'' ? "'\\''" : std::string(1, value);
  return result + "'";
}

void testAllocatorFailureBranchesToOomAndLlvmCompiles() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const auto &allocate = contract(
      registry,
      id(RuntimeSemanticOwner::Allocator, RuntimeSemanticOperation::Allocate));
  auto input = fixture(allocate);
  const auto result = lowerRuntimeCalls(input.module, {input.site}, registry);
  expect(result.accepted(), "allocator call with default OOM policy must lower");
  expect(result.calls.size() == 2 &&
             result.calls[1].semanticId ==
                 id(RuntimeSemanticOwner::Oom, RuntimeSemanticOperation::Abort),
         "allocator failure path must contain an explicit OOM semantic call");
  expect(hasNeed(result, RuntimeNeed::Allocator) &&
             hasNeed(result, RuntimeNeed::Oom),
         "allocator and OOM runtime needs must both propagate");
  const auto &function = result.module->mir.functions.front();
  expect(function.blocks.size() == 5 &&
             function.facts.effects.contains(Effect::Allocates) &&
             function.facts.effects.contains(Effect::MayPanic),
         "allocator lowering must append null-check, OOM, and unreachable CFG");
  const std::string serialized = serializeSemanticIr(*result.module);
  expect(serialized.find("(binary 12") != std::string::npos &&
             serialized.find("zeno_stage0_oom_abort") != std::string::npos,
         "semantic MIR must expose the pointer equality and OOM extern");

  const auto llvm = lowerSemanticMirToLlvmIr(*result.module);
  if (!llvm.accepted()) {
    std::string message = "LLVM lowering rejected runtime calls:";
    for (const auto &diagnostic : llvm.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(llvm.ir.find("call ptr @zeno_stage0_allocator_allocate") !=
             std::string::npos &&
             llvm.ir.find("icmp eq ptr") != std::string::npos &&
             llvm.ir.find("call void @zeno_stage0_oom_abort") !=
                 std::string::npos,
         "LLVM must contain real allocator, null check, and OOM calls");

  const fs::path base = fs::temp_directory_path() /
                        ("zeno-runtime-call-" + std::to_string(getpid()));
  const fs::path irPath = base.string() + ".ll";
  const fs::path objectPath = base.string() + ".o";
  {
    std::ofstream output(irPath);
    output << llvm.ir;
    if (!output)
      throw TestFailure("failed to write LLVM test input");
  }
  const std::string command =
      quote(fs::path(ZENO_LLVM_CLANG)) + " -x ir -c " + quote(irPath) +
      " -o " + quote(objectPath);
  const int status = std::system(command.c_str());
  expect(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
             fs::exists(objectPath) && fs::file_size(objectPath) > 0,
         "LLVM 22 Clang must compile lowered runtime calls to machine code");
  fs::remove(irPath);
  fs::remove(objectPath);
}

fs::path findRuntimeLibrary() {
  std::vector<fs::path> candidates;
  if (const char *configured = std::getenv("ZENO_STAGE0_RUNTIME_LIB"))
    candidates.emplace_back(configured);
  if (const char *hosted = std::getenv("ZENO_STAGE0_RUNTIME_HOSTED"))
    candidates.emplace_back(hosted);
  fs::path current = fs::current_path();
  for (int depth = 0; depth < 6; ++depth) {
    candidates.emplace_back(current / "runtime" / "stage0" /
                             "libzeno-stage0-runtime-hosted.a");
    candidates.emplace_back(current / "libzeno-stage0-runtime-hosted.a");
    candidates.emplace_back(current / "build" / "runtime" / "stage0" /
                             "libzeno-stage0-runtime-hosted.a");
    if (!current.has_parent_path() || current.parent_path() == current)
      break;
    current = current.parent_path();
  }
  for (const auto &candidate : candidates) {
    if (fs::exists(candidate) && fs::file_size(candidate) > 0)
      return candidate;
  }
  throw TestFailure(
      "libzeno-stage0-runtime-hosted.a was not found; set "
      "ZENO_STAGE0_RUNTIME_LIB");
}

void testHostOsRuntimeCallLowering() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const auto &writeStdout = contract(
      registry,
      id(RuntimeSemanticOwner::HostOs, RuntimeSemanticOperation::IoWriteStdout));

  SemanticIrModule module;
  module.hir.span = span();
  module.hir.path = SymbolPath{{"tests", "host_os_call"}};
  module.mir.span = module.hir.span;
  module.mir.path = module.hir.path;
  constexpr HirTypeId unit{0};
  constexpr HirTypeId i32{1};
  constexpr HirTypeId u64{2};
  constexpr HirTypeId text{3};
  constexpr HirTypeId u64Ref{4};
  module.hir.types = {
      {unit, span(), HirPrimitiveType{HirPrimitiveKind::Unit}},
      {i32, span(), HirPrimitiveType{HirPrimitiveKind::I32}},
      {u64, span(), HirPrimitiveType{HirPrimitiveKind::U64}},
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
      {HirFunctionId{0}, span(), "main", {}, {}, i32, HirBodyId{0},
       HirAbi::C, false, false},
  };
  MirFunction main;
  main.hirFunction = HirFunctionId{0};
  main.span = span();
  main.name = "main";
  main.entry = MirBasicBlockId{0};
  main.locals = {
      {MirLocalId{0}, span(), "return", i32, MirLocalKind::Return,
       OwnershipKind::Copy, true, std::nullopt},
      {MirLocalId{1}, span(), "text", text, MirLocalKind::User,
       OwnershipKind::Copy, true, std::nullopt},
      {MirLocalId{2}, span(), "written", u64, MirLocalKind::User,
       OwnershipKind::Copy, true, std::nullopt},
      {MirLocalId{3}, span(), "written_ref", u64Ref, MirLocalKind::User,
       OwnershipKind::Copy, true, std::nullopt},
      {MirLocalId{4}, span(), "status", i32, MirLocalKind::Temporary,
       OwnershipKind::Copy, true, std::nullopt},
  };
  const auto place = [&](MirLocalId local, AccessMode access) {
    return MirPlace{span(), local, {}, access};
  };
  const auto i32Literal = [&](std::int64_t value) {
    return MirConstantOperand{
        HirLiteral{span(), i32, HirConstValue{value}}};
  };
  main.blocks = {
      {MirBasicBlockId{0},
       span(),
       false,
       {{span(),
         MirAssignStatement{
             place(MirLocalId{1}, AccessMode::Write),
             MirUseRvalue{MirConstantOperand{HirLiteral{
                 span(), text,
                 HirConstValue{std::string("host os\n")}}}}}},
        {span(),
         MirAssignStatement{
             place(MirLocalId{3}, AccessMode::Write),
             MirBorrowRvalue{AccessMode::BorrowMutable,
                             place(MirLocalId{2}, AccessMode::BorrowMutable)}}}},
       {span(),
        MirCallTerminator{
            MirFunctionOperand{HirFunctionId{0}, {}},
            {MirCopyOperand{place(MirLocalId{1}, AccessMode::Read)},
             MirCopyOperand{place(MirLocalId{3}, AccessMode::Read)}},
            place(MirLocalId{4}, AccessMode::Write),
            MirEdge{MirBasicBlockId{1}, MirEdgeKind::Normal}, std::nullopt}}},
      {MirBasicBlockId{1},
       span(),
       false,
       {{span(),
         MirAssignStatement{place(MirLocalId{0}, AccessMode::Write),
                            MirUseRvalue{i32Literal(0)}}}},
       {span(), MirReturnTerminator{}}},
  };
  module.mir = {span(), module.hir.path, {std::move(main)}};
  const RuntimeCallSite site{HirFunctionId{0}, MirBasicBlockId{0},
                             writeStdout.semanticId, writeStdout.abi};
  RuntimeCallLoweringOptions options;
  options.lowerDefaultAllocatorFailure = false;
  const auto lowered =
      lowerRuntimeCalls(module, {site}, registry, options);
  if (!lowered.accepted()) {
    std::string message = "HostOs call failed lowering:";
    for (const auto &diagnostic : lowered.diagnostics)
      message += "\n- " + diagnostic.message;
    throw TestFailure(message);
  }
  expect(lowered.calls.size() == 1 &&
             lowered.calls[0].symbol == "zeno_stage0_io_write_stdout" &&
             hasNeed(lowered, RuntimeNeed::HostOs) &&
             lowered.module->mir.functions.front().facts.effects.contains(
                 Effect::ForeignCall),
         "HostOs runtime calls must resolve, propagate HostOs, and mark foreign "
         "effects");
  const auto llvm = lowerSemanticMirToLlvmIr(*lowered.module);
  expect(llvm.accepted() &&
             llvm.ir.find("declare i32 @zeno_stage0_io_write_stdout({ ptr, "
                          "i64 }, ptr)") != std::string::npos,
         "HostOs runtime call must lower to the C ABI declaration");
  const fs::path base = fs::temp_directory_path() /
                        ("zeno-host-os-call-" + std::to_string(getpid()));
  const fs::path irPath = base.string() + ".ll";
  const fs::path objectPath = base.string() + ".o";
  {
    std::ofstream output(irPath);
    output << llvm.ir;
  }
  const std::string command =
      quote(fs::path(ZENO_LLVM_CLANG)) + " -x ir -c " + quote(irPath) +
      " -o " + quote(objectPath);
  const int status = std::system(command.c_str());
  expect(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
             fs::exists(objectPath) && fs::file_size(objectPath) > 0,
         "HostOs runtime call IR must compile with LLVM 22 Clang");
  const fs::path executable = base.string() + "-hostos";
  const fs::path stdoutPath = base.string() + ".stdout";
  const fs::path stderrPath = base.string() + ".stderr";
  const fs::path logPath = base.string() + ".link.log";
  std::string link = quote(fs::path(ZENO_LLVM_CLANG)) + " " +
                     quote(objectPath) + " " +
                     quote(findRuntimeLibrary());
#if defined(__APPLE__)
  link += " -lc++";
#else
  link += " -lstdc++";
#endif
  link += " -o " + quote(executable) + " > " + quote(logPath) + " 2>&1";
  expect(std::system(link.c_str()) == 0 &&
             fs::exists(executable),
         "HostOs runtime call object must link against the hosted runtime");
  const std::string runCommand = quote(executable) + " > " +
                                 quote(stdoutPath) + " 2> " +
                                 quote(stderrPath);
  const int runStatus = std::system(runCommand.c_str());
  expect(runStatus != -1 && WIFEXITED(runStatus) &&
             WEXITSTATUS(runStatus) == 0,
         "linked HostOs runtime call binary must exit with status 0");
  std::ifstream output(stdoutPath);
  const std::string outputText((std::istreambuf_iterator<char>(output)),
                               std::istreambuf_iterator<char>());
  expect(outputText == "host os\n",
         "linked HostOs runtime call must write real stdout bytes");
  fs::remove(irPath);
  fs::remove(objectPath);
  fs::remove(executable);
  fs::remove(stdoutPath);
  fs::remove(stderrPath);
  fs::remove(logPath);
}

void testContainerRuntimeContractsLowerToRealSymbols() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const std::vector<RuntimeSemanticId> contracts{
      id(RuntimeSemanticOwner::String, RuntimeSemanticOperation::InitDefault),
      id(RuntimeSemanticOwner::String, RuntimeSemanticOperation::Push),
      id(RuntimeSemanticOwner::String, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::Vec, RuntimeSemanticOperation::InitDefault),
      id(RuntimeSemanticOwner::Vec, RuntimeSemanticOperation::Push),
      id(RuntimeSemanticOwner::Vec, RuntimeSemanticOperation::Drop),
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::InitDefault),
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Insert),
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Lookup),
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Remove),
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Drop),
  };
  for (const auto semanticId : contracts) {
    const auto &item = contract(registry, semanticId);
    auto input = fixture(item);
    RuntimeCallLoweringOptions options;
    options.lowerDefaultAllocatorFailure = false;
    const auto lowered = lowerRuntimeCalls(input.module, {input.site}, registry,
                                           options);
    expect(lowered.accepted(),
           "container runtime contract must lower: " + item.symbol);
    const auto llvm = lowerSemanticMirToLlvmIr(*lowered.module);
    if (!llvm.accepted()) {
      std::string message = "container runtime LLVM lowering failed:";
      for (const auto &diagnostic : llvm.diagnostics)
        message += "\n- " + diagnostic.message;
      throw TestFailure(message);
    }
    expect(llvm.ir.find("call i32 @" + item.symbol) != std::string::npos ||
               llvm.ir.find("call void @" + item.symbol) != std::string::npos,
           "container runtime call must lower to the real runtime symbol " +
               item.symbol);
  }
}

void testAbiProfileAndUnknownCallsFailClosed() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const auto &panicAbort = contract(
      registry,
      id(RuntimeSemanticOwner::Panic, RuntimeSemanticOperation::Abort));

  auto abiInput = fixture(panicAbort);
  abiInput.site.abi.parameters.clear();
  const auto abi = lowerRuntimeCalls(abiInput.module, {abiInput.site}, registry);
  expect(!abi.accepted() && abi.module == std::nullopt &&
             abi.diagnostics.front().code ==
                 RuntimeCallLoweringDiagnosticCode::AbiMismatch,
         "stale frontend ABI marker must fail closed");

  auto profileInput = fixture(panicAbort);
  RuntimeCallLoweringOptions freestanding;
  freestanding.profile = RuntimeProfile::Freestanding;
  const auto profile = lowerRuntimeCalls(profileInput.module,
                                         {profileInput.site}, registry,
                                         freestanding);
  expect(!profile.accepted() && profile.module == std::nullopt &&
             profile.diagnostics.front().code ==
                 RuntimeCallLoweringDiagnosticCode::RegistryRejected,
         "profile-unavailable runtime call must fail closed");

  auto unknownInput = fixture(panicAbort);
  unknownInput.site.semanticId.operation =
      static_cast<RuntimeSemanticOperation>(255);
  const auto unknown =
      lowerRuntimeCalls(unknownInput.module, {unknownInput.site}, registry);
  expect(!unknown.accepted() && unknown.module == std::nullopt &&
             unknown.diagnostics.front().message.find("unknown runtime semantic id") !=
                 std::string::npos,
         "unknown semantic identity must fail without symbol guessing");

  auto operandInput = fixture(panicAbort);
  auto &call = std::get<MirCallTerminator>(
      operandInput.module.mir.functions.front().blocks.front().terminator.payload);
  call.arguments[0] = MirConstantOperand{
      HirLiteral{span(), HirTypeId{2}, std::int64_t{0}}};
  const auto operand =
      lowerRuntimeCalls(operandInput.module, {operandInput.site}, registry);
  expect(!operand.accepted() && operand.diagnostics.front().code ==
                                    RuntimeCallLoweringDiagnosticCode::OperandTypeMismatch,
         "ABI-incompatible MIR operand must fail closed");
}

} // namespace

int main() {
  try {
    testRepresentativeOwnersProduceVerifiedDirectCalls();
    testEffectsAndRuntimeNeedsPropagate();
    testAllocatorFailureBranchesToOomAndLlvmCompiles();
    testHostOsRuntimeCallLowering();
    testContainerRuntimeContractsLowerToRealSymbols();
    testAbiProfileAndUnknownCallsFailClosed();
    std::cout << "runtime_call_lowering_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "runtime_call_lowering_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
