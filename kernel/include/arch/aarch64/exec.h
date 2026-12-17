#ifndef OS01_AARCH64_EXEC_H
#define OS01_AARCH64_EXEC_H

/* AArch64 VFS-backed user program launch (M4-remaining product
 * userspace).  The arch-neutral declaration lives in
 * <sched/task.h> (spawn_user_task); this header pins the aarch64
 * implementation contract. */

#include <stdint.h>
#include <stddef.h>

/* Spawn a real EL0 user task from an ELF file in the VFS.
 *
 * Returns the new PID, or a negative errno (-ENOENT for a missing
 * path, -ENOEXEC for a rejected image, -ENOMEM / -EAGAIN for resource
 * or runtime-gate failures).  `argv` is the kernel-side argv vector
 * (argv[0] conventionally names the program path); envp is NULL for
 * the boot spawn. */
int64_t spawn_user_task(const char *path, const char *const *argv);

#endif /* OS01_AARCH64_EXEC_H */
