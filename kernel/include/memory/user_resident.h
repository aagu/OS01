#ifndef _KERNEL_MEMORY_USER_RESIDENT_H
#define _KERNEL_MEMORY_USER_RESIDENT_H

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
int user_resident_release(struct user_resident_leaf *leaf,
                          void (*free_2m)(uint64_t pa));
int user_resident_cow_keep(uint64_t pa);

#endif /* _KERNEL_MEMORY_USER_RESIDENT_H */
