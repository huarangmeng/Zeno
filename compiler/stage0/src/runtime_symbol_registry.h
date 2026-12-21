#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::runtime {

enum class RuntimeProfile : std::uint8_t {
  Hosted,
  Freestanding,
  Kernel,
  Embedded,
};

enum class RuntimeNeed : std::uint8_t {
  Panic,
  Oom,
  Allocator,
  Collections,
  Thread,
  Sync,
  Task,
  HostOs,
};

enum class RuntimeSemanticOwner : std::uint8_t {
  Panic,
  Oom,
  Allocator,
  Vec,
  String,
  Map,
  Set,
  Box,
  Thread,
  Mutex,
  AtomicU64,
  Task,
  HostOs,
};

enum class RuntimeSemanticOperation : std::uint8_t {
  Abort,
  Trap,
  Allocate,
  Deallocate,
  Reallocate,
  DefaultAllocator,
  Init,
  InitDefault,
  Reserve,
  TryReserve,
  Push,
  CloneBytes,
  Drop,
  Lookup,
  Insert,
  Remove,
  Spawn,
  Join,
  JoinTimeout,
  Detach,
  Create,
  Destroy,
  Lock,
  TryLock,
  Unlock,
  AtomicInit,
  AtomicLoad,
  AtomicStore,
  AtomicExchange,
  AtomicCompareExchange,
  AtomicFetchAdd,
  AtomicFetchSub,
  Cancel,
  CancelRequested,
  CancellationPoint,
  InitCopy,
  InitCopyDefault,
  HostBufferFree,
  IoWriteStdout,
  IoWriteStderr,
  IoFileOpen,
  IoFileCreate,
  IoFileRead,
  IoFileWrite,
  IoFileFlush,
  IoFileClose,
  FsReadAll,
  FsWriteAll,
  FsWriteAtomic,
  FsCreateDirAll,
  FsRemoveFile,
  FsRemoveDirAll,
  FsRename,
  FsExists,
  FsMetadata,
  FsCanonicalize,
  FsReadDir,
  FsDirListFree,
  EnvInit,
  EnvArgc,
  EnvArgvAt,
  EnvGetVar,
  EnvCurrentDir,
  ProcExit,
  ProcRun,
  ProcResultFree,
  TimeMonotonicNanos,
  TimeWallUnixSecs,
};

struct RuntimeSemanticId {
  RuntimeSemanticOwner owner = RuntimeSemanticOwner::Panic;
  RuntimeSemanticOperation operation = RuntimeSemanticOperation::Abort;

  auto operator<=>(const RuntimeSemanticId &) const = default;
};

enum class RuntimeCType : std::uint8_t {
  Void,
  U8,
  I32,
  U32,
  U64,
  USize,
  OpaqueVoid,
  PanicInfo,
  OomInfo,
  Thread,
  ThreadEntry,
  CollectionAllocator,
  Vec,
  StringBuffer,
  HashMap,
  HashSet,
  Box,
  HashFunction,
  KeyEqualFunction,
  Task,
  TaskEntry,
  TaskResult,
  Mutex,
  AtomicU64,
  Bytes,
  HostBuffer,
  File,
  FileMetadata,
  DirEntry,
  DirList,
  ProcEnvEntry,
  ProcCommand,
  ProcResult,
  CChar,
};

// `pointerDepth` preserves the C shape even though every pointer lowers to
// LLVM `ptr`. Function-pointer typedefs use depth zero and also lower to ptr.
struct RuntimeAbiType {
  RuntimeCType type = RuntimeCType::Void;
  std::uint8_t pointerDepth = 0;
  bool pointeeConst = false;

  auto operator<=>(const RuntimeAbiType &) const = default;
};

struct RuntimeFunctionAbi {
  RuntimeAbiType result;
  std::vector<RuntimeAbiType> parameters;
  bool noReturn = false;
  bool noUnwind = true;

  auto operator<=>(const RuntimeFunctionAbi &) const = default;
};

struct RuntimeEffects {
  bool mayPanic = false;
  bool mayAllocate = false;

  auto operator<=>(const RuntimeEffects &) const = default;
};

struct RuntimeSymbolContract {
  RuntimeSemanticId semanticId;
  std::string symbol;
  RuntimeFunctionAbi abi;
  RuntimeEffects effects;
  std::vector<RuntimeNeed> runtimeNeeds;
  std::vector<RuntimeProfile> profiles;

  auto operator<=>(const RuntimeSymbolContract &) const = default;
};

enum class RuntimeRegistryDiagnosticCode : std::uint8_t {
  DuplicateSemanticId,
  DuplicateSymbol,
  AbiConflict,
  InvalidContract,
  UnknownSemanticId,
  UnknownSymbol,
  UnknownProfile,
  ProfileUnavailable,
};

struct RuntimeRegistryDiagnostic {
  RuntimeRegistryDiagnosticCode code =
      RuntimeRegistryDiagnosticCode::InvalidContract;
  std::string subject;
  std::string message;

  auto operator<=>(const RuntimeRegistryDiagnostic &) const = default;
};

struct RuntimeSymbolLookup {
  const RuntimeSymbolContract *contract = nullptr;
  std::vector<RuntimeRegistryDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return contract != nullptr && diagnostics.empty();
  }
};

class RuntimeSymbolRegistry {
public:
  explicit RuntimeSymbolRegistry(std::vector<RuntimeSymbolContract> contracts);

  [[nodiscard]] const std::vector<RuntimeSymbolContract> &contracts() const {
    return contracts_;
  }
  [[nodiscard]] const std::vector<RuntimeRegistryDiagnostic> &diagnostics()
      const {
    return diagnostics_;
  }
  [[nodiscard]] bool accepted() const { return diagnostics_.empty(); }

  [[nodiscard]] RuntimeSymbolLookup
  lookup(RuntimeSemanticId semanticId, RuntimeProfile profile) const;
  [[nodiscard]] RuntimeSymbolLookup lookupSymbol(std::string_view symbol,
                                                 RuntimeProfile profile) const;

private:
  std::vector<RuntimeSymbolContract> contracts_;
  std::vector<RuntimeRegistryDiagnostic> diagnostics_;
};

[[nodiscard]] std::vector<RuntimeSymbolContract>
defaultRuntimeSymbolContracts();
[[nodiscard]] RuntimeSymbolRegistry createDefaultRuntimeSymbolRegistry();

[[nodiscard]] std::string cAbiSpelling(const RuntimeAbiType &type);
[[nodiscard]] std::string llvmAbiSpelling(const RuntimeAbiType &type,
                                          std::uint16_t pointerBitWidth = 64);
[[nodiscard]] std::string semanticIdSpelling(RuntimeSemanticId semanticId);
[[nodiscard]] std::string profileSpelling(RuntimeProfile profile);

} // namespace zeno::stage0::runtime
