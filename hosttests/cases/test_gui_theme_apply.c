/* @os01-test
 * id: test_gui_theme_apply
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
/*
 * test_gui_theme_apply.c — 原生 Material 主题解析契约测试（GUI-4）
 *
 * 验证 Material 令牌表在原生 libgui 主题解析层（theme_apply.c）正确落地：
 *   - 平台创建后默认清屏背景为 surface
 *   - CONTAINER / BUTTON / LABEL / SLIDER / TEXTINPUT 默认外观来自令牌表
 *   - 按钮 hover / pressed / disabled / focused 四态样式与令牌表一致
 *   - 焦点环为 2px primary 不透明轮廓且不改写圆角
 *   - gui_theme_resolve_style 对 NULL 指针安全返回
 */

#include "test_framework.h"
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui_theme_private.h>
#include <gui_widget_private.h>
#include "gui_test_runtime.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

TEST_FUNC(test_theme_is_attached_and_screen_is_themed)
{
    gui_test_reset();

    gui_config_t cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 320,
        .height = 240,
        .buffer_lines = 40,
    };

    gui_platform_t *p = gui_platform_create(&cfg);
    assert_not_null(p);

    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    assert_eq(gui_theme_colors()->surface, gui_platform_get_pixel(p, 16, 16));

    gui_platform_destroy(p);
}

TEST_FUNC(test_widget_styles_come_from_tokens)
{
    const gui_theme_colors_t *c = gui_theme_colors();
    gui_appearance_t ap;
    gui_resolved_style_t st;

    /* 默认容器：elevation 2 表面 + radius_md + 无默认边框 + outline_variant 边框色 */
    gui_widget_appearance_init(GUI_WIDGET_CONTAINER, false, &ap);
    gui_theme_resolve_style(GUI_WIDGET_CONTAINER, &ap, true, false, false, false, &st);
    assert_eq(gui_theme_elevation_surface(GUI_THEME_ELEVATION_2), st.bg_rgb);
    assert_eq(gui_theme_radius(GUI_THEME_RADIUS_MD), st.radius);
    assert_eq(0, st.border_w);
    assert_eq(c->outline_variant, st.border_rgb);

    /* 按钮：primary 底 + on_primary 文字 + radius_md + title 字号 */
    gui_widget_appearance_init(GUI_WIDGET_BUTTON, false, &ap);
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, true, false, false, false, &st);
    assert_eq(c->primary, st.bg_rgb);
    assert_eq(c->on_primary, st.text_rgb);
    assert_eq(gui_theme_radius(GUI_THEME_RADIUS_MD), st.radius);
    assert_eq(GUI_THEME_FONT_TITLE, st.font);

    /* 标签：on_surface 文字 + body 字号 */
    gui_widget_appearance_init(GUI_WIDGET_LABEL, false, &ap);
    gui_theme_resolve_style(GUI_WIDGET_LABEL, &ap, true, false, false, false, &st);
    assert_eq(c->on_surface, st.text_rgb);
    assert_eq(GUI_THEME_FONT_BODY, st.font);

    /* 滑块与单行文本输入框 */
    gui_widget_appearance_init(GUI_WIDGET_SLIDER, false, &ap);
    gui_theme_resolve_style(GUI_WIDGET_SLIDER, &ap, true, false, false, false, &st);
    assert_eq(c->on_surface, st.text_rgb);
    assert_eq(c->primary, st.bg_rgb);

    gui_widget_appearance_init(GUI_WIDGET_TEXTINPUT, false, &ap);
    gui_theme_resolve_style(GUI_WIDGET_TEXTINPUT, &ap, true, false, false, false, &st);
    assert_eq(c->on_surface, st.text_rgb);
    assert_eq(1, st.border_w);
}

TEST_FUNC(test_button_interaction_states)
{
    const gui_theme_colors_t *c = gui_theme_colors();
    gui_appearance_t ap;
    gui_resolved_style_t st;

    gui_widget_appearance_init(GUI_WIDGET_BUTTON, false, &ap);

    /* 默认态 */
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, true, false, false, false, &st);
    assert_eq(c->primary, st.bg_rgb);
    assert_eq(c->on_primary, st.text_rgb);

    /* hover：secondary */
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, true, false, true, false, &st);
    assert_eq(c->secondary, st.bg_rgb);

    /* pressed：primary_container / on_primary_container */
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, true, false, false, true, &st);
    assert_eq(c->primary_container, st.bg_rgb);
    assert_eq(c->on_primary_container, st.text_rgb);

    /* disabled：surface_variant，无焦点环 */
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, false, true, false, false, &st);
    assert_eq(c->surface_variant, st.bg_rgb);
    assert_eq(0, st.focus_ring_w);
}

TEST_FUNC(test_focus_ring_is_2px_primary_and_keeps_radius)
{
    const gui_theme_colors_t *c = gui_theme_colors();
    gui_appearance_t ap;
    gui_resolved_style_t normal_st, focused_st;

    gui_widget_appearance_init(GUI_WIDGET_BUTTON, false, &ap);
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, true, false, false, false, &normal_st);
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, &ap, true, true, false, false, &focused_st);

    assert_eq(c->primary, focused_st.focus_ring_rgb);
    assert_eq(2, focused_st.focus_ring_w);
    assert_eq(255u, focused_st.focus_ring_opa);
    assert_eq(normal_st.radius, focused_st.radius);
}

TEST_FUNC(test_null_resolve_is_safe)
{
    gui_resolved_style_t st;
    memset(&st, 0xAA, sizeof(st));
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, NULL, true, false, false, false, &st);
    assert_eq(0u, st.bg_rgb);
    assert_eq(0u, st.bg_opa);
    gui_theme_resolve_style(GUI_WIDGET_BUTTON, NULL, true, false, false, false, NULL);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_theme_is_attached_and_screen_is_themed),
    TEST_ENTRY(test_widget_styles_come_from_tokens),
    TEST_ENTRY(test_button_interaction_states),
    TEST_ENTRY(test_focus_ring_is_2px_primary_and_keeps_radius),
    TEST_ENTRY(test_null_resolve_is_safe),
TEST_LIST_END

TEST_MAIN()
