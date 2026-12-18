# VER-2 设计规范：ext2 / bcache 掉电崩溃一致性测试框架与写序加固

**日期**：2026-12-18  
**修订版**：v2（已通过架构与代码级评审 `APPROVE`）  
**分支**：`feat/ver2-ext2-crash-consistency`  
**适用架构**：`x86_64-clang` 与 `aarch64-clang`（内核中立层双架构一致 + `hosttests` 宿主门禁）  
**关联路线图**：主线 A `VER-2`（文件系统掉电崩溃一致性测试框架 / Crash Consistency）  
**关联模块**：`kernel/fs/ext2.c`、`kernel/include/fs/ext2.h`、`hosttests/mock/crash_disk.{h,c}`、`hosttests/mock/ext2_fsck_checker.{h,c}`、`hosttests/cases/test_ext2_crash_consistency.c`、`hosttests/mk/fs.mk`、`config/test-scenarios.json`、`config/test-catalog.json`、`mk/generated/test-*.mk`、`docs/fs/filesystem.md`、`docs/roadmap.md`

---

## 1. 背景与目标

### 1.1 现状问题与已定位的崩溃一致性缺陷

OS01 已具备完整的 VFS + `ext2` + `blockdev` + `bcache`（8 MiB / 16384 扇区写回缓存）存储栈，近期合入了 `bcache_write_sectors()` / `ext2_free_batch_t` 批量优化（`4566503`、`0c523bb`）及 `ext2` 超级块尾部保留与删除 inode `i_dtime` 修复（`7a44848`）。对 `kernel/fs/ext2.c` 与 `kernel/block/bcache.c` 的逐路径审计暴露出以下 **8 类真实掉电一致性缺陷**：

1. **`bcache_flush_device()` LBA 升序刷盘反转删除与分配写序**：
   - `kernel/block/bcache.c:1096-1109` 在刷盘前将全部脏扇区按 LBA 升序排序以合并写请求。
   - 在标准 ext2 布局中，LBA 严格递增：`Superblock`（扇区 2–3）< `BGDesc`（块 1）< `Block Bitmap`（块 2）< `Inode Bitmap`（块 3）< `Inode Table`（块 4+）< 根目录数据块（块 8）< 新分配目录/数据/间接块（块 9+）。
   - 因 `ext2` 操作期间无写序屏障，刷盘时删除路径按 **SB → 位图 → Inode → 目录块** 的逆序落盘（断电遗留悬空目录项），创建/扩展路径按 **Inode/父目录 → 新子目录块/间接块/数据块** 落盘（断电指向未初始化块）。
2. **`truncate` 与孤儿回收存在写序倒置、跨组提前刷位图及错误路径误释放**：
   - `ext2_vfs_truncate()`（`kernel/fs/ext2.c:1429-1434`）与 `ext2_reclaim_orphan_inode_locked()`（`kernel/fs/ext2.c:587-591`）均先调用 `ext2_free_batch_finish(&batch)` 释放位图与超级块，再调用 `ext2_write_inode()` 清除 inode 块指针；其错误分支（`ext2.c:543-565, 1422-1426`）同样在未持久化清除 inode 的情况下调用 `ext2_free_batch_finish()`。
   - `ext2_free_batch_add()`（`kernel/fs/ext2.c:295-296`）跨块组时提前刷出前一组位图。
   - 另 `ext2_free_chain()`（`ext2.c:868-873`）释放变空的嵌套间接表（`depth >= 2`）时未同步递减 `inode->i_blocks`。
3. **已有活跃间接表就地挂载新块缺少屏障（`ext2.c:652-658, 764-769`）与 `ext2_write_locked()` 先写 inode（`ext2.c:1256`）**：
   - 向已落盘可达的一/二/三级间接表写入新分配块号时，位图、清零新块与父间接表处于同一 epoch，乱序或升序刷盘均可导致活跃间接表指向位图为空（0）或未清零的子表/数据块。
   - `ext2_write_locked()`（`ext2.c:1256`）在写入数据块前即提交新 `i_block[]`。
4. **`dirent_add()` 新目录块分配分支缺屏障（`ext2.c:1044-1072`）及跨 512 B 扇区拆分/复用存在撕裂风险（`ext2.c:1083-1122`）**：
   - `phys == 0` 分配新目录块后，`dir_inode`（块 4）LBA 小于 `new_blk`（块 9+），升序刷盘先提交 `dir_inode` 指向未初始化目录块。
   - 已有块中跨 512 B 扇区边界拆分 `de` 或复用 `de->inode == 0` 槽位时，若低扇区先落盘而高扇区未落盘，会造成 `rec_len == 0` 断链或文件名截断。
