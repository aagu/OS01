# DUP-25 实施报告：桌面应用 CLI/环境解析共享

> 分支 `feat/dup-25-desktop-cli`（worktree `.worktrees/dup-25-desktop-cli`），基线 `cf324ce91`。

## 结果

新增 `user/common/app_cli.{h,c}`，四个 `libui` 桌面应用共享公共选项与环境解析：

| 文件 | 变化 |
|---|---|
| `user/common/app_cli.{h,c}` | 公共选项解析器（`--socket`/`--probe`/`--width`/`--height`/`--scale`/`--seed`/`--dark`/`--light`）、规则表、严格无符号解析、种子名/数字别名映射、socket 规范化/解析、布尔环境解析 |
| `user/files/files_cli.{h,c}` | 删除私有 `files_cli_parse_seed`/`files_cli_seed_name`/`parse_u32_range`；改用公共解析器；socket/probe 改为有界数组 |
| `user/settings/settings_cli.c` | 删除 `parse_u32` 与公共选项分支；环境 `WM_SOCKET` 回退移入 defaults 并规范化；保留 `--config`/`--section` |
| `user/packages/pkg_cli.c` | 删除 `parse_u32`/`parse_bool01`/私有 socket 常量；`OS01_THEME_SEED` 与 `--seed` 支持主题名与数字别名；保留 `--ospkg-bin`/`--root`/`--help` |
| `user/wm_shell/shell_cli.c`、`shell_wm_bridge.c` | 删除私有 `parse_seed`；socket 规范化与默认值统一；保留 `--shell-fd`/壁纸/`--high-contrast` 等专有选项 |
| `user/common/desktop_config.c` | 种子名解析/格式化委托 `app_cli` |
| `hosttests/` | 新增 `app_cli_helpers` 用例；files/packages/settings/shell 测试补齐规范化 socket、数字种子与环境变量断言；刷新 `config/test-catalog.json` |

默认 socket 统一为 `app_cli_default_socket()` → `WM_DEFAULT_SOCKET_PATH`，四个应用目录不再出现硬编码 `"/tmp/wm.sock"`。各应用 `app.mk` 通过 `APP_SHARED_SOURCES` 链接 `common/app_cli.c`，宿主链接组同步补入 `app_cli.o`。

## 验证（全绿）

| 门禁 | 命令 | 结果 |
|---|---|---|
| CLI 宿主套件 | `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_gui6g_sys_service test_gui6f_files test_gui6f_packages test_gui6g_settings test_shell_layout_and_apps test_desktop_suite test_desktop_wm_e2e"` | 7/7 PASS（含 `app_cli_helpers`） |
| x86 镜像 | `make PROFILE=x86_64-clang OS01_TESTD=1 image` | rc=0 |
| aarch64 镜像 | `make PROFILE=aarch64-clang image` | rc=0 |
| `desktop_libui_apps` E2E | `make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop` | rc=0，SMP=1/2 均 PASS（含 `desktop_libui_apps`） |
| 静态审计 | `make IMAGE_SET=compat PROFILE=x86_64-clang image` + `make PROFILE=x86_64-clang test-static` | rc=0（含 `user-canary`；首次未建 compat 集的失败为 fresh-worktree 已知缺口） |
| 目录/场景 | `make check-scenarios`、`make check-test-catalog` | PASS（621 场景；目录无漂移） |
