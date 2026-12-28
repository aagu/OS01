# GUI-6F: 独立进程版 Files（`/bin/files`）与 Packages（`/bin/packages`）设计规格（Spec）

> **日期**：2026-12-28  
> **版本**：v1.1（纳入 Spec 评审修订）  
> **基准**：`master @ 5628800`（`GUI-6A`–`GUI-6E`、`FONT-1`、`OSREF-2` 已落地）  
> **总纲依赖**：[`docs/gui6/GUI-6_MASTER_DESIGN.md`](../../gui6/GUI-6_MASTER_DESIGN.md) · [`docs/gui6/craton/index.html`](../../gui6/craton/index.html)

---

## 1. 范围与目标

`GUI-6F` 是 `GUI-6` M3（核心系统应用产品化）的第二个垂直切片，交付两个与 `user/wm_shell` 解耦的**独立进程 Material Design 3 原生窗口应用**：

1. **`/bin/files`（`user/files/`）**：文件管理器——目录浏览、侧边栏常用路径 + 动态 `/proc/mounts` 挂载点与外部设备一键卸载、基础文件管理（新建目录 / 重命名 / 删除 / 复制 / 移动 / 剪贴板复制路径）、大文件截断只读文本预览、属性展示，以及「在终端中打开当前目录」。
2. **`/bin/packages`（`user/packages/`）**：软件包管理器——基于异步子进程包装 `/bin/ospkg`，提供包列表状态筛选（全部 / 已安装 / 可升级 / 可用）与搜索、`Update` 刷新源索引、单包 `Install / Upgrade / Remove / Rollback`、`Upgrade All`、`Verify`、包详情与文件清单（`ospkg files`），以及可展开的实时命令输出日志区。

### 1.1 明确不做（留给后续专题）

- **不做文本/代码编辑**：Files 的文本预览严格只读；图形化编辑器（`/bin/editor`）明确推迟至 `GUI-7` 之后。
- **不做递归全目录树复制/删除或回收站**：删除仅支持单文件/符号链接或空目录（非空目录 `ENOTEMPTY` 提示改用终端处理，避免误删系统树）；复制仅支持普通文件（不支持目录或符号链接复制）。
- **不做图片解码预览**：`libgfx` 无图片解码库（roadmap P3 明确列出），二进制/图片文件点击后仅展示元数据与属性，不直接执行。
- **不将 `user/ospkg` 拆分为共享库**：Packages 严格通过 `fork + execv + pipe + poll` 调用 `/bin/ospkg`，避免把 `mbedtls`/解压状态引入 GUI 进程或破坏 `ospkg` 事务锁模型。
- **不引入浮点运算、高斯模糊或中文 IME**：严守 `GUI-6` 总纲铁律（纯 C11 零浮点、4/8 字节自然对齐、`GUI_SURFACE_BUDGET_BYTES = 16 MiB` per-process）；中文 IME 明确推迟至 `GUI-7` 之后，本专题内嵌文本输入（SearchBar 与 Dialog）采用单行可打印 ASCII（`0x20..0x7E`），与 `user/wm_shell/shell_state.c` 一致。

---

## 2. 共性架构、CLI 契约与主题/三形态适配

两个应用共享同一套独立 WM 客户端架构（对齐 `user/wm_shell` 与 `GUI-6E` 的 `terminal` / `monitor`）：

### 2.1 进程模型与 WM 接入

