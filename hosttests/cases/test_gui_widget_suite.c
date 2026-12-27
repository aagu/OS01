/* @os01-test
 * id: test_gui_widget_suite
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * scenarios: [gui.widget.suite]
 */
/*
 * Aggregated native GUI widget suite combining:
 *   - test_gui_widget (20 cases)
 *   - test_gui_widget_layout (12 cases)
 *   - test_gui_widget_appearance (8 cases)
 *   - test_gui_widget_event (10 cases)
 *   - test_gui_focus (33 cases)
 */
#define HOSTTEST_SUITE_ID gui_widget_suite
#include "test_framework.h"
#include "gui_native_fixture.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GUI_TEST_HANDLE_IS_POINTER_LIKE(x) \
    _Generic((x), void *: 1, gui_widget_t *: 1, const gui_widget_t *: 1, default: 0)

bool g_gui_test_tamper_header = false;

static void reset_tamper(void)
{
    g_gui_test_tamper_header = false;
}


/* ══ Section: widget (test_gui_widget.c, 20 cases) ══ */
#include <gui/gui.h>
#include <gui/gui_widget.h>
#include "gui_assert.h"
#include "gui_test_runtime.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>


static void test_public_widget_types_compile(void)
{
    /* 种类哨兵是公共契约的一部分：五种控件，且 COUNT 不得省略。 */
    assert_eq(5, GUI_WIDGET_KIND_COUNT);
    assert_eq(0, GUI_WIDGET_CONTAINER);
    assert_eq(1, GUI_WIDGET_LABEL);
    assert_eq(2, GUI_WIDGET_BUTTON);
    assert_eq(3, GUI_WIDGET_SLIDER);
    assert_eq(4, GUI_WIDGET_TEXTINPUT);

    /* NONE 是零值构造表达式，不是指针、不是野值。 */
    gui_widget_t none = GUI_WIDGET_NONE;
    assert_eq(0, none.id);

    /* 默认构造（C11：聚合初始化）同样得到零身份。 */
    gui_widget_t zeroed = { 0 };
    assert_eq(0, zeroed.id);

    /* 值类型：句柄只有一个 64 位身份号。 */
    assert_true(sizeof(gui_widget_t) == sizeof(uint64_t));

    /* 值句柄不能被隐式传成 void*：它是身份，不是指针。 */
    assert_eq(0, GUI_TEST_HANDLE_IS_POINTER_LIKE(none));

    /* 句柄可以整体比较与传递（值语义）。 */
    gui_widget_t copy = none;
    assert_true(copy.id == none.id);
}

static void test_empty_registry_rejects_unknown(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    /* 空注册表：fixture 不会偷偷建一个根。 */
    assert_true(fx.root.id == 0);

    /* 零句柄永远不是有效身份。 */
    assert_false(gui_widget_is_valid(fx.platform, GUI_WIDGET_NONE));

    /* 随机身份也不是有效身份（它从未被发出过）。 */
    gui_widget_t random_id = { 0x0123456789ABCDEFull };
    assert_false(gui_widget_is_valid(fx.platform, random_id));

    /* get_kind：无效身份返回 EINVAL，并且输出被清成非法哨兵。 */
    gui_widget_kind_t kind = GUI_WIDGET_CONTAINER;
    errno = 0;
    assert_eq(-1, gui_widget_get_kind(fx.platform, GUI_WIDGET_NONE, &kind));
    assert_eq(EINVAL, errno);
    assert_eq(GUI_WIDGET_KIND_COUNT, kind);

    kind = GUI_WIDGET_CONTAINER;
    errno = 0;
    assert_eq(-1, gui_widget_get_kind(fx.platform, random_id, &kind));
    assert_eq(EINVAL, errno);
    assert_eq(GUI_WIDGET_KIND_COUNT, kind);

    /* 输出指针为 NULL 是参数错误：先校验指针，不碰输出。 */
    errno = 0;
    assert_eq(-1, gui_widget_get_kind(fx.platform, GUI_WIDGET_NONE, NULL));
    assert_eq(EINVAL, errno);

    gui_native_fixture_destroy(&fx);
}

/* ── 像素取样（离屏画布） ────────────────────────────────────────────
 *
 * 文字断言必须落在**像素**上：只断言"槽里存的是哪串字"证明不了调用方
 * 的缓冲真的被复制了。
 */
#define REGION_W 200
#define REGION_H 40

static uint32_t g_region_a[REGION_W * REGION_H];
static uint32_t g_region_b[REGION_W * REGION_H];

static void capture_region(gui_platform_t *platform, int32_t x, int32_t y, uint32_t *out)
{
    for (uint32_t row = 0; row < REGION_H; row++) {
        for (uint32_t col = 0; col < REGION_W; col++) {
            out[row * REGION_W + col] =
                gui_platform_get_pixel(platform, (uint32_t)(x + (int32_t)col),
                                       (uint32_t)(y + (int32_t)row));
        }
    }
}

/* 区域里"有内容"的像素数：与背景取样点不同的像素。 */
static uint32_t count_ink(const uint32_t *region, uint32_t background)
{
    uint32_t ink = 0;
    for (uint32_t i = 0; i < REGION_W * REGION_H; i++) {
        if (region[i] != background) {
            ink++;
        }
    }
    return ink;
}


static void test_widget_tree_lifecycle(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    /* 根：没有父控件的容器，铺满平台屏幕。 */
    gui_widget_t root;
    errno = 0;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_true(root.id != 0);
    assert_true(gui_widget_is_valid(fx.platform, root));

    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    assert_eq(0, gui_widget_get_kind(fx.platform, root, &kind));
    assert_eq(GUI_WIDGET_CONTAINER, kind);

    gui_rect_t bounds;
    assert_eq(0, gui_widget_get_bounds(fx.platform, root, &bounds));
    assert_eq(640, bounds.width);
    assert_eq(480, bounds.height);

    /* 子项：根容器拥有 LABEL 与 BUTTON。 */
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));
    assert_true(label.id != 0);
    assert_true(button.id != 0);
    assert_true(label.id != root.id);
    assert_true(button.id != label.id);

    assert_eq(0, gui_widget_get_kind(fx.platform, label, &kind));
    assert_eq(GUI_WIDGET_LABEL, kind);
    assert_eq(0, gui_widget_get_kind(fx.platform, button, &kind));
    assert_eq(GUI_WIDGET_BUTTON, kind);

    /* 只有容器可以是根：没有父控件的标签被拒绝。 */
    gui_widget_t orphan;
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_LABEL, &orphan));
    assert_eq(EINVAL, errno);
    assert_true(orphan.id == 0);

    /* 非法种类被拒绝，输出身份清零。 */
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_KIND_COUNT, &orphan));
    assert_eq(EINVAL, errno);
    assert_true(orphan.id == 0);

    /* 空输出指针先被校验：不会造出半对象。 */
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, NULL));
    assert_eq(EINVAL, errno);

    /* clear：子项消失，容器留下。 */
    assert_eq(0, gui_widget_clear(fx.platform, root));
    assert_true(gui_widget_is_valid(fx.platform, root));
    assert_false(gui_widget_is_valid(fx.platform, label));
    assert_false(gui_widget_is_valid(fx.platform, button));

    /* clear 只对容器开放，set_text 只对标签开放。 */
    gui_widget_t label2;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label2));
    gui_widget_t button2;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button2));
    errno = 0;
    assert_eq(-1, gui_widget_clear(fx.platform, label2));
    assert_eq(EOPNOTSUPP, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_text(fx.platform, root, "x"));
    assert_eq(EOPNOTSUPP, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_text(fx.platform, button2, "x"));
    assert_eq(EOPNOTSUPP, errno);

    /* destroy 递归：删父之后所有旧身份都失效。 */
    assert_eq(0, gui_widget_destroy(fx.platform, root));
    assert_false(gui_widget_is_valid(fx.platform, root));
    assert_false(gui_widget_is_valid(fx.platform, label2));

    /* 已销毁的身份不再接受操作。 */
    errno = 0;
    assert_eq(-1, gui_widget_destroy(fx.platform, root));
    assert_eq(EINVAL, errno);

    gui_native_fixture_destroy(&fx);
}

static void test_text_copies_input(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    char buffer[16];
    memcpy(buffer, "HELLO", 6);
    assert_eq(0, gui_widget_set_text(fx.platform, label, buffer));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t bounds;
    assert_eq(0, gui_widget_get_bounds(fx.platform, label, &bounds));
    assert_true(bounds.width > 0);
    assert_true(bounds.height > 0);
    capture_region(fx.platform, bounds.x, bounds.y, g_region_a);

    /* 文字确实画在了画布上（否则后面的比较都是空洞的）。 */
    uint32_t background = gui_platform_get_pixel(fx.platform, 600, 400);
    assert_true(count_ink(g_region_a, background) > 0);

    /* 调用方紧接着就把缓冲改掉：标签必须仍然显示**旧副本**。 */
    memcpy(buffer, "WORLD", 6);
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    capture_region(fx.platform, bounds.x, bounds.y, g_region_b);
    assert_mem_eq(g_region_a, g_region_b, sizeof(g_region_a));

    /* 非空洞：换一段文字必须画出不同的像素。 */
    assert_eq(0, gui_widget_set_text(fx.platform, label, "WORLD"));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    capture_region(fx.platform, bounds.x, bounds.y, g_region_b);
    assert_true(memcmp(g_region_a, g_region_b, sizeof(g_region_a)) != 0);

    /* NULL 文字按空串处理。 */
    assert_eq(0, gui_widget_set_text(fx.platform, label, NULL));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_native_fixture_destroy(&fx);
}

static void test_slot_reuse_resets_metadata(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* 参考：一个从未被别的身份占用的槽。 */
    gui_widget_t reference;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &reference));
    assert_eq(0, gui_widget_set_text(fx.platform, reference, "NEW"));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    gui_rect_t reference_bounds;
    assert_eq(0, gui_widget_get_bounds(fx.platform, reference, &reference_bounds));
    capture_region(fx.platform, reference_bounds.x, reference_bounds.y, g_region_a);
    assert_eq(0, gui_widget_destroy(fx.platform, reference));

    /* 旧身份：同样的槽，带文字、隐藏、禁用，并被塞进陈旧元数据。 */
    gui_widget_t stale;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &stale));
    assert_eq(0, gui_widget_set_text(fx.platform, stale, "STALE"));
    assert_eq(0, gui_widget_set_visible(fx.platform, stale, false));
    assert_eq(0, gui_widget_set_enabled(fx.platform, stale, false));
    /* 槽下标必须在它还活着的时候记下来：销毁之后身份就查不到了。 */
    gui_native_slot_info_t stale_info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, stale, &stale_info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, stale_info.state);
    assert_eq(0, gui_native_fixture_plant_slot(fx.platform, stale, 0xffff0000u, "STALE"));
    assert_eq(0, gui_widget_destroy(fx.platform, stale));
    assert_false(gui_widget_is_valid(fx.platform, stale));

    /* 复用的槽：种类不能继承。 */
    gui_widget_t reused;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &reused));
    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    assert_eq(0, gui_widget_get_kind(fx.platform, reused, &kind));
    assert_eq(GUI_WIDGET_BUTTON, kind);

    /* 旧身份不会随槽复活。 */
    assert_false(gui_widget_is_valid(fx.platform, stale));

    /* 复用的槽：陈旧的 handler、userdata、文字、几何缓存与标志全清。 */
    gui_native_slot_info_t info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, reused, &info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, info.state);
    assert_eq(GUI_WIDGET_BUTTON, info.kind);
    assert_false(info.has_handler);
    assert_false(info.has_userdata);
    assert_false(info.has_text);
    /* 陈旧标志一个都不许留下，剩下的只有新建控件自己的默认标志。 */
    assert_eq(0u, info.flags & 0xffff0000u);
    assert_eq(GUI_NATIVE_FLAG_VISIBLE | GUI_NATIVE_FLAG_ENABLED | GUI_NATIVE_FLAG_CLICKABLE,
              info.flags);
    assert_eq(0, info.geom_x);
    assert_eq(0, info.geom_y);
    assert_eq(0, info.geom_width);
    assert_eq(0, info.geom_height);

    /* 槽真的被复用了：新旧身份落在**同一个槽下标**上。否则上面的断言
     * 只是"新槽是干净的"，根本没有测到复用。 */
    assert_eq(stale_info.index, info.index);

    assert_eq(0, gui_widget_destroy(fx.platform, reused));

    /* 复用的槽：文字、可见、使能都不能继承。 */
    gui_widget_t fresh;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &fresh));
    assert_true(fresh.id != stale.id);
    assert_eq(0, gui_widget_set_text(fx.platform, fresh, "NEW"));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    gui_rect_t fresh_bounds;
    assert_eq(0, gui_widget_get_bounds(fx.platform, fresh, &fresh_bounds));
    capture_region(fx.platform, fresh_bounds.x, fresh_bounds.y, g_region_b);

    /* 与参考逐像素相同：旧文字没留下、隐藏没留下、禁用没留下。 */
    assert_mem_eq(g_region_a, g_region_b, sizeof(g_region_a));

    gui_native_fixture_destroy(&fx);
}

static void test_foreign_parent_rejected(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    /* 在第一个平台上建一个根。 */
    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_true(root.id != 0);

    /* 平台销毁：身份不延长对象寿命。 */
    gui_native_fixture_destroy(&fx);
    assert_false(gui_widget_is_valid(NULL, root));

    /* 另一个平台：旧身份是"外平台身份"，必须被拒绝。 */
    assert_eq(0, gui_native_fixture_create(&fx, false));
    gui_widget_t child;
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &child));
    assert_eq(EINVAL, errno);
    assert_true(child.id == 0);

    /* 同一个身份在旧平台上也不再可用。 */
    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_get_kind(fx.platform, root, &kind));
    assert_eq(EINVAL, errno);
    assert_eq(GUI_WIDGET_KIND_COUNT, kind);

    gui_native_fixture_destroy(&fx);
}

static void test_ids_survive_platform_recreation(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t first;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &first));
    assert_true(first.id != 0);
    uint64_t first_id = first.id;

    /* 平台销毁并重建：身份计数器是进程全局的，不被重置。 */
    gui_native_fixture_destroy(&fx);
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t second;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &second));
    assert_true(second.id > first_id);

    /* 旧身份在新平台上不会复活。 */
    assert_false(gui_widget_is_valid(fx.platform, first));

    gui_native_fixture_destroy(&fx);
}

static void test_old_id_never_revives_after_slot_reuse(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    gui_widget_t old_widget;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &old_widget));
    uint64_t old_id = old_widget.id;
    /* 槽下标必须在它还活着的时候记下来：销毁之后身份就查不到了。 */
    gui_native_slot_info_t old_info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, old_widget, &old_info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, old_info.state);
    assert_eq(0, gui_widget_destroy(fx.platform, old_widget));
    assert_false(gui_widget_is_valid(fx.platform, old_widget));

    /* 槽回来了，身份没有回来。 */
    gui_widget_t fresh;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &fresh));
    assert_true(fresh.id != old_id);
    assert_false(gui_widget_is_valid(fx.platform, old_widget));

    /* 新旧身份落在**同一个槽下标**上：槽确实被复用了。 */
    gui_native_slot_info_t info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, fresh, &info));
    assert_eq(old_info.index, info.index);

    gui_native_fixture_destroy(&fx);
}

/* 身份耗尽：独立子进程把计数器推到末值，主进程不受影响。 */
static int run_identity_exhaustion_child(gui_platform_t *platform)
{
    gui_native_fixture_set_identity_last_id(UINT64_MAX);

    gui_widget_t out;
    errno = 0;
    if (gui_widget_create(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &out) != -1) {
        return 1; /* 身份号本该耗尽 */
    }
    if (errno != EOVERFLOW) {
        return 2;
    }
    /* 绝不许回绕：再来一次还是耗尽，而不是发出一个小身份号。 */
    errno = 0;
    if (gui_widget_create(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &out) != -1) {
        return 3;
    }
    if (errno != EOVERFLOW) {
        return 4;
    }
    if (gui_native_fixture_get_identity_last_id() != UINT64_MAX) {
        return 5; /* 计数器被改动了 */
    }
    return 0;
}

static void test_identity_exhaustion_does_not_wrap(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        int rc = run_identity_exhaustion_child(fx.platform);
        _exit(rc);
    }

    int status = 0;
    assert_eq(pid, waitpid(pid, &status, 0));
    assert_true(WIFEXITED(status));
    assert_eq(0, WEXITSTATUS(status));

    /* 主进程的身份计数器没有被污染：后续测试照常发号。 */
    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_true(root.id != 0);

    gui_native_fixture_destroy(&fx);
}

static void test_1024_widgets_and_1025th_enospc(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* 根也计入上限：第 1024 个原生控件是最后一个。 */
    for (uint32_t i = 1; i < GUI_NATIVE_CAPACITY; i++) {
        gui_widget_t label;
        errno = 0;
        assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));
        assert_true(label.id != 0);
    }

    /* 第 1025 个被拒绝，输出身份清零。 */
    gui_widget_t overflow;
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &overflow));
    assert_eq(ENOSPC, errno);
    assert_true(overflow.id == 0);

    gui_native_registry_info_t info;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &info));
    assert_eq(GUI_NATIVE_CAPACITY, info.count);
    assert_eq(GUI_NATIVE_CAPACITY, info.peak);
    assert_eq(GUI_NATIVE_CAPACITY, info.capacity);

    /* 容量被占满时，已有的控件不受影响。 */
    assert_true(gui_widget_is_valid(fx.platform, root));

    gui_native_fixture_destroy(&fx);
}

static void test_create_failure_rolls_back_reserved_slot(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    gui_native_registry_info_t before;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &before));

    /* 观察者安装失败：占用的槽必须被回滚。 */
    g_gui_test_fail_widget_observer = true;
    gui_widget_t failed;
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &failed));
    assert_eq(ENOMEM, errno);
    assert_true(failed.id == 0);
    g_gui_test_fail_widget_observer = false;

    gui_native_registry_info_t after;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &after));
    assert_eq(before.count, after.count);

    /* 回滚之后槽还能用：容量没有被这次失败吃掉。 */
    gui_widget_t good;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &good));
    assert_true(good.id != 0);

    gui_native_registry_info_t final_info;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &final_info));
    assert_eq(before.count + 1, final_info.count);

    gui_native_fixture_destroy(&fx);
}

static void test_invalid_call_leaves_registry_unchanged(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    gui_native_registry_info_t before;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &before));

    gui_widget_t out;
    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    gui_rect_t rect;
    gui_widget_t unknown = { 0 };
    unknown.id = 0x5eed5eedull;

    /* 一批非法调用：一个都不能改动注册表。 */
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_LABEL, &out));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_KIND_COUNT, &out));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_create(NULL, root, GUI_WIDGET_LABEL, &out));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, NULL));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, unknown, GUI_WIDGET_LABEL, &out));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, label, GUI_WIDGET_LABEL, &out));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_destroy(fx.platform, unknown));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_clear(fx.platform, label));
    assert_eq(EOPNOTSUPP, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_text(fx.platform, root, "x"));
    assert_eq(EOPNOTSUPP, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_visible(fx.platform, unknown, true));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_enabled(fx.platform, unknown, true));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_get_kind(fx.platform, unknown, &kind));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_get_bounds(fx.platform, unknown, &rect));
    assert_eq(EINVAL, errno);

    gui_native_registry_info_t after;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &after));
    assert_eq(before.count, after.count);
    assert_eq(before.peak, after.peak);

    /* 活着的控件一点没变。 */
    assert_true(gui_widget_is_valid(fx.platform, root));
    assert_true(gui_widget_is_valid(fx.platform, label));
    assert_eq(0, gui_widget_get_kind(fx.platform, label, &kind));
    assert_eq(GUI_WIDGET_LABEL, kind);

    gui_native_fixture_destroy(&fx);
}

/* 50 轮建树/拆树之后，原生计数、后端池与分配/释放配对都要回到基线。 */
static void test_tree_churn_returns_to_baseline(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    size_t pool_free_before = 0;
    assert_eq(0, gui_native_fixture_pool_free(fx.platform, &pool_free_before));
    gui_native_registry_info_t before;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &before));

    for (int round = 0; round < 50; round++) {
        gui_widget_t root;
        assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
        for (int i = 0; i < 4; i++) {
            gui_widget_t child;
            assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &child));
            assert_eq(0, gui_widget_set_text(fx.platform, child, "churn"));
        }
        assert_eq(0, gui_widget_destroy(fx.platform, root));
    }

    gui_native_registry_info_t after;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &after));
    assert_eq(before.count, after.count);
    /* 峰值是**历史高水位**：它只涨不跌，证明这 50 轮真的占过槽。 */
    assert_true(after.peak >= before.peak);
    assert_true(after.peak >= 5u);

    size_t pool_free_after = 0;
    assert_eq(0, gui_native_fixture_pool_free(fx.platform, &pool_free_after));
    /* 分配与释放配对：后端池回到基线（容许后端自己的碎片余量）。 */
    assert_true(pool_free_after + 4096 >= pool_free_before);

    gui_native_fixture_destroy(&fx);
}

/* 输入的生命周期与控件树互不干扰：单独关输入不删控件，新输入不继承登记。 */
static void test_input_lifecycle_leaves_widgets_alone(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_true(gui_widget_is_valid(fx.platform, root));

    /* 单独关输入：控件树不受影响。 */
    assert_not_null(fx.input);
    gui_input_destroy(fx.input);
    fx.input = NULL;
    assert_true(gui_widget_is_valid(fx.platform, root));

    /* 新输入不继承任何登记。 */
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    fx.input = gui_input_create(fx.platform, &icfg);
    assert_not_null(fx.input);
    assert_true(gui_widget_is_valid(fx.platform, root));

    gui_native_registry_info_t info;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &info));
    assert_eq(1u, info.count);

    gui_native_fixture_destroy(&fx);
}

/* 平台表分配失败：平台创建必须失败并干净回滚。 */
static void test_platform_table_fault_rolls_back(void)
{
    gui_test_reset();

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = 640;
    cfg.height = 480;
    cfg.buffer_lines = 40;

    g_gui_test_fail_widget_registry = true;
    errno = 0;
    gui_platform_t *platform = gui_platform_create(&cfg);
    assert_null(platform);
    assert_eq(ENOMEM, errno);
    g_gui_test_fail_widget_registry = false;

    /* 没有半成品平台：紧接着创建成功。 */
    platform = gui_platform_create(&cfg);
    assert_not_null(platform);
    gui_platform_destroy(platform);
}

/* 后端在注册表背后自行删除对象：身份必须立刻失效。 */
static void test_backend_delete_invalidates_identity(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    gui_native_registry_info_t before;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &before));

    /* 内部 fixture：后端直接删掉原生对象。 */
    assert_eq(0, gui_native_fixture_backend_delete(fx.platform, label));

    /* 公开面只看值句柄：身份已经没了。 */
    assert_false(gui_widget_is_valid(fx.platform, label));
    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_get_kind(fx.platform, label, &kind));
    assert_eq(EINVAL, errno);
    assert_eq(GUI_WIDGET_KIND_COUNT, kind);

    /* 槽被回收：容量没有被这次外部删除吃掉。 */
    gui_widget_t fresh;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &fresh));
    gui_native_registry_info_t after;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &after));
    assert_eq(before.count, after.count);

    gui_native_fixture_destroy(&fx);
}

