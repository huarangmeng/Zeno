#include "../src/runtime_symbol_registry.h"
#include "../../../runtime/stage0/collections.h"
#include "../../../runtime/stage0/host_os.h"
#include "../../../runtime/stage0/sync.h"
#include "../../../runtime/stage0/task.h"
#include "../../../runtime/stage0/zeno_stage0_runtime.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using namespace zeno::stage0::runtime;

static_assert(std::is_same_v<
              decltype(&zeno_stage0_allocator_reallocate),
              void *(*)(void *, size_t, size_t, size_t, size_t) noexcept>);
static_assert(std::is_same_v<
              decltype(&zeno_stage0_string_buffer_push),
              int32_t (*)(zeno_stage0_string_buffer *, const uint8_t *,
                          size_t) noexcept>);
static_assert(std::is_same_v<
              decltype(&zeno_stage0_hash_map_lookup),
              int32_t (*)(const zeno_stage0_hash_map *, const void *,
                          const void **, int32_t *) noexcept>);
static_assert(std::is_same_v<
              decltype(&zeno_stage0_atomic_u64_compare_exchange),
              int32_t (*)(zeno_stage0_atomic_u64 *, uint64_t *, uint64_t,
                          int32_t, int32_t, int32_t *) noexcept>);
static_assert(std::is_same_v<
              decltype(&zeno_stage0_task_join_timeout),
              int32_t (*)(zeno_stage0_task *, uint64_t,
                          zeno_stage0_task_result *) noexcept>);

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

RuntimeSemanticId id(RuntimeSemanticOwner owner,
                     RuntimeSemanticOperation operation) {
  return {owner, operation};
}

const RuntimeSymbolContract &required(const RuntimeSymbolRegistry &registry,
                                      RuntimeSemanticId semanticId,
                                      RuntimeProfile profile =
                                          RuntimeProfile::Hosted) {
  const auto lookup = registry.lookup(semanticId, profile);
  if (!lookup.accepted())
    throw TestFailure("missing contract for " +
                      semanticIdSpelling(semanticId));
  return *lookup.contract;
}

bool hasNeed(const RuntimeSymbolContract &contract, RuntimeNeed need) {
  return std::find(contract.runtimeNeeds.begin(), contract.runtimeNeeds.end(),
                   need) != contract.runtimeNeeds.end();
}

void testRuntimeSymbolCoverage() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  expect(registry.accepted(), "default registry must validate");
  expect(registry.contracts().size() == 97,
         "registry must cover all 97 registered runtime symbols (66 v1 + 31 HostOs v2)");

  std::map<RuntimeSemanticOwner, std::size_t> counts;
  std::set<std::string> symbols;
  std::set<RuntimeSemanticId> semanticIds;
  for (const auto &contract : registry.contracts()) {
    ++counts[contract.semanticId.owner];
    expect(symbols.insert(contract.symbol).second,
           "runtime symbols must be unique");
    expect(semanticIds.insert(contract.semanticId).second,
           "semantic ids must be unique");
    expect(contract.abi.noUnwind,
           "all stage0 C runtime functions are noexcept");
  }

  const std::map<RuntimeSemanticOwner, std::size_t> expected{
      {RuntimeSemanticOwner::Panic, 2},
      {RuntimeSemanticOwner::Oom, 2},
      {RuntimeSemanticOwner::Allocator, 4},
      {RuntimeSemanticOwner::Vec, 7},
      {RuntimeSemanticOwner::String, 7},
      {RuntimeSemanticOwner::Map, 9},
      {RuntimeSemanticOwner::Set, 9},
      {RuntimeSemanticOwner::Box, 4},
      {RuntimeSemanticOwner::Thread, 3},
      {RuntimeSemanticOwner::Mutex, 5},
      {RuntimeSemanticOwner::AtomicU64, 7},
      {RuntimeSemanticOwner::Task, 7},
      {RuntimeSemanticOwner::HostOs, 31},
  };
  expect(counts == expected,
         "coverage must remain concentrated across every requested owner");
}

