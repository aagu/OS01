# GUI-7B 设计规格：`libui.so` 声明式 UI 内核、纯整数 Flexbox 布局与脏区 Diff

- **状态**：Approved
- **日期**：2026-12-30
- **基线提交**：`64dc8db`（`master`）
- **关联路线图**：`docs/roadmap.md` → `GUI-7`（M2：`GUI-7B`）

---

## 1. 背景与目标

`GUI-7A` 已锁定 OS01 用户态图形栈四库边界，交付零依赖 MD3 Design Token 单一真源 `libui_theme.a`（`<ui/theme.h>`）与 `WM_CAP_THEME`/`WM_EVT_THEME_CHANGED` 主题广播闭环；`libinput` 也已完成独立静态库拆分。

`GUI-7B` 作为 `GUI-7` 的核心里程碑（M2），在同一 `libui/` 组件目录下构建动态共享库 **`libui.so`**（及其静态归档 **`libui.a`**），提供纯 C11、零浮点、事件驱动的声明式 UI 内核，为 `GUI-7C`（MD3 黄金控件集 + `/bin/ui_gallery`）与 `GUI-7D`（原生应用迁移）奠定确定性底座。

### 1.1 GUI-7B 核心目标

1. **帧级 Arena 节点分配器**：每帧 O(1) 线性 bump 分配节点、NUL 终止文本切片、文本折行结果与绘制命令，帧首 O(1) 复位，**零每帧 `malloc`/`free` 碎片**，溢出时置位 `arena_oom` 平稳降级。
2. **C11 作用域宏声明式 DSL**：提供 `UI_ROW`、`UI_COLUMN`、`UI_BOX`、`UI_STACK`、`UI_SCROLL`、`UI_ID_SCOPE`、`UI_ID_INDEX` 等 C11 作用域宏与基础叶节点原语（`ui_spacer`、`ui_rect`、`ui_text`、`ui_icon`），以及 **`UI_CUSTOM_CANVAS`** 自定义画布逃生舱。
3. **纯整数 Flexbox 布局引擎**：支持 `Fixed` / `Fit` / `Grow` / `Percent`（基点精度）与 `min`/`max` 约束、`justify`/`align`、`padding`/`gap`、可选 `wrap` 多行折行、基于 `gfx_font`（及可注入测量回调）的 UTF-8/CJK 文本折行度量，以及与 `user/wm` 完全一致的三形态响应式断点（Desktop / Compact / Mobile）。
4. **ID 索引持久化交互状态池**：基于 64 位 FNV-1a 层级作用域哈希的固定容量开放寻址状态表，持久化 `hovered`、`active`（指针捕获）、`focused`、`clicked`、`scroll_x`/`scroll_y`、`inner_w`/`inner_h` 与裁剪命中区，支持逆绘制序命中测试、`Tab`/`Shift+Tab` 焦点环、陈旧条目自动 GC 与原地零堆分配 tombstone 压缩。
5. **Command List 脏矩形 Diff 与裁剪光栅化**：每帧将布局树展平为绘制命令列表，逐命令计算内容哈希并与上一帧快照 Diff，输出最多 `16` 个合并后的最小 `dirty_rect`（静止帧输出 `0` 脏区实现零重绘），渲染时严格按 `dirty_rect ∩ cmd_clip`（含圆角裁剪安全边界）裁剪绘制。
6. **WM 事件桥接与 Offscreen 测试后端**：提供基于 `poll()` 的事件驱动 `ui_wm_app_t` 桥接（零 60fps 空转、自动订阅 `WM_EVT_THEME_CHANGED`、双缓冲前后帧脏区并集保证缓冲一致性、严守 16 MiB 表面内存预算、**零 `/dev/fb` 直绘**），以及完全无 WM 依赖的 Offscreen 后端供宿主单测与黄金 PPM 回归。

### 1.2 明确非目标（Out of Scope）

- 不在 GUI-7B 实现具体 MD3 业务控件（`Button`/`Switch`/`Checkbox`/`Radio`/`Slider`/`Chip`/`TextField`/`NavigationRail`/`UI_VIRTUAL_LIST`/`Dialog`/`Popover` 与 `/bin/ui_gallery`，属 `GUI-7C`）。
- 不在 GUI-7B 迁移现有应用（`settings`/`monitor`/`files`/`packages`/`wm_shell`，属 `GUI-7D`）。
- 不修改 `libgui`（冻结中）、`libwm` 线级协议或 `libgfx` 既有光栅化算法，既有 5 套 23 场景黄金 PPM 零漂移。
- 不引入脚本引擎、GC 运行时、浮点运算、SIMD 指令或 `/dev/fb` 直绘路径。

---

## 2. 库边界、目录结构与构建集成

### 2.1 `DT_NEEDED` 与二进制边界（硬性约束）

| 产物 | 安装路径 | `DT_NEEDED` / 依赖 | 约束 |
| :--- | :--- | :--- | :--- |
| **`libui_theme.a`** | `sysroot/usr/lib/libui_theme.a` | 零外部依赖（纯 `<stdint.h>`/`<string.h>`） | GUI-7A 保持 ABI 不变 |
| **`libui.a`** | `sysroot/usr/lib/libui.a` | 编译期依赖 `libui_theme` + `libgfx` + `libwm` + `libc` | 注册 `test-archive-audit` |
| **`libui.so`** | `sysroot/usr/lib/libui.so` & rootfs `/lib/libui.so` | **严格仅含** `/lib/libwm.so`、`/lib/libgfx.so`、`/lib/libc.so` | SONAME `/lib/libui.so`；**零 `libgui.so`、零 `libinput.a`、零 `libm.so` 直接依赖**；零浮点指令 |

