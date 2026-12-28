# GUI-6F: 独立进程版 Files（`/bin/files`）与 Packages（`/bin/packages`）实施计划（Plan）

> **日期**：2026-12-28  
> **版本**：v1.1（纳入 Plan 评审修订）  
> **规格基准**：[`docs/superpowers/specs/2026-12-28-gui-6f-files-packages-design.md`](../specs/2026-12-28-gui-6f-files-packages-design.md)（v1.1，已评审通过）  
> **代码基准**：`master @ 5628800`

---

## 1. 实施概览与分支约定

- **分支**：`feat/gui-6f-files-packages`（从 `master` 切出）
- **提交作者**：`aagu <aaguisme@gmail.com>`
- **拆解原则**：6 个垂直可独立编译验证的 Commit（文档 → Files 纯逻辑与单测 → Files 渲染/WM/打包 → Packages 纯逻辑与单测 → Packages 渲染/WM/打包 → 6 场景无头 PPM 黄金图与全套门禁收口）。Commit 2 与 Commit 4 刻意先不添加 `app.mk`（`user/apps.mk` 仅自动发现含 `app.mk` 的目录），保证每个中间 Commit 的 `user/` 与 `test-host` 均可独立通过。
- **沙盒前置注意**：所有 `make` 命令加 `TMPDIR=/tmp`；克隆路径禁止含 `=`；若在离线或缺少完整外部包缓存的环境中验证，需明确区分本地可跑项与宿主 Clang 16+ 完整镜像复跑项，严禁修改无关文件。

---

## 2. 分阶段实施计划（Phase 1–6）

### Phase 1（Commit 1）：Spec 与 Plan 文档归档

- **交付文件**：
  - `docs/superpowers/specs/2026-12-28-gui-6f-files-packages-design.md`
  - `docs/superpowers/plans/2026-12-28-gui-6f-files-packages.md`
- **提交信息**：`docs(gui-6f): add Files and Packages design spec and implementation plan`
- **验收**：双文档均通过子代理评审 `APPROVE`。

---

### Phase 2（Commit 2）：Files 纯逻辑、POSIX FS 适配、三形态布局与宿主单测

- **新增文件**：
  - `user/files/files_cli.{h,c}`：CLI（`--seed`/`--dark`/`--light`/`--scale`/`--socket`/`--width`/`--height`/`--title`/`--instance`/`--probe` + 位置参数 `<dir>`）与 `OS01_THEME_SEED`/`OS01_THEME_DARK`/`OS01_SCALE`/`WM_SOCKET` 优先级解析，默认 `--socket` 锁定 `WM_DEFAULT_SOCKET_PATH`（`/tmp/wm.sock`）。
  - `user/files/files_fs.{h,c}`：
    - `files_path_join()` 与规范化（锁定 `FILES_PATH_MAX = PATH_MAX = 256`，折叠 `/`、`..`、`.`，溢出返回 `-ENAMETOOLONG`）；
    - 目录枚举（`opendir`/`readdir`/`lstat`，上限 `1024` 项，目录优先 + 名称/大小/类型排序）；
    - `/proc/mounts` 直接逐行解析（`files_fs_parse_mounts_stream(FILE *fp, ...)` + `fopen`/`fgets` 提取 `<dev> <mountpoint> <fstype> <opts>`，识别外部挂载点 `/mnt/*`）；
    - 文件操作：`mkdir(0755)`、`rename()`、`unlink()`/`rmdir()`（区分 `ENOTEMPTY`）、`umount2(target, 0)`；
    - 安全拷贝与 `EXDEV` 移动：拒绝目录和符号链接复制，`8 KiB` 分块写入目标目录 `.files_copy_<pid>.tmp` 后校验目标不存在再 `rename()` 落位，失败自动清理临时文件；剪切跨分区 `EXDEV` 时在临时文件拷贝并 `rename()` 成功后才 `unlink(src)`；
    - 只读文本预览（上限 `32 KiB`，前 `512 B` 嗅探 NUL 与 `>15%` 不可打印控制字符判定二进制）。
  - `user/files/files_model.{h,c}`：纯状态机（历史栈深度 `32`、隐藏文件开关、单行 ASCII `0x20..0x7E` 过滤与对话框输入状态、COPY/CUT 剪切板状态、Dialog/Preview/Snackbar 状态）。
  - `user/files/files_layout.{h,c}`：纯整数窗口级三形态布局（Wide `>= 600 dp` / Compact `420–599 dp` / Mobile `< 420 dp`，Mobile 交互按钮高度 `>= 44 dp`）及命中测试。
  - `hosttests/cases/test_gui6f_files.c`：完整 `@os01-test` schema v2 头（`id: test_gui6f_files`、`layer: host`、`subsystem: gui`、`timing: strict`、`tier: pr`、`framework: test_framework`、`link: gui6f-files`、`scenarios: [gui.gui6f.files_model_and_fs]`）。
