#ifndef ZENO_STAGE0_COLLECTIONS_H
#define ZENO_STAGE0_COLLECTIONS_H

#include "zeno_stage0_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZENO_STAGE0_COLLECTIONS_ABI_VERSION 1u

enum zeno_stage0_collection_status {
  ZENO_STAGE0_COLLECTION_OK = 0,
  ZENO_STAGE0_COLLECTION_INVALID_ARGUMENT = 1,
  ZENO_STAGE0_COLLECTION_OUT_OF_MEMORY = 2,
  ZENO_STAGE0_COLLECTION_OVERFLOW = 3
};

typedef void *(*zeno_stage0_collection_allocate_fn)(void *context,
                                                     size_t size,
                                                     size_t alignment)
    ZENO_STAGE0_NOEXCEPT;
typedef void (*zeno_stage0_collection_deallocate_fn)(void *context,
                                                      void *pointer,
                                                      size_t size,
                                                      size_t alignment)
    ZENO_STAGE0_NOEXCEPT;

typedef struct zeno_stage0_collection_allocator {
  void *context;
  zeno_stage0_collection_allocate_fn allocate;
  zeno_stage0_collection_deallocate_fn deallocate;
} zeno_stage0_collection_allocator;

/*
 * allocate must return NULL on failure or a pointer aligned to alignment.
 * deallocate receives the exact size and alignment used for allocation.
 */

ZENO_STAGE0_API void zeno_stage0_collection_allocator_default(
    zeno_stage0_collection_allocator *out_allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.collectionDefault");

/*
 * Raw owning vector storage. Element destruction and move semantics are emitted
 * by lowering; this layer only owns and moves the element bytes.
 */
typedef struct zeno_stage0_vector {
  uint8_t *data;
  size_t length;
  size_t capacity;
  size_t element_size;
  size_t element_alignment;
  size_t allocation_size;
  zeno_stage0_collection_allocator allocator;
} zeno_stage0_vector;

ZENO_STAGE0_API int32_t zeno_stage0_vector_init(
    zeno_stage0_vector *out_vector,
    size_t element_size,
    size_t element_alignment,
    const zeno_stage0_collection_allocator *allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.init");
ZENO_STAGE0_API int32_t zeno_stage0_vector_init_default(
    zeno_stage0_vector *out_vector,
    size_t element_size,
    size_t element_alignment) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.initDefault");
/* Ensures capacity is at least minimum_capacity, using geometric growth. */
ZENO_STAGE0_API int32_t zeno_stage0_vector_reserve(
    zeno_stage0_vector *vector,
    size_t minimum_capacity) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.reserve");
/* Ensures capacity for length + additional elements. */
ZENO_STAGE0_API int32_t zeno_stage0_vector_try_reserve(
    zeno_stage0_vector *vector,
    size_t additional) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.tryReserve");
ZENO_STAGE0_API int32_t zeno_stage0_vector_push(
    zeno_stage0_vector *vector,
    const void *element) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.push");
ZENO_STAGE0_API int32_t zeno_stage0_vector_clone_bytes(
    const zeno_stage0_vector *source,
    zeno_stage0_vector *out_clone,
    const zeno_stage0_collection_allocator *allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.cloneBytes");
ZENO_STAGE0_API void zeno_stage0_vector_drop(
    zeno_stage0_vector *vector) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.drop");

/* Owning UTF-8 byte storage. This layer preserves bytes but does not validate. */
typedef struct zeno_stage0_string_buffer {
  uint8_t *data;
  size_t length;
  size_t capacity;
  size_t allocation_size;
  zeno_stage0_collection_allocator allocator;
} zeno_stage0_string_buffer;

ZENO_STAGE0_API int32_t zeno_stage0_string_buffer_init(
    zeno_stage0_string_buffer *out_string,
    const zeno_stage0_collection_allocator *allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.init");
ZENO_STAGE0_API int32_t zeno_stage0_string_buffer_init_default(
    zeno_stage0_string_buffer *out_string) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.initDefault");
ZENO_STAGE0_API int32_t zeno_stage0_string_buffer_reserve(
    zeno_stage0_string_buffer *string,
    size_t minimum_capacity) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.reserve");
ZENO_STAGE0_API int32_t zeno_stage0_string_buffer_try_reserve(
    zeno_stage0_string_buffer *string,
    size_t additional) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.tryReserve");
ZENO_STAGE0_API int32_t zeno_stage0_string_buffer_push(
    zeno_stage0_string_buffer *string,
    const uint8_t *bytes,
    size_t length) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.push");
ZENO_STAGE0_API int32_t zeno_stage0_string_buffer_clone_bytes(
    const zeno_stage0_string_buffer *source,
    zeno_stage0_string_buffer *out_clone,
    const zeno_stage0_collection_allocator *allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.cloneBytes");
ZENO_STAGE0_API void zeno_stage0_string_buffer_drop(
    zeno_stage0_string_buffer *string) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.string.drop");

typedef struct zeno_stage0_box {
  void *data;
  size_t size;
  size_t alignment;
  zeno_stage0_collection_allocator allocator;
} zeno_stage0_box;

ZENO_STAGE0_API int32_t zeno_stage0_box_init_copy(
    zeno_stage0_box *out_box,
    const void *value,
    size_t size,
    size_t alignment,
    const zeno_stage0_collection_allocator *allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.initCopy");
ZENO_STAGE0_API int32_t zeno_stage0_box_init_copy_default(
    zeno_stage0_box *out_box,
    const void *value,
    size_t size,
    size_t alignment) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.initCopyDefault");
ZENO_STAGE0_API int32_t zeno_stage0_box_clone_bytes(
    const zeno_stage0_box *source,
    zeno_stage0_box *out_clone,
    const zeno_stage0_collection_allocator *allocator) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.cloneBytes");
ZENO_STAGE0_API void zeno_stage0_box_drop(
    zeno_stage0_box *box) ZENO_STAGE0_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.drop");

#ifdef __cplusplus
}
#endif

#endif
