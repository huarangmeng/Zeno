#ifndef ZENO_RUNTIME_TASK_H
#define ZENO_RUNTIME_TASK_H

#include "zeno_runtime.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct zeno_runtime_task zeno_runtime_task;

#ifdef __cplusplus
typedef int32_t (*zeno_runtime_task_entry)(void *context) noexcept;
#else
typedef int32_t (*zeno_runtime_task_entry)(void *context);
#endif

enum zeno_runtime_task_status {
  ZENO_RUNTIME_TASK_OK = 0,
  ZENO_RUNTIME_TASK_INVALID_ARGUMENT = 1,
  ZENO_RUNTIME_TASK_RESOURCE_UNAVAILABLE = 2,
  ZENO_RUNTIME_TASK_TIMEOUT = 3,
  ZENO_RUNTIME_TASK_NOT_JOINABLE = 4,
  ZENO_RUNTIME_TASK_SELF_JOIN = 5,
  ZENO_RUNTIME_TASK_SYSTEM_ERROR = 6,
  ZENO_RUNTIME_TASK_CANCELLED = 7
};

typedef struct zeno_runtime_task_result {
  int32_t status;
  int32_t value;
} zeno_runtime_task_result;

/*
 * A successful spawn returns one owning handle. A failed spawn does not invoke
 * entry, and the caller may dispose of context immediately. A successful join or detach
 * consumes that handle. Timeout and error returns do not consume it. Cancel is
 * cooperative and idempotent; it never consumes the handle. The task storage
 * remains alive after detach until its entry function returns.
 *
 * The entry must return normally. Cancellation queries and self-join detection
 * apply while the entry is running. Control operations on the same handle
 * must not be called concurrently.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_task_spawn(zeno_runtime_task_entry entry,
                       void *context,
                       zeno_runtime_task **out_task) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.spawn");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_join(zeno_runtime_task *task,
                      zeno_runtime_task_result *out_result)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.join");

/* The timeout measures elapsed time, independent of wall-clock changes.
 * Zero polls for completion without reading the clock or waiting for the task.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_task_join_timeout(zeno_runtime_task *task,
                              uint64_t timeout_milliseconds,
                              zeno_runtime_task_result *out_result)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.joinTimeout");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_cancel(zeno_runtime_task *task) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancel");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_detach(zeno_runtime_task *task) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.detach");

/* These functions describe the task executing on the calling thread. */
ZENO_RUNTIME_API int32_t
zeno_runtime_task_cancel_requested(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancelRequested");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_cancellation_point(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancellationPoint");


/* Global cooperative wake generation used by the async task runtime. */
ZENO_RUNTIME_API void
zeno_runtime_task_wake(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.wake");

ZENO_RUNTIME_API uint64_t
zeno_runtime_task_generation(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.generation");

ZENO_RUNTIME_API uint64_t
zeno_runtime_task_wait_generation(uint64_t seen)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.waitGeneration");

/* Cancellation tokens identify cooperative tasks driven by user-level futures. */
ZENO_RUNTIME_API uint64_t
zeno_runtime_task_cancel_token_create(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancelTokenCreate");

ZENO_RUNTIME_API void
zeno_runtime_task_cancel_token_request(uint64_t token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancelTokenRequest");

ZENO_RUNTIME_API void
zeno_runtime_task_cancel_token_enter(uint64_t token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancelTokenEnter");

ZENO_RUNTIME_API void
zeno_runtime_task_cancel_token_destroy(uint64_t token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancelTokenDestroy");

#ifdef __cplusplus
}
#endif

#endif