5. **`ext2_vfs_rename()` 非原子先删后加、覆写空目录漏更新计数、跨组移动误改 `bg_used_dirs_count` 且缺 POSIX 类型校验**：
   - `ext2.c:2158-2165` 先 `dirent_del(old)` 再 `dirent_add(new)`，中间断电文件彻底消失。
   - 覆写已有目标（`2084-2155`）先删并回收旧目标再移动源；覆写空目录（`2108-2127`）遗漏递减父目录 `i_links_count` 与 `bg_used_dirs_count`；跨目录移动目录（`2203-2207`）错误增减了父目录所在块的 `bg_used_dirs_count`（被移目录 inode 所在块组并未变化）。
6. **`mkdir`/`rmdir` 的 `bg_used_dirs_count` 归属块组错误**：
   - `ext2.c:1797` 与 `1898` 按父目录 `parent_group` 增减 `bg_used_dirs_count`，而非子目录自身 inode 所在块组。
7. **关键写与屏障错误被静默忽略**：
   - `ext2_vfs_unlink()`（`1669`）、`ext2_vfs_rmdir()`（`1889`）等路径未检查 `dirent_del()` / `ext2_write_inode()` 返回值，写失败时仍继续释放资源。
8. **缺少可确定性复现、秒级运行的掉电崩溃一致性测试与结构校验门禁**。

### 1.2 设计目标

- **目标 A（宿主崩溃模拟块层 `crash_disk`）**：挂接在生产 `vfs + ext2 + blockdev + bcache` 链之下，支持写边界穷举截断（M1）、多扇区写内撕裂（M2）、Epoch 内乱序/子集持久化采样（M3）及实时 `-EIO` 注入。
- **目标 B（纯 C 进程内 ext2 一致性校验器 `ext2_fsck_checker`）**：零外部依赖、毫秒级执行，明确区分 **Tier-1 致命结构损坏（任何崩溃点零容忍）** 与 **Tier-2 洁净检查点精确账目**，结合生产 `vfs_mount_fs("ext2", ...)` 重挂载遍历验证。
- **目标 C（轻量写序屏障与 `ext2` 写序加固）**：复用 `block_device_flush()` 提供 `ext2_write_barrier()`，重构延迟释放型 `ext2_free_batch_t`，修复 §1.1 全部 8 类缺陷并严格传播写/屏障错误。
- **目标 D（常态化 `test-host` 门禁）**：新增 `test_ext2_crash_consistency`（`link: ext2-crash`、`tier: pr`、`timing: strict`），并在 `config/test-scenarios.json` 注册 `fs.ext2.crash_consistency`，全套耗时 `< 3s`。

### 1.3 非目标（明确边界）

- 本期**不引入** ext3/ext4 JBD2 日志或改变 ext2 磁盘格式；镜像保持 100% 标准 ext2。
- 本期**不改变** `bcache` 内部锁序契约（ARCH-6）、LRU 策略或 `bcache_buf_t` 布局。
- 本期**不实现** 崩溃后内核自动 `fsck` 或磁盘孤儿链表回收；无日志 ext2 在崩溃窗口期允许有界、非损坏性的空间泄漏（见 §3.1）。
- 本期**不改造** `ext2.c` 现有的 `s_first_data_block == 0`（4 KiB 块）假设，但校验器本身完整支持 `s_first_data_block`（1/2/4 KiB 块）。
- 本期**不强依赖** 宿主机外部 `e2fsck` 作为必选门禁（可选提供交叉校验钩子）。

---

## 2. 崩溃与存储故障模型（`hosttests/mock/crash_disk.{h,c}`）

### 2.1 双态磁盘与写操作日志

`crash_disk_t` 实现标准 `struct block_device_ops`（`.read`、`.write`、`.flush`），挂接于生产 `block_device_register()` 与 `bcache` 之下：

```c
typedef enum {
    CRASH_OP_WRITE = 1,
    CRASH_OP_FLUSH = 2,
} crash_op_kind_t;

typedef struct {
    uint32_t        seq;        // 全局递增序号
    uint32_t        epoch;      // 当前 flush 纪元（遇到 FLUSH 后递增）
    crash_op_kind_t kind;
    uint64_t        lba;        // CRASH_OP_WRITE 有效
    uint32_t        count;      // 扇区数（512B 单位），CRASH_OP_WRITE 有效
    uint32_t        data_off;   // 在统一数据 Arena 中的字节偏移
} crash_log_entry_t;
```

- **基线快照（`base_img`）**：工作负载开始前（前置准备并 `block_device_flush()` 后），`crash_disk_begin_record(cd)` 拍下 `base_img` 快照并清空日志，`epoch = 0`。
- **写截获（`crash_disk_write`）**：写入 `live_img` 同时追加 `CRASH_OP_WRITE` 至 `log`（数据存入动态扩容 `data_arena`）。
- **刷盘截获（`crash_disk_flush`）**：追加 `CRASH_OP_FLUSH` 随后 `epoch++`。

