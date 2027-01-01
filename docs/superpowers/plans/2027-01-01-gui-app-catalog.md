# GUI 应用发现与窗口关联 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** GUI 应用随包提供名称、搜索词、图标和启动参数，安装后可由 Launcher 发现，窗口通过稳定 ID 关联。

**Architecture:** 应用声明分为随包安装的描述文件和客户端窗口 ID。WM 仍是窗口列表的唯一来源。Shell 在打开 Launcher 时更新应用目录，桌面策略按 ID 选择默认入口和固定项。

**Tech Stack:** C11、libgfx、libwm、libui、WM IPC IDL、ospkg、宿主测试、QEMU。

**Spec:** [GUI 应用发现与窗口关联](../specs/2027-01-01-gui-app-catalog-design.md)

## Global Constraints

- 只扫描 `/usr/share/applications/<id>.app`。ID 匹配 `[a-z0-9][a-z0-9_-]{0,22}`，与文件名完全一致。系统监控用 `pulse`。
- 描述文件为 UTF-8，`Version=1`。使用绝对路径和独立参数直接调用 `execv()`。应用 ID 与角色只用于展示和关联。
- UNIX 负载上限 4096 字节，最多 32 个窗口。保留旧版协议、公共回调和配置结构的 ABI，继续通过特权 FD 授予 Shell 管理权限。
- 两个架构共用用户态实现。Shell 保持零浮点和零 LVGL。所有宿主测试通过现有套件的 `HOST_CASE` 登记，改动用例清单后运行 `make regen-test-catalog` 和 `make check-scenarios`，提交生成物。
- 从仓库根执行命令。新工作树先运行 `make lib`。源码构建外部包时设置 `PACKAGES_DIR=/home/aagu/os01-packages`。每项任务先跑新增测试，确认失败原因，再实现并复跑。提交仅包含该任务的文件。

## Review Focus

- 旧二进制只分配旧版回调结构，连接新 WM 时仍可收到旧布局的窗口列表。任务 1。
- 旧 WM 不支持 ID，五个客户端仍可创建窗口。任务 2。
- 扫描过程中目录读取失败，旧应用和图标仍可用。任务 3。
- 打开 Launcher 后卸载应用，旧意图不得启动另一个条目。任务 4。
- 窗口标题含 `sh` 或其他应用名时，固定入口仍按 ID 查找目标。任务 5。

## 文件与任务边界

- 任务 1 修改 `libwm/proto/wm.ipc`、生成物、libwm 客户端和 WM 服务端，提供可选的窗口 ID。
- 任务 2 修改 libui、五个应用和 GUI 库依赖，接入 ID 声明。
- 任务 3 新建 `user/wm_shell/app_catalog.{h,c}`，独立实现解析、发现、策略和图标加载。旧 Shell 暂时继续使用原表。
- 任务 4 修改 `shell_apps.{h,c}` 和启动、回收链路，支持参数和错误提示。
- 任务 5 同步切换 Shell 状态、布局、绘制、桥接及 desktop 包资源，删除旧目录。
- 任务 6 修改 QEMU 验收和现行文档，验证安装、启动、窗口关联和卸载。

### 任务 1　协商窗口 ID 与新版窗口列表

**Files:** `libwm/proto/wm.ipc`、`libwm/include/wm/wm.h`、`libwm/include/wm/wm_proto.h`、`libwm/internal/wm_internal.h`、`libwm/src/{wm_client,wm_surface,wm_proto}.c`、`user/wm/{wm_scene.h,wm_server.c}`、IDL 生成物、`hosttests/cases/{test_wm_suite,test_wm_shell_protocol}.c`。

**Interfaces:** 在 `wm.h` 提供以下接口。新版回调数据仅在调用期间有效。

```c
int wm_surface_set_app_id(wm_surface_t *surface, const char *id);
typedef void (*wm_shell_window_list_v2_fn)(wm_client_t *client,
    const wm_evt_shell_window_list_v2_t *ev,
    const wm_shell_window_info_v2_t *windows, void *user_data);
int wm_shell_set_window_list_v2_callback(wm_client_t *client,
    wm_shell_window_list_v2_fn callback, void *user_data);
```

- [ ] 在 `test_wm_suite.c` 添加 `test_app_id_wire`，沿用窗口列表编解码测试。验证 23 字符和空快照 ID 可往返，未终止的 24 字节字段被编解码器拒绝。另测 `wm_proto_valid_app_id()`、surface API 和服务端拒绝空声明、超长 ID、非法首字符和非 ASCII。断言布局和最大负载。

