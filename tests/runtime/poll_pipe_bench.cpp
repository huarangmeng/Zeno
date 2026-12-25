// Build with: c++ -std=c++17 poll_pipe_bench.cpp libzeno-runtime.a -pthread
// Run with its absolute path so the child can execute the same binary.
#include "include/extensions.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static double cpu_ms() {
#ifdef _WIN32
  FILETIME created, exited, kernel, user;
  assert(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user));
  auto ticks = [](FILETIME t) {
    return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
  };
  return (ticks(kernel) + ticks(user)) / 10000.0;
#else
  return 1000.0 * std::clock() / CLOCKS_PER_SEC;
#endif
}

static zeno_runtime_bytes bytes(const char *s) {
  return {reinterpret_cast<const uint8_t *>(s), std::strlen(s)};
}

int main(int argc, char **argv) {
  if (argc == 2 && std::strcmp(argv[1], "--echo-byte") == 0) {
    if (std::getchar() == EOF) return 1;
    return std::putchar('x') == EOF || std::fflush(stdout) != 0;
  }
  using Clock = std::chrono::steady_clock;
  for (bool reuse : {false, true}) {
    zeno_runtime_proc_command cmd{};
    cmd.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
    cmd.program = bytes(argv[0]);
    const auto arg = bytes("--echo-byte");
    cmd.args = &arg;
    cmd.arg_count = 1;
    zeno_runtime_process *proc = nullptr;
    zeno_runtime_file *in = nullptr, *out = nullptr, *err = nullptr;
    assert(zeno_runtime_proc_spawn(&cmd, 1 | 2, &proc, &in, &out, &err) == ZENO_RUNTIME_HOST_OK);
    zeno_runtime_poll_item item{out, 1, 0};
    uint64_t scratch;
    size_t ready;
    auto wait = [&](uint64_t timeout) {
      return reuse ? zeno_runtime_io_poll_with_scratch(&item, 1, timeout, &scratch, 1, &ready)
                   : zeno_runtime_io_poll(&item, 1, timeout, &ready);
    };
    const double before = cpu_ms();
    assert(wait(250000000) == ZENO_RUNTIME_HOST_OK && ready == 0);
    const double idle = cpu_ms() - before;
    // The child cannot exit until we send input. Nonblocking release must be
    // retryable; abandoning the process handle must not terminate the child.
    assert(zeno_runtime_proc_release(proc) == ZENO_RUNTIME_HOST_WOULD_BLOCK);
    if (reuse) {
      zeno_runtime_proc_abandon(proc);
      proc = nullptr;
    }
    size_t written;
    auto start = Clock::now();
    assert(zeno_runtime_io_file_write_parts(in, bytes("x").data, 1, &written) == ZENO_RUNTIME_HOST_OK && written == 1);
    assert(wait(5000000000ULL) == ZENO_RUNTIME_HOST_OK && ready == 1 && (item.revents & 1));
    auto usec = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    uint8_t byte;
    size_t count;
    assert(zeno_runtime_io_file_read(out, &byte, 1, &count) == ZENO_RUNTIME_HOST_OK && count == 1 && byte == 'x');
    assert(zeno_runtime_io_file_close(in) == ZENO_RUNTIME_HOST_OK);
    assert(zeno_runtime_io_file_close(out) == ZENO_RUNTIME_HOST_OK);
    zeno_runtime_proc_exit_status_status status{};
    if (proc) {
      assert(zeno_runtime_proc_wait(proc, &status) == ZENO_RUNTIME_HOST_OK && status.exit_code == 0);
      assert(zeno_runtime_proc_release(proc) == ZENO_RUNTIME_HOST_OK);
    }
    std::printf("scratch=%d idle_250ms_cpu_ms=%.3f pipe_roundtrip_us=%lld\n", int(reuse), idle,
                static_cast<long long>(usec));
  }
}
