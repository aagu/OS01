# ospkg v2 任务 5 本地 v2 仓、镜像等价与首装登记验收记录

日期：2026-12-19（验证跨至 2026-12-20 凌晨）

## 提交与目标

- O（OS01）本提交：父提交 `bc956dff`（`build: consume locked sqlite3 and dte pilot packages`），提交内容为任务 5 的本地 v2 仓、原生配方与镜像集合、统一 compose、mkdisk 清单化及首装登记。
- P（os01-packages）无改动，保持任务 4 提交 `15276dd4dac801229334278e272ec01581579623`。
- 锁：`config/packages.lock` format 2，snapshot `local-v2-2026-12-19`，channel `local`。
- 目标：
  - `x86_64-clang`：`x86_64-unknown-none` / `x86_64-sysv` / `x86_64-uefi`。
  - `aarch64-clang`：`aarch64-none-elf` / `aarch64-aapcs` / qemu-virt 与 `AARCH64_PLATFORM=rpi5`。

## 实现摘要

- 本地 v2 仓：`scripts/mk_pkg_repo.py --format 2` 按 `config/packages/*/recipe.json`、`config/packages/external.json`、`config/image-sets/*.json` 和锁生成压缩 USTAR 对象、`INDEX.v2`、`release.json`（严格 LF TSV；临时目录原子替换；缺失声明输出时在错误中列出包名与 token）。`mk/components/ospkg.mk` 增加 `PKG_FORMAT=2` 的 `pkg-repo` 入口，支持 `REPO_OUT` 并依赖完整锁与格式文件。
- 原生配方与集合：新增 13 个 `config/packages/<name>/recipe.json`、`config/packages/external.json` 与 8 个 `config/image-sets/{base,compat,desktop,ssh,dev,games,test-suite,test-no-init}.json`。`config/packages.lock` 保留 sqlite3/dte/libc-dev 既有条目，补入原生配方的 version/revision/source/recipe_digest/source_digest/outputs/build_edges/runtime_edges/build_inputs，并以最终镜像内置仓 INDEX 重算摘要与指纹写回。
- 统一制镜：新增 `tools/pkg/{v2,compose,native}.py`。`mk/components/image.mk` 的 `PKG_COMPOSE_ACTIVE` 限于 `x86_64-clang`/`aarch64-clang` 且 `IMAGE_VARIANT`/`USER_VARIANT` 为空的普通镜像；先按本地 v2 仓 stamp 生成包对象，再用 grouped target `$(ROOTFS_MANIFEST) $(PKG_IMAGE_META_DIR)/esp.manifest` 调用 compose，生成 `rootfs.manifest`、`esp.manifest`、`installed.db`、`system.list`、`file-table.tsv` 与逐包文件表。legacy 分支保留给 fixture、测试变体和回退。
- `tools/mkdisk.c`：manifest 支持 `file`/`symlink`/`dir` 行与校验；ESP 支持 `--esp-manifest <file>`（`dir\t/path`、`file\t/dest\t/src`），自动补父目录并排序，`--efi` 与 `--esp-manifest` 恰好二选一；移除硬编码 rootfs 目录，仅按清单与父目录创建；保留 legacy ESP 参数行为。`config/rootfs.mk` 输出 legacy `dir` 行，`ROOTFS_DIRS` 显式列出 `/bin /home /etc /etc/dropbear /opt /opt/test`。
- 宿主解析期 Python：新增 `mk/host-python.mk` 提供 `HOST_PYTHON3` 探测（实际执行 `-c 'import sys; ...'` 校验候选解释器），由 `mk/project.mk` 与 `hosttests/Makefile` 共同包含；`host-selection.mk`、`packages.mk` 的解析期调用改用 `$(HOST_PYTHON3)`，避免测试 fake runner 劫持。
- `mk/components/sysroot.mk`：外部 sqlite3 staging digest 仅哈希 `libsqlite3.a`、`sqlite3.h`、`sqlite3ext.h`，不再哈希整份锁，避免无关锁更新触发 sysroot 重发布与 busybox 时间戳重建循环。
- 测试与夹具：新增 `tools/tests/test_pkg_image.py` 及 `tools/tests/fixtures/ospkg-v2/`（格式说明、生成脚本、valid、corrupt/{identity-mismatch,manifest-mismatch,cross-platform,duplicate-path,host-package}、expected、image-sets），覆盖夹具 compose、损坏样本拒绝、重复路径、宿主包、symlink 父目录、FAT 别名冲突、残留 staging、坏 ELF、缺 init、no-init 变体、缺声明输出及缺 license/service。

## 验证命令与结果

### 宿主与回归测试

- `python3 tools/tests/test_pkg_image.py`：12/12 通过。
- `python3 tools/tests/test_pkg_plan.py`：11/11 通过；`tools/tests/test_pkg_sdk.py`：2/2 通过。
- `python3 tools/tests/test_scope.py`：4/4 通过（修复 `hosttests/Makefile` 缺少 `HOST_PYTHON3` 后重跑）。
- `python3 tools/tests/test_user_build.py`：8/8 通过。
- `python3 qemutests/test_doom_assets.py`：15/15 通过；`test_doom_engine_notice.py`：4/4 通过；`test_make_qemu_failure.py`：30/30 通过（skipped=1）。
- `make check-test-catalog && make check-scenarios`：通过（无目录漂移；519 scenarios 通过校验）。

### 本地 v2 仓与镜像

