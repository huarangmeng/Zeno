#include "extensions.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#ifndef _WIN32
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <sys/wait.h>
#include <thread>
#endif

namespace {

zeno_runtime_bytes bytes_of(std::string_view value) noexcept {
  return zeno_runtime_bytes{
      reinterpret_cast<const uint8_t *>(value.data()), value.size()};
}

std::string buffer_string(const zeno_runtime_host_buffer &buffer) noexcept {
  if (buffer.data == nullptr || buffer.length == 0) {
    return {};
  }
  return std::string(reinterpret_cast<const char *>(buffer.data), buffer.length);
}

void free_buffer(zeno_runtime_host_buffer *buffer) noexcept {
  zeno_runtime_host_buffer_free(buffer);
}

void testMemory() {
  void *zeroed = zeno_runtime_allocator_allocate_zeroed(256, 32);
  assert(zeroed != nullptr);
  assert((reinterpret_cast<uintptr_t>(zeroed) % 32) == 0);
  const auto *zero_bytes = static_cast<const uint8_t *>(zeroed);
  for (size_t i = 0; i < 256; ++i) {
    assert(zero_bytes[i] == 0);
  }
  zeno_runtime_allocator_deallocate(zeroed, 256, 32);
  assert(zeno_runtime_allocator_allocate_zeroed(0, 0) == nullptr);

  void *mapped = zeno_runtime_memory_map(4096, 1 | 2);
  assert(mapped != nullptr);
  static_cast<uint8_t *>(mapped)[0] = 0x5a;
  assert(zeno_runtime_memory_protect(mapped, 4096, 1) == ZENO_RUNTIME_HOST_OK);
  assert(static_cast<uint8_t *>(mapped)[0] == 0x5a);
  assert(zeno_runtime_memory_protect(mapped, 4096, 1 | 2) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_memory_unmap(mapped, 4096) == ZENO_RUNTIME_HOST_OK);
}

void testTimeAndRandom() {
  uint64_t start = 0;
  uint64_t end = 0;
  assert(zeno_runtime_time_monotonic_nanos(&start) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_time_sleep_nanos(3'000'000) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_time_monotonic_nanos(&end) == ZENO_RUNTIME_HOST_OK);
  assert(end >= start);
  assert(end - start >= 1'000'000);
  uint64_t wall_nanos = 0;
  assert(zeno_runtime_time_wall_unix_nanos(&wall_nanos) == ZENO_RUNTIME_HOST_OK);
  assert(wall_nanos > 1'700'000'000'000'000'000ULL);
  int32_t offset = 0;
  assert(zeno_runtime_time_local_offset_secs(&offset) == ZENO_RUNTIME_HOST_OK);
  assert(offset >= -86400 && offset <= 86400);

  uint8_t material[64]{};
  assert(zeno_runtime_random_fill(material, sizeof(material)) == ZENO_RUNTIME_HOST_OK);
  bool any_nonzero = false;
  for (uint8_t byte : material) {
    if (byte != 0) {
      any_nonzero = true;
    }
  }
  assert(any_nonzero);
  uint64_t random_value = 0;
  assert(zeno_runtime_random_u64(&random_value) == ZENO_RUNTIME_HOST_OK);
  assert(random_value != 0);
}

void testEnvironment(const std::string &temp_dir) {
  const std::string name = "ZENO_RUNTIME_EXT_TEST";
  const std::string value = "present";
  assert(zeno_runtime_env_set_var_parts(
             reinterpret_cast<const uint8_t *>(name.data()), name.size(),
             reinterpret_cast<const uint8_t *>(value.data()), value.size(), 1) ==
         ZENO_RUNTIME_HOST_OK);
  zeno_runtime_host_buffer fetched{};
  int32_t found = 0;
  assert(zeno_runtime_env_get_var(bytes_of(name), &fetched, &found) ==
         ZENO_RUNTIME_HOST_OK);
  assert(found == 1);
  assert(buffer_string(fetched) == value);
  free_buffer(&fetched);

  size_t count = 0;
  assert(zeno_runtime_env_count(&count) == ZENO_RUNTIME_HOST_OK);
  assert(count > 0);
  bool matched = false;
  for (size_t i = 0; i < count; ++i) {
    zeno_runtime_host_buffer key{};
    zeno_runtime_host_buffer entry_value{};
    int32_t present = 0;
    assert(zeno_runtime_env_entry(i, &key, &entry_value, &present) ==
           ZENO_RUNTIME_HOST_OK);
    if (present != 0 && buffer_string(key) == name &&
        buffer_string(entry_value) == value) {
      matched = true;
    }
    free_buffer(&key);
    free_buffer(&entry_value);
  }
  assert(matched);

  zeno_runtime_host_buffer snapshot{};
  assert(zeno_runtime_env_snapshot(&snapshot) == ZENO_RUNTIME_HOST_OK);
  std::string records = buffer_string(snapshot);
  free_buffer(&snapshot);
  size_t seen = 0;
  bool snapshot_matched = false;
  for (size_t pos = 0; pos < records.size(); ++seen) {
    auto end = records.find('\0', pos);
    assert(end != std::string::npos);
    snapshot_matched |= records.substr(pos, end - pos) == name + "=" + value;
    pos = end + 1;
  }
  assert(snapshot_matched && seen == count);

  assert(zeno_runtime_env_unset_var_parts(
             reinterpret_cast<const uint8_t *>(name.data()), name.size()) ==
         ZENO_RUNTIME_HOST_OK);
  found = 1;
  assert(zeno_runtime_env_get_var(bytes_of(name), &fetched, &found) ==
         ZENO_RUNTIME_HOST_OK);
  assert(found == 0);
  free_buffer(&fetched);

  zeno_runtime_host_buffer original{};
  assert(zeno_runtime_env_current_dir(&original) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_env_set_current_dir_parts(
             reinterpret_cast<const uint8_t *>(temp_dir.data()), temp_dir.size()) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_env_set_current_dir_parts(original.data, original.length) ==
         ZENO_RUNTIME_HOST_OK);
  free_buffer(&original);

  zeno_runtime_host_buffer executable{};
  assert(zeno_runtime_env_executable_path(&executable) == ZENO_RUNTIME_HOST_OK);
  assert(executable.length > 0);
  free_buffer(&executable);
}

void testFilesystem(const std::string &temp_dir) {
#ifdef _WIN32
  const std::string sep = "\\";
#else
  const std::string sep = "/";
#endif
  const std::string first = temp_dir + sep + "first.txt";
  const std::string second = temp_dir + sep + "second.txt";
  const std::string third = temp_dir + sep + "third.txt";
  const std::string symlink_path = temp_dir + sep + "link.txt";
  const std::string hardlink_path = temp_dir + sep + "hard.txt";

  const std::string payload = "hello";
  assert(zeno_runtime_fs_write_all(bytes_of(first), bytes_of(payload)) ==
         ZENO_RUNTIME_HOST_OK);
  zeno_runtime_file_stat file_stat{};
  assert(zeno_runtime_fs_stat_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(), &file_stat) ==
         ZENO_RUNTIME_HOST_OK);
  assert(file_stat.kind == ZENO_RUNTIME_FILE_KIND_FILE);
  assert(file_stat.size == payload.size());
  assert(file_stat.nlink >= 1);
  assert((file_stat.mode & 0777) != 0);
  assert(file_stat.modified_unix_secs > 0);

