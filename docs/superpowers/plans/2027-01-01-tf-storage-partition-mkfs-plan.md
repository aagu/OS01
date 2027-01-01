# OPI6PLUS TF 卡分区与 FAT32/EXT2 格式化支持实施计划

> **日期**：2027-01-01　**基准**：`master`（`cf324ce`）　**关联规范**：[`docs/superpowers/specs/2027-01-01-tf-storage-partition-mkfs-design.md`](../specs/2027-01-01-tf-storage-partition-mkfs-design.md)

## 里程碑与垂直切片划分

按「单里程碑独立可编译、可验证、可独立提交」拆分为 3 个递进阶段，每个里程碑均包含对应实现与自动化验收门禁：

---

### M1：内核块设备控制面（`BLK*` ioctl、`BLKRRPART` 热重扫、`SYS_fsync`、次盘 GPT 扫描与 `usb_msc` TUR 加固）

- **目标**：补齐内核块设备控制面与热重扫能力，使运行态用户程序可查询磁盘容量/扇区大小、刷盘并在写入 GPT 后免重启刷新 `/dev/usbb1`、`/dev/usbb2`，同时保证启动期已插卡的次盘自动发布分区且不破坏既有 `test_device_boot`、`test_boot_failure_mounts`、`test_gpt_bootdev` 等宿主机单测。
- **改动文件**：
  1. `libc/include/sys/ioctl.h`：新增 Linux 兼容块设备 ioctl 常量 `BLKROGET`（`0x0000125EU`）、`BLKRRPART`（`0x0000125FU`）、`BLKFLSBUF`（`0x00001261U`）、`BLKSSZGET`（`0x00001268U`）、`BLKGETSIZE64`（`0x80081272U`）。
  2. `kernel/include/block/blockdev.h`：同步定义上述 5 个 `BLK*` 常量，并声明 `int block_device_reread_partitions(block_device_t *disk)` 与 `bool block_disk_has_partitions(const block_device_t *disk)`。
  3. `kernel/include/fs/vfs.h` & `kernel/fs/vfs.c`：
     - 将 `vfs_ns_lock()` / `vfs_ns_unlock()` 从 `static inline` 提升为非 `static` 导出函数并在 `vfs.h` 声明；
     - 新增导出函数 `bool vfs_bdev_tree_is_mounted_locked(const block_device_t *disk)`（在已持 `vfs_ns_lock()` 下加 `mount_lock` 读锁检查 `mount_list` 中是否有 `mp->dev == disk || (mp->dev && mp->dev->parent == disk)`）。
  4. `kernel/block/blockdev.c`：
     - 以 `__attribute__((weak))` 声明 `vfs_ns_lock`、`vfs_ns_unlock`、`vfs_bdev_tree_is_mounted_locked`、`gpt_scan`（确保独立块设备 hosttests 零链接依赖）；
     - 实现 `block_disk_has_partitions(const block_device_t *disk)`；
     - 实现内部函数 `block_device_unregister_partitions(block_device_t *disk)`（复用 `BLOCKDEV_UNREG_BATCH` + `block_retire_one_locked` 仅退役子分区并释放 `devfs` 节点与 `partition_ctx_t`）；
     - 新增 `static mutex_t g_blk_reread_lock` 与幂等初始化标志 `g_blk_reread_lock_ready`（在 `block_device_init()` 中且在 `block_device_reread_partitions()` 首次使用前幂等调用 `mutex_init()`，遵循 `blockdev.c` 既有不重置注册表状态的约定）；
     - 实现 `block_device_reread_partitions(block_device_t *disk)`：校验整盘与在位 → 加 `g_blk_reread_lock` → 若 `vfs_ns_lock` 非空则加锁 → 检查挂载占用（已挂载返回 `-EBUSY`）→ `block_device_flush(disk)` → `block_device_unregister_partitions(disk)` → `bcache_drop_device(disk)` → 二次检查在位 → 若 `gpt_scan` 非空则调用 `gpt_scan(disk)`（非 NULL 时 `kfree(gpt)`）→ 依逆序解锁。
  5. `kernel/include/fs/devfs.h` & `kernel/fs/devfs.c`：
     - 新增 `blk_ioctl_copy_out(dst, src, len, from_user)` 与 `devfs_blk_ioctl(bdev, cmd, arg, from_user)`（以 `(unsigned int)cmd` 匹配 5 个 `BLK*` 命令，处理 `-ENODEV`、`-EIO`、`-EFAULT`、`-EOVERFLOW`、`-EINVAL`、`-ENOTTY`）；
     - 在 `devfs_ioctl_file()`（传 `from_user = true`）与 `devfs_ioctl_node()`（传 `from_user = false`）的 `dev->ops` 检查前接入 `if (dev->kind == DEVFS_KIND_BLK)` 分支；
     - 新增并声明 `int devfs_fsync_file(file_t *f)`：对 `DEVFS_KIND_BLK` 校验在位后调用 `block_device_flush(bdev)`，其余设备返回 `-EINVAL`。
  6. `kernel/syscall/sys_fs.c`：在 `case SYS_fsync:` 中放行 `f->type == FD_DEV` 并调用 `devfs_fsync_file(f)`。
  7. `kernel/fs/boot.c`：
     - 以 `__attribute__((weak))` 声明 `bool block_disk_has_partitions(const block_device_t *disk)`（未链接 `blockdev_production.o` 的 `test_boot_failure_mounts`、`test_gpt_bootdev` 默认回退为 `false`）；
     - 为静态辅助函数 `mount_disk_by_guid()` 与 `mount_partitioned_disk()` 增加 `block_device_t **out_boot_disk` 输出参数；
     - 新增 `scan_secondary_disks(block_device_t *boot_disk)`，在 `fs_boot_mounts()` 根挂载完成后扫描所有 `dev != boot_disk && dev->kind == BLOCK_DISK && dev->present && !(block_disk_has_partitions && block_disk_has_partitions(dev))` 的物理盘（调用 `gpt_scan(dev)` 并 `kfree(gpt)`）。
  8. `kernel/driver/usb_msc.c`：在 `#ifndef OS01_HOST_TEST` 下引入 `<time/sleep.h>`；前置声明并复用文件内既有的 `scsi_request_sense()`（`usb_msc.c:392`），在 `scsi_test_unit_ready()` 遇到 `CHECK CONDITION` 时解析 sense：对 `UNIT ATTENTION`（`0x06`）和 `BECOMING READY`（`0x02/0x04/0x01`）调用 `ksleep_ms(50)` 重试（上限 10 次），对 `MEDIUM NOT PRESENT`（`0x02/0x3A`）快速返回 `-ENODEV`。
  9. `hosttests/cases/test_blk_ioctl.c`、`hosttests/mk/fs.mk`、`config/test-scenarios.json`：
     - 在 `hosttests/mk/fs.mk` 定义 `LINK_GROUP_blk-ioctl`（组合 `devfs_vfs_production.o`、`vfs_production.o`、`blockdev_production.o`、`bcache_production.o`、`gpt_production.o` 等必要目标）；
     - 在 `config/test-scenarios.json` 手工登记新场景 ID；
     - 在 `hosttests/cases/test_blk_ioctl.c` 头部写明 `/* @os01-test ... link: blk-ioctl ... scenarios: [...] */`，覆盖 `BLKGETSIZE64`/`BLKSSZGET`/`BLKROGET`/`BLKFLSBUF`/`BLKRRPART` 全量正向与负向用例（合法 GPT 重扫、擦除回 0 分区、挂载占用 `-EBUSY`、分区 fd `-EINVAL`、拔出 `-EIO`、NULL `-EFAULT`、未知 cmd `-ENOTTY`）以及 `devfs_fsync_file()` 块设备/字符设备用例；
     - 运行 `python3 tools/tests/scan_tests.py --write` 重新生成 `config/test-catalog.json` 与 `mk/generated/test-*.mk`。
