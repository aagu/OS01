# 进程系统调用权限单向收紧（`os01_pledge` v1）实施计划

> **日期**：2026-12-22  
> **对应设计方案**：[`docs/superpowers/specs/2026-12-22-syscall-pledge-design.md`](../specs/2026-12-22-syscall-pledge-design.md)（已评审 `APPROVE`）  
> **工作分支**：`feat/syscall-pledge`（基线 `e476e57`）  
> **执行原则**：按可独立编译与验证的阶段推进；每阶段完成后即时运行对应门禁，不遗留半成品状态。

---

## 阶段总览

| 阶段 | 内容 | 对应提交 | 阶段门禁 |
|------|------|---------|---------|
| **Phase 1** | UAPI / libc ABI 与 API 审计登记 | `docs` + `feat(uapi,libc): add SYS_pledge ABI and os01_pledge() wrapper` | `audit_libc_api.py --audit`、双架构 `make lib` |
| **Phase 2** | 内核 `sched/pledge` 状态、继承与统一分发拦截 | `feat(kernel): implement monotonic syscall pledge and fork/exec/thread inheritance` | `regen-test-catalog`、`check-test-catalog`、`test_pledge`、`test_syscall_dispatch`（全表+子集）、`test_compat_linux`、`test_sched_fork`、`test_thread_group`、`itimer-dispatch-suite`、`nofile-limits`、全量 `test-host` |
| **Phase 3** | 双架构 `systest`（原生 + `x86_64` Linux 兼容探针）与 `qemutests` 登记 | `test(hosttests,systest): add pledge hosttests and dual-arch systest coverage` | 双架构 `validate-kernel` / `validate-uefi` + `OS01_SYSTEST=1` `systest`、双架构 headless QEMU `systest` E2E |
| **Phase 4** | 路线图/文档收口、全量回归与补丁交付 | `docs(roadmap): record os01_pledge v1 completion` | 全量门禁汇总、`git format-patch` + `APPLY.md` |

---

## Phase 1：UAPI 与 libc ABI

### 1.1 新增 / 修改文件

1. **新增 `kernel/include/uapi/pledge.h`**：
   - 定义 `OS01_PLEDGE_STDIO` (`1ULL << 0`)、`OS01_PLEDGE_PATH_OPEN` (`1ULL << 1`)、`OS01_PLEDGE_ALL`。
2. **修改 `kernel/include/uapi/syscall.h`**：
   - 新增 `#define SYS_pledge 100`。
3. **修改 `libc/include/sys/syscall.h`**：
   - 新增 `#define SYS_pledge 100` 与 `_Static_assert(SYS_pledge == 100, "SYS_pledge drift vs kernel/include/uapi/syscall.h");`。
4. **新增 `libc/include/sys/pledge.h`**：
   - 自包含头文件（`#include <stdint.h>`），定义与 `<uapi/pledge.h>` 一致的 `OS01_PLEDGE_*` 宏，并在 `#ifdef __cplusplus extern "C"` 保护下声明 `int os01_pledge(uint64_t allow_mask, uint64_t flags);`。
5. **新增 `libc/unistd/pledge.c`**：
   - 调用 `syscall2(SYS_pledge, allow_mask, flags)`；`< 0` 时设置 `errno = (int)(-ret)` 返回 `-1`，否则返回 `0`。
   - 由 `libc/Makefile` 的 `$(wildcard unistd/*.c)` 自动编入 `libc.a` 与 `libc.so`。
6. **修改 `scripts/audit_libc_api.py`**：
   - 在 `API_GROUP_HEADERS`（字母序位于 `"sys/param.h"` 之后）注册 `"sys/pledge.h": ["os01_pledge"]`。

### 1.2 阶段验证

```bash
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang SYSROOT_STAGES="kernel-headers libc compat-libs" lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang SYSROOT_STAGES="kernel-headers libc compat-libs" lib
```

---

## Phase 2：内核 `sched/pledge` 与统一策略拦截

### 2.1 数据结构与核心模块

1. **修改 `kernel/include/sched/task.h`**：
   - 在 `task_t` 末尾新增 `uint64_t pledge_deny_mask;`。
2. **修改 `kernel/include/sched/thread.h`**：
   - 在 `thread_group_t` 末尾新增 `uint64_t pledge_deny_mask;`。
3. **新增 `kernel/include/sched/pledge.h`**：
   - 使用头文件保护宏 `KERNEL_SCHED_PLEDGE_H`，声明：
     - `uint64_t task_pledge_get_deny_mask(const task_t *tsk);`
     - `void task_pledge_inherit(task_t *child, const task_t *parent);`
     - `int task_pledge_narrow(task_t *tsk, uint64_t allow_mask, uint64_t flags);`
     - `bool syscall_pledge_mask_allows(uint64_t deny_mask, uint64_t nr);`
     - `bool syscall_pledge_allowed(uint64_t nr);`
4. **新增 `kernel/sched/pledge.c`**：
   - 实现上述 5 个接口：
     - `OS01_HOST_TEST` 下使用弱符号 `extern task_t *host_test_current __attribute__((weak));`，`pledge_current_task()` 返回 `(&host_test_current != NULL) ? host_test_current : NULL`；当为 `NULL` 时 `syscall_pledge_allowed()` 返回 `true`，杜绝触发 `arch_current_task()` 的栈指针回退。
     - `task_pledge_get_deny_mask()` 使用 `__atomic_load_n(&tsk->tg, __ATOMIC_ACQUIRE)` 与 `__atomic_load_n(&slot, __ATOMIC_ACQUIRE)`。
     - `task_pledge_narrow()` 校验 `!tsk`（`-ESRCH`）、`flags != 0 || (allow_mask & ~OS01_PLEDGE_ALL) != 0`（`-EINVAL`），在 CAS 循环中检查 `(allow_mask & cur) != 0`（`-EPERM`），单向更新 `cur | (OS01_PLEDGE_ALL & ~allow_mask)`，不触碰 `tg->leader`。
     - `syscall_pledge_mask_allows()` 在 `deny_mask & OS01_PLEDGE_PATH_OPEN` 置位时拒绝 `SYS_open` 与 `SYS_openat`。
