#ifndef _KERNEL_MEMORY_USER_RESIDENT_H
#define _KERNEL_MEMORY_USER_RESIDENT_H

#include <stdbool.h>
#include <stdint.h>

#define USER_RESIDENT_SPAN_4K  0x1000u
#define USER_RESIDENT_SPAN_2M  0x200000u

enum user_resident_state {
    USER_RESIDENT_ABSENT = 0,
    USER_RESIDENT_PRESENT,
    USER_RESIDENT_STASHED,
};

enum user_resident_owner {
    USER_RESIDENT_NO_OWNER = 0,
    USER_RESIDENT_EXCLUSIVE,
    USER_RESIDENT_COW,
    USER_RESIDENT_BACKING,
    USER_RESIDENT_DEVICE,
};

struct user_resident_leaf {
    uint64_t va;
    uint64_t pa;
    uint32_t span;
    enum user_resident_state state;
    enum user_resident_owner owner;
};

int user_resident_validate(const struct user_resident_leaf *leaf);
int user_resident_release_ex(struct user_resident_leaf *leaf,
                             void (*free_2m)(uint64_t pa),
                             bool *freed_out);
int user_resident_release(struct user_resident_leaf *leaf,
                          void (*free_2m)(uint64_t pa));
int user_resident_cow_keep(uint64_t pa);

static inline bool user_resident_leaf_is_rss(
    const struct user_resident_leaf *leaf)
{
    if (!leaf)
        return false;
    if (leaf->state != USER_RESIDENT_PRESENT &&
        leaf->state != USER_RESIDENT_STASHED)
        return false;
    return leaf->owner == USER_RESIDENT_EXCLUSIVE ||
           leaf->owner == USER_RESIDENT_COW ||
           leaf->owner == USER_RESIDENT_BACKING;
}

static inline uint64_t user_resident_leaf_rss_bytes(
    const struct user_resident_leaf *leaf)
{
    return user_resident_leaf_is_rss(leaf) ? (uint64_t)leaf->span : 0ULL;
}

#endif /* _KERNEL_MEMORY_USER_RESIDENT_H */
