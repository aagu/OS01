/*
 * desktop_shell.c — 桌面外壳实现（GUI-3 / GUI-2b Task 10）
 *
 * 所有颜色 / 字号 / 间距 / 圆角一律取自 gui_theme_*，本文件不出现任何
 * 颜色字面量或字号字面量（宿主静态审计会检查这一点）。
 *
 * GUI-2b：本文件**只用 libgui 的公共 API**。
 *   - 控件身份是 `gui_widget_t`（值类型），不再持有任何后端指针；
 *   - 焦点由 libgui 的**唯一焦点引擎**持有：桌面只负责「登记」
 *     （`gui_focus_register`）与「请求移动」（`gui_focus_move`），
 *     不再维护第二套焦点序列，也不再手工投递 CLICKED / FOCUSED；
 *   - 几何、布局、外观分别由 `gui_widget_set_geometry` /
 *     `gui_widget_set_layout` / `gui_widget_set_appearance` 表达；
 *   - 表面根容器**自己**绘制壁纸，不再修改后端的 screen 对象。
 *
 * 几何常量集中在这里，构建与取样共用，保证「取样点落在目标区域内」。
 */

#include "desktop_shell.h"
#include "shell_widget.h"

#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

/* ── 布局常量（像素） ───────────────────────────────────────────── */

#define STATUS_BAR_HEIGHT  32
#define APP_BAR_HEIGHT      40
#define CARD_WIDTH         320
#define CARD_HEIGHT        120
#define CARD_TOP            88
#define LAUNCHER_HEIGHT     96
#define LAUNCHER_ICON       48
#define LAUNCHER_PAD        12
#define LAUNCHER_GAP        12
/* 应用名标签向两侧多伸出的像素：让 "Terminal" 这类长名字不被截断。 */
#define LAUNCHER_CAPTION_OVERHANG 16
#define PANEL_WIDTH        480

/* Set 1 扫描码 */
#define KEY_ESC   0x01
#define KEY_TAB   0x0F

/* ── 业务上下文 ──────────────────────────────────────────────────────
 *
 * 控件回调的 userdata **只**放业务上下文地址（不是值句柄，也不是后端
 * 指针）。上下文由外壳持有，生命周期覆盖它创建的全部控件。
 */

/* 启动器图标 / 抽屉行：打开某个应用。 */
typedef struct {
    desktop_shell_t *shell;
    desktop_app_id_t app_id;
    gui_widget_t     widget;
} desktop_app_ctx_t;

/* 设置行：切换某个设置项。 */
typedef struct {
    desktop_shell_t *shell;
    desktop_setting_t setting;
} desktop_setting_ctx_t;

/*
 * 文件导航意图。
 *
 * 只**按值复制**意图：路径是完整副本，调用方的缓冲不被借用；意图本身也
 * 不延长任何控件或行上下文的寿命（行上下文在旧控件销毁之后才可复用）。
 */
typedef struct {
    bool     pending;                        /* 导航槽是否被占用 */
    char     path[DESKTOP_FILES_PATH_MAX];   /* 完整绝对路径副本 */
    uint64_t version;                        /* 发起方看到的目录版本 */
    uint64_t surface_version;                /* 请求时的表面版本 */
} desktop_nav_t;

/* ── 外壳状态 ────────────────────────────────────────────────────── */

struct desktop_shell {
    gui_platform_t *platform;
    gui_input_t   *input;   /* 借用：焦点引擎与系统应用都用它 */

    desktop_state_t state;
    desktop_intent_t pending;
    char pending_app[DESKTOP_APP_ID_MAX];
    char current_app[DESKTOP_APP_ID_MAX];

    desktop_density_t   density;
    bool               clock_24h;
    desktop_setting_t   pending_setting;
    time_t             start_time;

    desktop_app_state_t *app_state; /* 跨应用存活的应用状态 */

