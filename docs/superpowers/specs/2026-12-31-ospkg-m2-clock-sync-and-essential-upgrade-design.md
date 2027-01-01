# OS01 `ospkg` M2 设计规格：轻量时钟校准（`OSPKG-5`）与 Essential 包在线原子升级（`OSPKG-7`）

- **日期**：2026-12-31
- **状态**：Approved（已通过评审，并同步对齐原生 TCP HEAD 兜底）
- **关联路线图**：`docs/roadmap.md` — `OSPKG-5`、`OSPKG-7`
- **目标平台矩阵**：`x86_64-clang`、`aarch64-clang`（`opi6plus` 已收编至 `aarch64-clang`，不再作为独立平台）

---

## 1. 背景与目标

M1（`OSPKG-1`、`OSPKG-2`、`OSPKG-6`）已合入 `master`，解决了元数据重复、预检滞后与局域网热推路径。当前设备端在线升级闭环仍存在两个阻断问题：

1. **`OSPKG-5`（无电池 RTC 板卡 HTTPS 更新受阻）**：
   - Orange Pi 6 Plus 等无电池 RTC 板卡冷启动后系统墙钟回退至 `2021-10-15`，导致 `ospkg update` 调用 `curl` 访问 GCS（`https://storage.googleapis.com/...`）时因证书尚未生效（`X509_BADCERT_FUTURE`）失败。
   - OS01 内核目前仅有 `SYS_clock_gettime`（`65`），缺少 `SYS_clock_settime` 系统调用与对应的 `libc` 封装；`kernel/time/timekeeping.c` 也未提供并发安全的墙钟写接口。
   - 注：原 `docs/roadmap.md` 中 `OSPKG-5` 提到的“`opi6plus` 缺 acceptance”已随 `opi6plus` 收编至 `aarch64-clang` 自然闭环（`.github/workflows/packages.yml` 已无任何 `opi6plus` 独立配置，`aarch64-clang` acceptance 已覆盖全部 AArch64 运行时包）。

2. **`OSPKG-7`（`protected` 一刀切禁死在线 `upgrade` / `rollback`）**：
   - 当前 `user/ospkg/ospkg_apply.c` 对 `disposition == "protected"` 的 v2 包硬拒绝在线升级（第 2351 行）和在线回滚（第 2056 行），即使 `kernel` / `bootloader` 已支持事务升级，但 `init`、`ospkg`、`libc`、`busybox`、`base-files` 仍无法在线升级。
   - `config/packages/fand/recipe.json` 误标了 `"protected": true`，但 `fand` 不在最小恢复闭包内；且 `ospkg_apply.c` 在升级时存在 `disposition` 继承缺陷——当一个已安装包的新版本把 `protected` 从 `true` 改为 `false` 时，旧的 `"protected"` 会被原样保留。

**M2 目标**：
- 实现内核 `SYS_clock_settime` + `libc` `clock_settime()` + `ospkg` 轻量时钟校准（SNTP 主路径 + 明文 HTTP `Date` 兜底），支持 `ospkg sync-time` 显式校准与 HTTPS 操作前自动触发校准。
- 在**零破坏性协议/数据库格式变更**的前提下，将 `protected` 语义拆分为 `essential`（永禁 `remove`/`purge`/`autoremove`）与**允许在线原子 `upgrade` / `rollback`**，为 `init`/`libc` 开启 `reboot_required: true`，移除 `fand` 的误标并修复 `disposition` 降级逻辑。

---

## 2. `OSPKG-5` 设计：内核墙钟设置与 `ospkg` 轻量时钟校准

### 2.1 内核时间子系统与 `SYS_clock_settime`

#### 2.1.1 系统调用号、分发与 ABI
- **`kernel/include/uapi/syscall.h`**、**`libc/include/sys/syscall.h`** 与 **`hosttests/include/uapi/syscall.h`**（独立头文件，非符号链接）：
  - 三处同步新增 `#define SYS_clock_settime 103`（紧接 `SYS_umount2 102`）。
  - 在 `libc/include/sys/syscall.h` 现有编译期断言块中补充 `_Static_assert(SYS_clock_settime == 103, "SYS_clock_settime ABI mismatch");`。