> **关键依赖顺序与增量构建真源**：`mk/components/sysroot.mk` 中 `$(STAMPS_DIR)/libui-install.stamp` 依赖更新为 `$(STAMPS_DIR)/libc-install.stamp $(STAMPS_DIR)/libgfx-install.stamp $(STAMPS_DIR)/libwm-install.stamp`，并且其 `in_key` 参照 `gui-install.stamp` 纳入 `libgfx-install.stamp.receipt`、`libwm-install.stamp.receipt`、`$(COMPILER_LAUNCHER)` 与 `$(RUNTIME_CFLAGS_user)`，确保上游 `libgfx`/`libwm` 变更必触发 `libui` 重编。`SYSROOT_STAGES` 中 `libui` 已排在 `libgfx` 与 `libwm` 之后、`gui` 之前，严格无环。

### 2.2 目录与头文件布局

```text
libui/
├── Makefile
├── include/
│   └── ui/
│       ├── theme.h          # GUI-7A MD3 Design Token SSOT（不变）
│       ├── layout.h         # 尺寸/方向/对齐/间距/样式/三形态断点/文本样式
│       ├── state.h          # 64 位 ID 哈希、输入事件、交互状态查询
│       ├── canvas.h         # UI_CUSTOM_CANVAS 自定义画布逃生舱契约
│       ├── wm_bridge.h      # 事件驱动 WM 桥接（poll + 双缓冲脏区 + 主题同步）
│       └── ui.h             # 顶层总控头：ui_ctx_t、帧生命周期、DSL 作用域宏、渲染与脏区查询
├── internal/                # 私有头，严禁安装至 sysroot
│   └── ui_internal.h        # Arena/Node/StatePool/CommandList/Diff 内部数据结构
└── src/
    ├── ui_theme.c           # GUI-7A（不变，同时编入 libui_theme.a 与 libui.{a,so}）
    ├── ui_arena.c           # 帧级 Arena 分配器
    ├── ui_state.c           # 64 位 ID 哈希、作用域栈、持久化状态池、命中测试与输入分发
    ├── ui_layout.c          # 纯整数 3-Pass Flexbox 布局与 UTF-8/CJK 文本折行
    ├── ui_render.c          # 命令列表生成、哈希 Diff、脏矩形合并与裁剪光栅化
    ├── ui_core.c            # ui_ctx_t 生命周期、声明式构建 API 与统计查询
    └── ui_wm_bridge.c       # libwm 客户端事件循环与双缓冲呈现桥接
```

### 2.3 构建与镜像打包接入点（双架构同步）

1. `libui/Makefile`：参照 `libwm/Makefile` 与 `libgui/Makefile`：
   - 增补头文件路径：`-I$(LIBUI_DIR)/internal -I$(STAGING_DIR)/libgfx/usr/include -I$(STAGING_DIR)/libwm/usr/include -I$(STAGING_DIR)/kernel-headers/usr/include`；
   - 静态库 `libui.a` 使用标准 `CFLAGS`（`-fPIE`），共享库 `libui.so` 单独编译 `*.pic.o`（`PIC_CFLAGS := $(subst -fPIE,-fPIC,$(CFLAGS))`）；
   - `$(TARGET_LD)` 显式传递架构模拟标志 `-m $(LIBUI_SO_LD_EMUL)`（`aarch64-none-elf` → `aarch64elf`，`x86_64-unknown-none` → `elf_x86_64`）及 `-shared -Bsymbolic --hash-style=sysv -z now -z norelro -z max-page-size=4096 --pack-dyn-relocs=none -z defs -soname /lib/libui.so`，仅链接 `$(STAGING_DIR)/libwm/usr/lib/libwm.so`、`$(STAGING_DIR)/libgfx/usr/lib/libgfx.so`、`$(STAGING_DIR)/libc/usr/lib/libc.so`；
   - 产出 `.libui_objlist.stamp`，安装全部 6 个公共头与 3 个库产物（`libui_theme.a`、`libui.a`、`libui.so`）；`internal/` 不安装。
2. `mk/components/sysroot.mk`：`$(STAMPS_DIR)/libui-install.stamp` 增加 `libgfx-install.stamp` 与 `libwm-install.stamp` 依赖，并同步更新 `in_key` 纳入二者的 `.receipt`、`$(COMPILER_LAUNCHER)` 与 `$(RUNTIME_CFLAGS_user)`。
3. `user/Makefile`：`INTERP_RUNTIME_ELF` 加入 `ui`；`USER_SHARED_LIBS` 更新为 `m gfx wm ui gui`。
4. `mk/components/user.mk`：`USER_INTERP_RUNTIME` 加入 `libui.so`。
5. `config/rootfs.mk`：`ROOTFS_INTERP_FILES` 加入 `/lib/libui.so=$(USER_ARTIFACT_DIR)/libui.so:0755`。
6. `config/packages/libgui/recipe.json`：加入 `/lib/libui.so` 并递增 `revision`（3 → 4），保持 `check-image-budget` 通过。
7. `mk/components/test-static.mk`：`test-archive-audit` 新增 `$(LIBUI_BUILD_DIR)/lib/libui.a` 与 `$(STAGING_DIR)/libui/usr/lib/libui.a` 校验。
8. `tools/tests/test_user_build.py`：fixture 循环补齐 `'libui.so'`。

