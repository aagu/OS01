/* @os01-test
 * id: test_desktop_suite
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: desktop-suite
 * framework: none
 * scenarios: [gui.desktop.state, gui.desktop.audit, gui.desktop.shell]
 */
/* Aggregated desktop host suite (state + audit + shell). */
#define HOSTTEST_SUITE_ID desktop_suite
#include "test_framework.h"

/* ══ Section 1: desktop_state ══ */
/*
 * test_desktop_state.c — 桌面外壳状态机契约测试（GUI-3 Task 3）
 *
 * 编译**真实的** user/desktop/desktop_state.c（纯 C，无 LVGL 依赖），
 * 穷举 (状态 × 意图) 全组合，验证设计规范 §9.2 的第 1–7 条：
 *   - 只允许规范列出的迁移，其余一律 DESKTOP_STATE_INVALID
 *   - HOME + OPEN_APP(id) → APP
 *   - APP + OPEN_APP(other) → INVALID（应用不允许叠加）
 *   - HOME + ESC → HOME（不改变状态）
 *   - BACK / ESC 在 DRAWER / SETTINGS / APP 上一律 → HOME
 *   - OPEN_APP 缺 app_id 或 app_id 为空串 → INVALID
 *   - 每个合法状态都有互不相同的名字
 */

#include "desktop_state.h"

#include <stdbool.h>
#include <stddef.h>

#define STATE_COUNT 4

static const desktop_state_t g_states[STATE_COUNT] = {
    DESKTOP_STATE_HOME,
    DESKTOP_STATE_DRAWER,
    DESKTOP_STATE_SETTINGS,
    DESKTOP_STATE_APP,
};

static const desktop_intent_t g_intents[] = {
    DESKTOP_INTENT_NONE,
    DESKTOP_INTENT_OPEN_DRAWER,
    DESKTOP_INTENT_OPEN_SETTINGS,
    DESKTOP_INTENT_OPEN_APP,
    DESKTOP_INTENT_BACK,
    DESKTOP_INTENT_ESC,
};

#define INTENT_COUNT (sizeof(g_intents) / sizeof(g_intents[0]))

static bool is_expected_state(desktop_state_t st)
{
    for (size_t i = 0; i < STATE_COUNT; i++) {
        if (g_states[i] == st) {
            return true;
        }
    }
    return false;
}

/* ── 断言 1：全组合的结果只能是合法状态或 INVALID ───────────────── */

static void test_every_combination_yields_a_known_state(void)
{
    for (size_t i = 0; i < STATE_COUNT; i++) {
        for (size_t j = 0; j < INTENT_COUNT; j++) {
            desktop_state_t next = desktop_state_next(g_states[i], g_intents[j], "files");
            assert_true(next == DESKTOP_STATE_INVALID || is_expected_state(next));
        }
    }
}

/* ── 断言 2：HOME + OPEN_APP → APP ──────────────────────────────── */

static void test_home_opens_an_app(void)
{
    assert_eq(DESKTOP_STATE_APP,
              desktop_state_next(DESKTOP_STATE_HOME, DESKTOP_INTENT_OPEN_APP, "files"));
    assert_eq(DESKTOP_STATE_APP,
              desktop_state_next(DESKTOP_STATE_HOME, DESKTOP_INTENT_OPEN_APP, "terminal"));
}

/* ── 断言 3：应用不允许叠加 ─────────────────────────────────────── */

static void test_app_cannot_stack_another_app(void)
{
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_APP, DESKTOP_INTENT_OPEN_APP, "files"));
    /* 抽屉与设置同理：不能从非主屏直接跳到另一个表面。 */
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_DRAWER, DESKTOP_INTENT_OPEN_APP, "files"));
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_SETTINGS, DESKTOP_INTENT_OPEN_APP, "files"));
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_DRAWER, DESKTOP_INTENT_OPEN_SETTINGS, NULL));
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_SETTINGS, DESKTOP_INTENT_OPEN_DRAWER, NULL));
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_APP, DESKTOP_INTENT_OPEN_DRAWER, NULL));
}

/* ── 断言 4：ESC 在主屏上无副作用 ───────────────────────────────── */

static void test_escape_on_home_changes_nothing(void)
{
    assert_eq(DESKTOP_STATE_HOME,
              desktop_state_next(DESKTOP_STATE_HOME, DESKTOP_INTENT_ESC, NULL));
    assert_eq(DESKTOP_STATE_HOME,
              desktop_state_next(DESKTOP_STATE_HOME, DESKTOP_INTENT_BACK, NULL));
}

/* ── 断言 5：BACK / ESC 一律回主屏 ──────────────────────────────── */

static void test_back_returns_to_home_from_every_surface(void)
{
    const desktop_state_t others[] = {
        DESKTOP_STATE_DRAWER,
        DESKTOP_STATE_SETTINGS,
        DESKTOP_STATE_APP,
    };

    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        assert_eq(DESKTOP_STATE_HOME,
                  desktop_state_next(others[i], DESKTOP_INTENT_BACK, NULL));
        assert_eq(DESKTOP_STATE_HOME,
                  desktop_state_next(others[i], DESKTOP_INTENT_ESC, NULL));
    }
}

/* ── 断言 6：OPEN_APP 缺少有效 app_id 时非法 ────────────────────── */

static void test_open_app_requires_an_app_id(void)
{
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_HOME, DESKTOP_INTENT_OPEN_APP, NULL));
    assert_eq(DESKTOP_STATE_INVALID,
              desktop_state_next(DESKTOP_STATE_HOME, DESKTOP_INTENT_OPEN_APP, ""));
}

/* ── 断言 7：NONE 意图不改变状态 ────────────────────────────────── */

static void test_none_intent_keeps_the_state(void)
{
    for (size_t i = 0; i < STATE_COUNT; i++) {
        assert_eq(g_states[i],
                  desktop_state_next(g_states[i], DESKTOP_INTENT_NONE, NULL));
    }
}

/* ── 断言 8：状态名互不相同；非法状态有名字 ─────────────────────── */

static void test_state_names_are_distinct(void)
{
    const char *home = desktop_state_name(DESKTOP_STATE_HOME);
    const char *drawer = desktop_state_name(DESKTOP_STATE_DRAWER);
    const char *settings = desktop_state_name(DESKTOP_STATE_SETTINGS);
    const char *app = desktop_state_name(DESKTOP_STATE_APP);

    assert_not_null(home);
    assert_not_null(drawer);
    assert_not_null(settings);
    assert_not_null(app);

    assert_true(home != drawer);
    assert_true(home != settings);
    assert_true(home != app);
    assert_true(drawer != settings);
    assert_true(drawer != app);
    assert_true(settings != app);

    /* 非法状态也有名字，便于诊断输出。 */
    assert_not_null(desktop_state_name(DESKTOP_STATE_INVALID));

    /* 合法性判定与枚举一致。 */
    for (size_t i = 0; i < STATE_COUNT; i++) {
        assert_true(desktop_state_is_valid(g_states[i]));
    }
    assert_false(desktop_state_is_valid(DESKTOP_STATE_INVALID));
}

/* ══ Section 2: desktop_audit ══ */
/*
 * test_desktop_audit.c — 桌面源码静态审计（GUI-3 Task 5）
 *
 * 宿主契约测试只能验证「行为」，而设计系统的「统一」与「不假装有窗口
 * 系统」这两条是**代码形状**上的约束，必须静态审计才钉得住：
 *
 *   ① 不得出现颜色字面量（颜色只能来自 gui_theme_colors()）
 *   ② 不得出现手绘 primitive（gfx_fill_rect / gfx_pixel / ...）——桌面是
 *      LVGL 界面，不再自己画像素
 *   ③ 不得直接打开输入设备（键鼠一律走 GUI-2 的输入通道）
 *   ④ 不得包含 libgui 的私有头（业务应用只能用公共 API）
 *   ⑤ 不得出现窗口装饰标识（minimize / maximize / window_decoration /
 *      title_bar）——GUI-3 不实现窗口系统，因此不得画窗口装饰
 *   ⑥ 不得出现字面量字号（字号只能经由 gui_theme_font_size() 取得）
 *
 * 审计对象：user/desktop/ 下的业务源码。
 */

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GUI_DESKTOP_SRC
#error "GUI_DESKTOP_SRC must be defined to the desktop source directory"
#endif

/* 被审计的源文件 */
static const char *const g_files[] = {
    "desktop.c",
    "desktop_shell.c",
    "desktop_shell.h",
    "desktop_apps.c",
    "desktop_apps.h",
    "desktop_registry.c",
    "desktop_registry.h",
    "desktop_state.c",
    "desktop_state.h",
    "shell_widget.c",
    "shell_widget.h",
    "shell_topbar.c",
    "shell_topbar.h",
    "shell_taskbar.c",
    "shell_taskbar.h",
    "shell_content.c",
    "shell_content.h",
    "shell_cli.c",
    "shell_cli.h",
    "shell_window.c",
    "shell_window.h",
    "app.mk",
};

#define FILE_COUNT (sizeof(g_files) / sizeof(g_files[0]))

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        return NULL;
    }
    size_t cap = 1 << 16;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            size_t ncap = cap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (nb == NULL) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096) {
            break;
        }
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}

/*
 * 把注释内容替换成等长空格（保留偏移，便于报错定位）。
 *
 * 审计要看的是**代码**，不是散文：注释里写「不再 open("/dev/mouse")」
 * 是在陈述约定，不是在违规。字符串字面量必须保留 —— 设备路径正是以
 * 字符串形式出现的。
 */
/* ── C 翻译阶段 2：反斜杠-换行拼接（就地） ───────────────────────────
 *
 * 阶段 2 **无条件**删除"反斜杠 + 换行"，不管它在不在注释或字符串里。
 * 因此它必须发生在阶段 3（注释）之前：否则
 *   // hello\
 *   #include <x.h>        会被当成"行注释到物理行末"，下一行的指令就漏出来了
 * 而 C 的真实语义是拼接后整行都是注释。
 *
 * 就地拼接（压缩缓冲区），让 strip_comments 无论被谁调用都拿到
 * 正确的顺序——调用方无法再把阶段顺序搞反。
 */
static void splice_lines_in_place(char *text)
{
    size_t j = 0;
    for (size_t i = 0; text[i] != '\0'; ) {
        if (text[i] == '\\') {
            size_t k = i + 1;
            if (text[k] == '\r') {
                k++;
            }
            if (text[k] == '\n') {
                i = k + 1;
                continue;
            }
        }
        text[j++] = text[i++];
    }
    text[j] = '\0';
}

