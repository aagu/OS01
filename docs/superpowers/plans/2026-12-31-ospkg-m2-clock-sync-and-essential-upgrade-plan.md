# OS01 `ospkg` M2 实施计划：轻量时钟校准（`OSPKG-5`）与 Essential 包在线原子升级（`OSPKG-7`）

- **日期**：2026-12-31
- **对应设计规格**：`docs/superpowers/specs/2026-12-31-ospkg-m2-clock-sync-and-essential-upgrade-design.md`（已通过评审）
- **状态**：Rev 2（已按评审意见修订，待复审）
- **工作分支**：`feat/ospkg-m2`（基于 `master` `e41c07f`）
- **Git 作者**：`aagu <aaguisme@gmail.com>`

---

## 1. 原子提交拆分总览

| 序号 | Commit 标题 | 覆盖范围 | 核心验收门禁 |
|------|------------|---------|-------------|
| 1 | `docs(ospkg): add M2 spec and implementation plan for OSPKG-5 and OSPKG-7` | M2 Spec 与 Plan 文档 | 文档路径与内容完整 |
| 2 | `kernel/libc(ospkg-5): add SYS_clock_settime, IRQ-safe timekeeping setter, and CMOS RTC writeback` | 内核 `SYS_clock_settime`、`timekeeping.c` seqlock+irqsave、`rtc_cmos.c` 写回加固、`pledge.c`、`libc` `clock_settime()`、API 审计、内核宿主测试 | `audit_libc_api.py --audit`、`test_cpu_time_suite`、`test_syscall_dispatch`、`test_compat_linux`、`test_pledge`、`test_nofile_limits`、双架构 kernel + UEFI 编译 |
| 3 | `ospkg(ospkg-5): add SNTP and HTTP Date clock calibration` | `user/ospkg/ospkg_time.c`、`ospkg.h`、`main.c`、`mk/components/ospkg.mk`、`hosttests/mk/ospkg.mk`、`test_ospkg_suite.c` | `test_ospkg_suite` 全通过（含 SNTP/HTTP-Date 环回桩测试）、双架构 `ospkg.elf` + `audit_user_pie.py` |
| 4 | `ospkg(ospkg-7): allow online atomic upgrade and rollback for essential packages` | `user/ospkg/ospkg_apply.c`、`config/packages/{init,libc,fand}/recipe.json`、`hosttests/cases/test_ospkg_suite.c` | `test_ospkg_suite` 全通过、`auto_bump_revision.py preflight`、双架构 `ospkg.elf` |
| 5 | `docs(roadmap): mark OSPKG-5 and OSPKG-7 completed in M2` | `docs/roadmap.md` 更新 `OSPKG-5`、`OSPKG-7` 状态与推进顺序 | 全量 `test-host`、`check-test-catalog`、双架构 kernel/UEFI/user 编译、QEMU E2E 验证 |

---

## 2. 分步详细实施清单

### Step 0：创建特性分支与基线核验
1. 确认工作区干净（`git status --short` 为空），切出分支 `git checkout -b feat/ospkg-m2`。
2. 确认 `TMPDIR=/tmp` 可用，且 `/tmp/os01-pkg-cache` 就绪。

---

### Step 1：Commit 1 — 提交 M2 Spec 与 Plan
- **文件**：
  - `docs/superpowers/specs/2026-12-31-ospkg-m2-clock-sync-and-essential-upgrade-design.md`
  - `docs/superpowers/plans/2026-12-31-ospkg-m2-clock-sync-and-essential-upgrade-plan.md`
- **提交**：`docs(ospkg): add M2 spec and implementation plan for OSPKG-5 and OSPKG-7`

---

### Step 2：Commit 2 — 内核 `SYS_clock_settime`、`timekeeping` 加固与 `libc` `clock_settime()`

