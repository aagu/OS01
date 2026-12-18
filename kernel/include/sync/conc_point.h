#ifndef _KERNEL_SYNC_CONC_POINT_H
#define _KERNEL_SYNC_CONC_POINT_H

#ifdef OS01_CONC_TEST
void conc_sched_point(const char *tag, const char *file, int line);
#define CONC_SCHED_POINT(tag) conc_sched_point((tag), __FILE__, __LINE__)
#else
#define CONC_SCHED_POINT(tag) ((void)0)
#endif

#endif /* _KERNEL_SYNC_CONC_POINT_H */