void testHostOsSymbolsAndAbi() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const std::array hostOsSymbols{
      "zeno_stage0_host_buffer_free",
      "zeno_stage0_io_write_stdout",
      "zeno_stage0_io_write_stderr",
      "zeno_stage0_io_file_open",
      "zeno_stage0_io_file_create",
      "zeno_stage0_io_file_read",
      "zeno_stage0_io_file_write",
      "zeno_stage0_io_file_flush",
      "zeno_stage0_io_file_close",
      "zeno_stage0_fs_read_all",
      "zeno_stage0_fs_write_all",
      "zeno_stage0_fs_write_atomic",
      "zeno_stage0_fs_create_dir_all",
      "zeno_stage0_fs_remove_file",
      "zeno_stage0_fs_remove_dir_all",
      "zeno_stage0_fs_rename",
      "zeno_stage0_fs_exists",
      "zeno_stage0_fs_metadata",
      "zeno_stage0_fs_canonicalize",
      "zeno_stage0_fs_read_dir",
      "zeno_stage0_fs_dir_list_free",
      "zeno_stage0_env_init",
      "zeno_stage0_env_argc",
      "zeno_stage0_env_argv_at",
      "zeno_stage0_env_get_var",
      "zeno_stage0_env_current_dir",
      "zeno_stage0_proc_exit",
      "zeno_stage0_proc_run",
      "zeno_stage0_proc_result_free",
      "zeno_stage0_time_monotonic_nanos",
      "zeno_stage0_time_wall_unix_secs",
  };
  for (const std::string_view symbol : hostOsSymbols) {
    const auto found = registry.lookupSymbol(symbol, RuntimeProfile::Hosted);
    expect(found.accepted(), "host OS symbol must be registered: " +
                                 std::string(symbol));
    expect(found.contract->semanticId.owner ==
               RuntimeSemanticOwner::HostOs,
           "host OS symbol must use the HostOs owner");
    expect(hasNeed(*found.contract, RuntimeNeed::HostOs),
           "host OS symbol must report RuntimeNeed::HostOs");
    expect(found.contract->profiles.size() == 1 &&
               found.contract->profiles.front() == RuntimeProfile::Hosted,
           "host OS symbols must be hosted-only");
    expect(found.contract->effects.mayPanic == false,
           "host OS status returns are recoverable, not panics");
    const auto freestanding =
        registry.lookupSymbol(symbol, RuntimeProfile::Freestanding);
    expect(!freestanding.accepted() &&
               freestanding.diagnostics.size() == 1 &&
               freestanding.diagnostics.front().code ==
                   RuntimeRegistryDiagnosticCode::ProfileUnavailable,
           "host OS symbols must remain unavailable in freestanding");
  }

  const auto &writeStdout = *registry
                                 .lookupSymbol("zeno_stage0_io_write_stdout",
                                               RuntimeProfile::Hosted)
                                 .contract;
  expect(writeStdout.abi.parameters.size() == 2 &&
             cAbiSpelling(writeStdout.abi.parameters[0]) ==
                 "zeno_stage0_bytes" &&
             cAbiSpelling(writeStdout.abi.parameters[1]) == "size_t *" &&
             llvmAbiSpelling(writeStdout.abi.parameters[0]) ==
                 "{ ptr, i64 }" &&
             llvmAbiSpelling(writeStdout.abi.parameters[1]) == "ptr",
         "io_write_stdout must preserve bytes value plus written out pointer");

  const auto &argc = *registry
                          .lookupSymbol("zeno_stage0_env_argc",
                                        RuntimeProfile::Hosted)
                          .contract;
  expect(argc.abi.parameters.empty() &&
             llvmAbiSpelling(argc.abi.result, 64) == "i64" &&
             llvmAbiSpelling(argc.abi.result, 32) == "i32",
         "env_argc must return target-sized size_t");

  const auto &procExit = *registry
                              .lookupSymbol("zeno_stage0_proc_exit",
                                            RuntimeProfile::Hosted)
                              .contract;
  expect(procExit.abi.noReturn &&
             cAbiSpelling(procExit.abi.parameters[0]) == "int32_t",
         "proc_exit must be a non-returning i32 entry");

  const auto &envInit = *registry
                             .lookupSymbol("zeno_stage0_env_init",
                                           RuntimeProfile::Hosted)
                             .contract;
  expect(envInit.abi.parameters.size() == 2 &&
             cAbiSpelling(envInit.abi.parameters[0]) == "int32_t" &&
             llvmAbiSpelling(envInit.abi.parameters[1]) == "ptr",
         "env_init must accept argc and argv pointer");

  expect(hasNeed(*registry
                      .lookupSymbol("zeno_stage0_fs_read_all",
                                    RuntimeProfile::Hosted)
                      .contract,
                 RuntimeNeed::HostOs),
         "filesystem read must propagate HostOs need");
}

