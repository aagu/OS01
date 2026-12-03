#ifndef _KERNEL_MEMORY_USER_VM_FAULT_H
#define _KERNEL_MEMORY_USER_VM_FAULT_H

#include <stdint.h>
#include <memory/user_resident.h>
#include <memory/vma.h>

struct shared_backing;

enum user_vm_commit_mode {
    USER_VM_EAGER = 0,
    USER_VM_DEMAND,
};

enum user_vm_access {
    USER_VM_ACCESS_READ = 0,
    USER_VM_ACCESS_WRITE,
    USER_VM_ACCESS_EXEC,
};

enum user_vm_fill_source {
    USER_VM_FILL_ZERO = 0,
    USER_VM_FILL_FILE,
    USER_VM_FILL_OBJECT,
};

struct user_vm_candidate {
    uint64_t pa;
    uint64_t object_index;
    enum user_vm_fill_source source;
    struct user_resident_leaf ownership;
};

int user_vm_demand_source(const vma_t *vma, uint64_t va,
                          enum user_vm_commit_mode mode,
                          enum user_resident_state state,
                          enum user_vm_access access,
                          enum user_vm_fill_source *source);
int user_vm_prepare_page(const vma_t *vma, uint64_t va,
                         enum user_vm_fill_source source,
                         struct user_vm_candidate *candidate);
void user_vm_cancel_page(struct user_vm_candidate *candidate);
int user_vm_open_backing(vfs_node_t *file, uint32_t fd_flags,
                         uint64_t offset, uint64_t length,
                         uint64_t *vma_flags, struct shared_backing **out);

#endif /* _KERNEL_MEMORY_USER_VM_FAULT_H */