### 2.2 三类确定性崩溃镜像生成器

工作负载完成（含末尾 `block_device_flush()`）后，直接基于 `(base_img, log)` 在内存中生成崩溃镜像：

1. **模型 M1 — 写边界有序前缀截断（Ordered Prefix Cut，穷举）**：
   - 对每条 `CRASH_OP_WRITE` 索引 $k \in [0, N_{\text{writes}}]$，从 `base_img` 重放前 $k$ 条写操作。
2. **模型 M2 — 多扇区写内撕裂（Intra-Write Torn Sector Cut）**：
   - 对任意 `count > 1` 的写操作 $k$：
     - `count <= 16`：穷举前缀撕裂 $s \in [1, \text{count}-1]$，外加 1 个“后半扇区先落盘”撕裂镜像。
     - `count > 16`：取关键切点 $s \in \{1, 7, 8, \text{count}/2, \text{count}-8, \text{count}-1\}$ 及后半扇区镜像。
3. **模型 M3 — Epoch 内乱序与子集持久化（Volatile Disk Cache Model，确定性采样）**：
   - 对每个含 $\ge 2$ 条写操作的 `epoch` $E$：所有 `epoch < E` 全部持久化；对 `epoch == E` 拆分为 512 B 扇区粒度写单元，生成：
     - **3 个固定对抗模式**：① 逆序半数前缀、② 仅保留最后一条写、③ 丢弃第一条写保留其余全部；
     - **$K$ 个确定性伪随机子集**（默认 $K = 16$，固定种子 `SplitMix64`，同 LBA 多次写入按时间序保留最新选中版本）。

### 2.3 实时 `-EIO` 故障注入（Live Fail-Stop）

`crash_disk_arm_eio(cd, after_writes)` 在第 `after_writes` 次 `ops->write` 返回 `-EIO`，验证 `bcache` 保留 `BC_DIRTY`、`ext2` 安全中止不误释放位图，解除注入后再次 `block_device_flush()` 恢复 `EXT2_CHK_CLEAN`。

---

## 3. 纯 C 进程内 ext2 一致性校验器（`hosttests/mock/ext2_fsck_checker.{h,c}`）

### 3.1 两级不变式分级契约

| 级别 | 编号 | 不变式内容 | 适用时机 |
| :--- | :--- | :--- | :--- |
| **Tier 1** | `T1-SB` | `s_magic == EXT2_MAGIC`，`s_log_block_size <= 2`，`s_first_data_block == (block_size == 1024 ? 1 : 0)`，`s_blocks_count`/`s_inodes_count`/`s_blocks_per_group`/`s_inodes_per_group` 合法；各组 `bg_block_bitmap`/`bg_inode_bitmap`/`bg_inode_table` 位于合法块范围且互不重叠 | **所有崩溃镜像** |
| **Tier 1** | `T1-DIR` | 从根目录（ino=2）BFS 可达的每个目录块：`rec_len` 4 字节对齐、$\ge 8$、$\ge \text{ALIGN4}(8 + \text{name\_len})$，之和严格等于 `block_size`；首项 `.` 指向自身，次项 `..` 指向该目录的任一父目录（根指向 2；`EXT2_CHK_CLEAN` 下要求唯一父目录）；目录树无祖先后代环（DFS/BFS 区分环路与非覆写 `rename` 过渡期双父引用，已访问目录不重复展开子树）；同目录无重名条目 | **所有崩溃镜像** |
| **Tier 1** | `T1-DANGLE` | 每个 `de->inode != 0` 的目录项指向的 inode 满足：`1 <= ino <= s_inodes_count`、`inode_bitmap` 已置位、`i_mode != 0`、`i_links_count >= 1`、`i_dtime == 0`；`de->file_type` 与 `i_mode` 一致（`EXT2_CHK_CRASH` 下允许 `EXT2_FT_UNKNOWN` 作为跨扇区类型替换过渡态；`EXT2_CHK_CLEAN` 严禁 `EXT2_FT_UNKNOWN`） | **所有崩溃镜像** |
| **Tier 1** | `T1-BMAP-ALLOC` | 每个**可达** inode 的数据与间接块均在合法数据块范围（不重叠 SB/BGDesc/位图/inode 表元数据区），且在 `block_bitmap` 中已置位（1）。**快速符号链接豁免**：`(i_mode & EXT2_S_IFMT) == EXT2_S_IFLNK && i_blocks == 0` 时 `i_block[]` 为内联目标字符串，不做块指针遍历；长符号链接（`i_blocks > 0`）仅校验 `i_block[0]` | **所有崩溃镜像** |
| **Tier 1** | `T1-NO-XLINK` | 任意物理数据/间接块最多被一个**可达** inode 引用一次（全局 `block_owner[blk]` 唯一，杜绝跨文件/重复引用） | **所有崩溃镜像** |
| **Tier 1** | `T1-LINK-LOWER` | 每个可达 inode 的磁盘 `i_links_count >= actual_dir_refs`（允许 `mkdir`/`rename` 过渡窗口短暂偏大，严禁小于实际目录引用数） | **所有崩溃镜像** |
| **Tier 1** | `T1-REMOUNT` | 将崩溃镜像装入全新 `bcache + blockdev + vfs` 执行 `vfs_mount_fs("ext2", "/", ...)` 必须成功，递归遍历目录与读取存活文件不崩溃或死循环；每次迭代结束调用 `vfs_unmount("/")` 释放挂载资源防内存累积 | **所有崩溃镜像** |
| **Tier 2** | `T2-BITMAP-EXACT` | 每个块组的 `block_bitmap` / `inode_bitmap` 有效位（排除保留 inode `1 .. (s_first_ino ? s_first_ino - 1 : 10)` 中除 root=2 外的条目，及超出 `s_blocks_count`/`s_inodes_count` 的尾部填充位）与实际元数据 + 可达对象精确相等（零泄漏块、零孤儿 inode） | **洁净检查点** |
| **Tier 2** | `T2-COUNTERS` | 每个 `bg_free_blocks_count`、`bg_free_inodes_count`、`bg_used_dirs_count` 与实际位图/各块组可达目录数精确相等，且 `s_free_blocks_count == sum(bg_free_blocks_count)`、`s_free_inodes_count == sum(bg_free_inodes_count)` | **洁净检查点** |
| **Tier 2** | `T2-LINK-EXACT` | 每个可达 inode 满足 `i_links_count == actual_dir_refs`；每个 `inode_bitmap == 0` 的未分配槽位区分为：① 从未分配槽位（`i_mode == 0 && i_dtime == 0`），② 已删回收槽位（`i_mode != 0`，因 `free_inode()` 保留 `i_mode`），后者必须满足 `i_links_count == 0 && i_blocks == 0 && i_block[] == 0 && i_dtime != 0` | **洁净检查点** |

