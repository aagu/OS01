/* kernel/memory/user_vm_fault.c — arch-neutral demand page sources and MAP_SHARED admission. */

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <fs/file.h>
#include <fs/tmpfs.h>
#include <fs/vfs.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/shared_backing.h>
#include <memory/user_resident.h>
#include <memory/user_vm_fault.h>
#include <memory/user_vm_range.h>
#include <memory/vma.h>

int user_vm_demand_source(const vma_t *vma, uint64_t va,
                          enum user_vm_commit_mode mode,
                          enum user_resident_state state,
                          enum user_vm_access access,
                          enum user_vm_fill_source *source)
{
    if (!vma || !source)
        return -EINVAL;
    if (mode != USER_VM_DEMAND || state != USER_RESIDENT_ABSENT)
        return -EFAULT;
    if (va < vma->vm_start || va >= vma->vm_end)
        return -EFAULT;
    if (vma->vm_flags & VMA_IO)
        return -EFAULT;

    if (!(vma->vm_flags & (VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC)))
        return -EFAULT;
    if (access == USER_VM_ACCESS_WRITE && !(vma->vm_flags & VMA_PROT_WRITE))
        return -EFAULT;
    if (access == USER_VM_ACCESS_EXEC && !(vma->vm_flags & VMA_PROT_EXEC))
        return -EFAULT;
    if (access == USER_VM_ACCESS_READ && !(vma->vm_flags & VMA_PROT_READ))
        return -EFAULT;

    if (vma->vm_shared_backing) {
        *source = USER_VM_FILL_OBJECT;
        return 0;
    }
    if (vma->vm_file) {
        *source = USER_VM_FILL_FILE;
        return 0;
    }
    if (vma->vm_flags & VMA_ANON) {
        *source = USER_VM_FILL_ZERO;
        return 0;
    }

    return -EFAULT;
}

int user_vm_prepare_page(const vma_t *vma, uint64_t va,
                         enum user_vm_fill_source source,
                         struct user_vm_candidate *candidate)
{
    if (!vma || !candidate)
        return -EINVAL;
    memset(candidate, 0, sizeof(*candidate));

    uint64_t page_va = va & PAGE_4K_MASK;
    candidate->source = source;

    switch (source) {
    case USER_VM_FILL_ZERO: {
        uint64_t pa = alloc_4k_page();
        if (!pa)
            return -ENOMEM;
        memset(Phy_To_Virt(pa), 0, PAGE_4K_SIZE);
        candidate->pa = pa;
        candidate->ownership = (struct user_resident_leaf){
            .va = page_va,
            .pa = pa,
            .span = USER_RESIDENT_SPAN_4K,
            .state = USER_RESIDENT_PRESENT,
            .owner = USER_RESIDENT_EXCLUSIVE,
        };
        return 0;
    }
    case USER_VM_FILL_FILE: {
        if (!vma->vm_file)
            return -EFAULT;
        uint64_t index = 0;
        if (user_vm_vma_index(vma, page_va, &index) != 0)
            return -EFAULT;
        if (index > (UINT64_MAX >> PAGE_4K_SHIFT))
            return -EFAULT;
        uint64_t file_off = index << PAGE_4K_SHIFT;
        uint64_t pa = alloc_4k_page();
        if (!pa)
            return -ENOMEM;
        memset(Phy_To_Virt(pa), 0, PAGE_4K_SIZE);
        int n = vfs_read(vma->vm_file, file_off, PAGE_4K_SIZE,
                         Phy_To_Virt(pa));
        if (n < 0) {
            free_4k_page(pa);
            return -EFAULT;
        }
        candidate->pa = pa;
        candidate->object_index = index;
        candidate->ownership = (struct user_resident_leaf){
            .va = page_va,
            .pa = pa,
            .span = USER_RESIDENT_SPAN_4K,
            .state = USER_RESIDENT_PRESENT,
            .owner = USER_RESIDENT_EXCLUSIVE,
        };
        return 0;
    }
    case USER_VM_FILL_OBJECT: {
        if (!vma->vm_shared_backing)
            return -EFAULT;
        uint64_t index = 0;
        if (user_vm_vma_index(vma, page_va, &index) != 0)
            return -EFAULT;
        uint64_t pa = 0;
        int rc = shared_backing_page(vma->vm_shared_backing, index, &pa);
        if (rc != 0)
            return rc;
        candidate->pa = pa;
        candidate->object_index = index;
        candidate->ownership = (struct user_resident_leaf){
            .va = page_va,
            .pa = pa,
            .span = USER_RESIDENT_SPAN_4K,
            .state = USER_RESIDENT_PRESENT,
            .owner = USER_RESIDENT_BACKING,
        };
        return 0;
    }
    default:
        return -EINVAL;
    }
}

void user_vm_cancel_page(struct user_vm_candidate *candidate)
{
    if (!candidate || candidate->pa == 0)
        return;

    if (candidate->ownership.owner == USER_RESIDENT_EXCLUSIVE)
        user_resident_release(&candidate->ownership, NULL);
    candidate->pa = 0;
    candidate->ownership.state = USER_RESIDENT_ABSENT;
    candidate->ownership.owner = USER_RESIDENT_NO_OWNER;
}

int user_vm_open_backing(vfs_node_t *file, uint32_t fd_flags,
                         uint64_t offset, uint64_t length,
                         uint64_t *vma_flags, struct shared_backing **out)
{
    if (!vma_flags || !out)
        return -EINVAL;
    if (length == 0 || (length & (PAGE_4K_SIZE - 1)))
        return -EINVAL;

    if (!file) {
        struct shared_backing *sb = NULL;
        if (shared_backing_create_anon(&sb) != 0)
            return -ENOMEM;
        shared_backing_write_get(sb);
        *vma_flags |= VMA_SHARED_MAYWRITE;
        *out = sb;
        return 0;
    }

    uint32_t mode = fd_flags & 3u;
    if (mode == O_WRONLY)
        return -EACCES;
    if ((*vma_flags & VMA_PROT_WRITE) && mode != O_RDWR)
        return -EACCES;
    if ((int64_t)offset < 0 || (offset & (PAGE_4K_SIZE - 1)))
        return -EINVAL;
    if (length - PAGE_4K_SIZE > (uint64_t)INT64_MAX - offset)
        return -EINVAL;

    struct shared_backing *sb = NULL;
    int rc = shared_backing_open_file(file, &sb);
    if (rc != 0)
        return rc;

    if (mode == O_RDWR) {
        /* Increment write_refs BEFORE checking memfd seals under g_memfd_ctx.lock
         * to close the Dekker race with concurrent F_ADD_SEALS(F_SEAL_WRITE). */
        shared_backing_write_get(sb);
        uint32_t seals = 0;
        if (tmpfs_memfd_get_seals(file, &seals) == 0 &&
            (seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))) {
            shared_backing_write_put(sb);
            if (*vma_flags & VMA_PROT_WRITE) {
                shared_backing_put(sb);
                return -EPERM;
            }
            /* Read-only MAP_SHARED on an O_RDWR write-sealed memfd:
             * succeed without VMA_SHARED_MAYWRITE so mprotect cannot upgrade it. */
        } else {
            *vma_flags |= VMA_SHARED_MAYWRITE;
        }
    }
    *out = sb;
    return 0;
}