- **修改文件**：
  - `hosttests/mk/gui.mk`：新增 `user/files/{files_cli,files_fs,files_model,files_layout}.o` 显式编译规则（含 `-I$(TESTS_DIR)/user/files -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libgui/include`），以及 `LINK_CFLAGS_gui6f-files`、`LINK_GROUP_gui6f-files`、`LINK_LDFLAGS_gui6f-files`。
  - `config/test-scenarios.json`：**手动**注册场景条目 `gui.gui6f.files_model_and_fs`（`regen-test-catalog` 不自动生成该文件，必须先维护）。
  - 运行 `TMPDIR=/tmp make regen-test-catalog` 同步 `config/test-catalog.json` 与 `mk/generated/test-*.mk`。
- **验收**：
  - `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog check-scenarios` 通过；
  - `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_gui6f_files.elf` 全用例通过（含 `mkdtemp` 真实 FS 读写、符号链接拒绝、临时文件落位、`32 KiB` 截断、`/proc/mounts` 解析、三形态几何不变量）。

---

### Phase 3（Commit 3）：Files Material 3 渲染器、WM 事件循环与 `/bin/files` 构建打包

- **新增文件**：
  - `user/files/files_render.{h,c}`：纯 C11 零浮点 M3 绘制（复用 `gui_m3_theme_t`、`gui_m3_button_draw`、`gui_m3_icon_button_draw`、`gui_m3_search_bar_draw`、`gui_m3_dialog_draw`、`gui_m3_snackbar_draw`、`gfx_icon`、`gfx_cjk_font`），在 `mkdir`/`rename` Dialog 正文区绘制自定义单行 ASCII 输入槽与光标。
  - `user/files/files_main.c`：
    - `signal(SIGPIPE, SIG_IGN)` + 周期 `waitpid(-1, &st, WNOHANG)` 回收；
    - `libwm` 窗口连接与 `poll()` 事件循环，接入 `wm_clipboard_set_text()`（复制路径）；
    - 「在终端中打开」（`Ctrl+T` / 按钮）：`fork()` 后子进程恢复默认信号、关闭 `fd >= 3`、`chdir(current_dir)`、透传 `WM_SOCKET`/`OS01_SCALE`/`OS01_THEME_SEED`/`OS01_THEME_DARK`，`execv("/bin/terminal", ...)`；
    - `16 MiB` 表面内存预算校验与 OOM 安全降级；`--probe` 原子写入。
  - `user/files/app.mk`：
    ```makefile
    APP_SOURCES := files_main.c files_cli.c files_fs.c files_model.c \
                   files_layout.c files_render.c
    APP_CFLAGS  := -I.
    APP_LDLIBS  := -lgui -lwm -lgfx -lm
    ```
- **修改文件**：
  - `user/Makefile`：`USER_DYNAMIC_PROGRAMS` 加入 `files`。
  - `config/packages/desktop/recipe.json`：`files` 数组新增 `artifact/files.elf` → `/bin/files`（`0755`）；本地 `revision` 保持 `1` 不变（发布渠道修订号由 `tools/pkg/auto_bump_revision.py` 自动递增）。
- **验收**：
  - `x86_64-clang` 与 `aarch64-clang` 编译链接 `files.elf` 成功；
  - `python3 tools/tests/audit_user_pie.py --machine aarch64 --allow-dynamic build/aarch64-clang/user/files.elf` 通过。

---

### Phase 4（Commit 4）：Packages 解析器、双管道子进程、模型/布局与宿主单测

