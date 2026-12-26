# OSREF-3 ext2 写乱序与挂载中拔盘 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在挂载中的 ext2 盘上复现可编程乱序与拔盘，验证原始镜像、写序和重挂结果。

**Architecture:** 在生产 VFS、ext2、blockdev、bcache 下记录设备事件，由 M4 脚本选定持久扇区。单扇区改名与增长屏障保护严格矩阵，多步元数据操作沿用 VER-2 的结构不变式。USBHP-5 负责实际 USB 设备生命周期。

**Tech Stack:** C、HOST_CASE、e2fsprogs、Python 3、QMP、QEMU、Make。

**Spec:** [OSREF-3 设计](../specs/2026-12-26-osref-3-ext2-hot-unplug-design.md)

## Global Constraints

- 以仓库根目录为工作目录。保持标准 ext2 格式、现有 ABI 与双架构共用实现。只承诺 512B 原子扇区与可靠 flush，USB MSC 无 SYNCHRONIZE CACHE 降级设备除外。
- 沿用 `test_ext2_bcache_suite`、`fs.ext2.crash_consistency` 和 `ext2-crash`，保留 M1/M2/M3、实时 EIO 与既有泄漏上限。
- 严格矩阵逐片 `EXT2_CHK_CLEAN`、`e2fsck -fn` 退出 0 和生产 VFS 重挂验证。通用矩阵逐片 `EXT2_CHK_CRASH` 和 Tier-2 诊断，完整检查点严格检查。禁止修复、过滤或跳过失败镜像。
- 每片记录用例、设备事件、cut、epoch、脚本、种子、检查阶段和首个错误。种子 `0x0301`，失败可单独重放。
- 新鲜 worktree 先执行 `make PROFILE=x86_64-clang lib`。以下 H 表示在仓库根目录执行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ext2_bcache_suite`。每次 RED 先排除环境错误，每次 GREEN 要求退出 0、所有注册用例通过。
- 修改现有场景的触发条件、断言和失败模式；按元数据生成目录。提交仅包含本任务路径。双架构 `KERNEL_LOCKDEP=1`，禁止跳过 USBHP-5 阶段。

## Review Focus

- 同一 LBA 多次写和成功 flush 后的旧版本回放，由任务 1 固定。
- 暂存写成功但介质 flush 失败，后续回调仍被调用，由任务 1 和 4 固定。
- 目标查找错误被当作目标不存在，由任务 2 固定。
- 写入一半后屏障或 inode 写失败，活动节点提前变大，由任务 2 固定。
- 同名设备重新注册后旧节点或缓存污染新盘，由任务 4 固定。

## 文件职责

- `hosttests/mock/crash_disk.h`、`hosttests/mock/crash_disk.c` 提供 M4 及设备故障注入。
- `kernel/fs/ext2.c` 负责写序与目录项更新，`kernel/include/fs/ext2.h` 仅增加宿主故障钩子。
- `hosttests/cases/test_ext2_bcache_suite.c` 负责所有新增 HOST_CASE、通用回放与挂载生命周期。以下称 suite。
- `hosttests/mock/ext2_offline.c`、`hosttests/mock/ext2_offline.h` 提供宿主工具接口，`hosttests/mk/fs.mk` 负责独立编译和链接。复用 `hosttests/mock/ext2_fsck_checker.c`。
- `qemutests/usb_hotplug_e2e.py` 与 `qemutests/test_qemu_platform_runners_suite.py` 负责 USBHP-5 和结果判定。
- `config/test-scenarios.json`、目录生成物、`docs/fs/filesystem.md`、`docs/build/build.md` 和验收报告分别记录覆盖与运行条件。

### Task 1 — 可编程回放与设备事件

**文件** 修改 crash_disk 头与实现、suite。

**接口** 新增以下声明，原 M1–M3 入口不变。

```c
typedef struct { uint32_t seq, first, count; } crash_span_t;
int crash_disk_replay(const crash_disk_t *cd, uint32_t cut,
                      const crash_span_t *spans, size_t n,
                      uint8_t *out, size_t out_bytes);
