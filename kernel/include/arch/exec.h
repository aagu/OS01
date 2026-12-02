#ifndef _ARCH_EXEC_H
#define _ARCH_EXEC_H

#include <stdint.h>
#include <sched/task.h>

struct arch_exec_image;

int arch_exec_validate(task_t *tsk, void *arch_frame, const char *path);
int arch_exec_prepare(task_t *tsk, const char *path,
                      const char *const *argv, const char *const *envp,
                      struct arch_exec_image **out);
mm_t *arch_exec_commit(task_t *tsk, void *arch_frame,
                       struct arch_exec_image *image, uint64_t *out_abi_flag);
void arch_exec_finish(struct arch_exec_image *image);

#endif
