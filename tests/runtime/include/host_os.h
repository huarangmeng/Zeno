#ifndef ZENO_RUNTIME_HOST_OS_H
#define ZENO_RUNTIME_HOST_OS_H

#include "zeno_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZENO_RUNTIME_HOST_OS_ABI_VERSION 1u

/*
 * Status codes shared across hosted IO, filesystem, environment, process, and
 * time entry points. Values are part of the runtime Host OS C ABI and
 * map directly to `std.io.IoError` and `std.process.ProcessError`.
 */
enum zeno_runtime_host_status {
  ZENO_RUNTIME_HOST_OK = 0,
  ZENO_RUNTIME_HOST_INVALID_ARGUMENT = 1,
  ZENO_RUNTIME_HOST_NOT_FOUND = 2,
  ZENO_RUNTIME_HOST_PERMISSION_DENIED = 3,
  ZENO_RUNTIME_HOST_ALREADY_EXISTS = 4,
  ZENO_RUNTIME_HOST_INVALID_UTF8 = 5,
  ZENO_RUNTIME_HOST_INTERRUPTED = 6,
  ZENO_RUNTIME_HOST_CLOSED = 7,
  ZENO_RUNTIME_HOST_OUT_OF_MEMORY = 8,
  ZENO_RUNTIME_HOST_SPAWN_FAILED = 9,
  ZENO_RUNTIME_HOST_WAIT_FAILED = 10,
  ZENO_RUNTIME_HOST_SYSTEM_ERROR = 11,
  ZENO_RUNTIME_HOST_WOULD_BLOCK = 12,
  ZENO_RUNTIME_HOST_CONNECTION_REFUSED = 13,
  ZENO_RUNTIME_HOST_CONNECTION_RESET = 14,
  ZENO_RUNTIME_HOST_CONNECTION_ABORTED = 15,
  ZENO_RUNTIME_HOST_NOT_CONNECTED = 16,
  ZENO_RUNTIME_HOST_ADDR_IN_USE = 17,
  ZENO_RUNTIME_HOST_ADDR_NOT_AVAILABLE = 18,
  ZENO_RUNTIME_HOST_NETWORK_UNREACHABLE = 19,
  ZENO_RUNTIME_HOST_TIMED_OUT = 20,
  ZENO_RUNTIME_HOST_BROKEN_PIPE = 21,
  ZENO_RUNTIME_HOST_UNSUPPORTED = 22,
  ZENO_RUNTIME_HOST_HOST_RESOLUTION_FAILED = 23,
  ZENO_RUNTIME_HOST_MESSAGE_TOO_LARGE = 24
};

/*
 * Owning byte buffer returned by host OS calls. Allocated through the hosted
 * allocator (alignment 1) and released via `zeno_runtime_host_buffer_free`.
 * On error, output buffers are guaranteed to be zeroed (data == NULL).
 */
typedef struct zeno_runtime_host_buffer {
  uint8_t *data;
  size_t length;
  size_t capacity;
} zeno_runtime_host_buffer;

ZENO_RUNTIME_API void
zeno_runtime_host_buffer_free(zeno_runtime_host_buffer *buffer)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.bufferFree");

/* =========================================================================
 * Console & Synchronous File IO (`std.io`)
 * ========================================================================= */

typedef struct zeno_runtime_file zeno_runtime_file;

ZENO_RUNTIME_API int32_t
zeno_runtime_io_read_stdin(uint8_t *buffer, size_t capacity,
                          size_t *out_read) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.readStdin");

