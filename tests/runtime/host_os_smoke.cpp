#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "host_os.h"

#include <cassert>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>

#if defined(__APPLE__)
#include <chrono>
#include <condition_variable>
#include <malloc/malloc.h>
#include <mutex>
#include <thread>
#endif

#include <fcntl.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static thread_local int injectedSyncError;
static thread_local unsigned injectedSyncCalls;
static thread_local bool expectPrivateSyncDescriptor;
static thread_local size_t maximumReallocation;
static thread_local unsigned rejectedReallocations;

extern "C" void *fakeRealloc(void *, size_t)
#if defined(__APPLE__)
    __asm__("_realloc");
#else
    __asm__("realloc");
#endif

extern "C" void *fakeRealloc(void *pointer, size_t size) {
  if (maximumReallocation != 0 && size > maximumReallocation) {
    ++rejectedReallocations;
    errno = ENOMEM;
    return nullptr;
  }
  const auto realRealloc =
      reinterpret_cast<void *(*)(void *, size_t)>(::dlsym(RTLD_NEXT, "realloc"));
  assert(realRealloc != nullptr);
  return realRealloc(pointer, size);
}

#if defined(__APPLE__)
static thread_local bool failNextAllocation;

extern "C" void *fakeMalloc(size_t) __asm__("_malloc");

extern "C" void *fakeMalloc(size_t size) {
  if (failNextAllocation) {
    failNextAllocation = false;
    errno = ENOMEM;
    return nullptr;
  }
  return ::malloc_zone_malloc(::malloc_default_zone(), size);
}

static std::mutex launchTestMutex;
static std::condition_variable launchTestEvent;
static bool firstPipePending;
static bool releaseFirstPipe;
static bool secondLaunchStarted;
static bool secondPipeEntered;
static thread_local int launchTestRole;

extern "C" int pipe(int fds[2]) {
  const auto realPipe = reinterpret_cast<int (*)(int *)>(::dlsym(RTLD_NEXT, "pipe"));
  assert(realPipe != nullptr);
  const int result = realPipe(fds);
  if (result == 0 && launchTestRole != 0) {
    std::unique_lock lock(launchTestMutex);
    if (launchTestRole == 1) {
      firstPipePending = true;
      launchTestEvent.notify_all();
      launchTestEvent.wait(lock, [] { return releaseFirstPipe; });
    } else {
      secondPipeEntered = true;
      launchTestEvent.notify_all();
    }
    launchTestRole = 0;
  }
  return result;
}
#endif

extern "C" int fsync(int fd) {
  if (expectPrivateSyncDescriptor) {
    const int flags = ::fcntl(fd, F_GETFD);
    assert(flags >= 0 && (flags & FD_CLOEXEC) != 0);
  }
  if (injectedSyncError != 0) {
    ++injectedSyncCalls;
    errno = injectedSyncError;
    injectedSyncError = 0;
    return -1;
  }
  const auto realSync = reinterpret_cast<int (*)(int)>(::dlsym(RTLD_NEXT, "fsync"));
  assert(realSync != nullptr);
  return realSync(fd);
}

static_assert(ZENO_RUNTIME_HOST_OS_ABI_VERSION == 1u);
static_assert(std::is_standard_layout_v<zeno_runtime_host_buffer>);
static_assert(std::is_standard_layout_v<zeno_runtime_file_metadata>);
static_assert(std::is_standard_layout_v<zeno_runtime_dir_entry>);
static_assert(std::is_standard_layout_v<zeno_runtime_dir_list>);
static_assert(std::is_standard_layout_v<zeno_runtime_proc_env_entry>);
static_assert(std::is_standard_layout_v<zeno_runtime_proc_command>);
static_assert(std::is_standard_layout_v<zeno_runtime_proc_result>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_file_metadata>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_proc_result>);

