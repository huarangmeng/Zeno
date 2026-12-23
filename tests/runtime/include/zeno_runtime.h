#ifndef ZENO_RUNTIME_H
#define ZENO_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(ZENO_RUNTIME_RUNTIME_SHARED)
#if defined(ZENO_RUNTIME_RUNTIME_BUILD)
#define ZENO_RUNTIME_API __declspec(dllexport)
#else
#define ZENO_RUNTIME_API __declspec(dllimport)
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define ZENO_RUNTIME_API __attribute__((visibility("default")))
#else
#define ZENO_RUNTIME_API
#endif

#ifdef __cplusplus
#define ZENO_RUNTIME_NOEXCEPT noexcept
#define ZENO_RUNTIME_NORETURN [[noreturn]]
extern "C" {
#else
#define ZENO_RUNTIME_NOEXCEPT
#define ZENO_RUNTIME_NORETURN _Noreturn
#endif

#if defined(__APPLE__)
#define ZENO_RUNTIME_ASM(symbol) __asm__("_" symbol)
#else
#define ZENO_RUNTIME_ASM(symbol) __asm__(symbol)
#endif

#define ZENO_RUNTIME_RUNTIME_ABI_VERSION 1u

typedef struct zeno_runtime_bytes {
  const uint8_t *data;
  size_t length;
} zeno_runtime_bytes;

typedef struct zeno_runtime_source_location {
  zeno_runtime_bytes file;
  zeno_runtime_bytes function;
  uint32_t line;
  uint32_t column;
} zeno_runtime_source_location;

typedef struct zeno_runtime_layout {
  size_t size;
  size_t alignment;
} zeno_runtime_layout;

typedef struct zeno_runtime_panic_info {
  uint32_t abi_version;
  uint32_t reserved;
  zeno_runtime_bytes message;
  zeno_runtime_source_location location;
} zeno_runtime_panic_info;

typedef struct zeno_runtime_oom_info {
  uint32_t abi_version;
  uint32_t reserved;
  zeno_runtime_layout layout;
  zeno_runtime_source_location location;
} zeno_runtime_oom_info;

typedef struct zeno_runtime_stack_frame {
  size_t address;
  zeno_runtime_bytes symbol;
} zeno_runtime_stack_frame;

enum {
  ZENO_RUNTIME_STACK_NONE = 1,
  ZENO_RUNTIME_STACK_ADDRESSES = 2,
  ZENO_RUNTIME_STACK_SYMBOLS = 3,
};

ZENO_RUNTIME_API size_t
zeno_runtime_capture_stack(zeno_runtime_stack_frame *frames, size_t capacity, uint32_t policy)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.captureStack");

ZENO_RUNTIME_API void *zeno_runtime_allocator_allocate(size_t size, size_t alignment)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.allocate");

ZENO_RUNTIME_API void zeno_runtime_allocator_deallocate(void *pointer,
                                                       size_t size,
                                                       size_t alignment)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.deallocate");

ZENO_RUNTIME_API void *zeno_runtime_allocator_reallocate(void *pointer,
                                                       size_t old_size,
                                                       size_t old_alignment,
                                                       size_t new_size,
                                                       size_t new_alignment)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.reallocate");

ZENO_RUNTIME_API void *zeno_runtime_allocator_allocate_pages(size_t size, size_t alignment)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.allocatePages");

ZENO_RUNTIME_API void zeno_runtime_allocator_deallocate_pages(void *pointer)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.deallocatePages");

ZENO_RUNTIME_NORETURN ZENO_RUNTIME_API void
zeno_runtime_panic_abort(const zeno_runtime_panic_info *info)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.abort");

ZENO_RUNTIME_NORETURN ZENO_RUNTIME_API void
zeno_runtime_panic_trap(const zeno_runtime_panic_info *info)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.trap");

ZENO_RUNTIME_NORETURN ZENO_RUNTIME_API void
zeno_runtime_oom_abort(const zeno_runtime_oom_info *info)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.oomAbort");

ZENO_RUNTIME_NORETURN ZENO_RUNTIME_API void
zeno_runtime_oom_trap(const zeno_runtime_oom_info *info)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.panic.oomTrap");

typedef struct zeno_runtime_thread zeno_runtime_thread;

#ifdef __cplusplus
typedef void (*zeno_runtime_thread_entry)(void *context) noexcept;
#else
typedef void (*zeno_runtime_thread_entry)(void *context);
#endif

enum zeno_runtime_thread_status {
  ZENO_RUNTIME_THREAD_OK = 0,
  ZENO_RUNTIME_THREAD_INVALID_ARGUMENT = 1,
  ZENO_RUNTIME_THREAD_RESOURCE_UNAVAILABLE = 2,
  ZENO_RUNTIME_THREAD_NOT_JOINABLE = 3,
  ZENO_RUNTIME_THREAD_SELF_JOIN = 4,
  ZENO_RUNTIME_THREAD_SYSTEM_ERROR = 5
};

ZENO_RUNTIME_API int32_t
zeno_runtime_thread_spawn(zeno_runtime_thread_entry entry,
                         void *context,
                         zeno_runtime_thread **out_thread)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.spawn");

ZENO_RUNTIME_API int32_t
zeno_runtime_thread_join(zeno_runtime_thread *thread) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.join");

ZENO_RUNTIME_API int32_t
zeno_runtime_thread_detach(zeno_runtime_thread *thread) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.detach");

#ifdef __cplusplus
}
#endif

#endif