- **新增文件**：
  - `user/packages/pkg_cli.{h,c}`：统一 CLI + `--ospkg-bin`（默认 `/bin/ospkg`）+ `--root`。
  - `user/packages/pkg_parse.{h,c}`：
    - `ospkg list`（`[available]` / `[installed]` / `[upgradable: <old> -> <new>]`）解析；
    - `ospkg files <name>` 9 列制表符（`file` / `symlink`）解析；
    - `ospkg verify` 全 9 种标签（`missing`、`type-mismatch`、`unreadable`、`modified`、`mode-mismatch`、`modified-config`、`missing-list`、`invalid-list`、`untrusted-list`）解析与分类统计；
    - `ospkg.h` 退出码 `0..4`（`OSPKG_OK` / `ERR_IO` / `ERR_VERIFY` / `ERR_LOCK` / `ERR_RECOVER`）语义映射。
  - `user/packages/pkg_proc.{h,c}`：
    - 双独立 `pipe()`（`stdout_fd` + `stderr_fd` 均设 `O_NONBLOCK`），子进程重定向 `STDOUT_FILENO`/`STDERR_FILENO`、恢复默认信号、关闭其余 `>= 3` 的 fd 后 `execv()`；
    - `pkg_proc_pump()` 非阻塞按行分发（`stdout` 供结构化解析 + 日志，`stderr` 仅进日志并置警告标志）；
    - **严格 EOF 排空**：子进程退出码由 `waitpid(pid, &st, WNOHANG)` 回收后，必须等到 `stdout_fd` 与 `stderr_fd` 均 EOF 才置完成态。
  - `user/packages/pkg_model.{h,c}`：纯状态机（最多 `512` 包、Filter Tab 切换、单行 ASCII 搜索输入、详情/文件清单最多 `512` 行、单并发执行锁、`64 KiB` / `512` 行环形日志缓冲、确认 Dialog、Snackbar）。
  - `user/packages/pkg_layout.{h,c}`：纯整数窗口级三形态布局与命中测试（含底部可展开 `120 dp` 日志抽屉与 Mobile 全宽切换）。
  - `hosttests/cases/test_gui6f_packages.c`：完整 `@os01-test` schema v2 头（`id: test_gui6f_packages`、`layer: host`、`subsystem: gui`、`timing: strict`、`tier: pr`、`framework: test_framework`、`link: gui6f-packages`、`scenarios: [gui.gui6f.packages_parse_and_proc]`）。
- **修改文件**：
  - `hosttests/mk/gui.mk`：新增 `user/packages/{pkg_cli,pkg_parse,pkg_proc,pkg_model,pkg_layout}.o` 显式编译规则（含 `-I$(TESTS_DIR)/user/packages -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libgui/include`），以及 `LINK_CFLAGS_gui6f-packages`、`LINK_GROUP_gui6f-packages`、`LINK_LDFLAGS_gui6f-packages`。
  - `config/test-scenarios.json`：**手动**注册场景条目 `gui.gui6f.packages_parse_and_proc`。
  - 运行 `TMPDIR=/tmp make regen-test-catalog` 同步 `config/test-catalog.json` 与 `mk/generated/test-*.mk`。
- **验收**：
  - `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog check-scenarios` 通过；
  - `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_gui6f_packages.elf` 全用例通过（覆盖全部 `list`/`files`/`verify` 格式、退出码 `0..4`、环形日志覆写、以及 mock 脚本双管道同时输出 `stdout`+`stderr` 下的 `poll()` + EOF 排空验证）。

---

### Phase 5（Commit 5）：Packages Material 3 渲染器、WM 事件循环与 `/bin/packages` 构建打包

- **新增文件**：
  - `user/packages/pkg_render.{h,c}`：纯 C11 零浮点 M3 绘制（Filter Chips、SearchBar、操作按钮、`gui_m3_progress_draw` 线性/不确定进度条、详情/文件清单面板、可滚动实时日志抽屉、确认 Dialog、Snackbar）。
  - `user/packages/pkg_main.c`：
    - `signal(SIGPIPE, SIG_IGN)`；
    - `poll()` 三源事件循环（`wm_client_get_fd` + `pkg_proc.stdout_fd` + `pkg_proc.stderr_fd`），子进程运行时 `100 ms` 定时刷新进度条动画，空闲时 `poll(..., -1)` 零 CPU 占用；
    - 启动自动异步 `ospkg list`，变更命令完成后自动刷新列表，锁冲突（退出码 `3`）或待恢复（退出码 `4`）给出针对性提示并展开日志；
    - `16 MiB` 预算校验与 `--probe` 原子写入。
  - `user/packages/app.mk`：
    ```makefile
    APP_SOURCES := pkg_main.c pkg_cli.c pkg_parse.c pkg_proc.c \
                   pkg_model.c pkg_layout.c pkg_render.c
    APP_CFLAGS  := -I.
    APP_LDLIBS  := -lgui -lwm -lgfx -lm
    ```
