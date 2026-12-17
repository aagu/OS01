/* kernel/memory/user_resident.c — arch-neutral user resident leaf ownership.
 *
 * Consumes snapshots already revoked and synchronized by an arch backend,
 * validates span/alignment/ownership invariants, and returns owned physical
 * resources once.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <memory/pmm.h>
#include <memory/user_resident.h>

static bool span_valid_for_state_and_owner(uint32_t span,
                                           enum user_resident_state state,
                                           enum user_resident_owner owner)
{
    if (span == USER_RESIDENT_SPAN_4K)
        return true;

    if (span == USER_RESIDENT_SPAN_2M) {
        if (state != USER_RESIDENT_PRESENT)
            return false;
        return owner == USER_RESIDENT_EXCLUSIVE ||
               owner == USER_RESIDENT_DEVICE;
    }

    return false;
}

int user_resident_validate(const struct user_resident_leaf *leaf)
{
    if (!leaf)
        return -EINVAL;

    if (leaf->state == USER_RESIDENT_ABSENT) {
        if (leaf->va != 0 || leaf->pa != 0 || leaf->span != 0 ||
            leaf->owner != USER_RESIDENT_NO_OWNER)
            return -EINVAL;
        return 0;
    }

    if (leaf->state != USER_RESIDENT_PRESENT &&
        leaf->state != USER_RESIDENT_STASHED)
        return -EINVAL;

    if (leaf->owner != USER_RESIDENT_EXCLUSIVE &&
        leaf->owner != USER_RESIDENT_COW &&
        leaf->owner != USER_RESIDENT_BACKING &&
        leaf->owner != USER_RESIDENT_DEVICE)
        return -EINVAL;

    if (!span_valid_for_state_and_owner(leaf->span, leaf->state, leaf->owner))
        return -EINVAL;

    uint64_t mask = (uint64_t)leaf->span - 1ULL;
    if ((leaf->va & mask) != 0 || (leaf->pa & mask) != 0)
        return -EINVAL;

    if (leaf->va > UINT64_MAX - (uint64_t)leaf->span)
        return -EINVAL;

    if (leaf->pa > UINT64_MAX - (uint64_t)leaf->span)
        return -EINVAL;

    return 0;
}

int user_resident_release_ex(struct user_resident_leaf *leaf,
                             void (*free_2m)(uint64_t pa),
                             bool *freed_out)
{
    if (freed_out)
        *freed_out = false;

    int rc = user_resident_validate(leaf);
    if (rc < 0)
        return rc;

    if (leaf->state == USER_RESIDENT_ABSENT)
        return 0;

    bool freed = false;
    switch (leaf->owner) {
    case USER_RESIDENT_EXCLUSIVE:
        if (leaf->span == USER_RESIDENT_SPAN_4K) {
            free_4k_page(leaf->pa);
        } else {
            if (!free_2m)
                return -EINVAL;
            free_2m(leaf->pa);
        }
        freed = true;
        break;

    case USER_RESIDENT_COW: {
        bool last = false;
        rc = pmm_cow_release(leaf->pa, &last);
        if (rc < 0)
            return rc;
        if (last) {
            free_4k_page(leaf->pa);
            freed = true;
        }
        break;
    }

    case USER_RESIDENT_BACKING:
    case USER_RESIDENT_DEVICE:
        break;

    default:
        return -EINVAL;
    }

    *leaf = (struct user_resident_leaf){0};
    if (freed_out)
        *freed_out = freed;
    return 0;
}

int user_resident_release(struct user_resident_leaf *leaf,
                          void (*free_2m)(uint64_t pa))
{
    return user_resident_release_ex(leaf, free_2m, NULL);
}

int user_resident_cow_keep(uint64_t pa)
{
    bool last = false;
    int rc = pmm_cow_release(pa, &last);
    if (rc < 0)
        return rc;
    if (!last)
        return -EBUSY;
    return 0;
}