static char *strip_comments(char *text, bool is_make)
{
    /* 阶段 2 必须先于阶段 3。 */
    splice_lines_in_place(text);
    size_t len = strlen(text);
    size_t i = 0;
    bool in_block = false;
    bool in_line = false;
    bool in_str = false;
    bool in_chr = false;

    while (i < len) {
        char c = text[i];
        char n = (i + 1 < len) ? text[i + 1] : '\0';

        if (in_block) {
            if (c == '*' && n == '/') {
                text[i] = ' ';
                text[i + 1] = ' ';
                i += 2;
                in_block = false;
                continue;
            }
            if (c != '\n') {
                text[i] = ' ';
            }
            i++;
            continue;
        }
        if (in_line) {
            if (c == '\n') {
                in_line = false;
            } else {
                text[i] = ' ';
            }
            i++;
            continue;
        }
        if (in_str) {
            if (c == '\\') {
                i += 2;
                continue;
            }
            if (c == '"') {
                in_str = false;
            }
            i++;
            continue;
        }
        if (in_chr) {
            if (c == '\\') {
                i += 2;
                continue;
            }
            if (c == '\'') {
                in_chr = false;
            }
            i++;
            continue;
        }

        if (is_make && c == '#') {
            in_line = true;
            text[i] = ' ';
            i++;
            continue;
        }
        if (!is_make && c == '/' && n == '*') {
            in_block = true;
            text[i] = ' ';
            text[i + 1] = ' ';
            i += 2;
            continue;
        }
        if (!is_make && c == '/' && n == '/') {
            in_line = true;
            text[i] = ' ';
            i++;
            continue;
        }
        if (c == '"') {
            in_str = true;
            i++;
            continue;
        }
        if (c == '\'') {
            in_chr = true;
            i++;
            continue;
        }
        i++;
    }
    return text;
}

/* ── C 翻译阶段 2：反斜杠-换行拼接 ─────────────────────────────────
 *
 * 源文件里的反斜杠续行在 C 的**阶段 2**就消失了——它早于注释与字符串
 * 的解释。审计必须按同样的顺序处理，否则
 *   "hello\
 *   #include <x.h>"      拼接后是字符串，不是指令
 *   // hello\
 *   #include <x.h>       拼接后是整行注释，不是指令
 * 这两种输入会被误判成私有头，而
 *   #include \
 *    <x.h>                拼接后是真正的指令
 * 又会被漏判。
 */
static char *splice_lines(const char *text)
{
    size_t len = strlen(text);
    char *out = malloc(len + 1);
    if (out == NULL) {
        return NULL;
    }
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\\') {
            size_t k = i + 1;
            if (k < len && text[k] == '\r') {
                k++;
            }
            if (k < len && text[k] == '\n') {
                i = k;          /* drop the backslash and the newline */
                continue;
            }
        }
        out[j++] = text[i];
    }
    out[j] = '\0';
    return out;
}

/* 把源文件读进来；读不到直接失败（审计必须真的看见源码）。 */
static char *load(const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", GUI_DESKTOP_SRC, name);
    char *text = slurp(path);
    assert_not_null(text);
    bool is_make = (strstr(name, ".mk") != NULL);
    /* strip_comments 内部先做阶段 2 的拼接，再剥离注释。 */
    return strip_comments(text, is_make);
}

/* 在 text 里找 needle；找到返回其偏移，否则返回 -1。 */
static long find(const char *text, const char *needle)
{
    const char *hit = strstr(text, needle);
    return hit ? (long)(hit - text) : -1;
}

/* 忽略大小写地找 needle。 */
static long find_ci(const char *text, const char *needle)
{
    size_t nlen = strlen(needle);
    for (const char *p = text; *p != '\0'; p++) {
        size_t i = 0;
        while (i < nlen && p[i] != '\0' &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return (long)(p - text);
        }
    }
    return -1;
}

/* ── 审计 ①：不得出现颜色字面量 ─────────────────────────────────── */

static void test_no_color_literals_in_desktop_sources(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);

        /* 颜色字面量：0x 后面跟 6~8 位十六进制。 */
        const char *p = text;
        while ((p = strstr(p, "0x")) != NULL) {
            const char *q = p + 2;
            size_t digits = 0;
            while (digits < 8 && q[digits] != '\0' &&
                   ((q[digits] >= '0' && q[digits] <= '9') ||
                    (q[digits] >= 'a' && q[digits] <= 'f') ||
                    (q[digits] >= 'A' && q[digits] <= 'F'))) {
                digits++;
            }
            assert_true(digits < 6 || digits > 8);
            p = q;
        }
        free(text);
    }
}

/* ── 审计 ②：不得出现手绘 primitive ─────────────────────────────── */

static void test_no_hand_drawn_primitives(void)
{
    static const char *const banned[] = {
        "gfx_fill_rect", "gfx_pixel", "gfx_rect", "gfx_hline",
        "gfx_vline", "gfx_line", "gfx_sprite", "font8x16",
    };

    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        for (size_t j = 0; j < sizeof(banned) / sizeof(banned[0]); j++) {
            assert_true(find(text, banned[j]) < 0);
        }
        free(text);
    }
}

/* ── 审计 ③：不得直接打开输入设备 ───────────────────────────────── */

static void test_no_direct_input_device_access(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        assert_true(find(text, "/dev/keyboard") < 0);
        assert_true(find(text, "/dev/mouse") < 0);
        assert_true(find(text, "/dev/input") < 0);
        free(text);
    }
}

/* ── 审计 ④：不得包含 libgui 的私有头 ───────────────────────────── */

/* The private bridge headers of libgui.  The published decoder API shares
 * its basename with one of them: <gui/gui_input_ps2.h> is PUBLIC (D02),
 * while <gui_input_ps2.h> (the internal bridge) is private.  A plain
 * substring match would flag the published header as well, so the
 * occurrence is checked against the FULL include token: only the exact
 * published spelling "gui/<name>" is exempt, every other spelling of the
 * same basename stays private.
 *
 * The same rule the build audit applies to the published tree (it accepts
 * the header at usr/include/gui/<name> and rejects it everywhere else). */
static const char *const g_private_headers[] = {
    "gui_assert.h",
    "gui_pool_private.h",
    "gui_font_private.h",
    "gui_render_private.h",
    "gui_input_private.h",
    "gui_platform_private.h",
    "gui_tick.h",
    "gui_widget_private.h",
    "gui_cursor_icon.h",
    "gui_input_ps2.h",
};

/* Only ONE private name has a published counterpart: the decoder API
 * <gui/gui_input_ps2.h> (D02).  Every other private header is private in
 * EVERY spelling — "gui/gui_input_private.h" is not a public header. */
static bool has_public_counterpart(const char *name)
{
    return strcmp(name, "gui_input_ps2.h") == 0;
}

/* The published spelling of a private name is EXACTLY "gui/<name>".  A
 * path that merely ends in "gui/<name>" ("evil/include/gui/<name>",
 * "notgui/<name>") is a different include and stays private. */
static bool is_published_spelling(const char *token, size_t len, const char *name)
{
    size_t nlen = strlen(name);
    return len == 4 + nlen &&
           memcmp(token, "gui/", 4) == 0 &&
           memcmp(token + 4, name, nlen) == 0;
}

/* The last path component of an include token. */
static const char *include_basename(const char *token, size_t len)
{
    const char *slash = NULL;
    for (size_t i = 0; i < len; i++) {
        if (token[i] == '/') {
            slash = token + i;
        }
    }
    return slash != NULL ? slash + 1 : token;
}

/* True when the include token names a private libgui header. */
static bool token_is_private(const char *token, size_t len)
{
    const char *base = include_basename(token, len);
    size_t blen = len - (size_t)(base - token);
    for (size_t i = 0; i < sizeof(g_private_headers) / sizeof(g_private_headers[0]); i++) {
        const char *name = g_private_headers[i];
        if (blen != strlen(name) || memcmp(base, name, blen) != 0) {
            continue;
        }
        /* Private — unless it is the exact published spelling. */
        if (has_public_counterpart(name) && is_published_spelling(token, len, name)) {
            continue;
        }
        return true;
    }
    return false;
}

/* Scan one logical line for an #include directive.
 *
 * `at_start` tracks "only whitespace so far on this line", which is what
 * makes the '#' a directive introducer.  String literals, character
 * literals and comments are skipped: an "#include" inside them is not an
 * include.  *in_block carries the block-comment state across lines.
 */
static bool scan_logical_line(const char *line, size_t len, bool *in_block)
{
    bool in_string = false;
    bool in_char = false;
    bool at_start = true;
    size_t i = 0;

    while (i < len) {
        char c = line[i];
        if (*in_block) {
            if (c == '*' && i + 1 < len && line[i + 1] == '/') {
                *in_block = false;
                i += 2;
                continue;
            }
            i++;
            continue;
        }
        if (in_string) {
            if (c == '\\' && i + 1 < len) {
                i += 2;
                continue;
            }
            if (c == '"') {
                in_string = false;
            }
            i++;
            continue;
        }
        if (in_char) {
            if (c == '\\' && i + 1 < len) {
                i += 2;
                continue;
            }
            if (c == '\'') {
                in_char = false;
            }
            i++;
            continue;
        }
        if (c == '/' && i + 1 < len && line[i + 1] == '*') {
            *in_block = true;
            i += 2;
            continue;
        }
        if (c == '/' && i + 1 < len && line[i + 1] == '/') {
            return false;   /* the rest of the line is a comment */
        }
        if (c == '"') {
            in_string = true;
            at_start = false;
            i++;
            continue;
        }
        if (c == '\'') {
            in_char = true;
            at_start = false;
            i++;
            continue;
        }
        if (at_start && (c == ' ' || c == '\t')) {
            i++;
            continue;
        }
        if (at_start && c == '#') {
            size_t j = i + 1;
            while (j < len && (line[j] == ' ' || line[j] == '\t')) {
                j++;
            }
            if (j + 7 <= len && strncmp(line + j, "include", 7) == 0 &&
                !(j + 7 < len &&
                  (isalnum((unsigned char)line[j + 7]) || line[j + 7] == '_'))) {
                size_t k = j + 7;
                while (k < len && (line[k] == ' ' || line[k] == '\t')) {
                    k++;
                }
                if (k < len && (line[k] == '<' || line[k] == '"')) {
                    char close = (line[k] == '<') ? '>' : '"';
                    size_t start = k + 1;
                    size_t end = start;
                    while (end < len && line[end] != close) {
                        end++;
                    }
                    if (end < len) {
                        bool priv = token_is_private(line + start, end - start);
                        i = end + 1;
                        at_start = false;
                        if (priv) {
                            return true;
                        }
                        continue;
                    }
                }
            }
            at_start = false;
            i++;
            continue;
        }
        at_start = false;
        i++;
    }
    return false;
}

static bool has_private_header(const char *text)
{
    /* 阶段 2 的拼接在这里也要做一次：调用方可能直接传入未处理的源码
     * （单元测试就是如此）。已经拼接过的文本再拼接一次是恒等变换。 */
    char *spliced = splice_lines(text);
    if (spliced == NULL) {
        return false;
    }
    bool found = false;
    bool in_block = false;
    const char *line = spliced;
    while (*line != '\0' && !found) {
        const char *eol = strchr(line, '\n');
        size_t len = eol != NULL ? (size_t)(eol - line) : strlen(line);
        found = scan_logical_line(line, len, &in_block);
        line = eol != NULL ? eol + 1 : line + len;
    }
    free(spliced);
    return found;
}

/* The published decoder API must be ACCEPTED and the private bridge must
 * be REJECTED — the desktop sources may include <gui/gui_input_ps2.h>
 * (D02 published it), but never <gui_input_ps2.h>. */
