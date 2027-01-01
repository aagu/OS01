# OPI6PLUS TF 卡分区与 FAT32/EXT2 格式化支持设计规范

> **日期**：2027-01-01　**基准**：`master`（`cf324ce`）　**适用架构**：双架构（`x86_64-clang` / `aarch64-clang`，实机目标 Orange Pi 6 Plus）

## 1. 背景与目标

在 Orange Pi 6 Plus（CIX P1 / Sky1，UEFI/ACPI）上，OS01 已完成从 U 盘启动（`OPI6P-M1`/`M2`），并在真机实测确认板载 Genesys USB TF 读卡器（`05e3:0761`）在插卡状态下可被 `lsblk` 正常识别为 `/dev/usbb`。

为了支撑后续“从 U 盘启动 OS01 并将系统安装到 TF 卡”的完整流程，本阶段需要补齐**在线分区与格式化基础设施**，使 OS01 运行态可直接完成：
1. 在空白或已有旧分区的 `/dev/usbb` 上写入符合 OS01 UEFI 引导规范的 GPT 双分区表（ESP + Linux RootFS），并热刷新内核分区视图（无需重启或拔插）；
2. 在 `/dev/usbb1` 上创建可被 UEFI 固件与 `kernel/fs/fat.c` 挂载读写的 FAT32 文件系统；
3. 在 `/dev/usbb2` 上创建可被 `kernel/fs/ext2.c` 挂载读写且通过 Linux `e2fsck -fn` 校验的 EXT2 文件系统；
4. 立即通过 `/bin/mount` 挂载两个新分区、写入文件并安全 `umount` 落盘，为后续系统安装器（拷贝 `/boot` 与 `/`）提供完整前提。

### 1.1 现状审计与缺口汇总

| 层面 | 现有能力 | 缺口 |
|---|---|---|
| 硬件与 USB 存储 | `xhci_msc` + `usb_msc`（BOT `READ(10)`/`WRITE(10)`、`SYNCHRONIZE CACHE` 降级）；OPI6PLUS 真机 `lsblk` 已识别 `/dev/usbb` | `scsi_test_unit_ready()` 缺少 `REQUEST SENSE` 退避重试，冷启动慢速 TF 卡偶发 `UNIT ATTENTION` 易探测失败 |
| 内核块设备控制面 | `devfs` 支持 `DEVFS_KIND_BLK` 字节级读写与 `close()` 自动 `block_device_flush()` | `devfs_register_blkdev()` 传 `ops = NULL`，无任何块设备 `ioctl`（缺 `BLKGETSIZE64`/`BLKSSZGET`/`BLKROGET`/`BLKFLSBUF`/`BLKRRPART`）；`SYS_fsync` 对 `FD_DEV` 返回 `-EINVAL`；启动期 `kernel/fs/boot.c` 仅扫描启动盘 GPT，非启动盘（TF 卡）已有分区不会自动发布 |
| 用户态工具链 | 已有 `/bin/lsblk`、`/bin/mount`、`/bin/umount` | 无 GPT 分区工具、无 `mkfs.vfat`、无 `mkfs.ext2`（宿主构建依赖 `tools/mkdisk.c` 调用宿主机 `mkfs.vfat`/`mke2fs`） |
| 文件系统内核驱动 | `vfat`（`kernel/fs/fat.c`）与 `ext2`（`kernel/fs/ext2.c`）均已支持读写与 `SYS_mount` | `fat.c` 仅支持 8.3 短文件名（跳过 LFN）；`ext2.c` 拒绝 `EXTENTS` (`0x0040`) 与 `block_size > 4096`。格式化工具必须严格对齐这两套约束 |

### 1.2 范围边界与锁定决策
- **本阶段范围内（In-Scope）**：内核块设备 `ioctl`（含 `BLKRRPART` 热重扫）、`SYS_fsync` 块设备支持、启动期非启动盘 GPT 自动扫描、`usb_msc` TUR 韧性加固、用户态轻量原生工具 `/bin/mkpart`、`/bin/mkfs.vfat`、`/bin/mkfs.ext2`，以及对应的宿主机单测与双架构 QEMU E2E。
- **本阶段范围外（Out-of-Scope）**：系统安装器本身（文件复制、`/boot` 部署、UEFI Boot Entry 写入）、读卡器空槽热插卡介质轮询、`fat.c` LFN 长文件名写入、移植 `e2fsprogs`/`dosfstools` 第三方大包。
- **锁定决策**：
  1. **采用自研轻量原生工具**（`user/mkpart/`、`user/mkfs_vfat/`、`user/mkfs_ext2/` + 共享格式化核心 `user/diskfmt/`），不引入外部大包依赖；核心逻辑与设备 I/O 解耦，可在宿主机直接跑 `hosttests` 并调用 `e2fsck -fn` / `fsck.vfat -n` 做交叉验证。
  2. **Linux 兼容 `ioctl` 编号**：在 `libc/include/sys/ioctl.h` 与内核侧使用与 Linux 一致的 `BLK*` 常量，方便未来兼容第三方工具。
  3. **唯一随机 GUID**：`mkpart` 必须通过 `getrandom()`（`<sys/random.h>` / `SYS_getrandom = 66`）为磁盘与每个分区生成独立 RFC 4122 v4 GUID，避免与 U 盘发生 `kernel/fs/boot.c` 的 GUID 冲突。