```c
_Static_assert(sizeof(wm_shell_window_info_t) == 100, "v1");
_Static_assert(sizeof(wm_shell_window_info_v2_t) == 124, "v2");
_Static_assert(sizeof(wm_evt_shell_window_list_v2_t) + 32 * 124 == 3992, "payload");
```

- [ ] 在 `test_wm_shell_protocol.c` 添加 `test_app_id_negotiation`，复用 socketpair 和特权 FD 夹具。覆盖旧 HELLO、新 HELLO、普通客户端、TCP、跨客户端 surface、层窗口及销毁后复用槽位。新 Shell 接收混合窗口，旧客户端的 ID 为空；无特权客户端收不到列表。重复设置同一 ID 不重复推送，标题变化保留 ID。模拟旧版回调布局，验证只注册旧回调时正常收到降级列表。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_wm_suite test_wm_shell_protocol"`，确认缺少新接口。
- [ ] 在 IDL 增加 `WM_APP_ID_MAX=24`、`WM_CAP_APP_ID=1<<10`、`0x001A set_app_id`（surface、UNIX、APP_ID）和 `0x0111 shell_window_list_v2`（root、UNIX、SHELL_MGMT）。新版事件复制原 24 字节头和窗口字段，尾部结构追加 `cstr[WM_APP_ID_MAX] app_id`。生成命令如下。

```sh
python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc
```

- [ ] 在 `wm_proto.h/.c` 提供 `bool wm_proto_valid_app_id(const char *id)`，客户端和服务端共用。客户端只在 UNIX HELLO 请求能力，未协商时设置接口返回 `-1/ENOTSUP` 且不发包。非法 ID 返回 `-1/EINVAL`。服务端按连接和 surface 查找普通窗口，拒绝无效请求，写入 `wm_window_t.app_id` 并标记列表 dirty。创建、销毁和复用时清零。
- [ ] 在 `wm_server.c` 的现有列表发送路径按特权连接协商结果选择事件，保留排序、generation 和 dirty 语义。客户端在内部结构保存新回调，解码时先按原回调的对齐规则复制。未注册新版回调时逐项转为旧结构，仅调用一次旧回调。拒绝未协商的新版事件。保留旧版事件处理。
- [ ] 运行 `make regen-test-catalog`、`make check-wm-proto`、`make test-wm-proto-idl` 和上述宿主命令，要求生成物一致、两套测试通过。提交 `feat(wm): negotiate per-surface application identity`。

### 任务 2　五个客户端声明 ID 与共享库依赖

**Files:** `libui/include/ui/wm_bridge.h`、`libui/src/ui_wm_bridge.c`、`user/terminal/terminal_wm.c`、`user/monitor/monitor_wm.c`、`user/files/files_main.c`、`user/packages/pkg_main.c`、`user/settings/settings_main.c`、`config/packages/{gui-libs,desktop}/recipe.json`、`tools/pkg/version_index.py`、`tools/tests/test_pkg_plan.py`、`hosttests/cases/test_desktop_wm_e2e.c`。

**Interfaces:** 使用任务 1 的 `wm_surface_set_app_id()`。新增 `int ui_wm_app_set_app_id(ui_wm_app_t *app, const char *id)`，通过私有 surface 转发。

