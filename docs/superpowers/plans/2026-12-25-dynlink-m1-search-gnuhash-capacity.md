# 动态链接器演进 M1（`DYNLINK-M1`）实施计划

> 日期：2026-12-25  
> 状态：Approved（Rev 2 — 已通过独立评审）  
> 关联设计规格：[`docs/superpowers/specs/2026-12-25-dynlink-m1-search-gnuhash-capacity-design.md`](../specs/2026-12-25-dynlink-m1-search-gnuhash-capacity-design.md)  
> 关联路线图：[`docs/roadmap.md`](../../roadmap.md#动态链接器演进dynlink-m1--m4)

## 1. 任务拆解总览

本计划将 `DYNLINK-M1` 拆分为 6 个可独立验证的实施任务，按“内核校验 → `ld.so` 核心重构 → 宿主单测 → E2E 夹具与根文件系统 → 双架构构建与 QEMU 验收”顺序推进：

| 任务 | 核心改动 | 涉及文件 | 对应验证 |
|---|---|---|---|
| **Task 1** | 内核 ELF 动态段上限、标签白名单与 `DT_GNU_HASH` 只读表校验 | `kernel/include/fs/elf.h`, `kernel/include/fs/elf_pie.h`, `kernel/include/arch/x86_64/elf_pie.h`, `kernel/fs/elf_pie.c` | `test_elf_load_4k`（含新增 M1 用例） |
| **Task 2** | `ld.so` 动态容量重构（按页 `mmap` 扩容 + 索引引用 + 移除 `dso_img_t` 栈拷贝 + 有界 `envp` + 零拷贝符号名） | `user/ldso/ldso_elf.h`, `user/ldso/ldso.c` | `test_ldso_units` 回归 + 扩容单测 |
| **Task 3** | `ld.so` 完整 `DT_GNU_HASH` 解析、P1 校验、禁写区与查表 | `user/ldso/ldso.c` | `test_ldso_units` GNU hash 单测 |
| **Task 4** | `ld.so` 相对 `DT_NEEDED` 搜索路径、`$ORIGIN`、`AT_SECURE` 与 `(dev, ino)`/`SONAME` 去重 | `user/ldso/ldso.c` | `test_ldso_units` 搜索与去重单测 |
| **Task 5** | 宿主单元测试全量补齐（`test_elf_load_4k` + `test_ldso_units`） | `hosttests/cases/test_elf_load_4k.c`, `hosttests/cases/test_ldso_units.c` | `make test-host`（含 `HOST_SANITIZE=1`） |
| **Task 6** | M1 E2E 夹具（10 共享库 + GNU/SYSV/both + `$ORIGIN` + `LD_LIBRARY_PATH` + 去重）、校验脚本与双架构 QEMU 验收 | `user/systest/fixtures/*`, `user/systest/test_interp.c`, `user/Makefile`, `mk/components/user.mk`, `config/rootfs.mk`, `tools/tests/check_interp_fixture.py`, `qemutests/aarch64_systest.py`, `qemutests/run_test.py` | 双架构 `x86_64-clang` & `aarch64-clang` 构建 + `systest` `interp` 套件全绿 |

---

## 2. 逐任务详细设计

### Task 1：内核 `elf_pie` 支持 `DT_RPATH`/`DT_RUNPATH`、`DT_GNU_HASH` 校验与容量对齐

**修改文件**：
- `kernel/include/fs/elf.h`
  - 新增 `#define DT_RPATH 15` 与 `#define DT_RUNPATH 29`（放在 `DT_SYMENT` / `DT_REL` 附近）。
- `kernel/include/fs/elf_pie.h`
  - 将 `#define ELF_PIE_MAX_NEEDED 8U` 改为 `64U`。
- `kernel/include/arch/x86_64/elf_pie.h`
  - 将 `#define X86_ELF_PIE_MAX_DYN 64U` 改为 `256U`（与 `kernel/arch/aarch64/fs/user_elf.c` 的 `256U` 一致）。
- `kernel/fs/elf_pie.c`
  - 标志位枚举新增 `DYN_RPATH`、`DYN_RUNPATH`；`struct pie_dyn`（`elf_pie.c:228`）新增 `uint64_t gnu_hash_va;`。
  - `pie_dyn_tag()`：
    - `DT_GNU_HASH`：若 `d->seen & DYN_GNU_HASH` 返回 `-ENOEXEC`，否则置位并记录 `d->gnu_hash_va = val`。
    - `DT_RPATH` / `DT_RUNPATH`：若 `!interp_dyn` 返回 `-ENOEXEC`；若重复出现返回 `-ENOEXEC`；否则置位。
  - 新增静态辅助函数：
    `static int pie_gnu_hash_in_ro(const elf64_phdr_t *phdrs, uint16_t phnum, uint64_t gnu_hash_va, elf_pie_read_fn read, void *ctx, uint64_t *out_nsyms)`：
    1. 校验 `gnu_hash_va != 0 && (gnu_hash_va & 7ULL) == 0`（8 字节对齐）。
    2. 调用 `pie_find_load(phdrs, phnum, gnu_hash_va, 16, &ld, &off)`，要求 `(ld->p_flags & PF_W) == 0`，通过 `read(ctx, ...)` 读出 16 字节头 `uint32_t hdr[4]`（`nbuckets, symoffset, bloom_size, bloom_shift`）。
    3. 校验：`nbuckets > 0 && nbuckets <= ELF_PIE_MAX_RELA`、`symoffset >= 1 && symoffset <= ELF_PIE_MAX_RELA`、`bloom_size > 0 && bloom_size <= ELF_PIE_MAX_RELA && (bloom_size & (bloom_size - 1U)) == 0`、`bloom_shift < 64U`。
    4. 防溢出计算 `prefix_sz = 16ULL + (uint64_t)bloom_size * 8ULL + (uint64_t)nbuckets * 4ULL`，确认 `[gnu_hash_va, gnu_hash_va + prefix_sz)` 完整落在 `ld` 文件覆盖区（`off + prefix_sz <= ld->p_filesz`）。
    5. 用固定栈缓冲 `uint32_t buf[64]`（256 字节，确保总栈帧远小于 `-Wframe-larger-than=512`）分块读取 `buckets[0..nbuckets-1]`，检查每个非零桶 `b >= symoffset && b < ELF_PIE_MAX_RELA`，并求最大非零值 `max_sym`。
    6. 若 `max_sym == 0`：`*out_nsyms = symoffset`，返回 `0`。
    7. 否则从 `chain_va = gnu_hash_va + prefix_sz + (uint64_t)(max_sym - symoffset) * 4ULL` 开始，以 `max_walk = min(ELF_PIE_MAX_RELA - max_sym, 剩余 RO PT_LOAD 32-bit 项数)` 为硬上界，分块读入 `buf[64]` 查找 `(word & 1U) != 0`；找到后得 `*out_nsyms = max_sym + walked + 1ULL`，校验整个表尾仍在 `ld` 文件覆盖区内；若越界或未找到终止位返回 `-ENOEXEC`。
  - 修改 `pie_tables_in_ro(const elf64_phdr_t *phdrs, uint16_t phnum, const struct pie_dyn *d, elf_pie_read_fn read, void *ctx)`（`elf_pie.c:493`）：
    - 要求 `(d->seen & DYN_SYMTAB) && d->symtab_va != 0 && d->syment == 24`，且 `(d->seen & (DYN_HASH | DYN_GNU_HASH)) != 0`。
    - 若 `DYN_HASH` 存在，沿用原 SYSV 校验得 `sysv_nsyms`；若 `DYN_GNU_HASH` 存在，调用 `pie_gnu_hash_in_ro(phdrs, phnum, d->gnu_hash_va, read, ctx, &gnu_nsyms)`。
    - 取 `nsyms = max(sysv_nsyms, gnu_nsyms)`（必 `>= 1`），校验 `[symtab_va, symtab_va + nsyms * 24)` 落在无 `PF_W` `PT_LOAD` 内。

**验收门禁**：
- 内核编译零告警（特别确认 `-Wframe-larger-than=512` 与 `-Werror` 双架构均通过）。
- `test_elf_load_4k` 全部旧用例零回归。

---

### Task 2：`ld.so` 动态容量管理、原生 `fstat` 封装与零拷贝符号名

**修改文件**：
- `user/ldso/ldso_elf.h`
  - 新增 `DT_RPATH = 15`、`DT_RUNPATH = 29`、`AT_SECURE = 23`、`AT_EXECFN = 31`。
- `user/ldso/ldso.c`
  - 新增常量：
    - `LDSO_MAX_LIBS = 256U`（原 `8U`）
    - `LDSO_NEEDED_MAX = 64U`（原 `8U`）
    - `LDSO_DYN_MAX = 256U`（原 `128U`）
    - `LDSO_PENDING_MAX = 2048U`
    - `LDSO_PATH_MAX = 256U`（原 `160U`）
    - `LDSO_ENVP_MAX = 256U`
    - `SYS_fstat = 17L`
  - 定义 `ldso_stat_t`（与 `libc/include/sys/stat.h` 144 字节 `struct stat` 对齐，`st_dev` @ 0、`st_ino` @ 8，`uint8_t pad[128]`），加 `_Static_assert(sizeof(ldso_stat_t) == 144, ...)`。
  - 薄封装 `ldso_mmap_anon(size_t bytes)`、`ldso_munmap(void *p, size_t bytes)`、`ldso_fstat(int fd, ldso_stat_t *st)`：
    - freestanding 路径直接走 `sysc6(SYS_mmap, ...)` / `sysc3(SYS_munmap, ...)` / `sysc3(SYS_fstat, ...)`。
    - `#ifdef OS01_HOST_TEST` 路径使用宿主 `calloc`/`free`（避免 `#include <sys/mman.h>` 与 `hosttests/mk/common.mk` 中的 `LIBC_INC` 头文件冲突），并允许测试注入 `open`/`fstat` 桩函数。
  - 将静态数组重构为按页 `mmap` 动态数组：
    - `static dso_img_t *g_dso; static uint32_t g_dso_cap; static uint32_t g_ndso;`（`dso_table_ensure(uint32_t need)`，初值 16，翻倍扩容至 `1 + LDSO_MAX_LIBS`）。
    - `dso_img_t` 内嵌 `char path[LDSO_PATH_MAX]`、`char soname[LDSO_PATH_MAX]`、`uint64_t st_dev, st_ino`、`uint64_t needed_off[LDSO_NEEDED_MAX]`、`uint32_t phdr_off, phdr_num`、`uint64_t rpath_off, runpath_off`、`bool has_rpath, has_runpath, has_soname`。
    - `static elf64_phdr_t *g_phdr_pool; static uint32_t g_phdr_cap, g_phdr_len;`（`phdr_pool_append()` 按需追加，不再静态预留 `256 * 128` 项）。
    - `typedef struct { char name[LDSO_PATH_MAX]; uint32_t req_idx; } pending_item_t;` + `g_pending`（初值 32，翻倍扩容至 `LDSO_PENDING_MAX = 2048U`）。
  - **强制索引引用与消除 `dso_img_t` 栈拷贝**：
    - `queue_needed(uint32_t req_idx)`、`load_lib(const char *name, uint32_t req_idx)` 等均按 `uint32_t` 索引访问 `g_dso[idx]`，避免 `dso_table_ensure()` 扩容后悬垂指针。
    - 移除 `t2_run()` 中两处 `dso_img_t tmp = ...` 按值栈拷贝（原 `user/ldso/ldso.c:1334,1355`），改为按索引原位传递 `req_idx`，避免在 `dso_img_t` 增至 ~1.3 KiB 后占用 ~2.5 KiB 栈帧。
  - **有界栈遍历**：`auxv` 与 `envp` 扫描均受 `LDSO_ENVP_MAX` 约束；提取 `argv[0]` 前严格检查 `argc > 0 && argv[0] != NULL`。
  - **零拷贝符号名**：重构 `sym_name_of()`，校验 `rsym < d->nsyms` 且 `st_name < d->strsz`，在 `strsz` 窗口内扫描确认非空且含 NUL 终止符，直接返回 `const char *` 指针（移除 `LDSO_NAME_MAX = 64U` 截断限制）。

---

### Task 3：`ld.so` 完整 `DT_GNU_HASH` 解析、P1 校验、禁写区与查表

**修改文件**：`user/ldso/ldso.c`
- `dso_img_t` 扩展字段：
  - `uint64_t gnu_hash_raw, gnu_hash_bytes, gnu_nsyms, nsyms;`
  - `uint32_t gnu_nbuckets, gnu_symoffset, gnu_bloom_size, gnu_bloom_shift;`
- `scan_dynamic()`：
  - 移除 `reject_gnu_hash` 参数；统一接受 `DT_GNU_HASH`（不允许重复）、`DT_SONAME`、`DT_RPATH`、`DT_RUNPATH`。
  - 共享库至少具备 `hash_raw != 0 || gnu_hash_raw != 0`。
- 新增 `init_gnu_hash_header(dso_img_t *d, const elf64_phdr_t *ph, uint16_t phnum)`：
  - 校验 `gnu_hash_raw != 0 && (gnu_hash_raw & 7ULL) == 0` 且 16 字节头在可读 `PT_LOAD` 内。
  - 校验 `nbuckets`、`symoffset >= 1`、`bloom_size`（2 的幂）、`bloom_shift < 64` 均在 `LDSO_SCOPE_BOUND` 内。
  - 防溢出计算 `prefix_bytes = 16 + bloom_size * 8 + nbuckets * 4`，校验完整落在可读 `PT_LOAD` 内。
  - 遍历 `buckets[0..nbuckets-1]`，校验每个非零桶 `b >= symoffset && b < LDSO_SCOPE_BOUND`，记录 `max_sym`；若 `max_sym == 0` 则 `gnu_nsyms = symoffset`、`gnu_hash_bytes = prefix_bytes`，否则沿 `chains` 逐步校验可读性直到 `(val & 1u) != 0`（受 `LDSO_SCOPE_BOUND` 限制），计算 `gnu_nsyms` 与 `gnu_hash_bytes`。
  - 校验 `d->symtab_raw` 覆盖 `gnu_nsyms * LDSO_SYMENT`。
- 新增 `init_hash_tables()` 统一调度 SYSV / GNU 校验，设置 `d->nsyms = max(d->nchain, d->gnu_nsyms)`。
- `build_guards()`：`GUARD_MAX` 升至 `8U`，将 `[gnu_hash_raw, gnu_hash_raw + gnu_hash_bytes)` 加入禁写区；`SYMTAB` 禁写区大小改为 `d->nsyms * d->syment`。
- `lookup_in_dso()`：
  - 新增 `gnu_hash_str(const char *s)`（`h = 5381; h = (h << 5) + h + (uint8_t)c`）。
  - 若 `d->gnu_nbuckets > 0` 走 GNU hash 路径：用 `lds_copy` 读 64-bit Bloom word（无对齐 UB），过滤未命中；查 `idx = buckets[h % nbuckets]`，显式校验 `if (idx == 0U || idx < d->gnu_symoffset || idx >= d->gnu_nsyms) return false;`；沿 `chains[idx - symoffset]` 遍历比对高 31 位哈希与符号名，检查 `STB_GLOBAL`/`STB_WEAK` 与 `st_shndx != SHN_UNDEF`。
  - 否则回退 SYSV `DT_HASH` 路径。

---

### Task 4：`ld.so` 相对 `DT_NEEDED` 搜索路径、`$ORIGIN`、`AT_SECURE` 与去重

**修改文件**：`user/ldso/ldso.c`
- **环境与启动路径提取（`interp_probe_main(uint64_t orig_rsp)`，`user/ldso/ldso.c:1400`）**：
  - 在初始栈解析中提取：
    - `g_secure = (auxv_get(sp, AT_SECURE, 0) != 0)`。
    - `g_ld_library_path`：仅当 `!g_secure` 时从 `envp` 中查找 `LD_LIBRARY_PATH=`（受 `LDSO_ENVP_MAX` 限制）。
    - 主镜像 `g_dso[0].path`：优先取 `auxv_get(sp, AT_EXECFN, 0)`（非空字符串），否则在 `argc > 0 && argv[0] != NULL` 时取 `argv[0]`。
- **`$ORIGIN` 展开辅助函数 `expand_search_dir(const char *dir, size_t dir_len, const char *origin_path, char *out, size_t out_cap)`**：
  - 从 `origin_path` 提取最后一个 `'/'` 前的目录作为 `origin_dir`（若无 `'/'` 则无有效 `origin_dir`，遇到 `$ORIGIN`/`${ORIGIN}` 时返回 `false` 跳过该候选目录）。
  - 仅在开头或 `'/'` 后展开 `$ORIGIN`（后接 `'\0'` 或 `'/'`）与 `${ORIGIN}`；任何长度溢出返回 `false`。
- **路径搜索辅助函数 `open_needed_lib(const char *name, uint32_t req_idx, char *resolved_path, size_t resolved_cap)`**：
  - 若 `name` 含 `'/'`：直接 `open(name, O_RDONLY)`。
  - 若 `name` 不含 `'/'`：按顺序尝试：
    1. `g_dso[req_idx]` 的 `DT_RPATH`（仅当 `!g_dso[req_idx].has_runpath`）
    2. `g_ld_library_path`（仅当非空且 `!g_secure`）
    3. `g_dso[req_idx]` 的 `DT_RUNPATH`
    4. 默认目录列表 `"/lib:/usr/lib"`
  - 每个列表按 `':'` 切分，跳过空条目，经 `expand_search_dir()` 拼接 `<expanded_dir>/<name>`（超过 `LDSO_PATH_MAX - 1` 跳过）并尝试 `open(O_RDONLY)`。
- **两级去重**：
  1. **入队前**：若 `name` 匹配已加载 DSO（`g_dso[1..g_ndso-1]`）的 `path` 或 `soname`，跳过；若 `pending` 中已存在相同绝对路径或相同 `(name, req_idx)`，跳过。
  2. **打开后**：`ldso_fstat(fd, &st)` 成功后，若 `(st.st_dev != 0 || st.st_ino != 0)` 且在 `g_dso[1..g_ndso-1]` 中命中相同 `(st_dev, st_ino)`，立即 `close(fd)` 并跳过加载；否则正常映射并记录 `st_dev`、`st_ino`、`resolved_path` 与经 `strtab` 校验的 `soname`。

---

### Task 5：宿主单元测试补齐（`test_elf_load_4k` + `test_ldso_units`）

**修改文件**：
- `hosttests/cases/test_elf_load_4k.c`
  - 新增测试用例：
    1. `interp_dyn` 主镜像仅含 `DT_GNU_HASH`（无 `DT_HASH`）接受。
    2. `interp_dyn` 主镜像同时含 `DT_HASH` + `DT_GNU_HASH` 接受。
    3. 畸形 `DT_GNU_HASH` 拒绝：`symoffset == 0`、非 8 字节对齐、`bloom_size` 非 2 的幂、`bucket < symoffset`、链无终止位、位于 `PF_W` 段、`SYMTAB` 越界。
    4. `DT_RPATH` / `DT_RUNPATH` 在 `interp_dyn` 接受、重复出现拒绝、在 static-PIE 拒绝。
    5. `DT_NEEDED` 64 条（配合 `max_dyn = 256`）接受、65 条拒绝。
- `hosttests/cases/test_ldso_units.c`
  - 适配 `g_dso` 动态表：既有直接写入 `g_dso[1]` 的单测（`test_ldso_units.c:436-480`）改为先调用 `dso_table_ensure(2)`（并做测试间状态重置）。
  - 新增单元测试：
    1. `DT_GNU_HASH`：正常查找、Bloom 未命中、同桶哈希冲突、空 buckets、畸形输入拒绝（`symoffset == 0`、非 8 字节对齐、`bloom_size == 0`/非 2 的幂、`bucket < symoffset`、无终止位链、溢出）、`build_guards()` 包含 `DT_GNU_HASH` 与 `SYMTAB`。
    2. `sym_name_of()` 长符号名（>64 字节，如 120 字节）完整匹配不截断。
    3. 搜索路径与优先级：`RPATH` vs `RUNPATH`（`RUNPATH` 屏蔽 `RPATH`）、`LD_LIBRARY_PATH` 优先级高于 `RUNPATH` 且低于 `RPATH`、`AT_SECURE != 0` 忽略 `LD_LIBRARY_PATH`、空冒号条目跳过、`$ORIGIN` / `${ORIGIN}` 展开、`argc == 0` 边界安全。
    4. 去重：`(st_dev, st_ino)` 去重、`DT_SONAME` 去重、超过 256 条相对 pending 队列经去重后正常完成不误报。
    5. 容量扩容：连续加载 >8 个（例如 16 个）模拟 DSO 触发 `dso_table_ensure()` 翻倍扩容无悬垂指针；超过 `LDSO_MAX_LIBS`（256）时安全拒绝。

**验收门禁**：
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_ldso_units`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_elf_load_4k`
- `HOST_SANITIZE=1`（ASan + UBSan）下上述两项全部通过。

---

### Task 6：M1 E2E 夹具、校验脚本与双架构 QEMU 验收

**新增/修改文件**：
- `tools/tests/check_interp_fixture.py`
  - `DT_WHITELIST` 新增 `"RPATH"`、`"RUNPATH"`（`"GNU_HASH"` 已存在）。
  - 新增 `--dynm1` / `--libm1` 等结构检查参数，断言 M1 主镜像与库具备 `DT_GNU_HASH`（部分库 GNU-only、部分 `--hash-style=both`、部分 SYSV-only）、相对 `DT_NEEDED`、`DT_RUNPATH`（含 `$ORIGIN`），以及 `libm1_0.so` 携带绝对 `DT_NEEDED=/lib/libm1_9.so` 而 `dyn_m1` 携带相对 `DT_NEEDED=libm1_9.so`。
- `user/systest/fixtures/` 新增 M1 夹具源码：
  - `m1_lib_gen.c`（通过宏 `-DM1_LIB_ID=0..9` 编译出 10 个轻量共享库 `libm1_0.so` .. `libm1_9.so`，全部使用**裸名** `-soname libm1_X.so` 以生成相对 `DT_NEEDED`）：
    - `libm1_0.so` ~ `libm1_5.so`：`--hash-style=gnu`，放于 `/lib`，由相对 `DT_NEEDED` 默认目录查找；
    - `libm1_6.so`、`libm1_7.so`：`--hash-style=both`，放于 `/opt/test/m1lib`，通过 `DT_RUNPATH` 查找；
    - `libm1_8.so`：`--hash-style=sysv`，放于 `/opt/test/m1env`，通过 `LD_LIBRARY_PATH=/opt/test/m1env` 查找；
    - `libm1_9.so`：`--hash-style=gnu`，放于 `/lib`（`-soname libm1_9.so`），同时编译一个**仅链接期使用、不进 rootfs 的桩库** `libm1_9_abs.so`（仿 `T2_ABSENT_SO`/`T2_BADRAW_SO` 模式，`-soname /lib/libm1_9.so`）：`dyn_m1` 链接 `libm1_9.so`（产生相对 `DT_NEEDED=libm1_9.so`），`libm1_0.so` 链接 `libm1_9_abs.so`（产生绝对 `DT_NEEDED=/lib/libm1_9.so`），从而在运行时真正触发 `(st_dev, st_ino)` 跨路径去重并验证静态计数器单实例地址一致；
    - 其中一个库导出长度 >80 字节的符号名，验证长符号名解析。
  - `dyn_m1.c`：动态链接上述 10 个共享库，链接参数显式使用 `--hash-style=gnu --enable-new-dtags -rpath '$$ORIGIN/../opt/test/m1lib'`（Make 双 `$$` 转义 + 单引号防止 `$ORIGIN` 被提前展开，`--enable-new-dtags` 确保确定性生成 `DT_RUNPATH`），校验全部 10 个库的返回值与 `libm1_9.so` 去重单实例地址一致后返回 `0`。
- `user/Makefile`：
  - 定义 `M1_FIXTURES`（`dyn_m1.elf` 与 `libm1_0.so` .. `libm1_9.so`）与链接期桩 `libm1_9_abs.so`；将 `$(M1_FIXTURES)` 同时加入 `all:`（`user/Makefile:539`）与 `$(INTERP_CHECK_STAMP)`（`user/Makefile:524`）依赖。
- `mk/components/user.mk` 与 `config/rootfs.mk`：
  - `mk/components/user.mk`：`USER_INTERP_FIXTURES_COMMON` 加入 `dyn_m1.elf` 与 `libm1_0.so` .. `libm1_9.so`（双架构自动复用）。
  - `config/rootfs.mk`：`ROOTFS_DIRS` 显式补充 `/opt/test/m1lib /opt/test/m1env`；`ROOTFS_INTERP_FILES` 显式映射目标路径：
    - `/bin/dyn_m1=$(USER_ARTIFACT_DIR)/dyn_m1.elf:0755`
    - `/lib/libm1_0.so` .. `/lib/libm1_5.so`、`/lib/libm1_9.so`
    - `/opt/test/m1lib/libm1_6.so=$(USER_ARTIFACT_DIR)/libm1_6.so:0755`
    - `/opt/test/m1lib/libm1_7.so=$(USER_ARTIFACT_DIR)/libm1_7.so:0755`
    - `/opt/test/m1env/libm1_8.so=$(USER_ARTIFACT_DIR)/libm1_8.so:0755`
- `user/systest/test_interp.c`、`qemutests/aarch64_systest.py`、`qemutests/run_test.py`：
  - `user/systest/test_interp.c` 新增 `test_exec_dyn_m1()` 并注册 `SYSTEST_CASE_EX(interp, exec_dyn_m1, "dyn M1 search/gnuhash/10-libs rc=0", test_exec_dyn_m1, 1, 0);`，仿 `run_dyn_libc()` 显式传 `envp = { "LD_LIBRARY_PATH=/opt/test/m1env", NULL }` 执行 `/bin/dyn_m1`，断言 `rc == 0`。
  - `qemutests/aarch64_systest.py` 的 `REQUIRED_CASES` 补充 `"exec_dyn_m1"`；同步核查 `qemutests/run_test.py` 是否需要为 `x86_64` `interp` 套件追加 `exec_dyn_m1` 门禁。

**双架构验收门禁**：
1. `PROFILE=x86_64-clang`：`OS01_SYSTEST=1` 全量构建（`lib`、`kernel`、`uefi`、`user`、`image`）、`check-test-catalog`、`audit_libc_api.py`、QEMU 运行 `systest` `interp` 套件（T1–T3 + `exec_dyn_m1` 全绿）。
2. `PROFILE=aarch64-clang`：`OS01_SYSTEST=1` 全量构建（`lib`、`kernel`、`uefi`、`user`、`image`）、QEMU 运行 `systest` `interp` 套件（T1–T3 + `exec_dyn_m1` 全绿）。
3. 导出 `git format-patch` 补丁包与 `APPLY.md`（若按完整交付交付）。

---

## 3. 风险控制与回滚点

- **Clang 14 构建约束**：容器内使用 Debian `clang 14.0.6` / `ld.lld 14.0.6`，新增测试夹具与 `ld.so` 代码不使用 C23 语法，严格符合 C11 + `-Wall -Wextra -Werror`。
- **外部缓存依赖**：构建 `test-host` 或完整镜像若涉及远端包拉取，使用 `TMPDIR=/tmp` 且避免触发无必要的包重建。
- **零回归原则**：每完成一个 Task 即运行对应 `hosttests`，确保 T1–T3 任何既有断言与退出码（91、95–99）不被破坏。
