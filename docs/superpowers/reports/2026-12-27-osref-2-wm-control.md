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

- `make PROFILE=x86_64-clang IMAGE_SET=desktop image` 在构建 `curl` 包时失败：
  ```
  materialize: ERROR: recipe builder failed for curl:
  build: ERROR: missing target dependency 'mbedtls-dev' (package=mbedtls, digest=675256c57c335b9dd0c62f5717a5bfa1a5e27550420b34a84a6395c4b3d300b0)
  ```
  原因：新增 `kernel/include/uapi/wm_control.h` 与 `libgfx/gfx.h` 的 `gfx_get_fd()` 更新了 `sdk.tar` 摘要，而本地 `os01-packages` 工作区（`dirty: true`）下的 `mbedtls-dev` 仍为旧摘要缓存。
- 因此尚未执行双架构 QEMU `wm` / `terminal-wm`（`KERNEL_LOCKDEP=0/1`）矩阵；`docs/roadmap.md` 与 `docs/changelog.md` 按计划要求待 QEMU 矩阵全部通过后再更新。