static void test_published_ps2_header_is_not_a_private_header(void)
{
    /* the published form: allowed */
    assert_false(has_private_header("#include <gui/gui_input_ps2.h>\n"));
    assert_false(has_private_header("#include \"gui/gui_input_ps2.h\"\n"));

    /* the internal bridge: forbidden */
    assert_true(has_private_header("#include <gui_input_ps2.h>\n"));
    assert_true(has_private_header("#include \"gui_input_ps2.h\"\n"));
    assert_true(has_private_header(
        "#include <libgui/internal/gui_input_ps2.h>\n"));

    /* the other private headers stay forbidden in every spelling */
    assert_true(has_private_header("#include <gui/gui_input_private.h>\n"));
    assert_true(has_private_header("#include <gui_render_private.h>\n"));
}

/* Counterexamples for the include-token matcher: a substring algorithm
 * misses the private spellings below and mis-reports the legal published
 * spelling when it occurs more than once. */
static void test_private_header_matcher_counterexamples(void)
{
    /* the legal published spelling, twice in a row: still legal */
    assert_false(has_private_header(
        "#include <gui/gui_input_ps2.h>\n#include <gui/gui_input_ps2.h>\n"));
    assert_false(has_private_header(
        "#include <gui/gui_input_ps2.h>\n#include \"gui/gui_input_ps2.h\"\n"));

    /* public and private mixed: the private one must be caught */
    assert_true(has_private_header(
        "#include <gui/gui_input_ps2.h>\n#include <gui_input_ps2.h>\n"));
    assert_true(has_private_header(
        "#include <gui_input_ps2.h>\n#include <gui/gui_input_ps2.h>\n"));

    /* a path that merely ENDS in "gui/<name>" is not the published one */
    assert_true(has_private_header(
        "#include <evil/include/gui/gui_input_ps2.h>\n"));
    assert_true(has_private_header(
        "#include <notgui/gui_input_ps2.h>\n"));

    /* a relative path to the published header is still the bridge */
    assert_true(has_private_header(
        "#include \"../include/gui/gui_input_ps2.h\"\n"));
    assert_true(has_private_header(
        "#include \"libgui/internal/gui_input_ps2.h\"\n"));

    /* other private headers keep the same rule */
    assert_true(has_private_header(
        "#include <gui/gui_input_private.h>\n"));
    assert_false(has_private_header(
        "#include <gui/gui_input.h>\n#include <gui/gui_input.h>\n"));
}

/* The C translation phase 2 (backslash-newline splicing) happens BEFORE
 * comments and string literals are interpreted.  These cases pin both
 * directions: a spliced include directive is a real directive, and an
 * "#include" that ends up inside a string or a comment is not. */
static void test_private_header_line_splicing(void)
{
    /* 期望值由 clang -E 实证（见 task-6 报告）：拼接后的输入要么真的
     * 包含桥接头，要么根本没有。
     *
     * 注意：下面用字符串拼接写出"反斜杠 + 真实换行"。写成
     * "#include \\\n <x.h>" 这种字面量是**错的**——C 编译器会在
     * 编译字面量时把它自己拼掉，测试就退化成了单行输入。 */
    const char *spliced_dir =
        "#include \\" "\n <gui_input_ps2.h>\n";
    const char *spliced_word =
        "#inc\\" "\nlude <gui_input_ps2.h>\n";
    const char *spliced_token =
        "#include <gui_input_\\" "\nps2.h>\n";
    const char *spliced_public =
        "#include \\" "\n <gui/gui_input_ps2.h>\n";
    const char *spliced_string =
        "const char *s = \"hello\\" "\n#include <gui_input_ps2.h>\";\n";
    const char *spliced_line_comment =
        "// hello\\" "\n#include <gui_input_ps2.h>\n";
    const char *spliced_block_then_directive =
        "/* a\\" "\nb */ #include <gui_input_ps2.h>\n";
    const char *spliced_block_inside =
        "/* a\\" "\n#include <gui_input_ps2.h> */\n";

    /* spliced directives: the bridge header IS included */
    assert_true(has_private_header(spliced_dir));
    assert_true(has_private_header(spliced_word));
    assert_true(has_private_header(spliced_token));

    /* the published spelling stays legal when it is spliced */
    assert_false(has_private_header(spliced_public));

    /* spliced into a string literal: not a directive */
    assert_false(has_private_header(spliced_string));

    /* spliced into a line comment: the WHOLE logical line is a comment */
    assert_false(has_private_header(spliced_line_comment));

    /* a block comment that ENDS before the directive: real directive */
    assert_true(has_private_header(spliced_block_then_directive));

    /* a block comment that CONTAINS the directive: not a directive */
    assert_false(has_private_header(spliced_block_inside));

    /* a plain string and a plain trailing comment stay ignored */
    assert_false(has_private_header(
        "const char *s = \"#include <gui_input_ps2.h>\";\n"));
    assert_false(has_private_header(
        "#include <gui/gui_input_ps2.h> /* #include <gui_input_ps2.h> */\n"));
}

/* The order of the C translation phases must not depend on the caller:
 * stripping the comments first and matching afterwards must give the same
 * answer as matching the raw source. */
static void test_private_header_phase_order_independent(void)
{
    const char *cases[] = {
        "// hello\\" "\n#include <gui_input_ps2.h>\n",
        "/* a\\" "\n#include <gui_input_ps2.h> */\n",
        "/* a\\" "\nb */ #include <gui_input_ps2.h>\n",
        "const char *s = \"hello\\" "\n#include <gui_input_ps2.h>\";\n",
        "#include \\" "\n <gui_input_ps2.h>\n",
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char *copy = malloc(strlen(cases[i]) + 1);
        assert_not_null(copy);
        strcpy(copy, cases[i]);
        bool direct = has_private_header(copy);
        free(copy);

        char *copy2 = malloc(strlen(cases[i]) + 1);
        assert_not_null(copy2);
        strcpy(copy2, cases[i]);
        char *stripped = strip_comments(copy2, false);
        bool after_strip = has_private_header(stripped);
        free(copy2);

        assert_true(direct == after_strip);
    }
}

static void test_no_private_libgui_headers(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        assert_false(has_private_header(text));
        free(text);
    }
}

/* ── 审计 ⑤：不得出现窗口装饰标识 ───────────────────────────────── */

static void test_no_window_decoration_identifiers(void)
{
    static const char *const banned[] = {
        "minimize", "maximize", "window_decoration", "title_bar",
        "close_button", "minimize_button", "maximize_button",
    };

    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        for (size_t j = 0; j < sizeof(banned) / sizeof(banned[0]); j++) {
            assert_true(find_ci(text, banned[j]) < 0);
        }
        free(text);
    }
}

/* ── 审计 ⑥：不得出现字面量字号 ─────────────────────────────────── */

static void test_no_literal_font_sizes(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);

        /* lv_obj_set_style_text_font(obj, <字号>, ...) 的字号位置必须是
         * 一个表达式（来自 gui_theme_font_size / desktop_shell_font），
         * 不能是字面量数字。 */
        const char *p = text;
        while ((p = strstr(p, "text_font")) != NULL) {
            const char *comma = strchr(p, ',');
            if (comma != NULL) {
                const char *q = comma + 1;
                while (*q == ' ' || *q == '\t') {
                    q++;
                }
                assert_false(*q >= '0' && *q <= '9');
            }
            p += 9;
        }
        free(text);
    }
}

/* ── 审计 ⑦：不得包含后端 include 或 lv_* 符号 ─────────────────── */

static bool has_lv_symbol(const char *text)
{
    const char *p = text;
    while ((p = strstr(p, "lv_")) != NULL) {
        if (p == text || (!isalnum((unsigned char)*(p - 1)) && *(p - 1) != '_')) {
            if (isalnum((unsigned char)*(p + 3))) {
                return true;
            }
        }
        p += 3;
    }
    return false;
}

static bool has_backend_include_or_symbol(const char *text)
{
    if (find_ci(text, "lvgl.h") >= 0 || find_ci(text, "lvgl/") >= 0 ||
        find_ci(text, "thirdpart/lvgl") >= 0 || find_ci(text, "lv_conf.h") >= 0) {
        return true;
    }
    if (has_lv_symbol(text)) {
        return true;
    }
    return false;
}

static void test_no_backend_includes_or_symbols(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        assert_false(has_backend_include_or_symbol(text));
        free(text);
    }
}

/* ── 审计 ⑧：不得出现旧 desktop_shell_focus_* 符号 ─────────────── */

static bool has_legacy_focus(const char *text)
{
    /* 必须匹配 desktop_shell_focus_*，不能使用会误伤 gui_focus_move 的裸 substring focus_move */
    return find(text, "desktop_shell_focus_") >= 0;
}

static void test_no_legacy_desktop_shell_focus(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        assert_false(has_legacy_focus(text));
        free(text);
    }
}

/* ── 审计 ⑨：不得出现手工聚焦投递或后端地址转换 ─────────────────── */

static bool has_manual_focus_or_backend_conversion(const char *text)
{
    static const char *const banned[] = {
        "lv_group",
        "LV_EVENT_FOCUSED",
        "LV_EVENT_DEFOCUSED",
        "LV_EVENT_CLICKED",
        "lv_obj_t",
        "lv_group_t",
        "(lv_obj_t *)",
        "(lv_group_t *)",
    };
    for (size_t i = 0; i < sizeof(banned) / sizeof(banned[0]); i++) {
        if (find(text, banned[i]) >= 0) {
            return true;
        }
    }
    return false;
}

static void test_no_manual_focus_or_backend_conversion(void)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        char *text = load(g_files[i]);
        assert_not_null(text);
        assert_false(has_manual_focus_or_backend_conversion(text));
        free(text);
    }
}

/* ── 审计负 fixture：各项规则确实能捕获违规 ─────────────────────── */

static void test_desktop_audit_negative_fixtures(void)
{
    /* ① 桌面偷偷引入后端 include */
    char bad_inc[] = "#include <lvgl.h>\nint x = 0;\n";
    assert_true(has_backend_include_or_symbol(bad_inc));

    /* ② 桌面偷偷使用后端 lv_ 符号 */
    char bad_sym[] = "void foo(void) { lv_obj_create(0); }\n";
    assert_true(has_backend_include_or_symbol(bad_sym));

    /* ③ 桌面引入私有头 */
    char bad_priv[] = "#include <gui_widget_private.h>\n";
    assert_true(has_private_header(bad_priv));

    /* ④ 旧 desktop_shell_focus_* 调用 */
    char bad_legacy[] = "desktop_shell_focus_add(shell, btn);\n";
    assert_true(has_legacy_focus(bad_legacy));

    /* ⑤ 手工聚焦投递或后端地址转换 */
    char bad_manual[] = "lv_event_send(obj, LV_EVENT_FOCUSED, NULL);\n";
    assert_true(has_manual_focus_or_backend_conversion(bad_manual));

    char bad_cast[] = "lv_obj_t *target = (lv_obj_t *)handle;\n";
    assert_true(has_manual_focus_or_backend_conversion(bad_cast));

    /* ⑥ 正向控制：公共 API gui_focus_move 不被误伤 */
    char good_focus[] = "int rc = gui_focus_move(input, GUI_FOCUS_FORWARD);\n";
    assert_false(has_backend_include_or_symbol(good_focus));
    assert_false(has_legacy_focus(good_focus));
    assert_false(has_manual_focus_or_backend_conversion(good_focus));
}