- **M1 验收门禁**：
  - `python3 scripts/audit_libc_api.py --audit`
  - `python3 tools/tests/scan_tests.py --check-drift` & `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog`
  - 定向宿主机单测：`test_blk_ioctl`、`test_device_boot`、`test_boot_failure_mounts`、`test_block_device_ops`、`test_bcache`、`test_vfs_mount`、`test_usb_msc`、`test_gpt_bootdev` 全部 PASS
  - 双架构内核构建：`x86_64-clang`（`KERNEL_LOCKDEP=0` 与 `KERNEL_LOCKDEP=1`）及 `aarch64-clang`（`qemu-virt`、`rpi5`、`opi6plus`）全部编译通过

---

### M2：共享格式化库（`user/diskfmt/`）与 `/bin/mkpart`、`/bin/mkfs.vfat`、`/bin/mkfs.ext2`

- **目标**：实现零外部依赖的 GPT/FAT32/EXT2 格式化核心库与三个用户态目录型应用，打包进 `apps` 软件包，并在宿主机通过 OS01 自身内核文件系统驱动（`gpt_scan` / `fat32_init` / `ext2_init`）及宿主机 `e2fsck -fn` / `fsck.vfat -n` 交叉验证。
- **改动文件**：
  1. `user/diskfmt/diskfmt_io.h`：定义 `diskfmt_io_t` 回调接口（`read_at`、`write_at`、`sync`、`get_random`、`total_bytes`、`sector_size`）及通用缓冲区/对齐/校验辅助函数（`user/diskfmt/` 不放 `app.mk`，因此不会被 `user/apps.mk` 误扫为独立应用）。
  2. `user/diskfmt/gpt_fmt.h` & `user/diskfmt/gpt_fmt.c`：
     - 实现 Protective MBR + Primary GPT（LBA 1–33）+ Backup GPT（末尾 33 扇区）+ IEEE CRC32 + RFC 4122 v4 随机 GUID 生成 + 分区首 64 KiB 残留签名擦除；
     - 分区 1（ESP `C12A7328-F81F-11D2-BA4B-00A0C93EC93B`，2048 扇区对齐，默认 64 MiB，最小 34 MiB）、分区 2（Linux Filesystem `0FC63DAF-8483-4772-8E79-3D69D8477DE4`，占满剩余可用 LBA）。
  3. `user/diskfmt/fat32_fmt.h` & `user/diskfmt/fat32_fmt.c`：
     - 按分区容量自动选择簇大小（1/8/16/32/64 扇区/簇），校验 `65525 <= cluster_count <= 0x0FFFFFF4`；
     - 写入 BPB（LBA 0）、FSInfo（LBA 1）、Backup Boot（LBA 6）、Backup FSInfo（LBA 7）、双 FAT 表（`FAT[0..2]` + 64 KiB 块清零）及清零根目录簇（含可选卷标项）。
  4. `user/diskfmt/ext2_fmt.h` & `user/diskfmt/ext2_fmt.c`：
     - 4 KiB 块、128B inode、rev 1、`FILETYPE`（`0x0002`）+ `SPARSE_SUPER`（`0x0001`）、随机 16B UUID、5% 保留块；
     - 按 `has_super(g)`（`g == 0 || g == 1 || pow(3/5/7)`）布局主/备超级块（group 0 偏移 1024B、备份组 `g > 0` 在 4 KiB 块下偏移 0B）与 GDT；
     - 写入每组 `block_bitmap`（含尾组超出部分置 1）、`inode_bitmap`（group 0 位 0..10 置 1，每组超出 `inodes_per_group` 置 1）、`inode_table`、根目录 `/`（inode 2）与 `lost+found`（inode 11）。
  5. `user/diskfmt/cli_common.h` & `user/diskfmt/cli_common.c`：
     - 实现通用安全防线：解析 `/proc/mounts` 拒绝已挂载设备或其子分区、解析 `/proc/block` 区分 `disk` vs `part`、`--yes` / TTY 交互确认、`ioctl(BLKGETSIZE64/BLKSSZGET)` 与 `--image-file` 回退、`getrandom()` 适配层。
  6. 三个目录型用户态应用（复用 `user/apps.mk` 既有目录应用机制，同 `user/bugreport/app.mk` 模式，避免 `flat_program` 单 `.o` 限制）：
     - `user/mkpart/main.c` + `user/mkpart/app.mk`（`APP_SOURCES := main.c`，`APP_SHARED_SOURCES := diskfmt/cli_common.c diskfmt/gpt_fmt.c`）；
     - `user/mkfs_vfat/main.c` + `user/mkfs_vfat/app.mk`（`APP_SOURCES := main.c`，`APP_SHARED_SOURCES := diskfmt/cli_common.c diskfmt/fat32_fmt.c`）；
     - `user/mkfs_ext2/main.c` + `user/mkfs_ext2/app.mk`（`APP_SOURCES := main.c`，`APP_SHARED_SOURCES := diskfmt/cli_common.c diskfmt/ext2_fmt.c`）；
     - 三个 CLI 写入完成后依次执行 `fsync(fd)` →（`mkpart` 调 `ioctl(fd, BLKRRPART)`）→ `close(fd)`。
  7. `user/Makefile` & `config/packages/apps/recipe.json`：
     - 在 `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS` 中追加 `mkpart mkfs_vfat mkfs_ext2`（`USER_PROGRAMS` 由 `user/apps.mk` 自动收录，无需手工重复添加）；
     - 在 `config/packages/apps/recipe.json` 中增加 `/bin/mkpart`（`artifact/mkpart.elf`）、`/bin/mkfs.vfat`（`artifact/mkfs_vfat.elf`）、`/bin/mkfs.ext2`（`artifact/mkfs_ext2.elf`）。
  8. `hosttests/cases/test_diskfmt.c`、`hosttests/mk/fs.mk`、`config/test-scenarios.json`：
     - 在 `hosttests/mk/fs.mk` 新增 `user/diskfmt/{gpt_fmt,fat32_fmt,ext2_fmt}.c` 的宿主机编译规则与 `LINK_GROUP_diskfmt`（链接格式化库与 `gpt`/`fat`/`ext2`/`blockdev`/`bcache` 生产对象）；
     - 在 `config/test-scenarios.json` 手工添加场景条目，在 `hosttests/cases/test_diskfmt.c` 中标注 `link: diskfmt` 与 `scenarios: [...]`，并运行 `python3 tools/tests/scan_tests.py --write`；
     - 用例覆盖 GPT（128 MiB 盘双份头 CRC32、随机 GUID 唯一性、OS01 `gpt_scan` 解析）、FAT32（64 MiB 与 512 MiB 两档，OS01 `fat32_init` 挂载/创建目录/读写 + 宿主机 `fsck.vfat -n`）、EXT2（32 MiB 单组与 256 MiB 多组，OS01 `ext2_init` 挂载/建文件/读写 + 宿主机 `e2fsck -fn`）。
