#include "sync.h"
#include "task.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <type_traits>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

static_assert(std::is_standard_layout_v<zeno_runtime_atomic_u64>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_task_result>);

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

struct CounterContext {
  zeno_runtime_mutex *mutex;
  uint64_t *guarded;
  zeno_runtime_atomic_u64 *atomic;
  uint64_t iterations;
};

int32_t countTask(void *opaque) noexcept {
  auto *context = static_cast<CounterContext *>(opaque);
  for (uint64_t index = 0; index < context->iterations; ++index) {
    assert(zeno_runtime_mutex_lock(context->mutex) == ZENO_RUNTIME_SYNC_OK);
    ++*context->guarded;
    assert(zeno_runtime_mutex_unlock(context->mutex) == ZENO_RUNTIME_SYNC_OK);
    uint64_t previous = 0;
    assert(zeno_runtime_atomic_u64_fetch_add(
               context->atomic, 1, ZENO_RUNTIME_MEMORY_ORDER_RELAXED,
               &previous) == ZENO_RUNTIME_SYNC_OK);
  }
  return 41;
}

void testConcurrentCounters() {
  constexpr size_t task_count = 24;
  constexpr uint64_t iterations = 4000;
  zeno_runtime_mutex *mutex = nullptr;
  assert(zeno_runtime_mutex_create(&mutex) == ZENO_RUNTIME_SYNC_OK);
  uint64_t guarded = 0;
  zeno_runtime_atomic_u64 atomic{};
  zeno_runtime_atomic_u64_init(&atomic, 0);
  CounterContext context{mutex, &guarded, &atomic, iterations};
  zeno_runtime_task *tasks[task_count]{};

  for (auto &task : tasks) {
    assert(zeno_runtime_task_spawn(countTask, &context, &task) ==
           ZENO_RUNTIME_TASK_OK);
  }
  for (auto *task : tasks) {
    zeno_runtime_task_result result{};
    assert(zeno_runtime_task_join(task, &result) == ZENO_RUNTIME_TASK_OK);
    assert(result.status == ZENO_RUNTIME_TASK_OK);
    assert(result.value == 41);
  }

  uint64_t atomic_value = 0;
  assert(zeno_runtime_atomic_u64_load(
             &atomic, ZENO_RUNTIME_MEMORY_ORDER_RELAXED, &atomic_value) ==
         ZENO_RUNTIME_SYNC_OK);
  assert(guarded == task_count * iterations);
  assert(atomic_value == task_count * iterations);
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
  return 73;
}

void testCondvarAndJoinTimeout() {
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

  // Hold the gate across spawn so the worker can only signal after the timed
  // wait releases it. A large finite timeout must not overflow or expire early.
  zeno_runtime_task *task = nullptr;
  assert(zeno_runtime_task_spawn(gateTask, &gate, &task) ==
         ZENO_RUNTIME_TASK_OK);
  while (!gate.started) {
    assert(zeno_runtime_condvar_wait_timeout(gate.condvar, gate.mutex,
                                            UINT64_MAX) ==
           ZENO_RUNTIME_SYNC_OK);
  }
  assert(zeno_runtime_mutex_unlock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);

  assert(zeno_runtime_task_join_timeout(task, 10, nullptr) ==
         ZENO_RUNTIME_TASK_TIMEOUT);
  assert(zeno_runtime_mutex_lock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);
  gate.open = true;
  assert(zeno_runtime_condvar_signal(gate.condvar) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_mutex_unlock(gate.mutex) == ZENO_RUNTIME_SYNC_OK);

  zeno_runtime_task_result result{};
  assert(zeno_runtime_task_join_timeout(task, 1000, &result) ==
         ZENO_RUNTIME_TASK_OK);
  assert(result.status == ZENO_RUNTIME_TASK_OK && result.value == 73);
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
  return 0;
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
  uint64_t value = 0;
  assert(zeno_runtime_atomic_u64_load(
             &runs, ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE, &value) ==
         ZENO_RUNTIME_SYNC_OK);
  assert(value == 1);
  assert(zeno_runtime_once_destroy(once) == ZENO_RUNTIME_SYNC_OK);
}

void testOnceContention() {
  constexpr size_t task_count = 32;
  zeno_runtime_once *once = nullptr;
  zeno_runtime_atomic_u64 runs{};
  zeno_runtime_atomic_u64_init(&runs, 0);
  assert(zeno_runtime_once_create(&once) == ZENO_RUNTIME_SYNC_OK);
  OnceContext context{once, &runs};
  zeno_runtime_task *tasks[task_count]{};
  for (auto &task : tasks) {
    assert(zeno_runtime_task_spawn(onceTask, &context, &task) ==
           ZENO_RUNTIME_TASK_OK);
  }
  for (auto *task : tasks) {
    assert(zeno_runtime_task_join(task, nullptr) == ZENO_RUNTIME_TASK_OK);
  }
  uint64_t value = 0;
  assert(zeno_runtime_atomic_u64_load(
             &runs, ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE, &value) ==
         ZENO_RUNTIME_SYNC_OK);
  assert(value == 1);
  assert(zeno_runtime_once_destroy(once) == ZENO_RUNTIME_SYNC_OK);
}