    gui_widget_t root;        /* 当前表面的根控件 */

    /* 业务上下文：控件回调只拿业务数据。 */
    desktop_app_ctx_t     app_ctx[DESKTOP_APP_COUNT];
    desktop_setting_ctx_t setting_ctx[2];

    /* 文件导航：意图槽与表面版本。目录版本由文件应用的状态持有。 */
    desktop_nav_t nav;
    uint64_t surface_version;
    bool quit_requested;
};

/* ── 令牌化外观与控件构建辅助（委托给 shell_widget） ─────────────── */

static inline gui_appearance_t make_appearance(gui_variant_t variant,
                                               gui_color_role_t bg,
                                               gui_color_role_t text,
                                               gui_theme_font_t font,
                                               gui_theme_radius_t radius,
                                               gui_theme_elevation_t elevation,
                                               bool filled, bool rounded, bool bordered)
{
    return shell_widget_make_appearance(variant, bg, text, font, radius,
                                        elevation, filled, rounded, bordered);
}

static inline gui_appearance_t card_appearance(gui_theme_elevation_t elevation,
                                               gui_color_role_t bg_role)
{
    return shell_widget_card_appearance(elevation, bg_role);
}

static inline gui_widget_t make_widget(desktop_shell_t *shell, gui_widget_t parent,
                                       gui_widget_kind_t kind)
{
    return shell_widget_make(shell->platform, parent, kind);
}

static inline bool apply_appearance(desktop_shell_t *shell, gui_widget_t widget,
                                    const gui_appearance_t *appearance)
{
    return shell_widget_apply_appearance(shell->platform, widget, appearance);
}

static inline bool set_geometry(desktop_shell_t *shell, gui_widget_t widget,
                                int32_t x, int32_t y, int32_t width, int32_t height)
{
    return shell_widget_set_geometry(shell->platform, widget, x, y, width, height);
}

static inline bool set_position(desktop_shell_t *shell, gui_widget_t widget,
                                int32_t x, int32_t y)
{
    return shell_widget_set_position(shell->platform, widget, x, y);
}

static inline bool set_alignment(desktop_shell_t *shell, gui_widget_t widget,
                                 gui_align_t anchor, int32_t x_offset, int32_t y_offset)
{
    return shell_widget_set_alignment(shell->platform, widget, anchor, x_offset, y_offset);
}

static inline bool set_layout_none(desktop_shell_t *shell, gui_widget_t widget,
                                   int32_t pad_top, int32_t pad_bottom,
                                   int32_t pad_left, int32_t pad_right)
{
    return shell_widget_set_layout_none(shell->platform, widget,
                                        pad_top, pad_bottom, pad_left, pad_right);
}

static inline bool set_layout_column(desktop_shell_t *shell, gui_widget_t widget,
                                     int32_t gap, int32_t pad_top, int32_t pad_bottom,
                                     int32_t pad_left, int32_t pad_right)
{
    return shell_widget_set_layout_column(shell->platform, widget, gap,
                                          pad_top, pad_bottom, pad_left, pad_right);
}

static inline bool set_scroll_both(desktop_shell_t *shell, gui_widget_t widget)
{
    return shell_widget_set_scroll_both(shell->platform, widget);
}

static inline bool set_scroll_none(desktop_shell_t *shell, gui_widget_t widget)
{
    return shell_widget_set_scroll_none(shell->platform, widget);
}

static inline bool set_label_scroll(desktop_shell_t *shell, gui_widget_t widget,
                                    gui_text_mode_t mode, gui_text_align_t align)
{
    return shell_widget_set_label_scroll(shell->platform, widget, mode, align);
}

static inline gui_widget_t make_label(desktop_shell_t *shell, gui_widget_t parent,
                                      const char *text, gui_theme_font_t font,
                                      gui_color_role_t color)
{
    return shell_widget_make_label(shell->platform, parent, text, font, color);
}