/* 后端 fatal OOM：已有的独立子进程退出契约不变。 */
static int run_backend_fatal_oom_child(gui_platform_t *platform)
{
    size_t free_bytes = 0;
    if (gui_native_fixture_pool_free(platform, &free_bytes) != 0) {
        return 10;
    }
    if (free_bytes < 65536) {
        return 11;
    }

    gui_widget_t root;
    if (gui_widget_create(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root) != 0) {
        return 12;
    }
    gui_widget_t label;
    if (gui_widget_create(platform, root, GUI_WIDGET_LABEL, &label) != 0) {
        return 14;
    }

    /* 一段比原生池还大的文字：公共 API 返回 -1 / ENOMEM 而不崩溃，
     * 随后通过 GUI_ASSERT_MALLOC 触发既有的致命退出契约（_exit(1)）。 */
    size_t huge = free_bytes + 4096;
    char *text = (char *)malloc(huge + 1);
    if (!text) {
        return 13;
    }
    memset(text, 'A', huge);
    text[huge] = '\0';
    errno = 0;
    int rc = gui_widget_set_text(platform, label, text);
    free(text);
    if (rc != -1 || errno != ENOMEM) {
        return 15;
    }
    GUI_ASSERT_MALLOC(NULL);

    /* 走到这里说明致命断言没有按契约终止：失败。 */
    return 0;
}

static void test_backend_fatal_oom_exits_in_subprocess(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        int rc = run_backend_fatal_oom_child(fx.platform);
        _exit(rc);
    }

    int status = 0;
    assert_eq(pid, waitpid(pid, &status, 0));
    /* 后端 fatal OOM 的既有退出契约：进程直接退出，状态码 1。 */
    assert_true(WIFEXITED(status));
    assert_eq(1, WEXITSTATUS(status));

    gui_native_fixture_destroy(&fx);
}

/* 平台关闭：原生树随平台一起消失，池回到基线。 */
static void test_platform_destroy_releases_widget_tree(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    for (int i = 0; i < 8; i++) {
        gui_widget_t child;
        assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &child));
        assert_eq(0, gui_widget_set_text(fx.platform, child, "gone"));
    }

    /* 带活着的树销毁平台：原生树先删，display 后删，注册表最后释放。 */
    gui_native_fixture_destroy(&fx);

    /* 紧接着的平台必须完好：没有半释放的后端状态。 */
    gui_native_fixture_t again;
    assert_eq(0, gui_native_fixture_create(&again, false));
    gui_widget_t fresh;
    assert_eq(0, gui_widget_create(again.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &fresh));
    assert_true(gui_widget_is_valid(again.platform, fresh));
    gui_native_fixture_destroy(&again);
}

/* 发现项 1：BUTTON 可以作父，LABEL 是叶子。 */
static void test_button_can_parent_label_child(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* BUTTON 可以拥有子项（Task 10 把卡片容器换成 BUTTON，按钮的标题
     * 必须是 LABEL 子项）。 */
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_widget_t caption;
    errno = 0;
    assert_eq(0, gui_widget_create(fx.platform, button, GUI_WIDGET_LABEL, &caption));
    assert_eq(0, errno);

    /* 标题的文字真的生效（像素可观测）。 */
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    gui_rect_t bounds;
    assert_eq(0, gui_widget_get_bounds(fx.platform, caption, &bounds));
    capture_region(fx.platform, bounds.x, bounds.y, g_region_a);

    char buffer[16];
    memcpy(buffer, "BACK", 5);
    assert_eq(0, gui_widget_set_text(fx.platform, caption, buffer));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    capture_region(fx.platform, bounds.x, bounds.y, g_region_b);
    assert_true(memcmp(g_region_a, g_region_b, sizeof(g_region_a)) != 0);

    /* BUTTON 也可以拥有 CONTAINER 子项。 */
    gui_widget_t panel;
    assert_eq(0, gui_widget_create(fx.platform, button, GUI_WIDGET_CONTAINER, &panel));
    assert_true(gui_widget_is_valid(fx.platform, panel));

    /* LABEL 是叶子：不能作父。 */
    gui_widget_t orphan;
    errno = 0;
    assert_eq(-1, gui_widget_create(fx.platform, caption, GUI_WIDGET_LABEL, &orphan));
    assert_eq(EINVAL, errno);
    assert_true(orphan.id == 0);

    gui_native_fixture_destroy(&fx);
}

/* 发现项 3：命中与显示组的默认行为。 */
static void test_native_hit_test_and_display_defaults(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_native_backend_info_t backend;

    /* BUTTON 可点击。 */
    assert_eq(0, gui_native_fixture_query_backend(fx.platform, button, &backend));
    assert_true(backend.clickable);

    /* LABEL 不抢命中。 */
    assert_eq(0, gui_native_fixture_query_backend(fx.platform, label, &backend));
    assert_false(backend.clickable);

    /* 装饰性 CONTAINER 默认不可点击。 */
    assert_eq(0, gui_native_fixture_query_backend(fx.platform, root, &backend));
    assert_false(backend.clickable);

    /* 每个对象都在本平台的 display 上，且不属于任何 lv_group。 */
    assert_true(backend.platform_display);
    assert_false(backend.in_group);
    assert_eq(0, gui_native_fixture_query_backend(fx.platform, label, &backend));
    assert_true(backend.platform_display);
    assert_false(backend.in_group);
    assert_eq(0, gui_native_fixture_query_backend(fx.platform, button, &backend));
    assert_true(backend.platform_display);
    assert_false(backend.in_group);

    /* 原生创建不走 lv_display_get_default()：把 LVGL 的默认 display 清掉
     * 之后，创建出来的对象仍然落在本平台的 display 上。若实现取了默认
     * display，这里会拿到空指针而直接失败。 */
    assert_eq(0, gui_native_fixture_set_default_display_none());
    gui_widget_t button2;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button2));
    assert_eq(0, gui_native_fixture_query_backend(fx.platform, button2, &backend));
    assert_true(backend.platform_display);
    assert_false(backend.default_display);
    assert_eq(0, gui_native_fixture_restore_default_display(fx.platform));

    gui_native_fixture_destroy(&fx);
}



/* ══ Section: layout (test_gui_widget_layout.c, 12 cases) ══ */
#include <gui/gui.h>
#include <gui/gui_layout.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include "gui_test_runtime.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>


/* ── 测量工具 ────────────────────────────────────────────────────── */

/**
 * @brief 量出父控件的内容区原点与内容尺寸
 *
 * 用一个 (0,0) 的探针子项把内容区原点量出来；内容区尺寸由父控件的总
 * 尺寸减去两侧的"边框 + 内边距"得到（主题的边框与内边距在四边对称）。
 */
static void measure_content_box(gui_platform_t *platform, gui_widget_t parent, int32_t *out_x,
                                int32_t *out_y, int32_t *out_w, int32_t *out_h)
{
    gui_widget_t probe;
    assert_eq(0, gui_widget_create(platform, parent, GUI_WIDGET_CONTAINER, &probe));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(1);
    g.height = GUI_SIZE_PX(1);
    assert_eq(0, gui_widget_set_geometry(platform, probe, &g));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(platform, probe, &r));
    if (out_x) {
        *out_x = r.x;
    }
    if (out_y) {
        *out_y = r.y;
    }

    gui_rect_t pr;
    assert_eq(0, gui_widget_get_bounds(platform, parent, &pr));
    int32_t chrome_x = r.x - pr.x;
    int32_t chrome_y = r.y - pr.y;
    if (out_w) {
        *out_w = pr.width - 2 * chrome_x;
    }
    if (out_h) {
        *out_h = pr.height - 2 * chrome_y;
    }

    assert_eq(0, gui_widget_destroy(platform, probe));
}

/**
 * @brief 容器内容区的宽度
 *
 * 从纵轴量出"边框 + 上内边距"（横纵两侧用的是同一组刻度），再从总
 * 宽度里扣掉两侧。
 */
static int32_t content_width_from(gui_platform_t *platform, gui_widget_t container,
                                   int32_t first_item_y)
{
    gui_rect_t pr;
    assert_eq(0, gui_widget_get_bounds(platform, container, &pr));
    int32_t chrome = first_item_y - pr.y;
    return pr.width - 2 * chrome;
}

/*
 * 区域里"有墨"的行数，以及整块区域里第一个有墨的列。
 *
 * 墨 = 与背景不同的像素。标签是透明的，它身后是屏幕底色（surface），
 * 因此背景是确定的。
 */
static uint32_t count_ink_rows(gui_platform_t *platform, int32_t x, int32_t y, int32_t w,
                               int32_t h, int32_t *out_first_ink_x)
{
    uint32_t background = gui_theme_colors()->surface;
    uint32_t rows = 0;
    int32_t first_x = -1;

    for (int32_t row = 0; row < h; row++) {
        bool ink = false;
        for (int32_t col = 0; col < w; col++) {
            uint32_t pixel =
                gui_platform_get_pixel(platform, (uint32_t)(x + col), (uint32_t)(y + row));
            if (pixel != background) {
                ink = true;
                if (first_x < 0) {
                    first_x = col;
                }
                break;
            }
        }
        if (ink) {
            rows++;
        }
    }
    if (out_first_ink_x) {
        *out_first_ink_x = first_x;
    }
    return rows;
}

/* ── 类型契约 ────────────────────────────────────────────────────── */

/* 模式枚举必须能当 case 常量用。 */
static int size_mode_rank(gui_size_mode_t mode)
{
    switch (mode) {
    case GUI_SIZE_MODE_PX:
        return 1;
    case GUI_SIZE_MODE_CONTENT:
        return 2;
    case GUI_SIZE_MODE_FILL:
        return 3;
    case GUI_SIZE_MODE_COUNT:
        return 4;
    }
    return 0;
}

static void test_size_constructors_compile(void)
{
    /* 哨兵不得省略：越界的参数必须能被公共 API 拒绝。 */
    assert_eq(3, GUI_SIZE_MODE_COUNT);
    assert_eq(9, GUI_ALIGN_COUNT);
    assert_eq(3, GUI_FLOW_COUNT);
    assert_eq(3, GUI_FLOW_ALIGN_COUNT);
    assert_eq(2, GUI_TEXT_MODE_COUNT);
    assert_eq(3, GUI_TEXT_ALIGN_COUNT);

    /* 模式枚举可以当 case 常量。 */
    assert_eq(1, size_mode_rank(GUI_SIZE_MODE_PX));
    assert_eq(2, size_mode_rank(GUI_SIZE_MODE_CONTENT));
    assert_eq(3, size_mode_rank(GUI_SIZE_MODE_FILL));
    assert_eq(4, size_mode_rank(GUI_SIZE_MODE_COUNT));

    /* 构造表达式产出 gui_size_t。 */
    gui_size_t px = GUI_SIZE_PX(120);
    assert_eq(GUI_SIZE_MODE_PX, px.mode);
    assert_eq(120, px.value);

    gui_size_t content = GUI_SIZE_CONTENT;
    assert_eq(GUI_SIZE_MODE_CONTENT, content.mode);
    assert_eq(0, content.value);

    gui_size_t fill = GUI_SIZE_FILL;
    assert_eq(GUI_SIZE_MODE_FILL, fill.mode);
    assert_eq(0, fill.value);

    /* 两个命名空间不冲突：模式常量与构造表达式落在结构体的不同字段上，
     * 谁也不会把谁盖掉。 */
    gui_size_t built = { GUI_SIZE_MODE_FILL, 7 };
    assert_eq(GUI_SIZE_MODE_FILL, built.mode);
    assert_eq(7, built.value);

    /* 几何是对齐与布局的公共描述：都是可聚合的值类型。 */
    gui_geometry_t geometry = { 1, 2, GUI_SIZE_PX(3), GUI_SIZE_CONTENT };
    assert_eq(1, geometry.x);
    assert_eq(2, geometry.y);
    assert_eq(GUI_SIZE_MODE_PX, geometry.width.mode);
    assert_eq(GUI_SIZE_MODE_CONTENT, geometry.height.mode);

    gui_alignment_t alignment = { GUI_ALIGN_MID, 4, 5 };
    assert_eq(GUI_ALIGN_MID, alignment.anchor);
    assert_eq(4, alignment.x_offset);
    assert_eq(5, alignment.y_offset);

    gui_layout_t layout = { GUI_FLOW_ROW, GUI_FLOW_ALIGN_CENTER, GUI_FLOW_ALIGN_END, 2, 6, 1, 2, 3, 4 };
    assert_eq(GUI_FLOW_ROW, layout.flow);
    assert_eq(GUI_FLOW_ALIGN_CENTER, layout.main_align);
    assert_eq(GUI_FLOW_ALIGN_END, layout.cross_align);
    assert_eq(2, layout.grow);
    assert_eq(6, layout.gap);
    assert_eq(1, layout.pad_top);
    assert_eq(2, layout.pad_bottom);
    assert_eq(3, layout.pad_left);
    assert_eq(4, layout.pad_right);

    gui_scroll_t scroll = { true, false, GUI_TEXT_MODE_CLIP, GUI_TEXT_ALIGN_RIGHT };
    assert_true(scroll.horizontal);
    assert_false(scroll.vertical);
    assert_eq(GUI_TEXT_MODE_CLIP, scroll.text_mode);
    assert_eq(GUI_TEXT_ALIGN_RIGHT, scroll.text_align);
}

/* ── 几何与对齐 ──────────────────────────────────────────────────── */

static void test_geometry_sets_absolute_position_and_size(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t child;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &child));

    int32_t ox = 0;
    int32_t oy = 0;
    measure_content_box(fx.platform, root, &ox, &oy, NULL, NULL);

    gui_geometry_t g;
    g.x = 10;
    g.y = 20;
    g.width = GUI_SIZE_PX(100);
    g.height = GUI_SIZE_PX(50);
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &g));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    assert_eq(100, r.width);
    assert_eq(50, r.height);
    /* 位置是**绝对**的：相对父控件的内容区原点。 */
    assert_eq(ox + 10, r.x);
    assert_eq(oy + 20, r.y);

    /* 改位置不改尺寸。 */
    g.x = 30;
    g.y = 40;
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &g));
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    assert_eq(ox + 30, r.x);
    assert_eq(oy + 40, r.y);
    assert_eq(100, r.width);
    assert_eq(50, r.height);

    gui_native_fixture_destroy(&fx);
}

static void test_alignment_anchors_with_offsets(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t child;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &child));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(100);
    g.height = GUI_SIZE_PX(50);
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &g));

    int32_t ox = 0;
    int32_t oy = 0;
    int32_t ow = 0;
    int32_t oh = 0;
    measure_content_box(fx.platform, root, &ox, &oy, &ow, &oh);

    gui_alignment_t a;
    a.anchor = GUI_ALIGN_MID;
    a.x_offset = 5;
    a.y_offset = -3;
    assert_eq(0, gui_widget_set_alignment(fx.platform, child, &a));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    /* 锚点居中 + 偏移：偏移相对锚点计算。 */
    assert_eq(ox + (ow / 2) - (100 / 2) + 5, r.x);
    assert_eq(oy + (-3) + (oh / 2) - (50 / 2), r.y);
    /* 对齐不碰尺寸。 */
    assert_eq(100, r.width);
    assert_eq(50, r.height);

    /* 换成左上角锚点 + 偏移。 */
    a.anchor = GUI_ALIGN_TOP_LEFT;
    a.x_offset = 7;
    a.y_offset = 9;
    assert_eq(0, gui_widget_set_alignment(fx.platform, child, &a));
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    assert_eq(ox + 7, r.x);
    assert_eq(oy + 9, r.y);
    assert_eq(100, r.width);
    assert_eq(50, r.height);

    gui_native_fixture_destroy(&fx);
}

static void test_geometry_and_alignment_keep_size_source(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t child;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &child));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(100);
    g.height = GUI_SIZE_PX(50);
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &g));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    assert_eq(100, r.width);

    /* 切到锚点定位：尺寸来源不被抹掉。 */
    gui_alignment_t a = { GUI_ALIGN_TOP_LEFT, 0, 0 };
    assert_eq(0, gui_widget_set_alignment(fx.platform, child, &a));
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    assert_eq(100, r.width);
    assert_eq(50, r.height);

    /* 切回绝对定位：尺寸来源同样不被抹掉。 */
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &g));
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &r));
    assert_eq(100, r.width);
    assert_eq(50, r.height);

    gui_native_fixture_destroy(&fx);
}

/* ── FILL 与尺寸循环 ─────────────────────────────────────────────── */

static void test_fill_per_axis_and_update_order(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* 根留一点内边距：这样"父内容区"与"父总尺寸"才是两件事。 */
    gui_layout_t root_layout;
    root_layout.flow = GUI_FLOW_NONE;
    root_layout.main_align = GUI_FLOW_ALIGN_START;
    root_layout.cross_align = GUI_FLOW_ALIGN_START;
    root_layout.grow = 0;
    root_layout.gap = 0;
    root_layout.pad_top = 20;
    root_layout.pad_bottom = 20;
    root_layout.pad_left = 20;
    root_layout.pad_right = 20;
    assert_eq(0, gui_widget_set_layout(fx.platform, root, &root_layout));

    gui_layout_t row_layout;
    row_layout.flow = GUI_FLOW_ROW;
    row_layout.main_align = GUI_FLOW_ALIGN_START;
    row_layout.cross_align = GUI_FLOW_ALIGN_START;
    row_layout.grow = 0;
    row_layout.gap = 0;
    row_layout.pad_top = 0;
    row_layout.pad_bottom = 0;
    row_layout.pad_left = 0;
    row_layout.pad_right = 0;

    /*
     * 父的几何：300×200。
     *
     * 父的内边距是 0（见 row_layout），因此父的**内容区**就是 300×200
     * ——这正是 brief:22 点名的那个内容区。内容区与父的总尺寸在这里
     * 恰好相等，是有意为之：FILL 的语义是"父内容区的全长"，没有内边距
     * 时它就等于父的总尺寸，数字才读得出来。
     */
    gui_geometry_t box;
    box.x = 0;
    box.y = 0;
    box.width = GUI_SIZE_PX(300);
    box.height = GUI_SIZE_PX(200);

    /* ── 1 & 2. 内容区 300×200：FILL 宽=300 / 固定高=20；交换设置顺序等价
     * ──────────────────────────────────────────────────────────────
     *
     * "先设几何后设布局"与"先设布局后设几何"必须落到同一个结果：尺寸
     * 来源与排布是**两套**独立的描述，谁先谁后都不改变结论。 */
    gui_widget_t r1;
    gui_widget_t r2;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &r1));
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &r2));

    /* r1：先几何后布局。r2：先布局后几何。 */
    assert_eq(0, gui_widget_set_geometry(fx.platform, r1, &box));
    assert_eq(0, gui_widget_set_layout(fx.platform, r1, &row_layout));
    assert_eq(0, gui_widget_set_layout(fx.platform, r2, &row_layout));
    assert_eq(0, gui_widget_set_geometry(fx.platform, r2, &box));

    /* 父内容区的全长（在子项存在之前量：探针才是第一个排布项）。 */
    int32_t cw = 0;
    int32_t ch = 0;
    measure_content_box(fx.platform, r1, NULL, NULL, &cw, &ch);
    assert_eq(300, cw);
    assert_eq(200, ch);

    gui_widget_t d1;
    gui_widget_t d2;
    assert_eq(0, gui_widget_create(fx.platform, r1, GUI_WIDGET_CONTAINER, &d1));
    assert_eq(0, gui_widget_create(fx.platform, r2, GUI_WIDGET_CONTAINER, &d2));

    gui_geometry_t fill_w;
    fill_w.x = 0;
    fill_w.y = 0;
    fill_w.width = GUI_SIZE_FILL;
    fill_w.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, d1, &fill_w));
    assert_eq(0, gui_widget_set_geometry(fx.platform, d2, &fill_w));

    gui_rect_t b1;
    gui_rect_t b2;
    assert_eq(0, gui_widget_get_bounds(fx.platform, d1, &b1));
    assert_eq(0, gui_widget_get_bounds(fx.platform, d2, &b2));

    /* 内容区 300×200：FILL 宽=300、固定高=20。 */
    assert_eq(300, b1.width);
    assert_eq(20, b1.height);
    assert_eq(300, b2.width);
    assert_eq(20, b2.height);

    /* 交换设置顺序不改变结论。 */
    assert_eq(b1.width, b2.width);
    assert_eq(b1.height, b2.height);
    assert_eq(b1.x, b2.x);
    assert_eq(b1.y, b2.y);

    /* ── 4. ROW / COLUMN 的主轴与交叉轴 ────────────────────────────
     *
     * ROW 的主轴是横向、交叉轴是纵向；COLUMN 反过来。FILL 逐轴生效。 */

    /* 主轴（横向）FILL：宽度就是父内容区的全长。 */
    assert_eq(cw, b1.width);
    assert_eq(20, b1.height);

    /* 交叉轴（纵向）FILL：高度就是父内容区的全长，宽度不受影响。 */
    gui_geometry_t fill_h;
    fill_h.x = 0;
    fill_h.y = 0;
    fill_h.width = GUI_SIZE_PX(40);
    fill_h.height = GUI_SIZE_FILL;
    assert_eq(0, gui_widget_set_geometry(fx.platform, d1, &fill_h));
    gui_rect_t b3;
    assert_eq(0, gui_widget_get_bounds(fx.platform, d1, &b3));
    assert_eq(40, b3.width);
    assert_eq(ch, b3.height);

    /* COLUMN：主轴变成纵向。 */
    gui_widget_t column;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &column));
    assert_eq(0, gui_widget_set_geometry(fx.platform, column, &box));
    gui_layout_t column_layout = row_layout;
    column_layout.flow = GUI_FLOW_COLUMN;
    assert_eq(0, gui_widget_set_layout(fx.platform, column, &column_layout));

    gui_widget_t c1;
    assert_eq(0, gui_widget_create(fx.platform, column, GUI_WIDGET_CONTAINER, &c1));
    gui_geometry_t fill_v;
    fill_v.x = 0;
    fill_v.y = 0;
    fill_v.width = GUI_SIZE_PX(30);
    fill_v.height = GUI_SIZE_FILL;
    assert_eq(0, gui_widget_set_geometry(fx.platform, c1, &fill_v));
    gui_rect_t b4;
    assert_eq(0, gui_widget_get_bounds(fx.platform, c1, &b4));
    assert_eq(30, b4.width);
    assert_eq(ch, b4.height);

    /* FILL → PX50：另一轴不变。 */
    gui_geometry_t fixed;
    fixed.x = 0;
    fixed.y = 0;
    fixed.width = GUI_SIZE_PX(50);
    fixed.height = GUI_SIZE_FILL;
    assert_eq(0, gui_widget_set_geometry(fx.platform, d1, &fixed));
    gui_rect_t b5;
    assert_eq(0, gui_widget_get_bounds(fx.platform, d1, &b5));
    assert_eq(50, b5.width);
    assert_eq(b3.height, b5.height);

    /* ── 3. 父改宽到 400：FILL 子项跟着变宽 ──────────────────────────
     *
     * 这是产品契约「父尺寸变化重新布局」在 FILL 语义下的覆盖：FILL 是
     * **父内容区的全长**，父一改宽，子项必须立刻重新读回新的宽度。
     *
     * 这里用一个**不排布**的父（FLOW_NONE）：子项各自定位，探针落在内容
     * 区原点，量出来的内容区不会被子项挤偏（排布父里探针会被排到后面）。 */
    gui_layout_t none_layout = row_layout;
    none_layout.flow = GUI_FLOW_NONE;

    gui_widget_t p_fill;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &p_fill));
    assert_eq(0, gui_widget_set_layout(fx.platform, p_fill, &none_layout));
    assert_eq(0, gui_widget_set_geometry(fx.platform, p_fill, &box));

    gui_widget_t c_fill;
    assert_eq(0, gui_widget_create(fx.platform, p_fill, GUI_WIDGET_CONTAINER, &c_fill));
    assert_eq(0, gui_widget_set_geometry(fx.platform, c_fill, &fill_w));

    /* 父内容区 300×200（此时 FILL 子项已经在里面）。 */
    int32_t pw = 0;
    int32_t ph = 0;
    measure_content_box(fx.platform, p_fill, NULL, NULL, &pw, &ph);
    assert_eq(300, pw);
    assert_eq(200, ph);

    gui_rect_t f1;
    assert_eq(0, gui_widget_get_bounds(fx.platform, c_fill, &f1));
    assert_eq(300, f1.width);
    assert_eq(20, f1.height);

    /* 父改宽到 400：内容区变 400，FILL 子项宽 == 400。 */
    gui_geometry_t wide = box;
    wide.width = GUI_SIZE_PX(400);
    assert_eq(0, gui_widget_set_geometry(fx.platform, p_fill, &wide));

    int32_t pw2 = 0;
    measure_content_box(fx.platform, p_fill, NULL, NULL, &pw2, NULL);
    assert_eq(400, pw2);

    gui_rect_t f2;
    assert_eq(0, gui_widget_get_bounds(fx.platform, c_fill, &f2));
    assert_eq(400, f2.width);
    assert_eq(20, f2.height);
    assert_true(f2.width > f1.width);

    /* ── 5. 改父内边距：FILL 子项跟着变窄 ────────────────────────────
     *
     * 内容区扣掉父的内边距，FILL 子项跟着变窄——这与"父改尺寸"是同一
     * 条契约的另一半：FILL 跟的是**内容区**，不是父的总尺寸。 */
    gui_layout_t padded = none_layout;
    padded.pad_left = 40;
    padded.pad_right = 40;
    assert_eq(0, gui_widget_set_layout(fx.platform, p_fill, &padded));

    int32_t pw3 = 0;
    measure_content_box(fx.platform, p_fill, NULL, NULL, &pw3, NULL);
    assert_eq(320, pw3);

    gui_rect_t f3;
    assert_eq(0, gui_widget_get_bounds(fx.platform, c_fill, &f3));
    assert_eq(320, f3.width);
    assert_true(f3.width < f2.width);

    gui_native_fixture_destroy(&fx);
}

