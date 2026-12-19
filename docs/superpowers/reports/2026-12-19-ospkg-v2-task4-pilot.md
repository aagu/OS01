# ospkg v2 任务 4 试点验收记录

日期：2026-12-19

## 提交与目标

- P（os01-packages）提交：`15276dd4dac801229334278e272ec01581579623`（`Add isolated package builder for sqlite3 and dte`）。
- O（OS01）消费端：本提交，父提交 `00b756d8`（`build: add lock resolution and shared package cache`）。
- 锁：`config/packages.lock` format 2，snapshot `local-pilot-2026-12-19`，channel `local`，`recipes_commit` 为上述 P 提交。
- 目标与 SDK 摘要：
  - `x86_64-clang` / `x86_64-unknown-none` / `x86_64-sysv` / `x86_64-uefi`，SDK sha256 `285436ad7a1fe4ca9bc6473e57e58ef61d32a5ce10469f25ffe7b7c603682af5`。
  - `aarch64-clang` / `aarch64-none-elf` / `aarch64-aapcs` / `qemu-virt`，SDK sha256 `fa664da550d4792e791443219d6ec9bb62d8ed970a99adaa519fd155721f10fd`。

## 试点输出摘要

由锁定 P 提交和最小 SDK 在隔离临时树构建，确定性 USTAR 对象摘要与大小：

| 目标 | 输出 | digest | size |
|---|---|---|---|
| x86_64-clang | sqlite3-dev | `d636d1b9fa7ce541c759ac800a290b15049aa9314d25d7d1826d4b04714febc4` | 2969600 |
| x86_64-clang | sqlite3 | `429d12ac23c9d470559c9b2d563f6fef4262e48bcca1a4a41099a4a836181d41` | 1771520 |
| x86_64-clang | dte | `2edaa651b50d3ad7c46f9711b987529ad90b8cfc5228a492f5dfb253b242e41b` | 552960 |
| aarch64-clang | sqlite3-dev | `b70e560026317b64f99cb479ba9961a4ce93e23c492e5679755483b7fe89a83d` | 2969600 |
| aarch64-clang | sqlite3 | `c99b0ccaf056e7b2fafd4fa29a1ee893f3e8e1ae3b70e2c6cf3c940d33e94bc7` | 1751040 |
| aarch64-clang | dte | `357b14b7ffaccd401cbe975db4cbd2295beb15b402b7298698e5adcfd42fe7db` | 583680 |

验证期间发现 dte 在私有临时工作树构建时把随机临时路径带入二进制（`__FILE__`），导致同提交重复构建摘要不一致、与锁不符。P 配方加入 `-ffile-prefix-map=$(DTE_WORK)=. -fdebug-prefix-map=$(DTE_WORK)=.` 后，两架构分别重复构建 dte 均得到相同 ELF/输出摘要；P 任务 4 提交已修正，O 锁同步更新。sqlite3 配方与输出摘要未变。

## 验证命令与结果

- P：`cd /home/aagu/os01-packages && python3 -m unittest discover -s tests -v`：9/9 通过（导出、缺 SDK、错误架构、补丁失败无候选、无 O 检出引用）。
- O 单元/元数据检查：
  - `python3 tools/tests/test_pkg_sdk.py`：2/2 通过。
  - `python3 tools/tests/test_pkg_plan.py`：11/11 通过。
  - `python3 tools/tests/test_scope.py`：4/4 通过。
  - `make check-test-catalog && make check-scenarios`：通过（无目录漂移）。
  - `make pkg-explain GOAL=image IMAGE_SET=base PKG_FIXTURES=tools/tests/fixtures/pkg-plan`：通过，夹具计划全部命中。
- O 冷构建（两架构，物化到共享缓存并解包 stage）：
  - `python3 tools/pkg/materialize.py --profile x86_64-clang --lock config/packages.lock --package sqlite3 --stage-dir build/x86_64-clang/pkg/packages/sqlite3 --sdk-json build/x86_64-clang/pkg/sdk/sdk.json --packages-dir /home/aagu/os01-packages`
  - x86_64 dte 及 aarch64 sqlite3/dte 使用相同参数与对应 `--profile`、`--stage-dir`、`--sdk-json`，全部返回 `built` 并产生与锁一致的摘要。