/*
 * The host runtime lowers byte views as two scalar arguments. Declare those
 * arguments explicitly: Win64 C passes the equivalent struct indirectly.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_io_write_stdout_parts(
    const uint8_t *data_data, size_t data_length, size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.writeStdout");
static inline int32_t
zeno_runtime_io_write_stdout(
    zeno_runtime_bytes data, size_t *out_written) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_io_write_stdout_parts(data.data, data.length, out_written);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_io_write_stderr_parts(
    const uint8_t *data_data, size_t data_length, size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.writeStderr");
static inline int32_t
zeno_runtime_io_write_stderr(
    zeno_runtime_bytes data, size_t *out_written) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_io_write_stderr_parts(data.data, data.length, out_written);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_io_file_open_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_file **out_file)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileOpen");
static inline int32_t
zeno_runtime_io_file_open(
    zeno_runtime_bytes path, zeno_runtime_file **out_file) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_io_file_open_parts(path.data, path.length, out_file);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_io_file_create_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_file **out_file)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileCreate");
static inline int32_t
zeno_runtime_io_file_create(
    zeno_runtime_bytes path, zeno_runtime_file **out_file) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_io_file_create_parts(path.data, path.length, out_file);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_io_file_read(zeno_runtime_file *file,
                         uint8_t *buffer,
                         size_t capacity,
                         size_t *out_read) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileRead");

/* A successful file write may be short; out_written reports the progress. */
ZENO_RUNTIME_API int32_t
zeno_runtime_io_file_write_parts(
    zeno_runtime_file *file, const uint8_t *data_data, size_t data_length, size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileWrite");
static inline int32_t
zeno_runtime_io_file_write(
    zeno_runtime_file *file, zeno_runtime_bytes data, size_t *out_written) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_io_file_write_parts(file, data.data, data.length, out_written);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_io_file_flush(zeno_runtime_file *file) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileFlush");

/*
 * Always destroys the handle wrapper on valid non-null input. Returns non-zero
 * status if the underlying OS close failed.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_io_file_close(zeno_runtime_file *file) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileClose");

/* =========================================================================
 * Filesystem (`std.fs`)
 * ========================================================================= */

enum zeno_runtime_file_kind {
  ZENO_RUNTIME_FILE_KIND_FILE = 0,
  ZENO_RUNTIME_FILE_KIND_DIRECTORY = 1,
  ZENO_RUNTIME_FILE_KIND_SYMLINK = 2,
  ZENO_RUNTIME_FILE_KIND_OTHER = 3
};

typedef struct zeno_runtime_file_metadata {
  uint32_t kind;
  uint32_t reserved;
  uint64_t size;
  uint64_t modified_unix_secs;
} zeno_runtime_file_metadata;

typedef struct zeno_runtime_dir_entry {
  zeno_runtime_host_buffer name;
  zeno_runtime_host_buffer path;
  uint32_t kind;
  uint32_t reserved;
} zeno_runtime_dir_entry;

typedef struct zeno_runtime_dir_list {
  zeno_runtime_dir_entry *entries;
  size_t count;
} zeno_runtime_dir_list;

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_read_all_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_host_buffer *out_bytes)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.readAll");
static inline int32_t
zeno_runtime_fs_read_all(
    zeno_runtime_bytes path, zeno_runtime_host_buffer *out_bytes) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_read_all_parts(path.data, path.length, out_bytes);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_write_all_parts(
    const uint8_t *path_data, size_t path_length, const uint8_t *data_data, size_t data_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.writeAll");
static inline int32_t
zeno_runtime_fs_write_all(
    zeno_runtime_bytes path, zeno_runtime_bytes data) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_write_all_parts(path.data, path.length, data.data, data.length);
}