- `make pkg-repo PKG_FORMAT=2 REPO_OUT=build/local-v2`：15 包成功。x86_64 与 aarch64 独立生成的 INDEX.v2 分别与镜像内置仓 `build/<profile>/pkg/local-v2/compat-*/INDEX.v2` 经 `cmp` 完全一致（X86_INDEX_STABLE、A64_INDEX_STABLE）。
- 内置仓 15 包：`apps base-files busybox desktop dev dropbear dte fand games init libc libgui ospkg sqlite3 tests`。
- `make image PROFILE=x86_64-clang IMAGE_SET=compat`：成功。最终 `build/x86_64-clang/image/disk.img` size 202375168，sha256 `295be4abf0cce9743c7db38a42200c1b315dcfe41999a7f251171971f5bbacc3`；`rootfs.manifest` 199 file、108 symlink、34 dir；ESP 含 `/EFI/BOOT/BOOTX64.EFI` 与 `/kernel.bin`。
- `make image PROFILE=aarch64-clang IMAGE_SET=compat`：成功。最终 `build/aarch64-clang/image/disk.img` size 202375168，sha256 `90151640021f111ef559160fdb53636bff6d2387a70ad68a6f9791e08e65b012`；`rootfs.manifest` 198 file、108 symlink、34 dir；ESP 含 `/EFI/BOOT/BOOTAA64.EFI`、`/kernel.elf` 与 `/config.txt`。
- `make image PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 IMAGE_SET=compat`：成功，生成 `build/aarch64-clang/image/rpi5/disk.img`。
- `make pkg-explain GOAL=image IMAGE_SET=base`：通过，roots 为 base-files、init、libc、busybox、ospkg、fand，无 dropbear/tcc，全为 `[fetch]`，fingerprint mismatch=0。
- 镜像元数据：两架构 `build/<profile>/image/pkg-image/` 均生成 `esp.manifest`、`file-table.tsv`、`files/`、`installed.db`、`meta/`、`rootfs.manifest`、`system.list`。
- 最终锁更新后再次执行两架构 `make image`：无 `[sysroot] published`，busybox 仅 config unchanged / incremental build 检查，镜像仓 INDEX 与独立 pkg-repo 一致，锁摘要稳定。
- 归档旧阶段 1 基线镜像（`/home/aagu/OS01/build/{x86_64-clang,aarch64-clang}/image/disk.img`，size 202375168；x86 inode 26125 mtime 1797665859，a64 inode 45864 mtime 1797668551）已复制/记录后保留为任务 1 基线。

### 旧镜像等价验证

- 同版本 legacy 对照：执行 `make image PROFILE=<profile> IMAGE_VARIANT=legacy-check` 生成 `build/<profile>/image/legacy-check/disk.img`，从 ext2 与 FAT 逐项读回比较。new vs legacy-check 仅 21 项差异，全部为管理器保留区：目录 `/var`、`/var/lib`、`/var/lib/pkg`、`/var/lib/pkg/files` 及文件 `/var/lib/pkg/{installed.db,system.list,files/*.list}`。x86 payload 182 file + 108 symlink、a64 181 file + 108 symlink 的内容、类型、模式与链接目标全部一致；FAT 差异为 0。
- 归档旧基线镜像对照：x86 43 项差异 = 11 CHANGED + 11 old-only + 21 管理器保留区；a64 35 项差异 = 10 CHANGED + 4 old-only + 21 管理器保留区。old-only 为旧镜像构建/运行期写入的实例数据（`/etc/dropbear/dropbear_ed25519_host_key`、`/root/.ssh/authorized_keys`、`/root`、`/root/.dte/*`、`/root/a.out`、`/root/hello.c`）；CHANGED 因旧镜像构建于 12-19 15:31–16:22，早于提交 `3a4208c6`、`f0e4fb29`、`26e80d38` 等修复，且任务 4 已将 sqlite3/dte 切至锁定候选（新镜像摘要与任务 4 报告 QEMU 验证值一致）。因此旧归档镜像不能作为同版本严格基线，同版本等价结论以 legacy-check 对照为准。
- BusyBox 因嵌入构建时间戳（`BusyBox v1.36.1 (YYYY-MM-DD HH:MM:SS CST)`）重复构建仅 3 字节差异（504384 字节中），非功能差异；最终重建后新旧对照使用同一 artifact（x86 `98a6ed7...`，a64 `0473f57...`）。

## 已知失败与未变更项

- `python3 tools/tests/test_aarch64_uefi_images.py --build-root build/aarch64-clang` 在 line 88 失败：脚本期望 rpi5 `config.txt` 为两行 `platform rpi5\nconsole rp1-header\n`，但仓库 `config/aarch64/uefi-rpi5.txt` 自提交 `4570d3af`（2026-11-28）起含第三行 `resolution 1024x600\n`，脚本自 `b4e5fa22`（12-06）后未同步，与本次无关。未修改该测试。手工执行该脚本其余全部断言并通过：rpi5 dry-run 在 `AARCH64_UEFI_FIRMWARE_SOURCE=/no-such-fw` 下 exit 0、输出无 `QEMU_EFI.fd`、含 `mkdisk --output` 与 `compose.py`；qemu/rpi5 BOOTAA64.EFI 与 kernel.elf 字节一致；qemu config 精确匹配；rpi5 config 等于 `config/aarch64/uefi-rpi5.txt`；坏参数与解析期门禁通过。
- 全量 `make test-static` 的既有 `assertion-policy` 失败（`qemutests/test_build_incremental.py:924`）与本次无关，同任务 1 基线。
- 任务 5 暂不切换默认镜像：默认路径仍走 legacy；新入口由 `IMAGE_SET=compat` 显式选择，按计划在任务 10 切换。

## 回退

- 回退本提交即恢复上一版制镜规则、legacy mkdisk 与旧锁；已构建的旧镜像和 `legacy-check` 镜像仍可用。新镜像管理保留区数据由 ospkg 管理，旧客户端不直接写 v2 数据库（留待任务 7）。