- **修改文件**：
  - `user/Makefile`：`USER_DYNAMIC_PROGRAMS` 加入 `packages`。
  - `config/packages/desktop/recipe.json`：`files` 数组新增 `artifact/packages.elf` → `/bin/packages`（`0755`）；本地 `revision` 保持 `1` 不变（由 `tools/pkg/auto_bump_revision.py` 管理发布修订号）。
- **验收**：
  - `x86_64-clang` 与 `aarch64-clang` 编译链接 `packages.elf` 成功；
  - `python3 tools/tests/audit_user_pie.py --machine aarch64 --allow-dynamic build/aarch64-clang/user/packages.elf` 通过。

---

### Phase 6（Commit 6）：6 场景无头 PPM 黄金回归、文档同步与全套工程门禁收口

- **新增文件**：
  - `tools/tests/gui6f_golden_runner.c`：在宿主编译链接真实 `libgfx` + `libgui` M3 控件 + `files_{layout,model,render}` + `pkg_{layout,model,parse,render}`，输出确定性 P6 PPM：
    1. `files_wide_640x440_sage_light_preview`（Files Wide 形态 + 侧边栏挂载点 + 文本预览）
    2. `files_compact_480x400_orchid_dark_dialog`（Files Compact 形态 + 新建目录输入 Dialog）
    3. `files_mobile_360x640_clay_dark_list`（Files Mobile 单栏形态 + Snackbar）
    4. `packages_wide_640x460_sage_dark_detail_log`（Packages Wide 形态 + 详情文件清单 + 展开日志抽屉）
    5. `packages_compact_480x400_slate_light_progress`（Packages Compact 形态 + 线性进度条）
    6. `packages_mobile_360x640_sage_dark_confirm`（Packages Mobile 形态 + Remove 确认 Dialog）
  - `tools/tests/test_gui6f_golden.sh`（支持默认校验与 `--update` 重建清单）。
  - `tests/golden/gui6f/manifest.sha256`。
- **修改文件**：
  - `docs/roadmap.md`、`docs/gui/gui.md`、`docs/changelog.md`：更新 `GUI-6F` 状态与验收记录。
- **全套 6 项工程门禁验收**：
  1. `python3 scripts/audit_libc_api.py --audit`
  2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4`
  3. 双架构完整用户态/库构建：`PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang`（验证 `files.elf`、`packages.elf` 及其动态库依赖）
  4. `python3 tools/tests/audit_user_pie.py --machine aarch64 --allow-dynamic build/aarch64-clang/user/files.elf build/aarch64-clang/user/packages.elf`
  5. 校验 `config/packages/desktop/recipe.json`（`revision: 1`）、`config/rootfs.mk`、`mk/components/image.mk` 产物清单同步（确认 `desktop` 包覆盖 `x86_64` 与 `aarch64` 镜像）
  6. `tools/tests/test_gui6f_golden.sh` + 复跑既有 `test_gui_gallery_golden.sh`、`test_wm_m3_golden.sh`、`test_shell_m3_golden.sh` 零回归

---

## 3. 风险点与缓解预案

| 风险 | 影响 | 缓解措施 |
|---|---|---|
| `ospkg` 锁被其他终端进程占用（退出码 `3`） | 点击安装/卸载失败 | 在 `pkg_parse` 中显式识别退出码 `3`，UI 弹出明确 Snackbar 提示并保持列表一致，不进入死锁状态 |
| `/proc/mounts` 在宿主测试与真机内容差异 | 宿主单测结果不稳定 | `files_fs_parse_mounts_stream(FILE *fp, ...)` 抽离流解析接口，宿主单测用内存/临时文件喂入确定性样例 |
| `pkg_proc` 子进程极快退出导致管道残留数据被截断 | `ospkg list` 丢尾行 | 强制「`waitpid` 回收退出码 + `stdout_fd`/`stderr_fd` 均读至 EOF」双条件满足才触发 `on_complete` |
| `files_fs` 跨分区移动中途写入失败（如磁盘满） | 误删源文件造成数据丢失 | `EXDEV` 回退严格采用「目标目录临时文件写入 → `close()` 成功 → `rename()` 落位 → `unlink(src)`」，任一步失败即清理临时文件并保留源文件 |
| 旧版沙盒 Clang <16 阻断整包镜像编译 | 影响部分全镜像回归 | 双架构先独立验证 `lib`、`files.elf`、`packages.elf`、`audit_user_pie.py --allow-dynamic` 与 `test-host` + 黄金图；若遇 `tetris.c` 等无关文件 Clang 版本限制，如实记录于 `APPLY.md` 供宿主 Clang 16+ 复跑 |