void crash_disk_arm_flush_eio(crash_disk_t *cd, bool armed);
```

新增 `crash_disk_t` 字段 `bool flush_eio_armed` 和 `uint32_t write_calls, flush_calls, flush_eio_hits`。计数包括失败和停止记录后的实际回调。沿用 `crash_disk_arm_eio(cd, after_writes)`。

- [ ] 在 suite 注册 `test_m4_replay`。用 8 扇区盘直接调用 `crash_disk_ops()`，以各扇区首字节标识版本。seq 0 写 LBA 0 为 1，seq 1 flush，seq 2 写 LBA 1–2 为 2、3，seq 3 写 LBA 1 为 4。断言如下。

```c
const crash_span_t order[] = {{2,1,1}, {2,0,1}, {3,0,1}};
assert_eq(0, crash_disk_replay(&cd, 4, order, 3, out, cd.img_bytes));
assert_eq(1, out[0]);
assert_eq(4, out[512]);
assert_eq(3, out[1024]);
const crash_span_t stress[] = {{3,0,1}, {2,0,1}};
assert_eq(0, crash_disk_replay(&cd, 4, stress, 2, out, cd.img_bytes));
assert_eq(2, out[512]);
assert_eq(0, out[1024]);
```

- [ ] 在同一用例验证 cut 0、2、3、4、空脚本、重放两次逐字节相等、live 未改。对 cut 5、seq 0/1/4、cut 3 引用 seq 3、重复扇区、零长度、`first=UINT32_MAX`、`count=UINT32_MAX`、错误输出长度和空指针逐项断言 `-EINVAL` 且哨兵输出未变。追加成功 flush 后空脚本必须返回 1、4、3。
- [ ] 注册 `test_m4_failed_io`。设置 `crash_disk_arm_eio(&cd, 1)` 连写三次，断言一成功、两次 `-EIO`、`eio_hits==2`、`entry_count==1`。令 flush 失败，断言 `flush_calls==1`、`flush_eio_hits==1`、`epoch==0`、`entry_count==1`。解除后成功 flush，断言 `epoch==1`。
- [ ] 运行 H，预期 M4 声明缺失。
- [ ] 在 crash_disk 实现新接口。先校验 cut、缓冲区、条目类型、LBA 和 arena 边界，使用减法防溢出。按写内扇区验证去重，分配失败返回 `-ENOMEM`。验证完毕才复制 base，复用 `apply_write_range` 应用已提交前缀和脚本。日志追加先于 live 更新；失败 flush 不记日志、不推进 epoch。对日志扩容与 `data_off` 做溢出检查。
- [ ] 运行 H，确认 M1–M3 与新增用例全绿。
- [ ] 提交上述文件，提交信息 `test(ext2): add scripted crash replay and flush faults`。

### Task 2 — 改名与文件增长写序

**文件** 修改 ext2 头、实现和 suite。**接口** 使用任务 1 的设备注入。新增仅 `OS01_HOST_TEST` 可见的 `void ext2_test_write_fault(uint32_t fail_chunk, bool fail_inode)`，以 1 起算 RMW 次序，0 关闭，调用结束后复位。保持 `ext2_vfs_rename` 与 `ext2_write_locked` 签名。

- [ ] 注册 `test_rename_sector_commit`。在 1G 盘创建 `/old`，保留节点并 flush，开始记录。断言 `vfs_rename("/old", "/new", "/")==0`，旧名消失，新名 inode 相同，无内部 flush。显式刷盘后对目录块比对，只有名称变化。验证同 inode 空操作、目标已存在、跨目录、不同长度、跨 512B 边界和目录改名保持原路径。复用现有跨扇区夹具，确认名称起止偏移确实跨界。
- [ ] 注册 `test_rename_lookup_error`。在宿主专用故障点将第二次 `ext2_find_dirent` 结果置为 `-EIO`，通过 `void ext2_test_fail_rename_lookup(bool enable)` 控制。断言返回 `-EIO`、源仍存在、无新写、无链接数变化。每次复位钩子。
- [ ] 注册 `test_growth_barrier`。对 512B 文件连续追加 512B，注入失败 flush，断言 `vfs_write(node,512,512,data)==-EIO`、`node->size==512`、磁盘 inode 大小仍为 512。成功分支断言大小 1024、数据已在成功 epoch 中而 inode 仍待写。原位覆写断言 flush 数不变。
- [ ] 注册 `test_partial_write_publication`。用 4096B 文件在偏移 3584 写 1024B，第二块 RMW 失败。分两轮分别注入屏障失败和 inode 发布失败，断言返回 `-EIO`、节点大小 4096、原 inode 无第二块指针。再用旧大小 3584 的文件从偏移 3584 写 1024B，第二块失败。分别注入屏障失败、inode 发布失败、无额外失败，三次均返回 `-EIO`，活动节点和缓存中的 inode 大小依次为 3584、3584、4096。用 `block_device_read` 经 bcache 读 inode 表所在扇区，核对前两轮无第二块指针，第三轮已写前缀 512B 与输入一致。每轮独立建盘，失败轮不作为干净检查点。另用 512B 追加测试正常写的 inode 失败，活动节点仍为 512。用 `vfs_lookup` 保持第二个活动引用并核对大小。
- [ ] 运行 H，预期新增钩子缺失。先接入钩子再运行 H，预期原实现对改名 flush、查找错误和增长屏障的断言失败。
- [ ] 在 `ext2_vfs_rename` 中传播目标查询错误。按设计仅对同目录、普通文件、等长、目标不存在且头与名同扇区的情况走原位更新。先检查名称、inode、`rec_len` 和块内边界，复用 `ext2_write_block_sectors` 写一扇区。保留原时间戳约定、同 inode 短路、VFS dcache 失效和通用路径。读写错误直接返回。
- [ ] 在 `ext2_write_locked` 以实际成功写入终点判断增长。完整及部分路径在分配或增长时先 barrier，随后写 inode，成功后更新 node 和活动节点。失败返回 `-EIO`，部分成功仍保留原错误。保留文件系统锁，禁止在 active_lock 内 flush。
- [ ] 运行 H 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_ext2_bmap test_vfs_mount"`，确认通过。
- [ ] 提交上述文件，提交信息 `fix(ext2): order size publication and commit local renames in one sector`。