> **块号与组号换算约定**：校验器统一按 `group = (blk - s_first_data_block) / s_blocks_per_group`、`bit = (blk - s_first_data_block) % s_blocks_per_group` 与 `bgdesc_block = s_first_data_block + 1` 计算，完整兼容 1/2/4 KiB 块镜像。

### 3.2 校验器接口与诊断输出

```c
typedef enum {
    EXT2_CHK_CRASH = 0,  // 强制 Tier-1 + 有界泄漏上界
    EXT2_CHK_CLEAN = 1,  // 强制 Tier-1 + 全部 Tier-2 精确账目
} ext2_check_mode_t;

typedef struct {
    int      ok;
    uint32_t tier1_errors;
    uint32_t tier2_errors;
    uint32_t reachable_inodes;
    uint32_t reachable_dirs;
    uint32_t leaked_inodes;      // 非保留且 bitmap=1 但不可达
    uint32_t leaked_blocks;      // 非元数据且 bitmap=1 但不可达
    char     first_err[192];
} ext2_check_report_t;

int ext2_check_image(const uint8_t *img, size_t img_bytes,
                     ext2_check_mode_t mode,
                     uint32_t max_leaked_inodes,
                     uint32_t max_leaked_blocks,
                     ext2_check_report_t *out);
```

### 3.3 操作级语义状态机断言

| 操作场景 | 任意崩溃点允许的语义状态（必须满足其一） | 严禁出现的状态 |
| :--- | :--- | :--- |
| `create("/f")` | `/f` 不存在，或 `/f` 存在且为空文件（`size == 0`） | 悬空目录项、坏 inode |
| `mkdir("/d")` | `/d` 不存在，或 `/d` 存在且含合法 `.` 与 `..` | `/d` 可见但 `.`/`..` 未初始化 |
| `symlink("/l", target)`（短/长） | `/l` 不存在，或 `/l` 存在且 `readlink` 返回精确 `target` | `/l` 可见但长目标块为全零/垃圾 |
| `write`（含跨直接→单间接扩展） | 文件保持旧长度与旧内容，或扩展至新长度且数据完整一致 | 指向未初始化间接块、旧数据损坏 |
| `truncate`（收缩，含单间接释放） | `[0, new_size)` 字节始终完整；文件保持旧长度与完整旧数据，或已收缩至 `new_size` | `i_block[]` 指向已释放块、`[0, new_size)` 损坏、旧长度下出现意外零洞 |
| `unlink("/f")` / `rmdir("/d")` | 目标仍存在且内容完整，或目标已从目录移除 | 悬空目录项、误伤兄弟文件、`parent.i_links_count` 提前偏小 |
| `rename("/a", "/b")`（目标不存在） | 仅 `/a` 存在、仅 `/b` 存在、或过渡态 `/a` 与 `/b` 同指源 inode；**文件内容始终完整** | **文件同时在 `/a` 与 `/b` 消失** |
| `rename("/a", "/b")`（覆写已有文件或空目录） | `/b` 指向旧目标（内容完整）或指向源 inode（内容完整）；源数据绝不丢失 | `/b` 消失、`/b` 悬空、旧目标被提前释放、`file_type` 与 `i_mode` 冲突 |

