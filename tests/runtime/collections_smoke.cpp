#include "collections.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <type_traits>

static_assert(ZENO_STAGE0_COLLECTIONS_ABI_VERSION == 1u);
static_assert(std::is_standard_layout_v<zeno_stage0_collection_allocator>);
static_assert(std::is_standard_layout_v<zeno_stage0_vector>);
static_assert(std::is_standard_layout_v<zeno_stage0_string_buffer>);
static_assert(std::is_standard_layout_v<zeno_stage0_hash_map>);
static_assert(std::is_standard_layout_v<zeno_stage0_hash_set>);
static_assert(std::is_standard_layout_v<zeno_stage0_box>);
static_assert(std::is_trivially_copyable_v<zeno_stage0_vector>);
static_assert(std::is_trivially_copyable_v<zeno_stage0_hash_map>);
static_assert(std::is_trivially_copyable_v<zeno_stage0_box>);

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
  void *base = zeno_stage0_allocator_allocate(base_size, alignment);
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
      zeno_stage0_allocator_deallocate(record.base, record.base_size,
                                       alignment);
      record = AllocationRecord{};
      ++tracking->deallocation_calls;
      --tracking->live_allocations;
      return;
    }
  }
  assert(false && "deallocation of an unknown pointer");
}

zeno_stage0_collection_allocator allocatorFor(
    TrackingAllocator *tracking) noexcept {
  return zeno_stage0_collection_allocator{
      tracking, trackingAllocate, trackingDeallocate};
}

uint64_t constantHash(void *, const void *, size_t) noexcept {
  return 0;
}

int32_t byteEqual(void *,
                  const void *left,
                  const void *right,
                  size_t size) noexcept {
  return size == 0 || std::memcmp(left, right, size) == 0;
}

void assertZeroed(const void *object, size_t size) {
  const auto *bytes = static_cast<const uint8_t *>(object);
  for (size_t index = 0; index < size; ++index) {
    assert(bytes[index] == 0);
  }
}

