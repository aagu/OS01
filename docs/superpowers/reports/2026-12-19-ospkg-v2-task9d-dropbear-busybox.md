# 任务 9D 验收报告：迁移 dropbear 与 busybox

日期：2026-12-19（本地时区 2026-12-20）

## 提交与锁

- P（os01-packages，分支 `ospkg-v2`）：
  - `60443c759f5ef1a5df7189f0d8ed15cdeec8b53e`：新增 `packages/busybox`（1.36.1 rev 1，GPL-2.0-only）和 `packages/dropbear`（2026.94.0 rev 1，MIT）。BusyBox 复用 OS01 配置模板与 applet Kbuild overlay，Dropbear 使用静态 config/localoptions 与 `ifndef_wrapper.sh`；两者均以 `-ffile-prefix-map` 与 `SOURCE_DATE_EPOCH=0` 保证可复现。
  - `2c3949ffb587b43e27558cf462811754b700c611`：为 Dropbear 增加 `packages/dropbear/patches/0001-os01-hostkey-no-hardlink.patch`。OS01 libc 的 `link()` 存根未设置 errno，Dropbear `-R` 生成主机密钥失败；补丁在 `link()` 失败时直接回退 `buf_writefile()`（保留 `skip_exist` 竞争语义），x86_64 连续两次构建摘要一致（`1343212c8c7ba81394577431a7fc664d6923c3b4de06f616712cc010d801db7a`），aarch64 为 `9570042ba2417a46348515a2c07c37819daa9688f5674f398926f8f910fe0105`。
- O（OS01，worktree `/home/aagu/OS01/.worktrees/ospkg-v2`，分支 `ospkg-v2`）：
  - `9c102283fe12270a707bfda7ef27f4c276f03dad` `feat(ospkg): consume external busybox and dropbear outputs`。
  - `config/packages/external.json` 新增两个 publishable 运行时包：`busybox`（applet 链接、GPL-2.0-only、`protected`）、`dropbear`（依赖 `busybox`、MIT、`instance_dirs ["/etc/dropbear","/root/.ssh"]`、startup `dropbear_dir:sysinit:/bin/mkdir /etc/dropbear` 与 `sshd:once:/bin/dropbear -R -F`）。删除旧 native `config/packages/busybox/recipe.json` 与 `config/packages/dropbear/recipe.json`。
  - `config/rootfs.mk` 移除本地主机密钥/authorized_keys 自动发现和构建期注入，SSH 凭据仅由实例数据注入。
  - `config/packages.lock`：`recipes_commit=2c3949ffb587b43e27558cf462811754b700c611`。x86_64：`busybox=b85169431022...`（532480 B，build_edges `["libc-dev"]`，runtime_edges `[]`），`dropbear=1343212c8c7b...`（286720 B，build_edges `["libc-dev"]`，runtime_edges `["busybox"]`）。aarch64：`busybox=8c48ea3efed4...`（604160 B），`dropbear=9570042ba241...`（296960 B）。`/tmp/p-9d-manifest-{x86_64-clang,aarch64-clang}.json` 与锁逐项核对一致（9 包版本、revision、recipe/source 摘要、输出摘要与 domain 均匹配）。

## 实际下载量、初始化仓库、编译节点与命中原因