---

## 2. 内核块设备控制面设计

### 2.1 `ioctl` ABI 定义（用户态与内核态）

在 `libc/include/sys/ioctl.h` 新增块设备 `ioctl` 宏定义（同时在 `kernel/include/block/blockdev.h` 提供同值内核常量，与 `TCGETS`/`TIOCGPTN` 的既有双端定义模式保持一致）：

| 宏名 | 数值（32-bit unsigned） | 参数类型 | 语义 |
|---|---|---|---|
| `BLKROGET` | `0x0000125EU` | `int *` | 返回 `1`（只读）或 `0`（可写） |
| `BLKRRPART` | `0x0000125FU` | 忽略 | 刷盘、卸载旧分区子设备并重新扫描 GPT |
| `BLKFLSBUF` | `0x00001261U` | 忽略 | 刷新该块设备的 `bcache` 与底层设备写缓存 |
| `BLKSSZGET` | `0x00001268U` | `int *` | 返回逻辑扇区大小（字节，通常为 `512`） |
| `BLKGETSIZE64` | `0x80081272U` | `uint64_t *` | 返回设备总容量（字节：`sector_count * sector_size`） |

> **ABI 细节**：`kernel/syscall/sys_fs.c` 中 `SYS_ioctl` 将 `request` 以 `int` 传入 `devfs_ioctl_file(f, cmd, arg)`。由于 `BLKGETSIZE64` 最高位为 `1`，内核匹配时必须沿用 `kernel/tty/pty.c:241` 的既有写法，强转为 `(unsigned int)cmd` 后再与宏比较，避免有符号扩展或 `-Wsign-compare` 问题。

### 2.2 `devfs` 块设备 `ioctl` 分发与边界校验

在 `kernel/fs/devfs.c` 的 `devfs_ioctl_file()` 与 `devfs_ioctl_node()` 中，于 `dev->ops` 检查之前增加 `if (dev->kind == DEVFS_KIND_BLK)` 分支，调用内部函数 `devfs_blk_ioctl(block_device_t *bdev, int cmd, void *arg, bool from_user)`：
- `devfs_ioctl_file()`（由 `SYS_ioctl` 调用）传入 `from_user = true`；
- `devfs_ioctl_node()`（可能由内核态代码直接传内核缓冲区调用）传入 `from_user = false`。
- 写回辅助函数 `blk_ioctl_copy_out(void *dst, const void *src, size_t len, bool from_user)`：
  - 若 `!dst` 返回 `-EFAULT`；
  - `from_user == true`（且非 `OS01_HOST_TEST`）时调用 `copy_to_user_ft(dst, src, len)`（`kernel/fs/devfs.c:8` 已包含 `<memory/uaccess.h>`），失败返回 `-EFAULT`；
  - `from_user == false` 或 `OS01_HOST_TEST` 下直接 `memcpy(dst, src, len)`。

具体命令处理：
1. **设备有效性检查**：若 `!bdev` 返回 `-ENODEV`；若 `bdev->unplugged` 返回 `-EIO`；若 `!bdev->present` 返回 `-ENODEV`。
2. **`BLKGETSIZE64`**：
   - 检查乘法不溢出（`bdev->sector_size == 0 || bdev->sector_count > UINT64_MAX / bdev->sector_size` → `-EOVERFLOW`）。
   - 计算 `uint64_t bytes = bdev->sector_count * (uint64_t)bdev->sector_size`，调用 `blk_ioctl_copy_out`。
3. **`BLKSSZGET`**：
   - `int ssz = (int)bdev->sector_size`，调用 `blk_ioctl_copy_out`。
4. **`BLKROGET`**：
   - `int ro = (bdev->read_only || !bdev->ops || !bdev->ops->write) ? 1 : 0`，调用 `blk_ioctl_copy_out`。
