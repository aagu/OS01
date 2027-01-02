# OS01 Filesystem Stack

## Overview

OS01 implements a layered filesystem stack: a VFS layer dispatches to concrete filesystem drivers (FAT32, ext2, tmpfs, devfs, procfs), which sit atop a block device abstraction backed by AHCI (x86_64) or the virtio-blk-mmio driver (aarch64, DTB-discovered, legacy v1 / modern v2 transports). GPT partition tables are parsed to discover the partition layout.

---

## Block Device Layer (`kernel/block/blockdev.c`, `kernel/include/block/blockdev.h`)

`block_device_t` represents a disk or partition with sector-based read/write:

```c
typedef struct block_device {
    char     name[BLOCKDEV_NAME_MAX];   // "hda", "hda1", ...
    uint32_t port_num;                   // AHCI port number
    uint64_t sector_count;
    uint32_t sector_size;                // always 512
    int      present;
    int (*read)(struct block_device *dev, uint64_t lba, uint32_t count, void *buf);
    int (*write)(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf);
    void *private_data;                  // partition_ctx_t* or NULL
} block_device_t;
```

- `block_device_register(name, port, sectors)` — register a raw AHCI disk with default read/write wrappers
- `block_device_register_raw(name, sectors, private_data)` — register without AHCI defaults; caller sets .read/.write
- `block_device_read/write` — bounds-checked sector I/O dispatching to the device's function pointers
- `block_device_get(i)` / `block_device_count()` — enumerate registered devices

A static table of up to `BLOCKDEV_MAX` (8) devices is maintained.

---

## FS Concurrency & Block Cache (ARCH-6, `kernel/block/bcache.c`, `kernel/include/block/bcache.h`)

### Per-mount locking (Phase 1) & VFS Bootstrap Handoff (BOOT-5)

- Each of ext2, FAT32 and tmpfs guards its whole VFS-op operation bodies with a
  **scheduler-backed per-mount `mutex_t`** (`kernel/sync/mutex.c`); tmpfs keeps
  its mutex plus root node in a per-mount `tmpfs_mount_ctx_t` (mount->fs_data).
  Boot-time mounting (pre-SMP, single core) skips the mutex via
  `vfs_sched_ready()` — the same `vfs_bootstrap` exemption `vfs_ns_lock` uses;
  host tests opt in with `vfs_test_set_sched_ready(true)`.
- **VFS Bootstrap Lifecycle**:
  - `vfs_bootstrap_active()`: Initially true during early kernel init. Guards against premature userspace task creation — `spawn_user_task()` rejects with `-EAGAIN` while active.
  - `vfs_end_bootstrap()`: Called in `kernel_start_userspace()` after stdio `/dev/tty` setup and all boot mounts/nodes are finalized, immediately before the first user task (`/bin/init`) is published. Emits protocol sentinel `[boot-5] vfs-runtime`.
  - `vfs_sched_ready()`: Evaluates to true once the scheduler is live (`percpu_data[0].scheduler_ok`), transitioning FS locks from bootstrap bypass mode to full concurrency enforcement.
- Lock order: `FS mutex → mount->active_lock (node bookkeeping only) → bcache
  metadata lock (leaf)`. The bcache metadata lock never nests with the
  per-buffer data locks, the wait-queue lock, or the AHCI port lock; all I/O,
  sleeping and allocation happen outside cache spinlocks.

### Block cache (Phase 2)

- `block_device_read/write` on a **physical disk** (`dev->parent == NULL`) go
  through the sector-granular cache (expanded to **16384 × 512 B slots = 8 MiB**,
  4096 hash buckets allocated in `<= 1 MiB` chunks, keyed by `(dev, LBA)`).
  Multi-sector paths use `bcache_read_sectors()` (coalesced reads with bounded
  32 KiB sequential readahead) and `bcache_write_sectors()` (batched writes
  across contiguous resident hits to amortize `g_bcache_lock`); `ext2` further
  uses `ext2_free_batch_t` to coalesce per-group bitmap/superblock updates on
  unlink/truncate and skips redundant `ext2_read_block()` on full-block aligned
  overwrites. **Partition devices never enter the cache**: their ops forward to
  the parent's wrapper, so a physical block has exactly one key.