- 独立动态链接 PIE 可执行文件，加入 `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS`（链接 `-lgui -lwm -lgfx -lm` 及动态 `libc.so`），由 `user/wm_shell/shell_apps.c` 已预埋的 `SHELL_APP_FILES`（`/bin/files`）与 `SHELL_APP_PACKAGES`（`/bin/packages`）启动，支持多实例。
- 直接使用 `libwm` 客户端 API（`wm_connect`、`wm_client_get_fd`、`wm_surface_create_scaled` / `wm_surface_create`、`wm_surface_acquire_buffer`、`wm_surface_damage`、`wm_surface_commit`、`wm_surface_set_title`、`wm_surface_resize`、`wm_clipboard_set_text`）配合 `libgui` M3 控件（`gui_m3_widgets.h`）与 `libgfx` 渲染原语/TTF 字体（`gfx_tokens.h`、`gfx_m3.h`、`gfx_icon.h`、`gfx_cjk_font.h`）。
- **信号与子进程卫生**：父进程启动时设置 `signal(SIGPIPE, SIG_IGN)`，并通过周期性或 `SIGCHLD` 触发 `waitpid(-1, &status, WNOHANG)` 回收子进程避免僵尸；所有 `fork()` 子进程在 `execv()` 前恢复 `SIGINT`/`SIGTERM`/`SIGCHLD`/`SIGPIPE` 为 `SIG_DFL` 并关闭 `fd >= 3`（`pkg_proc` 除外：仅保留重定向到 `STDOUT_FILENO`/`STDERR_FILENO` 的管道写端，关闭其余 fd），与 `user/wm_shell/shell_apps.c` 对齐。
- **纯逻辑与平台解耦**：模型、解析、文件系统/子进程接口、纯整数布局与渲染均不直接依赖 `libwm` 运行时，可在 `OS01_HOST_TEST` 下编译为宿主单元测试与无头 PPM 黄金图渲染器（`tools/tests/test_gui6f_golden.sh`）。

### 2.2 统一 CLI 与环境变量契约

两个应用均支持以下 CLI 参数与环境变量（优先级：**显式 CLI > 环境变量 > 默认值**）：

| 参数 | 对应环境变量 | 默认值 | 说明 |
|---|---|---|---|
| `--seed <sage\|slate\|orchid\|clay>` | `OS01_THEME_SEED` | `sage` | Material 3 调色板种子 |
| `--dark` / `--dark <0\|1>` / `--light` | `OS01_THEME_DARK` | `1`（Dark） | 暗色 / 亮色模式 |
| `--scale <100..300>` | `OS01_SCALE` | `100` | HiDPI 缩放百分比（复用现有 `OS01_SCALE`） |
| `--socket <path>` | `WM_SOCKET` | `/tmp/wm.sock`（`WM_DEFAULT_SOCKET_PATH`） | WM Unix 套接字路径 |
| `--width <px>` / `--height <px>` | — | Files `640×440`；Packages `640×460`（逻辑 dp） | 初始窗口逻辑尺寸 |
| `--title <str>` | — | `文件` / `软件包` | 覆盖窗口标题 |
| `--instance <N>` | — | `0` | 多实例编号（`N > 0` 且未设 `--title` 时显示 `文件 #N` / `软件包 #N`） |
| `--probe <path>` | — | `NULL` | 自动化验收探针文件（原子写 `.tmp` + `rename`，输出 `ready=1`、窗口尺寸、核心计数与主题） |
| 位置参数（仅 Files）`<dir>` | — | `/home`（不存在时回退 `/`） | 启动初始目录 |
| `--ospkg-bin <path>`（仅 Packages） | — | `/bin/ospkg` | 指定 `ospkg` 路径（便于宿主/QEMU 隔离测试） |
| `--root <dir>`（仅 Packages） | — | `NULL` | 透传给 `ospkg --root <dir>` |

### 2.3 三形态窗口内响应式布局契约（纯整数 dp）

> **说明**：`GUI-6_MASTER_DESIGN.md` §3 的 `>= 1024` / `600–1023` / `< 600 dp` 是**整屏（Shell/WM）形态断点**。独立浮动/分屏应用窗口通常窄于整屏（例如在 Compact 7" `853×480 dp` 屏幕双栏分屏时单个应用窗口约 `420 dp`，Desktop 浮动默认 `640 dp`），因此应用内部采用**窗口级断点** `win_dp = px * 100 / scale_pct` 做内容自适应：

