# VER-2 实现计划：ext2 / bcache 掉电崩溃一致性测试框架与写序加固

**日期**：2026-12-18

**修订版**：v2（已通过评审 `APPROVE`）

**对应设计规范**：`docs/superpowers/specs/2026-12-18-ver2-ext2-crash-consistency-design.md`（v2，已 `APPROVE`）

**分支**：`feat/ver2-ext2-crash-consistency`

**提交作者**：`aagu <aaguisme@gmail.com>`

## 阶段总览与提交切分

| Phase | 建议提交 | 核心产物 | 阶段门禁 | 
| ----- | ----- | ----- | ----- | 
| **Phase 1** | `test(fs): add crash_disk simulator, ext2_fsck_checker, and checker negative tests` | `hosttests/mock/crash_disk.{h,c}`、`hosttests/mock/ext2_fsck_checker.{h,c}`、`hosttests/mk/fs.mk`、`hosttests/cases/test_ext2_crash_consistency.c`（负向自证 + 基线）、`config/test-scenarios.json`、`config/test-catalog.json`、`mk/generated/test-*.mk` | `regen-test-catalog` + `check-test-catalog` + `test_ext2_crash_consistency` 负向自证全绿 | 
| **Phase 2** | `fix(ext2): add write-ordering barrier, deferred free batch, and metadata ordering hardening` | `kernel/fs/ext2.c`（`ext2_write_barrier`、弱符号兜底、延迟 `ext2_free_batch_t`、全路径写序与错误处理、`dirent_add`/`dirent_del` 错误传播与防撕裂、`dirent_replace_inode`、`rename` 原子化与 `bg_used_dirs_count` 修复） | 全量 `test-host`（含 18 个非 bcache 宿主测试与 `test_ext2_bcache_chain`）+ 双架构内核与 UEFI 编译校验全绿 | 
| **Phase 3** | `test(fs): add VER-2 exhaustive crash-consistency regression suite` | `hosttests/cases/test_ext2_crash_consistency.c`（完整 10 组 M1/M2/M3、多块组、跨扇区撕裂、混合重挂载与实时 `-EIO` 用例） | 全量 `test-host`（`< 3s`）+ `SUITE=arch6-fsstress` + 双架构 `ospkg_e2e.py` + `test-aarch64 MODE=systest` 无回归 | 
| **Phase 4** | `docs(fs,roadmap): close VER-2 and document ext2 crash-consistency contract` | `docs/roadmap.md`、`docs/changelog.md`、`docs/fs/filesystem.md` | `git diff --check` + `check-test-catalog` + `git status` 洁净 | 

## Phase 1：崩溃模拟块层、纯 C 校验器与测试目录接线

### 修改清单

1. **新增 `hosttests/mock/crash_disk.h` 与 `hosttests/mock/crash_disk.c`**：

   * 定义 `crash_disk_t`（`base_img`、`live_img`、`img_bytes`、动态扩容 `crash_log_entry_t *entries` 与 `uint8_t *data_arena`、`epoch`、实时 `-EIO` 注入计数器 `eio_arm_countdown`）。

   * 实现 `struct block_device_ops` 回调：`crash_disk_read`、`crash_disk_write`（写 `live_img` + 记录 `CRASH_OP_WRITE` + 检查 `-EIO` 注入）、`crash_disk_flush`（记录 `CRASH_OP_FLUSH` + `epoch++`）。

   * 实现基线快照与日志控制：`crash_disk_init` / `crash_disk_destroy` / `crash_disk_begin_record` / `crash_disk_arm_eio` / `crash_disk_disarm_eio`。

   * 实现三类确定性崩溃镜像生成器与回调遍历器 `crash_disk_foreach_crash_image(cd, flags, seed, cb, ctx)`：

     * **M1**：写边界有序前缀截断 $k \in [0, N_{\text{writes}}]$；

     * **M2**：多扇区写内撕裂（`count <= 16` 穷举前缀 + 后半扇区；`count > 16` 关键切点 + 后半扇区）；

     * **M3**：按 `epoch` 分组，`epoch < E` 全部持久化，`epoch == E` 拆为 512 B 扇区单元生成 3 个固定对抗模式 + $K=16$ 个 `SplitMix64` 固定种子子集。

   * 提供两套标准 ext2 镜像格式化器：

     * `crash_disk_format_ext2_1g()`：单块组 64 块（256 KiB）、4 KiB 块、32 inode、128 B inode；

     * `crash_disk_format_ext2_2g()`：双块组 128 块（512 KiB）、4 KiB 块、64 块/组、32 inode/组（64 inode 总计），两块组独立位图与 inode 表。