### Task 3 — 离线双检与通用 M4

**文件** 新建 ext2_offline 头、实现，修改 fs.mk 与 suite。**接口** 使用任务 1 回放和既有 `ext2_check_image`。新增以下宿主接口。

```c
int ext2_offline_format(uint8_t *img, size_t bytes);
int ext2_offline_check(const uint8_t *img, size_t bytes);
static void assert_strict_image(const uint8_t *img, size_t bytes);
typedef struct { crash_span_t *spans; size_t n; } m4_script_t;
static int m4_script_at(const crash_disk_t *cd, uint32_t cut, unsigned id,
                        m4_script_t *script);
static void verify_m4_cuts(const crash_disk_t *cd, const char *name,
                           uint32_t max_inodes, uint32_t max_blocks);
```

- [ ] 注册 `test_strict_ext2_fixture`。对 8 MiB 镜像断言 format 返回 0，`ext2_check_image(img, bytes, EXT2_CHK_CLEAN, 0, 0, &rep)==0`、`rep.ok==1`、两级错误数为 0，`ext2_offline_check(img, bytes)==0`。另在副本中清除根目录数据块位图位及单独改坏超级块空闲计数，两例均断言两个检查独立失败。比较检查前后字节。
- [ ] 在该用例用兼容盘依次 create、写入、unlink，每步释放节点、显式 flush 后调用 `assert_strict_image`。核对返回值、内容和路径消失。另在既有 `verify_crash_cuts` 末尾调用 `verify_m4_cuts`，覆盖全部九个既有工作负载。断言每个工作负载有正数切片、全矩阵至少一次非前缀持久化、零 Tier-1 错误。
- [ ] 运行 H，预期新接口缺失。
- [ ] 在 fs.mk 以 `HOST_CC`、`HOST_CFLAGS` 独立编译 ext2_offline.c，加入 `LINK_GROUP_ext2-crash`，隔离 OS01 libc 头与宿主 POSIX 头。以私有临时目录和普通文件执行 `mke2fs -t ext2 -F -q -b 4096 -I 128 -N 128 -O none,filetype` 和 `e2fsck -fn`。使用 argv、子进程退出状态及限时等待，捕获诊断，失败清理临时文件。禁止跳过缺失工具、短读写、超时和异常退出。每次检查后验证文件未被修改。
- [ ] 在 suite 实现 `m4_script_at`。从 id 0 起按下述次序生成脚本，成功返回 1，调用方释放 `script->spans`。枚举结束返回 0，失败返回负 errno。空集合只产生 id 0，单个合并写照常拆扇区。按实际变化扇区生成单扇区脚本，排除值未变的扇区。固定 LBA 升序作为洗牌初始顺序，使用相同种子和 Fisher–Yates。逐个写边界和 flush 边界以 cut 选择当前 epoch，按 LBA 分组保持同址 seq 升序。生成空、全量、逆序、奇数、偶数、仅首写、仅末写、按 LBA 升序逐个变化扇区和种子 `0x0301` 洗牌。按扇区拆分合并写。逐片跑 `EXT2_CHK_CRASH`，再以 `EXT2_CHK_CLEAN` 记录精确差异，保留既有泄漏上限和重挂抽样。操作完成、引用释放且显式 flush 成功后才判定完整检查点。反例保留最小脚本并修正写序。
- [ ] 运行 H，确认双检负例被拒绝、全量切片通过且满足默认 60 秒宿主超时。
- [ ] 提交上述文件，提交信息 `test(ext2): check scripted cuts and offline ext2 checkpoints`。