#### 2.1 系统调用号与分发层
1. **`kernel/include/uapi/syscall.h`**：在 `SYS_umount2 102` 后新增 `#define SYS_clock_settime 103 // clock_settime(clk_id, tp)`。
2. **`libc/include/sys/syscall.h`**：
   - 新增 `#define SYS_clock_settime 103`。
   - 在现有 `_Static_assert` 块中新增 `_Static_assert(SYS_clock_settime == 103, "SYS_clock_settime ABI mismatch");`。
3. **`hosttests/include/uapi/syscall.h`**：同步新增 `#define SYS_clock_settime 103`。
4. **`kernel/syscall/compat/table_x86_64.c`**：在 `[228] = SYS_clock_gettime,` 前新增 `[227] = SYS_clock_settime,`。
5. **`kernel/syscall/dispatch.c`**：
   - 前向声明 `int64_t sys_native_clock_settime(syscall_ctx_t *ctx);`。
   - 将 `syscall_table[SYS_umount2 + 1]` 修改为 `syscall_table[SYS_clock_settime + 1]`。
   - 新增 `[SYS_clock_settime] = { sys_native_clock_settime, "clock_settime" },`。
6. **`kernel/sched/pledge.c`**：
   - 在 `syscall_pledge_mask_allows(uint64_t deny_mask, uint64_t nr)` 中新增：
     ```c
     if (deny_mask != 0 && nr == SYS_clock_settime)
         return false;
     ```

#### 2.2 内核时间子系统与 x86_64 CMOS RTC 写回加固
1. **`kernel/include/time/timekeeping.h`**：
   - 新增常量 `#define TIMEKEEPING_MAX_EPOCH_SEC 18000000000ULL` 与 `#define TIMEKEEPING_MAX_WALL_NS (TIMEKEEPING_MAX_EPOCH_SEC * 1000000000ULL + 999999999ULL)`。
   - 声明 `int timekeeping_set_real_ns(uint64_t wall_ns);`。
2. **`kernel/time/timekeeping.c`**：
   - 引入 `#include <sync/seqlock.h>`、`#include <arch/irq.h>`、`#include <errno.h>`。
   - 新增 `static seqlock_t wall_seqlock;`。
   - `timekeeping_init()`：调用 `seqlock_init(&wall_seqlock)`，并在 `arch_local_irq_save()` + `seqlock_write_lock(&wall_seqlock)` 内写入 `boot_mono_ns`、`boot_wall_ns`、`wall_ready`，随后解锁并 `arch_local_irq_restore()`。
   - `timekeeping_real_ns()`：使用 `seqlock_read_begin()` / `seqlock_read_retry()` 读取 `(wall_ready, boot_wall_ns, boot_mono_ns)`。
   - `timekeeping_has_rtc()`：通过 `seqlock_read_begin()` / `seqlock_read_retry()` 读取 `wall_ready`。
   - 实现 `int timekeeping_set_real_ns(uint64_t wall_ns)`：
     - 若 `wall_ns > TIMEKEEPING_MAX_WALL_NS` 返回 `-EINVAL`。
     - 关中断并获 `wall_seqlock` 写锁 → 采样 `mono = arch_clocksource_read_ns()` → 更新 `boot_mono_ns = mono`、`boot_wall_ns = wall_ns`、`wall_ready = true` → 解锁并恢复中断。
     - 锁外调用 `timekeeping_epoch_to_datetime(wall_ns / 1000000000ULL, &dt)` 与 `rtc_write_datetime(&dt)`（返回 `false` 时仅打日志，不失败），返回 `0`。
3. **`kernel/arch/x86_64/platform/rtc_cmos.c`**：
   - 新增 `#include <arch/spinlock.h>`。
   - 新增 `static spinlock_T cmos_lock = SPINLOCK_INIT;` 与 `static uint8_t bin_to_bcd(uint8_t val)`。
   - 加固 `rtc_write_datetime(const datetime_t *dt)`：
     - 校验 `dt != NULL` 及字段合法性（`month 1..12`、`day 1..31`、`hour 0..23`、`minute 0..59`、`second 0..59`、`year 0..99`）。
     - 使用 `arch_local_irq_save()` + `spin_lock(&cmos_lock)` 序列化整个多寄存器读写过程，退出前 `spin_unlock(&cmos_lock)` + `arch_local_irq_restore()`。
     - `cmos_is_updating()` 轮询上限 `100000` 次，超时释放锁并返回 `false`。
     - 读取 `status_b = cmos_read(CMOS_REG_STATUS_B)`：处理 12 小时制（`!(status_b & CMOS_STA_B_24H)`）与 BCD 编码（`!(status_b & CMOS_STA_B_BIN)`）。
     - 写入 `SEC/MIN/HOUR/DAY/MONTH/YEAR`，若 `dt->century != 0` 写入 `CMOS_REG_CENTURY`。
