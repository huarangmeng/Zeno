#include "runtime_symbol_registry.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace zeno::stage0::runtime {
namespace {

using Id = RuntimeSemanticId;
using Owner = RuntimeSemanticOwner;
using Op = RuntimeSemanticOperation;
using Type = RuntimeCType;

RuntimeAbiType value(Type type) { return {type, 0, false}; }

RuntimeAbiType pointer(Type type, bool pointeeConst = false,
                       std::uint8_t depth = 1) {
  return {type, depth, pointeeConst};
}

RuntimeAbiType callback(Type type) { return {type, 0, false}; }

std::vector<RuntimeProfile> allProfiles() {
  return {RuntimeProfile::Hosted, RuntimeProfile::Freestanding,
          RuntimeProfile::Kernel, RuntimeProfile::Embedded};
}

std::vector<RuntimeProfile> hostedOnly() { return {RuntimeProfile::Hosted}; }

RuntimeSymbolContract contract(
    Owner owner, Op operation, std::string symbol, RuntimeAbiType result,
    std::initializer_list<RuntimeAbiType> parameters, RuntimeEffects effects,
    std::initializer_list<RuntimeNeed> needs,
    std::vector<RuntimeProfile> profiles = hostedOnly(),
    bool noReturn = false) {
  RuntimeSymbolContract out;
  out.semanticId = {owner, operation};
  out.symbol = std::move(symbol);
  out.abi = {result, parameters, noReturn, true};
  out.effects = effects;
  out.runtimeNeeds.assign(needs);
  out.profiles = std::move(profiles);
  return out;
}

bool containsProfile(const RuntimeSymbolContract &contract,
                     RuntimeProfile profile) {
  return std::find(contract.profiles.begin(), contract.profiles.end(),
                   profile) != contract.profiles.end();
}

std::string typeBaseSpelling(RuntimeCType type) {
  switch (type) {
  case Type::Void:
    return "void";
  case Type::U8:
    return "uint8_t";
  case Type::I32:
    return "int32_t";
  case Type::U32:
    return "uint32_t";
  case Type::U64:
    return "uint64_t";
  case Type::USize:
    return "size_t";
  case Type::OpaqueVoid:
    return "void";
  case Type::PanicInfo:
    return "zeno_stage0_panic_info";
  case Type::OomInfo:
    return "zeno_stage0_oom_info";
  case Type::Thread:
    return "zeno_stage0_thread";
  case Type::ThreadEntry:
    return "zeno_stage0_thread_entry";
  case Type::CollectionAllocator:
    return "zeno_stage0_collection_allocator";
  case Type::Vec:
    return "zeno_stage0_vector";
  case Type::StringBuffer:
    return "zeno_stage0_string_buffer";
  case Type::HashMap:
    return "zeno_stage0_hash_map";
  case Type::HashSet:
    return "zeno_stage0_hash_set";
  case Type::Box:
    return "zeno_stage0_box";
  case Type::HashFunction:
    return "zeno_stage0_hash_fn";
  case Type::KeyEqualFunction:
    return "zeno_stage0_key_equal_fn";
  case Type::Task:
    return "zeno_stage0_task";
  case Type::TaskEntry:
    return "zeno_stage0_task_entry";
  case Type::TaskResult:
    return "zeno_stage0_task_result";
  case Type::Mutex:
    return "zeno_stage0_mutex";
  case Type::AtomicU64:
    return "zeno_stage0_atomic_u64";
  case Type::Bytes:
    return "zeno_stage0_bytes";
  case Type::HostBuffer:
    return "zeno_stage0_host_buffer";
  case Type::File:
    return "zeno_stage0_file";
  case Type::FileMetadata:
    return "zeno_stage0_file_metadata";
  case Type::DirEntry:
    return "zeno_stage0_dir_entry";
  case Type::DirList:
    return "zeno_stage0_dir_list";
  case Type::ProcEnvEntry:
    return "zeno_stage0_proc_env_entry";
  case Type::ProcCommand:
    return "zeno_stage0_proc_command";
  case Type::ProcResult:
    return "zeno_stage0_proc_result";
  case Type::CChar:
    return "char";
  }
  return "<unknown-c-type>";
}

bool isFunctionPointer(RuntimeCType type) {
  return type == Type::ThreadEntry || type == Type::HashFunction ||
         type == Type::KeyEqualFunction || type == Type::TaskEntry;
}

bool validProfile(RuntimeProfile profile) {
  return profile >= RuntimeProfile::Hosted &&
         profile <= RuntimeProfile::Embedded;
}

bool validSemanticId(RuntimeSemanticId semanticId) {
  return semanticId.owner >= Owner::Panic &&
         semanticId.owner <= Owner::HostOs && semanticId.operation >= Op::Abort &&
         semanticId.operation <= Op::TimeWallUnixSecs;
}

bool validNeed(RuntimeNeed need) {
  return need >= RuntimeNeed::Panic && need <= RuntimeNeed::HostOs;
}

std::string ownerSpelling(Owner owner) {
  switch (owner) {
  case Owner::Panic:
    return "panic";
  case Owner::Oom:
    return "oom";
  case Owner::Allocator:
    return "Allocator";
  case Owner::Vec:
    return "Vec";
  case Owner::String:
    return "String";
  case Owner::Map:
    return "Map";
  case Owner::Set:
    return "Set";
  case Owner::Box:
    return "Box";
  case Owner::Thread:
    return "Thread";
  case Owner::Mutex:
    return "Mutex";
  case Owner::AtomicU64:
    return "Atomic";
  case Owner::Task:
    return "Task";
  case Owner::HostOs:
    return "HostOs";
  }
  return "<unknown-owner:" +
         std::to_string(static_cast<unsigned>(owner)) + ">";
}

std::string operationSpelling(Op operation) {
  switch (operation) {
  case Op::Abort:
    return "abort";
  case Op::Trap:
    return "trap";
  case Op::Allocate:
    return "allocate";
  case Op::Deallocate:
    return "deallocate";
  case Op::Reallocate:
    return "reallocate";
  case Op::DefaultAllocator:
    return "defaultAllocator";
  case Op::Init:
    return "init";
  case Op::InitDefault:
    return "initDefault";
  case Op::Reserve:
    return "reserve";
  case Op::TryReserve:
    return "tryReserve";
  case Op::Push:
    return "push";
  case Op::CloneBytes:
    return "cloneBytes";
  case Op::Drop:
    return "drop";
  case Op::Lookup:
    return "lookup";
  case Op::Insert:
    return "insert";
  case Op::Remove:
    return "remove";
  case Op::Spawn:
    return "spawn";
  case Op::Join:
    return "join";
  case Op::JoinTimeout:
    return "joinTimeout";
  case Op::Detach:
    return "detach";
  case Op::Create:
    return "create";
  case Op::Destroy:
    return "destroy";
  case Op::Lock:
    return "lock";
  case Op::TryLock:
    return "tryLock";
  case Op::Unlock:
    return "unlock";
  case Op::AtomicInit:
    return "init";
  case Op::AtomicLoad:
    return "load";
  case Op::AtomicStore:
    return "store";
  case Op::AtomicExchange:
    return "exchange";
  case Op::AtomicCompareExchange:
    return "compareExchange";
  case Op::AtomicFetchAdd:
    return "fetchAdd";
  case Op::AtomicFetchSub:
    return "fetchSub";
  case Op::Cancel:
    return "cancel";
  case Op::CancelRequested:
    return "cancelRequested";
  case Op::CancellationPoint:
    return "cancellationPoint";
  case Op::InitCopy:
    return "initCopy";
  case Op::InitCopyDefault:
    return "initCopyDefault";
  case Op::HostBufferFree:
    return "hostBufferFree";
  case Op::IoWriteStdout:
    return "ioWriteStdout";
  case Op::IoWriteStderr:
    return "ioWriteStderr";
  case Op::IoFileOpen:
    return "ioFileOpen";
  case Op::IoFileCreate:
    return "ioFileCreate";
  case Op::IoFileRead:
    return "ioFileRead";
  case Op::IoFileWrite:
    return "ioFileWrite";
  case Op::IoFileFlush:
    return "ioFileFlush";
  case Op::IoFileClose:
    return "ioFileClose";
  case Op::FsReadAll:
    return "fsReadAll";
  case Op::FsWriteAll:
    return "fsWriteAll";
  case Op::FsWriteAtomic:
    return "fsWriteAtomic";
  case Op::FsCreateDirAll:
    return "fsCreateDirAll";
  case Op::FsRemoveFile:
    return "fsRemoveFile";
  case Op::FsRemoveDirAll:
    return "fsRemoveDirAll";
  case Op::FsRename:
    return "fsRename";
  case Op::FsExists:
    return "fsExists";
  case Op::FsMetadata:
    return "fsMetadata";
  case Op::FsCanonicalize:
    return "fsCanonicalize";
  case Op::FsReadDir:
    return "fsReadDir";
  case Op::FsDirListFree:
    return "fsDirListFree";
  case Op::EnvInit:
    return "envInit";
  case Op::EnvArgc:
    return "envArgc";
  case Op::EnvArgvAt:
    return "envArgvAt";
  case Op::EnvGetVar:
    return "envGetVar";
  case Op::EnvCurrentDir:
    return "envCurrentDir";
  case Op::ProcExit:
    return "procExit";
  case Op::ProcRun:
    return "procRun";
  case Op::ProcResultFree:
    return "procResultFree";
  case Op::TimeMonotonicNanos:
    return "timeMonotonicNanos";
  case Op::TimeWallUnixSecs:
    return "timeWallUnixSecs";
  }
  return "<unknown-operation:" +
         std::to_string(static_cast<unsigned>(operation)) + ">";
}

void normalizeContract(RuntimeSymbolContract &item) {
  std::sort(item.runtimeNeeds.begin(), item.runtimeNeeds.end());
  item.runtimeNeeds.erase(
      std::unique(item.runtimeNeeds.begin(), item.runtimeNeeds.end()),
      item.runtimeNeeds.end());
  std::sort(item.profiles.begin(), item.profiles.end());
  item.profiles.erase(std::unique(item.profiles.begin(), item.profiles.end()),
                      item.profiles.end());
}

bool invalidType(const RuntimeAbiType &type, bool result) {
  if (type.pointerDepth > 2)
    return true;
  if (result && type.pointeeConst)
    return true;
  if (type.type == Type::Void)
    return result ? type.pointerDepth != 0 : true;
  if (isFunctionPointer(type.type))
    return type.pointerDepth != 0 || type.pointeeConst;
  if (type.type == Type::OpaqueVoid)
    return type.pointerDepth == 0;
  return false;
}

RuntimeRegistryDiagnostic diagnostic(RuntimeRegistryDiagnosticCode code,
                                     std::string subject,
                                     std::string message) {
  return {code, std::move(subject), std::move(message)};
}

} // namespace