- **`kernel/syscall/compat/table_x86_64.c`**：
  - 新增 Linux x86_64 兼容表项 `[227] = SYS_clock_settime`（与 `[228] = SYS_clock_gettime` 对称）。
- **`kernel/syscall/dispatch.c`**：
  - 将 `static const syscall_entry_t syscall_table[SYS_umount2 + 1]` 扩容为 **`syscall_table[SYS_clock_settime + 1]`**（避免索引 `103` 越界）。
  - 声明 `int64_t sys_native_clock_settime(syscall_ctx_t *ctx);` 并在 `syscall_table` 中与 `SYS_clock_gettime` 同级（无条件注册，双架构一致）新增：
    ```c
    [SYS_clock_settime] = { sys_native_clock_settime, "clock_settime" },
    ```
- **`kernel/sched/pledge.c`**：
  - 在 `syscall_pledge_mask_allows(uint64_t deny_mask, uint64_t nr)` 中明确规则：当 `nr == SYS_clock_settime && deny_mask != 0` 时返回 `false`（即任何已通过 `os01_pledge()` 收紧权限的沙箱进程均不得修改全局系统墙钟，返回 `-EPERM`）；未调用 `pledge` 的常规进程（`deny_mask == 0`，含 `ospkg`）允许调用。

#### 2.1.2 `kernel/time/timekeeping.c` 并发与中断安全改造
当前 `wall_ready`、`boot_wall_ns`、`boot_mono_ns` 三个静态变量仅在 `timekeeping_init()` 单核初始化时写入，之后只读。引入运行时修改后需同时满足：
1. 多核并发读 `timekeeping_real_ns()` 不得观测到撕裂的 `(boot_wall_ns, boot_mono_ns)` 组合；
2. 中断上下文若调用 `timekeeping_real_ns()`（例如 `tc956x_net.c` 的 `now_ms` 回调），不得与同核持写锁的系统调用发生自旋死锁（`seqlock_write_lock()` 本身不关中断，而 `seqlock_read_begin()` 会在 `sequence` 为奇数时自旋）。

具体改造：
- 引入 `static seqlock_t wall_seqlock;`（`<sync/seqlock.h>`），并在所有写临界区外层包裹 `arch_local_irq_save()` / `arch_local_irq_restore()`（`<arch/irq.h>`）：
  - `timekeeping_init()`：先调用 `seqlock_init(&wall_seqlock)`，随后在 `irq_flags = arch_local_irq_save(); seqlock_write_lock(&wall_seqlock); ... seqlock_write_unlock(&wall_seqlock); arch_local_irq_restore(irq_flags);` 内写入 `boot_mono_ns`、`boot_wall_ns`、`wall_ready`。
  - `timekeeping_real_ns()`：在无锁顺序读循环内读取 `(ready, w_ns, m_ns)`：
    ```c
    uint64_t timekeeping_real_ns(void)
    {
        uint64_t mono = arch_clocksource_read_ns();
        bool ready;
        uint64_t w_ns, m_ns;
        uint64_t seq;
        do {
            seq = seqlock_read_begin(&wall_seqlock);
            ready = wall_ready;
            w_ns = boot_wall_ns;
            m_ns = boot_mono_ns;
        } while (seqlock_read_retry(&wall_seqlock, seq));

        if (!ready)
            return mono;
        uint64_t delta = (mono >= m_ns) ? (mono - m_ns) : 0ULL;
        return w_ns + delta;
    }
    ```
  - 新增 `int timekeeping_set_real_ns(uint64_t wall_ns)`（声明于 `kernel/include/time/timekeeping.h`）：
    - 定义上限常量 `TIMEKEEPING_MAX_EPOCH_SEC = 18000000000ULL`（约公元 `2540` 年）与 `TIMEKEEPING_MAX_WALL_NS = TIMEKEEPING_MAX_EPOCH_SEC * 1000000000ULL + 999999999ULL`，既保证 `timekeeping_epoch_to_datetime()` 永不越界，也保证 `uint64_t` 纳秒运算与 `w_ns + delta` 留有充足余量不回绕。超限返回 `-EINVAL`。
    - 在 `arch_local_irq_save()` + `seqlock_write_lock(&wall_seqlock)` 临界区内重新采样 `mono = arch_clocksource_read_ns()`，更新 `boot_mono_ns = mono`、`boot_wall_ns = wall_ns`、`wall_ready = true`，释放写锁并恢复中断。
    - **Best-effort 硬件 RTC 回写**：在释放 `wall_seqlock` 与恢复中断**之后**（避免在关中断持锁区间做慢速硬件 I/O），调用 `timekeeping_epoch_to_datetime(wall_ns / 1000000000ULL, &dt)` 与 `rtc_write_datetime(&dt)`。若当前平台无写 RTC 能力（返回 `false`），仅记录日志，仍返回 `0`。
    - `CLOCK_MONOTONIC` 完全不受影响，保持单调不跳变。

