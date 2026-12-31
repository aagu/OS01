#include <intr/softirq.h>
#include <sched/preempt.h>
#include <arch/atomic.h>
#include <stddef.h>
#include <string.h>

uint64_t softirq_status;

softirq_t softirq_vector[64] = {0};

void set_softirq_status(uint64_t status)
{
    arch_atomic_or_u64(&softirq_status, status);
}

uint64_t get_softirq_status(void)
{
    return __atomic_load_n(&softirq_status, __ATOMIC_ACQUIRE);
}

void register_softirq(int32_t nr, void (*action)(void* data), void* data)
{
    softirq_vector[nr].action = action;
    softirq_vector[nr].data = data;
}

void unregister_softirq(int nr)
{
	softirq_vector[nr].action = NULL;
	softirq_vector[nr].data = NULL;
}

void do_softirq(void)
{
    uint64_t claimed = __atomic_exchange_n(&softirq_status, 0, __ATOMIC_ACQ_REL);
    if (claimed == 0)
        return;

    softirq_enter();
    for (int i = 0; claimed != 0; i++, claimed >>= 1) {
        if ((claimed & 1ULL) && softirq_vector[i].action) {
            softirq_vector[i].action(softirq_vector[i].data);
        }
    }
    softirq_exit();
}

void softirq_init()
{
	softirq_status = 0;
	memset(softirq_vector,0,sizeof(struct softirq) * 64);
}