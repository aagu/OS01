/* Host-only allocator pair for kernel/lib/cpumask.c when a test links the
 * pure bitmap helpers without the slab mock.  Never part of the kernel. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* Weak so a test that owns the CPU count (e.g. the GICv3 fixture) can
 * provide the strong definition. */
__attribute__((weak)) uint32_t num_cpus;

void *kzalloc(size_t bytes)
{
    return bytes ? calloc(1, bytes) : NULL;
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 0;
}