5. **`BLKFLSBUF`**：
   - 调用 `block_device_flush(bdev)` 并返回其状态码。
6. **`BLKRRPART`**：
   - 仅允许对整盘（`bdev->kind == BLOCK_DISK`）调用；若对分区（`BLOCK_PARTITION`）调用，直接返回 `-EINVAL`。
   - 调用 `block_device_reread_partitions(bdev)`（见 §2.3）。
7. 其他未知 `cmd` 返回 `-ENOTTY`。

> **注**：`libc/include/sys/ioctl.h` 仅新增宏常量，不新增函数符号；`scripts/audit_libc_api.py --audit` 需验证通过。

### 2.3 `BLKRRPART` 热重扫机制与锁序保证

在 `kernel/block/blockdev.c` 新增 `int block_device_reread_partitions(block_device_t *disk)`，并补充以下协作原语：

1. **导出 VFS 命名空间锁与挂载占用检查**（`kernel/fs/vfs.c` + `kernel/include/fs/vfs.h`）：
   - 将 `kernel/fs/vfs.c:74-87` 中原有的 `static inline void vfs_ns_lock(void)` / `vfs_ns_unlock(void)` 提升为非 `static` 导出函数，并在 `kernel/include/fs/vfs.h` 中声明；
   - 新增导出函数 `bool vfs_bdev_tree_is_mounted_locked(const block_device_t *disk)`：要求调用方已持有 `vfs_ns_lock()`，内部加 `rwlock_read_lock(&mount_lock)` 遍历 `mount_list`，若存在任意 `mp` 满足 `mp->dev == disk || (mp->dev && mp->dev->parent == disk)` 则返回 `true`；
   - 在 `kernel/block/blockdev.c` 中以 `__attribute__((weak))` 声明 `vfs_ns_lock`、`vfs_ns_unlock`、`vfs_bdev_tree_is_mounted_locked`、`gpt_scan`（未链接 `vfs.c` / `gpt.c` 的独立块设备宿主机测试自动回退为空操作/`false`）。
2. **仅注销分区子设备**（`kernel/block/blockdev.c` 内部函数 `block_device_unregister_partitions(block_device_t *disk)`）：
   - 复用 `block_device_unregister()` 既有的 `BLOCKDEV_UNREG_BATCH` 分批收集逻辑：在 `g_registry_lock` 下找到所有 `child->dev.parent == disk` 的条目并调用 `block_retire_one_locked()`，**但不注销 `disk` 本身**；
   - 释放 `g_registry_lock` 后逐个调用 `devfs_unregister(batch[i].name)`，并在 `release != NULL` 时执行 `batch[i].release(batch[i].dev)`（释放 `partition_ctx_t`；若存在 in-flight I/O，则由 `block_io_leave()` 延后释放）。
   - 已打开旧分区节点的用户态 fd 在后续读写时会因 `devfs_acquire_node_ex()` 返回 `-ENODEV` 安全失败，`close()` 时 `devfs_release_file()` 亦安全退出；新发布同名节点（如 `/dev/usbb1`）分配新 `devfs_node_t.id`，与已退役节点互不冲突。
3. **`block_device_reread_partitions(block_device_t *disk)` 执行序列**：
   ```
   1. 校验 disk != NULL && disk->kind == BLOCK_DISK（否则 -EINVAL）；
      校验 disk->present && !disk->unplugged（否则 -EIO）。
   2. mutex_lock(&g_blk_reread_lock)          // 串行化并发 BLKRRPART
   3. if (vfs_ns_lock) vfs_ns_lock()          // 阻止并发 mount/umount 竞态（防 TOCTOU）
   4. 若 vfs_bdev_tree_is_mounted_locked && vfs_bdev_tree_is_mounted_locked(disk)
      → 解锁并返回 -EBUSY
   5. rc = block_device_flush(disk)           // 将用户态刚写入的 GPT 脏扇区刷盘
      若 rc != 0 → 解锁并返回 rc
   6. block_device_unregister_partitions(disk) // 卸载旧分区节点（若有）
   7. bcache_drop_device(disk)                // 丢弃旧缓存，确保从介质重读最新 GPT
   8. 重新检查 disk->present && !disk->unplugged（防中途热拔出，否则 -EIO）
   9. 若 gpt_scan 存在，调用 gpt_scan(disk)：
      - 若返回非 NULL：新分区已通过 devfs_register_blkdev() 发布，kfree(gpt)，返回 0；
      - 若返回 NULL：说明盘上无有效 GPT（如已被擦除），0 分区也属于合法重扫结果，返回 0。
   10. if (vfs_ns_unlock) vfs_ns_unlock()
   11. mutex_unlock(&g_blk_reread_lock)
   ```

