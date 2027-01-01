# OPI6PLUS 真机 TF 卡分区与 FAT32/EXT2 格式化验证清单

> **日期**：2027-01-01　**目标平台**：Orange Pi 6 Plus（CIX P1 / Sky1，UEFI/ACPI）  
> **关联设计**：[`docs/superpowers/specs/2027-01-01-tf-storage-partition-mkfs-design.md`](../specs/2027-01-01-tf-storage-partition-mkfs-design.md)  
> **关联计划**：[`docs/superpowers/plans/2027-01-01-tf-storage-partition-mkfs-plan.md`](../plans/2027-01-01-tf-storage-partition-mkfs-plan.md)

## 0. 前置条件

- 已刷入包含本补丁集的 OS01 `aarch64-opi6plus` 镜像至启动 U 盘（根盘通常为 `/dev/usba`）。
- OPI6PLUS 板载 TF 卡槽（Genesys Logic `05e3:0761` USB 读卡器）已插入一张**可清空**的空白或旧 TF 卡（容量 `>= 128 MiB`，建议 `16 GiB – 128 GiB`）。
- 已接好串口控制台或通过 SSH 登录到 OS01 shell。

---

## 1. 启动盘与目标 TF 卡确认

```sh
lsblk
cat /proc/block
cat /proc/mounts
```

- [ ] 确认根文件系统挂载自启动 U 盘分区（例如 `/dev/usba2`），**切勿对包含 `/` 挂载点的磁盘执行格式化**。
- [ ] 确认目标 TF 卡在 `/proc/block` 中以整盘 `disk` 出现（例如 `/dev/usbb`），`ro=0`，容量与实物相符。
- [ ] 记录目标设备名：`DEV=/dev/usbb`（以下均以 `/dev/usbb` 为例，请按实机 `lsblk` 输出核对）。

---

## 2. 负向安全防线快速核验

```sh
# 2.1 对已挂载的启动盘执行 mkpart 必须被拒绝
mkpart --gpt-esp-ext2 --yes /dev/usba

# 2.2 未传 --yes 且非交互输入时必须拒绝
echo no | mkpart --gpt-esp-ext2 /dev/usbb
```

- [ ] `2.1` 返回非零退出码并提示目标磁盘或其子分区已挂载（无任何写入）。
- [ ] `2.2` 返回非零退出码并中止（无任何写入）。

---

## 3. GPT 分区与 `BLKRRPART` 免重启热重扫

```sh
mkpart --gpt-esp-ext2 --esp-mb 128 --yes /dev/usbb
lsblk
cat /proc/block
```

- [ ] `mkpart` 返回 0，输出 ESP（128 MiB，2048 扇区对齐）与 EXT2 根分区 LBA 区间及独立随机 GUID。
- [ ] **无需重启**，`lsblk` 与 `/proc/block` 立即显示 `usbb1` 与 `usbb2`（`kind=part`）。

---

## 4. FAT32 与 EXT2 格式化

```sh
mkfs.vfat -n OS01_ESP --yes /dev/usbb1
mkfs.ext2 -L OS01_ROOT --yes /dev/usbb2
```

- [ ] `mkfs.vfat` 返回 0，打印簇大小、总簇数与 FAT 扇区数，无 I/O 错误。
- [ ] `mkfs.ext2` 返回 0，打印 4 KiB 块数、inode 数与块组数，无 I/O 错误。

---

## 5. 挂载、读写与干净卸载

```sh
mkdir -p /mnt/esp /mnt/root
mount -t vfat /dev/usbb1 /mnt/esp
mount -t ext2 /dev/usbb2 /mnt/root

echo "OPI6P-ESP-OK" > /mnt/esp/BOOTTEST.TXT
mkdir -p /mnt/root/etc /mnt/root/var
echo "OPI6P-ROOT-OK" > /mnt/root/etc/os01-install-ready.txt

cat /mnt/esp/BOOTTEST.TXT
cat /mnt/root/etc/os01-install-ready.txt

umount /mnt/esp
umount /mnt/root
```

- [ ] 两个分区均成功挂载，读写回显内容与写入完全一致。
- [ ] `umount /mnt/esp` 与 `umount /mnt/root` 均返回 0。

---

## 6. 冷重启次盘自动发现与掉电持久性复验

```sh
poweroff
```

断电 5 秒后重新上电，仍从 U 盘启动 OS01，登录后执行：

```sh
lsblk
mkdir -p /mnt/esp /mnt/root
mount -t vfat /dev/usbb1 /mnt/esp
mount -t ext2 /dev/usbb2 /mnt/root
cat /mnt/esp/BOOTTEST.TXT
cat /mnt/root/etc/os01-install-ready.txt
umount /mnt/esp
umount /mnt/root
```

- [ ] 启动期 `fs_boot_scan_secondary_disks()` 自动扫描 `/dev/usbb`，无需手动重扫即可看到 `usbb1` 与 `usbb2`。
- [ ] 两个文件内容在冷重启后保持完整。

---

## 7. 宿主机 Linux 交叉体检（可选但推荐）

将 TF 卡拔出插入 Linux 宿主机（假设识别为 `/dev/sdX`）：

```sh
sudo gdisk -l /dev/sdX
sudo fsck.vfat -n /dev/sdX1
sudo e2fsck -fn /dev/sdX2
```

- [ ] `gdisk -l` 显示 Primary + Backup GPT 校验全部 OK，分区 1 类型 `EF00`（ESP），分区 2 类型 `8300`（Linux filesystem）。
- [ ] `e2fsck -fn /dev/sdX2` 退出码 0，零结构错误。
- [ ] `fsck.vfat -n /dev/sdX1` 无 FAT 链或目录项结构错误（注：OS01 内核 FAT 写入不更新 FSInfo free-cluster 提示，若出现仅 `Free cluster summary wrong` 属预期非结构性提示）。