namespace {

zeno_runtime_bytes byteView(const char *text) noexcept {
  return zeno_runtime_bytes{
      reinterpret_cast<const uint8_t *>(text), std::strlen(text)};
}

zeno_runtime_bytes byteView(const std::string &text) noexcept {
  return zeno_runtime_bytes{
      reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

std::string textOf(const zeno_runtime_host_buffer &buffer) {
  if (buffer.length == 0) {
    return std::string();
  }
  assert(buffer.data != nullptr);
  return std::string(reinterpret_cast<const char *>(buffer.data),
                     buffer.length);
}

void assertZeroedBuffer(const zeno_runtime_host_buffer &buffer) {
  assert(buffer.data == nullptr);
  assert(buffer.length == 0);
  assert(buffer.capacity == 0);
}

void poisonBuffer(zeno_runtime_host_buffer *buffer) {
  buffer->data = reinterpret_cast<uint8_t *>(uintptr_t{1});
  buffer->length = 42;
  buffer->capacity = 42;
}

void poisonResult(zeno_runtime_proc_result *result) {
  result->exit_code = 9;
  result->has_signal = 1;
  result->signal_number = 9;
  result->reserved = 7;
  poisonBuffer(&result->stdout_bytes);
  poisonBuffer(&result->stderr_bytes);
}

std::string joinPath(const std::string &base, const std::string &name) {
  if (!base.empty() && base.back() == '/') {
    return base + name;
  }
  return base + "/" + name;
}

std::string makeSmokeRoot() {
  std::string base = "/tmp";
  zeno_runtime_host_buffer temporaryDirectory{};
  int32_t found = 0;
  if (zeno_runtime_env_get_var(byteView("TMPDIR"), &temporaryDirectory,
                              &found) == ZENO_RUNTIME_HOST_OK &&
      found != 0) {
    const std::string configured = textOf(temporaryDirectory);
    if (!configured.empty()) {
      base = configured;
      while (base.size() > 1 && base.back() == '/') {
        base.pop_back();
      }
    }
  }
  zeno_runtime_host_buffer_free(&temporaryDirectory);

  uint64_t nanoseconds = 0;
  assert(zeno_runtime_time_monotonic_nanos(&nanoseconds) ==
         ZENO_RUNTIME_HOST_OK);
  const std::string root =
      base + "/zeno-host-os-smoke-" +
      std::to_string(static_cast<long long>(::getpid())) + "-" +
      std::to_string(static_cast<unsigned long long>(nanoseconds));
  assert(zeno_runtime_fs_create_dir_all(byteView(root)) ==
         ZENO_RUNTIME_HOST_OK);
  return root;
}

void testBufferFree() {
  zeno_runtime_host_buffer_free(nullptr);
  zeno_runtime_host_buffer buffer{};
  zeno_runtime_host_buffer_free(&buffer);
  assertZeroedBuffer(buffer);
}

void testStandardInput() {
  size_t count = 99;
  assert(zeno_runtime_io_read_stdin(nullptr, 0, &count) == ZENO_RUNTIME_HOST_OK);
  assert(count == 0);
  assert(zeno_runtime_io_read_stdin(nullptr, 1, &count) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  const int saved = ::dup(STDIN_FILENO);
  int pipeEnds[2];
  assert(::pipe(pipeEnds) == 0);
  assert(::write(pipeEnds[1], "abc", 3) == 3);
  assert(::close(pipeEnds[1]) == 0);
  if (pipeEnds[0] != STDIN_FILENO) {
    assert(::dup2(pipeEnds[0], STDIN_FILENO) == STDIN_FILENO);
    assert(::close(pipeEnds[0]) == 0);
  }
  uint8_t bytes[2];
  assert(zeno_runtime_io_read_stdin(bytes, sizeof(bytes), &count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(count == 2 && bytes[0] == 'a' && bytes[1] == 'b');
  assert(zeno_runtime_io_read_stdin(bytes, sizeof(bytes), &count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(count == 1 && bytes[0] == 'c');
  assert(zeno_runtime_io_read_stdin(bytes, sizeof(bytes), &count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(count == 0);
  assert(::close(STDIN_FILENO) == 0);
  assert(zeno_runtime_io_read_stdin(bytes, sizeof(bytes), &count) ==
         ZENO_RUNTIME_HOST_CLOSED);
  if (saved >= 0) {
    assert(::dup2(saved, STDIN_FILENO) == STDIN_FILENO);
    assert(::close(saved) == 0);
  }
}

void testConsole() {
  const zeno_runtime_bytes empty{nullptr, 0};
  size_t written = 99;
  assert(zeno_runtime_io_write_stdout(empty, &written) ==
         ZENO_RUNTIME_HOST_OK);
  assert(written == 0);
  assert(zeno_runtime_io_write_stderr(empty, &written) ==
         ZENO_RUNTIME_HOST_OK);
  assert(written == 0);

  const uint8_t lone = static_cast<uint8_t>('x');
  assert(zeno_runtime_io_write_stdout(zeno_runtime_bytes{&lone, 1}, nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_write_stderr(zeno_runtime_bytes{&lone, 1}, nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  written = 77;
  assert(zeno_runtime_io_write_stdout(zeno_runtime_bytes{nullptr, 1},
                                     &written) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(written == 0);
  written = 77;
  assert(zeno_runtime_io_write_stderr(zeno_runtime_bytes{nullptr, 1},
                                     &written) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(written == 0);

  const char message[] = "zeno runtime host_os console smoke\n";
  assert(zeno_runtime_io_write_stdout(byteView(message), &written) ==
         ZENO_RUNTIME_HOST_OK);
  assert(written == sizeof(message) - 1);
}

void testBrokenOutputPreservesSignalState() {
  const pid_t child = ::fork();
  assert(child >= 0);
  if (child == 0) {
    int pipeFds[2];
    assert(::pipe(pipeFds) == 0);
    assert(::close(pipeFds[0]) == 0);
    assert(::dup2(pipeFds[1], STDOUT_FILENO) == STDOUT_FILENO);
    assert(::close(pipeFds[1]) == 0);

    struct sigaction action{};
    assert(sigemptyset(&action.sa_mask) == 0);
    action.sa_handler = SIG_DFL;
    assert(::sigaction(SIGPIPE, &action, nullptr) == 0);
    sigset_t mask, pending, current;
    assert(sigemptyset(&mask) == 0);
    assert(sigaddset(&mask, SIGPIPE) == 0);
    assert(sigaddset(&mask, SIGUSR1) == 0);
    assert(::sigprocmask(SIG_BLOCK, &mask, nullptr) == 0);
    assert(::raise(SIGPIPE) == 0);

    size_t written = 99;
    assert(zeno_runtime_io_write_stdout(byteView("out"), &written) ==
           ZENO_RUNTIME_HOST_CLOSED);
    assert(written == 0);
    assert(::sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1);
    assert(::sigprocmask(SIG_BLOCK, nullptr, &current) == 0);
    assert(sigismember(&current, SIGPIPE) == 1);
    assert(sigismember(&current, SIGUSR1) == 1);

    action.sa_handler = SIG_IGN;
    assert(::sigaction(SIGPIPE, &action, nullptr) == 0);
    assert(::sigprocmask(SIG_UNBLOCK, &mask, nullptr) == 0);
    assert(zeno_runtime_io_write_stdout(byteView("out"), &written) ==
           ZENO_RUNTIME_HOST_CLOSED);
    assert(::sigprocmask(SIG_BLOCK, nullptr, &current) == 0);
    assert(sigismember(&current, SIGPIPE) == 0);
    assert(::sigaction(SIGPIPE, nullptr, &action) == 0);
    assert(action.sa_handler == SIG_IGN);
    ::_exit(0);
  }
  int status = 0;
  assert(::waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

void testFileIo(const std::string &root) {
  const std::string path = joinPath(root, "io.txt");
  const std::string missing = joinPath(root, "io-missing.txt");
  zeno_runtime_file *file = nullptr;

  assert(zeno_runtime_io_file_open(byteView(missing), &file) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(file == nullptr);
  assert(zeno_runtime_io_file_open(byteView(path), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  const std::string invalidUtf8(1, static_cast<char>(0xFF));
  assert(zeno_runtime_io_file_open(byteView(invalidUtf8), &file) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);
  assert(file == nullptr);
  assert(zeno_runtime_io_file_open(zeno_runtime_bytes{nullptr, 0}, &file) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  const std::string embeddedNul("io\0file", 7);
  assert(zeno_runtime_io_file_open(byteView(embeddedNul), &file) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_create(byteView(path), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  // In this single-threaded test the next open reuses the lowest free fd.
  const int expectedFd = ::open("/dev/null", O_RDONLY);
  assert(expectedFd >= 0 && ::close(expectedFd) == 0);
  const mode_t previousMask = ::umask(0027);
  const auto createStatus = zeno_runtime_io_file_create(byteView(path), &file);
  ::umask(previousMask);
  assert(createStatus == ZENO_RUNTIME_HOST_OK);
  assert(file != nullptr);
  struct stat created{};
  assert(::stat(path.c_str(), &created) == 0);
  assert((created.st_mode & 0777) == 0640);
  const int writeFlags = ::fcntl(expectedFd, F_GETFD);
  assert(writeFlags >= 0 && (writeFlags & FD_CLOEXEC) != 0);
  const std::string payload = "hello file io";
  size_t written = 0;
  assert(zeno_runtime_io_file_write(file, byteView(payload), &written) ==
         ZENO_RUNTIME_HOST_OK);
  assert(written == payload.size());
  written = 5;
  assert(zeno_runtime_io_file_write(file, zeno_runtime_bytes{nullptr, 0},
                                   &written) == ZENO_RUNTIME_HOST_OK);
  assert(written == 0);
  assert(zeno_runtime_io_file_write(nullptr, byteView(payload), &written) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_write(file, byteView(payload), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_flush(file) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_flush(nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_close(nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);
  file = nullptr;

#if defined(__APPLE__)
  const auto existing = byteView(path);
  const auto absent = byteView(missing);
  failNextAllocation = true;
  assert(zeno_runtime_io_file_create(existing, &file) ==
         ZENO_RUNTIME_HOST_OUT_OF_MEMORY);
  assert(!failNextAllocation && file == nullptr);
  failNextAllocation = true;
  assert(zeno_runtime_io_file_create(absent, &file) ==
         ZENO_RUNTIME_HOST_OUT_OF_MEMORY);
  assert(!failNextAllocation && file == nullptr);
  assert(::access(missing.c_str(), F_OK) == -1 && errno == ENOENT);
#endif

  zeno_runtime_host_buffer readBack{};
  assert(zeno_runtime_fs_read_all(byteView(path), &readBack) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(readBack) == payload);
  zeno_runtime_host_buffer_free(&readBack);

  assert(zeno_runtime_io_file_open(byteView(path), &file) ==
         ZENO_RUNTIME_HOST_OK);
  assert(file != nullptr);
  const int readFlags = ::fcntl(expectedFd, F_GETFD);
  assert(readFlags >= 0 && (readFlags & FD_CLOEXEC) != 0);
  uint8_t chunk[64]{};
  size_t readCount = 0;
  assert(zeno_runtime_io_file_read(file, chunk, 4, &readCount) ==
         ZENO_RUNTIME_HOST_OK);
  assert(readCount == 4);
  assert(std::memcmp(chunk, "hell", 4) == 0);
  assert(zeno_runtime_io_file_read(file, nullptr, 0, &readCount) ==
         ZENO_RUNTIME_HOST_OK);
  assert(readCount == 0);
  assert(zeno_runtime_io_file_read(file, chunk, sizeof(chunk), &readCount) ==
         ZENO_RUNTIME_HOST_OK);
  assert(readCount == payload.size() - 4);
  assert(std::memcmp(chunk, payload.data() + 4, readCount) == 0);
  assert(zeno_runtime_io_file_read(file, chunk, sizeof(chunk), &readCount) ==
         ZENO_RUNTIME_HOST_OK);
  assert(readCount == 0);

  assert(zeno_runtime_io_file_read(nullptr, chunk, sizeof(chunk),
                                  &readCount) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_read(file, nullptr, sizeof(chunk),
                                  &readCount) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_read(file, chunk, sizeof(chunk), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_io_file_flush(file) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);

  assert(zeno_runtime_io_file_create(byteView(path), &file) ==
         ZENO_RUNTIME_HOST_OK);
  assert(file != nullptr);
  assert(zeno_runtime_io_file_write(file, byteView("x"), &written) ==
         ZENO_RUNTIME_HOST_OK);
  assert(written == 1);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(path), &readBack) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(readBack) == "x");
  zeno_runtime_host_buffer_free(&readBack);
}

void testFilesystem(const std::string &root) {
  const std::string directory = joinPath(root, "fs");
  assert(zeno_runtime_fs_create_dir_all(byteView(directory)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_create_dir_all(byteView(directory)) ==
         ZENO_RUNTIME_HOST_OK);

  zeno_runtime_host_buffer buffer{};
  poisonBuffer(&buffer);
  const std::string missing = joinPath(directory, "missing.bin");
  assert(zeno_runtime_fs_read_all(byteView(missing), &buffer) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assertZeroedBuffer(buffer);
  assert(zeno_runtime_fs_read_all(byteView(missing), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_fs_read_all(zeno_runtime_bytes{nullptr, 0}, &buffer) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assertZeroedBuffer(buffer);
  const std::string invalidUtf8(1, static_cast<char>(0xC0));
  assert(zeno_runtime_fs_read_all(byteView(invalidUtf8), &buffer) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);
  assertZeroedBuffer(buffer);

  std::string payload;
  payload.reserve(20000);
  for (size_t index = 0; index < 20000; ++index) {
    payload.push_back(static_cast<char>(index % 256));
  }
  const std::string binaryPath = joinPath(directory, "binary.bin");
  assert(zeno_runtime_fs_write_all(byteView(binaryPath), byteView(payload)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(binaryPath), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == payload);
  assert(buffer.capacity >= buffer.length);
  zeno_runtime_host_buffer_free(&buffer);
  assertZeroedBuffer(buffer);
  zeno_runtime_host_buffer_free(&buffer);

  const std::string emptyPath = joinPath(directory, "empty.bin");
  assert(zeno_runtime_fs_write_all(byteView(emptyPath),
                                  zeno_runtime_bytes{nullptr, 0}) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(emptyPath), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(buffer.length == 0);
  zeno_runtime_host_buffer_free(&buffer);

  assert(zeno_runtime_fs_write_all(byteView(joinPath(directory, "no/such")),
                                  byteView("x")) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(zeno_runtime_fs_write_all(byteView(binaryPath),
                                  zeno_runtime_bytes{nullptr, 1}) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_fs_read_all(byteView(directory), &buffer) ==
         ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assertZeroedBuffer(buffer);

  int32_t exists = 42;
  assert(zeno_runtime_fs_exists(byteView(directory), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);
  assert(zeno_runtime_fs_exists(byteView(missing), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
  assert(zeno_runtime_fs_exists(byteView(directory), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  zeno_runtime_file_metadata metadata{};
  metadata.kind = 99;
  assert(zeno_runtime_fs_metadata(byteView(binaryPath), &metadata) ==
         ZENO_RUNTIME_HOST_OK);
  assert(metadata.kind == ZENO_RUNTIME_FILE_KIND_FILE);
  assert(metadata.reserved == 0);
  assert(metadata.size == payload.size());
  assert(metadata.modified_unix_secs > 1000000000ULL);
  assert(zeno_runtime_fs_metadata(byteView(directory), &metadata) ==
         ZENO_RUNTIME_HOST_OK);
  assert(metadata.kind == ZENO_RUNTIME_FILE_KIND_DIRECTORY);
  metadata.kind = 99;
  metadata.size = 99;
  metadata.modified_unix_secs = 99;
  assert(zeno_runtime_fs_metadata(byteView(missing), &metadata) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(metadata.kind == 0);
  assert(metadata.size == 0);
  assert(metadata.modified_unix_secs == 0);
  assert(zeno_runtime_fs_metadata(byteView(binaryPath), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  const std::string linkPath = joinPath(directory, "link.bin");
  assert(::symlink(binaryPath.c_str(), linkPath.c_str()) == 0);
  assert(zeno_runtime_fs_metadata(byteView(linkPath), &metadata) ==
         ZENO_RUNTIME_HOST_OK);
  assert(metadata.kind == ZENO_RUNTIME_FILE_KIND_SYMLINK);
  assert(zeno_runtime_fs_exists(byteView(linkPath), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);
  const std::string brokenLink = joinPath(directory, "broken-link");
  assert(::symlink(missing.c_str(), brokenLink.c_str()) == 0);
  assert(zeno_runtime_fs_metadata(byteView(brokenLink), &metadata) ==
         ZENO_RUNTIME_HOST_OK);
  assert(metadata.kind == ZENO_RUNTIME_FILE_KIND_SYMLINK);
  assert(zeno_runtime_fs_exists(byteView(brokenLink), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);

  zeno_runtime_host_buffer canonical{};
  assert(zeno_runtime_fs_canonicalize(byteView(directory), &canonical) ==
         ZENO_RUNTIME_HOST_OK);
  const std::string canonicalDirectory = textOf(canonical);
  assert(!canonicalDirectory.empty());
  assert(canonicalDirectory.front() == '/');
  zeno_runtime_host_buffer secondCanonical{};
  assert(zeno_runtime_fs_canonicalize(byteView(canonicalDirectory),
                                     &secondCanonical) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(secondCanonical) == canonicalDirectory);
  zeno_runtime_host_buffer_free(&secondCanonical);
  zeno_runtime_host_buffer_free(&canonical);
  poisonBuffer(&canonical);
  assert(zeno_runtime_fs_canonicalize(byteView(missing), &canonical) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assertZeroedBuffer(canonical);
  assert(zeno_runtime_fs_canonicalize(byteView(directory), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  const std::string nestedRoot = joinPath(directory, "nested/a/b/c");
  assert(zeno_runtime_fs_create_dir_all(byteView(nestedRoot)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_exists(byteView(nestedRoot), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);
  assert(zeno_runtime_fs_create_dir_all(byteView(binaryPath)) ==
         ZENO_RUNTIME_HOST_ALREADY_EXISTS);
  assert(zeno_runtime_fs_create_dir_all(zeno_runtime_bytes{nullptr, 0}) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  const std::string renameSource = joinPath(directory, "rename-source.txt");
  const std::string renameTarget = joinPath(directory, "rename-target.txt");
  assert(zeno_runtime_fs_write_all(byteView(renameSource), byteView("move")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_rename(byteView(renameSource), byteView(renameTarget)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_exists(byteView(renameSource), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
  assert(zeno_runtime_fs_exists(byteView(renameTarget), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);
  assert(zeno_runtime_fs_rename(byteView(renameSource), byteView(renameTarget)) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(zeno_runtime_fs_rename(byteView(renameTarget),
                               byteView(joinPath(directory, "no/where"))) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(zeno_runtime_fs_exists(byteView(renameTarget), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);

  const std::string entriesDirectory = joinPath(directory, "entries");
  assert(zeno_runtime_fs_create_dir_all(byteView(entriesDirectory)) ==
         ZENO_RUNTIME_HOST_OK);
  for (const char *name : {"beta.txt", "alpha.txt", "Zeta.txt"}) {
    assert(zeno_runtime_fs_write_all(
               byteView(joinPath(entriesDirectory, name)), byteView("x")) ==
           ZENO_RUNTIME_HOST_OK);
  }
  assert(zeno_runtime_fs_write_all(
             byteView(joinPath(entriesDirectory, "é.txt")), byteView("x")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_create_dir_all(
             byteView(joinPath(entriesDirectory, "sub"))) ==
         ZENO_RUNTIME_HOST_OK);
  assert(::symlink("a.txt", joinPath(entriesDirectory, "link").c_str()) == 0);

  zeno_runtime_dir_list list{};
  assert(zeno_runtime_fs_read_dir(byteView(entriesDirectory), &list) ==
         ZENO_RUNTIME_HOST_OK);
  const char *expectedNames[] = {"Zeta.txt", "alpha.txt", "beta.txt",
                                 "link",     "sub",       "é.txt"};
  const uint32_t expectedKinds[] = {
      ZENO_RUNTIME_FILE_KIND_FILE,      ZENO_RUNTIME_FILE_KIND_FILE,
      ZENO_RUNTIME_FILE_KIND_FILE,      ZENO_RUNTIME_FILE_KIND_SYMLINK,
      ZENO_RUNTIME_FILE_KIND_DIRECTORY, ZENO_RUNTIME_FILE_KIND_FILE};
  assert(list.count == 6);
  assert(list.entries != nullptr);
  for (size_t index = 0; index < list.count; ++index) {
    assert(textOf(list.entries[index].name) == expectedNames[index]);
    assert(list.entries[index].path.data != nullptr);
    assert(textOf(list.entries[index].path) ==
           joinPath(entriesDirectory, expectedNames[index]));
    assert(list.entries[index].kind == expectedKinds[index]);
    assert(list.entries[index].reserved == 0);
  }
  zeno_runtime_fs_dir_list_free(&list);
  assert(list.entries == nullptr);
  assert(list.count == 0);
  zeno_runtime_fs_dir_list_free(&list);
  zeno_runtime_fs_dir_list_free(nullptr);

  assert(zeno_runtime_fs_read_dir_names_parts(
             reinterpret_cast<const uint8_t *>(entriesDirectory.data()),
             entriesDirectory.size(), &list) == ZENO_RUNTIME_HOST_OK);
  assert(list.count == 6);
  for (size_t i = 0; i < list.count; ++i) {
    assert(textOf(list.entries[i].name) == expectedNames[i]);
    assert(list.entries[i].kind == expectedKinds[i]);
    assert(list.entries[i].path.data == nullptr && list.entries[i].path.length == 0);
  }
  zeno_runtime_fs_dir_list_free(&list);

  const std::string entriesWithSlash = entriesDirectory + "/";
  assert(zeno_runtime_fs_read_dir(byteView(entriesWithSlash), &list) ==
         ZENO_RUNTIME_HOST_OK);
  assert(list.count == 6);
  assert(textOf(list.entries[0].path) ==
         joinPath(entriesDirectory, "Zeta.txt"));
  zeno_runtime_fs_dir_list_free(&list);

  const std::string emptyDirectory = joinPath(directory, "empty-dir");
  assert(zeno_runtime_fs_create_dir_all(byteView(emptyDirectory)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_dir(byteView(emptyDirectory), &list) ==
         ZENO_RUNTIME_HOST_OK);
  assert(list.entries == nullptr);
  assert(list.count == 0);
  zeno_runtime_fs_dir_list_free(&list);

  const std::string manyDirectory = joinPath(directory, "many");
  assert(zeno_runtime_fs_create_dir_all(byteView(manyDirectory)) ==
         ZENO_RUNTIME_HOST_OK);
  for (int index = 39; index >= 0; --index) {
    char name[32];
    assert(std::snprintf(name, sizeof(name), "entry-%02d.txt", index) > 0);
    assert(zeno_runtime_fs_write_all(
               byteView(joinPath(manyDirectory, name)), byteView("m")) ==
           ZENO_RUNTIME_HOST_OK);
  }
  assert(zeno_runtime_fs_read_dir(byteView(manyDirectory), &list) ==
         ZENO_RUNTIME_HOST_OK);
  assert(list.count == 40);
  for (size_t index = 0; index < list.count; ++index) {
    char name[32];
    assert(std::snprintf(name, sizeof(name), "entry-%02zu.txt", index) > 0);
    assert(textOf(list.entries[index].name) == name);
    assert(textOf(list.entries[index].path) ==
           joinPath(manyDirectory, name));
  }
  zeno_runtime_fs_dir_list_free(&list);

  list.entries = reinterpret_cast<zeno_runtime_dir_entry *>(uintptr_t{1});
  list.count = 7;
  assert(zeno_runtime_fs_read_dir(byteView(missing), &list) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(list.entries == nullptr);
  assert(list.count == 0);
  assert(zeno_runtime_fs_read_dir(byteView(binaryPath), &list) ==
         ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assert(list.entries == nullptr);
  assert(zeno_runtime_fs_read_dir(byteView(entriesDirectory), nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  const std::string invalidNameDirectory = joinPath(directory, "invalid-name");
  assert(zeno_runtime_fs_create_dir_all(byteView(invalidNameDirectory)) ==
         ZENO_RUNTIME_HOST_OK);
  std::string invalidNamePath = joinPath(invalidNameDirectory, "bad");
  invalidNamePath.back() = static_cast<char>(0xFF);
  const int invalidDescriptor =
      ::open(invalidNamePath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (invalidDescriptor >= 0) {
    (void)::close(invalidDescriptor);
    assert(zeno_runtime_fs_read_dir(byteView(invalidNameDirectory), &list) ==
           ZENO_RUNTIME_HOST_INVALID_UTF8);
    assert(list.entries == nullptr);
    assert(list.count == 0);
  } else {
    // Some filesystems (for example APFS) reject non-UTF-8 names before the
    // read_dir path is exercised.
    assert(errno == EILSEQ || errno == EINVAL);
  }
  assert(zeno_runtime_fs_remove_dir_all(byteView(invalidNameDirectory)) ==
         ZENO_RUNTIME_HOST_OK);

  const std::string atomicDirectory = joinPath(directory, "atomic");
  assert(zeno_runtime_fs_create_dir_all(byteView(atomicDirectory)) ==
         ZENO_RUNTIME_HOST_OK);
  const std::string atomicTarget = joinPath(atomicDirectory, "config.txt");
  assert(zeno_runtime_fs_write_atomic(byteView(atomicTarget),
                                     byteView("version 1")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(atomicTarget), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "version 1");
  zeno_runtime_host_buffer_free(&buffer);
  assert(zeno_runtime_fs_write_atomic(byteView(atomicTarget),
                                     byteView("version 2 is longer")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(atomicTarget), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "version 2 is longer");
  zeno_runtime_host_buffer_free(&buffer);
  assert(zeno_runtime_fs_write_atomic(byteView(atomicTarget),
                                     zeno_runtime_bytes{nullptr, 0}) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(atomicTarget), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(buffer.length == 0);
  zeno_runtime_host_buffer_free(&buffer);

  const auto countEntries = [](const std::string &path) -> size_t {
    zeno_runtime_dir_list entries{};
    assert(zeno_runtime_fs_read_dir(byteView(path), &entries) ==
           ZENO_RUNTIME_HOST_OK);
    const size_t count = entries.count;
    zeno_runtime_fs_dir_list_free(&entries);
    return count;
  };
  const size_t initialAtomicEntries = countEntries(atomicDirectory);
  assert(initialAtomicEntries == 1);
  assert(zeno_runtime_fs_write_atomic(
             byteView(joinPath(atomicDirectory, "missing/deep/file")),
             byteView("x")) == ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(countEntries(atomicDirectory) == initialAtomicEntries);
  assert(zeno_runtime_fs_write_all(byteView(atomicTarget), byteView("old")) ==
         ZENO_RUNTIME_HOST_OK);
  const pid_t failedWriter = ::fork();
  assert(failedWriter >= 0);
  if (failedWriter == 0) {
    struct rlimit limit{};
    if (::getrlimit(RLIMIT_FSIZE, &limit) != 0 || limit.rlim_max < 3 ||
        ::signal(SIGXFSZ, SIG_IGN) == SIG_ERR) {
      ::_exit(2);
    }
    limit.rlim_cur = 3;
    if (::setrlimit(RLIMIT_FSIZE, &limit) != 0) {
      ::_exit(2);
    }
    const auto status = zeno_runtime_fs_write_atomic(
        byteView(atomicTarget), byteView("replacement"));
    ::_exit(status == ZENO_RUNTIME_HOST_SYSTEM_ERROR ? 0 : 1);
  }
  int failedWriterStatus = 0;
  assert(::waitpid(failedWriter, &failedWriterStatus, 0) == failedWriter);
  assert(WIFEXITED(failedWriterStatus) && WEXITSTATUS(failedWriterStatus) == 0);
  assert(zeno_runtime_fs_read_all(byteView(atomicTarget), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "old");
  zeno_runtime_host_buffer_free(&buffer);
  assert(countEntries(atomicDirectory) == initialAtomicEntries);

  injectedSyncError = EIO;
  expectPrivateSyncDescriptor = true;
  assert(zeno_runtime_fs_write_atomic(byteView(atomicTarget), byteView("new")) ==
         ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assert(injectedSyncCalls == 1 && injectedSyncError == 0);
  assert(countEntries(atomicDirectory) == initialAtomicEntries);
  assert(zeno_runtime_fs_read_all(byteView(atomicTarget), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "old");
  zeno_runtime_host_buffer_free(&buffer);

  injectedSyncError = EINTR;
  assert(zeno_runtime_fs_write_atomic(byteView(atomicTarget), byteView("new")) ==
         ZENO_RUNTIME_HOST_OK);
  expectPrivateSyncDescriptor = false;
  assert(injectedSyncCalls == 2 && injectedSyncError == 0);
  assert(countEntries(atomicDirectory) == initialAtomicEntries);
  assert(zeno_runtime_fs_read_all(byteView(atomicTarget), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "new");
  zeno_runtime_host_buffer_free(&buffer);

  const std::string atomicDirectoryTarget = joinPath(atomicDirectory, "asdir");
  assert(zeno_runtime_fs_create_dir_all(byteView(atomicDirectoryTarget)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_write_atomic(byteView(atomicDirectoryTarget),
                                     byteView("x")) != ZENO_RUNTIME_HOST_OK);
  assert(countEntries(atomicDirectory) == initialAtomicEntries + 1);

  const std::string removeFile = joinPath(directory, "remove-me.txt");
  assert(zeno_runtime_fs_write_all(byteView(removeFile), byteView("bye")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_remove_file(byteView(removeFile)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_exists(byteView(removeFile), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
  assert(zeno_runtime_fs_remove_file(byteView(removeFile)) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);

  const std::string treeRoot = joinPath(directory, "tree");
  const std::string external = joinPath(directory, "external");
  assert(zeno_runtime_fs_create_dir_all(
             byteView(joinPath(treeRoot, "sub/deep"))) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_create_dir_all(byteView(external)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_write_all(byteView(joinPath(treeRoot, "root.txt")),
                                  byteView("r")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_write_all(
             byteView(joinPath(treeRoot, "sub/deep/file.txt")),
             byteView("d")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_write_all(byteView(joinPath(external, "keep.txt")),
                                  byteView("keep")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(::symlink(external.c_str(),
                   joinPath(treeRoot, "sub/external-link").c_str()) == 0);
  assert(zeno_runtime_fs_remove_dir_all(byteView(treeRoot)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_exists(byteView(treeRoot), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
  assert(zeno_runtime_fs_exists(byteView(joinPath(external, "keep.txt")),
                               &exists) == ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);
  assert(zeno_runtime_fs_remove_dir_all(byteView(treeRoot)) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  assert(zeno_runtime_fs_remove_dir_all(byteView(removeFile)) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  const std::string singleFile = joinPath(directory, "single.txt");
  assert(zeno_runtime_fs_write_all(byteView(singleFile), byteView("s")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_remove_dir_all(byteView(singleFile)) ==
         ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assert(zeno_runtime_fs_exists(byteView(singleFile), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 1);
  assert(zeno_runtime_fs_remove_file(byteView(singleFile)) ==
         ZENO_RUNTIME_HOST_OK);
}

void testEnvironment(const std::string &root) {
  assert(zeno_runtime_env_argc() == 0);
  {
    const char *argv[] = {"zeno-smoke", "alpha", "βeta", ""};
    zeno_runtime_env_init(4, argv);
    assert(zeno_runtime_env_argc() == 4);
    zeno_runtime_bytes argument{};
    for (size_t index = 0; index < 4; ++index) {
      assert(zeno_runtime_env_argv_at(index, &argument) ==
             ZENO_RUNTIME_HOST_OK);
      assert(argument.data == reinterpret_cast<const uint8_t *>(argv[index]));
      assert(argument.length == std::strlen(argv[index]));
    }
    assert(zeno_runtime_env_argv_at(1, &argument) == ZENO_RUNTIME_HOST_OK);
    assert(argument.length == 5);
    assert(std::memcmp(argument.data, "alpha", 5) == 0);
    assert(zeno_runtime_env_argv_at(4, &argument) ==
           ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
    assert(argument.data == nullptr);
    assert(argument.length == 0);
    assert(zeno_runtime_env_argv_at(0, nullptr) ==
           ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  }
  {
    const char *argv[] = {"program", "\xFF"};
    zeno_runtime_env_init(2, argv);
    assert(zeno_runtime_env_argc() == 2);
    zeno_runtime_bytes argument{};
    assert(zeno_runtime_env_argv_at(1, &argument) ==
           ZENO_RUNTIME_HOST_INVALID_UTF8);
    assert(argument.data == nullptr);
    assert(argument.length == 0);
  }
  {
    const char *argv[] = {"program", nullptr, "third"};
    zeno_runtime_env_init(3, argv);
    assert(zeno_runtime_env_argc() == 3);
    zeno_runtime_bytes argument{};
    assert(zeno_runtime_env_argv_at(1, &argument) ==
           ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
    assert(zeno_runtime_env_argv_at(2, &argument) == ZENO_RUNTIME_HOST_OK);
  }
  zeno_runtime_env_init(-3, nullptr);
  assert(zeno_runtime_env_argc() == 0);
  zeno_runtime_env_init(3, nullptr);
  assert(zeno_runtime_env_argc() == 0);

  const char *validArgv[] = {"zeno-smoke", "arg"};
  zeno_runtime_env_init(2, validArgv);
  assert(zeno_runtime_env_argc() == 2);

  zeno_runtime_host_buffer value{};
  int32_t found = 99;
  assert(::setenv("ZENO_RUNTIME_SMOKE_VALUE", "smoke-value", 1) == 0);
  assert(zeno_runtime_env_get_var(byteView("ZENO_RUNTIME_SMOKE_VALUE"),
                                 &value, &found) == ZENO_RUNTIME_HOST_OK);
  assert(found == 1);
  assert(textOf(value) == "smoke-value");
  zeno_runtime_host_buffer_free(&value);
  assertZeroedBuffer(value);

  assert(::setenv("ZENO_RUNTIME_SMOKE_EMPTY", "", 1) == 0);
  assert(zeno_runtime_env_get_var(byteView("ZENO_RUNTIME_SMOKE_EMPTY"),
                                 &value, &found) == ZENO_RUNTIME_HOST_OK);
  assert(found == 1);
  assert(value.length == 0);
  zeno_runtime_host_buffer_free(&value);

  assert(::unsetenv("ZENO_RUNTIME_SMOKE_MISSING") == 0);
  poisonBuffer(&value);
  found = 99;
  assert(zeno_runtime_env_get_var(byteView("ZENO_RUNTIME_SMOKE_MISSING"),
                                 &value, &found) == ZENO_RUNTIME_HOST_OK);
  assert(found == 0);
  assertZeroedBuffer(value);

  assert(zeno_runtime_env_get_var(zeno_runtime_bytes{nullptr, 0}, &value,
                                 &found) == ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_env_get_var(byteView("A=B"), &value, &found) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  const std::string invalidUtf8Name(1, static_cast<char>(0xFF));
  assert(zeno_runtime_env_get_var(byteView(invalidUtf8Name), &value,
                                 &found) == ZENO_RUNTIME_HOST_INVALID_UTF8);
  assert(zeno_runtime_env_get_var(byteView("PATH"), nullptr, &found) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_env_get_var(byteView("PATH"), &value, nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  assert(::setenv("ZENO_RUNTIME_SMOKE_BAD", "\xFF", 1) == 0);
  poisonBuffer(&value);
  found = 99;
  assert(zeno_runtime_env_get_var(byteView("ZENO_RUNTIME_SMOKE_BAD"),
                                 &value, &found) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);
  assert(found == 0);
  assertZeroedBuffer(value);
  assert(::unsetenv("ZENO_RUNTIME_SMOKE_BAD") == 0);
  assert(::unsetenv("ZENO_RUNTIME_SMOKE_VALUE") == 0);
  assert(::unsetenv("ZENO_RUNTIME_SMOKE_EMPTY") == 0);

  zeno_runtime_host_buffer directory{};
  assert(zeno_runtime_env_current_dir(&directory) == ZENO_RUNTIME_HOST_OK);
  const std::string originalDirectory = textOf(directory);
  assert(!originalDirectory.empty());
  assert(originalDirectory.front() == '/');
  zeno_runtime_host_buffer_free(&directory);
  assert(zeno_runtime_env_current_dir(nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  zeno_runtime_host_buffer canonicalRoot{};
  assert(zeno_runtime_fs_canonicalize(byteView(root), &canonicalRoot) ==
         ZENO_RUNTIME_HOST_OK);
  const std::string expectedDirectory = textOf(canonicalRoot);
  zeno_runtime_host_buffer_free(&canonicalRoot);
  assert(::chdir(root.c_str()) == 0);
  assert(zeno_runtime_env_current_dir(&directory) == ZENO_RUNTIME_HOST_OK);
  assert(textOf(directory) == expectedDirectory);
  zeno_runtime_host_buffer_free(&directory);
  assert(::chdir(originalDirectory.c_str()) == 0);
}

zeno_runtime_proc_command makeCommand(const char *program) {
  zeno_runtime_proc_command command{};
  command.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
  command.program = byteView(program);
  return command;
}

void assertZeroResult(const zeno_runtime_proc_result &result) {
  assert(result.exit_code == 0);
  assert(result.has_signal == 0);
  assert(result.signal_number == 0);
  assert(result.reserved == 0);
  assertZeroedBuffer(result.stdout_bytes);
  assertZeroedBuffer(result.stderr_bytes);
}

#if defined(__APPLE__)
void testConcurrentProcessPipeSetup() {
  const auto run = [](int role) {
    launchTestRole = role;
    if (role == 2) {
      std::lock_guard lock(launchTestMutex);
      secondLaunchStarted = true;
      launchTestEvent.notify_all();
    }
    const auto command = makeCommand("/usr/bin/true");
    zeno_runtime_proc_result result{};
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    zeno_runtime_proc_result_free(&result);
  };
  std::thread first(run, 1);
  std::unique_lock lock(launchTestMutex);
  assert(launchTestEvent.wait_for(lock, std::chrono::seconds(5),
                                  [] { return firstPipePending; }));
  std::thread second(run, 2);
  assert(launchTestEvent.wait_for(lock, std::chrono::seconds(5),
                                  [] { return secondLaunchStarted; }));
  // The first pipe is open but its close-on-exec flags have not been set.
  // A concurrent launch must not reach its pipe setup during this window.
  const bool overlapped = launchTestEvent.wait_for(
      lock, std::chrono::milliseconds(500), [] { return secondPipeEntered; });
  releaseFirstPipe = true;
  lock.unlock();
  launchTestEvent.notify_all();
  first.join();
  second.join();
  assert(secondPipeEntered && !overlapped);
}
#endif

void testProcessWithClosedStandardDescriptors() {
  for (unsigned closed = 1; closed < 8; ++closed) {
    const pid_t child = ::fork();
    assert(child >= 0);
    if (child == 0) {
      for (int fd = 0; fd < 3; ++fd) {
        if ((closed & (1u << fd)) != 0) {
          ::close(fd);
        }
      }
      const zeno_runtime_bytes args[] = {
          byteView("-c"), byteView("printf stdout; printf stderr >&2")};
      auto command = makeCommand("/bin/sh");
      command.args = args;
      command.arg_count = 2;
      command.capture_output = 1;
      zeno_runtime_proc_result result{};
      if (zeno_runtime_proc_run(&command, &result) != ZENO_RUNTIME_HOST_OK ||
          result.exit_code != 0 || textOf(result.stdout_bytes) != "stdout" ||
          textOf(result.stderr_bytes) != "stderr") {
        ::_exit(1);
      }
      zeno_runtime_proc_result_free(&result);

      command = makeCommand("/zeno-smoke-executable-does-not-exist");
      command.capture_output = 1;
      if (zeno_runtime_proc_run(&command, &result) != ZENO_RUNTIME_HOST_NOT_FOUND) {
        ::_exit(2);
      }
      for (int fd = 0; fd < 3; ++fd) {
        if ((closed & (1u << fd)) != 0 &&
            (::fcntl(fd, F_GETFD) != -1 || errno != EBADF)) {
          ::_exit(3);
        }
      }
      ::_exit(0);
    }
    int status = 0;
    pid_t waited;
    do {
      waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    assert(waited == child);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      std::fprintf(stderr, "process with standard descriptor mask %u failed: %d\n",
                   closed, status);
      std::abort();
    }
  }
}

void testProcess(const std::string &root) {
  {
    const pid_t child = ::fork();
    assert(child >= 0);
    if (child == 0) {
      zeno_runtime_proc_exit(42);
    }
    int status = 0;
    pid_t waited = -1;
    do {
      waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    assert(waited == child);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == 42);
  }

  zeno_runtime_proc_result result{};
  zeno_runtime_proc_command invalid{};
  assert(zeno_runtime_proc_run(nullptr, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assertZeroResult(result);
  assert(zeno_runtime_proc_run(&invalid, nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assertZeroResult(result);

  invalid = makeCommand("/bin/sh");
  invalid.reserved = 1;
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  invalid.reserved = 0;
  invalid.reserved2 = 1;
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  invalid.reserved2 = 0;

  invalid.program = zeno_runtime_bytes{nullptr, 0};
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  invalid.program = byteView("\xFF");
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);
  const std::string embeddedNul("sh\0x", 4);
  invalid.program = byteView(embeddedNul);
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  invalid = makeCommand("/bin/sh");
  invalid.arg_count = 1;
  invalid.args = nullptr;
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  zeno_runtime_bytes badArgs[] = {byteView("\xFF")};
  invalid.args = badArgs;
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);

  invalid = makeCommand("/bin/sh");
  invalid.env_override_count = 1;
  invalid.env_overrides = nullptr;
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  zeno_runtime_proc_env_entry badOverride{byteView(""), byteView("x")};
  invalid.env_overrides = &badOverride;
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  badOverride = zeno_runtime_proc_env_entry{byteView("A=B"), byteView("x")};
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  badOverride =
      zeno_runtime_proc_env_entry{byteView("ZENO_RUNTIME_SMOKE"), byteView("\xFF")};
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);

  invalid = makeCommand("/bin/sh");
  invalid.current_dir = byteView("\xFF");
  assert(zeno_runtime_proc_run(&invalid, &result) ==
         ZENO_RUNTIME_HOST_INVALID_UTF8);

  {
    const zeno_runtime_bytes args[] = {
        byteView("-c"),
        byteView("printf 'out'; printf 'err' >&2; exit 7")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 7);
    assert(result.has_signal == 0);
    assert(result.signal_number == 0);
    assert(result.reserved == 0);
    assert(textOf(result.stdout_bytes) == "out");
    assert(textOf(result.stderr_bytes) == "err");
    zeno_runtime_proc_result_free(&result);
    assertZeroResult(result);
    zeno_runtime_proc_result_free(&result);
    zeno_runtime_proc_result_free(nullptr);
  }
  {
    const zeno_runtime_bytes args[] = {byteView("-c"), byteView("exit 3")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 0;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 3);
    assert(result.has_signal == 0);
    assertZeroedBuffer(result.stdout_bytes);
    assertZeroedBuffer(result.stderr_bytes);
    zeno_runtime_proc_result_free(&result);
  }
  {
    const zeno_runtime_bytes args[] = {byteView("-c"),
                                      byteView("printf '%s' \"$0\"")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(textOf(result.stdout_bytes) == "/bin/sh");
    zeno_runtime_proc_result_free(&result);
  }
  {
    const zeno_runtime_bytes args[] = {
        byteView("-c"),
        byteView("printf '%s|%s' \"$1\" \"$2\""), byteView("arg0"),
        byteView("a b"), byteView("二")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 5;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(textOf(result.stdout_bytes) == "a b|二");
    zeno_runtime_proc_result_free(&result);
  }
  {
    const std::string workingDirectory = joinPath(root, "process-cwd");
    assert(zeno_runtime_fs_create_dir_all(byteView(workingDirectory)) ==
           ZENO_RUNTIME_HOST_OK);
    zeno_runtime_host_buffer canonical{};
    assert(zeno_runtime_fs_canonicalize(byteView(workingDirectory),
                                       &canonical) == ZENO_RUNTIME_HOST_OK);
    const std::string expectedDirectory = textOf(canonical);
    zeno_runtime_host_buffer_free(&canonical);

    const zeno_runtime_bytes args[] = {byteView("-c"), byteView("pwd -P")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.current_dir = byteView(workingDirectory);
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(textOf(result.stdout_bytes) == expectedDirectory + "\n");
    zeno_runtime_proc_result_free(&result);

    const std::string missingDirectory = joinPath(root, "no-such-cwd");
    command.current_dir = byteView(missingDirectory);
    poisonResult(&result);
    assert(zeno_runtime_proc_run(&command, &result) ==
           ZENO_RUNTIME_HOST_NOT_FOUND);
    assertZeroResult(result);
  }
  {
    const std::string nonExecutable = joinPath(root, "not-executable");
    assert(zeno_runtime_fs_write_all(byteView(nonExecutable),
                                    byteView("#!/bin/sh\nexit 0\n")) ==
           ZENO_RUNTIME_HOST_OK);
    zeno_runtime_proc_command command{};
    command.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
    command.program = byteView(nonExecutable);
    command.capture_output = 1;
    poisonResult(&result);
    assert(zeno_runtime_proc_run(&command, &result) ==
           ZENO_RUNTIME_HOST_PERMISSION_DENIED);
    assertZeroResult(result);
  }
  {
    assert(::setenv("ZENO_RUNTIME_SMOKE_INHERIT", "inherited", 1) == 0);
    const zeno_runtime_proc_env_entry overrides[] = {
        {byteView("ZENO_RUNTIME_SMOKE_CHILD"), byteView("child-value")},
        {byteView("ZENO_RUNTIME_SMOKE_EMPTY"), byteView("")},
        {byteView("ZENO_RUNTIME_SMOKE_DUP"), byteView("first")},
        {byteView("ZENO_RUNTIME_SMOKE_DUP"), byteView("second")}};
    const zeno_runtime_bytes args[] = {
        byteView("-c"),
        byteView("printf '%s|%s|%s|%s|%s' \"$ZENO_RUNTIME_SMOKE_INHERIT\" "
                 "\"$ZENO_RUNTIME_SMOKE_CHILD\" "
                 "\"${ZENO_RUNTIME_SMOKE_EMPTY-unset}\" "
                 "\"$ZENO_RUNTIME_SMOKE_DUP\" "
                 "\"${ZENO_RUNTIME_SMOKE_MISSING-unset}\"")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.env_overrides = overrides;
    command.env_override_count = 4;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(textOf(result.stdout_bytes) ==
           "inherited|child-value||second|unset");
    zeno_runtime_proc_result_free(&result);
    assert(::unsetenv("ZENO_RUNTIME_SMOKE_INHERIT") == 0);

    const zeno_runtime_proc_env_entry pathOverride[] = {
        {byteView("PATH"), byteView("/definitely/not/here")}};
    zeno_runtime_proc_command pathCommand = makeCommand("sh");
    pathCommand.args = args;
    pathCommand.arg_count = 2;
    pathCommand.env_overrides = pathOverride;
    pathCommand.env_override_count = 1;
    pathCommand.capture_output = 1;
    poisonResult(&result);
    assert(zeno_runtime_proc_run(&pathCommand, &result) ==
           ZENO_RUNTIME_HOST_NOT_FOUND);
    assertZeroResult(result);
  }
  {
    const std::string work = joinPath(root, "child-path");
    const std::string blocked = joinPath(work, "blocked");
    const std::string bin = joinPath(work, "bin");
    assert(::mkdir(work.c_str(), 0700) == 0);
    assert(::mkdir(blocked.c_str(), 0700) == 0);
    assert(::mkdir(bin.c_str(), 0700) == 0);
    const std::string name = "zeno-path-child";
    const std::string forbidden = joinPath(blocked, name);
    assert(zeno_runtime_fs_write_all(byteView(forbidden), byteView("blocked")) ==
           ZENO_RUNTIME_HOST_OK);
    const std::string executable = joinPath(bin, name);
    const std::string localExecutable = joinPath(work, name);
    for (const auto &path : {executable, localExecutable}) {
      assert(zeno_runtime_fs_write_all(byteView(path),
                                      byteView("#!/bin/sh\nprintf child-path-ok\n")) ==
             ZENO_RUNTIME_HOST_OK);
      assert(::chmod(path.c_str(), 0700) == 0);
    }
    zeno_runtime_proc_env_entry overridePath[] = {
        {byteView("PATH"), byteView("blocked:missing:bin")}};
    zeno_runtime_proc_command command = makeCommand(name.c_str());
    command.current_dir = byteView(work);
    command.env_overrides = overridePath;
    command.env_override_count = 1;
    command.capture_output = 1;
    for (const auto *path : {"blocked:missing:bin", "", "missing:"}) {
      overridePath[0].value = byteView(path);
      assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
      assert(result.exit_code == 0);
      assert(textOf(result.stdout_bytes) == "child-path-ok");
      zeno_runtime_proc_result_free(&result);
    }
    overridePath[0].value = byteView("blocked:missing");
    poisonResult(&result);
    assert(zeno_runtime_proc_run(&command, &result) ==
           ZENO_RUNTIME_HOST_PERMISSION_DENIED);
    assertZeroResult(result);
  }
  {
    const zeno_runtime_bytes args[] = {byteView("-c"),
                                      byteView("printf path-ok")};
    zeno_runtime_proc_command command = makeCommand("sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(textOf(result.stdout_bytes) == "path-ok");
    zeno_runtime_proc_result_free(&result);
  }
  {
    const zeno_runtime_bytes args[] = {byteView("-c"), byteView("exit 0")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(result.stdout_bytes.length == 0);
    assert(result.stderr_bytes.length == 0);
    assert(result.stdout_bytes.data != nullptr);
    assert(result.stderr_bytes.data != nullptr);
    zeno_runtime_proc_result_free(&result);
  }
  {
    const zeno_runtime_bytes args[] = {
        byteView("-c"),
        byteView("i=0; while [ $i -lt 6000 ]; do "
                 "printf '0123456789abcdefghij'; "
                 "printf 'ABCDEFGHIJ0123456789' >&2; "
                 "i=$((i+1)); done")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 1;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(result.stdout_bytes.length == 120000);
    assert(result.stderr_bytes.length == 120000);
    const std::string capturedOut = textOf(result.stdout_bytes);
    const std::string capturedErr = textOf(result.stderr_bytes);
    assert(capturedOut.front() == '0');
    assert(capturedOut.back() == 'j');
    assert(capturedErr.front() == 'A');
    assert(capturedErr.back() == '9');
    zeno_runtime_proc_result_free(&result);
  }
  {
    const zeno_runtime_bytes args[] = {byteView("-c"),
                                      byteView("kill -KILL $$")};
    zeno_runtime_proc_command command = makeCommand("/bin/sh");
    command.args = args;
    command.arg_count = 2;
    command.capture_output = 0;
    assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
    assert(result.exit_code == 0);
    assert(result.has_signal == 1);
    assert(result.signal_number == SIGKILL);
    zeno_runtime_proc_result_free(&result);
  }
  {
    zeno_runtime_proc_command command =
        makeCommand("/nonexistent/zeno-runtime-smoke");
    command.capture_output = 1;
    poisonResult(&result);
    assert(zeno_runtime_proc_run(&command, &result) ==
           ZENO_RUNTIME_HOST_NOT_FOUND);
    assertZeroResult(result);
  }
  {
    const zeno_runtime_bytes args[] = {byteView("-c"), byteView("exit 0")};
    zeno_runtime_proc_command command =
        makeCommand("/definitely/not/here/program");
    command.args = args;
    command.arg_count = 2;
    assert(zeno_runtime_proc_run(&command, &result) ==
           ZENO_RUNTIME_HOST_NOT_FOUND);
    assertZeroResult(result);
  }
}

void testTime() {
  assert(zeno_runtime_time_monotonic_nanos(nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_time_wall_unix_secs(nullptr) ==
         ZENO_RUNTIME_HOST_INVALID_ARGUMENT);

  uint64_t first = 0;
  assert(zeno_runtime_time_monotonic_nanos(&first) == ZENO_RUNTIME_HOST_OK);
  assert(first != 0);
  struct timespec request{0, 1000000};
  while (::nanosleep(&request, &request) != 0 && errno == EINTR) {
  }
  uint64_t second = 0;
  assert(zeno_runtime_time_monotonic_nanos(&second) == ZENO_RUNTIME_HOST_OK);
  assert(second > first);

  uint64_t wall = 0;
  assert(zeno_runtime_time_wall_unix_secs(&wall) == ZENO_RUNTIME_HOST_OK);
  const time_t now = ::time(nullptr);
  assert(now > 0);
  const long long difference =
      static_cast<long long>(wall) - static_cast<long long>(now);
  assert(difference >= -5 && difference <= 5);
  assert(wall > 1577836800ULL);
}

void testTempDirExclusiveCreateAndProcessId(const std::string &root) {
  zeno_runtime_host_buffer tempRoot{};
  assert(zeno_runtime_fs_temp_dir(&tempRoot) == ZENO_RUNTIME_HOST_OK);
  assert(tempRoot.data != nullptr && tempRoot.length > 0);
  zeno_runtime_host_buffer_free(&tempRoot);
  assert(zeno_runtime_fs_temp_dir(nullptr) == ZENO_RUNTIME_HOST_INVALID_ARGUMENT);
  assert(zeno_runtime_proc_process_id() > 0);

  const std::string directory = joinPath(root, "exclusive-dir");
  assert(zeno_runtime_fs_create_dir(byteView(directory)) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_create_dir(byteView(directory)) ==
         ZENO_RUNTIME_HOST_ALREADY_EXISTS);
}

void testFileReadWithLimitedGrowth(const std::string &root) {
  const std::string path = joinPath(root, "limited-growth.txt");
  const std::string payload = std::string(8192, 'a') + "xyz";
  assert(zeno_runtime_fs_write_all(byteView(path), byteView(payload)) ==
         ZENO_RUNTIME_HOST_OK);
  zeno_runtime_host_buffer buffer{};

  maximumReallocation = payload.size();
  const auto recovered = zeno_runtime_fs_read_all(byteView(path), &buffer);
  maximumReallocation = 0;
  assert(recovered == ZENO_RUNTIME_HOST_OK);
  assert(rejectedReallocations == 1);
  assert(textOf(buffer) == payload);
  zeno_runtime_host_buffer_free(&buffer);

  maximumReallocation = payload.size() - 1;
  const auto failed = zeno_runtime_fs_read_all(byteView(path), &buffer);
  maximumReallocation = 0;
  assert(failed == ZENO_RUNTIME_HOST_OUT_OF_MEMORY);
  assert(rejectedReallocations == 3);
  assert(buffer.data == nullptr && buffer.length == 0 && buffer.capacity == 0);
}

} // namespace

int main() {
  testBufferFree();
  testConsole();
  testBrokenOutputPreservesSignalState();
  testStandardInput();
  char *systemCwd = ::realpath(".", nullptr);
  assert(systemCwd != nullptr);
  zeno_runtime_host_buffer cwd{};
  assert(zeno_runtime_fs_canonicalize(byteView("."), &cwd) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(cwd) == systemCwd);
  zeno_runtime_host_buffer_free(&cwd);
  std::free(systemCwd);
  const std::string root = makeSmokeRoot();
  testFileIo(root);
  testFileReadWithLimitedGrowth(root);
  testFilesystem(root);
  testTempDirExclusiveCreateAndProcessId(root);
  testEnvironment(root);
  testProcess(root);
  testProcessWithClosedStandardDescriptors();
#if defined(__APPLE__)
  testConcurrentProcessPipeSetup();
#endif
  testTime();
  assert(zeno_runtime_fs_remove_dir_all(byteView(root)) ==
         ZENO_RUNTIME_HOST_OK);
  int32_t exists = 1;
  assert(zeno_runtime_fs_exists(byteView(root), &exists) ==
         ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
  std::puts("zeno runtime host_os smoke test passed");
  return 0;
}