- [ ] 为 `test_desktop_wm_e2e.c` 添加 `test_ui_wm_app_id`，用 `wm_server_listen()` 和既有 `e2e_srv_thread` 启动服务端，将临时 socket 路径传给 `cfg.socket_path`，在特权连接注册新版回调后创建 UI 应用，验证 `pulse` 出现在新版快照，用模拟旧 WM 的 WELCOME 清除 APP_ID 后返回 ENOTSUP 且窗口仍可用。为 `test_pkg_plan.py` 添加 `test_native_versioned_dependency_edges`，验证 `gui-libs>=0.2.0` 的构建和运行图均指向 `gui-libs`。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES=test_desktop_wm_e2e` 和 `python3 -m unittest tools.tests.test_pkg_plan`，确认新用例失败。
- [ ] 实现 UI 转发。应用创建成功后立即声明，终端直接使用 surface 接口，其余四个使用 UI 接口。分别传 `terminal`、`pulse`、`files`、`packages`、`settings`。旧 WM 的 ENOTSUP 允许继续运行，其余错误走现有诊断路径。不要扩展 `ui_wm_app_config_t`。
- [ ] 将 gui-libs 提升至 `0.2.0`，desktop 依赖 `gui-libs>=0.2.0` 并递增 revision。保留配方中的版本约束，`version_index.py` 构建原生包依赖图时用 `v2.parse_dep_token(token)[0]` 提取包名。确认旧库不能满足新 desktop 依赖。发布时先提供新库，再发布 desktop。
- [ ] 运行 `make regen-test-catalog`、`make lib`、上述宿主及 Python 测试、`python3 -m unittest tools.tests.test_pkg_image` 和 `make test-qemu SUITE=gui-desktop`。要求旧 Shell 仍能使用窗口列表，五个客户端完成构建。提交 `feat(gui): declare window identities in desktop clients`。

### 任务 3　应用目录、策略和图标资源

**Files:** 新建 `user/wm_shell/app_catalog.{c,h}`。修改 `user/wm_shell/app.mk`、`libgfx/gfx_icon.{c,h}`、`hosttests/mk/gui.mk`、`hosttests/cases/test_shell_layout_and_apps.c`。

**Interfaces:** 目录拥有条目和资源，借用指针仅在下一次成功刷新前有效。使用不透明 `app_catalog_t`，`app_entry_t` 包含 `id[WM_APP_ID_MAX]`、`name`、`keywords`、`role`、`argv`、`icon` 和可选 `argb`。字符串及参数由目录管理。

```c
app_catalog_t *app_catalog_create(void);
void app_catalog_destroy(app_catalog_t *catalog);
int app_catalog_refresh(app_catalog_t *catalog, const char *directory, const char *user_config);
const app_entry_t *app_catalog_find(const app_catalog_t *catalog, const char *id);
size_t app_catalog_filter(const app_catalog_t *catalog, const char *query,
    const char *role, uint32_t form, const app_entry_t **out, size_t capacity);
size_t app_catalog_pinned(const app_catalog_t *catalog, uint32_t form,
    const app_entry_t **out, size_t capacity);
const app_entry_t *app_catalog_default(const app_catalog_t *catalog, const char *role);
bool gfx_icon_from_name(const char *name, gfx_icon_id_t *out);
```

两个列表函数返回完整匹配数量，最多写入 capacity 个指针，允许 `NULL, 0` 查询数量。form 使用 `shell_layout.h` 的三种形态。空角色表示全部。默认项在无候选或多候选未指定时返回 NULL，调用方用过滤数量区分。

- [ ] 添加 `test_catalog_files`、`test_catalog_refresh`、`test_catalog_policy`、`test_catalog_icons`。使用临时目录和有执行位的普通文件，避免依赖宿主 `/bin/pulse`。模拟读目录错误和分配失败，检查旧目录可用。验证缺失、空目录、坏文件、非执行文件、超长字段、非法 UTF-8、重复键、文件名不符、参数含空格及空参数。

```c
assert_eq(0, app_catalog_refresh(catalog, directory, user_config));
const app_entry_t *pulse = app_catalog_find(catalog, "pulse");
assert_true(pulse != NULL);
assert_eq(0, strcmp(pulse->name, "系统监控"));
assert_eq(0, strcmp(pulse->argv[1], "two words"));
assert_true(pulse->argv[2] == NULL);
assert_eq(1u, app_catalog_filter(catalog, "CPU", NULL, SHELL_FORM_DESKTOP, NULL, 0));
```

- [ ] 运行 `make test-host-case HOST_TEST_BINARIES=test_shell_layout_and_apps`，确认新接口缺失。
- [ ] 在 `app_catalog.c` 按设计逐行解析，保留 Arg 原文。限制单文件 4096 字节，名称 96 字节，关键词 256 字节，路径 255 字节，最多 15 个 Arg，单个参数 255 字节。拒绝嵌入 NUL、截断和超限输入。用 `stat()` 检查 `S_ISREG` 与 `S_IXUGO`。目录以 `opendir/readdir` 枚举，区分 EOF 与错误。所有分配失败回滚临时目录，成功才替换。排序按固定项及 ID，避免依赖枚举顺序。
- [ ] 读取目录内 `defaults.conf` 和可选用户配置，按键覆盖。测试空列表、重复项、无效角色目标、多个候选和用户覆盖。将 `gfx_icon_id_t` 名称映射放在 libgfx。自定义位图使用 `icons/<id>.argb`，32×32、逐行小端直通 alpha ARGB8888，恰好 4096 字节。无效文件回退到命名字形，缺失字形用 `GFX_ICON_APPS`。
- [ ] 在 `app.mk` 和 `hosttests/mk/gui.mk` 加入对象，确保 shell-core-suite、desktop-suite 和 desktop-wm-e2e 链接所需图标依赖。运行 `make regen-test-catalog`、`make test-host-case HOST_TEST_BINARIES="test_shell_layout_and_apps test_gfx_atlas_and_cjk"`。提交 `feat(shell): load installed application descriptors and policy`。

### 任务 4　参数启动与非阻塞回收

**Files:** `user/wm_shell/{shell_apps.c,shell_apps.h,wm_shell.c,shell_wm_bridge.c,shell_wm_bridge.h}`、`hosttests/cases/test_shell_layout_and_apps.c`。

**Interfaces:** 使用任务 3 的 `app_catalog_find()`。新接口先与旧入口并存，任务 5 删除旧入口。

```c
int shell_launch_entry(const app_catalog_t *catalog, const char *id,
    const char *wm_socket, uint32_t scale_pct, gfx_seed_t seed, int dark, pid_t *out_pid);