---

## 3. 核心子系统详细设计

### 3.1 帧级 Arena 分配器（`ui_arena.c`）

- `ui_ctx_create(const ui_config_t *cfg)` 一次性分配连续堆块（默认 `UI_DEFAULT_ARENA_BYTES = 256 KiB`，可配置并钳位至 `[16 KiB, 4 MiB]`）。
- `ui_arena_alloc(arena, size, align)`：
  - `align` 强制 2 的幂且至少 `8`；
  - 执行无符号溢出检查（`aligned < arena->used` 或 `size > arena->cap - aligned` 时立即返回 `NULL` 并置位 `arena->oom = true`）；
  - 提供 `ui_arena_alloc_zero()` 与 `ui_arena_strndup()`（总是写入结尾 `'\0'`，保证传入 `libgfx` 的每条字符串均 NUL 终止）。
- `ui_begin_frame(ctx)` 调用 `ui_arena_reset(&ctx->arena)`，仅重置 `used = 0; oom = false;`（O(1)，**零每帧 `malloc`/`free`**）。
- 溢出退化契约：Arena 耗尽后，后续所有节点/字符串/命令创建安全返回空操作，不解引用 `NULL`，`ui_end_frame()` 仍能安全完成并返回 `-1`（`ctx->arena_oom == true`）。

### 3.2 C11 作用域宏声明式 DSL（`ui.h`）

```c
/* 内部辅助宏：优先使用 __COUNTER__ 防止同行或包装宏内嵌套重名，回退 __LINE__ */
#define UI__CAT2(a, b) a##b
#define UI__CAT(a, b)  UI__CAT2(a, b)
#ifdef __COUNTER__
#define UI__UNIQ(prefix) UI__CAT(prefix, __COUNTER__)
#else
#define UI__UNIQ(prefix) UI__CAT(prefix, __LINE__)
#endif

#define UI__BOX_IMPL(var, ctx, id_str, style_val) \
    for (int var = (ui_begin_box((ctx), (id_str), (style_val)), 1); \
         var; \
         ui_end_box((ctx)), var = 0)

#define UI_BOX(ctx, id_str, style_val)    UI__BOX_IMPL(UI__UNIQ(_ui_b_), (ctx), (id_str), (style_val))
#define UI_ROW(ctx, id_str, style_val)    UI_BOX((ctx), (id_str), ui_style_with_dir((style_val), UI_DIR_ROW))
#define UI_COLUMN(ctx, id_str, style_val) UI_BOX((ctx), (id_str), ui_style_with_dir((style_val), UI_DIR_COLUMN))
#define UI_STACK(ctx, id_str, style_val)  UI_BOX((ctx), (id_str), ui_style_with_dir((style_val), UI_DIR_STACK))
#define UI_SCROLL(ctx, id_str, style_val) UI_BOX((ctx), (id_str), ui_style_as_scroll((style_val)))

#define UI__SCOPE_IMPL(var, ctx, scope_str) \
    for (int var = (ui_push_id_str((ctx), (scope_str)), 1); \
         var; \
         ui_pop_id((ctx)), var = 0)
#define UI_ID_SCOPE(ctx, scope_str) UI__SCOPE_IMPL(UI__UNIQ(_ui_s_), (ctx), (scope_str))

#define UI__INDEX_IMPL(var, ctx, idx_u64) \
    for (int var = (ui_push_id_u64((ctx), (uint64_t)(idx_u64)), 1); \
         var; \
         ui_pop_id((ctx)), var = 0)
#define UI_ID_INDEX(ctx, idx_u64) UI__INDEX_IMPL(UI__UNIQ(_ui_i_), (ctx), (idx_u64))
```

- **叶节点原语**：
  - `void ui_spacer(ui_ctx_t *ctx, int32_t grow_weight);`
  - `ui_interact_t ui_rect(ui_ctx_t *ctx, const char *id, ui_style_t style);`
  - `ui_interact_t ui_text(ui_ctx_t *ctx, const char *id, const char *utf8, ui_text_style_t tstyle);`
  - `ui_interact_t ui_icon(ui_ctx_t *ctx, const char *id, gfx_icon_id_t icon_id, int32_t size_dp, uint32_t tint_argb);`
  - `ui_interact_t ui_custom_canvas(ui_ctx_t *ctx, const char *id, ui_style_t style, ui_canvas_draw_fn draw_cb, void *user_data, uint64_t content_version);`（及大写别名 `UI_CUSTOM_CANVAS(...)`）。
