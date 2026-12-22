#ifndef ZENO_RUNTIME_COLLECTIONS_H
#define ZENO_RUNTIME_COLLECTIONS_H

#include "zeno_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZENO_RUNTIME_COLLECTIONS_ABI_VERSION 1u

enum zeno_runtime_collection_status {
  ZENO_RUNTIME_COLLECTION_OK = 0,
  ZENO_RUNTIME_COLLECTION_INVALID_ARGUMENT = 1,
  ZENO_RUNTIME_COLLECTION_OUT_OF_MEMORY = 2,
  ZENO_RUNTIME_COLLECTION_OVERFLOW = 3
};

typedef void *(*zeno_runtime_collection_allocate_fn)(void *context,
                                                     size_t size,
                                                     size_t alignment)
    ZENO_RUNTIME_NOEXCEPT;
typedef void (*zeno_runtime_collection_deallocate_fn)(void *context,
                                                      void *pointer,
                                                      size_t size,
                                                      size_t alignment)
    ZENO_RUNTIME_NOEXCEPT;

typedef struct zeno_runtime_collection_allocator {
  void *context;
  zeno_runtime_collection_allocate_fn allocate;
  zeno_runtime_collection_deallocate_fn deallocate;
} zeno_runtime_collection_allocator;

/*
 * allocate must return NULL on failure or a pointer aligned to alignment.
 * deallocate receives the exact size and alignment used for allocation.
 */

ZENO_RUNTIME_API void zeno_runtime_collection_allocator_default(
    zeno_runtime_collection_allocator *out_allocator) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.alloc.collectionDefault");

/*
 * Raw owning vector storage. Element destruction and move semantics are emitted
 * by lowering; this layer only owns and moves the element bytes.
 */
typedef struct zeno_runtime_vector {
  uint8_t *data;
  size_t length;
  size_t capacity;
  size_t element_size;
  size_t element_alignment;
  size_t allocation_size;
  zeno_runtime_collection_allocator allocator;
} zeno_runtime_vector;

ZENO_RUNTIME_API int32_t zeno_runtime_vector_init(
    zeno_runtime_vector *out_vector,
    size_t element_size,
    size_t element_alignment,
    const zeno_runtime_collection_allocator *allocator) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.init");
ZENO_RUNTIME_API int32_t zeno_runtime_vector_init_default(
    zeno_runtime_vector *out_vector,
    size_t element_size,
    size_t element_alignment) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.initDefault");
/* Ensures capacity is at least minimum_capacity, using geometric growth. */
ZENO_RUNTIME_API int32_t zeno_runtime_vector_reserve(
    zeno_runtime_vector *vector,
    size_t minimum_capacity) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.reserve");
/* Ensures capacity for length + additional elements. */
ZENO_RUNTIME_API int32_t zeno_runtime_vector_try_reserve(
    zeno_runtime_vector *vector,
    size_t additional) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.tryReserve");
ZENO_RUNTIME_API int32_t zeno_runtime_vector_push(
    zeno_runtime_vector *vector,
    const void *element) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.push");
ZENO_RUNTIME_API int32_t zeno_runtime_vector_clone_bytes(
    const zeno_runtime_vector *source,
    zeno_runtime_vector *out_clone,
    const zeno_runtime_collection_allocator *allocator) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.cloneBytes");
ZENO_RUNTIME_API void zeno_runtime_vector_drop(
    zeno_runtime_vector *vector) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.vec.drop");

typedef struct zeno_runtime_box {
  void *data;
  size_t size;
  size_t alignment;
  zeno_runtime_collection_allocator allocator;
} zeno_runtime_box;

ZENO_RUNTIME_API int32_t zeno_runtime_box_init_copy(
    zeno_runtime_box *out_box,
    const void *value,
    size_t size,
    size_t alignment,
    const zeno_runtime_collection_allocator *allocator) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.initCopy");
ZENO_RUNTIME_API int32_t zeno_runtime_box_init_copy_default(
    zeno_runtime_box *out_box,
    const void *value,
    size_t size,
    size_t alignment) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.initCopyDefault");
ZENO_RUNTIME_API int32_t zeno_runtime_box_clone_bytes(
    const zeno_runtime_box *source,
    zeno_runtime_box *out_clone,
    const zeno_runtime_collection_allocator *allocator) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.cloneBytes");
ZENO_RUNTIME_API void zeno_runtime_box_drop(
    zeno_runtime_box *box) ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.box.drop");

#ifdef __cplusplus
}
#endif

#endif
