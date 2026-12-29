/* @os01-test
 * id: test_libinput
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: libinput
 * framework: none
 * scenarios: [gui.libinput.ps2_mouse_device]
 */
#define HOSTTEST_SUITE_ID libinput
#include "test_framework.h"

#include <input/device.h>
#include <input/input.h>
#include <input/mouse.h>
#include <input/ps2.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static void test_ps2_basic_and_modifiers(void)
{
    input_ps2_state_t st;
    input_key_event_t ev;

    input_ps2_init(&st, 0u);

    /* 'a' make -> 'a' */
    assert_eq(1, input_ps2_feed(&st, 0x1Eu, 10u, &ev));
    assert_eq(0x1Eu, ev.physical_key);
    assert_eq('a', ev.codepoint);
    assert_eq(INPUT_KEY_DOWN, ev.action);
    assert_eq(0u, ev.modifiers);

    /* typematic repeat make -> suppressed */
    assert_eq(0, input_ps2_feed(&st, 0x1Eu, 20u, &ev));

    /* 'a' break -> UP, codepoint 0 */
    assert_eq(1, input_ps2_feed(&st, 0x9Eu, 30u, &ev));
    assert_eq(0x1Eu, ev.physical_key);
    assert_eq(0u, ev.codepoint);
    assert_eq(INPUT_KEY_UP, ev.action);

    /* LShift + 'a' -> 'A', plus LSuper (E0 5B) */
    assert_eq(1, input_ps2_feed(&st, 0x2Au, 40u, &ev));
    assert_true((ev.modifiers & INPUT_MOD_LSHIFT) != 0u);
    assert_eq(1, input_ps2_feed(&st, 0x1Eu, 50u, &ev));
    assert_eq('A', ev.codepoint);
    assert_eq(1, input_ps2_feed(&st, 0x9Eu, 60u, &ev));
    assert_eq(1, input_ps2_feed(&st, 0xAAu, 70u, &ev));
    assert_eq(0u, ev.modifiers);

    /* Caps Lock XOR Shift */
    assert_eq(1, input_ps2_feed(&st, 0x3Au, 80u, &ev));
    assert_true((ev.modifiers & INPUT_MOD_CAPS) != 0u);
    assert_eq(1, input_ps2_feed(&st, 0xBAu, 85u, &ev));
    assert_eq(1, input_ps2_feed(&st, 0x1Eu, 90u, &ev));
    assert_eq('A', ev.codepoint);
    assert_eq(1, input_ps2_feed(&st, 0x9Eu, 95u, &ev));

    /* E0 LSuper press/release */
    assert_eq(0, input_ps2_feed(&st, 0xE0u, 100u, &ev));
    assert_eq(1, input_ps2_feed(&st, 0x5Bu, 101u, &ev));
    assert_eq(INPUT_PS2_KEY_LSUPER, ev.physical_key);
    assert_true((ev.modifiers & INPUT_MOD_LSUPER) != 0u);
    assert_eq(0, input_ps2_feed(&st, 0xE0u, 105u, &ev));
    assert_eq(1, input_ps2_feed(&st, 0xDBu, 106u, &ev));
    assert_eq(INPUT_KEY_UP, ev.action);
    assert_true((ev.modifiers & INPUT_MOD_LSUPER) == 0u);
}

static void test_ps2_special_sequences_and_timeout(void)
{
    input_ps2_state_t st;
    input_key_event_t ev;

    input_ps2_init(&st, 0u);

    /* PrintScreen make (E0 2A E0 37) swallowed without ghost Shift */
    const uint8_t ps_make[] = { 0xE0u, 0x2Au, 0xE0u, 0x37u };
    for (size_t i = 0; i < sizeof(ps_make); ++i)
        assert_eq(0, input_ps2_feed(&st, ps_make[i], 10u + i, &ev));
    assert_eq(0u, st.modifiers);

    /* Pause (E1 1D 45 E1 9D C5) swallowed without ghost Ctrl */
    const uint8_t pause_seq[] = { 0xE1u, 0x1Du, 0x45u, 0xE1u, 0x9Du, 0xC5u };
    for (size_t i = 0; i < sizeof(pause_seq); ++i)
        assert_eq(0, input_ps2_feed(&st, pause_seq[i], 50u + i, &ev));
    assert_eq(0u, st.modifiers);

    /* Truncated E0 expires after INPUT_PS2_PREFIX_TIMEOUT_MS */
    assert_eq(0, input_ps2_feed(&st, 0xE0u, 100u, &ev));
    assert_eq(1, input_ps2_feed(&st, 0x1Eu, 100u + INPUT_PS2_PREFIX_TIMEOUT_MS, &ev));
    assert_eq(0x1Eu, ev.physical_key);
    assert_eq('a', ev.codepoint);

    /* Inline helpers */
    assert_eq(1, input_ps2_is_modifier_key(INPUT_PS2_KEY_LSHIFT));
    assert_eq(1, input_ps2_is_modifier_key(INPUT_PS2_KEY_RSUPER));
    assert_eq(0, input_ps2_is_modifier_key(0x1Eu));
    assert_eq('A', input_ps2_scancode_to_ascii(0x1Eu, 1, 0));
    assert_eq('a', input_ps2_scancode_to_ascii(0x1Eu, 1, 1));
    assert_eq('!', input_ps2_scancode_to_ascii(0x02u, 1, 1));
    assert_eq(128u + 0x48u, input_ps2_key_slot(0x148u));

    /* NULL argument validation */
    errno = 0;
    assert_eq(-1, input_ps2_feed(NULL, 0x1Eu, 0u, &ev));
    assert_eq(EINVAL, errno);
}

