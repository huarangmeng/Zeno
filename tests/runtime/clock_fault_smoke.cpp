#include "host_os.h"
#include "sync.h"
#include "task.h"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <ctime>
#include <thread>

namespace {
enum class Reading { MissingError, Denied, InvalidNanos, BeforeEpoch, Zero, RealtimeDenied };
Reading reading = Reading::Zero;

int32_t waitForRelease(void *context) noexcept {
  auto *released = static_cast<std::atomic<bool> *>(context);
  while (!released->load()) {
    std::this_thread::yield();
  }
  return 42;
}

void testDeadlineFailure() {
  zeno_runtime_mutex *mutex = nullptr;
  zeno_runtime_condvar *condvar = nullptr;
  assert(zeno_runtime_mutex_create(&mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_condvar_create(&condvar) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_lock(mutex) == ZENO_RUNTIME_SYNC_OK);
  for (Reading fault : {Reading::MissingError, Reading::InvalidNanos,
                       Reading::BeforeEpoch}) {
    reading = fault;
    assert(zeno_runtime_condvar_wait_timeout(condvar, mutex, 1) ==
           ZENO_RUNTIME_SYNC_SYSTEM_ERROR);
    assert(zeno_runtime_mutex_try_lock(mutex) == ZENO_RUNTIME_SYNC_BUSY);
  }
  reading = Reading::RealtimeDenied;
  assert(zeno_runtime_condvar_wait_timeout(condvar, mutex, 1) ==
         ZENO_RUNTIME_SYNC_TIMEOUT);
  assert(zeno_runtime_mutex_try_lock(mutex) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_mutex_unlock(mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_condvar_destroy(condvar) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_destroy(mutex) == ZENO_RUNTIME_SYNC_OK);

  std::atomic<bool> released{false};
  zeno_runtime_task *task = nullptr;
  assert(zeno_runtime_task_spawn(waitForRelease, &released, &task) == ZENO_RUNTIME_TASK_OK);
  reading = Reading::RealtimeDenied;
  assert(zeno_runtime_task_join_timeout(task, 1, nullptr) ==
         ZENO_RUNTIME_TASK_TIMEOUT);
  reading = Reading::Denied;
  assert(zeno_runtime_task_join_timeout(task, 0, nullptr) ==
         ZENO_RUNTIME_TASK_TIMEOUT);
  assert(zeno_runtime_task_join_timeout(task, 1, nullptr) ==
         ZENO_RUNTIME_TASK_SYSTEM_ERROR);
  released.store(true);
  zeno_runtime_task_result result{};
  int32_t status = ZENO_RUNTIME_TASK_TIMEOUT;
  for (int i = 0; i < 2000 && status == ZENO_RUNTIME_TASK_TIMEOUT; ++i) {
    status = zeno_runtime_task_join_timeout(task, 0, &result);
    if (status == ZENO_RUNTIME_TASK_TIMEOUT) {
      const timespec pause{0, 1000000};
      nanosleep(&pause, nullptr);
    }
  }
  assert(status == ZENO_RUNTIME_TASK_OK);
  assert(result.value == 42);
}
}

// Give this isolated executable control of the symbol imported by the runtime.
#if defined(__APPLE__)
extern "C" int fakeClockGetTime(clockid_t, timespec *) __asm__("_clock_gettime");
#else
extern "C" int fakeClockGetTime(clockid_t, timespec *) __asm__("clock_gettime");
#endif

extern "C" int fakeClockGetTime(clockid_t clock, timespec *out) {
  switch (reading) {
  case Reading::MissingError:
    errno = 0;
    return -1;
  case Reading::Denied:
    errno = EACCES;
    return -1;
  case Reading::InvalidNanos:
    *out = {1, 1000000000};
    return 0;
  case Reading::BeforeEpoch:
    *out = {-1, 500000000};
    return 0;
  case Reading::Zero:
    *out = {0, 0};
    return 0;
  case Reading::RealtimeDenied:
    if (clock != CLOCK_MONOTONIC) {
      errno = EACCES;
      return -1;
    }
    *out = {0, 0};
    return 0;
  }
  return -1;
}

int main() {
  const struct {
    Reading reading;
    int wallStatus;
    int monotonicStatus;
  } cases[] = {
      {Reading::MissingError, ZENO_RUNTIME_HOST_SYSTEM_ERROR,
       ZENO_RUNTIME_HOST_SYSTEM_ERROR},
      {Reading::Denied, ZENO_RUNTIME_HOST_PERMISSION_DENIED,
       ZENO_RUNTIME_HOST_PERMISSION_DENIED},
      {Reading::InvalidNanos, ZENO_RUNTIME_HOST_SYSTEM_ERROR,
       ZENO_RUNTIME_HOST_SYSTEM_ERROR},
      {Reading::BeforeEpoch, ZENO_RUNTIME_HOST_OK,
       ZENO_RUNTIME_HOST_SYSTEM_ERROR},
      {Reading::Zero, ZENO_RUNTIME_HOST_OK, ZENO_RUNTIME_HOST_OK},
  };
  for (const auto &entry : cases) {
    reading = entry.reading;
    uint64_t wall = 42;
    assert(zeno_runtime_time_wall_unix_secs(&wall) == entry.wallStatus);
    assert(wall == 0);
    uint64_t monotonic = 42;
    assert(zeno_runtime_time_monotonic_nanos(&monotonic) ==
           entry.monotonicStatus);
    assert(monotonic == 0);
  }
  testDeadlineFailure();
}