- **异常退出契约**：
  - 严禁在 `UI_ROW`/`UI_COLUMN`/`UI_BOX`/`UI_ID_SCOPE` 块内使用 `break` 或 `return`（`break` 会跳过 `ui_end_box()`/`ui_pop_id()`，导致当帧后续节点的父容器挂接与 ID 作用域栈整体错位）；若需提前结束当前块体，请使用 `continue`（会正常执行 `for` 的收尾表达式 `ui_end_box()`/`ui_pop_id()` 后退出）。
  - 若调用方误用 `break`/`return` 导致帧末容器栈或 ID 栈未平衡，`ui_end_frame()` 负责安全弹栈兜底并置位 `ctx->stack_unbalanced = true`，避免崩溃或悬挂栈指针。

### 3.3 纯整数 3-Pass Flexbox 布局引擎（`ui_layout.c`）

#### 3.3.1 类型与单位

- **纯整数无浮点**：所有设计尺寸以 `int32_t dp` 表达，布局前统一通过 `ui_dp_to_px(dp, ctx->scale_pct)` 换算为物理像素；所有累加、乘法（如 `gap * (n - 1)`、`sum(fit_w)`、`sum(base_w)`、`rem`、`total_weight`）均在 `int64_t` 中计算并饱和截断至 `[0, INT32_MAX]`，杜绝 32 位整数溢出。
- **尺寸模式 `ui_size_t`**：
  - `UI_SIZE_FIT()`：自适应内容尺寸；
  - `UI_SIZE_FIXED(dp)`：固定逻辑 dp；
  - `UI_SIZE_GROW(weight)`：按整数权重（`<=0` 视为 `1`）分配主轴剩余空间；
  - `UI_SIZE_PERCENT(pct)` / `UI_SIZE_BPS(bps)`：父容器内容区百分比，内部以 `int32_t bps`（`0..10000`，`100% = 10000`）存储，像素值 `(int32_t)(((int64_t)avail * bps + 5000) / 10000)`。当 `UI_SIZE_PERCENT` 位于 `UI_SIZE_FIT` 父容器内时，自底向上度量阶段贡献 `min_w`/`min_h`（无下界时为 `0`），自顶向下解析阶段按父容器已解析的 `inner_w`/`inner_h` 结算。
- **约束与对齐**：
  - `min_w_dp` / `max_w_dp` / `min_h_dp` / `max_h_dp`（`0` 表示无约束；换算为 px 后若 `max > 0 && min > max` 则 `max = min`）。
  - `ui_edges_t padding`（`top, right, bottom, left` dp），`int32_t gap_dp`，`int32_t cross_gap_dp`，`bool wrap`。
  - `ui_justify_t`：`START`, `CENTER`, `END`, `SPACE_BETWEEN`, `SPACE_AROUND`, `SPACE_EVENLY`。
  - `ui_align_t`：`START`, `CENTER`, `END`, `STRETCH`。
- **三形态响应式断点**（与 `user/wm/wm_scene.c:109-120` 逐像素等价）：
  - `UI_FORM_DESKTOP = 0`（`logical_w >= 1024 dp`）
  - `UI_FORM_COMPACT = 1`（`600 <= logical_w < 1024 dp`）
  - `UI_FORM_MOBILE  = 2`（`logical_w < 600 dp`）
  - `logical_w = (int32_t)(((int64_t)viewport_w * 100) / ui_clamp_scale_pct(scale_pct))`。

#### 3.3.2 三阶段确定性布局算法

1. **Pass 1：自底向上度量固有宽度（`measure_x`）**：
   - 叶节点：
     - `UI_NODE_TEXT`：调用码点/文本度量接口（默认经 `gfx_utf8_decode()` + `gfx_font_get_glyph()` 累加字形 `advance`，或使用 `ui_config_t.text_measure` 注入的无字体文件测试桩）获取单行无折行宽度 `intrinsic_w`；
     - `UI_NODE_ICON`：`intrinsic_w = ui_dp_to_px(icon_size_dp, scale_pct)`；
     - `UI_NODE_RECT` / `UI_NODE_CANVAS`：`intrinsic_w = 0`（由 `Fixed`/`min_w` 决定）。
   - 容器节点（所有求和采用 `int64_t` 饱和运算）：
     - `UI_DIR_ROW`（非 wrap）：`intrinsic_w = sum(child.fit_w) + gap * (n - 1) + pad_l + pad_r`；
     - `UI_DIR_ROW`（wrap）：`intrinsic_w = max(child.fit_w) + pad_l + pad_r`（最小不折行下界）；
     - `UI_DIR_COLUMN` / `UI_DIR_STACK`：`intrinsic_w = max(child.fit_w) + pad_l + pad_r`。
   - 应用 `Fixed` 与 `[min_w, max_w]` 钳位得到 `node->fit_w`（`UI_SIZE_PERCENT` 节点贡献 `min_w`）。

