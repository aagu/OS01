# 系统调用与异常入口导读

先看[系统调用 ABI](syscall.md)和[中断处理](../interrupt/interrupt.md)。用同一个系统调用对照两种架构的入口与返回路径。

## 跟踪一次 read

1. 从 [libc 封装](../../libc/include/sys/syscall.h)进入架构专用的 [syscall.h](../../libc/include/libc_arch/)。对照 x86_64 的 `int $0x80` 和 AArch64 的 `svc #0`。
2. x86_64 从 [trap.c](../../kernel/arch/x86_64/intr/trap.c) 的 `do_system_call()` 进入。AArch64 从 [syscall.c](../../kernel/arch/aarch64/intr/syscall.c) 的 `aarch64_user_syscall()` 进入。两者都把保存的寄存器转成 `syscall_ctx_t`。
3. 查 [dispatch.c](../../kernel/syscall/dispatch.c) 的 `SYS_read` 表项，进入 [sys_fs.c](../../kernel/syscall/sys_fs.c)。跟踪用户缓冲区检查和文件描述符查找。
4. 返回时关注结果寄存器、`suppress_writeback` 和[信号投递](../signal/signal.md)。成功的 `sigreturn` 恢复整个寄存器帧。

## 对照缺页异常

从 x86_64 的 `do_page_fault()` 开始，区分用户缺页、内核用户复制故障和致命异常。结合[写时复制](../memory/cow-mmap.md)检查 VMA 权限与页表状态。

## 自测问题

1. x86_64 和 AArch64 分别如何取得系统调用号和六个参数？
2. 缺页发生在内核态拷贝用户指针时（uaccess），handler 怎么区分恶意指针和合法按需映射？
3. `PF_LINUX_ABI` 任务调 `SYS_fork` 时 rax 里是什么值？越界编号由哪一层处理？
