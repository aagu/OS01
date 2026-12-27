/* @os01-test
 * id: test_wm_control
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-control
 * scenarios: [gui.wm.control]
 */

#include "test_framework.h"
#include <stddef.h>
#include <stdint.h>

#include <uapi/wm_control.h>

static void test_control_abi(void)
{
    assert_eq(3872, sizeof(wm_ctl_msg_t));
    assert_eq(0, offsetof(wm_ctl_msg_t, epoch));
    assert_eq(8, offsetof(wm_ctl_msg_t, id));
    assert_eq(16, offsetof(wm_ctl_msg_t, op));
    assert_eq(20, offsetof(wm_ctl_msg_t, status));
    assert_eq(24, offsetof(wm_ctl_msg_t, len));
    assert_eq(28, offsetof(wm_ctl_msg_t, reserved));
    assert_eq(32, offsetof(wm_ctl_msg_t, data));

    assert_eq(3840, WM_CTL_CLIP_MAX);
    assert_eq(32, WM_CTL_SIZE_MAX);

    assert_eq(1, WM_CTL_GET_SIZE);
    assert_eq(2, WM_CTL_SET_SIZE);
    assert_eq(3, WM_CTL_GET_CLIP);
    assert_eq(4, WM_CTL_SET_CLIP);
    assert_eq(5, WM_CTL_CLEAR_CLIP);

    assert_eq(0x5701, WM_CTL_CLEAR);
    assert_eq(0x470F, GFX_WM_BIND);
    assert_eq(0x4710, GFX_WM_TAKE);
    assert_eq(0x4711, GFX_WM_REPLY);
    assert_eq(0x4712, GFX_WM_UNBIND);
}

HOST_CASE(wm_control, test_control_abi, NULL, test_control_abi, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
