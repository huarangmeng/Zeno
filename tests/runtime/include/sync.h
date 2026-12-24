#ifndef ZENO_RUNTIME_SYNC_H
#define ZENO_RUNTIME_SYNC_H

#include "zeno_runtime.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct zeno_runtime_mutex zeno_runtime_mutex;
typedef struct zeno_runtime_condvar zeno_runtime_condvar;
typedef struct zeno_runtime_once zeno_runtime_once;

enum zeno_runtime_sync_status {
  ZENO_RUNTIME_SYNC_OK = 0,
  ZENO_RUNTIME_SYNC_INVALID_ARGUMENT = 1,
  ZENO_RUNTIME_SYNC_RESOURCE_UNAVAILABLE = 2,
  ZENO_RUNTIME_SYNC_BUSY = 3,
  ZENO_RUNTIME_SYNC_TIMEOUT = 4,
  ZENO_RUNTIME_SYNC_NOT_OWNER = 5,
  ZENO_RUNTIME_SYNC_SYSTEM_ERROR = 6,
  ZENO_RUNTIME_SYNC_INVALID_MEMORY_ORDER = 7
};

/*
 * Destroy consumes a handle only when it returns OK. Destruction must not race
 * any operation on the same object. Condvar waits require the calling thread
 * to own mutex; they return with mutex owned, including on timeout. Timeouts
 * use elapsed time and are unaffected by changes to the wall clock. A zero
 * timeout still performs the wait operation, releasing and reacquiring mutex.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_mutex_create(zeno_runtime_mutex **out_mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexCreate");
/* Returns a nonzero identity unique to the lifetime of a live mutex, or zero for NULL. */
ZENO_RUNTIME_API uint64_t
zeno_runtime_mutex_identity(zeno_runtime_mutex *mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexIdentity");
ZENO_RUNTIME_API int32_t
zeno_runtime_mutex_destroy(zeno_runtime_mutex *mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexDestroy");
ZENO_RUNTIME_API int32_t
zeno_runtime_mutex_lock(zeno_runtime_mutex *mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexLock");
ZENO_RUNTIME_API int32_t
zeno_runtime_mutex_try_lock(zeno_runtime_mutex *mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexTryLock");
ZENO_RUNTIME_API int32_t
zeno_runtime_mutex_unlock(zeno_runtime_mutex *mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.mutexUnlock");

ZENO_RUNTIME_API int32_t
zeno_runtime_condvar_create(zeno_runtime_condvar **out_condvar)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarCreate");
ZENO_RUNTIME_API int32_t
zeno_runtime_condvar_destroy(zeno_runtime_condvar *condvar)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarDestroy");
ZENO_RUNTIME_API int32_t
zeno_runtime_condvar_wait(zeno_runtime_condvar *condvar,
                         zeno_runtime_mutex *mutex) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarWait");
ZENO_RUNTIME_API int32_t
zeno_runtime_condvar_wait_timeout(zeno_runtime_condvar *condvar,
                                 zeno_runtime_mutex *mutex,
                                 uint64_t timeout_milliseconds)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarWaitTimeout");
ZENO_RUNTIME_API int32_t
zeno_runtime_condvar_signal(zeno_runtime_condvar *condvar)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarSignal");
ZENO_RUNTIME_API int32_t
zeno_runtime_condvar_broadcast(zeno_runtime_condvar *condvar)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.condvarBroadcast");

#ifdef __cplusplus
typedef void (*zeno_runtime_once_function)(void *context) noexcept;
#else
typedef void (*zeno_runtime_once_function)(void *context);
#endif

ZENO_RUNTIME_API int32_t
zeno_runtime_once_create(zeno_runtime_once **out_once) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceCreate");
ZENO_RUNTIME_API int32_t
zeno_runtime_once_destroy(zeno_runtime_once *once) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceDestroy");
ZENO_RUNTIME_API int32_t
zeno_runtime_once_call(zeno_runtime_once *once,
                      zeno_runtime_once_function function,
                      void *context) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceCall");
ZENO_RUNTIME_API int32_t
zeno_runtime_once_call_no_arg(zeno_runtime_once *once,
                             void (*function)(void)) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.onceCallNoArg");

enum zeno_runtime_memory_order {
  ZENO_RUNTIME_MEMORY_ORDER_RELAXED = 0,
  ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE = 1,
  ZENO_RUNTIME_MEMORY_ORDER_RELEASE = 2,
  ZENO_RUNTIME_MEMORY_ORDER_ACQ_REL = 3,
  ZENO_RUNTIME_MEMORY_ORDER_SEQ_CST = 4
};

typedef struct zeno_runtime_atomic_u64 {
  uint64_t value;
} zeno_runtime_atomic_u64;

ZENO_RUNTIME_API void
zeno_runtime_atomic_u64_init(zeno_runtime_atomic_u64 *atomic,
                            uint64_t value) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Init");
ZENO_RUNTIME_API int32_t
zeno_runtime_atomic_u64_load(const zeno_runtime_atomic_u64 *atomic,
                            int32_t order,
                            uint64_t *out_value) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Load");
ZENO_RUNTIME_API int32_t
zeno_runtime_atomic_u64_store(zeno_runtime_atomic_u64 *atomic,
                             uint64_t value,
                             int32_t order) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Store");
ZENO_RUNTIME_API int32_t
zeno_runtime_atomic_u64_exchange(zeno_runtime_atomic_u64 *atomic,
                                uint64_t value,
                                int32_t order,
                                uint64_t *out_previous) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64Exchange");
ZENO_RUNTIME_API int32_t
zeno_runtime_atomic_u64_compare_exchange(zeno_runtime_atomic_u64 *atomic,
                                        uint64_t *expected,
                                        uint64_t desired,
                                        int32_t success_order,
                                        int32_t failure_order,
                                        int32_t *out_exchanged)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64CompareExchange");
ZENO_RUNTIME_API int32_t
zeno_runtime_atomic_u64_fetch_add(zeno_runtime_atomic_u64 *atomic,
                                 uint64_t value,
                                 int32_t order,
                                 uint64_t *out_previous) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64FetchAdd");
ZENO_RUNTIME_API int32_t
zeno_runtime_atomic_u64_fetch_sub(zeno_runtime_atomic_u64 *atomic,
                                 uint64_t value,
                                 int32_t order,
                                 uint64_t *out_previous) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.atomicU64FetchSub");

#ifdef __cplusplus
}
#endif

#endif