- Write-back: writes update the cached sector and mark it `VALID|DIRTY`
  without touching the backend; reads are served from the cache
  (read-your-writes). Consistency contract: the cache is the single source of
  truth for resident blocks — **no module may bypass the wrapper** and issue
  raw `ops->read/write` against a published device (cache write-back itself
  excepted).
- Durability: `block_device_flush(dev)` snapshots the dirty (dev, LBA) keys,
  reserves each with `BUSY` (blocking new pins), drains in-flight pins, writes
  back outside all locks and clears `DIRTY` only on success; a failing
  write-back keeps key/data/DIRTY and returns the raw error. `SYS_sync`
  flushes every registered `BLOCK_DISK` (first error wins, remaining disks
  still flushed). This is backend visibility, **not a power-loss
  guarantee** (the AHCI flush hook is a no-op).
- Concurrency: per-buffer `refcnt` pins, an exclusive `BUSY` reservation for
  maintenance (fill / flush drain / evict), a per-buffer `data_lock`
  (irqsave) making single-sector copies atomic, and an ARM→recheck wait
  handshake on a global wait queue (a waiter that can progress reserves in
  the same critical section; a vanished key is "no future producer" and never
  schedules).
- Eviction: free list first, then the LRU tail that is unpinned and not BUSY;
  a dirty victim writes back under its old key's BUSY reservation before the
  slot is transformed, keeping key/data/DIRTY on failure. Pool exhaustion
  waits instead of failing.
- Device retirement (`block_device_unregister_boot`) and the test reset hook
  silently **drop** the retired device's entries (no write-back — the ops are
  gone).

### SMP acceptance

- `make KERNEL_SELFTEST=1 test-kernel-selftest` runs the late
  `bcache_smp_coherence` case (two pinned kthreads: same-sector atomicity,
  concurrent first miss, adjacent-sector isolation, flush behind a held pin,
  exhaustion wait, backend visibility, no leaks).
- `make SMP=4 test-qemu SUITE=arch6-fsstress` boots the unified
  userspace-test image (`OS01_USERSPACE_TEST=1`, `testd`) and injects an
  ephemeral `test.plan` step running the stress program: four workers
  concurrently create / write / verify / rename / cross-read / delete files
  on ext2, tmpfs and vfat plus a shared directory race window, with
  fail-closed marker parsing.

---

## VFS Layer (`kernel/fs/vfs.c`, `kernel/include/fs/vfs.h`)

### Key Structures

**`vfs_node_t`** — the in-memory inode:

| Field | Purpose |
|-------|---------|
| `name[256]` | File/directory name |
| `size` | File size in bytes |
| `type` | `VFS_FILE` / `VFS_DIR` / `VFS_CHRDEV` / `VFS_BLKDEV` |
| `mount` | Pointer to the `vfs_mount_t` this node belongs to |
| `fs_data` | Filesystem-private data (cluster number, inode number, or tmpfs_node_t pointer) |
| `parent` | Parent directory node |
| `ops` | Pointer to the `vfs_ops_t` function table |
| `refcount` | Reference count (see below) |

**`vfs_mount_t`** — a mounted filesystem instance:

```c
typedef struct vfs_mount {
    block_device_t *dev;
    const char     *path;       // mount point path (e.g. "/", "/boot", "/dev")
    struct vfs_node *root;      // root node
    struct vfs_ops  *ops;
    void           *fs_data;    // filesystem-private (e.g. fat32_fs_t*, tmpfs_node_t*)
} vfs_mount_t;
```

**`vfs_ops_t`** — the driver interface (struct of function pointers):

| Member | Purpose |
|--------|---------|
| `flags` | `VFS_OPS_CASE_INSENSITIVE` for FAT32 |
| `read` | Read from file at offset |
| `write` | Write to file at offset |
| `readdir` | Read one directory entry by index |
| `create` | Create a regular file |
| `unlink` | Delete a file |
| `mkdir` | Create a directory |
| `rmdir` | Remove an empty directory |
| `rename` | Rename across directories |
| `truncate` | Truncate a file to new size |

### Mount Table