4. **`kernel/syscall/sys_native.c`**：
   - 实现 `int64_t sys_native_clock_settime(syscall_ctx_t *ctx)`（仅允许 `CLOCK_REALTIME`，校验 `!tp`、通过 `copy_from_user_ft` 读取 `struct timespec`、校验 `tv_nsec < 1000000000ULL && tv_sec <= TIMEKEEPING_MAX_EPOCH_SEC`，调用 `timekeeping_set_real_ns()`）。

#### 2.3 `libc` 封装与 API 审计
1. **`libc/include/sys/time.h`**：新增 `int clock_settime(int clk_id, const struct timespec *tp);`。
2. **`libc/unistd/clock_settime.c`**：新建文件，封装 `syscall(SYS_clock_settime, (uint64_t)clk_id, (uint64_t)tp, 0)`，错误时设置 `errno = (int)(-ret)` 并返回 `-1`（`libc/Makefile:67` 通过 `$(wildcard unistd/*.c)` 自动收集，无需手工修改列表）。
3. **`scripts/audit_libc_api.py`**：将 `"clock_settime"` 加入 `sys/time.h` 符号清单。

#### 2.4 内核宿主测试适配与新增用例
1. **`hosttests/cases/test_cpu_time_suite.c`**：
   - 明确采用轻量宿主态 `seqlock` 桩（`seqlock_init` / `seqlock_read_begin` / `seqlock_read_retry` / `seqlock_write_lock` / `seqlock_write_unlock`）与 `rtc_write_datetime` mock（记录最后一次写入的 `datetime_t` 与调用次数），零额外内核同步对象耦合，直接满足 `timekeeping_production.o` 链接依赖。
   - 新增测试：`timekeeping_set_real_ns()` 正常更新墙钟并触发 `rtc_write_datetime`、`wall_ns > TIMEKEEPING_MAX_WALL_NS` 返回 `-EINVAL`、`arch_clocksource_read_ns` 单调增量正确累加。
2. 补齐 `sys_native_clock_settime` 桩与断言：
   - `hosttests/cases/test_syscall_dispatch.c`（桩 + 分发查表断言）
   - `hosttests/cases/test_compat_linux.c`（桩 + `[227] == SYS_clock_settime` 断言）
   - `hosttests/cases/test_nofile_limits.c`（桩）
   - `hosttests/cases/test_pledge.c`（桩 + `deny_mask == 0` 允许、`deny_mask != 0` 拒绝 `SYS_clock_settime` 断言）
   - `hosttests/mock/itimer_dispatch_stubs.c`（桩）

#### 2.5 Commit 2 验证命令
```bash
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_cpu_time_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_syscall_dispatch
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_compat_linux
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_pledge
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_nofile_limits
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel build/aarch64-clang/uefi/BOOTAA64.EFI lib
```

---

### Step 3：Commit 3 — `ospkg` 轻量时钟校准（`OSPKG-5` 用户态）

