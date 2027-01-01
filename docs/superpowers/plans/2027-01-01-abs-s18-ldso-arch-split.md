# ABS-S18 ldso 架构拆分实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 将 `user/ldso/ldso.c`（4,493 行）内 14 处 arch 条件编译与 `ldso_elf.h` 2 处拆入 `user/ldso/arch/{x86_64,aarch64}/`，`ldso.c` 归零 arch 宏，双架构 DYNLINK-M1..M4 宿主与 QEMU E2E 全绿。

**Architecture:** 单 TU 头文件内联拆分——arch 头以 `static` 函数/宏形态被 `arch/ldso_arch.h` 唯一派发点选入 `ldso.c`，宿主测试的单 TU include 契约不变。共享 TLS Variant 算术上移到 arch include 之前。

**Tech Stack:** C11 freestanding、clang 双架构（x86_64-unknown-none / aarch64-none-elf）、GNU make、宿主测试框架、QEMU UEFI E2E。

**Spec:** `docs/superpowers/specs/2027-01-01-abs-s18-ldso-arch-split-design.md`

## Global Constraints

- `grep -rn "__x86_64__\|__aarch64__" user/ldso/ldso.c user/ldso/ldso_elf.h` 必须归 0；`OS01_HOST_TEST`/`LDSO_DEBUG` 条件不在禁令内。
- 行为逐分支保持：每个原条件编译分支的语义原样搬移（见 spec §2 表），不改任何校验阈值/错误码。
- `hosttests/cases/test_ldso_units.c` 不修改（其 `#include "user/ldso/ldso.c"` 契约是本设计的成立前提）。
- 不给 ldso 新增功能（roadmap 提及的「指令缓存同步」无对应代码，见 spec §2 末段）。
- 提交信息用 `refactor(ldso): ...` 惯例；拆分与文档分别提交。

### Task 1: arch 头三件套 + ldso.c/ldso_elf.h 解耦 + tlsdesc.S 移位

**Files:**
- Create: `user/ldso/arch/ldso_arch.h`（派发：`#if defined(__aarch64__)` → `#include "aarch64/ldso_arch.h"`；`#elif defined(__x86_64__)` → `#include "x86_64/ldso_arch.h"`；`#else #error`）
- Create: `user/ldso/arch/x86_64/ldso_arch.h`、`user/ldso/arch/aarch64/ldso_arch.h`（接口契约见 spec §3.2，逐分支语义见 spec §2 表）
- Create: `user/ldso/arch/aarch64/tlsdesc.S`（自 `user/ldso/tlsdesc_aarch64.S` 原样移动）
- Delete: `user/ldso/tlsdesc_aarch64.S`
- Modify: `user/ldso/ldso.c`、`user/ldso/ldso_elf.h`、`user/Makefile`

**Interfaces:**
- Consumes: ldso.c 现有 static（`tls_align_up_checked`、`tls_calc_variant_ii/i` 上移后先于 arch include 可见；`os01_tcb_t` 来自 `<pthread/tcb.h>`）。
- Produces: spec §3.2 全部符号；ldso.c 新 static `apply_tls_desc_reloc(dso_img_t*, uint64_t off, uint64_t desc_value, dso_img_t*)`（置于 `dso_alloc_tlsdesc` 之后）；`ldso.c` 调用点更名：`ldso_tp_to_tcb`→`ldso_arch_tp_to_tcb`（1 处，tls_get_addr_impl）。