| 窗口档位 | 窗口逻辑宽度 `win_dp` | Files 布局策略 | Packages 布局策略 |
|---|---|---|---|
| **Wide（Desktop 浮动/最大化）** | `>= 600 dp` | 左侧固定侧边栏（`168 dp`）+ 顶部路径/操作栏（`40 dp`）+ 主表（名称 / 大小 / 类型 / 修改时间）+ 可选右侧预览/属性栏（`220 dp`，按需展开）+ 底部状态栏（`28 dp`） | 顶部搜索 + 状态 Filter Chips + 操作栏（`Update` / `Upgrade All` / `Verify`）+ 4 列表格（软件包 / 版本 / 类型 / 操作）+ 可选右侧详情/文件清单栏（`240 dp`）+ 底部可展开实时日志抽屉 |
| **Compact（7" 分屏 / 窄窗）** | `420–599 dp` | 隐藏常驻侧边栏，顶部栏增加「位置」切换条/折叠按钮；表格精简为 3 列（名称 / 大小 / 类型）；预览/属性以窗内覆盖面板展示 | 隐藏「类型」列，保留 3 列（软件包 / 版本 / 操作）；详情面板以窗内覆盖层展示；日志抽屉默认折叠 |
| **Mobile（`< 420 dp` 全屏）** | `< 420 dp` | 单栏全宽：顶部路径 + 位置切换按钮 + 列表（名称 + 大小副标）；预览/属性全宽覆盖显示；交互按钮高度 `>= 44 dp` | 单栏卡片/紧凑行（包名 + 版本状态 + 单个主操作按钮）；搜索与筛选分行；详情与日志以全宽面板切换；交互按钮高度 `>= 44 dp` |

### 2.4 内存预算（16 MiB）与 OOM 降级

- 主窗口像素缓冲按 `width * height * 4` 计入 `GUI_SURFACE_BUDGET_BYTES = 16 MiB`（`libgui/include/gui/gui_resource.h:142`）单进程预算；常规窗口（`640×460 @ 150%` = `960×690×4` ≈ `2.53 MiB`）远低于上限。
- 文本预览缓冲区上限硬编码为 `FILES_PREVIEW_MAX_BYTES = 32 KiB`（超出部分截断并在页眉标注 `已截断，仅显示前 32 KiB`）。
- Packages 实时日志采用固定环形缓冲 `PKG_LOG_RING_BYTES = 64 KiB`（按行索引，最多保留最近 `512` 行），永不无限增长。
- 任何表面或缓冲分配失败均安全降级为 Snackbar 错误提示，禁止崩溃或解引用 `NULL`。

### 2.5 单行文本输入与键盘事件解码（共性约定）

- `libgui/include/gui/gui_m3_widgets.h` 中的 `gui_m3_search_bar_t` 与 `gui_m3_dialog_t` 均为纯绘制（draw-only）控件，且 `gui_m3_dialog_t` 不自带输入框。
- 两个应用均在各自 `*_model` 中维护有界单行 ASCII 输入状态（`char buf[128]` + `len` + `focused`），从 `wm_evt_key_t` 消费：
  - `ev->action == WM_KEY_DOWN || ev->action == WM_KEY_REPEAT`；
  - `ev->codepoint` 在 `0x20..0x7E` 时追加字符（受修饰键过滤：`Ctrl`/`Alt` 按下时不录入字符）；
  - `Backspace` 删尾字符、`Enter` 提交、`Escape` 取消/清空焦点；
  - 快捷键（`Ctrl+C/X/V/H/T`、`Ctrl+Shift+N/C`、`F2`、`Delete`、`Up`/`Down`/`PageUp`/`PageDown`）通过 `ev->physical_key` + `ev->modifiers` 解码。
- 在需要文本输入的 `mkdir` / `rename` Dialog 中，先调用 `gui_m3_dialog_draw()` 绘制对话框外壳，再在对话框正文区绘制单行输入槽（M3 outlined 圆角框 + 文本 + 焦点态竖线光标）并绑定命中测试区域。

---

## 3. Files（`/bin/files`）详细功能规格

### 3.1 模块拆分（`user/files/`）