#### 2.1.3 修复 x86_64 `rtc_write_datetime()`（`kernel/arch/x86_64/platform/rtc_cmos.c`）
当前 `rtc_cmos.c:138-152` 的 `rtc_write_datetime()` 此前从未被调用，存在 5 处隐患：未检查 `CMOS_STA_B_BIN` 直接写二进制（在标准 BCD 模式 CMOS/QEMU 上会写坏日期）、未处理 12 小时制（`CMOS_STA_B_24H`）、未写 `CMOS_REG_CENTURY`（`0x32`）、`while (cmos_is_updating())` 无超时保护、多寄存器写入无自旋锁序列化。

本次同步加固 `rtc_cmos.c` 的 `rtc_write_datetime()`：
- 校验 `dt != NULL` 及字段合法范围；
- 使用专用 `spinlock_T` + `arch_local_irq_save()` 序列化整个多寄存器写序列；
- `cmos_is_updating()` 增加有界重试上限（例如 `100000` 次，超时返回 `false`）；
- 读取 `CMOS_REG_STATUS_B`：
  - 若为 12 小时制（`!(status_b & CMOS_STA_B_24H)`），先将 24 小时 `hour`（`0..23`）转换为 12 小时制 + `0x80` PM 位；
  - 若为 BCD 模式（`!(status_b & CMOS_STA_B_BIN)`），通过 `bin_to_bcd()` 编码 `sec/min/hour/day/month/year/century`（12 小时制先编码低 7 位再保留 `0x80` PM 位）；
- 依次写回秒/分/时/日/月/年，并在 `dt->century != 0` 时写回 `CMOS_REG_CENTURY`（`0x32`）。

#### 2.1.4 `sys_native_clock_settime` 实现（`kernel/syscall/sys_native.c`）
```c
int64_t sys_native_clock_settime(syscall_ctx_t *ctx)
{
    uint64_t clk_id = ctx->args[0];
    const struct timespec *tp = (const struct timespec *)ctx->args[1];
    if (clk_id != CLOCK_REALTIME)
        return -EINVAL;
    if (!tp)
        return -EFAULT;

    struct timespec kts;
    ssize_t r = copy_from_user_ft(&kts, tp, sizeof(kts));
    if (r < 0)
        return r;
    if (kts.tv_nsec >= 1000000000ULL || kts.tv_sec > TIMEKEEPING_MAX_EPOCH_SEC)
        return -EINVAL;

    uint64_t wall_ns = kts.tv_sec * 1000000000ULL + kts.tv_nsec;
    return timekeeping_set_real_ns(wall_ns);
}
```

