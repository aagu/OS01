/* hosttests/mock/ext2_offline.h
 *
 * Host-side offline ext2 formatter (mke2fs) and verifier (e2fsck -fn)
 * for OSREF-3 strict checkpoint verification.
 */
#ifndef OS01_HOSTTEST_EXT2_OFFLINE_H
#define OS01_HOSTTEST_EXT2_OFFLINE_H

#include <stddef.h>
#include <stdint.h>

int ext2_offline_format(uint8_t *img, size_t bytes);
int ext2_offline_check(const uint8_t *img, size_t bytes);

#endif /* OS01_HOSTTEST_EXT2_OFFLINE_H */