| 模块 | 职责 |
|---|---|
| `files_cli.{h,c}` | CLI 与环境变量解析（复用 §2.2 统一约定） |
| `files_fs.{h,c}` | POSIX 文件系统与挂载表适配器：目录枚举（`opendir`/`readdir`/`lstat`）；**直接解析 `/proc/mounts` 文本行**（`fopen`/`fgets` 拆分 `<dev> <mountpoint> <fstype> <opts>`，不依赖 `libc` 中尚未实现的 `setmntent`/`getmntent`）；`mkdir`/`rename`/`unlink`/`rmdir`/分块文件拷贝；`umount2(target, 0)`；只读文件预览读取（含二进制字节嗅探）；路径规范化与防穿越检查 |
| `files_model.{h,c}` | 纯状态机：当前路径、历史栈（后退/前进，深度 `32`）、目录项数组（上限 `1024` 项，按目录优先 + 名称/大小/类型排序）、隐藏文件开关、名称过滤输入状态、选中索引与滚动偏移、剪切板操作状态（`NONE / COPY / CUT` + 源路径）、模态对话框状态（新建目录 / 重命名 / 删除确认，含单行 ASCII 输入槽）、预览/属性状态、Snackbar 状态 |
| `files_layout.{h,c}` | 纯整数三形态几何布局计算（Wide / Compact / Mobile）与命中测试区域输出 |
| `files_render.{h,c}` | 基于 `libgfx` + `libgui` M3 控件的完整绘制（零浮点），支持宿主无头 PPM 渲染 |
| `files_main.c` | `libwm` 窗口连接、`poll()` 事件循环、键鼠事件分发、WM 剪贴板写入（`wm_clipboard_set_text`）、`fork+exec /bin/terminal` 联动、`--probe` 原子写入 |
| `app.mk` | 构建清单（`APP_LDLIBS := -lgui -lwm -lgfx -lm`） |

### 3.2 核心交互与快捷键

- **导航**：
  - 左侧栏分两组：**常用位置**（`/`、`/home`、`/etc`、`/tmp`）与**挂载点**（直接读取 `/proc/mounts` 行，跳过 `proc`/`sysfs`/`devfs` 等内核伪文件系统根，对 `/mnt/*` 等外部挂载点显示「卸载」按钮，调用 `umount2(target, 0)` 并在失败如 `EBUSY`/`EPERM` 时通过 Snackbar 反馈 `strerror(errno)`）。
  - 顶部栏：后退、上一级（`..`）、当前规范路径显示、刷新、搜索过滤框、隐藏文件切换（`Ctrl+H`）、新建目录按钮、在终端中打开按钮。
  - 列表项单击选中，双击（或 `Enter`）：目录则进入；普通文件则打开右侧/覆盖只读预览面板（若前 `512 B` 含 NUL 字节或 `> 15%` 不可打印控制字符则判定为二进制文件，仅显示文件属性与大小提示，不乱码渲染，不执行）。
- **基础文件管理**：
  - **新建目录**（按钮或 `Ctrl+Shift+N`）：弹出带单行 ASCII 输入槽的 M3 Dialog，校验文件名非空且不含 `/`、非 `.`/`..`，调用 `mkdir(path, 0755)` 后刷新列表并选中新目录。
  - **重命名**（按钮或 `F2`）：弹出 M3 Dialog 预填当前名称，校验后调用 `rename(old, new)`。
  - **删除**（按钮或 `Delete`）：弹出二次确认 M3 Dialog，确认后对目录调用 `rmdir()`、对文件/符号链接调用 `unlink()`；若目录非空（`ENOTEMPTY`），Snackbar 提示「目录非空，请在终端中处理」。
  - **复制 / 剪切 / 粘贴**（`Ctrl+C` / `Ctrl+X` / `Ctrl+V`）：
    - 复制仅允许普通文件（`S_ISREG`；对目录或符号链接 `S_ISLNK` 拒绝并在 Snackbar 提示「仅支持复制普通文件」）；采用 `8 KiB` 缓冲分块写入目标目录临时文件（`.files_copy_<pid>.tmp`），`close()` 成功后校验目标不存在再 `rename()` 落位，保留源权限位，失败自动清理临时文件。
    - 剪切优先 `rename()`；若跨文件系统返回 `EXDEV`，且源为普通文件，则采用上述**目标目录临时文件分块拷贝 + `rename()` 落位成功后再 `unlink(src)`** 的原子回退策略，确保中途写入失败绝不丢失源文件；目录跨文件系统移动直接提示不支持。
  - **复制路径**（按钮或 `Ctrl+Shift+C`）：调用 `wm_clipboard_set_text()` 将当前选中项完整路径写入 WM 跨窗口剪贴板，并在 Snackbar 提示「已复制路径」。