#### 3.1 新建 `user/ospkg/ospkg_time.c` 与头文件声明
1. **`user/ospkg/ospkg.h`**：
   - 在 `ospkg_ctx_t` 中新增字段：
     - `bool no_time_sync;`（对应 `--no-time-sync`）
     - `char ntp_server[256];`（对应 `--ntp-server <host[:port]>`）
   - 声明常量与接口：
     - `#define OSPKG_TIME_FLOOR_EPOCH 1735689600ULL`（`2025-01-01T00:00:00Z`）
     - `#define OSPKG_TIME_CEIL_EPOCH  4102444800ULL`（`2100-01-01T00:00:00Z`）
     - `int ospkg_parse_sntp_reply(const uint8_t *buf, size_t len, const uint8_t expected_orig[8], uint64_t *out_epoch);`
     - `int ospkg_parse_http_date(const char *val, uint64_t *out_epoch);`
     - `int ospkg_parse_http_date_headers(const char *headers, size_t len, uint64_t *out_epoch);`
     - `int ospkg_sync_time(const ospkg_ctx_t *ctx, const char *ntp_override, uint64_t *out_epoch);`
     - `void ospkg_maybe_sync_clock_for_url(const ospkg_ctx_t *ctx, const char *url);`
     - `#ifdef OS01_HOST_TEST`：声明 `ospkg_time_set_hooks(int (*get_rt)(uint64_t *), int (*set_rt)(uint64_t))` 以便在宿主测试中模拟失电 RTC 并验证写回值。
2. **`user/ospkg/ospkg_time.c`**：
   - 实现 `ospkg_parse_sntp_reply()`：校验 `len >= 48`、Mode==4、LI!=3、Stratum 1..15、`memcmp(buf+24, expected_orig, 8) == 0`、RFC 4330 Era 0/Era 1 2036 回绕换算与 `[FLOOR, CEIL]` 范围校验。
   - 实现 `sntp_query_server(const char *host_port, int timeout_ms, uint64_t *out_epoch)`：解析 `host` 或 `host:port`（默认 `"123"`），`getaddrinfo(AF_INET, SOCK_DGRAM)` → `socket` → `sendto` 48 字节 `0x23` 请求包 → `poll(POLLIN, timeout_ms)` → `recvfrom` → `ospkg_parse_sntp_reply()`。
   - 实现 `ospkg_parse_http_date()` 与 `ospkg_parse_http_date_headers()`：严格解析 RFC 7231 IMF-fixdate（含闰年/当月天数校验）与 `[FLOOR, CEIL]` 范围校验。
   - 实现 `http_date_query_url(const char *url, uint64_t *out_epoch)`：使用原生 TCP 明文 HTTP/1.0 `HEAD` 请求（解析 `http://host[:port][/path]`，`getaddrinfo(AF_INET, SOCK_STREAM)` → `socket` → `connect` → `send("HEAD <path> HTTP/1.0\r\nHost: <host>\r\nConnection: close\r\n\r\n")` → `poll(POLLIN, 5000)` → `recv` 响应头 → `ospkg_parse_http_date_headers()`），零 `/bin/curl` 外部进程依赖且支持宿主环回测试。
   - 实现 `ospkg_sync_time()`：依次尝试 SNTP（`ntp_override` / `OSPKG_NTP_SERVER` 或默认 `time.google.com` / `time.cloudflare.com` / `pool.ntp.org`）→ 明文 HTTP `Date:`（`OSPKG_TIME_HTTP_URL` 或默认 `http://connectivitycheck.gstatic.com/generate_204` / `http://clients3.google.com/generate_204`）→ 调用 `clock_settime(CLOCK_REALTIME, &ts)` 并打印 `YYYY-MM-DD HH:MM:SS UTC` 日志。
   - 实现 `ospkg_maybe_sync_clock_for_url()`：非 `https://` 直接跳过；`ctx->no_time_sync` 或 `OSPKG_NO_TIME_SYNC=1` 直接跳过；当前墙钟 `>= OSPKG_TIME_FLOOR_EPOCH` 直接跳过；否则每个进程生命周期最多触发一次 `ospkg_sync_time()`，失败时打明确警告后放行。