static void test_content_fill_cycle_rejected_atomically(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* 方向一：父按内容 + 子占满父 → 循环。 */
    gui_widget_t parent;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &parent));
    gui_geometry_t parent_geo;
    parent_geo.x = 0;
    parent_geo.y = 0;
    parent_geo.width = GUI_SIZE_CONTENT;
    parent_geo.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, parent, &parent_geo));

    gui_widget_t child;
    assert_eq(0, gui_widget_create(fx.platform, parent, GUI_WIDGET_CONTAINER, &child));
    gui_geometry_t child_geo;
    child_geo.x = 5;
    child_geo.y = 6;
    child_geo.width = GUI_SIZE_PX(20);
    child_geo.height = GUI_SIZE_PX(10);
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &child_geo));

    gui_rect_t before;
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &before));

    gui_geometry_t bad;
    bad.x = 0;
    bad.y = 0;
    bad.width = GUI_SIZE_FILL;
    bad.height = GUI_SIZE_PX(77);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, child, &bad));
    assert_eq(EINVAL, errno);

    /* 无部分修改：被拒绝的调用没有改动任何状态。 */
    gui_rect_t after;
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &after));
    assert_eq(before.x, after.x);
    assert_eq(before.y, after.y);
    assert_eq(before.width, after.width);
    assert_eq(before.height, after.height);

    /* 方向二：先占满父，再把父改成按内容 → 同样拒绝。 */
    gui_widget_t parent2;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &parent2));
    gui_geometry_t parent2_geo;
    parent2_geo.x = 0;
    parent2_geo.y = 0;
    parent2_geo.width = GUI_SIZE_PX(120);
    parent2_geo.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, parent2, &parent2_geo));

    gui_widget_t child2;
    assert_eq(0, gui_widget_create(fx.platform, parent2, GUI_WIDGET_CONTAINER, &child2));
    gui_geometry_t child2_geo;
    child2_geo.x = 0;
    child2_geo.y = 0;
    child2_geo.width = GUI_SIZE_FILL;
    child2_geo.height = GUI_SIZE_PX(10);
    assert_eq(0, gui_widget_set_geometry(fx.platform, child2, &child2_geo));

    gui_rect_t parent2_before;
    assert_eq(0, gui_widget_get_bounds(fx.platform, parent2, &parent2_before));

    gui_geometry_t bad2;
    bad2.x = 0;
    bad2.y = 0;
    bad2.width = GUI_SIZE_CONTENT;
    bad2.height = GUI_SIZE_PX(60);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, parent2, &bad2));
    assert_eq(EINVAL, errno);

    gui_rect_t parent2_after;
    assert_eq(0, gui_widget_get_bounds(fx.platform, parent2, &parent2_after));
    assert_eq(parent2_before.width, parent2_after.width);
    assert_eq(parent2_before.height, parent2_after.height);

    gui_native_fixture_destroy(&fx);
}

/* ── 排布 ────────────────────────────────────────────────────────── */

static void test_flow_row_and_column_place_children(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* ── 横向排布 ── */
    gui_widget_t row;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &row));
    gui_geometry_t row_geo;
    row_geo.x = 0;
    row_geo.y = 0;
    row_geo.width = GUI_SIZE_PX(300);
    row_geo.height = GUI_SIZE_PX(200);
    assert_eq(0, gui_widget_set_geometry(fx.platform, row, &row_geo));

    gui_layout_t lay;
    lay.flow = GUI_FLOW_ROW;
    lay.main_align = GUI_FLOW_ALIGN_START;
    lay.cross_align = GUI_FLOW_ALIGN_START;
    lay.grow = 0;
    lay.gap = 10;
    lay.pad_top = 0;
    lay.pad_bottom = 0;
    lay.pad_left = 0;
    lay.pad_right = 0;
    assert_eq(0, gui_widget_set_layout(fx.platform, row, &lay));

    gui_widget_t a;
    assert_eq(0, gui_widget_create(fx.platform, row, GUI_WIDGET_CONTAINER, &a));
    gui_widget_t b;
    assert_eq(0, gui_widget_create(fx.platform, row, GUI_WIDGET_CONTAINER, &b));

    gui_geometry_t item;
    item.x = 0;
    item.y = 0;
    item.width = GUI_SIZE_PX(40);
    item.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, a, &item));
    item.width = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, b, &item));

    gui_rect_t ra;
    gui_rect_t rb;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &ra));
    assert_eq(0, gui_widget_get_bounds(fx.platform, b, &rb));
    /* 横向：第二个子项在第一个之后，中间隔着 gap。 */
    assert_eq(ra.x + 40 + 10, rb.x);
    assert_eq(ra.y, rb.y);
    assert_eq(40, ra.width);
    assert_eq(60, rb.width);

    /* ── 纵向排布 ── */
    gui_widget_t column;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &column));
    row_geo.y = 220;
    assert_eq(0, gui_widget_set_geometry(fx.platform, column, &row_geo));
    lay.flow = GUI_FLOW_COLUMN;
    assert_eq(0, gui_widget_set_layout(fx.platform, column, &lay));

    gui_widget_t c;
    assert_eq(0, gui_widget_create(fx.platform, column, GUI_WIDGET_CONTAINER, &c));
    gui_widget_t d;
    assert_eq(0, gui_widget_create(fx.platform, column, GUI_WIDGET_CONTAINER, &d));
    assert_eq(0, gui_widget_set_geometry(fx.platform, c, &item));
    item.width = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, d, &item));

    gui_rect_t rc;
    gui_rect_t rd;
    assert_eq(0, gui_widget_get_bounds(fx.platform, c, &rc));
    assert_eq(0, gui_widget_get_bounds(fx.platform, d, &rd));
    /* 纵向：第二个子项在第一个之下，中间隔着 gap。 */
    assert_eq(rc.y + 20 + 10, rd.y);
    assert_eq(rc.x, rd.x);

    gui_native_fixture_destroy(&fx);
}

static void test_flow_main_alignment_centers_group(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t row;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &row));

    gui_geometry_t row_geo;
    row_geo.x = 0;
    row_geo.y = 0;
    row_geo.width = GUI_SIZE_PX(300);
    row_geo.height = GUI_SIZE_PX(200);
    assert_eq(0, gui_widget_set_geometry(fx.platform, row, &row_geo));

    gui_layout_t lay;
    lay.flow = GUI_FLOW_ROW;
    lay.main_align = GUI_FLOW_ALIGN_START;
    lay.cross_align = GUI_FLOW_ALIGN_START;
    lay.grow = 0;
    lay.gap = 10;
    lay.pad_top = 0;
    lay.pad_bottom = 0;
    lay.pad_left = 0;
    lay.pad_right = 0;
    assert_eq(0, gui_widget_set_layout(fx.platform, row, &lay));

    gui_widget_t a;
    assert_eq(0, gui_widget_create(fx.platform, row, GUI_WIDGET_CONTAINER, &a));
    gui_widget_t b;
    assert_eq(0, gui_widget_create(fx.platform, row, GUI_WIDGET_CONTAINER, &b));

    gui_geometry_t item;
    item.x = 0;
    item.y = 0;
    item.width = GUI_SIZE_PX(40);
    item.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, a, &item));
    item.width = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, b, &item));

    gui_rect_t start_a;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &start_a));
    int32_t content_w = content_width_from(fx.platform, row, start_a.y);

    /* 主轴居中：整组（40 + gap 10 + 60）居中摆放。 */
    lay.main_align = GUI_FLOW_ALIGN_CENTER;
    assert_eq(0, gui_widget_set_layout(fx.platform, row, &lay));

    gui_rect_t center_a;
    gui_rect_t center_b;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &center_a));
    assert_eq(0, gui_widget_get_bounds(fx.platform, b, &center_b));
    assert_eq(start_a.x + (content_w - 110) / 2, center_a.x);
    assert_eq(center_a.x + 40 + 10, center_b.x);

    /* 主轴靠尾：整组贴住终点。 */
    lay.main_align = GUI_FLOW_ALIGN_END;
    assert_eq(0, gui_widget_set_layout(fx.platform, row, &lay));

    gui_rect_t end_a;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &end_a));
    assert_eq(start_a.x + (content_w - 110), end_a.x);

    gui_native_fixture_destroy(&fx);
}

static void test_flow_item_size_source_is_kept(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t row;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &row));

    gui_geometry_t row_geo;
    row_geo.x = 0;
    row_geo.y = 0;
    row_geo.width = GUI_SIZE_PX(300);
    row_geo.height = GUI_SIZE_PX(200);
    assert_eq(0, gui_widget_set_geometry(fx.platform, row, &row_geo));

    gui_layout_t lay;
    lay.flow = GUI_FLOW_ROW;
    lay.main_align = GUI_FLOW_ALIGN_START;
    lay.cross_align = GUI_FLOW_ALIGN_START;
    lay.grow = 0;
    lay.gap = 0;
    lay.pad_top = 0;
    lay.pad_bottom = 0;
    lay.pad_left = 0;
    lay.pad_right = 0;
    assert_eq(0, gui_widget_set_layout(fx.platform, row, &lay));

    gui_widget_t a;
    assert_eq(0, gui_widget_create(fx.platform, row, GUI_WIDGET_CONTAINER, &a));

    /* 主轴占满父内容区，交叉轴固定。 */
    gui_geometry_t item;
    item.x = 0;
    item.y = 0;
    item.width = GUI_SIZE_FILL;
    item.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, a, &item));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &r));
    assert_eq(20, r.height);

    /* 主轴从 FILL 改成固定像素：交叉轴不受影响。 */
    item.width = GUI_SIZE_PX(50);
    assert_eq(0, gui_widget_set_geometry(fx.platform, a, &item));
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &r));
    assert_eq(50, r.width);
    assert_eq(20, r.height);

    gui_native_fixture_destroy(&fx);
}

/* ── 滚动与文本模式 ──────────────────────────────────────────────── */

static void test_wrap_clip_and_text_alignment(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    const char *long_text = "The quick brown fox jumps over the lazy dog again and again";
    assert_eq(0, gui_widget_set_text(fx.platform, label, long_text));

    /* 固定宽度：折行与裁切的分歧就发生在这个宽度上。高度由内容决定。 */
    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(80);
    g.height = GUI_SIZE_CONTENT;
    assert_eq(0, gui_widget_set_geometry(fx.platform, label, &g));

    gui_scroll_t scroll;
    scroll.horizontal = false;
    scroll.vertical = false;
    scroll.text_mode = GUI_TEXT_MODE_WRAP;
    scroll.text_align = GUI_TEXT_ALIGN_LEFT;

    /* ── 折行：长文本被排成多行 ──────────────────────────────────── */
    assert_eq(0, gui_widget_set_scroll(fx.platform, label, &scroll));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t wrap_rect;
    assert_eq(0, gui_widget_get_bounds(fx.platform, label, &wrap_rect));
    uint32_t wrap_rows = count_ink_rows(fx.platform, wrap_rect.x, wrap_rect.y, wrap_rect.width,
                                        wrap_rect.height, NULL);
    assert_true(wrap_rows >= 2);

    /* ── 裁切：长文本被切掉，只留一行 ────────────────────────────── */
    scroll.text_mode = GUI_TEXT_MODE_CLIP;
    assert_eq(0, gui_widget_set_scroll(fx.platform, label, &scroll));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t clip_rect;
    assert_eq(0, gui_widget_get_bounds(fx.platform, label, &clip_rect));
    uint32_t clip_rows = count_ink_rows(fx.platform, clip_rect.x, clip_rect.y, clip_rect.width,
                                        clip_rect.height, NULL);

    /* 折行与裁切必须**看得见**地不同。 */
    assert_true(clip_rows < wrap_rows);
    assert_true(clip_rect.height < wrap_rect.height);

    /* ── 文本对齐：起始像素随对齐方式移动 ────────────────────────── */
    gui_widget_t short_label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &short_label));
    assert_eq(0, gui_widget_set_text(fx.platform, short_label, "Hi"));
    gui_geometry_t wide;
    wide.x = 0;
    wide.y = 220; /* 避开上面那个折行标签，两者不许重叠 */
    wide.width = GUI_SIZE_PX(200);
    wide.height = GUI_SIZE_CONTENT;
    assert_eq(0, gui_widget_set_geometry(fx.platform, short_label, &wide));

    scroll.text_mode = GUI_TEXT_MODE_WRAP;
    scroll.text_align = GUI_TEXT_ALIGN_LEFT;
    assert_eq(0, gui_widget_set_scroll(fx.platform, short_label, &scroll));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t left_rect;
    assert_eq(0, gui_widget_get_bounds(fx.platform, short_label, &left_rect));
    int32_t left_x = -1;
    (void)count_ink_rows(fx.platform, left_rect.x, left_rect.y, left_rect.width, left_rect.height,
                          &left_x);
    assert_true(left_x >= 0);

    scroll.text_align = GUI_TEXT_ALIGN_CENTER;
    assert_eq(0, gui_widget_set_scroll(fx.platform, short_label, &scroll));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    gui_rect_t center_rect;
    assert_eq(0, gui_widget_get_bounds(fx.platform, short_label, &center_rect));
    int32_t center_x = -1;
    (void)count_ink_rows(fx.platform, center_rect.x, center_rect.y, center_rect.width,
                          center_rect.height, &center_x);
    assert_true(center_x > left_x);

    scroll.text_align = GUI_TEXT_ALIGN_RIGHT;
    assert_eq(0, gui_widget_set_scroll(fx.platform, short_label, &scroll));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    gui_rect_t right_rect;
    assert_eq(0, gui_widget_get_bounds(fx.platform, short_label, &right_rect));
    int32_t right_x = -1;
    (void)count_ink_rows(fx.platform, right_rect.x, right_rect.y, right_rect.width, right_rect.height,
                          &right_x);
    assert_true(right_x > center_x);

    gui_native_fixture_destroy(&fx);
}

static void test_flow_grow_padding_and_alignment(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    gui_geometry_t box;
    box.x = 0;
    box.y = 0;
    box.width = GUI_SIZE_PX(400);
    box.height = GUI_SIZE_PX(100);

    gui_layout_t row;
    row.flow = GUI_FLOW_ROW;
    row.main_align = GUI_FLOW_ALIGN_START;
    row.cross_align = GUI_FLOW_ALIGN_START;
    row.grow = 0;
    row.gap = 0;
    row.pad_top = 0;
    row.pad_bottom = 0;
    row.pad_left = 0;
    row.pad_right = 0;

    /* ── 伸展权重：剩余空间按权重分 ──────────────────────────────── */
    gui_widget_t parent;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &parent));
    assert_eq(0, gui_widget_set_geometry(fx.platform, parent, &box));
    assert_eq(0, gui_widget_set_layout(fx.platform, parent, &row));

    /* 父内容区的全长（在没有子项的时候量：探针才是第一个排布项）。 */
    int32_t content_w = 0;
    int32_t content_h = 0;
    measure_content_box(fx.platform, parent, NULL, NULL, &content_w, &content_h);
    assert_true(content_w > 0);

    /* 两个子项：伸展权重 1 与 2。 */
    gui_widget_t a;
    gui_widget_t b;
    assert_eq(0, gui_widget_create(fx.platform, parent, GUI_WIDGET_CONTAINER, &a));
    assert_eq(0, gui_widget_create(fx.platform, parent, GUI_WIDGET_CONTAINER, &b));

    gui_geometry_t item;
    item.x = 0;
    item.y = 0;
    item.width = GUI_SIZE_PX(40);
    item.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, a, &item));
    assert_eq(0, gui_widget_set_geometry(fx.platform, b, &item));

    gui_layout_t grow;
    grow.flow = GUI_FLOW_NONE;
    grow.main_align = GUI_FLOW_ALIGN_START;
    grow.cross_align = GUI_FLOW_ALIGN_START;
    grow.gap = 0;
    grow.pad_top = 0;
    grow.pad_bottom = 0;
    grow.pad_left = 0;
    grow.pad_right = 0;

    grow.grow = 1;
    assert_eq(0, gui_widget_set_layout(fx.platform, a, &grow));
    grow.grow = 2;
    assert_eq(0, gui_widget_set_layout(fx.platform, b, &grow));

    gui_rect_t ra;
    gui_rect_t rb;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &ra));
    assert_eq(0, gui_widget_get_bounds(fx.platform, b, &rb));

    /* 剩余空间按 1:2 分：两个伸展项把整条内容区分掉。 */
    assert_eq((uint32_t)content_w, (uint32_t)(ra.width + rb.width));
    /* a ≈ 1/3、b ≈ 2/3（整数除法的余数落在后一个项上）。 */
    assert_true(ra.width * 3 >= (uint32_t)content_w - 1);
    assert_true(ra.width * 3 <= (uint32_t)content_w + 1);
    assert_true(rb.width * 3 >= (uint32_t)content_w * 2 - 2);
    assert_true(rb.width * 3 <= (uint32_t)content_w * 2 + 2);

    /* 标签也能用伸展权重去适配流式父：那一支只应用 flex grow。 */
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));
    assert_eq(0, gui_widget_set_text(fx.platform, label, "L"));
    gui_layout_t label_grow = grow;
    label_grow.grow = 3;
    assert_eq(0, gui_widget_set_layout(fx.platform, label, &label_grow));

    /* 标签不接受排布字段：非默认的容器字段仍然是 EOPNOTSUPP。 */
    gui_layout_t label_layout = label_grow;
    label_layout.gap = 4;
    errno = 0;
    assert_eq(-1, gui_widget_set_layout(fx.platform, label, &label_layout));
    assert_eq(EOPNOTSUPP, errno);

    /* 与 FILL 不同：FILL 拿到的是整条内容区，伸展权重拿到的是份额。 */
    gui_widget_t fill_parent;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &fill_parent));
    assert_eq(0, gui_widget_set_geometry(fx.platform, fill_parent, &box));
    assert_eq(0, gui_widget_set_layout(fx.platform, fill_parent, &row));
    gui_widget_t fill_child;
    assert_eq(0, gui_widget_create(fx.platform, fill_parent, GUI_WIDGET_CONTAINER, &fill_child));
    gui_geometry_t fill_geo;
    fill_geo.x = 0;
    fill_geo.y = 0;
    fill_geo.width = GUI_SIZE_FILL;
    fill_geo.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, fill_child, &fill_geo));
    gui_rect_t rf;
    assert_eq(0, gui_widget_get_bounds(fx.platform, fill_child, &rf));
    assert_eq((uint32_t)content_w, (uint32_t)rf.width);
    assert_true(rf.width != ra.width);

    /* ── 内边距：父的内容区变窄，伸展份额跟着变窄 ────────────────── */
    gui_layout_t padded = row;
    padded.pad_left = 20;
    padded.pad_right = 20;
    assert_eq(0, gui_widget_set_layout(fx.platform, parent, &padded));

    gui_rect_t pa;
    gui_rect_t pb;
    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &pa));
    assert_eq(0, gui_widget_get_bounds(fx.platform, b, &pb));
    assert_eq((uint32_t)content_w - 40u, (uint32_t)(pa.width + pb.width));

    /* ── 对齐：整组在主轴上居中 ─────────────────────────────────── */
    gui_widget_t align_parent;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &align_parent));
    assert_eq(0, gui_widget_set_geometry(fx.platform, align_parent, &box));
    gui_layout_t centered = row;
    centered.main_align = GUI_FLOW_ALIGN_CENTER;
    assert_eq(0, gui_widget_set_layout(fx.platform, align_parent, &centered));

    int32_t origin_x = 0;
    int32_t align_content_w = 0;
    measure_content_box(fx.platform, align_parent, &origin_x, NULL, &align_content_w, NULL);

    gui_widget_t c1;
    gui_widget_t c2;
    assert_eq(0, gui_widget_create(fx.platform, align_parent, GUI_WIDGET_CONTAINER, &c1));
    assert_eq(0, gui_widget_create(fx.platform, align_parent, GUI_WIDGET_CONTAINER, &c2));
    gui_geometry_t fixed;
    fixed.x = 0;
    fixed.y = 0;
    fixed.width = GUI_SIZE_PX(40);
    fixed.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, c1, &fixed));
    assert_eq(0, gui_widget_set_geometry(fx.platform, c2, &fixed));

    gui_rect_t rc1;
    gui_rect_t rc2;
    assert_eq(0, gui_widget_get_bounds(fx.platform, c1, &rc1));
    assert_eq(0, gui_widget_get_bounds(fx.platform, c2, &rc2));
    /* 居中：整组（40 + 40）在内容区里居中。 */
    assert_eq(origin_x + (align_content_w - 80) / 2, rc1.x);
    assert_eq(rc1.x + 40, rc2.x);

    gui_native_fixture_destroy(&fx);
}

