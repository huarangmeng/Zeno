#include "zeno_stage0_runtime.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <unwind.h>

#include <unistd.h>

namespace {

void writeAll(const uint8_t *data, size_t length) noexcept {
  if (data == nullptr) {
    return;
  }
  while (length != 0) {
    const ssize_t written =
        ::write(STDERR_FILENO, static_cast<const void *>(data), length);
    if (written > 0) {
      data += static_cast<size_t>(written);
      length -= static_cast<size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) {
      continue;
    }
    return;
  }
}

template <size_t Size>
void writeLiteral(const char (&text)[Size]) noexcept {
  writeAll(reinterpret_cast<const uint8_t *>(text), Size - 1);
}

void writeBytes(zeno_stage0_bytes bytes) noexcept {
  writeAll(bytes.data, bytes.length);
}

void writeUnsigned(size_t value) noexcept {
  uint8_t digits[3 * sizeof(size_t)]{};
  size_t cursor = sizeof(digits);
  do {
    digits[--cursor] = static_cast<uint8_t>('0' + value % 10);
    value /= 10;
  } while (value != 0);
  writeAll(digits + cursor, sizeof(digits) - cursor);
}

void writeHex(uintptr_t value) noexcept {
  static constexpr uint8_t hex[] = "0123456789abcdef";
  uint8_t digits[2 * sizeof(uintptr_t)]{};
  size_t cursor = sizeof(digits);
  do {
    digits[--cursor] = hex[value & 0xfu];
    value >>= 4u;
  } while (value != 0);
  writeLiteral("0x");
  writeAll(digits + cursor, sizeof(digits) - cursor);
}

void writeLocation(const zeno_stage0_source_location &location) noexcept {
  writeLiteral("  at ");
  if (location.file.data != nullptr && location.file.length != 0) {
    writeBytes(location.file);
  } else {
    writeLiteral("<unknown>");
  }
  if (location.line != 0) {
    writeLiteral(":");
    writeUnsigned(location.line);
    if (location.column != 0) {
      writeLiteral(":");
      writeUnsigned(location.column);
    }
  }
  if (location.function.data != nullptr && location.function.length != 0) {
    writeLiteral(" in ");
    writeBytes(location.function);
  }
  writeLiteral("\n");
}

struct StackFrameWriter {
  size_t index;
};

_Unwind_Reason_Code writeStackFrame(_Unwind_Context *context,
                                    void *opaque) noexcept {
  auto *writer = static_cast<StackFrameWriter *>(opaque);
  const uintptr_t instruction =
      static_cast<uintptr_t>(_Unwind_GetIP(context));
  if (instruction == 0) {
    return _URC_END_OF_STACK;
  }

  writeLiteral("  frame #");
  writeUnsigned(writer->index);
  writeLiteral(" ");
  writeHex(instruction);
  writeLiteral("\n");
  ++writer->index;

  constexpr size_t maxFrames = 128;
  return writer->index < maxFrames ? _URC_NO_REASON : _URC_END_OF_STACK;
}

void writeStackFrames() noexcept {
  writeLiteral("stack frames:\n");
  StackFrameWriter writer{};
  (void)_Unwind_Backtrace(writeStackFrame, &writer);
  if (writer.index == 0) {
    writeLiteral("  <unavailable>\n");
  }
}

void writeAbiVersion(uint32_t actual) noexcept {
  writeLiteral("  PanicInfo ABI: ");
  writeUnsigned(actual);
  if (actual != ZENO_STAGE0_RUNTIME_ABI_VERSION) {
    writeLiteral(" (expected ");
    writeUnsigned(ZENO_STAGE0_RUNTIME_ABI_VERSION);
    writeLiteral(")");
  }
  writeLiteral("\n");
}

} // namespace

extern "C" [[noreturn]] void
zeno_stage0_panic_abort(const zeno_stage0_panic_info *info) noexcept {
  writeLiteral("zeno panic: ");
  if (info != nullptr && info->message.data != nullptr) {
    writeBytes(info->message);
  } else {
    writeLiteral("<no message>");
  }
  writeLiteral("\n");
  if (info != nullptr) {
    writeAbiVersion(info->abi_version);
    writeLocation(info->location);
  }
  writeStackFrames();
  std::abort();
}

extern "C" [[noreturn]] void
zeno_stage0_oom_abort(const zeno_stage0_oom_info *info) noexcept {
  writeLiteral("zeno out of memory");
  if (info != nullptr) {
    writeLiteral(": size=");
    writeUnsigned(info->layout.size);
    writeLiteral(" alignment=");
    writeUnsigned(info->layout.alignment);
  }
  writeLiteral("\n");
  if (info != nullptr) {
    writeLocation(info->location);
  }
  writeStackFrames();
  std::abort();
}
