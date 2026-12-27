#ifndef ZENO_RUNTIME_TASK_H
#define ZENO_RUNTIME_TASK_H

#include "zeno_runtime.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct zeno_runtime_task_scheduler zeno_runtime_task_scheduler;
typedef struct zeno_runtime_task zeno_runtime_task;

#ifdef __cplusplus
typedef int32_t (*zeno_runtime_task_entry)(void *context) noexcept;
#else
typedef int32_t (*zeno_runtime_task_entry)(void *context);
#endif

/*
 * A task entry returns non-zero once it has completed. Returning zero leaves
 * the task suspended in the scheduler until wake or cancel re-enqueues it.
 * The scheduler owns one run reference per spawned task; the caller owns one
 * handle reference released with zeno_runtime_task_release.
 */
ZENO_RUNTIME_API zeno_runtime_task_scheduler *
zeno_runtime_task_scheduler_create(size_t async_workers, size_t blocking_workers)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.runtimeCreate");

ZENO_RUNTIME_API zeno_runtime_task_scheduler *
zeno_runtime_task_scheduler_create_with_config(size_t async_workers,
                                               size_t blocking_workers,
                                               size_t io_reactors)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.runtimeCreateWithConfig");

ZENO_RUNTIME_API zeno_runtime_task_scheduler *
zeno_runtime_task_scheduler_create_single_thread(size_t blocking_workers)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.runtimeCreateSingleThread");

ZENO_RUNTIME_API void
zeno_runtime_task_scheduler_release(zeno_runtime_task_scheduler *scheduler)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.runtimeRelease");

ZENO_RUNTIME_API zeno_runtime_task *
zeno_runtime_task_spawn(zeno_runtime_task_scheduler *scheduler,
                       zeno_runtime_task_entry entry,
                       void *context)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.spawn");

ZENO_RUNTIME_API zeno_runtime_task *
zeno_runtime_task_spawn_blocking(zeno_runtime_task_scheduler *scheduler,
                                zeno_runtime_task_entry entry,
                                void *context)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.spawnBlocking");

/* Creates an async task and polls it once on the calling thread. */
ZENO_RUNTIME_API zeno_runtime_task *
zeno_runtime_task_spawn_local(zeno_runtime_task_scheduler *scheduler,
                              zeno_runtime_task_entry entry,
                              void *context)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.spawnLocal");

/* Returns the scheduler owning the calling task, or null outside a task. */
ZENO_RUNTIME_API void *
zeno_runtime_task_current_scheduler(void) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.currentScheduler");

/* Wakes the task identified by a generation-checked waker token. */
ZENO_RUNTIME_API void
zeno_runtime_task_wake(uint64_t token) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.wake");

/* Returns 0 when cancellation was requested, 1 when already completed or invalid. */
ZENO_RUNTIME_API int32_t
zeno_runtime_task_cancel(zeno_runtime_task *task) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.cancel");

/* Blocks until the task completes; returns 0 on success and 1 on invalid input. */
ZENO_RUNTIME_API int32_t
zeno_runtime_task_wait(zeno_runtime_task *task) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.wait");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_is_completed(zeno_runtime_task *task) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.isCompleted");

/* Registers a generation-checked waker token to wake on completion; returns 0 if registered. */
ZENO_RUNTIME_API int32_t
zeno_runtime_task_register_waiter(zeno_runtime_task *task, uint64_t waiter_id)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.registerWaiter");

ZENO_RUNTIME_API void
zeno_runtime_task_release(zeno_runtime_task *task) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.release");

/* Returns the generation-checked waker token of the current task, or 0. */
ZENO_RUNTIME_API uint64_t
zeno_runtime_task_current_task(void) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.currentTask");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_current_cancelled(void) ZENO_RUNTIME_NOEXCEPT
    ZENO_RUNTIME_ASM("runtime.task.currentCancelled");

typedef struct zeno_runtime_timer zeno_runtime_timer;

ZENO_RUNTIME_API zeno_runtime_timer *
zeno_runtime_task_timer_create_on(zeno_runtime_task_scheduler *scheduler,
                                  uint64_t delay_nanos,
                                  uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.timerCreateOn");

ZENO_RUNTIME_API zeno_runtime_timer *
zeno_runtime_task_timer_create(uint64_t delay_nanos, uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.timerCreate");

ZENO_RUNTIME_API int32_t
zeno_runtime_task_timer_poll(zeno_runtime_timer *timer, uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.timerPoll");

ZENO_RUNTIME_API void
zeno_runtime_task_timer_cancel(zeno_runtime_timer *timer)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.timerCancel");

ZENO_RUNTIME_API void
zeno_runtime_task_timer_release(zeno_runtime_timer *timer)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.task.timerRelease");

#ifdef __cplusplus
}
#endif

#endif