void testAbiShapesAndLookupPaths() {
  const auto registry = createDefaultRuntimeSymbolRegistry();

  const auto &reallocate = required(
      registry, id(RuntimeSemanticOwner::Allocator,
                   RuntimeSemanticOperation::Reallocate));
  expect(reallocate.symbol == "zeno_stage0_allocator_reallocate" &&
             reallocate.abi.parameters.size() == 5 &&
             cAbiSpelling(reallocate.abi.result) == "void *" &&
             llvmAbiSpelling(reallocate.abi.result) == "ptr" &&
             cAbiSpelling(reallocate.abi.parameters[1]) == "size_t" &&
             llvmAbiSpelling(reallocate.abi.parameters[1], 32) == "i32" &&
             llvmAbiSpelling(reallocate.abi.parameters[1], 64) == "i64",
         "allocator reallocate must preserve C and target-sized LLVM ABI");

  const auto &mapInit = required(
      registry,
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Init));
  expect(mapInit.abi.parameters.size() == 9 &&
             cAbiSpelling(mapInit.abi.parameters[5]) ==
                 "zeno_stage0_hash_fn" &&
             llvmAbiSpelling(mapInit.abi.parameters[5]) == "ptr" &&
             cAbiSpelling(mapInit.abi.parameters[8]) ==
                 "const zeno_stage0_collection_allocator *",
         "Map.init must retain callback and const allocator C shapes");

  const auto &mapInsert = required(
      registry,
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Insert));
  expect(mapInsert.abi.parameters.size() == 5 &&
             cAbiSpelling(mapInsert.abi.parameters[1]) == "const void *" &&
             cAbiSpelling(mapInsert.abi.parameters[3]) == "void *" &&
             cAbiSpelling(mapInsert.abi.parameters[4]) == "int32_t *",
         "Map.insert must expose key/value and out-parameter ABI exactly");

  const auto &stringPush = required(
      registry,
      id(RuntimeSemanticOwner::String, RuntimeSemanticOperation::Push));
  expect(cAbiSpelling(stringPush.abi.parameters[1]) == "const uint8_t *" &&
             llvmAbiSpelling(stringPush.abi.parameters[1]) == "ptr",
         "String.push must retain its byte pointer C ABI shape");

  const auto &mapLookup = required(
      registry,
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Lookup));
  expect(cAbiSpelling(mapLookup.abi.parameters[2]) == "const void **",
         "Map.lookup must retain pointer-to-pointer-to-const output shape");

  const auto &compareExchange = required(
      registry, id(RuntimeSemanticOwner::AtomicU64,
                   RuntimeSemanticOperation::AtomicCompareExchange));
  expect(compareExchange.abi.parameters.size() == 6 &&
             cAbiSpelling(compareExchange.abi.parameters[1]) == "uint64_t *" &&
             cAbiSpelling(compareExchange.abi.parameters[5]) == "int32_t *",
         "atomic compareExchange must retain expected and result out pointers");

  const auto &taskJoinTimeout = required(
      registry, id(RuntimeSemanticOwner::Task,
                   RuntimeSemanticOperation::JoinTimeout));
  expect(taskJoinTimeout.abi.parameters.size() == 3 &&
             cAbiSpelling(taskJoinTimeout.abi.parameters[0]) ==
                 "zeno_stage0_task *" &&
             cAbiSpelling(taskJoinTimeout.abi.parameters[1]) == "uint64_t" &&
             cAbiSpelling(taskJoinTimeout.abi.parameters[2]) ==
                 "zeno_stage0_task_result *",
         "task timeout join signature must match task.h");

  const auto bySymbol = registry.lookupSymbol(
      "zeno_stage0_vector_push", RuntimeProfile::Hosted);
  expect(bySymbol.accepted() &&
             bySymbol.contract->semanticId ==
                 id(RuntimeSemanticOwner::Vec,
                    RuntimeSemanticOperation::Push),
         "symbol lookup must return the same structured semantic contract");
}