static void test_mouse_integrator_clamping_and_buttons(void)
{
    input_mouse_state_t ms;
    input_pointer_event_t ev;

    input_mouse_init(&ms, 50, 50, 100, 80);
    assert_eq(50, ms.x);
    assert_eq(50, ms.y);
    assert_eq(0u, ms.buttons);

    /* Move past bounds -> clamped to [0, bounds-1] */
    mouse_event_t raw = { .buttons = 0x1u, .wheel = 0, .dx = 200, .dy = -100, .reserved = 0 };
    assert_eq(0, input_mouse_feed(&ms, &raw, &ev));
    assert_eq(99, ev.x);
    assert_eq(0, ev.y);
    assert_eq(0x1u, ev.buttons);
    assert_eq(0x1u, ev.changed_buttons);
    assert_eq(0, ev.wheel);

    /* Update bounds smaller -> clamps current position */
    input_mouse_set_bounds(&ms, 64, 48);
    assert_eq(63, ms.x);
    assert_eq(0, ms.y);

    /* Release left button + scroll wheel */
    mouse_event_t raw2 = { .buttons = 0x0u, .wheel = -2, .dx = -10, .dy = 15, .reserved = 0 };
    assert_eq(0, input_mouse_feed(&ms, &raw2, &ev));
    assert_eq(53, ev.x);
    assert_eq(15, ev.y);
    assert_eq(0x0u, ev.buttons);
    assert_eq(0x1u, ev.changed_buttons);
    assert_eq(-2, ev.wheel);
}

typedef struct {
    input_key_event_t keys[8];
    int key_count;
    input_pointer_event_t ptrs[8];
    int ptr_count;
} drain_capture_t;

static void on_key_cb(const input_key_event_t *ev, void *ud)
{
    drain_capture_t *cap = (drain_capture_t *)ud;
    if (cap->key_count < 8)
        cap->keys[cap->key_count++] = *ev;
}

static void on_ptr_cb(const input_pointer_event_t *ev, void *ud)
{
    drain_capture_t *cap = (drain_capture_t *)ud;
    if (cap->ptr_count < 8)
        cap->ptrs[cap->ptr_count++] = *ev;
}

static void test_device_drain_and_mouse_coalescing(void)
{
    int kpipe[2];
    int mpipe[2];
    assert_eq(0, pipe(kpipe));
    assert_eq(0, pipe(mpipe));
    fcntl(kpipe[0], F_SETFL, O_NONBLOCK);
    fcntl(mpipe[0], F_SETFL, O_NONBLOCK);

    /* Feed 'a' DOWN + 'a' UP via pipe */
    uint8_t kbytes[] = { 0x1Eu, 0x9Eu };
    assert_eq((ssize_t)sizeof(kbytes), write(kpipe[1], kbytes, sizeof(kbytes)));

    input_ps2_state_t ps2;
    input_ps2_init(&ps2, 0u);
    drain_capture_t cap;
    memset(&cap, 0, sizeof(cap));

    int kn = input_dev_drain_keyboard(kpipe[0], &ps2, 500u, on_key_cb, &cap);
    assert_eq(2, kn);
    assert_eq(2, cap.key_count);
    assert_eq('a', cap.keys[0].codepoint);
    assert_eq(INPUT_KEY_DOWN, cap.keys[0].action);
    assert_eq(INPUT_KEY_UP, cap.keys[1].action);

    /* Feed 3 pure motions + 1 click + 2 pure motions -> should emit 2 events:
     * 1st at the click (carrying accumulated position), 2nd at drain end. */
    mouse_event_t mevs[6] = {
        { .buttons = 0, .wheel = 0, .dx = 5,  .dy = 2, .reserved = 0 },
        { .buttons = 0, .wheel = 0, .dx = 5,  .dy = 3, .reserved = 0 },
        { .buttons = 0, .wheel = 0, .dx = 10, .dy = 5, .reserved = 0 },
        { .buttons = 1, .wheel = 0, .dx = 0,  .dy = 0, .reserved = 0 },
        { .buttons = 1, .wheel = 0, .dx = 4,  .dy = 1, .reserved = 0 },
        { .buttons = 1, .wheel = 0, .dx = 6,  .dy = 9, .reserved = 0 },
    };
    assert_eq((ssize_t)sizeof(mevs), write(mpipe[1], mevs, sizeof(mevs)));

    input_mouse_state_t ms;
    input_mouse_init(&ms, 10, 10, 200, 200);
    int mn = input_dev_drain_mouse(mpipe[0], &ms, on_ptr_cb, &cap);
    assert_eq(2, mn);
    assert_eq(2, cap.ptr_count);
    assert_eq(30, cap.ptrs[0].x);
    assert_eq(20, cap.ptrs[0].y);
    assert_eq(1u, cap.ptrs[0].buttons);
    assert_eq(1u, cap.ptrs[0].changed_buttons);
    assert_eq(40, cap.ptrs[1].x);
    assert_eq(30, cap.ptrs[1].y);
    assert_eq(1u, cap.ptrs[1].buttons);
    assert_eq(0u, cap.ptrs[1].changed_buttons);

    close(kpipe[0]);
    close(kpipe[1]);
    close(mpipe[0]);
    close(mpipe[1]);
}

HOST_CASE(HOSTTEST_SUITE_ID, ps2_basic_and_modifiers, NULL, test_ps2_basic_and_modifiers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ps2_special_sequences_and_timeout, NULL, test_ps2_special_sequences_and_timeout, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mouse_integrator_clamping_and_buttons, NULL, test_mouse_integrator_clamping_and_buttons, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, device_drain_and_mouse_coalescing, NULL, test_device_drain_and_mouse_coalescing, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