---

## 4. 轻量写序屏障与 `ext2` 元数据写序修复

### 4.1 轻量写序屏障原语 `ext2_write_barrier()` 与错误传播契约

在 `kernel/fs/ext2.c` 内部引入统一屏障辅助函数：

```c
static __attribute__((noinline)) int ext2_write_barrier(ext2_fs_t *fs)
{
    if (!fs || !fs->dev)
        return -EINVAL;
    return block_device_flush(fs->dev);
}
```

#### 工程约束与错误传播规则

1. **物理盘与 GPT 分区一致**：物理盘（`dev->parent == NULL`）经 `block_device_flush()`（`kernel/block/blockdev.c:353-367`）调用 `bcache_flush_device(dev)` + `dev->ops->flush(dev)`；GPT 分区经 `partition_flush()`（`kernel/fs/gpt.c:56-61`）转发至 `block_device_flush(ctx->parent)`。
2. **ARCH-6 锁序安全**：仅在持有 `fs->lock` 且**不持有** `mount->active_lock` 与 `g_bcache_lock` 时调用，严格遵守 `FS mutex → bcache metadata lock (leaf)`；与 `SYS_sync` 无锁序反转。
3. **宿主测试弱符号兜底**：在 `kernel/fs/ext2.c` 仅 `#ifdef OS01_HOST_TEST` 下提供：
   ```c
   #ifdef OS01_HOST_TEST
   __attribute__((weak)) int block_device_flush(block_device_t *dev)
   {
       return (dev && dev->ops && dev->ops->flush) ? dev->ops->flush(dev) : 0;
   }
   #endif
   ```
   确保 18 个不链接 `blockdev_production.o` 的既有宿主测试零修改通过，同时 `LINK_GROUP_ext2-crash` / `LINK_GROUP_ext2-bcache` 与双架构内核均由强符号 `blockdev.c::block_device_flush()` 胜出。
4. **严格错误传播（Fail-Closed）**：
   - 所有元数据路径必须检查 `ext2_write_inode()`、`ext2_write_block()`、`dirent_del()` 与 `ext2_write_barrier()` 返回值。
   - 若“去引用/提交前置状态”或随后的 `ext2_write_barrier()` 失败（返回非 0），必须**立即中止**：
     - 释放路径：调用 `ext2_free_batch_discard(&batch)` 丢弃待释放队列（绝不清除位图或调用 `free_inode()`），向上返回 `-EIO`。
     - 发布路径：不执行 `dirent_add()` / `ext2_write_inode()` 发布指针，按需回滚已增计数后向上返回错误。
5. **性能开销边界**：已有块覆写 0 屏障；分配型写 1 屏障/syscall（若向已有活跃间接表追加新块则附加 1 次表项屏障）；常规元数据操作 1 屏障；`rename` 2–3 屏障。

### 4.2 `ext2_free_batch_t` 延迟释放重构

彻底消除 `ext2_free_batch_add()` 跨组提前刷位图及 OOM/重复释放隐患：

```c
#define EXT2_FREE_BATCH_INLINE 64u

typedef struct {
    ext2_fs_t *fs;
    uint32_t   inline_blks[EXT2_FREE_BATCH_INLINE];
    uint32_t  *heap_blks;    // 超出 64 块时按需倍增扩容
    uint32_t   count;
    uint32_t   cap;
    uint32_t   omitted_oom;  // 极端 OOM 无法记录时安全泄漏计数
} ext2_free_batch_t;
```

- `ext2_free_batch_add(b, block)`：仅追加块号，**绝不触碰位图与超级块**；若堆扩容失败，递增 `omitted_oom` 并安全跳过（宁漏勿误释，满足 Tier-1）。
- `ext2_free_batch_discard(b)`：仅释放 `heap_blks` 并清零状态，用于前置 `ext2_write_inode()` / `ext2_write_barrier()` 失败时的安全中止。
- `ext2_free_batch_finish(b)`：在调用方已持久化清除 inode/间接表指针并成功执行 `ext2_write_barrier(fs)` **之后**调用；按块号升序 Shell 排序并**去重**，按块组聚集使每组仅做 **1 次位图 RMW**；清位前检查原位确为 `1` 才递增 `bg_free_blocks_count` 与 `s_free_blocks_count`，最后统一写 **1 次 `ext2_write_superblock(fs)`**。