- 源树：`build/sources/git/busybox`（commit `1a64f6a20aaf6ea4dbba68bbfa8cc1ab7e5c57c4`，远端初始化自本地 `/home/aagu/OS01/.git/modules/thirdpart/busybox-1.36.1`，目录 66M，pack 42,903,910 B / 44.07 MiB）；`build/sources/git/dropbear`（commit `28216cd9af822732a1549b78621c2ea9a76a0fe5`，远端初始化自 `/home/aagu/OS01/.git/modules/thirdpart/dropbear`，目录 36M，pack 总计 23.46 MB / 23.14 MiB）。最终候选重建直接复用已初始化源树，无新增网络下载（0 B）。
- P 编译节点：两架构各重建 9 个配方（sqlite3、dte、mbedtls、zstd、lz4、tinycc、doomgeneric、busybox、dropbear），共 18 次配方构建；busybox 与 dropbear 输出摘要见上，其余 7 包输出摘要与锁保持一致；生成候选清单各 9 包。
- O compat 镜像合成命中原因（`make -j8 PROFILE=<profile> IMAGE_SET=compat image` 日志）：
  - x86_64-clang：`busybox=cache:b85169431022`、`dropbear=candidate:1343212c8c7b`；lz4/zstd/sqlite3/doomgeneric/mbedtls/dte 均为 cache 命中，tinycc 为 `candidate:d6ed83e4666c`。
  - aarch64-clang：`busybox=cache:8c48ea3efed4`、`dropbear=candidate:9570042ba241`；其余缓存命中，tinycc 为 `candidate:1d8620d42c48`。

## 实际命令与结果

- P 单元测试：`python3 -m unittest discover -s tests` → `Ran 15 tests ... OK`。
- P 双架构 9 包候选重建与清单：`python3 build.py --sdk build/<profile>/pkg/sdk/sdk.json --package <pkg> --sources-dir build/sources --output-dir build/candidates/<profile>/<pkg>`（逐包）、`python3 candidate_manifest.py --sdk ... --out /tmp/p-9d-manifest-<profile>.json` → 两架构均 9 包，`recipes_commit=2c3949f...`，sdk 摘要 x86 `20c806af...` / a64 `0c533bd9...`。
- O 单元测试：`test_pkg_plan.py` 11 OK，`test_pkg_release.py` 22 OK，`test_pkg_image.py` 12 OK，`test_scope.py` 4 OK，`test_select.py --validate` OK；`PYTHONPATH=. python3 qemutests/test_doom_engine_notice.py` 4 OK。
- O 双架构 compat 镜像：`make -j8 PROFILE=x86_64-clang IMAGE_SET=compat image` 与 `PROFILE=aarch64-clang` 均 EXIT=0。两架构 `rootfs.manifest` / `pkg-image/{installed.db,file-table.tsv,system.list,meta/*}` 均含 `/bin/busybox`、`/bin/dropbear`、两个 LICENSE 与 applet 链接（含 `/bin/sh`、`/bin/ash`、`/bin/wget`、`/bin/gunzip`、`/bin/mkdir`）；`instance-data.tsv` 含 `/etc/dropbear`、`/root/.ssh`（owner dropbear，keep）；`startup.tsv` 含 dropbear_dir/sshd 行；镜像清单与暂存根文件系统中不存在 `authorized_keys`、`id_ed25519*`、`*host_key*` 或 `/root` 路径。
- 真实 QEMU 验收（两架构；`/tmp/9d_qemu_check.py`，使用最终 compat `disk.img`，临时盘均在 `/tmp/9d-run/`）：
  - 离线清单/元数据/无凭据检查：x86_64 与 aarch64 均 PASS。
  - 串口 shell、链接与网络：在 guest 内确认 `/bin/sh`、`/bin/ash`、`/bin/wget`、`/bin/gunzip`、`/bin/mkdir` 的 readlink 均为 `busybox`；`/bin/busybox ash -c` 与 `/bin/sh -c` 输出 `ASH_OK`/`SH_OK`；`/bin/mkdir /home/9d-dir` 与 `rmdir` 成功；`/bin/wget` 从宿主 HTTP（guest 侧 `10.0.2.2`）取回文本与 gzip 载荷，`/bin/gunzip -c` 解压得到 `OS01-9D-GUNZIP-OK-<arch>`；`/bin/gzip -c | /bin/gunzip -c` 往返一致。两架构均 PASS。
  - SSH 与实例凭据：临时生成 ed25519 密钥/公钥；基于镜像清单构造私有实例盘，仅追加 `/root`、`/root/.ssh`、`/root/.ssh/authorized_keys`；QEMU user net 使用 `hostfwd=tcp:127.0.0.1:<port>-:22`。两架构均以 root 公钥登录成功，执行远程 `/bin/echo SSH_OK`、`uname -a`、`/bin/sh -c "echo SSH_SH_OK"`、`ls -l /etc/dropbear`（运行时生成 `dropbear_ed25519_host_key`）及 guest `/bin/wget` 校验；镜像本身不含任何凭据。两架构均 PASS。
  - 恢复入口：基于镜像清单构造私有盘，注入损坏的 `/var/lib/pkg/state/txn.log`；串口出现 `ospkg: corrupted txn.log` 与 `init: ospkg recover failed`，进入 `init: entering BusyBox maintenance shell`，且未执行 SYSINIT/监督循环；维护 shell 中 `/bin/busybox echo MAINT_BUSYBOX_OK`、`/bin/busybox ash -c "echo MAINT_ASH_OK"`、`/bin/sh -c "echo MAINT_SH_OK"`、`/bin/mkdir /home/maint-dir`/`rmdir` 均成功；`/bin/poweroff` 正常关闭，离线核对 txn.log 损坏字节保留、ext2 fsck 通过。两架构均 PASS。