int32_t cancellableTask(void *opaque) noexcept {
  auto *started = static_cast<zeno_runtime_atomic_u64 *>(opaque);
  zeno_runtime_atomic_u64_init(started, 1);
  while (zeno_runtime_task_cancellation_point() == ZENO_RUNTIME_TASK_OK) {
    sleepMilliseconds(1);
  }
  return 99;
}

void testCancellation() {
  zeno_runtime_atomic_u64 started{};
  zeno_runtime_atomic_u64_init(&started, 0);
  zeno_runtime_task *task = nullptr;
  assert(zeno_runtime_task_spawn(cancellableTask, &started, &task) ==
         ZENO_RUNTIME_TASK_OK);
  uint64_t value = 0;
  do {
    assert(zeno_runtime_atomic_u64_load(
               &started, ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE, &value) ==
           ZENO_RUNTIME_SYNC_OK);
  } while (value == 0);
  assert(zeno_runtime_task_cancel(task) == ZENO_RUNTIME_TASK_OK);
  assert(zeno_runtime_task_cancel(task) == ZENO_RUNTIME_TASK_OK);
  zeno_runtime_task_result result{};
  assert(zeno_runtime_task_join_timeout(task, 1000, &result) ==
         ZENO_RUNTIME_TASK_OK);
  assert(result.status == ZENO_RUNTIME_TASK_CANCELLED);
  assert(result.value == 99);
}

int32_t detachedTask(void *opaque) noexcept {
  sleepMilliseconds(20);
  auto *done = static_cast<zeno_runtime_atomic_u64 *>(opaque);
  zeno_runtime_atomic_u64_init(done, 1);
  return 0;
}

void testDetachLifecycle() {
  zeno_runtime_atomic_u64 done{};
  zeno_runtime_atomic_u64_init(&done, 0);
  zeno_runtime_task *task = nullptr;
  assert(zeno_runtime_task_spawn(detachedTask, &done, &task) ==
         ZENO_RUNTIME_TASK_OK);
  assert(zeno_runtime_task_detach(task) == ZENO_RUNTIME_TASK_OK);
  uint64_t value = 0;
  for (size_t attempt = 0; attempt < 200 && value == 0; ++attempt) {
    assert(zeno_runtime_atomic_u64_load(
               &done, ZENO_RUNTIME_MEMORY_ORDER_ACQUIRE, &value) ==
           ZENO_RUNTIME_SYNC_OK);
    sleepMilliseconds(1);
  }
  assert(value == 1);
}

void testStatusValidation() {
  assert(zeno_runtime_task_spawn(nullptr, nullptr, nullptr) ==
         ZENO_RUNTIME_TASK_INVALID_ARGUMENT);
  assert(zeno_runtime_task_join(nullptr, nullptr) ==
         ZENO_RUNTIME_TASK_INVALID_ARGUMENT);
  assert(zeno_runtime_task_cancel(nullptr) ==
         ZENO_RUNTIME_TASK_INVALID_ARGUMENT);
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

struct SelfJoinContext {
  zeno_runtime_task *task = nullptr;
  std::atomic<bool> checked{false};
};

int32_t selfJoinTask(void *opaque) noexcept {
  auto *context = static_cast<SelfJoinContext *>(opaque);
  assert(context->task != nullptr);
  assert(zeno_runtime_task_join_timeout(context->task, 0, nullptr) ==
         ZENO_RUNTIME_TASK_SELF_JOIN);
  context->checked.store(true);
  return 17;
}

void testSelfJoinPreservesHandle() {
  SelfJoinContext context{};
  assert(zeno_runtime_task_spawn(selfJoinTask, &context, &context.task) ==
         ZENO_RUNTIME_TASK_OK);
  for (unsigned i = 0; i < 5000 && !context.checked.load(); ++i)
    sleepMilliseconds(1);
  assert(context.checked.load());
  zeno_runtime_task_result result{};
  assert(zeno_runtime_task_join(context.task, &result) == ZENO_RUNTIME_TASK_OK);
  assert(result.status == ZENO_RUNTIME_TASK_OK && result.value == 17);
}

} // namespace

int main() {
  testStatusValidation();
  testConcurrentCounters();
  testCondvarAndJoinTimeout();
  testOnceReentry();
  testOnceContention();
  testCancellation();
  testDetachLifecycle();
  testSelfJoinPreservesHandle();
  std::puts("zeno runtime task/sync smoke test passed");
  return 0;
}
