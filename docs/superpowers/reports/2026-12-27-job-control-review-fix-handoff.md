# 作业控制补丁包：应用/评审/修复 handoff（2026-12-27）

Worktree：`/home/aagu/OS01/.worktrees/job-control`，分支 `feat/job-control`，基于 master `f811abc1`。
补丁包来源：`os01-job-control-m1-m3-core.tar.gz`（0001–0004）+ `os01-job-control-m3-wrapup-incremental.tar.gz`（0005），
作者基线 e32508e（本地 master 祖先）、增量包基线 a7cc51b 与 0004 哈希吻合，谱系完整。

## 提交清单（master..HEAD，共 7 个）

| 提交 | 内容 |
|---|---|
| 17fe9a68 | 作者 0001：设计 spec + plan 文档 |
| 3246ea19 | 作者 0002：内核 stop/continue 状态机 + waitpid WUNTRACED/WCONTINUED（40 文件；scenarios.json 尾部 6 场景为手工合并） |
| 6174476e | 作者 0003：TTY/PTY VSUSP/ISIG + 后台 SIGTTIN/SIGTTOU（test_proc.c 前像依赖 0002 落树后自然匹配） |
| 4146992e | 作者 0004：os01-sh jobs/fg/bg + 双架构 PTY E2E 载体（apps.mk 第 25 行单行为手工落实） |
| 4a15036a | 作者 0005：双架构 E2E 目标接线 + hosttest mock 修复 + 文档（roadmap 两处为手工落实） |
| e4d6ddae | 我方：`make regen-test-catalog` 生成物（补齐 test-scope.mk 两个新宿主用例注册；`--check-drift` 全绿） |
| e396ac6c | 我方：评审修复（4 P1 + 4 P2 + 文档勘误 + 回归测试，见下） |
| e9d7b916 | 我方：孤儿门改组级判定 + pty_isig_vsusp 重写为孙进程模式 + job_orphan_pgrp fd 顺序修正 |

手工合并核查结论（接线评审代理）：scenarios.json 6 场景、apps.mk、roadmap 三处均与作者意图逐字一致；
test-scope.mk 由 e4d6ddae 统一收口，最终树 `scan_tests.py --check-drift` 零漂移。

## 评审结论（三个并行评审 + 人工复核）

总体 request changes；4 个 P1 全部经人工查源核实为真，已在 e396ac6c 修复：

1. **tty_read 假 EOF**：可存活信号打断返回 0（POSIX 应 -1/EINTR），sh readline 会当 EOF 退出 → 两处改 `-EINTR`。
2. **孤儿组 stop 缺丢弃门**：POSIX 2.4.3 要求孤儿组丢弃 SIGTSTP/SIGTTIN/SIGTTOU → `sched_do_stop` 顶部加门
   （e9d7b916 细化：孤儿判定改**组级** `sched_pgrp_orphaned_for_stop_locked()`——逐成员按其自身会话评估、
   父进程在成员会话内即清除（与 pgrp 是否相同无关）；会话作用域原函数保留给 TTY 路径）。
3. **TCSETS 系缺后台 SIGTTOU**：物理 + PTY 双路径补检查（物理路径顺带补缺失的 TCSETSF）。
4. **物理 TTY 拦截不可达**：`CTTY_PHYS` 无任何赋值路径 → 决断为 PTY-only 明确化（task.h/tty.h 注释 + 文档），
   未实现控制台 ctty 关联（如需可后续做：devfs 打开控制台时对会话首领对称赋 ctty）。

P2 已修：组停迟到成员悬置（发起时补投 stop 位 + blocker 唤醒点把组停在途视为 abort 条件）；
pty slave 读循环化、每次唤醒复查 fg；mk `SUITE=x86-job-control-e2e`/`aarch64-job-control-e2e` 加 standalone 防呆；
x86 E2E 目标补 `--qemu "$(QEMU_BIN)"`。P2「aarch64 STOP 分支 vm_native 窗口不变式」**未验证、未动**（仍待查）。
P3 全部未动（sh Stopped 异步通知、EOF 作业提示、termios 锁、孤儿候选 16、IPI<64、常量三处重复、
signal_pending_fatal 死代码、compat __WCLONE 收紧、kill(tid)→ESRCH 标注、E2E --log-dir、pty 默认 ISIG 行为备忘）。

## 验证台账

| 门 | 结果 | 所测提交 |
|---|---|---|
| make lib | ✅ | e4d6ddae |
| make test-host（241 用例，含 test_job_control/test_tty_job_control 新回归） | ✅ | e396ac6c |
| compat image + make test-static | ✅ | e4d6ddae |
| x86 test-job-control-e2e | ✅ | e396ac6c |
| x86 KERNEL_LOCKDEP=1 E2E | ✅ | e396ac6c |
| aarch64 E2E + aarch64 LOCKDEP E2E | ✅ | e396ac6c（第二条当时漏了 PROFILE，事后用 `PROFILE=aarch64-clang` 补跑通过） |
| KERNEL_SELFTEST=1 test-kernel-selftest | ✅ | e396ac6c |
| OS01_SYSTEST=1 test-syscall（191/191） | ✅ | e4d6ddae |
| 同上（修复提交后重跑） | ❌ job_orphan_pgrp ×2 断言 | e396ac6c（孤儿门误判 + 用例自身 POSIX 缺陷，见下） |
| CASE=pty_isig_vsusp / CASE=job_orphan_pgrp 单跑 | ✅ | e9d7b916（工作树含 fd 修正后） |

