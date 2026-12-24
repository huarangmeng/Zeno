#include "sync.h"
#include "task.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <type_traits>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

static_assert(std::is_standard_layout_v<zeno_runtime_atomic_u64>);

namespace {

void sleepMilliseconds(uint64_t milliseconds) noexcept {
#if defined(_WIN32)
  ::Sleep(static_cast<DWORD>(milliseconds));
#else
  timespec request{static_cast<time_t>(milliseconds / 1000),
                   static_cast<long>((milliseconds % 1000) * 1000000)};
  while (nanosleep(&request, &request) != 0) {
  }
#endif
}

uint64_t atomicLoad(const zeno_runtime_atomic_u64 *value) noexcept {
  uint64_t loaded = 0;
  assert(zeno_runtime_atomic_u64_load(value, ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE,
                                      &loaded) == ZENO_RUNTIME_SYNC_OK);
  return loaded;
}

void waitForNonZero(const zeno_runtime_atomic_u64 *value) noexcept {
  while (atomicLoad(value) == 0) {
    sleepMilliseconds(1);
  }
}

struct CounterContext {
  zeno_runtime_mutex *mutex;
  uint64_t *guarded;
  zeno_runtime_atomic_u64 *atomic;
  uint64_t iterations;
};

int32_t countTask(void *opaque) noexcept {
  auto *context = static_cast<CounterContext *>(opaque);
  assert(zeno_runtime_task_current_task() != 0);
  for (uint64_t index = 0; index < context->iterations; ++index) {
    assert(zeno_runtime_mutex_lock(context->mutex) == ZENO_RUNTIME_SYNC_OK);
    ++*context->guarded;
    assert(zeno_runtime_mutex_unlock(context->mutex) == ZENO_RUNTIME_SYNC_OK);
    uint64_t previous = 0;
    assert(zeno_runtime_atomic_u64_fetch_add(
               context->atomic, 1, ZENO_RUNTIME_MEMORY_ORDER_RELAXED,
               &previous) == ZENO_RUNTIME_SYNC_OK);
  }
  return 1;
}

void testConcurrentCounters() {
  constexpr size_t task_count = 24;
  constexpr uint64_t iterations = 4000;
  zeno_runtime_mutex *mutex = nullptr;
  assert(zeno_runtime_mutex_create(&mutex) == ZENO_RUNTIME_SYNC_OK);
  uint64_t guarded = 0;
  zeno_runtime_atomic_u64 atomic{};
  zeno_runtime_atomic_u64_init(&atomic, 0);
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(4, 0);
  assert(scheduler != nullptr);

  CounterContext context{mutex, &guarded, &atomic, iterations};
  zeno_runtime_task *tasks[task_count]{};

  for (auto &task : tasks) {
    task = zeno_runtime_task_spawn(scheduler, countTask, &context);
    assert(task != nullptr);
  }
  for (auto *task : tasks) {
    assert(zeno_runtime_task_wait(task) == 0);
    assert(zeno_runtime_task_is_completed(task) == 1);
    assert(zeno_runtime_task_cancel(task) == 1);
    zeno_runtime_task_release(task);
  }

  assert(guarded == task_count * iterations);
  assert(atomicLoad(&atomic) == task_count * iterations);
  zeno_runtime_task_scheduler_release(scheduler);
  assert(zeno_runtime_mutex_destroy(mutex) == ZENO_RUNTIME_SYNC_OK);
}

struct Gate {
  zeno_runtime_mutex *mutex;
  zeno_runtime_condvar *condvar;
  bool started;
  bool open;
};

int32_t gateTask(void *opaque) noexcept {
  auto *gate = static_cast<Gate *>(opaque);
  assert(zeno_runtime_mutex_lock(gate->mutex) == ZENO_RUNTIME_SYNC_OK);
  gate->started = true;
  assert(zeno_runtime_condvar_broadcast(gate->condvar) == ZENO_RUNTIME_SYNC_OK);
  while (!gate->open) {
    assert(zeno_runtime_condvar_wait(gate->condvar, gate->mutex) ==
           ZENO_RUNTIME_SYNC_OK);
  }
  assert(zeno_runtime_mutex_unlock(gate->mutex) == ZENO_RUNTIME_SYNC_OK);
  return 1;
}

void testCondvarAndBlockingTask() {
  Gate gate{};
  assert(zeno_runtime_mutex_create(&gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  const uint64_t identity = zeno_runtime_mutex_identity(gate.mutex);
  assert(identity != 0);
  assert(zeno_runtime_mutex_identity(nullptr) == 0);
  assert(zeno_runtime_condvar_create(&gate.condvar) == ZENO_RUNTIME_SYNC_OK);

  assert(zeno_runtime_mutex_lock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_condvar_wait_timeout(gate.condvar, gate.mutex, 0) ==
         ZENO_RUNTIME_SYNC_TIMEOUT);
  assert(zeno_runtime_mutex_try_lock(gate.mutex) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_condvar_wait_timeout(gate.condvar, gate.mutex, 5) ==
         ZENO_RUNTIME_SYNC_TIMEOUT);

  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(0, 1);
  assert(scheduler != nullptr);
  // Hold the gate across spawn so the worker can only signal after the timed
  // wait releases it. A large finite timeout must not overflow or expire early.
  zeno_runtime_task *task =
      zeno_runtime_task_spawn_blocking(scheduler, gateTask, &gate);
  assert(task != nullptr);
  while (!gate.started) {
    assert(zeno_runtime_condvar_wait_timeout(gate.condvar, gate.mutex,
                                            UINT64_MAX) ==
           ZENO_RUNTIME_SYNC_OK);
  }
  assert(zeno_runtime_mutex_unlock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_task_is_completed(task) == 0);
  assert(zeno_runtime_task_register_waiter(task, 0) == 0);
  assert(zeno_runtime_task_register_waiter(task, UINT64_MAX) == 0);
  assert(zeno_runtime_task_register_waiter(task, 42) == 0);

  std::atomic<int> waiterReady{0};
  std::atomic<int> waitSucceeded{0};
  std::thread waiterA([&]() {
    waiterReady.fetch_add(1);
    if (zeno_runtime_task_wait(task) == 0) {
      waitSucceeded.fetch_add(1);
    }
  });
  std::thread waiterB([&]() {
    waiterReady.fetch_add(1);
    if (zeno_runtime_task_wait(task) == 0) {
      waitSucceeded.fetch_add(1);
    }
  });
  while (waiterReady.load() != 2) {
    sleepMilliseconds(1);
  }
  sleepMilliseconds(10);

  assert(zeno_runtime_mutex_lock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  gate.open = true;
  assert(zeno_runtime_condvar_signal(gate.condvar) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_unlock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);

  waiterA.join();
  waiterB.join();
  assert(waitSucceeded.load() == 2);
  assert(zeno_runtime_task_wait(task) == 0);
  assert(zeno_runtime_task_is_completed(task) == 1);
  assert(zeno_runtime_task_register_waiter(task, 0) == 1);
  zeno_runtime_task_release(task);
  zeno_runtime_task_scheduler_release(scheduler);
  assert(zeno_runtime_condvar_destroy(gate.condvar) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_destroy(gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_create(&gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_identity(gate.mutex) != identity);
  assert(zeno_runtime_mutex_destroy(gate.mutex) == ZENO_RUNTIME_SYNC_OK);
}

struct OnceContext {
  zeno_runtime_once *once;
  zeno_runtime_atomic_u64 *runs;
};

void runOnce(void *opaque) noexcept {
  auto *runs = static_cast<zeno_runtime_atomic_u64 *>(opaque);
  sleepMilliseconds(10);
  uint64_t previous = 0;
  assert(zeno_runtime_atomic_u64_fetch_add(
             runs, 1, ZENO_RUNTIME_MEMORY_ORDER_RELAXED, &previous) ==
         ZENO_RUNTIME_SYNC_OK);
}

int32_t onceTask(void *opaque) noexcept {
  auto *context = static_cast<OnceContext *>(opaque);
  assert(zeno_runtime_once_call(context->once, runOnce, context->runs) ==
         ZENO_RUNTIME_SYNC_OK);
  return 1;
}

void reenterOnce(void *opaque) noexcept {
  auto *context = static_cast<OnceContext *>(opaque);
  assert(zeno_runtime_once_call(context->once, runOnce, context->runs) ==
         ZENO_RUNTIME_SYNC_BUSY);
  runOnce(context->runs);
}

void testOnceReentry() {
  zeno_runtime_once *once = nullptr;
  zeno_runtime_atomic_u64 runs{};
  zeno_runtime_atomic_u64_init(&runs, 0);
  assert(zeno_runtime_once_create(&once) == ZENO_RUNTIME_SYNC_OK);
  OnceContext context{once, &runs};
  assert(zeno_runtime_once_call(once, reenterOnce, &context) ==
         ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_once_call(once, runOnce, &runs) == ZENO_RUNTIME_SYNC_OK);
  assert(atomicLoad(&runs) == 1);
  assert(zeno_runtime_once_destroy(once) == ZENO_RUNTIME_SYNC_OK);
}

void testOnceContention() {
  constexpr size_t task_count = 32;
  zeno_runtime_once *once = nullptr;
  zeno_runtime_atomic_u64 runs{};
  zeno_runtime_atomic_u64_init(&runs, 0);
  assert(zeno_runtime_once_create(&once) == ZENO_RUNTIME_SYNC_OK);
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(4, 0);
  assert(scheduler != nullptr);
  OnceContext context{once, &runs};
  zeno_runtime_task *tasks[task_count]{};
  for (auto &task : tasks) {
    task = zeno_runtime_task_spawn(scheduler, onceTask, &context);
    assert(task != nullptr);
  }
  for (auto *task : tasks) {
    assert(zeno_runtime_task_wait(task) == 0);
    zeno_runtime_task_release(task);
  }
  assert(atomicLoad(&runs) == 1);
  zeno_runtime_task_scheduler_release(scheduler);
  assert(zeno_runtime_once_destroy(once) == ZENO_RUNTIME_SYNC_OK);
}

struct CancelContext {
  zeno_runtime_atomic_u64 started{};
};

int32_t cancellableTask(void *opaque) noexcept {
  auto *context = static_cast<CancelContext *>(opaque);
  uint64_t previous = 0;
  assert(zeno_runtime_atomic_u64_fetch_add(
             &context->started, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE,
             &previous) == ZENO_RUNTIME_SYNC_OK);
  while (!zeno_runtime_task_current_cancelled()) {
    sleepMilliseconds(1);
  }
  return 1;
}

void testCancellation() {
  CancelContext context{};
  zeno_runtime_atomic_u64_init(&context.started, 0);
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(0, 1);
  assert(scheduler != nullptr);
  zeno_runtime_task *task =
      zeno_runtime_task_spawn_blocking(scheduler, cancellableTask, &context);
  assert(task != nullptr);
  waitForNonZero(&context.started);
  assert(zeno_runtime_task_cancel(task) == 0);
  assert(zeno_runtime_task_wait(task) == 0);
  assert(zeno_runtime_task_is_completed(task) == 1);
  zeno_runtime_task_release(task);
  zeno_runtime_task_scheduler_release(scheduler);
}

int32_t detachedTask(void *opaque) noexcept {
  sleepMilliseconds(20);
  auto *done = static_cast<zeno_runtime_atomic_u64 *>(opaque);
  uint64_t previous = 0;
  assert(zeno_runtime_atomic_u64_fetch_add(
             done, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE, &previous) ==
         ZENO_RUNTIME_SYNC_OK);
  return 1;
}

void testDetachedReleaseLifecycle() {
  zeno_runtime_atomic_u64 done{};
  zeno_runtime_atomic_u64_init(&done, 0);
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(0, 1);
  assert(scheduler != nullptr);
  zeno_runtime_task *task =
      zeno_runtime_task_spawn_blocking(scheduler, detachedTask, &done);
  assert(task != nullptr);
  zeno_runtime_task_release(task);
  waitForNonZero(&done);
  zeno_runtime_task_scheduler_release(scheduler);
}

struct SuspendContext {
  zeno_runtime_atomic_u64 taskId{};
  zeno_runtime_atomic_u64 resumed{};
  zeno_runtime_atomic_u64 runs{};
};

int32_t suspendedTask(void *opaque) noexcept {
  auto *context = static_cast<SuspendContext *>(opaque);
  uint64_t previous = 0;
  assert(zeno_runtime_atomic_u64_fetch_add(
             &context->runs, 1, ZENO_RUNTIME_MEMORY_ORDER_ACQ_REL,
             &previous) == ZENO_RUNTIME_SYNC_OK);
  if (atomicLoad(&context->resumed) == 0) {
    uint64_t id = zeno_runtime_task_current_task();
    assert(id != 0);
    assert(zeno_runtime_atomic_u64_store(
               &context->taskId, id, ZENO_RUNTIME_MEMORY_ORDER_RELEASE) ==
           ZENO_RUNTIME_SYNC_OK);
    return 0;
  }
  return 1;
}

struct WaitTargetContext {
  zeno_runtime_atomic_u64 entered{};
  zeno_runtime_atomic_u64 resumed{};
  zeno_runtime_atomic_u64 token{};
};

int32_t waitTargetTask(void *opaque) noexcept {
  auto *context = static_cast<WaitTargetContext *>(opaque);
  if (atomicLoad(&context->resumed) == 0) {
    uint64_t ignored = 0;
    assert(zeno_runtime_atomic_u64_store(
               &context->token, zeno_runtime_task_current_task(),
               ZENO_RUNTIME_MEMORY_ORDER_RELEASE) == ZENO_RUNTIME_SYNC_OK);
    assert(zeno_runtime_atomic_u64_fetch_add(
               &context->entered, 1, ZENO_RUNTIME_MEMORY_ORDER_ACQ_REL,
               &ignored) == ZENO_RUNTIME_SYNC_OK);
    return 0;
  }
  return 1;
}

void testSuspendWakeAndWaiter() {
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(2, 0);
  assert(scheduler != nullptr);

  SuspendContext suspend{};
  zeno_runtime_atomic_u64_init(&suspend.taskId, 0);
  zeno_runtime_atomic_u64_init(&suspend.resumed, 0);
  zeno_runtime_atomic_u64_init(&suspend.runs, 0);
  zeno_runtime_task *suspended =
      zeno_runtime_task_spawn(scheduler, suspendedTask, &suspend);
  assert(suspended != nullptr);
  waitForNonZero(&suspend.taskId);
  const uint64_t suspendedToken = atomicLoad(&suspend.taskId);
  assert(zeno_runtime_task_is_completed(suspended) == 0);
  assert(zeno_runtime_atomic_u64_store(
             &suspend.resumed, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE) ==
         ZENO_RUNTIME_SYNC_OK);
  zeno_runtime_task_wake(suspendedToken);
  assert(zeno_runtime_task_wait(suspended) == 0);
  assert(atomicLoad(&suspend.runs) == 2);

  // A suspended waiter task is resumed when the task it waits on completes.
  SuspendContext waiterContext{};
  zeno_runtime_atomic_u64_init(&waiterContext.taskId, 0);
  zeno_runtime_atomic_u64_init(&waiterContext.resumed, 0);
  zeno_runtime_atomic_u64_init(&waiterContext.runs, 0);
  zeno_runtime_task *waiter =
      zeno_runtime_task_spawn(scheduler, suspendedTask, &waiterContext);
  assert(waiter != nullptr);
  waitForNonZero(&waiterContext.taskId);
  assert(zeno_runtime_task_is_completed(waiter) == 0);
  assert(zeno_runtime_atomic_u64_store(
             &waiterContext.resumed, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE) ==
         ZENO_RUNTIME_SYNC_OK);

  WaitTargetContext targetContext{};
  zeno_runtime_atomic_u64_init(&targetContext.entered, 0);
  zeno_runtime_atomic_u64_init(&targetContext.resumed, 0);
  zeno_runtime_atomic_u64_init(&targetContext.token, 0);
  zeno_runtime_task *target =
      zeno_runtime_task_spawn(scheduler, waitTargetTask, &targetContext);
  assert(target != nullptr);
  waitForNonZero(&targetContext.entered);
  const uint64_t waiterId = atomicLoad(&waiterContext.taskId);
  assert(zeno_runtime_task_register_waiter(target, waiterId) == 0);
  assert(zeno_runtime_atomic_u64_store(
             &targetContext.resumed, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE) ==
         ZENO_RUNTIME_SYNC_OK);
  zeno_runtime_task_wake(atomicLoad(&targetContext.token));
  assert(zeno_runtime_task_wait(target) == 0);
  assert(zeno_runtime_task_wait(waiter) == 0);
  assert(zeno_runtime_task_is_completed(waiter) == 1);

  WaitTargetContext localContext{};
  zeno_runtime_atomic_u64_init(&localContext.entered, 0);
  zeno_runtime_atomic_u64_init(&localContext.resumed, 1);
  zeno_runtime_atomic_u64_init(&localContext.token, 0);
  zeno_runtime_task *local = zeno_runtime_task_spawn_local(
      scheduler, waitTargetTask, &localContext);
  assert(local != nullptr);
  assert(zeno_runtime_task_is_completed(local) == 1);
  assert(zeno_runtime_task_wait(local) == 0);
  zeno_runtime_task_release(local);

  zeno_runtime_task_release(suspended);
  zeno_runtime_task_release(waiter);
  zeno_runtime_task_release(target);
  zeno_runtime_task_scheduler_release(scheduler);
}

int32_t schedulerProbeTask(void *opaque) noexcept {
  auto *counter = static_cast<zeno_runtime_atomic_u64 *>(opaque);
  if (zeno_runtime_task_current_scheduler() != nullptr) {
    uint64_t previous = 0;
    assert(zeno_runtime_atomic_u64_fetch_add(
               counter, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE, &previous) ==
           ZENO_RUNTIME_SYNC_OK);
  }
  return 1;
}

int32_t quickAsyncTask(void *opaque) noexcept {
  auto *counter = static_cast<zeno_runtime_atomic_u64 *>(opaque);
  uint64_t previous = 0;
  assert(zeno_runtime_atomic_u64_fetch_add(
             counter, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE, &previous) ==
         ZENO_RUNTIME_SYNC_OK);
  return 1;
}

void testWorkerPoolIsolationAndSchedulerLookup() {
  zeno_runtime_atomic_u64 completed{};
  zeno_runtime_atomic_u64_init(&completed, 0);

  zeno_runtime_task_scheduler *asyncOnly =
      zeno_runtime_task_scheduler_create(2, 0);
  assert(asyncOnly != nullptr);
  assert(zeno_runtime_task_spawn_blocking(asyncOnly, quickAsyncTask,
                                          &completed) == nullptr);
  zeno_runtime_task *asyncTasks[32]{};
  for (auto &task : asyncTasks) {
    task = zeno_runtime_task_spawn(asyncOnly, quickAsyncTask, &completed);
    assert(task != nullptr);
  }
  for (auto *task : asyncTasks) {
    assert(zeno_runtime_task_wait(task) == 0);
    zeno_runtime_task_release(task);
  }
  zeno_runtime_task_scheduler_release(asyncOnly);
  assert(atomicLoad(&completed) == 32);

  zeno_runtime_task_scheduler *blockingOnly =
      zeno_runtime_task_scheduler_create(0, 2);
  assert(blockingOnly != nullptr);
  assert(zeno_runtime_task_spawn(blockingOnly, quickAsyncTask, &completed) ==
         nullptr);
  zeno_runtime_task *blockingTask =
      zeno_runtime_task_spawn_blocking(blockingOnly, quickAsyncTask, &completed);
  assert(blockingTask != nullptr);
  assert(zeno_runtime_task_wait(blockingTask) == 0);
  zeno_runtime_task_release(blockingTask);
  zeno_runtime_task_scheduler_release(blockingOnly);
  assert(atomicLoad(&completed) == 33);

  assert(zeno_runtime_task_current_scheduler() == nullptr);
  zeno_runtime_atomic_u64 hopped{};
  zeno_runtime_atomic_u64_init(&hopped, 0);
  zeno_runtime_task_scheduler *mixed =
      zeno_runtime_task_scheduler_create(1, 1);
  assert(mixed != nullptr);
  zeno_runtime_task *probe =
      zeno_runtime_task_spawn_blocking(mixed, schedulerProbeTask, &hopped);
  assert(probe != nullptr);
  assert(zeno_runtime_task_wait(probe) == 0);
  zeno_runtime_task_release(probe);
  zeno_runtime_task_scheduler_release(mixed);
  assert(atomicLoad(&hopped) == 1);
}

struct TokenContext {
  zeno_runtime_atomic_u64 token{};
};

struct SpinContext {
  zeno_runtime_atomic_u64 stop{};
};

int32_t spinUntilStop(void *opaque) noexcept {
  auto *context = static_cast<SpinContext *>(opaque);
  while (atomicLoad(&context->stop) == 0) {
  }
  return 1;
}

int32_t tokenRecordingTask(void *opaque) noexcept {
  auto *context = static_cast<TokenContext *>(opaque);
  assert(zeno_runtime_atomic_u64_store(
             &context->token, zeno_runtime_task_current_task(),
             ZENO_RUNTIME_MEMORY_ORDER_RELEASE) == ZENO_RUNTIME_SYNC_OK);
  return 1;
}

void testStaleWakeTokensAreSafe() {
  TokenContext context{};
  zeno_runtime_atomic_u64_init(&context.token, 0);
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(1, 0);
  assert(scheduler != nullptr);
  zeno_runtime_task *task =
      zeno_runtime_task_spawn(scheduler, tokenRecordingTask, &context);
  assert(task != nullptr);
  assert(zeno_runtime_task_wait(task) == 0);
  zeno_runtime_task_release(task);
  zeno_runtime_task_scheduler_release(scheduler);
  const uint64_t token = atomicLoad(&context.token);
  assert(token != 0);
  zeno_runtime_task_wake(token);
  zeno_runtime_task_wake(UINT64_MAX);
  zeno_runtime_task_wake(123456789);

  zeno_runtime_task_scheduler *second =
      zeno_runtime_task_scheduler_create(1, 0);
  assert(second != nullptr);
  SpinContext spin{};
  zeno_runtime_atomic_u64_init(&spin.stop, 0);
  zeno_runtime_task *live =
      zeno_runtime_task_spawn(second, spinUntilStop, &spin);
  assert(live != nullptr);
  assert(zeno_runtime_task_register_waiter(live, token) == 0);
  assert(zeno_runtime_task_register_waiter(live, UINT64_MAX) == 0);
  assert(zeno_runtime_atomic_u64_store(
             &spin.stop, 1, ZENO_RUNTIME_MEMORY_ORDER_RELEASE) ==
         ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_task_wait(live) == 0);
  zeno_runtime_task_release(live);
  zeno_runtime_task_scheduler_release(second);
}

void testStatusValidation() {
  assert(zeno_runtime_task_scheduler_create(0, 0) == nullptr);
  zeno_runtime_task_scheduler *scheduler =
      zeno_runtime_task_scheduler_create(1, 0);
  assert(scheduler != nullptr);
  assert(zeno_runtime_task_spawn(nullptr, nullptr, nullptr) == nullptr);
  assert(zeno_runtime_task_spawn(scheduler, nullptr, nullptr) == nullptr);
  assert(zeno_runtime_task_spawn_blocking(nullptr, nullptr, nullptr) ==
         nullptr);
  assert(zeno_runtime_task_spawn_blocking(scheduler, nullptr, nullptr) ==
         nullptr);
  zeno_runtime_task_wake(0);
  zeno_runtime_task_release(nullptr);
  zeno_runtime_task_scheduler_release(nullptr);
  assert(zeno_runtime_task_cancel(nullptr) == 1);
  assert(zeno_runtime_task_wait(nullptr) == 1);
  assert(zeno_runtime_task_is_completed(nullptr) == 0);
  assert(zeno_runtime_task_register_waiter(nullptr, 0) == 1);
  assert(zeno_runtime_task_current_task() == 0);
  assert(zeno_runtime_task_current_cancelled() == 0);
  assert(zeno_runtime_task_current_scheduler() == nullptr);
  zeno_runtime_task_scheduler_release(scheduler);

  assert(zeno_runtime_mutex_lock(nullptr) ==
         ZENO_RUNTIME_SYNC_INVALID_ARGUMENT);

  zeno_runtime_mutex *mutex = nullptr;
  assert(zeno_runtime_mutex_create(&mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_lock(mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_lock(mutex) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_mutex_try_lock(mutex) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_mutex_destroy(mutex) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_mutex_unlock(mutex) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_destroy(mutex) == ZENO_RUNTIME_SYNC_OK);

  zeno_runtime_atomic_u64 atomic{};
  zeno_runtime_atomic_u64_init(&atomic, 8);
  uint64_t expected = 8;
  int32_t exchanged = 0;
  assert(zeno_runtime_atomic_u64_compare_exchange(
             &atomic, &expected, 12, ZENO_RUNTIME_MEMORY_ORDER_ACQ_REL,
             ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE, &exchanged) ==
         ZENO_RUNTIME_SYNC_OK);
  assert(exchanged == 1);
  uint64_t value = 0;
  assert(zeno_runtime_atomic_u64_load(
             &atomic, ZENO_RUNTIME_MEMORY_ORDER_RELEASE, &value) ==
         ZENO_RUNTIME_SYNC_INVALID_MEMORY_ORDER);
}

} // namespace

int main() {
  testStatusValidation();
  testConcurrentCounters();
  testCondvarAndBlockingTask();
  testOnceReentry();
  testOnceContention();
  testCancellation();
  testStaleWakeTokensAreSafe();
  testDetachedReleaseLifecycle();
  testSuspendWakeAndWaiter();
  testWorkerPoolIsolationAndSchedulerLookup();
  std::puts("zeno runtime task/sync smoke test passed");
  return 0;
}
