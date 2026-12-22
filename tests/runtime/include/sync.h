#ifndef ZENO_STAGE0_SYNC_H
#define ZENO_STAGE0_SYNC_H

#include "zeno_stage0_runtime.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct zeno_stage0_mutex zeno_stage0_mutex;
typedef struct zeno_stage0_condvar zeno_stage0_condvar;
typedef struct zeno_stage0_once zeno_stage0_once;

enum zeno_stage0_sync_status {
  ZENO_STAGE0_SYNC_OK = 0,
  ZENO_STAGE0_SYNC_INVALID_ARGUMENT = 1,
  ZENO_STAGE0_SYNC_RESOURCE_UNAVAILABLE = 2,
  ZENO_STAGE0_SYNC_BUSY = 3,
  ZENO_STAGE0_SYNC_TIMEOUT = 4,
  ZENO_STAGE0_SYNC_NOT_OWNER = 5,
  ZENO_STAGE0_SYNC_SYSTEM_ERROR = 6,
  ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER = 7
};

/*
 * Destroy consumes a handle only when it returns OK. Destruction must not race
 * any operation on the same object. Condvar waits require the calling thread
 * to own mutex; they return with mutex owned, including on timeout.
 */
ZENO_STAGE0_API int32_t
zeno_stage0_mutex_create(zeno_stage0_mutex **out_mutex) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexCreate");
ZENO_STAGE0_API int32_t
zeno_stage0_mutex_destroy(zeno_stage0_mutex *mutex) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexDestroy");
ZENO_STAGE0_API int32_t
zeno_stage0_mutex_lock(zeno_stage0_mutex *mutex) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexLock");
ZENO_STAGE0_API int32_t
zeno_stage0_mutex_try_lock(zeno_stage0_mutex *mutex) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexTryLock");
ZENO_STAGE0_API int32_t
zeno_stage0_mutex_unlock(zeno_stage0_mutex *mutex) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexUnlock");

ZENO_STAGE0_API int32_t
zeno_stage0_condvar_create(zeno_stage0_condvar **out_condvar)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarCreate");
ZENO_STAGE0_API int32_t
zeno_stage0_condvar_destroy(zeno_stage0_condvar *condvar)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarDestroy");
ZENO_STAGE0_API int32_t
zeno_stage0_condvar_wait(zeno_stage0_condvar *condvar,
                         zeno_stage0_mutex *mutex) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarWait");
ZENO_STAGE0_API int32_t
zeno_stage0_condvar_wait_timeout(zeno_stage0_condvar *condvar,
                                 zeno_stage0_mutex *mutex,
                                 uint64_t timeout_milliseconds)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarWaitTimeout");
ZENO_STAGE0_API int32_t
zeno_stage0_condvar_signal(zeno_stage0_condvar *condvar)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarSignal");
ZENO_STAGE0_API int32_t
zeno_stage0_condvar_broadcast(zeno_stage0_condvar *condvar)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarBroadcast");

#ifdef __cplusplus
typedef void (*zeno_stage0_once_function)(void *context) noexcept;
#else
typedef void (*zeno_stage0_once_function)(void *context);
#endif

ZENO_STAGE0_API int32_t
zeno_stage0_once_create(zeno_stage0_once **out_once) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceCreate");
ZENO_STAGE0_API int32_t
zeno_stage0_once_destroy(zeno_stage0_once *once) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceDestroy");
ZENO_STAGE0_API int32_t
zeno_stage0_once_call(zeno_stage0_once *once,
                      zeno_stage0_once_function function,
                      void *context) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceCall");

enum zeno_stage0_memory_order {
  ZENO_STAGE0_MEMORY_ORDER_RELAXED = 0,
  ZENO_STAGE0_MEMORY_ORDER_ACQUIRE = 1,
  ZENO_STAGE0_MEMORY_ORDER_RELEASE = 2,
  ZENO_STAGE0_MEMORY_ORDER_ACQ_REL = 3,
  ZENO_STAGE0_MEMORY_ORDER_SEQ_CST = 4
};

typedef struct zeno_stage0_atomic_u64 {
  uint64_t value;
} zeno_stage0_atomic_u64;

ZENO_STAGE0_API void
zeno_stage0_atomic_u64_init(zeno_stage0_atomic_u64 *atomic,
                            uint64_t value) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Init");
ZENO_STAGE0_API int32_t
zeno_stage0_atomic_u64_load(const zeno_stage0_atomic_u64 *atomic,
                            int32_t order,
                            uint64_t *out_value) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Load");
ZENO_STAGE0_API int32_t
zeno_stage0_atomic_u64_store(zeno_stage0_atomic_u64 *atomic,
                             uint64_t value,
                             int32_t order) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Store");
ZENO_STAGE0_API int32_t
zeno_stage0_atomic_u64_exchange(zeno_stage0_atomic_u64 *atomic,
                                uint64_t value,
                                int32_t order,
                                uint64_t *out_previous) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Exchange");
ZENO_STAGE0_API int32_t
zeno_stage0_atomic_u64_compare_exchange(zeno_stage0_atomic_u64 *atomic,
                                        uint64_t *expected,
                                        uint64_t desired,
                                        int32_t success_order,
                                        int32_t failure_order,
                                        int32_t *out_exchanged)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64CompareExchange");
ZENO_STAGE0_API int32_t
zeno_stage0_atomic_u64_fetch_add(zeno_stage0_atomic_u64 *atomic,
                                 uint64_t value,
                                 int32_t order,
                                 uint64_t *out_previous) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64FetchAdd");
ZENO_STAGE0_API int32_t
zeno_stage0_atomic_u64_fetch_sub(zeno_stage0_atomic_u64 *atomic,
                                 uint64_t value,
                                 int32_t order,
                                 uint64_t *out_previous) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64FetchSub");

#ifdef __cplusplus
}
#endif

#endif