#### 2.1.5 `libc` 封装、API 审计与宿主测试桩同步
- **`libc/include/sys/time.h`**：紧邻 `clock_gettime` 声明 `int clock_settime(int clk_id, const struct timespec *tp);`。
- **`libc/unistd/clock_settime.c`** 与 **`libc/Makefile`**：实现系统调用封装并编入静态/动态 `libc`。
- **`scripts/audit_libc_api.py`**：将 `"clock_settime"` 注册至 `sys/time.h` 白名单符号集合。
- **宿主测试框架与既有测试桩同步**：
  - `hosttests/mk/framework.mk` 与 `hosttests/cases/test_cpu_time_suite.c`：`timekeeping_production.o` 直接编译 `kernel/time/timekeeping.c`，需链接/提供宿主态 `seqlock` 与 `arch_local_irq_save`/`restore`（或通过 `OS01_HOST_TEST` 兼容桩）以及 `rtc_write_datetime()` mock。
  - 为所有桩接 `sys_native_clock_gettime` 的宿主测试同步补充 `sys_native_clock_settime` 桩与断言：
    - `hosttests/cases/test_syscall_dispatch.c`
    - `hosttests/cases/test_compat_linux.c`（含 `[227] = SYS_clock_settime` 兼容表断言）
    - `hosttests/cases/test_nofile_limits.c`
    - `hosttests/cases/test_pledge.c`（含 `deny_mask != 0` 拒绝 `SYS_clock_settime` 断言）
    - `hosttests/mock/itimer_dispatch_stubs.c`

---

### 2.2 用户态轻量时钟校准（`user/ospkg/ospkg_time.c`）

新增独立模块 `user/ospkg/ospkg_time.c`（并在 `user/ospkg/ospkg.h` 声明接口，`mk/components/ospkg.mk` 与 `hosttests` 同步加入编译列表），不引入外部库依赖：

#### 2.2.1 合理时间窗
- `OSPKG_TIME_FLOOR_EPOCH = 1735689600ULL`（`2025-01-01T00:00:00Z`）
- `OSPKG_TIME_CEIL_EPOCH  = 4102444800ULL`（`2100-01-01T00:00:00Z`）
- 任何早于 `FLOOR` 的系统墙钟均视为“RTC 失电/未校准”；任何来自网络的校时结果若落在 `[FLOOR, CEIL]` 之外，一律视为非法响应并丢弃。

#### 2.2.2 两级校时协议
1. **一级主路径：轻量 SNTP v4（RFC 4330，UDP/123）**
   - 使用 OS01 原生 `getaddrinfo()` + `socket(AF_INET, SOCK_DGRAM, 0)` + `sendto()` + `poll()` + `recvfrom()`。
   - 构造 48 字节请求包：`pkt[0] = 0x23`（`LI=0, VN=4, Mode=3`）；在 `Transmit Timestamp`（字节 `40..47`）填入 64 位非零 nonce（由 `CLOCK_MONOTONIC` + `getpid()` 构造）。
   - 收到响应后严格校验：
     - `len >= 48`
     - `(resp[0] & 0x07) == 4`（Server Mode）
     - `(resp[0] >> 6) != 3`（非 `LI=3` 未同步告警）
     - `resp[1] >= 1 && resp[1] <= 15`（有效 Stratum，拒绝 Stratum 0 KoD 包）
     - `Originate Timestamp`（字节 `24..31`）与发送时的 `Transmit Timestamp` 逐字节一致（防伪造/滞后包）
     - **NTP Era 0 / Era 1（2036 回绕）换算**：读取大端 `uint32_t ntp_sec`（字节 `40..43`），按 RFC 4330 启发式处理——若 `(ntp_sec & 0x80000000u) != 0`（Era 0，1968–2036），`unix_sec = (uint64_t)ntp_sec - 2208988800ULL`；若 `(ntp_sec & 0x80000000u) == 0`（Era 1，2036–2104），`unix_sec = ((uint64_t)ntp_sec + 4294967296ULL) - 2208988800ULL`。随后校验 `unix_sec` 落入 `[OSPKG_TIME_FLOOR_EPOCH, OSPKG_TIME_CEIL_EPOCH]`。
   - 默认服务器列表（按序尝试，单台超时 `2000 ms`）：
     1. 若指定 `--ntp-server <host[:port]>` 或环境变量 `OSPKG_NTP_SERVER`（非空），优先且仅尝试该指定服务器（支持 `host` 或 `host:port`，默认端口 `123`，便于本地测试桩绑定非特权端口）。
     2. 否则依次尝试：`time.google.com`、`time.cloudflare.com`、`pool.ntp.org`。