- **终端联动**：
  - 点击「在终端中打开」（或 `Ctrl+T`）：`fork()` 后在子进程恢复默认信号、关闭 `fd >= 3`、`chdir(current_dir)`、透传 `WM_SOCKET` / `OS01_SCALE` / `OS01_THEME_SEED` / `OS01_THEME_DARK`，`execv("/bin/terminal", argv)`。

### 3.3 路径安全与边界约定

- 路径缓冲严格锁定 `FILES_PATH_MAX = PATH_MAX`（`256`，见 `libc/include/limits.h:43`）。
- 所有路径拼接通过 `files_path_join()` 进行严格长度校验与规范化（折叠重复 `/`、解析 `.` 与 `..`、确保以 `/` 开头），溢出时返回 `-ENAMETOOLONG` 并拒绝执行文件操作。
- 隐藏文件（`.` 开头）默认隐藏，支持工具栏开关或 `Ctrl+H` 切换显示。

---

## 4. Packages（`/bin/packages`）详细功能规格

### 4.1 模块拆分（`user/packages/`）

| 模块 | 职责 |
|---|---|
| `pkg_cli.{h,c}` | CLI 与环境变量解析（含 `--ospkg-bin`、`--root`） |
| `pkg_parse.{h,c}` | **纯逻辑解析器**：严格解析 `/bin/ospkg list`、`ospkg files <name>`、`ospkg verify` 的 `stdout` 行；提供筛选（全部 / 已安装 / 可升级 / 可用）、不区分大小写子串搜索、统计计数 |
| `pkg_model.{h,c}` | 纯状态机：包列表（上限 `512` 条）、选中包、当前 Filter Tab、搜索输入状态（单行 ASCII）、详情面板状态（含文件清单最多 `512` 行）、单并发任务运行态、`64 KiB` 环形日志缓冲、确认 Dialog、Snackbar 状态 |
| `pkg_proc.{h,c}` | **双管道异步子进程管理器**：分别为 `stdout` 与 `stderr` 建立独立 `pipe()`（读端均设为 `O_NONBLOCK`），`fork()` 后子进程重定向 `STDOUT_FILENO`/`STDERR_FILENO` 并关闭 `>= 3` 的其余 fd，再 `execv()`。暴露 `stdout_fd` 与 `stderr_fd` 接入主循环 `poll()`：结构化输出仅消费 `stdout` 管道，`stderr` 直接实时追加到日志区并标记警告，彻底避免 `ospkg list` 的 `stderr` 警告行污染包列表解析。**EOF 排空契约**：即使 `waitpid(WNOHANG)` 已回收子进程退出码，必须等 `stdout_fd` 与 `stderr_fd` 均读到 EOF（`read() == 0`）后才触发 `on_complete` 回调 |
| `pkg_layout.{h,c}` | 纯整数三形态几何布局计算与命中测试 |
| `pkg_render.{h,c}` | 基于 `libgfx` + `libgui` M3 控件的完整绘制（零浮点），支持宿主无头 PPM 渲染 |
| `pkg_main.c` | `libwm` 窗口连接、`poll()` 三源事件循环（`wm_client_get_fd` + `stdout_fd` + `stderr_fd`）、进度条动画定时刷新（`100 ms` 仅在子进程运行时启用，空闲时 `poll` 无限等待零 CPU 占用）、`--probe` 原子写入 |
| `app.mk` | 构建清单（`APP_LDLIBS := -lgui -lwm -lgfx -lm`） |

### 4.2 `ospkg` CLI 输出解析与退出码契约（基于 `user/ospkg/` 实测源码）