**`CONFIG_KERNEL_LOCKDEP=1` 锁序分析**：
- 既有 VFS 路径锁序：`vfs_ns_lock` → `mount_lock` / `devfs_lock` / `g_registry_lock` / `bcache` / 驱动锁（如 `usb_msc_dev.lock`）。
- 新增 `g_blk_reread_lock` 仅位于 `block_device_reread_partitions()` 最外层，锁序严格为：`g_blk_reread_lock` → `vfs_ns_lock` → 其余子系统锁，与所有现有路径无环，且 `g_blk_reread_lock` / `vfs_ns_lock` 均为可睡眠 mutex，完全满足 `ASSERT_CAN_SLEEP()` 契约。

### 2.4 `SYS_fsync` 支持块设备

在 `kernel/syscall/sys_fs.c` 的 `case SYS_fsync:` 中：
- 保留 `f->type == FD_VFS` 既有路径（`shared_backing_sync_file(f->node)`）。
- 新增 `f->type == FD_DEV` 分支，调用 `devfs_fsync_file(f)`（在 `kernel/fs/devfs.c` 实现并在 `kernel/include/fs/devfs.h` 声明）：
  - `devfs_acquire_node(f->node)` 获取 `dev`；
  - 若 `dev->kind == DEVFS_KIND_BLK`，取 `block_device_t *bdev = dev->private_data`，校验 `bdev->present && !bdev->unplugged`（否则 `-EIO`），调用 `block_device_flush(bdev)` 并返回结果；
  - 若 `dev->kind != DEVFS_KIND_BLK`（字符设备等），返回 `-EINVAL`。

### 2.5 启动期非启动盘 GPT 自动扫描

在 `kernel/fs/boot.c` 中：
- 让 `mount_disk_by_guid()` 与 `mount_partitioned_disk()` 通过输出参数 `block_device_t **out_boot_disk` 返回已扫描的启动盘指针（`matched_disk` 或 `block_device_get(0)`）。
- 在 `fs_boot_mounts()` 根文件系统挂载完成之后、返回之前，新增 `scan_secondary_disks(block_device_t *boot_disk)`：
  - 遍历 `block_device_count()`，对每个 `dev != boot_disk && dev->kind == BLOCK_DISK && dev->present && !block_disk_has_partitions(dev)` 的物理盘执行一次 `gpt_scan(dev)`（忽略 `NULL` 返回，若非 `NULL` 则 `kfree(gpt)` 并记录 info 日志）。
  - **显式跳过 `boot_disk`** 的必要性：一方面避免对单分区 FAT32 回退启动盘重复扫描；另一方面保证 `hosttests/cases/test_device_boot.c` 与 `hosttests/cases/test_boot_failure_mounts.c` 中不注册真实子分区的 `gpt_scan` mock 不会被二次调用导致 `s_mock_gpt` 重复释放。
- `block_disk_has_partitions(const block_device_t *disk)` 在 `kernel/block/blockdev.c` 中持 `g_registry_lock` 扫描是否存在 `child->dev.parent == disk`。

### 2.6 `usb_msc` `TEST UNIT READY` 韧性加固

在 `kernel/driver/usb_msc.c` 中：
- 在 `#ifndef OS01_HOST_TEST` 下引入 `<time/sleep.h>`；在 `OS01_HOST_TEST` 下将延时定义为无操作宏，避免拖慢或破坏 USB MSC 宿主机单测。
- 改进 `scsi_test_unit_ready()`：当 `rc == -EIO && m->bot.last_csw_status == 1` 时发送 `scsi_request_sense()`：
  - 若 `key == 0x06`（`UNIT ATTENTION`）或 `key == 0x02 && asc == 0x04 && ascq == 0x01`（`BECOMING READY`），调用 `ksleep_ms(50)`（`ksleep_ms` 在调度器就绪前自动退化为 `mdelay()`，调度器就绪后走定时器等待队列）并重试（总重试上限 10 次，最多 ~500 ms）；
  - 若 `key == 0x02 && asc == 0x3A`（`MEDIUM NOT PRESENT`，空读卡器），直接快速失败返回 `-ENODEV`，避免空槽拖慢启动。

---

## 3. 用户态分区与格式化工具设计

### 3.1 模块划分与代码组织

为兼顾可测试性（宿主机 `hosttests` 直接验证磁盘格式与 `e2fsck`/`fsck.vfat` 兼容性）和 OS01 动态链接构建，采用**“纯 C 格式化库 + 轻量 CLI 入口”**分层：