2. **二级兜底路径：明文 HTTP `Date:` 响应头**
   - 当全部 SNTP 服务器失败（例如封锁 UDP/123 的网络环境）时自动回退。
   - 使用原生 TCP 明文 HTTP/1.0 `HEAD` 请求（`getaddrinfo()` + `socket(AF_INET, SOCK_STREAM, 0)` + 非阻塞/超时 `connect()` + `poll()` + `send()`/`recv()`，单台超时 `5000 ms`，不走 TLS 也不依赖 `/bin/curl` 外部进程，因此不受错误系统时钟或最小根文件系统限制）。
   - 默认回退 URL 列表（按序尝试）：
     1. 若设置环境变量 `OSPKG_TIME_HTTP_URL`（非空），仅尝试该 URL（方便测试桩与内网定制）。
     2. 否则依次尝试：`http://connectivitycheck.gstatic.com/generate_204`、`http://clients3.google.com/generate_204`。
   - 自实现纯 C 解析器 `ospkg_parse_http_date(const char *val, uint64_t *out_epoch)`：
     - 严格解析 RFC 7231 IMF-fixdate 格式：`Day, DD Mon YYYY HH:MM:SS GMT`（如 `Thu, 31 Dec 2026 18:30:00 GMT`），大小写不敏感匹配 `Date:` 头行，跳过前导空白，校验闰年/当月天数，转换为 Unix epoch 秒并校验落入 `[OSPKG_TIME_FLOOR_EPOCH, OSPKG_TIME_CEIL_EPOCH]`。
     - 不依赖 `strptime()`，且在 `hosttests` 中直接进行全面单测。

3. **写入系统时钟与日志输出**
   - 调用 `clock_settime(CLOCK_REALTIME, &ts)`（在 `OS01_HOST_TEST` 下支持注入测试回调 `ospkg_time_set_hooks()`，避免宿主 Linux 无 root 权限调用真 `clock_settime`）。
   - 成功后输出明确日志：
     ```
     ospkg: synced system clock via sntp (time.google.com) -> 2026-12-31 18:30:00 UTC
     ```
     或
     ```
     ospkg: synced system clock via http-date (http://connectivitycheck.gstatic.com/generate_204) -> 2026-12-31 18:30:00 UTC
     ```

#### 2.2.3 CLI 入口与自动触发策略
- **新增显式子命令**：`ospkg sync-time [--ntp-server <host[:port]>]`
  - 属于无状态系统工具命令：**不要求** `installed.db` 存在，**不获取**包管理写锁，可在新装机或首次 `ospkg update` 前独立运行。
  - 总是尝试同步并更新时钟，成功返回 `0`，全部来源均失败返回 `OSPKG_ERR_IO`（非 0）。
- **HTTPS 自动前置校准**：
  - 提供辅助函数 `ospkg_maybe_sync_clock_for_url(const ospkg_ctx_t *ctx, const char *url)`：
    - 若 `url` 不以 `"https://"` 开头（例如 `--dev-repo http://...`、`--local-repo`、`file://`），**直接返回**（零开销、零网络延迟）。
    - 若用户传入 `--no-time-sync` 或设置 `OSPKG_NO_TIME_SYNC=1`，**直接返回**。
    - 读取 `clock_gettime(CLOCK_REALTIME, &now)`：若 `now.tv_sec >= OSPKG_TIME_FLOOR_EPOCH`，**直接返回**（健康时钟零开销）。
    - 若 `now.tv_sec < OSPKG_TIME_FLOOR_EPOCH`：自动调用 `ospkg_sync_time()`，单次 `ospkg` 进程生命周期内最多自动尝试一次。若校时失败，打印明确警告：
      `ospkg: warning: system clock appears out of date and automatic time sync failed; HTTPS verification may fail`
      然后继续执行后续网络请求（让错误路径自然暴露，不静默吞错）。
  - 在 `cmd_update()`、`cmd_install()`、`cmd_upgrade()` 解析出 `repo_url` 后、首次发起网络下载前调用该函数。

---

## 3. `OSPKG-7` 设计：`protected` → `essential` 语义拆分与在线原子升级