void testProfileGating() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const std::array nonHosted{RuntimeProfile::Freestanding,
                             RuntimeProfile::Kernel,
                             RuntimeProfile::Embedded};

  for (const auto profile : nonHosted) {
    expect(required(registry,
                    id(RuntimeSemanticOwner::Panic,
                       RuntimeSemanticOperation::Trap),
                    profile)
                   .symbol == "zeno_stage0_panic_trap",
           "trap failure backend must be available outside hosted");
    const auto allocator = registry.lookup(
        id(RuntimeSemanticOwner::Allocator,
           RuntimeSemanticOperation::Allocate),
        profile);
    expect(!allocator.accepted() && allocator.diagnostics.size() == 1 &&
               allocator.diagnostics[0].code ==
                   RuntimeRegistryDiagnosticCode::ProfileUnavailable,
           "default allocator must fail closed outside hosted");
  }

  const auto abort = registry.lookup(
      id(RuntimeSemanticOwner::Panic, RuntimeSemanticOperation::Abort),
      RuntimeProfile::Freestanding);
  expect(!abort.accepted() &&
             abort.diagnostics[0].message ==
                 "panic.abort is unavailable in profile freestanding",
         "abort profile diagnostic must be stable");

  const auto mutex = registry.lookupSymbol("zeno_stage0_mutex_lock",
                                           RuntimeProfile::Kernel);
  expect(!mutex.accepted() && mutex.diagnostics[0].code ==
                                  RuntimeRegistryDiagnosticCode::ProfileUnavailable,
         "hosted sync symbols must be rejected in kernel profile");
}

void testEffectsAndRuntimeNeeds() {
  const auto registry = createDefaultRuntimeSymbolRegistry();

  const auto &panic = required(
      registry,
      id(RuntimeSemanticOwner::Panic, RuntimeSemanticOperation::Abort));
  expect(panic.effects.mayPanic && !panic.effects.mayAllocate &&
             panic.abi.noReturn && hasNeed(panic, RuntimeNeed::Panic),
         "panic abort must be a no-return panic effect");

  const auto &reserve = required(
      registry,
      id(RuntimeSemanticOwner::Vec, RuntimeSemanticOperation::TryReserve));
  expect(!reserve.effects.mayPanic && reserve.effects.mayAllocate &&
             hasNeed(reserve, RuntimeNeed::Allocator) &&
             hasNeed(reserve, RuntimeNeed::Collections),
         "recoverable reserve still has an allocation effect and two link needs");

  const auto &lookup = required(
      registry,
      id(RuntimeSemanticOwner::Map, RuntimeSemanticOperation::Lookup));
  expect(!lookup.effects.mayPanic && !lookup.effects.mayAllocate,
         "Map.lookup must remain effect-free at the runtime boundary");

  const auto &threadSpawn = required(
      registry,
      id(RuntimeSemanticOwner::Thread, RuntimeSemanticOperation::Spawn));
  const auto &taskSpawn = required(
      registry,
      id(RuntimeSemanticOwner::Task, RuntimeSemanticOperation::Spawn));
  const auto &mutexCreate = required(
      registry,
      id(RuntimeSemanticOwner::Mutex, RuntimeSemanticOperation::Create));
  expect(threadSpawn.effects.mayAllocate &&
             hasNeed(threadSpawn, RuntimeNeed::Thread) &&
             taskSpawn.effects.mayAllocate &&
             hasNeed(taskSpawn, RuntimeNeed::Task) &&
             mutexCreate.effects.mayAllocate &&
             hasNeed(mutexCreate, RuntimeNeed::Sync),
         "host resource creation must report conservative allocation effects");
}

RuntimeSymbolContract synthetic(RuntimeSemanticId semanticId,
                                std::string symbol,
                                RuntimeAbiType result) {
  return {semanticId,
          std::move(symbol),
          {result, {}, false, true},
          {},
          {RuntimeNeed::Allocator},
          {RuntimeProfile::Hosted}};
}