```
user/diskfmt/
  diskfmt_io.h       // 统一抽象写接口（diskfmt_io_t: write_at / read_at / sync / total_bytes / sector_size / get_random）
  gpt_fmt.h / .c     // Protective MBR + Primary/Backup GPT + CRC32 + RFC4122 v4 GUID
  fat32_fmt.h / .c   // FAT32 BPB / FSInfo / Backup Boot / FAT 表 / 根目录簇生成
  ext2_fmt.h / .c    // EXT2 Superblock / GDT / Bitmaps / Inode Table / root + lost+found 生成
user/diskfmt/cli_common.h / .c // 通用安全防线（/proc/mounts、/proc/block、ioctl、--yes）
user/mkpart/{main.c,app.mk}    // /bin/mkpart 目录型应用
user/mkfs_vfat/{main.c,app.mk} // /bin/mkfs.vfat 目录型应用
user/mkfs_ext2/{main.c,app.mk} // /bin/mkfs.ext2 目录型应用
```

- 三个目录型应用通过 `user/apps.mk` 自动收录（`APP_SHARED_SOURCES` 复用 `diskfmt/*.c`，避免 `flat_program` 单 `.o` 限制），并加入 `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS`（产出 `mkpart.elf`、`mkfs_vfat.elf`、`mkfs_ext2.elf`），在 `config/packages/apps/recipe.json` 中分别映射为 `/bin/mkpart`、`/bin/mkfs.vfat`、`/bin/mkfs.ext2`（与 `lsblk.elf` → `/bin/lsblk` 路径一致，无需修改 `config/rootfs.mk` 或 `mk/components/image.mk`）。
- `user/diskfmt/*.c` 无 OS01 特有 syscall 依赖，可直接被 `hosttests/cases/test_diskfmt.c` 链接编译。

### 3.2 通用安全防线（三个 CLI 共享）

1. **挂载检查**：解析 `/proc/mounts`（复用 `user/lsblk.c` 的解析逻辑），若目标设备本身或其任意分区（对整盘而言，如 `/dev/usbb` 对应的 `/dev/usbb1`、`/dev/usbb2`）处于已挂载状态，立即拒绝执行并退出码 `1`。
2. **整盘 vs 分区防误操作**：
   - `mkpart` 仅允许操作整盘（检查 `/proc/block` 中 `TYPE == disk`，`--image-file` 除外）；
   - `mkfs.vfat` / `mkfs.ext2` 若检测到目标为整盘（`/proc/block` 中 `TYPE == disk`）且未显式传 `--force`，拒绝格式化整盘，防止误抹分区表。
3. **显式确认**：破坏性写入默认要求 `--yes`（支持非交互脚本/QEMU 自动化）；未传 `--yes` 时若 stdin 为 TTY 则打印目标设备、容量并要求输入 `yes`，否则直接报错退出。
4. **容量与扇区获取**：优先通过 `ioctl(fd, BLKGETSIZE64, &bytes)` 与 `ioctl(fd, BLKSSZGET, &ssz)` 获取；仅接受 `ssz == 512`。若传入 `--image-file`（便于测试/离盘制作），允许对普通文件使用 `fstat().st_size` 并跳过 `BLKRRPART`。
5. **落盘顺序**：所有写操作完成后依次执行 `fsync(fd)` →（`mkpart` 额外调用 `ioctl(fd, BLKRRPART)`）→ `close(fd)`，任何一步返回错误均报非零退出码。

### 3.3 `/bin/mkpart`（GPT 双分区工具）

- **命令行接口**：
  ```sh
  mkpart --gpt-esp-ext2 [--esp-mb <N>] [--yes] [--image-file] <device>
  ```
  - `--esp-mb`：ESP 分区大小（单位 MiB），默认 `64`，合法范围 `[34, total_mb - 32]`（下限 `34 MiB` 保证 FAT32 至少拥有 65525 个 512B 簇）。