- 本地 v2 快照：`make -j8 PROFILE=<profile> IMAGE_SET=compat PKG_FORMAT=2 REPO_OUT=/tmp/9d-local-v2-{x86,a64} pkg-repo` → 两架构均 `wrote 15 v2 package(s)`；`INDEX.v2` 含 `busybox 1.36.1 rev 1` 与 `dropbear 2026.94.0 rev 1`（依赖 busybox）及对应对象摘要。

## 发现并修复的问题与现象

1. Dropbear 上游版本 `2026.94` 不符合 v2 三段版本校验，已统一记为 `2026.94.0`（P 配方、O external.json、锁一致）。
2. BusyBox 初版不可复现（kconfig 内嵌构建时间）；子 make 与配置环境统一 `SOURCE_DATE_EPOCH=0` 并加入 `-ffile-prefix-map=$(BB_BUILD)=.`，连续两次构建摘要一致。
3. `ospkg dropbear -R` 主机密钥生成报 `Failed moving key file to /etc/dropbear/dropbear_ed25519_host_key: Invalid argument`：根因是 OS01 libc `link()` 存根直接返回 -1 且不设置 errno，Dropbear 只对 EPERM/EACCES/ENOSYS 回退；已在 P 增加 `0001-os01-hostkey-no-hardlink.patch` 修复，重新构建候选并更新 O 锁后 SSH 验收通过。
4. 验收中 `/bin/mkdir -p /tmp/...` 在 OS01 上因已有父目录带尾斜杠返回 EINVAL（既有内核 mkdir 语义），不影响 Dropbear 启动入口的 `/bin/mkdir /etc/dropbear` 与普通 `mkdir`；验收改用新建目录的普通 `mkdir`/`rmdir`。镜像仍由 compose 默认目录集包含空的 `/etc/dropbear`（与既有 fixture 一致，非凭据），因此启动日志中该 mkdir 返回 status=256（File exists），init 继续执行；主机密钥仅在实例运行时写入。
5. 曾尝试在 compose 中把所有 `instance_dirs` 加入镜像目录，因既有 `test_pkg_image.py` fixture 期望不含此类目录而回退；实例目录元数据仍由 `instance-data.tsv` 记录，凭据在部署/测试时注入实例盘。

## 尚未完成

- 任务 9E（移除 O 旧输入、无 P/无子模块新工作树阶段 1/base 制镜/全量源码回归）与任务 10（默认集合切换与发布验收）尚未开始。
- 正式对象存储与 GitHub Actions 远端发布仍未实跑（沿用任务 8/9C 的既有阻塞）。