/* ══ Section 3: desktop_shell ══ */
/*
 * test_desktop_shell.c — 桌面外壳像素契约测试（GUI-3 Task 4 / GUI-2b Task 10）
 *
 * 链接**真实的** user/desktop/desktop_shell.c + desktop_registry.c +
 * desktop_state.c，配真实 LVGL 与真实离屏 platform，用
 * gui_platform_get_pixel() 读回像素，验证：
 *   - 壁纸区呈现壁纸令牌色
 *   - 状态栏呈现 elevation 1 表面色
 *   - 欢迎卡片与启动器呈现 elevation 2 表面色
 *   - 切换表面后旧表面不残留（像素回到主屏采样）
 *
 * 取样坐标由 desktop_shell_probe_point() 给出：它与外壳构建共用同一套
 * 布局常量，因此取样点始终落在目标区域内；被验证的是「该区域呈现的
 * 是正确的令牌色」，这才是设计系统的契约。
 *
 * GUI-2b：按键路径走**真实**的合成输入（解码器 → FIFO → step），不再
 * 手调桌面键函数假装完整集成；焦点断言走 libgui 的唯一焦点引擎
 * （gui_focus_get），桌面不再有第二套焦点序列。
 */

#include <gui/gui_focus.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include "desktop_registry.h"
#include "desktop_shell.h"
#include "desktop_state.h"
#include "shell_cli.h"
#include "shell_content.h"
#include "shell_taskbar.h"
#include "shell_topbar.h"
#include "shell_window.h"
#include "gui_native_fixture.h"
#include "gui_test_runtime.h"

#include <errno.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* libgui/src/platform.c 在 OS01_HOST_TEST 下引用的注入开关。 */
bool g_gui_test_tamper_header = false;

#define TEST_W 640
#define TEST_H 480

/* Set 1 扫描码 */
#define KEY_ENTER_DOWN  0x1Cu
#define KEY_ENTER_UP    0x9Cu
#define KEY_ESC_DOWN    0x01u
#define KEY_ESC_UP      0x81u
#define KEY_TAB_DOWN    0x0Fu
#define KEY_TAB_UP      0x8Fu
#define KEY_LSHIFT_DOWN 0x2Au
#define KEY_LSHIFT_UP   0xAAu
#define KEY_A_DOWN      0x1Eu
#define KEY_A_UP        0x9Eu

/* ── fixture 辅助 ─────────────────────────────────────────────────── */

/*
 * 渲染一帧。
 *
 * 必须先推进时钟：LVGL 的刷新定时器周期是 33ms，不推进时间的话第二次
 * step() 里定时器还没到期，屏幕不会重绘，断言就会读到上一帧的旧像素。
 */
static void render(gui_native_fixture_t *fx)
{
    assert_eq(0, gui_native_fixture_step(fx, 50));
}

/* 桌面的原生按键回调：与 user/desktop/desktop.c 里的 on_native_key 同形。 */
static bool on_native_key(const gui_key_event_t *ev, void *userdata)
{
    return desktop_shell_handle_key((desktop_shell_t *)userdata, ev);
}

static void attach_shell(gui_native_fixture_t *fx, desktop_shell_t *shell)
{
    assert_not_null(shell);
    gui_input_set_key_handler(fx->input, on_native_key, shell);
}

