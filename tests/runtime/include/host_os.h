#ifndef ZENO_STAGE0_HOST_OS_H
#define ZENO_STAGE0_HOST_OS_H

#include "zeno_stage0_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZENO_STAGE0_HOST_OS_ABI_VERSION 1u

/*
 * Status codes shared across hosted IO, filesystem, environment, process, and
 * time entry points. Values are part of the frozen stage0 Host OS C ABI and
 * map directly to `std.io.IoError` and `std.process.ProcessError`.
 */
enum zeno_stage0_host_status {
  ZENO_STAGE0_HOST_OK = 0,
  ZENO_STAGE0_HOST_INVALID_ARGUMENT = 1,
  ZENO_STAGE0_HOST_NOT_FOUND = 2,
  ZENO_STAGE0_HOST_PERMISSION_DENIED = 3,
  ZENO_STAGE0_HOST_ALREADY_EXISTS = 4,
  ZENO_STAGE0_HOST_INVALID_UTF8 = 5,
  ZENO_STAGE0_HOST_INTERRUPTED = 6,
  ZENO_STAGE0_HOST_CLOSED = 7,
  ZENO_STAGE0_HOST_OUT_OF_MEMORY = 8,
  ZENO_STAGE0_HOST_SPAWN_FAILED = 9,
  ZENO_STAGE0_HOST_WAIT_FAILED = 10,
  ZENO_STAGE0_HOST_SYSTEM_ERROR = 11
};

/*
 * Owning byte buffer returned by host OS calls. Allocated through the hosted
 * allocator (alignment 1) and released via `zeno_stage0_host_buffer_free`.
 * On error, output buffers are guaranteed to be zeroed (data == NULL).
 */
typedef struct zeno_stage0_host_buffer {
  uint8_t *data;
  size_t length;
  size_t capacity;
} zeno_stage0_host_buffer;

ZENO_STAGE0_API void
zeno_stage0_host_buffer_free(zeno_stage0_host_buffer *buffer)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.bufferFree");

/* =========================================================================
 * Console & Synchronous File IO (`std.io`)
 * ========================================================================= */

typedef struct zeno_stage0_file zeno_stage0_file;

ZENO_STAGE0_API int32_t
zeno_stage0_io_write_stdout(zeno_stage0_bytes data,
                            size_t *out_written) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.writeStdout");

ZENO_STAGE0_API int32_t
zeno_stage0_io_write_stderr(zeno_stage0_bytes data,
                            size_t *out_written) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.writeStderr");

ZENO_STAGE0_API int32_t
zeno_stage0_io_file_open(zeno_stage0_bytes path,
                         zeno_stage0_file **out_file) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileOpen");

ZENO_STAGE0_API int32_t
zeno_stage0_io_file_create(zeno_stage0_bytes path,
                           zeno_stage0_file **out_file) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileCreate");

ZENO_STAGE0_API int32_t
zeno_stage0_io_file_read(zeno_stage0_file *file,
                         uint8_t *buffer,
                         size_t capacity,
                         size_t *out_read) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileRead");

ZENO_STAGE0_API int32_t
zeno_stage0_io_file_write(zeno_stage0_file *file,
                          zeno_stage0_bytes data,
                          size_t *out_written) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileWrite");

ZENO_STAGE0_API int32_t
zeno_stage0_io_file_flush(zeno_stage0_file *file) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileFlush");

/*
 * Always destroys the handle wrapper on valid non-null input. Returns non-zero
 * status if the underlying OS close failed.
 */
ZENO_STAGE0_API int32_t
zeno_stage0_io_file_close(zeno_stage0_file *file) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileClose");

/* =========================================================================
 * Filesystem (`std.fs`)
 * ========================================================================= */

enum zeno_stage0_file_kind {
  ZENO_STAGE0_FILE_KIND_FILE = 0,
  ZENO_STAGE0_FILE_KIND_DIRECTORY = 1,
  ZENO_STAGE0_FILE_KIND_SYMLINK = 2,
  ZENO_STAGE0_FILE_KIND_OTHER = 3
};

typedef struct zeno_stage0_file_metadata {
  uint32_t kind;
  uint32_t reserved;
  uint64_t size;
  uint64_t modified_unix_secs;
} zeno_stage0_file_metadata;

typedef struct zeno_stage0_dir_entry {
  zeno_stage0_host_buffer name;
  zeno_stage0_host_buffer path;
  uint32_t kind;
  uint32_t reserved;
} zeno_stage0_dir_entry;

typedef struct zeno_stage0_dir_list {
  zeno_stage0_dir_entry *entries;
  size_t count;
} zeno_stage0_dir_list;

ZENO_STAGE0_API int32_t
zeno_stage0_fs_read_all(zeno_stage0_bytes path,
                        zeno_stage0_host_buffer *out_bytes)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.readAll");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_write_all(zeno_stage0_bytes path,
                         zeno_stage0_bytes data) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.writeAll");