void testConflictsAndStableDiagnostics() {
  std::vector<RuntimeSymbolContract> contracts{
      synthetic(id(RuntimeSemanticOwner::Allocator,
                   RuntimeSemanticOperation::Allocate),
                "semantic-a", {RuntimeCType::I32, 0, false}),
      synthetic(id(RuntimeSemanticOwner::Allocator,
                   RuntimeSemanticOperation::Allocate),
                "semantic-b", {RuntimeCType::I32, 0, false}),
      synthetic(id(RuntimeSemanticOwner::Panic,
                   RuntimeSemanticOperation::Allocate),
                "duplicate", {RuntimeCType::I32, 0, false}),
      synthetic(id(RuntimeSemanticOwner::Oom,
                   RuntimeSemanticOperation::Allocate),
                "duplicate", {RuntimeCType::I32, 0, false}),
      synthetic(id(RuntimeSemanticOwner::Thread,
                   RuntimeSemanticOperation::Allocate),
                "conflict", {RuntimeCType::I32, 0, false}),
      synthetic(id(RuntimeSemanticOwner::Task,
                   RuntimeSemanticOperation::Allocate),
                "conflict", {RuntimeCType::Void, 0, false}),
  };
  const RuntimeSymbolRegistry ordered(contracts);
  std::reverse(contracts.begin(), contracts.end());
  const RuntimeSymbolRegistry reversed(contracts);

  expect(!ordered.accepted() &&
             ordered.diagnostics() == reversed.diagnostics(),
         "registry diagnostics must not depend on insertion order");
  expect(ordered.diagnostics().size() == 3,
         "duplicate semantic id, duplicate symbol, and ABI conflict are distinct");
  std::set<RuntimeRegistryDiagnosticCode> codes;
  for (const auto &item : ordered.diagnostics())
    codes.insert(item.code);
  expect(codes == std::set<RuntimeRegistryDiagnosticCode>{
                      RuntimeRegistryDiagnosticCode::DuplicateSemanticId,
                      RuntimeRegistryDiagnosticCode::DuplicateSymbol,
                      RuntimeRegistryDiagnosticCode::AbiConflict},
         "every registry conflict class must be diagnosed");

  const auto poisoned = ordered.lookup(
      id(RuntimeSemanticOwner::Allocator,
         RuntimeSemanticOperation::Allocate),
      RuntimeProfile::Hosted);
  expect(!poisoned.accepted() &&
             poisoned.diagnostics == ordered.diagnostics(),
         "an invalid registry must fail closed instead of selecting one entry");
}

void testUnknownQueriesFailClosed() {
  const auto registry = createDefaultRuntimeSymbolRegistry();
  const auto unknownId = registry.lookup(
      {static_cast<RuntimeSemanticOwner>(255),
       static_cast<RuntimeSemanticOperation>(255)},
      RuntimeProfile::Hosted);
  expect(!unknownId.accepted() && unknownId.diagnostics.size() == 1 &&
             unknownId.diagnostics[0].code ==
                 RuntimeRegistryDiagnosticCode::UnknownSemanticId,
         "unknown semantic id must fail closed");

  const auto unknownSymbol =
      registry.lookupSymbol("zeno_stage0_not_real", RuntimeProfile::Hosted);
  expect(!unknownSymbol.accepted() && unknownSymbol.diagnostics.size() == 1 &&
             unknownSymbol.diagnostics[0].code ==
                 RuntimeRegistryDiagnosticCode::UnknownSymbol &&
             unknownSymbol.diagnostics[0].message ==
                 "unknown runtime symbol zeno_stage0_not_real",
         "unknown symbol must produce a stable diagnostic");

  const auto unknownProfile = registry.lookup(
      id(RuntimeSemanticOwner::Panic, RuntimeSemanticOperation::Trap),
      static_cast<RuntimeProfile>(255));
  expect(!unknownProfile.accepted() &&
             unknownProfile.diagnostics.size() == 1 &&
             unknownProfile.diagnostics[0].code ==
                 RuntimeRegistryDiagnosticCode::UnknownProfile,
         "unknown profile must fail closed before capability lookup");
}

} // namespace

int main() {
  try {
    testRuntimeSymbolCoverage();
    testHostOsSymbolsAndAbi();
    testAbiShapesAndLookupPaths();
    testProfileGating();
    testEffectsAndRuntimeNeeds();
    testConflictsAndStableDiagnostics();
    testUnknownQueriesFailClosed();
    std::cout << "runtime_symbol_registry_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "runtime_symbol_registry_test: FAIL: " << error.what()
              << '\n';
    return 1;
  }
}
