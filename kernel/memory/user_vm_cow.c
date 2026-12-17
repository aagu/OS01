/* kernel/memory/user_vm_cow.c — arch-neutral private COW staging and completion. */

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/user_resident.h>
#include <memory/user_vm_cow.h>

int user_vm_cow_prepare(const struct user_resident_leaf *leaf,
                        struct user_vm_cow *staged)
{
    if (!leaf || !staged)
        return -EINVAL;
    if (leaf->state != USER_RESIDENT_PRESENT ||
        leaf->span != USER_RESIDENT_SPAN_4K ||
        leaf->owner != USER_RESIDENT_COW ||
        leaf->pa == 0)
        return -EINVAL;

    uint16_t refs = page_cow_refs(leaf->pa);
    if (refs == 0)
        return -EINVAL;

    memset(staged, 0, sizeof(*staged));
    staged->old = *leaf;

    if (refs == 1) {
        staged->new_pa = 0;
        return 0;
    }

    uint64_t npa = alloc_4k_page();
    if (!npa)
        return -ENOMEM;

    memcpy(Phy_To_Virt(npa), Phy_To_Virt(leaf->pa), PAGE_4K_SIZE);
    staged->new_pa = npa;
    return 0;
}

void user_vm_cow_cancel(struct user_vm_cow *staged)
{
    if (!staged)
        return;

    if (staged->new_pa) {
        free_4k_page(staged->new_pa);
        staged->new_pa = 0;
    }
    staged->old.state = USER_RESIDENT_ABSENT;
    staged->old.owner = USER_RESIDENT_NO_OWNER;
}

int user_vm_cow_finish_ex(struct user_vm_cow *staged, bool *freed_out)
{
    if (freed_out)
        *freed_out = false;
    if (!staged || staged->old.state != USER_RESIDENT_PRESENT ||
        staged->old.owner != USER_RESIDENT_COW)
        return -EINVAL;

    int rc;
    if (staged->new_pa == 0) {
        rc = user_resident_cow_keep(staged->old.pa);
        staged->old.state = USER_RESIDENT_ABSENT;
        staged->old.owner = USER_RESIDENT_NO_OWNER;
    } else {
        rc = user_resident_release_ex(&staged->old, NULL, freed_out);
        staged->new_pa = 0;
    }
    return rc;
}

int user_vm_cow_finish(struct user_vm_cow *staged)
{
    return user_vm_cow_finish_ex(staged, NULL);
}
