#ifndef ZENO_RUNTIME_EXTENSIONS_H
#define ZENO_RUNTIME_EXTENSIONS_H

#include "host_os.h"
#include "sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Memory mapping protection bits: 1=read, 2=write, 4=execute. */
ZENO_RUNTIME_API void *zeno_runtime_allocator_allocate_zeroed(size_t size, size_t alignment)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.allocateZeroed");
ZENO_RUNTIME_API void zeno_runtime_allocator_drain_thread_cache(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.drainThreadCache");
ZENO_RUNTIME_API void *zeno_runtime_memory_map(size_t size, int32_t protection)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.mapMemory");
ZENO_RUNTIME_API int32_t zeno_runtime_memory_protect(void *base, size_t size, int32_t protection)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.protectMemory");
ZENO_RUNTIME_API int32_t zeno_runtime_memory_unmap(void *base, size_t size)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.unmapMemory");

ZENO_RUNTIME_API int32_t zeno_runtime_time_sleep_nanos(uint64_t nanos)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.sleepNanos");
ZENO_RUNTIME_API int32_t zeno_runtime_time_wall_unix_nanos(uint64_t *out_nanos)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.wallUnixNanos");
ZENO_RUNTIME_API int32_t zeno_runtime_time_local_offset_secs(int32_t *out_offset)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.time.localOffsetSecs");

ZENO_RUNTIME_API int32_t zeno_runtime_random_fill(uint8_t *buffer, size_t length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.random.fill");
ZENO_RUNTIME_API int32_t zeno_runtime_random_u64(uint64_t *out_value)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.random.u64");

/* fileOpenMode flags: 1=read, 2=write, 4=create, 8=truncate, 16=append, 32=createNew. */
ZENO_RUNTIME_API int32_t zeno_runtime_io_file_open_mode(
    const uint8_t *path_data, size_t path_length, uint32_t flags, zeno_runtime_file **out_file)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileOpenMode");
ZENO_RUNTIME_API int32_t zeno_runtime_io_file_seek(
    zeno_runtime_file *file, int64_t offset, uint32_t whence, uint64_t *out_position)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileSeek");
ZENO_RUNTIME_API int32_t zeno_runtime_io_file_truncate(zeno_runtime_file *file, uint64_t size)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileTruncate");
ZENO_RUNTIME_API int32_t zeno_runtime_io_file_sync(zeno_runtime_file *file)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileSync");
/* fileLock flags: 1=shared, 2=exclusive, 4=nonBlocking. */
ZENO_RUNTIME_API int32_t zeno_runtime_io_file_lock(zeno_runtime_file *file, uint32_t flags)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileLock");
ZENO_RUNTIME_API int32_t zeno_runtime_io_file_unlock(zeno_runtime_file *file)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.fileUnlock");

typedef struct zeno_runtime_poll_item {
  void *handle;
  uint32_t events;
  uint32_t revents;
} zeno_runtime_poll_item;

ZENO_RUNTIME_API int32_t zeno_runtime_io_poll(
    zeno_runtime_poll_item *items, size_t count, uint64_t timeout_nanos, size_t *out_ready)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.poll");

/* Non-overlapping caller storage: one uint64_t per item, reusable across waits. */
ZENO_RUNTIME_API int32_t zeno_runtime_io_poll_with_scratch(
    zeno_runtime_poll_item *items, size_t count, uint64_t timeout_nanos,
    uint64_t *scratch, size_t scratch_count, size_t *out_ready)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.io.pollWithScratch");

typedef struct zeno_runtime_file_stat {
  uint32_t kind;
  uint32_t mode;
  uint64_t size;
  uint64_t modified_unix_secs;
  uint64_t accessed_unix_secs;
  uint64_t created_unix_secs;
  uint32_t uid;
  uint32_t gid;
  uint32_t nlink;
  uint32_t reserved;
} zeno_runtime_file_stat;

ZENO_RUNTIME_API int32_t zeno_runtime_fs_stat_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_file_stat *out_stat)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.stat");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_symlink_parts(
    const uint8_t *target_data, size_t target_length,
    const uint8_t *link_data, size_t link_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.symlink");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_read_link_parts(
    const uint8_t *path_data, size_t path_length, zeno_runtime_host_buffer *out_target)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.readLink");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_hard_link_parts(
    const uint8_t *old_data, size_t old_length,
    const uint8_t *new_data, size_t new_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.hardLink");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_chmod_parts(
    const uint8_t *path_data, size_t path_length, uint32_t mode)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.chmod");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_set_times_parts(
    const uint8_t *path_data, size_t path_length,
    int64_t accessed_unix_secs, int64_t modified_unix_secs)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.setTimes");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_copy_file_parts(
    const uint8_t *from_data, size_t from_length,
    const uint8_t *to_data, size_t to_length, int32_t overwrite)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.copyFile");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_rename_no_replace_parts(
    const uint8_t *from_data, size_t from_length,
    const uint8_t *to_data, size_t to_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.renameNoReplace");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_temp_file(zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.tempFile");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_temp_directory(zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.tempDirectory");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_sync_dir_parts(
    const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.syncDir");

typedef struct zeno_runtime_watch_event {
  uint64_t watch_id;
  uint32_t kind;
  uint32_t reserved;
  zeno_runtime_host_buffer path;
} zeno_runtime_watch_event;

ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_create(void **out_watcher)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchCreate");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_add(
    void *watcher, const uint8_t *path_data, size_t path_length,
    int32_t recursive, uint64_t *out_watch_id)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchAdd");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_remove(void *watcher, uint64_t watch_id)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchRemove");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_try_next(
    void *watcher, zeno_runtime_watch_event *out_event)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchTryNext");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_wait_next(
    void *watcher, uint64_t timeout_nanos, zeno_runtime_watch_event *out_event)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchWaitNext");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_register_waiter(
    void *watcher, uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchRegisterWaiter");