static void test_geometry_range_and_enum_validation(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(10);
    g.height = GUI_SIZE_PX(10);

    /* 空指针先被校验。 */
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, root, NULL));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(NULL, root, &g));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_alignment(fx.platform, root, NULL));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_layout(fx.platform, root, NULL));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_scroll(fx.platform, root, NULL));
    assert_eq(EINVAL, errno);

    /* 无效身份。 */
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, GUI_WIDGET_NONE, &g));
    assert_eq(EINVAL, errno);

    /* 越界的模式与锚点。 */
    gui_geometry_t bad_mode = g;
    bad_mode.width.mode = GUI_SIZE_MODE_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, root, &bad_mode));
    assert_eq(EINVAL, errno);

    gui_alignment_t bad_anchor = { GUI_ALIGN_COUNT, 0, 0 };
    errno = 0;
    assert_eq(-1, gui_widget_set_alignment(fx.platform, root, &bad_anchor));
    assert_eq(EINVAL, errno);

    gui_layout_t bad_flow;
    bad_flow.flow = GUI_FLOW_COUNT;
    bad_flow.main_align = GUI_FLOW_ALIGN_START;
    bad_flow.cross_align = GUI_FLOW_ALIGN_START;
    bad_flow.grow = 0;
    bad_flow.gap = 0;
    bad_flow.pad_top = 0;
    bad_flow.pad_bottom = 0;
    bad_flow.pad_left = 0;
    bad_flow.pad_right = 0;
    errno = 0;
    assert_eq(-1, gui_widget_set_layout(fx.platform, root, &bad_flow));
    assert_eq(EINVAL, errno);

    /* 标签是叶子：容器字段必须是默认值，否则 EOPNOTSUPP。 */
    gui_layout_t label_layout;
    label_layout.flow = GUI_FLOW_NONE;
    label_layout.main_align = GUI_FLOW_ALIGN_START;
    label_layout.cross_align = GUI_FLOW_ALIGN_START;
    label_layout.grow = 0;
    label_layout.gap = 4;
    label_layout.pad_top = 0;
    label_layout.pad_bottom = 0;
    label_layout.pad_left = 0;
    label_layout.pad_right = 0;
    errno = 0;
    assert_eq(-1, gui_widget_set_layout(fx.platform, label, &label_layout));
    assert_eq(EOPNOTSUPP, errno);

    /* 但伸展权重是允许的。 */
    label_layout.gap = 0;
    label_layout.grow = 2;
    assert_eq(0, gui_widget_set_layout(fx.platform, label, &label_layout));

    gui_scroll_t bad_text;
    bad_text.horizontal = false;
    bad_text.vertical = false;
    bad_text.text_mode = GUI_TEXT_MODE_COUNT;
    bad_text.text_align = GUI_TEXT_ALIGN_LEFT;
    errno = 0;
    assert_eq(-1, gui_widget_set_scroll(fx.platform, root, &bad_text));
    assert_eq(EINVAL, errno);

    bad_text.text_mode = GUI_TEXT_MODE_WRAP;
    bad_text.text_align = GUI_TEXT_ALIGN_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_set_scroll(fx.platform, root, &bad_text));
    assert_eq(EINVAL, errno);

    /* 类型不匹配是 EOPNOTSUPP（不是 EINVAL）：标签不滚动，容器不承载长文本。 */
    gui_scroll_t label_scroll;
    label_scroll.horizontal = true;
    label_scroll.vertical = false;
    label_scroll.text_mode = GUI_TEXT_MODE_WRAP;
    label_scroll.text_align = GUI_TEXT_ALIGN_LEFT;
    errno = 0;
    assert_eq(-1, gui_widget_set_scroll(fx.platform, label, &label_scroll));
    assert_eq(EOPNOTSUPP, errno);

    gui_scroll_t container_scroll;
    container_scroll.horizontal = false;
    container_scroll.vertical = false;
    container_scroll.text_mode = GUI_TEXT_MODE_CLIP;
    container_scroll.text_align = GUI_TEXT_ALIGN_LEFT;
    errno = 0;
    assert_eq(-1, gui_widget_set_scroll(fx.platform, root, &container_scroll));
    assert_eq(EOPNOTSUPP, errno);

    /* ── 正向路径：容器（与按钮）接受滚动描述 ───────────────────────
     *
     * 拒绝方向被测到了，正向方向也必须有断言：文本字段保持默认时，容器
     * 可以设滚动方向——这是公共契约，不是"碰巧没报错"。 */
    gui_scroll_t ok_scroll;
    ok_scroll.horizontal = false;
    ok_scroll.vertical = true;
    ok_scroll.text_mode = GUI_TEXT_MODE_WRAP;
    ok_scroll.text_align = GUI_TEXT_ALIGN_LEFT;
    assert_eq(0, gui_widget_set_scroll(fx.platform, root, &ok_scroll));

    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));
    assert_eq(0, gui_widget_set_scroll(fx.platform, button, &ok_scroll));

    /* 标签不滚动：不带滚动标志时仍然接受（只表达文本模式）。 */
    ok_scroll.vertical = false;
    assert_eq(0, gui_widget_set_scroll(fx.platform, label, &ok_scroll));

    /* 标签带滚动标志仍然是 EOPNOTSUPP（与上面那条不是同一件事）。 */
    ok_scroll.vertical = true;
    errno = 0;
    assert_eq(-1, gui_widget_set_scroll(fx.platform, label, &ok_scroll));
    assert_eq(EOPNOTSUPP, errno);

    /* ── 负尺寸与整数边界 ──────────────────────────────────────────
     *
     * 像素尺寸必须能被后端表达：负值与超出坐标范围的值都被拒绝，而且
     * **不先截断成一个不同的值再接受**。 */
    gui_widget_t box;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &box));
    gui_geometry_t ok_geo;
    ok_geo.x = 3;
    ok_geo.y = 4;
    ok_geo.width = GUI_SIZE_PX(30);
    ok_geo.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, box, &ok_geo));

    gui_rect_t before;
    assert_eq(0, gui_widget_get_bounds(fx.platform, box, &before));

    gui_geometry_t negative = ok_geo;
    negative.width = GUI_SIZE_PX(-1);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, box, &negative));
    assert_eq(EINVAL, errno);

    negative = ok_geo;
    negative.height = GUI_SIZE_PX(-100);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, box, &negative));
    assert_eq(EINVAL, errno);

    negative = ok_geo;
    negative.width = GUI_SIZE_PX(INT32_MIN);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, box, &negative));
    assert_eq(EINVAL, errno);

    /* 整数上界：超出后端坐标范围的值同样被拒绝。 */
    gui_geometry_t too_big = ok_geo;
    too_big.width = GUI_SIZE_PX(INT32_MAX);
    errno = 0;
    assert_eq(-1, gui_widget_set_geometry(fx.platform, box, &too_big));
    assert_eq(EINVAL, errno);

    /* 无部分修改：被拒绝的调用没有改动任何状态。 */
    gui_rect_t after;
    assert_eq(0, gui_widget_get_bounds(fx.platform, box, &after));
    assert_eq(before.x, after.x);
    assert_eq(before.y, after.y);
    assert_eq(before.width, after.width);
    assert_eq(before.height, after.height);

    /* ── get_bounds 失败清零 ─────────────────────────────────────── */
    gui_rect_t dirty;
    dirty.x = 111;
    dirty.y = 222;
    dirty.width = 333;
    dirty.height = 444;
    errno = 0;
    assert_eq(-1, gui_widget_get_bounds(fx.platform, GUI_WIDGET_NONE, &dirty));
    assert_eq(EINVAL, errno);
    assert_eq(0, dirty.x);
    assert_eq(0, dirty.y);
    assert_eq(0, dirty.width);
    assert_eq(0, dirty.height);

    gui_native_fixture_destroy(&fx);
}



/* ══ Section: appearance (test_gui_widget_appearance.c, 8 cases) ══ */
#include <gui/gui.h>
#include <gui/gui_layout.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include "gui_test_runtime.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>


/* ── 像素工具 ──────────────────────────────────────────────────────── */

#define REGION_W 200
#define REGION_H 40

static uint32_t g_region[REGION_W * REGION_H];

static void app_capture_region(gui_platform_t *platform, int32_t x, int32_t y, uint32_t *out)
{
    for (uint32_t row = 0; row < REGION_H; row++) {
        for (uint32_t col = 0; col < REGION_W; col++) {
            out[row * REGION_W + col] =
                gui_platform_get_pixel(platform, (uint32_t)(x + (int32_t)col),
                                       (uint32_t)(y + (int32_t)row));
        }
    }
}

/** 区域里有多少个像素正好是某个颜色。 */
static uint32_t count_blended_toward(const uint32_t *region, uint32_t bg, uint32_t fg)
{
    int32_t br = (int32_t)((bg >> 16) & 0xFFu);
    int32_t bgc = (int32_t)((bg >> 8) & 0xFFu);
    int32_t bb = (int32_t)(bg & 0xFFu);
    int32_t fr = (int32_t)((fg >> 16) & 0xFFu);
    int32_t fgc = (int32_t)((fg >> 8) & 0xFFu);
    int32_t fb = (int32_t)(fg & 0xFFu);
    uint32_t n = 0;
    for (uint32_t i = 0; i < REGION_W * REGION_H; i++) {
        uint32_t px = region[i];
        if (px == bg)
            continue;
        if (px == fg) {
            n++;
            continue;
        }
        int32_t pr = (int32_t)((px >> 16) & 0xFFu);
        int32_t pg = (int32_t)((px >> 8) & 0xFFu);
        int32_t pb = (int32_t)(px & 0xFFu);
        bool r_ok = (br <= fr) ? (pr >= br && pr <= fr) : (pr <= br && pr >= fr);
        bool g_ok = (bgc <= fgc) ? (pg >= bgc && pg <= fgc) : (pg <= bgc && pg >= fgc);
        bool b_ok = (bb <= fb) ? (pb >= bb && pb <= fb) : (pb <= bb && pb >= fb);
        if (r_ok && g_ok && b_ok)
            n++;
    }
    return n;
}

/* ── 类型契约 ────────────────────────────────────────────────────── */

static void test_appearance_public_types_compile(void)
{
    /* 哨兵不得省略。 */
    assert_eq(5, GUI_VARIANT_COUNT);
    assert_eq(35, GUI_COLOR_COUNT);

    /* 角色必须覆盖令牌表的每一个颜色字段：令牌表的字段全是 32 位颜色，
     * 因此字段数就是 sizeof/4。 */
    assert_eq((int)(sizeof(gui_theme_colors_t) / sizeof(uint32_t)), GUI_COLOR_COUNT);

    /* 默认构造：面板形态 + 卡片表面 / 主要文字 / 细分割线 + 正文 / 中圆角 /
     * 无 elevation + 填充 + 圆角 + 不画普通边框。 */
    gui_appearance_t def = GUI_APPEARANCE_DEFAULT;
    assert_eq(GUI_VARIANT_PANEL, def.variant);
    assert_eq(GUI_COLOR_SURFACE_CONTAINER, def.bg_role);
    assert_eq(GUI_COLOR_ON_SURFACE, def.text_role);
    assert_eq(GUI_COLOR_OUTLINE_VARIANT, def.border_role);
    assert_eq(GUI_THEME_FONT_BODY, def.font);
    assert_eq(GUI_THEME_RADIUS_MD, def.radius);
    assert_eq(GUI_THEME_ELEVATION_0, def.elevation);
    assert_true(def.filled);
    assert_true(def.rounded);
    assert_false(def.bordered);

    /* 外观结构是可聚合的值类型。 */
    gui_appearance_t built = { GUI_VARIANT_CARD, GUI_COLOR_SURFACE, GUI_COLOR_ON_SURFACE,
                               GUI_COLOR_OUTLINE, GUI_THEME_FONT_TITLE, GUI_THEME_RADIUS_LG,
                               GUI_THEME_ELEVATION_2, true, true, true };
    assert_eq(GUI_VARIANT_CARD, built.variant);
    assert_eq(GUI_COLOR_SURFACE, built.bg_role);
    assert_eq(GUI_THEME_ELEVATION_2, built.elevation);
    assert_true(built.bordered);
}

/* ── 色彩角色 ────────────────────────────────────────────────────── */

static void test_all_color_roles_map_to_tokens(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    const gui_theme_colors_t *c = gui_theme_colors();

    /* 令牌表的颜色字段顺序就是角色枚举的顺序：这张表是"枚举覆盖每一
     * 字段"的可执行版本。 */
    const uint32_t expected[35] = {
        c->primary,                   c->on_primary,
        c->primary_container,         c->on_primary_container,
        c->secondary,                 c->on_secondary,
        c->secondary_container,       c->on_secondary_container,
        c->tertiary,                  c->on_tertiary,
        c->tertiary_container,        c->on_tertiary_container,
        c->error,                     c->on_error,
        c->error_container,           c->on_error_container,
        c->success,                   c->on_success,
        c->success_container,         c->on_success_container,
        c->surface,                   c->surface_dim,
        c->on_surface,                c->surface_variant,
        c->on_surface_variant,        c->surface_container_low,
        c->surface_container,         c->surface_container_high,
        c->surface_container_highest, c->outline,
        c->outline_variant,           c->inverse_surface,
        c->inverse_on_surface,        c->scrim,
        c->shadow,
    };

    /* 35 个角色排成 7 x 5 的网格，每个 80x80，互不重叠。 */
    for (uint32_t i = 0; i < 35u; i++) {
        gui_widget_t box;
        assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &box));

        gui_geometry_t g;
        g.x = (int32_t)((i % 7u) * 84u);
        g.y = (int32_t)((i / 7u) * 84u);
        g.width = GUI_SIZE_PX(80);
        g.height = GUI_SIZE_PX(80);
        assert_eq(0, gui_widget_set_geometry(fx.platform, box, &g));

        gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;
        ap.variant = GUI_VARIANT_PLAIN;
        ap.bg_role = (gui_color_role_t)i;
        ap.filled = true;
        ap.rounded = false;
        ap.bordered = false;
        assert_eq(0, gui_widget_set_appearance(fx.platform, box, &ap));
    }

    assert_eq(0, gui_native_fixture_step(&fx, 50));

    /* 每一个角色的底色都必须真的画成令牌表里的那个颜色。 */
    for (uint32_t i = 0; i < 35u; i++) {
        uint32_t x = (i % 7u) * 84u + 40u;
        uint32_t y = (i / 7u) * 84u + 40u;
        uint32_t pixel = gui_platform_get_pixel(fx.platform, x, y);
        assert_eq(expected[i], pixel);
    }

    gui_native_fixture_destroy(&fx);
}

/* ── 创建时的默认外观 ────────────────────────────────────────────── */

static void test_appearance_defaults_per_kind(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    assert_eq(0, gui_native_fixture_step(&fx, 50));

    const gui_theme_colors_t *c = gui_theme_colors();

    /* 根是透明的全屏底板：它身后的壁纸（surface）透出来。 */
    assert_eq(c->surface, gui_platform_get_pixel(fx.platform, 600, 400));

    /* 按钮取主题里按钮的现有默认：primary 底 + on_primary 文字。 */
    gui_rect_t b;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &b));
    assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)(b.x + b.width / 2),
                                                  (uint32_t)(b.y + b.height / 2)));

    /* 标签是素面：不画底，文字是主要文字色。 */
    assert_eq(0, gui_widget_set_text(fx.platform, label, "Hi"));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    gui_rect_t l;
    assert_eq(0, gui_widget_get_bounds(fx.platform, label, &l));
    app_capture_region(fx.platform, l.x, l.y, g_region);
    assert_true(count_blended_toward(g_region, c->surface, c->on_surface) > 0);

    gui_native_fixture_destroy(&fx);
}

/* ── 表面形态 ────────────────────────────────────────────────────── */

static void test_card_plain_root_and_action_pixels(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t card;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &card));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, card, &g));

    const gui_theme_colors_t *c = gui_theme_colors();

    /* 卡片：卡片表面底 + 1px 细分割线边框 + 中圆角 + 零 elevation。 */
    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;
    ap.variant = GUI_VARIANT_CARD;
    ap.bg_role = GUI_COLOR_SURFACE_CONTAINER;
    ap.text_role = GUI_COLOR_ON_SURFACE;
    ap.border_role = GUI_COLOR_OUTLINE_VARIANT;
    ap.font = GUI_THEME_FONT_BODY;
    ap.radius = GUI_THEME_RADIUS_MD;
    ap.elevation = GUI_THEME_ELEVATION_0;
    ap.filled = true;
    ap.rounded = true;
    ap.bordered = true;
    assert_eq(0, gui_widget_set_appearance(fx.platform, card, &ap));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, card, &r));
    /* 中心是卡片表面。 */
    assert_eq(c->surface_container,
              gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60), (uint32_t)(r.y + 30)));
    /* 边缘一圈是 1px 的普通边框。 */
    assert_eq(c->outline_variant, gui_platform_get_pixel(fx.platform, (uint32_t)r.x,
                                                          (uint32_t)(r.y + 30)));

    /* 圆角：卡片左上角那个像素被圆角切掉，属于卡片背后的背景。 */
    assert_eq(c->surface, gui_platform_get_pixel(fx.platform, (uint32_t)r.x, (uint32_t)r.y));

    /* 零圆角：把圆角关掉之后，那个角上的像素就是卡片自己的边框。 */
    ap.rounded = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, card, &ap));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(c->outline_variant, gui_platform_get_pixel(fx.platform, (uint32_t)r.x,
                                                          (uint32_t)r.y));

    /* 素面：同样的控件改成透明底、无边框。 */
    ap.variant = GUI_VARIANT_PLAIN;
    ap.filled = false;
    ap.bordered = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, card, &ap));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    /* 透明底：中心透出根容器（根也是透明的）身后的壁纸。 */
    assert_eq(c->surface, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                  (uint32_t)(r.y + 30)));

    gui_native_fixture_destroy(&fx);
}

static void test_appearance_variant_kind_rules(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t container;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &container));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));

    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;

    /* 根容器：ROOT 合法，但必须是透明、无边框、无圆角、无 elevation。 */
    ap.variant = GUI_VARIANT_ROOT;
    ap.filled = false;
    ap.rounded = false;
    ap.bordered = false;
    ap.elevation = GUI_THEME_ELEVATION_0;
    assert_eq(0, gui_widget_set_appearance(fx.platform, root, &ap));

    ap.filled = true;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, root, &ap));
    assert_eq(EINVAL, errno);
    ap.filled = false;
    ap.bordered = true;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, root, &ap));
    assert_eq(EINVAL, errno);
    ap.bordered = false;
    ap.rounded = true;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, root, &ap));
    assert_eq(EINVAL, errno);
    ap.rounded = false;
    ap.elevation = GUI_THEME_ELEVATION_2;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, root, &ap));
    assert_eq(EINVAL, errno);

    /* 普通容器：PANEL / CARD / PLAIN 合法，ROOT 与 ACTION 不合法。 */
    ap.variant = GUI_VARIANT_PANEL;
    assert_eq(0, gui_widget_set_appearance(fx.platform, container, &ap));
    ap.variant = GUI_VARIANT_CARD;
    assert_eq(0, gui_widget_set_appearance(fx.platform, container, &ap));
    ap.variant = GUI_VARIANT_PLAIN;
    assert_eq(0, gui_widget_set_appearance(fx.platform, container, &ap));
    ap.variant = GUI_VARIANT_ROOT;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, container, &ap));
    assert_eq(EINVAL, errno);
    ap.variant = GUI_VARIANT_ACTION;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, container, &ap));
    assert_eq(EINVAL, errno);

    /* 按钮：ACTION / CARD / PLAIN 合法，PANEL 与 ROOT 不合法。 */
    ap.variant = GUI_VARIANT_ACTION;
    assert_eq(0, gui_widget_set_appearance(fx.platform, button, &ap));
    ap.variant = GUI_VARIANT_CARD;
    assert_eq(0, gui_widget_set_appearance(fx.platform, button, &ap));
    ap.variant = GUI_VARIANT_PLAIN;
    assert_eq(0, gui_widget_set_appearance(fx.platform, button, &ap));
    ap.variant = GUI_VARIANT_PANEL;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, button, &ap));
    assert_eq(EINVAL, errno);

    /* 标签：只有 PLAIN。 */
    ap.variant = GUI_VARIANT_PLAIN;
    assert_eq(0, gui_widget_set_appearance(fx.platform, label, &ap));
    ap.variant = GUI_VARIANT_CARD;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, label, &ap));
    assert_eq(EINVAL, errno);

    gui_native_fixture_destroy(&fx);
}

/* ── 焦点环 ──────────────────────────────────────────────────────── */

static void test_material_focus_style_overrides_base_border(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, button, &g));

    const gui_theme_colors_t *c = gui_theme_colors();

    /* 局部外观：普通边框用 surface_dim（与焦点环的 primary 明显不同）。 */
    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;
    ap.variant = GUI_VARIANT_ACTION;
    ap.bg_role = GUI_COLOR_SURFACE_CONTAINER;
    ap.text_role = GUI_COLOR_ON_SURFACE;
    ap.border_role = GUI_COLOR_SURFACE_DIM;
    ap.filled = true;
    ap.rounded = true;
    ap.bordered = true;
    assert_eq(0, gui_widget_set_appearance(fx.platform, button, &ap));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &r));

    /* 普通状态：局部边框生效（1px surface_dim），底色是局部角色。 */
    assert_eq(c->surface_dim, gui_platform_get_pixel(fx.platform, (uint32_t)r.x,
                                                      (uint32_t)(r.y + 30)));
    assert_eq(c->surface_container, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                           (uint32_t)(r.y + 30)));

    /* 聚焦：主题的 2px primary 焦点环**取代**普通局部边框。 */
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, button, true));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)r.x,
                                                  (uint32_t)(r.y + 30)));
    /* 焦点环是 2px：第二圈也是 primary。 */
    assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 1),
                                                  (uint32_t)(r.y + 30)));
    /* 局部边框没有渗进来。 */
    assert_false(gui_platform_get_pixel(fx.platform, (uint32_t)r.x, (uint32_t)(r.y + 30)) ==
                 c->surface_dim);
    /*
     * 聚焦态的填充**仍是局部外观自己的角色色**（surface_container）。
     *
     * 主题只提供所有控件共用的焦点环，不提供共用的聚焦填充：共用的聚焦
     * 填充会盖掉外观层显式表达的 bg_role（LVGL 的状态权重恒高于局部样式）。
     * 聚焦填充由外观层按变体决定（默认 ACTION 才换成 primary_container）。
     */
    assert_eq(c->surface_container, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                           (uint32_t)(r.y + 30)));
    /* 环与填充互相可区分（primary ≠ surface_container）。 */
    assert_true(gui_platform_get_pixel(fx.platform, (uint32_t)r.x, (uint32_t)(r.y + 30)) !=
                gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60), (uint32_t)(r.y + 30)));

    /* 失焦：焦点环消失，普通局部边框回来。 */
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, button, false));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(c->surface_dim, gui_platform_get_pixel(fx.platform, (uint32_t)r.x,
                                                      (uint32_t)(r.y + 30)));

    /*
     * bordered=false（默认外观）也必须看得见焦点环。
     *
     * bordered=false 的合同是"**零普通边框**"，不是"关闭主题焦点环"：
     * 普通态的边框宽度是 0（边带与填充同色），聚焦态的 2px primary 环照旧
     * 被画出来，且与聚焦填充（primary_container）不同。
     */
    {
        gui_widget_t plain;
        gui_geometry_t pg;
        gui_rect_t pr;

        assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &plain));
        pg.x = 0;
        pg.y = 100;
        pg.width = GUI_SIZE_PX(120);
        pg.height = GUI_SIZE_PX(60);
        assert_eq(0, gui_widget_set_geometry(fx.platform, plain, &pg));
        assert_eq(0, gui_widget_get_bounds(fx.platform, plain, &pr));
        assert_eq(0, gui_native_fixture_step(&fx, 50));

        /* 普通态：没有普通边框（边带与中心同色，都是 primary 填充）。 */
        assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)pr.x,
                                                     (uint32_t)(pr.y + 30)));
        assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)(pr.x + 60),
                                                     (uint32_t)(pr.y + 30)));

        /* 聚焦：环被画出来，且与聚焦填充不同。 */
        assert_eq(0, gui_native_fixture_set_focus_visual(&fx, plain, true));
        assert_eq(0, gui_native_fixture_step(&fx, 50));
        assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)pr.x,
                                                     (uint32_t)(pr.y + 30)));
        assert_eq(c->primary_container, gui_platform_get_pixel(fx.platform, (uint32_t)(pr.x + 60),
                                                               (uint32_t)(pr.y + 30)));
        assert_true(gui_platform_get_pixel(fx.platform, (uint32_t)pr.x,
                                           (uint32_t)(pr.y + 30)) !=
                    gui_platform_get_pixel(fx.platform, (uint32_t)(pr.x + 60),
                                           (uint32_t)(pr.y + 30)));

        /* 失焦：环消失，普通态仍然没有普通边框。 */
        assert_eq(0, gui_native_fixture_set_focus_visual(&fx, plain, false));
        assert_eq(0, gui_native_fixture_step(&fx, 50));
        assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)pr.x,
                                                     (uint32_t)(pr.y + 30)));
        assert_eq(c->primary, gui_platform_get_pixel(fx.platform, (uint32_t)(pr.x + 60),
                                                     (uint32_t)(pr.y + 30)));
    }

    /* 指针的位移是相对的：先把它归到视口左上角，再移到按钮上。 */
    mouse_event_t home;
    memset(&home, 0, sizeof(home));
    home.dx = INT16_MIN;
    home.dy = INT16_MIN;
    assert_eq(0, gui_native_fixture_mouse(&fx, &home, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    mouse_event_t move;
    memset(&move, 0, sizeof(move));
    move.dx = (int16_t)(r.x + 8);
    move.dy = (int16_t)(r.y + 8);
    assert_eq(0, gui_native_fixture_mouse(&fx, &move, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    /* 主题的 hover 状态没有被局部外观盖掉：悬停时底色变成 secondary。 */
    assert_eq(c->secondary, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                    (uint32_t)(r.y + 30)));

    /* 按下：主题的 pressed 状态（primary_container）。 */
    mouse_event_t press;
    memset(&press, 0, sizeof(press));
    press.buttons = 0x01u;
    assert_eq(0, gui_native_fixture_mouse(&fx, &press, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(c->primary_container, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                           (uint32_t)(r.y + 30)));

    /* 释放。 */
    mouse_event_t release;
    memset(&release, 0, sizeof(release));
    assert_eq(0, gui_native_fixture_mouse(&fx, &release, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    /* 把指针移开：局部外观的底色回来。 */
    mouse_event_t away;
    memset(&away, 0, sizeof(away));
    away.dx = INT16_MAX;
    away.dy = INT16_MAX;
    assert_eq(0, gui_native_fixture_mouse(&fx, &away, 1));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(c->surface_container, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                           (uint32_t)(r.y + 30)));

    /* 禁用：主题的 disabled 状态（surface_variant）。 */
    assert_eq(0, gui_widget_set_enabled(fx.platform, button, false));
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(c->surface_variant, gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + 60),
                                                          (uint32_t)(r.y + 30)));

    gui_native_fixture_destroy(&fx);
}

/* ── 参数校验 ────────────────────────────────────────────────────── */

static void test_bad_appearance_is_atomic(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t card;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &card));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, card, &g));

    const gui_theme_colors_t *c = gui_theme_colors();

    /* 先落一个合法外观：卡片表面底。 */
    gui_appearance_t good = GUI_APPEARANCE_DEFAULT;
    good.variant = GUI_VARIANT_CARD;
    good.bg_role = GUI_COLOR_SURFACE_CONTAINER;
    good.filled = true;
    good.rounded = false;
    good.bordered = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, card, &good));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, card, &r));
    uint32_t center_x = (uint32_t)(r.x + 60);
    uint32_t center_y = (uint32_t)(r.y + 30);
    assert_eq(c->surface_container, gui_platform_get_pixel(fx.platform, center_x, center_y));

    /* 空指针与无效身份。 */
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, NULL));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(NULL, card, &good));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, GUI_WIDGET_NONE, &good));
    assert_eq(EINVAL, errno);

    /* 越界的角色、形态与令牌层级。 */
    gui_appearance_t bad = good;
    bad.bg_role = GUI_COLOR_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    bad = good;
    bad.text_role = GUI_COLOR_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    bad = good;
    bad.border_role = GUI_COLOR_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    bad = good;
    bad.variant = GUI_VARIANT_COUNT;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    bad = good;
    bad.font = (gui_theme_font_t)(GUI_THEME_FONT_LABEL + 1);
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    bad = good;
    bad.radius = (gui_theme_radius_t)(GUI_THEME_RADIUS_FULL + 1);
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    bad = good;
    bad.elevation = (gui_theme_elevation_t)(GUI_THEME_ELEVATION_5 + 1);
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    /* 形态与种类不相容。 */
    bad = good;
    bad.variant = GUI_VARIANT_ACTION;
    errno = 0;
    assert_eq(-1, gui_widget_set_appearance(fx.platform, card, &bad));
    assert_eq(EINVAL, errno);

    /* 无部分修改：被拒绝的调用一个像素都没改。 */
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(c->surface_container, gui_platform_get_pixel(fx.platform, center_x, center_y));

    gui_native_fixture_destroy(&fx);
}

