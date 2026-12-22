#include "collections.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <type_traits>

static_assert(ZENO_RUNTIME_COLLECTIONS_ABI_VERSION == 1u);
static_assert(std::is_standard_layout_v<zeno_runtime_collection_allocator>);
static_assert(std::is_standard_layout_v<zeno_runtime_vector>);
static_assert(std::is_standard_layout_v<zeno_runtime_box>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_vector>);
static_assert(std::is_trivially_copyable_v<zeno_runtime_box>);

namespace {

constexpr size_t kNeverFail = std::numeric_limits<size_t>::max();

struct AllocationRecord {
  void *pointer;
  void *base;
  size_t size;
  size_t alignment;
  size_t base_size;
};

struct TrackingAllocator {
  AllocationRecord records[64]{};
  size_t allocation_calls = 0;
  size_t deallocation_calls = 0;
  size_t live_allocations = 0;
  size_t fail_at_call = kNeverFail;
  bool misalign_next = false;
};

void *trackingAllocate(void *opaque, size_t size, size_t alignment) noexcept {
  auto *tracking = static_cast<TrackingAllocator *>(opaque);
  const size_t call = tracking->allocation_calls++;
  if (call == tracking->fail_at_call) {
    return nullptr;
  }

  const bool misalign = tracking->misalign_next;
  tracking->misalign_next = false;
  size_t base_size = size;
  if (misalign) {
    if (size > std::numeric_limits<size_t>::max() - alignment) {
      return nullptr;
    }
    base_size += alignment;
  }
  void *base = zeno_runtime_allocator_allocate(base_size, alignment);
  if (base == nullptr) {
    return nullptr;
  }
  void *pointer =
      misalign ? static_cast<uint8_t *>(base) + 1 : base;
  for (AllocationRecord &record : tracking->records) {
    if (record.pointer == nullptr) {
      record = AllocationRecord{pointer, base, size, alignment, base_size};
      ++tracking->live_allocations;
      return pointer;
    }
  }
  assert(false && "tracking allocator record capacity exhausted");
  return nullptr;
}

void trackingDeallocate(void *opaque,
                        void *pointer,
                        size_t size,
                        size_t alignment) noexcept {
  auto *tracking = static_cast<TrackingAllocator *>(opaque);
  for (AllocationRecord &record : tracking->records) {
    if (record.pointer == pointer) {
      assert(record.size == size);
      assert(record.alignment == alignment);
      zeno_runtime_allocator_deallocate(record.base, record.base_size,
                                       alignment);
      record = AllocationRecord{};
      ++tracking->deallocation_calls;
      --tracking->live_allocations;
      return;
    }
  }
  assert(false && "deallocation of an unknown pointer");
}

zeno_runtime_collection_allocator allocatorFor(
    TrackingAllocator *tracking) noexcept {
  return zeno_runtime_collection_allocator{
      tracking, trackingAllocate, trackingDeallocate};
}

void assertZeroed(const void *object, size_t size) {
  const auto *bytes = static_cast<const uint8_t *>(object);
  for (size_t index = 0; index < size; ++index) {
    assert(bytes[index] == 0);
  }
}

void testAllocatorContractAndInvalidArguments() {
  zeno_runtime_collection_allocator defaults{};
  zeno_runtime_collection_allocator_default(&defaults);
  assert(defaults.allocate != nullptr);
  assert(defaults.deallocate != nullptr);
  zeno_runtime_collection_allocator_default(nullptr);

  const zeno_runtime_collection_allocator invalid{};
  zeno_runtime_vector vector{};
  assert(zeno_runtime_vector_init(nullptr, 1, 1, &defaults) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
  assert(zeno_runtime_vector_init(&vector, 1, 3, &defaults) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
  assertZeroed(&vector, sizeof(vector));
  assert(zeno_runtime_vector_init(&vector, 1, 1, &invalid) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);

  zeno_runtime_box box{};
  uint64_t value = 7;
  assert(zeno_runtime_box_init_copy(&box, &value, sizeof(value), 0,
                                   &defaults) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
  assert(zeno_runtime_box_init_copy(&box, nullptr, sizeof(value), 8,
                                   &defaults) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
}

void testDefaultEntryPoints() {
  zeno_runtime_vector vector{};
  assert(zeno_runtime_vector_init_default(&vector, sizeof(uint32_t),
                                         alignof(uint32_t)) ==
         ZENO_RUNTIME_COLLECTION_OK);
  zeno_runtime_vector_drop(&vector);

  const uint32_t value = 42;
  zeno_runtime_box box{};
  assert(zeno_runtime_box_init_copy_default(
             &box, &value, sizeof(value), alignof(uint32_t)) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(*static_cast<const uint32_t *>(box.data) == value);
  zeno_runtime_box_drop(&box);
}

void testVector() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_runtime_vector vector{};
  assert(zeno_runtime_vector_init(&vector, sizeof(uint64_t), 64, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(zeno_runtime_vector_reserve(&vector, 8) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(vector.capacity == 8);
  assert(reinterpret_cast<uintptr_t>(vector.data) % 64 == 0);
  for (uint64_t value = 10; value < 18; ++value) {
    assert(zeno_runtime_vector_push(&vector, &value) ==
           ZENO_RUNTIME_COLLECTION_OK);
  }

  const auto *old_data = vector.data;
  const void *aliased_element = vector.data + 3 * sizeof(uint64_t);
  assert(zeno_runtime_vector_push(&vector, aliased_element) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(vector.data != old_data);
  assert(vector.length == 9);
  assert(reinterpret_cast<const uint64_t *>(vector.data)[8] == 13);

  const size_t calls_before_reserve = tracking.allocation_calls;
  assert(zeno_runtime_vector_try_reserve(&vector, 20) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(tracking.allocation_calls == calls_before_reserve + 1);
  const size_t calls_after_reserve = tracking.allocation_calls;
  while (vector.length < 29) {
    const uint64_t value = vector.length;
    assert(zeno_runtime_vector_push(&vector, &value) ==
           ZENO_RUNTIME_COLLECTION_OK);
  }
  assert(tracking.allocation_calls == calls_after_reserve);

  zeno_runtime_vector clone{};
  assert(zeno_runtime_vector_clone_bytes(&vector, &clone, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(clone.data != vector.data);
  assert(clone.length == vector.length);
  assert(std::memcmp(clone.data, vector.data,
                     vector.length * sizeof(uint64_t)) == 0);
  reinterpret_cast<uint64_t *>(clone.data)[0] = 999;
  assert(reinterpret_cast<const uint64_t *>(vector.data)[0] == 10);

  uint8_t *stable_data = vector.data;
  const size_t stable_capacity = vector.capacity;
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_runtime_vector_reserve(&vector, stable_capacity + 1000) ==
         ZENO_RUNTIME_COLLECTION_OUT_OF_MEMORY);
  assert(vector.data == stable_data);
  assert(vector.capacity == stable_capacity);

  const size_t unused_offset = vector.length * vector.element_size;
  assert(unused_offset < vector.allocation_size);
  const size_t stable_length = vector.length;
  assert(zeno_runtime_vector_push(&vector, vector.data + unused_offset) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
  assert(vector.length == stable_length);

  zeno_runtime_vector overflow{};
  assert(zeno_runtime_vector_init(&overflow, 2, 1, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(zeno_runtime_vector_reserve(
             &overflow, std::numeric_limits<size_t>::max()) ==
         ZENO_RUNTIME_COLLECTION_OVERFLOW);

  zeno_runtime_vector zero_sized{};
  assert(zeno_runtime_vector_init(&zero_sized, 0, 32, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(zeno_runtime_vector_push(&zero_sized, nullptr) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(zero_sized.length == 1 && zero_sized.data == nullptr);
  zero_sized.length = std::numeric_limits<size_t>::max();
  zero_sized.capacity = std::numeric_limits<size_t>::max();
  assert(zeno_runtime_vector_try_reserve(&zero_sized, 1) ==
         ZENO_RUNTIME_COLLECTION_OVERFLOW);

  zeno_runtime_vector_drop(&zero_sized);
  zeno_runtime_vector_drop(&overflow);
  zeno_runtime_vector_drop(&clone);
  zeno_runtime_vector_drop(&vector);
  zeno_runtime_vector_drop(&vector);
  assertZeroed(&vector, sizeof(vector));
  assert(tracking.live_allocations == 0);

  TrackingAllocator misaligned{};
  auto bad_allocator = allocatorFor(&misaligned);
  assert(zeno_runtime_vector_init(&vector, 8, 64, &bad_allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  misaligned.misalign_next = true;
  assert(zeno_runtime_vector_reserve(&vector, 1) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
  assert(vector.data == nullptr && misaligned.live_allocations == 0);
  zeno_runtime_vector_drop(&vector);
}

void testBox() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  struct Payload {
    uint64_t first;
    uint64_t second;
  } value{11, 22};

  zeno_runtime_box box{};
  assert(zeno_runtime_box_init_copy(&box, &value, sizeof(value), 128,
                                   &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(reinterpret_cast<uintptr_t>(box.data) % 128 == 0);
  assert(std::memcmp(box.data, &value, sizeof(value)) == 0);

  zeno_runtime_box clone{};
  assert(zeno_runtime_box_clone_bytes(&box, &clone, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(clone.data != box.data);
  assert(std::memcmp(clone.data, box.data, sizeof(value)) == 0);

  zeno_runtime_box failed{};
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_runtime_box_clone_bytes(&box, &failed, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OUT_OF_MEMORY);
  assertZeroed(&failed, sizeof(failed));
  tracking.fail_at_call = kNeverFail;

  zeno_runtime_box empty{};
  assert(zeno_runtime_box_init_copy(&empty, nullptr, 0, 16, &allocator) ==
         ZENO_RUNTIME_COLLECTION_OK);
  assert(empty.data == nullptr && empty.size == 0);

  zeno_runtime_box_drop(&empty);
  zeno_runtime_box_drop(&clone);
  zeno_runtime_box_drop(&box);
  zeno_runtime_box_drop(&box);
  assert(tracking.live_allocations == 0);

  TrackingAllocator misaligned{};
  auto bad_allocator = allocatorFor(&misaligned);
  misaligned.misalign_next = true;
  assert(zeno_runtime_box_init_copy(&box, &value, sizeof(value), 64,
                                   &bad_allocator) ==
         ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT);
  assertZeroed(&box, sizeof(box));
  assert(misaligned.live_allocations == 0);
}

} // namespace

int main() {
  testAllocatorContractAndInvalidArguments();
  testDefaultEntryPoints();
  testVector();
  testBox();
  std::puts("zeno runtime collections smoke test passed");
  return 0;
}
