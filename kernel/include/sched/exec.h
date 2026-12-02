#ifndef _SCHED_EXEC_H
#define _SCHED_EXEC_H

#include <stdint.h>
#include <sched/task.h>

struct arch_exec_image;

int64_t sched_exec(void *arch_frame, const char *path,
                   const char *const *argv, const char *const *envp);
void sched_exec_commit_prepared(task_t *tsk, void *arch_frame,
                                struct arch_exec_image *image,
                                const char *prepared_comm);

#endif