static void test_appearance_preserves_layout_padding(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t panel;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &panel));
    gui_widget_t child;
    assert_eq(0, gui_widget_create(fx.platform, panel, GUI_WIDGET_CONTAINER, &child));

    gui_geometry_t panel_geo;
    panel_geo.x = 0;
    panel_geo.y = 0;
    panel_geo.width = GUI_SIZE_PX(200);
    panel_geo.height = GUI_SIZE_PX(120);
    assert_eq(0, gui_widget_set_geometry(fx.platform, panel, &panel_geo));

    gui_geometry_t child_geo;
    child_geo.x = 0;
    child_geo.y = 0;
    child_geo.width = GUI_SIZE_PX(40);
    child_geo.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, child, &child_geo));

    /* 面板留 20px 内边距。 */
    gui_layout_t layout;
    layout.flow = GUI_FLOW_NONE;
    layout.main_align = GUI_FLOW_ALIGN_START;
    layout.cross_align = GUI_FLOW_ALIGN_START;
    layout.grow = 0;
    layout.gap = 0;
    layout.pad_top = 20;
    layout.pad_bottom = 20;
    layout.pad_left = 20;
    layout.pad_right = 20;
    assert_eq(0, gui_widget_set_layout(fx.platform, panel, &layout));

    gui_rect_t panel_rect;
    gui_rect_t child_rect;
    assert_eq(0, gui_widget_get_bounds(fx.platform, panel, &panel_rect));
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &child_rect));

    /* 面板是正常尺寸：内容区没有退化（扣掉四向 20px 内边距后仍然是正的）。
     *
     * 这一条是本测试的前提：pad 偏移必须发生在**正常内容区**上，
     * 而不是退化成一个宽 0、高 −20 的内容区。 */
    assert_eq(200, panel_rect.width);
    assert_eq(120, panel_rect.height);
    assert_true(panel_rect.width - 40 > 0);
    assert_true(panel_rect.height - 40 > 0);
    /* 子项自己的尺寸也没被面板的几何改掉。 */
    assert_eq(40, child_rect.width);
    assert_eq(20, child_rect.height);

    /* 内边距把子项顶开了。 */
    int32_t offset_x = child_rect.x - panel_rect.x;
    int32_t offset_y = child_rect.y - panel_rect.y;
    assert_true(offset_x >= 20);
    assert_true(offset_y >= 20);

    /* 换外观：外观**不改布局**，内边距仍在。 */
    gui_appearance_t appearance = GUI_APPEARANCE_DEFAULT;
    appearance.variant = GUI_VARIANT_CARD;
    appearance.bg_role = GUI_COLOR_SURFACE_CONTAINER;
    appearance.filled = true;
    appearance.rounded = true;
    /* 边框宽度保持与面板原样：普通边框会让内容区缩进 1px，那是边框的
     * 语义，不是"外观改了布局"。 */
    appearance.bordered = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, panel, &appearance));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    gui_rect_t panel_after;
    gui_rect_t child_after;
    assert_eq(0, gui_widget_get_bounds(fx.platform, panel, &panel_after));
    assert_eq(0, gui_widget_get_bounds(fx.platform, child, &child_after));
    assert_eq(panel_rect.width, panel_after.width);
    assert_eq(panel_rect.height, panel_after.height);
    assert_eq(child_rect.x, child_after.x);
    assert_eq(child_rect.y, child_after.y);
    /* 内边距仍然在：子项依旧被顶开。 */
    assert_true(child_after.x - panel_after.x >= 20);
    assert_true(child_after.y - panel_after.y >= 20);

    gui_native_fixture_destroy(&fx);
}



/* ══ Section: event (test_gui_widget_event.c, 10 cases) ══ */
#include <gui/gui.h>
#include <gui/gui_event.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include "gui_test_runtime.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>


/* ── 业务上下文与回调 ────────────────────────────────────────────── */

/**
 * @brief 业务上下文
 *
 * 回调拿到的 userdata 就是这个结构的**地址**：库不解释它、不复制它。
 */
typedef struct {
    int calls;
    gui_event_kind_t last_kind;
    gui_widget_t last_target;
    void *last_userdata;
} event_probe_t;

static void probe_handler(const gui_event_t *event, void *userdata)
{
    event_probe_t *probe = (event_probe_t *)userdata;
    probe->calls++;
    probe->last_kind = event->kind;
    probe->last_target = event->target;
    probe->last_userdata = userdata;
}

/* ── 指针驱动 ────────────────────────────────────────────────────── */

/**
 * @brief 在 (x, y) 处点一下
 *
 * 指针的位移是**相对**的，初始位置在视口中心：位移量必须相对当前绝对
 * 位置算，因此先把它归到视口左上角。
 */
static void click_at(gui_native_fixture_t *fx, int32_t x, int32_t y)
{
    mouse_event_t home;
    memset(&home, 0, sizeof(home));
    home.dx = INT16_MIN;
    home.dy = INT16_MIN;
    assert_eq(0, gui_native_fixture_mouse(fx, &home, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));

    mouse_event_t move;
    memset(&move, 0, sizeof(move));
    move.dx = (int16_t)x;
    move.dy = (int16_t)y;
    assert_eq(0, gui_native_fixture_mouse(fx, &move, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));

    mouse_event_t press;
    memset(&press, 0, sizeof(press));
    press.buttons = 0x01u;
    assert_eq(0, gui_native_fixture_mouse(fx, &press, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));

    mouse_event_t release;
    memset(&release, 0, sizeof(release));
    assert_eq(0, gui_native_fixture_mouse(fx, &release, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));
}

/* ── 事件桥接 ────────────────────────────────────────────────────── */

static void test_activate_event_reaches_button_handler(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, button, &g));

    event_probe_t probe;
    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, probe_handler, &probe));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &r));
    click_at(&fx, r.x + 60, r.y + 30);

    /* 一次真实的点击 → 一次 ACTIVATE。 */
    assert_eq(1, probe.calls);
    assert_eq(GUI_EVENT_ACTIVATE, probe.last_kind);
    /* target 是**值句柄**：就是被点中的那个按钮的身份。 */
    assert_eq(button.id, probe.last_target.id);
    /* userdata 是业务上下文的地址，原样传回。 */
    assert_true(probe.last_userdata == (void *)&probe);

    gui_native_fixture_destroy(&fx);
}

static void test_event_handler_registration_rules(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));
    gui_widget_t container;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &container));

    event_probe_t probe;
    memset(&probe, 0, sizeof(probe));

    /* ACTIVATE 只属于按钮。 */
    errno = 0;
    assert_eq(-1, gui_widget_set_event_handler(fx.platform, label, probe_handler, &probe));
    assert_eq(EOPNOTSUPP, errno);
    errno = 0;
    assert_eq(-1, gui_widget_set_event_handler(fx.platform, container, probe_handler, &probe));
    assert_eq(EOPNOTSUPP, errno);

    /* 无效身份。 */
    errno = 0;
    assert_eq(-1, gui_widget_set_event_handler(fx.platform, GUI_WIDGET_NONE, probe_handler, &probe));
    assert_eq(EINVAL, errno);

    /* 空平台。 */
    errno = 0;
    assert_eq(-1, gui_widget_set_event_handler(NULL, button, probe_handler, &probe));
    assert_eq(EINVAL, errno);

    /* 按钮可以挂。 */
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, probe_handler, &probe));

    /* 注销：回调与上下文一起被摘掉。 */
    gui_native_slot_info_t info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, button, &info));
    assert_true(info.has_handler);
    assert_true(info.has_userdata);
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, NULL, NULL));
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, button, &info));
    assert_false(info.has_handler);
    assert_false(info.has_userdata);

    gui_native_fixture_destroy(&fx);
}

static void test_child_label_and_icon_activate_parent_once(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, button, &g));

    /* 按钮的标题是它的 LABEL 子项；旁边还有一个装饰容器。 */
    gui_widget_t caption;
    assert_eq(0, gui_widget_create(fx.platform, button, GUI_WIDGET_LABEL, &caption));
    assert_eq(0, gui_widget_set_text(fx.platform, caption, "OK"));
    gui_widget_t decoration;
    assert_eq(0, gui_widget_create(fx.platform, button, GUI_WIDGET_CONTAINER, &decoration));

    gui_geometry_t sub;
    sub.x = 0;
    sub.y = 0;
    sub.width = GUI_SIZE_PX(40);
    sub.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, caption, &sub));
    assert_eq(0, gui_widget_set_geometry(fx.platform, decoration, &sub));

    event_probe_t probe;
    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, probe_handler, &probe));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &r));

    /* 点在标签上：标签不拦截命中，被激活的是按钮。 */
    click_at(&fx, r.x + 10, r.y + 10);
    assert_eq(1, probe.calls);
    assert_eq(button.id, probe.last_target.id);

    /* 点在装饰容器上：装饰容器默认不拦截。 */
    click_at(&fx, r.x + 30, r.y + 10);
    assert_eq(2, probe.calls);
    assert_eq(button.id, probe.last_target.id);

    gui_native_fixture_destroy(&fx);
}

static void test_no_duplicate_activation_from_event_bubbling(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t outer;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &outer));
    gui_widget_t inner;
    assert_eq(0, gui_widget_create(fx.platform, outer, GUI_WIDGET_BUTTON, &inner));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, outer, &g));
    g.x = 10;
    g.y = 10;
    g.width = GUI_SIZE_PX(40);
    g.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx.platform, inner, &g));

    event_probe_t inner_probe;
    event_probe_t outer_probe;
    memset(&inner_probe, 0, sizeof(inner_probe));
    memset(&outer_probe, 0, sizeof(outer_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, inner, probe_handler, &inner_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, outer, probe_handler, &outer_probe));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, inner, &r));
    click_at(&fx, r.x + 20, r.y + 10);

    /* 内层按钮被激活一次；外层不许因为冒泡再被激活一次。 */
    assert_eq(1, inner_probe.calls);
    assert_eq(inner.id, inner_probe.last_target.id);
    assert_eq(0, outer_probe.calls);

    gui_native_fixture_destroy(&fx);
}

static void test_event_handler_replace_and_unset(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, button, &g));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &r));

    event_probe_t first;
    event_probe_t second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));

    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, probe_handler, &first));
    click_at(&fx, r.x + 60, r.y + 30);
    assert_eq(1, first.calls);
    assert_eq(0, second.calls);

    /* 替换：旧回调不再被调用。 */
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, probe_handler, &second));
    click_at(&fx, r.x + 60, r.y + 30);
    assert_eq(1, first.calls);
    assert_eq(1, second.calls);

    /* 注销：谁也不被调用。 */
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, NULL, NULL));
    click_at(&fx, r.x + 60, r.y + 30);
    assert_eq(1, first.calls);
    assert_eq(1, second.calls);

    gui_native_fixture_destroy(&fx);
}

static void test_deleted_widget_does_not_deliver(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, button, &g));

    event_probe_t probe;
    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, probe_handler, &probe));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &r));

    /* 控件没了：点击那块地方不再投递。 */
    assert_eq(0, gui_widget_destroy(fx.platform, button));
    assert_false(gui_widget_is_valid(fx.platform, button));
    click_at(&fx, r.x + 60, r.y + 30);
    assert_eq(0, probe.calls);

    gui_native_fixture_destroy(&fx);
}

static void test_reused_slot_never_calls_old_handler(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));

    /* 旧控件：带一个业务回调。 */
    gui_widget_t old_button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &old_button));
    event_probe_t old_probe;
    memset(&old_probe, 0, sizeof(old_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, old_button, probe_handler, &old_probe));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, old_button, &g));

    /* 槽下标必须在它还活着的时候记下来。 */
    gui_native_slot_info_t old_info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, old_button, &old_info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, old_info.state);
    assert_true(old_info.has_handler);

    assert_eq(0, gui_widget_destroy(fx.platform, old_button));

    /* 复用的槽：同一个槽下标。 */
    gui_widget_t new_button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &new_button));
    gui_native_slot_info_t new_info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, new_button, &new_info));
    assert_eq(old_info.index, new_info.index);
    assert_true(new_button.id != old_button.id);

    /* 复用槽的新对象**没有**旧 handler。 */
    assert_false(new_info.has_handler);
    assert_false(new_info.has_userdata);

    assert_eq(0, gui_widget_set_geometry(fx.platform, new_button, &g));
    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, new_button, &r));
    click_at(&fx, r.x + 60, r.y + 30);

    /* 旧 handler 一个都没有被调用过。 */
    assert_eq(0, old_probe.calls);

    /* 给新对象挂上新回调之后，事件只走新回调。 */
    event_probe_t new_probe;
    memset(&new_probe, 0, sizeof(new_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, new_button, probe_handler, &new_probe));
    click_at(&fx, r.x + 60, r.y + 30);
    assert_eq(1, new_probe.calls);
    assert_eq(0, old_probe.calls);

    gui_native_fixture_destroy(&fx);
}

/* ── 回调期间的守卫 ──────────────────────────────────────────────── */

typedef struct {
    gui_platform_t *platform;
    gui_widget_t root;
    gui_widget_t victim;
    gui_widget_t label;
    gui_widget_t button;
    gui_appearance_t appearance;
    int create_rc;
    int create_errno;
    int destroy_rc;
    int destroy_errno;
    int clear_rc;
    int clear_errno;
    int layout_rc;
    int layout_errno;
    gui_status_t step_status;
    int step_errno;
    uint32_t delay;
    gui_widget_t created;
    int calls;

    /* 回调期间**允许**做的操作：它们不改控件树的结构。 */
    int text_rc;
    int appearance_rc;
    int visible_rc;
    int enabled_rc;
    int stats_rc;
} guard_probe_t;

static void mutating_handler(const gui_event_t *event, void *userdata)
{
    guard_probe_t *probe = (guard_probe_t *)userdata;
    probe->calls++;
    (void)event;

    probe->created.id = 0;
    errno = 0;
    probe->create_rc = gui_widget_create(probe->platform, probe->root, GUI_WIDGET_CONTAINER,
                                         &probe->created);
    probe->create_errno = errno;

    errno = 0;
    probe->destroy_rc = gui_widget_destroy(probe->platform, probe->victim);
    probe->destroy_errno = errno;

    errno = 0;
    probe->clear_rc = gui_widget_clear(probe->platform, probe->root);
    probe->clear_errno = errno;

    gui_layout_t layout;
    layout.flow = GUI_FLOW_COLUMN;
    layout.main_align = GUI_FLOW_ALIGN_CENTER;
    layout.cross_align = GUI_FLOW_ALIGN_END;
    layout.grow = 1;
    layout.gap = 3;
    layout.pad_top = 1;
    layout.pad_bottom = 2;
    layout.pad_left = 3;
    layout.pad_right = 4;
    errno = 0;
    probe->layout_rc = gui_widget_set_layout(probe->platform, probe->root, &layout);
    probe->layout_errno = errno;

    /* 嵌套步进不许写输出参数：错误路径不许留下"成功样"的延迟值。 */
    probe->delay = 12345u;
    errno = 0;
    probe->step_status = gui_platform_step(probe->platform, &probe->delay);
    probe->step_errno = errno;

    /* 不改树结构的操作在回调期间是**允许**的：守卫不许把它们一起挡掉。 */
    probe->text_rc = gui_widget_set_text(probe->platform, probe->label, "x");
    probe->appearance_rc = gui_widget_set_appearance(probe->platform, probe->button,
                                                    &probe->appearance);
    probe->visible_rc = gui_widget_set_visible(probe->platform, probe->button, true);
    probe->enabled_rc = gui_widget_set_enabled(probe->platform, probe->button, true);

    gui_platform_stats_t stats;
    probe->stats_rc = gui_platform_get_stats(probe->platform, &stats);
}

static void test_callback_mutation_guard(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, true));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t victim;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &victim));
    gui_widget_t label;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_LABEL, &label));
    gui_widget_t button;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_BUTTON, &button));

    gui_geometry_t g;
    g.x = 0;
    g.y = 0;
    g.width = GUI_SIZE_PX(120);
    g.height = GUI_SIZE_PX(60);
    assert_eq(0, gui_widget_set_geometry(fx.platform, button, &g));

    guard_probe_t probe;
    memset(&probe, 0, sizeof(probe));
    probe.platform = fx.platform;
    probe.root = root;
    probe.victim = victim;
    probe.label = label;
    probe.button = button;
    probe.appearance = GUI_APPEARANCE_DEFAULT;
    probe.appearance.variant = GUI_VARIANT_ACTION; /* 按钮用动作形态 */
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, mutating_handler, &probe));

    gui_native_registry_info_t before;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &before));

    gui_rect_t r;
    assert_eq(0, gui_widget_get_bounds(fx.platform, button, &r));
    click_at(&fx, r.x + 60, r.y + 30);

    assert_eq(1, probe.calls);

    /* 回调里改树：全部 EBUSY。 */
    assert_eq(-1, probe.create_rc);
    assert_eq(EBUSY, probe.create_errno);
    assert_eq(-1, probe.destroy_rc);
    assert_eq(EBUSY, probe.destroy_errno);
    assert_eq(-1, probe.clear_rc);
    assert_eq(EBUSY, probe.clear_errno);
    assert_eq(-1, probe.layout_rc);
    assert_eq(EBUSY, probe.layout_errno);

    /* 嵌套步进：EBUSY，而且**不**锁存永久错误。 */
    assert_eq(GUI_STATUS_ERROR, probe.step_status);
    assert_eq(EBUSY, probe.step_errno);
    /* 嵌套步进的错误路径没有写输出参数。 */
    assert_eq(12345u, probe.delay);

    /* 不改树结构的操作在回调期间是允许的。 */
    assert_eq(0, probe.text_rc);
    assert_eq(0, probe.appearance_rc);
    assert_eq(0, probe.visible_rc);
    assert_eq(0, probe.enabled_rc);
    assert_eq(0, probe.stats_rc);

    /* 无部分修改：没有半成品控件，树没有被动过。 */
    assert_eq(0, probe.created.id);
    assert_true(gui_widget_is_valid(fx.platform, victim));
    assert_true(gui_widget_is_valid(fx.platform, root));

    gui_native_registry_info_t after;
    assert_eq(0, gui_native_fixture_query_registry(fx.platform, &after));
    assert_eq(before.count, after.count);
    assert_eq(before.peak, after.peak);

    /* 回调深度是对称增减的：回调返回之后平台照常可用。 */
    assert_eq(0, gui_native_fixture_step(&fx, 50));
    assert_eq(0, gui_native_fixture_step(&fx, 50));

    /* 回调之外改树又是允许的。 */
    gui_widget_t after_cb;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &after_cb));

    gui_native_fixture_destroy(&fx);
}

/* ── 槽复用契约 ──────────────────────────────────────────────────── */

static void test_slot_not_reused_during_delete_callback(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t parent;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &parent));
    gui_widget_t victim;
    assert_eq(0, gui_widget_create(fx.platform, parent, GUI_WIDGET_CONTAINER, &victim));

    gui_native_slot_info_t victim_info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, victim, &victim_info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, victim_info.state);

    /* 在删除回调期间创建控件。 */
    gui_widget_t created;
    assert_eq(0, gui_native_fixture_create_during_delete(fx.platform, victim, parent, &created));
    assert_eq(0, gui_widget_destroy(fx.platform, victim));
    assert_false(gui_widget_is_valid(fx.platform, victim));

    /* 删除期间创建的控件必须拿到**别的**槽：旧槽此刻还站在删除回调的
     * 栈上，交给新控件会让旧身份指向新对象。 */
    assert_true(created.id != 0);
    gui_native_slot_info_t created_info;
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, created, &created_info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, created_info.state);
    assert_true(created_info.index != victim_info.index);

    gui_native_fixture_destroy(&fx);
}

/* ── 平台统计 ────────────────────────────────────────────────────── */