std::string cAbiSpelling(const RuntimeAbiType &type) {
  std::string out;
  if (type.pointeeConst)
    out += "const ";
  out += typeBaseSpelling(type.type);
  if (type.pointerDepth != 0) {
    out += ' ';
    out.append(type.pointerDepth, '*');
  }
  return out;
}

std::string llvmAbiSpelling(const RuntimeAbiType &type,
                            std::uint16_t pointerBitWidth) {
  if (type.pointerDepth != 0 || isFunctionPointer(type.type))
    return "ptr";
  switch (type.type) {
  case Type::Void:
    return "void";
  case Type::U8:
    return "i8";
  case Type::I32:
  case Type::U32:
    return "i32";
  case Type::U64:
    return "i64";
  case Type::USize:
    return pointerBitWidth == 32 ? "i32" :
           pointerBitWidth == 64 ? "i64" : "<unsupported-usize>";
  case Type::Bytes:
    return pointerBitWidth == 32 ? "{ ptr, i32 }" :
           pointerBitWidth == 64 ? "{ ptr, i64 }"
                                 : "<unsupported-usize>";
  default:
    return "<invalid-by-value-runtime-type>";
  }
}

std::string semanticIdSpelling(RuntimeSemanticId semanticId) {
  return ownerSpelling(semanticId.owner) + "." +
         operationSpelling(semanticId.operation);
}