2. **Pass 2：自顶向下解析最终宽度（`resolve_x`）**：
   - 根节点 `rect.w = viewport_w`。
   - 容器内部可用宽 `inner_w = max(0, node->rect.w - pad_l - pad_r)`：
     - `UI_DIR_ROW`（非 wrap）：
       1. 先为非 `Grow` 子节点计算基础宽（`Fixed` / `Percent(inner_w)` / `Fit`），应用 `[min_w, max_w]`；对 `UI_NODE_TEXT`（非滚动父容器）基础宽同时受 `inner_w` 上限约束，避免撑破父宽导致无法折行；
       2. 计算剩余空间 `rem = (int64_t)inner_w - sum(base_w) - (int64_t)gap * (n - 1)`；
       3. 若存在 `Grow` 子节点且 `rem > 0`：采用**迭代冻结算法**（最多 `child_count` 轮）：按整数权重分配 `rem`，触碰 `min_w` 或 `max_w` 的子节点冻结并扣除占用，剩余未冻结节点重新分配；最终余数 `r = rem_left % total_weight` 按顺序向前 `r` 个未冻结 `Grow` 子节点各加 `+1 px`（严格保证总和精确且无 1px 缝隙）。
       4. 若 `rem < 0`（溢出且非横向滚动容器）：按确定性整数收缩算法缩小 `deficit = -rem`：每轮对所有未冻结子节点计算可收缩量 `shrinkable_i = max(0, w_i - min_w_i)`，`total_shrink = sum(shrinkable_i)`；若 `total_shrink == 0` 停止；否则按 `cut_i = (deficit * shrinkable_i) / total_shrink` 扣除（触碰 `min_w_i` 则冻结并重算），最终余数 `r = deficit_left % active_shrinkable_count` 按顺序向前 `r` 个仍有余量的节点各减 `1 px`，确保不出现负宽且跨架构完全一致。
     - `UI_DIR_ROW`（`wrap == true`）：按顺序将子节点贪心分入若干行（行内已有元素且 `line_w + gap + child_base_w > inner_w` 时开启新行），将各行范围 `ui_wrap_line_t { uint32_t first_idx; uint32_t count; int32_t line_h; }` 存入帧 Arena 并挂载于容器节点；每行内独立对 `Grow` 子节点按上述迭代冻结算法分配行内剩余宽度。
     - `UI_DIR_COLUMN` / `UI_DIR_STACK`：子节点宽按 `Fixed` / `Percent(inner_w)` / `Fit` / `Grow` 或 `UI_ALIGN_STRETCH`（撑满 `inner_w`）解析并钳位；非横向滚动容器下的 `UI_NODE_TEXT`（`Fit` 模式）钳位至 `<= inner_w` 以触发 Pass 3 折行。

3. **Pass 3：文本折行 + 自底向上度量高度（`measure_y`）+ 自顶向下解析高度与坐标（`resolve_y` & `position`）**：
   - **UTF-8 / CJK 文本折行（O(N) 码点推进 + Arena NUL 终止副本）**：
     - 对每个 `UI_NODE_TEXT`，基于已确定的可用宽 `avail_w = max(0, node->rect.w - pad_l - pad_r)` 逐码点推进贪心折行（使用 `gfx_utf8_decode()` + 单码点宽度查询，避免对增长前缀反复整串测量导致 O(N²)）：
       - 显式 `\n` 强制换行；
       - ASCII 空白符作为词边界，超宽单词按 UTF-8 码点硬断行；
       - CJK 统一表意文字及全角标点（`cp >= 0x2E80`）允许任意字间断行；
       - 若指定 `max_lines > 0` 且超出行数，末行末尾截断并附加 `"..."`（若宽度足以容纳省略号）；
       - **ABI 契约**：由于 `libgfx/gfx_font.h:88-98` 的 `gfx_font_draw_text(..., const char *utf8, ...)` 要求**NUL 终止字符串**，每行文本通过 `ui_arena_strndup()` 在帧 Arena 中分配独立 NUL 终止副本，存入 `ui_text_line_t { const char *text; uint32_t len; int32_t width_px; }`（其中 `text[len] == '\0'` 恒成立）。
     - 文本固有高度 `intrinsic_h = line_count * line_height_px`（至少 1 行）。
   - **高度度量与解析**：与 Pass 1/2 对称（`UI_DIR_COLUMN` 沿主轴做 `Grow` 迭代冻结与负余量确定性收缩；`UI_DIR_ROW` 非 wrap 沿交叉轴按 `STRETCH` 或 `fit_h` 解析；`UI_DIR_ROW` `wrap == true` 复用 Pass 2 存储的 `ui_wrap_line_t[]` 逐行计算 `line_h = max(child.fit_h)` 并累加 `sum(line_h) + cross_gap * (line_count - 1)`，避免 Pass 2 与 Pass 3 分行结果漂移）。
   - **滚动容器内容尺寸回写**：对 `UI_SCROLL` 节点，记录真实子内容宽高 `(content_w, content_h)` 与内部可视区 `(inner_w, inner_h)` 到持久化状态池，并将 `scroll_x`/`scroll_y` 钳位至 `[0, max(0, content - inner)]`。
   - **坐标定位**：自顶向下写入屏幕绝对坐标 `(rect.x, rect.y)`，应用 `padding`、`gap`、`justify`（6 种对齐含整数余数分配）、`align` 与父滚动偏移 `(-scroll_x, -scroll_y)`，同时计算并保存节点裁剪区 `clip_rect = parent_clip ∩ (node_clips ? node->rect : viewport)`。

### 3.4 ID 索引持久化交互状态池（`ui_state.c`）

- **64 位 FNV-1a 层级哈希**：
  - 根种子 `FNV_OFFSET = 14695981039346656037ULL`，素数 `1099511628211ULL`；
  - 作用域栈（深度上限 `UI_MAX_ID_DEPTH = 32`）允许 `UI_ID_SCOPE` / `UI_ID_INDEX` 组合唯一 ID；`id_str == NULL` 或 `""` 表示匿名非交互节点（`ui_id_t == 0`）。