- O Make 接入：
  - `make sqlite3 dte PROFILE=x86_64-clang PACKAGES_DIR=/home/aagu/os01-packages OFFLINE=1`：通过；sysroot 导入 external sqlite3-dev，`/bin/sqlite3`、`/bin/dte` 从物化输出复制。
  - `make sqlite3 dte PROFILE=aarch64-clang PACKAGES_DIR=/home/aagu/os01-packages OFFLINE=1`：通过；同样导入 external sqlite3-dev 并发布 aarch64 sysroot。
- 旧 fetch 禁用夹具（冷构建）：
  - 在 PATH 前置 `/tmp/os01-poison-bin/python3` 包装器：凡参数匹配 `*/scripts/fetch_sqlite3.py` 即写标记并以 97 退出，其它 Python 命令转发真实 `python3`。
  - 两架构分别执行 `make -W /home/aagu/OS01/.worktrees/ospkg-v2/config/packages.lock sqlite3 dte PROFILE=<profile> PACKAGES_DIR=/home/aagu/os01-packages PKG_CACHE=/tmp/os01-cold-cache[-a64]`：均 EXIT=0，物化日志为 `built`，fresh cache 各有 3 个对象，标记文件未生成（`POISON_NOT_CALLED`），证明 external 路径未执行旧下载器且未定义旧 fetch/staging 规则。
- 断网缓存复用：
  - `env -u PACKAGES_DIR PATH=/tmp/os01-poison-bin:$PATH make -W <abs lock> sqlite3 dte PROFILE=<profile> OFFLINE=1 PKG_CACHE=<fresh cache>`：两架构均 EXIT=0，物化来源为 `cache`，未提供 P 检出，标记文件未生成。
  - 空缓存 `OFFLINE=1 PKG_CACHE=/tmp/os01-empty-cache`：明确报错 `offline: 2 locked artifact(s) missing from cache` 并列出 sqlite3/sqlite3-dev 链与准备命令，非零退出，未回退 legacy。
  - 在线缓存缺失且未设置 `PACKAGES_DIR` 直接调用 materialize：报错 `needs a build ... PACKAGES_DIR is not set; refusing implicit fallback to legacy inputs`，未生成 stage。
- ELF 对比（旧版 `/home/aagu/OS01/build/<profile>/artifacts/user/{sqlite3,dte}.elf` 对候选及构建后 `build/<profile>/artifacts/user/{sqlite3,dte}.elf`）：
  - 两架构均为 ELF64 DYN（PIE），Machine 分别为 X86-64/AArch64；动态段仅 `FLAGS_1 PIE`，无 `NEEDED`（静态 PIE）；权限均为 `0755`。候选 sqlite3-dev 的 `libsqlite3.a`、`sqlite3.h`、`sqlite3ext.h` 权限为 `0644`。
- 客体行为（QEMU headless，`-snapshot` 只读复用镜像）：
  - 镜像：`make image PROFILE=x86_64-clang`、`make image PROFILE=aarch64-clang` 通过。
  - 两架构串口 shell 中 `sha256sum /bin/sqlite3 /bin/dte` 与宿主候选 ELF 完全一致：
    - x86_64：sqlite3 `5c5acbb7...`，dte `fc17c842...`。
    - aarch64：sqlite3 `f5dbf5ff...`，dte `a9a560f9...`。
  - `sqlite3 :memory: 'SELECT 40+2 AS answer, sqlite_version();'`：输出 `answer=42`、`sqlite_version()=3.55.0`。
  - dte 打开已有文件执行 `-c 'insert dte_inserted_probe' -c save -c quit` 后 `cat` 读回 `dte_inserted_probeORIGINAL_LINE`；新建文件 `-c 'insert saved_from_scratch' -c save -c quit` 后读回 `saved_from_scratch`。两架构一致。
- aarch64 QEMU 需显式生成并传入匹配的 qemu-virt DTB（`-machine dumpdtb=...` + `dtc`，`-M virt,gic-version=2,acpi=off -dtb ...`），否则固件报告 `UEFI-A64: missing DTB`；该问题来自验证启动参数，不是产物问题。
- 未执行项：本阶段尚无 `config/image-sets/` 与正式发布/完整性校验入口，按计划留待任务 5 及之后实现；全量 `make test-static` 的既有 `assertion-policy` 失败同任务 1 基线。