### Task 4 — 挂载中拔盘与原始镜像验证

**文件** 修改 suite、`config/test-scenarios.json` 及实际变化的目录生成物。**接口** 使用任务 1、3 的回放、镜像和检查接口。新增 suite 内部 `static void run_unplug_case(enum unplug_point point, unsigned script_id)`，枚举值为 `DIRTY, WRITE_EIO, FLUSH_EIO, COMMITTED, SECOND_DIRTY, SECOND_FLUSH_EIO, GROWTH_EIO, GROWTH_PENDING, GROWTH_COMMITTED`。

- [ ] 注册 `test_m4_mounted_unplug` 和 `test_m4_growth_unplug`。建立独立根盘和 `/mnt`。改名覆写与增长两个工作负载各自只格式化、预置并刷盘一次，释放引用并正常卸载、注销，保存双检通过的 8 MiB 基线，避免 UUID 和时间戳变化。改名基线预置 `old`、`one` 两个 4096B 文件，增长基线预置 512B 文件。每轮将对应基线复制到独立新盘，重新注册并挂载，开始记录后再执行故障注入。保留节点，执行 old→new 和 one 的第 0、7 扇区覆写。第一轮仅第 0、7 扇区填入 `0x11`，第二轮反向改名并仅覆写这两个扇区为 `0x22`。one 的第 1–6 扇区始终为 `0x00`，old 的 4096B 始终为 `0x55`。每片在真实挂载下执行，记录以下断言。