- **固定容量开放寻址哈希表（防 Tombstone 耗尽）**：
  - `ui_ctx_create()` 一次性分配 `state_cap`（默认 `512`，强制向上取 2 的幂，上限 `8192`），每槽位标记 `EMPTY / OCCUPIED / TOMBSTONE`，零每帧 `malloc`。
  - 所有查找与插入的线性探测循环严格受 `for (uint32_t i = 0; i < cap; i++)` 上界保护，绝不死循环；插入时优先复用首个途经的 `TOMBSTONE` 槽位。
  - 当 `tombstone_count > cap / 4`（在 `ui_end_frame()` GC 阶段检查）时，执行**原地零堆分配 rehash / tombstone 压缩**（使用 `ui_ctx_create()` 预分配或帧 Arena 临时缓冲重建探测链，将全部 `TOMBSTONE` 归零为 `EMPTY`），保证长时运行下 O(1) 查找不退化。
  - 槽位内容：
    ```c
    typedef struct ui_state_entry {
        ui_id_t   id;
        uint64_t  last_seen_frame;
        ui_rect_t last_rect;
        ui_rect_t last_hit_rect; /* 与祖先裁剪区交集后的可命中矩形 */
        int32_t   inner_w;       /* 滚动容器可视内容宽，供帧间滚轮钳位 */
        int32_t   inner_h;       /* 滚动容器可视内容高，供帧间滚轮钳位 */
        int32_t   scroll_x;
        int32_t   scroll_y;
        int32_t   content_w;
        int32_t   content_h;
        uint32_t  flags;         /* INTERACTIVE | FOCUSABLE | SCROLLABLE | DISABLED */
        uint32_t  paint_order;   /* 上一帧绘制序，越大越靠前（顶层） */
        uint32_t  focus_order;   /* 上一帧树序，用于 Tab/Shift+Tab */
        uint64_t  custom_u64;    /* 供 GUI-7C 控件挂载轻量持久化状态 */
    } ui_state_entry_t;
    ```
- **输入事件处理与交互语义**：
  - **命中测试**：指针移动/按下/滚轮时，扫描上一帧可见槽位，按 `paint_order` 降序选取包含 `(px, py)` 的最顶层 `INTERACTIVE`（非 `DISABLED`）节点作为 `hovered_id`；滚轮选取最顶层 `SCROLLABLE` 祖先并累加 `scroll_y -= wheel * ui_dp_to_px(40, scale_pct)`，使用槽位持久化的 `(content_h, inner_h)` 立即钳位至 `[0, max(0, content_h - inner_h)]`。
  - **指针捕获、点击与失焦清理**：左键按下时若 `hovered_id != 0`，置 `active_id = hovered_id`；若该节点 `FOCUSABLE`，同步更新 `focused_id = hovered_id`。左键抬起时若 `active_id != 0 && active_id == hovered_id`，记录 `clicked_id = active_id`（仅在下一帧生效一次，帧末清除），随后清空 `active_id`。收到窗口失焦事件（`UI_INPUT_FOCUS` 且 `focused == false`）时，**立即清空 `active_id = 0`、`hovered_id = 0` 与待消费 `clicked_id = 0`**，防止按键在窗外释放导致指针捕获卡死。
  - **键盘焦点环**：收到 `Tab`（或 `Shift+Tab`）按下事件时，按 `focus_order` 循环切换 `focused_id` 至下一个（或上一个）非禁用 `FOCUSABLE` 节点；当 `focused_id == 0` 时，`Tab` 选中最小 `focus_order`（首个）可聚焦节点，`Shift+Tab` 选中最大 `focus_order`（末个）可聚焦节点。收到 `Enter`/`Space` 按下且 `focused_id != 0` 时触发 `clicked_id = focused_id`。
  - **自动 GC**：`ui_end_frame()` 扫描状态池，对 `frame_index - last_seen_frame >= 2` 的陈旧条目置为 `TOMBSTONE`；若被回收条目恰为 `hovered_id`/`active_id`/`focused_id`，同步清零。

### 3.5 Command List、脏矩形 Diff 与裁剪渲染（`ui_render.c`）

#### 3.5.1 命令类型与阴影包围盒

每帧布局结束后，DFS 遍历节点树生成扁平 `ui_cmd_t` 数组（存于帧 Arena）：
- `UI_CMD_CLIP_PUSH`（矩形或圆角裁剪区）/ `UI_CMD_CLIP_POP`
- `UI_CMD_SHADOW`（`gfx_m3_draw_shadow`）：参照 `libgfx/gfx_m3_shadow.c:34-37`（`SHADOW_L1_SPREAD = 6, SHADOW_L1_DY = 2`；`SHADOW_L2_SPREAD = 14, SHADOW_L2_DY = 6`，像素为单位而非 dp 缩放），命令包围盒 `bounds` 在像素域精确外扩：Level 1 外扩 `left/right/top = 6 px, bottom = 8 px`，Level 2+ 外扩 `left/right/top = 14 px, bottom = 20 px`（取与 `ui_dp_to_px` 较大值以兼容未来按缩放扩展），确保脏区 Diff 与裁剪绝不裁切或残留阴影残影。
- `UI_CMD_FILL_RECT` / `UI_CMD_FILL_RRECT` / `UI_CMD_STROKE_RRECT`
- `UI_CMD_STATE_LAYER`（根据 `hovered`/`focused`/`active` 自动叠加 MD3 静态 State Layer：`UI_STATE_ALPHA_HOVER` / `FOCUS` / `PRESSED`）
- `UI_CMD_TEXT`（逐行发射 NUL 终止 `ui_text_line_t.text`，避免整段重复绘制）
- `UI_CMD_ICON`（`gfx_draw_icon`）
- `UI_CMD_CUSTOM_CANVAS`（携带 `draw_cb`、`user_data`、`content_version`、`interact` 快照）