### 3.1 向后兼容的语义模型

为避免破坏既有已安装数据库（`/var/lib/pkg/installed.db`）、已发布的 GCS 仓库（`INDEX.v2`）以及所有工具链（`tools/pkg/*.py`、`scripts/mk_pkg_repo.py`）：
- **保留既有线缆与存储字段名**：
  - `recipe.json` / `external.json` 继续使用 `"protected": true/false`；
  - `PKGINFO` / `INDEX.v2` 继续使用 `protected=1/0`；
  - `installed.db` 与 `files/<pkg>.list` 继续使用 `disposition=protected`。
- **重新定义 `protected` 的运行时语义为 `essential`**：

| 操作 | 原语义（M1 之前） | 新语义（M2，`essential`） |
|------|------------------|--------------------------|
| `ospkg remove <pkg>` | 拒绝（即使 `--force`） | **保持拒绝**（即使 `--force`） |
| `ospkg purge <pkg>` | 拒绝（即使 `--force`） | **保持拒绝**（即使 `--force`） |
| `ospkg autoremove` | 视为永久 GC root，不移除 | **保持不变**（永久 GC root） |
| `ospkg upgrade [<pkg>]` | **硬拒绝**（`ospkg_apply.c:2351`） | **允许在线原子升级**（含 `--dev-repo` 迭代） |
| `ospkg rollback <pkg>` | **硬拒绝**（`ospkg_apply.c:2056`） | **允许在线原子回滚**（需存在有效 `.prev` 快照） |

### 3.2 `ospkg_apply.c` 精确变更点

1. **解除在线 `upgrade` 硬拒绝（`ospkg_apply.c:2349-2357`）**：
   - 删除 `ospkg_preflight_plan()` 中拦截 `inst->disposition == "protected"` 的拒绝分支。
   - 保留 `ospkg_apply_remove_ex()`（第 3104 行与第 3156 行）对 `disposition == "protected"` 包及文件的无条件卸载拒绝，以及 `ospkg_apply_autoremove()` 将非 `"dependency"` 包作为 GC root 的逻辑。

2. **解除在线 `rollback` 硬拒绝（`ospkg_apply.c:2054-2060`）**：
   - 删除 `ospkg_apply_rollback()` 中拦截 `ent->disposition == "protected"` 的拒绝分支。
   - 若对应包无 `backup/<name>.prev` 快照（如首装出厂镜像尚未升级过），沿用现有检查返回 `ospkg: no rollback snapshot available for '<name>'`（`OSPKG_ERR_IO`）。
   - 已核验 `ospkg_apply_rollback()` 不受 `v2_reboot_pending_active(ctx)` 阻拦，因此升级 `init`/`libc`（写入 `reboot_pending`）后、重启前仍可立即执行 `ospkg rollback <name>` 退回旧版。

3. **原子替换与备份不变量核验**：
   - **升级写入路径**：`atomic_install_ext2_file()` 严格遵循 `ospkg_copy_file(src, tmp, mode)`（内含 `fsync(dfd)` + `close(dfd)`）→ `rename(tmp, dst_path)` → `ospkg_fsync_dir_of(dst_path)`。对运行中的 `/bin/ospkg`、`/bin/init`、`/bin/busybox`、`/lib/libc.so`，`rename` 原子替换目录项到新 inode，已运行进程继续持有旧 inode 直到退出/重启，绝不原地截断。
   - **回滚恢复路径**：`do_rollback_apply()` 按 `/lib/ld.so` 优先于 `/lib/libc.so` 的两阶段顺序，通过 `atomic_install_ext2_file()` 原子恢复 `backup/<name>.prev/rootfs/...` 中的文件，且先经过 `prevalidate_rollback()` 校验 `backup.sha256` 完整性。
   - **`.prev` 备份强制保留**：升级提交路径中 `txn.discard_backup` 始终为 `0`（仅在 `do_rollback_apply` 消费快照后设为 `1`），因此所有 essential 包升级完成后必然保留完整的 `backup/<name>.prev` 供后续 `ospkg rollback <name>` 使用。
   - **升级期旧文件清理**：当 essential 包的新版本合法删除或重命名了旧版本中的某个文件（`prev_files - new_files`）时，升级阶段将其备份至 `.prev` 后移除，不受 `ospkg remove` 路径的文件保护阻拦。