2. **新增 `hosttests/mock/ext2_fsck_checker.h` 与 `hosttests/mock/ext2_fsck_checker.c`**：

   * 实现 `ext2_check_image(img, img_bytes, mode, max_leaked_inodes, max_leaked_blocks, &report)`：

     * **`T1-SB`**：校验 `EXT2_MAGIC`、`s_log_block_size <= 2`、`s_first_data_block == (block_size == 1024 ? 1 : 0)`、块/inode 总数与各块组描述符边界及互不重叠；统一使用 `s_first_data_block` 做组号/位偏移换算。

     * **`T1-DIR` & `T1-DANGLE`**：从 root（ino=2）出发遍历目录树，使用 `dir_visited[]` 防双父重复展开、`ancestor_stack[]` 检测祖先后代环；逐块校验 `rec_len` 4 字节对齐、最小长度与总和等于 `block_size`、`.`/`..` 合法性（`EXT2_CHK_CRASH` 下允许 `..` 匹配任一父目录，`EXT2_CHK_CLEAN` 下要求唯一父目录）、同目录无重名、`de->file_type` 与 `i_mode` 匹配（`EXT2_CHK_CRASH` 允许 `EXT2_FT_UNKNOWN`，`EXT2_CHK_CLEAN` 严禁）。

     * **`T1-BMAP-ALLOC` & `T1-NO-XLINK`**：对全部**可达** inode 遍历直接/一级/二级/三级间接块（快速符号链接 `EXT2_S_IFLNK && i_blocks == 0` 豁免，长符号链接仅查 `i_block[0]`），验证每个块均位于数据区、在 `block_bitmap` 中置位且全局 `block_owner[blk]` 唯一。

     * **`T1-LINK-LOWER`**：断言每个可达 inode 满足 `i_links_count >= actual_dir_refs`。

     * **Tier-2（`EXT2_CHK_CLEAN`）**：排除保留 inode `1 .. (s_first_ino ? s_first_ino - 1 : 10)`（除 root=2）及尾部填充位，验证位图 popcount、每组 `bg_free_blocks_count` / `bg_free_inodes_count` / `bg_used_dirs_count`、超级块总计、`i_links_count == actual_dir_refs`，以及 `inode_bitmap == 0 && i_mode != 0` 已删槽位满足 `i_links_count == 0 && i_blocks == 0 && i_block[] == 0 && i_dtime != 0`。

   * 实现 `ext2_check_remount_and_walk(img, img_bytes, ...)`：仅在 `crash_disk` 录制完成后对不可变 `(base_img, log)` 生成的崩溃镜像调用（因内部执行 `bcache_reset_for_test()` / `block_device_reset_for_test()` / `vfs_init()` 重置全局状态）；将镜像装入隔离 RAM 盘后 `vfs_mount_fs("ext2", "/", ...)` 递归遍历目录并读取存活文件，结束时调用 `vfs_unmount("/")` 彻底释放内存。

3. **修改 `hosttests/mk/fs.mk`**：

   * 新增 `$(TEST_BLD)/crash_disk.o` 与 `$(TEST_BLD)/ext2_fsck_checker.o` 编译规则（使用 `LINK_CFLAGS_ext2-bcache`）。

   * 新增 `LINK_CFLAGS_ext2-crash`、`LINK_LDFLAGS_ext2-crash`、`LINK_GROUP_ext2-crash`（包含 `$(LINK_GROUP_ext2-bcache)` + `crash_disk.o` + `ext2_fsck_checker.o`）。