  assert(zeno_runtime_fs_copy_file_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(),
             reinterpret_cast<const uint8_t *>(second.data()), second.size(), 0) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_rename_no_replace_parts(
             reinterpret_cast<const uint8_t *>(second.data()), second.size(),
             reinterpret_cast<const uint8_t *>(third.data()), third.size()) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_rename_no_replace_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(),
             reinterpret_cast<const uint8_t *>(third.data()), third.size()) ==
         ZENO_RUNTIME_HOST_ALREADY_EXISTS);

  assert(zeno_runtime_fs_hard_link_parts(
             reinterpret_cast<const uint8_t *>(third.data()), third.size(),
             reinterpret_cast<const uint8_t *>(hardlink_path.data()), hardlink_path.size()) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_stat_parts(
             reinterpret_cast<const uint8_t *>(hardlink_path.data()), hardlink_path.size(),
             &file_stat) == ZENO_RUNTIME_HOST_OK);
  assert(file_stat.nlink >= 2);

  const int32_t symlink_status = zeno_runtime_fs_symlink_parts(
      reinterpret_cast<const uint8_t *>(first.data()), first.size(),
      reinterpret_cast<const uint8_t *>(symlink_path.data()), symlink_path.size());
#ifndef _WIN32
  assert(symlink_status == ZENO_RUNTIME_HOST_OK);
