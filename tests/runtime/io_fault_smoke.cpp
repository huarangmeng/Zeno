#include "host_os.h"

#include <cassert>
#include <cerrno>
#include <sys/stat.h>
#include <sys/types.h>

#if defined(__APPLE__)
#define HOST_SYMBOL(name) "_" name
#else
#define HOST_SYMBOL(name) name
#endif

// This isolated test supplies host functions that fail without setting errno.
extern "C" ssize_t fakeRead(int, void *, size_t) __asm__(HOST_SYMBOL("read"));
extern "C" int fakeLstat(const char *, struct stat *) __asm__(HOST_SYMBOL("lstat"));
extern "C" char *fakeGetcwd(char *, size_t) __asm__(HOST_SYMBOL("getcwd"));

static int reportedError;

extern "C" ssize_t fakeRead(int, void *, size_t) {
  errno = reportedError;
  return -1;
}

extern "C" int fakeLstat(const char *, struct stat *) {
  errno = reportedError;
  return -1;
}

extern "C" char *fakeGetcwd(char *, size_t) {
  errno = reportedError;
  return nullptr;
}

int main() {
  uint8_t input = 0;
  size_t read = 1;
  assert(zeno_runtime_io_read_stdin(&input, 1, &read) ==
         ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assert(read == 0);
  const zeno_runtime_bytes path{reinterpret_cast<const uint8_t *>("test"), 4};
  int32_t exists = 1;
  assert(zeno_runtime_fs_exists(path, &exists) == ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assert(exists == 0);
  zeno_runtime_host_buffer cwd{};
  assert(zeno_runtime_env_current_dir(&cwd) == ZENO_RUNTIME_HOST_SYSTEM_ERROR);
  assert(cwd.data == nullptr && cwd.length == 0 && cwd.capacity == 0);

  reportedError = EACCES;
  assert(zeno_runtime_io_read_stdin(&input, 1, &read) ==
         ZENO_RUNTIME_HOST_PERMISSION_DENIED);
  assert(zeno_runtime_fs_exists(path, &exists) == ZENO_RUNTIME_HOST_PERMISSION_DENIED);
  reportedError = EAGAIN;
  assert(zeno_runtime_io_read_stdin(&input, 1, &read) ==
         ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(read == 0);
  reportedError = ENOENT;
  assert(zeno_runtime_fs_exists(path, &exists) == ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
}
