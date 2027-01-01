# ABS-S18 实施报告：`user/ldso/ldso.c` 架构解耦

> Spec: [2027-01-01-abs-s18-ldso-arch-split-design](../specs/2027-01-01-abs-s18-ldso-arch-split-design.md) · Plan: [2027-01-01-abs-s18-ldso-arch-split](../plans/2027-01-01-abs-s18-ldso-arch-split.md)
> 分支 `feat/abs-s18-ldso-arch-split`（worktree `.worktrees/abs-s18-ldso-arch-split`），基线 `fc7fece85`，代码提交 `f9530f546`。

## 结果

`ldso.c`（4,493 → 4,373 行）与 `ldso_elf.h`（232 → 203 行）实现 `__x86_64__` / `__aarch64__` 条件编译**归零**；架构专有代码全部收敛到 `user/ldso/arch/`：

| 文件 | 行数 | 内容 |
|---|---|---|
| `arch/ldso_arch.h` | 27 | 唯一架构派发点（`#if __aarch64__ / #elif __x86_64__ / #error`） |
| `arch/x86_64/ldso_arch.h` | 158 | int $0x80 syscall、fs:0/arch_prctl TP、TP==TCB、Variant II、无 DTV 影子槽、TLSDESC 零桩、`movq rsp;jmp` 入口 |
| `arch/aarch64/ldso_arch.h` | 168 | svc syscall、tpidr_el0 TP、TP=TCB+sizeof、Variant I、DTV 影子槽 `tp[0/1]`、TLSDESC trampoline extern、`mov sp;br` 入口 |
| `arch/aarch64/tlsdesc.S` | — | 自 `user/ldso/tlsdesc_aarch64.S` 原样移入（产物对象路径不变） |

### 16 处条件点去向（对照 spec §2）

- **ldso.c 14 处**：`sysc3/6` 内联汇编→薄包装转 `ldso_arch_sysc3/6`；`tp_get/set`→宿主 mock 保留 + 包装转 `ldso_arch_tp_get/set`；`tp↔tcb`→`ldso_arch_tp_to_tcb/tcb_to_tp`（更名，调用点同步）；`tls_calc_arch`→arch 头 `ldso_tls_calc_arch`（更名，2 处调用点同步）；`layout/init_thread` 分支→`ldso_arch_tls_block_size` / `ldso_arch_tls_place_block`；DTV 影子槽→`ldso_arch_tls_dtv_install/replace`；TLSDESC 块→中立 `apply_tls_desc_reloc()`（逻辑留 ldso.c，trampoline 地址经 arch getter 取得）；`g_tls_static_used` 初值→`LDSO_ARCH_TLS_STATIC_BASE`；入口跳转→`ldso_arch_jump_to_entry`。
- **ldso_elf.h 2 处**：`LDSO_R_*` 映射与 `LDSO_EM_MACHINE` 移入两架构头；双架构原始重定位数值保留无条件定义。

### 关键决策（对照 plan 的两处偏差，已 ledger）

1. **单 TU 头内联拆分**：`test_ldso_units.c` 以 `#include "user/ldso/ldso.c"` 单 TU 直测 static（40+ 用例），头内联零链接改动、契约不变；arch 头函数全部 `static`。
2. **共享 TLS Variant 算术上移**（`tls_align_up_checked` / `tls_calc_variant_ii/i` + 依赖的 `add_ovf`）：arch 头的 `ldso_tls_calc_arch` 需在 include 点可见，宿主测试也直呼两个 variant。
3. **TLSDESC 不依赖死代码折叠**：x86_64 头提供返回 0 的 dummy getter，`apply_tls_desc_reloc()` 在任意优化级别链接安全（原代码 `#if` 直接裁剪）。
4. **`OS01_HOST_TEST` 宿主 mock 留在 ldso.c**：属测试基建条件，非架构耦合，grep 门禁不受影响。
5. roadmap 问题描述中的「指令缓存同步」**无对应代码**（重定位目标被 `target_in_writable_load` 限定在可写 LOAD），未新增功能。

## 验证（全绿）

| 门禁 | 命令 | 结果 |
|---|---|---|
| grep 归零 | `grep -rn "__x86_64__\|__aarch64__" user/ldso/ldso.c user/ldso/ldso_elf.h` | 0 命中 |
| 宿主 | `make test-host` | rc=0，`PASS: test_ldso_units`，total=6 passed=6 failed=0 |
| 静态审计 | `make test-static` | rc=0 |
| x86 E2E | `make OS01_SYSTEST=1 test-syscall` | rc=0，**191/191**；archive `20270101T040609Z-*` serial.log：`PASS exec_dyn_m1/m2/m3/m4`、`exec_dyn_link/libc/hole/date_dyn`，FAIL=0 |
| aarch64 镜像 | `make PROFILE=aarch64-clang image` | rc=0（`ldso.elf` 49 KB，`-mgeneral-regs-only` + `tlsdesc.S` 新路径） |
| aarch64 E2E | `make PROFILE=aarch64-clang test-aarch64 MODE=systest` | rc=0，total=170 passed=169 **failed=0** skipped=1（SHOOTDOWN-PROBE 单核 + sendto 无 UDP socket）；archive `20270101T040726Z-*`：`PASS exec_dyn_m1/m2/m3/m4` |

### 环境注记（非本任务缺陷）

fresh worktree 首跑 `make test-static` 时 `test-user-canary` 6/6 红：`/bin/canary_dump` 只随 `tests` 包进 **compat** 镜像集 manifest，worktree 此前只建过 base 集。`make IMAGE_SET=compat image` 一次后复跑全绿（同族已知缺口，见 fresh-worktree 配方条目 14）。
