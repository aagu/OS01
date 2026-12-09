#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <errno.h>
#include <arch/syscall.h>
#include <memory/uaccess.h>
#include <sys/random.h>
#include <random/random.h>
#include <uapi/time.h>
#include <string.h>
#include <block/blockdev.h>
#include <memory/shared_backing.h>
#include <arch/features.h>
#include <arch/irq.h>
#include <device/pm.h>
#include <log/log.h>
#if OS01_HAS_NET
#include <net/lwip.h>
#endif

static int kernel_sync_all(void)
{
    int first_err = shared_backing_sync_all();
    for (int i = 0; ; i++) {
        block_device_t *d = block_device_get(i);
        if (!d)
            break;
        if (d->kind != BLOCK_DISK)
            continue;
        int r = block_device_flush(d);
        if (r != 0 && first_err == 0)
            first_err = r;
    }
    return first_err;
}

static int64_t kernel_reboot_or_poweroff(int cmd)
{
    log_info("[shutdown] syncing filesystems and block devices\n");
    (void)kernel_sync_all();

#if OS01_HAS_NET
    log_info("[shutdown] draining network stack\n");
    net_lwip_shutdown(150);
#endif

    log_info("[shutdown] shutting down devices\n");
    device_shutdown_all();

    arch_local_irq_disable();
    return arch_syscall_reboot(cmd);
}

int64_t sys_misc_dispatch(syscall_ctx_t *ctx)
{
    int64_t syscall_result = -EINVAL;
    switch (ctx->nr) {
    case SYS_putchar:
        syscall_result = arch_syscall_putchar(ctx->args[0]);
        break;
    case SYS_getrandom: {
        // getrandom(void *buf, size_t len, unsigned int flags)
        uint64_t addr  = ctx->args[0];
        uint64_t len   = ctx->args[1];
        uint64_t flags = ctx->args[2];

        if (len == 0) { syscall_result = 0; break; }              // buf may be NULL
        if (flags & ~(GRND_NONBLOCK | GRND_RANDOM)) {             // pool never blocks
            syscall_result = -EINVAL;
            break;
        }
        if (len > RANDOM_MAX_LEN)
            len = RANDOM_MAX_LEN;                                 // truncate, not error

        int rc = syscall_prepare_user_write(addr, (size_t)len);
        if (rc < 0) {                                             // -EFAULT
            syscall_result = rc;
            break;
        }
        /* Fill a kernel bounce buffer and copy via copy_to_user_ft()
         * so ARMv8.1-PAN never faults on direct EL1 stores and x86_64
         * uses its fault-tolerant copy without holding mm->lock. */
        uint8_t kbuf[256];
        uint64_t off = 0;
        while (off < len) {
            size_t chunk = (size_t)(len - off);
            if (chunk > sizeof(kbuf))
                chunk = sizeof(kbuf);
            get_random_bytes(kbuf, chunk);
            ssize_t wr = copy_to_user_ft((void *)(uintptr_t)(addr + off),
                                         kbuf, chunk);
            if (wr < 0) {
                syscall_result = wr;
                break;
            }
            off += chunk;
        }
        memset(kbuf, 0, sizeof(kbuf));
        if (off == len)
            syscall_result = (int64_t)len;
        break;
    }
    case SYS_sync:
        // sync() — write back dirty shared mappings first, then flush
        // the ARCH-6 block cache for every disk.
        syscall_result = kernel_sync_all();
        break;
    case SYS_reboot:
        syscall_result = kernel_reboot_or_poweroff((int)(int64_t)ctx->args[0]);
        break;
    case SYS_uname: {
        // uname(struct utsname *buf) → 0 / -EFAULT.
        struct utsname *buf = (struct utsname *)(uintptr_t)ctx->args[0];
        if (!buf) {
            syscall_result = -EFAULT;
            break;
        }
        struct utsname kuts;
        memset(&kuts, 0, sizeof(kuts));
        strcpy(kuts.sysname, "OS01");
        strcpy(kuts.nodename, "os01");
        strcpy(kuts.release, "0.1.0");
        strcpy(kuts.version, "0.1.0");
        strcpy(kuts.machine, arch_uname_machine());
        ssize_t r = copy_to_user_ft(buf, &kuts, sizeof(kuts));
        if (r < 0) {
            syscall_result = r;
            break;
        }
        syscall_result = 0;
        break;
    }
    case SYS_arch_prctl:
        syscall_result = arch_sys_arch_prctl(ctx->args[0], ctx->args[1]);
        break;
    default:
        break;
    }
    return syscall_result;
}
