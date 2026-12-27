# POSIX 作业控制（Job Control）实施与验证报告

- **日期**：2026-12-27
- **分支**：`feat/job-control`（基于 `master` `e32508e`）
- **关联文档**：
  - Spec: [`docs/superpowers/specs/2026-12-27-job-control-design.md`](../specs/2026-12-27-job-control-design.md)
  - Plan: [`docs/superpowers/plans/2026-12-27-job-control-plan.md`](../plans/2026-12-27-job-control-plan.md)

## 1. 交付概览

本次实施完整闭环了 `docs/roadmap.md` P5 中的 **POSIX 作业控制**任务，覆盖内核调度/信号/等待状态机（M1）、TTY/PTY 控制终端与后台读写拦截（M2）、以及交互式 Shell 与双架构端到端测试（M3）：

| 里程碑 | 范围 | 核心实现 |
|--------|------|----------|
| **M1** 内核状态机与 `waitpid` | `TASK_STOPPED` 停滞/恢复、`WUNTRACED`/`WCONTINUED`、孤儿进程组 | 进程组级 `signal_group_stop_locked()` / `signal_group_continue_locked()`；`waitpid()` 上报 `WIFSTOPPED`/`WIFCONTINUED`（一次性事件标记防重复汇报）；`compat_sys_wait4` 映射 Linux `WUNTRACED(2) -> OS01(4)`；孤儿进程组退出时对含已停滞成员的组派发 `SIGHUP` + `SIGCONT`；x86_64 与 AArch64 统一信号派发路径。 |
| **M2** TTY / PTY 与后台拦截 | `VSUSP`（Ctrl-Z）、`SIGTTIN`/`SIGTTOU`、`TOSTOP`、`tcsetpgrp` | 物理 TTY 与 PTY 从端在 `ISIG` 模式下识别 `VSUSP`（默认 `0x1A`）向 `fg_pgrp` 派发 `SIGTSTP` 并回显 `^Z`；后台进程组读控制终端触发 `SIGTTIN`（阻塞/忽略或孤儿组返回 `-EIO`）；`TOSTOP` 下后台写或 `tcsetpgrp` 触发 `SIGTTOU`（忽略/阻塞时允许通过，孤儿组写返回 `-EIO`）。 |
| **M3** Shell、打包与双架构 E2E | `user/sh.c`、`/bin/os01-sh`、PTY E2E、Make/Catalog 接线 | `user/sh.c` 补齐后台 `&`、作业表、内置命令 `jobs`/`fg`/`bg`、前台 `tcsetpgrp` 切换与 `SIGCHLD` 非阻塞回收；打包为 `/bin/os01-sh`（保留 BusyBox `/bin/sh`）；新增 `test_job_control_pty`（覆盖 `VSUSP`、作业切换、孤儿组 `SIGHUP+SIGCONT`、`SIGTTIN`/`SIGTTOU` 与 `/bin/os01-sh` 交互流程）并接入双架构 Make 与测试目录。 |

## 2. 关键架构与 ABI 约束

1. **锁序零违规**：全程遵循 `task_list_lock -> tg->lock -> rq->rq_lock`；TTY/PTY 在识别 `VSUSP` 或拦截后台读写时，均在释放 `tty->fg_pgrp_lock` / `pty->state_lock` 之后再调用 `signal_pgrp()` / `signal_send()`，并通过双架构 `KERNEL_LOCKDEP=1` 验证。
2. **原生与兼容 ABI 隔离**：OS01 原生保持 `WUNTRACED = 4`、`WCONTINUED = 8`；Linux 兼容层 `compat_sys_wait4` 负责将 Linux `WUNTRACED (2)` 映射为 OS01 `4`（`WCONTINUED (8)` 数值一致）。
3. **Rootfs 兼容共存**：`user/sh.c` 编译产物 `sh.elf` 通过 `config/packages/apps/recipe.json`（`revision: 2`）与 `config/rootfs.mk` 安装为 `/bin/os01-sh`，不覆盖 BusyBox `/bin/sh`。

## 3. 自动化验证矩阵

以下检查均在 `feat/job-control` 分支实际执行并通过：

| 验证项 | 命令 | 结果 |
|--------|------|------|
| libc API 审计 | `python3 scripts/audit_libc_api.py --audit` | **PASS** (`[audit] OK`) |
| 测试目录与场景一致性 | `TMPDIR=/tmp make check-test-catalog check-scenarios` | **PASS**（620 catalog entries, 609 scenarios, no drift） |
| 全量宿主机单元测试 | `TMPDIR=/tmp make -j4 test-host HOST_TEST_JOBS=4` | **PASS**（231/231 hosttest binaries、PMM 6/6、`test_kernel_selftest_result.py` 46/46、`test_user_build.py` 9/9、`check_ptls_fixture.py` OK、`test_kernel_headers.py` 2/2、`test_cursor_icon.py` 12/12） |
| x86_64 UEFI 校验 | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang validate-uefi` | **PASS** (`BOOTX64.EFI coff-exports`) |
| x86_64 QEMU PTY E2E | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-job-control-e2e` | **PASS** (`[job-control-e2e:x86_64] PASS: test_job_control_pty: PASS (@OS01EV v=2)`) |
| x86_64 Lockdep E2E | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 test-job-control-e2e` | **PASS** (`[job-control-e2e:x86_64] PASS: test_job_control_pty: PASS (@OS01EV v=2)`) |
| AArch64 QEMU PTY E2E | `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64-job-control-e2e` | **PASS** (`[job-control-e2e:aarch64] PASS: test_job_control_pty: PASS (@OS01EV v=2)`) |
| AArch64 Lockdep E2E | `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang KERNEL_LOCKDEP=1 test-aarch64-job-control-e2e` | **PASS** (`[job-control-e2e:aarch64] PASS: test_job_control_pty: PASS (@OS01EV v=2)`) |
| AArch64 Static-PIE 审计 | `python3 tools/tests/audit_user_pie.py --machine aarch64 build/aarch64-clang/user/testd/test_job_control_pty.elf` | **PASS** |
| AArch64 真机平台编译 | `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 kernel` 与 `AARCH64_PLATFORM=dragon-q8b kernel` | **PASS** |

## 4. 已知范围边界

- 实时信号（`SIGRTMIN`..`SIGRTMAX`）、`SA_RESTART` 与 `si_value` 属于 `rt_sigaction` 独立路线图项，不在本次作业控制范围内。
- `user/sh.c` 聚焦 POSIX 作业控制核心（`&` / `jobs` / `fg` / `bg` / 前台进程组切换 / Ctrl-Z 挂起与恢复），不替代 BusyBox `/bin/sh` 的完整脚本语法。