#else
  assert(symlink_status == ZENO_RUNTIME_HOST_OK ||
         symlink_status == ZENO_RUNTIME_HOST_PERMISSION_DENIED ||
         symlink_status == ZENO_RUNTIME_HOST_SYSTEM_ERROR ||
         symlink_status == ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
#endif
  if (symlink_status == ZENO_RUNTIME_HOST_OK) {
    zeno_runtime_host_buffer target{};
    assert(zeno_runtime_fs_read_link_parts(
               reinterpret_cast<const uint8_t *>(symlink_path.data()), symlink_path.size(),
               &target) == ZENO_RUNTIME_HOST_OK);
    assert(buffer_string(target) == first);
    free_buffer(&target);
  }

  assert(zeno_runtime_fs_chmod_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(), 0600) ==
         ZENO_RUNTIME_HOST_OK);
#ifndef _WIN32
  assert(zeno_runtime_fs_stat_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(), &file_stat) ==
         ZENO_RUNTIME_HOST_OK);
  assert((file_stat.mode & 0777) == 0600);
#endif
  assert(zeno_runtime_fs_set_times_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(),
             1000000000, 1000000100) == ZENO_RUNTIME_HOST_OK);
#ifndef _WIN32
  assert(zeno_runtime_fs_stat_parts(
             reinterpret_cast<const uint8_t *>(first.data()), first.size(), &file_stat) ==
         ZENO_RUNTIME_HOST_OK);
  assert(file_stat.modified_unix_secs == 1000000100);
  assert(file_stat.accessed_unix_secs == 1000000000);
#endif
  assert(zeno_runtime_fs_sync_dir_parts(
             reinterpret_cast<const uint8_t *>(temp_dir.data()), temp_dir.size()) ==
         ZENO_RUNTIME_HOST_OK);

  zeno_runtime_host_buffer temp_file_path{};
  assert(zeno_runtime_fs_temp_file(&temp_file_path) == ZENO_RUNTIME_HOST_OK);
  assert(temp_file_path.length > 0);
  assert(zeno_runtime_fs_remove_file_parts(temp_file_path.data, temp_file_path.length) ==
         ZENO_RUNTIME_HOST_OK);
  free_buffer(&temp_file_path);

  if (symlink_status == ZENO_RUNTIME_HOST_OK) {
    assert(zeno_runtime_fs_remove_file(bytes_of(symlink_path)) == ZENO_RUNTIME_HOST_OK);
  }
  assert(zeno_runtime_fs_remove_file(bytes_of(hardlink_path)) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_remove_file(bytes_of(third)) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_remove_file(bytes_of(first)) == ZENO_RUNTIME_HOST_OK);
}

