#include "sync.h"
#include "task.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <type_traits>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

static_assert(std::is_standard_layout_v<zeno_stage0_atomic_u64>);
static_assert(std::is_trivially_copyable_v<zeno_stage0_task_result>);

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
  zeno_stage0_mutex *mutex;
  uint64_t *guarded;
  zeno_stage0_atomic_u64 *atomic;
  uint64_t iterations;
};

int32_t countTask(void *opaque) noexcept {
  auto *context = static_cast<CounterContext *>(opaque);
  for (uint64_t index = 0; index < context->iterations; ++index) {
    assert(zeno_stage0_mutex_lock(context->mutex) == ZENO_STAGE0_SYNC_OK);
    ++*context->guarded;
    assert(zeno_stage0_mutex_unlock(context->mutex) == ZENO_STAGE0_SYNC_OK);
    uint64_t previous = 0;
    assert(zeno_stage0_atomic_u64_fetch_add(
               context->atomic, 1, ZENO_STAGE0_MEMORY_ORDER_RELAXED,
               &previous) == ZENO_STAGE0_SYNC_OK);
  }
  return 41;
}

void testConcurrentCounters() {
  constexpr size_t task_count = 24;
  constexpr uint64_t iterations = 4000;
  zeno_stage0_mutex *mutex = nullptr;
  assert(zeno_stage0_mutex_create(&mutex) == ZENO_STAGE0_SYNC_OK);
  uint64_t guarded = 0;
  zeno_stage0_atomic_u64 atomic{};
  zeno_stage0_atomic_u64_init(&atomic, 0);
  CounterContext context{mutex, &guarded, &atomic, iterations};
  zeno_stage0_task *tasks[task_count]{};

  for (auto &task : tasks) {
    assert(zeno_stage0_task_spawn(countTask, &context, &task) ==
           ZENO_STAGE0_TASK_OK);
  }
  for (auto *task : tasks) {
    zeno_stage0_task_result result{};
    assert(zeno_stage0_task_join(task, &result) == ZENO_STAGE0_TASK_OK);
    assert(result.status == ZENO_STAGE0_TASK_OK);
    assert(result.value == 41);
  }

  uint64_t atomic_value = 0;
  assert(zeno_stage0_atomic_u64_load(
             &atomic, ZENO_STAGE0_MEMORY_ORDER_RELAXED, &atomic_value) ==
         ZENO_STAGE0_SYNC_OK);
  assert(guarded == task_count * iterations);
  assert(atomic_value == task_count * iterations);
  assert(zeno_stage0_mutex_destroy(mutex) == ZENO_STAGE0_SYNC_OK);
}

struct Gate {
  zeno_stage0_mutex *mutex;
  zeno_stage0_condvar *condvar;
  bool started;
  bool open;
};

int32_t gateTask(void *opaque) noexcept {
  auto *gate = static_cast<Gate *>(opaque);
  assert(zeno_stage0_mutex_lock(gate->mutex) == ZENO_STAGE0_SYNC_OK);
  gate->started = true;
  assert(zeno_stage0_condvar_broadcast(gate->condvar) == ZENO_STAGE0_SYNC_OK);
  while (!gate->open) {
    assert(zeno_stage0_condvar_wait(gate->condvar, gate->mutex) ==
           ZENO_STAGE0_SYNC_OK);
  }
  assert(zeno_stage0_mutex_unlock(gate->mutex) == ZENO_STAGE0_SYNC_OK);
  return 73;
}