A static array of up to `VFS_MOUNTPOINT_MAX` (8) entries. `vfs_mount(path, dev, ops, fs_data)` adds an entry, allocates a root `vfs_node_t` (type `VFS_DIR`, name `/`), and stores the filesystem's root in `mount->fs_data`. `find_mount()` locates the deepest matching mount point by prefix comparison.

### Path Resolution

`vfs_lookup(path)` resolves an absolute path:

1. If path is `/`, return the root mount's root node (refcount incremented)
2. `find_mount()` — find the deepest mount covering this path
3. Tokenize the remaining path component-by-component via `next_component()`
4. For each component, call `current->ops->readdir()` sequentially until the matching name is found
5. Allocate a new `vfs_node_t` child, store `entry.ino` in `node->fs_data`, and walk down

Supports `.` (no-op) and `..` (move to parent). Case-insensitive matching when `VFS_OPS_CASE_INSENSITIVE` is set (FAT32). `vfs_lookup_from(path, cwd)` adds relative path support.

### File Operations

`vfs_read/vfs_write/vfs_readdir` delegate to `node->ops->read/write/readdir`. `vfs_getdents` collects entries from the underlying filesystem, injects VFS mount points that are direct children of the directory, sorts case-insensitively, and streams to a `linux_dirent64` buffer. `vfs_stat` fills a `struct stat` from node fields.

### Refcounting

`vfs_node_get()` increments refcount; `vfs_node_put()` decrements and frees the node when it reaches zero. Lookup returns a node with refcount already incremented.

---

## FAT32 (`kernel/fs/fat.c`, `kernel/include/fs/fat.h`)

Read-write filesystem driver for FAT32 partitions. `fat32_init(dev, &fs)` reads the BIOS Parameter Block (BPB), validates the signature (`0xAA55`), and initializes a `fat32_fs_t` with FAT geometry. Exposes `fat_vfs_ops`:

- **Directory traversal**: Walks cluster chains via `fat32_next_cluster()`, converting cluster numbers to LBAs with `fat32_cluster_to_sector()`. Each cluster contains short (8.3) directory entries; long filename (LFN) entries are skipped.
- **Read/write**: Reads/writes sectors through the block device layer, supporting file offset → cluster → LBA mapping.
- **Flags**: Sets `VFS_OPS_CASE_INSENSITIVE` for case-insensitive name matching.
- **Rename**: Cross-directory and overwrite renames supported.  A rename
  whose source and target resolve to the same directory-entry slot
  (e.g. an 8.3 case alias — `maptst.txt` → `MAPTST.TXT`) short-circuits
  successfully **without rewriting the on-disk spelling**: the stored
  8.3/LFN case stays as originally created, unlike Linux which rewrites
  it.  Slot identity (LBA + offset within the slot) is also what keeps
  the inode-level `MAP_SHARED` object rendezvous stable across a
  case-alias rename.
- **Mount point**: Mounted at `/boot` (ESP partition in GPT layout) or at `/` (fallback single-partition layout).

---

## ext2 (`kernel/fs/ext2.c`, `kernel/include/fs/ext2.h`)

The ext2 driver supports reads and writes. `ext2_init(dev, &fs)` reads the superblock from offset 1024, validates the ext2 magic (`0xEF53`), and builds block group descriptor metadata. Exposes `ext2_vfs_ops`:

- **Inode reading**: Computes block group from inode number, reads the inode table within that group, supports the `i_block[15]` block map (12 direct + single indirect + double/triple indirect, see below).
- **Directory iteration**: Reads directory entries from inode blocks; each `ext2_dirent_t` is a variable-length record linked by `rec_len`.
- **Updates**: Supports write, create, unlink, rename and truncate. A mount with `MS_RDONLY` rejects writes.
- **Mount point**: Mounted at `/` in the GPT dual-partition layout.

### ext2 间接块映射

> 2026-11-14 闭环（commit `37d9d735`「ext2: implement the double- and triple-indirect block mapping」）。
> 闭环记录见 `docs/changelog.md` 2026-11-14 条目。

`i_block[13]` 是二级间接、`i_block[14]` 是三级间接，逻辑块范围
**1036..1048579**（二级）与 **1048580..1073741823**（三级）。四条路径都补齐：

