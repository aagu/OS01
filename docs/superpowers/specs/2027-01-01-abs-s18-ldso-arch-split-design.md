# ABS-S18：`user/ldso/ldso.c` 架构解耦设计

> Task: roadmap P2 第七轮 `ABS-S18`（高优先级）。Worktree `.worktrees/abs-s18-ldso-arch-split`，分支 `feat/abs-s18-ldso-arch-split`。

## 1. 问题

`user/ldso/ldso.c`（4,493 行）内散落 14 处 `#if defined(__aarch64__)` 条件编译，连同 `user/ldso/ldso_elf.h` 2 处，把系统调用、TLS Variant I/II、`R_X86_64_*` vs `R_AARCH64_*` 重定位映射、TLSDESC、入口跳转等架构专有代码与通用 ELF 装载逻辑混写在同一 TU。

## 2. 现状清点（改动基线 fc7fece85）

| ldso.c 行 | 内容 | 去向 |
|---|---|---|
| 114 / 136 | `sysc3`/`sysc6` 内联汇编（svc vs int $0x80） | `ldso_arch_sysc3/6`，ldso.c 留薄包装 |
| 93–96 | `SYS_arch_prctl` / `OS01_ARCH_SET_FS`（仅 x86 `tp_set` 使用；`OS01_ARCH_GET_FS` 全文件无引用） | 移入 x86_64 头；`GET_FS` 属死代码，删除 |
| 871 | `ldso_tp_get/set`（tpidr_el0 vs fs:0+arch_prctl） | `ldso_arch_tp_get/set` |
| 900 / 909 | `ldso_tp_to_tcb` / `ldso_tcb_to_tp`（tp=tcb+sizeof vs tp==tcb） | `ldso_arch_tp_to_tcb` / `ldso_arch_tcb_to_tp` |
| 916 | `__ldso_tlsdesc_static/dynamic` extern | 移入 aarch64 头 |
| 1425 | `tls_calc_arch`（Variant I vs II 选择） | arch 头定义，名字不变 |
| 1571 | `ldso_tls_layout_impl` 布局分支 | `ldso_arch_tls_block_size` |
| 1599 | 线程块内 tp/TCB 摆放 | `ldso_arch_tls_place_block` |
| 1656 / 1745 | DTV 影子槽 `((void**)tp)[0/1]` | `ldso_arch_tls_dtv_install/replace` |
| 2655 | TLSDESC 重定位块 | 逻辑留 ldso.c（`apply_tls_desc_reloc`），resolver 地址经 `ldso_arch_tlsdesc_static/dynamic` 取得 |
| 4349 | `g_tls_static_used` 初值 16 vs 0 | `LDSO_ARCH_TLS_STATIC_BASE` |
| 4478 | 入口跳转 `mov sp;br` vs `movq rsp;jmp` | `ldso_arch_jump_to_entry`（noreturn） |
| ldso_elf.h 154 | `LDSO_R_*` 数值映射 | 移入两架构头（`LDSO_R_TLS_DESC` x86=0） |
| ldso_elf.h 203 | `LDSO_EM_MACHINE` | 移入两架构头 |

roadmap 问题描述中的「指令缓存同步」在代码中不存在（重定位目标被 `target_in_writable_load` 限定在可写 LOAD，无 RX 页写入，无需 ic 维护）——无代码可拆，不新增功能。

## 3. 目标结构

```
user/ldso/
├── ldso.c                    纯架构中立（0 处 __x86_64__/__aarch64__）
├── ldso_elf.h                纯架构中立（双架构原始数值无条件定义）
└── arch/
    ├── ldso_arch.h           唯一架构派发点（#if __aarch64__ / #elif __x86_64__ / #error）
    ├── x86_64/ldso_arch.h    x86_64 ABI 实现
    └── aarch64/
        ├── ldso_arch.h       aarch64 ABI 实现
        └── tlsdesc.S         （自 user/ldso/tlsdesc_aarch64.S 移入，产物路径不变）
```

### 3.1 单 TU 头文件拆分（关键决策）

架构实现以**头文件内联**进 `ldso.c` 唯一 TU，而非独立 .c：

- `hosttests/cases/test_ldso_units.c` 以 `#include "user/ldso/ldso.c"` 单 TU 方式直测 static 帮助函数（M1–M4 共 40+ 用例）；独立 TU 会切断 static 可达性并要求宿主测试改链接组。
- 现构建即单 TU（`-fPIE` + `-mgeneral-regs-only` aarch64），头内联零链接改动。
- 头内函数全部 `static`，与现状语义一致。

### 3.2 arch 头接口契约（两架构各自定义，全部 static）