#### 3.5.2 逐命令哈希与最小脏矩形 Diff

- 每条绘制命令计算 64 位 FNV-1a 内容哈希 `cmd_hash`，覆盖：opcode、绝对矩形、生效裁剪区、颜色/圆角/描边/阴影层级、文本字节或图标 ID；对于 `UI_CMD_CUSTOM_CANVAS`：若 `content_version == 0` 则视为每帧动态脏（强制加入脏区），若 `content_version != 0` 则将 `content_version` 与 `interact` 摘要混入 `cmd_hash`，静止画布可参与零重绘！
- `ui_ctx_t` 持有固定容量上一帧命令快照 `prev_snaps[]`（默认 `2048` 条，一次性分配）：`{ uint64_t hash; ui_rect_t bounds; }`。
- **Diff 规则**：
  1. 若 `force_full_repaint`（首帧、视口 resize、主题/缩放/形态变更、命令数超出快照容量或 `arena_oom`）：直接输出单矩形 `[0, 0, viewport_w, viewport_h]`。
  2. 否则逐条比对 `i = 0 .. max(curr_count, prev_count) - 1`：
     - 索引重合且 `curr[i].hash == prev[i].hash && rect_eq(curr[i].bounds, prev[i].bounds)` 且非强制动态画布 → 跳过；
     - 否则将 `prev[i].bounds`（若存在）与 `curr[i].bounds`（若存在）分别加入脏矩形累加器。
  3. **脏矩形合并（`UI_MAX_DIRTY_RECTS = 16`）**：
     - 裁剪至 `[0, viewport_w) × [0, viewport_h)` 并丢弃空矩形；
     - 若新矩形与已有脏区相交或紧邻（膨胀 1px 相交），直接合并为包围盒；
     - 若数量超过 `16`，选择合并后面积增量最小的一对矩形合并，循环至 `<= 16`。
  4. 无任何变更时 `dirty_count == 0`（**零重绘静止帧**）。

#### 3.5.3 裁剪光栅化与圆角裁剪安全边界（`ui_render`）

- `ui_render(ui_ctx_t *ctx, gfx_surface_t *surface)` 与 `ui_render_rects(ui_ctx_t *ctx, gfx_surface_t *surface, const ui_rect_t *rects, uint32_t rect_count)`：
  - 对每个脏矩形 `dr`，遍历命令列表，维护裁剪栈（支持祖先圆角裁剪继承）：
  - **裁剪栈不变量**：`UI_CMD_CLIP_PUSH` 与 `UI_CMD_CLIP_POP` **永远不能被 `bounds ∩ dr` 剔除跳过**，确保裁剪栈在任何脏区下严格对称。
  - 对绘制命令：若 `cmd.bounds` 与 `dr` 不相交则直接跳过；
  - 相交时设置 `surface` 裁剪区（因 `gfx_surface_t` 仅含单一 `gfx_clip_t { x, y, w, h, radius_px }`）：
    - 若 `active_clip.radius_px == 0`：直接调用 `gfx_set_clip_rect(s, dr ∩ active_clip)`；
    - 若 `active_clip.radius_px > 0`：检测 `dr` 是否与 `active_clip` 四个 `r × r` 角域相交：
      - 若**不与任何角域相交**（`dr` 位于圆角矩形内部安全区）：调用 `gfx_set_clip_rect(s, dr ∩ active_clip)`（避免误圆化 `dr` 内部角）；
      - 若**与任一角域相交**：在 `dr` 触发光栅化前将圆角裁剪区以 `gfx_set_rounded_clip(s, active_clip.x, active_clip.y, active_clip.w, active_clip.h, active_clip.radius_px)` 精确应用（若命令在 `dr` 外仍有溢出，通过把 `dr` 扩展覆盖该圆角裁剪命令或在交集角域保留 `active_clip` 确保圆角像素 100% 精确，绝不误圆化 `dr` 内角也不丢失外角圆弧）。
  - 调用对应 `libgfx` 原语或回调 `UI_CUSTOM_CANVAS` 的 `draw_cb(surface, node_rect, interact, user_data)`，每条命令结束后复位 `gfx_clear_clip(surface)`。

### 3.6 WM 事件桥接与双缓冲脏区一致性（`ui_wm_bridge.c`）