4. **修复 `disposition` 降级遗留 Bug（`ospkg_apply.c:3008-3016` 与 `1780-1786`）**：
   - 当包（如 `fand`）从 `"protected": true` 升级为 `"protected": false` 时，旧 DB 条目 `prev->disposition` 为 `"protected"`。原代码会把 `"protected"` 继续沿用下去。
   - 修复：在 `ospkg_apply_plan_v2()`（第 3010 行）和 `apply_package_internal()`（第 1782 行）两处排除 `"protected"` 继承：
     ```c
     } else if (prev && prev->disposition[0] &&
                strcmp(prev->disposition, "dependency") != 0 &&
                strcmp(prev->disposition, "protected") != 0) {
         snprintf(disp, sizeof(disp), "%s", prev->disposition);
     } else if (name_in_list(root_names, root_count, e->name) ||
                (prev && strcmp(prev->disposition, "protected") == 0)) {
         snprintf(disp, sizeof(disp), "explicit");
     ```
     这样 `fand` 升级到 `protected=0` 的新版本后，其 `disposition` 自动降级为 `"explicit"`（不会被 `autoremove` 误删，但允许 `ospkg remove fand`），且 `ospkg_pkg.c:1261-1262` 已按新包 `protected_flag` 自动将其 `files/fand.list` 中各文件重置为 `"managed"`。

5. **启动关键包 `reboot_required` 标注与用户提示**：
   - 在以下两个包的 `recipe.json` 中显式设置 `"reboot_required": true` 并递增 `"revision"`（`1` → `2`）：
     - `config/packages/init/recipe.json`（PID 1 `/bin/init` 需重启生效）
     - `config/packages/libc/recipe.json`（已运行进程仍映射旧版 `/lib/libc.so` 与 `/lib/ld.so`，需重启生效）
   - `ospkg`、`busybox`、`base-files` 保持 `"reboot_required": false`（下次执行或读取即生效）。
   - **批量升级与 `reboot_pending` 协同**：
     - `ospkg_preflight_plan()` 仅在批次开始前检查一次 `v2_reboot_pending_active(ctx)`，因此单次 `ospkg upgrade` 同时升级 `libc`、`init`、`busybox`、`ospkg` 时，整个批次可完整提交，并在提交 `init`/`libc` 时由 `do_finish_commit()` 写入 `state/reboot_pending`。
     - 在 `ospkg_apply_plan_v2()` 批次结束时，若本次有任意包触发 `reboot_required == 1`，向标准输出打印明确提示：
       ```
       ospkg: reboot required to activate updated system packages (run 'reboot')
       ```
     - 此后在重启前再次执行写事务（`install`/`upgrade`/`remove`），`v2_reboot_pending_active(ctx)` 会阻断写入并提示先重启；系统重启后 `boot_id` 变化，`ospkg_reboot_pending_reconcile()` 自动清除 `state/reboot_pending`。
   - **回滚时的重启提示**：
     - 在 `ospkg_apply_rollback()` 中，若回滚的包属于 `init`/`libc`（或 `KERNEL`/`BOOT`），在回滚成功后打印提示：
       `ospkg: reboot recommended to activate rolled-back package '<name>'`
     - 非 boot 包回滚不自动清除 `state/reboot_pending`（仅 `is_boot` 沿用现有清除逻辑），避免误解除同批次其他未回滚包的重启门禁。

6. **`fand` 退出 `protected` 清单**：
   - 修改 `config/packages/fand/recipe.json`：`"protected": false`，`"revision": 2`。
   - 运行 `python3 tools/pkg/auto_bump_revision.py preflight` 验证配方合法性。

---

## 4. 影响面与兼容性分析

