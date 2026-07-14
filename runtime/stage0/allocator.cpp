#include "zeno_stage0_runtime.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

struct AllocationHeader {
  void *base;
  size_t size;
};

bool isPowerOfTwo(size_t value) noexcept {
  return value != 0 && (value & (value - 1)) == 0;
}

bool checkedAdd(size_t left, size_t right, size_t *result) noexcept {
  if (left > std::numeric_limits<size_t>::max() - right) {
    return false;
  }
  *result = left + right;
  return true;
}

AllocationHeader *headerFor(void *pointer) noexcept {
  auto address = reinterpret_cast<uintptr_t>(pointer);
  return reinterpret_cast<AllocationHeader *>(address - sizeof(AllocationHeader));
}

} // namespace

extern "C" void *zeno_stage0_allocator_allocate(size_t size,
                                                 size_t alignment) noexcept {
  if (!isPowerOfTwo(alignment)) {
    return nullptr;
  }

  const size_t effective_alignment =
      std::max(alignment, alignof(AllocationHeader));
  const size_t payload_size = size == 0 ? 1 : size;
  size_t overhead = 0;
  size_t allocation_size = 0;
  if (!checkedAdd(sizeof(AllocationHeader), effective_alignment - 1,
                  &overhead) ||
      !checkedAdd(payload_size, overhead, &allocation_size)) {
    return nullptr;
  }

  void *base = std::malloc(allocation_size);
  if (base == nullptr) {
    return nullptr;
  }

  const uintptr_t first =
      reinterpret_cast<uintptr_t>(base) + sizeof(AllocationHeader);
  const uintptr_t aligned =
      (first + effective_alignment - 1) & ~(effective_alignment - 1);
  auto *header =
      reinterpret_cast<AllocationHeader *>(aligned - sizeof(AllocationHeader));
  header->base = base;
  header->size = size;
  return reinterpret_cast<void *>(aligned);
}

extern "C" void zeno_stage0_allocator_deallocate(void *pointer,
                                                  size_t size,
                                                  size_t alignment) noexcept {
  (void)size;
  (void)alignment;
  if (pointer != nullptr) {
    std::free(headerFor(pointer)->base);
  }
}

extern "C" void *zeno_stage0_allocator_reallocate(
    void *pointer,
    size_t old_size,
    size_t old_alignment,
    size_t new_size,
    size_t new_alignment) noexcept {
  if (pointer == nullptr) {
    return zeno_stage0_allocator_allocate(new_size, new_alignment);
  }
  if (new_size == 0) {
    zeno_stage0_allocator_deallocate(pointer, old_size, old_alignment);
    return nullptr;
  }

  void *replacement =
      zeno_stage0_allocator_allocate(new_size, new_alignment);
  if (replacement == nullptr) {
    return nullptr;
  }

  const size_t recorded_size = headerFor(pointer)->size;
  const size_t copy_size =
      std::min(std::min(recorded_size, old_size), new_size);
  std::memcpy(replacement, pointer, copy_size);
  zeno_stage0_allocator_deallocate(pointer, old_size, old_alignment);
  return replacement;
}