void testCondvarAndJoinTimeout() {
  Gate gate{};
  assert(zeno_stage0_mutex_create(&gate.mutex) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_condvar_create(&gate.condvar) == ZENO_STAGE0_SYNC_OK);

  assert(zeno_stage0_mutex_lock(gate.mutex) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_condvar_wait_timeout(gate.condvar, gate.mutex, 5) ==
         ZENO_STAGE0_SYNC_TIMEOUT);
  assert(zeno_stage0_mutex_unlock(gate.mutex) == ZENO_STAGE0_SYNC_OK);

  zeno_stage0_task *task = nullptr;
  assert(zeno_stage0_task_spawn(gateTask, &gate, &task) ==
         ZENO_STAGE0_TASK_OK);
  assert(zeno_stage0_mutex_lock(gate.mutex) == ZENO_STAGE0_SYNC_OK);
  while (!gate.started) {
    assert(zeno_stage0_condvar_wait_timeout(gate.condvar, gate.mutex, 1000) ==
           ZENO_STAGE0_SYNC_OK);
  }
  assert(zeno_stage0_mutex_unlock(gate.mutex) == ZENO_STAGE0_SYNC_OK);

  assert(zeno_stage0_task_join_timeout(task, 10, nullptr) ==
         ZENO_STAGE0_TASK_TIMEOUT);
  assert(zeno_stage0_mutex_lock(gate.mutex) == ZENO_STAGE0_SYNC_OK);
  gate.open = true;
  assert(zeno_stage0_condvar_signal(gate.condvar) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_mutex_unlock(gate.mutex) == ZENO_STAGE0_SYNC_OK);

  zeno_stage0_task_result result{};
  assert(zeno_stage0_task_join_timeout(task, 1000, &result) ==
         ZENO_STAGE0_TASK_OK);
  assert(result.status == ZENO_STAGE0_TASK_OK && result.value == 73);
  assert(zeno_stage0_condvar_destroy(gate.condvar) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_mutex_destroy(gate.mutex) == ZENO_STAGE0_SYNC_OK);
}

struct OnceContext {
  zeno_stage0_once *once;
  zeno_stage0_atomic_u64 *runs;
};

void runOnce(void *opaque) noexcept {
  auto *runs = static_cast<zeno_stage0_atomic_u64 *>(opaque);
  sleepMilliseconds(10);
  uint64_t previous = 0;
  assert(zeno_stage0_atomic_u64_fetch_add(
             runs, 1, ZENO_STAGE0_MEMORY_ORDER_RELAXED, &previous) ==
         ZENO_STAGE0_SYNC_OK);
}

int32_t onceTask(void *opaque) noexcept {
  auto *context = static_cast<OnceContext *>(opaque);
  assert(zeno_stage0_once_call(context->once, runOnce, context->runs) ==
         ZENO_STAGE0_SYNC_OK);
  return 0;
}

void testOnceContention() {
  constexpr size_t task_count = 32;
  zeno_stage0_once *once = nullptr;
  zeno_stage0_atomic_u64 runs{};
  zeno_stage0_atomic_u64_init(&runs, 0);
  assert(zeno_stage0_once_create(&once) == ZENO_STAGE0_SYNC_OK);
  OnceContext context{once, &runs};
  zeno_stage0_task *tasks[task_count]{};
  for (auto &task : tasks) {
    assert(zeno_stage0_task_spawn(onceTask, &context, &task) ==
           ZENO_STAGE0_TASK_OK);
  }
  for (auto *task : tasks) {
    assert(zeno_stage0_task_join(task, nullptr) == ZENO_STAGE0_TASK_OK);
  }
  uint64_t value = 0;
  assert(zeno_stage0_atomic_u64_load(
             &runs, ZENO_STAGE0_MEMORY_ORDER_ACQUIRE, &value) ==
         ZENO_STAGE0_SYNC_OK);
  assert(value == 1);
  assert(zeno_stage0_once_destroy(once) == ZENO_STAGE0_SYNC_OK);
}

int32_t cancellableTask(void *opaque) noexcept {
  auto *started = static_cast<zeno_stage0_atomic_u64 *>(opaque);
  zeno_stage0_atomic_u64_init(started, 1);
  while (zeno_stage0_task_cancellation_point() == ZENO_STAGE0_TASK_OK) {
    sleepMilliseconds(1);
  }
  return 99;
}