### 4.3 目录项操作防撕裂与原子替换

1. **`dirent_add()` 新块分配（`phys == 0`，`ext2.c:1044-1072`）**：
   - `alloc_block(new_blk)` → 写入含新条目的 `new_blk` → **`ext2_write_barrier(fs)`**（失败则 `free_block(new_blk)` 并返回错误）→ `ext2_write_inode(dir_ino, &dir_inode)`。
2. **`dirent_add()` 已有块跨 512 B 扇区拆分与槽位复用（`ext2.c:1083-1122`）**：
   - **拆分现有条目 `de`（偏移 `off`）创建 `new_de`（偏移 `new_off`）**：若 `new_off / 512u > off / 512u`（或 `new_de` 末尾跨入更高扇区），先写 `new_de` 覆盖的高扇区（此时 `de->rec_len` 未缩，`new_de` 处于 `de` 尾部填充区完全透明）→ **`ext2_write_barrier(fs)`** → 再写 `off / 512u` 扇区原子缩小 `de->rec_len`。
   - **复用 `de->inode == 0` 槽位**：若拆分出尾部 `rem` 且 `rem` 位于更高扇区，或新 `name` 尾部跨入更高扇区（`(off + sizeof(ext2_dirent_t) + name_len - 1) / 512u > off / 512u`），先写高扇区 → **`ext2_write_barrier(fs)`** → 再写 `off / 512u` 扇区发布 `de->inode` 与 `de->name_len`。
3. **`dirent_replace_inode()` 就地原子替换（用于覆写型 `rename`）**：
   - 常规情形（`exist_type == file_type`，或 `(exist_off % 512u) != 508u`）：`de->inode` 与 `de->file_type` 位于同一 512 B 扇区，单扇区 `block_device_write()` 原子切换。
   - 极端边界情形（`exist_type != file_type && (exist_off % 512u) == 508u`，`inode` 在扇区 `S`、`file_type` 在扇区 `S+1`）：
     1. 写扇区 `S+1` 将 `de->file_type = EXT2_FT_UNKNOWN` → **`ext2_write_barrier(fs)`**；
     2. 写扇区 `S` 将 `de->inode = target_ino` → **`ext2_write_barrier(fs)`**；
     3. 写扇区 `S+1` 将 `de->file_type = file_type`。
   - 同步在 `ext2_vfs_readdir()`（`ext2.c:1968-1972`）中对 `EXT2_FT_UNKNOWN` 回退读取 `ext2_read_inode()` 的 `i_mode` 判定 `entry->type`，确保过渡态崩溃镜像重挂载读取行为 100% 正确。

### 4.4 逐操作写序加固矩阵