int shell_apps_reap_children(bool *app_exit_127);
```

- [ ] 新增 `test_spawn_entry`、`test_reap_app_failure`。用宿主临时脚本记录 argv 和环境；用继承的额外 FD 检查隔离。断言含空格参数完整、WM_SOCKET、OS01_SCALE、OS01_THEME_SEED、OS01_THEME_DARK 正确，WM_SHELL_FD 消失。删除程序后返回 ENOENT，去掉执行位后返回 EACCES。验证长运行子进程不会阻塞 Shell，坏 ELF 退出 127，壁纸或关机进程退出不触发应用提示。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES=test_shell_layout_and_apps`，确认新接口缺失。
- [ ] 修改 `spawn_clean()` 接收完整 argv，保留信号和 FD 清理。启动时按 ID 重查并复核文件，复用任务 3 检查。子进程失败沿用 `_exit(127)`。父进程只记录启动的应用 PID，回收时移除记录。用 `waitpid(-1, ..., WNOHANG)` 处理所有已退出子进程，只有应用退出 127 时设置提示标志。保留关机的独立 argv。
- [ ] 更新 `wm_shell.c` 的 SIGCHLD 回收与退出路径，运行时通过 `shell_state_show_snackbar()` 显示“应用退出（127）”。避免 fork 后登记失败，预先分配记录。失败路径释放资源。
- [ ] 运行 `make regen-test-catalog`、上述宿主命令及 `make test-host-case HOST_TEST_BINARIES=test_desktop_wm_e2e`。提交 `feat(shell): launch descriptor argv with isolated child state`。

### 任务 5　切换 Shell 与 desktop 包

**Files:** `user/wm_shell/{shell_apps.c,shell_apps.h,shell_state.c,shell_state.h,shell_layout.c,shell_layout.h,shell_ui_render.c,shell_wm_bridge.c,shell_wm_bridge.h}`、`config/packages/desktop/recipe.json`、`config/rootfs.mk`、`mk/components/image.mk`、`config/test-scenarios.json`、`hosttests/cases/{test_shell_layout_and_apps,test_desktop_suite,test_desktop_wm_e2e}.c`。新增 `user/terminal/terminal.app`、`user/monitor/pulse.app`、`user/files/files.app`、`user/packages/packages.app`、`user/settings/settings.app`、`config/applications/defaults.conf`。

**Interfaces:** 使用任务 1 的新版回调、任务 3 的目录和任务 4 的启动入口。桥接层持有目录，状态借用。意图持有 `char app_id[WM_APP_ID_MAX]`，窗口状态使用 `wm_shell_window_info_v2_t`。新增以下接口。

```c
void shell_state_set_catalog(shell_state_t *st, app_catalog_t *catalog);
void shell_state_apply_window_list_v2(shell_state_t *st,
    const wm_evt_shell_window_list_v2_t *hdr, const wm_shell_window_info_v2_t *wins, uint32_t count);
uint32_t shell_state_count_app_windows(const shell_state_t *st, const char *id);
```

- [ ] 替换旧表测试，新增 `test_catalog_launcher_pages`、`test_pinned_window_identity`、`test_role_candidates`、`test_refresh_pending_intent`。使用临时目录和真实描述文件夹具。验证 0、1、整页及跨页、三形态、缩放、候选多选、未知 ID 和旧快照清空。模拟窗口标题为 `sh` 的文件窗口、两个同名终端和一个未知窗口。