```c
assert_eq(0, block_device_unregister(dev));
assert_eq(-EIO, block_device_flush(dev));
assert_eq(0, vfs_umount("/mnt", MNT_FORCE));
assert_eq(-EIO, vfs_read(held, 0, 1, &byte));
assert_eq(-EIO, vfs_write(held, 0, 1, &byte));
assert_eq(-EIO, vfs_truncate(held, 0));
assert_eq(writes_before, cd.write_calls);
assert_eq(flushes_before, cd.flush_calls);
```

- [ ] 补充故障点断言。脏缓存时 `dirty>0` 且无下发写；写回失败时 `crash_disk_arm_eio(&cd,1)` 后外层 flush 返回 `-EIO`，一次成功、至少一次失败、无设备 flush、仍有 dirty；介质 flush 失败时 `flush_eio_hits==1` 且 epoch 不变。成功屏障后立即拔盘，以及第二轮脏缓存和失败 flush 拔盘均需保留第一轮已提交数据。每个故障点命中数大于零。
- [ ] 增长用例用 512B 文件追加 512B，覆盖失败屏障、已刷数据未刷 inode、成功提交。`GROWTH_EIO` 在追加内部的 flush 注入失败，`GROWTH_PENDING` 在追加成功返回后不再 flush，`GROWTH_COMMITTED` 追加后显式 flush。三者均遍历当前 epoch 脚本，前两者只允许旧大小，第三者只允许新大小。断言旧大小 512 或新大小 1024，新增内容在新大小时完整，旧数据不变。
- [ ] 运行 H，预期新增组合用例缺少执行函数。
- [ ] 实现挂载夹具。根盘使用 1G 格式化器和 `vfs_mkdir("/mnt","/")`，每轮用 `crash_disk_register` 和 `vfs_mount_fs` 挂载目标。在失败的外层 flush 返回后立即冻结日志、生成持久镜像、停止记录并注销。用 `bcache_debug_stats` 检查注销后 entries、dirty、busy 均为 0。释放旧引用后再注册同名新盘，保持旧盘对象存活以检查回调计数。每轮新盘正常卸载及注销，根盘仅在矩阵结束时清理。
- [ ] 每个故障点先执行 id 0，保存完整日志副本并用 `m4_script_at` 确定脚本数。其余 id 每轮重跑挂载和故障，冻结后核对基线、条目字段和数据逐字节一致，再按本轮日志取指定 id。用任务 3 脚本族覆盖每个可用写集合，按实际 LBA 和脚本独立推导命名、大小与每个扇区的期望。对原始持久镜像执行 `assert_strict_image`，拷贝至新盘再挂载。直接遍历 `/mnt`，检查旧名和新名仅一个存在、inode 一致、内容逐字节匹配。按预置前目录基线加预置文件比较名称集合，保留 `lost+found` 和遍历返回的 `.`、`..`。断言新设备地址不同，旧设备仍拒绝 I/O。禁止在矩阵中调用全局 reset 或 `ext2_check_remount_and_walk`。
- [ ] 运行 H，确认每类命中、非前缀和部分持久化样本均非零，双检和重挂总数等于严格切片总数。记录各类切片数和耗时。另按原始镜像字节去重统计有效样本。非前缀要求镜像与同 epoch 任一顺序扇区前缀均不同，部分持久化要求至少一个变化扇区选中且至少一个未选中。重复镜像仍逐片检查。
- [ ] 更新 `fs.ext2.crash_consistency` 的触发条件、断言及失败模式，保留原入口。执行 `make regen-test-catalog` 和 `make check-test-catalog check-scenarios`，确认无目录漂移。
- [ ] 提交上述文件，提交信息 `test(ext2): exercise mounted surprise removal with raw image checks`。

### Task 5 — 双架构 USBHP-5 与验收

