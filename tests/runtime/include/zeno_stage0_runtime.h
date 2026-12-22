#ifndef ZENO_STAGE0_RUNTIME_H
#define ZENO_STAGE0_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(ZENO_STAGE0_RUNTIME_SHARED)
#if defined(ZENO_STAGE0_RUNTIME_BUILD)
#define ZENO_STAGE0_API __declspec(dllexport)
#else
#define ZENO_STAGE0_API __declspec(dllimport)
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define ZENO_STAGE0_API __attribute__((visibility("default")))
#else
#define ZENO_STAGE0_API
#endif

#ifdef __cplusplus
#define ZENO_STAGE0_NOEXCEPT noexcept
#define ZENO_STAGE0_NORETURN [[noreturn]]
extern "C" {
#else
#define ZENO_STAGE0_NOEXCEPT
#define ZENO_STAGE0_NORETURN _Noreturn
#endif

#if defined(__APPLE__)
#define ZENO_RUNTIME_ASM(symbol) __asm__("_" symbol)
#else
#define ZENO_RUNTIME_ASM(symbol) __asm__(symbol)
#endif

#define ZENO_STAGE0_RUNTIME_ABI_VERSION 1u

typedef struct zeno_stage0_bytes {
  const uint8_t *data;
  size_t length;
} zeno_stage0_bytes;

typedef struct zeno_stage0_source_location {
  zeno_stage0_bytes file;
  zeno_stage0_bytes function;
  uint32_t line;
  uint32_t column;
} zeno_stage0_source_location;

typedef struct zeno_stage0_layout {
  size_t size;
  size_t alignment;
} zeno_stage0_layout;

typedef struct zeno_stage0_panic_info {
  uint32_t abi_version;
  uint32_t reserved;
  zeno_stage0_bytes message;
  zeno_stage0_source_location location;
} zeno_stage0_panic_info;

typedef struct zeno_stage0_oom_info {
  uint32_t abi_version;
  uint32_t reserved;
  zeno_stage0_layout layout;
  zeno_stage0_source_location location;
} zeno_stage0_oom_info;

ZENO_STAGE0_API void *zeno_stage0_allocator_allocate(size_t size, size_t alignment)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.allocate");

ZENO_STAGE0_API void zeno_stage0_allocator_deallocate(void *pointer,
                                                       size_t size,
                                                       size_t alignment)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.deallocate");

ZENO_STAGE0_API void *zeno_stage0_allocator_reallocate(void *pointer,
                                                       size_t old_size,
                                                       size_t old_alignment,
                                                       size_t new_size,
                                                       size_t new_alignment)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.reallocate");

ZENO_STAGE0_NORETURN ZENO_STAGE0_API void
zeno_stage0_panic_abort(const zeno_stage0_panic_info *info)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.abort");

ZENO_STAGE0_NORETURN ZENO_STAGE0_API void
zeno_stage0_panic_trap(const zeno_stage0_panic_info *info)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.trap");

ZENO_STAGE0_NORETURN ZENO_STAGE0_API void
zeno_stage0_oom_abort(const zeno_stage0_oom_info *info)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.oomAbort");

ZENO_STAGE0_NORETURN ZENO_STAGE0_API void
zeno_stage0_oom_trap(const zeno_stage0_oom_info *info)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.oomTrap");

typedef struct zeno_stage0_thread zeno_stage0_thread;

#ifdef __cplusplus
typedef void (*zeno_stage0_thread_entry)(void *context) noexcept;
#else
typedef void (*zeno_stage0_thread_entry)(void *context);
#endif

enum zeno_stage0_thread_status {
  ZENO_STAGE0_THREAD_OK = 0,
  ZENO_STAGE0_THREAD_INVALID_ARGUMENT = 1,
  ZENO_STAGE0_THREAD_RESOURCE_UNAVAILABLE = 2,
  ZENO_STAGE0_THREAD_NOT_JOINABLE = 3,
  ZENO_STAGE0_THREAD_SELF_JOIN = 4,
  ZENO_STAGE0_THREAD_SYSTEM_ERROR = 5
};

ZENO_STAGE0_API int32_t
zeno_stage0_thread_spawn(zeno_stage0_thread_entry entry,
                         void *context,
                         zeno_stage0_thread **out_thread)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.spawn");

ZENO_STAGE0_API int32_t
zeno_stage0_thread_join(zeno_stage0_thread *thread) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.join");

ZENO_STAGE0_API int32_t
zeno_stage0_thread_detach(zeno_stage0_thread *thread) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.detach");

#ifdef __cplusplus
}
#endif

#endif
