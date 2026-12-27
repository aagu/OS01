#ifndef _GUI_PLATFORM_PRIVATE_H
#define _GUI_PLATFORM_PRIVATE_H

/*
 * gui_platform_private.h — 原生平台共享状态（内部桥接头，GUI-4）
 *
 * 本头文件不进入 sysroot，只在 libgui 内部、用户态诊断探针与宿主测试
 * 之间共享。已彻底解除 LVGL 依赖。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include <gui/gui_resource.h>
#include <gui/gui_theme.h>
#include <gui_pool_private.h>
#include <gui_timing_private.h>
#include <gui_widget_private.h>
#include <gfx.h>
#include <wm/wm.h>

/* 脏矩形批量 present 的固定容量：与 UAPI 的 GFX_PRESENT_RECTS_MAX 一致 */
#define GUI_DIRTY_MAX 64u

/* 原生渲染器版本号（1.1.0，保持 major != 0 && minor != 0 契约） */
#define GUI_NATIVE_RENDERER_VERSION_MAJOR 1u
#define GUI_NATIVE_RENDERER_VERSION_MINOR 1u
#define GUI_NATIVE_RENDERER_VERSION_PATCH 0u

/* 字体层级数（DISPLAY / HEADLINE / TITLE / BODY / LABEL） */
#define GUI_THEME_FONT_COUNT 5u

#ifdef __cplusplus
extern "C" {
#endif

struct gui_platform {
    gui_mode_t mode;
    uint32_t width;        /* 逻辑像素宽度 */
    uint32_t height;       /* 逻辑像素高度 */
    uint32_t scale_pct;    /* HiDPI 缩放百分比 (100/125/150/200) */
    uint32_t phys_w;       /* 物理像素宽度 */
    uint32_t phys_h;       /* 物理像素高度 */
    uint32_t buffer_lines;
    gui_pixel_format_t pixel_format;

    /* 绘制缓冲（匿名 mmap 分配，高度为 buffer_lines 的条带缓冲） */
    uint32_t *draw_buf;
    size_t draw_buf_bytes;

    /* 离屏模式影子画幅（匿名 mmap 分配，仅离屏模式有效） */
    uint32_t *shadow_canvas;
    size_t shadow_canvas_bytes;

    /* 窗口模式（GUI_MODE_WINDOWED）合成器客户端与双缓冲同步状态 */
    wm_client_t  *wm_client;
    wm_surface_t *wm_surface;
    bool          wm_slot_full_sync[2];
    int           wm_last_committed_slot;
    gfx_rect_t    wm_prev_dirty[GUI_DIRTY_MAX];
    uint32_t      wm_prev_dirty_count;
    bool          wm_prev_dirty_full;
    bool          wm_pending_configure;
    uint32_t      wm_pending_cfg_serial;
    uint32_t      wm_pending_cfg_w;
    uint32_t      wm_pending_cfg_h;
    bool          wm_pending_scale;
    uint32_t      wm_pending_scale_pct;
    bool          wm_closed;
    int           wm_disconnect_errno;
    bool          wm_role_v2;
    bool          wm_error_seen;
    uint32_t      wm_error_object_id;
    uint32_t      wm_error_req_type;
    uint32_t      wm_error_code;
    gui_dismiss_cb_t dismiss_cb;
    void            *dismiss_userdata;

    /* 屏幕模式关联设备 */
    gfx_handle_t *gfx;
    bool acquired;
    bool pending_present;         /* flush 后置位，present 成功后清除 */
    gui_status_t terminal_status; /* OK 表示仍活跃，其余终止态锁存 */
    int terminal_errno;
    int flush_error;              /* 渲染/上传出错时锁存，供 step 收敛 */
    uint64_t retry_deadline_ms;   /* EAGAIN 限频退避截止时间 (CLOCK_MONOTONIC ms) */

    /* 渲染脏矩形（本次待渲染区） */
    gfx_rect_t render_dirty[GUI_DIRTY_MAX];
    uint32_t   render_dirty_count;
    bool       render_full_dirty;
    bool       needs_layout;

    /* 脏矩形批量 present：累积已 blit 但尚未 present 的区域 */
    gfx_rect_t dirty_rects[GUI_DIRTY_MAX];
    uint32_t   dirty_count;
    bool       dirty_overflow;

    /* 原生内存池（1 MiB 匿名 mmap） */
    gui_pool_t *pool;

    /* 平台按字号层级绑定的外置回退字体（NULL = 仅用内嵌 ASCII） */
    gui_font_t *fallback_fonts[GUI_THEME_FONT_COUNT];

    uint32_t flush_count;

    /* 每平台至多一个输入对象（NULL 表示未挂接） */
    gui_input_t *input;

    /* 每平台固定容量控件注册表（calloc 分配） */
    gui_widget_registry_t *registry;

    /* 步进深度（>0 表示嵌套步进） */
    uint32_t step_depth;

    /* 渲染器标识与版本 */
    char renderer_name[16];
    uint16_t renderer_version_major;
    uint16_t renderer_version_minor;
    uint16_t renderer_version_patch;

    /* 真实运行统计 */
    uint64_t stat_steps;
    uint64_t stat_events_delivered;
    uint64_t stat_widgets_created;
    uint64_t stat_widgets_destroyed;
    uint64_t stat_widgets_live;
    uint32_t stat_last_delay_ms;

    /* WB-4: 统一帧耗时统计状态与单步暂存 */
    gui_timing_state_t timing;
    gui_step_timing_scratch_t step_timing;

    /* WB-4: 显式引用计数 Surface / Layer 跟踪与预算记账 */
    struct gui_surface *surface_head;
    struct gui_layer   *layer_head;
    uint64_t            layer_next_seq;
    uint32_t            res_live_surfaces;
    uint32_t            res_live_layers;
    uint32_t            res_attached_layers;
    uint64_t            res_surface_bytes;
    uint64_t            res_surface_max_bytes;
    uint64_t            res_surface_mmap_bytes;
    uint64_t            res_surface_pool_bytes;
};

/* ── 平台内部辅助（platform.c 实现） ─────────────────────────────── */

bool gui_platform_alive(const gui_platform_t *platform);
bool gui_platform_input_attached(const gui_platform_t *platform);
void gui_platform_attach_input(gui_platform_t *platform, gui_input_t *input);
void gui_platform_detach_input(gui_platform_t *platform, gui_input_t *input);
gfx_handle_t *gui_platform_gfx_handle(gui_platform_t *platform);
wm_client_t *gui_platform_wm_client(gui_platform_t *platform);
int  gui_platform_acquire_view(gui_platform_t *platform, bool *acquired_here);


#ifdef __cplusplus
}
#endif

#endif /* _GUI_PLATFORM_PRIVATE_H */