```c
assert_eq(2u, shell_state_count_app_windows(&st, "terminal"));
assert_eq(1u, shell_state_count_app_windows(&st, "files"));
assert_eq(0, strcmp(intents[0].app_id, "settings"));
```

- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_shell_layout_and_apps test_desktop_suite test_desktop_wm_e2e"`，确认新接口缺失。
- [ ] 将以下数据写入各应用的描述文件。均用 `Version=1`、`Exec=/bin/<id>`、`Keywords` 以分号分隔。desktop 配方用 `source/user/…` 安装到 `/usr/share/applications/<id>.app`，权限 0644。安装默认配置到同目录，递增 desktop revision。

| Id | Name | Keywords | Icon | Role |
| --- | --- | --- | --- | --- |
| terminal | 终端 | terminal;sh | terminal | terminal |
| pulse | 系统监控 | monitor;cpu | monitor | system-monitor |
| files | 文件 | files;folder | files | file-manager |
| packages | 软件包 | packages;ospkg | packages | |
| settings | 系统设置 | settings;config | settings | settings |

```ini
PinDesktop=terminal;pulse;files
PinCompact=terminal;pulse;files;packages;settings
PinMobile=terminal;pulse;files
Default.terminal=terminal
Default.system-monitor=pulse
Default.file-manager=files
Default.settings=settings
```

- [ ] 为 legacy rootfs 增加相同资源。用 desktop 配方中 `/usr/share/applications/` 下的 `source/` 条目生成 `ROOTFS_FILES`，仅在 `ROOTFS_USER_PROGRAMS` 包含 wm_shell 时启用。将配方和这六个源文件加入 `ROOTFS_MANIFEST_DEPS`。在 `config/test-scenarios.json` 更新 `gui.desktop.layout_and_apps` 的标题匹配断言，改为目录解析、搜索和三形态策略。
- [ ] 在桥接初始化时加载目录，注册新版回调并保留旧回调。每次打开 Launcher 在首帧之前刷新，按绝对 HOME 构造用户配置路径，刷新后重建结果和布局并标脏。旧快照转换时清空 ID。关闭时释放目录。替换 `shell_app_launch()` 为 `shell_launch_entry()`，传递当前主题和缩放。
- [ ] 在 `shell_state.c` 按 ID 统计窗口和选择 MRU 实例，固定项始终激活 MRU 窗口，已聚焦时保持原状，取消原先的单窗口最小化和多实例轮转，Launcher 始终启动新实例。按角色处理快捷入口、设置和移动卡片。多个候选进入按角色过滤的 Launcher，零候选提示。更新旧点击行为断言。删除旧枚举、静态表、标题匹配和旧启动封装。
- [ ] 在 `shell_layout.c` 计算三形态的固定槽位、Launcher 可见行数和页码。保留底部电源及翻页按钮空间，空列表或空间不足时禁止取模和越界。搜索、翻页、键盘、点击和绘制共用同一结果与槽位。绘制与命中同步处理 Dock、Rail、移动端 Dock、分屏及 Overview。按 ID 绘制图标，位图使用整数缩放和 alpha 混合。长名称按 UTF-8 边界裁剪。
- [ ] 运行 `make regen-test-catalog`、上述宿主命令和 `make test-qemu SUITE=gui-desktop`。检查 `rg 'g_shell_apps|SHELL_APP_COUNT|shell_app_match_title|SHELL_APP_(TERMINAL|MONITOR|FILES|PACKAGES|SETTINGS)' user/wm_shell` 无匹配。提交 `feat(shell): switch launcher and desktop surfaces to installed apps`。

### 任务 6　安装与卸载验收

**Files:** 新建 `user/gui_catalog_probe/{app.mk,gui_catalog_probe.c,sample.app,sample.argb,shell_probe.c}`、`config/packages/gui-catalog-sample/recipe.json`。修改 `user/apps.mk`、`user/Makefile`、`config/rootfs.mk`、`mk/components/{image,test-qemu}.mk`、`config/image-sets/test-ospkg-v2-preinstalled.json`、`qemutests/{gui_desktop_test,ospkg_v2_e2e}.py`、`user/wm_shell/shell_wm_bridge.c`、`config/test-scenarios.json`、`docs/gui/gui.md`、`docs/build/user.md`。