ZENO_RUNTIME_API void zeno_runtime_fs_watch_unregister_waiter(
    void *watcher, uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchUnregisterWaiter");
ZENO_RUNTIME_API void zeno_runtime_fs_watch_event_free(zeno_runtime_watch_event *event)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchEventFree");
ZENO_RUNTIME_API int32_t zeno_runtime_fs_watch_close(void *watcher)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.fs.watchClose");

ZENO_RUNTIME_API int32_t zeno_runtime_env_set_var_parts(
    const uint8_t *name_data, size_t name_length,
    const uint8_t *value_data, size_t value_length, int32_t overwrite)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.setVar");
ZENO_RUNTIME_API int32_t zeno_runtime_env_unset_var_parts(
    const uint8_t *name_data, size_t name_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.unsetVar");
/* NUL-terminated UTF-8 records in host order. Release with host_buffer_free. */
ZENO_RUNTIME_API int32_t zeno_runtime_env_snapshot(zeno_runtime_host_buffer *out)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.snapshot");
ZENO_RUNTIME_API int32_t zeno_runtime_env_count(size_t *out_count)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.count");
ZENO_RUNTIME_API int32_t zeno_runtime_env_entry(
    size_t index, zeno_runtime_host_buffer *out_key,
    zeno_runtime_host_buffer *out_value, int32_t *out_found)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.entry");
ZENO_RUNTIME_API int32_t zeno_runtime_env_set_current_dir_parts(
    const uint8_t *path_data, size_t path_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.setCurrentDir");
ZENO_RUNTIME_API int32_t zeno_runtime_env_executable_path(zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.env.executablePath");

typedef struct zeno_runtime_rwlock zeno_runtime_rwlock;
typedef struct zeno_runtime_semaphore zeno_runtime_semaphore;
typedef struct zeno_runtime_barrier zeno_runtime_barrier;

ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_create(zeno_runtime_rwlock **out_lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockCreate");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_destroy(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockDestroy");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_lock_read(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockLockRead");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_try_lock_read(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockTryLockRead");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_lock_write(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockLockWrite");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_try_lock_write(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockTryLockWrite");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_unlock_read(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockUnlockRead");
ZENO_RUNTIME_API int32_t zeno_runtime_rwlock_unlock_write(zeno_runtime_rwlock *lock)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.rwlockUnlockWrite");

ZENO_RUNTIME_API int32_t zeno_runtime_semaphore_create(
    zeno_runtime_semaphore **out_semaphore, uint32_t initial, uint32_t maximum)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.semaphoreCreate");
ZENO_RUNTIME_API int32_t zeno_runtime_semaphore_destroy(zeno_runtime_semaphore *semaphore)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.semaphoreDestroy");
ZENO_RUNTIME_API int32_t zeno_runtime_semaphore_post(zeno_runtime_semaphore *semaphore)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.semaphorePost");
ZENO_RUNTIME_API int32_t zeno_runtime_semaphore_wait(zeno_runtime_semaphore *semaphore)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.semaphoreWait");
ZENO_RUNTIME_API int32_t zeno_runtime_semaphore_try_wait(zeno_runtime_semaphore *semaphore)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.semaphoreTryWait");
ZENO_RUNTIME_API int32_t zeno_runtime_semaphore_wait_timeout(
    zeno_runtime_semaphore *semaphore, uint64_t timeout_milliseconds)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.semaphoreWaitTimeout");

ZENO_RUNTIME_API int32_t zeno_runtime_barrier_create(
    zeno_runtime_barrier **out_barrier, uint32_t count)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.barrierCreate");
ZENO_RUNTIME_API int32_t zeno_runtime_barrier_destroy(zeno_runtime_barrier *barrier)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.barrierDestroy");
ZENO_RUNTIME_API int32_t zeno_runtime_barrier_wait(
    zeno_runtime_barrier *barrier, int32_t *out_serial)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.sync.barrierWait");

ZENO_RUNTIME_API int32_t zeno_runtime_thread_current_id(uint64_t *out_id)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.currentId");
ZENO_RUNTIME_API int32_t zeno_runtime_thread_yield(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.yield");
ZENO_RUNTIME_API int32_t zeno_runtime_thread_tls_create(uint64_t *out_key)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.tlsCreate");
ZENO_RUNTIME_API void *zeno_runtime_thread_tls_get(uint64_t key)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.tlsGet");
ZENO_RUNTIME_API int32_t zeno_runtime_thread_tls_set(uint64_t key, void *value)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.tlsSet");
ZENO_RUNTIME_API int32_t zeno_runtime_thread_tls_delete(uint64_t key)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.thread.tlsDelete");

typedef struct zeno_runtime_process zeno_runtime_process;
typedef struct zeno_runtime_proc_exit_status_status {
  int32_t exit_code;
  int32_t has_signal;
  int32_t signal_number;
  int32_t reserved;
} zeno_runtime_proc_exit_status_status;

/* Spawn flags: 1=stdin pipe, 2=stdout pipe, 4=stderr pipe, 8/16/32=null, 64=newProcessGroup. */
ZENO_RUNTIME_API int32_t zeno_runtime_proc_spawn(
    const zeno_runtime_proc_command *command, uint32_t flags,
    zeno_runtime_process **out_process, zeno_runtime_file **out_stdin,
    zeno_runtime_file **out_stdout, zeno_runtime_file **out_stderr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.spawn");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_wait(
    zeno_runtime_process *process, zeno_runtime_proc_exit_status_status *out_exit)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.wait");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_wait_timeout(
    zeno_runtime_process *process, uint64_t timeout_milliseconds,
    zeno_runtime_proc_exit_status_status *out_exit)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.waitTimeout");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_try_wait(
    zeno_runtime_process *process, zeno_runtime_proc_exit_status_status *out_exit)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.tryWait");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_kill(zeno_runtime_process *process, int32_t signal_number)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.kill");
ZENO_RUNTIME_API uint64_t zeno_runtime_proc_pid(zeno_runtime_process *process)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.pid");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_kill_group(
    zeno_runtime_process *process, int32_t signal_number)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.killGroup");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_is_alive(uint64_t pid, int32_t *out_alive)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.isAlive");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_signal_pid(uint64_t pid, int32_t signal_number)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.signalPid");
ZENO_RUNTIME_API int32_t zeno_runtime_proc_release(zeno_runtime_process *process)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.release");
/* Transfers sole ownership; the child may continue running. */
ZENO_RUNTIME_API void zeno_runtime_proc_abandon(zeno_runtime_process *process)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.proc.abandon");

typedef struct zeno_runtime_memory_stats {
  uint64_t rss_bytes;
  uint64_t virtual_bytes;
  uint64_t peak_rss_bytes;
} zeno_runtime_memory_stats;

ZENO_RUNTIME_API size_t zeno_runtime_os_available_parallelism(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.availableParallelism");
ZENO_RUNTIME_API size_t zeno_runtime_os_page_size(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.pageSize");
ZENO_RUNTIME_API int32_t zeno_runtime_os_process_memory_info(zeno_runtime_memory_stats *out_stats)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.processMemoryInfo");
ZENO_RUNTIME_API int32_t zeno_runtime_os_release_unused_memory(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.releaseUnusedMemory");
ZENO_RUNTIME_API int32_t zeno_runtime_os_shm_create(
    const uint8_t *name_data, size_t name_length, size_t size, int32_t exclusive,
    void **out_handle, uint8_t **out_base)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.shmCreate");
ZENO_RUNTIME_API int32_t zeno_runtime_os_shm_create_anonymous(
    size_t size, void **out_handle, uint8_t **out_base)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.shmCreateAnonymous");
ZENO_RUNTIME_API int32_t zeno_runtime_os_shm_open(
    const uint8_t *name_data, size_t name_length, size_t size, int32_t read_only,
    void **out_handle, uint8_t **out_base)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.shmOpen");
ZENO_RUNTIME_API int32_t zeno_runtime_os_shm_unlink(
    const uint8_t *name_data, size_t name_length)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.shmUnlink");
ZENO_RUNTIME_API int32_t zeno_runtime_os_shm_close(void *handle, int32_t unlink_on_close)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.os.shmClose");

ZENO_RUNTIME_API int32_t zeno_runtime_signal_set_default(int32_t signal_number)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.setDefault");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_set_ignore(int32_t signal_number)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.setIgnore");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_raise(int32_t signal_number)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.raise");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_shutdown_subscribe(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownSubscribe");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_shutdown_unsubscribe(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownUnsubscribe");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_shutdown_poll(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownPoll");
ZENO_RUNTIME_API void zeno_runtime_signal_shutdown_reset(void)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownReset");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_shutdown_wait_timeout(
    uint64_t timeout_nanos, int32_t *out_signal)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownWaitTimeout");
ZENO_RUNTIME_API int32_t zeno_runtime_signal_shutdown_register_waiter(
    uint64_t waker_token, int32_t *out_signal)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownRegisterWaiter");
ZENO_RUNTIME_API void zeno_runtime_signal_shutdown_unregister_waiter(uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.signal.shutdownUnregisterWaiter");

#ifdef __cplusplus
}
#endif

#endif