| 路径 | 函数 | 说明 |
|------|------|------|
| 读 | `ext2_bmap()`（`kernel/fs/ext2.c:533-592`） | 二级：`l1 = off / ptrs_per_block`、`l2 = off % ptrs_per_block`；三级：逐层下钻读表 |
| 分配 | `ext2_bmap_alloc()`（`:597-703`） | 逐层建表并回写 `i_blocks`，每层用 `ext2_table_entry(..., create=true, &created)` |
| 释放 | `ext2_bmap_free()`（`:755-814`）/ `ext2_free_chain()`（`:716-750`） | 按 `depth=2` / `depth=3` 递归释放，空表回收 |
| 孤儿 inode 回收 | `ext2_free_tree()`（`:819+`） | 二级/三级间接点之下的**整条链**一并释放（`i_block[13]` → depth 2，`i_block[14]` → depth 3） |

宿主测试覆盖：`hosttests/cases/test_ext2_bmap.c` 的
`test_ext2_double_indirect_block_mapping`、`test_ext2_tail_of_double_indirect_file`、
`test_ext2_write_builds_double_indirect_chain`（断言 `i_block[13] != 0 && i_block[14] == 0`）。

### ext2 掉电崩溃一致性与写序契约（VER-2）

> 2026-12-18 闭环（设计文档 `docs/superpowers/specs/2026-12-18-ver2-ext2-crash-consistency-design.md`）。

在无日志的 `ext2` + 写回 `bcache` 架构下，内核通过显式写序屏障与延迟位图回收保证任意扇区断电或写回 `-EIO` 后满足 Tier-1 结构不变式（无悬空目录项/块指针、无跨文件块交叉链接、无目录环或损坏 `rec_len` 链、无 `i_links_count` 低于实际引用）：

- **写序屏障 `ext2_write_barrier(fs)`**：封装 `bcache_flush_device(fs->dev)` 与 `block_device_flush(fs->dev)`，在元数据依赖边界划分持久化 epoch；非分配覆写（已有块的原地写）保持零额外 barrier。
- **延迟批量释放 `ext2_free_batch_t`**：`truncate` / `unlink` / 孤儿 inode 回收期间仅在内存中收集待释放块号（内联 64 项 + 按需堆扩容），待清除 inode/间接表指针并通过 `ext2_write_barrier()` 后才由 `ext2_free_batch_finish()` 排序去重并按组单次 RMW 提交块位图与超级块；若 barrier 失败则调用 `ext2_free_batch_discard()` 丢弃批次（宁可有界泄漏，绝不提前释放位图导致二次分配交叉链接）。
- **关键元数据写序**：
  - 分配写与间接表扩展：新数据块/清零后的新间接表 → barrier → 指向它们的父表项或 inode；
  - 目录项新增与目录块增长：新 inode（及目录的 `.`/`..`、长符号链接目标块）→ barrier → 目录项落盘；跨 512B 扇区的目录项拆分/复用先写高扇区再 barrier 后写低扇区；
  - 删除与目录移除：`dirent_del()` → barrier → 递减 `i_links_count` / 回收 inode 与数据块，并按目标 inode 所在块组精确维护 `bg_used_dirs_count`；
  - 原子 `rename`：补齐 POSIX `-EISDIR`/`-ENOTDIR`/`-ENOTEMPTY` 校验；原地覆写目录项落在同一 512B 扇区时单扇区原位更新，跨 512B 扇区且变更 `file_type`（`off % 512 == 508`）时采用 `EXT2_FT_UNKNOWN` 三步安全切换（读取侧按 `i_mode` 回退解析）。