static void test_stats_report_real_format_and_pool_bytes(void)
{
    gui_native_fixture_t fx;
    assert_eq(0, gui_native_fixture_create(&fx, false));

    gui_platform_stats_t stats;
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats));

    /* format：平台**回读**的原生像素格式。离屏模式下就是 XRGB8888。 */
    assert_eq(GUI_PIXEL_FORMAT_XRGB8888, stats.format);

    /* 视口尺寸。 */
    assert_eq(640, stats.width);
    assert_eq(480, stats.height);

    /* 池字节：真实内存池的占用。
     *
     * 公共统计只报告"已用"，不报告"空闲"；空闲字节由宿主私有观察桥独立
     * 读出，于是这条等式是**被外部复核**的，而不是实现自己证明自己。 */
    uint64_t pool_total = 0;
    uint64_t pool_free = 0;
    uint64_t pool_max_used = 0;
    assert_eq(0, gui_native_fixture_pool_bytes(&fx, &pool_total, &pool_free, &pool_max_used));
    assert_true(pool_total > 0);
    assert_eq(pool_total, stats.pool_total);
    assert_eq(pool_total - pool_free, stats.pool_used);
    assert_true(stats.pool_used <= stats.pool_total);
    assert_true(stats.pool_max_used >= stats.pool_used);

    /* 注册表自己的字节预算：与渲染池分开报告的两笔账。 */
    assert_true(stats.registry_bytes > 0);
    assert_true(stats.registry_bytes != stats.pool_total);

    /* 渲染器标识：非空，来自平台层创建时定下的真实来源。 */
    assert_true(stats.renderer_name[0] != '\0');
    assert_true(stats.renderer_name[0] != ' ');

    /* 渲染器版本：来自被锁定的光栅化库版本，整组版本确实被填上了。
     *
     * 注意：patch 组件在真实版本里**合法地**可以为 0（被锁定的光栅化库
     * 就是 9.5.0），因此这里断言的是"整组版本不是未填的零"，而不是
     * 断言 patch 一定非零——那会是对真实版本的一句假话。 */
    assert_true(stats.renderer_version_major != 0);
    assert_true(stats.renderer_version_minor != 0);
    assert_true(stats.renderer_version_major != 0 || stats.renderer_version_minor != 0 ||
                stats.renderer_version_patch != 0);

    /* widget_count：当前**存活**的控件数。 */
    assert_eq(0, stats.widget_count);

    gui_widget_t root;
    assert_eq(0, gui_widget_create(fx.platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats));
    assert_eq(1, stats.widget_count);

    gui_widget_t child;
    assert_eq(0, gui_widget_create(fx.platform, root, GUI_WIDGET_CONTAINER, &child));
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats));
    assert_eq(2, stats.widget_count);

    assert_eq(0, gui_widget_destroy(fx.platform, child));
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats));
    assert_eq(1, stats.widget_count);

    assert_eq(0, gui_widget_destroy(fx.platform, root));
    assert_eq(0, gui_platform_get_stats(fx.platform, &stats));
    assert_eq(0, stats.widget_count);

    /* 池字节是活的：建了控件又拆掉之后，读数确实变过。 */
    assert_eq(0, gui_native_fixture_pool_bytes(&fx, &pool_total, &pool_free, &pool_max_used));
    assert_eq(pool_total, stats.pool_total);
    assert_eq(pool_total - pool_free, stats.pool_used);

    /* 失败：输出被**清零**，不留半份数据。 */
    gui_platform_stats_t dirty;
    memset(&dirty, 0xAB, sizeof(dirty));
    errno = 0;
    assert_eq(-1, gui_platform_get_stats(fx.platform, NULL));
    assert_eq(EINVAL, errno);

    memset(&dirty, 0xAB, sizeof(dirty));
    errno = 0;
    assert_eq(-1, gui_platform_get_stats(NULL, &dirty));
    assert_eq(EINVAL, errno);
    for (size_t i = 0; i < sizeof(dirty); i++) {
        assert_eq(0, ((const unsigned char *)&dirty)[i]);
    }

    gui_native_fixture_destroy(&fx);
}



/* ══ Section: focus (test_gui_focus.c, 33 cases) ══ */
#include <gui/gui.h>
#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include "gui_test_runtime.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>


/* ── 扫描码（Set 1） ────────────────────────────────────────────── */

#define KEY_A_DOWN      0x1Eu
#define KEY_A_UP        0x9Eu
#define KEY_ENTER_DOWN  0x1Cu
#define KEY_ENTER_UP    0x9Cu
#define KEY_TAB_DOWN    0x0Fu
#define KEY_TAB_UP      0x8Fu
#define KEY_LSHIFT_DOWN 0x2Au
#define KEY_LSHIFT_UP   0xAAu
#define KEY_SPACE_DOWN  0x39u
#define KEY_SPACE_UP    0xB9u

/* ── 控件构造 ────────────────────────────────────────────────────── */

static gui_widget_t make_root(gui_native_fixture_t *fx)
{
    gui_widget_t root;

    assert_eq(0, gui_widget_create(fx->platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    return root;
}

static gui_widget_t make_button(gui_native_fixture_t *fx, gui_widget_t parent, int32_t x,
                                int32_t y)
{
    gui_widget_t btn;
    gui_geometry_t g;

    assert_eq(0, gui_widget_create(fx->platform, parent, GUI_WIDGET_BUTTON, &btn));
    g.x = x;
    g.y = y;
    g.width = GUI_SIZE_PX(90);
    g.height = GUI_SIZE_PX(40);
    assert_eq(0, gui_widget_set_geometry(fx->platform, btn, &g));
    return btn;
}

static gui_widget_t make_label(gui_native_fixture_t *fx, gui_widget_t parent, int32_t x,
                               int32_t y)
{
    gui_widget_t label;
    gui_geometry_t g;

    assert_eq(0, gui_widget_create(fx->platform, parent, GUI_WIDGET_LABEL, &label));
    g.x = x;
    g.y = y;
    g.width = GUI_SIZE_PX(40);
    g.height = GUI_SIZE_PX(20);
    assert_eq(0, gui_widget_set_geometry(fx->platform, label, &g));
    return label;
}

/* ── 键盘与指针驱动 ──────────────────────────────────────────────── */

static void feed_keys(gui_native_fixture_t *fx, const uint8_t *bytes, size_t len)
{
    assert_eq(0, gui_native_fixture_keys(fx, bytes, len));
}

static void step(gui_native_fixture_t *fx, uint64_t advance_ms)
{
    assert_eq(0, gui_native_fixture_step(fx, advance_ms));
}

/* 按一次键（按下 + 释放 + 一步）。 */
static void press_key(gui_native_fixture_t *fx, uint8_t down, uint8_t up)
{
    const uint8_t bytes[2] = { down, up };

    feed_keys(fx, bytes, sizeof(bytes));
    step(fx, 20);
}

/* ── 业务回调探针 ────────────────────────────────────────────────── */

typedef struct {
    gui_input_t *input;
    gui_platform_t *platform;
    gui_widget_t other;
    int calls;

    int reg_rc;
    int reg_errno;
    int unreg_rc;
    int unreg_errno;
    int set_rc;
    int set_errno;
    int move_rc;
    int move_errno;
    int init_rc;
    int init_errno;

    int get_rc;
    int get_errno;
    gui_widget_t got;

    int destroy_rc;
    int destroy_errno;
} focus_guard_probe_t;

static void guard_handler(const gui_event_t *event, void *userdata)
{
    focus_guard_probe_t *probe = (focus_guard_probe_t *)userdata;

    probe->calls++;

    /* 只读查询在业务回调里**允许**：返回最后已提交的选择。 */
    errno = 0;
    probe->get_rc = gui_focus_get(probe->input, &probe->got);
    probe->get_errno = errno;

    /* 变更一律 EBUSY。 */
    errno = 0;
    probe->reg_rc = gui_focus_register(probe->input, probe->other, GUI_FOCUS_CLICK);
    probe->reg_errno = errno;

    errno = 0;
    probe->unreg_rc = gui_focus_unregister(probe->input, probe->other);
    probe->unreg_errno = errno;

    errno = 0;
    probe->set_rc = gui_focus_set(probe->input, probe->other);
    probe->set_errno = errno;

    errno = 0;
    probe->move_rc = gui_focus_move(probe->input, GUI_FOCUS_FORWARD);
    probe->move_errno = errno;

    errno = 0;
    probe->init_rc = gui_focus_set_initial_policy(probe->input, GUI_FOCUS_INITIAL_MANUAL);
    probe->init_errno = errno;

    /* 业务回调里删除树同样被拒绝（两种守卫不得混淆）。 */
    errno = 0;
    probe->destroy_rc = gui_widget_destroy(probe->platform, probe->other);
    probe->destroy_errno = errno;
}

typedef struct {
    int calls;
    gui_widget_t last_target;
} activate_probe_t;

static void activate_handler(const gui_event_t *event, void *userdata)
{
    activate_probe_t *probe = (activate_probe_t *)userdata;

    probe->calls++;
    probe->last_target = event->target;
}

/* A business callback that tries to delete the tree: the callback guard rejects it. */
typedef struct {
    gui_platform_t *platform;
    gui_widget_t victim;
    int calls;
    int destroy_rc;
    int destroy_errno;
} destroy_guard_probe_t;

static void destroy_guard_handler(const gui_event_t *event, void *userdata)
{
    destroy_guard_probe_t *probe = (destroy_guard_probe_t *)userdata;

    (void)event;
    probe->calls++;
    errno = 0;
    probe->destroy_rc = gui_widget_destroy(probe->platform, probe->victim);
    probe->destroy_errno = errno;
}

/* 在 (x, y) 处点一下。 */
static void focus_click_at(gui_native_fixture_t *fx, int32_t x, int32_t y)
{
    mouse_event_t ev;

    memset(&ev, 0, sizeof(ev));
    ev.dx = INT16_MIN;
    ev.dy = INT16_MIN;
    assert_eq(0, gui_native_fixture_mouse(fx, &ev, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));

    memset(&ev, 0, sizeof(ev));
    ev.dx = (int16_t)x;
    ev.dy = (int16_t)y;
    assert_eq(0, gui_native_fixture_mouse(fx, &ev, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));

    memset(&ev, 0, sizeof(ev));
    ev.buttons = 0x01u;
    assert_eq(0, gui_native_fixture_mouse(fx, &ev, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));

    memset(&ev, 0, sizeof(ev));
    assert_eq(0, gui_native_fixture_mouse(fx, &ev, 1));
    assert_eq(0, gui_native_fixture_step(fx, 50));
}

static void click_widget(gui_native_fixture_t *fx, gui_widget_t widget)
{
    gui_rect_t r;

    assert_eq(0, gui_widget_get_bounds(fx->platform, widget, &r));
    focus_click_at(fx, r.x + r.width / 2, r.y + r.height / 2);
}

/* 统计控件矩形内的"主题 primary 焦点环"像素数量。 */
static uint32_t count_primary_pixels(gui_platform_t *platform, const gui_rect_t *area)
{
    uint32_t count = 0;
    uint32_t color = gui_theme_colors()->primary;
    int32_t y;

    for (y = area->y; y < area->y + area->height; y++) {
        int32_t x;

        for (x = area->x; x < area->x + area->width; x++) {
            if (gui_platform_get_pixel(platform, (uint32_t)x, (uint32_t)y) == color) {
                count++;
            }
        }
    }
    return count;
}

/* ═══════════════════════════════════════════════════════════════════
 * Task 7：登记模式、策略与生命周期事务
 * ═══════════════════════════════════════════════════════════════════ */

static void test_focus_registration_modes(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t button;
    gui_widget_t out;

    /* ── UNSET 行为 ────────────────────────────────────────────── */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    button = make_button(&fx, root, 10, 10);

    /* UNSET：get 是 NONE、move 成功、set(NONE) 成功、set 其他 EINVAL。 */
    assert_eq(0, gui_focus_get(fx.input, &out));
    assert_eq(0, out.id);
    assert_eq(0, gui_focus_move(fx.input, GUI_FOCUS_FORWARD));
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    errno = 0;
    assert_eq(-1, gui_focus_set(fx.input, button));
    assert_eq(EINVAL, errno);

    /* 失败登记不锁定模式：仍然可以成功登记。 */
    errno = 0;
    assert_eq(-1, gui_focus_register(fx.input, button, (gui_focus_policy_t)99));
    assert_eq(EINVAL, errno);
    assert_eq(0, gui_focus_register(fx.input, button, GUI_FOCUS_TAB));

    /* 全注销后焦点清空，仍可重新登记。 */
    assert_eq(0, gui_focus_unregister(fx.input, button));
    out.id = 0x1234u;
    assert_eq(0, gui_focus_get(fx.input, &out));
    assert_eq(0, out.id);
    assert_eq(0, gui_focus_register(fx.input, button, GUI_FOCUS_TAB));

    gui_native_fixture_destroy(&fx);
}

static void test_callback_focus_mutation_guard(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t button;
    gui_widget_t other;
    gui_widget_t got;
    focus_guard_probe_t probe;
    bool click_focusable = true;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    button = make_button(&fx, root, 10, 10);
    other = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, button, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, button));

    memset(&probe, 0, sizeof(probe));
    probe.input = fx.input;
    probe.platform = fx.platform;
    probe.other = other;
    assert_eq(0, gui_widget_set_event_handler(fx.platform, button, guard_handler, &probe));

    click_widget(&fx, button);
    assert_eq(1, probe.calls);

    /* 变更一律 EBUSY。 */
    assert_eq(-1, probe.reg_rc);
    assert_eq(EBUSY, probe.reg_errno);
    assert_eq(-1, probe.unreg_rc);
    assert_eq(EBUSY, probe.unreg_errno);
    assert_eq(-1, probe.set_rc);
    assert_eq(EBUSY, probe.set_errno);
    assert_eq(-1, probe.move_rc);
    assert_eq(EBUSY, probe.move_errno);
    assert_eq(-1, probe.init_rc);
    assert_eq(EBUSY, probe.init_errno);

    /* 业务回调里删除树被拒绝（两种守卫不得混淆）。 */
    assert_eq(-1, probe.destroy_rc);
    assert_eq(EBUSY, probe.destroy_errno);

    /* 只读查询允许，并返回最后已提交的按钮身份。 */
    assert_eq(0, probe.get_rc);
    assert_eq(button.id, probe.got.id);

    /* 选择没被偷换。 */
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(button.id, got.id);

    /* 登记没发生：other 仍未登记（对它 set 会失败）。 */
    errno = 0;
    assert_eq(-1, gui_focus_set(fx.input, other));
    assert_eq(EINVAL, errno);

    /* 策略没变：TAB 策略的按钮不带 CLICK_FOCUSABLE。 */
    assert_eq(0, gui_native_fixture_query_click_focusable(fx.platform, button, &click_focusable));
    assert_false(click_focusable);

    gui_native_fixture_destroy(&fx);
}

static void test_register_duplicate_updates_policy_at_capacity(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t buttons[130];
    gui_widget_t order[8];
    gui_widget_t label;
    gui_widget_t foreign;
    bool click_focusable = false;
    int count;
    int i;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);

    /* 128 项登记全部成功。 */
    for (i = 0; i < 128; i++) {
        buttons[i] = make_button(&fx, root, 10, 10);
        assert_eq(0, gui_focus_register(fx.input, buttons[i], GUI_FOCUS_TAB));
    }

    /* 第 129 项：ENOSPC。 */
    buttons[128] = make_button(&fx, root, 10, 10);
    errno = 0;
    assert_eq(-1, gui_focus_register(fx.input, buttons[128], GUI_FOCUS_TAB));
    assert_eq(ENOSPC, errno);

    /* 满表重复登记成功，且位置不变。 */
    count = gui_native_fixture_query_focus_order(&fx, order, 8);
    assert_eq(8, count);
    assert_eq(buttons[0].id, order[0].id);
    assert_eq(buttons[1].id, order[1].id);

    assert_eq(0, gui_focus_register(fx.input, buttons[0], GUI_FOCUS_CLICK));
    count = gui_native_fixture_query_focus_order(&fx, order, 8);
    assert_eq(8, count);
    assert_eq(buttons[0].id, order[0].id);
    assert_eq(buttons[1].id, order[1].id);

    /* 策略确实被更新了：CLICK 策略立即同步 CLICK_FOCUSABLE。 */
    assert_eq(0, gui_native_fixture_query_click_focusable(fx.platform, buttons[0],
                                                          &click_focusable));
    assert_true(click_focusable);

    /* 非按钮：EOPNOTSUPP。 */
    label = make_label(&fx, root, 10, 200);
    errno = 0;
    assert_eq(-1, gui_focus_register(fx.input, label, GUI_FOCUS_TAB));
    assert_eq(EOPNOTSUPP, errno);

    /* 失效身份：EINVAL。 */
    {
        gui_widget_t dead = make_button(&fx, root, 10, 300);

        assert_eq(0, gui_widget_destroy(fx.platform, dead));
        errno = 0;
        assert_eq(-1, gui_focus_register(fx.input, dead, GUI_FOCUS_TAB));
        assert_eq(EINVAL, errno);
    }

    /* 外平台身份：解析层就拒绝。 */
    assert_eq(0, gui_native_fixture_create_foreign_widget(fx.platform, false, &foreign));
    errno = 0;
    assert_eq(-1, gui_focus_register(fx.input, foreign, GUI_FOCUS_TAB));
    assert_eq(EINVAL, errno);
    gui_native_fixture_free_foreign_widget(fx.platform);

    /* 外 display：归属层拒绝。 */
    assert_eq(0, gui_native_fixture_create_foreign_widget(fx.platform, true, &foreign));
    errno = 0;
    assert_eq(-1, gui_focus_register(fx.input, foreign, GUI_FOCUS_TAB));
    assert_eq(EINVAL, errno);
    gui_native_fixture_free_foreign_widget(fx.platform);

    gui_native_fixture_destroy(&fx);
}

static void test_unregister_current_uses_original_successor(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t c;
    gui_widget_t click_only;
    gui_widget_t disabled;
    gui_widget_t got;
    gui_widget_t receiver;


    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);
    c = make_button(&fx, root, 230, 10);
    click_only = make_button(&fx, root, 340, 10);
    disabled = make_button(&fx, root, 450, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, click_only, GUI_FOCUS_CLICK));
    assert_eq(0, gui_focus_register(fx.input, disabled, GUI_FOCUS_TAB));
    assert_eq(0, gui_widget_set_enabled(fx.platform, disabled, false));

    /* 焦点在 b。 */
    assert_eq(0, gui_focus_set(fx.input, b));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(b.id, got.id);

    /* 注销当前项 → 按移除前的位置落到后继（c）。 */
    assert_eq(0, gui_focus_unregister(fx.input, b));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(c.id, got.id);

    /* 真实接收者也是 c：不能只看表成员。 */
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(c.id, receiver.id);

    /* 只剩一项：注销它 → NONE。 */
    assert_eq(0, gui_focus_unregister(fx.input, c));
    assert_eq(0, gui_focus_unregister(fx.input, click_only));
    assert_eq(0, gui_focus_unregister(fx.input, disabled));
    assert_eq(0, gui_focus_unregister(fx.input, a));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    gui_native_fixture_destroy(&fx);
}

static void test_unregister_noncurrent_preserves_active_receiver(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;
    gui_widget_t receiver;

    activate_probe_t probe;
    const uint8_t enter_down[] = { KEY_ENTER_DOWN };

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, b));

    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, b, activate_handler, &probe));

    /* 按住 Enter：b 是当前焦点。 */
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    assert_eq(0, probe.calls);

    /* 注销**非**当前项 a：b 仍然接收按键，不被取消。 */
    assert_eq(0, gui_focus_unregister(fx.input, a));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(b.id, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(b.id, receiver.id);

    /* 释放：b 被激活恰好一次。 */
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(1, probe.calls);
    assert_eq(b.id, probe.last_target.id);

    gui_native_fixture_destroy(&fx);
}

static void test_native_unregister_input_destroy_widget_destroy(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t button;
    gui_widget_t got;
    gui_input_config_t icfg;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    button = make_button(&fx, root, 10, 10);
    assert_eq(0, gui_focus_register(fx.input, button, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, button));

    /* 单独销毁 input：控件仍然有效。 */
    gui_input_destroy(fx.input);
    fx.input = NULL;
    assert_true(gui_widget_is_valid(fx.platform, button));

    /* 第二个 input 没有旧登记。 */
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *second = gui_input_create(fx.platform, &icfg);
    assert_not_null(second);
    assert_eq(0, gui_focus_get(second, &got));
    assert_eq(0, got.id);
    /* 旧身份也没有登记：set 它失败。 */
    errno = 0;
    assert_eq(-1, gui_focus_set(second, button));
    assert_eq(EINVAL, errno);
    gui_input_destroy(second);

    /* 销毁控件：身份立即失效。 */
    assert_eq(0, gui_widget_destroy(fx.platform, button));
    assert_false(gui_widget_is_valid(fx.platform, button));

    gui_native_fixture_destroy(&fx);
}

static void test_delete_subtree_skips_all_doomed_descendants(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t box;
    gui_widget_t child;
    gui_widget_t survivor;
    gui_widget_t got;
    gui_widget_t receiver;


    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    box = make_button(&fx, root, 10, 10);
    child = make_button(&fx, box, 20, 60);
    survivor = make_button(&fx, root, 300, 10);

    /* 焦点在子按钮上；父按钮与子按钮都在册。 */
    assert_eq(0, gui_focus_register(fx.input, box, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, child, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, survivor, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, child));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(child.id, got.id);

    /* 删除整棵子树：两个条目都被摘掉，焦点跳过它们落到后继。 */
    assert_eq(0, gui_widget_destroy(fx.platform, box));
    assert_false(gui_widget_is_valid(fx.platform, box));
    assert_false(gui_widget_is_valid(fx.platform, child));

    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(survivor.id, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(survivor.id, receiver.id);

    /* 登记表里不再有待删子树的条目。 */
    {
        gui_widget_t order[8];
        int count = gui_native_fixture_query_focus_order(&fx, order, 8);

        assert_eq(1, count);
        assert_eq(survivor.id, order[0].id);
    }

    gui_native_fixture_destroy(&fx);
}

static void test_input_destroy_detaches_all_observers(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t button;
    gui_input_config_t icfg;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    button = make_button(&fx, root, 10, 10);
    assert_eq(0, gui_focus_register(fx.input, button, GUI_FOCUS_TAB));

    /* 销毁 input：焦点观察者全部被卸载。 */
    gui_input_destroy(fx.input);
    fx.input = NULL;

    /* 控件随后被销毁：不得触碰已释放的 input。 */
    assert_eq(0, gui_widget_destroy(fx.platform, button));
    assert_false(gui_widget_is_valid(fx.platform, button));

    /* 新建的 input 没有旧登记。 */
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *second = gui_input_create(fx.platform, &icfg);
    assert_not_null(second);
    {
        gui_widget_t got;

        assert_eq(0, gui_focus_get(second, &got));
        assert_eq(0, got.id);
    }
    gui_input_destroy(second);

    gui_native_fixture_destroy(&fx);
}

/* ═══════════════════════════════════════════════════════════════════
 * Task 8：选择历史、MANUAL、清空与取消协议
 * ═══════════════════════════════════════════════════════════════════ */

static void test_manual_first_tab_and_shift_tab(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t c;
    gui_widget_t got;

    /* ── 正向首次 Tab → 第一个可用 Tab 项 ─────────────────────── */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);
    c = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_set_initial_policy(fx.input, GUI_FOCUS_INITIAL_MANUAL));
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));

    /* MANUAL：跨 step 仍然是 NONE。 */
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 首次正向 Tab → a。 */
    press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    gui_native_fixture_destroy(&fx);

    /* ── 反向首次 Tab → 最后一个可用 Tab 项 ───────────────────── */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);
    c = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_set_initial_policy(fx.input, GUI_FOCUS_INITIAL_MANUAL));
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));

    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* Shift-Tab 首次 → c（最后一个）。 */
    {
        const uint8_t shift_tab[] = { KEY_LSHIFT_DOWN, KEY_TAB_DOWN, KEY_TAB_UP,
                                      KEY_LSHIFT_UP };

        feed_keys(&fx, shift_tab, sizeof(shift_tab));
        step(&fx, 20);
    }
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(c.id, got.id);

    gui_native_fixture_destroy(&fx);
}