4. **新增 `hosttests/cases/test_ext2_crash_consistency.c`（首版含校验器负向自证）与注册目录**：

   * 元数据块声明：`id: test_ext2_crash_consistency`、`layer: host`、`subsystem: fs`、`timing: strict`、`tier: pr`、`link: ext2-crash`、`scenarios: [fs.ext2.crash_consistency]`。

   * 首版先落地 `test_checker_detects_all_tier1_and_tier2_corruptions`（7 类 Tier-1 + 2 类 Tier-2 人工破坏自证）与 `test_checker_clean_1g_and_2g_baseline`。

   * 在 `config/test-scenarios.json`（`schema_version: 2`）注册 `fs.ext2.crash_consistency` 场景条目，显式配置 `owner: "host"` 与 `primary.selector: "test_ext2_crash_consistency"`，确保 `scenario_catalog.py --check` 的 `validate_host_mapping` 通过。

   * 执行 `make regen-test-catalog` 更新 `config/test-catalog.json` 与 `mk/generated/test-*.mk`。

### 验证命令

```
TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ext2_crash_consistency
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ext2_bcache_chain

```

## Phase 2：`ext2` 写序屏障、延迟批量释放与全路径写序加固

### 修改清单

所有内核改动集中于 `kernel/fs/ext2.c`（无需修改 `bcache.c` / `blockdev.c` / `ext2.h`）：

1. **轻量屏障与弱符号兜底**：

   * 新增 `#ifdef OS01_HOST_TEST` `__attribute__((weak)) int block_device_flush(block_device_t *dev)` 兜底实现。

   * 新增 `static __attribute__((noinline)) int ext2_write_barrier(ext2_fs_t *fs)` 调用 `block_device_flush(fs->dev)`。

2. **延迟释放型 `ext2_free_batch_t` 重构（`kernel/fs/ext2.c:250-332`）**：

   * 结构体改为 `inline_blks[64]` + `heap_blks` + `count` / `cap` / `omitted_oom`。

   * `ext2_free_batch_add()` 仅收集有效块号，不触碰位图与超级块；OOM 递增 `omitted_oom` 安全跳过。

   * 新增 `ext2_free_batch_discard()` 仅释放 `heap_blks` 供错误中止路径使用。

   * `ext2_free_batch_finish()`：Shell 排序去重 → 按块组聚合每组 1 次位图 RMW（仅原位为 `1` 时递增空闲计数）→ 统一 1 次 `ext2_write_superblock()`。

3. **间接块分配/释放与文件写入/截断加固**：

   * `ext2_free_chain()`（`868-873`）：释放变空的嵌套间接表（`depth >= 2`）时同步递减 `inode->i_blocks`（向调用方传回释放表计数或直接传入 `inode`）。

   * `ext2_table_entry()`（`652-658`）与 `ext2_bmap_alloc()`（`748-833`）：新增 `bool parent_is_live` 参数；向已存在活跃间接表挂载新块前执行 `ext2_write_barrier(fs)`（失败则回滚新块并返回 0），新建未挂载子树跳过内层屏障。

   * `ext2_write_locked()`（`1241-1329`）：移除 `1256` 处提前写 inode；记录是否分配了新块；全部数据块写完后（含 `write_err != 0` 的部分写分支）若分配了新块则先 `ext2_write_barrier(fs)` 再 `ext2_write_inode()`；屏障或写 inode 失败时返回 `-EIO` 不发布未落盘块指针。

   * `ext2_vfs_truncate()`（`1386-1447`）：

     * 扩展分支：`ext2_bmap_alloc()` 完成后执行 `ext2_write_barrier(fs)` 再 `ext2_write_inode()`；

     * 收缩分支：若 `old_blocks > 12`，先持久化缩小后的 `inode.i_size` + `ext2_write_barrier(fs)`；随后 `ext2_bmap_free_batched()` 仅清间接表指针与记录块号；写出最终 `ext2_write_inode()` + `ext2_write_barrier(fs)`；仅当两者均成功时调用 `ext2_free_batch_finish(&batch)`，否则 `ext2_free_batch_discard(&batch)` 并返回 `-EIO`。

   * `ext2_reclaim_orphan_inode_locked()`（`511-598`）：正常与错误分支（`543-565`）统一遵循「清零 `inode.i_block[]` → `ext2_write_inode()` → `ext2_write_barrier()` → 成功才 `ext2_free_batch_finish()` + `free_inode()`，失败则 `ext2_free_batch_discard()` 恢复 orphan 状态为 `1` 并返回 `-EIO`」。