- **宿主回归门禁**：`hosttests/cases/test_ext2_bcache_suite.c`（场景 `fs.ext2.crash_consistency`，链接组 `ext2-crash`）通过 `crash_disk` 模拟 M1（写边界前缀）、M2（写内 512B 扇区撕裂）、M3（epoch 内乱序/子集）、M4（可编程扇区回放与设备 flush/write `-EIO` 故障）及挂载中拔盘（脏缓存、写回失败、介质 flush 失败、提交后、第二轮更改与增长屏障），结合 `ext2_fsck_checker`、`e2fsck -fn`（`hosttests/mock/ext2_offline.c`）与生产 VFS 重挂遍历覆盖全部元数据变更路径。
- **单扇区改名与增长发布序（OSREF-3）**：
  - `ext2_vfs_rename` 传播目标查找非 `-ENOENT` 错误；同目录、普通文件、等长、目标不存在且目录项头与名称位于同一 512B 扇区时，持 `fs->lock` 单扇区原位替换名称，零额外 barrier。
  - `ext2_write_locked` 对所有文件增长（含已分配块内扩展与部分写前缀）先执行 `ext2_write_barrier()` 再写 inode；仅在 `ext2_write_inode()` 成功后才更新 `node->size` 与活动节点大小，barrier 或 inode 写失败均返回 `-EIO`（部分写保留原错误）并维持旧大小。

---

## tmpfs (`kernel/fs/tmpfs.c`, `kernel/include/fs/tmpfs.h`)

In-memory filesystem (~430 lines). `tmpfs_init()` allocates a root `tmpfs_node_t` and mounts at `/tmp`. All data lives in 4KB pages allocated via the PMM subpage pool:

- **Block chain**: Files store a singly-linked list of `tmpfs_block_ptr_t` entries, each pointing to a 4KB page. Pages are allocated on demand (`alloc_4k_page` + `Phy_To_Virt`).
- **Directories**: Store children in a dynamically-grown array (`kmalloc`/`memcpy`/`kfree`, no `realloc`).
- **Full VFS ops**: Supports read, write, create, unlink, mkdir, rmdir, rename, truncate, symlink, and readlink.
- **Case-sensitive** (`flags = 0`).

---

## devfs (`kernel/fs/devfs.c`, `kernel/include/fs/devfs.h`)

Virtual filesystem for device nodes, mounted at `/dev`. Maintains an internal table of up to `DEVFS_MAX_DEVICES` devices:

### Character Devices

| Device | Read | Write |
|--------|------|-------|
| `/dev/null` | Returns EOF (0 bytes) | Discards all data |
| `/dev/zero` | Returns zero-filled buffer | Discards all data |
| `/dev/serial` | Blocking read from COM1 | Writes to COM1 via `write_serial` |
| `/dev/tty` | TTY canonical mode input | TTY output (framebuffer + serial) |
| `/dev/fb` | — | Writes to framebuffer via `color_printk` |
| `/dev/random` | Pseudorandom `rdtsc()` data | Discards all data |
| `/dev/keyboard` | Keyboard input | — |

### Block Devices

Block devices in devfs (`/dev/hda`, `/dev/hda1`, etc.) dispatch reads/writes through the `block_device_t` layer at sector granularity, with read-modify-write for unaligned offsets.

### Registration

- `devfs_register_chrdev(name, private_data, read_fn, write_fn)` — register a character device
- `devfs_register_blkdev(name, block_device_t*)` — register a block device

All devfs nodes share a single `vfs_ops_t` vector; the device index is stored in `node->fs_data` and dispatched to the correct handler at runtime.

### 子目录与多级路径（ARCH-11）

devfs 的注册名是**相对挂载点 `/dev`** 的路径，可以包含 `/` 分隔的多级分量：

```c
devfs_register_path("pci/0000:00:1f.2/vendor", priv, &ops);
```

注册后用户态可见 `/dev/pci/0000:00:1f.2/vendor`。中间目录
（`/dev/pci`、`/dev/pci/0000:00:1f.2`）**隐式创建**，并作为真实的目录出现在
`ls /dev` 与 `ls /dev/pci` 中。`devfs_register_chrdev()` /
`devfs_register_blkdev()` 是 `devfs_register_path()` /
`devfs_register_blkdev_path()` 的历史拼写，同样接受多级路径；单分量调用
（`devfs_register_chrdev("null", …)`）行为与之前完全一致。

路径规则：