static void test_auto_first_and_initial_policy_change(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    /* AUTO_FIRST：首次可用 Tab 登记建立选择。 */
    assert_eq(0, gui_focus_set_initial_policy(fx.input, GUI_FOCUS_INITIAL_AUTO_FIRST));
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    /* 改变策略不偷换已有焦点。 */
    assert_eq(0, gui_focus_set_initial_policy(fx.input, GUI_FOCUS_INITIAL_MANUAL));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    /* 登记新项也不改变已有选择（AUTO_FIRST 只管"首次"）。 */
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    gui_native_fixture_destroy(&fx);

    /* MANUAL：登记不建立选择。 */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);

    assert_eq(0, gui_focus_set_initial_policy(fx.input, GUI_FOCUS_INITIAL_MANUAL));
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    gui_native_fixture_destroy(&fx);
}

static void test_stable_refresh_keeps_active_key(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;
    activate_probe_t probe;
    const uint8_t enter_down[] = { KEY_ENTER_DOWN };

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, a, activate_handler, &probe));

    /* 真实 DOWN → 跨三次 step → UP。 */
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    step(&fx, 200);
    step(&fx, 200);
    step(&fx, 200);

    /* 按住期间没有激活。 */
    assert_eq(0, probe.calls);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    /* 释放后激活一次。 */
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(1, probe.calls);
    assert_eq(a.id, probe.last_target.id);

    /* 后台非当前项增删不取消当前键：再按住一次，中途加入一个新按钮。 */
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    assert_eq(1, probe.calls);
    {
        gui_widget_t c = make_button(&fx, root, 230, 10);

        assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    }
    step(&fx, 200);
    assert_eq(1, probe.calls);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(2, probe.calls);

    gui_native_fixture_destroy(&fx);
}

static void test_clear_cancels_pressed_and_repeat(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t got;
    gui_widget_t receiver;

    activate_probe_t probe;
    const uint8_t enter_down[] = { KEY_ENTER_DOWN };

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, a, activate_handler, &probe));

    /* 按住 Enter。 */
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    assert_eq(0, probe.calls);

    /* 显式清空：公开与后端都是 NONE。 */
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    /* pump 之后旧活动键与它的重复被清除。 */
    step(&fx, 20);
    step(&fx, 500);

    /* 迟到的 UP 不激活。 */
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(0, probe.calls);

    /* 重新选对象后，一整轮新键能激活。 */
    assert_eq(0, gui_focus_set(fx.input, a));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(a.id, got.id);

    press_key(&fx, KEY_ENTER_DOWN, KEY_ENTER_UP);
    assert_eq(1, probe.calls);
    assert_eq(a.id, probe.last_target.id);

    gui_native_fixture_destroy(&fx);
}

static void test_manual_mouse_selection_repairs_when_hidden(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t c;
    gui_widget_t got;
    bool ever_selected = false;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);
    c = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_set_initial_policy(fx.input, GUI_FOCUS_INITIAL_MANUAL));
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_STRONG));
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));

    /* MANUAL：还没有选择。 */
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 真实鼠标点击 b：这是**选择**，不是调用公共 set。 */
    click_widget(&fx, b);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(b.id, got.id);

    /* 组回调先执行的鼠标路径也必须记录 ever_selected。 */
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, &ever_selected, NULL));
    assert_true(ever_selected);

    /* 隐藏 b：焦点修复到它之后的 c。 */
    assert_eq(0, gui_widget_set_visible(fx.platform, b, false));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(c.id, got.id);

    gui_native_fixture_destroy(&fx);
}

static void test_click_only_focus_survives_step(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t tabbed;
    gui_widget_t click_only;
    gui_widget_t got;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    tabbed = make_button(&fx, root, 10, 10);
    click_only = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, tabbed, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, click_only, GUI_FOCUS_CLICK));
    assert_eq(0, gui_focus_set(fx.input, tabbed));

    /* 步进不改变选择：CLICK-only 项不参与 Tab 导航。 */
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(tabbed.id, got.id);

    /* 手动 Tab 也不会走到 CLICK-only 项。 */
    press_key(&fx, KEY_TAB_DOWN, KEY_TAB_UP);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(tabbed.id, got.id);

    gui_native_fixture_destroy(&fx);
}

static void test_hidden_ancestor_and_empty_repair(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t box;
    gui_widget_t inner;
    gui_widget_t other;
    gui_widget_t got;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    box = make_button(&fx, root, 10, 10);
    inner = make_button(&fx, root, 120, 10);
    other = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_register(fx.input, box, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, inner, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, other, GUI_FOCUS_TAB));

    /* 焦点在 inner；隐藏它的兄弟 box 不影响它。 */
    assert_eq(0, gui_focus_set(fx.input, inner));
    assert_eq(0, gui_widget_set_visible(fx.platform, box, false));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(inner.id, got.id);

    /* 隐藏 inner 自己：焦点落到它之后的 other。 */
    assert_eq(0, gui_widget_set_visible(fx.platform, inner, false));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(other.id, got.id);

    /* 全部不可用：焦点为空。 */
    assert_eq(0, gui_widget_set_visible(fx.platform, other, false));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 候选恢复：修复继续，焦点回到可用项。 */
    assert_eq(0, gui_widget_set_visible(fx.platform, inner, false));
    assert_eq(0, gui_widget_set_visible(fx.platform, other, true));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(other.id, got.id);

    gui_native_fixture_destroy(&fx);
}

static void test_failed_set_preserves_explicit_clear(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t unregistered;
    gui_widget_t hidden;
    gui_widget_t foreign;
    gui_widget_t got;
    bool explicit_clear = false;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    unregistered = make_button(&fx, root, 120, 10);
    hidden = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, hidden, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    /* 显式清空。 */
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, NULL, &explicit_clear));
    assert_true(explicit_clear);

    /* 有效但未登记：失败，选择与清空标志都不变。 */
    errno = 0;
    assert_eq(-1, gui_focus_set(fx.input, unregistered));
    assert_eq(EINVAL, errno);

    /* 隐藏（在册但不可用）：失败，EACCES。 */
    assert_eq(0, gui_widget_set_visible(fx.platform, hidden, false));
    errno = 0;
    assert_eq(-1, gui_focus_set(fx.input, hidden));
    assert_eq(EACCES, errno);

    /* 外 display：失败，EINVAL。 */
    assert_eq(0, gui_native_fixture_create_foreign_widget(fx.platform, true, &foreign));
    errno = 0;
    assert_eq(-1, gui_focus_set(fx.input, foreign));
    assert_eq(EINVAL, errno);
    gui_native_fixture_free_foreign_widget(fx.platform);

    /* 原选择仍然是 NONE，清空标志仍在。 */
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, NULL, &explicit_clear));
    assert_true(explicit_clear);

    /* 后续登记与刷新都不复活它。 */
    {
        gui_widget_t later = make_button(&fx, root, 340, 10);

        assert_eq(0, gui_focus_register(fx.input, later, GUI_FOCUS_TAB));
    }
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    gui_native_fixture_destroy(&fx);
}

static void test_destroy_current_during_backend_callback_cancels(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t victim;
    gui_widget_t other;

    destroy_guard_probe_t probe;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    victim = make_button(&fx, root, 120, 10);
    other = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, victim, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, victim));

    /* 业务 ACTIVATE 回调里删除树被拒绝：两种回调不得混淆。 */
    memset(&probe, 0, sizeof(probe));
    probe.platform = fx.platform;
    probe.victim = other;
    assert_eq(0, gui_widget_set_event_handler(fx.platform, victim, destroy_guard_handler, &probe));
    click_widget(&fx, victim);
    assert_eq(1, probe.calls);
    assert_eq(-1, probe.destroy_rc);
    assert_eq(EBUSY, probe.destroy_errno);

    gui_native_fixture_destroy(&fx);

    /*
     * 删除当前持有焦点的原生控件：焦点平稳落到后继上，已删除对象不再有效。
     */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    gui_widget_t first = make_button(&fx, root, 10, 10);
    gui_widget_t second = make_button(&fx, root, 120, 10);
    assert_eq(0, gui_focus_register(fx.input, first, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, second, GUI_FOCUS_TAB));

    gui_widget_t cur = GUI_WIDGET_NONE;
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(first.id, cur.id);

    assert_eq(0, gui_widget_destroy(fx.platform, first));
    step(&fx, 20);

    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(second.id, cur.id);
    assert_false(gui_widget_is_valid(fx.platform, first));

    gui_native_fixture_destroy(&fx);
}

/* ═══════════════════════════════════════════════════════════════════
 * Task 9：指针策略、激活与主题色迁移
 * ═══════════════════════════════════════════════════════════════════ */

static void test_tab_only_click_activates_without_focus_steal(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t tab_only;
    gui_widget_t keyboard_focus;
    gui_widget_t got;
    activate_probe_t tab_probe;
    activate_probe_t focus_probe;
    bool click_focusable = true;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    tab_only = make_button(&fx, root, 10, 10);
    keyboard_focus = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, tab_only, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, keyboard_focus, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, keyboard_focus));

    memset(&tab_probe, 0, sizeof(tab_probe));
    memset(&focus_probe, 0, sizeof(focus_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, tab_only, activate_handler, &tab_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, keyboard_focus, activate_handler,
                                              &focus_probe));

    /* TAB-only 的按钮不带 CLICK_FOCUSABLE：点击不夺焦。 */
    assert_eq(0, gui_native_fixture_query_click_focusable(fx.platform, tab_only,
                                                          &click_focusable));
    assert_false(click_focusable);

    /* 点击它：激活一次。 */
    click_widget(&fx, tab_only);
    assert_eq(1, tab_probe.calls);
    assert_eq(tab_only.id, tab_probe.last_target.id);

    /* 键盘焦点没有被夺走。 */
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(keyboard_focus.id, got.id);

    /* 随后按键仍然进入原来的焦点控件。 */
    press_key(&fx, KEY_ENTER_DOWN, KEY_ENTER_UP);
    assert_eq(1, focus_probe.calls);
    assert_eq(keyboard_focus.id, focus_probe.last_target.id);
    assert_eq(1, tab_probe.calls);

    /* 更新策略为 CLICK：flag 立即同步，点击夺焦。 */
    assert_eq(0, gui_focus_register(fx.input, tab_only, GUI_FOCUS_CLICK));
    assert_eq(0, gui_native_fixture_query_click_focusable(fx.platform, tab_only,
                                                          &click_focusable));
    assert_true(click_focusable);

    click_widget(&fx, tab_only);
    assert_eq(2, tab_probe.calls);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(tab_only.id, got.id);

    /* STRONG 同样开启点击夺焦。 */
    assert_eq(0, gui_focus_register(fx.input, tab_only, GUI_FOCUS_STRONG));
    assert_eq(0, gui_native_fixture_query_click_focusable(fx.platform, tab_only,
                                                          &click_focusable));
    assert_true(click_focusable);

    gui_native_fixture_destroy(&fx);
}

static void test_enter_space_activate_on_release_once(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    activate_probe_t probe;
    const uint8_t enter_down[] = { KEY_ENTER_DOWN };

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, a, activate_handler, &probe));

    /* DOWN 不激活；重复也不激活。 */
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    step(&fx, 500);
    step(&fx, 500);
    assert_eq(0, probe.calls);

    /* UP 激活一次。 */
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(1, probe.calls);
    assert_eq(a.id, probe.last_target.id);

    /* 空格同理。 */
    feed_keys(&fx, (const uint8_t[]){ KEY_SPACE_DOWN }, 1);
    step(&fx, 20);
    step(&fx, 500);
    assert_eq(1, probe.calls);
    press_key(&fx, KEY_SPACE_UP, KEY_SPACE_UP);
    assert_eq(2, probe.calls);
    assert_eq(a.id, probe.last_target.id);

    gui_native_fixture_destroy(&fx);
}

static void test_late_up_after_clear_move_delete_is_ignored(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;
    activate_probe_t probe_a;
    activate_probe_t probe_b;
    const uint8_t enter_down[] = { KEY_ENTER_DOWN };

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    memset(&probe_a, 0, sizeof(probe_a));
    memset(&probe_b, 0, sizeof(probe_b));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, a, activate_handler, &probe_a));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, b, activate_handler, &probe_b));

    /* ── 清空后的迟到 UP ─────────────────────────────────────── */
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    step(&fx, 20);
    /* 真实发送 0x9c。 */
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(0, probe_a.calls);
    assert_eq(0, probe_b.calls);

    /* ── 移动焦点后的迟到 UP ─────────────────────────────────── */
    assert_eq(0, gui_focus_set(fx.input, a));
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    assert_eq(0, gui_focus_set(fx.input, b));
    step(&fx, 20);
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(0, probe_a.calls);
    assert_eq(0, probe_b.calls);

    /* ── 删除当前项后的迟到 UP ───────────────────────────────── */
    assert_eq(0, gui_focus_set(fx.input, a));
    feed_keys(&fx, enter_down, sizeof(enter_down));
    step(&fx, 20);
    assert_eq(0, gui_widget_destroy(fx.platform, a));
    step(&fx, 20);
    press_key(&fx, KEY_ENTER_UP, KEY_ENTER_UP);
    assert_eq(0, probe_a.calls);
    assert_eq(0, probe_b.calls);

    /* 随后新的 DOWN/UP 仍然正常。 */
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(b.id, got.id);
    press_key(&fx, KEY_ENTER_DOWN, KEY_ENTER_UP);
    assert_eq(1, probe_b.calls);
    assert_eq(b.id, probe_b.last_target.id);

    gui_native_fixture_destroy(&fx);
}

static void test_material_ring_tracks_focus(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;
    gui_rect_t ra;
    gui_rect_t rb;
    uint32_t primary;
    uint32_t primary_container;
    uint32_t edge;
    uint32_t center;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 200, 200);

    /*
     * **默认外观**（bordered = false）：普通态没有边框，主题焦点环必须仍然
     * 看得见。
     *
     * 默认 ACTION 按钮的普通态底色**就是** primary，环也是 primary——所以
     * "有没有 primary 像素"分不出环。只能比较**边带**与**中心**：
     *   - 聚焦：边带是环（primary）、中心是填充（primary_container），
     *     两者必须不同 → 环存在且与填充可区分；
     *   - 非聚焦：普通边框为零，边带与中心同色 → 没有环像素。
     */
    primary = gui_theme_colors()->primary;
    primary_container = gui_theme_colors()->primary_container;

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    /* 真实渲染一次：像素断言必须看到**渲染后**的画面。 */
    step(&fx, 50);
    step(&fx, 50);

    assert_eq(0, gui_widget_get_bounds(fx.platform, a, &ra));
    assert_eq(0, gui_widget_get_bounds(fx.platform, b, &rb));

    /* 聚焦的控件：环存在，且与填充色不同。 */
    edge = gui_platform_get_pixel(fx.platform, (uint32_t)ra.x, (uint32_t)(ra.y + ra.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(ra.x + ra.width / 2),
                                    (uint32_t)(ra.y + ra.height / 2));
    assert_eq(primary, edge);
    assert_eq(primary_container, center);
    assert_true(edge != center);

    /* 没有焦点的控件：普通边框为零（边带与中心同色 → 没有环像素）。 */
    edge = gui_platform_get_pixel(fx.platform, (uint32_t)rb.x, (uint32_t)(rb.y + rb.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(rb.x + rb.width / 2),
                                    (uint32_t)(rb.y + rb.height / 2));
    assert_eq(primary, center);
    assert_eq(edge, center);

    /* 焦点迁移：环跟着走。 */
    assert_eq(0, gui_focus_set(fx.input, b));
    step(&fx, 50);
    step(&fx, 50);

    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(b.id, got.id);

    /* 旧处：环消失（边带回到普通态底色，与中心同色）。 */
    edge = gui_platform_get_pixel(fx.platform, (uint32_t)ra.x, (uint32_t)(ra.y + ra.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(ra.x + ra.width / 2),
                                    (uint32_t)(ra.y + ra.height / 2));
    assert_eq(primary, center);
    assert_eq(edge, center);

    /* 新处：环出现，且与填充色不同。 */
    edge = gui_platform_get_pixel(fx.platform, (uint32_t)rb.x, (uint32_t)(rb.y + rb.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(rb.x + rb.width / 2),
                                    (uint32_t)(rb.y + rb.height / 2));
    assert_eq(primary, edge);
    assert_eq(primary_container, center);
    assert_true(edge != center);

    /*
     * 整矩形级证据：**非 primary 底色**的控件，失焦时整个矩形内**没有任何
     * primary 像素**——环确实完全消失，不只是边带那两点。
     */
    {
        gui_rect_t rc;
        gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;

        ap.variant = GUI_VARIANT_ACTION;
        ap.bg_role = GUI_COLOR_SURFACE_CONTAINER;
        ap.text_role = GUI_COLOR_ON_SURFACE;
        ap.rounded = true;
        ap.bordered = false;
        assert_eq(0, gui_widget_set_appearance(fx.platform, b, &ap));
        step(&fx, 50);
        step(&fx, 50);
        assert_eq(0, gui_widget_get_bounds(fx.platform, b, &rc));

        /* 自定义底色：聚焦时**保留自己的填充色**，环照常显示。 */
        edge = gui_platform_get_pixel(fx.platform, (uint32_t)rc.x, (uint32_t)(rc.y + rc.height / 2));
        center = gui_platform_get_pixel(fx.platform, (uint32_t)(rc.x + rc.width / 2),
                                        (uint32_t)(rc.y + rc.height / 2));
        assert_eq(gui_theme_colors()->surface_container, center);
        assert_eq(primary, edge);
        assert_true(edge != center);
        assert_true(count_primary_pixels(fx.platform, &rc) > 0);

        /* 失焦：整矩形内没有任何 primary 像素（环完全消失）。 */
        assert_eq(0, gui_focus_set(fx.input, a));
        step(&fx, 50);
        step(&fx, 50);
        assert_eq(0, count_primary_pixels(fx.platform, &rc));
    }

    gui_native_fixture_destroy(&fx);
}

/*
 * 主题焦点环**不得**改写外观层显式表达的圆角。
 *
 * `rounded=false` 是"零圆角"：获焦后仍然是直角（主题的 focus_ring 不再
 * 自带 radius，环的圆角跟随控件自身的圆角）；`rounded=true` 的控件聚焦后
 * 圆角不变（不得因为去掉环的 radius 而丢圆角）。
 */
static void test_focus_ring_follows_widget_corner_radius(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t square;
    gui_widget_t rounded;
    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;
    int32_t radius = -1;
    int32_t md;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    square = make_button(&fx, root, 10, 10);
    rounded = make_button(&fx, root, 120, 10);

    md = gui_theme_radius(GUI_THEME_RADIUS_MD);

    ap.variant = GUI_VARIANT_ACTION;
    ap.bg_role = GUI_COLOR_SURFACE_CONTAINER;
    ap.text_role = GUI_COLOR_ON_SURFACE;
    ap.rounded = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, square, &ap));

    ap.rounded = true;
    assert_eq(0, gui_widget_set_appearance(fx.platform, rounded, &ap));

    step(&fx, 50);

    /* 普通态：直角 / 圆角。 */
    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, square, &radius));
    assert_eq(0, radius);
    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, rounded, &radius));
    assert_eq(md, radius);

    /* 聚焦：环不改写圆角。 */
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, square, true));
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, rounded, true));
    step(&fx, 50);

    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, square, &radius));
    assert_eq(0, radius);
    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, rounded, &radius));
    assert_eq(md, radius);

    /* 失焦：圆角同样不变。 */
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, square, false));
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, rounded, false));
    step(&fx, 50);

    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, square, &radius));
    assert_eq(0, radius);
    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, rounded, &radius));
    assert_eq(md, radius);

    gui_native_fixture_destroy(&fx);
}

/*
 * 修复路径属性在"待修复"期间**保持粘性**。
 *
 * 受控注销记下的路径（有界）与修复起点一起保留：候选恢复后按**同一条**
 * 规则继续修复（plan:167），不得被后来的修复尝试改写成绕回。
 */
static void test_repair_path_stays_sticky_while_pending(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t c;
    gui_widget_t got;
    bool pending = false;
    bool bounded = false;
    unsigned index = 0;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, b));

    /* 受控注销末项：表尾之后没有候选 → NONE + 待修复。 */
    assert_eq(0, gui_focus_unregister(fx.input, b));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 路径属性记下了"受控"（有界），修复起点是移除前的下标。 */
    assert_eq(0, gui_native_fixture_query_focus_repair_state(&fx, &pending, &bounded, &index));
    assert_true(pending);
    assert_true(bounded);
    assert_eq(1, index);

    /*
     * 待修复期间路径属性**保持粘性**：刷新不改写它，也不复活选择
     * （a 在修复位置**之前**：有界搜索不绕回，绕回规则会抢走 a）。
     */
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_native_fixture_query_focus_repair_state(&fx, &pending, &bounded, &index));
    assert_true(pending);
    assert_true(bounded);
    assert_eq(1, index);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /*
     * 候选恢复：按**同一条**（有界）规则继续修复——新登记落在保留的修复
     * 下标上，焦点回到它。
     */
    c = make_button(&fx, root, 230, 10);
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(c.id, got.id);

    gui_native_fixture_destroy(&fx);
}

/*
 * 受控路径**恒**有界：一次新的受控移除不得继承待修复状态里记下的"绕回"
 * 规则。
 *
 * 触发条件（修复轮次 2 引入的新行为）：已存在"后端自删留下的待修复（绕回
 * 规则）"，随后发生受控注销——受控路径当时会改用绕回搜索，可能选中修复
 * 位置**之前**的项（抢焦点）。
 */
static void test_controlled_removal_never_wraps_before_repair_position(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t x;
    gui_widget_t y;
    gui_widget_t z;
    gui_widget_t got;
    gui_widget_t receiver;
    bool pending = false;
    bool bounded = false;
    unsigned index = 0;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    x = make_button(&fx, root, 10, 10);
    y = make_button(&fx, root, 120, 10);
    z = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_register(fx.input, x, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, y, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, z, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, z));

    /*
     * x 与 y 先禁用：后端自删之后端自己的转焦（后端只跳过禁用/隐藏项）
     * 找不到候选，"待修复"状态因此得以保留。
     */
    assert_eq(0, gui_widget_set_enabled(fx.platform, x, false));
    assert_eq(0, gui_widget_set_enabled(fx.platform, y, false));

    /*
     * 后端自删（批次外）留下"待修复"：规则 = 绕回，修复起点 = 删除前的下标
     * （z 在表里的下标 2）。
     */
    assert_eq(0, gui_native_fixture_backend_delete(fx.platform, z));
    assert_eq(0, gui_native_fixture_query_focus_repair_state(&fx, &pending, &bounded, &index));
    assert_true(pending);
    assert_false(bounded);
    assert_eq(2, index);

    /* x 恢复可用：它在修复位置**之前**——绕回规则会抢走它。 */
    assert_eq(0, gui_widget_set_enabled(fx.platform, x, true));

    /*
     * 现在做一次**受控注销**：受控路径按**自己的**规则走（有界前向搜索），
     * 不得继承待修复状态里的"绕回"规则。
     */
    assert_eq(0, gui_focus_unregister(fx.input, y));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    /* 刷新也不抢：受控路径记下的规则是有界，续修同样不回绕。 */
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    gui_native_fixture_destroy(&fx);
}

/*
 * 自动修复续修按**它自己**记下的规则走：受控来源 → 有界；后端自删来源
 * → 绕回。
 */
