// SPDX-License-Identifier: MIT
// Benchmark child only: glibc interposition for ordinary successful heap requests.
// The cost fixture is synchronous; atomic accounting also tolerates library threads.
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);

static _Atomic unsigned phase;
static _Atomic uint64_t calls[4], bytes[4];

void domiro_cost_allocation_phase(unsigned index) {
    atomic_store_explicit(&phase, index, memory_order_relaxed);
}

uint64_t domiro_cost_allocation_total(unsigned index, int requested_bytes) {
    return atomic_load_explicit(requested_bytes ? &bytes[index] : &calls[index], memory_order_relaxed);
}

static void record(const void *result, size_t size) {
    if (!result) return;
    const unsigned index = atomic_load_explicit(&phase, memory_order_relaxed);
    atomic_fetch_add_explicit(&calls[index], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&bytes[index], size, memory_order_relaxed);
}

void *malloc(size_t size) {
    void *result = __libc_malloc(size);
    record(result, size);
    return result;
}

void *calloc(size_t count, size_t size) {
    void *result = __libc_calloc(count, size);
    record(result, count * size);
    return result;
}

void *realloc(void *ptr, size_t size) {
    void *result = __libc_realloc(ptr, size);
    record(result, size);
    return result;
}

void *aligned_alloc(size_t alignment, size_t size) {
    void *result = __libc_memalign(alignment, size);
    record(result, size);
    return result;
}

void *memalign(size_t alignment, size_t size) {
    void *result = __libc_memalign(alignment, size);
    record(result, size);
    return result;
}

int posix_memalign(void **out, size_t alignment, size_t size) {
    if (alignment < sizeof(void *) || (alignment & (alignment - 1))) return EINVAL;
    const int saved = errno;
    void *result = __libc_memalign(alignment, size);
    errno = saved;
    if (!result) return ENOMEM;
    *out = result;
    record(result, size);
    return 0;
}