修复 e396ac6c 后 systest 首跑红于 `pty_isig_vsusp`（挂死）：根因是该用例的子进程 `setsid` 后独占
孤儿组（POSIX 2.4.3 丢弃 ^Z），用例期望的是未实现丢弃门时的旧行为。处理：内核侧孤儿门改组级判定（e9d7b916），
用例重写为孙进程模式（孙进程自建 pgrp，会话内父进程清除孤儿状态，tcsetpgrp 时按 POSIX 忽略 SIGTTOU）。
次跑红于 `job_orphan_pgrp` 新子场景：mid2 在 fork 孙进程**之前**关了管道读端 → gc2 read EBADF 自杀 →
kill ESRCH。fd 顺序修正后单用例通过。

## 二轮复核与收敛（2026-12-27 晚，40b10c76）

外部复核确认 e9d7b916 的两处失败均源于测试代码，并指出遗留内核缺陷：停止门放宽后的
组级孤儿判定漏掉「父进程须异组」条件——会话首领带同组子进程、首领父进程在会话外时，
该组仍是孤儿组，停止门却放行 SIGTSTP（TTY 路径对同组判孤儿，两判定不一致）。
且 OS01 的 `setsid()` 同时重设 session 与 pgrp（sys_proc.c SYS_setsid），fork 两者一并继承，
故会话作用域判定 `sched_pgrp_is_orphaned_locked()` 就是 POSIX 组级判定， bespoke 变体属多余。
AArch64 STOP 分支的 vm_native 疑点经复核排除：syscall 返回路径先 `aarch64_vm_native_leave()`
再进交付循环（intr/syscall.c），`sched_do_stop` 内调度合法。

40b10c76 落实：删除组级变体、停止门复用会话作用域判定；宿主新增 `orphan_pgrp_stop_discard`
（同组父子+会话外祖父：SIGTSTP/SIGTTIN/SIGTTOU 全丢弃、SIGSTOP 照停、移组后 SIGTSTP 可停）；
systest `job_stop_cont` 子进程先 setpgid 自立组并经管道回报就绪（不再依赖启动环境组关系）；
aarch64 STOP 分支注释写明授权窗口时序。

### 最终验证台账（40b10c76，全绿）

| 门 | 结果 |
|---|---|
| make test-host（242 用例，含 orphan_pgrp_stop_discard） | ✅ rc=0 |
| make OS01_SYSTEST=1 test-syscall | ✅ 191/191 |
| x86 test-job-control-e2e | ✅ |
| aarch64 test-aarch64-job-control-e2e（PROFILE=aarch64-clang） | ✅ |
| x86 / aarch64 KERNEL_LOCKDEP=1 E2E | ✅ / ✅ |
| KERNEL_SELFTEST=1 test-kernel-selftest | ✅ |

## 历史待办（首轮 handoff，已收敛）

1. **完整 `make OS01_SYSTEST=1 test-syscall` 重跑**（e9d7b916 后从未全量跑过；单用例已绿）。
2. **`make PROFILE=aarch64-clang test-aarch64-job-control-e2e` 重跑**（e396ac6c 的 aarch64 门控在孤儿门/pty 循环改动之前；注意必须带 PROFILE，裸跑报
   "aarch64 targets require the aarch64-clang profile"）。
3. **LOCKDEP 双架构 + 内核自测重跑**（core.c 在 e396ac6c 后又改过）。
4. P2 遗留：aarch64 `arch_syscall_exit` STOP 分支的 vm_native 窗口不变式核实（若真可带窗口到达需 leave，注释处补可达性证明）。
5. P3 清单（见上）与三个评审代理报告的其余 follow-ups。
6. 环境注意：fresh worktree 需 doomgeneric 物化产物（从主仓 `build/x86_64-clang/pkg/packages/doomgeneric` 复制）
   与 `make IMAGE_SET=compat image`（gui-build-audit 依赖）；本 worktree 均已补齐。

## 排障手段备忘（本次实测有效）

- systest 单用例：`make OS01_SYSTEST=1 test-qemu SUITE=systest CASE=<case>`（make 变量；`SYSTEST_CASE=` 环境变量会被 recipe 覆盖无效）。
- systest 控制台转储：run_test.py 的 `tester.process.text` 含全程串口；在失败分支临时 print 即可（勿提交）。
- 宿主 gfx/pty mock 运行时：stdout/stderr 不可用（SEGSEGV），用 `_exit` 码路标 + `coredumpctl`（zstd 解压
  /var/lib/systemd/coredump 后 gdb）定位；单二进制重建走 `make test-host-case HOST_TEST_BINARIES=<id>`。
- mock 镜像位序：pending 掩码是 bit N=signal N，`blocked` 才是 bit N-1；gfx mock 的 abort 判定 stub 现为忠实镜像（e396ac6c）。