3. **`user/ospkg/main.c`**：
   - 解析新选项 `--no-time-sync` 与 `--ntp-server <host[:port]>`，更新 `print_usage()`。
   - 在读/无锁命令分发区新增 `sync-time` 子命令（不加载 `installed.db`，不取包锁，直接调用 `ospkg_sync_time(&ctx, ctx.ntp_server[0] ? ctx.ntp_server : NULL, NULL)`）。
   - 在 `cmd_update()`、`cmd_install()`、`cmd_upgrade()` 解析出 `repo_url` 后调用 `ospkg_maybe_sync_clock_for_url(&ctx, repo_url)`。
4. **构建清单同步**：
   - **`mk/components/ospkg.mk`**：在 `OSPKG_SRCS` 中新增 `ospkg_time.c`。
   - **`hosttests/mk/ospkg.mk`**：在 `OSPKG_HOST_OBJS` 中新增 `$(TEST_BLD)/ospkg_time.o` 及对应编译规则。

#### 3.2 宿主测试新增（`hosttests/cases/test_ospkg_suite.c`）
- 新增 `test_ospkg_time_sync()`：
  1. `ospkg_parse_sntp_reply()` 单元测试（Era 0、Era 1 2036+、Mode 错误、LI=3、Stratum=0、Nonce 不匹配、早于 `FLOOR` / 晚于 `CEIL`）。
  2. `ospkg_parse_http_date()` / `ospkg_parse_http_date_headers()` 单元测试（标准 RFC 7231、闰年 2028-02-29、非闰年 2026-02-29 拒绝、超范围拒绝）。
  3. 环回 UDP mock SNTP 线程 + `OSPKG_NTP_SERVER=127.0.0.1:<port>` 端到端测试 `ospkg_sync_time()`。
  4. 无效 SNTP 端口 + 环回 TCP mock HTTP `Date:` 线程 + `OSPKG_TIME_HTTP_URL=http://127.0.0.1:<port>/` 测试自动回退。
  5. `ospkg_maybe_sync_clock_for_url()` 触发矩阵测试（时钟 `2021-10-15` + `https://` 触发同步；时钟正常跳过；`http://` 跳过；`--no-time-sync` 跳过）。