- [ ] **Step 1: 建三个 arch 头与派发头**（内容按 spec §2 表逐分支原样搬移；aarch64 头含 `__ldso_tlsdesc_static/dynamic` extern 与取址 getter；x86_64 头 dummy getter 返回 0 并携带 `SYS_arch_prctl`/`OS01_ARCH_SET_FS`）
- [ ] **Step 2: ldso_elf.h 去条件**——删除 154–178 与 203–207 两个 `#if` 块（`LDSO_R_*` 映射与 `LDSO_EM_MACHINE` 入 arch 头；双架构原始数值定义保留无条件）
- [ ] **Step 3: ldso.c 重接线**——① 变体算术块（1362–1419）上移到 RTLD 定义之后、arch include 之前；② 14 处条件点按 spec §2 表替换；③ `apply_tls_desc_reloc` 新函数；④ 删除 `SYS_arch_prctl`/`OS01_ARCH_SET_FS`/`OS01_ARCH_GET_FS` 宏与 `ldso_tp_to_tcb`/`ldso_tcb_to_tp` 旧定义（保留宿主 mock）
- [ ] **Step 4: 移动 tlsdesc.S 并改 user/Makefile**——行 236 规则源路径、行 924 `USER_DEBT_FIXTURE_SOURCES` 条目改 `ldso/arch/aarch64/tlsdesc.S`；行 240 `$(INTERP_LDSO_OBJ)` 前置表追加三个 arch 头路径；目标对象路径 `$(OBJ_DIR)/ldso/tlsdesc_aarch64.o` 不变
- [ ] **Step 5: 验证归零门禁**——`grep -rn "__x86_64__\|__aarch64__" user/ldso/ldso.c user/ldso/ldso_elf.h` 输出为空
- [ ] **Step 6: 宿主门禁**——`make test-host` 全绿（test_ldso_units 40 用例含 M4 TLS 变体算术双断言）
- [ ] **Step 7: 提交**

```bash
git add -A user/ user/Makefile
git commit -m "refactor(ldso): split arch-specific code into user/ldso/arch/{x86_64,aarch64} (ABS-S18)"
```

### Task 2: x86 E2E 门禁

**Files:** 无代码改动。

- [ ] **Step 1:** `make test-static`（USER_ARTIFACTS 编译审计；fresh worktree 首次会物化 sysroot）
- [ ] **Step 2:** `make OS01_SYSTEST=1 test-syscall` 全绿（systest 套件内 `exec_dyn_m1..m4`、`exec_dyn_link*`、`exec_dyn_libc`、`exec_dyn_hole`、`exec_date_dyn` 均 PASS；已知 8CPU 时序 flaky 见 master-preexisting-reds 台账，红则重跑裁决）

### Task 3: aarch64 E2E 门禁

**Files:** 无代码改动。

- [ ] **Step 1:** `make PROFILE=aarch64-clang image`（含 `ldso.elf` aarch64 链接，验证 `-mgeneral-regs-only` + tlsdesc.S 新路径）
- [ ] **Step 2:** `make PROFILE=aarch64-clang test-aarch64 MODE=systest` 全绿（`exec_dyn_m1..m4` 在 REQUIRED_CASES 内）

### Task 4: 文档收尾

**Files:**
- Modify: `docs/roadmap.md`（P2 计数 6→5、ABS-S18 行标闭环、§边界高收益段同步）、`docs/changelog.md`（新条目）
- Create: `docs/superpowers/reports/2027-01-01-abs-s18-ldso-arch-split-report.md`

- [ ] **Step 1:** 写 report（行数变化、14+2 条件点去向核对表、四层门禁证据）
- [ ] **Step 2:** roadmap/changelog 更新后提交 `docs(roadmap): close ABS-S18 ...`

## Review Focus

- aarch64 DTV 影子槽语义：install 写 `tp[0]+tp[1]`、replace 只写 `tp[0]`，两者不可合并成一个函数（DYNLINK-M4 grow 路径依赖）。
- x86_64 布局回退语义：`tls_align_up_checked` 失败时 `pre=limit` 原样保留，不得改成硬失败。
- `LDSO_R_TLS_DESC==0U` 的三处联合判空写法（jmprel 门 2577/2598、调用点门）必须在 x86 上仍编译为恒假，TLSDESC dummy getter 不得被优化警告波及。
- 宿主测试单 TU 契约：`test_ldso_units.c` 直引的 `g_host_tp`、`tls_calc_variant_i/ii`、`g_tls_mods` 必须仍为可见 static。
- tlsdesc.S 移位后 aarch64 产物字节应仅因路径无关而等价（`ldso_tlsdesc_dynamic_c` 引用不变）。