/* ── 焦点 ────────────────────────────────────────────────────────────
 *
 * 桌面**不**再维护焦点序列：登记与移动都交给 libgui 的唯一焦点引擎。
 * 登记一律用 STRONG：桌面上的每一个可聚焦项都是明确的键盘可达目标。
 */

static bool focus_register(desktop_shell_t *shell, gui_widget_t widget)
{
    if (widget.id == 0) {
        return false;
    }
    int rc = gui_focus_register(shell->input, widget, GUI_FOCUS_STRONG);
    return rc == 0;
}

/* 表面切换前的显式清空：必须成功，否则不动表面。 */
static bool focus_clear(desktop_shell_t *shell)
{
    return gui_focus_set(shell->input, GUI_WIDGET_NONE) == 0;
}

/* ── 控件回调 ─────────────────────────────────────────────────────── */

static void on_app_activate(const gui_event_t *event, void *userdata)
{
    desktop_app_ctx_t *ctx = (desktop_app_ctx_t *)userdata;

    (void)event;
    if (ctx == NULL || ctx->shell == NULL) {
        return;
    }
    desktop_shell_request(ctx->shell, DESKTOP_INTENT_OPEN_APP,
                          desktop_app_id_name(ctx->app_id));
}

static void on_setting_activate(const gui_event_t *event, void *userdata)
{
    desktop_setting_ctx_t *ctx = (desktop_setting_ctx_t *)userdata;

    (void)event;
    if (ctx == NULL || ctx->shell == NULL) {
        return;
    }
    if (ctx->setting == DESKTOP_SETTING_NONE) {
        return;
    }
    desktop_shell_request_setting(ctx->shell, ctx->setting);
}

bool desktop_shell_should_quit(const desktop_shell_t *shell)
{
    return shell != NULL && shell->quit_requested;
}

/* ── 时钟 ──────────────────────────────────────────────────────────── */

/*
 * 墙钟来源。OS01 的内核目前没有 RTC：time() 恒为 0，而
 * clock_gettime(CLOCK_REALTIME) 报告的是启动以来的单调时间。桌面时钟
 * 用后者（失败时退回 time()），于是状态栏的时钟**每秒真的走**——一个
 * 写死的 "--:--" 只会是错误路径上的兜底，不再是常态。
 */
static time_t desktop_wall_clock(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (time_t)ts.tv_sec;
    }
    return time(NULL);
}

/* ── 基本设置 ──────────────────────────────────────────────────────── */

static const char *density_label(const desktop_shell_t *shell)
{
    return (shell->density == DESKTOP_DENSITY_COMPACT) ? "Compact" : "Comfortable";
}

/* 设置项在设置数组里的下标：上下文与行一一对应。 */
static int setting_slot(desktop_setting_t setting)
{
    switch (setting) {
    case DESKTOP_SETTING_CLOCK_FORMAT: return 0;
    case DESKTOP_SETTING_DENSITY:      return 1;
    case DESKTOP_SETTING_NONE:
    default:                           return -1;
    }
}

