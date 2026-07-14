#include "zeno_stage0_runtime.h"

namespace {

[[noreturn]] void trapNow(const void *failureInfo) noexcept {
#if defined(__clang__) || defined(__GNUC__)
  // Keep the concrete PanicInfo/OomInfo pointer live at the trap instruction so
  // a debugger or platform trap handler can inspect the call-site payload.
  __asm__ volatile("" : : "r"(failureInfo) : "memory");
  __builtin_trap();
#else
#error "The stage0 trap backend requires a compiler trap intrinsic"
#endif
}

} // namespace

extern "C" [[noreturn]] void
zeno_stage0_panic_trap(const zeno_stage0_panic_info *info) noexcept {
  trapNow(info);
}

extern "C" [[noreturn]] void
zeno_stage0_oom_trap(const zeno_stage0_oom_info *info) noexcept {
  trapNow(info);
}