5. **修改 `kernel/Makefile`**：
   - 将 `sched/pledge.c` 加入公共内核源文件列表（紧邻 `sched/resource.c`）及 `SCHED_COMMON_COMPILE_TUS`（紧邻 `sched/identity.c`）。

### 2.2 调度继承与系统调用分派接线

1. **修改 `kernel/sched/fork.c`**：
   - 在 `sched_fork_task_prepare()` 中紧邻 `task_nofile_inherit(tsk, ctx->parent);` 调用 `task_pledge_inherit(tsk, ctx->parent);`。
2. **修改 `kernel/sched/thread.c`**：
   - 在 `thread_group_ensure()` 持有 `task_list_lock` 临界区内、发布 `leader->tg` 之前执行：
     ```c
     tg->pledge_deny_mask = __atomic_load_n(&leader->pledge_deny_mask, __ATOMIC_ACQUIRE);
     __atomic_store_n(&leader->tg, tg, __ATOMIC_RELEASE);
     ```
   - 在 `sched_thread_task_prepare()` 中紧邻 `task_nofile_inherit(tsk, parent);` 调用 `task_pledge_inherit(tsk, parent);`。
3. **确认 `kernel/sched/exec.c`**：
   - 保持 `tsk->pledge_deny_mask` 与 `tsk->tg->pledge_deny_mask` 在 `sched_exec_commit_prepared()` 中不被清除。
4. **修改 `kernel/syscall/sys_proc.c`**：
   - 新增 `case SYS_pledge:` 分支：检查 `current` 非空且 `!(current->flags & PF_KTHREAD)`（否则 `-EINVAL`），调用 `task_pledge_narrow(current, ctx->args[0], ctx->args[1])`。
5. **修改 `kernel/syscall/dispatch.c`**：
   - 包含 `<sched/pledge.h>`；
   - `syscall_table` 大小改为 `[SYS_pledge + 1]`；
   - 在 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE` 块内注册 `[SYS_pledge] = { sys_proc_dispatch, "pledge" }`；
   - 在 `syscall_dispatch()` 中 `syscall_has_handler(ctx->nr)` 之后、调用 handler 之前加入：
     ```c
     if (!syscall_pledge_allowed(ctx->nr))
         return -EPERM;
     ```

### 2.3 宿主单测与构建规则更新

1. **修改 `hosttests/mk/sched.mk` 与 `hosttests/mk/fs.mk`**：
   - 新增 `$(TEST_BLD)/sched_pledge_production.o: $(TESTS_DIR)/kernel/sched/pledge.c` 编译规则。
   - 将 `$(TEST_BLD)/sched_pledge_production.o` 接入所有链接 `syscall_dispatch_production.o` 的目标：
     - `LINK_GROUP_syscall-dispatch` 与 `test_syscall_dispatch_subset.elf`
     - `LINK_GROUP_compat-linux`
     - `LINK_GROUP_itimer-dispatch-suite`
     - `hosttests/mk/fs.mk` 中的 `LINK_GROUP_nofile-limits`
   - 新增 `LINK_CFLAGS_pledge` / `LINK_GROUP_pledge`（链接 `sched_pledge_production.o` 与 `syscall_dispatch_production.o`）及 `test-pledge` phony 目标。
2. **新增 `hosttests/cases/test_pledge.c`**：
   - 文件顶部包含标准 `@os01-test` 元数据块（`link: pledge`、`layer: host`、`subsystem: sched`、`timing: strict`、`tier: nightly`、`framework: none`、`scenarios: []`），运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 并通过 `check-test-catalog`。
3. **更新既有宿主测试与 mock 运行时**：
   - `hosttests/mock/sched_fork_test_runtime.h`：新增 `KERNEL_SCHED_PLEDGE_H` 保护宏、mock `task_t` 的 `pledge_deny_mask` 字段及 `task_pledge_inherit()` 声明。
   - `hosttests/cases/test_syscall_dispatch.c`、`hosttests/cases/test_compat_linux.c`、`hosttests/cases/test_sched_fork.c`、`hosttests/cases/test_thread_group.c`。

---

## Phase 3：双架构 `systest` 与 QEMU 端到端验收

1. **修改 `user/systest/systest.h`**：包含 `#include <sys/pledge.h>`，声明 `pledge_exec_probe`、`test_pledge_path_open`、`test_pledge_linux_abi_compat`。
2. **修改 `user/systest/systest.c`**：早期调用 `pledge_exec_probe(argc, argv)`；注册双架构 `pledge_path_open` 与 `x86_64` `pledge_linux_abi_compat`。
3. **修改 `user/systest/test_proc.c`**：实现 `pledge_exec_probe`、`test_pledge_path_open`、`test_pledge_linux_abi_compat`。
4. **修改 `qemutests/aarch64_systest.py`**：将 `"pledge_path_open"` 加入 `REQUIRED_CASES`。

---

## Phase 4：文档更新、提交拆分与交付

1. 更新 `docs/roadmap.md` 记录 P1 闭环。
2. 按逻辑拆分为 5 个清晰提交（作者 `aagu <aaguisme@gmail.com>`），导出 `git format-patch` 与 `APPLY.md`。
