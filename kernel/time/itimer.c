#include <time/itimer.h>
#include <time/timer.h>
#include <sched/task.h>

void itimer_task_exit(struct task_struct *t)
{
    if (!t)
        return;
    itimer_real_disarm(t);
    t->it_virt_expire_ticks = 0;
    t->it_virt_interval_ticks = 0;
    t->it_prof_expire_ticks = 0;
    t->it_prof_interval_ticks = 0;
}
