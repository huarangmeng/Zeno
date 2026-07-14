#include "task.h"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <new>

#include <pthread.h>
#include <time.h>

struct zeno_stage0_task {
  pthread_t thread{};
  pthread_mutex_t mutex{};
  pthread_cond_t completion{};
  std::atomic<uint32_t> references{2};
  std::atomic<bool> cancel_requested{false};
  zeno_stage0_task_entry entry = nullptr;
  void *context = nullptr;
  bool completed = false;
  zeno_stage0_task_result result{ZENO_STAGE0_TASK_OK, 0};
};

namespace {

thread_local zeno_stage0_task *current_task = nullptr;

void releaseTask(zeno_stage0_task *task) noexcept {
  if (task->references.fetch_sub(1, std::memory_order_acq_rel) != 1) {
    return;
  }
  (void)pthread_cond_destroy(&task->completion);
  (void)pthread_mutex_destroy(&task->mutex);
  task->~zeno_stage0_task();
  std::free(task);
}

void *runTask(void *opaque) noexcept {
  auto *task = static_cast<zeno_stage0_task *>(opaque);
  current_task = task;
  const int32_t value = task->entry(task->context);
  current_task = nullptr;

  (void)pthread_mutex_lock(&task->mutex);
  task->result.value = value;
  task->result.status = task->cancel_requested.load(std::memory_order_acquire)
                            ? ZENO_STAGE0_TASK_CANCELLED
                            : ZENO_STAGE0_TASK_OK;
  task->completed = true;
  (void)pthread_cond_broadcast(&task->completion);
  (void)pthread_mutex_unlock(&task->mutex);
  releaseTask(task);
  return nullptr;
}

timespec deadlineAfter(uint64_t milliseconds) noexcept {
  timespec deadline{};
  (void)clock_gettime(CLOCK_REALTIME, &deadline);
  const uint64_t seconds = milliseconds / 1000;
  const uint64_t nanoseconds = (milliseconds % 1000) * 1000000;
  const uint64_t maximum_seconds =
      static_cast<uint64_t>(std::numeric_limits<time_t>::max());
  if (seconds > maximum_seconds - static_cast<uint64_t>(deadline.tv_sec)) {
    deadline.tv_sec = std::numeric_limits<time_t>::max();
    deadline.tv_nsec = 999999999;
    return deadline;
  }
  deadline.tv_sec += static_cast<time_t>(seconds);
  deadline.tv_nsec += static_cast<long>(nanoseconds);
  if (deadline.tv_nsec >= 1000000000L) {
    ++deadline.tv_sec;
    deadline.tv_nsec -= 1000000000L;
  }
  return deadline;
}

int32_t waitForCompletion(zeno_stage0_task *task,
                          const timespec *deadline) noexcept {
  int error = pthread_mutex_lock(&task->mutex);
  if (error != 0) {
    return ZENO_STAGE0_TASK_SYSTEM_ERROR;
  }
  while (!task->completed) {
    error = deadline == nullptr
                ? pthread_cond_wait(&task->completion, &task->mutex)
                : pthread_cond_timedwait(&task->completion, &task->mutex,
                                         deadline);
    if (error == ETIMEDOUT && !task->completed) {
      (void)pthread_mutex_unlock(&task->mutex);
      return ZENO_STAGE0_TASK_TIMEOUT;
    }
    if (error != 0) {
      (void)pthread_mutex_unlock(&task->mutex);
      return ZENO_STAGE0_TASK_SYSTEM_ERROR;
    }
  }
  (void)pthread_mutex_unlock(&task->mutex);
  return ZENO_STAGE0_TASK_OK;
}

int32_t joinCompleted(zeno_stage0_task *task,
                      zeno_stage0_task_result *out_result) noexcept {
  const int error = pthread_join(task->thread, nullptr);
  if (error == EDEADLK) {
    return ZENO_STAGE0_TASK_SELF_JOIN;
  }
  if (error == EINVAL || error == ESRCH) {
    return ZENO_STAGE0_TASK_NOT_JOINABLE;
  }
  if (error != 0) {
    return ZENO_STAGE0_TASK_SYSTEM_ERROR;
  }
  if (out_result != nullptr) {
    *out_result = task->result;
  }
  releaseTask(task);
  return ZENO_STAGE0_TASK_OK;
}

} // namespace