void testAllocatorContractAndInvalidArguments() {
  zeno_stage0_collection_allocator defaults{};
  zeno_stage0_collection_allocator_default(&defaults);
  assert(defaults.allocate != nullptr);
  assert(defaults.deallocate != nullptr);
  zeno_stage0_collection_allocator_default(nullptr);

  const zeno_stage0_collection_allocator invalid{};
  zeno_stage0_vector vector{};
  assert(zeno_stage0_vector_init(nullptr, 1, 1, &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(zeno_stage0_vector_init(&vector, 1, 3, &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assertZeroed(&vector, sizeof(vector));
  assert(zeno_stage0_vector_init(&vector, 1, 1, &invalid) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);

  zeno_stage0_hash_map map{};
  assert(zeno_stage0_hash_map_init(&map, 8, 8, 8, 8, nullptr, byteEqual,
                                   nullptr, &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(zeno_stage0_hash_map_init(&map, 8, 3, 8, 8, constantHash,
                                   byteEqual, nullptr, &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assertZeroed(&map, sizeof(map));

  zeno_stage0_hash_set set{};
  assert(zeno_stage0_hash_set_init(&set, 8, 8, constantHash, nullptr, nullptr,
                                   &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);

  zeno_stage0_box box{};
  uint64_t value = 7;
  assert(zeno_stage0_box_init_copy(&box, &value, sizeof(value), 0,
                                   &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(zeno_stage0_box_init_copy(&box, nullptr, sizeof(value), 8,
                                   &defaults) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
}

void testDefaultEntryPoints() {
  zeno_stage0_vector vector{};
  assert(zeno_stage0_vector_init_default(&vector, sizeof(uint32_t),
                                         alignof(uint32_t)) ==
         ZENO_STAGE0_COLLECTION_OK);
  zeno_stage0_vector_drop(&vector);

  zeno_stage0_string_buffer string{};
  assert(zeno_stage0_string_buffer_init_default(&string) ==
         ZENO_STAGE0_COLLECTION_OK);
  zeno_stage0_string_buffer_drop(&string);

  zeno_stage0_hash_map map{};
  assert(zeno_stage0_hash_map_init_default(
             &map, sizeof(uint64_t), alignof(uint64_t), sizeof(uint64_t),
             alignof(uint64_t), constantHash, byteEqual, nullptr) ==
         ZENO_STAGE0_COLLECTION_OK);
  zeno_stage0_hash_map_drop(&map);

  zeno_stage0_hash_set set{};
  assert(zeno_stage0_hash_set_init_default(
             &set, sizeof(uint64_t), alignof(uint64_t), constantHash,
             byteEqual, nullptr) == ZENO_STAGE0_COLLECTION_OK);
  zeno_stage0_hash_set_drop(&set);

  const uint32_t value = 42;
  zeno_stage0_box box{};
  assert(zeno_stage0_box_init_copy_default(
             &box, &value, sizeof(value), alignof(uint32_t)) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(*static_cast<const uint32_t *>(box.data) == value);
  zeno_stage0_box_drop(&box);
}

void testVector() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_stage0_vector vector{};
  assert(zeno_stage0_vector_init(&vector, sizeof(uint64_t), 64, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(zeno_stage0_vector_reserve(&vector, 8) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(vector.capacity == 8);
  assert(reinterpret_cast<uintptr_t>(vector.data) % 64 == 0);
  for (uint64_t value = 10; value < 18; ++value) {
    assert(zeno_stage0_vector_push(&vector, &value) ==
           ZENO_STAGE0_COLLECTION_OK);
  }

  const auto *old_data = vector.data;
  const void *aliased_element = vector.data + 3 * sizeof(uint64_t);
  assert(zeno_stage0_vector_push(&vector, aliased_element) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(vector.data != old_data);
  assert(vector.length == 9);
  assert(reinterpret_cast<const uint64_t *>(vector.data)[8] == 13);

  const size_t calls_before_reserve = tracking.allocation_calls;
  assert(zeno_stage0_vector_try_reserve(&vector, 20) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(tracking.allocation_calls == calls_before_reserve + 1);
  const size_t calls_after_reserve = tracking.allocation_calls;
  while (vector.length < 29) {
    const uint64_t value = vector.length;
    assert(zeno_stage0_vector_push(&vector, &value) ==
           ZENO_STAGE0_COLLECTION_OK);
  }
  assert(tracking.allocation_calls == calls_after_reserve);

  zeno_stage0_vector clone{};
  assert(zeno_stage0_vector_clone_bytes(&vector, &clone, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(clone.data != vector.data);
  assert(clone.length == vector.length);
  assert(std::memcmp(clone.data, vector.data,
                     vector.length * sizeof(uint64_t)) == 0);
  reinterpret_cast<uint64_t *>(clone.data)[0] = 999;
  assert(reinterpret_cast<const uint64_t *>(vector.data)[0] == 10);

  uint8_t *stable_data = vector.data;
  const size_t stable_capacity = vector.capacity;
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_stage0_vector_reserve(&vector, stable_capacity + 1000) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assert(vector.data == stable_data);
  assert(vector.capacity == stable_capacity);

  const size_t unused_offset = vector.length * vector.element_size;
  assert(unused_offset < vector.allocation_size);
  const size_t stable_length = vector.length;
  assert(zeno_stage0_vector_push(&vector, vector.data + unused_offset) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(vector.length == stable_length);

  zeno_stage0_vector overflow{};
  assert(zeno_stage0_vector_init(&overflow, 2, 1, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(zeno_stage0_vector_reserve(
             &overflow, std::numeric_limits<size_t>::max()) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);

  zeno_stage0_vector zero_sized{};
  assert(zeno_stage0_vector_init(&zero_sized, 0, 32, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(zeno_stage0_vector_push(&zero_sized, nullptr) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(zero_sized.length == 1 && zero_sized.data == nullptr);
  zero_sized.length = std::numeric_limits<size_t>::max();
  zero_sized.capacity = std::numeric_limits<size_t>::max();
  assert(zeno_stage0_vector_try_reserve(&zero_sized, 1) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);

  zeno_stage0_vector_drop(&zero_sized);
  zeno_stage0_vector_drop(&overflow);
  zeno_stage0_vector_drop(&clone);
  zeno_stage0_vector_drop(&vector);
  zeno_stage0_vector_drop(&vector);
  assertZeroed(&vector, sizeof(vector));
  assert(tracking.live_allocations == 0);

  TrackingAllocator misaligned{};
  auto bad_allocator = allocatorFor(&misaligned);
  assert(zeno_stage0_vector_init(&vector, 8, 64, &bad_allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  misaligned.misalign_next = true;
  assert(zeno_stage0_vector_reserve(&vector, 1) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(vector.data == nullptr && misaligned.live_allocations == 0);
  zeno_stage0_vector_drop(&vector);
}

void testStringBuffer() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_stage0_string_buffer string{};
  assert(zeno_stage0_string_buffer_init(&string, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  const uint8_t initial[] = {'a', 0, 'b', 'c', 'd', 'e', 'f', 'g'};
  assert(zeno_stage0_string_buffer_push(&string, initial, sizeof(initial)) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(string.length == sizeof(initial));
  const uint8_t *old_data = string.data;
  assert(zeno_stage0_string_buffer_push(&string, string.data, string.length) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(string.data != old_data);
  assert(string.length == 2 * sizeof(initial));
  assert(std::memcmp(string.data, initial, sizeof(initial)) == 0);
  assert(std::memcmp(string.data + sizeof(initial), initial,
                     sizeof(initial)) == 0);
  assert(zeno_stage0_string_buffer_push(&string, nullptr, 0) ==
         ZENO_STAGE0_COLLECTION_OK);

  zeno_stage0_string_buffer clone{};
  assert(zeno_stage0_string_buffer_clone_bytes(&string, &clone, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(clone.data != string.data);
  assert(clone.length == string.length);
  assert(std::memcmp(clone.data, string.data, string.length) == 0);

  uint8_t *stable_data = string.data;
  const size_t stable_capacity = string.capacity;
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_stage0_string_buffer_reserve(&string, stable_capacity + 100) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assert(string.data == stable_data && string.capacity == stable_capacity);

  assert(string.length < string.capacity);
  assert(zeno_stage0_string_buffer_push(&string, string.data + string.length,
                                        1) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);

  uint8_t sentinel = 0;
  zeno_stage0_string_buffer overflow{};
  overflow.data = &sentinel;
  overflow.length = std::numeric_limits<size_t>::max();
  overflow.capacity = std::numeric_limits<size_t>::max();
  overflow.allocation_size = std::numeric_limits<size_t>::max();
  overflow.allocator = allocator;
  assert(zeno_stage0_string_buffer_try_reserve(&overflow, 1) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);
  overflow = zeno_stage0_string_buffer{};

  zeno_stage0_string_buffer_drop(&clone);
  zeno_stage0_string_buffer_drop(&string);
  zeno_stage0_string_buffer_drop(&string);
  assert(tracking.live_allocations == 0);
}

void insertMap(zeno_stage0_hash_map *map, uint64_t key, uint64_t value) {
  int32_t replaced = -1;
  assert(zeno_stage0_hash_map_insert(map, &key, &value, nullptr, &replaced) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(replaced == 0);
}

uint64_t lookupMap(const zeno_stage0_hash_map *map, uint64_t key) {
  const void *value = nullptr;
  int32_t found = -1;
  assert(zeno_stage0_hash_map_lookup(map, &key, &value, &found) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(found == 1 && value != nullptr);
  assert(reinterpret_cast<uintptr_t>(value) % map->value_alignment == 0);
  return *static_cast<const uint64_t *>(value);
}

void testHashMapBehavior() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_stage0_hash_map map{};
  assert(zeno_stage0_hash_map_init(&map, sizeof(uint64_t), 64,
                                   sizeof(uint64_t), 32, constantHash,
                                   byteEqual, nullptr, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(zeno_stage0_hash_map_reserve(&map, 6) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(map.capacity == 8);
  assert(reinterpret_cast<uintptr_t>(map.keys) % 64 == 0);
  assert(reinterpret_cast<uintptr_t>(map.values) % 32 == 0);
  for (uint64_t key = 0; key < 6; ++key) {
    insertMap(&map, key, 100 + key);
  }
  for (uint64_t key = 0; key < 6; ++key) {
    assert(lookupMap(&map, key) == 100 + key);
  }

  uint64_t key = 2;
  uint64_t replacement = 222;
  uint64_t old_value = 0;
  int32_t replaced = 0;
  assert(zeno_stage0_hash_map_insert(&map, &key, &replacement, &old_value,
                                     &replaced) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(replaced == 1 && old_value == 102 && lookupMap(&map, key) == 222);

  uint64_t removed_key = 0;
  uint64_t removed_value = 0;
  int32_t removed = 0;
  key = 1;
  assert(zeno_stage0_hash_map_remove(&map, &key, &removed_key, &removed_value,
                                     &removed) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(removed == 1 && removed_key == 1 && removed_value == 101);
  assert(map.length == 5 && map.tombstones == 1);
  insertMap(&map, 9, 109);
  assert(map.length == 6 && map.tombstones == 0);

  const void *aliased_value = nullptr;
  int32_t found = 0;
  key = 0;
  assert(zeno_stage0_hash_map_lookup(&map, &key, &aliased_value, &found) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(found == 1);
  uint8_t *stable_allocation = map.allocation;
  const size_t stable_live = tracking.live_allocations;
  tracking.fail_at_call = tracking.allocation_calls;
  key = 20;
  replaced = -1;
  assert(zeno_stage0_hash_map_insert(&map, &key, aliased_value, nullptr,
                                     &replaced) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assert(map.allocation == stable_allocation && map.length == 6);

  tracking.fail_at_call = tracking.allocation_calls + 1;
  assert(zeno_stage0_hash_map_insert(&map, &key, aliased_value, nullptr,
                                     &replaced) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assert(map.allocation == stable_allocation && map.length == 6);
  assert(tracking.live_allocations == stable_live);

  tracking.fail_at_call = kNeverFail;
  assert(zeno_stage0_hash_map_insert(&map, &key, aliased_value, nullptr,
                                     &replaced) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(map.capacity == 16 && lookupMap(&map, 20) == 100);
  const size_t length_before_invalid_alias = map.length;
  key = 21;
  assert(zeno_stage0_hash_map_insert(
             &map, &key, map.allocation + map.allocation_size, nullptr,
             &replaced) == ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(map.length == length_before_invalid_alias);

  zeno_stage0_hash_map clone{};
  assert(zeno_stage0_hash_map_clone_bytes(&map, &clone, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(clone.allocation != map.allocation);
  assert(clone.length == map.length && clone.tombstones == 0);
  assert(lookupMap(&clone, 20) == 100);
  key = 20;
  assert(zeno_stage0_hash_map_remove(&clone, &key, nullptr, nullptr,
                                     &removed) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(removed == 1 && lookupMap(&map, 20) == 100);

  zeno_stage0_hash_map failed_clone{};
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_stage0_hash_map_clone_bytes(&map, &failed_clone, &allocator) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assertZeroed(&failed_clone, sizeof(failed_clone));
  tracking.fail_at_call = kNeverFail;

  assert(zeno_stage0_hash_map_lookup(&map, &key, nullptr, nullptr) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(zeno_stage0_hash_map_insert(&map, &key, &replacement, nullptr,
                                     nullptr) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  stable_allocation = map.allocation;
  assert(zeno_stage0_hash_map_reserve(
             &map, std::numeric_limits<size_t>::max()) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);
  assert(map.allocation == stable_allocation);

  zeno_stage0_hash_map overflow{};
  assert(zeno_stage0_hash_map_init(&overflow,
                                   std::numeric_limits<size_t>::max(), 1, 0,
                                   1, constantHash, byteEqual, nullptr,
                                   &allocator) == ZENO_STAGE0_COLLECTION_OK);
  assert(zeno_stage0_hash_map_reserve(&overflow, 1) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);

  zeno_stage0_hash_map_drop(&overflow);
  zeno_stage0_hash_map_drop(&clone);
  zeno_stage0_hash_map_drop(&map);
  zeno_stage0_hash_map_drop(&map);
  assert(tracking.live_allocations == 0);
}

void testHashMapTombstoneReserve() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_stage0_hash_map map{};
  assert(zeno_stage0_hash_map_init(&map, 8, 8, 8, 8, constantHash, byteEqual,
                                   nullptr, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  for (uint64_t key = 0; key < 6; ++key) {
    insertMap(&map, key, key + 1);
  }
  for (uint64_t key = 0; key < 2; ++key) {
    int32_t removed = 0;
    assert(zeno_stage0_hash_map_remove(&map, &key, nullptr, nullptr,
                                       &removed) ==
           ZENO_STAGE0_COLLECTION_OK);
    assert(removed == 1);
  }
  assert(map.length == 4 && map.tombstones == 2 && map.capacity == 8);
  assert(zeno_stage0_hash_map_try_reserve(&map, 2) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(map.capacity == 8 && map.tombstones == 0);
  const size_t allocation_calls = tracking.allocation_calls;
  tracking.fail_at_call = allocation_calls;
  insertMap(&map, 10, 10);
  insertMap(&map, 11, 11);
  assert(tracking.allocation_calls == allocation_calls);
  zeno_stage0_hash_map_drop(&map);
  assert(tracking.live_allocations == 0);
}

void insertSet(zeno_stage0_hash_set *set, uint64_t key) {
  int32_t inserted = -1;
  assert(zeno_stage0_hash_set_insert(set, &key, &inserted) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(inserted == 1);
}

void testHashSet() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_stage0_hash_set set{};
  assert(zeno_stage0_hash_set_init(&set, 8, 64, constantHash, byteEqual,
                                   nullptr, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  for (uint64_t key = 10; key < 16; ++key) {
    insertSet(&set, key);
  }
  int32_t inserted = -1;
  uint64_t duplicate = 12;
  assert(zeno_stage0_hash_set_insert(&set, &duplicate, &inserted) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(inserted == 0 && set.length == 6);

  const void *stored_key = nullptr;
  int32_t found = 0;
  assert(zeno_stage0_hash_set_lookup(&set, &duplicate, &stored_key, &found) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(found == 1 && *static_cast<const uint64_t *>(stored_key) == 12);
  assert(reinterpret_cast<uintptr_t>(stored_key) % 64 == 0);

  uint64_t zero = 0;
  uint8_t *stable_allocation = set.allocation;
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_stage0_hash_set_insert(&set, &zero, &inserted) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assert(set.allocation == stable_allocation && set.length == 6);
  tracking.fail_at_call = kNeverFail;

  // Hashes are zero, so these aliased bytes form a new key and force growth.
  const void *aliased_key = set.hashes;
  assert(zeno_stage0_hash_set_insert(&set, aliased_key, &inserted) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(inserted == 1 && set.capacity == 16);
  assert(zeno_stage0_hash_set_lookup(&set, &zero, nullptr, &found) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(found == 1);
  assert(zeno_stage0_hash_set_insert(
             &set, set.allocation + set.allocation_size, &inserted) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assert(set.length == 7);

  uint64_t removed_key = 99;
  uint64_t key = 13;
  int32_t removed = 0;
  assert(zeno_stage0_hash_set_remove(&set, &key, &removed_key, &removed) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(removed == 1 && removed_key == 13 && set.tombstones == 1);

  assert(zeno_stage0_hash_set_try_reserve(&set, 6) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(set.capacity == 16 && set.tombstones == 0);
  const size_t calls_after_reserve = tracking.allocation_calls;
  tracking.fail_at_call = calls_after_reserve;
  for (uint64_t new_key = 20; new_key < 26; ++new_key) {
    insertSet(&set, new_key);
  }
  assert(tracking.allocation_calls == calls_after_reserve);
  tracking.fail_at_call = kNeverFail;

  zeno_stage0_hash_set clone{};
  assert(zeno_stage0_hash_set_clone_bytes(&set, &clone, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(clone.length == set.length && clone.tombstones == 0);
  assert(zeno_stage0_hash_set_lookup(&clone, &zero, nullptr, &found) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(found == 1);
  stable_allocation = set.allocation;
  assert(zeno_stage0_hash_set_reserve(
             &set, std::numeric_limits<size_t>::max()) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);
  assert(set.allocation == stable_allocation);

  zeno_stage0_hash_set overflow{};
  assert(zeno_stage0_hash_set_init(&overflow,
                                   std::numeric_limits<size_t>::max(), 1,
                                   constantHash, byteEqual, nullptr,
                                   &allocator) == ZENO_STAGE0_COLLECTION_OK);
  assert(zeno_stage0_hash_set_reserve(&overflow, 1) ==
         ZENO_STAGE0_COLLECTION_OVERFLOW);

  zeno_stage0_hash_set_drop(&overflow);
  zeno_stage0_hash_set_drop(&clone);
  zeno_stage0_hash_set_drop(&set);
  zeno_stage0_hash_set_drop(&set);
  assert(tracking.live_allocations == 0);
}

void testZeroSizedTables() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  zeno_stage0_hash_map map{};
  assert(zeno_stage0_hash_map_init(&map, 0, 1, 0, 1, constantHash, byteEqual,
                                   nullptr, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  int32_t replaced = -1;
  assert(zeno_stage0_hash_map_insert(&map, nullptr, nullptr, nullptr,
                                     &replaced) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(replaced == 0);
  assert(zeno_stage0_hash_map_insert(&map, nullptr, nullptr, nullptr,
                                     &replaced) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(replaced == 1 && map.length == 1);

  zeno_stage0_hash_set set{};
  assert(zeno_stage0_hash_set_init(&set, 0, 1, constantHash, byteEqual,
                                   nullptr, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  int32_t inserted = -1;
  assert(zeno_stage0_hash_set_insert(&set, nullptr, &inserted) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(inserted == 1);
  assert(zeno_stage0_hash_set_insert(&set, nullptr, &inserted) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(inserted == 0 && set.length == 1);

  zeno_stage0_hash_set_drop(&set);
  zeno_stage0_hash_map_drop(&map);
  assert(tracking.live_allocations == 0);
}

void testBox() {
  TrackingAllocator tracking{};
  const auto allocator = allocatorFor(&tracking);
  struct Payload {
    uint64_t first;
    uint64_t second;
  } value{11, 22};

  zeno_stage0_box box{};
  assert(zeno_stage0_box_init_copy(&box, &value, sizeof(value), 128,
                                   &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(reinterpret_cast<uintptr_t>(box.data) % 128 == 0);
  assert(std::memcmp(box.data, &value, sizeof(value)) == 0);

  zeno_stage0_box clone{};
  assert(zeno_stage0_box_clone_bytes(&box, &clone, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(clone.data != box.data);
  assert(std::memcmp(clone.data, box.data, sizeof(value)) == 0);

  zeno_stage0_box failed{};
  tracking.fail_at_call = tracking.allocation_calls;
  assert(zeno_stage0_box_clone_bytes(&box, &failed, &allocator) ==
         ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY);
  assertZeroed(&failed, sizeof(failed));
  tracking.fail_at_call = kNeverFail;

  zeno_stage0_box empty{};
  assert(zeno_stage0_box_init_copy(&empty, nullptr, 0, 16, &allocator) ==
         ZENO_STAGE0_COLLECTION_OK);
  assert(empty.data == nullptr && empty.size == 0);

  zeno_stage0_box_drop(&empty);
  zeno_stage0_box_drop(&clone);
  zeno_stage0_box_drop(&box);
  zeno_stage0_box_drop(&box);
  assert(tracking.live_allocations == 0);

  TrackingAllocator misaligned{};
  auto bad_allocator = allocatorFor(&misaligned);
  misaligned.misalign_next = true;
  assert(zeno_stage0_box_init_copy(&box, &value, sizeof(value), 64,
                                   &bad_allocator) ==
         ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT);
  assertZeroed(&box, sizeof(box));
  assert(misaligned.live_allocations == 0);
}

} // namespace

int main() {
  testAllocatorContractAndInvalidArguments();
  testDefaultEntryPoints();
  testVector();
  testStringBuffer();
  testHashMapBehavior();
  testHashMapTombstoneReserve();
  testHashSet();
  testZeroSizedTables();
  testBox();
  std::puts("stage0 collections smoke test passed");
  return 0;
}