**Interfaces:** `DesktopCaseRunner` 通过 `_run_cmd_with_rc()`、`_tap_key()`、`_click()` 和 `_wait_kv()` 驱动 testd。专用探针程序 `gui_catalog_probe` 记录 `/tmp/sample.state`，测试包装器 `shell_probe` 只负责把 `--probe /tmp/shell.state` 传给 Shell。另用 `qemutests/ospkg_v2_e2e.py` 的 `case_functional_uninstalled()` 验证真实包操作。

- [ ] 在 `gui_desktop_test.py` 的 `desktop_exit` 成功后调用新增的 `desktop_app_catalog` 场景。终止先前 WM 并等待退出，使用独立 socket、probe 和 HOME。在 `gui.desktop.e2e` 补充场景断言。先运行 `make test-qemu SUITE=gui-desktop`，确认缺少测试资源。
- [ ] 在 `user/apps.mk` 只为 `OS01_TESTD=1` 或 `OS01_SYSTEST=1` 加载测试 app.mk。编译 `gui_catalog_probe` 和额外程序 `shell_probe`，按现有 WM 应用链接 libwm、libgfx，纳入 `user/Makefile` 相应动态链接清单。仅 testd 向 `/opt/test/` 放置 `sample.app` 和 `sample.argb`，在 `ROOTFS_MANIFEST_DEPS` 添加两项资源。
- [ ] `sample.app` 设置 `Version=1`、`Id=sample`、`Name=Sample`、`Keywords=uniqueprobe`、`Exec=/bin/gui_catalog_probe`、`Arg=two words`。用 32×32 不透明洋红中心和透明边缘生成 `sample.argb`。探针通过 `WM_SOCKET` 建立普通连接，创建两个正常映射的窗口，分别设置 `sample` 并更改标题为 `sh` 和 `other`。检查连接前的 FD 和环境，将 PID、参数、主题、特权 FD 检查及窗口就绪状态写入 `/tmp/sample.state`。
- [ ] `shell_probe` 保留 `WM_SHELL_FD` 和 `WM_SOCKET`，直接 exec `/bin/wm_shell --probe /tmp/shell.state`。仅在显式探针中补充 `launcher_count` 和 `launcher_first_id`，随搜索和目录刷新更新。设置 `HOME=/tmp/gui-home`，在 `$HOME/.config/applications.conf` 中写 `PinDesktop=sample`，用 `wm --shell /bin/shell_probe --socket <path> --probe <nonce>` 启动，等待 `shell_connected=1`。
- [ ] 用 Super+Space 打开 Launcher，输入 `uniqueprobe`，等待探针确认 0 项。关闭浮层，复制两份资源至应用目录和 icons 子目录。重新打开并搜索，确认唯一结果 ID 为 sample，截屏核对图标中间像素后按回车。断言两个窗口、完整参数、主题和特权 FD 隔离。点击固定项验证 MRU 激活且窗口数量不增长。删除两份资源后重新打开，搜索结果为 0，旧窗口仍可通过 Overview 访问。对所有失败路径清理测试进程和配置。
- [ ] 新增 `test_only: true` 的 `gui-catalog-sample` 原生包，依赖 `gui-libs>=0.2.0`，安装测试 ELF 和同一对资源。将包加入 `test-ospkg-v2-preinstalled` 的 roots，保持 uninstalled 集合不含该包。准备脚本从 preinstalled 集合生成本地仓库，测试包不进入签名发布集合。将资源加入 `OSPKG_V2_PREP_DEPS`。在 `case_functional_uninstalled()` 中沿用 `ospkg --local-repo /opt/ospkg-v2/repo`，验证安装前文件缺失，安装后 owner 和三条路径正确，移除后均消失。
- [ ] 运行 `make OS01_SYSTEST=1 test-ospkg-v2`，确认 uninstalled 场景完成上述安装和移除检查。
- [ ] 运行 `make test-qemu SUITE=gui-desktop`，检查场景记录、串口及截图。修复测试发现的目录或窗口关联错误，重新运行。更新 GUI 和 SDK 文档，写明描述格式、图标编码、包路径、客户端声明、默认入口及兼容行为。
- [ ] 最终验证 `make check-wm-proto`、`make check-scenarios`、`make test-host`、`make test-static`、`make test-qemu SUITE=wm`、`make test-qemu SUITE=terminal-wm`、`make PROFILE=aarch64-clang test-aarch64-wm`。各命令要求退出码 0，确认新场景实际执行并通过。提交 `test(gui): verify application package discovery and window identity`。
