#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stddef.h>
#include <errno.h>
#include <dlfcn.h>
#include <fenv.h>
#include <locale.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include "../runtime/include/task.h"
#if defined(__APPLE__)
#include <malloc/malloc.h>
#endif

struct Sample { uint8_t tag; uint16_t values[3]; uint32_t tail; };

static int task_spawn_attempt;
static void *(*task_worker_start)(void *);
static _Atomic int task_worker_done;
static _Atomic int task_entry_called;
static _Atomic int fail_task_join;
static _Atomic int task_join_failed;
static _Atomic int let_task_return;

int pthread_join(pthread_t thread, void **result) {
    int (*join)(pthread_t, void **) = dlsym(RTLD_NEXT, "pthread_join");
    if (atomic_exchange(&fail_task_join, 0)) {
        atomic_store(&task_join_failed, 1);
        return EINVAL;
    }
    return join ? join(thread, result) : EINVAL;
}

static int32_t held_task_entry(void *context) {
    (void)context;
    while (!atomic_load(&let_task_return)) {
        const struct timespec pause = {0, 1000000};
        nanosleep(&pause, NULL);
    }
    return 42;
}

static int test_task_join_failure(void) {
    zeno_runtime_task *task = NULL;
    atomic_store(&fail_task_join, 1);
    if (zeno_runtime_task_spawn(held_task_entry, NULL, &task) != ZENO_RUNTIME_TASK_OK) return 0;
    for (int i = 0; i < 1000 && !atomic_load(&task_join_failed); ++i) {
        const struct timespec pause = {0, 1000000};
        nanosleep(&pause, NULL);
    }
    const int timed_out = atomic_load(&task_join_failed) &&
        zeno_runtime_task_join_timeout(task, 10, NULL) == ZENO_RUNTIME_TASK_TIMEOUT;
    atomic_store(&let_task_return, 1);
    zeno_runtime_task_result result;
    return timed_out && zeno_runtime_task_join_timeout(task, 1000, &result) == ZENO_RUNTIME_TASK_OK &&
        result.status == ZENO_RUNTIME_TASK_SYSTEM_ERROR;
}

static void *observe_task_worker(void *context) {
    void *result = task_worker_start(context);
    atomic_store(&task_worker_done, 1);
    return result;
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start)(void *), void *context) {
    int (*create)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) =
        dlsym(RTLD_NEXT, "pthread_create");
    if (!create) return EAGAIN;
    if (task_spawn_attempt == 1) {
        task_spawn_attempt = 2;
        task_worker_start = start;
        return create(thread, attr, observe_task_worker, context);
    }
    if (task_spawn_attempt == 2) {
        task_spawn_attempt = 0;
        return EAGAIN;
    }
    return create(thread, attr, start, context);
}

static int32_t unexpected_task_entry(void *context) {
    (void)context;
    atomic_store(&task_entry_called, 1);
    return 0;
}

static int test_task_watcher_failure(void) {
    zeno_runtime_task *task = NULL;
    task_spawn_attempt = 1;
    int32_t status = zeno_runtime_task_spawn(unexpected_task_entry, NULL, &task);
    task_spawn_attempt = 0;
    for (int i = 0; i < 1000 && !atomic_load(&task_worker_done); ++i) {
        const struct timespec pause = {0, 1000000};
        nanosleep(&pause, NULL);
    }
    return status == ZENO_RUNTIME_TASK_RESOURCE_UNAVAILABLE && task == NULL &&
           atomic_load(&task_worker_done) && !atomic_load(&task_entry_called);
}
extern int16_t signed_score(void);
extern uint32_t update_sample(struct Sample *);
extern _Bool file_recovers_partial_write(void);
extern _Bool console_recovers_partial_write(_Bool);
extern _Bool console_reports_closed(_Bool);
extern size_t console_nonblocking_progress(const uint8_t *, size_t, _Bool);
extern _Bool stdin_would_block(void);
extern _Bool elapsed_reports_clock_failure(void);
extern _Bool format_uses_decimal_point(void);
extern _Bool cursor_recovers_allocation_failure(_Bool);
extern _Bool buffered_constructor_recovers_stream(_Bool);
static struct rlimit file_limit;

