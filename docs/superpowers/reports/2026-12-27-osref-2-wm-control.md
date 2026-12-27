# OSREF-2 ③ 工作台虚拟控制节点实施报告

- 日期：2026-12-27
- 分支：`feat/osref2-wm-control`（worktree：`.worktrees/feat-osref2-wm-control`）
- 设计：[2026-12-27-osref-2-wm-control-design.md](../specs/2026-12-27-osref-2-wm-control-design.md)
- 计划：[2026-12-27-osref-2-wm-control-plan.md](../plans/2026-12-27-osref-2-wm-control-plan.md)

## 已完成任务与提交

| 任务 | 提交 | 内容 |
| --- | --- | --- |
| Task 1 | `b6b80db9` | `kernel/include/uapi/wm_control.h`、`hosttests/cases/test_wm_control.c`、`gui.wm.control` 场景与 `install-headers` 排除私有头 |
| Task 2 | `d6dc0440` | `kernel/driver/wm_control.c` 8 槽 FIFO 有界事务队列、5s 超时、取消、TAKE 用户复制竞态保护及 `EDEADLK` |
| Task 3 | `b9547e88` | `fb_wm_bind`/`fb_wm_unbind`、显示状态失效点撤销、`gfx_ops.poll_file` 与 `GFX_WM_*` ioctl 绑定 |
| Task 4 | `45bbca12` | devfs `open_flags`、`/dev/wm/{resize,clipboard}` 发布与快照/原子 I/O、syscall `O_CLOEXEC`/`writev`/`lseek`/`F_SETFL` 约束 |
| Task 5 | `ae675e34` | `user/wm/wm_control.[ch]`、`wm_scene_resize_limits`/`wm_scene_next_serial`、`wm_server_control_resize`/`wm_server_replace_clipboard` |
| Task 6 | `5efdcba2` | `libgfx` `gfx_get_fd()`、`user/wm/wm_main.c` kqueue 控制循环与 `EV_EOF`/`EV_ERROR` 统一清理 |
| Task 7 | `ff1a8c15` | `user/wmclip/{app.mk,main.c}` 与 `config/packages/desktop/recipe.json` 打包 |
| Task 8 | `6c221c62` | `user/test_wm_control.c`（testd 专用）与 `qemutests/{wm_e2e_test,terminal_wm_e2e}.py` 用例 |

## 验证结果

### 已通过

- `make PROFILE=x86_64-clang lib`：exit 0
- `make PROFILE=x86_64-clang kernel.bin`：exit 0
- `make PROFILE=aarch64-clang kernel`：exit 0
- `make PROFILE=x86_64-clang user`：exit 0（含 `wm.elf`、`wmclip.elf`）
- `make PROFILE=aarch64-clang user`：exit 0
- 宿主测试（均 PASS）：
  - `test_wm_control`（ABI、FIFO、cancel/timeout/signal、copy race、poll/unbind）
  - `test_gfx_input`
  - `test_gfx_device`
  - `test_kqueue_poll_suite`
  - `test_vfs_devfs_suite`
  - `test_file_lifecycle_suite`
  - `test_gfx_libgfx_suite`（含 `test_gfx_borrowed_fd`）
  - `test_wm_suite`（含 `test_control_syntax`、`test_control_resize`、`test_control_clipboard`）
  - `test_wm_tcp`
- 静态门禁：
  - `make check-scenarios`：589 scenarios valid
  - `make check-test-catalog`：no drift
  - `make check-wm-proto`：exit 0
  - `git diff --check`：exit 0

### 未完成 / 环境阻塞

- `make PROFILE=x86_64-clang IMAGE_SET=desktop image`：去掉 `PACKAGES_DIR` 使用本地锁定缓存后已构建成功（`disk.img` 192 MB，exit 0）。
- `make PROFILE=x86_64-clang test-static`：除 `gui-build-audit` 依赖 `testd` 镜像 `/bin/test_gui_input` 外，其余审计项（`runtime-link-order`、`kernel-runtime-link`、`syscall-boundary`、`kernel-layout`、`kernel-canary-contract`、`header-object-audit`、`stack-frame-audit`、`driver-model-boundary`）均 PASS。
- QEMU E2E（`x86_64-clang`, `KERNEL_LOCKDEP=0`, `OS01_TESTD=1`）：
  - `SUITE=terminal-wm`：**SMP=1 与 SMP=2 全部 14/14 PASS**（含新增 `term_wm_control_stream` 与 `term_wm_control_editor`，exit 0）。
  - `SUITE=wm`：**SMP=1 13/13 PASS**（首次），**SMP=2 13/13 PASS**（复测）；新增 `wm_control_lifecycle` 与 `wm_layer_focus_and_clip`（含 `/dev/wm/resize`）在两次运行的 SMP=1/2 上全部 PASS。`wm_wallpaper_lifecycle` 偶发 `custom PPM wallpaper did not map`（与控制节点无关的既有竞态）。
- `KERNEL_LOCKDEP=1` 内核已编译链接通过；`make PROFILE=x86_64-clang KERNEL_LOCKDEP=1 test-qemu SUITE=terminal-wm` 命中既有 `mk/components/image.mk:363` `testd` 循环依赖/空 manifest 问题。
- `aarch64-clang` `test-aarch64-wm` / `test-aarch64-terminal-wm` 待后续在 `image.mk` 变体修复后补齐。`docs/roadmap.md` 与 `docs/changelog.md` 留待矩阵全绿后更新。