/*
 * Writes data to a sibling temporary file in the same directory, flushes it,
 * and atomically renames over `path`. Cleans up the temporary file on error.
 */
ZENO_STAGE0_API int32_t
zeno_stage0_fs_write_atomic(zeno_stage0_bytes path,
                            zeno_stage0_bytes data) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.writeAtomic");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_create_dir_all(zeno_stage0_bytes path) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.createDirAll");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_remove_file(zeno_stage0_bytes path) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.removeFile");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_remove_dir_all(zeno_stage0_bytes path) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.removeDirAll");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_rename(zeno_stage0_bytes from_path,
                      zeno_stage0_bytes to_path) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.rename");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_exists(zeno_stage0_bytes path,
                      int32_t *out_exists) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.exists");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_metadata(zeno_stage0_bytes path,
                        zeno_stage0_file_metadata *out_metadata)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.metadata");

ZENO_STAGE0_API int32_t
zeno_stage0_fs_canonicalize(zeno_stage0_bytes path,
                            zeno_stage0_host_buffer *out_path)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.canonicalize");

/*
 * Lists direct children of `path` (excluding `.` and `..`), deterministically
 * sorted by UTF-8 byte order of `entry.name`.
 */
ZENO_STAGE0_API int32_t
zeno_stage0_fs_read_dir(zeno_stage0_bytes path,
                        zeno_stage0_dir_list *out_list) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.readDir");

ZENO_STAGE0_API void
zeno_stage0_fs_dir_list_free(zeno_stage0_dir_list *list) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.dirListFree");

/* =========================================================================
 * Environment & Command-Line Arguments (`std.env`)
 * ========================================================================= */

/*
 * Invoked once by the generated native entry stub before calling Zeno `main`.
 * Stores borrowed process argv pointers; argv must remain alive for process
 * lifetime.
 */
ZENO_STAGE0_API void
zeno_stage0_env_init(int32_t argc,
                     const char *const *argv) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.init");

ZENO_STAGE0_API size_t zeno_stage0_env_argc(void) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.argc");

ZENO_STAGE0_API int32_t
zeno_stage0_env_argv_at(size_t index,
                        zeno_stage0_bytes *out_arg) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.argvAt");

ZENO_STAGE0_API int32_t
zeno_stage0_env_get_var(zeno_stage0_bytes name,
                        zeno_stage0_host_buffer *out_value,
                        int32_t *out_found) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.getVar");

ZENO_STAGE0_API int32_t
zeno_stage0_env_current_dir(zeno_stage0_host_buffer *out_path)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.currentDir");

/* =========================================================================
 * Process Control (`std.process`)
 * ========================================================================= */

typedef struct zeno_stage0_proc_env_entry {
  zeno_stage0_bytes key;
  zeno_stage0_bytes value;
} zeno_stage0_proc_env_entry;

/*
 * Callers must set `abi_version = ZENO_STAGE0_HOST_OS_ABI_VERSION` and zero
 * reserved fields. When `current_dir.length == 0`, the child inherits the
 * parent working directory. When `capture_output == 0`, child inherits parent
 * stdout/stderr and output buffers are left empty.
 */
typedef struct zeno_stage0_proc_command {
  uint32_t abi_version;
  uint32_t reserved;
  zeno_stage0_bytes program;
  const zeno_stage0_bytes *args;
  size_t arg_count;
  zeno_stage0_bytes current_dir;
  const zeno_stage0_proc_env_entry *env_overrides;
  size_t env_override_count;
  int32_t capture_output;
  int32_t reserved2;
} zeno_stage0_proc_command;

typedef struct zeno_stage0_proc_result {
  int32_t exit_code;
  int32_t has_signal;
  int32_t signal_number;
  int32_t reserved;
  zeno_stage0_host_buffer stdout_bytes;
  zeno_stage0_host_buffer stderr_bytes;
} zeno_stage0_proc_result;

ZENO_STAGE0_NORETURN ZENO_STAGE0_API void
zeno_stage0_proc_exit(int32_t code) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.exit");

ZENO_STAGE0_API int32_t
zeno_stage0_proc_run(const zeno_stage0_proc_command *command,
                     zeno_stage0_proc_result *out_result) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.run");

ZENO_STAGE0_API void
zeno_stage0_proc_result_free(zeno_stage0_proc_result *result)
    ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.resultFree");

/* =========================================================================
 * Time (`std.time`)
 * ========================================================================= */

ZENO_STAGE0_API int32_t
zeno_stage0_time_monotonic_nanos(uint64_t *out_nanos) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.monotonicNanos");

ZENO_STAGE0_API int32_t
zeno_stage0_time_wall_unix_secs(uint64_t *out_secs) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.wallUnixSecs");

#ifdef __cplusplus
}
#endif

#endif