#if defined(__APPLE__)
static _Thread_local int cursor_allocation_mode;
static _Thread_local size_t cursor_initial_size;
static _Thread_local unsigned cursor_refusals;

void *malloc(size_t size) {
    if (cursor_allocation_mode) {
        // The first allocation creates the four-byte test stream. Permit
        // one more byte for the cursor's exact-size retry in mode 1.
        if (!cursor_initial_size) {
            cursor_initial_size = size;
        } else if (size > cursor_initial_size + (cursor_allocation_mode == 1)) {
            ++cursor_refusals;
            errno = ENOMEM;
            return NULL;
        }
    }
    return malloc_zone_malloc(malloc_default_zone(), size);
}

static int test_cursor_allocation_recovery(void) {
    for (int mode = 1; mode <= 2; ++mode) {
        cursor_initial_size = 0;
        cursor_refusals = 0;
        cursor_allocation_mode = mode;
        int ok = cursor_recovers_allocation_failure(mode == 1);
        cursor_allocation_mode = 0;
        if (!ok || cursor_refusals != (unsigned)mode) return 0;
    }
    return 1;
}

static int test_buffered_constructor_failure(void) {
    for (int writer = 0; writer <= 1; ++writer) {
        cursor_initial_size = 0;
        cursor_refusals = 0;
        cursor_allocation_mode = 2;
        int ok = buffered_constructor_recovers_stream(writer != 0);
        cursor_allocation_mode = 0;
        if (!ok || cursor_refusals != 1) return 0;
    }
    return 1;
}
#endif

static _Thread_local int test_elapsed_clock;
static _Thread_local int elapsed_clock_case;

void set_elapsed_clock_case(int32_t mode) {
    elapsed_clock_case = mode;
}

int clock_gettime(clockid_t clock, struct timespec *out) {
    if (test_elapsed_clock && clock == CLOCK_MONOTONIC) {
        if (elapsed_clock_case == 1) {
            errno = EACCES;
            return -1;
        }
        out->tv_sec = 0;
        out->tv_nsec = elapsed_clock_case == 2 ? 1 : 0;
        return 0;
    }
    int (*read_clock)(clockid_t, struct timespec *) = dlsym(RTLD_NEXT, "clock_gettime");
    if (!read_clock) {
        errno = ENOSYS;
        return -1;
    }
    return read_clock(clock, out);
}

static int test_nonblocking_stdin(void) {
    int saved = dup(STDIN_FILENO);
    if (saved < 0) return 0;
    int ends[2];
    int success = 0;
    if (pipe(ends) == 0) {
        if (fcntl(ends[0], F_SETFL, O_NONBLOCK) == 0 && dup2(ends[0], STDIN_FILENO) >= 0) {
            success = stdin_would_block();
            if (dup2(saved, STDIN_FILENO) < 0) success = 0;
        }
        close(ends[0]);
        close(ends[1]);
    }
    close(saved);
    return success;
}

static int test_closed_console(int descriptor) {
    if (fflush(NULL) != 0) return 0;
    int saved = dup(descriptor);
    if (saved < 0) return 0;

    int pipe_fds[2];
    int success = 0;
    if (pipe(pipe_fds) == 0) {
        close(pipe_fds[0]);
        if (dup2(pipe_fds[1], descriptor) >= 0) {
            success = console_reports_closed(descriptor == STDERR_FILENO);
            if (dup2(saved, descriptor) < 0) success = 0;
        }
        close(pipe_fds[1]);
    }
    close(saved);
    return success;
}