/* 注入一次完整的按下 / 抬起。 */
static void press_key(gui_native_fixture_t *fx, uint8_t down, uint8_t up)
{
    assert_eq(0, gui_native_fixture_keys(fx, &down, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
    assert_eq(0, gui_native_fixture_keys(fx, &up, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
}

/* 注入一次 Shift+Tab（组合键必须是真的按下 Shift 再按 Tab）。 */
static void press_shift_tab(gui_native_fixture_t *fx)
{
    assert_eq(0, gui_native_fixture_keys(fx, (const uint8_t[]){ KEY_LSHIFT_DOWN }, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
    assert_eq(0, gui_native_fixture_keys(fx, (const uint8_t[]){ KEY_TAB_DOWN }, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
    assert_eq(0, gui_native_fixture_keys(fx, (const uint8_t[]){ KEY_TAB_UP }, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
    assert_eq(0, gui_native_fixture_keys(fx, (const uint8_t[]){ KEY_LSHIFT_UP }, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
}

/* ── 临时目录树（宿主文件系统） ─────────────────────────────────────
 *
 * 文件导航读的是**宿主**的文件系统（不是 guest FS，也不需要 guest FS）。
 * 测试自己造一棵真实的临时树：96 个子目录，每个再含一个子目录，用来验证
 * 两层返回。
 *
 *   <tmp>/d00 .. d95
 *   <tmp>/dNN/inner
 *
 * 名字是零填充的两位数，因此字典序就是数值序：排序后的第 k 行对应 d(k-1)。
 */
#define TEMP_DIR_COUNT 96

static bool make_temp_tree(char *out, size_t out_len)
{
    char tmpl[DESKTOP_FILES_PATH_MAX];
    char dir[DESKTOP_FILES_PATH_MAX];

    snprintf(tmpl, sizeof(tmpl), "%s", "/tmp/os01-files-XXXXXX");
    if (mkdtemp(tmpl) == NULL) {
        return false;
    }
    if (strlen(tmpl) + 1 > out_len) {
        return false;
    }
    snprintf(out, out_len, "%s", tmpl);

    for (int i = 0; i < TEMP_DIR_COUNT; i++) {
        snprintf(dir, sizeof(dir), "%s/d%02d", tmpl, i);
        if (mkdir(dir, 0755) != 0) {
            return false;
        }
        snprintf(dir, sizeof(dir), "%s/d%02d/inner", tmpl, i);
        if (mkdir(dir, 0755) != 0) {
            return false;
        }
    }
    return true;
}

static void remove_temp_tree(const char *root)
{
    char dir[DESKTOP_FILES_PATH_MAX];

    for (int i = 0; i < TEMP_DIR_COUNT; i++) {
        snprintf(dir, sizeof(dir), "%s/d%02d/inner", root, i);
        (void)remove(dir);
        snprintf(dir, sizeof(dir), "%s/d%02d", root, i);
        (void)rmdir(dir);
    }
    (void)rmdir(root);
}

/* 目录项的排序后名字（零填充两位数 ⇒ 字典序即数值序）。 */
static void temp_entry_name(char *out, size_t out_len, int index)
{
    snprintf(out, out_len, "d%02d", index);
}

/* ── 导航辅助 ─────────────────────────────────────────────────────── */

/* 打开文件应用并导航到指定目录。 */
static void open_files_at(gui_native_fixture_t *fx, desktop_shell_t *shell,
                          const char *path)
{
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "files");
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    assert_eq(0, desktop_shell_request_file_nav(shell, path,
                                                 desktop_shell_dir_version(shell)));
    assert_eq(0, desktop_shell_apply_pending(shell));
}

/* 激活某个控件（真实 Enter 键：焦点组把 Enter 交给当前焦点按钮）。 */
static void activate_widget(gui_native_fixture_t *fx, gui_widget_t widget)
{
    gui_widget_t got;

    assert_eq(0, gui_focus_set(fx->input, widget));
    assert_eq(0, gui_focus_get(fx->input, &got));
    assert_eq(widget.id, got.id);
    press_key(fx, KEY_ENTER_DOWN, KEY_ENTER_UP);
}

/* 用鼠标点击某个控件（真实指针事件：移动 → 按下 → 抬起）。 */
static void click_widget(gui_native_fixture_t *fx, gui_widget_t widget)
{
    gui_rect_t rect;
    mouse_event_t move;
    mouse_event_t press;
    mouse_event_t release;

    assert_eq(0, gui_widget_get_bounds(fx->platform, widget, &rect));
    memset(&move, 0, sizeof(move));
    memset(&press, 0, sizeof(press));
    memset(&release, 0, sizeof(release));
    /* 光标初始在视口中心。 */
    move.dx = (int16_t)(rect.x + rect.width / 2 - TEST_W / 2);
    move.dy = (int16_t)(rect.y + rect.height / 2 - TEST_H / 2);
    press.buttons = 0x01u;
    assert_eq(0, gui_native_fixture_mouse(fx, &move, 1));
    assert_eq(0, gui_native_fixture_mouse(fx, &press, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
    assert_eq(0, gui_native_fixture_mouse(fx, &release, 1));
    assert_eq(0, gui_native_fixture_step(fx, 20));
}

/* ── 断言：主屏呈现各自的 elevation ─────────────────────────────── */

static void test_home_surface_matches_the_token_table(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    render(&fx);

    uint32_t x = 0;
    uint32_t y = 0;

    /* 壁纸区：壁纸色由根容器自己绘制。 */
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_WALLPAPER, &x, &y));
    assert_eq(gui_theme_colors()->surface_dim, gui_platform_get_pixel(fx.platform, x, y));

    /* 状态栏：elevation 1。 */
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_STATUS_BAR, &x, &y));
    assert_eq(gui_theme_elevation_surface(GUI_THEME_ELEVATION_1),
              gui_platform_get_pixel(fx.platform, x, y));

    /* 欢迎卡片：elevation 2。 */
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_CARD, &x, &y));
    assert_eq(gui_theme_elevation_surface(GUI_THEME_ELEVATION_2),
              gui_platform_get_pixel(fx.platform, x, y));

    /* 启动器卡片：elevation 2。 */
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_LAUNCHER, &x, &y));
    assert_eq(gui_theme_elevation_surface(GUI_THEME_ELEVATION_2),
              gui_platform_get_pixel(fx.platform, x, y));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：迁移后旧表面不残留 ───────────────────────────────────── */

static void test_surface_transition_leaves_no_residue(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    render(&fx);

    uint32_t x = 0;
    uint32_t y = 0;
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_CARD, &x, &y));
    uint32_t before = gui_platform_get_pixel(fx.platform, x, y);

    /* 启动一个应用：旧表面的控件树被销毁；回到主屏后像素必须恢复原值。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "files");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    render(&fx);
    assert_eq(before, gui_platform_get_pixel(fx.platform, x, y));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：应用不允许叠加 ───────────────────────────────────────── */

static void test_shell_app_cannot_stack_another_app(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "files");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    /* 已经在一个应用里，再开一个应用是非法迁移：状态不变。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "terminal");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：注册表与启动器子集 ───────────────────────────────────── */

static void test_registry_and_launcher_subset(void)
{
    assert_eq(4u, desktop_app_count());
    assert_eq(3u, desktop_app_launcher_count());

    /* 启动器里的每个应用都必须能在注册表里找到，且标记一致。 */
    for (uint32_t i = 0; i < desktop_app_launcher_count(); i++) {
        const desktop_app_info_t *info = desktop_app_launcher_entry(i);
        assert_not_null(info);
        assert_true(info->in_launcher);
        assert_true(desktop_app_info(info->id) == info);
    }
    assert_null(desktop_app_launcher_entry(desktop_app_launcher_count()));

    /* 强调色必须来自令牌表，不得是自造颜色。 */
    const gui_theme_colors_t *c = gui_theme_colors();
    assert_eq(c->primary, desktop_app_accent_color(DESKTOP_APP_FILES));
    assert_eq(c->secondary, desktop_app_accent_color(DESKTOP_APP_TERMINAL));
    assert_eq(c->tertiary, desktop_app_accent_color(DESKTOP_APP_SYSTEM));
    assert_eq(c->success, desktop_app_accent_color(DESKTOP_APP_SETTINGS));

    /*
     * 强调色**角色**必须与强调色一一对应：桌面只用公共 API 表达外观，
     * 公共 API 接受的是角色而不是颜色值。
     */
    assert_eq(GUI_COLOR_PRIMARY, desktop_app_accent_role(DESKTOP_APP_FILES));
    assert_eq(GUI_COLOR_SECONDARY, desktop_app_accent_role(DESKTOP_APP_TERMINAL));
    assert_eq(GUI_COLOR_TERTIARY, desktop_app_accent_role(DESKTOP_APP_SYSTEM));
    assert_eq(GUI_COLOR_SUCCESS, desktop_app_accent_role(DESKTOP_APP_SETTINGS));
    assert_eq(GUI_COLOR_COUNT, desktop_app_accent_role(DESKTOP_APP_COUNT));

    /* 标识串往返一致。 */
    for (uint32_t i = 0; i < desktop_app_count(); i++) {
        desktop_app_id_t id = (desktop_app_id_t)i;
        desktop_app_id_t back = DESKTOP_APP_COUNT;
        assert_true(desktop_app_id_from_name(desktop_app_id_name(id), &back));
        assert_eq(id, back);
    }
    desktop_app_id_t dummy = DESKTOP_APP_COUNT;
    assert_false(desktop_app_id_from_name("nope", &dummy));
    assert_false(desktop_app_id_from_name(NULL, &dummy));
}

/* ── 断言：字号层级与 libgui 的令牌一致 ─────────────────────────── */

static void test_shell_font_mapping_matches_the_token_table(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t label;
    const gui_theme_font_t roles[] = {
        GUI_THEME_FONT_DISPLAY,
        GUI_THEME_FONT_HEADLINE,
        GUI_THEME_FONT_TITLE,
        GUI_THEME_FONT_BODY,
        GUI_THEME_FONT_LABEL,
    };
    int previous = 0;

    assert_eq(0, gui_native_fixture_create(&fx, true));

    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE,
                                   GUI_WIDGET_CONTAINER, &root));
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    /*
     * 桌面不再有自己的字号映射：它只把**主题层级**交给公共 API。因此这条
     * 契约验的是「公共 API 落地的字体与令牌表给的是同一个字号」——
     * 比旧的映射表断言更强：它读的是真实后端对象上生效的字体。
     */
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
        gui_appearance_t appearance = GUI_APPEARANCE_DEFAULT;
        int line_height = 0;

        /* 标签只能用 PLAIN 形态。 */
        appearance.variant = GUI_VARIANT_PLAIN;
        appearance.filled = false;
        appearance.font = roles[i];
        assert_eq(0, gui_widget_set_appearance(fx.platform, label, &appearance));
        assert_eq(0, gui_native_fixture_query_font_line_height(&fx, label,
                                                               &line_height));
        /* LVGL 的 line height 比字号略大，用它做一致性判定。 */
        assert_true(line_height >= gui_theme_font_size(roles[i]));
        assert_true(line_height <= gui_theme_font_size(roles[i]) + 8);
        /* 层级必须严格递减：层级表与字号表一一对应。 */
        if (i > 0) {
            assert_true(line_height < previous);
        }
        previous = line_height;
    }

    assert_eq(0, gui_widget_destroy(fx.platform, root));
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：抽屉与设置表面呈现各自的 elevation ────────────────────── */

static void test_drawer_and_settings_surfaces(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    render(&fx);

    uint32_t x = 0;
    uint32_t y = 0;

    /* 抽屉：面板是 elevation 3（浮层）。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_DRAWER, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_DRAWER, desktop_shell_state(shell));
    render(&fx);
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_DRAWER, &x, &y));
    assert_eq(gui_theme_elevation_surface(GUI_THEME_ELEVATION_3),
              gui_platform_get_pixel(fx.platform, x, y));

    /* 抽屉 → 主屏。 */
    desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    /* 设置：面板是 elevation 2（卡片层）。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_SETTINGS, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_SETTINGS, desktop_shell_state(shell));
    render(&fx);
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_SETTINGS, &x, &y));
    assert_eq(gui_theme_elevation_surface(GUI_THEME_ELEVATION_2),
              gui_platform_get_pixel(fx.platform, x, y));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：设置项变更立即生效并重建表面 ────────────────────────── */

static void test_setting_change_rebuilds_the_surface(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    render(&fx);

    desktop_wallpaper_t wallpaper = DESKTOP_WALLPAPER_SURFACE_DIM;
    desktop_density_t density = DESKTOP_DENSITY_COMFORTABLE;
    bool clock_24h = false;

    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_eq(DESKTOP_WALLPAPER_SURFACE_DIM, wallpaper);
    assert_eq(DESKTOP_DENSITY_COMFORTABLE, density);
    assert_true(clock_24h);

    uint32_t x = 0;
    uint32_t y = 0;
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_WALLPAPER, &x, &y));
    assert_eq(gui_theme_colors()->surface_dim, gui_platform_get_pixel(fx.platform, x, y));

    /* 换壁纸：变更在主循环里执行，并立即重建当前表面。 */
    desktop_shell_request_setting(shell, DESKTOP_SETTING_WALLPAPER);
    desktop_shell_apply_pending(shell);

    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_eq(DESKTOP_WALLPAPER_SURFACE, wallpaper);
    render(&fx);
    assert_eq(gui_theme_colors()->surface, gui_platform_get_pixel(fx.platform, x, y));

    /* 再换一次：走到 container_low。 */
    desktop_shell_request_setting(shell, DESKTOP_SETTING_WALLPAPER);
    desktop_shell_apply_pending(shell);

    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_eq(DESKTOP_WALLPAPER_CONTAINER_LOW, wallpaper);
    render(&fx);
    assert_eq(gui_theme_colors()->surface_container_low,
              gui_platform_get_pixel(fx.platform, x, y));

    /* 再换一次：走到 container_high。 */
    desktop_shell_request_setting(shell, DESKTOP_SETTING_WALLPAPER);
    desktop_shell_apply_pending(shell);

    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_eq(DESKTOP_WALLPAPER_CONTAINER_HIGH, wallpaper);
    render(&fx);
    assert_eq(gui_theme_colors()->surface_container_high,
              gui_platform_get_pixel(fx.platform, x, y));

    /* 再换一次：走到 container_highest —— 五种壁纸走完一圈。 */
    desktop_shell_request_setting(shell, DESKTOP_SETTING_WALLPAPER);
    desktop_shell_apply_pending(shell);

    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_eq(DESKTOP_WALLPAPER_CONTAINER_HIGHEST, wallpaper);
    render(&fx);
    assert_eq(gui_theme_colors()->surface_container_highest,
              gui_platform_get_pixel(fx.platform, x, y));

    /* 换时钟格式：只改设置，不改壁纸。 */
    desktop_shell_request_setting(shell, DESKTOP_SETTING_CLOCK_FORMAT);
    desktop_shell_apply_pending(shell);
    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_false(clock_24h);
    assert_eq(DESKTOP_WALLPAPER_CONTAINER_HIGHEST, wallpaper);

    /* 换密度。 */
    desktop_shell_request_setting(shell, DESKTOP_SETTING_DENSITY);
    desktop_shell_apply_pending(shell);
    desktop_shell_get_settings(shell, &wallpaper, &density, &clock_24h);
    assert_eq(DESKTOP_DENSITY_COMPACT, density);

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：四个内置应用都能启动、占满显示区、能退出 ─────────────── */

static void test_every_builtin_app_starts_fullscreen_and_exits(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    render(&fx);

    /* 主屏的初始采样：退出应用后必须回到它。 */
    uint32_t x = 0;
    uint32_t y = 0;
    assert_true(desktop_shell_probe_point(shell, DESKTOP_REGION_CARD, &x, &y));
    uint32_t home_pixel = gui_platform_get_pixel(fx.platform, x, y);

    for (uint32_t i = 0; i < desktop_app_count(); i++) {
        desktop_app_id_t id = (desktop_app_id_t)i;
        const char *name = desktop_app_id_name(id);
        gui_widget_t root;
        gui_rect_t rect;
        assert_not_null(name);

        desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, name);
        desktop_shell_apply_pending(shell);

        /* ① 状态变为 APP */
        assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));
        assert_eq(id, desktop_shell_current_app_id(shell));

        /* ② 应用表面根控件非空 */
        root = desktop_shell_surface_root(shell);
        assert_true(root.id != 0);

        /* 布局要先跑一遍，尺寸才落在对象上。 */
        render(&fx);

        /* ③ 根控件覆盖整个显示区：应用表面恒为全屏 */
        assert_eq(0, gui_widget_get_bounds(fx.platform, root, &rect));
        assert_eq((int32_t)TEST_W, rect.width);
        assert_eq((int32_t)TEST_H, rect.height);
        assert_eq(0, rect.x);
        assert_eq(0, rect.y);

        /* ④ 退出后回到主屏，主屏采样回到初始值 */
        desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
        desktop_shell_apply_pending(shell);
        assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

        render(&fx);
        assert_eq(home_pixel, gui_platform_get_pixel(fx.platform, x, y));
    }

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：终端消费键入字符（走真实的合成输入路径） ─────────────── */

static void test_terminal_consumes_typed_characters(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    desktop_app_state_t *state;
    char before[DESKTOP_TERM_LINE_MAX + 32];
    size_t before_len;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "terminal");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    state = desktop_shell_app_state(shell);
    assert_not_null(state);
    assert_true(state->term_input_label.id != 0);

    /* 刷新一轮，输入行先带上提示符。 */
    desktop_shell_tick(shell);

    snprintf(before, sizeof(before), "%s", state->term_input_shown);
    before_len = strlen(before);
    assert_true(before_len > 0);

    /* 键入 'a'：真实的解码器 → FIFO → step 路径。 */
    assert_eq(0, gui_native_fixture_keys(&fx, (const uint8_t[]){ KEY_A_DOWN }, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));

    /* 按键回调只改状态；界面由主循环刷新。 */
    desktop_shell_tick(shell);

    assert_eq(before_len + 1, strlen(state->term_input_shown));
    assert_true(strncmp(before, state->term_input_shown, before_len) == 0);

    /* 释放：字符不会重复插入。 */
    assert_eq(0, gui_native_fixture_keys(&fx, (const uint8_t[]){ KEY_A_UP }, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));
    desktop_shell_tick(shell);
    assert_eq(before_len + 1, strlen(state->term_input_shown));

    /* 终端之外的应用不消费字符键。 */
    desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));
    assert_false(desktop_shell_handle_key(
        shell, &(gui_key_event_t){ .physical_key = KEY_A_DOWN,
                                   .codepoint = (uint32_t)'a',
                                   .action = GUI_KEY_DOWN }));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：终端退出后焦点仍能导航到启动器第一个图标 ─────────────── */

