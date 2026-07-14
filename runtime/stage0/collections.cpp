#include "collections.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {

constexpr uint8_t kEmpty = 0;
constexpr uint8_t kOccupied = 1;
constexpr uint8_t kTombstone = 2;
constexpr size_t kMinimumCapacity = 8;

bool isPowerOfTwo(size_t value) noexcept {
  return value != 0 && (value & (value - 1)) == 0;
}

bool checkedAdd(size_t left, size_t right, size_t *out) noexcept {
  if (left > std::numeric_limits<size_t>::max() - right) {
    return false;
  }
  *out = left + right;
  return true;
}

bool checkedMultiply(size_t left, size_t right, size_t *out) noexcept {
  if (left != 0 && right > std::numeric_limits<size_t>::max() / left) {
    return false;
  }
  *out = left * right;
  return true;
}

bool checkedAlignUp(size_t value, size_t alignment, size_t *out) noexcept {
  const size_t mask = alignment - 1;
  size_t with_mask = 0;
  if (!checkedAdd(value, mask, &with_mask)) {
    return false;
  }
  *out = with_mask & ~mask;
  return true;
}

bool allocatorIsValid(
    const zeno_stage0_collection_allocator &allocator) noexcept {
  return allocator.allocate != nullptr && allocator.deallocate != nullptr;
}

bool pointerIsAligned(const void *pointer, size_t alignment) noexcept {
  return pointer != nullptr &&
         reinterpret_cast<uintptr_t>(pointer) % alignment == 0;
}

void *defaultAllocate(void *, size_t size, size_t alignment) noexcept {
  return zeno_stage0_allocator_allocate(size, alignment);
}

void defaultDeallocate(void *,
                       void *pointer,
                       size_t size,
                       size_t alignment) noexcept {
  zeno_stage0_allocator_deallocate(pointer, size, alignment);
}

void copyBytes(void *destination, const void *source, size_t size) noexcept {
  if (size != 0) {
    std::memmove(destination, source, size);
  }
}

size_t geometricCapacity(size_t current, size_t minimum) noexcept {
  size_t candidate = current < kMinimumCapacity ? kMinimumCapacity : current;
  while (candidate < minimum) {
    const size_t increment = std::max(candidate / 2, size_t{1});
    if (candidate > std::numeric_limits<size_t>::max() - increment) {
      return minimum;
    }
    candidate += increment;
  }
  return candidate;
}

bool pointsIntoAllocation(const void *pointer,
                          const uint8_t *allocation,
                          size_t allocation_size,
                          size_t byte_count,
                          size_t *out_offset) noexcept {
  if (pointer == nullptr || allocation == nullptr || byte_count > allocation_size) {
    return false;
  }
  const uintptr_t pointer_address = reinterpret_cast<uintptr_t>(pointer);
  const uintptr_t allocation_address = reinterpret_cast<uintptr_t>(allocation);
  if (pointer_address < allocation_address) {
    return false;
  }
  const uintptr_t difference = pointer_address - allocation_address;
  if (difference > allocation_size - byte_count) {
    return false;
  }
  *out_offset = static_cast<size_t>(difference);
  return true;
}

bool vectorIsValid(const zeno_stage0_vector *vector) noexcept {
  if (vector == nullptr || !allocatorIsValid(vector->allocator) ||
      !isPowerOfTwo(vector->element_alignment) ||
      vector->length > vector->capacity) {
    return false;
  }
  if (vector->element_size == 0) {
    return vector->data == nullptr && vector->allocation_size == 0;
  }
  if (vector->capacity == 0) {
    return vector->data == nullptr && vector->allocation_size == 0;
  }
  size_t expected_size = 0;
  return checkedMultiply(vector->capacity, vector->element_size,
                         &expected_size) &&
         vector->allocation_size == expected_size &&
         pointerIsAligned(vector->data, vector->element_alignment);
}