/*
 * Writes data to a sibling temporary file in the same directory, flushes it,
 * and atomically renames over `path`. Cleans up the temporary file on error.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_fs_write_atomic_parts(
    const uint8_t *path_data, size_t path_length, const uint8_t *data_data, size_t data_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.writeAtomic");
static inline int32_t
zeno_runtime_fs_write_atomic(
    zeno_runtime_bytes path, zeno_runtime_bytes data) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_write_atomic_parts(path.data, path.length, data.data, data.length);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_create_dir_parts(
    const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.createDir");
static inline int32_t
zeno_runtime_fs_create_dir(
    zeno_runtime_bytes path) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_create_dir_parts(path.data, path.length);
}

/*
 * Resolves the host temporary directory root into an owned UTF-8 buffer that
 * must be released with `zeno_runtime_host_buffer_free`.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_fs_temp_dir(
    zeno_runtime_host_buffer *out_path) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.tempDir");

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_create_dir_all_parts(
    const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.createDirAll");
static inline int32_t
zeno_runtime_fs_create_dir_all(
    zeno_runtime_bytes path) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_create_dir_all_parts(path.data, path.length);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_remove_file_parts(
    const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.removeFile");
static inline int32_t
zeno_runtime_fs_remove_file(
    zeno_runtime_bytes path) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_remove_file_parts(path.data, path.length);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_remove_dir_all_parts(
    const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.removeDirAll");
static inline int32_t
zeno_runtime_fs_remove_dir_all(
    zeno_runtime_bytes path) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_remove_dir_all_parts(path.data, path.length);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_rename_parts(
    const uint8_t *from_path_data, size_t from_path_length, const uint8_t *to_path_data, size_t to_path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.rename");
static inline int32_t
zeno_runtime_fs_rename(
    zeno_runtime_bytes from_path, zeno_runtime_bytes to_path) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_rename_parts(from_path.data, from_path.length, to_path.data, to_path.length);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_exists_parts(
    const uint8_t *path_data, size_t path_length, int32_t *out_exists)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.exists");
static inline int32_t
zeno_runtime_fs_exists(
    zeno_runtime_bytes path, int32_t *out_exists) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_exists_parts(path.data, path.length, out_exists);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_metadata_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_file_metadata *out_metadata)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.metadata");
static inline int32_t
zeno_runtime_fs_metadata(
    zeno_runtime_bytes path, zeno_runtime_file_metadata *out_metadata) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_metadata_parts(path.data, path.length, out_metadata);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_fs_canonicalize_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.canonicalize");
static inline int32_t
zeno_runtime_fs_canonicalize(
    zeno_runtime_bytes path, zeno_runtime_host_buffer *out_path) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_canonicalize_parts(path.data, path.length, out_path);
}

/*
 * Lists direct children of `path` (excluding `.` and `..`), deterministically
 * sorted by UTF-8 byte order of `entry.name`.
 */
ZENO_RUNTIME_API int32_t
zeno_runtime_fs_read_dir_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_dir_list *out_list)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.readDir");
/* Sorted names and kinds only; release with dir_list_free. */
ZENO_RUNTIME_API int32_t
zeno_runtime_fs_read_dir_names_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_dir_list *out_list)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.readDirNames");
static inline int32_t
zeno_runtime_fs_read_dir(
    zeno_runtime_bytes path, zeno_runtime_dir_list *out_list) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_fs_read_dir_parts(path.data, path.length, out_list);
}

ZENO_RUNTIME_API void
zeno_runtime_fs_dir_list_free(zeno_runtime_dir_list *list) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.dirListFree");

/* =========================================================================
 * Environment & Command-Line Arguments (`std.env`)
 * ========================================================================= */

/*
 * Invoked once by the generated native entry stub before calling Zeno `main`.
 * Stores borrowed process argv pointers; argv must remain alive for process
 * lifetime.
 */
ZENO_RUNTIME_API void
zeno_runtime_env_init(int32_t argc,
                     const char *const *argv) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.init");

