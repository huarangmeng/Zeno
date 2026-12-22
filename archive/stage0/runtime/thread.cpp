#include "zeno_stage0_runtime.h"

#include <cstdlib>
#include <new>
#include <thread>

struct zeno_stage0_thread {
  zeno_stage0_thread(zeno_stage0_thread_entry entry, void *context)
      : value([entry, context]() noexcept { entry(context); }) {}

  std::thread value;
};

namespace {

void destroyHandle(zeno_stage0_thread *thread) noexcept {
  thread->~zeno_stage0_thread();
  std::free(thread);
}

} // namespace

extern "C" int32_t
zeno_stage0_thread_spawn(zeno_stage0_thread_entry entry,
                         void *context,
                         zeno_stage0_thread **out_thread) noexcept {
  if (out_thread == nullptr) {
    return ZENO_STAGE0_THREAD_INVALID_ARGUMENT;
  }
  *out_thread = nullptr;
  if (entry == nullptr) {
    return ZENO_STAGE0_THREAD_INVALID_ARGUMENT;
  }

  void *storage = std::malloc(sizeof(zeno_stage0_thread));
  if (storage == nullptr) {
    return ZENO_STAGE0_THREAD_RESOURCE_UNAVAILABLE;
  }

  try {
    *out_thread = ::new (storage) zeno_stage0_thread(entry, context);
  } catch (...) {
    std::free(storage);
    return ZENO_STAGE0_THREAD_RESOURCE_UNAVAILABLE;
  }
  return ZENO_STAGE0_THREAD_OK;
}

extern "C" int32_t
zeno_stage0_thread_join(zeno_stage0_thread *thread) noexcept {
  if (thread == nullptr) {
    return ZENO_STAGE0_THREAD_INVALID_ARGUMENT;
  }
  if (!thread->value.joinable()) {
    return ZENO_STAGE0_THREAD_NOT_JOINABLE;
  }
  if (thread->value.get_id() == std::this_thread::get_id()) {
    return ZENO_STAGE0_THREAD_SELF_JOIN;
  }

  try {
    thread->value.join();
  } catch (...) {
    return ZENO_STAGE0_THREAD_SYSTEM_ERROR;
  }
  destroyHandle(thread);
  return ZENO_STAGE0_THREAD_OK;
}

extern "C" int32_t
zeno_stage0_thread_detach(zeno_stage0_thread *thread) noexcept {
  if (thread == nullptr) {
    return ZENO_STAGE0_THREAD_INVALID_ARGUMENT;
  }
  if (!thread->value.joinable()) {
    return ZENO_STAGE0_THREAD_NOT_JOINABLE;
  }

  try {
    thread->value.detach();
  } catch (...) {
    return ZENO_STAGE0_THREAD_SYSTEM_ERROR;
  }
  destroyHandle(thread);
  return ZENO_STAGE0_THREAD_OK;
}