static bool make_setting_row(desktop_shell_t *shell, gui_widget_t list,
                             const char *name, const char *value,
                             desktop_setting_t setting)
{
    int32_t w = (int32_t)gui_platform_get_width(shell->platform);
    gui_widget_t row = make_widget(shell, list, GUI_WIDGET_BUTTON);
    gui_widget_t label;
    gui_widget_t val;
    gui_appearance_t appearance;
    int slot = setting_slot(setting);

    if (row.id == 0 || slot < 0) {
        return false;
    }
    appearance = card_appearance(GUI_THEME_ELEVATION_1,
                                 GUI_COLOR_SURFACE_CONTAINER_LOW);
    if (!apply_appearance(shell, row, &appearance)) {
        return false;
    }
    if (!set_layout_none(shell, row, (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                         (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                         (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                         (int32_t)gui_theme_space(GUI_THEME_SPACE_MD))) {
        return false;
    }
    if (!set_scroll_none(shell, row)) {
        return false;
    }
    if (!set_geometry(shell, row, 0, 0, w - 32, 56)) {
        return false;
    }

    label = make_label(shell, row, name, GUI_THEME_FONT_TITLE,
                       GUI_COLOR_ON_SURFACE);
    if (label.id == 0) {
        return false;
    }
    if (!set_position(shell, label, 16, 18)) {
        return false;
    }

    /* 右侧的当前值：点击整行即切换。 */
    val = make_label(shell, row, value, GUI_THEME_FONT_BODY, GUI_COLOR_PRIMARY);
    if (val.id == 0) {
        return false;
    }
    if (!set_alignment(shell, val, GUI_ALIGN_MID_RIGHT, -16, 0)) {
        return false;
    }

    shell->setting_ctx[slot].shell = shell;
    shell->setting_ctx[slot].setting = setting;
    if (gui_widget_set_event_handler(shell->platform, row, on_setting_activate,
                                     &shell->setting_ctx[slot]) != 0) {
        return false;
    }

    /* 设置项也是键盘焦点项：Tab 选中后回车即可切换。 */
    return focus_register(shell, row);
}

/*
 * 设置项的**唯一实现**：设置表面与设置应用都调用它。
 *
 * 这样「设置表面」与「设置应用」不是两套界面，而是同一份界面的两个入口：
 * 读同一份 shell 设置状态，写同一条投递通道。
 */
static bool build_settings_rows(desktop_shell_t *shell, gui_widget_t list)
{
    int32_t w = (int32_t)gui_platform_get_width(shell->platform);
    gui_widget_t about;
    gui_widget_t name;
    gui_widget_t detail;
    gui_appearance_t appearance;

    if (list.id == 0) {
        return false;
    }

    if (!make_setting_row(shell, list, "Clock format",
                           shell->clock_24h ? "24-hour" : "12-hour",
                           DESKTOP_SETTING_CLOCK_FORMAT)) {
        return false;
    }
    if (!make_setting_row(shell, list, "Card density", density_label(shell),
                           DESKTOP_SETTING_DENSITY)) {
        return false;
    }

    /* 「关于」是只读展示，不可点击。 */
    about = make_widget(shell, list, GUI_WIDGET_CONTAINER);
    if (about.id == 0) {
        return false;
    }
    appearance = card_appearance(GUI_THEME_ELEVATION_1,
                                 GUI_COLOR_SURFACE_CONTAINER_LOW);
    if (!apply_appearance(shell, about, &appearance)) {
        return false;
    }
    if (!set_layout_none(shell, about, (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                         (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                         (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                         (int32_t)gui_theme_space(GUI_THEME_SPACE_MD))) {
        return false;
    }
    if (!set_scroll_none(shell, about)) {
        return false;
    }
    if (!set_geometry(shell, about, 0, 0, w - 32, 88)) {
        return false;
    }

    name = make_label(shell, about, "About", GUI_THEME_FONT_TITLE,
                      GUI_COLOR_ON_SURFACE);
    if (name.id == 0) {
        return false;
    }
    if (!set_position(shell, name, 16, 14)) {
        return false;
    }

    detail = make_label(shell, about,
                        "OS01 Material desktop shell\n"
                        "Kernel x86_64 / LVGL 9 / libgui",
                        GUI_THEME_FONT_BODY, GUI_COLOR_ON_SURFACE_VARIANT);
    if (detail.id == 0) {
        return false;
    }
    if (!set_label_scroll(shell, detail, GUI_TEXT_MODE_WRAP, GUI_TEXT_ALIGN_LEFT)) {
        return false;
    }
    if (!set_position(shell, detail, 16, 40)) {
        return false;
    }

    return true;
}


/*
 * 设置**应用**的设置体：与应用表面共用同一份设置项实现。
 *
 * 与设置表面的差别只在承载方式：应用表面自带顶栏（返回 + 标题），
 * 因此设置体从顶栏之下开始，没有状态栏也没有标题行。
 */
gui_widget_t desktop_shell_build_settings_body(desktop_shell_t *shell,
                                                gui_widget_t parent)
{
    int32_t w;
    int32_t h;
    gui_widget_t list;
    gui_widget_t hint;
    gui_appearance_t appearance;

    if (shell == NULL || parent.id == 0) {
        return GUI_WIDGET_NONE;
    }
    w = (int32_t)gui_platform_get_width(shell->platform);
    h = (int32_t)gui_platform_get_height(shell->platform);

    list = make_widget(shell, parent, GUI_WIDGET_CONTAINER);
    if (list.id == 0) {
        return GUI_WIDGET_NONE;
    }
    appearance = make_appearance(GUI_VARIANT_PLAIN, GUI_COLOR_SURFACE,
                                 GUI_COLOR_ON_SURFACE, GUI_THEME_FONT_BODY,
                                 GUI_THEME_RADIUS_MD, GUI_THEME_ELEVATION_0,
                                 false, false, false);
    if (!apply_appearance(shell, list, &appearance)) {
        return GUI_WIDGET_NONE;
    }
    if (!set_layout_column(shell, list, (int32_t)gui_theme_space(GUI_THEME_SPACE_SM),
                           0, 0, 0, 0)) {
        return GUI_WIDGET_NONE;
    }
    if (!set_scroll_both(shell, list)) {
        return GUI_WIDGET_NONE;
    }
    if (!set_geometry(shell, list, 16, DESKTOP_APP_BAR_HEIGHT + 16,
                      w - 32, h - DESKTOP_APP_BAR_HEIGHT - 32)) {
        return GUI_WIDGET_NONE;
    }

    if (!build_settings_rows(shell, list)) {
        return GUI_WIDGET_NONE;
    }

    /* 设置应用里的提示：与设置表面共用同一份配置。 */
    hint = make_label(shell, parent, "Shares one configuration with the home screen",
                      GUI_THEME_FONT_LABEL, GUI_COLOR_ON_SURFACE_VARIANT);
    if (hint.id == 0) {
        return GUI_WIDGET_NONE;
    }
    if (!set_alignment(shell, hint, GUI_ALIGN_BOTTOM_LEFT, 16, -10)) {
        return GUI_WIDGET_NONE;
    }

    return list;
}


/*
 * 执行一次文件导航意图（分期导航的外层）。
 *
 *   第一步：读快照（纯 C，不改变 cwd / 控件 / context / 焦点）。
 *   第二步：确定新版本（单调增加）。
 *   第三步：不可逆提交（销毁旧列表子树、释放旧行 context、建新行并登记）。
 *
 * 打不开或路径错误时**完整保留旧视图**：旧树还在原位，焦点不动。
 */
static int apply_file_nav(desktop_shell_t *shell)
{
    desktop_app_state_t *state = desktop_shell_app_state(shell);
    desktop_files_snapshot_t snapshot;
    uint64_t new_version;

    /* 外层验证：仍是同一个文件表面、且版本未变。 */
    if (shell->state != DESKTOP_STATE_APP ||
        desktop_shell_current_app_id(shell) != DESKTOP_APP_FILES) {
        return 0;
    }
    if (state == NULL) {
        return 0;
    }
    if (shell->nav.surface_version != shell->surface_version) {
        return 0;   /* 表面已经换过：丢弃 */
    }
    if (shell->nav.version != state->dir_version) {
        return 0;   /* 陈旧请求：旧行不能引用新的条目索引 */
    }

    /* 第一步：读快照。 */
    if (desktop_files_read_entries(shell->nav.path, &snapshot) != 0) {
        return -1;  /* 旧视图完整保留 */
    }

    /* 第二步：确定新版本。 */
    new_version = state->dir_version + 1u;

    /* 第三步：不可逆提交。 */
    if (desktop_files_replace_list(shell, &snapshot, new_version) != 0) {
        return -1;
    }
    return 0;
}

int desktop_shell_apply_pending_windowed(desktop_shell_t *shell,
                                         bool *out_state_changed,
                                         bool *out_clock_changed,
                                         bool *out_density_changed)
{
    if (out_state_changed) *out_state_changed = false;
    if (out_clock_changed) *out_clock_changed = false;
    if (out_density_changed) *out_density_changed = false;
    if (shell == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (shell->pending_setting != DESKTOP_SETTING_NONE) {
        desktop_setting_t setting = shell->pending_setting;
        shell->pending_setting = DESKTOP_SETTING_NONE;
        shell->nav.pending = false;
        if (setting == DESKTOP_SETTING_CLOCK_FORMAT) {
            shell->clock_24h = !shell->clock_24h;
            if (out_clock_changed) *out_clock_changed = true;
        } else if (setting == DESKTOP_SETTING_DENSITY) {
            shell->density = (shell->density == DESKTOP_DENSITY_COMFORTABLE)
                                 ? DESKTOP_DENSITY_COMPACT
                                 : DESKTOP_DENSITY_COMFORTABLE;
            shell->surface_version++;
            if (out_density_changed) *out_density_changed = true;
        }
        return 0;
    }
    if (shell->pending == DESKTOP_INTENT_NONE) {
        if (shell->nav.pending) {
            shell->nav.pending = false;
            return apply_file_nav(shell);
        }
        return 0;
    }
    desktop_intent_t intent = shell->pending;
    char app_id[DESKTOP_APP_ID_MAX];
    snprintf(app_id, sizeof(app_id), "%s", shell->pending_app);
    shell->pending = DESKTOP_INTENT_NONE;
    shell->pending_app[0] = '\0';

    desktop_state_t next = desktop_state_next_windowed(shell->state, intent, app_id);
    if (next == DESKTOP_STATE_INVALID) {
        return 0;
    }
    bool same = (next == shell->state) &&
                (next != DESKTOP_STATE_APP ||
                 strcmp(app_id, shell->current_app) == 0);
    if (same) {
        return 0;
    }
    shell->state = next;
    shell->nav.pending = false;
    shell->surface_version++;
    if (next == DESKTOP_STATE_APP) {
        snprintf(shell->current_app, sizeof(shell->current_app), "%s", app_id);
    } else {
        shell->current_app[0] = '\0';
    }
    if (out_state_changed) *out_state_changed = true;
    return 0;
}

gui_input_t *desktop_shell_input(const desktop_shell_t *shell)
{
    return shell ? shell->input : NULL;
}

gui_platform_t *desktop_shell_platform(const desktop_shell_t *shell)
{
    return shell ? shell->platform : NULL;
}

desktop_app_state_t *desktop_shell_app_state(desktop_shell_t *shell)
{
    return shell ? shell->app_state : NULL;
}

int desktop_shell_request_file_nav(desktop_shell_t *shell,
                                   const char *absolute_path, uint64_t version)
{
    if (shell == NULL || absolute_path == NULL || absolute_path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    /* 只接受绝对路径。 */
    if (absolute_path[0] != '/') {
        errno = EINVAL;
        return -1;
    }
    /* 路径副本必须放得下：截断即拒绝。 */
    if (strlen(absolute_path) + 1 > sizeof(shell->nav.path)) {
        errno = EINVAL;
        return -1;
    }
    /* 同一轮里第一个导航意图占槽：后到的请求被忽略，不覆盖。 */
    if (shell->nav.pending) {
        return 0;
    }

    snprintf(shell->nav.path, sizeof(shell->nav.path), "%s", absolute_path);
    shell->nav.version = version;
    shell->nav.surface_version = shell->surface_version;
    shell->nav.pending = true;
    return 0;
}

uint64_t desktop_shell_dir_version(const desktop_shell_t *shell)
{
    desktop_app_state_t *state;

    if (shell == NULL) {
        return 0u;
    }
    state = desktop_shell_app_state((desktop_shell_t *)shell);
    return state ? state->dir_version : 0u;
}

int desktop_shell_files_cwd(const desktop_shell_t *shell, char *buf, size_t len)
{
    desktop_app_state_t *state;

    if (shell == NULL || buf == NULL || len == 0) {
        errno = EINVAL;
        return -1;
    }
    state = desktop_shell_app_state((desktop_shell_t *)shell);
    if (state == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (strlen(state->files_cwd) + 1 > len) {
        errno = EINVAL;
        return -1;
    }
    snprintf(buf, len, "%s", state->files_cwd);
    return 0;
}

void desktop_shell_request_setting(desktop_shell_t *shell, desktop_setting_t setting)
{
    if (shell == NULL || setting == DESKTOP_SETTING_NONE) {
        return;
    }
    shell->pending_setting = setting;
}

static void on_drawer_button(const gui_event_t *event, void *userdata)
{
    (void)event;
    if (userdata != NULL) {
        desktop_shell_request((desktop_shell_t *)userdata,
                              DESKTOP_INTENT_OPEN_DRAWER, NULL);
    }
}

desktop_shell_t *desktop_shell_create_detached(void)
{
    desktop_shell_t *shell = (desktop_shell_t *)calloc(1, sizeof(*shell));
    if (shell == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    shell->root = GUI_WIDGET_NONE;
    shell->state = DESKTOP_STATE_HOME;
    shell->pending = DESKTOP_INTENT_NONE;
    shell->density = DESKTOP_DENSITY_COMFORTABLE;
    shell->clock_24h = true;
    shell->pending_setting = DESKTOP_SETTING_NONE;
    shell->start_time = desktop_wall_clock();
    shell->app_state = desktop_app_state_create();
    if (shell->app_state == NULL) {
        free(shell);
        errno = ENOMEM;
        return NULL;
    }
    shell->app_state->back_ctx.shell = shell;
    return shell;
}

void desktop_shell_bind_window(desktop_shell_t *shell, gui_platform_t *platform,
                               gui_input_t *input)
{
    if (shell == NULL) {
        return;
    }
    shell->platform = platform;
    shell->input = input;
}

void desktop_shell_set_state_for_build(desktop_shell_t *shell,
                                       desktop_state_t state, const char *app_id)
{
    if (shell == NULL) {
        return;
    }
    shell->state = state;
    if (state == DESKTOP_STATE_APP && app_id != NULL) {
        snprintf(shell->current_app, sizeof(shell->current_app), "%s", app_id);
    } else if (state == DESKTOP_STATE_HOME) {
        shell->current_app[0] = '\0';
    }
}

void desktop_shell_request_quit(desktop_shell_t *shell)
{
    if (shell != NULL) {
        shell->quit_requested = true;
    }
}

bool desktop_shell_wire_app_button(desktop_shell_t *shell, gui_platform_t *platform,
                                   gui_widget_t widget, desktop_app_id_t app_id)
{
    if (!shell || !platform || widget.id == 0 ||
        (int)app_id < 0 || app_id >= DESKTOP_APP_COUNT) {
        return false;
    }
    shell->app_ctx[app_id].shell = shell;
    shell->app_ctx[app_id].app_id = app_id;
    shell->app_ctx[app_id].widget = widget;
    return gui_widget_set_event_handler(platform, widget, on_app_activate,
                                        &shell->app_ctx[app_id]) == 0;
}

bool desktop_shell_wire_drawer_button(desktop_shell_t *shell, gui_platform_t *platform,
                                      gui_widget_t widget)
{
    if (!shell || !platform || widget.id == 0) {
        return false;
    }
    return gui_widget_set_event_handler(platform, widget, on_drawer_button,
                                        shell) == 0;
}

void desktop_shell_destroy(desktop_shell_t *shell)
{
    if (shell == NULL) {
        return;
    }
    (void)focus_clear(shell);
    if (shell->root.id != 0) {
        (void)gui_widget_destroy(shell->platform, shell->root);
        shell->root = GUI_WIDGET_NONE;
    }
    desktop_app_state_destroy(shell->app_state);
    free(shell);
}

desktop_state_t desktop_shell_state(const desktop_shell_t *shell)
{
    return shell ? shell->state : DESKTOP_STATE_INVALID;
}

const char *desktop_shell_current_app(const desktop_shell_t *shell)
{
    return shell ? shell->current_app : "";
}

gui_widget_t desktop_shell_surface_root(const desktop_shell_t *shell)
{
    return shell ? shell->root : GUI_WIDGET_NONE;
}

time_t desktop_shell_start_time(const desktop_shell_t *shell)
{
    return shell ? shell->start_time : 0;
}

desktop_app_id_t desktop_shell_current_app_id(const desktop_shell_t *shell)
{
    if (shell == NULL || shell->state != DESKTOP_STATE_APP) {
        return DESKTOP_APP_COUNT;
    }
    desktop_app_id_t id = DESKTOP_APP_COUNT;
    if (desktop_app_id_from_name(shell->current_app, &id)) {
        return id;
    }
    return DESKTOP_APP_COUNT;
}

void desktop_shell_request(desktop_shell_t *shell, desktop_intent_t intent,
                            const char *app_id)
{
    if (shell == NULL) {
        return;
    }
    shell->pending = intent;
    if (app_id != NULL) {
        snprintf(shell->pending_app, sizeof(shell->pending_app), "%s", app_id);
    } else {
        shell->pending_app[0] = '\0';
    }
}

bool desktop_shell_handle_key(desktop_shell_t *shell, const gui_key_event_t *ev)
{
    if (shell == NULL || ev == NULL) {
        return false;
    }

    /* 只处理按下边沿；重复与释放交给 libgui 的输入层。 */
    if (ev->action != GUI_KEY_DOWN) {
        return false;
    }

    /* 应用优先消费（终端的字符键）。 */
    if (desktop_app_handle_key(shell, ev)) {
        return true;
    }

    switch (ev->physical_key) {
    case KEY_ESC:
        desktop_shell_request(shell, DESKTOP_INTENT_ESC, NULL);
        return true;
    case KEY_TAB:
        /*
         * Tab 由**唯一焦点引擎**移动：桌面只提出方向，不持有焦点序列。
         * Shift+Tab 反向。
         */
        {
            bool forward =
                (ev->modifiers & (uint16_t)(GUI_MOD_LSHIFT | GUI_MOD_RSHIFT)) == 0u;
            (void)gui_focus_move(shell->input,
                                 forward ? GUI_FOCUS_FORWARD : GUI_FOCUS_BACKWARD);
        }
        return true;
    case 0x10u: /* Q */
        if ((ev->modifiers & (uint16_t)(GUI_MOD_LCTRL | GUI_MOD_RCTRL)) != 0u) {
            shell->quit_requested = true;
            return true;
        }
        break;
    default:
        break;
    }

    /*
     * Enter **不**被消费：焦点引擎的组把 Enter 交给当前焦点按钮，
     * 控件的一次真实 down/up 产生一次 ACTIVATE。
     */
    return false;
}

void desktop_shell_get_settings(const desktop_shell_t *shell,
                                desktop_density_t *density,
                                bool *clock_24h)
{
    if (shell == NULL) {
        return;
    }
    if (density != NULL) {
        *density = shell->density;
    }
    if (clock_24h != NULL) {
        *clock_24h = shell->clock_24h;
    }
}