ZENO_RUNTIME_API size_t zeno_runtime_env_argc(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.argc");

ZENO_RUNTIME_API int32_t
zeno_runtime_env_argv_at(size_t index,
                        zeno_runtime_bytes *out_arg) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.argvAt");

ZENO_RUNTIME_API int32_t
zeno_runtime_env_get_var_parts(
    const uint8_t *name_data, size_t name_length, zeno_runtime_host_buffer *out_value, int32_t *out_found)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.getVar");
static inline int32_t
zeno_runtime_env_get_var(
    zeno_runtime_bytes name, zeno_runtime_host_buffer *out_value, int32_t *out_found) ZENO_RUNTIME_NOEXCEPT {
  return zeno_runtime_env_get_var_parts(name.data, name.length, out_value, out_found);
}

ZENO_RUNTIME_API int32_t
zeno_runtime_env_current_dir(zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.currentDir");

/* =========================================================================
 * Process Control (`std.process`)
 * ========================================================================= */

typedef struct zeno_runtime_proc_env_entry {
  zeno_runtime_bytes key;
  zeno_runtime_bytes value;
} zeno_runtime_proc_env_entry;

/*
 * Callers must set `abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION` and zero
 * reserved fields. When `current_dir.length == 0`, the child inherits the
 * parent working directory. When `capture_output == 0`, child inherits parent
 * stdout/stderr and output buffers are left empty.
 */
typedef struct zeno_runtime_proc_command {
  uint32_t abi_version;
  uint32_t reserved;
  zeno_runtime_bytes program;
  const zeno_runtime_bytes *args;
  size_t arg_count;
  zeno_runtime_bytes current_dir;
  const zeno_runtime_proc_env_entry *env_overrides;
  size_t env_override_count;
  int32_t capture_output;
  int32_t reserved2;
} zeno_runtime_proc_command;

typedef struct zeno_runtime_proc_result {
  int32_t exit_code;
  int32_t has_signal;
  int32_t signal_number;
  int32_t reserved;
  zeno_runtime_host_buffer stdout_bytes;
  zeno_runtime_host_buffer stderr_bytes;
} zeno_runtime_proc_result;

ZENO_RUNTIME_NORETURN ZENO_RUNTIME_API void
zeno_runtime_proc_exit(int32_t code) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.exit");

ZENO_RUNTIME_API uint64_t
zeno_runtime_proc_process_id(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.processId");

ZENO_RUNTIME_API int32_t
zeno_runtime_proc_run(const zeno_runtime_proc_command *command,
                     zeno_runtime_proc_result *out_result) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.run");

ZENO_RUNTIME_API void
zeno_runtime_proc_result_free(zeno_runtime_proc_result *result)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.resultFree");

/* =========================================================================
 * Time (`std.time`)
 * ========================================================================= */

ZENO_RUNTIME_API int32_t
zeno_runtime_time_monotonic_nanos(uint64_t *out_nanos) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.monotonicNanos");

ZENO_RUNTIME_API int32_t
zeno_runtime_time_wall_unix_secs(uint64_t *out_secs) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.wallUnixSecs");

/* =========================================================================
 * Application Resources (`std.res`)
 * ========================================================================= */

ZENO_RUNTIME_API void
zeno_runtime_res_init_embedded(const uint8_t *start, const uint8_t *end)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.initEmbedded");

ZENO_RUNTIME_API void
zeno_runtime_res_init_external(const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.initExternal");

ZENO_RUNTIME_API void
zeno_runtime_res_bind_external_hash(uint64_t h0, uint64_t h1, uint64_t h2, uint64_t h3)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.bindExternalHash");

ZENO_RUNTIME_API int32_t
zeno_runtime_res_lookup(const uint8_t *path_data,
                        size_t path_length,
                        const uint8_t **out_data,
                        size_t *out_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.lookup");

ZENO_RUNTIME_API size_t
zeno_runtime_res_count(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.count");

ZENO_RUNTIME_API int32_t
zeno_runtime_res_entry_path_at(size_t index, zeno_runtime_bytes *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.entryPathAt");

ZENO_RUNTIME_API int32_t
zeno_runtime_res_root_name(zeno_runtime_bytes *out_name)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.rootName");

ZENO_RUNTIME_API int32_t
zeno_runtime_res_verify_all(void) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.res.verifyAll");

#ifdef __cplusplus
}
#endif

#endif