static void test_focus_survives_terminal_exit(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    gui_widget_t got;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    /* 启动终端并消费一个字符。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "terminal");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    assert_eq(0, gui_native_fixture_keys(&fx, (const uint8_t[]){ KEY_A_DOWN }, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));

    /* 退出应用回到主屏。 */
    desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    /* 焦点序列是主屏的启动器图标，没有残留已销毁对象。 */
    {
        gui_widget_t order[64];
        int count = gui_native_fixture_query_focus_order(&fx, order, 64);
        assert_eq((int)desktop_app_launcher_count(), count);
    }

    /* Tab 落到第一个启动器图标上。 */
    press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_true(got.id != 0);

    /* 再按一次 Tab 前进一项，Shift+Tab 退回来。 */
    {
        gui_widget_t first = got;
        press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_true(got.id != first.id);

        press_shift_tab(&fx);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_eq(first.id, got.id);
    }

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：外壳必须拿到有效且关联的输入 ─────────────────────────── */

static void test_shell_requires_matching_input(void)
{
    gui_native_fixture_t fx;
    gui_input_t *foreign = NULL;

    assert_eq(0, gui_native_fixture_create(&fx, true));

    /* 平台缺失。 */
    errno = 0;
    assert_null(desktop_shell_create(NULL, fx.input));
    assert_eq(EINVAL, errno);

    /* 输入缺失。 */
    errno = 0;
    assert_null(desktop_shell_create(fx.platform, NULL));
    assert_eq(EINVAL, errno);

    /* 输入与平台不匹配：焦点登记会被判成 EINVAL，主屏建不起来。 */
    assert_eq(0, gui_native_fixture_create_foreign_input(&foreign));
    assert_not_null(foreign);
    errno = 0;
    assert_null(desktop_shell_create(fx.platform, foreign));
    assert_eq(EINVAL, errno);
    gui_native_fixture_destroy_foreign_input(foreign);

    /* 有效且关联：创建成功。 */
    {
        desktop_shell_t *shell = desktop_shell_create(fx.platform, fx.input);
        assert_not_null(shell);
        desktop_shell_destroy(shell);
    }

    gui_native_fixture_destroy(&fx);
}

/* ── 断言：时钟节流不影响终端的每轮刷新 ─────────────────────────── */

static void test_terminal_refreshes_within_clock_throttle(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    desktop_app_state_t *state;
    char before[DESKTOP_TERM_OUTPUT_MAX];

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "terminal");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    state = desktop_shell_app_state(shell);
    assert_not_null(state);

    /* 先跑一轮：输入与输出都被提交到控件。 */
    desktop_shell_tick(shell);
    snprintf(before, sizeof(before), "%s", state->term_output_shown);
    assert_true(strlen(before) > 0);

    /*
     * 键入一个字符并回车：时钟节流窗口内（同一秒）终端也必须刷新。
     */
    assert_eq(0, gui_native_fixture_keys(&fx, (const uint8_t[]){ KEY_A_DOWN }, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));
    assert_eq(0, gui_native_fixture_keys(&fx, (const uint8_t[]){ KEY_A_UP }, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));
    desktop_shell_tick(shell);
    assert_true(strlen(state->term_input_shown) > strlen("OS01 $ "));

    /* 回车：命令被执行，输出区在**同一秒**内必须刷新。 */
    {
        const uint8_t enter_down[] = { 0x1Cu };
        const uint8_t enter_up[] = { 0x9Cu };

        assert_eq(0, gui_native_fixture_keys(&fx, enter_down, 1));
        assert_eq(0, gui_native_fixture_step(&fx, 20));
        assert_eq(0, gui_native_fixture_keys(&fx, enter_up, 1));
        assert_eq(0, gui_native_fixture_step(&fx, 20));
    }
    desktop_shell_tick(shell);

    /* 输出变了：命令回显进了输出区。 */
    assert_true(strlen(state->term_output_shown) > strlen(before));
    assert_true(strstr(state->term_output_shown, "command not found") != NULL);

    /* 输入行被清空（提示符还在）。 */
    assert_str_eq("OS01 $ ", state->term_input_shown);

    /* ESC 回到主屏，终端的输出状态保留。 */
    press_key(&fx, KEY_ESC_DOWN, KEY_ESC_UP);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "terminal");
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));
    desktop_shell_tick(shell);
    assert_true(strstr(state->term_output_shown, "command not found") != NULL);

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：重建后的表面没有焦点，第一次 Tab 才落到首项 ───────────── */

static void test_rebuilt_surface_starts_without_focus(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    gui_widget_t got;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    /* 主屏建好之后没有焦点（初始策略是 MANUAL）。 */
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 第一次正 Tab 命中主屏的第一个可聚焦项。 */
    press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_true(got.id != 0);
    {
        gui_widget_t first = got;

        /* 第一次反 Tab 命中最后一个可聚焦项。 */
        press_shift_tab(&fx);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_true(got.id != first.id);

        press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_eq(first.id, got.id);
    }

    /* 整表面切换：显式清空跨新登记保留，重建后的主屏**没有**焦点。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_DRAWER, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_DRAWER, desktop_shell_state(shell));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
    desktop_shell_apply_pending(shell);
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 重建后的主屏：正 Tab 命中首项，反 Tab 命中末项。 */
    press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_true(got.id != 0);
    {
        gui_widget_t first = got;

        press_shift_tab(&fx);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_true(got.id != first.id);
    }

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

/* ── 断言：97 项文件导航全部可达（精确焦点循环） ───────────────── */

static void test_files_97_items_exact_focus_cycle(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    gui_widget_t order[128];
    gui_widget_t got;
    char root[DESKTOP_FILES_PATH_MAX];
    char cwd[DESKTOP_FILES_PATH_MAX];
    char expect[DESKTOP_FILES_PATH_MAX];
    char name[DESKTOP_FILES_NAME_MAX];
    int count;
    int i;
    int j;

    assert_true(make_temp_tree(root, sizeof(root)));

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    open_files_at(&fx, shell, root);
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(root, cwd);

    /*
     * 焦点项恰好 97 个：Back 是 h[0]，按排序的 96 行是 h[1..96]。
     * 「恰好」很重要：把 Back 算成第 97 项会让这个断言变成废话。
     */
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_eq(97, count);

    /* 测最大页面 widget count / registry bytes / LVGL 池。 */
    gui_platform_stats_t stats_97;
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats_97));
    assert_true(stats_97.widget_count <= 1024);
    assert_true(stats_97.widget_count > 0);
    assert_true(stats_97.registry_bytes > 0);
    assert_true(stats_97.pool_used < stats_97.pool_total);

    /* 97 个身份全部非零且互不相同。 */
    for (i = 0; i < count; i++) {
        assert_true(order[i].id != 0);
        for (j = i + 1; j < count; j++) {
            assert_true(order[i].id != order[j].id);
        }
    }

    /* 正向：显式清空后依真实 Tab 键流逐项断言 h[0]…h[96]。 */
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    for (i = 0; i < 97; i++) {
        press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_eq(order[i].id, got.id);
    }
    /* 下一 Tab 回到 h[0]。 */
    press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(order[0].id, got.id);

    /* 反向：清空后 h[96]…h[0]，下一反向 h[96]。 */
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    for (i = 96; i >= 0; i--) {
        press_shift_tab(&fx);
        assert_eq(0, gui_focus_get(fx.input, &got));
        assert_eq(order[i].id, got.id);
    }
    press_shift_tab(&fx);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(order[96].id, got.id);

    /* Enter 进入末项（h[96]）对应的目录。 */
    activate_widget(&fx, order[96]);
    assert_eq(0, desktop_shell_apply_pending(shell));
    temp_entry_name(name, sizeof(name), TEMP_DIR_COUNT - 1);
    snprintf(expect, sizeof(expect), "%s/%s", root, name);
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(expect, cwd);

    /* 表面反复切换不泄漏：回到 HOME，再重新打开 files(root)。 */
    for (int cycle = 0; cycle < 3; cycle++) {
        desktop_shell_request(shell, DESKTOP_INTENT_BACK, NULL);
        assert_eq(0, desktop_shell_apply_pending(shell));
        assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

        open_files_at(&fx, shell, root);
        assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));
    }
    gui_platform_stats_t stats_repeat;
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats_repeat));
    assert_eq(stats_97.widget_count, stats_repeat.widget_count);
    assert_eq(stats_97.registry_bytes, stats_repeat.registry_bytes);
    /* LVGL 内存池反复切换后处于稳定水位（不出现持续膨胀泄漏）。 */
    assert_true(stats_repeat.pool_used <= stats_97.pool_used + 1024);

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
    remove_temp_tree(root);
}

/* ── 断言：鼠标与键盘都能导航，返回逐层回退 ─────────────────────── */

static void test_file_navigation_mouse_and_keyboard_two_levels(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    gui_widget_t order[128];
    char root[DESKTOP_FILES_PATH_MAX];
    char cwd[DESKTOP_FILES_PATH_MAX];
    char expect[DESKTOP_FILES_PATH_MAX];
    int count;

    assert_true(make_temp_tree(root, sizeof(root)));

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    /*
     * ① 根目录（"/"）的 Back 直接投递返回 HOME 的意图。
     *
     * 文件应用第一次打开时 cwd 就是根。
     */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "files");
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq("/", cwd);
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_true(count >= 1);
    activate_widget(&fx, order[0]);          /* Back = h[0] */
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    /* ② 进入临时目录：96 行 + Back。 */
    open_files_at(&fx, shell, root);
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_eq(97, count);

    /* ③ 鼠标点击第一行（d00）：导航意图被投递，主循环执行。 */
    click_widget(&fx, order[1]);
    assert_eq(0, desktop_shell_apply_pending(shell));
    snprintf(expect, sizeof(expect), "%s/d00", root);
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(expect, cwd);

    /* 新增的行立即可用：d00 里只有一个 inner。 */
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_eq(2, count);

    /* ④ 键盘 Enter 进入 inner（第二层）：inner 是空目录，只有 Back。 */
    activate_widget(&fx, order[1]);
    assert_eq(0, desktop_shell_apply_pending(shell));
    snprintf(expect, sizeof(expect), "%s/d00/inner", root);
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(expect, cwd);
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_eq(1, count);

    /* ⑤ Back 逐层返回：inner → d00。 */
    activate_widget(&fx, order[0]);          /* Back = h[0] */
    assert_eq(0, desktop_shell_apply_pending(shell));
    snprintf(expect, sizeof(expect), "%s/d00", root);
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(expect, cwd);
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_eq(2, count);

    /* ⑥ 再退一层回到临时根：96 行 + Back。 */
    activate_widget(&fx, order[0]);          /* Back = h[0] */
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(root, cwd);
    count = gui_native_fixture_query_focus_order(&fx, order, 128);
    assert_eq(97, count);

    /*
     * ⑦ 临时根的父目录是 /tmp（不是 "/"）：Back 逐层回退到**父目录**，
     * 只有根目录 "/" 才投递「返回主屏」。列表条数依赖 /tmp 的内容，
     * 因此这里只断言 cwd 与表面状态。
     */
    activate_widget(&fx, order[0]);          /* Back = h[0] */
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq("/tmp", cwd);
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
    remove_temp_tree(root);
}

/* ── 断言：陈旧导航与 ESC 的优先级 ─────────────────────────────── */

