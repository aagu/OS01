/* hosttests/mock/arch9/virtio_net_mmio_runtime.h — mock environment for the
 * virtio-net MMIO adapter host test.
 *
 * The adapter asks the percpu layer whether the caller is the boot CPU,
 * so the fixture owns that answer: the production percpu header and the
 * platform stub both stay out.  The subsystem registration is compiled
 * out under OS01_HOST_TEST, so that header (and its cpumask dependency)
 * stays out as well.
 */
#ifndef ARCH9_VIRTIO_NET_MMIO_RUNTIME_H
#define ARCH9_VIRTIO_NET_MMIO_RUNTIME_H

#define OS01_HOST_PERCPU_T_PROVIDED 1
#define _KERNEL_PERCPU_H 1
#define _KERNEL_SUBSYS_H 1

#include "virtio_runtime.h"

/* Boot-CPU model: a non-NULL pointer means "this CPU has percpu state". */
struct mmio_fake_percpu {
    uint32_t cpu_id;
};

extern struct mmio_fake_percpu *mmio_fake_this_cpu;

static inline void *this_cpu(void)
{
    return (void *)mmio_fake_this_cpu;
}

static inline uint32_t cpu_id(void)
{
    return mmio_fake_this_cpu ? mmio_fake_this_cpu->cpu_id : 0u;
}

#endif /* ARCH9_VIRTIO_NET_MMIO_RUNTIME_H */
