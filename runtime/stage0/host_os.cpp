#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(__APPLE__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif

#include "host_os.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern "C" char **environ;

struct zeno_stage0_file {
  int descriptor;
  bool writable;
};

namespace {

constexpr size_t kBufferInitialCapacity = 4096;
constexpr size_t kCopyChunk = 8192;

int32_t spawnStatusFromErrno(int error) noexcept {
  switch (error) {
  case ENOENT:
  case ENOTDIR:
    return ZENO_STAGE0_HOST_NOT_FOUND;
  case EACCES:
  case EPERM:
    return ZENO_STAGE0_HOST_PERMISSION_DENIED;
  default:
    return ZENO_STAGE0_HOST_SPAWN_FAILED;
  }
}

int32_t hostStatusFromErrno(int error) noexcept {
  switch (error) {
  case ENOENT:
    return ZENO_STAGE0_HOST_NOT_FOUND;
  case EACCES:
  case EPERM:
    return ZENO_STAGE0_HOST_PERMISSION_DENIED;
  case EEXIST:
  case ENOTEMPTY:
    return ZENO_STAGE0_HOST_ALREADY_EXISTS;
  case EILSEQ:
    return ZENO_STAGE0_HOST_INVALID_UTF8;
  case EINTR:
    return ZENO_STAGE0_HOST_INTERRUPTED;
  case EBADF:
    return ZENO_STAGE0_HOST_CLOSED;
  case ENOMEM:
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  case EINVAL:
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  default:
    return ZENO_STAGE0_HOST_SYSTEM_ERROR;
  }
}

bool isValidUtf8(const uint8_t *data, size_t length) noexcept {
  size_t index = 0;
  while (index < length) {
    const uint8_t first = data[index];
    if (first < 0x80) {
      ++index;
      continue;
    }

    size_t continuationCount = 0;
    uint32_t codepoint = 0;
    uint32_t minimum = 0;
    if ((first & 0xE0) == 0xC0) {
      continuationCount = 1;
      codepoint = first & 0x1Fu;
      minimum = 0x80;
    } else if ((first & 0xF0) == 0xE0) {
      continuationCount = 2;
      codepoint = first & 0x0Fu;
      minimum = 0x800;
    } else if ((first & 0xF8) == 0xF0) {
      continuationCount = 3;
      codepoint = first & 0x07u;
      minimum = 0x10000;
    } else {
      return false;
    }

    if (length - index - 1 < continuationCount) {
      return false;
    }
    for (size_t offset = 0; offset < continuationCount; ++offset) {
      const uint8_t next = data[index + 1 + offset];
      if ((next & 0xC0) != 0x80) {
        return false;
      }
      codepoint = (codepoint << 6) | (next & 0x3Fu);
    }
    if (codepoint < minimum || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return false;
    }
    index += continuationCount + 1;
  }
  return true;
}

int32_t validateUtf8Text(zeno_stage0_bytes bytes) noexcept {
  if (bytes.length != 0 && bytes.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (!isValidUtf8(bytes.data, bytes.length)) {
    return ZENO_STAGE0_HOST_INVALID_UTF8;
  }
  return ZENO_STAGE0_HOST_OK;
}

int32_t validateCStringText(zeno_stage0_bytes bytes, bool allowEmpty) noexcept {
  if (bytes.length != 0 && bytes.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (!allowEmpty && bytes.length == 0) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (!isValidUtf8(bytes.data, bytes.length)) {
    return ZENO_STAGE0_HOST_INVALID_UTF8;
  }
  if (bytes.length != 0 &&
      std::memchr(bytes.data, 0, bytes.length) != nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  return ZENO_STAGE0_HOST_OK;
}

void zeroBuffer(zeno_stage0_host_buffer *buffer) noexcept {
  buffer->data = nullptr;
  buffer->length = 0;
  buffer->capacity = 0;
}

int32_t allocateHostBuffer(zeno_stage0_host_buffer *buffer,
                           size_t capacity) noexcept {
  void *memory = zeno_stage0_allocator_allocate(capacity, 1);
  if (memory == nullptr) {
    zeroBuffer(buffer);
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  buffer->data = static_cast<uint8_t *>(memory);
  buffer->length = 0;
  buffer->capacity = capacity;
  return ZENO_STAGE0_HOST_OK;
}

int32_t copyToHostBuffer(zeno_stage0_bytes source,
                         zeno_stage0_host_buffer *out) noexcept {
  zeroBuffer(out);
  const size_t capacity = source.length == 0 ? 1 : source.length;
  const int32_t status = allocateHostBuffer(out, capacity);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (source.length != 0) {
    std::memcpy(out->data, source.data, source.length);
  }
  out->length = source.length;
  return ZENO_STAGE0_HOST_OK;
}

int32_t ensureHostBufferStorage(zeno_stage0_host_buffer *buffer) noexcept {
  if (buffer->data != nullptr) {
    return ZENO_STAGE0_HOST_OK;
  }
  return allocateHostBuffer(buffer, 1);
}

int32_t appendToHostBuffer(zeno_stage0_host_buffer *buffer,
                           const uint8_t *data,
                           size_t length) noexcept {
  if (length == 0) {
    return ZENO_STAGE0_HOST_OK;
  }
  if (data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  const size_t maximum = std::numeric_limits<size_t>::max();
  if (buffer->length > maximum - length) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  const size_t needed = buffer->length + length;
  if (needed > buffer->capacity) {
    size_t newCapacity = buffer->capacity == 0 ? kBufferInitialCapacity
                                               : buffer->capacity;
    while (newCapacity < needed) {
      if (newCapacity > maximum / 2) {
        newCapacity = needed;
        break;
      }
      newCapacity *= 2;
    }
    void *grown = zeno_stage0_allocator_reallocate(
        buffer->data, buffer->capacity, 1, newCapacity, 1);
    if (grown == nullptr) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    buffer->data = static_cast<uint8_t *>(grown);
    buffer->capacity = newCapacity;
  }
  std::memcpy(buffer->data + buffer->length, data, length);
  buffer->length = needed;
  return ZENO_STAGE0_HOST_OK;
}

struct OwnedCString {
  char *data = nullptr;
  size_t length = 0;

  OwnedCString() = default;
  OwnedCString(const OwnedCString &) = delete;
  OwnedCString &operator=(const OwnedCString &) = delete;
  ~OwnedCString() { std::free(data); }
};

int32_t assignCString(zeno_stage0_bytes bytes, OwnedCString *out) noexcept {
  if (bytes.length == std::numeric_limits<size_t>::max()) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  char *copy = static_cast<char *>(std::malloc(bytes.length + 1));
  if (copy == nullptr) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  if (bytes.length != 0) {
    std::memcpy(copy, bytes.data, bytes.length);
  }
  copy[bytes.length] = '\0';
  out->data = copy;
  out->length = bytes.length;
  return ZENO_STAGE0_HOST_OK;
}

int32_t createCString(zeno_stage0_bytes bytes,
                      bool allowEmpty,
                      OwnedCString *out) noexcept {
  const int32_t status = validateCStringText(bytes, allowEmpty);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  return assignCString(bytes, out);
}

int32_t joinPathBytes(const char *base,
                      size_t baseLength,
                      const char *name,
                      size_t nameLength,
                      OwnedCString *out) noexcept {
  const size_t maximum = std::numeric_limits<size_t>::max();
  const bool needsSlash = baseLength != 0 && base[baseLength - 1] != '/';
  const size_t extra = needsSlash ? 1 : 0;
  if (baseLength > maximum - extra) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  const size_t partial = baseLength + extra;
  if (partial > maximum - nameLength) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  const size_t total = partial + nameLength;
  if (total == maximum) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  char *buffer = static_cast<char *>(std::malloc(total + 1));
  if (buffer == nullptr) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  if (baseLength != 0) {
    std::memcpy(buffer, base, baseLength);
  }
  size_t offset = baseLength;
  if (needsSlash) {
    buffer[offset++] = '/';
  }
  if (nameLength != 0) {
    std::memcpy(buffer + offset, name, nameLength);
  }
  offset += nameLength;
  buffer[offset] = '\0';
  out->data = buffer;
  out->length = total;
  return ZENO_STAGE0_HOST_OK;
}

int openWithRetry(const char *path, int flags, mode_t mode) noexcept {
  int descriptor = -1;
  do {
    descriptor = ::open(path, flags, mode);
  } while (descriptor < 0 && errno == EINTR);
  return descriptor;
}

int syncDescriptor(int descriptor) noexcept {
  for (;;) {
    if (::fsync(descriptor) == 0) {
      return 0;
    }
    if (errno != EINTR) {
      return errno;
    }
  }
}

bool writeAllDescriptor(int descriptor,
                        const uint8_t *data,
                        size_t length,
                        size_t *outWritten,
                        int *outError) noexcept {
  *outWritten = 0;
  *outError = 0;
  const size_t maximumChunk =
      static_cast<size_t>(std::numeric_limits<ssize_t>::max());
  size_t offset = 0;
  while (offset < length) {
    const size_t remaining = length - offset;
    const size_t request = remaining < maximumChunk ? remaining : maximumChunk;
    const ssize_t count = ::write(descriptor, data + offset, request);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      *outError = errno;
      *outWritten = offset;
      return false;
    }
    if (count == 0) {
      *outError = EIO;
      *outWritten = offset;
      return false;
    }
    offset += static_cast<size_t>(count);
  }
  *outWritten = offset;
  return true;
}

int32_t readAllFromDescriptor(int descriptor,
                              zeno_stage0_host_buffer *out) noexcept {
  zeroBuffer(out);
  uint8_t chunk[kCopyChunk];
  for (;;) {
    ssize_t count = 0;
    do {
      count = ::read(descriptor, chunk, sizeof(chunk));
    } while (count < 0 && errno == EINTR);
    if (count < 0) {
      const int error = errno;
      zeno_stage0_host_buffer_free(out);
      return hostStatusFromErrno(error);
    }
    if (count == 0) {
      break;
    }
    const int32_t status =
        appendToHostBuffer(out, chunk, static_cast<size_t>(count));
    if (status != ZENO_STAGE0_HOST_OK) {
      zeno_stage0_host_buffer_free(out);
      return status;
    }
  }
  if (out->data == nullptr) {
    const int32_t status = allocateHostBuffer(out, 1);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
  }
  return ZENO_STAGE0_HOST_OK;
}

uint32_t fileKindFromMode(mode_t mode) noexcept {
  if (S_ISREG(mode)) {
    return ZENO_STAGE0_FILE_KIND_FILE;
  }
  if (S_ISDIR(mode)) {
    return ZENO_STAGE0_FILE_KIND_DIRECTORY;
  }
  if (S_ISLNK(mode)) {
    return ZENO_STAGE0_FILE_KIND_SYMLINK;
  }
  return ZENO_STAGE0_FILE_KIND_OTHER;
}

int32_t openFileHandle(const char *path,
                       int flags,
                       mode_t mode,
                       bool writable,
                       zeno_stage0_file **outFile) noexcept {
  const int descriptor = openWithRetry(path, flags, mode);
  if (descriptor < 0) {
    return hostStatusFromErrno(errno);
  }
  auto *handle =
      static_cast<zeno_stage0_file *>(std::malloc(sizeof(zeno_stage0_file)));
  if (handle == nullptr) {
    (void)::close(descriptor);
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  handle->descriptor = descriptor;
  handle->writable = writable;
  *outFile = handle;
  return ZENO_STAGE0_HOST_OK;
}

int32_t removeTreeAt(const char *path) noexcept {
  struct stat info {};
  if (::lstat(path, &info) != 0) {
    return hostStatusFromErrno(errno);
  }
  if (!S_ISDIR(info.st_mode)) {
    return hostStatusFromErrno(ENOTDIR);
  }
  DIR *directory = ::opendir(path);
  if (directory == nullptr) {
    return hostStatusFromErrno(errno);
  }
  const size_t pathLength = std::strlen(path);
  int32_t status = ZENO_STAGE0_HOST_OK;
  for (;;) {
    errno = 0;
    struct dirent *entry = ::readdir(directory);
    if (entry == nullptr) {
      if (errno != 0) {
        status = hostStatusFromErrno(errno);
      }
      break;
    }
    const char *name = entry->d_name;
    if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
      continue;
    }
    OwnedCString childPath;
    status = joinPathBytes(path, pathLength, name, std::strlen(name),
                           &childPath);
    if (status != ZENO_STAGE0_HOST_OK) {
      break;
    }
    struct stat childInfo {};
    if (::lstat(childPath.data, &childInfo) != 0) {
      status = hostStatusFromErrno(errno);
      break;
    }
    if (S_ISDIR(childInfo.st_mode)) {
      status = removeTreeAt(childPath.data);
      if (status != ZENO_STAGE0_HOST_OK) {
        break;
      }
    } else if (::unlink(childPath.data) != 0) {
      status = hostStatusFromErrno(errno);
      break;
    }
  }
  int closeError = 0;
  if (::closedir(directory) != 0) {
    closeError = errno;
  }
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (closeError != 0) {
    return hostStatusFromErrno(closeError);
  }
  if (::rmdir(path) != 0) {
    return hostStatusFromErrno(errno);
  }
  return ZENO_STAGE0_HOST_OK;
}

const char *const *g_processArgv = nullptr;
int32_t g_argc = 0;

struct OwnedCharPointerArray {
  char **values = nullptr;
  char *storage = nullptr;

  OwnedCharPointerArray() = default;
  OwnedCharPointerArray(const OwnedCharPointerArray &) = delete;
  OwnedCharPointerArray &operator=(const OwnedCharPointerArray &) = delete;
  ~OwnedCharPointerArray() {
    std::free(values);
    std::free(storage);
  }
};

int32_t buildArgv(const char *argv0,
                  const zeno_stage0_bytes *args,
                  size_t argCount,
                  OwnedCharPointerArray *out) noexcept {
  const size_t maximum = std::numeric_limits<size_t>::max();
  if (argCount > maximum - 2 ||
      argCount + 2 > maximum / sizeof(char *)) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  size_t storageSize = 0;
  for (size_t index = 0; index < argCount; ++index) {
    const size_t length = args[index].length;
    if (length == maximum ||
        storageSize > maximum - (length + 1)) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    storageSize += length + 1;
  }
  auto **values = static_cast<char **>(
      std::malloc((argCount + 2) * sizeof(char *)));
  if (values == nullptr) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  char *storage = nullptr;
  if (storageSize != 0) {
    storage = static_cast<char *>(std::malloc(storageSize));
    if (storage == nullptr) {
      std::free(values);
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
  }
  values[0] = const_cast<char *>(argv0);
  size_t offset = 0;
  for (size_t index = 0; index < argCount; ++index) {
    const size_t length = args[index].length;
    if (length != 0) {
      std::memcpy(storage + offset, args[index].data, length);
    }
    storage[offset + length] = '\0';
    values[index + 1] = storage + offset;
    offset += length + 1;
  }
  values[argCount + 1] = nullptr;
  out->values = values;
  out->storage = storage;
  return ZENO_STAGE0_HOST_OK;
}

bool overrideKeyEqual(zeno_stage0_bytes left,
                      zeno_stage0_bytes right) noexcept {
  return left.length == right.length &&
         (left.length == 0 ||
          std::memcmp(left.data, right.data, left.length) == 0);
}

bool overrideIsShadowed(const zeno_stage0_proc_env_entry *overrides,
                        size_t count,
                        size_t index) noexcept {
  for (size_t later = index + 1; later < count; ++later) {
    if (overrideKeyEqual(overrides[index].key, overrides[later].key)) {
      return true;
    }
  }
  return false;
}

bool environmentEntryMatchesKey(const char *entry,
                                zeno_stage0_bytes key) noexcept {
  size_t length = 0;
  while (entry[length] != '\0' && entry[length] != '=') {
    ++length;
  }
  return length == key.length &&
         (key.length == 0 ||
          std::memcmp(entry, key.data, key.length) == 0);
}

int32_t buildEnvironmentWithOverrides(
    const zeno_stage0_proc_env_entry *overrides,
    size_t overrideCount,
    OwnedCharPointerArray *out) noexcept {
  const size_t maximum = std::numeric_limits<size_t>::max();
  size_t uniqueOverrides = 0;
  for (size_t index = 0; index < overrideCount; ++index) {
    if (!overrideIsShadowed(overrides, overrideCount, index)) {
      ++uniqueOverrides;
    }
  }

  size_t inheritedCount = 0;
  if (environ != nullptr) {
    for (char **entry = environ; *entry != nullptr; ++entry) {
      bool overridden = false;
      for (size_t index = 0; index < overrideCount; ++index) {
        if (environmentEntryMatchesKey(*entry, overrides[index].key)) {
          overridden = true;
          break;
        }
      }
      if (!overridden) {
        ++inheritedCount;
      }
    }
  }
  if (inheritedCount > maximum - uniqueOverrides) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  const size_t entryCount = inheritedCount + uniqueOverrides;
  if (entryCount >= maximum / sizeof(char *)) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }

  size_t storageSize = 0;
  for (size_t index = 0; index < overrideCount; ++index) {
    if (overrideIsShadowed(overrides, overrideCount, index)) {
      continue;
    }
    const size_t keyLength = overrides[index].key.length;
    const size_t valueLength = overrides[index].value.length;
    if (keyLength >= maximum || valueLength >= maximum) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    if (keyLength + 1 > maximum - valueLength) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    const size_t entrySize = keyLength + 1 + valueLength + 1;
    if (entrySize < keyLength || storageSize > maximum - entrySize) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    storageSize += entrySize;
  }

  auto **values = static_cast<char **>(
      std::malloc((entryCount + 1) * sizeof(char *)));
  if (values == nullptr) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  char *storage = nullptr;
  if (storageSize != 0) {
    storage = static_cast<char *>(std::malloc(storageSize));
    if (storage == nullptr) {
      std::free(values);
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
  }

  size_t outputIndex = 0;
  if (environ != nullptr) {
    for (char **entry = environ; *entry != nullptr; ++entry) {
      bool overridden = false;
      for (size_t index = 0; index < overrideCount; ++index) {
        if (environmentEntryMatchesKey(*entry, overrides[index].key)) {
          overridden = true;
          break;
        }
      }
      if (!overridden) {
        values[outputIndex++] = *entry;
      }
    }
  }
  size_t offset = 0;
  for (size_t index = 0; index < overrideCount; ++index) {
    if (overrideIsShadowed(overrides, overrideCount, index)) {
      continue;
    }
    const zeno_stage0_proc_env_entry &entry = overrides[index];
    char *start = storage + offset;
    if (entry.key.length != 0) {
      std::memcpy(start, entry.key.data, entry.key.length);
    }
    size_t cursor = offset + entry.key.length;
    storage[cursor++] = '=';
    if (entry.value.length != 0) {
      std::memcpy(storage + cursor, entry.value.data, entry.value.length);
    }
    cursor += entry.value.length;
    storage[cursor++] = '\0';
    values[outputIndex++] = start;
    offset = cursor;
  }
  values[outputIndex] = nullptr;
  out->values = values;
  out->storage = storage;
  return ZENO_STAGE0_HOST_OK;
}

bool findLastOverride(const zeno_stage0_proc_env_entry *overrides,
                      size_t count,
                      const char *keyData,
                      size_t keyLength,
                      zeno_stage0_bytes *outValue) noexcept {
  bool found = false;
  for (size_t index = 0; index < count; ++index) {
    const zeno_stage0_bytes key = overrides[index].key;
    if (key.length == keyLength &&
        (keyLength == 0 ||
         std::memcmp(key.data, keyData, keyLength) == 0)) {
      *outValue = overrides[index].value;
      found = true;
    }
  }
  return found;
}

int32_t resolveProgramOnPath(const OwnedCString &program,
                             const zeno_stage0_proc_env_entry *overrides,
                             size_t overrideCount,
                             OwnedCString *out) noexcept {
  zeno_stage0_bytes pathOverride{};
  const char *pathData = nullptr;
  size_t pathLength = 0;
  if (findLastOverride(overrides, overrideCount, "PATH", 4, &pathOverride)) {
    pathData = reinterpret_cast<const char *>(pathOverride.data);
    pathLength = pathOverride.length;
  } else {
    const char *environmentPath = std::getenv("PATH");
    if (environmentPath != nullptr) {
      pathData = environmentPath;
      pathLength = std::strlen(environmentPath);
    } else {
      static constexpr char kDefaultPath[] = "/bin:/usr/bin";
      pathData = kDefaultPath;
      pathLength = sizeof(kDefaultPath) - 1;
    }
  }

  const size_t maximum = std::numeric_limits<size_t>::max();
  size_t start = 0;
  for (;;) {
    size_t end = start;
    while (end < pathLength && pathData[end] != ':') {
      ++end;
    }
    const size_t componentLength = end - start;
    size_t candidateLength = 0;
    if (componentLength == 0) {
      candidateLength = program.length;
    } else {
      const bool needsSlash = pathData[start + componentLength - 1] != '/';
      const size_t extra = needsSlash ? 1 : 0;
      if (componentLength > maximum - extra) {
        return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
      }
      const size_t partial = componentLength + extra;
      if (partial > maximum - program.length) {
        return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
      }
      candidateLength = partial + program.length;
    }
    if (candidateLength == maximum) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    char *candidate = static_cast<char *>(std::malloc(candidateLength + 1));
    if (candidate == nullptr) {
      return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
    }
    size_t cursor = 0;
    if (componentLength != 0) {
      std::memcpy(candidate, pathData + start, componentLength);
      cursor += componentLength;
      if (pathData[start + componentLength - 1] != '/') {
        candidate[cursor++] = '/';
      }
    }
    if (program.length != 0) {
      std::memcpy(candidate + cursor, program.data, program.length);
    }
    cursor += program.length;
    candidate[cursor] = '\0';
    if (::access(candidate, X_OK) == 0) {
      struct stat info {};
      if (::stat(candidate, &info) == 0 && S_ISREG(info.st_mode)) {
        out->data = candidate;
        out->length = candidateLength;
        return ZENO_STAGE0_HOST_OK;
      }
    }
    std::free(candidate);
    if (end == pathLength) {
      break;
    }
    start = end + 1;
  }
  return ZENO_STAGE0_HOST_OK;
}

struct OwnedPipe {
  int read = -1;
  int write = -1;

  OwnedPipe() = default;
  OwnedPipe(const OwnedPipe &) = delete;
  OwnedPipe &operator=(const OwnedPipe &) = delete;
  ~OwnedPipe() {
    closeRead();
    closeWrite();
  }

  void closeRead() noexcept {
    if (read >= 0) {
      (void)::close(read);
      read = -1;
    }
  }

  void closeWrite() noexcept {
    if (write >= 0) {
      (void)::close(write);
      write = -1;
    }
  }
};

int32_t setCloseOnExec(int descriptor) noexcept {
  for (;;) {
    const int flags = ::fcntl(descriptor, F_GETFD);
    if (flags < 0) {
      if (errno == EINTR) {
        continue;
      }
      return errno;
    }
    if ((flags & FD_CLOEXEC) != 0) {
      return 0;
    }
    if (::fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC) == 0) {
      return 0;
    }
    if (errno != EINTR) {
      return errno;
    }
  }
}

int32_t createCloexecPipe(OwnedPipe *out) noexcept {
  int descriptors[2] = {-1, -1};
  if (::pipe(descriptors) != 0) {
    return hostStatusFromErrno(errno);
  }
  for (int descriptor : descriptors) {
    const int error = setCloseOnExec(descriptor);
    if (error != 0) {
      (void)::close(descriptors[0]);
      (void)::close(descriptors[1]);
      return hostStatusFromErrno(error);
    }
  }
  out->read = descriptors[0];
  out->write = descriptors[1];
  return ZENO_STAGE0_HOST_OK;
}

int32_t drainCapturePipes(OwnedPipe *stdoutPipe,
                          OwnedPipe *stderrPipe,
                          zeno_stage0_host_buffer *stdoutBytes,
                          zeno_stage0_host_buffer *stderrBytes) noexcept {
  zeroBuffer(stdoutBytes);
  zeroBuffer(stderrBytes);
  for (;;) {
    struct pollfd descriptors[2] {};
    int bufferIndices[2] = {-1, -1};
    nfds_t count = 0;
    if (stdoutPipe->read >= 0) {
      descriptors[count].fd = stdoutPipe->read;
      descriptors[count].events = POLLIN;
      bufferIndices[count] = 0;
      ++count;
    }
    if (stderrPipe->read >= 0) {
      descriptors[count].fd = stderrPipe->read;
      descriptors[count].events = POLLIN;
      bufferIndices[count] = 1;
      ++count;
    }
    if (count == 0) {
      return ZENO_STAGE0_HOST_OK;
    }
    const int ready = ::poll(descriptors, count, -1);
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      return hostStatusFromErrno(errno);
    }
    for (nfds_t index = 0; index < count; ++index) {
      if (descriptors[index].revents == 0) {
        continue;
      }
      if ((descriptors[index].revents & POLLNVAL) != 0) {
        return ZENO_STAGE0_HOST_SYSTEM_ERROR;
      }
      uint8_t chunk[kCopyChunk];
      ssize_t bytesRead = 0;
      do {
        bytesRead = ::read(descriptors[index].fd, chunk, sizeof(chunk));
      } while (bytesRead < 0 && errno == EINTR);
      if (bytesRead < 0) {
        return hostStatusFromErrno(errno);
      }
      OwnedPipe *pipe =
          bufferIndices[index] == 0 ? stdoutPipe : stderrPipe;
      zeno_stage0_host_buffer *buffer =
          bufferIndices[index] == 0 ? stdoutBytes : stderrBytes;
      if (bytesRead == 0) {
        (void)::close(pipe->read);
        pipe->read = -1;
        continue;
      }
      const int32_t status = appendToHostBuffer(
          buffer, chunk, static_cast<size_t>(bytesRead));
      if (status != ZENO_STAGE0_HOST_OK) {
        return status;
      }
    }
  }
}

[[noreturn]] void failChildExec(int errorDescriptor, int error) noexcept {
  const int value = error;
  const char *bytes = reinterpret_cast<const char *>(&value);
  size_t offset = 0;
  while (offset < sizeof(value)) {
    const ssize_t count =
        ::write(errorDescriptor, bytes + offset, sizeof(value) - offset);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (count == 0) {
      break;
    }
    offset += static_cast<size_t>(count);
  }
  ::_exit(127);
}

} // namespace

extern "C" void
zeno_stage0_host_buffer_free(zeno_stage0_host_buffer *buffer) noexcept {
  if (buffer == nullptr) {
    return;
  }
  if (buffer->data != nullptr) {
    zeno_stage0_allocator_deallocate(buffer->data, buffer->capacity, 1);
  }
  zeroBuffer(buffer);
}

/* =========================================================================
 * Console & Synchronous File IO
 * ========================================================================= */

extern "C" int32_t
zeno_stage0_io_write_stdout(zeno_stage0_bytes data,
                            size_t *out_written) noexcept {
  if (out_written == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_written = 0;
  if (data.length != 0 && data.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  size_t written = 0;
  int error = 0;
  const bool ok = writeAllDescriptor(STDOUT_FILENO, data.data, data.length,
                                     &written, &error);
  *out_written = written;
  return ok ? ZENO_STAGE0_HOST_OK : hostStatusFromErrno(error);
}

extern "C" int32_t
zeno_stage0_io_write_stderr(zeno_stage0_bytes data,
                            size_t *out_written) noexcept {
  if (out_written == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_written = 0;
  if (data.length != 0 && data.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  size_t written = 0;
  int error = 0;
  const bool ok = writeAllDescriptor(STDERR_FILENO, data.data, data.length,
                                     &written, &error);
  *out_written = written;
  return ok ? ZENO_STAGE0_HOST_OK : hostStatusFromErrno(error);
}

extern "C" int32_t
zeno_stage0_io_file_open(zeno_stage0_bytes path,
                         zeno_stage0_file **out_file) noexcept {
  if (out_file == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_file = nullptr;
  OwnedCString pathString;
  const int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  return openFileHandle(pathString.data, O_RDONLY | O_CLOEXEC, 0, false,
                        out_file);
}

extern "C" int32_t
zeno_stage0_io_file_create(zeno_stage0_bytes path,
                           zeno_stage0_file **out_file) noexcept {
  if (out_file == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_file = nullptr;
  OwnedCString pathString;
  const int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  return openFileHandle(pathString.data,
                        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666, true,
                        out_file);
}

extern "C" int32_t
zeno_stage0_io_file_read(zeno_stage0_file *file,
                         uint8_t *buffer,
                         size_t capacity,
                         size_t *out_read) noexcept {
  if (out_read == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_read = 0;
  if (file == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (capacity != 0 && buffer == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (capacity == 0) {
    return ZENO_STAGE0_HOST_OK;
  }
  const size_t maximumChunk =
      static_cast<size_t>(std::numeric_limits<ssize_t>::max());
  const size_t request = capacity < maximumChunk ? capacity : maximumChunk;
  ssize_t count = 0;
  do {
    count = ::read(file->descriptor, buffer, request);
  } while (count < 0 && errno == EINTR);
  if (count < 0) {
    return hostStatusFromErrno(errno);
  }
  *out_read = static_cast<size_t>(count);
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_io_file_write(zeno_stage0_file *file,
                          zeno_stage0_bytes data,
                          size_t *out_written) noexcept {
  if (out_written == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_written = 0;
  if (file == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (data.length != 0 && data.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  size_t written = 0;
  int error = 0;
  const bool ok = writeAllDescriptor(file->descriptor, data.data, data.length,
                                     &written, &error);
  *out_written = written;
  return ok ? ZENO_STAGE0_HOST_OK : hostStatusFromErrno(error);
}

extern "C" int32_t
zeno_stage0_io_file_flush(zeno_stage0_file *file) noexcept {
  if (file == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (!file->writable) {
    return ZENO_STAGE0_HOST_OK;
  }
  const int error = syncDescriptor(file->descriptor);
  return error == 0 ? ZENO_STAGE0_HOST_OK : hostStatusFromErrno(error);
}

extern "C" int32_t
zeno_stage0_io_file_close(zeno_stage0_file *file) noexcept {
  if (file == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  int32_t result = ZENO_STAGE0_HOST_OK;
  if (::close(file->descriptor) != 0) {
    result = hostStatusFromErrno(errno);
  }
  std::free(file);
  return result;
}

/* =========================================================================
 * Filesystem
 * ========================================================================= */

extern "C" int32_t
zeno_stage0_fs_read_all(zeno_stage0_bytes path,
                        zeno_stage0_host_buffer *out_bytes) noexcept {
  if (out_bytes == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  zeroBuffer(out_bytes);
  OwnedCString pathString;
  int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  const int descriptor =
      openWithRetry(pathString.data, O_RDONLY | O_CLOEXEC, 0);
  if (descriptor < 0) {
    return hostStatusFromErrno(errno);
  }
  status = readAllFromDescriptor(descriptor, out_bytes);
  int closeError = 0;
  if (::close(descriptor) != 0) {
    closeError = errno;
  }
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (closeError != 0) {
    zeno_stage0_host_buffer_free(out_bytes);
    return hostStatusFromErrno(closeError);
  }
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_write_all(zeno_stage0_bytes path,
                         zeno_stage0_bytes data) noexcept {
  if (data.length != 0 && data.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  OwnedCString pathString;
  int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  const int descriptor = openWithRetry(
      pathString.data, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
  if (descriptor < 0) {
    return hostStatusFromErrno(errno);
  }
  size_t written = 0;
  int writeError = 0;
  const bool ok = writeAllDescriptor(descriptor, data.data, data.length,
                                     &written, &writeError);
  int closeError = 0;
  if (::close(descriptor) != 0) {
    closeError = errno;
  }
  if (!ok) {
    return hostStatusFromErrno(writeError);
  }
  if (closeError != 0) {
    return hostStatusFromErrno(closeError);
  }
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_write_atomic(zeno_stage0_bytes path,
                            zeno_stage0_bytes data) noexcept {
  if (data.length != 0 && data.data == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  OwnedCString pathString;
  int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }

  const size_t maximum = std::numeric_limits<size_t>::max();
  size_t slash = 0;
  for (size_t index = pathString.length; index > 0; --index) {
    if (pathString.data[index - 1] == '/') {
      slash = index;
      break;
    }
  }

  static std::atomic<uint64_t> temporaryCounter{0};
  char suffix[80];
  uint64_t identifier =
      temporaryCounter.fetch_add(1, std::memory_order_relaxed);
  int suffixLength = std::snprintf(
      suffix, sizeof(suffix), ".zeno-tmp-%lld-%016llx",
      static_cast<long long>(::getpid()),
      static_cast<unsigned long long>(identifier));
  if (suffixLength <= 0 ||
      static_cast<size_t>(suffixLength) >= sizeof(suffix) ||
      slash > maximum - static_cast<size_t>(suffixLength) - 1) {
    return ZENO_STAGE0_HOST_SYSTEM_ERROR;
  }
  const size_t temporaryLength = slash + static_cast<size_t>(suffixLength);
  OwnedCString temporaryPath;
  temporaryPath.data = static_cast<char *>(std::malloc(temporaryLength + 1));
  if (temporaryPath.data == nullptr) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  temporaryPath.length = temporaryLength;
  if (slash != 0) {
    std::memcpy(temporaryPath.data, pathString.data, slash);
  }
  std::memcpy(temporaryPath.data + slash, suffix,
              static_cast<size_t>(suffixLength));
  temporaryPath.data[temporaryLength] = '\0';

  int descriptor = -1;
  for (int attempt = 0; attempt < 128; ++attempt) {
    descriptor = openWithRetry(temporaryPath.data,
                               O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (descriptor >= 0) {
      break;
    }
    const int error = errno;
    if (error != EEXIST) {
      return hostStatusFromErrno(error);
    }
    identifier = temporaryCounter.fetch_add(1, std::memory_order_relaxed);
    const int rewritten = std::snprintf(
        temporaryPath.data + slash,
        temporaryPath.length - slash + 1,
        ".zeno-tmp-%lld-%016llx",
        static_cast<long long>(::getpid()),
        static_cast<unsigned long long>(identifier));
    if (rewritten != suffixLength) {
      return ZENO_STAGE0_HOST_SYSTEM_ERROR;
    }
  }
  if (descriptor < 0) {
    return ZENO_STAGE0_HOST_ALREADY_EXISTS;
  }

  size_t written = 0;
  int writeError = 0;
  if (!writeAllDescriptor(descriptor, data.data, data.length, &written,
                          &writeError)) {
    const int32_t writeStatus = hostStatusFromErrno(writeError);
    (void)::close(descriptor);
    (void)::unlink(temporaryPath.data);
    return writeStatus;
  }
  const int syncError = syncDescriptor(descriptor);
  if (syncError != 0) {
    const int32_t syncStatus = hostStatusFromErrno(syncError);
    (void)::close(descriptor);
    (void)::unlink(temporaryPath.data);
    return syncStatus;
  }
  if (::close(descriptor) != 0) {
    const int32_t closeStatus = hostStatusFromErrno(errno);
    (void)::unlink(temporaryPath.data);
    return closeStatus;
  }
  if (::rename(temporaryPath.data, pathString.data) != 0) {
    const int32_t renameStatus = hostStatusFromErrno(errno);
    (void)::unlink(temporaryPath.data);
    return renameStatus;
  }
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_create_dir_all(zeno_stage0_bytes path) noexcept {
  OwnedCString pathString;
  int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  size_t length = pathString.length;
  while (length > 1 && pathString.data[length - 1] == '/') {
    pathString.data[--length] = '\0';
  }
  for (size_t index = 1; index <= length; ++index) {
    if (index != length && pathString.data[index] != '/') {
      continue;
    }
    if (pathString.data[index - 1] == '/') {
      continue;
    }
    const char saved = pathString.data[index];
    pathString.data[index] = '\0';
    if (::mkdir(pathString.data, 0777) != 0) {
      const int error = errno;
      if (error != EEXIST) {
        pathString.data[index] = saved;
        return hostStatusFromErrno(error);
      }
      struct stat info {};
      if (::stat(pathString.data, &info) != 0) {
        const int statError = errno;
        pathString.data[index] = saved;
        return hostStatusFromErrno(statError);
      }
      if (!S_ISDIR(info.st_mode)) {
        pathString.data[index] = saved;
        return ZENO_STAGE0_HOST_ALREADY_EXISTS;
      }
    }
    pathString.data[index] = saved;
  }
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_remove_file(zeno_stage0_bytes path) noexcept {
  OwnedCString pathString;
  const int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (::unlink(pathString.data) != 0) {
    return hostStatusFromErrno(errno);
  }
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_remove_dir_all(zeno_stage0_bytes path) noexcept {
  OwnedCString pathString;
  const int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  return removeTreeAt(pathString.data);
}

extern "C" int32_t
zeno_stage0_fs_rename(zeno_stage0_bytes from_path,
                      zeno_stage0_bytes to_path) noexcept {
  OwnedCString fromString;
  int32_t status = createCString(from_path, false, &fromString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  OwnedCString toString;
  status = createCString(to_path, false, &toString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (::rename(fromString.data, toString.data) != 0) {
    return hostStatusFromErrno(errno);
  }
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_exists(zeno_stage0_bytes path,
                      int32_t *out_exists) noexcept {
  if (out_exists == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_exists = 0;
  OwnedCString pathString;
  const int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  struct stat info {};
  if (::lstat(pathString.data, &info) == 0) {
    *out_exists = 1;
    return ZENO_STAGE0_HOST_OK;
  }
  const int error = errno;
  if (error == ENOENT || error == ENOTDIR) {
    return ZENO_STAGE0_HOST_OK;
  }
  return hostStatusFromErrno(error);
}

extern "C" int32_t
zeno_stage0_fs_metadata(zeno_stage0_bytes path,
                        zeno_stage0_file_metadata *out_metadata) noexcept {
  if (out_metadata == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_metadata = zeno_stage0_file_metadata{};
  OwnedCString pathString;
  const int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  struct stat info {};
  if (::lstat(pathString.data, &info) != 0) {
    return hostStatusFromErrno(errno);
  }
  out_metadata->kind = fileKindFromMode(info.st_mode);
  out_metadata->reserved = 0;
  out_metadata->size =
      info.st_size < 0 ? 0 : static_cast<uint64_t>(info.st_size);
  const time_t modified = info.st_mtime;
  out_metadata->modified_unix_secs =
      modified < 0 ? 0 : static_cast<uint64_t>(modified);
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_fs_canonicalize(zeno_stage0_bytes path,
                            zeno_stage0_host_buffer *out_path) noexcept {
  if (out_path == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  zeroBuffer(out_path);
  OwnedCString pathString;
  int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  char *resolved = ::realpath(pathString.data, nullptr);
  if (resolved == nullptr) {
    return hostStatusFromErrno(errno);
  }
  const size_t length = std::strlen(resolved);
  const zeno_stage0_bytes bytes{reinterpret_cast<const uint8_t *>(resolved),
                                length};
  status = validateUtf8Text(bytes);
  if (status == ZENO_STAGE0_HOST_OK) {
    status = copyToHostBuffer(bytes, out_path);
  }
  std::free(resolved);
  if (status != ZENO_STAGE0_HOST_OK) {
    zeroBuffer(out_path);
  }
  return status;
}

extern "C" int32_t
zeno_stage0_fs_read_dir(zeno_stage0_bytes path,
                        zeno_stage0_dir_list *out_list) noexcept {
  if (out_list == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  out_list->entries = nullptr;
  out_list->count = 0;
  OwnedCString pathString;
  int32_t status = createCString(path, false, &pathString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  DIR *directory = ::opendir(pathString.data);
  if (directory == nullptr) {
    return hostStatusFromErrno(errno);
  }

  zeno_stage0_dir_entry *temporary = nullptr;
  size_t count = 0;
  size_t capacity = 0;
  const auto releaseTemporary = [&]() noexcept {
    for (size_t index = 0; index < count; ++index) {
      zeno_stage0_host_buffer_free(&temporary[index].name);
      zeno_stage0_host_buffer_free(&temporary[index].path);
    }
    std::free(temporary);
    temporary = nullptr;
    count = 0;
    capacity = 0;
  };

  int32_t listStatus = ZENO_STAGE0_HOST_OK;
  for (;;) {
    errno = 0;
    struct dirent *entry = ::readdir(directory);
    if (entry == nullptr) {
      if (errno != 0) {
        listStatus = hostStatusFromErrno(errno);
      }
      break;
    }
    const char *name = entry->d_name;
    const size_t nameLength = std::strlen(name);
    if ((nameLength == 1 && name[0] == '.') ||
        (nameLength == 2 && name[0] == '.' && name[1] == '.')) {
      continue;
    }
    const zeno_stage0_bytes nameBytes{
        reinterpret_cast<const uint8_t *>(name), nameLength};
    listStatus = validateUtf8Text(nameBytes);
    if (listStatus != ZENO_STAGE0_HOST_OK) {
      break;
    }
    OwnedCString childPath;
    listStatus = joinPathBytes(pathString.data, pathString.length, name,
                               nameLength, &childPath);
    if (listStatus != ZENO_STAGE0_HOST_OK) {
      break;
    }
    struct stat info {};
    if (::lstat(childPath.data, &info) != 0) {
      listStatus = hostStatusFromErrno(errno);
      break;
    }

    zeno_stage0_dir_entry built{};
    listStatus = copyToHostBuffer(nameBytes, &built.name);
    if (listStatus != ZENO_STAGE0_HOST_OK) {
      break;
    }
    const zeno_stage0_bytes childBytes{
        reinterpret_cast<const uint8_t *>(childPath.data), childPath.length};
    listStatus = copyToHostBuffer(childBytes, &built.path);
    if (listStatus != ZENO_STAGE0_HOST_OK) {
      zeno_stage0_host_buffer_free(&built.name);
      break;
    }
    built.kind = fileKindFromMode(info.st_mode);
    built.reserved = 0;

    if (count == capacity) {
      const size_t maximum = std::numeric_limits<size_t>::max();
      const size_t newCapacity = capacity == 0 ? 16 : capacity * 2;
      if (newCapacity <= capacity ||
          newCapacity >
              maximum / sizeof(zeno_stage0_dir_entry)) {
        zeno_stage0_host_buffer_free(&built.name);
        zeno_stage0_host_buffer_free(&built.path);
        listStatus = ZENO_STAGE0_HOST_OUT_OF_MEMORY;
        break;
      }
      void *grown =
          std::realloc(temporary, newCapacity * sizeof(zeno_stage0_dir_entry));
      if (grown == nullptr) {
        zeno_stage0_host_buffer_free(&built.name);
        zeno_stage0_host_buffer_free(&built.path);
        listStatus = ZENO_STAGE0_HOST_OUT_OF_MEMORY;
        break;
      }
      temporary = static_cast<zeno_stage0_dir_entry *>(grown);
      capacity = newCapacity;
    }
    temporary[count++] = built;
  }

  int closeError = 0;
  if (::closedir(directory) != 0) {
    closeError = errno;
  }
  if (listStatus == ZENO_STAGE0_HOST_OK && closeError != 0) {
    listStatus = hostStatusFromErrno(closeError);
  }
  if (listStatus != ZENO_STAGE0_HOST_OK) {
    releaseTemporary();
    return listStatus;
  }
  if (count == 0) {
    std::free(temporary);
    return ZENO_STAGE0_HOST_OK;
  }
  if (count > 1) {
    std::sort(temporary, temporary + count,
              [](const zeno_stage0_dir_entry &left,
                 const zeno_stage0_dir_entry &right) noexcept {
                const size_t common =
                    left.name.length < right.name.length ? left.name.length
                                                          : right.name.length;
                if (common != 0) {
                  const int comparison =
                      std::memcmp(left.name.data, right.name.data, common);
                  if (comparison != 0) {
                    return comparison < 0;
                  }
                }
                return left.name.length < right.name.length;
              });
  }
  if (count >
      std::numeric_limits<size_t>::max() / sizeof(zeno_stage0_dir_entry)) {
    releaseTemporary();
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  void *finalEntries = zeno_stage0_allocator_allocate(
      count * sizeof(zeno_stage0_dir_entry), alignof(zeno_stage0_dir_entry));
  if (finalEntries == nullptr) {
    releaseTemporary();
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  std::memcpy(finalEntries, temporary,
              count * sizeof(zeno_stage0_dir_entry));
  std::free(temporary);
  out_list->entries = static_cast<zeno_stage0_dir_entry *>(finalEntries);
  out_list->count = count;
  return ZENO_STAGE0_HOST_OK;
}

extern "C" void
zeno_stage0_fs_dir_list_free(zeno_stage0_dir_list *list) noexcept {
  if (list == nullptr) {
    return;
  }
  if (list->entries != nullptr) {
    for (size_t index = 0; index < list->count; ++index) {
      zeno_stage0_host_buffer_free(&list->entries[index].name);
      zeno_stage0_host_buffer_free(&list->entries[index].path);
    }
    zeno_stage0_allocator_deallocate(
        list->entries, list->count * sizeof(zeno_stage0_dir_entry),
        alignof(zeno_stage0_dir_entry));
  }
  list->entries = nullptr;
  list->count = 0;
}

/* =========================================================================
 * Environment & Command-Line Arguments
 * ========================================================================= */

extern "C" void
zeno_stage0_env_init(int32_t argc,
                     const char *const *argv) noexcept {
  if (argc <= 0 || argv == nullptr) {
    g_argc = 0;
    g_processArgv = nullptr;
    return;
  }
  g_argc = argc;
  g_processArgv = argv;
}

extern "C" size_t zeno_stage0_env_argc(void) noexcept {
  return g_argc > 0 ? static_cast<size_t>(g_argc) : size_t{0};
}

extern "C" int32_t
zeno_stage0_env_argv_at(size_t index,
                        zeno_stage0_bytes *out_arg) noexcept {
  if (out_arg == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  out_arg->data = nullptr;
  out_arg->length = 0;
  if (g_processArgv == nullptr || index >= static_cast<size_t>(g_argc)) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  const char *argument = g_processArgv[index];
  if (argument == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  const size_t length = std::strlen(argument);
  const zeno_stage0_bytes bytes{
      reinterpret_cast<const uint8_t *>(argument), length};
  const int32_t status = validateUtf8Text(bytes);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  out_arg->data = bytes.data;
  out_arg->length = length;
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_env_get_var(zeno_stage0_bytes name,
                        zeno_stage0_host_buffer *out_value,
                        int32_t *out_found) noexcept {
  if (out_value == nullptr || out_found == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  zeroBuffer(out_value);
  *out_found = 0;
  int32_t status = validateCStringText(name, false);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (std::memchr(name.data, '=', name.length) != nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  OwnedCString nameString;
  status = assignCString(name, &nameString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  const char *value = std::getenv(nameString.data);
  if (value == nullptr) {
    return ZENO_STAGE0_HOST_OK;
  }
  const size_t length = std::strlen(value);
  const zeno_stage0_bytes bytes{reinterpret_cast<const uint8_t *>(value),
                                length};
  status = validateUtf8Text(bytes);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  status = copyToHostBuffer(bytes, out_value);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  *out_found = 1;
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_env_current_dir(zeno_stage0_host_buffer *out_path) noexcept {
  if (out_path == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  zeroBuffer(out_path);
  size_t capacity = 256;
  char *buffer = static_cast<char *>(std::malloc(capacity));
  if (buffer == nullptr) {
    return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
  }
  for (;;) {
    errno = 0;
    if (::getcwd(buffer, capacity) != nullptr) {
      break;
    }
    const int error = errno;
    if (error == ERANGE) {
      const size_t maximum = std::numeric_limits<size_t>::max();
      if (capacity > maximum / 2) {
        std::free(buffer);
        return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
      }
      const size_t grownCapacity = capacity * 2;
      auto *grown = static_cast<char *>(std::realloc(buffer, grownCapacity));
      if (grown == nullptr) {
        std::free(buffer);
        return ZENO_STAGE0_HOST_OUT_OF_MEMORY;
      }
      buffer = grown;
      capacity = grownCapacity;
      continue;
    }
    std::free(buffer);
    return hostStatusFromErrno(error == 0 ? EIO : error);
  }
  const size_t length = std::strlen(buffer);
  const zeno_stage0_bytes bytes{reinterpret_cast<const uint8_t *>(buffer),
                                length};
  int32_t status = validateUtf8Text(bytes);
  if (status == ZENO_STAGE0_HOST_OK) {
    status = copyToHostBuffer(bytes, out_path);
  }
  std::free(buffer);
  if (status != ZENO_STAGE0_HOST_OK) {
    zeroBuffer(out_path);
  }
  return status;
}

/* =========================================================================
 * Process Control
 * ========================================================================= */

extern "C" ZENO_STAGE0_NORETURN void
zeno_stage0_proc_exit(int32_t code) noexcept {
  std::exit(static_cast<int>(code));
}

extern "C" int32_t
zeno_stage0_proc_run(const zeno_stage0_proc_command *command,
                     zeno_stage0_proc_result *out_result) noexcept {
  if (out_result != nullptr) {
    *out_result = zeno_stage0_proc_result{};
  }
  if (command == nullptr || out_result == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  if (command->abi_version != ZENO_STAGE0_HOST_OS_ABI_VERSION ||
      command->reserved != 0 || command->reserved2 != 0) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }

  int32_t status = validateCStringText(command->program, false);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (command->arg_count > 0 && command->args == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  for (size_t index = 0; index < command->arg_count; ++index) {
    status = validateCStringText(command->args[index], true);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
  }
  if (command->env_override_count > 0 && command->env_overrides == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  for (size_t index = 0; index < command->env_override_count; ++index) {
    const zeno_stage0_proc_env_entry &entry = command->env_overrides[index];
    status = validateCStringText(entry.key, false);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
    if (std::memchr(entry.key.data, '=', entry.key.length) != nullptr) {
      return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
    }
    status = validateCStringText(entry.value, true);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
  }
  if (command->current_dir.length != 0) {
    status = validateCStringText(command->current_dir, false);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
  }

  OwnedCString programString;
  status = assignCString(command->program, &programString);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  OwnedCString workingDirectory;
  if (command->current_dir.length != 0) {
    status = assignCString(command->current_dir, &workingDirectory);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
  }

  OwnedCString resolvedProgram;
  const char *programPath = programString.data;
  if (std::memchr(programString.data, '/', programString.length) == nullptr) {
    status = resolveProgramOnPath(programString, command->env_overrides,
                                  command->env_override_count,
                                  &resolvedProgram);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
    if (resolvedProgram.data == nullptr) {
      return ZENO_STAGE0_HOST_NOT_FOUND;
    }
    programPath = resolvedProgram.data;
  }

  OwnedCharPointerArray arguments;
  status = buildArgv(programString.data, command->args, command->arg_count,
                     &arguments);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }

  OwnedCharPointerArray environmentStorage;
  char **environment = environ;
  if (environment == nullptr) {
    static char *emptyEnvironment[] = {nullptr};
    environment = emptyEnvironment;
  }
  if (command->env_override_count != 0) {
    status = buildEnvironmentWithOverrides(
        command->env_overrides, command->env_override_count,
        &environmentStorage);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
    environment = environmentStorage.values;
  }

  const bool capture = command->capture_output != 0;
  OwnedPipe stdoutPipe;
  OwnedPipe stderrPipe;
  OwnedPipe errorPipe;
  status = createCloexecPipe(&errorPipe);
  if (status != ZENO_STAGE0_HOST_OK) {
    return status;
  }
  if (capture) {
    status = createCloexecPipe(&stdoutPipe);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
    status = createCloexecPipe(&stderrPipe);
    if (status != ZENO_STAGE0_HOST_OK) {
      return status;
    }
  }

  const pid_t child = ::fork();
  if (child < 0) {
    return ZENO_STAGE0_HOST_SPAWN_FAILED;
  }
  if (child == 0) {
    if (errorPipe.read >= 0) {
      (void)::close(errorPipe.read);
    }
    if (capture) {
      if (::dup2(stdoutPipe.write, STDOUT_FILENO) < 0) {
        failChildExec(errorPipe.write, errno);
      }
      if (::dup2(stderrPipe.write, STDERR_FILENO) < 0) {
        failChildExec(errorPipe.write, errno);
      }
      if (stdoutPipe.read >= 0 && stdoutPipe.read != STDOUT_FILENO &&
          stdoutPipe.read != STDERR_FILENO) {
        (void)::close(stdoutPipe.read);
      }
      if (stdoutPipe.write >= 0 && stdoutPipe.write != STDOUT_FILENO &&
          stdoutPipe.write != STDERR_FILENO) {
        (void)::close(stdoutPipe.write);
      }
      if (stderrPipe.read >= 0 && stderrPipe.read != STDOUT_FILENO &&
          stderrPipe.read != STDERR_FILENO) {
        (void)::close(stderrPipe.read);
      }
      if (stderrPipe.write >= 0 && stderrPipe.write != STDOUT_FILENO &&
          stderrPipe.write != STDERR_FILENO) {
        (void)::close(stderrPipe.write);
      }
    }
    if (workingDirectory.data != nullptr) {
      if (::chdir(workingDirectory.data) != 0) {
        failChildExec(errorPipe.write, errno);
      }
    }
    ::execve(programPath, arguments.values, environment);
    failChildExec(errorPipe.write, errno);
  }

  errorPipe.closeWrite();
  if (capture) {
    stdoutPipe.closeWrite();
    stderrPipe.closeWrite();
  }

  const auto abortChild = [child]() noexcept {
    (void)::kill(child, SIGKILL);
    int ignored = 0;
    while (::waitpid(child, &ignored, 0) < 0 && errno == EINTR) {
    }
  };

  int childExecError = 0;
  size_t childErrorBytes = 0;
  int errorReadError = 0;
  while (childErrorBytes < sizeof(childExecError)) {
    const ssize_t count = ::read(
        errorPipe.read,
        reinterpret_cast<char *>(&childExecError) + childErrorBytes,
        sizeof(childExecError) - childErrorBytes);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      errorReadError = errno;
      break;
    }
    if (count == 0) {
      break;
    }
    childErrorBytes += static_cast<size_t>(count);
  }
  errorPipe.closeRead();
  if (errorReadError != 0) {
    abortChild();
    return ZENO_STAGE0_HOST_SPAWN_FAILED;
  }
  if (childErrorBytes != 0) {
    abortChild();
    if (childErrorBytes == sizeof(childExecError)) {
      return spawnStatusFromErrno(childExecError);
    }
    return ZENO_STAGE0_HOST_SPAWN_FAILED;
  }

  zeno_stage0_host_buffer stdoutBytes{};
  zeno_stage0_host_buffer stderrBytes{};
  if (capture) {
    const int32_t drainStatus = drainCapturePipes(
        &stdoutPipe, &stderrPipe, &stdoutBytes, &stderrBytes);
    if (drainStatus != ZENO_STAGE0_HOST_OK) {
      abortChild();
      zeno_stage0_host_buffer_free(&stdoutBytes);
      zeno_stage0_host_buffer_free(&stderrBytes);
      return drainStatus;
    }
  }

  int waitStatus = 0;
  pid_t waited = -1;
  do {
    waited = ::waitpid(child, &waitStatus, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited != child) {
    zeno_stage0_host_buffer_free(&stdoutBytes);
    zeno_stage0_host_buffer_free(&stderrBytes);
    return ZENO_STAGE0_HOST_WAIT_FAILED;
  }

  if (capture) {
    status = ensureHostBufferStorage(&stdoutBytes);
    if (status != ZENO_STAGE0_HOST_OK) {
      zeno_stage0_host_buffer_free(&stdoutBytes);
      zeno_stage0_host_buffer_free(&stderrBytes);
      return status;
    }
    status = ensureHostBufferStorage(&stderrBytes);
    if (status != ZENO_STAGE0_HOST_OK) {
      zeno_stage0_host_buffer_free(&stdoutBytes);
      zeno_stage0_host_buffer_free(&stderrBytes);
      return status;
    }
  }

  if (WIFEXITED(waitStatus)) {
    out_result->exit_code = WEXITSTATUS(waitStatus);
  } else if (WIFSIGNALED(waitStatus)) {
    out_result->has_signal = 1;
    out_result->signal_number = WTERMSIG(waitStatus);
  }
  out_result->stdout_bytes = stdoutBytes;
  out_result->stderr_bytes = stderrBytes;
  return ZENO_STAGE0_HOST_OK;
}

extern "C" void
zeno_stage0_proc_result_free(zeno_stage0_proc_result *result) noexcept {
  if (result == nullptr) {
    return;
  }
  zeno_stage0_host_buffer_free(&result->stdout_bytes);
  zeno_stage0_host_buffer_free(&result->stderr_bytes);
  *result = zeno_stage0_proc_result{};
}

/* =========================================================================
 * Time
 * ========================================================================= */

extern "C" int32_t
zeno_stage0_time_monotonic_nanos(uint64_t *out_nanos) noexcept {
  if (out_nanos == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_nanos = 0;
  struct timespec timestamp {};
  if (::clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0) {
    return hostStatusFromErrno(errno);
  }
  if (timestamp.tv_sec < 0 || timestamp.tv_nsec < 0 ||
      timestamp.tv_nsec >= 1000000000L) {
    return ZENO_STAGE0_HOST_SYSTEM_ERROR;
  }
  const uint64_t seconds = static_cast<uint64_t>(timestamp.tv_sec);
  const uint64_t nanoseconds = static_cast<uint64_t>(timestamp.tv_nsec);
  const uint64_t maximum = std::numeric_limits<uint64_t>::max();
  if (seconds > (maximum - nanoseconds) / 1000000000ULL) {
    return ZENO_STAGE0_HOST_SYSTEM_ERROR;
  }
  *out_nanos = seconds * 1000000000ULL + nanoseconds;
  return ZENO_STAGE0_HOST_OK;
}

extern "C" int32_t
zeno_stage0_time_wall_unix_secs(uint64_t *out_secs) noexcept {
  if (out_secs == nullptr) {
    return ZENO_STAGE0_HOST_INVALID_ARGUMENT;
  }
  *out_secs = 0;
  struct timespec timestamp {};
  if (::clock_gettime(CLOCK_REALTIME, &timestamp) != 0) {
    return hostStatusFromErrno(errno);
  }
  *out_secs =
      timestamp.tv_sec < 0 ? 0 : static_cast<uint64_t>(timestamp.tv_sec);
  return ZENO_STAGE0_HOST_OK;
}