4. **目录项错误传播、防撕裂、原子替换与元数据操作写序加固**：

   * **`dirent_del()`（`1130-1166`）与 `dirent_add()`（`1042-1127`）严格错误传播**：检查并传播全部 `ext2_write_block()`、单扇区 `block_device_write()` 与 `ext2_write_barrier()` 返回值（修复 `1103, 1119, 1158` 原先忽略写失败并返回 `0` 的缺陷）。

   * **`dirent_add()` 防撕裂与增长屏障**：

     * `phys == 0` 新目录块分配：`ext2_write_block(new_blk)` → `ext2_write_barrier(fs)`（失败则 `free_block(new_blk)` 返回错误）→ `ext2_write_inode(dir_ino)`。

     * 已有块跨 512 B 扇区拆分及 `de->inode == 0` 槽位跨扇区复用：先写高扇区（`new_de` / `rem` / 跨扇区 `name` 尾部）→ `ext2_write_barrier(fs)` → 再写 `off / 512u` 低扇区原子切换 `de->rec_len` / `de->inode`。

   * 新增 `dirent_replace_inode(fs, dir_ino, block, off, new_ino, new_file_type, old_file_type)`（严格检查并传播所有写/屏障返回值）：同扇区单扇区写；`old_file_type != new_file_type && (off % 512u) == 508u` 走三步过渡（`EXT2_FT_UNKNOWN` → barrier → 写 `inode` → barrier → 写 `new_file_type`）。

   * **`EXT2_FT_UNKNOWN` 一致回退**：在 `ext2_vfs_readdir()`（`1968-1972`）、`ext2_vfs_rmdir()`（`1854`）与 `ext2_vfs_rename()`（`2086, 2180`）中，若 `de->file_type == EXT2_FT_UNKNOWN`，均回退读取对应 inode 的 `i_mode` 判定真实文件类型，确保过渡态崩溃镜像重挂载后读与后续变更均不误判。

   * `ext2_vfs_create()` / `ext2_vfs_symlink()`：资源与 inode 初始化后执行 `ext2_write_barrier(fs)` 再 `dirent_add()`；保留 `ext2_vfs_symlink()` 中 `EXT2_SYMLINK_TEST_WRITE_INODE` 与 `EXT2_SYMLINK_TEST_DIRENT_ADD` selftest 故障注入点不受破坏，且屏障失败时同步回滚 `target_blk`（若 `inode.i_blocks > 0`）与 `ino`。

   * `ext2_vfs_mkdir()`（`1733-1818`）：`alloc_inode` + `alloc_block` + 写 `.`/`..` + `ext2_write_inode(new_ino)` + 更新父 `i_links_count++` 与 **`new_ino` 所属组** `bg_used_dirs_count++` + `ext2_write_superblock()` → `ext2_write_barrier(fs)` → `dirent_add()`（失败完整回滚）。

   * `ext2_vfs_unlink()`（`1653-1699`）：检查 `dirent_del()` 与 `ext2_write_barrier(fs)` 返回值，成功后再减 `i_links_count` / 回收。

   * `ext2_vfs_rmdir()`（`1839-1922`）：检查 `dirent_del()` 与 `ext2_write_barrier(fs)` 返回值，成功后再减父 `i_links_count`、**`target_ino` 所属组** `bg_used_dirs_count--`、写 SB、清零并回收 `target_ino`。

   * `ext2_vfs_rename()`（`2048-2213`）：按规范 §4.4 完整实现 POSIX 类型校验（`-EISDIR`/`-ENOTDIR`）、非覆写路径（增链 → barrier → `dirent_add` 失败回滚 → barrier → 跨目录更新 `target/..` → barrier → `dirent_del` → barrier → 减链）与覆写路径（增链 → barrier → `dirent_replace_inode` → barrier → 跨目录更新 `target/..` → barrier → `dirent_del` → barrier → 精确更新同/跨目录父链数 + `exist_ino` 组 `bg_used_dirs_count--` + 回收 `exist_ino`），移除原 `2203-2207` 对父组 `bg_used_dirs_count` 的错误增减。

