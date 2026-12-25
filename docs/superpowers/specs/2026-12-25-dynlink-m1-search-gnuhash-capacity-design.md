# 动态链接器演进 M1（`DYNLINK-M1`）：搜索路径、`DT_GNU_HASH` 与容量解除设计

> 日期：2026-12-25  
> 状态：Approved（Rev 2 — 已通过独立评审）  
> 关联路线图：[`docs/roadmap.md`](../../roadmap.md#动态链接器演进dynlink-m1--m4)

## 1. 背景与目标

OS01 当前动态链接器（`/lib/ld.so`，T1–T4 闭环，双架构 `x86_64` / `aarch64`）存在三个阻碍实际共享库生态的基础限制：

1. `DT_NEEDED` 强制要求绝对路径（`s[0] == '/'`），拒绝标准的 `libfoo.so.1` 等相对名称，也不支持 `DT_RPATH` / `LD_LIBRARY_PATH` / `DT_RUNPATH` / 默认目录查找。
2. 符号查找仅支持 SYSV `DT_HASH`；共享库侧对 `DT_GNU_HASH` 严格拒绝（连 `--hash-style=both` 也会被拒），内核 `elf_pie.c` 的主镜像只读表校验也只认 `DT_HASH`。
3. 全局静态数组硬编码上限 `LDSO_MAX_LIBS = 8`、`LDSO_NEEDED_MAX = 8`（内核 `ELF_PIE_MAX_NEEDED = 8`），`x86_64` 内核 `X86_ELF_PIE_MAX_DYN = 64` 也限制了多依赖动态段条数，且 `LDSO_NAME_MAX = 64` 容易截断长符号名。

**M1 交付目标**（垂直切片，独立闭环）：
- 支持相对 `DT_NEEDED` 名称与标准 ELF 搜索路径（含 `$ORIGIN` 展开与 `AT_SECURE` 守卫），同时 100% 兼容既有绝对路径 `/lib/*.so` 与仓内 `SONAME` 约定。
- 支持基于 `(st_dev, st_ino)` 与 `DT_SONAME` 的共享库去重。
- 在 `ld.so` 与内核 `elf_pie.c` 中完整支持 `DT_GNU_HASH`（含 P1 级别有界校验与重定位禁写区推导），兼容 GNU-hash-only、SYSV-hash-only 与 `--hash-style=both`。
- 将 `ld.so` 的 DSO 表、`phdr` 缓存、待加载队列改为按页 `mmap` 动态扩容（安全封顶 **256 个已加载 DSO**、单镜像 `DT_NEEDED` 上限 **64**、动态段条数上限统一 **256**），并消除 64 字节符号名长度硬限。

**明确不在 M1 范围**：
- 重定位类型扩展（库 `ABS64` 非零 addend、`COPY`、弱未定义符号、`IRELATIVE`、`PT_GNU_RELRO`）、`DT_INIT_ARRAY`/`DT_FINI_ARRAY` 与 `os01_rtld_ops`（留给 **M2**）。
- `dlopen`/`dlsym`/`dlclose`（留给 **M3**）。
- 共享库 `PT_TLS` 与 `os01_tcb_t` 统一（留给 **M4**）。
- 仓内既有 `/lib/*.so` 的 `SONAME` 改名（保持现状不变）。

## 2. 内核侧变更（`kernel/fs/elf_pie.c`、`kernel/include/fs/elf_pie.h`、`kernel/include/arch/x86_64/elf_pie.h`、`kernel/include/fs/elf.h`）

### 2.1 动态标签与容量上限

1. `kernel/include/fs/elf_pie.h`：
   - `#define ELF_PIE_MAX_NEEDED 64U`（原 `8U`）。
2. `kernel/include/arch/x86_64/elf_pie.h`：
   - `#define X86_ELF_PIE_MAX_DYN 256U`（原 `64U`，与 `aarch64` `kernel/arch/aarch64/fs/user_elf.c` 的 `256U` 对齐；否则含 64 条 `DT_NEEDED` 加上其余动态标签共 ~80+ 条 `PT_DYNAMIC` 项会被 `x86_64` `pie_check_dyn_segment()` 拒绝）。
3. `kernel/include/fs/elf.h`：
   - 新增 `#define DT_RPATH 15`、`#define DT_RUNPATH 29`（若尚未定义）。
4. `kernel/fs/elf_pie.c` `pie_dyn_tag()`：
   - 新增 `DYN_RPATH`、`DYN_RUNPATH` 标志位（仅需记录出现一次、禁止重复）。
   - 仅在 `interp_dyn == true` 时接受 `DT_RPATH` 和 `DT_RUNPATH`；静态 PIE（`interp_dyn == false`）继续返回 `-ENOEXEC`。
   - `DT_GNU_HASH` 记录 `d->gnu_hash_va = val`（此前只置位 `DYN_GNU_HASH`，未保存虚拟地址）。

### 2.2 `pie_tables_in_ro()` 扩展支持 `DT_GNU_HASH`

当前 `pie_tables_in_ro()` 在 `interp_dyn && (dyn.needed > 0 || symbolic || has_jmprel)` 时强制要求 `DYN_HASH` 存在，并校验 `DT_HASH` 与 `DT_SYMTAB` 均位于只读（无 `PF_W`）的 `PT_LOAD` 内。

M1 调整为：
- 要求 `DYN_SYMTAB` 存在、`d->symtab_va != 0`、`d->syment == 24`，且 **`(d->seen & (DYN_HASH | DYN_GNU_HASH)) != 0`**（两者至少存在其一）。
- **当 `DYN_HASH` 存在时**：沿用原有逻辑读 8 字节头（`nbucket`、`nchain`），校验 `1 <= nbucket, nchain <= ELF_PIE_MAX_RELA`，校验 `hash_sz = (2 + nbucket + nchain) * 4` 落在无 `PF_W` 的 `PT_LOAD` 内，记录 `sysv_nsyms = nchain`。
- **当 `DYN_GNU_HASH` 存在时**：执行有界 GNU hash 校验（辅助函数 `pie_gnu_hash_in_ro()`）：
  1. 要求 `d->gnu_hash_va != 0` 且 **8 字节对齐**（`(d->gnu_hash_va & 7ULL) == 0`，匹配 ELF64 `.gnu.hash` 中 16 字节头紧跟 `uint64_t bloom[]` 的对齐要求，避免任何未对齐 UB）；通过 `pie_find_load()` 定位 16 字节头 `[nbuckets, symoffset, bloom_size, bloom_shift]`，要求所在 `PT_LOAD` 无 `PF_W` 且读取成功。
  2. 校验：`nbuckets > 0 && nbuckets <= ELF_PIE_MAX_RELA`、**`symoffset >= 1 && symoffset <= ELF_PIE_MAX_RELA`**（ELF64 符号表索引 `0` 固定为 `STN_UNDEF` 且不进入哈希表，要求 `symoffset >= 1` 保证空桶 `0` 与有效符号索引严格不冲突）、`bloom_size > 0 && bloom_size <= ELF_PIE_MAX_RELA && (bloom_size & (bloom_size - 1)) == 0`、`bloom_shift < 64`。
  3. 计算 `prefix_sz = 16 + bloom_size * 8 + nbuckets * 4`（防溢出），校验 `[gnu_hash_va, gnu_hash_va + prefix_sz)` 完整落在同一无 `PF_W` `PT_LOAD` 内（文件覆盖 `p_filesz`）。
  4. 分块读取 `buckets[0..nbuckets-1]`（使用栈上小缓冲 `uint32_t buf[64]` = 256 B，严守 `-Wframe-larger-than=512`），求最大非零元素 `max_sym`；对每个非零桶 `b` 校验 `b >= symoffset && b < ELF_PIE_MAX_RELA`。
  5. 若 `max_sym == 0`：合法（表示无动态导出符号），`gnu_nsyms = symoffset`（`>= 1`），`gnu_hash_sz = prefix_sz`。
  6. 若 `max_sym != 0`：从 `chain_idx = max_sym - symoffset` 起，以 `min(ELF_PIE_MAX_RELA - max_sym, 所在 RO PT_LOAD 剩余可读 32-bit 项数)` 为硬上界，分块读取 `chains` 直到找到 `(word & 1u) != 0` 的结束标记；若在上限前未见结束位，返回 `-ENOEXEC`。得到 `gnu_nsyms = max_sym + walked + 1`、`gnu_hash_sz = prefix_sz + (gnu_nsyms - symoffset) * 4`。
  7. 校验 `[gnu_hash_va, gnu_hash_va + gnu_hash_sz)` 落在无 `PF_W` `PT_LOAD` 内。
- **最终 `SYMTAB` 校验**：取 `nsyms = max(sysv_nsyms, gnu_nsyms)`（必有 `nsyms >= 1`），校验 `[symtab_va, symtab_va + nsyms * 24)` 完整落在无 `PF_W` 的 `PT_LOAD` 内。

注意：
- 对无 `PT_INTERP` 的 static-PIE 路径，行为保持 100% 不变。
- `pie_check_record()` 已强制所有 `RELATIVE` 写入目标位于 `PF_W` 且非 `PF_X` 段，因此位于无 `PF_W` 段的 `DT_GNU_HASH` 与 `DT_SYMTAB` 天然受保护，无需扩展内核侧 `pie_add_guards()`。

## 3. 用户态 `ld.so` 设计（`user/ldso/ldso_elf.h`、`user/ldso/ldso.c`）

### 3.1 新增常量与原生 syscall 封装

- `user/ldso/ldso_elf.h`：
  - 新增 `DT_RPATH = 15`、`DT_RUNPATH = 29`、`AT_SECURE = 23`、`AT_EXECFN = 31`。
- `user/ldso/ldso.c`：
  - 新增 `SYS_fstat = 17L`，并内联最小 `ldso_stat_t`（与 `libc/include/sys/stat.h` 144 字节 `struct stat` 完全同布局，读取 `offset 0: st_dev` 与 `offset 8: st_ino`，加 `_Static_assert(sizeof(ldso_stat_t) == 144)` 保证一致）。

### 3.2 动态容量管理（解除 8 库硬限）

将原先的固定静态大数组：
- `g_dso[1 + 8]`
- `g_path[1 + 8][160]`
- `g_lib_phdrs[8][128]` / `g_lib_phnum[8]`
- `pending[8][160]`
- `dso_img_t.needed_off[8]`

重构为基于 `mmap(MAP_PRIVATE | MAP_ANONYMOUS)` 的按页动态分配：
- **安全封顶常量**：
  - `LDSO_MAX_LIBS = 256U`（含主镜像最多 257 个 slot，即 `[0]` 为主镜像，`[1..256]` 为共享库）。
  - `LDSO_NEEDED_MAX = 64U`（每镜像最多 64 条 `DT_NEEDED`，与内核 `ELF_PIE_MAX_NEEDED` 对齐）。
  - `LDSO_DYN_MAX = 256U`（原 `128U`，与双架构内核 `max_dyn = 256U` 对齐）。
  - `LDSO_PENDING_MAX = 2048U`（待加载队列独立上限，与 `LDSO_MAX_LIBS` 解耦：因为相对 `DT_NEEDED` 允许不同请求者分别入队并在 `open` + `fstat` 后去重，队列总入队数可能大于最终去重后的已加载库数；仅**去重后实际加载的共享库数**受 `LDSO_MAX_LIBS = 256U` 限制）。
  - `LDSO_PATH_MAX = 256U`（原 `160U`）。
  - `LDSO_ENVP_MAX = 256U`（扫描 `envp` 与跳过 `argv`/`envp` 时的有界步数上限，消除原有 `while (*p != 0)` 无界循环，与 `libc/csu/csu.c` 有界遍历风格一致）。
- **分配器策略与指针安全**：
  - `dso_table_ensure(uint32_t need_cap)`：初始分配 16 个 `dso_img_t`（按 4 KiB 页向上取整），不足时翻倍扩容（`mmap` 新块 + `lds_copy` + `munmap` 旧块），超过 `1 + LDSO_MAX_LIBS` 时失败（exit 98）。
  - **强制索引引用**：`queue_needed()`、`load_lib()`、BFS 主循环等所有可能触发 `dso_table_ensure()` 扩容的路径，均传递整数索引 `uint32_t dso_idx` / `uint32_t req_idx` 而非 `dso_img_t *` 裸指针，彻底杜绝扩容后的悬垂指针。
  - 每个已加载共享库的 `phdr` 快照统一放入 `mmap` 管理的 `g_phdr_pool`，按实际 `eh.e_phnum` 紧凑追加（记录 `phdr_off` / `phnum`），不再按 `256 * 128 * 56 = 1.8 MiB` 静态浪费。
  - `pending` 队列改用 `mmap` 分配的条目数组（记录 `{ char name[LDSO_PATH_MAX]; uint32_t req_idx; }`，初始容量 32，按需翻倍扩容至 `LDSO_PENDING_MAX = 2048U`），这样每个待加载项都知道是谁（`req_idx`）发起了 `DT_NEEDED`，从而正确取用发起方的 `DT_RPATH` / `DT_RUNPATH` 与 `$ORIGIN`。
  - **宿主单测友好**：所有 `mmap`/`munmap`/`fstat`/`open` 调用集中在薄封装中（在 `#ifdef OS01_HOST_TEST` 下可替换为 host `mmap`/mock）；同步更新 `hosttests/cases/test_ldso_units.c` 中直接读写 `g_dso[1]` 的既有测试，改为先调用 `dso_table_ensure()` 初始化测试表。

### 3.3 完整 `DT_GNU_HASH` 解析、校验与查表

#### 数据结构扩展（`dso_img_t`）
- 保留 SYSV 字段：`hash_raw`、`nbucket`、`nchain`。
- 新增 GNU hash 字段：
  - `uint64_t gnu_hash_raw, gnu_hash_bytes;`
  - `uint32_t gnu_nbuckets, gnu_symoffset, gnu_bloom_size, gnu_bloom_shift;`
  - `uint64_t gnu_nsyms;`
  - `uint64_t nsyms;`（统一符号表项数上界：`max(nchain, gnu_nsyms)`）

#### `scan_dynamic()` 调整
- 移除 `reject_gnu_hash` 参数：对主镜像与共享库统一接受 `DT_GNU_HASH`（不允许重复出现）、`DT_SONAME`（记录 `soname_off`）、`DT_RPATH`（记录 `rpath_off`）、`DT_RUNPATH`（记录 `runpath_off`）。
- 共享库合法性条件从 `d->hash_raw == 0` 改为 `d->hash_raw == 0 && d->gnu_hash_raw == 0`（两者至少有其一）。

#### `init_gnu_hash_header(d, ph, phnum)`（P1 有界校验）
1. 校验 `d->gnu_hash_raw != 0` 且 **8 字节对齐**（`(d->gnu_hash_raw & 7ULL) == 0`），校验 16 字节头在可读 `PT_LOAD` 内。
2. 校验 `nbuckets > 0 && nbuckets <= LDSO_SCOPE_BOUND`、**`symoffset >= 1 && symoffset <= LDSO_SCOPE_BOUND`**、`bloom_size > 0 && bloom_size <= LDSO_SCOPE_BOUND && (bloom_size & (bloom_size - 1)) == 0`、`bloom_shift < 64`。
3. 防溢出计算 `bloom_bytes = bloom_size * 8`、`buckets_bytes = nbuckets * 4`、`prefix_bytes = 16 + bloom_bytes + buckets_bytes`，校验 `[gnu_hash_raw, gnu_hash_raw + prefix_bytes)` 完整落在可读 `PT_LOAD` 内。
4. 遍历 `buckets[0..nbuckets-1]` 求 `max_sym`，并对每个非零桶校验 `b >= symoffset && b < LDSO_SCOPE_BOUND`：
   - 若 `max_sym == 0`：`gnu_nsyms = symoffset`（`>= 1`），`gnu_hash_bytes = prefix_bytes`。
   - 否则从 `idx = max_sym` 起逐步校验 `chains[idx - symoffset]` 的 4 字节落在可读 `PT_LOAD` 内并读出 `val`，直到 `(val & 1u) != 0` 或步数超 `LDSO_SCOPE_BOUND`（超限返回 `false`）。最终 `gnu_nsyms = idx + 1`，`gnu_hash_bytes = prefix_bytes + (gnu_nsyms - symoffset) * 4`。
5. 校验 `d->syment == LDSO_SYMENT`，且校验 `d->symtab_raw` 覆盖 `gnu_nsyms * 24` 字节。
6. `init_hash_tables(d, ph, phnum)`：若 `hash_raw != 0` 调用 `init_hash_header()`；若 `gnu_hash_raw != 0` 调用 `init_gnu_hash_header()`；两者至少成功一个，设置 `d->nsyms = max(d->nchain, d->gnu_nsyms)`（必有 `d->nsyms >= 1`）。

#### 禁写区更新（`build_guards()`）
- `GUARD_MAX` 从 `7U` 升至 `8U`：若 `d->gnu_hash_raw != 0 && d->gnu_hash_bytes > 0`，将 `[gnu_hash_raw, gnu_hash_raw + gnu_hash_bytes)` 加入禁写区；`SYMTAB` 禁写区使用 `d->nsyms * d->syment`。

#### 符号查找（`lookup_in_dso()`）
- 优先使用 `DT_GNU_HASH`（若 `d->gnu_nbuckets > 0`）：
  - `gnu_hash(name)`：`uint32_t h = 5381; for (...) h = (h << 5) + h + c;`
  - Bloom filter 判定：用 `lds_copy(&word, bloom_ptr + word_idx * 8, sizeof(uint64_t))` 安全读取 `word = bloom[(h / 64) & (bloom_size - 1)]`（无对齐 UB，兼容 UBSan），`mask = (1ULL << (h & 63)) | (1ULL << ((h >> bloom_shift) & 63))`，若 `(word & mask) != mask` 直接返回 `false`。
  - `idx = buckets[h % nbuckets]`，显式判定 `if (idx == 0U || idx < d->gnu_symoffset || idx >= d->gnu_nsyms) return false;`。
  - 沿 `chains[idx - symoffset]` 遍历（步数受 `d->gnu_nsyms` 限制）：先比 `(chain_val & ~1u) == (h & ~1u)`，命中后再做 `strtab_name_eq()`，检查 `STB_GLOBAL || STB_WEAK` 且 `st_shndx != SHN_UNDEF`，返回 `SHN_ABS ? st_value : bias + st_value`；遇到 `(chain_val & 1u) != 0` 停止。
- 若无 `DT_GNU_HASH` 则回退原有 SYSV `DT_HASH` 逻辑。
- **符号名提取解除 64 字节上限**：将 `sym_name_of()` 改为校验 `rsym < d->nsyms` 及 `st_name < d->strsz` 并在 `strsz` 窗口内验证存在非空 NUL 终止串，直接返回 `const char *` 指向 `strtab + st_name`（零拷贝、无 64 字节截断）。

### 3.4 `DT_NEEDED` 搜索路径、`$ORIGIN` 与去重

#### 搜索顺序（对不含 `'/'` 的 `needed` 名称）
对由 `requester = &g_dso[req_idx]` 发起的 `DT_NEEDED` 名称 `name`：
1. 若 `name` 包含 `'/'`（如 `/lib/libc.so` 或 `./foo.so`）：直接以 `name` 为唯一候选路径打开（保持现有绝对路径语义不变）。
2. 若 `name` 不含 `'/'`（如 `libfoo.so.1`）：按标准 ELF 顺序拼接候选路径 `<dir>/<name>` 并依次尝试 `open(O_RDONLY)`：
   1. `requester` 的 `DT_RPATH`（**仅当 `requester` 不含 `DT_RUNPATH` 时**）。
   2. 环境变量 `LD_LIBRARY_PATH`（从启动栈 `envp` 有界扫描提取，步数上限 `LDSO_ENVP_MAX`；若 `auxv_get(sp, AT_SECURE, 0) != 0` 则跳过；当前内核未发射 `AT_SECURE`，默认视为 `0`）。
   3. `requester` 的 `DT_RUNPATH`。
   4. 默认系统目录：`/lib`、`/usr/lib`。
3. 路径列表解析规则：
   - 冒号 `:` 分隔；**空条目直接跳过**（不隐式搜索当前工作目录 `.`，避免路径劫持）。
   - 支持 `$ORIGIN` 与 `${ORIGIN}` 展开（仅在 token 开头或 `/` 边界展开，替换值取自 `requester` 的目录部分 `origin_dir`）：
     - 共享库的 `origin_dir` 取自其已打开路径的最后一个 `'/'` 之前部分（若为根目录 `/` 则为 `"/"`）。
     - 主镜像（`g_dso[0]`）的 `origin_dir` 优先取 `AT_EXECFN`，若内核未提供（当前 `x86_64`/`aarch64` 内核均未发射 `AT_EXECFN`）则回退 `argv[0]`（严格守卫 `argc > 0 && argv[0] != NULL` 且仅当 `argv[0]` 含 `'/'`）；若均无 `'/'` 则含 `$ORIGIN` 的条目安全跳过。
   - 拼接结果长度 `>= LDSO_PATH_MAX` 时跳过该候选条目继续尝试下一条目；全部候选均打开失败时打印 `[LDSO-ERR-OPEN]` 并 `exit(95)`。

#### 去重规则（避免重复加载与菱形依赖冲突）
1. **入队前（快速去重）**：
   - 若 `name` 与已加载 DSO 的 `path`、`requested_name` 或 `soname`（经 `strtab` 边界校验）匹配，直接跳过。
   - 若 `pending` 队列中已有相同绝对路径，直接去重；对于相对路径，因为不同请求者的 `RUNPATH` 可能不同，允许按 `(name, req_idx)` 入队（若队列中已有相同 `(name, req_idx)` 则跳过），交由打开后的 `(dev, ino)` 去重兜底。
2. **打开后（权威去重）**：
   - `open` 成功后立即调用 `SYS_fstat(fd, &st)`；若成功且 `(st.st_dev != 0 || st.st_ino != 0)`，在 `g_dso[1..g_ndso-1]` 中检查是否已存在相同 `(st_dev, st_ino)`。若命中，说明是同一底层文件（例如 `/lib/libc.so` 与 `libc.so`、或硬/软链接指向同一文件），立即 `close(fd)` 并跳过加载。
   - 加载完成后记录该 DSO 的 `st_dev`、`st_ino`、解析路径 `path`、以及经 `strtab` 校验过的 `soname`。

## 4. 风险与边界核查

- **向后兼容**：既有 T1（`dyn_exec`）、T2（`dyn_link` / `dyn_link_missing` / `dyn_link_gnuabi` / `dyn_link_baddyn`）、T3（`dyn_libc` / `dyn_hole`）、以及 `libc.so`/`libm.so`/`libgfx.so`/`libwm.so`/`libgui.so` 均使用绝对路径 `DT_NEEDED` 和 SYSV `DT_HASH`，所有路径与退出码（91、95–99）完全保持兼容。
- **现有校验脚本适配**：`tools/tests/check_interp_fixture.py` 的 `DT_WHITELIST` 需补充 `DT_RPATH`（`15`）与 `DT_RUNPATH`（`29`）；旧 T2 夹具既有断言保持不变，新增 M1 夹具通过独立检查项验证 `DT_GNU_HASH`、相对 `DT_NEEDED` 与 `DT_RUNPATH`。
- **内核栈帧限制**：`kernel/fs/elf_pie.c` 中 `pie_gnu_hash_in_ro()` 使用固定小栈缓冲（`uint32_t buf[64]` = 256 B，总栈帧 `< 384 B`），不触发 `-Wframe-larger-than=512`，也无需 `kmalloc`。
- **双架构一致**：`kernel/fs/elf_pie.c` 与 `user/ldso/ldso.c` 均为架构无关逻辑（仅 `sysc3`/`sysc6` 有 `#if defined(__aarch64__)`），`SYS_fstat = 17` 和 144 字节 `struct stat` 在 `x86_64` 与 `aarch64` 完全一致；`config/rootfs.mk` 与 `mk/components/image.mk` 共用 `ROOTFS_INTERP_FILES` / `USER_INTERP_FIXTURES`，新增 M1 夹具只需加入共用清单即可覆盖双架构镜像。

## 5. 验收标准

1. **宿主单测（`make test-host`）**：
   - `test_ldso_units` 新增并全部通过：`DT_GNU_HASH`（正常查表、Bloom 未命中、链冲突、空 buckets、畸形 `symoffset == 0`/非 8 字节对齐/畸形 `bloom_size`/越界 `bucket`/无终止位 `chain`/溢出拒绝）、搜索顺序（`RPATH` vs `RUNPATH` vs `LD_LIBRARY_PATH` vs `/lib:/usr/lib`）、`$ORIGIN` 展开（含 `argc == 0` 边界）、`AT_SECURE` 忽略 `LD_LIBRARY_PATH`、`(dev, ino)` 与 `SONAME` 去重、超过 8 个库（如 16 个库）动态扩容与上限拒绝、>256 条相对 pending 队列去重不误报。
   - `test_elf_load_4k` 新增并全部通过：主镜像 `DT_GNU_HASH`-only 接受、`DT_HASH + DT_GNU_HASH` 接受、畸形 `DT_GNU_HASH`（`symoffset == 0`/非 8 字节对齐/越界/无终止/位于 RW 段）拒绝、`DT_RPATH`/`DT_RUNPATH` 在 `interp_dyn` 接受而在 static-PIE 拒绝、`DT_NEEDED` 64 条接受（双架构均通过 `max_dyn = 256`）/ 65 条拒绝。
2. **双架构构建与审计**：
   - `PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang` 的 `lib`、内核、UEFI、`OS01_SYSTEST=1 user`、`check-test-catalog`、`audit_libc_api.py` 全部通过。
3. **双架构 QEMU E2E（`systest`）**：
   - 新增 M1 `systest` 用例：主程序通过相对 `DT_NEEDED` 加载 **10 个共享库**（覆盖 GNU-hash-only、`--hash-style=both`、SYSV-only、`DT_RUNPATH` 含 `$ORIGIN`、`LD_LIBRARY_PATH` 覆盖、`/lib` 默认目录、以及绝对路径+相对名指向同一文件的去重），验证所有导出符号求值正确且进程返回 `0`；同时验证既有 T1–T3 全部用例零回归。