- **GPT 几何布局**：
  - 逻辑扇区大小 `512` 字节，最小磁盘容量要求 `128 MiB`（`262144` 扇区）。
  - **LBA 0**：Protective MBR（`boot_indicator = 0x00`、`os_type = 0xEE`、`starting_lba = 1`、`size_in_lba = min(total_sectors - 1, 0xFFFFFFFFU)`、`0x55AA`）。
  - **LBA 1**：Primary GPT Header（`signature = "EFI PART"`、`revision = 0x00010000`、`header_size = 92`、`my_lba = 1`、`alternate_lba = total_sectors - 1`、`first_usable_lba = 34`、`last_usable_lba = total_sectors - 34`、`part_entry_lba = 2`、`num_part_entries = 128`、`part_entry_size = 128`）。
  - **LBA 2..33**：Primary Partition Entry Array（128 × 128B = 16 KiB）：
    - **Partition 1（ESP）**：`start_lba = 2048`（1 MiB 对齐），`end_lba = 2048 + esp_sectors - 1`，Type GUID = `C12A7328-F81F-11D2-BA4B-00A0C93EC93B`，Name = UTF-16LE `"EFI System"`。
    - **Partition 2（RootFS）**：`start_lba = align_up(p1_end + 1, 2048)`，`end_lba = last_usable_lba`，Type GUID = `0FC63DAF-8483-4772-8E79-3D69D8477DE4`，Name = UTF-16LE `"OS01 Root"`。
    - Disk GUID 与两个 Partition Unique GUID 均由 `getrandom()` 填充并按 RFC 4122 v4 置位（version=4, variant=10xx）。
  - **LBA `total_sectors - 33 .. total_sectors - 2`**：Backup Partition Entry Array（与 Primary 逐字节一致）。
  - **LBA `total_sectors - 1`**：Backup GPT Header（`my_lba = total_sectors - 1`、`alternate_lba = 1`、`part_entry_lba = total_sectors - 33`，重算 `header_crc32`）。
  - **残留签名清理**：向 Partition 1 与 Partition 2 的前 64 KiB 写零，避免旧的 BPB/Superblock 干扰后续挂载。

### 3.4 `/bin/mkfs.vfat`（FAT32 格式化工具）

- **命令行接口**：
  ```sh
  mkfs.vfat [-n LABEL] [--force] [--yes] [--image-file] <device>
  ```
  - `-n LABEL`：卷标（最多 11 个大写 ASCII 字符，默认 `"OS01_ESP   "`）。
- **FAT32 参数计算（对齐 Microsoft `fatgen103` 与 `kernel/fs/fat.c`）**：
  - 固定参数：`bytes_per_sector = 512`、`reserved_sectors = 32`、`num_fats = 2`、`root_cluster = 2`、`fs_info = 1`、`backup_boot = 6`、`media = 0xF8`、`boot_sig = 0x29`、`fs_type = "FAT32   "`、`sectors_per_fat_16 = 0`、`root_entries = 0`、`total_sectors_16 = 0`。
  - **簇大小自动选择**（确保有效簇数 `>= 65525` 且 `< 0x0FFFFFF5`）：
    - `< 260 MiB` → `spc = 1`（512 B/簇）
    - `[260 MiB, 8 GiB)` → `spc = 8`（4 KiB/簇）
    - `[8 GiB, 16 GiB)` → `spc = 16`（8 KiB/簇）
    - `[16 GiB, 32 GiB)` → `spc = 32`（16 KiB/簇）
    - `>= 32 GiB` → `spc = 64`（32 KiB/簇）
  - **FAT 大小计算**：
    ```c
    uint64_t tmp1 = total_sectors - reserved_sectors;
    uint64_t tmp2 = (uint64_t)256 * spc + num_fats;
    uint32_t fat_sz = (uint32_t)((tmp1 + tmp2 - 1) / tmp2);
    uint64_t data_sectors = total_sectors - reserved_sectors - (uint64_t)num_fats * fat_sz;
    uint64_t cluster_count = data_sectors / spc;
    // 校验 65525 <= cluster_count <= 0x0FFFFFF4，否则报错退出
    ```
  - **磁盘写入**：
    1. 扇区 0（BPB + `0x55AA`）与扇区 6（Backup Boot 副本）；
    2. 扇区 1（FSInfo：`FSI_LeadSig = 0x41615252`、`FSI_StrucSig = 0x61417272`、`FSI_Free_Count = cluster_count - 1`、`FSI_Nxt_Free = 3`、`FSI_TrailSig = 0xAA550000`）与扇区 7（Backup FSInfo 副本）；其余保留扇区清零；
    3. 两份 FAT 表（FAT1 起始 LBA 32，FAT2 起始 `32 + fat_sz`）：首扇区写入 `FAT[0] = 0x0FFFFFF8`、`FAT[1] = 0x0FFFFFFF`、`FAT[2] = 0x0FFFFFFF`（根目录簇 EOC），其余 FAT 扇区按 64 KiB 块清零；
    4. 根目录簇（cluster 2，起始 LBA `32 + 2 * fat_sz`）：清零整个簇；若设置了卷标，在偏移 0 写入 32B `FAT_ATTR_VOLUME_ID`（`0x08`）目录项。
  - **与 `kernel/fs/fat.c` 兼容性**：完全满足 `fat32_init()` 所有校验，且写入的 `root_cluster = 2` 与 `fs_info` 同时兼容 EDK2 `FatDxe` UEFI 固件与 Linux `fsck.vfat`。

