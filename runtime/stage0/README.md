# Zeno stage0 runtime

This directory contains the first real C++20 runtime shims used by generated
stage0 code. The public boundary is a versioned C ABI. It deliberately exposes
no C++ standard-library type, exception, RTTI object, owning string, or hidden
allocation.

## ABI v1

Include `zeno_stage0_runtime.h`. The ABI version is
`ZENO_STAGE0_RUNTIME_ABI_VERSION == 1`.

The following entry points form the allocation, failure and thread boundary.

| Runtime need | Stable symbol |
| --- | --- |
| hosted allocation | `zeno_stage0_allocator_allocate` |
| hosted deallocation | `zeno_stage0_allocator_deallocate` |
| hosted reallocation | `zeno_stage0_allocator_reallocate` |
| abort panic strategy | `zeno_stage0_panic_abort` |
| trap panic strategy | `zeno_stage0_panic_trap` |
| abort OOM strategy | `zeno_stage0_oom_abort` |
| trap OOM strategy | `zeno_stage0_oom_trap` |
| hosted thread spawn | `zeno_stage0_thread_spawn` |
| hosted thread join | `zeno_stage0_thread_join` |
| hosted thread detach | `zeno_stage0_thread_detach` |

`collections.h` adds ABI v1 entry points for byte-level owning Vec and
String storage, open-addressed Map/Set storage, and Box storage. These shims
use one allocation per collection buffer/table, accept explicit allocator
callbacks, and return `ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY` from recoverable
reserve operations instead of invoking the OOM policy.

`host_os.h` freezes the hosted OS C ABI (`ZENO_STAGE0_HOST_OS_ABI_VERSION == 1`)
for synchronous console/file IO (`zeno_stage0_io_*`), filesystem operations
(`zeno_stage0_fs_*`), process argv/environment (`zeno_stage0_env_*`), child
process execution (`zeno_stage0_proc_*`), and monotonic/wall clocks
(`zeno_stage0_time_*`). Owned byte results use `zeno_stage0_host_buffer` and
are freed with `zeno_stage0_host_buffer_free`. All stage0 C++ shims are
transitional bootstrap scaffolds and are scheduled for retirement in Milestone
M5 once `lib/zeno` implements the runtime directly in pure Zeno against OS C
libraries.

`zeno_stage0_bytes`, `zeno_stage0_source_location`,
`zeno_stage0_panic_info`, and `zeno_stage0_oom_info` are borrowed POD views.
They never allocate and are only valid for the duration of the failure entry
call. Generated code should set `abi_version`, zero `reserved`, and point the
byte views at static data or caller-owned live storage. Byte views are
length-delimited UTF-8 and need not be nul terminated.

### Allocator contract

The hosted allocator is backed by `malloc`/`free` and supports any nonzero
power-of-two alignment, including over-aligned allocations. A zero-size
allocation returns a freeable non-null token when storage is available.
Invalid layout, arithmetic overflow, and allocation failure return null.

`reallocate` preserves `min(old_size, new_size)` bytes and preserves the old
allocation when it returns null. Reallocating to size zero frees the old block
and returns null. The old size/alignment passed to reallocate and the
size/alignment passed to deallocate must describe the original request. A null
pointer passed to deallocate is a no-op.

The low-level null result is the recoverable `Allocator.allocate` boundary.
Lowering for ordinary owning constructors should branch on null and call the
selected `zeno_stage0_oom_*` entry.

### Failure contract

Abort entries write a bounded, allocation-free diagnostic directly to stderr
and then call `abort()`. Trap entries ignore diagnostics and execute the
compiler trap intrinsic; `failure_trap.cpp` has no hosted-library dependency
and is independently compilable with freestanding, no-exception flags. All
four entries are non-returning and must be MIR/LLVM terminators.

### Thread contract

The thread handle is opaque and owns exactly one join permission. Spawn invokes
the callback at most once. A successful join or detach consumes and destroys
the handle. On failure the handle remains owned by the caller, except spawn
failure always leaves `out_thread` null. The numeric
`zeno_stage0_thread_status` values are part of ABI v1. No C++ exception crosses
the C ABI.

The callback and context are borrowed by the new thread. Generated Zeno glue
must move a heap-owned closure environment into the context, invoke and destroy
it in the callback, and arrange result transfer separately before join.

## Standalone smoke test

Run the standalone checks from the repository root.

```sh
sh runtime/stage0/tests/run_smoke.sh
```

The script uses `${CXX:-clang++}`, builds only under a temporary directory,
checks the stable symbols with `nm`, compiles the trap backend with
`-ffreestanding -fno-exceptions -fno-rtti`, and runs allocator, thread, abort,
and trap tests. It leaves no build product in the repository.

## CMake and LLVM integration

The top-level build now produces `zeno-stage0-runtime-hosted` and
`zeno-stage0-runtime-freestanding` static libraries and runs the hosted smoke
tests for allocator/failure/thread and collections through CTest. The hosted
archive contains the collection storage implementation. The freestanding
target contains only the trap backend and is compiled with freestanding,
no-exception, and no-RTTI flags.

Driver integration selects runtime objects by recorded runtime need.

- select only the reachable panic and OOM entries for the profile.
  Freestanding can link only `failure_trap.cpp`;
- add `allocator.cpp` only for `runtimeNeeds=allocator` on hosted profiles;
- add `thread.cpp` only for `runtimeNeeds=thread`, then link
  `Threads::Threads` (or the platform equivalent of `-pthread`);
- add `failure_abort.cpp` only for hosted abort strategy.

LLVM lowering should declare the names in the table verbatim with external C
linkage and the target's C ABI. On the initial 64-bit targets, `size_t` lowers
to `i64`, pointers lower to `ptr`, status lowers to `i32`, and all nested POD
field order must match the header. Calls to panic/OOM entries must carry
`noreturn` and end in `unreachable`; allocator calls must be null checked; no
`nounwind` assumption should be inferred for arbitrary generated callbacks.
Direct undefined references from generated objects are sufficient to extract
the required objects from a static archive, so whole-archive linking is not
required.
