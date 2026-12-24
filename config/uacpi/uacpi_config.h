#ifndef OS01_UACPI_CONFIG_H
#define OS01_UACPI_CONFIG_H

#include <uacpi/helpers.h>
#include <uacpi/log.h>

/*
 * Static uACPI 7.0.0 configuration for OS01 (injected via -DUACPI_OVERRIDE_CONFIG).
 *
 * AML-1: UACPI_BAREBONES_MODE on both architectures.
 * AML-2: full mode on x86_64, barebones on aarch64.
 * AML-3: full mode + UACPI_REDUCED_HARDWARE on aarch64.
 */

#ifndef UACPI_END_OF_LOG_MSG
#define UACPI_END_OF_LOG_MSG "\n"
#endif

#define UACPI_DEFAULT_LOG_LEVEL UACPI_LOG_INFO
#define UACPI_PLAIN_LOG_BUFFER_SIZE 128
#define UACPI_STATIC_TABLE_ARRAY_LEN 16

#define UACPI_DEFAULT_LOOP_TIMEOUT_SECONDS 30
#define UACPI_DEFAULT_MAX_CALL_STACK_DEPTH 256

/* Use OS01's native zeroed slab allocation for uacpi_kernel_alloc_zeroed(). */
#define UACPI_NATIVE_ALLOC_ZEROED 1

/*
 * Use uACPI's built-in freestanding string helpers so early/barebones builds
 * and hosttests do not depend on arch-specific libk string headers.
 */
#define UACPI_USE_BUILTIN_STRING 1

#endif /* OS01_UACPI_CONFIG_H */
