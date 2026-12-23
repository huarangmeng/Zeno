#include "zeno_runtime.h"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <type_traits>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

static_assert(std::is_standard_layout_v<zeno_runtime_bytes>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_source_location>);
static_assert(std::is_standard_layout_v<zeno_runtime_panic_info>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_oom_info>);

namespace {

#if !defined(ZENO_RUNTIME_SMOKE_SKIP_DEATH_TESTS) && !defined(_WIN32)
zeno_runtime_bytes bytes(const uint8_t *data, size_t length) noexcept {
  return zeno_runtime_bytes{data, length};
}

zeno_runtime_source_location testLocation() noexcept {
  static constexpr uint8_t file[] = "tests/smoke.cpp";
  static constexpr uint8_t function[] = "runtime_smoke";
  return zeno_runtime_source_location{
      bytes(file, sizeof(file) - 1), bytes(function, sizeof(function) - 1),
      42, 7};
}
#endif

void testAllocator() {
  for (const size_t alignment : {size_t{1}, size_t{16}, size_t{64},
                                 size_t{4096}}) {
    void *allocation = zeno_runtime_allocator_allocate(257, alignment);
    assert(allocation != nullptr);
    assert(reinterpret_cast<uintptr_t>(allocation) % alignment == 0);
    zeno_runtime_allocator_deallocate(allocation, 257, alignment);
  }

  assert(zeno_runtime_allocator_allocate(8, 3) == nullptr);

  auto *allocation = static_cast<uint8_t *>(
      zeno_runtime_allocator_allocate(64, 64));
  assert(allocation != nullptr);
  for (size_t index = 0; index < 64; ++index) {
    allocation[index] = static_cast<uint8_t>(index);
  }

  auto *grown = static_cast<uint8_t *>(zeno_runtime_allocator_reallocate(
      allocation, 64, 64, 4096, 128));
  assert(grown != nullptr);
  assert(reinterpret_cast<uintptr_t>(grown) % 128 == 0);
  for (size_t index = 0; index < 64; ++index) {
    assert(grown[index] == static_cast<uint8_t>(index));
  }

  void *failed = zeno_runtime_allocator_reallocate(
      grown, 4096, 128, std::numeric_limits<size_t>::max(), 128);
  assert(failed == nullptr);
  assert(grown[63] == 63);
  zeno_runtime_allocator_deallocate(grown, 4096, 128);

  void *zero = zeno_runtime_allocator_allocate(0, 8);
  assert(zero != nullptr);
  assert(zeno_runtime_allocator_reallocate(zero, 0, 8, 0, 8) == nullptr);

  constexpr size_t mapped_size = 65537;
  constexpr size_t mapped_alignment = 65536;
  auto *mapped = static_cast<uint8_t *>(
      zeno_runtime_allocator_allocate_pages(mapped_size, mapped_alignment));
  assert(mapped != nullptr);
  assert(reinterpret_cast<uintptr_t>(mapped) % mapped_alignment == 0);
  assert(mapped[0] == 0 && mapped[mapped_size - 1] == 0);
  mapped[0] = 17;
  mapped[mapped_size - 1] = 23;
  assert(mapped[0] == 17 && mapped[mapped_size - 1] == 23);
  zeno_runtime_allocator_deallocate_pages(mapped);
  assert(zeno_runtime_allocator_allocate_pages(8, 3) == nullptr);
  assert(zeno_runtime_allocator_allocate_pages(
             std::numeric_limits<size_t>::max(), 1) == nullptr);
  void *mapped_zero = zeno_runtime_allocator_allocate_pages(0, 8);
  assert(mapped_zero != nullptr);
  zeno_runtime_allocator_deallocate_pages(mapped_zero);
}

extern "C" void increment(void *context) noexcept {
  auto *value = static_cast<std::atomic<int> *>(context);
  value->fetch_add(1, std::memory_order_relaxed);
}

void testThread() {
  std::atomic<int> value{0};
  zeno_runtime_thread *thread = nullptr;
  assert(zeno_runtime_thread_spawn(increment, &value, &thread) ==
         ZENO_RUNTIME_THREAD_OK);
  assert(thread != nullptr);
  assert(zeno_runtime_thread_join(thread) == ZENO_RUNTIME_THREAD_OK);
  assert(value.load(std::memory_order_relaxed) == 1);

  assert(zeno_runtime_thread_spawn(nullptr, nullptr, &thread) ==
         ZENO_RUNTIME_THREAD_INVALID_ARGUMENT);
  assert(thread == nullptr);
  assert(zeno_runtime_thread_spawn(increment, &value, nullptr) ==
         ZENO_RUNTIME_THREAD_INVALID_ARGUMENT);
  assert(zeno_runtime_thread_join(nullptr) ==
         ZENO_RUNTIME_THREAD_INVALID_ARGUMENT);
}

#if !defined(ZENO_RUNTIME_SMOKE_SKIP_DEATH_TESTS) && !defined(_WIN32)
void invokePanicAbort() {
  static constexpr uint8_t message[] = "smoke panic";
  const zeno_runtime_panic_info info{
      ZENO_RUNTIME_RUNTIME_ABI_VERSION, 0, bytes(message, sizeof(message) - 1),
      testLocation()};
  zeno_runtime_panic_abort(&info);
}

void invokeOomAbort() {
  const zeno_runtime_oom_info info{ZENO_RUNTIME_RUNTIME_ABI_VERSION,
                                  0,
                                  zeno_runtime_layout{8192, 64},
                                  testLocation()};
  zeno_runtime_oom_abort(&info);
}

void invokePanicTrap() {
  static constexpr uint8_t message[] = "trap panic";
  const zeno_runtime_panic_info info{
      ZENO_RUNTIME_RUNTIME_ABI_VERSION, 0, bytes(message, sizeof(message) - 1),
      testLocation()};
  zeno_runtime_panic_trap(&info);
}

void invokeOomTrap() {
  const zeno_runtime_oom_info info{ZENO_RUNTIME_RUNTIME_ABI_VERSION,
                                  0,
                                  zeno_runtime_layout{16384, 128},
                                  testLocation()};
  zeno_runtime_oom_trap(&info);
}

struct ChildResult {
  int status;
  std::string standardError;
};

ChildResult runChild(void (*operation)()) {
  int errorPipe[2]{};
  assert(::pipe(errorPipe) == 0);
  const pid_t child = ::fork();
  assert(child >= 0);
  if (child == 0) {
    (void)::close(errorPipe[0]);
    assert(::dup2(errorPipe[1], STDERR_FILENO) == STDERR_FILENO);
    (void)::close(errorPipe[1]);
    operation();
    _exit(127);
  }

  (void)::close(errorPipe[1]);
  std::string standardError;
  char chunk[1024]{};
  for (;;) {
    const ssize_t count = ::read(errorPipe[0], chunk, sizeof(chunk));
    if (count > 0) {
      standardError.append(chunk, static_cast<size_t>(count));
      continue;
    }
    if (count < 0 && errno == EINTR) {
      continue;
    }
    assert(count == 0);
    break;
  }
  (void)::close(errorPipe[0]);

  int status = 0;
  while (::waitpid(child, &status, 0) < 0) {
    assert(errno == EINTR);
  }
  return ChildResult{status, standardError};
}

void expectAbort(void (*operation)(),
                 std::initializer_list<const char *> diagnostics) {
  const ChildResult result = runChild(operation);
  assert(WIFSIGNALED(result.status));
  assert(WTERMSIG(result.status) == SIGABRT);
  for (const char *diagnostic : diagnostics) {
    assert(result.standardError.find(diagnostic) != std::string::npos);
  }
}

void expectTrap(void (*operation)()) {
  const ChildResult result = runChild(operation);
  assert(WIFSIGNALED(result.status));
  const int signal = WTERMSIG(result.status);
  assert(signal == SIGILL || signal == SIGTRAP);
  assert(result.standardError.empty());
}
#endif

} // namespace

int main() {
  testAllocator();
  testThread();
  zeno_runtime_stack_frame frame{};
  assert(zeno_runtime_capture_stack(&frame, 1, ZENO_RUNTIME_STACK_NONE) == 0);
  assert(zeno_runtime_capture_stack(&frame, 1, ZENO_RUNTIME_STACK_ADDRESSES) == 1);
  assert(frame.address != 0 && frame.symbol.length == 0);
#if !defined(ZENO_RUNTIME_SMOKE_SKIP_DEATH_TESTS) && !defined(_WIN32)
  expectAbort(invokePanicAbort,
              {"zeno panic: smoke panic\n", "PanicInfo ABI: 1\n",
               "at tests/smoke.cpp:42:7 in runtime_smoke\n",
               "stack frames:\n", "frame #0 0x"});
  expectAbort(invokeOomAbort,
              {"zeno out of memory: size=8192 alignment=64\n",
               "at tests/smoke.cpp:42:7 in runtime_smoke\n",
               "stack frames:\n", "frame #0 0x"});
  expectTrap(invokePanicTrap);
  expectTrap(invokeOomTrap);
#endif
  std::puts("zeno runtime smoke test passed");
  return 0;
}