**文件** 修改两个 QEMU 脚本及现行文档，新增 `docs/superpowers/reports/2026-12-26-osref-3-ext2-hot-unplug.md`。**接口** 复用 `shell_cmd`、`attach_ext2`、`detach_ext2`。新增 `def check_rw_recovery(output: str) -> bool` 和 `def check_lockdep(text: str, phases: set[str]) -> bool`。

- [ ] 在现有 runner 单测中注册 `test_usb_hotplug_rw_recovery`。仅接受独立整行成功标记，拒绝命令回显、两名共存、缺失、内容错误和重复标记。

```python
self.assertTrue(usb_hotplug_e2e.check_rw_recovery("M5_RW_OLD_OK\n"))
self.assertTrue(usb_hotplug_e2e.check_rw_recovery("M5_RW_NEW_OK\n"))
for bad in ("", "echo M5_RW_OLD_OK\n", "M5_RW_OLD_OK\nM5_RW_NEW_OK\n",
            "M5_RW_BAD\n", "M5_RW_NEW_OK\nM5_RW_NEW_OK\n"):
    self.assertFalse(usb_hotplug_e2e.check_rw_recovery(bad))
```

- [ ] 新增 `test_usb_hotplug_lockdep_gate`。以 `phases=set("abcde")` 断言 `check_lockdep("[lockdep] boot_violations=0 classes=1 edges=1 overflow=0x0", phases)` 为真，缺失启动行、非零计数、附加 `[lockdep] VIOLATION` 或少任一阶段均为假。执行 `python3 qemutests/test_qemu_platform_runners_suite.py`，预期缺少新函数。
- [ ] 在原 5c 之后追加 5d/5e。用标签 4 重新挂载 RW，确认 `/proc/mounts` 和 `/dev/usba1`，用 `mv /mnt/usb/hello.txt /mnt/usb/world.txt` 改名，确认目标存在后直接 QMP 拔盘。确认节点消失、强卸成功及挂载表清空。用标签 5 重插、挂载，shell 检查两名互斥且文件内容为 `USBHP5-PERSIST-OK`，以拆分的 printf 标记防回显误判。调用新函数验证，正常卸载再拔盘。保留已有阶段和 IRQ 门禁。每次 `detach_ext2` 后用 `ls /dev` 分独立名称核对 `usba`、`usba1` 均消失，再允许下一次 attach。每次 attach 后确认两者重现。
- [ ] 为 runner 增加 `--require-lockdep`。仅在每个 5a–5e 阶段全部断言通过后登记对应字母，运行结束且 `session.wait_exit` 返回后、设置 PASS 前，检查本轮 `session.text` 和阶段集合。`check_lockdep` 要求启动行计数为 0 且无 violation、阶段集合精确匹配。失败直接返回 1，归档保留 FAIL。严格模式拒绝所有 `--skip-*` 和非正循环数。运行上述 Python 单测，确认通过。执行 `make test-host` 和 `make test-static`，要求退出 0。
- [ ] 构建并运行两套镜像。使用同一组参数查询实际路径，检查 `firmware` 和 `image` 均存在，要求完整阶段、退出 0、串口 `[lockdep] boot_violations=0` 且无 `[lockdep] VIOLATION`。

```bash
set -eu
for arch in x86_64 aarch64; do
    args=(PROFILE="$arch-clang" KERNEL_LOCKDEP=1 IMAGE_SET=compat)
    if [[ $arch == aarch64 ]]; then
        args+=(AARCH64_PLATFORM=qemu-virt)
    fi
    make "${args[@]}" image
    paths=$(make -s "${args[@]}" print-run-paths)
    firmware=$(sed -n 's/^firmware=//p' <<< "$paths")
    image=$(sed -n 's/^image=//p' <<< "$paths")
    test -f "$firmware"
    test -f "$image"
    python3 qemutests/usb_hotplug_e2e.py --arch "$arch" --image "$image" \
        --ovmf "$firmware" --build-dir "build/$arch-clang" --profile "$arch-clang" --require-lockdep
done
```