int32_t reserveVector(zeno_stage0_vector *vector,
                      size_t minimum_capacity) noexcept {
  if (!vectorIsValid(vector)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  if (minimum_capacity <= vector->capacity) {
    return ZENO_STAGE0_COLLECTION_OK;
  }

  const size_t new_capacity =
      geometricCapacity(vector->capacity, minimum_capacity);
  if (vector->element_size == 0) {
    vector->capacity = new_capacity;
    return ZENO_STAGE0_COLLECTION_OK;
  }

  size_t new_size = 0;
  if (!checkedMultiply(new_capacity, vector->element_size, &new_size)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  void *replacement = vector->allocator.allocate(
      vector->allocator.context, new_size, vector->element_alignment);
  if (replacement == nullptr) {
    return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
  }
  if (!pointerIsAligned(replacement, vector->element_alignment)) {
    vector->allocator.deallocate(vector->allocator.context, replacement,
                                 new_size, vector->element_alignment);
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }

  size_t used_size = 0;
  (void)checkedMultiply(vector->length, vector->element_size, &used_size);
  copyBytes(replacement, vector->data, used_size);
  if (vector->data != nullptr) {
    vector->allocator.deallocate(vector->allocator.context, vector->data,
                                 vector->allocation_size,
                                 vector->element_alignment);
  }
  vector->data = static_cast<uint8_t *>(replacement);
  vector->capacity = new_capacity;
  vector->allocation_size = new_size;
  return ZENO_STAGE0_COLLECTION_OK;
}

bool stringIsValid(const zeno_stage0_string_buffer *string) noexcept {
  if (string == nullptr || !allocatorIsValid(string->allocator) ||
      string->length > string->capacity ||
      string->allocation_size != string->capacity) {
    return false;
  }
  return string->capacity == 0 ? string->data == nullptr
                               : string->data != nullptr;
}

int32_t reserveString(zeno_stage0_string_buffer *string,
                      size_t minimum_capacity) noexcept {
  if (!stringIsValid(string)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  if (minimum_capacity <= string->capacity) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  const size_t new_capacity =
      geometricCapacity(string->capacity, minimum_capacity);
  void *replacement = string->allocator.allocate(
      string->allocator.context, new_capacity, alignof(uint8_t));
  if (replacement == nullptr) {
    return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
  }
  copyBytes(replacement, string->data, string->length);
  if (string->data != nullptr) {
    string->allocator.deallocate(string->allocator.context, string->data,
                                 string->allocation_size, alignof(uint8_t));
  }
  string->data = static_cast<uint8_t *>(replacement);
  string->capacity = new_capacity;
  string->allocation_size = new_capacity;
  return ZENO_STAGE0_COLLECTION_OK;
}

struct TableLayout {
  size_t hashes_offset;
  size_t keys_offset;
  size_t values_offset;
  size_t key_stride;
  size_t value_stride;
  size_t total_size;
  size_t alignment;
};

bool calculateTableLayout(size_t capacity,
                          size_t key_size,
                          size_t key_alignment,
                          size_t value_size,
                          size_t value_alignment,
                          TableLayout *out) noexcept {
  size_t cursor = capacity;
  if (!checkedAlignUp(cursor, alignof(uint64_t), &out->hashes_offset)) {
    return false;
  }
  size_t hashes_size = 0;
  if (!checkedMultiply(capacity, sizeof(uint64_t), &hashes_size) ||
      !checkedAdd(out->hashes_offset, hashes_size, &cursor) ||
      !checkedAlignUp(cursor, key_alignment, &out->keys_offset) ||
      !checkedAlignUp(key_size, key_alignment, &out->key_stride)) {
    return false;
  }
  size_t keys_size = 0;
  if (!checkedMultiply(capacity, out->key_stride, &keys_size) ||
      !checkedAdd(out->keys_offset, keys_size, &cursor) ||
      !checkedAlignUp(cursor, value_alignment, &out->values_offset) ||
      !checkedAlignUp(value_size, value_alignment, &out->value_stride)) {
    return false;
  }
  size_t values_size = 0;
  if (!checkedMultiply(capacity, out->value_stride, &values_size) ||
      !checkedAdd(out->values_offset, values_size, &out->total_size)) {
    return false;
  }
  out->alignment =
      std::max({alignof(uint64_t), key_alignment, value_alignment});
  return true;
}

size_t tableLoadLimit(size_t capacity) noexcept {
  return capacity - capacity / 4;
}

bool capacityForEntries(size_t entries, size_t *out_capacity) noexcept {
  if (entries == 0) {
    *out_capacity = 0;
    return true;
  }
  size_t capacity = kMinimumCapacity;
  while (tableLoadLimit(capacity) < entries) {
    if (capacity > std::numeric_limits<size_t>::max() / 2) {
      return false;
    }
    capacity *= 2;
  }
  *out_capacity = capacity;
  return true;
}

uint64_t mixHash(uint64_t value) noexcept {
  value ^= value >> 30;
  value *= UINT64_C(0xbf58476d1ce4e5b9);
  value ^= value >> 27;
  value *= UINT64_C(0x94d049bb133111eb);
  return value ^ (value >> 31);
}

template <typename Table>
uint8_t *keyAt(Table *table, size_t index) noexcept {
  size_t stride = 0;
  (void)checkedAlignUp(table->key_size, table->key_alignment, &stride);
  return table->keys + index * stride;
}

template <typename Table>
const uint8_t *keyAt(const Table *table, size_t index) noexcept {
  size_t stride = 0;
  (void)checkedAlignUp(table->key_size, table->key_alignment, &stride);
  return table->keys + index * stride;
}

uint8_t *valueAt(zeno_stage0_hash_map *map, size_t index) noexcept {
  size_t stride = 0;
  (void)checkedAlignUp(map->value_size, map->value_alignment, &stride);
  return map->values + index * stride;
}

const uint8_t *valueAt(const zeno_stage0_hash_map *map,
                       size_t index) noexcept {
  size_t stride = 0;
  (void)checkedAlignUp(map->value_size, map->value_alignment, &stride);
  return map->values + index * stride;
}

struct ProbeResult {
  size_t index;
  bool found;
};

template <typename Table>
ProbeResult probe(const Table *table,
                  const void *key,
                  uint64_t hash) noexcept {
  const size_t mask = table->capacity - 1;
  size_t index = static_cast<size_t>(mixHash(hash)) & mask;
  size_t first_tombstone = table->capacity;
  for (size_t visited = 0; visited < table->capacity; ++visited) {
    const uint8_t state = table->states[index];
    if (state == kEmpty) {
      return ProbeResult{first_tombstone == table->capacity ? index
                                                            : first_tombstone,
                         false};
    }
    if (state == kTombstone) {
      if (first_tombstone == table->capacity) {
        first_tombstone = index;
      }
    } else if (table->hashes[index] == hash &&
               table->equal(table->hash_context, keyAt(table, index), key,
                            table->key_size) != 0) {
      return ProbeResult{index, true};
    }
    index = (index + 1) & mask;
  }
  return ProbeResult{first_tombstone, false};
}

bool mapIsValid(const zeno_stage0_hash_map *map) noexcept {
  if (map == nullptr || !allocatorIsValid(map->allocator) ||
      !isPowerOfTwo(map->key_alignment) ||
      !isPowerOfTwo(map->value_alignment) || map->hash == nullptr ||
      map->equal == nullptr || map->length > map->capacity ||
      map->tombstones > map->capacity - map->length) {
    return false;
  }
  if (map->capacity == 0) {
    return map->allocation == nullptr && map->states == nullptr &&
           map->hashes == nullptr && map->keys == nullptr &&
           map->values == nullptr && map->allocation_size == 0 &&
           map->allocation_alignment == 0;
  }
  TableLayout layout{};
  return map->capacity >= kMinimumCapacity &&
         isPowerOfTwo(map->capacity) &&
         calculateTableLayout(map->capacity, map->key_size,
                              map->key_alignment, map->value_size,
                              map->value_alignment, &layout) &&
         map->allocation_size == layout.total_size &&
         map->allocation_alignment == layout.alignment &&
         pointerIsAligned(map->allocation, layout.alignment) &&
         map->states == map->allocation &&
         map->hashes == reinterpret_cast<const uint64_t *>(
                            map->allocation + layout.hashes_offset) &&
         map->keys == map->allocation + layout.keys_offset &&
         map->values == map->allocation + layout.values_offset;
}

bool setIsValid(const zeno_stage0_hash_set *set) noexcept {
  if (set == nullptr || !allocatorIsValid(set->allocator) ||
      !isPowerOfTwo(set->key_alignment) || set->hash == nullptr ||
      set->equal == nullptr || set->length > set->capacity ||
      set->tombstones > set->capacity - set->length) {
    return false;
  }
  if (set->capacity == 0) {
    return set->allocation == nullptr && set->states == nullptr &&
           set->hashes == nullptr && set->keys == nullptr &&
           set->allocation_size == 0 && set->allocation_alignment == 0;
  }
  TableLayout layout{};
  return set->capacity >= kMinimumCapacity &&
         isPowerOfTwo(set->capacity) &&
         calculateTableLayout(set->capacity, set->key_size,
                              set->key_alignment, 0, 1, &layout) &&
         set->allocation_size == layout.total_size &&
         set->allocation_alignment == layout.alignment &&
         pointerIsAligned(set->allocation, layout.alignment) &&
         set->states == set->allocation &&
         set->hashes == reinterpret_cast<const uint64_t *>(
                            set->allocation + layout.hashes_offset) &&
         set->keys == set->allocation + layout.keys_offset;
}

int32_t allocateMapStorage(const zeno_stage0_hash_map *model,
                           size_t capacity,
                           zeno_stage0_hash_map *out) noexcept {
  TableLayout layout{};
  if (!calculateTableLayout(capacity, model->key_size, model->key_alignment,
                            model->value_size, model->value_alignment,
                            &layout)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  void *allocation = model->allocator.allocate(
      model->allocator.context, layout.total_size, layout.alignment);
  if (allocation == nullptr) {
    return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
  }
  if (!pointerIsAligned(allocation, layout.alignment)) {
    model->allocator.deallocate(model->allocator.context, allocation,
                                layout.total_size, layout.alignment);
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out = *model;
  out->allocation = static_cast<uint8_t *>(allocation);
  out->states = out->allocation;
  out->hashes = reinterpret_cast<uint64_t *>(out->allocation +
                                             layout.hashes_offset);
  out->keys = out->allocation + layout.keys_offset;
  out->values = out->allocation + layout.values_offset;
  out->length = 0;
  out->tombstones = 0;
  out->capacity = capacity;
  out->allocation_size = layout.total_size;
  out->allocation_alignment = layout.alignment;
  std::memset(out->states, kEmpty, capacity);
  return ZENO_STAGE0_COLLECTION_OK;
}

int32_t allocateSetStorage(const zeno_stage0_hash_set *model,
                           size_t capacity,
                           zeno_stage0_hash_set *out) noexcept {
  TableLayout layout{};
  if (!calculateTableLayout(capacity, model->key_size, model->key_alignment, 0,
                            1, &layout)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  void *allocation = model->allocator.allocate(
      model->allocator.context, layout.total_size, layout.alignment);
  if (allocation == nullptr) {
    return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
  }
  if (!pointerIsAligned(allocation, layout.alignment)) {
    model->allocator.deallocate(model->allocator.context, allocation,
                                layout.total_size, layout.alignment);
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out = *model;
  out->allocation = static_cast<uint8_t *>(allocation);
  out->states = out->allocation;
  out->hashes = reinterpret_cast<uint64_t *>(out->allocation +
                                             layout.hashes_offset);
  out->keys = out->allocation + layout.keys_offset;
  out->length = 0;
  out->tombstones = 0;
  out->capacity = capacity;
  out->allocation_size = layout.total_size;
  out->allocation_alignment = layout.alignment;
  std::memset(out->states, kEmpty, capacity);
  return ZENO_STAGE0_COLLECTION_OK;
}

void rawMapInsert(zeno_stage0_hash_map *map,
                  const void *key,
                  const void *value,
                  uint64_t hash) noexcept {
  const ProbeResult position = probe(map, key, hash);
  const bool reused_tombstone = map->states[position.index] == kTombstone;
  map->states[position.index] = kOccupied;
  map->hashes[position.index] = hash;
  copyBytes(keyAt(map, position.index), key, map->key_size);
  copyBytes(valueAt(map, position.index), value, map->value_size);
  ++map->length;
  if (reused_tombstone) {
    --map->tombstones;
  }
}

void rawSetInsert(zeno_stage0_hash_set *set,
                  const void *key,
                  uint64_t hash) noexcept {
  const ProbeResult position = probe(set, key, hash);
  const bool reused_tombstone = set->states[position.index] == kTombstone;
  set->states[position.index] = kOccupied;
  set->hashes[position.index] = hash;
  copyBytes(keyAt(set, position.index), key, set->key_size);
  ++set->length;
  if (reused_tombstone) {
    --set->tombstones;
  }
}

int32_t rehashMap(zeno_stage0_hash_map *map, size_t capacity) noexcept {
  zeno_stage0_hash_map replacement{};
  const int32_t status = allocateMapStorage(map, capacity, &replacement);
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    return status;
  }
  for (size_t index = 0; index < map->capacity; ++index) {
    if (map->states[index] == kOccupied) {
      rawMapInsert(&replacement, keyAt(map, index),
                   valueAt(map, index),
                   map->hashes[index]);
    }
  }
  if (map->allocation != nullptr) {
    map->allocator.deallocate(map->allocator.context, map->allocation,
                              map->allocation_size,
                              map->allocation_alignment);
  }
  *map = replacement;
  return ZENO_STAGE0_COLLECTION_OK;
}

int32_t rehashSet(zeno_stage0_hash_set *set, size_t capacity) noexcept {
  zeno_stage0_hash_set replacement{};
  const int32_t status = allocateSetStorage(set, capacity, &replacement);
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    return status;
  }
  for (size_t index = 0; index < set->capacity; ++index) {
    if (set->states[index] == kOccupied) {
      rawSetInsert(&replacement, keyAt(set, index), set->hashes[index]);
    }
  }
  if (set->allocation != nullptr) {
    set->allocator.deallocate(set->allocator.context, set->allocation,
                              set->allocation_size,
                              set->allocation_alignment);
  }
  *set = replacement;
  return ZENO_STAGE0_COLLECTION_OK;
}

int32_t ensureMapInsertCapacity(zeno_stage0_hash_map *map) noexcept {
  size_t desired = 0;
  if (!checkedAdd(map->length, 1, &desired)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  if (map->capacity == 0 || desired > tableLoadLimit(map->capacity)) {
    size_t capacity = 0;
    if (!capacityForEntries(desired, &capacity)) {
      return ZENO_STAGE0_COLLECTION_OVERFLOW;
    }
    return rehashMap(map, capacity);
  }
  size_t occupied_or_dead = 0;
  (void)checkedAdd(map->length, map->tombstones, &occupied_or_dead);
  if (occupied_or_dead >= tableLoadLimit(map->capacity)) {
    return rehashMap(map, map->capacity);
  }
  return ZENO_STAGE0_COLLECTION_OK;
}

int32_t ensureSetInsertCapacity(zeno_stage0_hash_set *set) noexcept {
  size_t desired = 0;
  if (!checkedAdd(set->length, 1, &desired)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  if (set->capacity == 0 || desired > tableLoadLimit(set->capacity)) {
    size_t capacity = 0;
    if (!capacityForEntries(desired, &capacity)) {
      return ZENO_STAGE0_COLLECTION_OVERFLOW;
    }
    return rehashSet(set, capacity);
  }
  size_t occupied_or_dead = 0;
  (void)checkedAdd(set->length, set->tombstones, &occupied_or_dead);
  if (occupied_or_dead >= tableLoadLimit(set->capacity)) {
    return rehashSet(set, set->capacity);
  }
  return ZENO_STAGE0_COLLECTION_OK;
}

bool argumentAliasesAllocation(const void *argument,
                               size_t size,
                               const uint8_t *allocation,
                               size_t allocation_size) noexcept {
  size_t ignored = 0;
  return size != 0 && pointsIntoAllocation(argument, allocation,
                                            allocation_size, size, &ignored);
}

bool pointerStartsInAllocation(const void *pointer,
                               const uint8_t *allocation,
                               size_t allocation_size) noexcept {
  size_t offset = 0;
  return pointsIntoAllocation(pointer, allocation, allocation_size, 0,
                              &offset);
}

bool boxIsValid(const zeno_stage0_box *box) noexcept {
  if (box == nullptr || !allocatorIsValid(box->allocator) ||
      !isPowerOfTwo(box->alignment)) {
    return false;
  }
  return box->size == 0
             ? box->data == nullptr
             : pointerIsAligned(box->data, box->alignment);
}

} // namespace

extern "C" void zeno_stage0_collection_allocator_default(
    zeno_stage0_collection_allocator *out_allocator) noexcept {
  if (out_allocator != nullptr) {
    *out_allocator = zeno_stage0_collection_allocator{
        nullptr, defaultAllocate, defaultDeallocate};
  }
}

extern "C" int32_t zeno_stage0_vector_init(
    zeno_stage0_vector *out_vector,
    size_t element_size,
    size_t element_alignment,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (out_vector == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_vector = zeno_stage0_vector{};
  if (allocator == nullptr || !allocatorIsValid(*allocator) ||
      !isPowerOfTwo(element_alignment)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  out_vector->element_size = element_size;
  out_vector->element_alignment = element_alignment;
  out_vector->allocator = *allocator;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_vector_init_default(
    zeno_stage0_vector *out_vector,
    size_t element_size,
    size_t element_alignment) noexcept {
  zeno_stage0_collection_allocator allocator{};
  zeno_stage0_collection_allocator_default(&allocator);
  return zeno_stage0_vector_init(out_vector, element_size, element_alignment,
                                 &allocator);
}

extern "C" int32_t zeno_stage0_vector_reserve(
    zeno_stage0_vector *vector, size_t minimum_capacity) noexcept {
  return reserveVector(vector, minimum_capacity);
}

extern "C" int32_t zeno_stage0_vector_try_reserve(
    zeno_stage0_vector *vector, size_t additional) noexcept {
  if (!vectorIsValid(vector)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  size_t minimum = 0;
  if (!checkedAdd(vector->length, additional, &minimum)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  return reserveVector(vector, minimum);
}

extern "C" int32_t zeno_stage0_vector_push(
    zeno_stage0_vector *vector, const void *element) noexcept {
  if (!vectorIsValid(vector) ||
      (vector->element_size != 0 && element == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  size_t new_length = 0;
  if (!checkedAdd(vector->length, 1, &new_length)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  if (vector->element_size == 0) {
    const int32_t status = reserveVector(vector, new_length);
    if (status == ZENO_STAGE0_COLLECTION_OK) {
      vector->length = new_length;
    }
    return status;
  }
  size_t used_size = 0;
  (void)checkedMultiply(vector->length, vector->element_size, &used_size);
  size_t alias_offset = 0;
  const bool aliases = pointsIntoAllocation(
      element, vector->data, used_size, vector->element_size,
      &alias_offset);
  if (!aliases && pointerStartsInAllocation(
                      element, vector->data, vector->allocation_size)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  const int32_t status = reserveVector(vector, new_length);
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    return status;
  }
  const void *source = aliases ? vector->data + alias_offset : element;
  copyBytes(vector->data + vector->length * vector->element_size, source,
            vector->element_size);
  vector->length = new_length;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_vector_clone_bytes(
    const zeno_stage0_vector *source,
    zeno_stage0_vector *out_clone,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (!vectorIsValid(source) || out_clone == nullptr || out_clone == source ||
      allocator == nullptr || !allocatorIsValid(*allocator)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  zeno_stage0_vector clone{};
  int32_t status = zeno_stage0_vector_init(
      &clone, source->element_size, source->element_alignment, allocator);
  if (status == ZENO_STAGE0_COLLECTION_OK) {
    status = reserveVector(&clone, source->length);
  }
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    zeno_stage0_vector_drop(&clone);
    *out_clone = zeno_stage0_vector{};
    return status;
  }
  size_t byte_count = 0;
  (void)checkedMultiply(source->length, source->element_size, &byte_count);
  copyBytes(clone.data, source->data, byte_count);
  clone.length = source->length;
  *out_clone = clone;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" void zeno_stage0_vector_drop(zeno_stage0_vector *vector) noexcept {
  if (vector == nullptr) {
    return;
  }
  if (vector->data != nullptr && allocatorIsValid(vector->allocator)) {
    vector->allocator.deallocate(vector->allocator.context, vector->data,
                                 vector->allocation_size,
                                 vector->element_alignment);
  }
  *vector = zeno_stage0_vector{};
}

extern "C" int32_t zeno_stage0_string_buffer_init(
    zeno_stage0_string_buffer *out_string,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (out_string == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_string = zeno_stage0_string_buffer{};
  if (allocator == nullptr || !allocatorIsValid(*allocator)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  out_string->allocator = *allocator;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_string_buffer_init_default(
    zeno_stage0_string_buffer *out_string) noexcept {
  zeno_stage0_collection_allocator allocator{};
  zeno_stage0_collection_allocator_default(&allocator);
  return zeno_stage0_string_buffer_init(out_string, &allocator);
}

extern "C" int32_t zeno_stage0_string_buffer_reserve(
    zeno_stage0_string_buffer *string, size_t minimum_capacity) noexcept {
  return reserveString(string, minimum_capacity);
}

extern "C" int32_t zeno_stage0_string_buffer_try_reserve(
    zeno_stage0_string_buffer *string, size_t additional) noexcept {
  if (!stringIsValid(string)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  size_t minimum = 0;
  if (!checkedAdd(string->length, additional, &minimum)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  return reserveString(string, minimum);
}

extern "C" int32_t zeno_stage0_string_buffer_push(
    zeno_stage0_string_buffer *string,
    const uint8_t *bytes,
    size_t length) noexcept {
  if (!stringIsValid(string) || (length != 0 && bytes == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  size_t new_length = 0;
  if (!checkedAdd(string->length, length, &new_length)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  if (length == 0) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  size_t alias_offset = 0;
  const bool aliases = pointsIntoAllocation(bytes, string->data,
                                             string->length, length,
                                             &alias_offset);
  if (!aliases && pointerStartsInAllocation(
                      bytes, string->data, string->allocation_size)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  const int32_t status = reserveString(string, new_length);
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    return status;
  }
  const uint8_t *source = aliases ? string->data + alias_offset : bytes;
  copyBytes(string->data + string->length, source, length);
  string->length = new_length;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_string_buffer_clone_bytes(
    const zeno_stage0_string_buffer *source,
    zeno_stage0_string_buffer *out_clone,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (!stringIsValid(source) || out_clone == nullptr || out_clone == source ||
      allocator == nullptr || !allocatorIsValid(*allocator)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  zeno_stage0_string_buffer clone{};
  int32_t status = zeno_stage0_string_buffer_init(&clone, allocator);
  if (status == ZENO_STAGE0_COLLECTION_OK) {
    status = reserveString(&clone, source->length);
  }
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    zeno_stage0_string_buffer_drop(&clone);
    *out_clone = zeno_stage0_string_buffer{};
    return status;
  }
  copyBytes(clone.data, source->data, source->length);
  clone.length = source->length;
  *out_clone = clone;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" void zeno_stage0_string_buffer_drop(
    zeno_stage0_string_buffer *string) noexcept {
  if (string == nullptr) {
    return;
  }
  if (string->data != nullptr && allocatorIsValid(string->allocator)) {
    string->allocator.deallocate(string->allocator.context, string->data,
                                 string->allocation_size, alignof(uint8_t));
  }
  *string = zeno_stage0_string_buffer{};
}

extern "C" int32_t zeno_stage0_hash_map_init(
    zeno_stage0_hash_map *out_map,
    size_t key_size,
    size_t key_alignment,
    size_t value_size,
    size_t value_alignment,
    zeno_stage0_hash_fn hash,
    zeno_stage0_key_equal_fn equal,
    void *hash_context,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (out_map == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_map = zeno_stage0_hash_map{};
  if (allocator == nullptr || !allocatorIsValid(*allocator) ||
      !isPowerOfTwo(key_alignment) || !isPowerOfTwo(value_alignment) ||
      hash == nullptr || equal == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  out_map->key_size = key_size;
  out_map->key_alignment = key_alignment;
  out_map->value_size = value_size;
  out_map->value_alignment = value_alignment;
  out_map->hash_context = hash_context;
  out_map->hash = hash;
  out_map->equal = equal;
  out_map->allocator = *allocator;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_map_init_default(
    zeno_stage0_hash_map *out_map,
    size_t key_size,
    size_t key_alignment,
    size_t value_size,
    size_t value_alignment,
    zeno_stage0_hash_fn hash,
    zeno_stage0_key_equal_fn equal,
    void *hash_context) noexcept {
  zeno_stage0_collection_allocator allocator{};
  zeno_stage0_collection_allocator_default(&allocator);
  return zeno_stage0_hash_map_init(
      out_map, key_size, key_alignment, value_size, value_alignment, hash,
      equal, hash_context, &allocator);
}

extern "C" int32_t zeno_stage0_hash_map_reserve(
    zeno_stage0_hash_map *map, size_t minimum_entries) noexcept {
  if (!mapIsValid(map)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  if (map->capacity != 0 &&
      minimum_entries <= tableLoadLimit(map->capacity)) {
    if (minimum_entries > map->length &&
        map->tombstones > tableLoadLimit(map->capacity) - minimum_entries) {
      return rehashMap(map, map->capacity);
    }
    return ZENO_STAGE0_COLLECTION_OK;
  }
  size_t capacity = 0;
  if (!capacityForEntries(minimum_entries, &capacity)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  return capacity == 0 ? ZENO_STAGE0_COLLECTION_OK
                       : rehashMap(map, capacity);
}

extern "C" int32_t zeno_stage0_hash_map_try_reserve(
    zeno_stage0_hash_map *map, size_t additional) noexcept {
  if (!mapIsValid(map)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  size_t minimum = 0;
  if (!checkedAdd(map->length, additional, &minimum)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  return zeno_stage0_hash_map_reserve(map, minimum);
}

extern "C" int32_t zeno_stage0_hash_map_lookup(
    const zeno_stage0_hash_map *map,
    const void *key,
    const void **out_value,
    int32_t *out_found) noexcept {
  if (!mapIsValid(map) || out_found == nullptr ||
      (map->key_size != 0 && key == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_found = 0;
  if (out_value != nullptr) {
    *out_value = nullptr;
  }
  if (map->capacity == 0) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  const uint64_t hash = map->hash(map->hash_context, key, map->key_size);
  const ProbeResult position = probe(map, key, hash);
  if (position.found) {
    *out_found = 1;
    if (out_value != nullptr) {
      *out_value = valueAt(map, position.index);
    }
  }
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_map_insert(
    zeno_stage0_hash_map *map,
    const void *key,
    const void *value,
    void *out_replaced_value,
    int32_t *out_replaced) noexcept {
  if (!mapIsValid(map) || out_replaced == nullptr ||
      (map->key_size != 0 && key == nullptr) ||
      (map->value_size != 0 && value == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_replaced = 0;
  const bool key_aliases = argumentAliasesAllocation(
      key, map->key_size, map->allocation, map->allocation_size);
  const bool value_aliases = argumentAliasesAllocation(
      value, map->value_size, map->allocation, map->allocation_size);
  if ((!key_aliases && pointerStartsInAllocation(
                           key, map->allocation, map->allocation_size)) ||
      (!value_aliases && pointerStartsInAllocation(
                             value, map->allocation,
                             map->allocation_size))) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  const uint64_t hash = map->hash(map->hash_context, key, map->key_size);
  if (map->capacity != 0) {
    const ProbeResult existing = probe(map, key, hash);
    if (existing.found) {
      uint8_t *stored = valueAt(map, existing.index);
      copyBytes(out_replaced_value, stored,
                out_replaced_value == nullptr ? 0 : map->value_size);
      copyBytes(stored, value, map->value_size);
      *out_replaced = 1;
      return ZENO_STAGE0_COLLECTION_OK;
    }
  }
  void *staging = nullptr;
  size_t staging_size = 0;
  size_t staging_alignment = 1;
  size_t value_offset = 0;
  const void *insert_key = key;
  const void *insert_value = value;
  if (key_aliases || value_aliases) {
    const size_t key_bytes = key_aliases ? map->key_size : 0;
    if (!checkedAlignUp(key_bytes,
                        value_aliases ? map->value_alignment : 1,
                        &value_offset) ||
        !checkedAdd(value_offset, value_aliases ? map->value_size : 0,
                    &staging_size)) {
      return ZENO_STAGE0_COLLECTION_OVERFLOW;
    }
    staging_alignment = std::max(key_aliases ? map->key_alignment : size_t{1},
                                 value_aliases ? map->value_alignment
                                               : size_t{1});
    staging = map->allocator.allocate(map->allocator.context, staging_size,
                                      staging_alignment);
    if (staging == nullptr) {
      return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
    }
    if (!pointerIsAligned(staging, staging_alignment)) {
      map->allocator.deallocate(map->allocator.context, staging, staging_size,
                                staging_alignment);
      return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
    }
    auto *staging_bytes = static_cast<uint8_t *>(staging);
    if (key_aliases) {
      copyBytes(staging_bytes, key, map->key_size);
      insert_key = staging_bytes;
    }
    if (value_aliases) {
      copyBytes(staging_bytes + value_offset, value, map->value_size);
      insert_value = staging_bytes + value_offset;
    }
  }
  const int32_t status = ensureMapInsertCapacity(map);
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    if (staging != nullptr) {
      map->allocator.deallocate(map->allocator.context, staging, staging_size,
                                staging_alignment);
    }
    return status;
  }
  rawMapInsert(map, insert_key, insert_value, hash);
  if (staging != nullptr) {
    map->allocator.deallocate(map->allocator.context, staging, staging_size,
                              staging_alignment);
  }
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_map_remove(
    zeno_stage0_hash_map *map,
    const void *key,
    void *out_key,
    void *out_value,
    int32_t *out_removed) noexcept {
  if (!mapIsValid(map) || out_removed == nullptr ||
      (map->key_size != 0 && key == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_removed = 0;
  if (map->capacity == 0) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  const uint64_t hash = map->hash(map->hash_context, key, map->key_size);
  const ProbeResult position = probe(map, key, hash);
  if (!position.found) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  copyBytes(out_key, keyAt(map, position.index),
            out_key == nullptr ? 0 : map->key_size);
  copyBytes(out_value, valueAt(map, position.index),
            out_value == nullptr ? 0 : map->value_size);
  map->states[position.index] = kTombstone;
  --map->length;
  ++map->tombstones;
  *out_removed = 1;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_map_clone_bytes(
    const zeno_stage0_hash_map *source,
    zeno_stage0_hash_map *out_clone,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (!mapIsValid(source) || out_clone == nullptr || out_clone == source ||
      allocator == nullptr || !allocatorIsValid(*allocator)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  zeno_stage0_hash_map clone{};
  int32_t status = zeno_stage0_hash_map_init(
      &clone, source->key_size, source->key_alignment, source->value_size,
      source->value_alignment, source->hash, source->equal,
      source->hash_context, allocator);
  if (status == ZENO_STAGE0_COLLECTION_OK) {
    status = zeno_stage0_hash_map_reserve(&clone, source->length);
  }
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    zeno_stage0_hash_map_drop(&clone);
    *out_clone = zeno_stage0_hash_map{};
    return status;
  }
  for (size_t index = 0; index < source->capacity; ++index) {
    if (source->states[index] == kOccupied) {
      rawMapInsert(&clone, keyAt(source, index),
                   valueAt(source, index),
                   source->hashes[index]);
    }
  }
  *out_clone = clone;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" void zeno_stage0_hash_map_drop(
    zeno_stage0_hash_map *map) noexcept {
  if (map == nullptr) {
    return;
  }
  if (map->allocation != nullptr && allocatorIsValid(map->allocator)) {
    map->allocator.deallocate(map->allocator.context, map->allocation,
                              map->allocation_size,
                              map->allocation_alignment);
  }
  *map = zeno_stage0_hash_map{};
}

extern "C" int32_t zeno_stage0_hash_set_init(
    zeno_stage0_hash_set *out_set,
    size_t key_size,
    size_t key_alignment,
    zeno_stage0_hash_fn hash,
    zeno_stage0_key_equal_fn equal,
    void *hash_context,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (out_set == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_set = zeno_stage0_hash_set{};
  if (allocator == nullptr || !allocatorIsValid(*allocator) ||
      !isPowerOfTwo(key_alignment) || hash == nullptr || equal == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  out_set->key_size = key_size;
  out_set->key_alignment = key_alignment;
  out_set->hash_context = hash_context;
  out_set->hash = hash;
  out_set->equal = equal;
  out_set->allocator = *allocator;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_set_init_default(
    zeno_stage0_hash_set *out_set,
    size_t key_size,
    size_t key_alignment,
    zeno_stage0_hash_fn hash,
    zeno_stage0_key_equal_fn equal,
    void *hash_context) noexcept {
  zeno_stage0_collection_allocator allocator{};
  zeno_stage0_collection_allocator_default(&allocator);
  return zeno_stage0_hash_set_init(out_set, key_size, key_alignment, hash,
                                   equal, hash_context, &allocator);
}

extern "C" int32_t zeno_stage0_hash_set_reserve(
    zeno_stage0_hash_set *set, size_t minimum_entries) noexcept {
  if (!setIsValid(set)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  if (set->capacity != 0 &&
      minimum_entries <= tableLoadLimit(set->capacity)) {
    if (minimum_entries > set->length &&
        set->tombstones > tableLoadLimit(set->capacity) - minimum_entries) {
      return rehashSet(set, set->capacity);
    }
    return ZENO_STAGE0_COLLECTION_OK;
  }
  size_t capacity = 0;
  if (!capacityForEntries(minimum_entries, &capacity)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  return capacity == 0 ? ZENO_STAGE0_COLLECTION_OK
                       : rehashSet(set, capacity);
}

extern "C" int32_t zeno_stage0_hash_set_try_reserve(
    zeno_stage0_hash_set *set, size_t additional) noexcept {
  if (!setIsValid(set)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  size_t minimum = 0;
  if (!checkedAdd(set->length, additional, &minimum)) {
    return ZENO_STAGE0_COLLECTION_OVERFLOW;
  }
  return zeno_stage0_hash_set_reserve(set, minimum);
}

extern "C" int32_t zeno_stage0_hash_set_lookup(
    const zeno_stage0_hash_set *set,
    const void *key,
    const void **out_stored_key,
    int32_t *out_found) noexcept {
  if (!setIsValid(set) || out_found == nullptr ||
      (set->key_size != 0 && key == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_found = 0;
  if (out_stored_key != nullptr) {
    *out_stored_key = nullptr;
  }
  if (set->capacity == 0) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  const uint64_t hash = set->hash(set->hash_context, key, set->key_size);
  const ProbeResult position = probe(set, key, hash);
  if (position.found) {
    *out_found = 1;
    if (out_stored_key != nullptr) {
      *out_stored_key = keyAt(set, position.index);
    }
  }
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_set_insert(
    zeno_stage0_hash_set *set,
    const void *key,
    int32_t *out_inserted) noexcept {
  if (!setIsValid(set) || out_inserted == nullptr ||
      (set->key_size != 0 && key == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_inserted = 0;
  const bool key_aliases = argumentAliasesAllocation(
      key, set->key_size, set->allocation, set->allocation_size);
  if (!key_aliases && pointerStartsInAllocation(
                          key, set->allocation, set->allocation_size)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  const uint64_t hash = set->hash(set->hash_context, key, set->key_size);
  if (set->capacity != 0 && probe(set, key, hash).found) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  void *staging = nullptr;
  const void *insert_key = key;
  if (key_aliases) {
    staging = set->allocator.allocate(set->allocator.context, set->key_size,
                                      set->key_alignment);
    if (staging == nullptr) {
      return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
    }
    if (!pointerIsAligned(staging, set->key_alignment)) {
      set->allocator.deallocate(set->allocator.context, staging,
                                set->key_size, set->key_alignment);
      return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
    }
    copyBytes(staging, key, set->key_size);
    insert_key = staging;
  }
  const int32_t status = ensureSetInsertCapacity(set);
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    if (staging != nullptr) {
      set->allocator.deallocate(set->allocator.context, staging,
                                set->key_size, set->key_alignment);
    }
    return status;
  }
  rawSetInsert(set, insert_key, hash);
  if (staging != nullptr) {
    set->allocator.deallocate(set->allocator.context, staging, set->key_size,
                              set->key_alignment);
  }
  *out_inserted = 1;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_set_remove(
    zeno_stage0_hash_set *set,
    const void *key,
    void *out_key,
    int32_t *out_removed) noexcept {
  if (!setIsValid(set) || out_removed == nullptr ||
      (set->key_size != 0 && key == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_removed = 0;
  if (set->capacity == 0) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  const uint64_t hash = set->hash(set->hash_context, key, set->key_size);
  const ProbeResult position = probe(set, key, hash);
  if (!position.found) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  copyBytes(out_key, keyAt(set, position.index),
            out_key == nullptr ? 0 : set->key_size);
  set->states[position.index] = kTombstone;
  --set->length;
  ++set->tombstones;
  *out_removed = 1;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_hash_set_clone_bytes(
    const zeno_stage0_hash_set *source,
    zeno_stage0_hash_set *out_clone,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (!setIsValid(source) || out_clone == nullptr || out_clone == source ||
      allocator == nullptr || !allocatorIsValid(*allocator)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  zeno_stage0_hash_set clone{};
  int32_t status = zeno_stage0_hash_set_init(
      &clone, source->key_size, source->key_alignment, source->hash,
      source->equal, source->hash_context, allocator);
  if (status == ZENO_STAGE0_COLLECTION_OK) {
    status = zeno_stage0_hash_set_reserve(&clone, source->length);
  }
  if (status != ZENO_STAGE0_COLLECTION_OK) {
    zeno_stage0_hash_set_drop(&clone);
    *out_clone = zeno_stage0_hash_set{};
    return status;
  }
  for (size_t index = 0; index < source->capacity; ++index) {
    if (source->states[index] == kOccupied) {
      rawSetInsert(&clone, keyAt(source, index), source->hashes[index]);
    }
  }
  *out_clone = clone;
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" void zeno_stage0_hash_set_drop(
    zeno_stage0_hash_set *set) noexcept {
  if (set == nullptr) {
    return;
  }
  if (set->allocation != nullptr && allocatorIsValid(set->allocator)) {
    set->allocator.deallocate(set->allocator.context, set->allocation,
                              set->allocation_size,
                              set->allocation_alignment);
  }
  *set = zeno_stage0_hash_set{};
}

extern "C" int32_t zeno_stage0_box_init_copy(
    zeno_stage0_box *out_box,
    const void *value,
    size_t size,
    size_t alignment,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (out_box == nullptr) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  *out_box = zeno_stage0_box{};
  if (allocator == nullptr || !allocatorIsValid(*allocator) ||
      !isPowerOfTwo(alignment) || (size != 0 && value == nullptr)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  out_box->size = size;
  out_box->alignment = alignment;
  out_box->allocator = *allocator;
  if (size == 0) {
    return ZENO_STAGE0_COLLECTION_OK;
  }
  out_box->data = allocator->allocate(allocator->context, size, alignment);
  if (out_box->data == nullptr) {
    *out_box = zeno_stage0_box{};
    return ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY;
  }
  if (!pointerIsAligned(out_box->data, alignment)) {
    allocator->deallocate(allocator->context, out_box->data, size, alignment);
    *out_box = zeno_stage0_box{};
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  copyBytes(out_box->data, value, size);
  return ZENO_STAGE0_COLLECTION_OK;
}

extern "C" int32_t zeno_stage0_box_init_copy_default(
    zeno_stage0_box *out_box,
    const void *value,
    size_t size,
    size_t alignment) noexcept {
  zeno_stage0_collection_allocator allocator{};
  zeno_stage0_collection_allocator_default(&allocator);
  return zeno_stage0_box_init_copy(out_box, value, size, alignment,
                                   &allocator);
}

extern "C" int32_t zeno_stage0_box_clone_bytes(
    const zeno_stage0_box *source,
    zeno_stage0_box *out_clone,
    const zeno_stage0_collection_allocator *allocator) noexcept {
  if (!boxIsValid(source) || out_clone == nullptr || out_clone == source ||
      allocator == nullptr || !allocatorIsValid(*allocator)) {
    return ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT;
  }
  return zeno_stage0_box_init_copy(out_clone, source->data, source->size,
                                   source->alignment, allocator);
}

extern "C" void zeno_stage0_box_drop(zeno_stage0_box *box) noexcept {
  if (box == nullptr) {
    return;
  }
  if (box->data != nullptr && allocatorIsValid(box->allocator)) {
    box->allocator.deallocate(box->allocator.context, box->data, box->size,
                              box->alignment);
  }
  *box = zeno_stage0_box{};
}
