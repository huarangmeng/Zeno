#ifndef ZENO_STAGE0_TASK_H
#define ZENO_STAGE0_TASK_H

#include "zeno_stage0_runtime.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct zeno_stage0_task zeno_stage0_task;

#ifdef __cplusplus
typedef int32_t (*zeno_stage0_task_entry)(void *context) noexcept;
#else
typedef int32_t (*zeno_stage0_task_entry)(void *context);
#endif

enum zeno_stage0_task_status {
  ZENO_STAGE0_TASK_OK = 0,
  ZENO_STAGE0_TASK_INVALID_ARGUMENT = 1,
  ZENO_STAGE0_TASK_RESOURCE_UNAVAILABLE = 2,
  ZENO_STAGE0_TASK_TIMEOUT = 3,
  ZENO_STAGE0_TASK_NOT_JOINABLE = 4,
  ZENO_STAGE0_TASK_SELF_JOIN = 5,
  ZENO_STAGE0_TASK_SYSTEM_ERROR = 6,
  ZENO_STAGE0_TASK_CANCELLED = 7
};

typedef struct zeno_stage0_task_result {
  int32_t status;
  int32_t value;
} zeno_stage0_task_result;

/*
 * A successful spawn returns one owning handle. A successful join or detach
 * consumes that handle. Timeout and error returns do not consume it. Cancel is
 * cooperative and idempotent; it never consumes the handle. The task storage
 * remains alive after detach until its entry function returns.
 *
 * Control operations on the same handle must not be called concurrently.
 */
ZENO_STAGE0_API int32_t
zeno_stage0_task_spawn(zeno_stage0_task_entry entry,
                       void *context,
                       zeno_stage0_task **out_task) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.spawn");

ZENO_STAGE0_API int32_t
zeno_stage0_task_join(zeno_stage0_task *task,
                      zeno_stage0_task_result *out_result)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.join");

ZENO_STAGE0_API int32_t
zeno_stage0_task_join_timeout(zeno_stage0_task *task,
                              uint64_t timeout_milliseconds,
                              zeno_stage0_task_result *out_result)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.joinTimeout");

ZENO_STAGE0_API int32_t
zeno_stage0_task_cancel(zeno_stage0_task *task) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancel");

ZENO_STAGE0_API int32_t
zeno_stage0_task_detach(zeno_stage0_task *task) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.detach");

/* These functions describe the task executing on the calling thread. */
ZENO_STAGE0_API int32_t
zeno_stage0_task_cancel_requested(void) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancelRequested");

ZENO_STAGE0_API int32_t
zeno_stage0_task_cancellation_point(void) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.cancellationPoint");

#ifdef __cplusplus
}
#endif

#endif