void testCancellation() {
  zeno_stage0_atomic_u64 started{};
  zeno_stage0_atomic_u64_init(&started, 0);
  zeno_stage0_task *task = nullptr;
  assert(zeno_stage0_task_spawn(cancellableTask, &started, &task) ==
         ZENO_STAGE0_TASK_OK);
  uint64_t value = 0;
  do {
    assert(zeno_stage0_atomic_u64_load(
               &started, ZENO_STAGE0_MEMORY_ORDER_ACQUIRE, &value) ==
           ZENO_STAGE0_SYNC_OK);
  } while (value == 0);
  assert(zeno_stage0_task_cancel(task) == ZENO_STAGE0_TASK_OK);
  assert(zeno_stage0_task_cancel(task) == ZENO_STAGE0_TASK_OK);
  zeno_stage0_task_result result{};
  assert(zeno_stage0_task_join_timeout(task, 1000, &result) ==
         ZENO_STAGE0_TASK_OK);
  assert(result.status == ZENO_STAGE0_TASK_CANCELLED);
  assert(result.value == 99);
}

int32_t detachedTask(void *opaque) noexcept {
  sleepMilliseconds(20);
  auto *done = static_cast<zeno_stage0_atomic_u64 *>(opaque);
  zeno_stage0_atomic_u64_init(done, 1);
  return 0;
}

void testDetachLifecycle() {
  zeno_stage0_atomic_u64 done{};
  zeno_stage0_atomic_u64_init(&done, 0);
  zeno_stage0_task *task = nullptr;
  assert(zeno_stage0_task_spawn(detachedTask, &done, &task) ==
         ZENO_STAGE0_TASK_OK);
  assert(zeno_stage0_task_detach(task) == ZENO_STAGE0_TASK_OK);
  uint64_t value = 0;
  for (size_t attempt = 0; attempt < 200 && value == 0; ++attempt) {
    assert(zeno_stage0_atomic_u64_load(
               &done, ZENO_STAGE0_MEMORY_ORDER_ACQUIRE, &value) ==
           ZENO_STAGE0_SYNC_OK);
    sleepMilliseconds(1);
  }
  assert(value == 1);
}

void testStatusValidation() {
  assert(zeno_stage0_task_spawn(nullptr, nullptr, nullptr) ==
         ZENO_STAGE0_TASK_INVALID_ARGUMENT);
  assert(zeno_stage0_task_join(nullptr, nullptr) ==
         ZENO_STAGE0_TASK_INVALID_ARGUMENT);
  assert(zeno_stage0_task_cancel(nullptr) ==
         ZENO_STAGE0_TASK_INVALID_ARGUMENT);
  assert(zeno_stage0_mutex_lock(nullptr) ==
         ZENO_STAGE0_SYNC_INVALID_ARGUMENT);

  zeno_stage0_mutex *mutex = nullptr;
  assert(zeno_stage0_mutex_create(&mutex) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_mutex_lock(mutex) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_mutex_try_lock(mutex) == ZENO_STAGE0_SYNC_BUSY);
  assert(zeno_stage0_mutex_destroy(mutex) == ZENO_STAGE0_SYNC_BUSY);
  assert(zeno_stage0_mutex_unlock(mutex) == ZENO_STAGE0_SYNC_OK);
  assert(zeno_stage0_mutex_destroy(mutex) == ZENO_STAGE0_SYNC_OK);

  zeno_stage0_atomic_u64 atomic{};
  zeno_stage0_atomic_u64_init(&atomic, 8);
  uint64_t expected = 8;
  int32_t exchanged = 0;
  assert(zeno_stage0_atomic_u64_compare_exchange(
             &atomic, &expected, 12, ZENO_STAGE0_MEMORY_ORDER_ACQ_REL,
             ZENO_STAGE0_MEMORY_ORDER_ACQUIRE, &exchanged) ==
         ZENO_STAGE0_SYNC_OK);
  assert(exchanged == 1);
  uint64_t value = 0;
  assert(zeno_stage0_atomic_u64_load(
             &atomic, ZENO_STAGE0_MEMORY_ORDER_RELEASE, &value) ==
         ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER);
}

} // namespace

int main() {
  testStatusValidation();
  testConcurrentCounters();
  testCondvarAndJoinTimeout();
  testOnceContention();
  testCancellation();
  testDetachLifecycle();
  std::puts("stage0 task/sync smoke test passed");
  return 0;
}