| 操作 | 修复后的严格写序（`==BARRIER==` 表示 `ext2_write_barrier(fs)`，任一写/屏障失败立即中止） | 消除的崩溃风险 |
| :--- | :--- | :--- |
| **`ext2_bmap_alloc()` / `ext2_table_entry()`** | 传入 `bool parent_is_live`：若向**已存在且可达**的父间接表（`parent_is_live == true`）挂载新分配块，在 `alloc_block()`（位图/SB/清零）后先 **`==BARRIER==`** 再写父间接表；新分配且尚未挂载的子树（`parent_is_live == false`）免内层屏障，由外层统一屏障覆盖 | 消除 M1/M3 下活跃间接表指向未置位或未清零的子表/数据块 |
| **`ext2_write_locked()`**（分配新块） | `ext2_bmap_alloc()`（不再在 `1256` 提前写 inode）→ 写入全部数据块 → 若有新分配块则 **`==BARRIER==`** → `ext2_write_inode()` 更新 `i_block[]`/`i_blocks`/`i_size`（含部分写失败路径） | 消除 inode 指向未初始化间接块或旧数据；非分配覆写 0 屏障 |
| **`ext2_vfs_truncate()` 扩展** | `ext2_bmap_alloc()` → **`==BARRIER==`** → `ext2_write_inode()` 更新 `i_size` | 消除扩展后 inode 指向未持久化块 |
| **`ext2_vfs_truncate()` 收缩** | ① 若涉及间接块（`old_blocks > 12`）：先写缩小后的 `inode.i_size` → **`==BARRIER==`**（保证 `[new_size, old_size)` 不再可见，消除旧长度下间接表清零产生零洞）；② 遍历 `ext2_bmap_free_batched()`（仅清间接表指针 + 记录块号至延迟 `batch`；同步修复 `ext2_free_chain()` 嵌套间接表 `i_blocks` 递减）→ `ext2_write_inode()` 更新最终 `i_size`/`i_blocks`/`i_block[]` → **`==BARRIER==`**（失败则 `ext2_free_batch_discard`）→ `ext2_free_batch_finish(&batch)` | 彻底修复位图先释、错误分支误释与旧长度零洞问题 |
| **`ext2_reclaim_orphan_inode_locked()`** | 收集全部直接/间接/多级间接块至延迟 `batch` 并清零 `inode.i_block[]`/`i_blocks`/`i_size` → `ext2_write_inode()` → **`==BARRIER==`**（OOM/读间接表失败分支同样先写已清直接块的 inode + 屏障；若写或屏障失败则 `ext2_free_batch_discard`）→ `ext2_free_batch_finish(&batch)` → `free_inode()` | 消除正常与异常回收路径“inode 指向已释放块” |
| **`ext2_vfs_create()`** | `alloc_inode()` → **`==BARRIER==`** → `dirent_add()` | 消除悬空目录项 |
| **`ext2_vfs_symlink()`** | `alloc_inode()` →（长链：`alloc_block()` + 写目标块）→ `ext2_write_inode()` → **`==BARRIER==`** → `dirent_add()` | 消除目录项先于长符号链接目标块落盘 |
| **`ext2_vfs_mkdir()`** | `alloc_inode()` → `alloc_block(dir_blk)` → 写 `.` 与 `..` 至 `dir_blk` → `ext2_write_inode(new_ino)` → 更新父 `dir_inode.i_links_count++` 与 **`new_ino` 所属组** `bg_used_dirs_count++` + `ext2_write_superblock()` → **`==BARRIER==`** → `dirent_add()`（失败则完整回滚） | 满足 `T1-LINK-LOWER` 与 `.`/`..` 先持久化；修复多块组 `bg_used_dirs_count` 归属 |
| **`ext2_vfs_unlink()`** | `dirent_del()` → **`==BARRIER==`** → 递减 `target.i_links_count` + `ext2_write_inode()` →（若为 0 且无活跃引用）`ext2_reclaim_orphan_inode_locked()` | 消除 LBA 升序刷盘导致的悬空目录项 |
| **`ext2_vfs_rmdir()`** | `dirent_del()` → **`==BARRIER==`** → 递减父 `dir_inode.i_links_count--` + **`target_ino` 所属组** `bg_used_dirs_count--` + `ext2_write_superblock()` + `target.i_links_count = 0` + `ext2_write_inode(target_ino)` → 回收 | 满足 `T1-LINK-LOWER` 与防悬空目录项；修复多块组 `bg_used_dirs_count` 归属 |
| **`ext2_vfs_rename()`（目标不存在）** | `target.i_links_count++`（若跨目录移动目录，同步 `new_ino_dir.i_links_count++`）+ 写 inode → **`==BARRIER==`** → `dirent_add(newdir, newname)`（失败则回滚上述 `i_links_count` 并写盘返回）→ **`==BARRIER==`** →（若跨目录移动目录：更新 `target/.. = new_ino_dir` → **`==BARRIER==`**）→ `dirent_del(olddir, oldname)` → **`==BARRIER==`** → `target.i_links_count--`（若跨目录移动目录，同步 `old_ino.i_links_count--`；移除原 `2203-2207` 错误修改 `bg_used_dirs_count`） | 任何崩溃点文件均不消失，`T1-LINK-LOWER` 与 `T1-DIR` 恒成立，失败路径无引用计数泄漏 |
| **`ext2_vfs_rename()`（覆写已有目标）** | ① POSIX 类型校验（非目录覆写目录返回 `-EISDIR`，目录覆写非目录返回 `-ENOTDIR`；目标为目录须为空）；② `target.i_links_count++` + 写 inode → **`==BARRIER==`**；③ `dirent_replace_inode(newdir, newname, target_ino, file_type)` → **`==BARRIER==`**；④ 若跨目录移动目录：更新 `target/.. = new_ino_dir` → **`==BARRIER==`**；⑤ `dirent_del(olddir, oldname)` → **`==BARRIER==`**；⑥ `target.i_links_count--` +（若为目录覆写目录：同目录则 `new_ino_dir.i_links_count--`，跨目录则 `old_ino.i_links_count--` 且 `new_ino_dir.i_links_count` 净变化 0）+ `exist_ino` 所属组 `bg_used_dirs_count--`（若 `exist_type == EXT2_FT_DIR`）+ 递减/回收 `exist_ino` | 原子切换 `newname`、防扇区撕裂、被覆写目标不提前回收、目录计数在同目录与跨目录覆写下均精确 |

---

## 5. 测试架构、矩阵与门禁预算

### 5.1 新增与修改文件布局

