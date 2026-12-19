# ospkg v2 任务 1 基线与验证记录

日期：2026-12-19

## 目录基线（HEAD 18adb830）

- 全量测试目录：`config/test-catalog.json` 共 548 个条目（host 376、harness 90、qemu_e2e 55、static 18、contract 8、kernel_selftest 1）。
- 分组并集：host 可运行二进制 369 个；按 scope 分组并集与全集一致（core 301、gui 53、net 13、doom 7、ospkg 2；expected-failure 条目不进入运行集）。
- 兼容镜像基线（同一主机文件系统）：
  - `/home/aagu/OS01/build/x86_64-clang/image/disk.img` size=202375168 blocks=395272 inode=26125 mtime=1797665859
  - `/home/aagu/OS01/build/aarch64-clang/image/disk.img` size=202375168 blocks=395272 inode=45864 mtime=1797668551

## 任务 1 验证

- `python3 tools/tests/test_scope.py`：4/4 通过（无子模块源码副本、空缓存、禁网与下载器桩）：
  - `make test-host SCOPE=core OFFLINE=1`：299 个宿主二进制通过，无下载器、无目标 sysroot、可选目录未变。
  - `make test-host-case HOST_TEST_BINARIES=test_bootinfo_abi OFFLINE=1`：1 个二进制通过。
  - `make test-static CASE=syscall-boundary`：通过，未生成 sysroot。
  - 缺失 GUI 依赖：`make test-host SCOPE=gui OFFLINE=1`（删除 libgui）返回非零并报告 `test_gui_platform` 与依赖链。
- 完整树：`make lib` 通过；`make test-host` 通过（375 个 PASS 记录，附加 Python 检查全部通过）。
- 完整树 `make test-static`：在 `assertion-policy` 因既有问题失败（`qemutests/test_build_incremental.py:924 read_text() on production path with text assertion (not exempted)`）；该失败在基线主仓同样存在，与本次改动无关。其余已执行至该点的静态审计均通过。
- `make check-test-catalog` 与 `make check-scenarios` 通过，无目录漂移。