### 验证命令

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel validate-uefi
done

```

## Phase 3：全操作崩溃一致性回归套件与性能/QEMU 验收

### 修改清单

1. **扩展 `hosttests/cases/test_ext2_crash_consistency.c`**：

   * 在 Phase 1 负向自证基础上补齐规范 §5.2 全部 10 组正向崩溃回归用例：

      1. `test_crash_create_and_unlink`

      2. `test_crash_mkdir_and_rmdir`

      3. `test_crash_symlink_fast_and_long`

      4. `test_crash_write_past_direct_and_truncate`（14 块跨越直接→单间接 + 已有间接表追加 + 收缩至 3 块与 0 块）

      5. `test_crash_rename_new_and_overwrite_file`（含精确构造 `off % 512 == 508` 的普通文件/符号链接互覆写）

      6. `test_crash_rename_dir_and_overwrite_empty_dir`（同目录/跨目录 + 覆写空目录 + POSIX `-EISDIR`/`-ENOTDIR`）

      7. `test_crash_dirent_growth_and_cross_sector_split`（`phys == 0` 跨块增长 + 跨 512 B 扇区拆分 + `de->inode == 0` 跨扇区复用）

      8. `test_crash_multigroup_batch_free_and_dirs`（2 块组 128 块盘）

      9. `test_crash_mixed_workload_and_remount`（全操作混合流程 + M1/M3 + `vfs_mount_fs`/`vfs_unmount` 重挂载读取校验 + 终态 `EXT2_CHK_CLEAN`）

     10. `test_crash_live_eio_preserves_dirty_and_recovers`（在 `truncate`/`unlink`/`rename` 中途触发 `-EIO`，验证不误释放位图、`bcache` 保留 `BC_DIRTY`，解除故障后刷盘恢复 `EXT2_CHK_CLEAN`）

   * 核对全套件耗时 `< 3s`（若超预算调整 M3 每 epoch 随机采样数 $K$ 但不低于 8 且保留 3 个固定对抗模式）。

### 验证命令

```
time TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ext2_crash_consistency
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang ARCH6_FSSTRESS_TEST=1 SMP=4 test-qemu SUITE=arch6-fsstress
python3 qemutests/ospkg_e2e.py --arch x86_64
python3 qemutests/ospkg_e2e.py --arch aarch64
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=systest

```

> 注：运行 `qemutests/ospkg_e2e.py` 与 `test-aarch64 MODE=systest` 前按仓库约定确保对应架构镜像与 `QEMU_EFI.fd` 固件已就绪。

## Phase 4：文档闭环与仓库洁净检查

### 修改清单

1. **`docs/roadmap.md`**：

   * 将主线 A `VER-2` 标记为已闭环（移入「近期闭环索引」并更新「待办总览」未完成数与「推荐三阶段推进节奏」阶段二状态）。

2. **`docs/changelog.md`**：

   * 新增 2026-12-18 `VER-2` 闭环记录（汇总崩溃框架、校验器、写序屏障与 8 类缺陷修复及实测门禁数据）。

3. **`docs/fs/filesystem.md`**：

   * 在 `ext2` / `bcache` 章节补充 `ext2_write_barrier()` 写序契约、延迟 `ext2_free_batch_t`、`rename` 原子替换与 `test_ext2_crash_consistency` 宿主门禁说明。

### 验证命令

```
git diff --check
TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog
git status -sb

```