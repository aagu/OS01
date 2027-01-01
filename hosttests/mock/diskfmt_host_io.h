#ifndef OS01_HOSTTEST_DISKFMT_HOST_IO_H
#define OS01_HOSTTEST_DISKFMT_HOST_IO_H

#include <stddef.h>
#include <stdint.h>

int  host_img_create(const char *tag, uint64_t size_bytes, char *path_out, size_t path_cap);
void host_img_destroy(int fd, const char *path);
int  host_img_pread(int fd, uint64_t off, void *buf, size_t len);
int  host_img_pwrite(int fd, uint64_t off, const void *buf, size_t len);
int  host_img_fsync(int fd);
int  host_img_run_fsck(const char *tool_path, const char *arg1, const char *img_path);

#endif