1. **退出码映射**（`user/ospkg/ospkg.h:15-19`）：
   - `0`（`OSPKG_OK`）：成功；
   - `1`（`OSPKG_ERR_IO`）：I/O、网络或参数错误；
   - `2`（`OSPKG_ERR_VERIFY`）：签名/哈希校验失败或包名/清单非法；
   - `3`（`OSPKG_ERR_LOCK`）：另一个 `ospkg` 实例持有事务锁（Snackbar 明确提示「包管理器正被其他进程占用」）；
   - `4`（`OSPKG_ERR_RECOVER`）：存在未完成事务，需先运行 `ospkg recover`（日志区提示并给出明确指引）。
2. **`ospkg list` 标准输出格式**（`user/ospkg/main.c:147-161`）：
   - `<name> <version> <type> [available]`
   - `<name> <version> <type> [upgradable: <old_ver> -> <new_ver>]`
   - `<name> <version> <type> [installed]`
   - 解析器从 `stdout` 提取 `name`、`version`、`type`（如 `user`/`system`/`lib`）、`status`（`AVAILABLE` / `INSTALLED` / `UPGRADABLE`）及可升级时的 `avail_version`。`stderr` 上的警告（如 `ospkg: warning: incomplete transaction detected; run 'ospkg recover'`）经独立 `stderr` 管道直接进入日志区与状态栏提示，不干扰 `stdout` 解析。
3. **`ospkg files <name>` 标准输出格式**（`user/ospkg/ospkg_db.c:543-568`）：
   - `file\t<part>\t<path>\t<owner>\t<mode>\t<sha256>\t<size>\t<baseline>\t<disp>`
   - `symlink\t<part>\t<path>\t<owner>\t<target>\t-\t0\t-\t<disp>`
   - 解析器提取 `kind`（`file`/`symlink`）、`path`、`mode`/`target`、`size`、`disp`（`managed`/`config`）用于包详情面板展示。
4. **`ospkg verify` 标准输出格式**（`user/ospkg/ospkg_db.c:1110-1236`）：
   - 异常行首列标签全集：`missing`、`type-mismatch`、`unreadable`、`modified`、`mode-mismatch`、`modified-config`、`missing-list`、`invalid-list`、`untrusted-list`（均以 `\t` 分隔后跟 `<pkg>` 及可选 `<path>`）。
   - 退出码 `0` 表示全部完整；非零时按标签归类统计异常数，自动展开日志抽屉并弹出汇总 Snackbar。

### 4.3 核心交互与状态流转

- **启动加载**：窗口就绪后自动异步执行 `ospkg [--root <dir>] list`；期间显示 M3 `ProgressIndicator`（indeterminate）。
- **单并发执行保证**：同一时刻只允许 1 个 `ospkg` 子进程运行（与 `ospkg` 文件锁契约一致）。写操作（`update` / `install` / `upgrade` / `remove` / `rollback`）期间禁用其他变更按钮，并展示当前执行命令与线性进度条。
- **操作流与确认**：
  - `Install` / `Upgrade`：直接异步执行；完成后自动触发一次 `ospkg list` 刷新列表，并用 Snackbar 提示结果（失败时结合 §4.2 退出码给出明确原因并展开日志）。
  - `Remove` / `Rollback` / `Upgrade All`：弹出 M3 确认 Dialog 后再执行；若 `rollback` 因无快照失败，自动展开日志抽屉并显示 `ospkg` 原始 `stderr`。
  - `Verify`：异步执行 `ospkg verify`，结果写入日志抽屉并弹出汇总 Snackbar。
  - 点击包行：选中并异步调用 `ospkg files <name>` 刷新详情面板（若为 `AVAILABLE` 未安装包则仅显示基本信息与安装按钮，不调用 `ospkg files`）。
- **实时日志抽屉**：
  - 底部固定折叠条（显示最近一条状态 + 展开/收起按钮）；展开后占用窗口底部 `120 dp`（Mobile 为全宽切换视图），支持滚轮/键盘上下滚动查看 `ospkg` 实时输出。