static int test_nonblocking_console(int descriptor) {
    static uint8_t payload[2 * 1024 * 1024];
    for (size_t i = 0; i < sizeof(payload); ++i)
        payload[i] = (uint8_t)(i ^ (i >> 8) ^ (i >> 16));

    if (fflush(NULL) != 0) return 0;
    int saved = dup(descriptor);
    if (saved < 0) return 0;
    int ends[2];
    int success = 0;
    if (pipe(ends) == 0) {
        if (fcntl(ends[0], F_SETFL, O_NONBLOCK) == 0 &&
            fcntl(ends[1], F_SETFL, O_NONBLOCK) == 0 &&
            dup2(ends[1], descriptor) >= 0) {
            const int is_stderr = descriptor == STDERR_FILENO;
            size_t offset = 0;
            while (offset < sizeof(payload)) {
                size_t left = sizeof(payload) - offset;
                size_t count = console_nonblocking_progress(payload + offset, left, is_stderr);
                if (count == 0 || count > left || (offset == 0 && count == left)) break;
                // The pipe is full after the initial partial write.
                if (offset == 0 &&
                    console_nonblocking_progress(payload + count, left - count, is_stderr) != 0)
                    break;

                size_t drained = 0;
                while (drained < count) {
                    uint8_t buffer[4096];
                    size_t chunk = count - drained;
                    if (chunk > sizeof(buffer)) chunk = sizeof(buffer);
                    ssize_t n = read(ends[0], buffer, chunk);
                    if (n <= 0 || memcmp(buffer, payload + offset + drained, (size_t)n) != 0)
                        break;
                    drained += (size_t)n;
                }
                if (drained != count) break;
                offset += count;
            }
            uint8_t extra;
            success = offset == sizeof(payload) && read(ends[0], &extra, 1) == -1 &&
                      (errno == EAGAIN || errno == EWOULDBLOCK);
            if (dup2(saved, descriptor) < 0) success = 0;
        }
        close(ends[0]);
        close(ends[1]);
    }
    close(saved);
    return success;
}

int32_t restore_file_limit(void) {
    return setrlimit(RLIMIT_FSIZE, &file_limit);
}

static int test_write_progress(int descriptor, const char *path, const char *expected) {
    int saved = -1;
    if (descriptor >= 0) {
        if (fflush(NULL) != 0) return 0;
        int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (out < 0) return 0;
        saved = dup(descriptor);
        int redirected = saved >= 0 && dup2(out, descriptor) >= 0;
        close(out);
        if (!redirected) {
            if (saved >= 0) close(saved);
            return 0;
        }
    }
    int success = 0;
    if (getrlimit(RLIMIT_FSIZE, &file_limit) == 0 && file_limit.rlim_cur >= 6) {
        struct rlimit limited = file_limit;
        limited.rlim_cur = 3;
        void (*previous)(int) = signal(SIGXFSZ, SIG_IGN);
        if (previous != SIG_ERR) {
            if (setrlimit(RLIMIT_FSIZE, &limited) == 0) {
                success = descriptor < 0 ? file_recovers_partial_write()
                                         : console_recovers_partial_write(descriptor == STDERR_FILENO);
                if (restore_file_limit() != 0) success = 0;
            }
            if (signal(SIGXFSZ, previous) == SIG_ERR) success = 0;
        }
    }
    if (saved >= 0) {
        if (dup2(saved, descriptor) < 0) success = 0;
        close(saved);
    }
    if (!success) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    char buffer[7];
    size_t size = fread(buffer, 1, sizeof(buffer), file);
    return fclose(file) == 0 && size == 6 && memcmp(buffer, expected, 6) == 0;
}
extern uint32_t float_uses_nearest_rounding(void);
extern double parse_smallest_float(_Bool negative);
extern _Bool format_subnormal_boundaries(float, double, double);
extern _Bool format_nonfinite(float, double, double, float);
extern _Bool roundtrip_float64(double);
extern _Bool roundtrip_float32(float, double);

static int test_finite_roundtrip(void) {
    const uint64_t double_bits[] = {
        0, 1, UINT64_C(0x000fffffffffffff), UINT64_C(0x0010000000000000),
        UINT64_C(0x3fefffffffffffff), UINT64_C(0x3ff0000000000001), UINT64_C(0x7fefffffffffffff),
    };
    const uint32_t single_bits[] = {
        0, 1, UINT32_C(0x007fffff), UINT32_C(0x00800000),
        UINT32_C(0x3f7fffff), UINT32_C(0x3f800001), UINT32_C(0x7f7fffff),
    };
    for (unsigned sign = 0; sign < 2; ++sign) {
        for (size_t i = 0; i < sizeof double_bits / sizeof *double_bits; ++i) {
            const uint64_t bits = double_bits[i] | ((uint64_t)sign << 63);
            double value;
            memcpy(&value, &bits, sizeof value);
            if (!roundtrip_float64(value)) return 0;
        }
        for (size_t i = 0; i < sizeof single_bits / sizeof *single_bits; ++i) {
            const uint32_t bits = single_bits[i] | ((uint32_t)sign << 31);
            float value;
            memcpy(&value, &bits, sizeof value);
            if (!roundtrip_float32(value, (double)value)) return 0;
        }
    }
    return 1;
}