| 维度 | 影响评估 |
|------|---------|
| 内核 ABI | 新增 `SYS_clock_settime = 103`（append-only），`syscall_table` 扩容至 `SYS_clock_settime + 1`，零破坏现有系统调用；`CLOCK_MONOTONIC` 行为不变 |
| Libc ABI | 新增 `clock_settime()` 于 `<sys/time.h>`，同步更新 `_Static_assert` 与 `scripts/audit_libc_api.py` |
| `ospkg` 线缆 / DB 格式 | **零格式变更**：`INDEX.v2`、`PKGINFO`、`installed.db`、`files/*.list` 字段完全兼容历史镜像与已发布仓库 |
| 离线 / LAN 开发流 | `http://`（`--dev-repo`）与 `--local-repo` 跳过自动校时，不影响离线开发体验 |
| 现有宿主测试 | 更新 `test_ospkg_suite.c:1699` 注释并新增正向 upgrade + rollback 用例；补齐 5 个内核 syscall 宿主测试的 `sys_native_clock_settime` 桩与 `test_cpu_time_suite.c` 的 `seqlock`/`rtc_write_datetime` 链接依赖 |

---

## 5. 验证与验收矩阵

1. **静态与 API 审计**：
   - `python3 scripts/audit_libc_api.py --audit` → `[audit] OK`
   - `python3 tools/pkg/auto_bump_revision.py preflight` → 全通过
   - `make PROFILE=x86_64-clang check-test-catalog` → 通过
2. **宿主单元测试（`test-host`）**：
   - **时间子系统单测**（扩展 `test_cpu_time_suite.c`）：验证 `timekeeping_set_real_ns()` 读写一致性、超界值拒绝（`> TIMEKEEPING_MAX_EPOCH_SEC`）、`rtc_write_datetime` 回调、`CLOCK_MONOTONIC` 不受影响。
   - **系统调用与沙箱单测**：`test_syscall_dispatch`、`test_compat_linux`（`[227] = SYS_clock_settime`）、`test_pledge`（`deny_mask != 0` 拒绝 `SYS_clock_settime`）、`test_nofile_limits`。
   - **校时模块单测**（`test_ospkg_suite.c`）：
     - SNTP 响应包解析（合法 Era 0/Era 1 响应、错误 Mode、LI=3、Stratum=0、Originate Nonce 不匹配、早于 `FLOOR` / 晚于 `CEIL` 拒绝）；
     - HTTP `Date:` 解析（标准 RFC 7231、闰年 2 月 29 日、非法月份/日期、超范围拒绝）；
     - 本地 UDP 环回桩 + 本地 HTTP 桩端到端测试 `ospkg_sync_time()`（SNTP 成功路径 + SNTP 失败自动回退 HTTP `Date` 路径）；
     - 自动触发逻辑测试（时钟 `< FLOOR` + `https://` 触发；时钟正常跳过；`http://` 跳过；`OSPKG_NO_TIME_SYNC=1` 跳过）。
   - **Essential 升级与回滚单测**（`test_ospkg_suite.c`）：
     - `init`（`protected=1, reboot_required=1`）在线升级 v1 → v2 成功、`.prev` 保留、`state/reboot_pending` 写入、`remove`/`purge`/`autoremove` 仍无条件拒绝；
     - `init` 在线 `rollback` v2 → v1 成功并恢复二进制与 DB；
     - `libc` 在线升级与回滚（含 `/lib/ld.so` + `/lib/libc.so`）；
     - `fand` 从 `protected=1` 升级至 `protected=0` 后 `disposition` 正确降级为 `explicit`，且随后 `ospkg remove fand` 成功。
3. **双架构编译与 UEFI 验证**：
   - `x86_64-clang`：`lib`、`kernel.bin`、`validate-uefi`、`ospkg.elf`
   - `aarch64-clang`：`lib`、`aarch64-uefi-kernel`、`BOOTAA64.EFI`（`qemu-virt`）、`ospkg.elf`
   - `python3 tools/tests/audit_user_pie.py --machine aarch64 ...`
4. **QEMU 端到端验证**：
   - 在 QEMU 中验证 `clock_settime` 系统调用生效（`CLOCK_REALTIME` 跳变到指定时间而 `CLOCK_MONOTONIC` 连续）及 `ospkg` 实机路径。