- **M2 验收门禁**：
  - `test_diskfmt` 宿主机单测 PASS（含 `e2fsck -fn` 与 `fsck.vfat -n` 零报错）
  - `python3 tools/tests/scan_tests.py --check-drift` & `check-test-catalog` PASS
  - 双架构（`x86_64-clang`、`aarch64-clang`）`lib` + `user` 构建通过，且 `mkpart.elf`、`mkfs_vfat.elf`、`mkfs_ext2.elf` 通过 ELF/动态链接形态检查

---

### M3：双架构 QEMU 副盘 E2E 门禁与 OPI6PLUS 真机验证清单

- **目标**：在 `x86_64` 与 `aarch64` 无头 QEMU 环境中以空白副盘跑通完整“分区 → 格式化 → 挂载写入 → 卸载 → 宿主机 fsck 校验”端到端闭环，并沉淀 OPI6PLUS 真机实测清单与路线图记录。
- **改动文件**：
  1. `qemutests/disk_partition_mkfs_e2e.py`（沿用 `qemutests/usb_hotplug_e2e.py` 的 `MachineProfile`/`MachineSession` + `shell_cmd()` + `write_suite_report()` 架构）：
     - 创建一块 256 MiB 空白原始镜像作为副盘挂载到 QEMU（`x86_64` 与 `aarch64` 均经 xHCI USB MSC 模拟 OPI6PLUS 的 `/dev/usbb` 场景）；
     - 串口驱动 OS01 依次执行：
       1. `lsblk` 确认副盘出现；
       2. `mkpart --gpt-esp-ext2 --esp-mb 64 --yes /dev/<disk>`；
       3. `lsblk` 确认 `<disk>1` 与 `<disk>2` 免重启立即出现；
       4. `mkfs.vfat -n OS01_ESP --yes /dev/<disk>1` 与 `mkfs.ext2 -L OS01_ROOT --yes /dev/<disk>2`；
       5. `mkdir -p /mnt/esp /mnt/root && mount -t vfat /dev/<disk>1 /mnt/esp && mount -t ext2 /dev/<disk>2 /mnt/root`；
       6. 向 `/mnt/esp/TEST.TXT`（8.3 短名）与 `/mnt/root/hello.txt` 写入校验内容并回读比对；
       7. `umount /mnt/esp && umount /mnt/root && poweroff`；
     - QEMU 退出后，在宿主机用 Python 解析副盘 GPT（验证独立 GUID 与 CRC32），并对偏移分区执行 `fsck.vfat -n` 与 `e2fsck -fn`（工具存在时强制断言返回 0）。
  2. `mk/components/test-qemu.mk`、`mk/components/test-aarch64.mk` 与 `config/test-scenarios.json`：
     - 在 `mk/components/test-qemu.mk` 登记 `test-qemu-disk-mkfs` 目标，在 `mk/components/test-aarch64.mk` 登记 `test-aarch64-disk-mkfs` 目标；
     - 在 `config/test-scenarios.json` 手工添加对应 E2E 场景条目，运行 `python3 tools/tests/scan_tests.py --write` 同步目录与生成文件。
  3. `docs/superpowers/reports/2027-01-01-opi6p-tf-mkfs-hw-checklist.md`：编写 OPI6PLUS 真机验证清单（U 盘启动 → `lsblk` 确认 `/dev/usbb` → `mkpart` → `mkfs.vfat` → `mkfs.ext2` → 挂载写入 → 卸载 → 冷重启复验 `/dev/usbb1`/`/dev/usbb2` 自动发现与文件完整性）。
  4. `docs/roadmap.md`：登记本特性进度与真机待验项。
- **M3 验收门禁**：
  - 全量 `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` PASS
  - `x86_64`（`test-qemu-disk-mkfs`）与 `aarch64`（`test-aarch64-disk-mkfs`）双架构 QEMU E2E PASS
  - 4 平台 AArch64（`qemu-virt`、`rpi5`、`dragon-q8b`、`opi6plus`）与 `x86_64-clang` 内核 + `BOOTAA64.EFI`/`BOOTX64.EFI` + `user` 全量构建通过
  - 按 `docs/superpowers/reports/2027-01-01-opi6p-tf-mkfs-hw-checklist.md` 完成 OPI6PLUS 真机实测闭环

---

## 提交拆分建议

1. `docs(storage): add TF card GPT partition and FAT32/EXT2 mkfs design spec & plan`
2. `feat(block): add BLK* ioctls, BLKRRPART reread, blkdev fsync, and secondary GPT scan`（M1）
3. `feat(user): add diskfmt library and mkpart/mkfs.vfat/mkfs.ext2 utilities`（M2）
4. `test(qemu): add dual-arch disk partition/mkfs E2E gate and OPI6PLUS hw checklist`（M3）
