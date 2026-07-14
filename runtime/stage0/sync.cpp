#include "sync.h"

#include <cerrno>
#include <cstdlib>
#include <limits>
#include <new>

#include <pthread.h>
#include <time.h>

struct zeno_stage0_mutex {
  pthread_mutex_t value{};
};

struct zeno_stage0_condvar {
  pthread_cond_t value{};
};

struct zeno_stage0_once {
  pthread_mutex_t mutex{};
  pthread_cond_t completion{};
  uint8_t state = 0;
};

namespace {

int32_t resourceStatus(int error) noexcept {
  return error == ENOMEM || error == EAGAIN
             ? ZENO_STAGE0_SYNC_RESOURCE_UNAVAILABLE
             : ZENO_STAGE0_SYNC_SYSTEM_ERROR;
}

int32_t mutexStatus(int error) noexcept {
  if (error == 0) {
    return ZENO_STAGE0_SYNC_OK;
  }
  if (error == EBUSY || error == EDEADLK) {
    return ZENO_STAGE0_SYNC_BUSY;
  }
  if (error == EPERM) {
    return ZENO_STAGE0_SYNC_NOT_OWNER;
  }
  return ZENO_STAGE0_SYNC_SYSTEM_ERROR;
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

bool toAtomicOrder(int32_t order, int &out) noexcept {
  switch (order) {
  case ZENO_STAGE0_MEMORY_ORDER_RELAXED:
    out = __ATOMIC_RELAXED;
    return true;
  case ZENO_STAGE0_MEMORY_ORDER_ACQUIRE:
    out = __ATOMIC_ACQUIRE;
    return true;
  case ZENO_STAGE0_MEMORY_ORDER_RELEASE:
    out = __ATOMIC_RELEASE;
    return true;
  case ZENO_STAGE0_MEMORY_ORDER_ACQ_REL:
    out = __ATOMIC_ACQ_REL;
    return true;
  case ZENO_STAGE0_MEMORY_ORDER_SEQ_CST:
    out = __ATOMIC_SEQ_CST;
    return true;
  default:
    return false;
  }
}

bool validLoadOrder(int32_t order) noexcept {
  return order == ZENO_STAGE0_MEMORY_ORDER_RELAXED ||
         order == ZENO_STAGE0_MEMORY_ORDER_ACQUIRE ||
         order == ZENO_STAGE0_MEMORY_ORDER_SEQ_CST;
}

bool validStoreOrder(int32_t order) noexcept {
  return order == ZENO_STAGE0_MEMORY_ORDER_RELAXED ||
         order == ZENO_STAGE0_MEMORY_ORDER_RELEASE ||
         order == ZENO_STAGE0_MEMORY_ORDER_SEQ_CST;
}

bool validFailureOrder(int32_t success, int32_t failure) noexcept {
  if (!validLoadOrder(failure)) {
    return false;
  }
  switch (success) {
  case ZENO_STAGE0_MEMORY_ORDER_RELAXED:
  case ZENO_STAGE0_MEMORY_ORDER_RELEASE:
    return failure == ZENO_STAGE0_MEMORY_ORDER_RELAXED;
  case ZENO_STAGE0_MEMORY_ORDER_ACQUIRE:
  case ZENO_STAGE0_MEMORY_ORDER_ACQ_REL:
    return failure == ZENO_STAGE0_MEMORY_ORDER_RELAXED ||
           failure == ZENO_STAGE0_MEMORY_ORDER_ACQUIRE;
  case ZENO_STAGE0_MEMORY_ORDER_SEQ_CST:
    return true;
  default:
    return false;
  }
}

} // namespace

extern "C" int32_t
zeno_stage0_mutex_create(zeno_stage0_mutex **out_mutex) noexcept {
  if (out_mutex == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  *out_mutex = nullptr;
  void *storage = std::malloc(sizeof(zeno_stage0_mutex));
  if (storage == nullptr) {
    return ZENO_STAGE0_SYNC_RESOURCE_UNAVAILABLE;
  }
  auto *mutex = ::new (storage) zeno_stage0_mutex;
  pthread_mutexattr_t attributes{};
  int error = pthread_mutexattr_init(&attributes);
  const bool attributes_initialized = error == 0;
  if (error == 0) {
    error = pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_ERRORCHECK);
  }
  if (error == 0) {
    error = pthread_mutex_init(&mutex->value, &attributes);
  }
  if (attributes_initialized) {
    (void)pthread_mutexattr_destroy(&attributes);
  }
  if (error != 0) {
    mutex->~zeno_stage0_mutex();
    std::free(mutex);
    return resourceStatus(error);
  }
  *out_mutex = mutex;
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_mutex_destroy(zeno_stage0_mutex *mutex) noexcept {
  if (mutex == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  const int error = pthread_mutex_destroy(&mutex->value);
  if (error == EBUSY) {
    return ZENO_STAGE0_SYNC_BUSY;
  }
  if (error != 0) {
    return ZENO_STAGE0_SYNC_SYSTEM_ERROR;
  }
  mutex->~zeno_stage0_mutex();
  std::free(mutex);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_mutex_lock(zeno_stage0_mutex *mutex) noexcept {
  return mutex == nullptr ? ZENO_STAGE0_SYNC_INVALID_ARGUMENT
                          : mutexStatus(pthread_mutex_lock(&mutex->value));
}

extern "C" int32_t
zeno_stage0_mutex_try_lock(zeno_stage0_mutex *mutex) noexcept {
  return mutex == nullptr ? ZENO_STAGE0_SYNC_INVALID_ARGUMENT
                          : mutexStatus(pthread_mutex_trylock(&mutex->value));
}

extern "C" int32_t
zeno_stage0_mutex_unlock(zeno_stage0_mutex *mutex) noexcept {
  return mutex == nullptr ? ZENO_STAGE0_SYNC_INVALID_ARGUMENT
                          : mutexStatus(pthread_mutex_unlock(&mutex->value));
}

extern "C" int32_t
zeno_stage0_condvar_create(zeno_stage0_condvar **out_condvar) noexcept {
  if (out_condvar == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  *out_condvar = nullptr;
  void *storage = std::malloc(sizeof(zeno_stage0_condvar));
  if (storage == nullptr) {
    return ZENO_STAGE0_SYNC_RESOURCE_UNAVAILABLE;
  }
  auto *condvar = ::new (storage) zeno_stage0_condvar;
  const int error = pthread_cond_init(&condvar->value, nullptr);
  if (error != 0) {
    condvar->~zeno_stage0_condvar();
    std::free(condvar);
    return resourceStatus(error);
  }
  *out_condvar = condvar;
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_condvar_destroy(zeno_stage0_condvar *condvar) noexcept {
  if (condvar == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  const int error = pthread_cond_destroy(&condvar->value);
  if (error == EBUSY) {
    return ZENO_STAGE0_SYNC_BUSY;
  }
  if (error != 0) {
    return ZENO_STAGE0_SYNC_SYSTEM_ERROR;
  }
  condvar->~zeno_stage0_condvar();
  std::free(condvar);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_condvar_wait(zeno_stage0_condvar *condvar,
                         zeno_stage0_mutex *mutex) noexcept {
  if (condvar == nullptr || mutex == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  return mutexStatus(pthread_cond_wait(&condvar->value, &mutex->value));
}

extern "C" int32_t
zeno_stage0_condvar_wait_timeout(zeno_stage0_condvar *condvar,
                                 zeno_stage0_mutex *mutex,
                                 uint64_t timeout_milliseconds) noexcept {
  if (condvar == nullptr || mutex == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  const timespec deadline = deadlineAfter(timeout_milliseconds);
  const int error =
      pthread_cond_timedwait(&condvar->value, &mutex->value, &deadline);
  return error == ETIMEDOUT ? ZENO_STAGE0_SYNC_TIMEOUT : mutexStatus(error);
}

extern "C" int32_t
zeno_stage0_condvar_signal(zeno_stage0_condvar *condvar) noexcept {
  if (condvar == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  return pthread_cond_signal(&condvar->value) == 0 ? ZENO_STAGE0_SYNC_OK
                                                   : ZENO_STAGE0_SYNC_SYSTEM_ERROR;
}

extern "C" int32_t
zeno_stage0_condvar_broadcast(zeno_stage0_condvar *condvar) noexcept {
  if (condvar == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  return pthread_cond_broadcast(&condvar->value) == 0
             ? ZENO_STAGE0_SYNC_OK
             : ZENO_STAGE0_SYNC_SYSTEM_ERROR;
}

extern "C" int32_t
zeno_stage0_once_create(zeno_stage0_once **out_once) noexcept {
  if (out_once == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  *out_once = nullptr;
  void *storage = std::malloc(sizeof(zeno_stage0_once));
  if (storage == nullptr) {
    return ZENO_STAGE0_SYNC_RESOURCE_UNAVAILABLE;
  }
  auto *once = ::new (storage) zeno_stage0_once;
  int error = pthread_mutex_init(&once->mutex, nullptr);
  const bool mutex_initialized = error == 0;
  if (error == 0) {
    error = pthread_cond_init(&once->completion, nullptr);
  }
  if (error != 0) {
    if (mutex_initialized) {
      (void)pthread_mutex_destroy(&once->mutex);
    }
    once->~zeno_stage0_once();
    std::free(once);
    return resourceStatus(error);
  }
  *out_once = once;
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_once_destroy(zeno_stage0_once *once) noexcept {
  if (once == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  int error = pthread_mutex_lock(&once->mutex);
  if (error != 0) {
    return ZENO_STAGE0_SYNC_SYSTEM_ERROR;
  }
  const bool running = once->state == 1;
  (void)pthread_mutex_unlock(&once->mutex);
  if (running) {
    return ZENO_STAGE0_SYNC_BUSY;
  }
  error = pthread_cond_destroy(&once->completion);
  if (error == 0) {
    error = pthread_mutex_destroy(&once->mutex);
  }
  if (error != 0) {
    return error == EBUSY ? ZENO_STAGE0_SYNC_BUSY
                          : ZENO_STAGE0_SYNC_SYSTEM_ERROR;
  }
  once->~zeno_stage0_once();
  std::free(once);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_once_call(zeno_stage0_once *once,
                      zeno_stage0_once_function function,
                      void *context) noexcept {
  if (once == nullptr || function == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  int error = pthread_mutex_lock(&once->mutex);
  if (error != 0) {
    return ZENO_STAGE0_SYNC_SYSTEM_ERROR;
  }
  while (once->state == 1) {
    error = pthread_cond_wait(&once->completion, &once->mutex);
    if (error != 0) {
      (void)pthread_mutex_unlock(&once->mutex);
      return ZENO_STAGE0_SYNC_SYSTEM_ERROR;
    }
  }
  if (once->state == 2) {
    (void)pthread_mutex_unlock(&once->mutex);
    return ZENO_STAGE0_SYNC_OK;
  }
  once->state = 1;
  (void)pthread_mutex_unlock(&once->mutex);

  function(context);

  (void)pthread_mutex_lock(&once->mutex);
  once->state = 2;
  (void)pthread_cond_broadcast(&once->completion);
  (void)pthread_mutex_unlock(&once->mutex);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" void
zeno_stage0_atomic_u64_init(zeno_stage0_atomic_u64 *atomic,
                            uint64_t value) noexcept {
  if (atomic != nullptr) {
    __atomic_store_n(&atomic->value, value, __ATOMIC_RELAXED);
  }
}

extern "C" int32_t
zeno_stage0_atomic_u64_load(const zeno_stage0_atomic_u64 *atomic,
                            int32_t order,
                            uint64_t *out_value) noexcept {
  int native_order = 0;
  if (atomic == nullptr || out_value == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  if (!validLoadOrder(order) || !toAtomicOrder(order, native_order)) {
    return ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER;
  }
  *out_value = __atomic_load_n(&atomic->value, native_order);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_atomic_u64_store(zeno_stage0_atomic_u64 *atomic,
                             uint64_t value,
                             int32_t order) noexcept {
  int native_order = 0;
  if (atomic == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  if (!validStoreOrder(order) || !toAtomicOrder(order, native_order)) {
    return ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER;
  }
  __atomic_store_n(&atomic->value, value, native_order);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_atomic_u64_exchange(zeno_stage0_atomic_u64 *atomic,
                                uint64_t value,
                                int32_t order,
                                uint64_t *out_previous) noexcept {
  int native_order = 0;
  if (atomic == nullptr || out_previous == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  if (!toAtomicOrder(order, native_order)) {
    return ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER;
  }
  *out_previous = __atomic_exchange_n(&atomic->value, value, native_order);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_atomic_u64_compare_exchange(zeno_stage0_atomic_u64 *atomic,
                                        uint64_t *expected,
                                        uint64_t desired,
                                        int32_t success_order,
                                        int32_t failure_order,
                                        int32_t *out_exchanged) noexcept {
  int native_success = 0;
  int native_failure = 0;
  if (atomic == nullptr || expected == nullptr || out_exchanged == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  if (!toAtomicOrder(success_order, native_success) ||
      !toAtomicOrder(failure_order, native_failure) ||
      !validFailureOrder(success_order, failure_order)) {
    return ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER;
  }
  *out_exchanged = __atomic_compare_exchange_n(
                        &atomic->value, expected, desired, false,
                        native_success, native_failure)
                        ? 1
                        : 0;
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_atomic_u64_fetch_add(zeno_stage0_atomic_u64 *atomic,
                                 uint64_t value,
                                 int32_t order,
                                 uint64_t *out_previous) noexcept {
  int native_order = 0;
  if (atomic == nullptr || out_previous == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  if (!toAtomicOrder(order, native_order)) {
    return ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER;
  }
  *out_previous = __atomic_fetch_add(&atomic->value, value, native_order);
  return ZENO_STAGE0_SYNC_OK;
}

extern "C" int32_t
zeno_stage0_atomic_u64_fetch_sub(zeno_stage0_atomic_u64 *atomic,
                                 uint64_t value,
                                 int32_t order,
                                 uint64_t *out_previous) noexcept {
  int native_order = 0;
  if (atomic == nullptr || out_previous == nullptr) {
    return ZENO_STAGE0_SYNC_INVALID_ARGUMENT;
  }
  if (!toAtomicOrder(order, native_order)) {
    return ZENO_STAGE0_SYNC_INVALID_MEMORY_ORDER;
  }
  *out_previous = __atomic_fetch_sub(&atomic->value, value, native_order);
  return ZENO_STAGE0_SYNC_OK;
}