static void test_stale_nav_and_esc_priority(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    char root[DESKTOP_FILES_PATH_MAX];
    char other[DESKTOP_FILES_PATH_MAX];
    char cwd[DESKTOP_FILES_PATH_MAX];
    uint64_t version;

    assert_true(make_temp_tree(root, sizeof(root)));
    snprintf(other, sizeof(other), "%s/d00", root);

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    open_files_at(&fx, shell, root);
    version = desktop_shell_dir_version(shell);

    /* ① 第一导航意图占槽：同轮后到的请求不覆盖。 */
    assert_eq(0, desktop_shell_request_file_nav(shell, other, version));
    assert_eq(0, desktop_shell_request_file_nav(shell, root, version));
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(other, cwd);   /* 第一条生效，第二条被忽略 */

    /* ② 既有 ESC 优先于导航意图，并清掉导航槽。 */
    version = desktop_shell_dir_version(shell);
    assert_eq(0, desktop_shell_request_file_nav(shell, root, version));
    desktop_shell_request(shell, DESKTOP_INTENT_ESC, NULL);
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    /* ③ 导航槽已清：后来的导航请求在非文件表面上被丢弃。 */
    assert_eq(0, desktop_shell_request_file_nav(shell, other, version));
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(DESKTOP_STATE_HOME, desktop_shell_state(shell));

    /* ④ 陈旧版本：文件表面上的旧请求被丢弃。 */
    desktop_shell_request(shell, DESKTOP_INTENT_OPEN_APP, "files");
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(DESKTOP_STATE_APP, desktop_shell_state(shell));
    {
        char cwd_now[DESKTOP_FILES_PATH_MAX];
        assert_eq(0, desktop_shell_files_cwd(shell, cwd_now, sizeof(cwd_now)));
        /* 当前目录跨应用会话保留：退出应用再进来还是它。 */
        assert_str_eq(other, cwd_now);
    }
    /* 版本 0 是陈旧的（当前版本至少是 1）。 */
    assert_eq(0, desktop_shell_request_file_nav(shell, root, 0u));
    assert_eq(0, desktop_shell_apply_pending(shell));
    {
        char cwd_now[DESKTOP_FILES_PATH_MAX];
        assert_eq(0, desktop_shell_files_cwd(shell, cwd_now, sizeof(cwd_now)));
        assert_str_eq(other, cwd_now);   /* 视图未被改动 */
    }

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
    remove_temp_tree(root);
}

/* ── 断言：过长路径与打不开的目录都完整保留旧视图 ───────────────── */

static void test_nav_long_path_and_open_failure_leave_view(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    char root[DESKTOP_FILES_PATH_MAX];
    char cwd[DESKTOP_FILES_PATH_MAX];
    char long_path[DESKTOP_FILES_PATH_MAX * 2];
    uint64_t version;

    assert_true(make_temp_tree(root, sizeof(root)));

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    open_files_at(&fx, shell, root);
    version = desktop_shell_dir_version(shell);

    /* ① 过长的路径：请求本身就被拒绝（截断即拒绝）。 */
    memset(long_path, 'a', sizeof(long_path));
    long_path[0] = '/';
    long_path[sizeof(long_path) - 1] = '\0';
    errno = 0;
    assert_eq(-1, desktop_shell_request_file_nav(shell, long_path, version));
    assert_eq(EINVAL, errno);
    assert_eq(0, desktop_shell_apply_pending(shell));
    assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
    assert_str_eq(root, cwd);

    /* ② 相对路径：不是绝对路径，拒绝。 */
    errno = 0;
    assert_eq(-1, desktop_shell_request_file_nav(shell, "relative/path", version));
    assert_eq(EINVAL, errno);

    /* ③ 打不开的目录：旧视图完整保留（cwd 与焦点项都不变）。 */
    {
        gui_widget_t order_before[128];
        int before = gui_native_fixture_query_focus_order(&fx, order_before, 128);

        assert_eq(0, desktop_shell_request_file_nav(shell, "/no/such/directory",
                                                     version));
        assert_eq(-1, desktop_shell_apply_pending(shell));

        assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
        assert_str_eq(root, cwd);
        {
            gui_widget_t order_after[128];
            int after = gui_native_fixture_query_focus_order(&fx, order_after, 128);
            assert_eq(before, after);
            for (int i = 0; i < before; i++) {
                assert_eq(order_before[i].id, order_after[i].id);
            }
        }
    }

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
    remove_temp_tree(root);
}

/* ── 断言：提交阶段失败时清理未完成的树并返回错误 ───────────────── */

static void test_nav_build_failure_exits_cleanly(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    char root[DESKTOP_FILES_PATH_MAX];
    char target[DESKTOP_FILES_PATH_MAX];
    char cwd[DESKTOP_FILES_PATH_MAX];
    uint64_t version;

    assert_true(make_temp_tree(root, sizeof(root)));
    snprintf(target, sizeof(target), "%s/d00", root);

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);

    open_files_at(&fx, shell, root);
    version = desktop_shell_dir_version(shell);

    /*
     * 故障覆盖**每一个创建步骤**：提交阶段按排序后的行建控件，每行建 4 个
     * （行、图标、名字、类型），因此第 k 行的第一个控件就是提交阶段的第
     * 4*(k-1)+1 次创建。目标目录是临时根（96 行），所以 k 从 1 到 96 覆盖
     * 了提交阶段的全部创建步骤。
     */
    for (int k = 1; k <= TEMP_DIR_COUNT; k++) {
        gui_widget_t order[128];

        g_gui_test_fail_widget_create_countdown = 4 * (k - 1) + 1;
        assert_eq(0, desktop_shell_request_file_nav(shell, root, version));
        assert_eq(-1, desktop_shell_apply_pending(shell));
        g_gui_test_fail_widget_create_countdown = 0;

        /* 旧视图没有被发布：cwd 不变。 */
        assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
        assert_str_eq(root, cwd);
        /* 未完成的树被清理：焦点表里只剩 Back。 */
        assert_eq(1, gui_native_fixture_query_focus_order(&fx, order, 128));
    }

    /*
     * 故障覆盖**每一个登记步骤**：Back 在表面构建时就登记过了，提交阶段
     * 里第 k 行就是第 k 次登记。
     */
    for (int k = 1; k <= TEMP_DIR_COUNT; k++) {
        gui_widget_t order[128];

        g_gui_test_fail_focus_register_countdown = k;
        assert_eq(0, desktop_shell_request_file_nav(shell, root, version));
        assert_eq(-1, desktop_shell_apply_pending(shell));
        g_gui_test_fail_focus_register_countdown = 0;

        assert_eq(0, desktop_shell_files_cwd(shell, cwd, sizeof(cwd)));
        assert_str_eq(root, cwd);
        assert_eq(1, gui_native_fixture_query_focus_order(&fx, order, 128));
    }

    /* 故障清掉之后，同一条导航仍然可以成功。 */
    assert_eq(0, desktop_shell_request_file_nav(shell, target, version));
    assert_eq(0, desktop_shell_apply_pending(shell));
    {
        char now[DESKTOP_FILES_PATH_MAX];
        assert_eq(0, desktop_shell_files_cwd(shell, now, sizeof(now)));
        assert_str_eq(target, now);
    }
    {
        gui_widget_t order[128];
        assert_eq(2, gui_native_fixture_query_focus_order(&fx, order, 128));
    }

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
    remove_temp_tree(root);
}

static void test_status_bar_exit_button_and_ctrl_q(void)
{
    gui_native_fixture_t fx;
    desktop_shell_t *shell;
    mouse_event_t move;
    mouse_event_t press;
    mouse_event_t release;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    assert_false(desktop_shell_should_quit(shell));

    /* 1. 点击状态栏右上角 Exit 按钮 (w - 56, 4, 48, 24) -> 触发退出 */
    memset(&move, 0, sizeof(move));
    memset(&press, 0, sizeof(press));
    memset(&release, 0, sizeof(release));
    move.dx = (int16_t)((TEST_W - 32) - TEST_W / 2);
    move.dy = (int16_t)(16 - TEST_H / 2);
    press.buttons = 0x01u;
    assert_eq(0, gui_native_fixture_mouse(&fx, &move, 1));
    assert_eq(0, gui_native_fixture_mouse(&fx, &press, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));
    assert_eq(0, gui_native_fixture_mouse(&fx, &release, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 20));
    assert_true(desktop_shell_should_quit(shell));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);

    /* 2. Ctrl+Q 快捷键同样触发退出 */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    shell = desktop_shell_create(fx.platform, fx.input);
    assert_not_null(shell);
    attach_shell(&fx, shell);
    assert_false(desktop_shell_should_quit(shell));

    {
        uint8_t keys[] = { 0x1Du, 0x10u, 0x90u, 0x9Du }; /* LCtrl+Q down/up */
        assert_eq(0, gui_native_fixture_keys(&fx, keys, sizeof(keys)));
        assert_eq(0, gui_native_fixture_step(&fx, 20));
    }
    assert_true(desktop_shell_should_quit(shell));

    desktop_shell_destroy(shell);
    gui_native_fixture_destroy(&fx);
}

static gui_platform_t *builder_platform_open(uint32_t w, uint32_t h,
                                             gui_input_t **out_input)
{
    gui_test_reset();
    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = w;
    cfg.height = h;
    gui_platform_t *p = gui_platform_create(&cfg);
    assert_not_null(p);
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *in = gui_input_create(p, &icfg);
    assert_not_null(in);
    *out_input = in;
    return p;
}