extern "C" int32_t
zeno_stage0_task_spawn(zeno_stage0_task_entry entry,
                       void *context,
                       zeno_stage0_task **out_task) noexcept {
  if (out_task == nullptr) {
    return ZENO_STAGE0_TASK_INVALID_ARGUMENT;
  }
  *out_task = nullptr;
  if (entry == nullptr) {
    return ZENO_STAGE0_TASK_INVALID_ARGUMENT;
  }

  void *storage = std::malloc(sizeof(zeno_stage0_task));
  if (storage == nullptr) {
    return ZENO_STAGE0_TASK_RESOURCE_UNAVAILABLE;
  }
  auto *task = ::new (storage) zeno_stage0_task;
  task->entry = entry;
  task->context = context;

  int error = pthread_mutex_init(&task->mutex, nullptr);
  if (error != 0) {
    task->~zeno_stage0_task();
    std::free(task);
    return error == ENOMEM || error == EAGAIN
               ? ZENO_STAGE0_TASK_RESOURCE_UNAVAILABLE
               : ZENO_STAGE0_TASK_SYSTEM_ERROR;
  }
  error = pthread_cond_init(&task->completion, nullptr);
  if (error != 0) {
    (void)pthread_mutex_destroy(&task->mutex);
    task->~zeno_stage0_task();
    std::free(task);
    return error == ENOMEM || error == EAGAIN
               ? ZENO_STAGE0_TASK_RESOURCE_UNAVAILABLE
               : ZENO_STAGE0_TASK_SYSTEM_ERROR;
  }
  error = pthread_create(&task->thread, nullptr, runTask, task);
  if (error != 0) {
    (void)pthread_cond_destroy(&task->completion);
    (void)pthread_mutex_destroy(&task->mutex);
    task->~zeno_stage0_task();
    std::free(task);
    return error == EAGAIN ? ZENO_STAGE0_TASK_RESOURCE_UNAVAILABLE
                           : ZENO_STAGE0_TASK_SYSTEM_ERROR;
  }
  *out_task = task;
  return ZENO_STAGE0_TASK_OK;
}

extern "C" int32_t
zeno_stage0_task_join(zeno_stage0_task *task,
                      zeno_stage0_task_result *out_result) noexcept {
  if (task == nullptr) {
    return ZENO_STAGE0_TASK_INVALID_ARGUMENT;
  }
  if (pthread_equal(task->thread, pthread_self()) != 0) {
    return ZENO_STAGE0_TASK_SELF_JOIN;
  }
  const int32_t status = waitForCompletion(task, nullptr);
  return status == ZENO_STAGE0_TASK_OK ? joinCompleted(task, out_result)
                                      : status;
}

extern "C" int32_t
zeno_stage0_task_join_timeout(zeno_stage0_task *task,
                              uint64_t timeout_milliseconds,
                              zeno_stage0_task_result *out_result) noexcept {
  if (task == nullptr) {
    return ZENO_STAGE0_TASK_INVALID_ARGUMENT;
  }
  if (pthread_equal(task->thread, pthread_self()) != 0) {
    return ZENO_STAGE0_TASK_SELF_JOIN;
  }
  const timespec deadline = deadlineAfter(timeout_milliseconds);
  const int32_t status = waitForCompletion(task, &deadline);
  return status == ZENO_STAGE0_TASK_OK ? joinCompleted(task, out_result)
                                      : status;
}

extern "C" int32_t
zeno_stage0_task_cancel(zeno_stage0_task *task) noexcept {
  if (task == nullptr) {
    return ZENO_STAGE0_TASK_INVALID_ARGUMENT;
  }
  task->cancel_requested.store(true, std::memory_order_release);
  return ZENO_STAGE0_TASK_OK;
}

extern "C" int32_t
zeno_stage0_task_detach(zeno_stage0_task *task) noexcept {
  if (task == nullptr) {
    return ZENO_STAGE0_TASK_INVALID_ARGUMENT;
  }
  const int error = pthread_detach(task->thread);
  if (error == EINVAL || error == ESRCH) {
    return ZENO_STAGE0_TASK_NOT_JOINABLE;
  }
  if (error != 0) {
    return ZENO_STAGE0_TASK_SYSTEM_ERROR;
  }
  releaseTask(task);
  return ZENO_STAGE0_TASK_OK;
}

extern "C" int32_t zeno_stage0_task_cancel_requested(void) noexcept {
  return current_task != nullptr &&
                 current_task->cancel_requested.load(std::memory_order_acquire)
             ? 1
             : 0;
}

extern "C" int32_t zeno_stage0_task_cancellation_point(void) noexcept {
  return zeno_stage0_task_cancel_requested() != 0 ? ZENO_STAGE0_TASK_CANCELLED
                                                  : ZENO_STAGE0_TASK_OK;
}