- `hosttests/mock/crash_disk.h` / `hosttests/mock/crash_disk.c`：双态崩溃盘、写/刷日志记录、M1/M2/M3 生成器、实时 `-EIO` 注入、单组（64 块 / 32 inode）与双组（128 块 / 64 inode）ext2 格式化器。
- `hosttests/mock/ext2_fsck_checker.h` / `hosttests/mock/ext2_fsck_checker.c`：纯 C 进程内 Tier-1 / Tier-2 校验器与 `vfs_mount_fs` / `vfs_unmount` 重挂载遍历检查。
- `hosttests/cases/test_ext2_crash_consistency.c`：元数据声明 `link: ext2-crash`、`tier: pr`、`timing: strict`、`subsystem: fs`、`scenarios: [fs.ext2.crash_consistency]`。
- `hosttests/mk/fs.mk`：新增 `crash_disk.o`、`ext2_fsck_checker.o` 编译规则与 `LINK_GROUP_ext2-crash`、`LINK_CFLAGS_ext2-crash`、`LINK_LDFLAGS_ext2-crash`（基于 `LINK_GROUP_ext2-bcache` 扩展，保持 `test_ext2_bcache_chain` 零膨胀）。
- `config/test-scenarios.json`：新增场景条目 `fs.ext2.crash_consistency`（供 `scenario_catalog.py --check` 校验通过）。
- `config/test-catalog.json` & `mk/generated/test-*.mk`：由 `make regen-test-catalog` 自动同步并经 `make check-test-catalog` 验证。

### 5.2 测试用例矩阵

1. **校验器负向自证（`test_checker_detects_all_tier1_and_tier2_corruptions`）**：
   - 7 类 **Tier-1** 人工破坏（悬空 dirent、位图未置位的数据块、跨 inode 重复块、截断的 `rec_len` 链、祖先后代目录环路、超范围间接块指针、`i_links_count < actual_dir_refs`），断言 `EXT2_CHK_CRASH` 100% 检出。
   - 2 类 **Tier-2** 人工破坏（已删 inode `i_dtime == 0`、`bg_used_dirs_count` 偏差），断言 `EXT2_CHK_CLEAN` 100% 检出而 `EXT2_CHK_CRASH` 正常区分。
2. **单操作穷举崩溃回归（M1 + M2 + M3）**：
   - `test_crash_create_and_unlink`（含 `ext2_free_batch_t`）
   - `test_crash_mkdir_and_rmdir`（验证 `.`/`..`、`T1-LINK-LOWER` 与 `bg_used_dirs_count`）
   - `test_crash_symlink_fast_and_long`（覆盖快速内联与长链数据块）
   - `test_crash_write_past_direct_and_truncate`（14 块跨直接→单间接写入 + 已有间接表追加写 + `truncate` 收缩至 3 块与 0 块）
   - `test_crash_rename_new_and_overwrite_file`（目标不存在 + 覆写普通文件 + `off % 512 == 508` 跨扇区文件/符号链接互覆写）
   - `test_crash_rename_dir_and_overwrite_empty_dir`（同目录与跨目录移动目录 + 覆写空目录 + POSIX 类型不匹配拒绝）
   - `test_crash_dirent_growth_and_cross_sector_split`（目录跨块增长 `phys == 0` + 跨 512 B 扇区拆分与删除槽复用）
3. **多块组与复合工作负载**：
   - `test_crash_multigroup_batch_free_and_dirs`（2 块组 / 128 块 / 64 inode 盘，跨组目录计数与跨组批量释放）
   - `test_crash_mixed_workload_and_remount`（全操作混合流程 + M1 穷举 + M3 采样 + `vfs_mount_fs`/`vfs_unmount` 重挂载校验 + 最终 `EXT2_CHK_CLEAN`）
4. **实时 I/O 失败恢复**：
   - `test_crash_live_eio_preserves_dirty_and_recovers`（在 `truncate`/`unlink`/`rename` 中途注入写回 `-EIO`，验证不误释放位图、`bcache` 保留 `BC_DIRTY`，解除故障后刷盘恢复 `EXT2_CHK_CLEAN`）。

### 5.3 性能预算

- 单次纯内存校验 `< 0.1 ms`，重挂载遍历抽样 `< 0.5 ms`（含 `vfs_unmount("/")` 回收）。
- 全套件校验约 **800–1500 个崩溃镜像**，总耗时控制在 **1–3 秒**，满足 `timing: strict` 与 `test-host` PR 门禁。

---

## 6. 风险与缓解

1. **屏障增多对 `arch6-fsstress` / `ospkg-e2e` 耗时影响**：非分配覆写 0 屏障，分配写每次 syscall 仅 1 屏障且合并回写；实施阶段实测 `SUITE=arch6-fsstress` 与双架构 `ospkg-e2e` 确认无超时回归。
2. **双架构与既有宿主测试兼容**：通过 `#ifdef OS01_HOST_TEST` 弱符号 `block_device_flush()` 保持 18 个既有宿主测试零修改通过；验证 `x86_64-clang` 与 `aarch64-clang` 全量内核、UEFI 与 `test-host` 全绿。