#### 3.3 Commit 3 验证命令
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ospkg_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang build/x86_64-clang/user/ospkg.elf
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang build/aarch64-clang/user/ospkg.elf
python3 tools/tests/audit_user_pie.py --machine aarch64 build/aarch64-clang/user/ospkg.elf
```

---

### Step 4：Commit 4 — Essential 包在线原子升级/回滚与 `fand` 解绑（`OSPKG-7`）

#### 4.1 `user/ospkg/ospkg_apply.c` 精确修改
1. **删除在线升级硬拒绝**（`ospkg_preflight_plan()` 约第 2349–2356 行）：移除 `if (inst && inst->format == 2 && strcmp(inst->disposition, "protected") == 0)` 阻断分支。
2. **删除在线回滚硬拒绝**（`ospkg_apply_rollback()` 约第 2053–2058 行）：移除 `if (ent && ent->format == 2 && strcmp(ent->disposition, "protected") == 0)` 阻断分支。
3. **修复 `disposition` 降级 Bug**（两处）：
   - `apply_package_internal()`（约第 1780–1787 行）：排除 `strcmp(prev_db->disposition, "protected") != 0`，降级时落入 `"explicit"`。
   - `ospkg_apply_plan_v2()`（约第 3008–3019 行）：排除 `strcmp(prev->disposition, "protected") != 0`，当 `prev->disposition == "protected"` 且新包 `protected_flag == 0` 时设为 `"explicit"`。
4. **补充重启提示**：
   - 在 `ospkg_apply_plan_v2()` 批次循环中记录 `bool batch_reboot_required = false;`；若某包 `infos[idx].reboot_required` 或 `KERNEL`/`BOOT` 提交成功，置 `batch_reboot_required = true`；批次结束后打印 `ospkg: reboot required to activate updated system packages (run 'reboot')`。
   - 在 `ospkg_apply_rollback()` 回滚成功返回 `OSPKG_OK` 时，若 `strcmp(name, "init") == 0 || strcmp(name, "libc") == 0 || txn.type == OSPKG_TYPE_KERNEL || txn.type == OSPKG_TYPE_BOOT`，打印 `ospkg: reboot recommended to activate rolled-back package '%s'`。

#### 4.2 包配方更新
1. **`config/packages/fand/recipe.json`**：`"protected": false`，`"revision": 2`。
2. **`config/packages/init/recipe.json`**：新增 `"reboot_required": true`，`"revision": 2`。
3. **`config/packages/libc/recipe.json`**：新增 `"reboot_required": true`，`"revision": 2`。

#### 4.3 宿主测试新增（`hosttests/cases/test_ospkg_suite.c`）
1. 更新第 1698 行注释（从 “refuses online removal and rollback” 更新为 “refuses online removal and rollback without snapshot”）。
2. 新增 `test_essential_upgrade_rollback_and_fand_unprotect()`：
   - 构造 v2 仓库包含 `init`（v1 → v2，`protected=1, reboot_required=1`）、`libc`（v1 → v2，`protected=1, reboot_required=1`，含 `/lib/ld.so` + `/lib/libc.so`）、`fand`（v1 `protected=1` → v2 `protected=0`）。
   - 验证 `init` 与 `libc` 在线升级 v1 → v2 成功、文件原子替换、`.prev` 快照保留、`state/reboot_pending` 写入、`remove`/`purge`/`autoremove` 仍无条件拒绝。
   - 验证重启前立即执行 `ospkg rollback init` 与 `ospkg rollback libc` 成功，文件内容与 DB 版本恢复至 v1，`ospkg verify` 通过。
   - 验证 `fand` 从 v1（`protected=1`）升级至 v2（`protected=0`）后 `installed.db` 中 `disposition` 降级为 `explicit`，且随后 `ospkg remove fand` 成功。

#### 4.4 Commit 4 验证命令
```bash
python3 tools/pkg/auto_bump_revision.py preflight --offline
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ospkg_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang build/x86_64-clang/user/ospkg.elf
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang build/aarch64-clang/user/ospkg.elf
```

---

### Step 5：Commit 5 — 更新 `docs/roadmap.md` 与全量回归验收

1. 更新 **`docs/roadmap.md`**：
   - 将 `OSPKG-5` 与 `OSPKG-7` 标记为 `✅` 并记录 M2 闭环摘要（包括 `opi6plus` 已收编至 `aarch64-clang` 的事实）。
   - 更新顶层“推进顺序”：M1（`OSPKG-1/2/6`）与 M2（`OSPKG-5/7`）已闭环，后续推进 M3（`OSPKG-3`、`OSPKG-4`）。
2. 全量回归验证：
   - `python3 scripts/audit_libc_api.py --audit`
   - `python3 tools/pkg/auto_bump_revision.py preflight --offline`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
   - 双架构 kernel + UEFI + `ospkg.elf` + `audit_user_pie.py`
   - Headless QEMU 实机内核验收（验证 `clock_settime` 系统调用与 `ospkg` 实机运行）。

---

## 3. 风险与回退策略

- **RTC 写回兼容性**：不同硬件平台的 RTC 实现能力不同（QEMU CMOS、PL031、RPi5 PMIC、OPI6P 无电池 RTC）。`timekeeping_set_real_ns()` 将 `rtc_write_datetime()` 严格设计为锁外 best-effort，即使底层硬件不支持写回也不影响内核内存墙钟更新与返回值。
- **HTTP `Date:` 兜底不依赖外部进程**：使用原生 TCP `HEAD` 请求（而非 fork `curl`）可避免在早期启动或最小根文件系统下受限于 `/bin/curl` 存在性，同时在 `hosttests` 中可零外部依赖完成环回测试。
- **Essential 包升级回滚安全网**：升级前自动生成带 `backup.sha256` 校验的 `.prev` 快照；`libc` 按 `/lib/ld.so` → `/lib/libc.so` 两阶段原子替换与恢复；`init`/`libc` 启用 `reboot_required: true` 阻断后续未重启前的叠层写入，但保持 `ospkg rollback` 始终可用。