---

## 5. 构建、镜像打包与 `wm_shell` 联动

1. **构建注册**：
   - 新增 `user/files/app.mk` 与 `user/packages/app.mk`（`user/apps.mk` 自动发现）。
   - `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS` 加入 `files packages`。
2. **软件包与镜像集成**：
   - `config/packages/desktop/recipe.json` 的 `files` 数组新增：
     - `artifact/files.elf` → `/bin/files`（`0755`）
     - `artifact/packages.elf` → `/bin/packages`（`0755`）
   - 该包已被 `config/image-sets/{desktop,compat,test-gui,test-monitor}.json` 引用，`x86_64` 与 `aarch64` 产品镜像均会自动纳入 `/bin/files` 和 `/bin/packages`（实施时同步核验 `config/rootfs.mk` 与 `mk/components/image.mk` 产物清单一致性）。
3. **`wm_shell` 集成验证**：
   - `user/wm_shell/shell_apps.c` 已预埋 `SHELL_APP_FILES`（`/bin/files`）与 `SHELL_APP_PACKAGES`（`/bin/packages`）并通过 `shell_app_launch_themed()` 透传 `OS01_THEME_SEED` / `OS01_THEME_DARK` / `OS01_SCALE` / `WM_SOCKET`，本专题无需改动 `wm.ipc` 协议。

---

## 6. 测试、视觉回归与工程门禁

### 6.1 宿主单元测试（`@os01-test` schema v2）

- **`hosttests/cases/test_gui6f_files.c`**（场景 `gui.gui6f.files_model_and_fs`）：
  - 路径规范化与 `PATH_MAX` (`256`) 防溢出/防穿越边界测试；
  - 真实临时目录（`mkdtemp`）上的枚举、排序、过滤、`mkdir`/`rename`/`unlink`/`rmdir`/文件拷贝（含拒绝符号链接与临时文件落位）、二进制文件嗅探与 `32 KiB` 预览截断；
  - `/proc/mounts` 文本行解析与外部挂载点识别；
  - 三形态窗口级布局几何不变量（Wide/Compact/Mobile 无越界、Mobile 触控目标 `>= 44 dp`）。
- **`hosttests/cases/test_gui6f_packages.c`**（场景 `gui.gui6f.packages_parse_and_proc`）：
  - `ospkg list`（`available` / `installed` / `upgradable`）、`ospkg files`（`file` + `symlink`）、`ospkg verify`（全部 9 种标签）与退出码 `0..4` 解析边界测试；
  - 状态筛选、搜索过滤、单并发互斥、环形日志 `64 KiB` 覆写与行数裁剪；
  - 真实双管道子进程（`pkg_proc` 配合 mock helper 脚本同时输出 `stdout` 与 `stderr`）异步 `poll()`、EOF 排空与退出码回收。

### 6.2 无头 PPM 视觉黄金回归

- 新增 `tools/tests/gui6f_golden_runner.c`、`tools/tests/test_gui6f_golden.sh` 及 `tests/golden/gui6f/manifest.sha256`，覆盖 **6 个典型场景**（Wide / Compact / Mobile × Light / Dark × 4 种子色，含 Files 预览态、Files 新建目录输入框 Dialog 态、Packages 列表+日志展开态）。

### 6.3 统一工程门禁（`GUI-6` 总纲 6 项）

1. `python3 scripts/audit_libc_api.py --audit`
2. `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host`（含新建 `test_gui6f_files`、`test_gui6f_packages`）
3. 双架构完整构建：`PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang`（编译并链接 `files.elf`、`packages.elf`）
4. `python3 tools/tests/audit_user_pie.py --machine aarch64`（覆盖 `files.elf` 与 `packages.elf`）
5. `config/packages/desktop/recipe.json`、`config/rootfs.mk` 与 `mk/components/image.mk` 双架构镜像清单同步校验
6. `tools/tests/test_gui6f_golden.sh` 6 场景 PPM 黄金图哈希回归（同时确认既有 `gui6a`/`gui6b`/`gui6d` 黄金图零回归）