### 3.5 `/bin/mkfs.ext2`（EXT2 格式化工具）

- **命令行接口**：
  ```sh
  mkfs.ext2 [-L LABEL] [--force] [--yes] [--image-file] <device>
  ```
  - `-L LABEL`：卷标（最多 16 字节，默认 `"OS01_ROOT"`）。
- **EXT2 参数计算（对齐 `kernel/fs/ext2.c` 与 Linux `e2fsck -fn`）**：
  - 固定块与 inode 规格：`block_size = 4096`（`s_log_block_size = 2`、`s_first_data_block = 0`）、`inode_size = 128`、`s_rev_level = 1`（`EXT2_DYNAMIC_REV`）、`s_first_ino = 11`、`s_magic = 0xEF53`。
  - 最小分区要求：`>= 8 MiB`（`2048` 个 4 KiB 块），最大容量上限受 32 位块号限制（`<= 16 TiB`，对 TF 卡完全充裕）。
  - 特性标志：
    - `s_feature_compat = 0`
    - `s_feature_incompat = 0x0002`（`EXT2_FEATURE_INCOMPAT_FILETYPE`，**严禁**设置 `EXTENTS`/`64BIT`）
    - `s_feature_ro_compat = 0x0001`（`EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER`，仅在 group 0、1 及 3/5/7 的幂次 group 写备份超级块与 GDT，避免大容量 TF 卡冗余写入）
  - 块组划分：
    - `blocks_per_group = 32768`（每组 128 MiB）；
    - `num_groups = (total_blocks + blocks_per_group - 1) / blocks_per_group`；若最后一组剩余块数不足容纳该组元数据（bitmap + inode table + 至少 16 数据块），则裁剪 `total_blocks` 舍去尾组（与 `mke2fs` 行为一致）。
    - `inodes_per_group`：按约每 16 KiB 数据分配 1 个 inode 计算，向下对齐到 `inodes_per_block`（32），限制在 `[1024, 32768]` 且不超过 `blocks_per_group`；`inode_table_blocks = (inodes_per_group * 128) / 4096`。
    - `gdt_blocks = (num_groups * 32 + 4095) / 4096`。
  - **每组元数据布局**：
    - 判定 `has_super(g)`：`g == 0 || g == 1 || is_power_of(g, 3) || is_power_of(g, 5) || is_power_of(g, 7)`。
    - 组起始块 `g_base = g * blocks_per_group`：
      - 若 `has_super(g)`：块 `g_base` 放 Superblock（group 0 的 SB 位于块 0 内偏移 1024 字节处；备份 group `g > 0` 在 `block_size == 4096` 时 SB 位于块 `g_base` 内偏移 0 字节处，GDT 从 `g_base + 1` 起占 `gdt_blocks` 块，`s_block_group_nr = g`）；
      - 紧接着放 `bg_block_bitmap`（1 块）、`bg_inode_bitmap`（1 块）、`bg_inode_table`（`inode_table_blocks` 块）。
    - **位图尾填充（`e2fsck` 强要求）**：
      - `block_bitmap` 中该组已占用元数据块（以及 group 0 的 root / `lost+found` 数据块）置 `1`；若最后一组 `group_blocks < blocks_per_group`，位 `[group_blocks, blocks_per_group)` 全部置 `1`。
      - `inode_bitmap` 中 group 0 的 inode 1..11（位 0..10）置 `1`；所有组中位 `[inodes_per_group, 32768)` 全部置 `1`。
  - **初始目录与 inode**：
    - **Inode 2（`/`）**：`i_mode = 0040755`、`i_size = 4096`、`i_links_count = 3`、`i_blocks = 8`（8 × 512B）、`i_block[0] = root_data_blk`。目录块含 3 项：`.`（ino=2, `FT_DIR`, rec_len=12）、`..`（ino=2, `FT_DIR`, rec_len=12）、`lost+found`（ino=11, `FT_DIR`, rec_len=4072）。
    - **Inode 11（`lost+found`）**：`i_mode = 0040700`、`i_size = 4096`、`i_links_count = 2`、`i_blocks = 8`、`i_block[0] = lnf_data_blk`。目录块含 2 项：`.`（ino=11, `FT_DIR`, rec_len=12）、`..`（ino=2, `FT_DIR`, rec_len=4084）。
    - Group 0 `bg_used_dirs_count = 2`，其他组为 `0`；精确汇总 `s_free_blocks_count` 与 `s_free_inodes_count`。
  - **性能**：仅写入元数据块（128 GiB TF 卡约需写入 ~15–20 MiB 元数据），无需清零全部数据区，USB 读卡器上数秒即可完成。

