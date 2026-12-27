#ifndef _KERNEL_TRACE_EXPORT_H
#define _KERNEL_TRACE_EXPORT_H

#include <stdint.h>

#ifdef CONFIG_KERNEL_EVENT_TRACE

// Immutable text snapshot of every per-CPU event ring, formatted as one
// Chrome Trace JSON document (built by kernel/trace/export.c at open time;
// read through /proc/trace).  A snapshot never touches the rings again.

struct event_snapshot;

// Take the snapshot.  Returns 0 and publishes it through *out; on failure
// returns -EAGAIN (ring table not published yet), -ENOMEM (the failed
// table allocation, or a block could not be allocated) or -EOVERFLOW (a
// record or metadata line did not fit its reserved space) and leaves *out
// NULL with every temporary block released.
int event_snapshot_create(struct event_snapshot **out);

// Copy up to size bytes starting at offset into buf, across block
// boundaries.  Returns the number of bytes copied: 0 for size == 0, at
// and past the end, or for a NULL argument.
int64_t event_snapshot_read(const struct event_snapshot *snap, uint64_t offset,
                            uint64_t size, void *buf);

// Release the whole snapshot.  NULL is a no-op.
void event_snapshot_destroy(struct event_snapshot *snap);

#endif

#endif