| 规则 | 说明 |
|------|------|
| 相对路径 | 相对 `/dev`；前导 `/` 被拒绝（`-EINVAL`） |
| 分隔符 | `/`；空分量（`a//b`）与尾随 `/` 被拒绝 |
| 分量长度 | `< DEVFS_NAME_MAX`（32），超长不截断，直接 `-EINVAL` |
| 深度 | `<= DEVFS_MAX_DEPTH`（16） |
| 总量 | 绝对路径 `/dev/<path>` 必须 `< VFS_NAME_MAX`（256），否则 `-ENAMETOOLONG` |
| 遍历语义 | `.` 与 `..` 分量被拒绝（devfs 不做 `..` 解析） |

冲突语义：同路径重复注册返回 `-EEXIST`；中间分量已被设备占用返回 `-ENOTDIR`；
中间分量已是目录则复用该目录。注册失败时已建立的中间目录保留——它们不承载
任何外部可见状态。

内部结构：devfs 用一棵树保存所有节点，目录与设备同构（`devfs_node_t`）。
目录与设备共用同一个单调递增的 id 计数器，`ino` / `rdev` / `readdir` 的 `ino`
保持一致且非零。记录一经发布不释放（unmount 只释放 VFS 节点）。

VFS 侧的路径解析本身已支持多级分量（`__vfs_lookup_raw()` 逐分量调用
`i_ops->lookup()`），devfs 只需对中间分量返回 `VFS_DIR` 节点即可，**无需修改 VFS**。

### PCI 设备命名空间（ARCH-12）

内核在 `fs_boot_prepare()` 之后（devfs 已挂载、PCI 设备已在 subsys phase 6
枚举完毕）把每个已枚举的 PCI 设备发布成 `/dev/pci/<BDF>/<attr>`：

| 路径 | 内容 |
|------|------|
| `/dev/pci/0000:00:1f.2/vendor` | vendor id，文本 `"0x8086\n"` |
| `/dev/pci/0000:00:1f.2/device` | device id，文本 `"0x2922\n"` |
| `/dev/pci/0000:00:1f.2/class` | 24-bit class code，文本 `"0x010601\n"` |
| `/dev/pci/0000:00:1f.2/config` | 256 字节原始 config space（小端，逐字节原样） |
| `/dev/pci/0000:00:1f.2/resource` | BAR 列表，每行 `Region N: <kind> at 0x<addr>` |
| `/dev/pci/0000:00:1f.2/irq` | 路由后的 GSI，文本 `"16\n"`；取不到时 `"none\n"` |
| `/dev/pci/0000:00:1f.2/driver` | 绑定的驱动名；未绑定时 `"none\n"` |

- `<BDF>` 是 `domain:bus:slot.function`（如 `0000:00:1f.2`）。
- `resource` 的 kind 取值：`PCI_BAR_IO` → `I/O ports`；`PCI_BAR_MMIO32` /
  `PCI_BAR_MMIO64` → `Memory`；无效 BAR 与 64 位 BAR 的上半段不出现。
- `resource` **只报地址与类型，不报 BAR 容量**——BAR 的无损 sizing 不可得
  （ARCH-9 驱动模型契约：BAR 的 "length" 是驱动已知窗口而非 BAR 容量），
  编造 size 会给出误导性输出。
- `config` 的内容长度固定 256 字节；每次 read 都要跑 64 次
  `pci_config_read32()`（每次一对 CF8/CFC 端口 I/O），与 Linux sysfs 同款行为。

该命名空间由 `kernel/bus/pci/pci_devfs.c` 发布。**零新增 syscall、零 UAPI 变更**：
用户态用 `opendir` / `readdir` 枚举 `/dev/pci` 与 `/dev/pci/<BDF>/`，
再逐个读属性文件。对应的用户态命令是 `/bin/lspci`。

注册失败**不阻断启动**：单个属性注册失败只跳过该节点并 `log_warn` 记录；
重复注册（`-EEXIST`）视为幂等，不记日志。

### USB 设备命名空间（ARCH-14）

`usb_devfs` 通过 `SUBSYS_INITCALL` 向 `devfs` 延迟发布注册表注册 `usb_devfs_register_all()`；
内核在 `fs_boot_prepare()` 中 devfs 就绪后由 `devfs_publish_deferred()` 自动刷出，将所有已枚举配置的 USB 设备发布成 `/dev/usb/<bus>-<port>/<attr>`：