---

## 4. 风险与边界处理

| 风险点 | 缓解措施 |
|---|---|
| `BLKRRPART` 与 `mount` 并发竞争（TOCTOU） | `block_device_reread_partitions()` 全程持 `g_blk_reread_lock` → `vfs_ns_lock()`，在确认无挂载并完成旧分区注销与新 GPT 扫描前阻塞并发挂载 |
| `bcache` 缓存旧分区表或丢失新 GPT | `BLKRRPART` 先执行 `block_device_flush(disk)` 再 `bcache_drop_device(disk)` 后调 `gpt_scan(disk)`，保证介质落盘且读回真实介质数据 |
| 启动期二次扫描破坏 `test_device_boot` mock | `scan_secondary_disks(boot_disk)` 显式跳过已扫描的 `boot_disk`，不依赖 `!block_disk_has_partitions(dev)` 单独判定 |
| 内核态调用 `devfs_ioctl_node()` 触发 `-EFAULT` | `devfs_blk_ioctl()` 区分 `from_user` 标志，仅用户态 `devfs_ioctl_file()` 走 `copy_to_user_ft()` |
| U 盘与 TF 卡 GPT GUID 碰撞导致启动失败 | `mkpart` 强制调用 `getrandom()` 生成唯一 Disk GUID 与 Partition GUID；若 `getrandom()` 失败直接报错退出，绝不降级为常量 GUID |
| 误格式化正在使用的 U 盘系统盘 | 用户态查 `/proc/mounts` 拒绝已挂载设备；内核态 `BLKRRPART` 拒绝已挂载整盘返回 `-EBUSY` |
| `e2fsck` / `fsck.vfat` 兼容性偏差 | 宿主机 `test_diskfmt` 生成真实镜像并直接运行 `kernel/fs/fat.c` + `kernel/fs/ext2.c` 挂载测试，同时在宿主机环境存在 `e2fsck`/`fsck.vfat` 时作为自动化验收门禁 |

---

## 5. 验收标准

1. **静态与接口审计**：`python3 scripts/audit_libc_api.py --audit`、`make check-test-catalog` 通过。
2. **宿主机单测**：
   - `test_blk_ioctl`：覆盖 `BLKGETSIZE64`/`BLKSSZGET`/`BLKROGET`/`BLKFLSBUF`/`BLKRRPART`（正常重扫、擦除回 0 分区、已挂载 `-EBUSY`、分区 fd `-EINVAL`、拔出 `-EIO`、NULL `-EFAULT`）及 `SYS_fsync` 块设备/字符设备分支；
   - `test_diskfmt`：覆盖 GPT（双份头+CRC32+随机 GUID）、FAT32（64 MiB / 512 MiB 两档簇大小）、EXT2（32 MiB 单组 / 256 MiB 多组 + `SPARSE_SUPER`），并验证 `gpt_scan` + `fat32_init` + `ext2_init` 读写闭环及 `e2fsck -fn` / `fsck.vfat -n` 零报错；
   - 既有 `test_device_boot`、`test_boot_failure_mounts`、`test_blockdev`、`test_vfs_mount`、`test_usb_msc` 零回归。
3. **双架构构建**：`x86_64-clang`（含 `KERNEL_LOCKDEP=1`）与 `aarch64-clang`（`qemu-virt`、`rpi5`、`opi6plus`）的 `kernel`、`user`、`BOOTX64.EFI`/`BOOTAA64.EFI` 全部编译通过。
4. **双架构 QEMU E2E**：挂载一块空白副盘，进入 OS01 依次执行 `mkpart --gpt-esp-ext2 --yes` → `mkfs.vfat --yes` → `mkfs.ext2 --yes` → `mount -t vfat` / `mount -t ext2` → 写入并校验文件 → `umount`，退出 QEMU 后在宿主机对副盘镜像校验 GPT、FAT32 与 EXT2 完整性。
5. **OPI6PLUS 真机验证**：U 盘启动后对 `/dev/usbb` 完成分区、格式化、挂载写入测试文件、卸载、冷重启，重启后 `/dev/usbb1` 与 `/dev/usbb2` 自动识别且挂载文件内容完好。