```c
/* ABI 映射（宏） */
LDSO_EM_MACHINE
LDSO_R_NONE / LDSO_R_ABS64 / LDSO_R_COPY / LDSO_R_GLOB_DAT / LDSO_R_JUMP_SLOT /
LDSO_R_RELATIVE / LDSO_R_TLS_DTPMOD64 / LDSO_R_TLS_DTPOFF64 / LDSO_R_TLS_TPOFF64 /
LDSO_R_TLS_DESC / LDSO_R_IRELATIVE          /* x86_64: LDSO_R_TLS_DESC == 0U */
/* 系统调用 */
static long ldso_arch_sysc3(long n, long a, long b, long c);
static long ldso_arch_sysc6(long n, long a, long b, long c, long d, long e, long f);
/* 线程指针（OS01_HOST_TEST 下的宿主 mock 仍留 ldso.c） */
static void *ldso_arch_tp_get(void);
static void ldso_arch_tp_set(void *tp);
static os01_tcb_t *ldso_arch_tp_to_tcb(void *tp);
static void *ldso_arch_tcb_to_tp(os01_tcb_t *tcb);
/* TLS 布局 */
#define LDSO_ARCH_TLS_STATIC_BASE   /* aarch64 16ULL / x86_64 0ULL */
static bool ldso_tls_calc_arch(uint64_t *cur_off, uint64_t memsz, uint64_t align,
                               uint64_t vaddr_mod_align, int64_t *out_tpoff);
static uint64_t ldso_arch_tls_block_size(uint64_t limit, uint64_t align);
static int ldso_arch_tls_place_block(uintptr_t bstart, uintptr_t bend,
                                     uint64_t limit, uint64_t align,
                                     void **out_tp, os01_tcb_t **out_tcb);
static void ldso_arch_tls_dtv_install(void *tp, void *dtv);
static void ldso_arch_tls_dtv_replace(void *tp, void *dtv);
/* TLSDESC resolver 地址（x86_64 死分支，返回 0） */
static const void *ldso_arch_tlsdesc_static(void);
static const void *ldso_arch_tlsdesc_dynamic(void);
/* 入口交接（不返回） */
static __attribute__((noreturn)) void ldso_arch_jump_to_entry(uint64_t orig_rsp,
                                                              uint64_t entry);
```

### 3.3 排序与共享数学

共享的 TLS Variant I/II 算术（`tls_align_up_checked` / `tls_calc_variant_ii` / `tls_calc_variant_i`，现 ldso.c:1362–1419）**上移**到 arch include 之前：arch 头的 `ldso_tls_calc_arch` 要调用它们，M4 宿主测试也直接引用三者。除这一段上移外，ldso.c 其余内容顺序不动。

### 3.4 TLSDESC 处理

装载逻辑（查 `g_tls_mods`、`dso_alloc_tlsdesc` 池分配）留在 ldso.c 新 static 函数：

```c
static int apply_tls_desc_reloc(dso_img_t *d, uint64_t off, uint64_t desc_value,
                                dso_img_t *target_dso);   /* 0=已写 / 98 / 99 */
```

调用点（原 2655 块）：

```c
if (LDSO_R_TLS_DESC != 0U && rtype == LDSO_R_TLS_DESC) {
    int rc2 = apply_tls_desc_reloc(d, off,
                                   (uint64_t)((int64_t)sym_val + rel->r_addend),
                                   target_dso);
    if (rc2 != 0)
        return rc2;
    continue;
}
```

x86_64 头提供返回 0 的 dummy getter，使调用链在任意优化级别链接安全（不依赖常量折叠消符号引用）；x86_64 上该分支因 `LDSO_R_TLS_DESC == 0U` 恒假。

### 3.5 测试基建条件保留在 ldso.c

`OS01_HOST_TEST` 是宿主测试基建条件，不是架构耦合，保留在 ldso.c（tp mock、OS 包装器、静态断言、dlfcn include）。tp 访问在 ldso.c 内：

```c
#ifdef OS01_HOST_TEST
（g_host_tp mock 原样保留）
#else
static void *ldso_tp_get(void) { return ldso_arch_tp_get(); }
static void ldso_tp_set(void *tp) { ldso_arch_tp_set(tp); }
#endif
```

## 4. 行为保持承诺

逐条将原条件编译两个分支的语义原样搬入对应架构头（含 aarch64 的 `limit<16→16` 钳制、`tp[1]=NULL` 仅 install 写、x86 布局回退 `pre=limit`、`tp_to_tcb` 判空）。`tlsdesc_aarch64.S` 仅移路径，内容不变；`ldso_tlsdesc_dynamic_c`（被 .S 调用）留 ldso.c。

## 5. 验收

1. `grep -rn "__x86_64__\|__aarch64__" user/ldso/ldso.c` 归 0（`ldso_elf.h` 同步归 0）。
2. `make test-host` 全绿（含 `test_ldso_units` M1–M4 宿主单测）。
3. `make test-static` 绿（含 USER_ARTIFACTS 编译审计与 debt 审计）。
4. x86 QEMU E2E：`make OS01_SYSTEST=1 test-syscall`（systest 套件含 `exec_dyn_m1..m4`、`exec_dyn_link*`、`exec_dyn_libc/hole`、`exec_date_dyn`）。
5. aarch64 QEMU E2E：`make test-aarch64 MODE=systest`（`qemutests/aarch64_systest.py` 必含 `exec_dyn_m1..m4`）。
6. 文档同步：roadmap P2 计数与 ABS-S18 行闭环、changelog、report。
