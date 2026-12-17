#ifndef _KERNEL_MEMORY_USER_VM_COW_H
#define _KERNEL_MEMORY_USER_VM_COW_H

#include <stdint.h>
#include <memory/user_resident.h>

struct user_vm_cow {
    struct user_resident_leaf old;
    uint64_t new_pa; /* 0 = in-place upgrade of old.pa */
};

int user_vm_cow_prepare(const struct user_resident_leaf *leaf,
                        struct user_vm_cow *staged);
void user_vm_cow_cancel(struct user_vm_cow *staged);
int user_vm_cow_finish_ex(struct user_vm_cow *staged, bool *freed_out);
int user_vm_cow_finish(struct user_vm_cow *staged);

#endif /* _KERNEL_MEMORY_USER_VM_COW_H */