/* Keep in sync with the formatter shim's opaque stack storage. */
_Static_assert(sizeof(fenv_t) <= 64 && _Alignof(fenv_t) <= 16, "unsupported fenv_t layout");

static int test_nonfinite_format(void) {
    const uint32_t single_nan_bits = UINT32_C(0xff800001);
    const uint64_t double_nan_bits = UINT64_C(0x7ff0000000000001);
    const uint64_t positive_bits = UINT64_C(0x7ff0000000000000);
    const uint32_t negative_bits = UINT32_C(0xff800000);
    float single_nan, negative;
    double double_nan, positive;
    memcpy(&single_nan, &single_nan_bits, sizeof single_nan);
    memcpy(&double_nan, &double_nan_bits, sizeof double_nan);
    memcpy(&positive, &positive_bits, sizeof positive);
    memcpy(&negative, &negative_bits, sizeof negative);
    if (feclearexcept(FE_INVALID) != 0) return 0;
    return format_nonfinite(single_nan, double_nan, positive, negative) &&
        fetestexcept(FE_INVALID) == 0;
}

static int test_subnormal_conversion(void) {
#if defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
    uint64_t saved, control;
    __asm__ volatile("mrs %0, fpcr" : "=r"(saved));
    control = saved | (UINT64_C(1) << 24);
    __asm__ volatile("msr fpcr, %0" :: "r"(control) : "memory");
#elif defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
    uint32_t saved, control;
    __asm__ volatile("stmxcsr %0" : "=m"(saved));
    control = saved | (UINT32_C(1) << 15) | (UINT32_C(1) << 6);
    __asm__ volatile("ldmxcsr %0" :: "m"(control) : "memory");
#endif
    double positive = parse_smallest_float(0);
    double negative = parse_smallest_float(1);
    int formatted = format_subnormal_boundaries(0x1p-149f, -0x1p-1074, 0x0.fffffffffffffp-1022);
#if defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
    __asm__ volatile("msr fpcr, %0" :: "r"(saved) : "memory");
#elif defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
    __asm__ volatile("ldmxcsr %0" :: "m"(saved) : "memory");
#endif
    uint64_t bits_positive, bits_negative;
    memcpy(&bits_positive, &positive, sizeof(bits_positive));
    memcpy(&bits_negative, &negative, sizeof(bits_negative));
    return formatted && bits_positive == 1 && bits_negative == (UINT64_C(1) << 63 | 1);
}

int16_t c_score(int16_t value, uint8_t count, _Bool enabled) {
    return enabled ? value - count : 12;
}

