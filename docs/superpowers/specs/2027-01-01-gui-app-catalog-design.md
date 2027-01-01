# GUI 应用发现与窗口关联

新增 GUI 应用时，开发者只需提供应用、描述文件和包配方。应用安装后即可在 Launcher 中搜索和启动，运行中的窗口通过稳定 ID 关联到应用。WM 继续维护窗口列表，Shell 消费窗口快照。

## 应用描述

每个应用在源码目录维护一份 UTF-8 描述文件。以系统监控为例，desktop 包将 `user/monitor/pulse.app` 安装到 `/usr/share/applications/pulse.app`，与 `/bin/pulse` 一起升级和卸载。第三方包采用相同约定。

```ini
Version=1
Id=pulse
Name=系统监控
Keywords=monitor;cpu
Icon=monitor
Exec=/bin/pulse
Role=system-monitor
```

- `Id` 在应用目录内唯一，与文件名去掉 `.app` 后的部分完全一致。使用 1–23 个 ASCII 字符，匹配 `[a-z0-9][a-z0-9_-]{0,22}`。内置应用使用 `terminal`、`pulse`、`files`、`packages`、`settings`。所有应用使用同一规则，无需系统名前缀。ID 在升级、改名和更换可执行路径时保持稳定。
- `Version`、`Id`、`Name`、`Exec` 必填。每行按第一个等号分隔，跳过空行和以 `#` 开头的注释。除 `Arg` 外，重复字段视为错误。首版只接受版本 1。
- `Keywords` 以分号分隔，和名称一起参与子串搜索，ASCII 忽略大小写。窗口标题独立显示。
- `Icon` 可选。libgfx 提供图标名称到字形的映射。应用也可随包提供固定尺寸透明位图，按 ID 在 `/usr/share/applications/icons/` 下查找。优先使用有效的自定义图标，其次使用命名图标，最后使用通用图标。
- `Exec` 是绝对路径。每个 `Arg=` 行提供一个完整参数，保留空格，按文件顺序加入 argv。启动时直接调用 `execv()`，无需命令行解释器。
- `Role` 可选。系统快捷入口使用 `terminal`、`system-monitor`、`file-manager`、`settings` 四种角色。普通应用无需声明角色。

## 发现与启动

Shell 启动及每次打开 Launcher 时扫描 `/usr/share/applications/` 下的普通 `.app` 文件。目录由系统包管理，只有受信任的安装方可以写入。扫描只读取资源，无需运行候选程序或解析 ELF。

在内存中完成解析和排序后整体替换当前应用目录。读取目录或分配内存失败时保留上次成功结果，首次失败时使用空目录。无效描述文件、ID 与文件名不符或程序不可执行时跳过该项。成功扫描到空目录时清空旧条目。目录缺失视为空目录。用户配置只允许引用已安装的 ID。

用动态集合替换 `g_shell_apps` 和 `SHELL_APP_COUNT`。跨刷新保存 ID，启动请求执行时重新查找条目。扫描和启动都用 `stat()` 检查普通文件及至少一个执行位，当前 `access(X_OK)` 只检查路径存在。条目已移除时取消启动。复用 `spawn_clean()`，传入以路径为 argv[0] 的参数数组，保留信号重置、额外 FD 清理、移除 `WM_SHELL_FD` 及 socket、缩放、主题传递。关机与壁纸仍由 Shell 管理。

父进程在 fork 成功后立即返回。子进程 `execv()` 失败时沿用 `_exit(127)`。Shell 在非阻塞回收时对应用子进程的 127 退出码提示“应用退出（127）”，该状态也可能来自应用自身。当前内核的 exec 路径未处理 `FD_CLOEXEC`，因此启动流程无需等待管道 EOF。

## 桌面策略

desktop 包提供 `/usr/share/applications/defaults.conf`，用户可通过 `$HOME/.config/applications.conf` 按键覆盖。仅在 HOME 为绝对路径时读取用户配置。两份配置随应用目录一起刷新，独立于会被设置程序重写的主题配置。用 `PinDesktop`、`PinCompact`、`PinMobile` 指定分号分隔的 ID 列表，空值清空列表。桌面和移动端默认依次固定 `terminal`、`pulse`、`files`，紧凑模式再加 `packages`、`settings`。缺失项跳过，重复项保留首次出现位置。

用 `Default.<角色>=<id>` 指定默认项，目标必须声明对应角色。无有效默认项时使用唯一匹配项。多个候选时快捷入口打开按角色过滤的 Launcher，零候选时提示应用不可用。终端快捷入口、设置按钮、移动端监控和存储卡片按角色解析。

Launcher 先按当前形态的固定列表展示应用，其余按 ID 排序。网格按可见高度分页，绘制、点击命中和键盘焦点共用布局。搜索变化时回到第一页，键盘移动焦点时同步翻页。桌面 Dock、紧凑模式 Rail 和移动端 Dock 均按可用空间展示固定应用，绘制和点击共用同一组槽位。紧凑模式底部保留分屏和 Overview，运行窗口在 Overview 中单独展示。超出容量的应用仍能从 Launcher 访问。

## 窗口关联

libwm 新增 `wm_surface_set_app_id()`，libui 新增 `ui_wm_app_set_app_id()`。客户端在创建窗口后声明与描述文件一致的 ID。WM 仅接受客户端对自有普通窗口的声明，按窗口保存并触发快照刷新。标题变化不影响 ID。

UNIX 连接独立协商 `WM_CAP_APP_ID`。未协商时客户端跳过声明，WM 发送原版快照。协商成功且拥有 Shell 管理权限时，WM 发送新的窗口列表事件，保留原快照头，每个窗口在原 100 字节信息后增加 24 字节 ID（含 NUL）。32 个窗口的最大负载为 3992 字节，符合 4096 字节上限。空 ID 表示未声明。旧客户端或未知 ID 的窗口在 Overview 中显示标题和通用图标。

保持 `wm_callbacks_t` 和 `ui_wm_app_config_t` 的二进制布局。libwm 提供独立的新版快照回调注册接口，未注册时将新版事件转换为原版回调。旧版快照到达时清空旧 ID。desktop 包依赖包含新接口的 gui-libs 版本，两个包协调发布。

Shell 按 ID 统计窗口、绘制图标和定位最近使用的实例。固定入口优先激活已有窗口，Launcher 启动独立实例。移除标题子串匹配。应用 ID 仅用于展示和关联，特权操作仍由 WM 特权 FD 控制。

## 迁移与验收

先接入协议和五个应用的 ID 声明，再让 Shell 同时切换到动态目录和新版快照，移除标题匹配。未安装的编辑器无需占位。位图尺寸和解析容量上限由实现阶段结合现有库确定，超限输入应明确拒绝。

- 宿主测试覆盖描述文件解析、参数边界、错误隔离、目录刷新、三形态布局、分页和新旧协议兼容。
- QEMU 使用 `wm --shell /bin/wm_shell` 注入特权 FD。验收只修改一个新应用及其包配方，安装后重新打开 Launcher 即可搜索、显示图标并带参数启动。验证多实例和标题变化后仍能正确关联，子进程无法使用 Shell 特权 FD，卸载后入口消失。