static void test_auto_repair_continuation_uses_recorded_rule(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t x;
    gui_widget_t y;
    gui_widget_t z;
    gui_widget_t got;
    bool pending = false;
    bool bounded = false;
    unsigned index = 0;

    /* (a) 受控来源：注销当前项 → 记下"有界"。 */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    x = make_button(&fx, root, 10, 10);
    y = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, x, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, y, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, y));
    assert_eq(0, gui_focus_unregister(fx.input, y));

    assert_eq(0, gui_native_fixture_query_focus_repair_state(&fx, &pending, &bounded, &index));
    assert_true(pending);
    assert_true(bounded);

    /* 续修：有界 —— x 在修复位置之前，绕回规则会抢走它。 */
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    gui_native_fixture_destroy(&fx);

    /* (b) 后端自删来源：记下"绕回"。 */
    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    x = make_button(&fx, root, 10, 10);
    y = make_button(&fx, root, 120, 10);
    z = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_register(fx.input, x, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, y, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, z, GUI_FOCUS_TAB));
    /*
     * x 与 y 都禁用：后端自删之后端自己的转焦找不到候选，待修复状态得以
     * 保留（不被后端的自动转焦顶掉）。
     */
    assert_eq(0, gui_widget_set_enabled(fx.platform, x, false));
    assert_eq(0, gui_widget_set_enabled(fx.platform, y, false));
    assert_eq(0, gui_focus_set(fx.input, z));

    assert_eq(0, gui_native_fixture_backend_delete(fx.platform, z));
    assert_eq(0, gui_native_fixture_query_focus_repair_state(&fx, &pending, &bounded, &index));
    assert_true(pending);
    assert_false(bounded);
    assert_eq(2, index);

    /*
     * 候选恢复：续修按**它自己**记下的规则（绕回）走 → 落到 x。有界规则会
     * 停在 NONE（x 在修复位置之前）。
     */
    assert_eq(0, gui_widget_set_enabled(fx.platform, x, true));
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(x.id, got.id);

    gui_native_fixture_destroy(&fx);
}

/*
 * 键盘焦点状态（FOCUS_KEY）与指针那条（FOCUSED）必须一样被覆盖：主题对
 * 两者的处理是对称的，外观层也是。
 */
static void test_focus_key_state_keeps_ring_and_custom_fill(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t square;
    gui_widget_t rounded;
    gui_widget_t plain;
    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;
    gui_rect_t rs;
    gui_rect_t rr;
    gui_rect_t rp;
    int32_t radius = -1;
    int32_t md;
    uint32_t edge;
    uint32_t center;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    square = make_button(&fx, root, 10, 10);
    rounded = make_button(&fx, root, 120, 10);
    plain = make_button(&fx, root, 230, 10);

    md = gui_theme_radius(GUI_THEME_RADIUS_MD);

    /* 自定义底色（surface_container）：聚焦时必须保留自己的填充色。 */
    ap.variant = GUI_VARIANT_ACTION;
    ap.bg_role = GUI_COLOR_SURFACE_CONTAINER;
    ap.text_role = GUI_COLOR_ON_SURFACE;
    ap.rounded = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, square, &ap));

    ap.rounded = true;
    assert_eq(0, gui_widget_set_appearance(fx.platform, rounded, &ap));

    assert_eq(0, gui_widget_get_bounds(fx.platform, square, &rs));
    assert_eq(0, gui_widget_get_bounds(fx.platform, rounded, &rr));
    assert_eq(0, gui_widget_get_bounds(fx.platform, plain, &rp));

    /* 键盘焦点状态：环可见，且不改写圆角。 */
    assert_eq(0, gui_native_fixture_set_focus_key_visual(&fx, square, true));
    assert_eq(0, gui_native_fixture_set_focus_key_visual(&fx, rounded, true));
    assert_eq(0, gui_native_fixture_set_focus_key_visual(&fx, plain, true));
    step(&fx, 50);
    step(&fx, 50);

    /* 环不改写圆角：直角仍是直角，圆角仍是圆角。 */
    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, square, &radius));
    assert_eq(0, radius);
    assert_eq(0, gui_native_fixture_query_focus_radius(&fx, rounded, &radius));
    assert_eq(md, radius);

    /* 自定义底色在 FOCUS_KEY 下仍保留自己的填充色，环照常可见。 */
    edge = gui_platform_get_pixel(fx.platform, (uint32_t)rs.x,
                                  (uint32_t)(rs.y + rs.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(rs.x + rs.width / 2),
                                    (uint32_t)(rs.y + rs.height / 2));
    assert_eq(gui_theme_colors()->surface_container, center);
    assert_eq(gui_theme_colors()->primary, edge);
    assert_true(edge != center);

    edge = gui_platform_get_pixel(fx.platform, (uint32_t)rr.x,
                                  (uint32_t)(rr.y + rr.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(rr.x + rr.width / 2),
                                    (uint32_t)(rr.y + rr.height / 2));
    assert_eq(gui_theme_colors()->surface_container, center);
    assert_eq(gui_theme_colors()->primary, edge);
    assert_true(edge != center);

    /*
     * 默认 ACTION（填充是 primary）在 FOCUS_KEY 下同样换成 primary_container：
     * 键盘导航的焦点反馈与指针那条必须一致，否则 primary 的环会被同色吞掉。
     */
    edge = gui_platform_get_pixel(fx.platform, (uint32_t)rp.x,
                                  (uint32_t)(rp.y + rp.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(rp.x + rp.width / 2),
                                    (uint32_t)(rp.y + rp.height / 2));
    assert_eq(gui_theme_colors()->primary_container, center);
    assert_eq(gui_theme_colors()->primary, edge);
    assert_true(edge != center);

    /* 撤掉键盘焦点状态：环消失，填充不变。 */
    assert_eq(0, gui_native_fixture_set_focus_key_visual(&fx, square, false));
    assert_eq(0, gui_native_fixture_set_focus_key_visual(&fx, rounded, false));
    assert_eq(0, gui_native_fixture_set_focus_key_visual(&fx, plain, false));
    step(&fx, 50);
    step(&fx, 50);

    edge = gui_platform_get_pixel(fx.platform, (uint32_t)rs.x,
                                  (uint32_t)(rs.y + rs.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(rs.x + rs.width / 2),
                                    (uint32_t)(rs.y + rs.height / 2));
    assert_eq(gui_theme_colors()->surface_container, center);
    assert_eq(edge, center);

    gui_native_fixture_destroy(&fx);
}

/*
 * 判据只看**填充色**：任何填充是 primary 的控件，聚焦时都必须换成与环
 * 可区分的填充（否则 primary 的环会被同色填充吞掉）——与变体无关。
 */
static void test_primary_fill_variant_card_keeps_ring_visible(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t card;
    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT;
    gui_rect_t r;
    uint32_t edge;
    uint32_t center;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    card = make_button(&fx, root, 10, 10);

    /* 变体是 CARD，填充是 primary。 */
    ap.variant = GUI_VARIANT_CARD;
    ap.bg_role = GUI_COLOR_PRIMARY;
    ap.text_role = GUI_COLOR_ON_PRIMARY;
    ap.rounded = true;
    ap.bordered = false;
    assert_eq(0, gui_widget_set_appearance(fx.platform, card, &ap));

    assert_eq(0, gui_widget_get_bounds(fx.platform, card, &r));
    step(&fx, 50);
    step(&fx, 50);

    /* 普通态：填充就是 primary。 */
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + r.width / 2),
                                    (uint32_t)(r.y + r.height / 2));
    assert_eq(gui_theme_colors()->primary, center);

    /* 聚焦：填充不再与环同色，环可见。 */
    assert_eq(0, gui_native_fixture_set_focus_visual(&fx, card, true));
    step(&fx, 50);
    step(&fx, 50);

    edge = gui_platform_get_pixel(fx.platform, (uint32_t)r.x,
                                  (uint32_t)(r.y + r.height / 2));
    center = gui_platform_get_pixel(fx.platform, (uint32_t)(r.x + r.width / 2),
                                    (uint32_t)(r.y + r.height / 2));
    assert_eq(gui_theme_colors()->primary_container, center);
    assert_eq(gui_theme_colors()->primary, edge);
    assert_true(edge != center);

    gui_native_fixture_destroy(&fx);
}

/* ── 受控路径的后继：有界前向搜索（不回绕） ─────────────────────── */

static void test_unregister_last_item_leaves_no_focus(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;
    gui_widget_t receiver;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, b));

    /*
     * 两项表删掉焦点**末项**：移除后的同下标就是原后继，而原后继是表尾。
     * 受控路径的后继搜索**有界**：表尾之后没有候选 → NONE，不许绕回表头
     * 抢一个计划没有授权的选择。
     */
    assert_eq(0, gui_focus_unregister(fx.input, b));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    /* 刷新也不复活：a 在修复位置**之前**，有界搜索不会绕回它。 */
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    gui_native_fixture_destroy(&fx);
}

static void test_unregister_without_tab_successor_leaves_no_focus(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t click_only;
    gui_widget_t disabled;
    gui_widget_t got;
    gui_widget_t receiver;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    click_only = make_button(&fx, root, 120, 10);
    disabled = make_button(&fx, root, 230, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, click_only, GUI_FOCUS_CLICK));
    assert_eq(0, gui_focus_register(fx.input, disabled, GUI_FOCUS_TAB));
    assert_eq(0, gui_widget_set_enabled(fx.platform, disabled, false));
    assert_eq(0, gui_focus_set(fx.input, a));

    /*
     * 焦点项的后继全是 CLICK-only / 禁用项 → 没有 Tab 候选 → NONE。
     * 受控路径不回绕，禁用项与 CLICK-only 项都不是 Tab 候选。
     */
    assert_eq(0, gui_focus_unregister(fx.input, a));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);

    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    gui_native_fixture_destroy(&fx);
}

/* ── 显式清空与修复待办是两件事 ─────────────────────────────────── */

static void test_explicit_clear_is_stable_and_never_revived(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t got;
    gui_widget_t receiver;
    bool explicit_clear = false;
    uint32_t rebuilds_before = 0;
    uint32_t rebuilds_after = 0;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, a));

    /* 显式清空：公开与后端都是 NONE。 */
    assert_eq(0, gui_focus_set(fx.input, GUI_WIDGET_NONE));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, NULL, &explicit_clear));
    assert_true(explicit_clear);

    /*
     * 显式清空是**稳定态**：它不是"焦点失效待修复"，所以连续刷新**不再
     * 重建组**（组重建 = remove_all + 重新加入全部成员，每步一次就是 O(n)
     * 抖动）。
     */
    assert_eq(0, gui_native_fixture_query_focus_rebuild_count(&fx, &rebuilds_before));
    step(&fx, 20);
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_native_fixture_query_focus_rebuild_count(&fx, &rebuilds_after));
    assert_eq(rebuilds_before, rebuilds_after);

    /* 清空标志仍在，焦点仍然是 NONE。 */
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, NULL, &explicit_clear));
    assert_true(explicit_clear);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /* 新登记 + 刷新：焦点仍然不复活（显式 NONE 保持到下一次成功选择）。 */
    {
        gui_widget_t c = make_button(&fx, root, 230, 10);

        assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    }
    assert_eq(0, gui_native_fixture_query_focus_rebuild_count(&fx, &rebuilds_before));
    step(&fx, 20);
    step(&fx, 20);
    assert_eq(0, gui_native_fixture_query_focus_rebuild_count(&fx, &rebuilds_after));
    assert_eq(rebuilds_before, rebuilds_after);

    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(0, receiver.id);
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, NULL, &explicit_clear));
    assert_true(explicit_clear);

    gui_native_fixture_destroy(&fx);
}

static void test_deleted_focus_keeps_repair_position_until_candidate_returns(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t a;
    gui_widget_t b;
    gui_widget_t c;
    gui_widget_t got;
    bool ever_selected = false;
    bool explicit_clear = true;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    a = make_button(&fx, root, 10, 10);
    b = make_button(&fx, root, 120, 10);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, b));

    /* 焦点对象被删：表尾之后没有候选 → NONE，保留修复位置。 */
    assert_eq(0, gui_widget_destroy(fx.platform, b));
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /*
     * 这是"焦点失效待修复"，**不是**显式清空：清空标志不得被顺手置起。
     */
    assert_eq(0, gui_native_fixture_query_focus_history(&fx, &ever_selected, &explicit_clear));
    assert_true(ever_selected);
    assert_false(explicit_clear);

    /* a 在修复位置**之前**：有界搜索不绕回，焦点仍然 NONE。 */
    step(&fx, 20);
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(0, got.id);

    /*
     * 候选恢复：修复位置（= 移除前的下标）被保留，新登记落在那个下标上 →
     * 修复继续，焦点回到可用项。
     */
    {
        c = make_button(&fx, root, 230, 10);

        assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    }
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(c.id, got.id);

    gui_native_fixture_destroy(&fx);
}

/* ── 槽复用：焦点状态不得随槽残留 ──────────────────────────────── */

static void test_reused_slot_carries_no_focus_state(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t old_button;
    gui_widget_t new_button;
    gui_widget_t got;
    gui_widget_t receiver;
    gui_native_slot_info_t old_info;
    gui_native_slot_info_t new_info;
    activate_probe_t probe;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    old_button = make_button(&fx, root, 10, 10);

    memset(&probe, 0, sizeof(probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, old_button, activate_handler, &probe));

    assert_eq(0, gui_focus_register(fx.input, old_button, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_set(fx.input, old_button));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(old_button.id, got.id);

    /* 槽下标必须在它还活着的时候记下来。 */
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, old_button, &old_info));
    assert_eq(GUI_NATIVE_SLOT_LIVE, old_info.state);
    assert_true(old_info.has_handler);

    assert_eq(0, gui_widget_destroy(fx.platform, old_button));

    /* 复用的槽：同一个槽下标。 */
    new_button = make_button(&fx, root, 10, 10);
    assert_eq(0, gui_native_fixture_query_slot(fx.platform, new_button, &new_info));
    assert_eq(old_info.index, new_info.index);
    assert_true(new_button.id != old_button.id);

    /* 复用槽上的新身份**没有焦点登记**。 */
    errno = 0;
    assert_eq(-1, gui_focus_set(fx.input, new_button));
    assert_eq(EINVAL, errno);

    /* 它也不是真实接收者。 */
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_true(receiver.id != new_button.id);

    /* 旧 handler 不会被调用。 */
    click_widget(&fx, new_button);
    assert_eq(0, probe.calls);

    gui_native_fixture_destroy(&fx);
}

static void test_delete_batch_preserves_active_focus_on_live_sibling(void)
{
    gui_native_fixture_t fx;
    gui_widget_t root;
    gui_widget_t sibling_box;
    gui_widget_t sibling_child;
    gui_widget_t focused_button;
    gui_widget_t got;
    gui_widget_t receiver;

    assert_eq(0, gui_native_fixture_create(&fx, true));
    root = make_root(&fx);
    sibling_box = make_button(&fx, root, 10, 10);
    sibling_child = make_button(&fx, sibling_box, 20, 60);
    focused_button = make_button(&fx, root, 300, 10);

    assert_eq(0, gui_focus_register(fx.input, sibling_child, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, focused_button, GUI_FOCUS_TAB));

    /* 将焦点设置到 focused_button 上。 */
    assert_eq(0, gui_focus_set(fx.input, focused_button));
    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(focused_button.id, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(focused_button.id, receiver.id);

    /*
     * 删除未聚焦的兄弟子树（触发 delete_batch）：
     * 批次结束时，存活且未受损的 focused_button 必须保持当前焦点，
     * 不得被修复搜索错误抢走。
     */
    assert_eq(0, gui_widget_destroy(fx.platform, sibling_box));
    assert_false(gui_widget_is_valid(fx.platform, sibling_box));
    assert_false(gui_widget_is_valid(fx.platform, sibling_child));

    assert_eq(0, gui_focus_get(fx.input, &got));
    assert_eq(focused_button.id, got.id);
    assert_eq(0, gui_native_fixture_query_focus_receiver(&fx, &receiver));
    assert_eq(focused_button.id, receiver.id);

    gui_native_fixture_destroy(&fx);
}

/* ═══════════════════════════════════════════════════════════════════ */



HOST_CASE(HOSTTEST_SUITE_ID, widget_test_public_widget_types_compile, reset_tamper, test_public_widget_types_compile, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_empty_registry_rejects_unknown, reset_tamper, test_empty_registry_rejects_unknown, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_widget_tree_lifecycle, reset_tamper, test_widget_tree_lifecycle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_text_copies_input, reset_tamper, test_text_copies_input, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_slot_reuse_resets_metadata, reset_tamper, test_slot_reuse_resets_metadata, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_foreign_parent_rejected, reset_tamper, test_foreign_parent_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_ids_survive_platform_recreation, reset_tamper, test_ids_survive_platform_recreation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_old_id_never_revives_after_slot_reuse, reset_tamper, test_old_id_never_revives_after_slot_reuse, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_identity_exhaustion_does_not_wrap, reset_tamper, test_identity_exhaustion_does_not_wrap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_1024_widgets_and_1025th_enospc, reset_tamper, test_1024_widgets_and_1025th_enospc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_create_failure_rolls_back_reserved_slot, reset_tamper, test_create_failure_rolls_back_reserved_slot, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_invalid_call_leaves_registry_unchanged, reset_tamper, test_invalid_call_leaves_registry_unchanged, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_tree_churn_returns_to_baseline, reset_tamper, test_tree_churn_returns_to_baseline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_input_lifecycle_leaves_widgets_alone, reset_tamper, test_input_lifecycle_leaves_widgets_alone, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_platform_table_fault_rolls_back, reset_tamper, test_platform_table_fault_rolls_back, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_backend_delete_invalidates_identity, reset_tamper, test_backend_delete_invalidates_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_backend_fatal_oom_exits_in_subprocess, reset_tamper, test_backend_fatal_oom_exits_in_subprocess, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_platform_destroy_releases_widget_tree, reset_tamper, test_platform_destroy_releases_widget_tree, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_button_can_parent_label_child, reset_tamper, test_button_can_parent_label_child, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, widget_test_native_hit_test_and_display_defaults, reset_tamper, test_native_hit_test_and_display_defaults, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_size_constructors_compile, reset_tamper, test_size_constructors_compile, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_geometry_sets_absolute_position_and_size, reset_tamper, test_geometry_sets_absolute_position_and_size, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_alignment_anchors_with_offsets, reset_tamper, test_alignment_anchors_with_offsets, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_geometry_and_alignment_keep_size_source, reset_tamper, test_geometry_and_alignment_keep_size_source, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_fill_per_axis_and_update_order, reset_tamper, test_fill_per_axis_and_update_order, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_content_fill_cycle_rejected_atomically, reset_tamper, test_content_fill_cycle_rejected_atomically, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_flow_row_and_column_place_children, reset_tamper, test_flow_row_and_column_place_children, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_flow_main_alignment_centers_group, reset_tamper, test_flow_main_alignment_centers_group, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_flow_item_size_source_is_kept, reset_tamper, test_flow_item_size_source_is_kept, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_wrap_clip_and_text_alignment, reset_tamper, test_wrap_clip_and_text_alignment, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_flow_grow_padding_and_alignment, reset_tamper, test_flow_grow_padding_and_alignment, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, layout_test_geometry_range_and_enum_validation, reset_tamper, test_geometry_range_and_enum_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_appearance_public_types_compile, reset_tamper, test_appearance_public_types_compile, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_all_color_roles_map_to_tokens, reset_tamper, test_all_color_roles_map_to_tokens, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_appearance_defaults_per_kind, reset_tamper, test_appearance_defaults_per_kind, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_card_plain_root_and_action_pixels, reset_tamper, test_card_plain_root_and_action_pixels, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_appearance_variant_kind_rules, reset_tamper, test_appearance_variant_kind_rules, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_material_focus_style_overrides_base_border, reset_tamper, test_material_focus_style_overrides_base_border, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_bad_appearance_is_atomic, reset_tamper, test_bad_appearance_is_atomic, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, appearance_test_appearance_preserves_layout_padding, reset_tamper, test_appearance_preserves_layout_padding, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_activate_event_reaches_button_handler, reset_tamper, test_activate_event_reaches_button_handler, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_event_handler_registration_rules, reset_tamper, test_event_handler_registration_rules, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_child_label_and_icon_activate_parent_once, reset_tamper, test_child_label_and_icon_activate_parent_once, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_no_duplicate_activation_from_event_bubbling, reset_tamper, test_no_duplicate_activation_from_event_bubbling, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_event_handler_replace_and_unset, reset_tamper, test_event_handler_replace_and_unset, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_deleted_widget_does_not_deliver, reset_tamper, test_deleted_widget_does_not_deliver, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_reused_slot_never_calls_old_handler, reset_tamper, test_reused_slot_never_calls_old_handler, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_callback_mutation_guard, reset_tamper, test_callback_mutation_guard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_slot_not_reused_during_delete_callback, reset_tamper, test_slot_not_reused_during_delete_callback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, event_test_stats_report_real_format_and_pool_bytes, reset_tamper, test_stats_report_real_format_and_pool_bytes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_focus_registration_modes, reset_tamper, test_focus_registration_modes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_callback_focus_mutation_guard, reset_tamper, test_callback_focus_mutation_guard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_register_duplicate_updates_policy_at_capacity, reset_tamper, test_register_duplicate_updates_policy_at_capacity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_unregister_current_uses_original_successor, reset_tamper, test_unregister_current_uses_original_successor, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_unregister_noncurrent_preserves_active_receiver, reset_tamper, test_unregister_noncurrent_preserves_active_receiver, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_native_unregister_input_destroy_widget_destroy, reset_tamper, test_native_unregister_input_destroy_widget_destroy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_delete_subtree_skips_all_doomed_descendants, reset_tamper, test_delete_subtree_skips_all_doomed_descendants, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_input_destroy_detaches_all_observers, reset_tamper, test_input_destroy_detaches_all_observers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_manual_first_tab_and_shift_tab, reset_tamper, test_manual_first_tab_and_shift_tab, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_auto_first_and_initial_policy_change, reset_tamper, test_auto_first_and_initial_policy_change, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_stable_refresh_keeps_active_key, reset_tamper, test_stable_refresh_keeps_active_key, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_clear_cancels_pressed_and_repeat, reset_tamper, test_clear_cancels_pressed_and_repeat, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_manual_mouse_selection_repairs_when_hidden, reset_tamper, test_manual_mouse_selection_repairs_when_hidden, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_click_only_focus_survives_step, reset_tamper, test_click_only_focus_survives_step, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_hidden_ancestor_and_empty_repair, reset_tamper, test_hidden_ancestor_and_empty_repair, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_failed_set_preserves_explicit_clear, reset_tamper, test_failed_set_preserves_explicit_clear, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_destroy_current_during_backend_callback_cancels, reset_tamper, test_destroy_current_during_backend_callback_cancels, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_tab_only_click_activates_without_focus_steal, reset_tamper, test_tab_only_click_activates_without_focus_steal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_enter_space_activate_on_release_once, reset_tamper, test_enter_space_activate_on_release_once, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_late_up_after_clear_move_delete_is_ignored, reset_tamper, test_late_up_after_clear_move_delete_is_ignored, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_material_ring_tracks_focus, reset_tamper, test_material_ring_tracks_focus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_focus_ring_follows_widget_corner_radius, reset_tamper, test_focus_ring_follows_widget_corner_radius, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_repair_path_stays_sticky_while_pending, reset_tamper, test_repair_path_stays_sticky_while_pending, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_controlled_removal_never_wraps_before_repair_position, reset_tamper, test_controlled_removal_never_wraps_before_repair_position, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_auto_repair_continuation_uses_recorded_rule, reset_tamper, test_auto_repair_continuation_uses_recorded_rule, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_focus_key_state_keeps_ring_and_custom_fill, reset_tamper, test_focus_key_state_keeps_ring_and_custom_fill, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_primary_fill_variant_card_keeps_ring_visible, reset_tamper, test_primary_fill_variant_card_keeps_ring_visible, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_unregister_last_item_leaves_no_focus, reset_tamper, test_unregister_last_item_leaves_no_focus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_unregister_without_tab_successor_leaves_no_focus, reset_tamper, test_unregister_without_tab_successor_leaves_no_focus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_explicit_clear_is_stable_and_never_revived, reset_tamper, test_explicit_clear_is_stable_and_never_revived, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_deleted_focus_keeps_repair_position_until_candidate_returns, reset_tamper, test_deleted_focus_keeps_repair_position_until_candidate_returns, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_reused_slot_carries_no_focus_state, reset_tamper, test_reused_slot_carries_no_focus_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, focus_test_delete_batch_preserves_active_focus_on_live_sibling, reset_tamper, test_delete_batch_preserves_active_focus_on_live_sibling, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