int main(void) {
#if defined(__APPLE__)
    if (!test_cursor_allocation_recovery()) {
        fputs("ByteCursor allocation recovery failed\n", stderr);
        return 1;
    }
    puts("PASS: ByteCursor retries exact capacity and preserves state on failure");
    if (!test_buffered_constructor_failure()) {
        fputs("Buffered constructor did not return its stream after allocation failure\n", stderr);
        return 1;
    }
    puts("PASS: buffered constructors return original streams on allocation failure");
#endif
    _Static_assert(sizeof(struct Sample) == 12, "Sample size");
    _Static_assert(offsetof(struct Sample, values) == 2, "values offset");
    _Static_assert(offsetof(struct Sample, tail) == 8, "tail offset");
    struct Sample sample = {7, {11, 22, 33}, 12345};
    if (update_sample(&sample) != 12345 || sample.tag != 7 ||
        sample.values[0] != 11 || sample.values[1] != 41 || sample.values[2] != 33) {
        fputs("C pointer round trip failed\n", stderr);
        return 1;
    }
    int result = signed_score();
    if (result != -450) {
        fprintf(stderr, "C signed return: expected -450, got %d\n", result);
        return 1;
    }
    if (!test_write_progress(-1, "progress.bin", "abcdef")) {
        fputs("File.writeAllWithProgress did not resume at the short-write boundary\n", stderr);
        return 1;
    }
    puts("PASS: File.writeAllWithProgress resumes after a short write");
    if (!test_write_progress(STDOUT_FILENO, "stdout.bin", "ab\xe7\x95\x8cz") ||
        !test_write_progress(STDERR_FILENO, "stderr.bin", "ab\xe7\x95\x8cz")) {
        fputs("Standard streams did not resume inside the UTF-8 character\n", stderr);
        return 1;
    }
    puts("PASS: standard streams resume inside a UTF-8 character");
    if (!test_closed_console(STDOUT_FILENO) || !test_closed_console(STDERR_FILENO)) {
        fputs("Closed standard stream did not report Closed and zero progress\n", stderr);
        return 1;
    }
    puts("PASS: closed standard streams report zero progress");
    if (!test_nonblocking_stdin()) {
        fputs("Nonblocking stdin did not report WouldBlock\n", stderr);
        return 1;
    }
    puts("PASS: nonblocking stdin reports WouldBlock");
    if (!test_nonblocking_console(STDOUT_FILENO) || !test_nonblocking_console(STDERR_FILENO)) {
        fputs("Nonblocking console lost progress or did not resume at the reported offset\n", stderr);
        return 1;
    }
    puts("PASS: nonblocking stdout and stderr resume at the reported offset");
    test_elapsed_clock = 1;
    int elapsed_ok = elapsed_reports_clock_failure();
    test_elapsed_clock = 0;
    if (!elapsed_ok) {
        fputs("Instant.tryElapsed did not distinguish zero from clock failure or reversal\n", stderr);
        return 1;
    }
    puts("PASS: Instant.tryElapsed handles denied reads and clock reversal");
    if (!format_uses_decimal_point()) return 1;
    const char *locales[] = {"de_DE.UTF-8", "fr_FR.UTF-8", "German_Germany.1252"};
    int tested_comma_locale = 0;
    for (size_t i = 0; i < sizeof(locales) / sizeof(locales[0]); ++i) {
        if (!setlocale(LC_NUMERIC, locales[i]) ||
            strcmp(localeconv()->decimal_point, ",") != 0) continue;
        if (!format_uses_decimal_point() || strcmp(localeconv()->decimal_point, ",") != 0) {
            fputs("Zeno float formatting must use a decimal point and preserve the caller locale\n", stderr);
            return 1;
        }
        printf("PASS: float formatting under %s\n", locales[i]);
        tested_comma_locale = 1;
        break;
    }
    if (!tested_comma_locale) puts("SKIP: no comma decimal locale installed");
    const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
    const int original = fegetround();
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        if (fesetround(modes[i]) != 0) return 1;
        if (feclearexcept(FE_ALL_EXCEPT) != 0 || feraiseexcept(FE_INVALID) != 0) return 1;
        uint32_t failures = float_uses_nearest_rounding();
        const int exceptions = fetestexcept(FE_ALL_EXCEPT);
        if (failures || fegetround() != modes[i] || exceptions != FE_INVALID) {
            fprintf(stderr, "Zeno float conversion under rounding mode %d failed (conversion flags: %u, exceptions: %#x)\n",
                    modes[i], (unsigned)failures, (unsigned)exceptions);
            return 1;
        }
    }
    if (fesetround(original) != 0) return 1;
    if (feclearexcept(FE_ALL_EXCEPT) != 0) return 1;
    puts("PASS: float conversion under all four rounding modes");
    if (!test_subnormal_conversion()) {
        fputs("Zeno conversion did not preserve subnormal boundary values\n", stderr);
        return 1;
    }
    puts("PASS: float conversion at subnormal boundaries");
    if (!test_nonfinite_format()) {
        fputs("Zeno nonfinite formatting must be canonical and must not raise FE_INVALID\n", stderr);
        return 1;
    }
    puts("PASS: canonical nonfinite formatting without FE_INVALID");
    if (!test_finite_roundtrip()) {
        fputs("Zeno finite float boundaries must round-trip exactly\n", stderr);
        return 1;
    }
    puts("PASS: signed zero and finite float boundaries round-trip exactly");
    if (!test_task_watcher_failure()) {
        fputs("failed task spawn must not call the entry function\n", stderr);
        return 1;
    }
    puts("PASS: task watcher failure leaves callback uncalled");
    if (!test_task_join_failure()) {
        fputs("failed host join must wait for the callback and report a task error\n", stderr);
        return 1;
    }
    puts("PASS: failed host join reports error after callback returns");
    return 0;
}