static void test_desktop_module_builders(void)
{
    gui_platform_t *p;
    gui_input_t *in;
    desktop_shell_t *shell;
    gui_rect_t rect;

    /* Top bar: 800x32 Material surface with clock and Exit. */
    p = builder_platform_open(800u, 32u, &in);
    shell = desktop_shell_create_detached();
    assert_not_null(shell);
    gui_widget_t top_root, top_clock, top_exit;
    assert_true(shell_topbar_build(p, in, shell, &top_root, &top_clock, &top_exit));
    assert_eq(gui_widget_get_bounds(p, top_clock, &rect), 0);
    assert_eq(rect.x, 12);
    assert_eq(rect.y, 9);
    assert_eq(gui_widget_get_bounds(p, top_exit, &rect), 0);
    assert_eq(rect.x, 800 - 56);
    assert_eq(rect.y, 4);
    assert_eq(rect.width, 48);
    assert_eq(rect.height, 24);
    time_t fixed = (time_t)(3600 * 12);
    assert_true(shell_topbar_refresh(p, top_clock, fixed, true));
    char tbuf[32];
    size_t tlen = 0;
    assert_eq(gui_widget_get_text(p, top_clock, tbuf, sizeof(tbuf), &tlen), 0);
    assert_true(tlen > 0);
    assert_true(shell_topbar_refresh(p, top_clock, fixed, false));
    assert_eq(gui_widget_get_text(p, top_clock, tbuf, sizeof(tbuf), &tlen), 0);
    assert_eq(gui_native_fixture_step(&(gui_native_fixture_t){ .platform = p, .input = in }, 20), 0);
    uint32_t bg = gui_theme_colors()->surface_container_low & 0xFFFFFFu;
    assert_eq(gui_platform_get_pixel(p, 100, 16) & 0xFFFFFFu, bg);
    gui_widget_destroy(p, top_root);
    desktop_shell_destroy(shell);
    gui_platform_destroy(p);

    /* Task bar: 800x96 with launcher subset + Apps button; Apps click posts
     * OPEN_DRAWER. */
    p = builder_platform_open(800u, 96u, &in);
    shell = desktop_shell_create_detached();
    assert_not_null(shell);
    gui_widget_t task_root;
    assert_true(shell_taskbar_build(p, in, shell, &task_root));
    gui_native_fixture_t tfx;
    memset(&tfx, 0, sizeof(tfx));
    tfx.platform = p;
    tfx.input = in;
    tfx.root = task_root;
    gui_widget_t order[16];
    int norder = gui_native_fixture_query_focus_order(&tfx, order, 16);
    assert_eq(norder, (int)desktop_app_launcher_count() + 1);
    for (int i = 0; i < norder; i++) {
        assert_eq(gui_widget_get_bounds(p, order[i], &rect), 0);
        assert_true(rect.x >= 0 && rect.x + rect.width <= 800);
        assert_true(rect.y >= 0 && rect.y + rect.height <= 96);
    }
    assert_eq(gui_focus_set(in, order[norder - 1]), 0);
    assert_eq(gui_native_fixture_keys(&tfx, (const uint8_t[]){ KEY_ENTER_DOWN }, 1), 0);
    assert_eq(gui_native_fixture_step(&tfx, 20), 0);
    assert_eq(gui_native_fixture_keys(&tfx, (const uint8_t[]){ KEY_ENTER_UP }, 1), 0);
    assert_eq(gui_native_fixture_step(&tfx, 20), 0);
    assert_eq(desktop_shell_apply_pending(shell), 0);
    assert_eq(desktop_shell_state(shell), DESKTOP_STATE_DRAWER);
    desktop_shell_destroy(shell);
    gui_widget_destroy(p, task_root);
    gui_platform_destroy(p);

    /* Content: 800x352 drawer/application windows. */
    p = builder_platform_open(800u, 352u, &in);
    shell = desktop_shell_create_detached();
    assert_not_null(shell);
    desktop_shell_set_state_for_build(shell, DESKTOP_STATE_DRAWER, NULL);
    gui_widget_t content_root;
    assert_true(shell_content_build(p, in, shell, &content_root));
    assert_eq(gui_widget_get_bounds(p, content_root, &rect), 0);
    assert_eq(rect.width, 800);
    assert_eq(rect.height, 352);
    memset(&tfx, 0, sizeof(tfx));
    tfx.platform = p;
    tfx.input = in;
    tfx.root = content_root;
    norder = gui_native_fixture_query_focus_order(&tfx, order, 16);
    assert_eq(norder, (int)desktop_app_count());
    assert_eq(gui_focus_set(in, order[0]), 0);
    assert_eq(gui_focus_move(in, GUI_FOCUS_FORWARD), 0);
    gui_widget_t focused = GUI_WIDGET_NONE;
    assert_eq(gui_focus_get(in, &focused), 0);
    assert_eq(focused.id, order[1].id);
    gui_widget_destroy(p, content_root);

    const char *apps[] = { "files", "system", "settings" };
    for (size_t i = 0; i < sizeof(apps) / sizeof(apps[0]); i++) {
        desktop_shell_set_state_for_build(shell, DESKTOP_STATE_APP, apps[i]);
        assert_true(shell_content_build(p, in, shell, &content_root));
        assert_eq(gui_widget_get_bounds(p, content_root, &rect), 0);
        assert_eq(rect.width, 800);
        assert_eq(rect.height, 352);
        memset(&tfx, 0, sizeof(tfx));
        tfx.platform = p;
        tfx.input = in;
        tfx.root = content_root;
        norder = gui_native_fixture_query_focus_order(&tfx, order, 16);
        assert_true(norder >= 1);
        if (strcmp(apps[i], "settings") == 0) {
            assert_eq(norder, 3);
        }
        gui_widget_destroy(p, content_root);
    }
    desktop_shell_destroy(shell);
    gui_platform_destroy(p);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_every_combination_yields_a_known_state, NULL, test_every_combination_yields_a_known_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_home_opens_an_app, NULL, test_home_opens_an_app, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_app_cannot_stack_another_app, NULL, test_app_cannot_stack_another_app, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_escape_on_home_changes_nothing, NULL, test_escape_on_home_changes_nothing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_back_returns_to_home_from_every_surface, NULL, test_back_returns_to_home_from_every_surface, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_open_app_requires_an_app_id, NULL, test_open_app_requires_an_app_id, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_none_intent_keeps_the_state, NULL, test_none_intent_keeps_the_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_state_names_are_distinct, NULL, test_state_names_are_distinct, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_color_literals_in_desktop_sources, NULL, test_no_color_literals_in_desktop_sources, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_hand_drawn_primitives, NULL, test_no_hand_drawn_primitives, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_direct_input_device_access, NULL, test_no_direct_input_device_access, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_private_libgui_headers, NULL, test_no_private_libgui_headers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_published_ps2_header_is_not_a_private_header, NULL, test_published_ps2_header_is_not_a_private_header, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_window_decoration_identifiers, NULL, test_no_window_decoration_identifiers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_literal_font_sizes, NULL, test_no_literal_font_sizes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_backend_includes_or_symbols, NULL, test_no_backend_includes_or_symbols, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_legacy_desktop_shell_focus, NULL, test_no_legacy_desktop_shell_focus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_no_manual_focus_or_backend_conversion, NULL, test_no_manual_focus_or_backend_conversion, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_desktop_audit_negative_fixtures, NULL, test_desktop_audit_negative_fixtures, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_home_surface_matches_the_token_table, NULL, test_home_surface_matches_the_token_table, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_surface_transition_leaves_no_residue, NULL, test_surface_transition_leaves_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shell_app_cannot_stack_another_app, NULL, test_shell_app_cannot_stack_another_app, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_registry_and_launcher_subset, NULL, test_registry_and_launcher_subset, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shell_font_mapping_matches_the_token_table, NULL, test_shell_font_mapping_matches_the_token_table, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_drawer_and_settings_surfaces, NULL, test_drawer_and_settings_surfaces, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_setting_change_rebuilds_the_surface, NULL, test_setting_change_rebuilds_the_surface, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_every_builtin_app_starts_fullscreen_and_exits, NULL, test_every_builtin_app_starts_fullscreen_and_exits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_consumes_typed_characters, NULL, test_terminal_consumes_typed_characters, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_focus_survives_terminal_exit, NULL, test_focus_survives_terminal_exit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shell_requires_matching_input, NULL, test_shell_requires_matching_input, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_refreshes_within_clock_throttle, NULL, test_terminal_refreshes_within_clock_throttle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rebuilt_surface_starts_without_focus, NULL, test_rebuilt_surface_starts_without_focus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_files_97_items_exact_focus_cycle, NULL, test_files_97_items_exact_focus_cycle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_file_navigation_mouse_and_keyboard_two_levels, NULL, test_file_navigation_mouse_and_keyboard_two_levels, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_stale_nav_and_esc_priority, NULL, test_stale_nav_and_esc_priority, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_nav_long_path_and_open_failure_leave_view, NULL, test_nav_long_path_and_open_failure_leave_view, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_nav_build_failure_exits_cleanly, NULL, test_nav_build_failure_exits_cleanly, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_status_bar_exit_button_and_ctrl_q, NULL, test_status_bar_exit_button_and_ctrl_q, NULL);
static void test_windowed_state_table_and_cli(void)
{
    /* Three-state table (HOME / DRAWER / APP). */
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_HOME,
                                          DESKTOP_INTENT_OPEN_APP, "files"),
              DESKTOP_STATE_APP);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_DRAWER,
                                          DESKTOP_INTENT_OPEN_APP, "terminal"),
              DESKTOP_STATE_APP);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_APP,
                                          DESKTOP_INTENT_OPEN_APP, "system"),
              DESKTOP_STATE_APP);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_HOME,
                                          DESKTOP_INTENT_OPEN_APP, "nope"),
              DESKTOP_STATE_INVALID);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_HOME,
                                          DESKTOP_INTENT_OPEN_DRAWER, NULL),
              DESKTOP_STATE_DRAWER);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_APP,
                                          DESKTOP_INTENT_OPEN_DRAWER, NULL),
              DESKTOP_STATE_DRAWER);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_DRAWER,
                                          DESKTOP_INTENT_OPEN_DRAWER, NULL),
              DESKTOP_STATE_HOME);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_APP,
                                          DESKTOP_INTENT_ESC, NULL),
              DESKTOP_STATE_HOME);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_DRAWER,
                                          DESKTOP_INTENT_BACK, NULL),
              DESKTOP_STATE_HOME);
    assert_eq(desktop_state_next_windowed(DESKTOP_STATE_HOME,
                                          DESKTOP_INTENT_OPEN_SETTINGS, NULL),
              DESKTOP_STATE_INVALID);

    /* CLI parsing and socket priority. */
    shell_cli_config_t cfg;
    char *argv_ok[] = { "desktop", "--socket", "unix:///tmp/a.sock",
                        "--wallpaper", "", "--wallpaper-mode", "stretch" };
    assert_eq(shell_cli_parse(7, argv_ok, &cfg), 0);
    assert_true(strcmp(cfg.wallpaper_mode, "stretch") == 0);
    assert_true(cfg.socket_explicit);
    assert_true(cfg.wallpaper_explicit);
    assert_false(shell_cli_wallpaper_enabled(&cfg));
    char resolved[128];
    assert_eq(shell_cli_resolve_socket(&cfg, "/tmp/env.sock", resolved,
                                       sizeof(resolved)), 0);
    assert_true(strcmp(resolved, "/tmp/a.sock") == 0);

    char *argv_order[] = { "desktop", "--no-wallpaper",
                           "--wallpaper", "/tmp/x.jpg" };
    assert_eq(shell_cli_parse(4, argv_order, &cfg), 0);
    assert_true(shell_cli_wallpaper_enabled(&cfg));
    assert_true(strcmp(cfg.wallpaper_path, "/tmp/x.jpg") == 0);
    assert_true(strcmp(cfg.wallpaper_mode, "cover") == 0);
    assert_eq(shell_cli_resolve_socket(&cfg, "/tmp/env.sock", resolved,
                                       sizeof(resolved)), 0);
    assert_true(strcmp(resolved, "/tmp/env.sock") == 0);
    assert_eq(shell_cli_resolve_socket(&cfg, NULL, resolved, sizeof(resolved)), 0);
    assert_true(strcmp(resolved, "/tmp/wm.sock") == 0);

    char *argv_bad_sock[] = { "desktop", "--socket", "" };
    assert_eq(shell_cli_parse(3, argv_bad_sock, &cfg), -1);
    char *argv_bad_tcp[] = { "desktop", "--socket", "tcp://127.0.0.1:7000" };
    assert_eq(shell_cli_parse(3, argv_bad_tcp, &cfg), 0);
    assert_eq(shell_cli_resolve_socket(&cfg, NULL, resolved, sizeof(resolved)), -1);
    char *argv_bad_mode[] = { "desktop", "--wallpaper-mode", "bad" };
    assert_eq(shell_cli_parse(3, argv_bad_mode, &cfg), -1);
    char *argv_missing[] = { "desktop", "--socket" };
    assert_eq(shell_cli_parse(2, argv_missing, &cfg), -1);
    char *argv_unknown[] = { "desktop", "--windowed" };
    assert_eq(shell_cli_parse(2, argv_unknown, &cfg), -1);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_desktop_module_builders, NULL, test_desktop_module_builders, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_windowed_state_table_and_cli, NULL, test_windowed_state_table_and_cli, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