void testFileIO(const std::string &temp_dir) {
  const std::string path = temp_dir + "/io.txt";
  zeno_runtime_file *file = nullptr;
  assert(zeno_runtime_io_file_open_mode(
             reinterpret_cast<const uint8_t *>(path.data()), path.size(),
             1 | 2 | 4 | 8, &file) == ZENO_RUNTIME_HOST_OK);
  const std::string payload = "hello";
  size_t written = 0;
  assert(zeno_runtime_io_file_write_parts(
             file, reinterpret_cast<const uint8_t *>(payload.data()), payload.size(),
             &written) == ZENO_RUNTIME_HOST_OK);
  assert(written == payload.size());
  assert(zeno_runtime_io_file_sync(file) == ZENO_RUNTIME_HOST_OK);

  uint64_t position = 99;
  assert(zeno_runtime_io_file_seek(file, 0, 0, &position) == ZENO_RUNTIME_HOST_OK);
  assert(position == 0);
  uint8_t buffer[16]{};
  size_t read_count = 0;
  assert(zeno_runtime_io_file_read(file, buffer, sizeof(buffer), &read_count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(read_count == payload.size());
  assert(std::memcmp(buffer, payload.data(), payload.size()) == 0);

  assert(zeno_runtime_io_file_truncate(file, 2) == ZENO_RUNTIME_HOST_OK);
  uint64_t size = 0;
  assert(zeno_runtime_io_file_seek(file, 0, 2, &size) == ZENO_RUNTIME_HOST_OK);
  assert(size == 2);

  zeno_runtime_poll_item item{file, 1, 0};
  size_t ready = 0;
  assert(zeno_runtime_io_poll(&item, 1, 0, &ready) == ZENO_RUNTIME_HOST_OK);
  assert(ready == 1);
  assert((item.revents & 1) != 0);
  zeno_runtime_poll_item many[33];
  uint64_t scratch[33];
  zeno_runtime_file *opened[33]{};
  for (size_t i = 0; i < 33; ++i) {
    assert(zeno_runtime_io_file_open_mode(
        reinterpret_cast<const uint8_t *>(path.data()), path.size(), 1, &opened[i]) ==
        ZENO_RUNTIME_HOST_OK);
    many[i] = {opened[i], 1, 0};
  }
  for (size_t n : {32u, 33u}) {
    assert(zeno_runtime_io_poll(many, n, 0, &ready) == ZENO_RUNTIME_HOST_OK && ready == n);
    assert(zeno_runtime_io_poll_with_scratch(many, n, 0, scratch, n, &ready) ==
           ZENO_RUNTIME_HOST_OK && ready == n);
  }
  assert(zeno_runtime_io_poll_with_scratch(many, 33, 0, scratch, 32, &ready) !=
         ZENO_RUNTIME_HOST_OK && ready == 0);
  for (auto *f : opened) assert(zeno_runtime_io_file_close(f) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);

  assert(zeno_runtime_io_file_open_mode(
             reinterpret_cast<const uint8_t *>(path.data()), path.size(),
             2 | 16, &file) == ZENO_RUNTIME_HOST_OK);
  const std::string tail = "LL";
  written = 0;
  assert(zeno_runtime_io_file_write_parts(
             file, reinterpret_cast<const uint8_t *>(tail.data()), tail.size(),
             &written) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);

  zeno_runtime_host_buffer contents{};
  assert(zeno_runtime_fs_read_all(bytes_of(path), &contents) ==
         ZENO_RUNTIME_HOST_OK);
  assert(buffer_string(contents) == "heLL");
  free_buffer(&contents);
  assert(zeno_runtime_io_file_open_mode(
             reinterpret_cast<const uint8_t *>(path.data()), path.size(),
             2 | 32, &file) == ZENO_RUNTIME_HOST_ALREADY_EXISTS);
  assert(zeno_runtime_fs_remove_file(bytes_of(path)) == ZENO_RUNTIME_HOST_OK);
}

struct ThreadContext {
  uint64_t key;
  void *main_value;
  void *thread_value;
  void *seen_inside;
};

void thread_body(void *raw) noexcept {
  auto *context = static_cast<ThreadContext *>(raw);
  assert(zeno_runtime_thread_tls_get(context->key) == nullptr);
  assert(zeno_runtime_thread_tls_set(context->key, context->thread_value) ==
         ZENO_RUNTIME_THREAD_OK);
  context->seen_inside = zeno_runtime_thread_tls_get(context->key);
  assert(context->seen_inside == context->thread_value);
}

struct BarrierContext {
  zeno_runtime_barrier *barrier;
  int32_t serial;
};

void barrier_thread_body(void *raw) noexcept {
  auto *context = static_cast<BarrierContext *>(raw);
  assert(zeno_runtime_barrier_wait(context->barrier, &context->serial) ==
         ZENO_RUNTIME_SYNC_OK);
}

void testThreadAndSync() {
  uint64_t identity = 0;
  assert(zeno_runtime_thread_current_id(&identity) == ZENO_RUNTIME_THREAD_OK);
  assert(identity != 0);
  assert(zeno_runtime_thread_yield() == ZENO_RUNTIME_THREAD_OK);

  uint64_t key = 0;
  assert(zeno_runtime_thread_tls_create(&key) == ZENO_RUNTIME_THREAD_OK);
  int marker_a = 1;
  int marker_b = 2;
  ThreadContext context{key, &marker_a, &marker_b, nullptr};
  assert(zeno_runtime_thread_tls_set(key, &marker_a) == ZENO_RUNTIME_THREAD_OK);
  zeno_runtime_thread *thread = nullptr;
  assert(zeno_runtime_thread_spawn(&thread_body, &context, &thread) ==
         ZENO_RUNTIME_THREAD_OK);
  assert(zeno_runtime_thread_join(thread) == ZENO_RUNTIME_THREAD_OK);
  assert(context.seen_inside == &marker_b);
  assert(zeno_runtime_thread_tls_get(key) == &marker_a);
  assert(zeno_runtime_thread_tls_delete(key) == ZENO_RUNTIME_THREAD_OK);

  zeno_runtime_rwlock *rwlock = nullptr;
  assert(zeno_runtime_rwlock_create(&rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_lock_read(rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_try_lock_read(rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_unlock_read(rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_unlock_read(rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_lock_write(rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_try_lock_write(rwlock) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_rwlock_unlock_write(rwlock) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_rwlock_destroy(rwlock) == ZENO_RUNTIME_SYNC_OK);

  zeno_runtime_semaphore *semaphore = nullptr;
  assert(zeno_runtime_semaphore_create(&semaphore, 0, 2) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_try_wait(semaphore) == ZENO_RUNTIME_SYNC_BUSY);
  assert(zeno_runtime_semaphore_wait_timeout(semaphore, 5) == ZENO_RUNTIME_SYNC_TIMEOUT);
  assert(zeno_runtime_semaphore_post(semaphore) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_wait(semaphore) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_post(semaphore) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_post(semaphore) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_post(semaphore) == ZENO_RUNTIME_SYNC_RESOURCE_UNAVAILABLE);
  assert(zeno_runtime_semaphore_try_wait(semaphore) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_try_wait(semaphore) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_semaphore_destroy(semaphore) == ZENO_RUNTIME_SYNC_OK);

  zeno_runtime_barrier *barrier = nullptr;
  assert(zeno_runtime_barrier_create(&barrier, 1) == ZENO_RUNTIME_SYNC_OK);
  int32_t serial = 0;
  assert(zeno_runtime_barrier_wait(barrier, &serial) == ZENO_RUNTIME_SYNC_OK);
  assert(serial == 1);
  assert(zeno_runtime_barrier_destroy(barrier) == ZENO_RUNTIME_SYNC_OK);

  zeno_runtime_barrier *pair_barrier = nullptr;
  assert(zeno_runtime_barrier_create(&pair_barrier, 2) == ZENO_RUNTIME_SYNC_OK);
  BarrierContext barrier_ctx{pair_barrier, -1};
  zeno_runtime_thread *barrier_thread = nullptr;
  assert(zeno_runtime_thread_spawn(&barrier_thread_body, &barrier_ctx, &barrier_thread) ==
         ZENO_RUNTIME_THREAD_OK);
  int32_t main_serial = -1;
  assert(zeno_runtime_barrier_wait(pair_barrier, &main_serial) == ZENO_RUNTIME_SYNC_OK);
  assert(zeno_runtime_thread_join(barrier_thread) == ZENO_RUNTIME_THREAD_OK);
  assert((main_serial == 1 && barrier_ctx.serial == 0) ||
         (main_serial == 0 && barrier_ctx.serial == 1));
  assert(zeno_runtime_barrier_destroy(pair_barrier) == ZENO_RUNTIME_SYNC_OK);
}

#ifndef _WIN32
void testPosixProcesses() {
  zeno_runtime_process *process = nullptr;
  zeno_runtime_file *stdin_file = nullptr;
  zeno_runtime_file *stdout_file = nullptr;
  zeno_runtime_file *stderr_file = nullptr;
  // Observe reaping without reaping the child ourselves. Hold stdin open
  // until after abandon so a running child must take the background path.
  const zeno_runtime_bytes gated_args[] = {bytes_of("-c"), bytes_of("echo $$; read line")};
  zeno_runtime_proc_command gated{};
  gated.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
  gated.program = bytes_of("/bin/sh");
  gated.args = gated_args;
  gated.arg_count = 2;
  assert(zeno_runtime_proc_spawn(&gated, 1 | 2, &process, &stdin_file, &stdout_file,
                                 &stderr_file) == ZENO_RUNTIME_HOST_OK);
  std::string pid_text;
  while (pid_text.size() < 32) {
    uint8_t ch;
    size_t received = 0;
    assert(zeno_runtime_io_file_read(stdout_file, &ch, 1, &received) == ZENO_RUNTIME_HOST_OK && received == 1);
    if (ch == '\n') break;
    pid_text.push_back(static_cast<char>(ch));
  }
  auto pid = static_cast<pid_t>(std::stol(pid_text));
  assert(pid > 0 && zeno_runtime_proc_release(process) == ZENO_RUNTIME_HOST_WOULD_BLOCK);
  zeno_runtime_proc_abandon(process);
  assert(zeno_runtime_io_file_close(stdin_file) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(stdout_file) == ZENO_RUNTIME_HOST_OK);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    siginfo_t info{};
    int result = waitid(P_PID, pid, &info, WNOHANG | WEXITED | WNOWAIT);
    if (result == -1 && errno == ECHILD) break;
    assert(result == 0 || (result == -1 && errno == EINTR));
    assert(std::chrono::steady_clock::now() < deadline);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  process = nullptr;
  stdin_file = stdout_file = stderr_file = nullptr;
  const zeno_runtime_bytes args[] = {bytes_of("-c"), bytes_of("cat")};
  const zeno_runtime_proc_command cat_command = {
      ZENO_RUNTIME_HOST_OS_ABI_VERSION,
      0,
      bytes_of("/bin/sh"),
      args,
      2,
      bytes_of(""),
      nullptr,
      0,
      0,
      0,
  };
  assert(zeno_runtime_proc_spawn(&cat_command, 1 | 2, &process, &stdin_file,
                                 &stdout_file, &stderr_file) == ZENO_RUNTIME_HOST_OK);
  assert(process != nullptr && stdin_file != nullptr && stdout_file != nullptr);
  assert(stderr_file == nullptr);
  const std::string input = "ping\n";
  size_t written = 0;
  assert(zeno_runtime_io_file_write_parts(
             stdin_file, reinterpret_cast<const uint8_t *>(input.data()),
             input.size(), &written) == ZENO_RUNTIME_HOST_OK);
  assert(written == input.size());
  assert(zeno_runtime_io_file_close(stdin_file) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_poll_item item{stdout_file, 1, 0};
  size_t ready = 0;
  assert(zeno_runtime_io_poll(&item, 1, 2'000'000'000ULL, &ready) ==
         ZENO_RUNTIME_HOST_OK);
  assert(ready == 1);
  uint8_t buffer[16]{};
  size_t count = 0;
  assert(zeno_runtime_io_file_read(stdout_file, buffer, sizeof(buffer), &count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(count == input.size());
  assert(std::memcmp(buffer, input.data(), input.size()) == 0);
  assert(zeno_runtime_io_file_close(stdout_file) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_proc_exit_status_status exit_info{};
  assert(zeno_runtime_proc_wait(process, &exit_info) == ZENO_RUNTIME_HOST_OK);
  assert(exit_info.exit_code == 0);
  assert(exit_info.has_signal == 0);
  assert(zeno_runtime_proc_release(process) == ZENO_RUNTIME_HOST_OK);

  const zeno_runtime_bytes exit_args[] = {bytes_of("-c"), bytes_of("exit 7")};
  const zeno_runtime_proc_command exit_command = {
      ZENO_RUNTIME_HOST_OS_ABI_VERSION, 0, bytes_of("/bin/sh"), exit_args, 2,
      bytes_of(""), nullptr, 0, 0, 0,
  };
  process = nullptr;
  stdin_file = nullptr;
  stdout_file = nullptr;
  stderr_file = nullptr;
  assert(zeno_runtime_proc_spawn(&exit_command, 16 | 32, &process, &stdin_file,
                                 &stdout_file, &stderr_file) == ZENO_RUNTIME_HOST_OK);
  assert(stdin_file == nullptr && stdout_file == nullptr && stderr_file == nullptr);
  exit_info = {};
  assert(zeno_runtime_proc_wait(process, &exit_info) == ZENO_RUNTIME_HOST_OK);
  assert(exit_info.exit_code == 7);
  assert(zeno_runtime_proc_release(process) == ZENO_RUNTIME_HOST_OK);

  const zeno_runtime_bytes sleep_args[] = {bytes_of("-c"), bytes_of("sleep 5")};
  const zeno_runtime_proc_command sleep_command = {
      ZENO_RUNTIME_HOST_OS_ABI_VERSION, 0, bytes_of("/bin/sh"), sleep_args, 2,
      bytes_of(""), nullptr, 0, 0, 0,
  };
  process = nullptr;
  stdin_file = nullptr;
  stdout_file = nullptr;
  stderr_file = nullptr;
  assert(zeno_runtime_proc_spawn(&sleep_command, 16 | 32, &process, &stdin_file,
                                 &stdout_file, &stderr_file) == ZENO_RUNTIME_HOST_OK);
  exit_info = {};
  assert(zeno_runtime_proc_try_wait(process, &exit_info) == ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(zeno_runtime_proc_kill(process, 9) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_proc_wait(process, &exit_info) == ZENO_RUNTIME_HOST_OK);
  assert(exit_info.has_signal == 1);
  assert(exit_info.signal_number == 9);
  assert(zeno_runtime_proc_release(process) == ZENO_RUNTIME_HOST_OK);
}
#endif

void testSignalValidation() {
  assert(zeno_runtime_signal_set_default(0) == ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_signal_set_ignore(0) == ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_signal_raise(0) == ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
}

void testD0HostExtensions(const std::string &temp_dir) {
  // Allocator cache drain & host resource queries.
  zeno_runtime_allocator_drain_thread_cache();
  assert(zeno_runtime_os_available_parallelism() >= 1);
  const size_t ps = zeno_runtime_os_page_size();
  assert(ps >= 4096 && (ps & (ps - 1)) == 0);
  zeno_runtime_memory_stats stats{};
  assert(zeno_runtime_os_process_memory_info(&stats) == ZENO_RUNTIME_HOST_OK);
  assert(stats.rss_bytes > 0);
  assert(stats.peak_rss_bytes >= stats.rss_bytes);
  const int32_t purged = zeno_runtime_os_release_unused_memory();
  assert(purged == 0 || purged == 1);

  // Anonymous & named shared memory.
  void *anon_h = nullptr;
  uint8_t *anon_base = nullptr;
  assert(zeno_runtime_os_shm_create_anonymous(4096, &anon_h, &anon_base) ==
         ZENO_RUNTIME_HOST_OK);
  assert(anon_h != nullptr && anon_base != nullptr);
  anon_base[0] = 0x5A;
  anon_base[4095] = 0xA5;
  assert(anon_base[0] == 0x5A && anon_base[4095] == 0xA5);
  assert(zeno_runtime_os_shm_close(anon_h, 0) == ZENO_RUNTIME_HOST_OK);

  const uint64_t self_pid = zeno_runtime_proc_process_id();
  const std::string shm_name =
      "/z_smk_" + std::to_string(self_pid % 1000000ULL);
  (void)zeno_runtime_os_shm_unlink(
      reinterpret_cast<const uint8_t *>(shm_name.data()), shm_name.size());
  void *shm_w = nullptr;
  uint8_t *shm_w_base = nullptr;
  assert(zeno_runtime_os_shm_create(
             reinterpret_cast<const uint8_t *>(shm_name.data()),
             shm_name.size(), 4096, 1, &shm_w, &shm_w_base) ==
         ZENO_RUNTIME_HOST_OK);
  assert(shm_w != nullptr && shm_w_base != nullptr);
  const char msg[] = "zeno-shm-d0";
  std::memcpy(shm_w_base, msg, sizeof(msg));

  void *shm_r = nullptr;
  uint8_t *shm_r_base = nullptr;
  assert(zeno_runtime_os_shm_open(
             reinterpret_cast<const uint8_t *>(shm_name.data()),
             shm_name.size(), 4096, 1, &shm_r, &shm_r_base) ==
         ZENO_RUNTIME_HOST_OK);
  assert(shm_r != nullptr && shm_r_base != nullptr);
  assert(std::memcmp(shm_r_base, msg, sizeof(msg)) == 0);
  assert(zeno_runtime_os_shm_close(shm_r, 0) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_os_shm_close(shm_w, 1) == ZENO_RUNTIME_HOST_OK);

  // File locking (exclusive, non-blocking contention, shared, unlock).
  const std::string lock_path = temp_dir + "/d0.lock";
  zeno_runtime_file *f1 = nullptr;
  zeno_runtime_file *f2 = nullptr;
  assert(zeno_runtime_io_file_open_mode(
             reinterpret_cast<const uint8_t *>(lock_path.data()),
             lock_path.size(), 1 | 2 | 4, &f1) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_open_mode(
             reinterpret_cast<const uint8_t *>(lock_path.data()),
             lock_path.size(), 1 | 2, &f2) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_lock(f1, 2 | 4) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_lock(f2, 2 | 4) == ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(zeno_runtime_io_file_lock(f2, 1 | 4) == ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(zeno_runtime_io_file_unlock(f1) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_lock(f1, 1 | 4) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_lock(f2, 1 | 4) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_unlock(f2) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_unlock(f1) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(f2) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(f1) == ZENO_RUNTIME_HOST_OK);

  // PID liveness probe.
  int32_t alive = 0;
  assert(zeno_runtime_proc_is_alive(self_pid, &alive) == ZENO_RUNTIME_HOST_OK);
  assert(alive == 1);
  assert(zeno_runtime_proc_is_alive(0, &alive) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

#ifndef _WIN32
  // Process group launch (flag 64) + pid + killGroup.
  const zeno_runtime_bytes grp_args[] = {bytes_of("-c"), bytes_of("sleep 10")};
  const zeno_runtime_proc_command grp_cmd = {
      ZENO_RUNTIME_HOST_OS_ABI_VERSION, 0, bytes_of("/bin/sh"), grp_args, 2,
      bytes_of(""), nullptr, 0, 0, 0,
  };
  zeno_runtime_process *grp_proc = nullptr;
  zeno_runtime_file *g_in = nullptr;
  zeno_runtime_file *g_out = nullptr;
  zeno_runtime_file *g_err = nullptr;
  assert(zeno_runtime_proc_spawn(&grp_cmd, 16 | 32 | 64, &grp_proc, &g_in,
                                 &g_out, &g_err) == ZENO_RUNTIME_HOST_OK);
  const uint64_t child_pid = zeno_runtime_proc_pid(grp_proc);
  assert(child_pid > 0 && child_pid != self_pid);
  assert(zeno_runtime_proc_is_alive(child_pid, &alive) == ZENO_RUNTIME_HOST_OK);
  assert(alive == 1);
  assert(zeno_runtime_proc_kill_group(grp_proc, 9) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_proc_exit_status_status grp_exit{};
  assert(zeno_runtime_proc_wait(grp_proc, &grp_exit) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_proc_release(grp_proc) == ZENO_RUNTIME_HOST_OK);

  // Graceful shutdown signal watcher via self-pipe + raise(SIGTERM).
  assert(zeno_runtime_signal_shutdown_subscribe() == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_signal_shutdown_reset();
  assert(zeno_runtime_signal_shutdown_poll() == 0);
  int32_t out_sig = 0;
  assert(zeno_runtime_signal_shutdown_wait_timeout(0, &out_sig) ==
         ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(zeno_runtime_signal_raise(15) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_signal_shutdown_wait_timeout(2'000'000'000ULL,
                                                   &out_sig) ==
         ZENO_RUNTIME_HOST_OK);
  assert(out_sig == 15);
  assert(zeno_runtime_signal_shutdown_poll() == 15);
  zeno_runtime_signal_shutdown_reset();
  assert(zeno_runtime_signal_shutdown_poll() == 0);
  assert(zeno_runtime_signal_shutdown_unsubscribe() == ZENO_RUNTIME_HOST_OK);
#endif

  // Native FileWatcher smoke: create + wait for file creation event + remove + close.
  const std::string watch_dir = temp_dir + "/watch_root";
  assert(zeno_runtime_fs_create_dir(bytes_of(watch_dir)) == ZENO_RUNTIME_HOST_OK);
  void *watcher = nullptr;
  assert(zeno_runtime_fs_watch_create(&watcher) == ZENO_RUNTIME_HOST_OK);
  assert(watcher != nullptr);
  uint64_t wid = 0;
  assert(zeno_runtime_fs_watch_add(
             watcher, reinterpret_cast<const uint8_t *>(watch_dir.data()),
             watch_dir.size(), 1, &wid) == ZENO_RUNTIME_HOST_OK);
  assert(wid > 0);
  // Brief pause so FSEvents/inotify stream is fully armed before creating file.
  zeno_runtime_time_sleep_nanos(50'000'000ULL);
  const std::string watched_file = watch_dir + "/hello.txt";
  assert(zeno_runtime_fs_write_all(bytes_of(watched_file), bytes_of("abc")) ==
         ZENO_RUNTIME_HOST_OK);
  zeno_runtime_watch_event ev{};
  bool saw_hello = false;
  for (int attempt = 0; attempt < 20 && !saw_hello; ++attempt) {
    int32_t wrc =
        zeno_runtime_fs_watch_wait_next(watcher, 250'000'000ULL, &ev);
    if (wrc == ZENO_RUNTIME_HOST_OK) {
      std::string ev_path = buffer_string(ev.path);
      if (ev.watch_id == wid && ev_path.find("hello.txt") != std::string::npos) {
        saw_hello = true;
      }
      zeno_runtime_fs_watch_event_free(&ev);
    }
  }
  assert(saw_hello);
  assert(zeno_runtime_fs_watch_remove(watcher, wid) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_watch_close(watcher) == ZENO_RUNTIME_HOST_OK);
}

} // namespace

int main() {
  testMemory();
  testTimeAndRandom();
  testSignalValidation();

  zeno_runtime_host_buffer temp{};
  assert(zeno_runtime_fs_temp_directory(&temp) == ZENO_RUNTIME_HOST_OK);
  assert(temp.length > 0);
  const std::string temp_dir = buffer_string(temp);
  free_buffer(&temp);

  testEnvironment(temp_dir);
  testFilesystem(temp_dir);
  testFileIO(temp_dir);
  testThreadAndSync();
#ifndef _WIN32
  testPosixProcesses();
#endif
  testD0HostExtensions(temp_dir);
  assert(zeno_runtime_fs_remove_dir_all(bytes_of(temp_dir)) == ZENO_RUNTIME_HOST_OK);
  std::printf("zeno runtime host extensions smoke test passed\n");
  return 0;
}