- `ui_wm_app_create(const ui_wm_app_config_t *cfg)`：
  - 校验双缓冲内存预算：`width * height * 4 * 2 <= UI_SURFACE_BUDGET_BYTES`（`16 MiB`），超限拒绝并返回 `NULL`（`errno = ENOMEM`）；
  - 注册 `wm_callbacks_t`（`on_configure`, `on_pointer`, `on_key`, `on_focus`, `on_close`, `on_theme_changed`, `on_output_scale`, `on_disconnect`），调用 `wm_connect()` 与 `wm_surface_create()`；
  - **绝不打开 `/dev/fb` 或 `/dev/gfx0`**。
- `ui_wm_app_run(ui_wm_app_t *app, ui_build_fn build_cb, void *user_data)`：
  - 基于 `poll()` 阻塞等待 `wm_client_get_fd()`（支持可选外部用户 fd 与一次性超时），**零 60fps 空转**；
  - 收到事件后驱动 `ui_begin_frame` → `build_cb` → `ui_end_frame`；
  - **双缓冲脏区一致性不变量**：
    - WM 表面采用双缓冲槽位（slot 0 / slot 1）。当 `curr_dirty_count > 0` 时，当前空闲后缓冲落后前缓冲 1 帧，实际光栅化矩形集合为 **`render_rects = curr_dirty ∪ prev_frame_dirty`**（调用 `ui_render_rects()`），而提交给合成器的 `wm_surface_damage()` 仅携带最小 **`curr_dirty`**，随后更新 **`prev_frame_dirty = curr_dirty`**；
    - 当 **`curr_dirty_count == 0`**（静止帧跳过 `acquire_buffer` / `render` / `commit`）时，**必须保留 `prev_frame_dirty` 不清零**，确保后续第一个非静止帧写回落后的后缓冲时仍合并上次未同步的 `prev_frame_dirty`；发生 `resize` 时将 `prev_frame_dirty` 重置为全屏。

---

## 4. 验证与工程门禁矩阵

1. **宿主单测 `test_ui_core`**（注册至 `config/test-catalog.json` 与 `config/test-scenarios.json`，`scenarios: [gui.gui7b.declarative_core]`）：
   - Arena 分配、8 字节对齐、O(1) 复位、零每帧堆分配、溢出安全降级与 NUL 终止 `strndup`；
   - C11 作用域宏（含同行/宏内嵌套 `UI_ROW`/`UI_COLUMN`/`UI_STACK`/`UI_SCROLL`/`UI_ID_SCOPE`/`UI_ID_INDEX`）与未平衡栈自动恢复；
   - Flexbox 纯整数布局：`Fixed`/`Fit`/`Grow`（含权重与余数分配、迭代冻结 `min`/`max` 约束）、负余量确定性收缩、`Percent`/`BPS`（含 `Fit` 父容器内回退）、`justify` 6 种对齐、`align` 4 种对齐、`wrap` 多行折行；
   - UTF-8 + CJK 文本折行（NUL 终止切片验证）、`max_lines` + `"..."` 省略号、零字体桩确定性度量；
   - 三形态响应式断点（`1280@100%` Desktop、`1280@150%` Compact、`390@100%` Mobile）；
   - 状态池：逆序命中测试、祖先裁剪屏蔽、指针捕获与 `clicked` 边沿触发、窗口失焦清理 `active_id`、`Tab`/`Shift+Tab` 焦点环（含 `focused_id == 0` 边界）、`Enter`/`Space` 激活、滚轮滚动与 `inner_h` 边界钳位、陈旧条目 2 帧自动 GC 与 tombstone 压缩不退化；
   - Command List Diff：首帧全屏脏区、静止帧 `0` 脏区、单节点变更仅输出旧+新最小包围脏区、阴影 L2 20px 外扩包围盒、圆角裁剪区与内部/角域脏区交集、超过 16 脏区自动合并、`UI_CUSTOM_CANVAS` 裁剪回调与 `content_version` 零重绘参与。
2. **Offscreen 无头 PPM 黄金回归**：
   - 新增 `tools/tests/test_ui_core_golden.sh`，用 `libui` 声明式内核渲染 3 场景（Desktop 1280×720 Sage Light、Compact 853×480@150% Slate Dark、Mobile 390×844 Orchid Light，包含嵌套 Flexbox、CJK 折行文本、阴影卡片、Icon 与 `UI_CUSTOM_CANVAS` 波形/网格），校验 SHA-256 确定性与二次重绘 0 脏区；
   - 既有 5 套 23 场景黄金 PPM 全部复测零漂移。
3. **双架构编译与全量工程门禁**：
   - `python3 scripts/audit_libc_api.py --audit`
   - `make PROFILE=x86_64-clang check-test-catalog`
   - `make PROFILE=x86_64-clang test-host-case CASE=ui-theme` & `CASE=ui-core` & GUI 相关宿主套件
   - `x86_64-clang` 与 `aarch64-clang` 双架构 `lib`（产出 `libui_theme.a`, `libui.a`, `libui.so`）
   - `llvm-readelf -d libui.so` 验证双架构 `DT_NEEDED` 严格仅为 `/lib/libwm.so`、`/lib/libgfx.so`、`/lib/libc.so`（无 `libgui.so`/`libm.so`）
   - `llvm-objdump` 验证 `libui` 零浮点指令
   - `test-archive-audit`（双架构）与 `test-gui-build-audit`（`x86_64-clang`）
   - `tools/tests/test_user_build.py`（9/9 通过）与 `audit_user_pie.py`（双架构）