std::string profileSpelling(RuntimeProfile profile) {
  switch (profile) {
  case RuntimeProfile::Hosted:
    return "hosted";
  case RuntimeProfile::Freestanding:
    return "freestanding";
  case RuntimeProfile::Kernel:
    return "kernel";
  case RuntimeProfile::Embedded:
    return "embedded";
  }
  return "<unknown-profile:" +
         std::to_string(static_cast<unsigned>(profile)) + ">";
}

std::vector<RuntimeSymbolContract> defaultRuntimeSymbolContracts() {
  const auto v = [](Type type) { return value(type); };
  const auto p = [](Type type) { return pointer(type); };
  const auto cp = [](Type type) { return pointer(type, true); };
  const auto pp = [](Type type) { return pointer(type, false, 2); };
  const RuntimeEffects pure{};
  const RuntimeEffects failure{true, false};
  const RuntimeEffects allocating{false, true};
  const std::initializer_list<RuntimeNeed> collections{
      RuntimeNeed::Allocator, RuntimeNeed::Collections};

  std::vector<RuntimeSymbolContract> out;
  auto add = [&](RuntimeSymbolContract item) { out.push_back(std::move(item)); };

  add(contract(Owner::Allocator, Op::Allocate,
               "zeno_stage0_allocator_allocate", p(Type::OpaqueVoid),
               {v(Type::USize), v(Type::USize)}, allocating,
               {RuntimeNeed::Allocator}));
  add(contract(Owner::Allocator, Op::Deallocate,
               "zeno_stage0_allocator_deallocate", v(Type::Void),
               {p(Type::OpaqueVoid), v(Type::USize), v(Type::USize)}, pure,
               {RuntimeNeed::Allocator}));
  add(contract(Owner::Allocator, Op::Reallocate,
               "zeno_stage0_allocator_reallocate", p(Type::OpaqueVoid),
               {p(Type::OpaqueVoid), v(Type::USize), v(Type::USize),
                v(Type::USize), v(Type::USize)},
               allocating, {RuntimeNeed::Allocator}));
  add(contract(Owner::Panic, Op::Abort, "zeno_stage0_panic_abort",
               v(Type::Void), {cp(Type::PanicInfo)}, failure,
               {RuntimeNeed::Panic}, hostedOnly(), true));
  add(contract(Owner::Panic, Op::Trap, "zeno_stage0_panic_trap",
               v(Type::Void), {cp(Type::PanicInfo)}, failure,
               {RuntimeNeed::Panic}, allProfiles(), true));
  add(contract(Owner::Oom, Op::Abort, "zeno_stage0_oom_abort", v(Type::Void),
               {cp(Type::OomInfo)}, failure, {RuntimeNeed::Oom}, hostedOnly(),
               true));
  add(contract(Owner::Oom, Op::Trap, "zeno_stage0_oom_trap", v(Type::Void),
               {cp(Type::OomInfo)}, failure, {RuntimeNeed::Oom}, allProfiles(),
               true));

  add(contract(Owner::Thread, Op::Spawn, "zeno_stage0_thread_spawn",
               v(Type::I32), {callback(Type::ThreadEntry), p(Type::OpaqueVoid),
                              pp(Type::Thread)},
               allocating, {RuntimeNeed::Thread}));
  add(contract(Owner::Thread, Op::Join, "zeno_stage0_thread_join",
               v(Type::I32), {p(Type::Thread)}, pure, {RuntimeNeed::Thread}));
  add(contract(Owner::Thread, Op::Detach, "zeno_stage0_thread_detach",
               v(Type::I32), {p(Type::Thread)}, pure, {RuntimeNeed::Thread}));

  add(contract(Owner::Allocator, Op::DefaultAllocator,
               "zeno_stage0_collection_allocator_default", v(Type::Void),
               {p(Type::CollectionAllocator)}, pure, collections));

  auto addSequence = [&](Owner owner, std::string_view prefix, Type object) {
    add(contract(owner, Op::Reserve, std::string(prefix) + "_reserve",
                 v(Type::I32), {p(object), v(Type::USize)}, allocating,
                 collections));
    add(contract(owner, Op::TryReserve,
                 std::string(prefix) + "_try_reserve", v(Type::I32),
                 {p(object), v(Type::USize)}, allocating, collections));
    add(contract(owner, Op::Drop, std::string(prefix) + "_drop", v(Type::Void),
                 {p(object)}, pure, collections));
  };

  add(contract(Owner::Vec, Op::Init, "zeno_stage0_vector_init",
               v(Type::I32),
               {p(Type::Vec), v(Type::USize), v(Type::USize),
                cp(Type::CollectionAllocator)},
               pure, collections));
  add(contract(Owner::Vec, Op::InitDefault,
               "zeno_stage0_vector_init_default", v(Type::I32),
               {p(Type::Vec), v(Type::USize), v(Type::USize)}, pure,
               collections));
  addSequence(Owner::Vec, "zeno_stage0_vector", Type::Vec);
  add(contract(Owner::Vec, Op::Push, "zeno_stage0_vector_push",
               v(Type::I32), {p(Type::Vec), cp(Type::OpaqueVoid)}, allocating,
               collections));
  add(contract(Owner::Vec, Op::CloneBytes,
               "zeno_stage0_vector_clone_bytes", v(Type::I32),
               {cp(Type::Vec), p(Type::Vec),
                cp(Type::CollectionAllocator)},
               allocating, collections));

  add(contract(Owner::String, Op::Init, "zeno_stage0_string_buffer_init",
               v(Type::I32),
               {p(Type::StringBuffer), cp(Type::CollectionAllocator)}, pure,
               collections));
  add(contract(Owner::String, Op::InitDefault,
               "zeno_stage0_string_buffer_init_default", v(Type::I32),
               {p(Type::StringBuffer)}, pure, collections));
  addSequence(Owner::String, "zeno_stage0_string_buffer", Type::StringBuffer);
  add(contract(Owner::String, Op::Push, "zeno_stage0_string_buffer_push",
               v(Type::I32),
               {p(Type::StringBuffer), cp(Type::U8), v(Type::USize)},
               allocating, collections));
  add(contract(Owner::String, Op::CloneBytes,
               "zeno_stage0_string_buffer_clone_bytes", v(Type::I32),
               {cp(Type::StringBuffer), p(Type::StringBuffer),
                cp(Type::CollectionAllocator)},
               allocating, collections));

  add(contract(Owner::Map, Op::Init, "zeno_stage0_hash_map_init",
               v(Type::I32),
               {p(Type::HashMap), v(Type::USize), v(Type::USize),
                v(Type::USize), v(Type::USize), callback(Type::HashFunction),
                callback(Type::KeyEqualFunction), p(Type::OpaqueVoid),
                cp(Type::CollectionAllocator)},
               pure, collections));
  add(contract(Owner::Map, Op::InitDefault,
               "zeno_stage0_hash_map_init_default", v(Type::I32),
               {p(Type::HashMap), v(Type::USize), v(Type::USize),
                v(Type::USize), v(Type::USize), callback(Type::HashFunction),
                callback(Type::KeyEqualFunction), p(Type::OpaqueVoid)},
               pure, collections));
  addSequence(Owner::Map, "zeno_stage0_hash_map", Type::HashMap);
  add(contract(Owner::Map, Op::Lookup, "zeno_stage0_hash_map_lookup",
               v(Type::I32),
               {cp(Type::HashMap), cp(Type::OpaqueVoid),
                pointer(Type::OpaqueVoid, true, 2), p(Type::I32)},
               pure, collections));
  add(contract(Owner::Map, Op::Insert, "zeno_stage0_hash_map_insert",
               v(Type::I32),
               {p(Type::HashMap), cp(Type::OpaqueVoid), cp(Type::OpaqueVoid),
                p(Type::OpaqueVoid), p(Type::I32)},
               allocating, collections));
  add(contract(Owner::Map, Op::Remove, "zeno_stage0_hash_map_remove",
               v(Type::I32),
               {p(Type::HashMap), cp(Type::OpaqueVoid), p(Type::OpaqueVoid),
                p(Type::OpaqueVoid), p(Type::I32)},
               pure, collections));
  add(contract(Owner::Map, Op::CloneBytes,
               "zeno_stage0_hash_map_clone_bytes", v(Type::I32),
               {cp(Type::HashMap), p(Type::HashMap),
                cp(Type::CollectionAllocator)},
               allocating, collections));

  add(contract(Owner::Set, Op::Init, "zeno_stage0_hash_set_init",
               v(Type::I32),
               {p(Type::HashSet), v(Type::USize), v(Type::USize),
                callback(Type::HashFunction), callback(Type::KeyEqualFunction),
                p(Type::OpaqueVoid), cp(Type::CollectionAllocator)},
               pure, collections));
  add(contract(Owner::Set, Op::InitDefault,
               "zeno_stage0_hash_set_init_default", v(Type::I32),
               {p(Type::HashSet), v(Type::USize), v(Type::USize),
                callback(Type::HashFunction), callback(Type::KeyEqualFunction),
                p(Type::OpaqueVoid)},
               pure, collections));
  addSequence(Owner::Set, "zeno_stage0_hash_set", Type::HashSet);
  add(contract(Owner::Set, Op::Lookup, "zeno_stage0_hash_set_lookup",
               v(Type::I32),
               {cp(Type::HashSet), cp(Type::OpaqueVoid),
                pointer(Type::OpaqueVoid, true, 2), p(Type::I32)},
               pure, collections));
  add(contract(Owner::Set, Op::Insert, "zeno_stage0_hash_set_insert",
               v(Type::I32),
               {p(Type::HashSet), cp(Type::OpaqueVoid), p(Type::I32)},
               allocating, collections));
  add(contract(Owner::Set, Op::Remove, "zeno_stage0_hash_set_remove",
               v(Type::I32),
               {p(Type::HashSet), cp(Type::OpaqueVoid), p(Type::OpaqueVoid),
                p(Type::I32)},
               pure, collections));
  add(contract(Owner::Set, Op::CloneBytes,
               "zeno_stage0_hash_set_clone_bytes", v(Type::I32),
               {cp(Type::HashSet), p(Type::HashSet),
                cp(Type::CollectionAllocator)},
               allocating, collections));

  add(contract(Owner::Box, Op::InitCopy, "zeno_stage0_box_init_copy",
               v(Type::I32),
               {p(Type::Box), cp(Type::OpaqueVoid), v(Type::USize),
                v(Type::USize), cp(Type::CollectionAllocator)},
               allocating, collections));
  add(contract(Owner::Box, Op::InitCopyDefault,
               "zeno_stage0_box_init_copy_default", v(Type::I32),
               {p(Type::Box), cp(Type::OpaqueVoid), v(Type::USize),
                v(Type::USize)},
               allocating, collections));
  add(contract(Owner::Box, Op::CloneBytes, "zeno_stage0_box_clone_bytes",
               v(Type::I32),
               {cp(Type::Box), p(Type::Box), cp(Type::CollectionAllocator)},
               allocating, collections));
  add(contract(Owner::Box, Op::Drop, "zeno_stage0_box_drop", v(Type::Void),
               {p(Type::Box)}, pure, collections));

  add(contract(Owner::Mutex, Op::Create, "zeno_stage0_mutex_create",
               v(Type::I32), {pp(Type::Mutex)}, allocating,
               {RuntimeNeed::Sync}));
  add(contract(Owner::Mutex, Op::Destroy, "zeno_stage0_mutex_destroy",
               v(Type::I32), {p(Type::Mutex)}, pure, {RuntimeNeed::Sync}));
  add(contract(Owner::Mutex, Op::Lock, "zeno_stage0_mutex_lock",
               v(Type::I32), {p(Type::Mutex)}, pure, {RuntimeNeed::Sync}));
  add(contract(Owner::Mutex, Op::TryLock, "zeno_stage0_mutex_try_lock",
               v(Type::I32), {p(Type::Mutex)}, pure, {RuntimeNeed::Sync}));
  add(contract(Owner::Mutex, Op::Unlock, "zeno_stage0_mutex_unlock",
               v(Type::I32), {p(Type::Mutex)}, pure, {RuntimeNeed::Sync}));

  add(contract(Owner::AtomicU64, Op::AtomicInit,
               "zeno_stage0_atomic_u64_init", v(Type::Void),
               {p(Type::AtomicU64), v(Type::U64)}, pure, {RuntimeNeed::Sync}));
  add(contract(Owner::AtomicU64, Op::AtomicLoad,
               "zeno_stage0_atomic_u64_load", v(Type::I32),
               {cp(Type::AtomicU64), v(Type::I32), p(Type::U64)}, pure,
               {RuntimeNeed::Sync}));
  add(contract(Owner::AtomicU64, Op::AtomicStore,
               "zeno_stage0_atomic_u64_store", v(Type::I32),
               {p(Type::AtomicU64), v(Type::U64), v(Type::I32)}, pure,
               {RuntimeNeed::Sync}));
  add(contract(Owner::AtomicU64, Op::AtomicExchange,
               "zeno_stage0_atomic_u64_exchange", v(Type::I32),
               {p(Type::AtomicU64), v(Type::U64), v(Type::I32), p(Type::U64)},
               pure, {RuntimeNeed::Sync}));
  add(contract(Owner::AtomicU64, Op::AtomicCompareExchange,
               "zeno_stage0_atomic_u64_compare_exchange", v(Type::I32),
               {p(Type::AtomicU64), p(Type::U64), v(Type::U64), v(Type::I32),
                v(Type::I32), p(Type::I32)},
               pure, {RuntimeNeed::Sync}));
  add(contract(Owner::AtomicU64, Op::AtomicFetchAdd,
               "zeno_stage0_atomic_u64_fetch_add", v(Type::I32),
               {p(Type::AtomicU64), v(Type::U64), v(Type::I32), p(Type::U64)},
               pure, {RuntimeNeed::Sync}));
  add(contract(Owner::AtomicU64, Op::AtomicFetchSub,
               "zeno_stage0_atomic_u64_fetch_sub", v(Type::I32),
               {p(Type::AtomicU64), v(Type::U64), v(Type::I32), p(Type::U64)},
               pure, {RuntimeNeed::Sync}));

  add(contract(Owner::Task, Op::Spawn, "zeno_stage0_task_spawn",
               v(Type::I32),
               {callback(Type::TaskEntry), p(Type::OpaqueVoid), pp(Type::Task)},
               allocating, {RuntimeNeed::Task}));
  add(contract(Owner::Task, Op::Join, "zeno_stage0_task_join", v(Type::I32),
               {p(Type::Task), p(Type::TaskResult)}, pure,
               {RuntimeNeed::Task}));
  add(contract(Owner::Task, Op::JoinTimeout,
               "zeno_stage0_task_join_timeout", v(Type::I32),
               {p(Type::Task), v(Type::U64), p(Type::TaskResult)}, pure,
               {RuntimeNeed::Task}));
  add(contract(Owner::Task, Op::Cancel, "zeno_stage0_task_cancel",
               v(Type::I32), {p(Type::Task)}, pure, {RuntimeNeed::Task}));
  add(contract(Owner::Task, Op::Detach, "zeno_stage0_task_detach",
               v(Type::I32), {p(Type::Task)}, pure, {RuntimeNeed::Task}));
  add(contract(Owner::Task, Op::CancelRequested,
               "zeno_stage0_task_cancel_requested", v(Type::I32), {}, pure,
               {RuntimeNeed::Task}));
  add(contract(Owner::Task, Op::CancellationPoint,
               "zeno_stage0_task_cancellation_point", v(Type::I32), {}, pure,
               {RuntimeNeed::Task}));

  const std::initializer_list<RuntimeNeed> hostOs{RuntimeNeed::HostOs};

  // Runtime ABI v2: Host OS boundary from runtime/stage0/host_os.h.
  add(contract(Owner::HostOs, Op::HostBufferFree,
               "zeno_stage0_host_buffer_free", v(Type::Void),
               {p(Type::HostBuffer)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::IoWriteStdout,
               "zeno_stage0_io_write_stdout", v(Type::I32),
               {v(Type::Bytes), p(Type::USize)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::IoWriteStderr,
               "zeno_stage0_io_write_stderr", v(Type::I32),
               {v(Type::Bytes), p(Type::USize)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::IoFileOpen, "zeno_stage0_io_file_open",
               v(Type::I32), {v(Type::Bytes), pp(Type::File)}, allocating,
               hostOs));
  add(contract(Owner::HostOs, Op::IoFileCreate,
               "zeno_stage0_io_file_create", v(Type::I32),
               {v(Type::Bytes), pp(Type::File)}, allocating, hostOs));
  add(contract(Owner::HostOs, Op::IoFileRead, "zeno_stage0_io_file_read",
               v(Type::I32),
               {p(Type::File), p(Type::U8), v(Type::USize), p(Type::USize)},
               pure, hostOs));
  add(contract(Owner::HostOs, Op::IoFileWrite, "zeno_stage0_io_file_write",
               v(Type::I32),
               {p(Type::File), v(Type::Bytes), p(Type::USize)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::IoFileFlush, "zeno_stage0_io_file_flush",
               v(Type::I32), {p(Type::File)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::IoFileClose, "zeno_stage0_io_file_close",
               v(Type::I32), {p(Type::File)}, pure, hostOs));

  add(contract(Owner::HostOs, Op::FsReadAll, "zeno_stage0_fs_read_all",
               v(Type::I32), {v(Type::Bytes), p(Type::HostBuffer)},
               allocating, hostOs));
  add(contract(Owner::HostOs, Op::FsWriteAll, "zeno_stage0_fs_write_all",
               v(Type::I32), {v(Type::Bytes), v(Type::Bytes)}, pure,
               hostOs));
  add(contract(Owner::HostOs, Op::FsWriteAtomic,
               "zeno_stage0_fs_write_atomic", v(Type::I32),
               {v(Type::Bytes), v(Type::Bytes)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::FsCreateDirAll,
               "zeno_stage0_fs_create_dir_all", v(Type::I32),
               {v(Type::Bytes)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::FsRemoveFile,
               "zeno_stage0_fs_remove_file", v(Type::I32), {v(Type::Bytes)},
               pure, hostOs));
  add(contract(Owner::HostOs, Op::FsRemoveDirAll,
               "zeno_stage0_fs_remove_dir_all", v(Type::I32),
               {v(Type::Bytes)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::FsRename, "zeno_stage0_fs_rename",
               v(Type::I32), {v(Type::Bytes), v(Type::Bytes)}, pure,
               hostOs));
  add(contract(Owner::HostOs, Op::FsExists, "zeno_stage0_fs_exists",
               v(Type::I32), {v(Type::Bytes), p(Type::I32)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::FsMetadata, "zeno_stage0_fs_metadata",
               v(Type::I32), {v(Type::Bytes), p(Type::FileMetadata)}, pure,
               hostOs));
  add(contract(Owner::HostOs, Op::FsCanonicalize,
               "zeno_stage0_fs_canonicalize", v(Type::I32),
               {v(Type::Bytes), p(Type::HostBuffer)}, allocating, hostOs));
  add(contract(Owner::HostOs, Op::FsReadDir, "zeno_stage0_fs_read_dir",
               v(Type::I32), {v(Type::Bytes), p(Type::DirList)}, allocating,
               hostOs));
  add(contract(Owner::HostOs, Op::FsDirListFree,
               "zeno_stage0_fs_dir_list_free", v(Type::Void),
               {p(Type::DirList)}, pure, hostOs));

  add(contract(Owner::HostOs, Op::EnvInit, "zeno_stage0_env_init",
               v(Type::Void),
               {v(Type::I32), pointer(Type::CChar, true, 2)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::EnvArgc, "zeno_stage0_env_argc",
               v(Type::USize), {}, pure, hostOs));
  add(contract(Owner::HostOs, Op::EnvArgvAt, "zeno_stage0_env_argv_at",
               v(Type::I32), {v(Type::USize), p(Type::Bytes)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::EnvGetVar, "zeno_stage0_env_get_var",
               v(Type::I32),
               {v(Type::Bytes), p(Type::HostBuffer), p(Type::I32)},
               allocating, hostOs));
  add(contract(Owner::HostOs, Op::EnvCurrentDir,
               "zeno_stage0_env_current_dir", v(Type::I32),
               {p(Type::HostBuffer)}, allocating, hostOs));

  add(contract(Owner::HostOs, Op::ProcExit, "zeno_stage0_proc_exit",
               v(Type::Void), {v(Type::I32)}, pure, hostOs, hostedOnly(),
               true));
  add(contract(Owner::HostOs, Op::ProcRun, "zeno_stage0_proc_run",
               v(Type::I32),
               {cp(Type::ProcCommand), p(Type::ProcResult)}, allocating,
               hostOs));
  add(contract(Owner::HostOs, Op::ProcResultFree,
               "zeno_stage0_proc_result_free", v(Type::Void),
               {p(Type::ProcResult)}, pure, hostOs));

  add(contract(Owner::HostOs, Op::TimeMonotonicNanos,
               "zeno_stage0_time_monotonic_nanos", v(Type::I32),
               {p(Type::U64)}, pure, hostOs));
  add(contract(Owner::HostOs, Op::TimeWallUnixSecs,
               "zeno_stage0_time_wall_unix_secs", v(Type::I32),
               {p(Type::U64)}, pure, hostOs));

  return out;
}

RuntimeSymbolRegistry::RuntimeSymbolRegistry(
    std::vector<RuntimeSymbolContract> contracts)
    : contracts_(std::move(contracts)) {
  for (auto &item : contracts_)
    normalizeContract(item);
  std::sort(contracts_.begin(), contracts_.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.semanticId, left.symbol) <
                     std::tie(right.semanticId, right.symbol);
            });

  for (const auto &item : contracts_) {
    const std::string subject = semanticIdSpelling(item.semanticId);
    if (item.symbol.empty() || item.profiles.empty() ||
        !validSemanticId(item.semanticId) ||
        std::any_of(item.profiles.begin(), item.profiles.end(),
                    [](RuntimeProfile profile) { return !validProfile(profile); }) ||
        std::any_of(item.runtimeNeeds.begin(), item.runtimeNeeds.end(),
                    [](RuntimeNeed need) { return !validNeed(need); }) ||
        invalidType(item.abi.result, true) ||
        std::any_of(item.abi.parameters.begin(), item.abi.parameters.end(),
                    [](const auto &type) { return invalidType(type, false); })) {
      diagnostics_.push_back(diagnostic(
          RuntimeRegistryDiagnosticCode::InvalidContract, subject,
          "invalid runtime ABI contract for " + subject));
    }
  }

  for (std::size_t left = 0; left < contracts_.size(); ++left) {
    for (std::size_t right = left + 1; right < contracts_.size(); ++right) {
      const auto &a = contracts_[left];
      const auto &b = contracts_[right];
      if (a.semanticId == b.semanticId) {
        diagnostics_.push_back(diagnostic(
            RuntimeRegistryDiagnosticCode::DuplicateSemanticId,
            semanticIdSpelling(a.semanticId),
            "duplicate runtime semantic id " +
                semanticIdSpelling(a.semanticId)));
      }
      if (a.symbol != b.symbol)
        continue;
      const auto code = a.abi == b.abi
                            ? RuntimeRegistryDiagnosticCode::DuplicateSymbol
                            : RuntimeRegistryDiagnosticCode::AbiConflict;
      diagnostics_.push_back(diagnostic(
          code, a.symbol,
          code == RuntimeRegistryDiagnosticCode::AbiConflict
              ? "conflicting ABI contracts for runtime symbol " + a.symbol
              : "duplicate runtime symbol " + a.symbol));
    }
  }

  std::sort(diagnostics_.begin(), diagnostics_.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.subject, left.code, left.message) <
                     std::tie(right.subject, right.code, right.message);
            });
  diagnostics_.erase(
      std::unique(diagnostics_.begin(), diagnostics_.end()),
      diagnostics_.end());
}

RuntimeSymbolLookup RuntimeSymbolRegistry::lookup(
    RuntimeSemanticId semanticId, RuntimeProfile profile) const {
  if (!accepted())
    return {nullptr, diagnostics_};
  if (!validProfile(profile)) {
    const std::string subject = profileSpelling(profile);
    return {nullptr,
            {diagnostic(RuntimeRegistryDiagnosticCode::UnknownProfile,
                        subject, "unknown runtime profile " + subject)}};
  }
  const auto found = std::lower_bound(
      contracts_.begin(), contracts_.end(), semanticId,
      [](const auto &item, RuntimeSemanticId id) {
        return item.semanticId < id;
      });
  if (found == contracts_.end() || found->semanticId != semanticId) {
    const std::string subject = semanticIdSpelling(semanticId);
    return {nullptr,
            {diagnostic(RuntimeRegistryDiagnosticCode::UnknownSemanticId,
                        subject, "unknown runtime semantic id " + subject)}};
  }
  if (!containsProfile(*found, profile)) {
    const std::string subject = semanticIdSpelling(semanticId);
    return {nullptr,
            {diagnostic(RuntimeRegistryDiagnosticCode::ProfileUnavailable,
                        subject, subject + " is unavailable in profile " +
                                     profileSpelling(profile))}};
  }
  return {&*found, {}};
}

RuntimeSymbolLookup
RuntimeSymbolRegistry::lookupSymbol(std::string_view symbol,
                                    RuntimeProfile profile) const {
  if (!accepted())
    return {nullptr, diagnostics_};
  if (!validProfile(profile)) {
    const std::string subject = profileSpelling(profile);
    return {nullptr,
            {diagnostic(RuntimeRegistryDiagnosticCode::UnknownProfile,
                        subject, "unknown runtime profile " + subject)}};
  }
  const auto found = std::find_if(
      contracts_.begin(), contracts_.end(),
      [&](const auto &item) { return item.symbol == symbol; });
  if (found == contracts_.end()) {
    return {nullptr,
            {diagnostic(RuntimeRegistryDiagnosticCode::UnknownSymbol,
                        std::string(symbol),
                        "unknown runtime symbol " + std::string(symbol))}};
  }
  if (!containsProfile(*found, profile)) {
    return {nullptr,
            {diagnostic(RuntimeRegistryDiagnosticCode::ProfileUnavailable,
                        found->symbol,
                        found->symbol + " is unavailable in profile " +
                                            profileSpelling(profile))}};
  }
  return {&*found, {}};
}

RuntimeSymbolRegistry createDefaultRuntimeSymbolRegistry() {
  return RuntimeSymbolRegistry(defaultRuntimeSymbolContracts());
}

} // namespace zeno::stage0::runtime