| 路径 | 内容 |
|------|------|
| `/dev/usb/1-1/bus` | 总线号，文本 `"1\n"` |
| `/dev/usb/1-1/devnum` | 设备号（分配的 slot_id），文本 `"1\n"` |
| `/dev/usb/1-1/port` | 根集线器端口号，文本 `"1\n"` |
| `/dev/usb/1-1/vendor` | Vendor ID，文本 `"0x0627\n"` |
| `/dev/usb/1-1/product` | Product ID，文本 `"0x0001\n"` |
| `/dev/usb/1-1/class` | 设备类别代码，文本 `"0x00\n"` |
| `/dev/usb/1-1/subclass` | 子类别代码，文本 `"0x00\n"` |
| `/dev/usb/1-1/protocol` | 协议代码，文本 `"0x00\n"` |
| `/dev/usb/1-1/speed` | 协商速度，文本 `"super\n"` / `"high\n"` / `"full\n"` / `"low\n"` |
| `/dev/usb/1-1/descriptors` | 原始二进制描述符切片（对齐 Linux `/sys/bus/usb/devices/.../descriptors`） |

- `<bus>-<port>` 表示 USB 拓扑路径（例如总线 1 端口 1 为 `1-1`）。
- `descriptors` 节点为原始二进制描述符流：先拼接 18 字节标准 Device Descriptor，紧跟完整 Configuration 描述符层次树（含 Configuration、Interface、HID、Endpoint 描述符等）。
- `descriptors` 的读操作由 `usb_attr_read()` 实现，支持任意 `offset` 与 `count` 的切片读取与 EOF 截断。
- 该命名空间由 `kernel/driver/usb_devfs.c` 驱动实现并接入 ARCH-11 多级 devfs 路径体系。**零新增 syscall、零 UAPI 变更**。
- 对应的用户态工具是 `/bin/lsusb`（`user/lsusb.c`）：
  - 默认模式：枚举 `/dev/usb/`，按 bus 和 port 确定性升序排序并输出单行摘要（例如 `Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet`）。
  - `-s [[bus]:][devnum]`：过滤指定总线或设备。
  - `-v`：读取 `descriptors` 属性并反序列化打印完整的 USB 描述符树。
- 注册失败**不阻断启动**：usb_devfs 为诊断和设备信息服务，注册出错仅记录 `log_warn`，不影响系统正常引导。

---

## procfs (`kernel/fs/procfs.c`, `kernel/include/fs/procfs.h`)

Virtual filesystem for process information, mounted at `/proc`. Content is generated on-the-fly per read call:

| Entry | Type | Content |
|-------|------|---------|
| `/proc/self/` | Directory | Symlink to current process directory |
| `/proc/self/status` | File | Process status for the reading task |
| `/proc/meminfo` | File | Memory statistics (total/free/used via PMM zones) |
| `/proc/<pid>/` | Directory | Per-process directory (user tasks only, skips kernel threads) |
| `/proc/<pid>/status` | File | Name, Pid, PPid, State, CPU, Priority |
| `/proc/<pid>/maps` | File | Mapping snapshot captured at open. Open returns `EAGAIN` if the address-space lock is busy or a multi-step VM edit is active. |
| `/proc/platform` | File | 架构-板卡标识（`x86_64-uefi` / `qemu-virt` / `rpi5` / `dragon-q8b`）。2026-12-10 新增（随 `ospkg` 落地）。 |
| `/proc/boot_id` | File | 单次启动唯一标识，内核启动时生成，不依赖 RTC / NTP 校时。2026-12-10 新增（随 `ospkg` 落地）。 |
| `/proc/trace` | File | 每核事件追踪快照（Chrome Trace JSON），仅 `KERNEL_EVENT_TRACE=1` 的内核存在（`PROCFS_TYPE_TRACE`）。每次打开各自取得一份不可变快照：只读打开，写 / 读写或带 `O_TRUNC` 返回 `EACCES`；`lseek` 只接受 `SEEK_SET` / `SEEK_CUR`（越界返回 `EINVAL` 且不动偏移），`SEEK_END` 返回 `EINVAL`；直接读节点返回 `EOPNOTSUPP`；环表初始化失败时打开返回 `ENOMEM`。构建方式见[构建指南](../build/build.md#每核事件追踪调试构建kernel_event_trace1)，校验器为 `scripts/trace_to_perfetto.py`。2026-12-27 新增（OSREF-5 ①）。 |

`fs_data` encodes both type and PID via `PROCFS_ENCODE(type, pid)` macros. The task list is traversed locklessly via `find_task_by_pid()`.

### procfs 缺口（roadmap P5）

> roadmap 只保留状态指针；底账见 [`../syscall/syscall.md`](../syscall/syscall.md#文件系统接口缺口)。

| 项 | 现状 | 剩余范围 |
|----|------|----------|
| `/proc/<pid>/stat` | **不存在**——per-pid 目录 lookup 只解析 `status` / `maps` / `fd`（`kernel/fs/procfs.c:653-666`，`:666` 返回 `-ENOENT`）；`PROCFS_TYPE_*` 枚举里 `PROCFS_TYPE_STAT 9` 是**全局** `/proc/stat`，不是 per-pid | per-pid `stat` |
| `/proc/<pid>/status` 字段 | 已有 Version/Name/Pid/PPid/State/CPU/Priority/BirthId/StartNs/SampleNs/RuntimeTicks（`kernel/fs/procfs_fmt.c:86-103`）+ **可选 `VmRSS`（`Version: 1` 下由快照的 `has_vm_rss` 门控，`kernel/fs/procfs_fmt.c:105-106`）**；记账口径见 [`../memory/memory.md`](../memory/memory.md#rss-记账与进程内存列2026-12-04--2026-12-05-闭环) | signal mask、`utime`/`stime` |
| `/proc/<pid>/cmdline` | **完全缺失**——`kernel/fs/` 全目录零命中 | `cmdline` |
| `/proc/stat` | ✅ 已就绪，自有 key-value 格式（非 Linux 定长列 ABI），`kernel/fs/procfs_fmt.c:114-146` | — |
| `/proc/platform` / `/proc/boot_id` | ✅ 已就绪（2026-12-10）：`/proc/platform` 取 `arch_platform_name()`（`kernel/fs/procfs.c:617-618`，缺省 `unknown`），`/proc/boot_id` 为启动期生成的单次启动 ID（`kernel/fs/procfs.c:347-372`） | — |
| 用户态挂载入口 | ✅ 已闭环（USBHP-5，2026-12-23）：`SYS_mount`(101) / `SYS_umount2`(102) 与 libc `/bin/mount`、`/bin/umount`；支持 `MS_RDONLY`、`-EBUSY`、`MNT_FORCE`/`MNT_DETACH` 与拔盘后 `umount -f` 清理 | — |

---

## GPT Partition Table (`kernel/fs/gpt.c`, `kernel/include/fs/gpt.h`)

`gpt_scan(dev)` reads and validates a GPT header:

1. Reads LBA 1 (GPT header), checks `"EFI PART"` signature and revision `0x00010000`
2. Validates header CRC32 (computes over header with CRC field zeroed)
3. Reads the partition entry array at `entry_lba`, validates its CRC32
4. For each non-zero entry, creates a partition wrapper `block_device_t` (via `block_device_create_partition`) with offset-adjusted read/write that delegates to the parent device
5. Registers each partition block device in devfs (e.g. `/dev/hda1`, `/dev/hda2`)
6. Returns `gpt_info_t` with up to `GPT_PARTITION_MAX` (16) partitions

The dual-partition layout expects partition 0 = FAT32 ESP, partition 1 = ext2 root.

---

## Init Sequence (`kernel/core/main.c`)

1. `vfs_init()` — zero the mount table
2. `devfs_init()` — mount `/dev`, register built-in char devices (null, zero, random, serial, tty)
3. Register `keyboard` and `fb` char devices; register physical disks as block devices in `/dev`
4. `gpt_scan(block_device_get(0))` — try GPT on the first block device
5. **If GPT found**: mount ext2 partition at `/`, FAT32 at `/boot`
6. **If no GPT** (fallback): mount FAT32 at `/` directly
7. `tmpfs_init()` — mount `/tmp`
8. `procfs_init()` — mount `/proc`
